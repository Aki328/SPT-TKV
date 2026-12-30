#pragma once

#include <atomic>
#include <cmath>
#include <cstdint>
#include <format>
#include "../il2cpp/il2cpp_offsets.h"
#include "../util/logger.h"
#include "../util/debug_gate.h"
#include "../../external/safetyhook/safetyhook.hpp"

// transform_position_guard.h -- writer guard on UnityEngine.Transform.set_position (Vector3).
//
// sc_position_guard (SingleMove _currentPosition store) and motion_nan_guard (DirectApplyMotion
// motion read) both reject non-finite values, yet a -nan(ind) transform position still occurs:
// the NaN enters through a third write path -- the game's own `transform.position = ...` setter.
// UnityEngine.Transform.set_position is a managed IL2CPP wrapper (UnityEngine.CoreModule,
// TypeDefIndex 23731, dump.cs RVA 0x551AED0) that null-checks `this`, reads this.m_CachedPtr
// (the native Transform*), and tail-calls the native injected Transform_set_position_Injected
// (m_CachedPtr, &value). The 12-byte Vector3 `value` is passed BY REFERENCE -- `rdx` at entry
// holds &value, and `mov rsi,rdx` (entry+0x11) keeps that pointer in rsi through the body, so
// the value is x at [rsi], y at [rsi+4], z at [rsi+8].
//
// The hook is a MidHook on the instruction immediately before the commit -- `mov rdx,rsi`
// (48 8B D6) at entry+0x68, placed AFTER the full prologue and the first-call metadata/init
// guard (rbx/rdi/rsi are already saved to their home slots), so a skip to the epilogue is a
// clean, stack-consistent return: the epilogue (entry+0x70, `mov rdi,[rsp+0x30]`) restores
// rdi/rbx, pops rsi, and rets without the `call rax` ever running, so the NaN never reaches the
// native position commit.
//
// The disassembly (from ISIL-references/135148982/.../UnityEngine/Transform.txt, set_position):
//
//   0x551AED0  48 89 5C 24 10   mov  [rsp+10h],rbx
//   0x551AED5  56               push rsi
//   0x551AED6  48 83 EC 20      sub  rsp,20h
//   ...                         ; thread-safe metadata init guard (runs once)
//   0x551AEE1  48 8B F2         mov  rsi,rdx            ; rsi = &value
//   0x551AEE4  48 8B D9         mov  rbx,rcx            ; rbx = this
//   ...                         ; null-check this -> ThrowHelper; null-check m_CachedPtr
//   0x551AF14  48 8B 05 ...     mov  rax,[7FF92B3209D0h] ; cached native fn ptr
//   0x551AF31  48 89 05 ...     mov  [7FF92B3209D0h],rax ; (resolve on first call)
//   0x551AF38  48 8B D6         mov  rdx,rsi            ; rdx = &value   <<< hook
//   0x551AF3B  48 8B CF         mov  rcx,rdi            ; rcx = m_CachedPtr
//   0x551AF3E  FF D0            call rax                ; Transform_set_position_Injected
//   0x551AF40  48 8B 7C 24 30   mov  rdi,[rsp+30h]      ; <<< skip target (epilogue)
//   0x551AF45  48 8B 5C 24 38   mov  rbx,[rsp+38h]
//   0x551AF4A  48 83 C4 20      add  rsp,20h
//   0x551AF4E  5E               pop  rsi
//   0x551AF4F  C3               ret
//
// Observe-only: on a non-finite value it logs once per site and skips the commit (jumps to the
// epilogue, so the position keeps its last valid value); it never modifies any register, memory,
// or game state except to redirect rip. It never forces Class::Init (the body address resolves
// directly as module_base + RVA, the same as every other unity6_body guard).
namespace transform_position_guard {

    // Offset of the commit instruction (`mov rdx,rsi`, 48 8B D6) from set_position's entry, and
    // its byte length. The skip target is the epilogue (`mov rdi,[rsp+30h]`, 48 8B 7C 24 30) so
    // the saved registers are restored and the method returns without committing the position.
    // Measured from the ISIL disassembly and GameAssembly_decrypted.dll (entry 0x551AED0,
    // commit 0x551AF38, epilogue 0x551AF40).
    static constexpr uintptr_t kSetPositionCommitOffset = 0x68;
    static constexpr uintptr_t kSetPositionCommitSize   = 3;    // 48 8B D6
    static constexpr uintptr_t kSkipOffset               = 0x70;

    // Live MidHook object, the resolved skip target (epilogue), the install flag, and the
    // once-per-site log latch. Namespace-level so the hook object stays alive for the process
    // (its destructor resets the hook). The skip target is captured at install time so the
    // handler never re-derives it. The latch is an atomic because set_position can run on more
    // than one game thread.
    inline SafetyHookMid g_hook_transform_pos;
    inline uintptr_t g_transform_pos_skip = 0;
    inline bool g_transform_pos_installed = false;
    inline std::atomic<bool> g_transform_pos_logged{false};

    // ---- TA_DEBUG_VISION=1: raw-read discrimination ------------------------
    //
    // sc_position_guard (SingleMove _currentPosition store) and motion_nan_guard (DirectApplyMotion
    // motion read) both reject non-finite values, yet a -nan(ind) transform position still occurs,
    // and THIS guard has logged zero rejections. Two hypotheses: (a) set_position is not on the NaN
    // path (rsi IS &value and the guard is correct, but the NaN never arrives here), or (b) rsi at
    // the hook is NOT &value (the guard reads the wrong words). On the first N calls this logs the
    // raw 32-bit patterns at [rsi]/[rsi+4]/[rsi+8] and their float interpretation plus the rsi/rdx
    // register values: if rsi is &value the three floats read as small finite position components;
    // if not, they read as pointer-shaped garbage. Gated by TA_DEBUG_VISION (off by default), read
    // once; the counter is an atomic because set_position can run on more than one game thread.
    static constexpr int kTransformPosRawReadCount = 8;
    inline std::atomic<int> g_transform_pos_raw_reads{0};
    inline bool transform_pos_raw_read_on() {
        static const bool on = debug_gate("TA_DEBUG_VISION");
        return on;
    }

    // The MidHook destination at the commit. `rsi` is &value (the 12-byte Vector3 the caller
    // passed by pointer; `mov rsi,rdx` at entry+0x11), and `rbx` is `this`. The vector is x at
    // [rsi], y at [rsi+4], z at [rsi+8]. On any non-finite component the handler redirects rip
    // to the epilogue, so the native `call rax` never runs and the position keeps its last valid
    // value. Logging is once-per-site (the atomic latch), but the skip runs on every non-finite
    // value.
    inline void hk_transform_set_position(safetyhook::Context& ctx) {
        const uintptr_t value = ctx.rsi;
        if (transform_pos_raw_read_on()) {
            const int n = g_transform_pos_raw_reads.fetch_add(1, std::memory_order_relaxed);
            if (n < kTransformPosRawReadCount) {
                const uint32_t xb = *reinterpret_cast<const uint32_t*>(value);
                const uint32_t yb = *reinterpret_cast<const uint32_t*>(value + 4);
                const uint32_t zb = *reinterpret_cast<const uint32_t*>(value + 8);
                const float xf = *reinterpret_cast<const float*>(&xb);
                const float yf = *reinterpret_cast<const float*>(&yb);
                const float zf = *reinterpret_cast<const float*>(&zb);
                logger::info(std::format(
                    "transform-pos raw[{}]: rsi=0x{:X} rdx=0x{:X} bits 0x{:08X}/0x{:08X}/0x{:08X} -> ({},{},{}) this=0x{:X}",
                    n, value, ctx.rdx, xb, yb, zb, xf, yf, zf, ctx.rbx));
            }
        }
        const float x = *reinterpret_cast<const float*>(value);
        const float y = *reinterpret_cast<const float*>(value + 4);
        const float z = *reinterpret_cast<const float*>(value + 8);
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) {
            if (!g_transform_pos_logged.exchange(true, std::memory_order_relaxed)) {
                logger::warn(std::format(
                    "transform-pos: rejected non-finite position ({},{},{}) (UnityEngine.Transform.set_position, this=0x{:X}) — skipping set",
                    x, y, z, ctx.rbx));
            }
            ctx.rip = g_transform_pos_skip;
        }
    }

    // Install once, idempotently, at boot (always_on::init). A MidHook (not an InlineHook)
    // because the target is mid-function: it needs the raw register context at the commit, not a
    // call-shaped trampoline. StartDisabled so the trampoline is captured before any caller can
    // reach the handler, matching movement_speed_guard.h / motion_nan_guard.h. The body is in
    // GameAssembly's `il2cpp` section, which is already plaintext by the time always_on::init
    // runs (il2cpp_offsets::init() waits for decrypt first), so a miss here is a real miss.
    inline void install() {
        if (g_transform_pos_installed)
            return;

        const uintptr_t body = il2cpp_offsets::unity6_body::addr(
            "unity6_body_unityengine_transform_set_position",
            il2cpp_offsets::unity6_body::unityengine_transform_set_position);
        if (!body) {
            logger::warn("transform-pos guard FAILED (no Transform.set_position body)");
            return;
        }
        const uintptr_t target = body + kSetPositionCommitOffset;

        auto created = safetyhook::MidHook::create(
            reinterpret_cast<void*>(target),
            &hk_transform_set_position,
            safetyhook::MidHook::StartDisabled);
        if (!created) {
            logger::warn("transform-pos guard FAILED (mid hook)");
            return;
        }

        g_hook_transform_pos = std::move(*created);
        g_transform_pos_skip = body + kSkipOffset;
        if (!g_hook_transform_pos.enable()) {
            logger::warn("transform-pos guard FAILED (enable)");
            return;
        }

        g_transform_pos_installed = true;
        logger::info(std::format(
            "transform-pos guard installed on Transform.set_position commit (body+0x{:X})",
            kSetPositionCommitOffset));
    }

} // namespace transform_position_guard
