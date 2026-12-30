#pragma once
//
// playable_bounds -- is a world position somewhere a player could legitimately
// reach?
//
// WHY THIS EXISTS. The honeypot investigation (tools/handoff_honeypot_loot_oob.md)
// established that the pick-up validation is POSITIONAL: there is no per-item
// honeypot flag, so the only client signal is where the item is. Two shapes were
// tried and both are wrong:
//
//   * "is there ground below" -- a loose item is a rigidbody. One placed over a
//     void falls; one still there is resting on something. True of ordinary
//     shelf loot and of a honeypot on out-of-bounds terrain alike.
//   * "can the player see it" -- a line-of-sight cast from the player's CURRENT
//     position is a fact about the player, not the item. It flips as they walk,
//     so it cannot label an item.
//
// Both also carried a signed-LayerMask sentinel (`static int mask = -1`, guarded
// `mask < 0`). The resolved masks have bit 31 set, so they are negative as int32
// and the guard rejected every real mask: build 6AF5EC5E scanned 399,432 items
// over three raids and cast ZERO rays. Masks here are latched with a separate
// bool, never with a sign test.
//
// THE TWO SIGNALS, both static per raid and player-independent:
//
//   outside map bounds -- the position lies outside GlobalColliderBoundsZone's
//     BoxCollider, the box that bounds the map's colliders. This is the "noclip
//     teleport blocks / bounces the player" case.
//   inside geometry -- the position is INSIDE solid loot-obstruction geometry,
//     so no player can stand or reach there. This is the "buried in a wall to
//     catch a reach cheat" case, and it is NOT covered by the bounds box: an
//     item buried in a wall is still well inside the map.
//
// WHY NOT BorderZone. The first revision used EFT.Interactive.BorderZone over
// GameWorld.BorderZones. Measured in raid 2026-11-13: that field is NULL on Labs
// (14 arming attempts, all `zones=0`, zero probes across 12 raids). BorderZone is
// the "walked off the outdoor map edge" trigger; Labs is a sealed indoor map with
// no edge to walk off. GlobalColliderBoundsZone exists per scene regardless.
//
// THE INSIDE TEST, and why it is exact equality. Unity's Collider.ClosestPoint
// returns the INPUT POINT ITSELF when that point is inside the collider, and a
// computed surface point otherwise. The first revision used a 1 cm distance
// threshold instead, which cannot separate "resting on a surface" from "buried
// in it" -- it logged 118,992 hits over 243 ordinary templates. Bit-exact
// equality is the documented discriminator, not a tuned epsilon.
//
// THREADING. Game thread only, like the ESP caches: build()/reset() from
// gameworld_update / clear_runtime_cache, unreachable() from the loot scan.

#include "../il2cpp/Il2CppObjectInstance.h"
#include "eft_api.h"
#include "scene_search.h"

#include <string>

namespace playable_bounds {

namespace detail {

    // Successes only, like every other metadata memo in the tree: a miss can be
    // "the image is not up yet", and freezing it would disable the probe for the
    // rest of the process.
    inline const Il2CppClass* bounds_zone_class() {
        static const Il2CppClass* cached = nullptr;
        if (cached) return cached;
        cached = il2utils::resolve_class(il2utils::resolve_image("Assembly-CSharp.dll"),
                                         "", "GlobalColliderBoundsZone");
        return cached;
    }

    inline const Il2CppClass* physics_class() {
        static const Il2CppClass* cached = nullptr;
        if (cached) return cached;
        cached = il2utils::resolve_class(il2utils::resolve_image("UnityEngine.PhysicsModule.dll"),
                                         "UnityEngine", "Physics");
        return cached;
    }

    inline const Il2CppClass* collider_class() {
        static const Il2CppClass* cached = nullptr;
        if (cached) return cached;
        cached = il2utils::resolve_class(il2utils::resolve_image("UnityEngine.PhysicsModule.dll"),
                                         "UnityEngine", "Collider");
        return cached;
    }

    // UnityEngine.Collider.get_bounds() returns a value-type Bounds (2xVector3).
    // The hidden result buffer is spelled explicitly, matching the measured
    // signature in teleport_area_game.h -- do not collapse it to a
    // `bounds (*)(Il2CppObject*, const MethodInfo*)` declaration.
    using get_bounds_fn = void (*)(unity::bounds*, Il2CppObject*, const MethodInfo*);

    inline const MethodInfo* get_bounds_method() {
        static const MethodInfo* cached = nullptr;
        if (cached) return cached;
        const MethodInfo* m = il2utils::resolve_method(collider_class(), "get_bounds", 0);
        if (!m || !m->methodPointer || !m->return_type) return nullptr;
        if (m->return_type->type != IL2CPP_TYPE_VALUETYPE) return nullptr;
        if (m->parameters_count != 0) return nullptr;
        cached = m;
        return cached;
    }

    // Collider[] Physics.OverlapSphere(Vector3 position, float radius, int layerMask)
    // Vector3 is passed by reference in the IL2CPP ABI.
    using overlap_sphere_fn = Il2CppArray* (*)(const unity::vector3*, float, int, const MethodInfo*);

    inline const MethodInfo* overlap_sphere_method() {
        static const MethodInfo* cached = nullptr;
        if (cached) return cached;
        const MethodInfo* m = il2utils::resolve_method(physics_class(), "OverlapSphere", 3);
        if (!m || !m->methodPointer || !m->return_type) return nullptr;
        if (m->return_type->type != IL2CPP_TYPE_SZARRAY) return nullptr;
        if (m->parameters_count != 3 || !m->parameters) return nullptr;
        if (!m->parameters[0] || m->parameters[0]->type != IL2CPP_TYPE_VALUETYPE) return nullptr;
        cached = m;
        return cached;
    }

    // Vector3 Collider.ClosestPoint(Vector3 position)
    using closest_point_fn = unity::vector3* (*)(unity::vector3*, Il2CppObject*, const unity::vector3*, const MethodInfo*);

    inline const MethodInfo* closest_point_method() {
        static const MethodInfo* cached = nullptr;
        if (cached) return cached;
        const MethodInfo* m = il2utils::resolve_method(collider_class(), "ClosestPoint", 1);
        if (!m || !m->methodPointer || !m->return_type) return nullptr;
        if (m->return_type->type != IL2CPP_TYPE_VALUETYPE) return nullptr;
        if (m->parameters_count != 1 || !m->parameters || !m->parameters[0]) return nullptr;
        if (m->parameters[0]->type != IL2CPP_TYPE_VALUETYPE) return nullptr;
        cached = m;
        return cached;
    }

} // namespace detail

// ---- per-raid state, game thread only -------------------------------------
inline unity::bounds g_map_bounds{};
inline bool g_built = false;
inline bool g_has_bounds = false;

// The loot-obstruction mask, latched with a BOOL rather than a sign test: a
// LayerMask with bit 31 set is negative as int32, which is what silently
// disabled both previous probes.
inline int g_obstruction_mask = 0;
inline bool g_mask_ready = false;

inline size_t g_items_probed = 0;
inline size_t g_outside_hits = 0;
inline size_t g_solid_hits = 0;
inline size_t g_closest_calls = 0;

// Deliberately NOT reset per raid. reset() runs from clear_runtime_cache(), which
// reset_raid_context() calls on every GameWorld-pointer change -- and that pointer
// has been measured unstable between frames (see the switch-scan note there). A
// per-raid latch would then re-emit the same warning every frame.
inline bool g_degradation_logged = false;

inline void reset() {
    g_map_bounds = unity::bounds{};
    g_built = false;
    g_has_bounds = false;
    g_items_probed = 0;
    g_outside_hits = 0;
    g_solid_hits = 0;
    g_closest_calls = 0;
}

inline bool ready() { return g_built; }
inline bool has_bounds() { return g_has_bounds; }
inline size_t items_probed() { return g_items_probed; }
inline size_t outside_hits() { return g_outside_hits; }
inline size_t solid_hits() { return g_solid_hits; }
inline size_t closest_calls() { return g_closest_calls; }

// Say it once, not per frame: a silent skip is how a dead probe reads as a clean
// raid. DEBUG, not WARN (2026-11-30): the geometric bounds half is missing on
// this build's maps, and the loot-oob verdict now rests on honeypot_spawns.h
// (the authored loot group + placement probability), so a missing bounds box is
// an expected degrade rather than a fault. The variadic form keeps the string
// unbuilt when the Debug Log card is off.
inline void note_degraded(const char* why) {
    if (g_degradation_logged) return;
    g_degradation_logged = true;
    logger::debug("playable-bounds: unavailable -- {}", why);
}

inline void resolve_obstruction_mask() {
    if (g_mask_ready) return;
    const Il2CppClass* gw = il2utils::resolve_class(
        il2utils::resolve_image("Assembly-CSharp.dll"), "EFT", "GameWorld");
    if (!gw) return;
    // Observe-only: _lootMaskObstruction is a private static int built from
    // LayerMask.GetMask("HighPolyCollider", "TransparentCollider") in GameWorld's
    // own class init (the same shape as LayersMaskController's masks). Resolving
    // or reading it before the game runs that init bakes a degenerate mask, and
    // get_static_field would report the zeroed slot as "present" and cache 0 here.
    // Wait for il2cpp_class_cctor_done; until then leave g_mask_ready false so
    // inside_geometry() retries next scan instead of consuming a zeroed mask.
    if (il2cpp_offsets::unity6000_runtime() && !il2cpp::il2cpp_class_cctor_done(gw))
        return;
    const auto mask = il2utils::get_static_field<int>(gw, "_lootMaskObstruction");
    if (!mask.present()) return;
    g_obstruction_mask = mask.value;
    g_mask_ready = true;
}

// Read this map's bounds box. Latched on SUCCESS only, so an early-raid miss
// (scene not loaded yet) retries on the next scan rather than disabling the
// probe for the whole raid.
inline void build() {
    if (g_built) return;

    const Il2CppClass* zone_class = detail::bounds_zone_class();
    if (!zone_class) { note_degraded("GlobalColliderBoundsZone did not resolve"); return; }
    const MethodInfo* bounds_mi = detail::get_bounds_method();
    if (!bounds_mi) {
        note_degraded("Collider.get_bounds did not resolve or failed its signature gate");
        return;
    }

    Il2CppObject* type = il2utils::get_system_type(
        il2utils::resolve_image("Assembly-CSharp.dll"), "", "GlobalColliderBoundsZone");
    if (!type) { note_degraded("GlobalColliderBoundsZone has no System.Type"); return; }

    // Shared scene walk: the same cache every other per-map scan uses, keyed by
    // world epoch so a new raid cannot serve the previous map's box.
    const scene_search::view view = scene_search::find_objects(type, false, GetTickCount64(), 60000);
    if (view.objects.empty()) {
        note_degraded("no GlobalColliderBoundsZone in this scene -- this map has no bounds box to test");
        return;
    }

    const auto get_bounds = reinterpret_cast<detail::get_bounds_fn>(bounds_mi->methodPointer);
    for (Il2CppObject* zone : view.objects) {
        if (!eft_api::is_il2cpp_object_likely_valid(zone)) continue;
        Il2CppObjectInstance zone_inst(zone);
        Il2CppObject* box = zone_inst.get_field<Il2CppObject*>("BoxCollider");
        if (!eft_api::is_il2cpp_object_likely_valid(box)) continue;
        unity::bounds b{};
        get_bounds(&b, box, bounds_mi);
        // A zero-extents box is a failed read, not a map of zero size: accepting
        // it would put every item outside the bounds.
        if (b.m_v_extents.x <= 0.f || b.m_v_extents.y <= 0.f || b.m_v_extents.z <= 0.f) continue;
        g_map_bounds = b;
        g_has_bounds = true;
        break;
    }

    resolve_obstruction_mask();
    g_built = true;
    if (!g_has_bounds)
        note_degraded("GlobalColliderBoundsZone found but its BoxCollider bounds could not be read");
    else if (!g_mask_ready)
        note_degraded("GameWorld._lootMaskObstruction did not resolve -- the inside-geometry half is off");
}

// True when `pos` lies outside the map's bounds box. False when no box was read:
// an unmeasured position is not a honeypot.
inline bool outside_map(const unity::vector3& pos) {
    if (!g_has_bounds) return false;
    const unity::vector3& c = g_map_bounds.m_v_center;
    const unity::vector3& e = g_map_bounds.m_v_extents;
    return std::fabs(pos.x - c.x) > e.x
        || std::fabs(pos.y - c.y) > e.y
        || std::fabs(pos.z - c.z) > e.z;
}

// True when `pos` is INSIDE solid loot-obstruction geometry. `hit_collider` names
// the collider class on a hit, so a raid log can tell a credible BoxCollider hit
// from a flood driven by one unsupported collider type.
inline bool inside_geometry(const unity::vector3& pos, const char** hit_collider) {
    // Retry the cctor-gated mask read until GameWorld's class init runs: build()
    // latches once per raid, so a mask that was not ready at build time is
    // resolved here on the next item scan instead of being pinned to 0.
    resolve_obstruction_mask();
    if (!g_mask_ready) return false;
    const MethodInfo* overlap_mi = detail::overlap_sphere_method();
    const MethodInfo* closest_mi = detail::closest_point_method();
    if (!overlap_mi || !closest_mi) return false;

    // The point is what matters, not the item's body: a sphere small enough to
    // sit at the pivot still overlaps any collider that CONTAINS that pivot.
    constexpr float k_probe_radius = 0.05f;
    const auto overlap = reinterpret_cast<detail::overlap_sphere_fn>(overlap_mi->methodPointer);
    Il2CppArray* colliders = overlap(&pos, k_probe_radius, g_obstruction_mask, overlap_mi);
    if (!colliders) return false;

    const auto closest = reinterpret_cast<detail::closest_point_fn>(closest_mi->methodPointer);
    const auto range = eft_api::il2cpp_array_range<Il2CppObject*>(colliders);
    for (Il2CppObject* collider : range) {
        if (!eft_api::is_il2cpp_object_likely_valid(collider)) continue;
        ++g_closest_calls;
        unity::vector3 nearest{};
        closest(&nearest, collider, &pos, closest_mi);
        // EXACT equality: ClosestPoint returns the input verbatim when the point
        // is inside. An epsilon here is what made the first revision flag every
        // item resting on a surface.
        if (nearest.x != pos.x || nearest.y != pos.y || nearest.z != pos.z) continue;
        if (hit_collider)
            *hit_collider = (collider->klass && collider->klass->name) ? collider->klass->name : "?";
        return true;
    }
    return false;
}

// The verdict. `why` is assigned ONLY on a hit, so a reachable item builds no
// string. False when the probe never armed -- an unmeasured position is not a
// honeypot.
inline bool unreachable(const unity::vector3& pos, std::string& why) {
    if (!g_built) return false;
    ++g_items_probed;

    if (outside_map(pos)) {
        ++g_outside_hits;
        why = "outside map bounds";
        return true;
    }
    const char* hit_collider = nullptr;
    if (inside_geometry(pos, &hit_collider)) {
        ++g_solid_hits;
        why = std::string("inside geometry (") + (hit_collider ? hit_collider : "?") + ")";
        return true;
    }
    return false;
}

} // namespace playable_bounds