#pragma once
#include "../il2cpp/gchandle.h"
#include "eft_memory.h"

namespace eft_api {

// ---- weak GC-handle cache for a per-world managed object -------------------
//
// The liveness audit found the mod's per-world object caches (`core_`,
// `weather_debug_`, `cached_spawner_`) hold a raw Il2CppObject* that the manual-
// mapped .data/.bss does NOT root, so the GC can collect the object and recycle
// its address out from under a later field write. `is_live_object` cannot catch
// this: a recycled object is itself a live object (see eft_memory.h).
//
// This holder wraps the cached pointer in an il2cpp::weak_link -- the GC's own
// disappearing-link table -- so get_or_resolve() is the GC's authoritative
// "still alive?" answer, not a klass-poison read. When the link comes back null
// (collected), the holder re-runs the caller's resolver (the same observe-only
// resolver that produced the object in the first place) and re-links, so a
// write can never proceed through a stale pointer.
//
// ResolveFn is `Il2CppObject*()`: null means "not available yet", and the next
// call retries. It is only invoked on the cold path (first call, collection, or
// an explicit reset() on a world boundary) -- the hot path is one get_target
// lock on the weak link.
//
// Unlike gchandle_owner (pinning), a weak link does NOT keep the object alive:
// these objects are game-owned and must be re-acquired when collected, not
// pinned past their lifetime.
template <typename ResolveFn>
class weak_object_cache {
  public:
    weak_object_cache() = default;
    explicit weak_object_cache(ResolveFn resolve) : resolve_(resolve) {}

    weak_object_cache(const weak_object_cache&) = delete;
    weak_object_cache& operator=(const weak_object_cache&) = delete;

    void set_resolver(ResolveFn resolve) { resolve_ = resolve; }

    // Clear on world reset (raid start/end/transit): forgets the weak link so the
    // next get_or_resolve() re-resolves against the new world.
    void reset() { link_.release(); }

    // The live object, re-resolving (and re-linking) when the GC collected it.
    // Returns nullptr only when the resolver also comes back empty. The weak
    // link's get() is the GC's authoritative answer when gc_tracked(); on an
    // older profile / unresolved export it degrades to the raw pointer and the
    // existing is_live_object read is re-applied instead.
    Il2CppObject* get_or_resolve() {
        if (Il2CppObject* live = link_.get()) {
            if (link_.gc_tracked() || is_live_object(live))
                return live;
        }
        Il2CppObject* fresh = resolve_ ? resolve_() : nullptr;
        if (fresh)
            link_.acquire(fresh);
        return fresh;
    }

  private:
    il2cpp::weak_link link_;
    ResolveFn resolve_{};
};

} // namespace eft_api
