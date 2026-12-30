#pragma once
#include "libil2cpp/il2cpp-api-types.h"
#include "../module/action_ring.h"  // action_ring::record -- object collect/use breadcrumbs
#include <atomic>    // std::atomic<Il2CppGCHandle> (atomic_weak_link below)
#include <utility>   // std::move (the move ctors/assigns below; keeps this header self-contained)

// Manual-mapped DLL pinning. The mod's .data/.bss is NOT part of the Unity 6
// IL2CPP GC root set, so any managed Il2CppObject* a global/static holds can be
// collected out from under us (the -1 klass poison that is_live_object exists
// to detect). A GC handle (il2cpp_gchandle_new) registers the object in the
// runtime's own handle table, which IS a root, so the collector keeps it alive
// -- and, pinned, keeps it at a fixed address -- for as long as we hold it.
//
// This header is deliberately a LEAF: it includes only il2cpp-api-types.h, so
// game_state.h and other leaf headers can own a gchandle_owner without dragging
// il2cpp_offsets.h (and its windows.h/logger/scan/config payload) into every TU.
// The three entry points are function-local statics written once by
// il2cpp_offsets::init() after it resolves the obfuscated exports; before that,
// or on a profile that predates the GC-handle exports, they stay null and the
// owner degrades to a raw pointer (no pin) -- exactly the previous behaviour.

namespace il2cpp {
    using gchandle_new_t        = Il2CppGCHandle (*)(Il2CppObject*, bool);
    using gchandle_get_target_t = Il2CppObject* (*)(Il2CppGCHandle);
    using gchandle_free_t       = void (*)(Il2CppGCHandle);

    inline gchandle_new_t& gchandle_new_fn() {
        static gchandle_new_t fn = nullptr;
        return fn;
    }
    inline gchandle_get_target_t& gchandle_get_target_fn() {
        static gchandle_get_target_t fn = nullptr;
        return fn;
    }
    inline gchandle_free_t& gchandle_free_fn() {
        static gchandle_free_t fn = nullptr;
        return fn;
    }

    // Pin an object with a strong (pinned) GC handle: keeps it alive and at a
    // fixed address. Returns null when the object is null or the runtime has not
    // resolved the GC-handle API (older profile).
    inline Il2CppGCHandle gchandle_new(Il2CppObject* obj, bool pinned = true) {
        if (!obj || !gchandle_new_fn()) return static_cast<Il2CppGCHandle>(nullptr);
        return gchandle_new_fn()(obj, pinned);
    }
    inline Il2CppObject* gchandle_get_target(Il2CppGCHandle handle) {
        if (!handle || !gchandle_get_target_fn()) return nullptr;
        return gchandle_get_target_fn()(handle);
    }
    inline void gchandle_free(Il2CppGCHandle handle) {
        if (!handle || !gchandle_free_fn()) return;
        gchandle_free_fn()(handle);
    }

    // RAII owner of one pinned object. Acquisition pins; release/replacement
    // frees the handle. Because a pinned handle both roots the object and keeps
    // it at a fixed address, `get()` (and the implicit pointer conversion) is a
    // plain load of the cached pointer -- no per-read get_target lock -- which is
    // what makes it safe on per-frame paths.
    class gchandle_owner {
    public:
        gchandle_owner() = default;
        ~gchandle_owner() { release(); }
        gchandle_owner(const gchandle_owner&) = delete;
        gchandle_owner& operator=(const gchandle_owner&) = delete;
        gchandle_owner(gchandle_owner&& other) noexcept
            : ptr_(other.ptr_), handle_(other.handle_) {
            other.ptr_ = nullptr;
            other.handle_ = nullptr;
        }
        gchandle_owner& operator=(gchandle_owner&& other) noexcept {
            if (this != &other) {
                release();
                ptr_ = other.ptr_;
                handle_ = other.handle_;
                other.ptr_ = nullptr;
                other.handle_ = nullptr;
            }
            return *this;
        }

        // Re-pin to a new object; frees any previous handle. `= nullptr` releases.
        gchandle_owner& operator=(Il2CppObject* obj) {
            acquire(obj);
            return *this;
        }

        void acquire(Il2CppObject* obj, bool pinned = true) {
            if (obj == ptr_) return;   // already owning this object -- no re-pin churn
            release();
            ptr_ = obj;
            if (obj) {
                handle_ = gchandle_new(obj, pinned);
                action_ring::record("gch.acquire", reinterpret_cast<uintptr_t>(obj),
                                    pinned ? 1u : 0u);
            }
        }

        void release() {
            if (handle_) {
                action_ring::record("gch.release", reinterpret_cast<uintptr_t>(ptr_), 0u);
                gchandle_free(handle_);
            }
            handle_ = nullptr;
            ptr_ = nullptr;
        }

        // The live target, or nullptr. Stable for the owner's lifetime when pinned.
        Il2CppObject* get() const { return ptr_; }
        operator Il2CppObject*() const { return ptr_; }

    private:
        Il2CppObject* ptr_ = nullptr;
        Il2CppGCHandle handle_ = nullptr;
    };

    // ---- weak links (non-owning) -----------------------------------------------
    //
    // A weak link registers the object in the GC's OWN disappearing-link table,
    // which the collector clears when the object dies. get() therefore returns the
    // GC's authoritative "still alive?" answer -- no klass-poison read, and no race
    // with a recycled address -- where the pinned owner above returns its cached
    // pointer and only ever frees it. It does NOT keep the object alive: that is
    // the point. The cached raid-scoped objects (FPS/optic cameras, AbstractGame)
    // are game-owned and must be re-acquired when the GC collects them, not pinned.
    //
    // The runtime entry point is il2cpp_gchandle_new_weakref(obj, track_resurrection),
    // the weak sibling of il2cpp_gchandle_new; get_target/free are the same entries
    // the pinned owner uses. track_resurrection is always false here: the mod only
    // needs the "collected?" signal, and a resurrection-tracking weak link would keep
    // finalised objects reachable one cycle longer than necessary.
    //
    // Like gchandle_owner, this stays a leaf: before the runtime resolves the export,
    // or on a profile that predates it, weak_link_new_fn() is null and the owner
    // degrades to a raw pointer (no tracking). get() then returns the cached pointer
    // unchanged and gc_tracked() is false, so the caller re-applies its existing
    // is_live_object read -- exactly the previous behaviour.
    using weak_link_new_t = Il2CppGCHandle (*)(Il2CppObject*, bool);

    inline weak_link_new_t& weak_link_new_fn() {
        static weak_link_new_t fn = nullptr;
        return fn;
    }

    inline Il2CppGCHandle weak_link_new(Il2CppObject* obj, bool track_resurrection = false) {
        if (!obj || !weak_link_new_fn()) return static_cast<Il2CppGCHandle>(nullptr);
        return weak_link_new_fn()(obj, track_resurrection);
    }

    // RAII owner of one weakly-linked object. Acquisition registers the weak link;
    // release/replacement frees it. get() reads the weak link (a brief get_target
    // lock) rather than a cached pointer, so it is the authoritative liveness signal,
    // not a fast per-frame read -- use it on re-acquire/cold paths, not in the
    // per-point projection hot loop.
    class weak_link {
    public:
        weak_link() = default;
        ~weak_link() { release(); }
        weak_link(const weak_link&) = delete;
        weak_link& operator=(const weak_link&) = delete;
        weak_link(weak_link&& other) noexcept
            : ptr_(other.ptr_), handle_(other.handle_) {
            other.ptr_ = nullptr;
            other.handle_ = nullptr;
        }
        weak_link& operator=(weak_link&& other) noexcept {
            if (this != &other) {
                release();
                ptr_ = other.ptr_;
                handle_ = other.handle_;
                other.ptr_ = nullptr;
                other.handle_ = nullptr;
            }
            return *this;
        }

        // Track a (possibly new) object; frees any previous weak link. `= nullptr`
        // releases. Assigning the SAME live target is a no-op (no handle churn).
        weak_link& operator=(Il2CppObject* obj) {
            acquire(obj);
            return *this;
        }

        void acquire(Il2CppObject* obj) {
            if (obj == get()) return;   // already tracking this live object -- no churn
            release();
            ptr_ = obj;
            if (obj) handle_ = weak_link_new(obj, /*track_resurrection=*/false);
        }

        void release() {
            if (handle_) gchandle_free(handle_);
            handle_ = nullptr;
            ptr_ = nullptr;
        }

        // The live target, or nullptr once collected. When gc_tracked() is false
        // (older profile / unresolved export) this is the raw cached pointer and is
        // NOT a liveness answer -- the caller re-applies is_live_object.
        Il2CppObject* get() const {
            if (handle_) return gchandle_get_target(handle_);
            return ptr_;
        }

        // True when get() is the GC's own authoritative weak-link answer.
        bool gc_tracked() const { return handle_ != nullptr; }

        operator Il2CppObject*() const { return get(); }

    private:
        Il2CppObject* ptr_ = nullptr;
        Il2CppGCHandle handle_ = nullptr;
    };

    // ---- weak object handle (oracle + pin) ----------------------------------
    //
    // The single owner for a cached managed object that is held across a GC
    // opportunity and later WRITTEN through. It bundles the two pieces the shot
    // path hand-rolls in AimbotModule::live_local_player():
    //
    //   * a weak_link -- the GC's own disappearing link, the authoritative
    //     "is THIS object still alive?" answer. live() returns null once the
    //     tracked object is collected, even if its address was recycled, which
    //     is exactly the case the klass heuristics (is_live_object /
    //     is_il2cpp_object_likely_valid) cannot tell from a live object.
    //   * a gchandle_owner -- the strong pin that keeps the object alive (and
    //     at a fixed address) for the duration of the write.
    //
    // The two must be used TOGETHER: a weak link proves "alive now" but does
    // not keep the object alive, so a check-then-write with only the weak link
    // is a TOCTOU -- the collector can free the object between the check and
    // the store. pin() upgrades the oracle to a pin for the write.
    //
    // Like weak_link, this stays a leaf: before the runtime resolves the exports,
    // or on a profile that predates them, link_ is untracked and pin() returns
    // the raw cached pointer (no pin) -- the caller keeps its existing
    // is_live_object re-acquire, exactly the previous behaviour. A pin is only
    // taken when the weak link is authoritative, because pinning an
    // already-collected raw pointer would register a handle to freed memory.
    //
    // The weak link's get() takes a brief handle-table lock, so live()/pin()
    // belong on re-acquire/cold paths, not a per-point projection hot loop.
    //
    // operator-> is deliberately NOT provided: `h->member` does not route through
    // the implicit conversion (MSVC C2819), and forcing `h.live()->member` makes
    // the "collected -> null" case explicit at each deref site instead of a silent
    // null dereference. The implicit operator Il2CppObject*() below covers the
    // common cases (function arguments, comparisons, boolean tests).
    class weak_object_handle {
    public:
        weak_object_handle() = default;
        ~weak_object_handle() { reset(); }
        weak_object_handle(const weak_object_handle&) = delete;
        weak_object_handle& operator=(const weak_object_handle&) = delete;
        weak_object_handle(weak_object_handle&& other) noexcept
            : link_(std::move(other.link_)), pin_(std::move(other.pin_)) {}
        weak_object_handle& operator=(weak_object_handle&& other) noexcept {
            if (this != &other) {
                reset();
                link_ = std::move(other.link_);
                pin_ = std::move(other.pin_);
            }
            return *this;
        }

        // Attach a freshly obtained object as the weak oracle. No pin yet; the
        // weak link must be created while the object is still alive, so this is
        // called at obtain time, not retrofitted onto a stale pointer.
        void attach(Il2CppObject* obj) {
            action_ring::record("weak.attach", reinterpret_cast<uintptr_t>(obj), 0u);
            link_ = obj;
        }

        // The authoritative live target, or nullptr once collected. Untracked
        // (older profile) this is the raw cached pointer, NOT a liveness answer.
        Il2CppObject* live() const { return link_.get(); }

        // True when live() is the GC's own authoritative weak-link answer.
        bool gc_tracked() const { return link_.gc_tracked(); }

        // The object safe to write through, or nullptr when the weak link says
        // collected. Pins the live target (kept until the target changes or
        // reset()) so the collector cannot free it mid-write. On the untracked
        // degrade path it returns the raw pointer and the caller re-applies its
        // is_live_object gate -- no pin is taken on an unproven pointer.
        Il2CppObject* pin() {
            Il2CppObject* obj = link_.get();
            if (!obj) {
                action_ring::record("weak.pin", 0u, 0u);   // collected -- nothing to pin
                pin_.release();
                return nullptr;
            }
            action_ring::record("weak.pin", reinterpret_cast<uintptr_t>(obj), 0u);
            if (link_.gc_tracked()) {
                pin_.acquire(obj);   // authoritative live -> safe to pin
                return pin_.get();
            }
            return obj;              // untracked degrade: raw pointer, caller gates
        }

        void reset() {
            link_.release();
            pin_.release();
        }

        operator Il2CppObject*() const { return live(); }

    private:
        weak_link link_;
        gchandle_owner pin_;
    };

    // ---- thread-safe weak cache (game-thread publish / render-thread read) ----
    //
    // A lock-free cache for one Il2CppObject* that is written on the game thread
    // and read (and dereferenced) on the render thread. It holds the weak-link
    // HANDLE, not the object pointer: store() registers il2cpp_gchandle_new_weakref
    // and atomically swaps the handle in (freeing the replaced one), and load()
    // asks il2cpp_gchandle_get_target -- the GC's own "is THIS object still
    // alive?" answer -- which returns null once the tracked object is collected.
    // A recycled address therefore reads back as null, not as a live-looking
    // object, which is the one case the klass heuristics (is_live_object) cannot
    // tell from a genuine object.
    //
    // The handle table is lock-protected inside the runtime, so store/load/free
    // are safe across the game/render thread boundary with only the atomic
    // exchange guarding the handle word. load() is one atomic load plus one
    // get_target (a brief handle-table lock) -- no allocation, no mod-side lock.
    //
    // POD/leaf: no base, no heap, no per-read allocation. Like weak_link it
    // degrades to a raw cached pointer when the weakref export is unresolved
    // (older profile): store() then keeps the raw pointer and load() returns it
    // unchanged, so the caller's existing is_live_object re-acquire still governs
    // -- exactly the previous behaviour.
    class atomic_weak_link {
    public:
        atomic_weak_link() = default;
        ~atomic_weak_link() { reset(); }
        atomic_weak_link(const atomic_weak_link&) = delete;
        atomic_weak_link& operator=(const atomic_weak_link&) = delete;

        // Publish (or clear) the tracked object. `= nullptr` releases the weak
        // link. Storing the SAME live target is a no-op (no handle churn) -- the
        // same short-circuit weak_link::acquire uses, and the reason the
        // per-frame writers (g_live_* / main_player_) do not re-register a
        // handle every frame.
        void store(Il2CppObject* obj, std::memory_order order = std::memory_order_release) {
            if (obj && obj == load(std::memory_order_relaxed)) return;   // already tracking it
            Il2CppGCHandle next = nullptr;
            if (obj) {
                if (weak_link_new_fn())
                    next = weak_link_new(obj, /*track_resurrection=*/false);
                else
                    next = static_cast<Il2CppGCHandle>(obj);   // degrade: raw pointer
            }
            Il2CppGCHandle prev = handle_.exchange(next, order);
            if (prev && weak_link_new_fn())
                gchandle_free(prev);
        }

        // The live target, or nullptr once collected (tracked) or never stored.
        // On the degrade path this is the raw cached pointer and is NOT a
        // liveness answer -- the caller keeps its is_live_object re-acquire.
        Il2CppObject* load(std::memory_order order = std::memory_order_acquire) const {
            Il2CppGCHandle h = handle_.load(order);
            if (!h) return nullptr;
            if (!weak_link_new_fn())
                return static_cast<Il2CppObject*>(h);   // degrade: raw pointer
            return gchandle_get_target(h);
        }

        // Drop the tracked object and free its handle.
        void reset(std::memory_order order = std::memory_order_release) {
            Il2CppGCHandle prev = handle_.exchange(nullptr, order);
            if (prev && weak_link_new_fn())
                gchandle_free(prev);
        }

        // True when load() is the GC's own authoritative weak-link answer.
        bool gc_tracked() const {
            return weak_link_new_fn() != nullptr
                && handle_.load(std::memory_order_relaxed) != nullptr;
        }

    private:
        std::atomic<Il2CppGCHandle> handle_{nullptr};
    };
} // namespace il2cpp
