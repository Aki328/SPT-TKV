#pragma once
//
// loot_physics -- hold a world LootItem still (no physics) so it stays exactly
// where it was placed.
//
// WHY THIS EXISTS: the two ways an item reaches the world build the body
// differently, and the difference is what a player reads as "it fell through
// the floor" or "it hangs in mid-air":
//
//   * GameWorld.ThrowItem (the item spawner's world drop, and the loot
//     teleporter's container pass) builds a dynamic Rigidbody with gravity, so
//     the item falls and settles.
//   * transform_set_pos (the loot teleporter's loose/quest move) repositions an
//     existing LootItem and leaves its body alone, so it stays where it was put.
//
// Both consumers want the "hang in place" half on demand: the item spawner's
// "Apply physics" switch (off = freeze), and the loot teleporter's ring, which
// by design parks items in a circle around the player at a chosen height, so
// they must NOT fall. Shared so the two cannot drift into two copies.
//
// The entity is otherwise untouched -- still a real LootItem, still
// pick-up-able, still with whatever collider the pool path gave it. Marking the
// body kinematic + gravity-less is what stops it falling; a kinematic body keeps
// its collider and can still be interacted with.
//
// Both setters are Unity property setters, reached through
// Il2CppObjectInstance::call_or_void so a resolver miss does nothing instead of
// calling address zero (the fail-closed wrapper; see Il2CppObjectInstance.h).

#include "../il2cpp/Il2CppObjectInstance.h"
#include "eft_api.h"

namespace loot_physics {

// Freeze `loot` (a LootItem) in place. Null-safe: a body-less or invalid loot
// is a no-op.
inline void freeze(Il2CppObject* loot)
{
    if (!eft_api::is_il2cpp_object_likely_valid(loot)) return;
    Il2CppObject* rb = eft_api::try_get_field_object(loot, "_rigidBody");
    if (!eft_api::is_il2cpp_object_likely_valid(rb)) return;
    Il2CppObjectInstance rb_inst(rb);
    rb_inst.call_or_void<void (*)(Il2CppObject*, bool)>("set_isKinematic", 1, true);
    rb_inst.call_or_void<void (*)(Il2CppObject*, bool)>("set_useGravity", 1, false);
}

} // namespace loot_physics
