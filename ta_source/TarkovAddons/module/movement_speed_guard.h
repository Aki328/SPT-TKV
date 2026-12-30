#pragma once

#include <cmath>
#include <cstdint>
#include <format>
#include "../il2cpp/il2cpp_offsets.h"
#include "../util/logger.h"
#include "../../external/safetyhook/safetyhook.hpp"
#include "constants.h"

// movement_speed_guard.h -- far-teleport guard on the MovementContext speed-multiplier WRITER.
//
// A far-teleport (position ~9.22e15, i.e. a NaN/Infinity that propagated into the
// CharacterController motion) was reproduced by walking through a debris-filled spot, not by
// any mod function. MovementContext (EFT) feeds the sprint-speed chain from
// <SprintingSpeedPerkMultiplier>k__BackingField (0x38C, unitless), which SprintAcceleration
// multiplies with SprintingSpeed (0x388) into _sprintSpeed (0xA4), the per-frame motion.
// That multiplier is set in UpdateStrengthCurveCache from
// PerkRuntimeState.GetNumericValue(_runtimeState, 12 = EPerkRuntimeStatId.RunSpeedMultiplier),
// so a NaN perk value lands directly in 0x38C.
//
// INLINING CAVEAT (why the first attempt was the getters, and why it did not work): the three
// [CompilerGenerated] getters (get_MaxSpeed 0x384, get_SprintingSpeed 0x388,
// get_SprintingSpeedPerkMultiplier 0x38C) are one-instruction bodies (`movss xmm0,[rcx+off]; ret`)
// that IL2CPP INLINES at the game's own call sites -- the ISIL dump has zero `call` instructions
// to any of them, because SprintAcceleration reads the backing fields directly
// (`mulss xmm7,[rbx+388h]`). Those inline hooks were therefore silent for the game's own
// inlined reads. This guard is the WRITER side instead: a MidHook on the exact store that writes
// 0x38C inside UpdateStrengthCurveCache, so the absurd value is rejected at the source before it
// ever reaches a reader.
//
// The store, from ISIL-references/135148982/IsilDump/.../MovementContext.txt (UpdateStrengthCurveCache):
//
//   0x87EDC8  mov  [rsp+40h],rcx           ; the Nullable<float> (has-value byte + value)
//   0x87EDCD  test cl,cl
//   0x87EDCF  je   0x87EDD7                ; has-value==0 -> store (xmm6 keeps its earlier value)
//   0x87EDD1  movss xmm6,[rsp+44h]         ; reload the perk value into xmm6
//   0x87EDD7  movss dword ptr [rbx+38Ch],xmm6   <<< the store this guard hooks
//   0x87EDDF  movaps xmm6,[rsp+20h]        ; <<< skip target (field keeps its previous value)
//
// Both paths converge on 0x87EDD7, which is what makes the store the right choke point: on the
// has-value path xmm6 is the GetNumericValue result; on the null-perk-chain path xmm6 is the
// curve constant. `rbx` is `this` throughout. The store is 8 bytes, so the skip target is
// store + 8 (0x87EDDF).
namespace movement_speed_guard {

    // Offset of the `movss [rbx+38Ch],xmm6` store from UpdateStrengthCurveCache's entry, and its
    // byte length (F3 0F 11 B3 8C 03 00 00). Measured from the ISIL disassembly and
    // GameAssembly_decrypted.dll (entry 0x87EC20, store 0x87EDD7).
    static constexpr uintptr_t kStrengthCurveCacheStoreOffset = 0x1B7;
    static constexpr uintptr_t kStrengthCurveCacheStoreSize   = 8;

    // Live MidHook object, the resolved skip target (store + size), and the install flag.
    // Namespace-level so the hook object stays alive for the process (its destructor resets the
    // hook). The skip target is captured at install time so the handler never re-derives it.
    inline SafetyHookMid g_hook_speed_mult_write;
    inline uintptr_t g_speed_mult_write_skip = 0;
    inline bool g_speed_mult_write_installed = false;

    // The MidHook destination at the store. `rbx` is `this`, and xmm6 holds the value about to
    // be written (loaded by the `movss xmm6,[rsp+44h]` immediately above on the has-value path,
    // or left at the curve constant on the null-perk-chain path -- both converge here).
    // Observe-only: an absurd value skips the store (jump past it) so 0x38C keeps its previous
    // value; no other register, memory, or state is modified.
    inline void hk_speed_mult_write(safetyhook::Context& ctx) {
        const float v = ctx.xmm6.f32[0];
        if (!std::isfinite(v) || v < 0.0f || v > constants::movement::speed_multiplier_max) {
            logger::debug("speed-mult-write: absurd value={} (MovementContext.UpdateStrengthCurveCache, this=0x{:X}) — skipping store",
                v, ctx.rbx);
            ctx.rip = g_speed_mult_write_skip;
        }
    }

    // Install once, idempotently, at boot (always_on::init). A MidHook (not an InlineHook)
    // because the target is mid-function: it needs the raw register context at the store, not a
    // call-shaped trampoline. StartDisabled so the trampoline is captured before any caller can
    // reach the handler, matching class_init_observe.h's type-clobber probe. The body is in
    // GameAssembly's `il2cpp` section, which is already plaintext by the time always_on::init
    // runs (il2cpp_offsets::init() waits for decrypt first), so a miss here is a real miss.
    inline void install() {
        if (g_speed_mult_write_installed)
            return;

        const uintptr_t body = il2cpp_offsets::unity6_body::addr(
            "unity6_body_movement_context_update_strength_curve_cache",
            il2cpp_offsets::unity6_body::movement_context_update_strength_curve_cache);
        if (!body) {
            logger::warn("movement speed guard FAILED (no UpdateStrengthCurveCache body)");
            return;
        }
        const uintptr_t store = body + kStrengthCurveCacheStoreOffset;

        auto created = safetyhook::MidHook::create(
            reinterpret_cast<void*>(store),
            &hk_speed_mult_write,
            safetyhook::MidHook::StartDisabled);
        if (!created) {
            logger::warn("movement speed guard FAILED (mid hook)");
            return;
        }

        g_hook_speed_mult_write = std::move(*created);
        g_speed_mult_write_skip = store + kStrengthCurveCacheStoreSize;
        if (!g_hook_speed_mult_write.enable()) {
            logger::warn("movement speed guard FAILED (enable)");
            return;
        }

        g_speed_mult_write_installed = true;
        logger::info(std::format(
            "movement speed guard installed on UpdateStrengthCurveCache store (body+0x{:X})",
            kStrengthCurveCacheStoreOffset));
    }

} // namespace movement_speed_guard
