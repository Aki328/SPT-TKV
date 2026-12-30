#pragma once
#include <chrono>
#include <memory>
#include <mutex>
#include <random>
#include <vector>

#include "../eft_api.h"
#include "../game_item_db.h"
#include "../game_state.h"
#include "../item_presets.h"
#include "../Module.h"
#include "../ModuleCategory.h"
#include "../always_on.h"
#include "../../config/ActionRowValue.h"
#include "../../config/CheckboxValue.h"
#include "../../config/IntTextboxValue.h"
#include "../../config/ItemSearchValue.h"
#include "../../config/SelectValue.h"
#include "../../config/TextboxValue.h"
#include "../bundle_loader.h"
#include "../../il2cpp/Il2CppObjectInstance.h"
#include "../../il2cpp/gchandle.h"
#include "../../util/logger.h"

// The game's ItemFactory singleton. PINNED (gchandle_owner) for the same reason as
// game_state::item_factory: it is a raw Il2CppObject* held in the manual-mapped
// .data, which the IL2CPP GC does not root, and it is dereferenced (get_preset /
// Il2CppObjectInstance) across the session. The pin keeps it alive regardless of
// whether the game still roots it.
inline il2cpp::gchandle_owner item_factory;
using init_level_sig = Il2CppObject* (*)(Il2CppObject*, Il2CppObject*, Il2CppObject*, bool, Il2CppObject*, Il2CppObject*,
    Il2CppObject*);
inline init_level_sig o_init_level = nullptr;

inline Il2CppObject* hk_init_level(Il2CppObject* instance, Il2CppObject* item_factory_, Il2CppObject* config,
    const bool load_bundles_and_create_pools, Il2CppObject* resources,
    Il2CppObject* progress,
    Il2CppObject* ct) {
    static std::atomic<uint64_t> factory_init_calls{0};
    logger::info(std::format("item factory captured @0x{:X} (InitLevel #{})",
        reinterpret_cast<uintptr_t>(item_factory_),
        factory_init_calls.fetch_add(1, std::memory_order_relaxed) + 1));
    item_factory = item_factory_;
    game_state::item_factory = item_factory_;

    // Let the game populate the template dictionary FIRST, then build the item db.
    // Doing it before the call yields an empty snapshot (the dictionary is filled
    // during init), which is why the db used to be built lazily from the first
    // loot-item lookup instead.
    action_ring::record("forward o_init_level", reinterpret_cast<uintptr_t>(instance), 0);
    Il2CppObject* result = o_init_level(instance, item_factory_, config,
        load_bundles_and_create_pools, resources, progress, ct);

    // Build + localize here rather than on first use: by InitLevel time the
    // factory is done, so consumers (ESP labels, item search, category filter)
    // see real names from the first draw instead of a 24-hex id.
    // BOTH display names are resolved: the full name ("<id> Name") and the short
    // name ("<id> ShortName"). The short one is what the ESP draws for every
    // in-world label, so a search box that only knew the full name could not
    // find what the player had just read off the screen.
    game_items::prewarm({&eft_api::try_get_item_name_for_template_id,
                         &eft_api::try_get_item_short_name_for_template_id,
                         &eft_api::localization_locales_ready,
                         &eft_api::clear_localization_misses,
                         &eft_api::localization_load_generation,
                         &eft_api::wait_localization_loaded_since});

    return result;
}

// Try to place an item into any of an equipment item's grids (backpack/rig/etc.). Returns true on success.
//
// FindFreeSpace and PlaceItem are managed calls like any other: a template
// whose grid math throws (the 2026-11-03 StackSlot.GetMaxAddCount NRE is the
// measured example of this class) must not unwind through the spawn block
// and take the placement -- and the menu's answer -- with it. Il2CppObjectInstance
// is trivially destructible, so __try is legal here (MSVC C2712 does not fire).
//
inline bool place_item_in_grids(Il2CppObject* slot_item, Il2CppObject* item) {
    if (!slot_item) return false;
    Il2CppObjectInstance slot_item_instance(slot_item);
    Il2CppArray* grids = slot_item_instance.get_field<Il2CppArray*>("Grids");
    if (!grids) return false;

    const auto grid_obj_elems = eft_api::il2cpp_array_range<Il2CppObject*>(grids);
    for (size_t i = 0; i < grid_obj_elems.size(); ++i)
    {
        Il2CppObject* grid_obj = grid_obj_elems[i];
        if (!grid_obj) continue;
        Il2CppObjectInstance grid(grid_obj);

        Il2CppObject* space = nullptr;
        bool threw = false;
        __try {
            space = grid.call_or<Il2CppObject*>(
                "FindFreeSpace", 1, nullptr, item);
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            // POD only in here -- the log line is built after the __except
            // (__try is illegal where any destruction is needed, handler
            // included; crash_probe.h line 979).
            threw = true;
        }
        if (threw)
        {
            logger::warn("item spawn: the game threw inside Grid.FindFreeSpace -- "
                "treating this grid as full");
            continue;
        }
        if (!space) continue;

        threw = false;
        __try {
            grid.call_or_void<void (*)(Il2CppObject*, Il2CppObject*, Il2CppObject*)>(
                "PlaceItem", 2, item, space);
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            threw = true;
        }
        if (threw)
        {
            logger::warn("item spawn: the game threw inside Grid.PlaceItem -- "
                "this grid did not take the item");
            continue;
        }
        return true;
    }
    return false;
}

// Why a world drop did or did not happen.
//
// THIS EXISTS BECAUSE `nullptr` WAS FIVE ANSWERS. The old signature returned a
// bare `Il2CppObject*`, and all five of these printed the same line:
//
//   "item spawn: GameWorld.ThrowItem refused <id> -- it is created but owned by
//    nothing"
//
// Three of the five are ours and none of them are the game's: a null game world,
// a null player, a null item, a null `gw.get_instance()`, and a `ThrowItem`
// that failed to resolve. Only the last is a game refusal. A caller that cannot
// tell "we never called the game" from "the game said no" is not diagnosing
// anything -- which is how three consecutive refusals on 2026-10-16 cost a
// Player.log hunt to resolve.
enum class throw_outcome {
    placed,              // the game returned a LootItem
    no_game_world,       // our caller had no GameWorld
    no_player,           // our caller had no MainPlayer
    no_item,             // GetPresetItem gave us nothing to throw
    no_instance,         // Il2CppObjectInstance did not take the GameWorld
    method_unresolved,   // ThrowItem/9 did not resolve -- call_or would have returned null
    game_returned_null,  // the game was called and declined
};

// Trivially destructible on purpose: WorldModule wraps this call in __try, and
// MSVC forbids __try in a frame holding anything with a destructor
// (AGENTS.md, MSVC traps).
struct throw_result
{
    Il2CppObject* loot = nullptr;
    throw_outcome outcome = throw_outcome::game_returned_null;
};

// A world drop that ThrowItem refused because the prefab bundle wasn't loaded
// yet. Retried on a later frame once bundle_loader::is_loaded reports true.
//
// The item pointer is deliberately NOT stored: GetPresetItem creates a fresh
// instance each time, and a raw Il2CppObject* held across frames is a GC hazard.
// We store the template id and re-create the item on retry.
struct pending_world_drop
{
    bool active = false;
    unity::vector3 position{};
    int mode = 0;
    // Whether the throw should run physics. Carried across the bundle wait so
    // the retry keeps the player's "apply physics" choice, exactly like mode.
    bool apply_physics = true;
    std::string template_id;
    std::string bundle_path;
    bool load_started = false;
    // The stored build chosen for this drop, carried across the bundle wait.
    // The retry creates the item again from scratch (the first one is
    // deliberately not kept -- see above), so without these two fields it
    // would build the game's default and silently spawn a different item from
    // the one the player picked. -1 = the template's own default.
    int preset_source_index = -1;
    std::string preset_name;
    // EVERY slotted child's prefab bundle, not just the root's: ThrowItem ->
    // ObjectsFactory.CreateItemAsync instantiates a prefab per mod
    // (AssembleMods), and a missing one refuses the whole throw. Discovered
    // from the created item at arm time; the poll below waits for all of them
    // before the retry throws. Empty = nothing extra discovered yet.
    std::vector<std::string> child_bundles;
    // When the load was requested, so the retry can give up instead of
    // pending for the rest of the raid. bundle_state::kMaxWaitMs bounds it.
    ULONGLONG requested_ms = 0;
    // When the bundle was last polled for readiness.
    //
    // THE POLL IS THROTTLED, and it has to be: bundle_loader::is_loaded ends in
    // il2cpp_string_new, which ALLOCATES a managed string. At 60 fps that is
    // 60 managed allocations a second for as long as the pending lives, and
    // AGENTS.md is explicit that a per-frame path must not build strings.
    // A bundle load takes SECONDS, so 4 Hz is far finer than the thing being
    // waited for.
    ULONGLONG last_poll_ms = 0;
};

// How often the pending drop asks whether its bundle is ready.
inline constexpr ULONGLONG kBundlePollIntervalMs = 250;

// How often the game thread looks at the game's saved-build list. Same cadence
// as the bundle poll, and for the same reason: the read touches managed memory
// and builds a string per matching build, while saved builds change a handful
// of times a session.
inline constexpr ULONGLONG kPresetPollIntervalMs = 250;

// World drop that was refused because the prefab bundle isn't loaded this
// raid. Retried on later frames via bundle_loader. Defined at namespace scope
// (not as a class member) so that hk_local_raid_ended -- a free function -- can
// clear it when the raid ends.
inline pending_world_drop g_pending_drop{};

// A name for every outcome, so a log line says which one it was. Named rather
// than casting the enum to int: the values are an implementation detail and an
// int in the log decodes to nothing a reader can check.
inline const char* throw_outcome_name(const throw_outcome o)
{
    switch (o)
    {
        case throw_outcome::placed:
            return "placed";
        case throw_outcome::no_game_world:
            return "no_game_world (our caller had no GameWorld -- the game was never called)";
        case throw_outcome::no_player:
            return "no_player (our caller had no MainPlayer -- the game was never called)";
        case throw_outcome::no_item:
            return "no_item (GetPresetItem returned null -- the game was never called)";
        case throw_outcome::no_instance:
            return "no_instance (Il2CppObjectInstance did not take the GameWorld -- the game was never called)";
        case throw_outcome::method_unresolved:
            return "method_unresolved (ThrowItem/9 did not resolve -- the game was never called)";
        case throw_outcome::game_returned_null:
            return "game_returned_null (the game WAS called and declined -- see the game-mirror lines)";
    }
    return "unknown";
}

// Drop an item into the world at `position` through the game's OWN throw path.
// Returns the created LootItem in `.loot`, or null with `.outcome` naming why.
//
// `GameWorld.ThrowItem(Item, IPlayer, Vector3 position, Quaternion rotation,
// Vector3 velocity, Vector3 angularVelocity, bool syncable, bool
// performPickUpValidation, float makeVisibleAfterDelay)` builds the loot
// entity, its view and its pickup validation itself -- which is the whole
// reason to use it rather than composing an entity ourselves. An item object
// the game does not know about is exactly what the 2026-10-13 session was
// holding three copies of: GetPresetItem succeeded, placement silently did
// nothing, and the objects were owned by nobody.
//
// Goes through call_or(), the fail-closed checked wrapper: a bare
// get_method<...>("ThrowItem", 9) that fails to resolve is a call through
// address zero, which is the shape that killed this process on 2026-10-04.
// That miss is now `method_unresolved` rather than a nullptr indistinguishable
// from a refusal.
inline throw_result throw_item_in_world(Il2CppObject* game_world, Il2CppObject* player,
    Il2CppObject* item, const unity::vector3& position) {
    throw_result r;
    if (!item) {
        r.outcome = throw_outcome::no_item;
        return r;
    }
    if (!game_world) {
        r.outcome = throw_outcome::no_game_world;
        return r;
    }
    if (!player) {
        r.outcome = throw_outcome::no_player;
        return r;
    }
    Il2CppObjectInstance gw(game_world);
    if (!gw.get_instance()) {
        r.outcome = throw_outcome::no_instance;
        return r;
    }
    const unity::vector3 zero{0.f, 0.f, 0.f};
    // Identity rotation and no velocity: the item should simply be there, not
    // launched. unity::identity() is namespace-scope in unity.h -- not a member
    // of quaternion -- so it is called unqualified from the unity namespace the
    // file already uses elsewhere.
    const unity::quaternion identity = unity::identity();
    //
    // Resolved HERE rather than through call_or, because call_or reports a miss
    // by returning its `on_miss` value -- which is precisely the ambiguity this
    // whole struct exists to remove. The four struct args (position, rotation,
    // velocity, angularVelocity) are passed BY REFERENCE in the IL2CPP ABI.
    using throw_fp = Il2CppObject* (*)(Il2CppObject*, Il2CppObject*, Il2CppObject*,
        const unity::vector3*, const unity::quaternion*, const unity::vector3*, const unity::vector3*,
        bool, bool, float, const MethodInfo*);
    const MethodInfo* mi = nullptr;
    const throw_fp fn = il2utils::get_method<throw_fp>(game_world->klass, "ThrowItem", 9,
        /*log_fail=*/true, /*allow_any_argc=*/false, &mi);
    if (!fn || !mi) {
        r.outcome = throw_outcome::method_unresolved;
        return r;
    }
    r.loot = fn(gw.get_instance(), item, player, &position, &identity, &zero, &zero,
        /*syncable=*/true, /*performPickUpValidation=*/true, /*makeVisibleAfterDelay=*/0.f, mi);
    r.outcome = r.loot ? throw_outcome::placed : throw_outcome::game_returned_null;
    return r;
}

// Reusable: create `count` copies of a preset item (Found-in-Raid). Real quest items go into the
// QuestRaidItems container; normal items go into the player's gear (backpack/rig/secure/pockets).
// Returns true if at least one copy was placed. Shared by ItemModule and QuestModule.
inline bool spawn_quest_item(Il2CppObjectInstance main_player, const std::string& template_id, int count = 1) {
    if (!item_factory) return false;
    if (count < 1) count = 1;
    if (count > 25) count = 25;

    Il2CppObjectInstance item_factory_instance(item_factory);
    const auto get_preset = item_factory_instance.get_method<Il2CppObject* (*)(Il2CppObject*, Il2CppString*)>(
        "GetPresetItem", 1);
    // Resolved once, TESTED once: this was a resolve-only site the audit counts
    // separately from the inline call-throughs, but it is the same bug in
    // disguise -- the local is invoked in the loop below with no test between.
    // A miss now returns false instead of calling address 0x0.
    if (!get_preset) return false;

    Il2CppObjectInstance inventory_controller(main_player.get_field<Il2CppObject*>("_inventoryController"));
    Il2CppObjectInstance inventory(
        inventory_controller.call_or<Il2CppObject*>("get_Inventory", 0, nullptr));
    Il2CppObjectInstance equipment(inventory.get_field<Il2CppObject*>("Equipment"));
    Il2CppObjectInstance quest_raid_items(inventory.get_field<Il2CppObject*>("QuestRaidItems"));

    bool any = false;
    for (int c = 0; c < count; ++c)
    {
        Il2CppObject* item = get_preset(item_factory, il2cpp::il2cpp_string_new(template_id.c_str()));
        if (!item) continue;
        Il2CppObjectInstance item_instance(item);

        // is this a real quest item (special) or a normal item?
        bool is_quest = false;
        if (item->klass)
        {
            const MethodInfo* qm = il2utils::resolve_method(item->klass, "get_QuestItem", 0);
            if (qm && qm->methodPointer)
                is_quest = il2utils::bind_method<bool (*)(Il2CppObject*)>(qm)(item);
        }

        bool placed = false;
        if (is_quest)
        {
            // quest items -> dedicated quest inventory
            Il2CppObjectInstance qgrid(
                quest_raid_items.call_or<Il2CppObject*>("get_Grid", 0, nullptr));
            Il2CppObject* space = qgrid.call_or<Il2CppObject*>(
                "FindFreeSpace", 1, nullptr, item);
            if (space)
            {
                qgrid.call_or_void<void (*)(Il2CppObject*, Il2CppObject*, Il2CppObject*)>(
                    "PlaceItem", 2, item, space);
                placed = true;
            }
        }
        else
        {
            // normal items -> gear: backpack(4), rig(6), secure container(5), pockets(8)
            const int slots[] = {4, 6, 5, 8};
            for (const int s : slots)
            {
                Il2CppObject* slot_obj = equipment.call_or<Il2CppObject*>(
                    "GetSlot", 1, nullptr, s);
                if (!slot_obj) continue;
                Il2CppObjectInstance slot(slot_obj);
                Il2CppObject* contained = slot.call_or<Il2CppObject*>(
                    "get_ContainedItem", 0, nullptr);
                if (!contained) continue;
                if (place_item_in_grids(contained, item))
                {
                    placed = true;
                    break;
                }
            }
        }

        // mark Found-in-Raid so the backend accepts it for quest validation
        item_instance.call_or_void<void (*)(Il2CppObject*, bool)>(
            "set_SpawnedInSession", 1, true);

        if (placed) any = true;
    }
    return any;
}

// IL2CPP value-type return shapes. Option<bool> (Diz.LanguageExtensions) is a
// 16-byte struct: bool Value @0x0, Error reference @0x8. It is returned through
// the MSVC hidden result buffer (RCX = buffer, RDX = this). IntVec2 is an 8-byte
// struct (int X @0x0, int Y @0x4) returned directly in RAX.
struct option_bool {
    bool Value;          // 0x0
    Il2CppObject* Error = nullptr; // 0x8
};
struct intvec2 {
    int X;               // 0x0
    int Y;               // 0x4
};

inline bool no_limit = false;

using mod_can_be_moved_sig = option_bool* (*)(option_bool*, Il2CppObject*, Il2CppObject*, const MethodInfo*);
inline mod_can_be_moved_sig o_mod_can_be_moved = nullptr;

inline option_bool* hk_mod_can_be_moved(option_bool* __ret, Il2CppObject* instance, Il2CppObject* container, const MethodInfo* method) {
    option_bool* res = o_mod_can_be_moved(__ret, instance, container, method);
    if (no_limit) {
        res->Value = true;
        res->Error = nullptr;
    }
    return res;
}

using get_mod_raid_moddable_sig = bool (*)(Il2CppObject*);
inline get_mod_raid_moddable_sig o_get_mod_raid_moddable = nullptr;

inline bool hk_get_mod_raid_moddable(Il2CppObject* instance) {
    if (no_limit) return true;
    return o_get_mod_raid_moddable(instance);
}

// CheckConditions returns Option<bool> (16 bytes, hidden result buffer) with two
// real bool flags. The old PVOID signature papered over the struct return and
// shuffled the arguments (buffer/this/item/flags all landed in the wrong slots).
using slot_check_conditions_sig = option_bool* (*)(option_bool*, Il2CppObject*, Il2CppObject*, bool, bool, const MethodInfo*);

inline slot_check_conditions_sig o_slot_check_conditions = nullptr;

inline option_bool* hk_slot_check_conditions(option_bool* __ret, Il2CppObject* instance, Il2CppObject* item, bool ignore_restrictions, bool ignore_malfunctions, const MethodInfo* method) {
    if (no_limit)
        return o_slot_check_conditions(__ret, instance, item, true, true, method);
    return o_slot_check_conditions(__ret, instance, item, ignore_restrictions, ignore_malfunctions, method);
}

using is_mod_suitable_sig = bool (*)(Il2CppObject*, Il2CppObject*);

inline is_mod_suitable_sig o_is_mod_suitable = nullptr;

inline bool hk_is_mod_suitable(Il2CppObject* instance, Il2CppObject* mod) {
    if (no_limit) return true;
    return o_is_mod_suitable(instance, mod);
}

using is_ammo_compatible_sig = bool (*)(Il2CppObject*, Il2CppArray*);

inline is_ammo_compatible_sig o_is_ammo_compatible = nullptr;

inline bool hk_is_ammo_compatible(Il2CppObject* instance, Il2CppArray* chambers) {
    if (no_limit) return true;
    return o_is_ammo_compatible(instance, chambers);
}

using limited_at_address_sig = bool (*)(Il2CppObject*, Il2CppObject*, Il2CppObject*, int*);

inline limited_at_address_sig o_limited_at_address_inventory = nullptr;

inline bool hk_limited_at_address_inventory(Il2CppObject* instance, Il2CppObject* item, Il2CppObject* address,
    int* limit) {
    if (no_limit) return false;
    return o_limited_at_address_inventory(instance, item, address, limit);
}

inline limited_at_address_sig o_limited_at_address_item = nullptr;

inline bool hk_limited_at_address_item(Il2CppObject* instance, Il2CppObject* item, Il2CppObject* address,
    int* limit) {
    if (no_limit) return false;
    return o_limited_at_address_item(instance, item, address, limit);
}

inline limited_at_address_sig o_limited_at_address_backend = nullptr;

inline bool hk_limited_at_address_backend(Il2CppObject* instance, Il2CppObject* item, Il2CppObject* address,
    int* limit) {
    if (no_limit) return false;
    return o_limited_at_address_backend(instance, item, address, limit);
}

using check_compat_sig = bool (*)(Il2CppObject*, Il2CppObject*);
inline check_compat_sig o_check_compat_stack_slot = nullptr;

inline bool hk_check_compat_stack_slot(Il2CppObject* instance, Il2CppObject* item) {
    if (no_limit) return true;
    return o_check_compat_stack_slot(instance, item);
}

inline check_compat_sig o_check_compat_item_controller = nullptr;

inline bool hk_check_compat_item_controller(Il2CppObject* instance, Il2CppObject* item) {
    if (no_limit) return true;
    return o_check_compat_item_controller(instance, item);
}

inline check_compat_sig o_check_compat_magazine = nullptr;

inline bool hk_check_compat_magazine(Il2CppObject* instance, Il2CppObject* item) {
    if (no_limit) return true;
    return o_check_compat_magazine(instance, item);
}

inline check_compat_sig o_check_compat_virtual_container = nullptr;

inline bool hk_check_compat_virtual_container(Il2CppObject* instance, Il2CppObject* item) {
    if (no_limit) return true;
    return o_check_compat_virtual_container(instance, item);
}

inline check_compat_sig o_check_compat_slot = nullptr;

inline bool hk_check_compat_slot(Il2CppObject* instance, Il2CppObject* item) {
    if (no_limit) return true;
    return o_check_compat_slot(instance, item);
}

inline check_compat_sig o_check_compat_grid = nullptr;

inline bool hk_check_compat_grid(Il2CppObject* instance, Il2CppObject* item) {
    if (no_limit) return true;
    return o_check_compat_grid(instance, item);
}

using check_restrictions_sig = bool (*)(Il2CppObject*, Il2CppObject*, Il2CppObject*);
inline check_restrictions_sig o_check_restrictions = nullptr;

inline bool hk_check_restrictions(Il2CppObject* instance, Il2CppObject* item, Il2CppObject* controller) {
    if (no_limit) return false;
    return o_check_restrictions(instance, item, controller);
}

inline check_restrictions_sig o_check_special_slot = nullptr;

inline bool hk_check_special_slot(Il2CppObject* instance, Il2CppObject* item, Il2CppObject* controller) {
    if (no_limit) return false;
    return o_check_special_slot(instance, item, controller);
}

inline check_restrictions_sig o_check_slot_restrictions = nullptr;

inline bool hk_check_slot_restrictions(Il2CppObject* instance, Il2CppObject* item, Il2CppObject* controller) {
    if (no_limit) return false;
    return o_check_slot_restrictions(instance, item, controller);
}

// Quest-item discard gate. BaseItemContextInteractions.CanDiscard returns false
// for any item whose Template.IsUnremovable is set (quest items), after showing
// an "unremovable" notification. With the toggle on, a non-container item skips
// that block; the game's own ThrowItem then asks "Are you sure you want to
// destroy {0}?" before anything is destroyed, so the player still confirms.
// Containers keep the original check: a backpack holding quest items must not
// become discardable as a side effect.
inline bool allow_quest_item_discard = false;
// Resolved once in init(). Null when the class did not resolve, and the hook
// then falls back to the original for EVERY item -- without it the container
// protection below could not be told apart from a plain item.
inline const Il2CppClass* compound_item_class = nullptr;

using can_discard_sig = bool (*)(Il2CppObject*);
inline can_discard_sig o_can_discard = nullptr;

inline bool hk_can_discard(Il2CppObject* instance) {
    if (!allow_quest_item_discard || !compound_item_class) return o_can_discard(instance);

    Il2CppObjectInstance self(instance);
    Il2CppObject* item = self.get_field<Il2CppObject*>("Item");
    if (!item || !item->klass) return false;
    Il2CppObjectInstance item_inst(item);
    if (!item_inst.call_or<Il2CppObject*>("get_Template", 0, nullptr)) return false;

    // The original's `item is CompoundItem`: IL2CPP isinst for a class type is
    // a walk of the single-inheritance chain, so the same walk here matches
    // subclasses too, not just the exact class.
    for (const Il2CppClass* c = item->klass; c; c = c->parent) {
        if (c == compound_item_class) return o_can_discard(instance);
    }
    return true;
}

inline bool big_grid = false;

using get_grid_size_sig = intvec2 (*)(Il2CppObject*, Il2CppString*, const MethodInfo*);
inline get_grid_size_sig o_get_grid_size;

inline intvec2 hk_get_grid_size(Il2CppObject* instance, Il2CppString* profile_id, const MethodInfo* method) {
    const intvec2 res = o_get_grid_size(instance, profile_id, method);

    if (big_grid)
    {
        logger::debug("Changing Transit Grid Size");
        // IntVec2(0xA, 0xA)
        return {0xA, 0xA};
    }

    return res;
}

using local_raid_ended_sig = Il2CppObject* (*)(Il2CppObject*, Il2CppObject*, Il2CppObject*, Il2CppArray*,
    unity::dict<Il2CppString*, Il2CppArray*>*);
inline local_raid_ended_sig o_local_raid_ended;

inline Il2CppObject* hk_local_raid_ended(Il2CppObject* instance, Il2CppObject* settings, Il2CppObject* results,
    Il2CppArray* lost_insured_items,
    unity::dict<Il2CppString*, Il2CppArray*>* transfer_items) {
    // FIRST, before our own logging and before o_local_raid_ended runs. This is the
    // game's own "the raid is over" call, so it is the earliest point at which we can
    // honestly know the world is going away -- and that is the entire value of an
    // event-driven edge over polling InGameStatus.InRaid once a frame.
    //
    // Why it matters, measured 2026-10-03 22:57:09.841 on build 6AC13F71: the exfil
    // crash. Our "Local Raid Ended" line below is the last thing known to have executed
    // before the process died, so this hook is as early as the flag can be cleared. The
    // polled flag was still TRUE through the teardown, hk_game_world_update kept
    // dispatching, and AimbotModule kept projecting bones through resolve_esp_camera
    // against a world that had already gone (the resolver's own cam-choice dist_mean_m
    // went 1.30 m -> 2.04 m in the final minute, and resolve_esp_camera peaked at 9.0 ms
    // against a 9.8 us mean). An uncaught C++ exception from GameAssembly ended it.
    //
    // Note it also clears the two region memos, via game_state::set_in_raid. That is
    // deliberate and not a side effect to be minimised: those caches hold VirtualQuery
    // regions verified against the objects THIS raid owned, and after this point the game
    // is reusing that memory. Left un-cleared they answer "readable" for a different
    // object, which is harder to diagnose than a crash.
    game_state::on_local_raid_ended_event();

    logger::debug("Local Raid Ended");
    // Guarded so the managed-header reads below are not evaluated when the Debug Log
    // toggle is off (arguments are evaluated before the variadic overload's own guard),
    // and null-safe so a null parameter from the game logs 0 instead of faulting at exfil.
    if (logger::debug_enabled()) {
        logger::debug("Insured Items: {}", lost_insured_items ? lost_insured_items->max_length : 0);
        logger::debug("Transfer Items: {}", transfer_items ? transfer_items->m_i_count : 0);
    }

    // Drop any pending world-drop bundle-load retry -- the raid is over.
    g_pending_drop = {};


    // Exfil/raid end complete — disarm the transit guard so subsequent menu-initiated
    // transits (Transit -> Exfil -> Infil) aren't blocked by a stale load window.
    always_on::raid_start_guard_disarm("hk_local_raid_ended");

    // Print out json for transited items
    /*
    for (int i = 0; i < transfer_items->m_i_count; ++i)
    {
        logger::debug("  " + il2utils::conv_string(transfer_items->get_key_by_index(i)));
        logger::debug("  " + std::to_string(transfer_items->get_value_by_index(i)->max_length));
        for (size_t j = 0; j < transfer_items->get_value_by_index(i)->max_length; ++j)
        {
            Il2CppObjectInstance flat_item(
                reinterpret_cast<Il2CppObject**>(&transfer_items->get_value_by_index(i)->data)[j]);
            const auto unparsed_data_ptr = flat_item.get_field<Il2CppObject*>("upd");
            if (!unparsed_data_ptr) continue;
            Il2CppObjectInstance unparsed_data(unparsed_data_ptr);
            const auto jtoken_ptr = unparsed_data.get_field<Il2CppObject*>("JToken");
            if (!jtoken_ptr) continue;
            Il2CppObjectInstance jtoken(jtoken_ptr);
            logger::debug("      " + il2utils::conv_string(
                jtoken.get_method<Il2CppString*(*)(Il2CppObject*)>("ToString", 0)(jtoken.get_instance())));
        }
    }
    */

    action_ring::record("forward o_local_raid_ended", reinterpret_cast<uintptr_t>(instance), 0);
    return o_local_raid_ended(instance, settings, results, lost_insured_items, transfer_items);
}

class ItemModule : public Module
{
  public:
    ItemModule();


    // Search items by name (FR/EN) with autocomplete; clicking a result fills item_id.
    // Quest items are listed here (hide_quest_items=false): the Create path
    // re-routes them to the quest inventory, never into the gear or the world.
    ItemSearchValue* item_search;
    TextboxValue* item_id;
    // Which stored build of the selected template to spawn. Option 0 is the
    // game's own default (whatever `_itemPresets` holds for that template,
    // which is what the spawner has always used); the rest are that template's
    // named builds from `_itemNamedPresets`. The rows are rebuilt whenever the
    // selected item changes -- see refresh_presets / apply_preset_options.
    SelectValue* item_preset;
    // Where a created item goes. The menu exposes only equipment placement now,
    // so this is always 0; old saved 1/2 values are clamped to the first option.
    SelectValue* item_drop_mode;
    SelectValue* item_slot;
    CheckboxValue* override_max_amount;
    IntTextboxValue* amount;
    CheckboxValue* fir;
    CheckboxValue* replace_slot;
    // Legacy world-drop-only option; the menu no longer exposes world drops,
    // so the constructor hides this value.
    CheckboxValue* apply_physics;

    // 2 buttons per row (window is too narrow for a single line of 5).
    ActionRowValue* create_item;       // row 1 col 1
    ActionRowValue* create_quest_item; // row 1 col 2
    ActionRowValue* transit_item;      // row 2 col 1
    // Mark existing inventory items as Found-in-Raid (SpawnedInSession).
    ActionRowValue* mark_backpack_fir; // row 2 col 2
    ActionRowValue* mark_all_gear_fir; // row 3 col 1

    CheckboxValue* no_slot_limits;

    CheckboxValue* increased_transfer_size;

    // Lets the player discard (destroy) quest items from the context menu; the
    // game's own destroy confirmation still asks first. See hk_can_discard.
    CheckboxValue* allow_quest_discard;

    bool queue_create_item = false;
    bool queue_create_quest_item = false;
    bool queue_transit_item = false;
    bool queue_mark_backpack_fir = false;
    bool queue_mark_all_gear_fir = false;
    // 0 = into the equipment slots, 1 = at the player's feet, 2 = in front of
    // them. Captured from item_drop_mode at button time (see
    // create_item_impl) and consumed in gameworld_update. Only meaningful when
    // queue_create_item is set.
    int queue_drop_mode = 0;
    // Captured from apply_physics at button time (create_item_impl), carried to
    // gameworld_update and into the pending drop so a bundle-load retry keeps
    // the player's choice. 1 = apply physics (default), 0 = freeze in place.
    int queue_apply_physics = 1;
    // Which stored build to spawn, captured with the other queue values on the
    // render thread (create_item_impl) and consumed in gameworld_update. -1
    // means the game's own default. The name rides along because the source
    // index is a position in the game's list: it is checked against the entry
    // it points at before the swap, so a list that changed between the click
    // and the spawn falls back to the default instead of spawning a build
    // nobody chose.
    int queue_preset_source_index = -1;
    std::string queue_preset_name;

    // The preset dropdown's data, as published from the game thread.
    //
    // Same shape as spawn_status below and for the same reason: the list is
    // read from IL2CPP on the game thread (gameworld_update) and turned into
    // rows on the render thread (application_update), and neither may touch
    // the other's storage. `list`/`list_size` are the staleness keys -- the
    // game's List<ItemNamedPreset> object and its live count -- so a refresh
    // is a pointer and an int, not a walk of every saved build.
    struct preset_snapshot
    {
        std::string template_id;
        std::vector<item_presets::named_preset> presets;
        Il2CppObject* list = nullptr;
        size_t list_size = 0;
    };
    mutable std::mutex preset_mutex_;
    std::shared_ptr<const preset_snapshot> preset_snapshot_;
    // What the menu currently has selected, written by the render thread so
    // the game thread never reads a ConfigValue that ImGui may be editing.
    std::string preset_requested_template_;
    ULONGLONG preset_read_ms_ = 0;

    // Game thread. Re-reads the named presets when the selected template or
    // the game's list changed; throttled to 4 Hz because it reads managed
    // memory and builds strings.
    void refresh_presets();

    // Render thread. Turns a newly published snapshot into dropdown rows,
    // keeping the current row when only the list changed and resetting to the
    // default when the item did. A frame that published nothing does nothing.
    void apply_preset_options();

    // Render thread only. `preset_applied_` is the snapshot the rows were built
    // from, held so the comparison is by IDENTITY: a frame that published
    // nothing is one pointer compare instead of a rebuild of every label, and
    // holding it alive is what stops the allocator from handing a later
    // snapshot the same address (which would read as "unchanged").
    std::vector<item_presets::option> preset_options_;
    std::vector<std::string> preset_labels_;
    std::string preset_labels_template_;
    std::shared_ptr<const preset_snapshot> preset_applied_;

    // The outcome of the last world-spawn attempt, published to the render
    // thread.
    //
    // Same shape as TeleportModule's destination_snapshot: a mutex and an
    // immutable snapshot behind a shared_ptr, because the status is written on
    // the GAME thread (gameworld_update) and read on the RENDER thread
    // (draw_menu_extra). A plain std::string member reassigned on one thread
    // and read on the other is a use-after-free on the string heap, not a
    // stale read -- the same hazard TeleportModule's comment records.
    struct spawn_status
    {
        enum class kind : std::uint8_t
        {
            none,    // nothing attempted yet
            ok,      // spawned into the world
            loading, // the prefab bundle is not loaded; a load was requested
            failed,  // not spawned, and here is why
        };
        kind k = kind::none;
        std::string text;
        // A second line drawn under `text`, in amber. Kept separate from `text`
        // because ImGui::TextColored does not split on '\n', and because the
        // spawn itself can have succeeded -- an item that arrived without its
        // stack-slot contents still belongs in the backpack.
        std::string note;
    };
    mutable std::mutex spawn_status_mutex_;
    std::shared_ptr<const spawn_status> spawn_status_{
        std::make_shared<const spawn_status>() };

    void publish_spawn_status(spawn_status::kind k, std::string text);

    // Game thread. True when the item just built has a stack slot with declared
    // capacity and nothing in it -- the ammo box that arrives 0/120 because
    // GetPresetItem found no stored preset and fell back to a bare CreateItem.
    // Fills content_note_ (cleared when there is nothing to report) and warns
    // once per template, so a spawner session does not repeat the same line.
    void note_empty_contents(const std::string& template_id, Il2CppObject* item);

    // Game thread only. Set by note_empty_contents immediately after an item is
    // created, read by publish_spawn_status on the same thread, and cleared at
    // the start of every create request so a failure that happened BEFORE any
    // item existed cannot inherit the previous attempt's note.
    std::string content_note_;

    void draw_menu_extra() override;

    void sync_item_controls_lock();

    void create_item_impl();

    void create_quest_item_impl();

    void transit_item_impl();

    void mark_backpack_fir_impl();

    void mark_all_gear_fir_impl();

    // Item.SpawnedInSession / set_SpawnedInSession (FiR flag in EFT).
    static int set_item_fir(Il2CppObject* item, const bool value = true);

    // Mark root container + every nested item (grids/slots) as FiR.
    static int mark_container_tree_fir(Il2CppObject* root);

    // EquipmentSlot: Backpack=4, Secure=5, TacticalVest=6, Pockets=8 (same as spawn_quest_item).
    static int mark_equipment_slots_fir(Il2CppObjectInstance& equipment, const int* slots, const int slot_count);


    void application_update() override;

    static void exec_transit_item(Il2CppObjectInstance game_world_instance, Il2CppObjectInstance main_player,
        Il2CppObject* item);

    void gameworld_update(const Il2CppClass* game_world_class, Il2CppObjectInstance game_world_instance,
        Il2CppObjectInstance main_player) override;

    void init() override;
};
