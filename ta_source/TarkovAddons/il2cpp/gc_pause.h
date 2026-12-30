#pragma once
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <mutex>

#include "il2cpp_offsets.h"
#include "gc_hooks.h"
#include "../util/logger.h"
#include "../util/debug_gate.h"

// Scoped GC pause/resume for the Unity 6 GC race behind the recurring
// ACCESS_VIOLATION READ of 0x2001840D crash (NPCEyeLookBlendshapes /
// UnityWebSender reading a GC-collected object during load / NPC-spawn).
//
// WHAT THIS DOES
//
// Boehm (which Unity 6 IL2CPP uses) disables AUTOMATIC collection while
// GC_disable() is in force; allocation still succeeds, it just no longer
// triggers a collection. Pausing the GC around a bounded allocation burst --
// the item-db enumeration, the localization pass, the ESP's first-raid scene
// walks -- stops that burst from provoking a collection that frees a loading
// object the game still reads. Resume re-enables automatic collection. This is
// the SAME primitive BoehmGC.cpp itself uses around finalizers
// (GC_disable(); WaitForPendingFinalizers(); GC_enable();).
//
// This header resolves il2cpp_gc_disable / il2cpp_gc_enable the same way
// gc_hooks.h resolves il2cpp_gc_collect: through
// il2cpp_offsets::resolve_export_body against the build's obfuscated export
// aliases, then gates the call on il2cpp_offsets::code_callable (the .il2cpp
// cluster is ciphertext until the game's IL2CPP init decrypts it).
//
// GATE / FAIL-CLOSED
//
// Resolution is lazy and idempotent. Until BOTH bodies resolve AND decrypt,
// every guard is a no-op and every manual toggle reports unavailable: a pause
// whose matching resume can never run would leave the GC off for the session,
// so a guard only disables when it is certain it can re-enable.
//
// THREADS
//
// The guard is used on the game thread (scene walks, refresh_live_game_state),
// the item-db prewarm thread (localize_snapshot) and the render thread (the
// Raid Dashboard manual toggle). Boehm's GC_disable/GC_enable counter is
// atomic, so disable/enable from any thread is safe; resolution is serialised
// by one mutex so the two function pointers are never published half-written.

namespace il2cpp {

    // The gc_disable / gc_enable aliases and the shared anchor table live in
    // gc_hooks.h (the single GC header), alongside the collect / get_used_size /
    // get_heap_size resolution. They are reused here by unqualified name.

    // ---------------------------------------------------------------- state ---

    using gc_disable_t = void (*)(void);
    using gc_enable_t  = void (*)(void);

    inline gc_disable_t& gc_disable_fn_ref() { static gc_disable_t fn = nullptr; return fn; }
    inline gc_enable_t&  gc_enable_fn_ref()  { static gc_enable_t  fn = nullptr; return fn; }
    inline std::atomic<bool>& gc_pause_resolved() { static std::atomic<bool> r{false}; return r; }
    inline std::mutex& gc_pause_mutex() { static std::mutex m; return m; }

    // Manual-toggle state, separate from the RAII guards so the two never
    // double-decrement each other. Boehm's own counter reconciles the sum.
    inline std::atomic<bool>& gc_manual_paused() { static std::atomic<bool> p{false}; return p; }
    inline std::atomic<ULONGLONG>& gc_manual_toggle_ms() { static std::atomic<ULONGLONG> t{0}; return t; }

    // One-time, idempotent, thread-safe resolution. Retried each call until
    // il2cpp_offsets::module_base is set and the export bodies are plaintext;
    // the resolved flag is stored with release semantics so a later acquire
    // load publishes both function pointers together.
    inline void resolve_gc_pause() {
        if (gc_pause_resolved().load(std::memory_order_acquire)) return;
        std::lock_guard<std::mutex> lock(gc_pause_mutex());
        if (gc_pause_resolved().load(std::memory_order_relaxed)) return;
        if (!il2cpp_offsets::module_base) return;   // il2cpp_offsets::init() not run yet

        PVOID disable_body = il2cpp_offsets::resolve_export_body(kGcDisableAlias);
        PVOID enable_body  = il2cpp_offsets::resolve_export_body(kGcEnableAlias);
        if (disable_body && enable_body
            && il2cpp_offsets::code_callable(disable_body, /*decrypt_gate=*/true)
            && il2cpp_offsets::code_callable(enable_body, /*decrypt_gate=*/true)) {
            gc_disable_fn_ref() = reinterpret_cast<void (*)(void)>(disable_body);
            gc_enable_fn_ref()  = reinterpret_cast<void (*)(void)>(enable_body);
            gc_pause_resolved().store(true, std::memory_order_release);
        }
    }

    // True when a pause is actually possible (both bodies resolved + decrypted).
    inline bool gc_pause_resolvable() {
        resolve_gc_pause();
        return gc_disable_fn_ref() != nullptr && gc_enable_fn_ref() != nullptr;
    }

    // Whether the RAII guard may pause automatic GC. OFF by default, because GC
    // is no longer believed to be the crash cause (the guard was added for a GC
    // race that did not turn out to be the problem). Set TA_GC_PAUSE=1 before
    // launch to re-enable the scoped pauses. Cached after the first read so a
    // per-frame guard (scene_search) does not pay GetEnvironmentVariableA every
    // frame. The manual toggle (gc_manual_pause / gc_manual_resume) is a user
    // action and is NOT gated by this -- only the automatic scoped guard is.
    inline bool gc_pause_guard_enabled() {
        static const bool enabled = [] {
            const std::string v = config_get("TA_GC_PAUSE");
            return !v.empty() && v[0] == '1';
        }();
        return enabled;
    }

    // ------------------------------------------------------- manual controls --

    inline void gc_manual_pause() {
        resolve_gc_pause();
        if (!gc_disable_fn_ref()) return;
        if (gc_manual_paused().exchange(true, std::memory_order_acq_rel)) return; // already paused
        gc_disable_fn_ref()();
        gc_manual_toggle_ms().store(GetTickCount64(), std::memory_order_relaxed);
        logger::info(std::format("gc-pause: MANUAL pause requested (tid={})",
            static_cast<unsigned long>(GetCurrentThreadId())));
    }

    inline void gc_manual_resume() {
        resolve_gc_pause();
        if (!gc_enable_fn_ref()) return;
        if (!gc_manual_paused().exchange(false, std::memory_order_acq_rel)) return; // not paused
        gc_enable_fn_ref()();
        gc_manual_toggle_ms().store(GetTickCount64(), std::memory_order_relaxed);
        logger::info(std::format("gc-pause: MANUAL resume requested (tid={})",
            static_cast<unsigned long>(GetCurrentThreadId())));
    }

    inline bool gc_manual_is_paused() {
        return gc_manual_paused().load(std::memory_order_relaxed);
    }

    inline ULONGLONG gc_manual_toggle_at_ms() {
        return gc_manual_toggle_ms().load(std::memory_order_relaxed);
    }

    // -------------------------------------------------------- scoped guard ----

    // Default maximum a guard may stay paused before its destructor logs a WARN.
    // Namespace scope (not a class member) so it can be a default argument.
    inline constexpr ULONGLONG kDefaultGcPauseMaxMs = 30000;

    // Pauses automatic GC on construction and resumes it on destruction, so an
    // early return or a C++ exception still re-enables the GC. The pause is
    // therefore bounded by the guard's scope; a guard held beyond
    // `cap_ms` logs a WARN (observability only -- the resume is still the
    // destructor's, never a background thread). The pause itself is gated on
    // TA_GC_PAUSE=1 (default off): without it the guard is a no-op, because GC
    // is no longer believed to be the crash cause.
    class gc_pause_guard {
    public:
        explicit gc_pause_guard(const char* what = "gc-pause",
                                ULONGLONG cap_ms = kDefaultGcPauseMaxMs)
            : what_(what ? what : "gc-pause"), cap_ms_(cap_ms) {
            if (!gc_pause_guard_enabled()) return;   // default off: stay a no-op
            resolve_gc_pause();
            if (!gc_disable_fn_ref()) return;   // unresolved: stay a no-op
            t0_ = GetTickCount64();
            gc_disable_fn_ref()();
            paused_ = true;
            logger::debug("gc-pause: pause \"{}\" (tid={})", what_,
                static_cast<unsigned long>(GetCurrentThreadId()));
        }

        ~gc_pause_guard() {
            if (!paused_) return;
            gc_enable_fn_ref()();
            const ULONGLONG dt = GetTickCount64() - t0_;
            if (dt > cap_ms_)
                logger::warn(std::format("gc-pause: \"{}\" held {} ms (cap {} ms)",
                    what_, static_cast<unsigned long long>(dt),
                    static_cast<unsigned long long>(cap_ms_)));
            logger::debug("gc-pause: resume \"{}\" after {} ms (tid={})", what_,
                static_cast<unsigned long long>(dt),
                static_cast<unsigned long>(GetCurrentThreadId()));
        }

        gc_pause_guard(const gc_pause_guard&) = delete;
        gc_pause_guard& operator=(const gc_pause_guard&) = delete;
        gc_pause_guard(gc_pause_guard&&) = delete;
        gc_pause_guard& operator=(gc_pause_guard&&) = delete;

        bool paused() const { return paused_; }

    private:
        const char* what_;
        ULONGLONG cap_ms_;
        bool paused_ = false;
        ULONGLONG t0_ = 0;
    };

} // namespace il2cpp
