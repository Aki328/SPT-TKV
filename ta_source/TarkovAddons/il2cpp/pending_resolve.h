#pragma once
// Pending-resolve registry: the deferred half of the "observe, never force"
// Class::Init discipline.
//
// WHY THIS EXISTS
// ---------------
// Class::Init (0x5DB4F0) populates a class's method/field/interface/static
// tables and publishes `initialized` (0x135 bit 1) LAST, after a full memory
// barrier. Forcing it from the mod during boot -- while the game's own
// two-stage BE decrypt / MetadataCache::Initialize is still building the class
// tables -- is the corruption source (the 0xD000000X klass-slot clobber). The
// fix is to OBSERVE instead: a boot-time module that wants "resolve method X
// on class C, then install hook F" no longer resolves immediately against a
// half-built class. It registers the work here, keyed on C, and the Class::Init
// listener (il2cpp/class_init_observe.h) runs it the moment the game finishes
// initializing C.
//
// This header carries ONLY the registry. The listener that drains it lives in
// class_init_observe.h so the registry stays free of safetyhook and
// il2cpp_offsets includes (callers that only queue work -- the deferred hook
// helpers in il2utils.h -- should not have to pull the hook machinery in).
//
// BOOT-ONLY. Pending work is queued during the one-shot boot init
// (ModuleManager::init / always_on::init / common_hooks::init) and drained as
// the game initializes each class. After boot the table is normally empty, so
// the listener and the il2cpp_class_initialized flush both short-circuit on one
// relaxed atomic load.
#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <type_traits>
#include <utility>
#include <vector>

struct Il2CppClass;

namespace il2cpp {

    // Coarse "is any work pending" hint. Read relaxed on the hot path (listener,
    // il2cpp_class_initialized); incremented after a queue and decremented after
    // an erase, so a zero read means "nothing to do" and a nonzero read at most
    // costs one lock + sweep that finds nothing.
    inline std::atomic<size_t>& pending_resolve_count() {
        static std::atomic<size_t> count{0};
        return count;
    }

    inline std::mutex& pending_resolve_mutex() {
        static std::mutex m;
        return m;
    }

    struct PendingResolve {
        const Il2CppClass* klass;
        std::function<void()> run;
    };

    inline std::vector<PendingResolve>& pending_resolve_list() {
        static std::vector<PendingResolve> list;
        return list;
    }

    // Queue `run` to execute once `klass` is initialized. No "already
    // initialized?" check here: the deferred helpers in il2utils.h decide that
    // (they run immediately when the class is already ready, and only reach this
    // when it is not). The callback runs once and is then dropped.
    inline void register_pending_resolve(const Il2CppClass* klass, std::function<void()> run) {
        if (!klass || !run) return;
        {
            std::lock_guard<std::mutex> lock(pending_resolve_mutex());
            pending_resolve_list().push_back(PendingResolve{klass, std::move(run)});
        }
        pending_resolve_count().fetch_add(1, std::memory_order_release);
    }

    // Run (and clear) every pending callback whose class is `klass`. Callbacks
    // run AFTER the registry lock is released, so a callback that itself queues
    // more work (or resolves a method, which re-enters il2cpp_class_initialized
    // and thus this function) cannot deadlock. Safe to call re-entrantly: a
    // second flush for the same class finds the entries already erased.
    inline void flush_pending_resolve(const Il2CppClass* klass) {
        if (!klass) return;
        if (pending_resolve_count().load(std::memory_order_acquire) == 0) return;

        std::vector<std::function<void()>> ready;
        {
            std::lock_guard<std::mutex> lock(pending_resolve_mutex());
            auto& list = pending_resolve_list();
            for (auto it = list.begin(); it != list.end();) {
                if (it->klass == klass) {
                    ready.push_back(std::move(it->run));
                    it = list.erase(it);
                } else {
                    ++it;
                }
            }
        }

        if (!ready.empty()) {
            pending_resolve_count().fetch_sub(ready.size(), std::memory_order_release);
            for (auto& run : ready)
                run();
        }
    }

    // ----------------------------------------------------- deferred destruction
    //
    // A game-thread path that would otherwise free a large number of nodes (the
    // il2utils metadata memos' up-to-~1M unordered_map nodes, freed at every
    // raid/transit boundary) swaps the container out to a heap holder under the
    // container's own lock in O(1), then hands the holder here. The class-init
    // consumer thread (class_init_observe.h) drains this list and drops the
    // holders, so the O(n) node destructor runs OFF the game thread.
    //
    // The live container is empty the instant its swap returns, so any lookup that
    // takes the container's lock afterwards sees a miss and re-resolves -- a freed
    // inflated-generic class's stale memo entry can never be returned (the case-16
    // fix is unchanged). This header needs no knowledge of the memo map types: the
    // holder erases them behind a virtual destructor.
    struct DeferredDestroy {
        virtual ~DeferredDestroy() = default;
    };
    template <typename T>
    struct DeferredDestroyOf : DeferredDestroy {
        explicit DeferredDestroyOf(T&& o) : obj(std::move(o)) {}
        T obj;
    };

    inline std::mutex& deferred_destroy_mutex() {
        static std::mutex m;
        return m;
    }
    inline std::vector<std::shared_ptr<DeferredDestroy>>& deferred_destroy_list() {
        static std::vector<std::shared_ptr<DeferredDestroy>> list;
        return list;
    }

    // Publish `obj` for off-thread destruction. noexcept: if the tiny holder
    // allocation or the list push throws (bad_alloc), RAII destroys `obj` in place
    // during unwind -- correctness is unchanged because the caller already swapped
    // its live container empty, so only the LOCATION of the free degrades in that
    // corner. The static_assert turns a forgotten std::move (which would otherwise
    // silently COPY the container) into a compile error.
    template <typename T>
    void defer_destroy(T&& obj) noexcept {
        static_assert(std::is_rvalue_reference_v<T&&>,
            "defer_destroy takes ownership; pass std::move(obj)");
        try {
            auto holder = std::make_shared<DeferredDestroyOf<std::decay_t<T>>>(
                std::move(obj));
            std::lock_guard<std::mutex> lock(deferred_destroy_mutex());
            deferred_destroy_list().push_back(std::move(holder));
        } catch (...) {
            // The holder (or the still-intact `obj` back at the caller, when the
            // holder allocation itself failed) is destroyed in place by RAII.
        }
    }

    // Drain and destroy everything the game thread has handed over. Runs on the
    // class-init consumer thread (class_init_observe.h). noexcept: the container
    // destructors are noexcept.
    inline void drain_deferred_destroy() noexcept {
        std::vector<std::shared_ptr<DeferredDestroy>> ready;
        {
            std::lock_guard<std::mutex> lock(deferred_destroy_mutex());
            if (deferred_destroy_list().empty()) return;
            ready.swap(deferred_destroy_list());
        }
        // `ready` destructs here, on the consumer thread.
    }

} // namespace il2cpp
