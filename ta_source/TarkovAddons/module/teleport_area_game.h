#pragma once

// Game-dependent half of teleport_area.h (q.v. for the pure math and the reason
// the two are split). Read a trigger collider's world bounds on the game thread,
// and snap a candidate onto the navmesh before a teleport lands.
//
// Included only by module .cpp files, never by a module header: it pulls
// WorldModule.h, which is the heavy part the header-only split exists to avoid.

#include <random>

#include "../il2cpp/il2utils.h"
#include "../il2cpp/unity.h"
#include "eft_api.h"
#include "impl/WorldModule.h"
#include "teleport_area.h"

namespace teleport_area {

    // UnityEngine.Collider.get_bounds() returns a value-type Bounds (2xVector3 =
    // 24 bytes). IL2CPP follows the platform ABI: on x64 a value-type return
    // receives a hidden result buffer in RCX and `this` in RDX
    // (docs/IL2CPP_NAME_RESOLUTION.md section 1), and every managed call carries
    // the hidden trailing MethodInfo* last. Do not "fix" this to the
    // Bounds(*)(Il2CppObject*) shape IcebreakerScenarioModule uses for its rally
    // zone -- that shape is the section-1 ABI collision and would write the Bounds
    // into the collider object itself.
    using get_bounds_sig = void (*)(unity::bounds*, Il2CppObject*, const MethodInfo*);

    // How many random candidates to try before falling back to the centre. Each
    // candidate costs a navmesh probe, but this runs on a click, not a frame.
    inline constexpr int kLandingAttempts = 10;

    // Fill `out` with the world-space XZ footprint of the trigger zone rooted at
    // `game_object` (an ExfiltrationPoint or TransitPoint GameObject). Returns
    // false, leaving `out` invalid, when no collider can be read.
    //
    // Trigger colliders are preferred (that is the zone the game watches for
    // OnTriggerEnter); among equals the largest XZ footprint wins. When no
    // trigger is found, the largest enabled collider is the fallback, so an
    // extract whose zone is not marked isTrigger still yields an area.
    inline bool capture_trigger_area(Il2CppObject *game_object, area &out)
    {
        out = area{};
        if (!game_object || !game_object->klass)
            return false;

        static Il2CppObject *collider_type = nullptr;
        if (!collider_type)
        {
            // Latched on SUCCESS only (like resolve_ground_destination), so an
            // early miss cannot freeze the area capture out for the whole raid.
            collider_type = il2utils::get_system_type(
                il2utils::resolve_image("UnityEngine.PhysicsModule.dll"), "UnityEngine", "Collider");
        }
        const Il2CppClass *collider_class = il2utils::resolve_class(
            il2utils::resolve_image("UnityEngine.PhysicsModule.dll"), "UnityEngine", "Collider");
        if (!collider_type || !collider_class)
            return false;

        const MethodInfo *bounds_mi = nullptr;
        const auto get_bounds = il2utils::get_method<get_bounds_sig>(
            collider_class, "get_bounds", 0, false, false, &bounds_mi);
        if (!get_bounds || !bounds_mi)
            return false;

        const MethodInfo *trigger_mi = nullptr;
        using get_trigger_sig = uint8_t (*)(Il2CppObject *, const MethodInfo *);
        const auto get_is_trigger = il2utils::get_method<get_trigger_sig>(
            collider_class, "get_isTrigger", 0, false, false, &trigger_mi);

        Il2CppArray *colliders = unity::gameobject_get_components_in_children(
            game_object, collider_type, true);
        if (!colliders || colliders->max_length <= 0)
            return false;

        bool have_any = false;
        bool best_is_trigger = false;
        float best_xz = -1.f;
        unity::vector3 best_center{};
        unity::vector3 best_extents{};

        const auto elems = eft_api::il2cpp_array_range<Il2CppObject *>(colliders);
        for (Il2CppObject *collider : elems)
        {
            if (!eft_api::is_il2cpp_object_likely_valid(collider))
                continue;

            const bool is_trigger = (get_is_trigger && trigger_mi)
                ? get_is_trigger(collider, trigger_mi) != 0
                : false;

            unity::bounds b{};
            get_bounds(&b, collider, bounds_mi);

            const float xz = b.m_v_extents.x * b.m_v_extents.z;
            // Trigger wins over non-trigger; then the larger XZ footprint wins.
            const bool better = !have_any
                || (is_trigger && !best_is_trigger)
                || (is_trigger == best_is_trigger && xz > best_xz);
            if (better)
            {
                have_any = true;
                best_is_trigger = is_trigger;
                best_xz = xz;
                best_center = b.m_v_center;
                best_extents = b.m_v_extents;
            }
        }

        if (!have_any)
            return false;
        out.valid = true;
        out.center_x = best_center.x;
        out.center_z = best_center.z;
        out.extents_x = best_extents.x;
        out.extents_z = best_extents.z;
        out.ref_y = best_center.y;
        return true;
    }

    // Pick a random point inside `a` and snap it onto the navmesh; the first
    // candidate that snaps wins, then the centre itself. Returns false, leaving
    // `out` untouched, when no standable point exists at all -- the caller then
    // falls back to the raw destination rather than teleporting nowhere.
    inline bool land_in_area(const area &a, unity::vector3 &out)
    {
        std::mt19937 rng(std::random_device{}());
        std::uniform_real_distribution<float> unit(0.f, 1.f);

        bool landed = false;
        float ox = 0.f, oy = 0.f, oz = 0.f;
        const auto snap = [](float x, float ref_y, float z, float &sx, float &sy, float &sz) {
            unity::vector3 dest{x, ref_y, z};
            unity::vector3 grounded{};
            if (WorldModule::resolve_ground_destination(dest, grounded) != ground_probe::ok)
                return false;
            sx = grounded.x;
            sy = grounded.y;
            sz = grounded.z;
            return true;
        };
        landed = try_random_grounded(a, kLandingAttempts, snap, [&]() { return unit(rng); }, ox, oy, oz);
        if (!landed)
            return false;
        out = unity::vector3{ox, oy, oz};
        return true;
    }

} // namespace teleport_area
