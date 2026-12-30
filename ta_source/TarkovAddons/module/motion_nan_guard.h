#pragma once

#include <atomic>
#include <cmath>
#include <cstdint>
#include <format>
#include "constants.h"
#include "../il2cpp/il2cpp_offsets.h"
#include "../util/logger.h"
#include "../../external/safetyhook/safetyhook.hpp"

// motion_nan_guard.h -- per-frame motion READER guard on MovementContext.DirectApplyMotion.
//
// The player's transform position goes -nan(ind) on all three axes when walking through a
// debris-filled spot: a computed NaN (indeterminate), not a wild write. The WRITER guard on
// <SprintingSpeedPerkMultiplier>k__BackingField (0x38C, movement_speed_guard.h) did not catch
// it, and player_speed_step zeroes velocity.y, so neither is the source. The NaN therefore
// arrives in the per-frame MOTION vector (the position delta) and only becomes position here.
//
// DirectApplyMotion (EFT.MovementContext, RVA 0x880380) is the single, non-overridden method
// where the per-frame motion Vector3 is divided by deltaTime into InputMotion (0x338/0x340,
// the per-frame velocity) and then applied to the CharacterController through the vtable `Move`
// (the transform-position write). Every motion path converges on it:
//
//   ApplyMotion (base 0x8802F0) and ClientPlayerMovementContext.ApplyMotion (the local player's
//   override) only SCHEDULE -- they copy `motion` into `_scheduledMotion` (0x364/0x368/0x36C)
//   and set `_scheduleDirectApplyMotion` (0x360). Player.LateUpdate / AnimatorStatesLateUpdate
//   then clear that flag and call DirectApplyMotion with the scheduled motion. Hooking the two
//   ApplyMotion bodies would miss any other override; hooking DirectApplyMotion covers all of
//   them in one chokepoint.
//
// SIGNATURE (Vector3 by pointer, NOT by value and NOT sret): the 12-byte Vector3 `motion` is
// passed BY REFERENCE -- `rdx` at entry holds &motion, and the body reads `[rsi]` (x,y) and
// `[rsi+8]` (z) after `mov rsi,rdx` (entry+0x14). The float `deltaTime` arrives in xmm2. This
// is the exact reason the guard must read the vector from ctx.rsi (the pointer), not from xmm
// registers, and not from rdx (which is clobbered to `_playerTransform` at entry+0x4D).
//
// The hook is a MidHook on the FIRST motion read -- `movsd xmm0,[rsi]` (F2 0F 10 06) at
// entry+0x85 -- placed AFTER the full prologue (rsi/rdi/rbx/rbp/r14/xmm7/xmm8 are already
// saved), so a skip to the epilogue is a clean, stack-consistent return. When any motion
// component is non-finite, or the deltaTime in xmm7 is non-finite/(near-)zero, the handler
// jumps to the epilogue (entry+0x459, `movaps xmm8,[rsp+0x50]`), which restores the saved
// registers and returns: the velocity store (0x338/0x340) and the vtable Move never run, so the
// NaN never reaches position. The caller has already cleared `_scheduleDirectApplyMotion` before
// the call, so skipping the whole body leaves no stale flag -- the next frame schedules fresh
// motion normally.
//
// The disassembly (from ISIL-references/135148982/.../MovementContext.txt, DirectApplyMotion):
//
//   0x880380  48 89 74 24 20         mov  [rsp+20h],rsi
//   0x880385  57                     push rdi
//   0x880386  48 81 EC 80 00 00 00   sub  rsp,80h
//   0x88038D  80 3D ... 00           cmp  byte ptr [rip+...],0        ; thread-safe init guard
//   0x880394  48 8B D6               mov  rsi,rdx                     ; rsi = &motion
//   0x88039C  48 8B CF               mov  rdi,rcx                     ; rdi = this
//   0x88039F  0F 28 FA               movaps xmm7,xmm2                 ; xmm7 = deltaTime
//   ...
//   0x880405  F2 0F 10 06            movsd xmm0,[rsi]                 ; motion.x, motion.y  <<< hook
//   0x880409  48 8B D6               mov  rdx,rsi
//   0x88040C  F3 0F 10 56 08         movss xmm2,[rsi+8]               ; motion.z
//   0x880421  F3 0F 5E CF            divss xmm1,xmm7                  ; velocity.y = motion.y/dt
//   0x880425  F3 0F 5E DF            divss xmm3,xmm7                  ; velocity.x = motion.x/dt
//   0x880429  F3 0F 5E D7            divss xmm2,xmm7                  ; velocity.z = motion.z/dt
//   0x880430  F2 0F 11 9F 38 03 00 00 movsd [rdi+338h],xmm3           ; InputMotion.xy
//   0x880438  F3 0F 11 97 40 03 00 00 movss [rdi+340h],xmm2           ; InputMotion.z
//   0x880440  ...                    mov  rax,[r8+318h]               ; vtable Move
//   0x880454  FF D0                  call rax                          ; CharacterController.Move
//   0x8807D9  44 0F 28 44 24 50      movaps xmm8,[rsp+50h]            ; <<< skip target (epilogue)
//
// Observe-only: on a non-finite motion it logs once per site and skips the apply (redirects rip to
// the epilogue); on a non-finite/(near-)zero deltaTime it logs once and clamps the deltaTime in
// xmm7 to a finite floor so the game's own division (velocity = motion/dt) stays finite and the
// apply still runs. It never touches memory, never forces Class::Init, and never redirects rip
// except for the non-finite motion skip.
namespace motion_nan_guard {

    // Offset of the first motion read (`movsd xmm0,[rsi]`, F2 0F 10 06) from DirectApplyMotion's
    // entry, and its byte length. The skip target is the epilogue (`movaps xmm8,[rsp+0x50]`) so
    // the saved registers are restored and the method returns without touching velocity/position.
    // Measured from the ISIL disassembly and GameAssembly_decrypted.dll (entry 0x880380,
    // motion read 0x880405, epilogue 0x8807D9).
    static constexpr uintptr_t kMotionReadOffset = 0x85;
    static constexpr uintptr_t kMotionReadSize   = 4;    // F2 0F 10 06
    static constexpr uintptr_t kSkipOffset        = 0x459;

    // Live MidHook object, the resolved skip target (epilogue), the install flag, and the two
    // once-per-site log latches (dt clamp + motion reject). Namespace-level so the hook object
    // stays alive for the process (its destructor resets the hook). The skip target is captured
    // at install time so the handler never re-derives it. The latches are atomic because
    // DirectApplyMotion can run on more than one game thread.
    inline SafetyHookMid g_hook_motion_nan;
    inline uintptr_t g_motion_nan_skip = 0;
    inline bool g_motion_nan_installed = false;
    inline std::atomic<bool> g_motion_nan_logged{false};
    inline std::atomic<bool> g_motion_dt_logged{false};

    // The MidHook destination at the motion read. `rsi` is &motion (the 12-byte Vector3 the
    // caller passed by pointer; `mov rsi,rdx` at entry+0x14), and `rdi` is `this`. The vector is
    // x at [rsi], y at [rsi+4], z at [rsi+8]. On any non-finite component the handler redirects
    // rip to the epilogue, so the division (velocity = motion/dt), the InputMotion store, and the
    // vtable Move all never run -- the NaN never reaches the position. A
    // non-finite or (near-)zero deltaTime (xmm7, set by `movaps xmm7,xmm2` before the motion read)
    // is CLAMPED -- rewriting xmm7's low 32 bits to a finite floor and letting the game's own
    // `divss` run -- so a finite motion divided by a zero/NaN deltaTime cannot become an Inf/NaN
    // (or huge) velocity. The apply is never skipped for a bad deltaTime. Logging is once per site
    // (one latch for the dt clamp, one for the motion reject), but the clamp and the skip each run
    // on every bad frame.
    inline void hk_direct_apply_motion(safetyhook::Context& ctx) {
        const uintptr_t motion = ctx.rsi;
        const float x = *reinterpret_cast<const float*>(motion);
        const float y = *reinterpret_cast<const float*>(motion + 4);
        const float z = *reinterpret_cast<const float*>(motion + 8);

        // deltaTime is live in xmm7 at the hook point. The game divides motion by it
        // (`divss xmm1,xmm7` etc.) into InputMotion (velocity = motion/dt), which the speed-hack
        // re-applies as a Move; a non-finite or near-zero deltaTime turns even finite motion into a
        // huge/Inf/NaN velocity and lands as the -nan transform position. CLAMP it before the
        // division -- write the floor into xmm7 and let the game's own `divss` run (never divide by
        // a near-zero/zero dt, never redirect rip). Normal frame times (>= the floor) pass through
        // unchanged, so the speed-hack's behavior is identical except on the degenerate tiny-dt
        // frame.
        const float dt = ctx.xmm7.f32[0];
        if (!std::isfinite(dt) || dt < constants::movement::motion_min_delta_time) {
            ctx.xmm7.f32[0] = constants::movement::motion_min_delta_time;
            if (!g_motion_dt_logged.exchange(true, std::memory_order_relaxed)) {
                logger::warn(std::format(
                    "motion-nan: clamped non-finite/zero deltaTime (dt={}) to {}",
                    dt, constants::movement::motion_min_delta_time));
            }
        }

        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) {
            if (!g_motion_nan_logged.exchange(true, std::memory_order_relaxed)) {
                logger::warn(std::format(
                    "motion-nan: vector=({},{},{}) (MovementContext.DirectApplyMotion, this=0x{:X}) — skipping apply",
                    x, y, z, ctx.rdi));
            }
            ctx.rip = g_motion_nan_skip;
        }
    }

    // Install once, idempotently, at boot (always_on::init). A MidHook (not an InlineHook)
    // because the target is mid-function: it needs the raw register context at the motion read,
    // not a call-shaped trampoline. StartDisabled so the trampoline is captured before any caller
    // can reach the handler, matching movement_speed_guard.h / class_init_observe.h. The body is
    // in GameAssembly's `il2cpp` section, which is already plaintext by the time always_on::init
    // runs (il2cpp_offsets::init() waits for decrypt first), so a miss here is a real miss.
    inline void install() {
        if (g_motion_nan_installed)
            return;

        const uintptr_t body = il2cpp_offsets::unity6_body::addr(
            "unity6_body_movement_context_direct_apply_motion",
            il2cpp_offsets::unity6_body::movement_context_direct_apply_motion);
        if (!body) {
            logger::warn("motion-nan guard FAILED (no DirectApplyMotion body)");
            return;
        }
        const uintptr_t target = body + kMotionReadOffset;

        auto created = safetyhook::MidHook::create(
            reinterpret_cast<void*>(target),
            &hk_direct_apply_motion,
            safetyhook::MidHook::StartDisabled);
        if (!created) {
            logger::warn("motion-nan guard FAILED (mid hook)");
            return;
        }

        g_hook_motion_nan = std::move(*created);
        g_motion_nan_skip = body + kSkipOffset;
        if (!g_hook_motion_nan.enable()) {
            logger::warn("motion-nan guard FAILED (enable)");
            return;
        }

        g_motion_nan_installed = true;
        logger::info(std::format(
            "motion-nan guard installed on DirectApplyMotion motion read (body+0x{:X})",
            kMotionReadOffset));
    }

} // namespace motion_nan_guard
