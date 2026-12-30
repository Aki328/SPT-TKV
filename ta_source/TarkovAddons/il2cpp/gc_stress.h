#pragma once
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <format>

#include "il2cpp_offsets.h"
#include "gc_hooks.h"
#include "../util/logger.h"
#include "../util/debug_gate.h"

// TA_GC_STRESS -- periodic forced full GC, an opt-in reproduction instrument.
//
// WHY THIS EXISTS
// ---------------
// The wild `types[parent]` store is intermittent, and the leading hypothesis for
// why it only sometimes lands is an orphan -> recycle chain: a type still held by
// a stale (orphaned) slot gets collected and its slot recycled, so a later
// materialization reads a non-canonical / recycled `Il2CppType*`. Forcing a full
// collection on a cadence shortens the window between "the object is orphaned" and
// "the collector recycles it", so the wild store is reproduced faster than waiting
// for the game's own collection schedule.
//
// HOW
// ---
// Resolves il2cpp_gc_collect the same way gc_pause.h resolves gc_disable/gc_enable:
// through il2cpp_offsets::resolve_export_body against the build's obfuscated alias
// (gc_hooks.h's kGcCollectAlias), gated on code_callable so it never calls
// ciphertext. Then, once per game-world tick (the Unity main/update thread's
// DoWorldTick hook -- a non-VEH site), it calls il2cpp_gc_collect(0) every
// kDefaultIntervalMs and logs one bounded line.
//
// GATE / OFF BY DEFAULT
// ---------------------
// debug_gate("TA_GC_STRESS") -- opt-in, default off. The cadence is a fixed
// constant so a stress run is reproducible; the interval is not user-tunable to
// keep the surface minimal (it lives here if a faster/slower cadence is needed).
//
// All log lines carry the prefix `gc-stress:` so they are greppable:
//     Select-String -Path $log -Pattern 'gc-stress:'

namespace il2cpp::gc_stress {

    // Cadence for the forced collection. Time-based (not tick-based) so the stress
    // rate is independent of the game's frame rate; 15 s is slow enough to be a
    // pure background stress and fast enough to beat the game's own schedule.
    inline constexpr ULONGLONG kDefaultIntervalMs = 15000;

    // One-time, idempotent, lazy resolution of il2cpp_gc_collect. Retried each
    // call until il2cpp_offsets::module_base is set and the export body is
    // plaintext (the same fail-closed shape as gc_pause.h::resolve_gc_pause).
    inline std::atomic<bool> g_collect_resolved{false};
    inline void (*g_collect_fn)(int) = nullptr;
    inline ULONGLONG g_next_collect_ms = 0;
    inline std::atomic<unsigned long long> g_collect_count{0};

    // Read once (magic static): debug_gate caches the config-file/env read, so this
    // costs one atomic/relaxed load per frame, never a syscall on the hot path.
    inline bool enabled() {
        static const bool e = debug_gate("TA_GC_STRESS");
        return e;
    }

    inline void resolve_collect() {
        if (g_collect_resolved.load(std::memory_order_acquire)) return;
        if (!il2cpp_offsets::module_base) return;   // il2cpp_offsets::init() not run yet
        PVOID body = il2cpp_offsets::resolve_export_body(kGcCollectAlias);
        if (body && il2cpp_offsets::code_callable(body, /*decrypt_gate=*/true)) {
            g_collect_fn = reinterpret_cast<void (*)(int)>(body);
            g_collect_resolved.store(true, std::memory_order_release);
        }
    }

    // Called once per game-world tick from hk_game_world_do_world_tick (the Unity
    // main/update thread). One relaxed atomic load when disabled; when enabled,
    // resolves the collect export lazily and fires il2cpp_gc_collect(0) on the
    // kDefaultIntervalMs cadence, logging one bounded line per collection.
    inline void on_frame() {
        if (!enabled()) return;
        resolve_collect();
        if (!g_collect_fn) return;
        const ULONGLONG now = GetTickCount64();
        if (now < g_next_collect_ms) return;
        g_next_collect_ms = now + kDefaultIntervalMs;
        g_collect_fn(0);   // il2cpp_gc_collect(0): force a collection
        const unsigned long long n =
            g_collect_count.fetch_add(1, std::memory_order_relaxed) + 1;
        logger::info(std::format(
            "gc-stress: forced il2cpp_gc_collect(0) #{} (interval {} ms, tid={})",
            n, static_cast<unsigned long long>(kDefaultIntervalMs),
            static_cast<unsigned long>(GetCurrentThreadId())));
    }

} // namespace il2cpp::gc_stress
