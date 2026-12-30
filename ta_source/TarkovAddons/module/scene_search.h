#pragma once

#include <cstddef>
#include <vector>

#include "../il2cpp/unity.h"
#include "../il2cpp/gc_pause.h"
#include "game_state.h"

// ONE SCENE SEARCH PER (type, include_inactive) PER INTERVAL, SHARED BY EVERY CONSUMER.
//
// FindObjectsOfType is atomic and scene-wide: it cannot be chunked across frames, and its cost
// scales with the map rather than with how many objects of the type it finds. Measured
// 2026-11-04 in final_3.4_trace -- the SAME LootableContainer walk, run twice on two
// independent clocks:
//
//     esp_scan::container_find_objects    10 calls   108.4 ms mean
//     chams::container_find_objects       63 calls   128.5 ms mean   995.1 ms peak
//
// This header makes the walk common and leaves the per-object policy with the caller. The view
// is a plain list of component pointers; what to do with it -- ghost filter, registry, labels,
// painting, unlocking -- stays exactly where it was.
//
// The invariants that are NOT obvious:
//
//  * GAME THREAD ONLY. Both real consumers run from gameworld_update. The cached pointers are
//    unrooted managed objects, the same thing the registries already cache, so the render
//    thread must keep reading its own copy and never call this.
//
//  * The returned reference is valid until the next find_objects() for ANY type -- a refresh
//    replaces a vector in place and a first-time type appends to the entry list. Copy what you
//    need into a caller-owned container, which is what both consumers already do.
//
//  * Element pointers are NOT rooted and are NOT validated here. A consumer that keeps them
//    past the call owns the liveness check at the use site, as before -- see
//    eft_api::is_il2cpp_object_likely_valid and unity::is_unity_object_alive.
//
//  * Invalidation is the WORLD EPOCH, not a reset call. game_state bumps it on a real raid
//    transition and at the start of a transit handover, so a cached list cannot survive a
//    world swap and there is no hook a module can forget to call.
//
//  * max_age_ms == 0 means "search now". A caller that must not reuse anything (a button press,
//    or an empty registry that wants a streaming retry) passes 0 and gets a real search, which
//    also refreshes the entry for every other consumer.
//
//  * Coalescing is a freshness trade and it is the CALLER's to make: a consumer asking with
//    max_age I can be handed data up to I old. Chams therefore asks on every paint tick and
//    rebuilds only when `generation` changes, which keeps its data at the search cadence
//    instead of at twice its own.

namespace scene_search
{

struct view
{
    const std::vector<Il2CppObject*>& objects;
    // Bumped by every real search. 0 means "there was no search to speak of" (a null type).
    // Consumers that hold derived state compare it: same generation means the list is the one
    // they already processed, so the filter/registry walk can be skipped entirely.
    unsigned long long generation = 0;
    // True when THIS call ran the search, i.e. the cache was empty, stale, or forced.
    bool searched = false;
};

namespace detail
{

struct entry
{
    Il2CppObject* type = nullptr;
    bool include_inactive = false;
    ULONGLONG search_ms = 0;
    unsigned long long epoch = 0;
    unsigned long long generation = 0;
    std::vector<Il2CppObject*> objects;
};

// Function-local statics rather than namespace-scope `inline` variables so there is exactly
// one instance per process regardless of how many TUs include this header.
inline std::vector<entry>& entries() {
    static std::vector<entry> list;
    return list;
}

inline std::vector<Il2CppObject*>& empty_list() {
    static std::vector<Il2CppObject*> empty;
    return empty;
}

inline unsigned long long next_generation() {
    static unsigned long long value = 0;
    return ++value;
}

inline void run_search(entry& slot, const ULONGLONG now, const unsigned long long epoch) {
    TA_ZONE_N("scene_search::find_objects_of_type");
    // FindObjectsOfType allocates an Object[] scene-wide in one burst; pause
    // automatic GC around it so the walk cannot trigger a collection that frees
    // a still-referenced loading object (the -1 klass / NPC-spawn crash).
    il2cpp::gc_pause_guard gc_hold("scene search");
    size_t found = 0;
    Il2CppObject** objects = unity::find_objects_of_type(slot.type, &found, slot.include_inactive);
    slot.objects.clear();
    if (objects && found != 0)
        slot.objects.assign(objects, objects + found);
    slot.search_ms = now;
    slot.epoch = epoch;
    slot.generation = next_generation();
}

} // namespace detail

// WHEN A SCENE LIST THAT SETTLES DURING LOAD STOPS BEING RE-WALKED ON A TIMER.
//
// LootableContainer is the one shared type whose membership is not fixed at world start: the
// loot spawner rolls containers in the opening seconds and the game calls Init() on them over
// roughly the next two minutes (EspModule's container-discovery note). After that the set is
// stable -- the 2026-11-04 factory raid holds at ~110 placed containers from minute 3 to the
// end -- but a re-walk still costs the same ~52 ms whether or not anything changed, because
// FindObjectsOfType is atomic and scene-wide. That is one dropped frame every time the timer
// fires, so the timer is what changes.
//
// The freshness bound is graded by RAID AGE, counted from the consumer's own first discovery:
//
//   * inside the consumer's ramp the fast retry applies (3.5 s in both) -- unchanged;
//   * until kSettleWindowMs the consumer's steady bound applies (60 s) -- unchanged, and it
//     covers the two-minute init window the game documentation and the code both describe;
//   * after that a re-walk runs only every kSettledRefreshMs, which still catches a container
//     that appears absurdly late while removing four of every five hitches.
//
// A forced search (max_age_ms == 0) ignores all of it, as it always did: a manual refresh and
// an empty registry both still walk now.
inline constexpr ULONGLONG kSettleWindowMs = 180000;
inline constexpr ULONGLONG kSettledRefreshMs = 300000;

// The freshness bound a settling consumer should ask for at `raid_age_ms`. Never shorter than
// the caller's own steady bound, so a consumer with a slower clock is not sped up by this.
inline ULONGLONG settling_max_age_ms(const ULONGLONG raid_age_ms, const ULONGLONG steady_ms) {
    if (raid_age_ms < kSettleWindowMs)
        return steady_ms;
    return steady_ms > kSettledRefreshMs ? steady_ms : kSettledRefreshMs;
}

// Looks the type up in the cache and either answers from it or runs one search. `type` is the
// System.Type object the caller already resolved; pointer identity is the key, and the same
// class resolved through two different images yields the same object (il2cpp_type_get_object
// caches one RuntimeType per Il2CppType).
inline view find_objects(Il2CppObject* type, const bool include_inactive, const ULONGLONG now,
    const ULONGLONG max_age_ms)
{
    if (!type)
        return {detail::empty_list(), 0, false};

    const unsigned long long epoch = game_state::world_epoch.load(std::memory_order_relaxed);
    std::vector<detail::entry>& list = detail::entries();

    for (detail::entry& slot : list)
    {
        if (slot.type != type || slot.include_inactive != include_inactive)
            continue;
        // generation != 0 is "this slot has been searched at least once". A different epoch is
        // a different world, and max_age_ms 0 makes the age test fail by construction.
        if (slot.generation != 0 && slot.epoch == epoch && now - slot.search_ms < max_age_ms)
            return {slot.objects, slot.generation, false};
        detail::run_search(slot, now, epoch);
        return {slot.objects, slot.generation, true};
    }

    // One slot per (type, flag) ever asked for. Real consumers ask for a handful of types, so a
    // linear scan over a list that stays this short beats any map and cannot rehash mid-frame.
    list.push_back(detail::entry{type, include_inactive});
    detail::run_search(list.back(), now, epoch);
    return {list.back().objects, list.back().generation, true};
}

} // namespace scene_search
