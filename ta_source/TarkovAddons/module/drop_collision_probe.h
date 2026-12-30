#pragma once
//
// drop_collision_probe -- what the game actually BUILT when it threw an item.
//
// WHY THIS EXISTS: "the spawned item falls through the floor" has one shape of
// answer in the code (asset_pool_state.h) and several that look identical from
// the menu, so the fix was made against a reading of the game rather than
// against a measurement. This hook takes the measurement.
//
// It hooks GameWorld.ThrowItem -- the single funnel every world drop goes
// through, the spawner's own throw included, because hook_method patches the
// function prologue and ItemModule.h's throw_item_in_world calls that same
// pointer -- and inspects the LootItem the game returns:
//
//   * the collider components on the entity, which is what
//     AssetPoolObject.GetColliders(true) answers with (it enumerates
//     GetComponentsInChildren itself -- LootItem.txt ISIL 724);
//   * LootItem._boundCollider, the box the throw's physics uses. It is assigned
//     in exactly ONE place, OnCreatePoolRoleModel (LootItem.txt ISIL 79), which
//     is the pooled path -- so an entity made by InstantiateWithoutPool has it
//     null, and CreateLootWithRigidbody skips SetupBoundingCollider entirely
//     when the collider list is empty (ISIL 744-768). That pair is the fall.
//   * LootItem._rigidBody, so a body that is kinematic, gravity-less or has
//     detection switched off can be told apart from one that has nothing to
//     land on;
//   * the pool build's task status for the item's template, which is the claim
//     the fix rests on (pool_loader::pool_task_status).
//
// WHAT IT COSTS: one array allocation (GetComponentsInChildren) per drop, and a
// log line. Both are behind the DEBUG toggle, which is the module the player
// flips to get this -- a per-drop line on a path a player can repeat cannot be
// unconditional. The line is at WARN when the entity has no solid collider (the
// defect) and at DEBUG otherwise, and each kind is capped so a thrown stack
// cannot fill the log.

#include <cstdint>
#include <string>

#include "../il2cpp/exports.h"
#include "../il2cpp/il2utils.h"
#include "../il2cpp/unity.h"
#include "../util/logger.h"
#include "asset_pool_state.h"
#include "eft_api.h"
#include "game_item_db.h"
#include "pool_loader.h"

namespace drop_collision_probe {

// GameWorld.ThrowItem(Item, IPlayer, Vector3 position, Quaternion rotation,
//                     Vector3 velocity, Vector3 angularVelocity, bool syncable,
//                     bool performPickUpValidation, float makeVisibleAfterDelay)
// The four struct args (position/rotation/velocity/angularVelocity) are passed
// BY REFERENCE in the IL2CPP ABI, not by value. Same signature ItemModule.h's
// throw_item_in_world uses, and for the same reason: a wrong arity here is a
// crash on the first drop, not a log line.
using throw_item_sig = Il2CppObject* (*)(Il2CppObject*, Il2CppObject*, Il2CppObject*,
    const unity::vector3*, const unity::quaternion*, const unity::vector3*, const unity::vector3*,
    bool, bool, float, const MethodInfo*);

inline throw_item_sig o_throw_item = nullptr;

// __try is illegal in any function with destructible objects (MSVC C2712), so
// every managed call below goes through this POD-only wrapper, exactly as
// ItemModule.cpp's managed_call does -- that one is a TU-local template and
// cannot be reached from a header.
template <typename R, typename Fn, typename... Args>
R guarded(R on_throw, Fn fn, Args... args)
{
    R result = on_throw;
    __try {
        result = fn(args...);
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        result = on_throw;
    }
    return result;
}

// Parameterless getters. The bool one is uint8_t on purpose: IL2CPP returns a
// bool in al only, and reading eax would fold the other bytes into 1 or 0 by
// accident on some builds and not others.
inline bool read_int32(Il2CppObject* obj, const char* name, int32_t& out)
{
    if (!obj || !obj->klass) return false;
    const MethodInfo* mi = nullptr;
    const auto fn = il2utils::get_method<int32_t (*)(Il2CppObject*, const MethodInfo*)>(
        obj->klass, name, 0, false, false, &mi);
    if (!fn || !mi) return false;
    out = guarded<int32_t>(0, fn, obj, mi);
    return true;
}

inline bool read_bool(Il2CppObject* obj, const char* name, bool& out)
{
    if (!obj || !obj->klass) return false;
    const MethodInfo* mi = nullptr;
    const auto fn = il2utils::get_method<uint8_t (*)(Il2CppObject*, const MethodInfo*)>(
        obj->klass, name, 0, false, false, &mi);
    if (!fn || !mi) return false;
    out = guarded<uint8_t>(0, fn, obj, mi) != 0;
    return true;
}

inline bool read_float(Il2CppObject* obj, const char* name, float& out)
{
    if (!obj || !obj->klass) return false;
    const MethodInfo* mi = nullptr;
    const auto fn = il2utils::get_method<float (*)(Il2CppObject*, const MethodInfo*)>(
        obj->klass, name, 0, false, false, &mi);
    if (!fn || !mi) return false;
    out = guarded<float>(0.f, fn, obj, mi);
    return true;
}

inline bool read_vector3(Il2CppObject* obj, const char* name, unity::vector3& out)
{
    if (!obj || !obj->klass) return false;
    const MethodInfo* mi = nullptr;
    const auto fn = il2utils::get_method<unity::vector3* (*)(unity::vector3*, Il2CppObject*, const MethodInfo*)>(
        obj->klass, name, 0, false, false, &mi);
    if (!fn || !mi) return false;
    unity::vector3 result{};
    if (!guarded<unity::vector3*>(nullptr, fn, &result, obj, mi)) return false;
    out = result;
    return true;
}

// The System.Type of UnityEngine.Collider, for the collider enumeration in
// components_in_children below (Unity 6's GameObject.GetComponentsInternal,
// which replaced the removed non-generic GetComponentsInChildren(Type, bool)).
//
// Cached like unity::transform_type is: the runtime's type objects are rooted
// by the type system itself.
inline Il2CppObject* collider_type()
{
    static Il2CppObject* cached = nullptr;
    static bool resolved = false;
    if (resolved) return cached;
    resolved = true;
    cached = il2utils::get_system_type(
        il2utils::resolve_image("UnityEngine.PhysicsModule.dll"), "UnityEngine", "Collider");
    if (!cached)
        logger::warn("drop-probe: UnityEngine.Collider has no System.Type -- the collider "
            "count will read Unknown for the rest of the session");
    return cached;
}

// The System.Type of UnityEngine.Renderer, for the renderer enumeration added
// beside the collider one. `LootItem._renderers` (what MakeVisible toggles) is
// itself filled from GetComponentsInChildren<Renderer>, so counting the same
// components here answers "does this dropped item have anything to render" --
// the invisible-drop question the collider count alone cannot.
inline Il2CppObject* renderer_type()
{
    static Il2CppObject* cached = nullptr;
    static bool resolved = false;
    if (resolved) return cached;
    resolved = true;
    cached = il2utils::get_system_type(
        il2utils::resolve_image("UnityEngine.CoreModule.dll"), "UnityEngine", "Renderer");
    if (!cached)
        logger::warn("drop-probe: UnityEngine.Renderer has no System.Type -- the renderer "
            "count will read Unknown for the rest of the session");
    return cached;
}

inline Il2CppArray* components_in_children(Il2CppObject* game_object, Il2CppObject* type)
{
    if (!game_object || !game_object->klass || !type) return nullptr;
    return guarded<Il2CppArray*>(nullptr, unity::gameobject_get_components_in_children,
        game_object, type, true);
}

// One line per drop until a cap is reached, then one line saying so.
inline bool within_budget(const bool suspicious)
{
    static int warn_left = 32;
    static int debug_left = 128;
    static bool warn_exhausted_said = false;
    static bool debug_exhausted_said = false;

    if (suspicious)
    {
        if (warn_left > 0)
        {
            --warn_left;
            return true;
        }
        if (!warn_exhausted_said)
        {
            warn_exhausted_said = true;
            logger::warn("drop-probe: 32 lines with no solid collider are logged -- "
                "further drops with the same result are silent for the rest of the session");
        }
        return false;
    }
    if (debug_left > 0)
    {
        --debug_left;
        return true;
    }
    if (!debug_exhausted_said)
    {
        debug_exhausted_said = true;
        logger::debug("drop-probe: 128 ordinary drop lines are logged -- further drops are "
            "silent for the rest of the session");
    }
    return false;
}

// Everything the entity can say about why it might not stand on the floor.
//
// `collider_state_known` is what keeps this from crying wolf: the two getters
// it needs (`Collider.get_enabled` / `get_isTrigger`) are Unity API that a game
// build could reshuffle, and a resolver miss would otherwise read as "every
// collider is disabled" on every drop.
inline std::string describe(Il2CppObject* loot, const std::string& template_id,
    Il2CppObject* game_world, size_t& solid_colliders, bool& have_entity,
    bool& collider_state_known)
{
    have_entity = loot != nullptr;
    solid_colliders = 0;
    collider_state_known = true;

    const int32_t pool = pool_loader::pool_task_status(
        pool_loader::objects_factory_of(game_world),
        game_items::prefab_key_by_id(template_id));
    std::string out = "tid=" + template_id + " pool=" + asset_pool_state::name(pool);

    if (!loot)
        return out + " entity=null (the game refused the throw)";

    Il2CppObject* game_object = unity::component_get_game_object(loot);
    if (!game_object)
        return out + " entity=no GameObject";

    int32_t layer = -1;
    const bool have_layer = read_int32(game_object, "get_layer", layer);
    out += " layer=" + (have_layer ? std::to_string(layer) : std::string("?"));

    Il2CppArray* colliders = components_in_children(game_object, collider_type());
    if (!colliders)
    {
        out += " colliders=unreadable";
        collider_state_known = false;
    }
    else
    {
        const auto items = eft_api::il2cpp_array_range<Il2CppObject*>(colliders);
        size_t enabled = 0;
        size_t triggers = 0;
        size_t misses = 0;
        std::string names;
        for (Il2CppObject* collider : items)
        {
            if (!collider) continue;
            bool is_enabled = false;
            bool is_trigger = false;
            const bool read_enabled = read_bool(collider, "get_enabled", is_enabled);
            const bool read_trigger = read_bool(collider, "get_isTrigger", is_trigger);
            if (!read_enabled || !read_trigger) ++misses;
            if (is_enabled) ++enabled;
            if (is_trigger) ++triggers;
            if (is_enabled && !is_trigger) ++solid_colliders;
            if (collider->klass && collider->klass->name && names.size() < 96)
            {
                if (!names.empty()) names += ",";
                names += collider->klass->name;
            }
        }
        collider_state_known = misses == 0;
        out += " colliders=" + std::to_string(items.size())
            + " enabled=" + std::to_string(enabled)
            + " trigger=" + std::to_string(triggers)
            + " solid=" + std::to_string(solid_colliders)
            + " [" + names + "]";
        if (misses)
            out += " (getters missed on " + std::to_string(misses) + ")";
    }

    Il2CppArray* renderers = components_in_children(game_object, renderer_type());
    if (!renderers)
    {
        out += " renderers=unreadable";
    }
    else
    {
        const auto renderer_items = eft_api::il2cpp_array_range<Il2CppObject*>(renderers);
        size_t enabled = 0;
        std::string names;
        for (Il2CppObject* renderer : renderer_items)
        {
            if (!renderer) continue;
            bool is_enabled = false;
            if (read_bool(renderer, "get_enabled", is_enabled) && is_enabled) ++enabled;
            if (renderer->klass && renderer->klass->name && names.size() < 96)
            {
                if (!names.empty()) names += ",";
                names += renderer->klass->name;
            }
        }
        out += " renderers=" + std::to_string(renderer_items.size())
            + " enabled=" + std::to_string(enabled)
            + " [" + names + "]";
    }

    Il2CppObject* rigidbody = eft_api::try_get_field_object(loot, "_rigidBody");
    if (!rigidbody)
    {
        out += " rb=none";
    }
    else
    {
        bool kinematic = false;
        bool gravity = false;
        bool detect = false;
        int32_t mode = -1;
        float mass = 0.f;
        read_bool(rigidbody, "get_isKinematic", kinematic);
        read_bool(rigidbody, "get_useGravity", gravity);
        read_bool(rigidbody, "get_detectCollisions", detect);
        read_int32(rigidbody, "get_collisionDetectionMode", mode);
        read_float(rigidbody, "get_mass", mass);
        out += std::format(" rb{{kinematic={} gravity={} detectCollisions={} mode={} mass={:.3f}}}",
            kinematic ? 1 : 0, gravity ? 1 : 0, detect ? 1 : 0, mode, mass);
    }

    // `_boundCollider` null is the pool-path marker, not a detail: the only
    // assignment is OnCreatePoolRoleModel (ISIL 79), so null means this object
    // was never handed to a pool.
    Il2CppObject* bound = eft_api::try_get_field_object(loot, "_boundCollider");
    if (!bound)
    {
        out += " bound=none";
    }
    else
    {
        bool is_enabled = false;
        bool is_trigger = false;
        unity::vector3 size{};
        read_bool(bound, "get_enabled", is_enabled);
        read_bool(bound, "get_isTrigger", is_trigger);
        const bool have_size = read_vector3(bound, "get_size", size);
        out += std::format(" bound{{enabled={} trigger={} size={}", is_enabled ? 1 : 0,
            is_trigger ? 1 : 0, have_size ? std::format("{:.3f}x{:.3f}x{:.3f}", size.x, size.y,
                                             size.z)
                                       : std::string("?"));
        out += "}";
    }
    return out;
}

inline Il2CppObject* hk_throw_item(Il2CppObject* game_world, Il2CppObject* item,
    Il2CppObject* player, const unity::vector3* position, const unity::quaternion* rotation,
    const unity::vector3* velocity, const unity::vector3* angular_velocity, bool syncable,
    bool perform_pick_up_validation, float make_visible_after_delay,
    const MethodInfo* method)
{
    Il2CppObject* loot = o_throw_item(game_world, item, player, position, rotation,
        velocity, angular_velocity, syncable, perform_pick_up_validation,
        make_visible_after_delay, method);

    // The toggle is checked before anything is built: this is one line per
    // world drop for the whole session, and a thrown stack of sixty would
    // otherwise pay for sixty array allocations from the frame budget.
    if (!logger::debug_enabled())
        return loot;

    const std::string template_id = eft_api::try_get_item_template_id(item);
    size_t solid = 0;
    bool have_entity = false;
    bool collider_state_known = false;
    const std::string state = describe(
        loot, template_id, game_world, solid, have_entity, collider_state_known);

    const bool suspicious = !have_entity || (solid == 0 && collider_state_known);
    if (!within_budget(suspicious))
        return loot;

    if (suspicious)
    {
        logger::warn(std::format("drop-probe: {} -- NO SOLID COLLIDER, so the body has "
            "nothing to land on (asset_pool_state.h explains the pool half)",
            state));
    }
    else
    {
        logger::debug("drop-probe: {}", state);
    }
    return loot;
}

inline void install(const Il2CppClass* game_world_class)
{
    static bool installed = false;
    if (installed) return;
    installed = true;
    il2utils::hook_method_deferred(game_world_class, "ThrowItem", 9, hk_throw_item, &o_throw_item);
}

} // namespace drop_collision_probe
