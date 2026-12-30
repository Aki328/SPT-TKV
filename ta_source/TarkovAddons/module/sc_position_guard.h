#pragma once

#include <atomic>
#include <cmath>
#include <cstdint>
#include <format>
#include <windows.h>
#include "../il2cpp/il2cpp_offsets.h"
#include "../util/logger.h"
#include "../util/debug_gate.h"
#include "../../external/safetyhook/safetyhook.hpp"

// sc_position_guard.h -- writer guard on SimpleCharacterController._currentPosition (0xC0).
//
// This is our own guard, not an SPT port (no NCSA provenance). The player's transform/muzzle
// still reads -nan(ind) after the speed-hack finite check and the DirectApplyMotion reader guard
// landed, because neither covers the game's own _currentPosition WRITE. The prior oob-reset-trace
// established the NaN originates in EFT.SimpleCharacterController depenetration:
//
//   ResolvePenetration (0x1D0C310) -> SingleMove (0x1D0BA00) -> CalculateVelocity (0x1D0D8F0)
//
// ResolvePenetration computes a resolvedPoint (which can be NaN when walking through a debris-filled
// spot), and SingleMove stores that resolvedPoint into _currentPosition (0xC0). CalculateVelocity
// then derives _velocity (0xF0) from _currentPosition, and Move reads _currentPosition into the
// movement transform -- so a NaN here is the single choke point that poisons both position and the
// per-frame velocity, and is exactly what lands in the transform/muzzle.
//
// THE STORE (from ISIL-references/135148982/.../SimpleCharacterController.txt, SingleMove):
//
//   0x1D0BCFC  lea  r11,[rsp+0xB0]                  ; r11 = frame base (rax-0x18)
//   0x1D0BD04  movsd qword ptr [rbx+0xC0],xmm6      ; _currentPosition.x/y  <<< first store (hook)
//   0x1D0BD0C  mov  rbp,[r11+0x30]                  ; epilogue: restore rbp
//   0x1D0BD10  movaps xmm6,[r11-0x10]               ; epilogue: restore xmm6
//   0x1D0BD15  movaps xmm7,[r11-0x20]               ; epilogue: restore xmm7
//   0x1D0BD1A  movaps xmm8,[r11-0x30]               ; epilogue: restore xmm8
//   0x1D0BD1F  movaps xmm9,[r11-0x40]               ; epilogue: restore xmm9
//   0x1D0BD24  movaps xmm10,[r11-0x50]              ; epilogue: restore xmm10
//   0x1D0BD29  mov  dword ptr [rbx+0xC8],esi        ; _currentPosition.z   <<< second store
//   0x1D0BD2F  mov  rbx,[r11+0x28]                  ; restore rbx
//   0x1D0BD33  mov  rsi,[r11+0x38]                  ; restore rsi (AFTER the z store)
//   ...
//   0x1D0BD37  mov  rsp,r11                         ; then pop r15/r14/rdi; ret
//
// `rbx` is `this` throughout; at the store, xmm6 holds x/y (f32[0], f32[1]) and esi (the low 32 bits
// of rsi) holds z. The two _currentPosition halves are separated by the callee-saved register
// restores, and `mov rsi,[r11+0x38]` restores the caller's rsi only AFTER the z store has consumed
// esi -- which is exactly what makes rewriting the low 32 bits of rsi safe.
//
// WRITE, DON'T SKIP. The first revision rejected a non-finite incoming by skipping BOTH stores
// (jumping past the z half), so _currentPosition "kept its last valid value". That was the
// persistence bug: the FIELD was already NaN from the first NaN frame, and skipping the store never
// rewrote it, so every later frame kept deriving newPos = _currentPosition + motion from a NaN base
// and the native CharacterController.Move kept committing a NaN transform. The fix caches the last
// FINITE position (a small static float x/y/z, refreshed on every finite incoming store) and, on a
// non-finite incoming, rewrites xmm6's low 64 bits and esi to that cache and lets the two stores
// run normally -- the field is always written finite, so the controller's base can never stay NaN.
// The cache is zero-initialised (finite 0,0,0), so even the first-ever NaN frame writes a finite
// fallback. The fallback prefers THIS instance's own previous _currentPosition
// ([this+0xC0], still present because the hook runs before the store and SCC.Move
// re-syncs the field from this instance's transform at entry); the shared cache --
// one float3 written by every SimpleCharacterController (player, bots, any thread,
// across raids) -- is only the fallback for when that field is itself non-finite.
//
// Observe-only: it steers the game's own store instructions to write the finite fallback by
// rewriting only xmm6.f32[0..1] and the low 32 bits of rsi; it never redirects rip, touches any
// other register or memory, or forces Class::Init. On a finite incoming it only refreshes the cache.
// Logging is once per site: `sc-position: reset non-finite position to last-valid ({},{},{})`.
namespace sc_position_guard {

    // Offset of the first _currentPosition store (`movsd [rbx+0xc0],xmm6`, F2 0F 11 B3 C0 00 00 00)
    // from SingleMove's entry, and its byte length. Measured from the ISIL disassembly and
    // GameAssembly_decrypted.dll (entry 0x1D0BA00, x/y store 0x1D0BD04, z store 0x1D0BD29,
    // `mov dword ptr [rbx+0xc8],esi`, 89 B3 C8 00 00 00).
    static constexpr uintptr_t kCurrentPositionStoreOffset = 0x304;
    static constexpr uintptr_t kCurrentPositionStoreSize   = 8;    // F2 0F 11 B3 C0 00 00 00

    // ---------------------------------------------------------------- state ---

    // Live MidHook object, the install flag, the once-per-site log latch, and the last FINITE
    // _currentPosition cache. Namespace-level so the hook object stays alive for the process (its
    // destructor resets the hook). The latch is an atomic because SingleMove can run on more than
    // one game thread (it sits under DirectApplyMotion, which the motion guard documents as
    // multi-threaded). The cache is a plain float3 refreshed on every finite incoming store: a torn
    // concurrent read can only yield a stale-but-finite value, never a NaN, which is the guarantee
    // the reset needs. Zero-initialised so the fallback is finite (0,0,0) from the very first frame.
    inline SafetyHookMid g_hook_sc_position;
    inline bool g_sc_position_installed = false;
    inline std::atomic<bool> g_sc_position_logged{false};
    inline float g_sc_position_last[3]{0.0f, 0.0f, 0.0f};

    // The MidHook destination at the x/y store. `rbx` is `this`; xmm6 holds x (f32[0]) and y
    // (f32[1]), and esi (the low 32 bits of rsi) holds z. On a non-finite incoming the handler
    // rewrites xmm6's low 64 bits and esi to the cached last-finite position and returns without
    // touching rip, so the trampoline runs the x/y store and the following z store with the finite
    // values (the field is always written finite; the controller never keeps deriving from a NaN
    // base). On a finite incoming it just refreshes the cache. Logging is once-per-site (the atomic
    // latch), but the reset runs on every non-finite value.
    inline void hk_sc_position_write(safetyhook::Context& ctx) {
        const float x = ctx.xmm6.f32[0];
        const float y = ctx.xmm6.f32[1];
        const uint32_t z_bits = static_cast<uint32_t>(ctx.rsi);
        const float z = *reinterpret_cast<const float*>(&z_bits);
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) {
            float fallback_x = g_sc_position_last[0];
            float fallback_y = g_sc_position_last[1];
            float fallback_z = g_sc_position_last[2];
            if (ctx.rbx != 0) {
                const float prev_x = *reinterpret_cast<const float*>(ctx.rbx + 0xC0);
                const float prev_y = *reinterpret_cast<const float*>(ctx.rbx + 0xC4);
                const float prev_z = *reinterpret_cast<const float*>(ctx.rbx + 0xC8);
                if (std::isfinite(prev_x) && std::isfinite(prev_y) && std::isfinite(prev_z)) {
                    fallback_x = prev_x;
                    fallback_y = prev_y;
                    fallback_z = prev_z;
                }
            }
            if (!g_sc_position_logged.exchange(true, std::memory_order_relaxed)) {
                logger::warn(std::format(
                    "sc-position: reset non-finite position to last-valid ({},{},{}) (SimpleCharacterController.SingleMove, this=0x{:X})",
                    fallback_x, fallback_y, fallback_z, ctx.rbx));
            }
            // Rewrite the incoming store to the last finite position and let it proceed. x/y are the
            // low 64 bits of xmm6 consumed by `movsd [rbx+0xc0],xmm6`; z is the low 32 bits of rsi
            // consumed by `mov dword ptr [rbx+0xc8],esi`. The epilogue's `mov rsi,[r11+0x38]` runs
            // only after that z store, so writing the low 32 bits here is safe (the caller's rsi is
            // still restored before ret).
            ctx.xmm6.f32[0] = fallback_x;
            ctx.xmm6.f32[1] = fallback_y;
            const uint32_t z_last_bits = *reinterpret_cast<const uint32_t*>(&fallback_z);
            ctx.rsi = (ctx.rsi & ~0xFFFFFFFFull) | static_cast<uintptr_t>(z_last_bits);
            return;
        }
        g_sc_position_last[0] = x;
        g_sc_position_last[1] = y;
        g_sc_position_last[2] = z;
    }

    // Install once, idempotently, at boot (always_on::init). A MidHook (not an InlineHook) because
    // the target is mid-function: it needs the raw register context at the store, not a call-shaped
    // trampoline. StartDisabled so the trampoline is captured before any caller can reach the
    // handler, matching movement_speed_guard.h / motion_nan_guard.h. The body is in GameAssembly's
    // `il2cpp` section, which is already plaintext by the time always_on::init runs
    // (il2cpp_offsets::init() waits for decrypt first), so a miss here is a real miss.
    inline void install() {
        if (g_sc_position_installed)
            return;

        const uintptr_t body = il2cpp_offsets::unity6_body::addr(
            "unity6_body_simple_character_controller_single_move",
            il2cpp_offsets::unity6_body::simple_character_controller_single_move);
        if (!body) {
            logger::warn("sc-position guard FAILED (no SimpleCharacterController.SingleMove body)");
            return;
        }
        const uintptr_t store = body + kCurrentPositionStoreOffset;

        auto created = safetyhook::MidHook::create(
            reinterpret_cast<void*>(store),
            &hk_sc_position_write,
            safetyhook::MidHook::StartDisabled);
        if (!created) {
            logger::warn("sc-position guard FAILED (mid hook)");
            return;
        }

        g_hook_sc_position = std::move(*created);
        if (!g_hook_sc_position.enable()) {
            logger::warn("sc-position guard FAILED (enable)");
            return;
        }

        g_sc_position_installed = true;
        logger::info(std::format(
            "sc-position guard installed on SimpleCharacterController.SingleMove _currentPosition store (body+0x{:X})",
            kCurrentPositionStoreOffset));
    }

} // namespace sc_position_guard
