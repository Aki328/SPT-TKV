#include "common.h"
#include "ItemModule.h"

#include "../game_log_mirror.h"
#include "../game_log_mirror_hooks.h"
#include "../item_contents.h"
#include "../drop_collision_probe.h"
#include "../pool_loader.h"
#include "../loot_physics.h"
// For WorldModule::resolve_ground_destination / ground_probe, the navmesh probe
// the "in front of me" drop snaps onto so it lands on floor instead of through
// it. One shared probe, not a second copy of the navmesh query.
#include "WorldModule.h"

#include <cstring>
#include <unordered_set>

namespace {
// Defined with its siblings further down ("item presets"), where the swap's
// rationale sits beside the code it justifies. Declared here because
// refresh_presets is defined above that block.
std::vector<item_presets::named_preset> read_named_presets(Il2CppObject* list_obj,
    const std::string& template_id);
}

ItemModule::ItemModule() : Module("Item Spawner", ItemSpawnerEditor, "item_spawner_mod"),
                           item_search(conf(new ItemSearchValue("search_item_txt", [this](const std::string& id) { item_id->set(id); }, /*hide_quest_items=*/false))), item_id(conf(new TextboxValue("", "item_id_txt"))), item_preset(conf(new SelectValue(0, {"item_preset_default"}, "item_preset_sel"))), item_drop_mode(conf(new SelectValue(0, {"drop_inv_sel"}, "drop_mode_sel"))), item_slot(conf(new SelectValue(4, {"primary_weapon_sel", "secondary_weapon_sel", "holster_sel", "melee_sel", "backpack_sel", "secure_container_sel", "rig_sel", "armor_sel", "pockets_sel", "eyewear_sel", "face_cover_sel", "headwear_sel", "earpiece_sel", "dog_tag_sel", "armband_sel"}, "item_slot_sel"))), override_max_amount(conf(new CheckboxValue(false, "override_max_amount_cb"))), amount(conf(new IntTextboxValue(1, "item_amount_txt"))), fir(conf(new CheckboxValue(true, "found_in_raid_cb"))), replace_slot(conf(new CheckboxValue(false, "replace_slot_cb"))), apply_physics(conf(new CheckboxValue(true, "apply_physics_cb"))), create_item(conf(new ActionRowValue([&] { create_item_impl(); }, "create_item_btn"))), create_quest_item(conf(new ActionRowValue([&] { create_quest_item_impl(); }, "create_quest_item_btn", true))), transit_item(conf(new ActionRowValue([&] { transit_item_impl(); }, "transit_item_btn"))), mark_backpack_fir(conf(new ActionRowValue([&] { mark_backpack_fir_impl(); }, "mark_backpack_fir_btn", true))), mark_all_gear_fir(conf(new ActionRowValue([&] { mark_all_gear_fir_impl(); }, "mark_all_gear_fir_btn"))), no_slot_limits(conf(new CheckboxValue(false, "no_slot_limits_cb"))), increased_transfer_size(conf(new CheckboxValue(false, "increased_transfer_size_cb"))), allow_quest_discard(conf(new CheckboxValue(false, "allow_quest_discard_cb"))) {
    // The three buttons are visible again. They were hidden with no card of
    // their own to go to, and the queue flags they set really are consumed
    // (ItemModule.cpp:216-223, :557-583), so "create a quest item", "transit
    // an item" and "mark the backpack FIR" were live operations with no
    // button anywhere.
    allow_quest_discard->set_tooltip("allow_quest_discard_tip");
    apply_physics->set_hidden_in_owner_menu(true);
}

void ItemModule::sync_item_controls_lock() {
    constexpr bool unlocked = true;
    const auto dis = [](ConfigValue* v, const bool disabled) { v->set_disabled(disabled); };
    dis(item_search, !unlocked);
    dis(item_id, !unlocked);
    dis(item_preset, !unlocked);
    dis(item_drop_mode, !unlocked);
    dis(item_slot, !unlocked);
    dis(override_max_amount, !unlocked);
    dis(amount, !unlocked);
    dis(fir, !unlocked);
    dis(replace_slot, !unlocked);
    dis(apply_physics, !unlocked);
    create_item->set_disabled(!unlocked);
    create_quest_item->set_disabled(!unlocked);
    transit_item->set_disabled(!unlocked);
    mark_backpack_fir->set_disabled(!unlocked);
    mark_all_gear_fir->set_disabled(!unlocked);
    dis(allow_quest_discard, !unlocked);
}

void ItemModule::create_item_impl() {
    if (!game_state::is_in_raid) return;
    // The drop choice is read HERE, on the render thread, and carried to
    // gameworld_update as a plain int -- the same queue-and-execute pattern the
    // module already uses, so gameworld_update never touches a ConfigValue
    // while the menu is drawing one.
    queue_drop_mode = item_drop_mode->get_value();
    // Same pattern for physics: read here on the render thread, carried to
    // gameworld_update as a plain int so the game thread never touches a
    // ConfigValue while the menu is drawing one.
    queue_apply_physics = apply_physics->get_value() ? 1 : 0;
    // Same pattern for the build. The name is carried beside the index because
    // the index is a position in the game's own list: the spawn re-checks that
    // the entry still IS this build before borrowing it.
    const int preset_row = item_preset->get_value();
    queue_preset_name.clear();
    queue_preset_source_index = item_presets::source_index_at(preset_options_, preset_row);
    if (queue_preset_source_index >= 0
        && static_cast<size_t>(preset_row) < preset_options_.size())
        queue_preset_name = preset_options_[static_cast<size_t>(preset_row)].name;
    queue_create_item = true;
}

void ItemModule::create_quest_item_impl() {
    if (!game_state::is_in_raid) return;
    queue_create_quest_item = true;
}

void ItemModule::transit_item_impl() {
    if (!game_state::is_in_raid) return;
    queue_transit_item = true;
}

void ItemModule::mark_backpack_fir_impl() {
    if (!game_state::is_in_raid) return;
    queue_mark_backpack_fir = true;
}

void ItemModule::mark_all_gear_fir_impl() {
    if (!game_state::is_in_raid) return;
    queue_mark_all_gear_fir = true;
}

int ItemModule::set_item_fir(Il2CppObject* item, const bool value) {
    if (!eft_api::is_il2cpp_object_likely_valid(item) || !item->klass) return 0;
    Il2CppObjectInstance inst(item);
    if (const auto set_fn = inst.get_method<void (*)(Il2CppObject*, bool)>("set_SpawnedInSession", 1, false))
    {
        set_fn(item, value);
        return 1;
    }
    // Backing field fallback (dump: <SpawnedInSession>k__BackingField on Item).
    if (FieldInfo* f = il2utils::resolve_field(item->klass, "<SpawnedInSession>k__BackingField"))
    {
        if (il2utils::try_write_field(item, f, value))  // ABI-ATTR(D): resolve_field()->offset write — hardened via try_write_field
            return 1;
    }
    return 0;
}

int ItemModule::mark_container_tree_fir(Il2CppObject* root) {
    if (!eft_api::is_il2cpp_object_likely_valid(root)) return 0;
    int n = set_item_fir(root, true);
    std::vector<Il2CppObject*> items;
    items.reserve(64);
    eft_api::collect_compound_items_recursive(root, items);
    for (Il2CppObject* it : items)
        n += set_item_fir(it, true);
    return n;
}

int ItemModule::mark_equipment_slots_fir(Il2CppObjectInstance& equipment, const int* slots, const int slot_count) {
    int total = 0;
    for (int i = 0; i < slot_count; ++i)
    {
        Il2CppObject* slot_obj = equipment.call_or<Il2CppObject*>(
            "GetSlot", 1, nullptr, slots[i]);
        if (!slot_obj) continue;
        Il2CppObjectInstance slot(slot_obj);
        Il2CppObject* contained = slot.call_or<Il2CppObject*>(
            "get_ContainedItem", 0, nullptr);
        if (!contained) continue;
        total += mark_container_tree_fir(contained);
    }
    return total;
}


void ItemModule::application_update() {
    TA_ZONE_N("item::application_update");
    sync_item_controls_lock();
    no_limit = no_slot_limits->get_value();
    big_grid = increased_transfer_size->get_value();
    allow_quest_item_discard = allow_quest_discard->get_value();
    // The game thread must not read the textbox while ImGui can be editing it,
    // so the selected id is handed over here and read under the same lock the
    // snapshot is published with.
    {
        std::lock_guard<std::mutex> lock(preset_mutex_);
        preset_requested_template_ = item_id->get();
    }
    apply_preset_options();
}

void ItemModule::refresh_presets()
{
    const ULONGLONG now = GetTickCount64();
    if (now - preset_read_ms_ < kPresetPollIntervalMs) return;
    preset_read_ms_ = now;
    if (!item_factory) return;

    std::string template_id;
    std::shared_ptr<const preset_snapshot> current;
    {
        std::lock_guard<std::mutex> lock(preset_mutex_);
        template_id = preset_requested_template_;
        current = preset_snapshot_;
    }

    Il2CppObjectInstance factory_instance(item_factory);
    Il2CppObject* list_obj = factory_instance.get_field<Il2CppObject*>("_itemNamedPresets");
    if (!list_obj)
    {
        // Once per session: a null here means the FIELD did not resolve, not
        // that the player owns no builds -- the two are indistinguishable from
        // the dropdown, and only one of them is a bug.
        static bool reported_null_presets = false;
        if (!reported_null_presets)
        {
            reported_null_presets = true;
            logger::warn("item presets: ItemFactory._itemNamedPresets did not resolve -- "
                "the build dropdown will show the default row only");
        }
    }
    const size_t list_size = list_obj
        ? reinterpret_cast<unity::list*>(list_obj)->live_count()
        : 0;

    // A refresh is a pointer and an int compare: the list object is rebuilt (or
    // its live count moves) when a build is saved or deleted, and the selected
    // template changes on every search click. Walking every saved build at
    // 60 fps would read a managed string per preset for a list that changes
    // a handful of times a session.
    if (current && current->template_id == template_id && current->list == list_obj
        && current->list_size == list_size)
        return;

    auto snap = std::make_shared<preset_snapshot>();
    snap->template_id = template_id;
    snap->list = list_obj;
    snap->list_size = list_size;
    snap->presets = read_named_presets(list_obj, template_id);
    {
        std::lock_guard<std::mutex> lock(preset_mutex_);
        preset_snapshot_ = snap;
    }
}

void ItemModule::apply_preset_options()
{
    std::shared_ptr<const preset_snapshot> snap;
    {
        std::lock_guard<std::mutex> lock(preset_mutex_);
        snap = preset_snapshot_;
    }
    // Identity, not contents: the game thread publishes a NEW snapshot whenever
    // the template or the game's own list changed, and nothing else. Holding
    // the applied one alive is what makes its address unique, so a frame that
    // published nothing costs a pointer compare rather than a rebuild of every
    // label -- which at 60 fps would be a heap allocation and a string copy per
    // row per frame, on the render thread.
    if (snap == preset_applied_) return;
    preset_applied_ = snap;
    if (!snap) return;

    const bool same_item = snap->template_id == preset_labels_template_;
    const int selected_row = item_preset->get_value();
    const std::string selected = same_item && selected_row >= 0
            && static_cast<size_t>(selected_row) < preset_labels_.size()
        ? preset_labels_[static_cast<size_t>(selected_row)]
        : std::string();

    // Row 0's label is an i18n KEY: SelectValue translates every option as it
    // draws (translate_options is on for this widget). A build's own name is
    // passed through unchanged by i18n::tr when it is not in the table, which
    // is what should happen -- it is the player's name for that build, not a
    // string this mod owns.
    preset_options_ = item_presets::options_for(
        snap->template_id, snap->presets, "item_preset_default");

    preset_labels_.clear();
    preset_labels_.reserve(preset_options_.size());
    for (const item_presets::option& o : preset_options_) preset_labels_.push_back(o.label);
    std::vector<const char*> row_ptrs;
    row_ptrs.reserve(preset_labels_.size());
    for (const std::string& label : preset_labels_) row_ptrs.push_back(label.c_str());
    item_preset->set_options(row_ptrs);
    preset_labels_template_ = snap->template_id;

    // Same item: keep the row the player had, matched by LABEL -- the index is
    // a position in a list that may have grown a duplicate-name suffix. New
    // item: the build choice belonged to the previous template, so go back to
    // its default rather than carrying a name across items.
    if (!selected.empty())
    {
        for (size_t i = 0; i < preset_labels_.size(); ++i)
        {
            if (preset_labels_[i] == selected)
            {
                item_preset->set_value(static_cast<int>(i));
                return;
            }
        }
    }
    item_preset->set_value(0);
}

void ItemModule::exec_transit_item(Il2CppObjectInstance game_world_instance, Il2CppObjectInstance main_player,
    Il2CppObject* item) {
    Il2CppObjectInstance transit_controller(
        game_world_instance.get_field<Il2CppObject*>("<TransitController>k__BackingField"));

    Il2CppObjectInstance transfer_items_controller(
        transit_controller.call_or<Il2CppObject*>("get_TransferItemsController", 0, nullptr));

    Il2CppString* player_id = main_player.call_or<Il2CppString*>("get_ProfileId", 0, nullptr);
    Il2CppObject* transit_stash_ptr = transfer_items_controller.call_or<Il2CppObject*>(
        "GetOrAddTransferContainer", 1, nullptr, player_id);

    transfer_items_controller.call_or_void<void (*)(Il2CppObject*, Il2CppObject*)>(
        "InitPlayerStash", 1, main_player.get_instance());

    Il2CppObjectInstance transfer_stash(transit_stash_ptr);

    Il2CppObjectInstance transfer_grid(
        transfer_stash.call_or<Il2CppObject*>("get_Grid", 0, nullptr));

    Il2CppObject* space = transfer_grid.call_or<Il2CppObject*>(
        "FindFreeSpace", 1, nullptr, item);

    if (space)
    {
        transfer_grid.call_or_void<void (*)(Il2CppObject*, Il2CppObject*, Il2CppObject*)>(
            "PlaceItem", 2, item, space);

        logger::debug("Moved Transit Item");
    }

    transfer_items_controller.call_or_void<void (*)(Il2CppObject*, Il2CppObject*)>(
        "MoveItemsFromTempStashToTransferStash", 1, main_player.get_instance());
}

// A drop position as one log-safe string.
//
// A helper rather than a second sprintf, because the two call sites must not be
// able to drift: when only the SUCCESS line carried coordinates, the refusal
// line had none, and that single asymmetry is what made the 2026-10-15
// refusals undiagnosable (see the refusal branch in gameworld_update).
static std::string format_drop(const unity::vector3& p) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.2f %.2f %.2f", p.x, p.y, p.z);
    return std::string(buf);
}

// Put an item into the player's gear: the chosen slot first, then the rest of
// the gear. Returns true if it went in.
//
// EXTRACTED, not copied, because the world-drop fallback needs the same
// placement the "into gear" mode does -- and a second copy of that loop is
// exactly how the two drifted before (the comment in the original block
// records the first copy's two defects: it indexed element [0] of Grids on
// every iteration, and it dereferenced Grids with no null check).
static bool place_into_gear(Il2CppObjectInstance& inventory, Il2CppObject* item,
    const int slot_index, const bool replace_slot)
{
    Il2CppObjectInstance equipment(inventory.get_field<Il2CppObject*>("Equipment"));
    if (!equipment.get_instance())
        return false;

    Il2CppObject* slot_obj = equipment.call_or<Il2CppObject*>(
        "GetSlot", 1, nullptr, slot_index);
    Il2CppObjectInstance equipment_slot(slot_obj);

    if (replace_slot)
    {
        if (!slot_obj)
            return false;
        equipment_slot.call_or_void<void (*)(Il2CppObject*, Il2CppObject*)>(
            "Add", 1, item);
        return true;
    }

    Il2CppObject* item_ptr = slot_obj
        ? equipment_slot.call_or<Il2CppObject*>("get_ContainedItem", 0, nullptr)
        : nullptr;
    if (item_ptr && place_item_in_grids(item_ptr, item))
        return true;

    // The rest of the gear: backpack, rig, secure, pockets.
    const int fallback_slots[] = {4, 6, 5, 8};
    for (const int s : fallback_slots)
    {
        if (s == slot_index) continue;
        Il2CppObject* other = equipment.call_or<Il2CppObject*>("GetSlot", 1, nullptr, s);
        if (!other) continue;
        Il2CppObjectInstance other_slot(other);
        Il2CppObject* other_contained = other_slot.call_or<Il2CppObject*>(
            "get_ContainedItem", 0, nullptr);
        if (!other_contained) continue;
        if (place_item_in_grids(other_contained, item))
            return true;
    }
    return false;
}

// True when the player has at least one storage container equipped (backpack,
// rig, secure container or pockets). "Into gear" placement in this mod only
// searches those four slots; a naked test loadout with none of them used to
// create the item and then silently (debug-only) fail every placement, which
// read as "the item spawner is broken".  The caller falls back to a world drop
// at the feet instead.
static bool player_has_storage_container(Il2CppObjectInstance& main_player) {
    if (!main_player.get_instance()) return false;
    Il2CppObjectInstance inventory_controller(
        main_player.get_field<Il2CppObject*>("_inventoryController"));
    if (!inventory_controller.get_instance()) return false;
    Il2CppObjectInstance inventory(
        inventory_controller.call_or<Il2CppObject*>("get_Inventory", 0, nullptr));
    if (!inventory.get_instance()) return false;
    Il2CppObjectInstance equipment(inventory.get_field<Il2CppObject*>("Equipment"));
    if (!equipment.get_instance()) return false;

    // EquipmentSlot: 4 backpack, 6 rig, 5 secure container, 8 pockets.
    const int storage_slots[] = {4, 6, 5, 8};
    for (const int slot_index : storage_slots) {
        Il2CppObject* slot_obj = equipment.call_or<Il2CppObject*>(
            "GetSlot", 1, nullptr, slot_index);
        if (!slot_obj) continue;
        Il2CppObject* contained = Il2CppObjectInstance(slot_obj)
            .call_or<Il2CppObject*>("get_ContainedItem", 0, nullptr);
        if (contained) return true;
    }
    return false;
}

// Where a world drop should land: at the player's feet, or 2.5 m in front of
// them.
//
// The position comes from the player's own transform rather than the camera on
// purpose -- the camera resolver is render-thread-cached (see the note in
// eft_api::resolve_esp_camera) and this runs on the GAME thread, so reading it
// here would race with the ESP.
//
// FORWARD IS FLATTENED TO XZ. The player transform's forward can carry pitch,
// and adding `forward * 2.5` then injects that pitch straight into the spawn Y
// (up to +-2.5 m) -- which is how an "in front" drop ended up inside the floor
// or floating in the air. WorldModule::try_teleport_pos_in_front flattens for
// the same reason; this does too.
//
// When `snap_to_ground` is set, the 2.5 m point is snapped onto the navmesh
// with WorldModule::resolve_ground_destination -- the same probe TP One/TP All
// use so a bot cannot be teleported off a ledge. That is what stops an "in
// front" drop over a ledge, railing or hole from spawning into empty air: the
// item lands on the nearest walkable floor. When there is no standable ground
// (looking off a roof), the drop falls back to the player's feet, which is
// ground by definition. The snap is skipped when the item is frozen (apply
// physics off): a frozen item hangs exactly where aimed, so it needs no floor.
//
// Extracted because the pre-check needs the position BEFORE it decides whether
// to create the item: the pending drop carries the position, and the position
// has to be known when the pending is armed.
static bool world_drop_position(Il2CppObjectInstance& main_player, const int mode,
    const bool snap_to_ground, unity::vector3& out_position)
{
    Il2CppObject* player_transform = nullptr;
    {
        Il2CppObject* player_go = unity::component_get_game_object(
            main_player.get_instance());
        player_transform = player_go ? unity::gameobject_get_transform(player_go) : nullptr;
    }
    if (!player_transform)
        return false;

    const unity::vector3 pos = unity::transform_get_pos(player_transform);
    out_position = pos;

    if (mode == 2)
    {
        // Flat XZ forward, 2.5 m out. A near-vertical forward (looking straight
        // up/down) flattens to ~zero, so fall back to +Z like the teleporter.
        unity::vector3 flat{0.f, 0.f, 1.f};
        {
            Il2CppObjectInstance pt(player_transform);
            const auto get_fwd = pt.get_method<unity::vector3* (*)(unity::vector3*, Il2CppObject*)>(
                "get_forward", 0, false);
            if (get_fwd)
            {
                unity::vector3 fwd{};
                get_fwd(&fwd, player_transform);
                flat = {fwd.x, 0.f, fwd.z};
                const float len = unity::length(flat);
                if (len > 1e-4f)
                {
                    flat.x /= len;
                    flat.z /= len;
                }
                else
                {
                    flat = {0.f, 0.f, 1.f};
                }
            }
        }
        out_position = out_position + flat * 2.5f;

        if (snap_to_ground)
        {
            unity::vector3 grounded{};
            const ground_probe probe =
                WorldModule::resolve_ground_destination(out_position, grounded);
            if (probe == ground_probe::ok)
            {
                // On the navmesh already; a hair of lift so the entity does not
                // start inside the floor (same reasoning as TP's navmesh lift).
                out_position = grounded.add({0.f, 0.05f, 0.f});
                return true;
            }
            // no_ground or unavailable: the point is over a void (or the probe
            // could not run). Fall back to the player's feet.
            out_position = pos;
        }
    }

    // A few centimetres up so the entity does not start inside the floor --
    // the game's own collision settles it from there.
    out_position = out_position.add({0.f, 0.10f, 0.f});
    return true;
}

// ---------------------------------------------------------------- item presets
//
// WHERE THE BUILDS LIVE, verified in the item dump (ItemFactory.cs:200-202 and
// the nested ItemNamedPreset at :163-171):
//
//   ItemPreset[] <SavedPresets>k__BackingField  0x18  (not read here)
//   Dictionary<MongoID, Item> _itemPresets      0x20  ONE build per template
//   List<ItemNamedPreset>     _itemNamedPresets 0x28  every saved build,
//                                                     {Item 0x10, Children
//                                                      0x18, Name 0x20}
//
// SetItemPresets (ItemFactory.txt:3482) fills both from the profile's saved
// presets: the dictionary gets the preset that names a template, the list
// keeps them all in game order. GetPresetItem (ItemFactory.txt:7322) looks the
// template up in the dictionary and clones whatever THAT entry holds -- so the
// spawner has only ever produced one build per template, and which one was
// never the player's choice.
//
// WHY THE SWAP. The clone is ItemExtensions.CloneItem, a generic method, which
// cannot be reached by name through il2cpp_class_get_method_from_name; calling
// GetPresetItem is the only route that yields an item with fresh ids. So the
// chosen build is borrowed into the dictionary entry for the width of ONE call
// and the original is put back immediately -- in place, BY INDEX, because the
// key is untouched and the buckets therefore do not move.
//
// WHY NO WRITE BARRIER. The borrowed item is the very object
// `_itemNamedPresets[i].Item` holds, so it is strongly reachable for the whole
// window. A barrier matters for a pointer only this slot would keep alive,
// which is not this case -- and the vendored il2cpp headers expose no
// gc-wbarrier entry point either.
//
// All of this runs on the game thread inside no __try (ModuleManager dispatches
// gameworld_update from a plain lambda, common_hooks.cpp:489-501), so the
// restore guard below is allowed to have a destructor.

namespace {

using preset_dict = unity::dict<mongo_id, Il2CppObject*>;

// The dictionary entry whose MongoID string is `template_id`, or -1.
int find_preset_entry(preset_dict* dict, const std::string& template_id)
{
    if (!dict || !dict->m_p_entries || template_id.empty()) return -1;
    const int n = static_cast<int>(dict->m_p_entries->max_length);
    preset_dict::entry* entries = dict->get_entry();
    if (!entries) return -1;
    for (int i = 0; i < n; ++i)
    {
        if (entries[i].m_i_hash_code < 0) continue;
        if (eft_api::mongo_id_string(entries[i].m_t_key) == template_id) return i;
    }
    return -1;
}

// Puts the dictionary's original value back whatever happens to the call.
class preset_borrow
{
  public:
    preset_borrow() = default;
    ~preset_borrow() { restore(); }
    preset_borrow(const preset_borrow&) = delete;
    preset_borrow& operator=(const preset_borrow&) = delete;

    bool arm(preset_dict* dict, const int index, Il2CppObject* borrowed)
    {
        if (!dict || !borrowed || !dict->index_in_range(index)) return false;
        original_ = dict->get_value_by_index(index);
        if (!dict->set_value_by_index(index, borrowed)) return false;
        dict_ = dict;
        index_ = index;
        return true;
    }

    void restore()
    {
        if (!dict_) return;
        dict_->set_value_by_index(index_, original_);
        dict_ = nullptr;
    }

  private:
    preset_dict* dict_ = nullptr;
    int index_ = -1;
    Il2CppObject* original_ = nullptr;
};

// The template's named builds in the game's order, with their list positions.
//
// Filtered HERE rather than by the caller: the template id is the one fact
// that decides membership, and reading a name the player can never be offered
// is a managed read for nothing. The dropdown's own filtering (empty names,
// duplicate labels) stays in module/item_presets.h, where it is tested.
std::vector<item_presets::named_preset> read_named_presets(Il2CppObject* list_obj,
    const std::string& template_id)
{
    std::vector<item_presets::named_preset> out;
    if (!list_obj || template_id.empty()) return out;

    auto* list = reinterpret_cast<unity::list*>(list_obj);
    const auto entries = eft_api::il2cpp_array_range<Il2CppObject*>(
        list->m_p_list_array, list->live_count());
    out.reserve(entries.size());

    // The game's own label for a stock build is
    // LocalizedValue(template ShortName key) + " " + LocalizedValue("Stock
    // build") (WeaponBuildsStorage.BuildFromPreset). The suffix is one lookup
    // per refresh, not per entry, and a language the table has no "Stock
    // build" row for falls back to the English literal -- the same string the
    // game shows in English.
    const std::string stock_suffix = eft_api::try_localize_exact_game_key("Stock build");
    const std::string stock_build = stock_suffix.empty() ? "Stock build" : stock_suffix;

    for (size_t i = 0; i < entries.size(); ++i)
    {
        Il2CppObject* entry = entries[i];
        if (!entry || !eft_api::is_il2cpp_object_likely_valid(entry)) continue;
        Il2CppObjectInstance inst(entry);
        const std::string entry_template =
            eft_api::try_get_item_template_id(inst.get_field<Il2CppObject*>("Item"));
        if (entry_template != template_id) continue;

        item_presets::named_preset rec;
        rec.name = eft_api::try_read_il2cpp_string(inst.get_field<Il2CppString*>("Name"));

        // An id-shaped Name is the build's PRESET id. The game's locale keys
        // preset names BY PRESET ID (verified 2026-11-02 against the RU
        // table: 5ebbff0841a637322117a5fb => "USASOC-II"), which is how the
        // builds browser shows "USASOC II" for a build saved from a preset.
        // The 2026-11-02 build instead composed ShortName + localized
        // "Stock build" for these (that key is the word "Default" in
        // English), so twelve M4A1 builds all read "M4A1 Default (N)".
        // Resolution order: the game's own name for the preset id, else the
        // browser's composed stock-build label, else no row (options_for
        // skips a row whose name and fallback are both empty).
        if (item_presets::detail::looks_like_mongo_id(rec.name))
        {
            if (const std::string preset_label = eft_api::try_localize_exact_game_key(rec.name);
                !preset_label.empty())
            {
                rec.fallback = preset_label;
            }
            else if (const std::string short_name =
                         eft_api::try_get_item_short_name_for_template_id(entry_template);
                     !short_name.empty())
            {
                rec.fallback = short_name + " " + stock_build;
            }
        }
        rec.template_id = entry_template;
        rec.source_index = static_cast<int>(i);
        out.push_back(std::move(rec));
    }

    // Once per template per session: the dropdown cannot be diagnosed from
    // "the names look wrong" alone. The three numbers that decide what the
    // player is offered are the raw list size, how many entries match the
    // selected template, and how many of those got a composed fallback label
    // (a row whose name is id-shaped AND whose fallback is empty is not
    // offered at all, by design). INFO, not WARN: these are the three numbers
    // that decide the offer, and a 0-match template is an ordinary state (no
    // saved builds for that template), not a fault.
    static std::unordered_set<std::string> reported_presets;
    if (reported_presets.insert(template_id).second)
    {
        int with_fallback = 0;
        for (const auto& rec : out)
            if (!rec.fallback.empty()) ++with_fallback;
        logger::info("item presets: " + std::to_string(entries.size())
            + " entries in _itemNamedPresets, " + std::to_string(out.size())
            + " match " + template_id + ", " + std::to_string(with_fallback)
            + " with a fallback label");
    }
    return out;
}

// A managed call that throws must not unwind through the spawn block.
// ... (comment moved with the definition) ...
// __try is illegal around destructible locals, so the guarded call is a tiny
// function whose arguments are all POD; the __except handler runs after the
// unwind and may build strings. `on_throw` is the fail-closed answer.
//
// Defined before create_item_from_preset because GetPresetItem itself can
// throw on a build where its preset internals changed; an unguarded throw
// aborted the entire spawn block before queue_create_item was cleared, which
// left the queue flag set and re-entered this path on every game tick (the
// 2026-12-28 item-spawner "does nothing" report).
template <typename R, typename Fn, typename... Args>
R managed_call(const char* what, Fn fn, R on_throw, Args... args) {
    R result = on_throw;
    bool threw = false;
    __try {
        result = fn(args...);
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        threw = true;
    }
    if (threw)
    {
        logger::warn("item spawn: the game threw inside this managed call -- "
            "the spawn continues without that step:");
        logger::warn(what);
    }
    return result;
}

// A fresh item from the game's own preset path, using `preset_source_index`
// when one was chosen. A refused or stale choice falls back to the game's
// default: spawning the build the game would have picked is right, spawning a
// build nobody selected is not.
Il2CppObject* create_item_from_preset(Il2CppObject* factory, const std::string& template_id,
    const int preset_source_index, const std::string& preset_name)
{
    Il2CppObjectInstance factory_instance(factory);
    const auto game_default = [&] {
        const auto get_preset = factory_instance.get_method<
            Il2CppObject* (*)(Il2CppObject*, Il2CppString*)>("GetPresetItem", 1, false);
        if (!get_preset)
            return (Il2CppObject*)nullptr;
        return managed_call("ItemFactory.GetPresetItem", get_preset,
            (Il2CppObject*)nullptr, factory,
            il2cpp::il2cpp_string_new(template_id.c_str()));
    };

    if (preset_source_index < 0) return game_default();

    // The row came from a snapshot taken on an earlier frame, and the game's
    // list is the authority. Verify the entry is still the build the player
    // chose -- same name, same template -- before swapping it in.
    Il2CppObject* list_obj = factory_instance.get_field<Il2CppObject*>("_itemNamedPresets");
    auto* list = reinterpret_cast<unity::list*>(list_obj);
    if (!list || !list->m_p_list_array
        || static_cast<size_t>(preset_source_index) >= list->live_count())
    {
        logger::warn("item spawn: preset row " + std::to_string(preset_source_index)
            + " (\"" + preset_name + "\") is gone from the game's list -- "
            "spawning " + template_id + "'s default build instead");
        return game_default();
    }

    const auto entries = eft_api::il2cpp_array_range<Il2CppObject*>(
        list->m_p_list_array, list->live_count());
    Il2CppObject* entry = entries[static_cast<size_t>(preset_source_index)];
    Il2CppObjectInstance entry_instance(entry);
    Il2CppObject* chosen = entry && eft_api::is_il2cpp_object_likely_valid(entry)
        ? entry_instance.get_field<Il2CppObject*>("Item")
        : nullptr;
    const std::string entry_name = chosen
        ? eft_api::try_read_il2cpp_string(entry_instance.get_field<Il2CppString*>("Name"))
        : std::string();
    const std::string entry_template =
        chosen ? eft_api::try_get_item_template_id(chosen) : std::string();
    if (!chosen || entry_name != preset_name || entry_template != template_id)
    {
        logger::warn("item spawn: preset row " + std::to_string(preset_source_index)
            + " no longer is \"" + preset_name + "\" of " + template_id
            + " (found \"" + entry_name + "\" of " + entry_template
            + ") -- spawning the default build instead");
        return game_default();
    }

    auto* presets = factory_instance.get_field<preset_dict*>("_itemPresets");
    const int index = find_preset_entry(presets, template_id);
    if (index < 0)
    {
        logger::warn("item spawn: " + template_id + " has no _itemPresets entry, so "
            "\"" + preset_name + "\" cannot be cloned -- spawning the default build instead");
        return game_default();
    }

    preset_borrow borrow;
    if (!borrow.arm(presets, index, chosen))
    {
        logger::warn("item spawn: could not borrow \"" + preset_name + "\" into "
            + template_id + "'s preset entry -- spawning the default build instead");
        return game_default();
    }
    Il2CppObject* item = game_default();
    borrow.restore();
    return item;
}

// A managed call that throws must not unwind through the spawn block.
// 2026-11-03, measured in Player.log: StackSlot.Add -> GetMaxAddCount throws
// NullReferenceException for items added to some ammo boxes' cartridges --
// and the SAME throw hits the game's OWN code (ObjectsFactory.Pools
// InitAndFillPools -> AssetsPool.Create -> StackSlot.Add while building the
// box's asset pool), so it is a game-side property of these templates, not a
// mod bug. Through our unguarded frame that throw was caught by the game's
// frame handler and the ENTIRE create path died between two log lines: the
// box "refused to spawn" with no error anywhere in our log.
//
// __try is illegal around destructible locals (AGENTS.md, MSVC C2712), so
// the guarded call is a tiny function whose arguments are all POD; the
// __except handler runs after the unwind and may build strings. `on_throw`
// is the fail-closed answer.
template <typename Fn, typename... Args>
bool managed_call_void(const char* what, Fn fn, Args... args) {
    bool threw = false;
    __try {
        fn(args...);
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        threw = true;
    }
    if (threw)
    {
        logger::warn("item spawn: the game threw inside this managed call -- "
            "the spawn continues without that step:");
        logger::warn(what);
    }
    return !threw;
}

// Discover every prefab bundle the game's loot-prefab builder needs for
// `item` AND its slotted children, asking the game to start loading any that
// are missing. out_paths receives the deduped bundle paths (loaded or not)
// for the pending drop to poll. Returns false when ANY was missing.
//
// WHY THIS EXISTS: ThrowItem -> ObjectsFactory.CreateItemAsync instantiates
// a prefab PER SLOTTED MOD (2026-11-02 game-mirror: AssembleMods ->
// AttachMods -> ... -> InstantiateWithoutPool -> "bundle is not loaded"),
// while the spawn pre-check only loads the ROOT template's bundle + pool.
// Every preset weapon refused until each mod's bundle happened to be loaded,
// and each refusal was a multi-thousand-frame exception -- the storm that
// lagged the raid unplayable. The drop has to wait for ALL of them.
//
// SLOT TREE ONLY: preset builds keep their children in Slots; grid contents
// and stack-slot contents ride the parent's own prefab, so grids and stack
// slots are not walked. The depth and size caps are fail-closed, not
// expectations -- a preset is a dozen mods deep at most.
bool ensure_child_bundles(Il2CppObject* game_world, Il2CppObject* item,
    std::vector<std::string>& out_paths)
{
    out_paths.clear();
    if (!game_world || !eft_api::is_il2cpp_object_likely_valid(item)) return true;

    std::vector<std::pair<Il2CppObject*, int>> walk{{item, 0}};
    std::unordered_set<std::string> seen;
    while (!walk.empty())
    {
        const auto [current, depth] = walk.back();
        walk.pop_back();
        if (depth > 24 || out_paths.size() >= 128) continue;

        Il2CppArray* slots = eft_api::try_get_array_field(current, "Slots");
        const auto slot_objs = eft_api::il2cpp_array_range<Il2CppObject*>(slots);
        for (size_t i = 0; i < slot_objs.size(); ++i)
        {
            Il2CppObject* slot_obj = slot_objs[i];
            if (!slot_obj || !eft_api::is_il2cpp_object_likely_valid(slot_obj)) continue;
            Il2CppObjectInstance slot_inst(slot_obj);
            Il2CppObject* contained = slot_inst.call_or<Il2CppObject*>(
                "get_ContainedItem", 0, nullptr);
            if (!contained || !eft_api::is_il2cpp_object_likely_valid(contained)) continue;

            const std::string path =
                game_items::prefab_path_by_id(eft_api::try_get_item_template_id(contained));
            if (!path.empty() && seen.insert(path).second)
                out_paths.push_back(path);
            walk.push_back({contained, depth + 1});
        }
    }

    bool all_ready = true;
    for (const std::string& path : out_paths)
    {
        if (!bundle_loader::is_loaded(game_world, path))
        {
            bundle_loader::request_load(game_world, path);
            all_ready = false;
        }
    }
    return all_ready;
}

// Fill empty stack slots (Cartridges on AmmoBox / Magazine) with the
// template's declared ammo. Reads each slot's Filters to learn which ammo
// template to create, then creates a full stack and adds it. An unreadable
// Count (the accessor throws on some box templates) counts as UNKNOWN and the
// fill proceeds -- the ammo comes from the slot's own Filters and Add checks
// compatibility itself -- falling back to a direct insert into the slot's
// _items when the checked Add throws. Fails closed: anything unresolvable
// leaves the slot as-is, and note_empty_contents below still reports whatever
// remains empty.
void fill_empty_stack_slots(Il2CppObject* item)
{
    if (!eft_api::is_il2cpp_object_likely_valid(item) || !item->klass || !item_factory)
        return;

    // The ONE klass-ancestry walk answers both gate questions.
    //
    // Only two runtime families carry stack slots (item_contents.h): AmmoBox
    // and Magazine -- the latter covering CylinderMagazine and
    // SpringDrivenCylinder. Everything else (rifles, rigs, meds) has no
    // cartridges to fill; bailing here without a word is right, because "a
    // weapon has no cartridges slot" is the normal case, not a failure.
    //
    // CylinderMagazine counts camoras, not cartridges: it overrides Count /
    // MaxCount to describe the camora set, and its rounds live in the camora
    // Slots, which this fill does not know how to reach. Loading the inherited
    // Cartridges stack slot instead would yield a cylinder whose slot holds
    // rounds while every camora is empty. SpringDrivenCylinder derives from
    // CylinderMagazine, so the one comparison covers both.
    bool carries_stack_slots = false;
    for (const Il2CppClass* klass = item->klass; klass; klass = klass->parent)
    {
        if (!klass->name) continue;
        if (std::strcmp(klass->name, "CylinderMagazine") == 0) return;
        if (std::strcmp(klass->name, "AmmoBox") == 0
            || std::strcmp(klass->name, "Magazine") == 0)
            carries_stack_slots = true;
    }
    if (!carries_stack_slots) return;

    // Once per klass per session: the 2026-11-02 session showed box spawns
    // producing NEITHER a fill line NOR an empty-contents note, and every
    // theory about why needed this one fact -- that the fill was entered for
    // this class at all.
    static std::unordered_set<std::string> reported_entry;
    if (reported_entry.insert(item->klass->name ? item->klass->name : "?").second)
        logger::warn(std::string("item spawn: stack-slot fill entered for ")
            + (item->klass->name ? item->klass->name : "?"));

    // One line per gate, once per session each: the 2026-11-02 session shipped
    // this fill with every failure silent, and "the box is still empty" was
    // all the log could say. The gates below now name themselves.
    static std::unordered_set<std::string> reported_fill;
    auto note_gate = [&](const char* gate) {
        if (reported_fill.insert(gate).second)
            logger::warn(std::string("item spawn: stack-slot fill bailed at ") + gate
                + " on a " + (item->klass->name ? item->klass->name : "?"));
    };

    Il2CppObjectInstance item_inst(item);

    const auto get_cartridges = item_inst.get_method<Il2CppObject* (*)(Il2CppObject*)>(
        "get_Cartridges", 0, false);
    if (!get_cartridges) { note_gate("get_Cartridges"); return; }

    // Every managed invocation below goes through managed_call(_void): a
    // throw becomes a named log line plus the fail-closed answer, never a
    // silent unwind through the spawn block. StackSlot.Add is the measured
    // thrower (see the helper's note); guarding only it and not its
    // neighbours would just move the silent death one line up.
    Il2CppObject* cartridges = managed_call(
        "AmmoBox.get_Cartridges", get_cartridges, (Il2CppObject*)nullptr, item);
    if (!cartridges || !eft_api::is_il2cpp_object_likely_valid(cartridges))
    {
        note_gate("Cartridges slot");
        return;
    }

    Il2CppObjectInstance slot_inst(cartridges);

    const int max_count = eft_api::try_get_field_int(cartridges, "MaxCount");
    if (max_count <= 0) { note_gate("MaxCount field"); return; }

    const auto get_count = slot_inst.get_method<int (*)(Il2CppObject*)>(
        "get_Count", 0, false);
    const int count = get_count
        ? managed_call("StackSlot.get_Count", get_count, -1, cartridges) : -1;
    // count > 0 is the only certain "already filled". 0 means empty; -1 means
    // the accessor threw (the 2026-11-03 box templates throw inside their item
    // enumeration) and the slot's state is UNKNOWN, not "non-zero". Bailing on
    // -1 was the exact line that left those boxes empty: the fill never reached
    // the Filters read. A slot that really holds rounds is still protected --
    // the ammo is built from the slot's own Filters and Add runs its own
    // compatibility/count check -- so an unknown count PROCEEDS, with one
    // diagnostic shot at the slot's raw state first: whether the throw means
    // "unreadable" or "broken" decides if the AddAtPosition fallback below can
    // work.
    if (count > 0) return;

    if (count < 0)
    {
        // Once per klass per session. StackSlot._items (StackSlot.cs:13) is the
        // List the throwing enumeration walks; a NULL there is a slot broken
        // game-side (no fill route can add to it), a live List with entries is
        // a slot the checked Add path simply cannot read.
        static std::unordered_set<std::string> reported_slot_state;
        const char* klass_name = item->klass->name ? item->klass->name : "?";
        if (reported_slot_state.insert(klass_name).second)
        {
            Il2CppObject* items = eft_api::try_get_field_object(cartridges, "_items");
            if (!items)
                logger::warn(std::string("item spawn: stack-slot fill: ") + klass_name
                    + "'s Cartridges _items List is NULL -- the slot is broken game-side, "
                    "no fill route can add to it");
            else
                logger::warn(std::string("item spawn: stack-slot fill: ") + klass_name
                    + "'s Cartridges _items List exists (size "
                    + std::to_string(eft_api::try_get_field_int(items, "_size"))
                    + ") -- the slot holds data the checked Add path cannot read; "
                    "trying the serializer route");
        }
    }

    // Read Filters → first filter → Filter[0] → ammo template id. Both arrays
    // go through the shared accessor (docs/ARRAY_ACCESS.md): it refuses a pointer
    // that is not a plausible, readable array before element 0 is touched.
    //
    // THE GETTER, NOT A FIELD: StackSlot.Filters is an auto-property, so its
    // storage is the compiler-generated `<Filters>k__BackingField` and
    // resolve_field("Filters") walks the field table by exact name only --
    // the 2026-11-02 build bailed here on every spawn and filled nothing
    // (verified against StackSlot.cs: Filters @0x30, get_Filters()).
    const auto get_filters = slot_inst.get_method<Il2CppArray* (*)(Il2CppObject*)>(
        "get_Filters", 0, false);
    if (!get_filters) { note_gate("get_Filters"); return; }
    auto* filters = managed_call("StackSlot.get_Filters", get_filters,
        (Il2CppArray*)nullptr, cartridges);
    const auto filter_objs = eft_api::il2cpp_array_elements<Il2CppObject*>(filters, 1);
    if (!filter_objs) { note_gate("Filters array"); return; }

    Il2CppObject* filter_obj = filter_objs[0];
    if (!filter_obj || !eft_api::is_il2cpp_object_likely_valid(filter_obj))
    {
        note_gate("Filters[0]");
        return;
    }

    Il2CppObjectInstance filter_inst(filter_obj);
    auto* filter_array = filter_inst.get_field<Il2CppArray*>("Filter");
    const mongo_id* filter_ids = eft_api::il2cpp_array_elements<mongo_id>(filter_array, 1);
    if (!filter_ids) { note_gate("Filter array"); return; }

    const std::string ammo_template_id = eft_api::mongo_id_string(filter_ids[0]);
    if (ammo_template_id.empty()) { note_gate("Filter[0] id"); return; }

    // Create the ammo item through the factory (bare CreateItem, same as the
    // fallback path for templates with no preset).
    Il2CppObjectInstance factory_instance(item_factory);
    const auto create_item = factory_instance.get_method<
        Il2CppObject* (*)(Il2CppObject*, Il2CppString*, Il2CppString*, Il2CppObject*)>(
        "CreateItem", 3, false);
    if (!create_item) { note_gate("CreateItem/3"); return; }

    Il2CppObject* ammo = managed_call("ItemFactory.CreateItem", create_item,
        (Il2CppObject*)nullptr, item_factory.get(),
        eft_api::cached_string(""),
        il2cpp::il2cpp_string_new(ammo_template_id.c_str()),
        (Il2CppObject*)nullptr);
    if (!ammo || !eft_api::is_il2cpp_object_likely_valid(ammo))
    {
        note_gate("CreateItem null");
        return;
    }

    // Fill the stack to capacity.
    Il2CppObjectInstance ammo_inst(ammo);
    ammo_inst.set_field("StackObjectsCount", max_count);

    // Add to the cartridges stack slot. Add() returns OperationResult, which we
    // don't need to inspect -- a failed compatibility check just leaves the
    // slot empty, and note_empty_contents will report it. A THROW is
    // different: without the guard it killed the whole spawn block silently
    // (2026-11-03, Player.log: GetMaxAddCount NullReferenceException).
    const auto add = slot_inst.get_method<void (*)(Il2CppObject*, Il2CppObject*, bool)>(
        "Add", 2, false);
    bool added = false;
    if (!add)
        note_gate("Add method");
    else
        added = managed_call_void("StackSlot.Add", add, cartridges, ammo, false);

    // THE DIRECT-INSERT FALLBACK, tried only when the checked path threw (or
    // did not resolve) -- never when Add ran clean, because overruling a clean
    // refusal would be a behaviour change.
    //
    // AddAtPosition was tried here first and is a DEAD END, measured
    // 2026-11-03: it returned clean, the slot still read 0/20, and the dump
    // says why. AddAtPosition stages into StackSlot._deserializationList
    // (field 0x20, SortedList<int,Item> -- AddAtPosition's ISIL calls
    // SortedList.AddElement on it), only FinalizeDeserialization drains that
    // list, and the drain calls the SAME checked Add that throws. Count reads
    // _items (field 0x18: StackSlot.get_Count sums StackObjectsCount over
    // _items), so a staged item is invisible to everything that asks.
    //
    // So this fallback performs the two effects a SUCCESSFUL Add leaves
    // behind: the ammo goes into the slot's own _items list, and the ammo's
    // CurrentAddress becomes the slot's address. Compatibility is not
    // re-checked: the ammo template came FROM this slot's own Filters, and
    // the check that throws cannot refuse what the filter names.
    if (!added)
    {
        Il2CppObject* items_list = eft_api::try_get_field_object(cartridges, "_items");
        // List<T>.Add MUST be called with its MethodInfo. It is a method on a
        // generic instance class, so IL2CPP's shared generic code reads the
        // hidden trailing MethodInfo* -- and a bare methodPointer call leaves
        // that slot as whatever was on the stack (Il2CppObjectInstance.h:83-88,
        // the 2026-10-08 Dictionary<object,object>::Add AV). The first cut
        // called it bare and it threw every time; StackSlot.Add's throw is the
        // game's own GetMaxAddCount NRE, but this one was ours.
        const MethodInfo* list_add_mi = nullptr;
        using list_add_t =
            il2utils::with_methodinfo_t<void (*)(Il2CppObject*, Il2CppObject*)>;
        const list_add_t list_add = items_list && items_list->klass
            ? il2utils::get_method<list_add_t>(
                  items_list->klass, "Add", 1, false, true, &list_add_mi)
            : nullptr;
        if (!items_list)
            note_gate("Cartridges _items");
        else if (!list_add || !list_add_mi)
            note_gate("List<Item>.Add");
        else if (!managed_call_void(
                     "List<Item>.Add", list_add, items_list, ammo, list_add_mi))
            note_gate("List<Item>.Add call");
        else
        {
            const auto create_address = slot_inst.get_method<Il2CppObject* (*)(Il2CppObject*)>(
                "CreateItemAddress", 0, false);
            const auto set_address = ammo_inst.get_method<
                void (*)(Il2CppObject*, Il2CppObject*)>("set_CurrentAddress", 1, false);
            if (create_address && set_address)
            {
                Il2CppObject* address = managed_call("StackSlot.CreateItemAddress",
                    create_address, (Il2CppObject*)nullptr, cartridges);
                if (address)
                    (void)managed_call_void("Item.set_CurrentAddress", set_address,
                        ammo, address);
            }
            added = true;
        }
    }

    // The insertion is worth a line only if the slot agrees. get_Count is the
    // same accessor the box's UI and note_empty_contents read.
    if (added)
    {
        const int after = get_count
            ? managed_call("StackSlot.get_Count", get_count, -1, cartridges) : -1;
        if (after > 0)
            logger::debug("item spawn: filled {} x{} into {}", ammo_template_id, max_count,
                (item->klass->name ? item->klass->name : "?"));
        else if (after == 0)
            logger::warn("item spawn: inserted " + ammo_template_id
                + " into the Cartridges slot of a "
                + (item->klass->name ? item->klass->name : "?")
                + ", but the slot still reads 0 rounds -- the fill did not take");
        else
            logger::warn("item spawn: inserted " + ammo_template_id
                + " into the Cartridges slot of a "
                + (item->klass->name ? item->klass->name : "?")
                + ", but StackSlot.get_Count threw, so the fill is unverified");
    }
}

} // namespace

void ItemModule::publish_spawn_status(spawn_status::kind k, std::string text)
{
    // Built on the game thread, handed to the render thread whole. The
    // snapshot is immutable and the shared_ptr swap is the publication, so the
    // reader never sees a half-written string.
    auto s = std::make_shared<spawn_status>();
    s->k = k;
    s->text = std::move(text);
    // The contents note belongs to the item this status is about, so it rides
    // along with it. Cleared here rather than in draw_menu_extra: the render
    // thread must not write game-thread state, and the next request starts by
    // clearing it anyway (gameworld_update).
    s->note = std::move(content_note_);
    content_note_.clear();
    {
        std::lock_guard<std::mutex> lock(spawn_status_mutex_);
        spawn_status_ = s;
    }
}

void ItemModule::note_empty_contents(const std::string& template_id, Il2CppObject* item)
{
    content_note_.clear();

    const std::vector<item_contents::stack_slot> slots = eft_api::read_item_stack_slots(item);
    if (!item_contents::any_came_empty(slots))
        return;

    const std::string summary = item_contents::empty_summary(slots);
    // The menu line. It says what arrived missing, and says that the game's own
    // spawns DO fill it -- otherwise "spawned with an empty cartridges 0/120"
    // reads as a failed spawn, which it is not: the item is in the backpack.
    content_note_ = "spawned with an empty " + summary
        + " -- the game's own spawns fill these, a bare item built from the template does not";

    // One log line per template per session. The menu note above is shown every
    // time; this is for the player who wants to see which templates are affected
    // without spawning two hundred of them.
    static std::unordered_set<std::string> reported_empty;
    if (!reported_empty.insert(template_id).second)
        return;

    const char* class_name =
        item && item->klass && item->klass->name ? item->klass->name : "?";
    logger::warn("item spawn: " + template_id + " (" + class_name + ") was created with "
        "an empty " + summary + " -- GetPresetItem applies a stored preset when the "
        "template has one, and the bare CreateItem it falls back to builds the "
        "containers empty (module/item_contents.h)");
}

void ItemModule::draw_menu_extra()
{
    // Render-thread only. The snapshot is taken under the lock and then read
    // outside it, so the lock is held for the pointer copy and not for the
    // string copy -- the snapshot itself never changes after it is published.
    std::shared_ptr<const spawn_status> s;
    {
        std::lock_guard<std::mutex> lock(spawn_status_mutex_);
        s = spawn_status_;
    }
    if (!s || s->k == spawn_status::kind::none)
        return;

    const ImVec4 colour = s->k == spawn_status::kind::ok
        ? ImVec4(0.35f, 0.85f, 0.45f, 1.f)
        : (s->k == spawn_status::kind::loading
            ? ImVec4(0.95f, 0.80f, 0.35f, 1.f)
            : ImVec4(0.95f, 0.45f, 0.40f, 1.f));
    ImGui::TextColored(colour, "%s", s->text.c_str());
    if (!s->note.empty())
        ImGui::TextColored(ImVec4(0.95f, 0.80f, 0.35f, 1.f), "%s", s->note.c_str());
}

void ItemModule::gameworld_update(const Il2CppClass* game_world_class, Il2CppObjectInstance game_world_instance,
    Il2CppObjectInstance main_player) {
    TA_ZONE_N("item::gameworld_update");
    sync_item_controls_lock();

    // The menu's build list, refreshed from the game's own saved presets. It
    // runs on the game thread because it reads IL2CPP objects, and publishes
    // an immutable snapshot for the render thread to turn into rows.
    refresh_presets();

    // Diagnostic hook for an automated end-to-end spawn test: setting
    // TA_TEST_SPAWN_ITEM=<template id> queues one Create request as soon as a
    // raid is live, without UI navigation. It is inert in normal use.
    if (game_state::is_in_raid.load(std::memory_order_acquire)) {
        static bool test_spawn_done = false;
        if (!test_spawn_done) {
            if (const char* env = std::getenv("TA_TEST_SPAWN_ITEM"); env && *env) {
                test_spawn_done = true;
                item_id->set(env);
                queue_drop_mode = item_drop_mode->get_value();
                queue_apply_physics = apply_physics->get_value() ? 1 : 0;
                queue_preset_source_index = -1;
                queue_preset_name.clear();
                queue_create_item = true;
                logger::info(std::format(
                    "item spawn: TA_TEST_SPAWN_ITEM queued id={} mode={}",
                    env, queue_drop_mode));
            }
        }
    }

    if (queue_mark_backpack_fir || queue_mark_all_gear_fir)
    {
        const bool all_gear = queue_mark_all_gear_fir;
        queue_mark_backpack_fir = false;
        queue_mark_all_gear_fir = false;

        Il2CppObjectInstance inventory_controller(
            main_player.get_field<Il2CppObject*>("_inventoryController"));
        if (inventory_controller.get_instance())
        {
            Il2CppObjectInstance inventory(
                inventory_controller.call_or<Il2CppObject*>("get_Inventory", 0, nullptr));
            Il2CppObjectInstance equipment(inventory.get_field<Il2CppObject*>("Equipment"));

            int marked = 0;
            if (all_gear)
            {
                // Backpack, secure, rig, pockets + weapons on body (mags/mods get recursive FiR).
                const int slots[] = {0, 1, 2, 3, 4, 5, 6, 8};
                marked = mark_equipment_slots_fir(equipment, slots, 8);

                // Profile.SetSpawnedInSession(true) marks profile-level session flag if available.
                // get_Profile is a pure field return (`mov rax,[rcx+0AB0h]; ret`):
                // read Player._profile directly.
                if (Il2CppObject* mp = main_player.get_instance())
                {
                    Il2CppObject* profile = *reinterpret_cast<Il2CppObject**>(
                        reinterpret_cast<uintptr_t>(mp)
                        + game_structs::Player::profile);
                    if (profile)
                    {
                        Il2CppObjectInstance prof(profile);
                        if (const auto set_all = prof.get_method<void (*)(Il2CppObject*, bool)>(
                                "SetSpawnedInSession", 1, false))
                            set_all(profile, true);
                    }
                }
            }
            else
            {
                const int backpack_slot = 4;
                marked = mark_equipment_slots_fir(equipment, &backpack_slot, 1);
            }

            logger::debug("{} FiR marked items: {}", all_gear ? "All gear" : "Backpack", marked);
        }
    }

    // THE PENDING-DROP RETRY. It is HERE, as a top-level per-frame block, and
    // that placement is the whole point.
    //
    // It used to live inside `if (queue_create_item || ...)`, which meant it
    // only ran when the player pressed Create AGAIN. The bundle load is async
    // and takes seconds, so the retry -- the thing that actually places the
    // item once the bundle is ready -- was never reached: the 2026-10-20 log
    // shows the load being requested at 14:44:36 and the next interaction
    // with it at 14:44:42, with six seconds of nothing in between and no
    // attempt to use the bundle that had by then loaded.
    //
    // A retry that only runs when the user clicks again is not a retry.
    if (g_pending_drop.active)
    {
        // Give up eventually. A bundle that is never going to load must not
        // leave a pending drop for the rest of the raid.
        const ULONGLONG waited = GetTickCount64() - g_pending_drop.requested_ms;
        const ULONGLONG since_poll = GetTickCount64() - g_pending_drop.last_poll_ms;
        if (waited > static_cast<ULONGLONG>(bundle_state::kMaxWaitMs))
        {
            logger::error("item spawn: gave up waiting for bundle "
                + g_pending_drop.bundle_path + " ("
                + std::to_string(waited) + " ms) -- "
                + g_pending_drop.template_id + " was never placed in the world");
            g_pending_drop = {};
        }        else if (since_poll >= kBundlePollIntervalMs)
        {
            g_pending_drop.last_poll_ms = GetTickCount64();
            // Ready? is_loaded allocates a managed string, which is why this
            // whole block is rate-limited rather than run every frame.
            //
            // AND THE POOL MUST BE READY TOO, not just the bundle. The bundle
            // is what the prefab comes from; the POOL is what the loot
            // pipeline pops the finished entity out of, and a bundle with no
            // pool entry is the "Pools not initialized globally. Creating
            // object without pool." case that ends in a NullReferenceException
            // inside LootItem.CreateLoot. InitAndFillPools is ASYNCHRONOUS, so
            // the bundle can be ready before the pool is.
            //
            // AND EVERY SLOTTED CHILD'S BUNDLE TOO. The throw instantiates a
            // prefab per mod (see ensure_child_bundles), and one missing child
            // bundle refuses the whole throw. An empty root path means the
            // template had no discoverable prefab (the pre-check only arms a
            // pending when it has one, but a direct-path arm may not have it);
            // there is nothing to wait for, so that case is "ready".
            const bool bundle_ready = g_pending_drop.bundle_path.empty()
                || bundle_loader::is_loaded(
                    game_world_instance.get_instance(), g_pending_drop.bundle_path);
            // "OK to throw against the pool" is NOT the same as pool_ready().
            // pool_ready() -- TaskStatus.RanToCompletion -- is the fast path: the
            // pool has pre-made objects and the throw pops one instantly.
            //
            // A template the raid's per-map curated pool list does not contain
            // (the 6.8x51 ammo box is the case that led here) makes
            // InitAndFillPools return a Task that NEVER reaches RanToCompletion,
            // so waiting on the strict pool_ready() waits the full
            // bundle_state::kMaxWaitMs and then refuses -- which is how the spawn
            // broke. Before the strict gate, "the entry exists (AddToken ran)"
            // was enough, and the drop went through the direct throw: slow, the
            // game building the object on the spot instead of popping a pre-made
            // one, but working -- and it never takes the entry-ABSENT
            // InstantiateWithoutPool path that produces the colliderless falling
            // entity. pool_loader::pool_state() encodes that fallback: `building`
            // means "throw directly".
            //
            // pool_state() folds no-entry and resolver-miss into `absent`, which
            // is NOT OK to throw against, so a pool we cannot read still fails
            // closed (wait -> refuse) exactly as before.
            bool pool_ok = true;
            if (bundle_ready)
            {
                Il2CppObject* objects_factory =
                    pool_loader::objects_factory_of(game_world_instance.get_instance());
                Il2CppObject* resource_key =
                    game_items::prefab_key_by_id(g_pending_drop.template_id);
                if (objects_factory && resource_key
                    && eft_api::is_il2cpp_object_likely_valid(resource_key))
                {
                    pool_ok = pool_loader::pool_state(objects_factory, resource_key)
                        != pool_loader::pool_readiness::absent;
                }
            }
            bool children_ready = true;
            if (bundle_ready && pool_ok)
            {
                for (const std::string& path : g_pending_drop.child_bundles)
                {
                    if (!bundle_loader::is_loaded(game_world_instance.get_instance(), path))
                    {
                        children_ready = false;
                        break;
                    }
                }
            }
            if (bundle_ready && pool_ok && children_ready)
            {
                // Ready. Retry with a fresh item from GetPresetItem: we
                // deliberately do not keep the old Il2CppObject* across frames
                // -- it is a GC hazard. The build the player chose rides along
                // in the pending drop, so the retry builds the SAME item the
                // first attempt was asked for.
                Il2CppObject* retry_item = create_item_from_preset(item_factory,
                    g_pending_drop.template_id, g_pending_drop.preset_source_index,
                    g_pending_drop.preset_name);
                if (!retry_item)
                {
                    logger::error("item spawn: bundle-loaded retry failed -- "
                        "GetPresetItem returned null for " + g_pending_drop.template_id);
                    g_pending_drop = {};
                }
                else
                {
                    // Same check as the first attempt: the retry builds the
                    // item through the same GetPresetItem call, so it can
                    // arrive just as empty, and the player is looking at the
                    // menu now.
                    fill_empty_stack_slots(retry_item);
                    note_empty_contents(g_pending_drop.template_id, retry_item);

                    // The children_ready poll above read the list discovered
                    // by the attempt that armed this pending -- but an arm
                    // from the PRE-CHECK predates any item, so its list is
                    // empty until this first retry. Discover the real list
                    // from the fresh item and, when it adds new bundles, wait
                    // again instead of throwing into a refusal.
                    std::vector<std::string> child_paths;
                    if (!ensure_child_bundles(
                            game_world_instance.get_instance(), retry_item, child_paths))
                    {
                        if (child_paths.size() > g_pending_drop.child_bundles.size())
                        {
                            // New work was discovered: the wait restarts from
                            // now, or a slow mod bundle would inherit a
                            // deadline set before anyone knew it existed.
                            g_pending_drop.requested_ms = GetTickCount64();
                        }
                        g_pending_drop.child_bundles = std::move(child_paths);
                        publish_spawn_status(spawn_status::kind::loading,
                            "not spawned into the world yet: waiting for "
                            + std::to_string(g_pending_drop.child_bundles.size())
                            + " mod prefab bundle(s) to load");
                    }
                    else
                    {
                    const std::uint64_t mirror_mark = game_log_mirror::mark();
                    const throw_result thrown = throw_item_in_world(
                        game_world_instance.get_instance(),
                        main_player.get_instance(), retry_item, g_pending_drop.position);
                    if (thrown.loot)
                    {
                        if (!g_pending_drop.apply_physics)
                            loot_physics::freeze(thrown.loot);
                        (void)thrown.loot;
                        logger::info(std::format(
                            "item spawn: dropped {} in the world (bundle loaded) at {} [{}]",
                            g_pending_drop.template_id, format_drop(g_pending_drop.position),
                            throw_outcome_name(thrown.outcome)));
                        if (game_log_mirror::captured_count(mirror_mark) > 0)
                            logger::warn("item spawn: the game said this while placing "
                                + g_pending_drop.template_id + " -- the drop may be a broken entity:\n"
                                + game_log_mirror::since(mirror_mark));
                        publish_spawn_status(spawn_status::kind::ok,
                            "spawned into the world at " + format_drop(g_pending_drop.position)
                            + " (after loading its prefab bundle)");
                        g_pending_drop = {};
                    }
                    else
                    {
                        logger::error("item spawn: still refused after bundle load: "
                            + g_pending_drop.template_id + " mode="
                            + (g_pending_drop.mode == 2 ? "front" : "feet")
                            + " at " + format_drop(g_pending_drop.position)
                            + "\n  reason: " + throw_outcome_name(thrown.outcome)
                            + "\n" + game_log_mirror::since(mirror_mark));
                        // NO gear fallback, deliberately. The user asked for the
                        // refusal to be honest rather than for the item to be
                        // moved somewhere else: a backpack does not fit in a
                        // rig, and an item in the gear is an item the player can
                        // throw -- and the game's own throw of an item whose
                        // prefab has no pool object is the thing that voids it.
                        // A refusal that says why is better than a placement
                        // that leaves a booby-trapped item behind.
                        publish_spawn_status(spawn_status::kind::failed,
                            "not spawned into the world: " + g_pending_drop.template_id
                            + " has no world object in this raid (the game's asset pool has "
                            + "none for it), so the throw was refused");
                        g_pending_drop = {};
                    }
                    }
                }
            }
        }
    }

    if (queue_create_item || queue_create_quest_item || queue_transit_item)
    {
        if (queue_create_item) {
            logger::info("item spawn: request id=" + item_id->get()
                + " mode=" + std::to_string(queue_drop_mode)
                + " slot=" + std::to_string(item_slot->get_value()));
        }
        // A note from the previous attempt is about the previous item. Clear it
        // BEFORE any early return below, so a failure that happens before an
        // item exists (no template, dev-item refusal, prefab not loaded) cannot
        // be published with a stale contents line under it.
        content_note_.clear();

        // The build choice belongs to THIS request. Taken once, here, so every
        // early return below -- and the pending-drop retry, which outlives this
        // frame -- reads the same pair, and a later spawn cannot inherit it.
        const int preset_source_index = queue_preset_source_index;
        const std::string preset_name = queue_preset_name;
        queue_preset_source_index = -1;
        queue_preset_name.clear();

        if (!item_factory)
        {
            logger::error("No Item Factory");
            queue_create_item = false;
            queue_create_quest_item = false;
            queue_transit_item = false;
            return;
        }

        // THE DEV/TEST REFUSAL, at the one place an id can arrive from outside a
        // picker (a saved config, or the id textbox typed by hand).
        //
        // The picker no longer lists these and the loot teleporter refuses to
        // move them; this is the third gate, and the one that decides whether an
        // item actually exists. Carrying a developer template out of a raid is
        // the ban risk the filter is for, so the answer here is "nothing was
        // created" rather than "it was created somewhere quiet". See
        // module/dev_items.h for the markers.
        if (queue_create_item && game_items::is_dev_item_id(item_id->get()))
        {
            const std::string refused = item_id->get();
            queue_create_item = false;
            const std::string display = game_items::name_by_id(refused);
            publish_spawn_status(spawn_status::kind::failed,
                "not spawned: \"" + (display.empty() ? refused : display)
                + "\" is a developer/test item, and moving one out of a raid is not safe");
            logger::warn("item spawn: refused developer/test item " + refused
                + " \"" + display + "\"");
            // A quest/transit request queued in the same frame is NOT this one's
            // to drop: only the create flag is cleared, and the block below
            // serves the rest.
            if (!queue_create_quest_item && !queue_transit_item) return;
        }

        // QUEST ITEMS GO ONLY INTO THE QUEST INVENTORY. The search box lists
        // quest templates again (see the ctor), but the generic Create path --
        // into gear, at the feet, or in front -- must never put one in the
        // backpack or throw it into the world: the game's own quest-item
        // handling rejects those containers, and the generic path mishandles
        // them (they land in QuestRaidItems with a broken placement animation).
        // Re-route a quest item picked via Create to the quest-inventory
        // branch below, which places into QuestRaidItems. This runs BEFORE the
        // world-drop pre-check so a quest item never arms a pending world drop
        // or builds its world prefab pool.
        if (queue_create_item && game_items::is_quest_item_id(item_id->get()))
        {
            queue_create_item = false;
            queue_create_quest_item = true;
        }

        // THE PRE-CHECK, and it is BEFORE GetPresetItem on purpose.
        //
        // A world drop can only work if the template's world-prefab bundle is
        // loaded in this raid. The game's own words for the failure are in
        // Player.log:112716 --
        //
        //   "assets/content/items/…/…bundle is not loaded. You should load it
        //    first."
        //
        // and the reason it is not loaded is per-map: the bundle is part of the
        // raid's asset set, so the same template works on one map and not on
        // another. That is the whole of the "sometimes it works" report.
        //
        // Checking BEFORE the item is created is the point: creating it
        // first and discovering afterwards that it cannot be thrown leaves an
        // item the game owns and the player does not. So the order is
        //
        //   pre-check -> (not ready) -> ask the game to load it, say so, and
        //   create NOTHING -> (ready) -> create the item and throw it.
        //
        // "Ready" is BUNDLE and POOL. The bundle alone is not sufficient and
        // the gap is measurable: 2026-11-02, a full ammo box whose bundle
        // IsAssetLoaded returned true sat inside ThrowItem for 9.5 seconds
        // while the game instantiated it WITHOUT a pool entry -- the main
        // thread blocked, the menu read the click as dead, and the box popped
        // into the world only when the load finished. The pending retry below
        // waits for the pool; the pre-check gates on it too, so the blocking
        // throw only ever runs once the pool can serve it -- the fast
        // RanToCompletion pop, or the slow direct-throw fallback for a template
        // whose InitAndFillPools never completes (pool_loader::pool_state, and
        // the retry loop's comment).
        //
        // The bundle path comes from the item TEMPLATE (game_items::
        // prefab_path_by_id), not from a created item, which is what makes
        // "create nothing" possible.
        bool world_drop = queue_create_item && queue_drop_mode != 0;
        if (queue_create_item && !world_drop && !player_has_storage_container(main_player))
        {
            // No backpack / rig / secure container / pockets is equipped. The
            // inventory path below cannot place anything, so use the game's
            // world-drop path at the player's feet instead of creating an item
            // that will be silently orphaned.
            world_drop = true;
            queue_drop_mode = 1;
            logger::info("item spawn: no storage container equipped -- falling back to dropping at feet");
        }
        if (world_drop)
        {
            const std::string template_id = item_id->get();
            const std::string bundle_path = game_items::prefab_path_by_id(template_id);
            const bool bundle_ready = bundle_path.empty()
                || bundle_loader::is_loaded(game_world_instance.get_instance(), bundle_path);
            // May we throw now? Bundle loaded AND the pool can serve the drop:
            // either strictly ready (the fast pop) or "building" (the fallback).
            // pool_state() folds no-entry and resolver-miss into `absent`, which
            // must still wait/ask rather than throw -- see the retry loop's
            // comment for the never-completing-build fallback this loosens.
            bool pool_ok = true;
            if (!bundle_path.empty())
            {
                Il2CppObject* objects_factory =
                    pool_loader::objects_factory_of(game_world_instance.get_instance());
                Il2CppObject* resource_key = game_items::prefab_key_by_id(template_id);
                if (objects_factory && resource_key
                    && eft_api::is_il2cpp_object_likely_valid(resource_key))
                    pool_ok = pool_loader::pool_state(objects_factory, resource_key)
                        != pool_loader::pool_readiness::absent;
                // An uncheckable pool (no factory or no key) keeps the old
                // bundle-only behaviour rather than pending forever.
            }
            if (!bundle_ready || !pool_ok)
            {
                // Not ready. Arm the pending drop, ask the game to build the
                // POOL (which is what loads the bundle AND creates the pool
                // objects the loot pipeline needs), say so, and create nothing.
                unity::vector3 position{};
                const bool have_position = world_drop_position(main_player, queue_drop_mode,
                    queue_apply_physics != 0, position);
                g_pending_drop.active = true;
                g_pending_drop.template_id = template_id;
                g_pending_drop.bundle_path = bundle_path;
                g_pending_drop.position = position;
                g_pending_drop.mode = queue_drop_mode;
                g_pending_drop.apply_physics = queue_apply_physics != 0;
                g_pending_drop.preset_source_index = preset_source_index;
                g_pending_drop.preset_name = preset_name;
                g_pending_drop.requested_ms = GetTickCount64();
                g_pending_drop.last_poll_ms = 0;
                g_pending_drop.load_started = true;

                // THE POOL, which is the wall. Loading the bundle is not
                // enough: the loot pipeline pops a PRE-MADE object out of the
                // raid's asset pool, and the pool's contents are a per-map
                // curated list that does not include this template. The game's
                // own words are in ObjectsFactory.txt:4412 --
                //
                //   "Pools not initialized globally. Creating object without pool."
                //
                // -- and the game's own factory for making a pool entry is
                // ObjectsFactory.Pools.InitAndFillPools. So we ask the game.
                Il2CppObject* objects_factory =
                    pool_loader::objects_factory_of(game_world_instance.get_instance());
                Il2CppObject* resource_key = game_items::prefab_key_by_id(template_id);
                bool pool_asked = false;
                bool pool_possible = objects_factory && resource_key
                    && eft_api::is_il2cpp_object_likely_valid(resource_key);
                if (pool_possible)
                {
                    pool_asked = pool_loader::ensure_pool(objects_factory, resource_key, bundle_path);
                }

                if (!pool_asked)
                {
                    // The pool route did not go through, so fall back to the
                    // bundle load alone.
                    //
                    // AND THE FALLBACK IS NOT A FAILURE. The 2026-10-20 session
                    // placed two items in the world with the pool route broken
                    // the whole time -- the bundle load alone was enough for
                    // them. The pool is what a "spec" item does not need, and
                    // the thing that failed on 2026-10-20 18:44 (a 6sh118
                    // BACKPACK) needed it. So the fallback is the common case
                    // and the pool is the escalation.
                    //
                    // WHEN THE BUNDLE IS ALREADY LOADED, the fallback falls
                    // ALL THE WAY through to the direct throw below -- the
                    // 2026-10-20 shape, a slow blocking spawn that works.
                    // Pending instead would wait for a pool that the game
                    // just failed to build and time out.
                    if (bundle_ready)
                    {
                        g_pending_drop = {};
                        static std::unordered_set<std::string> reported_pool_skip;
                        if (reported_pool_skip.insert(bundle_path).second)
                        {
                            logger::warn("item spawn: no asset pool route for "
                                + template_id + " (pool_possible="
                                + std::string(pool_possible ? "yes" : "no")
                                + ") and the bundle is already loaded -- spawning "
                                "directly; the game will instantiate without a pool, "
                                "which is slow but works");
                        }
                    }
                    else
                    {
                        const bundle_state::load_state before = bundle_loader::request_load(
                            game_world_instance.get_instance(), bundle_path);
                        // ONCE per template, not once per click. The 2026-10-20
                        // session clicked Create thirty-three times in a second and
                        // a half and got thirty-three of these; a player pressing
                        // the button again means "I did not see it work", not
                        // "tell me again".
                        static std::unordered_set<std::string> reported_pool_failure;
                        if (reported_pool_failure.insert(bundle_path).second)
                        {
                            logger::warn("item spawn: no asset pool for " + bundle_path
                                + " (pool_possible="
                                + std::string(pool_possible ? "yes" : "no")
                                + ", bundle state was " + bundle_state::name(before)
                                + ") -- loading the bundle only, which is enough for most items");
                        }
                    }
                }

                if (pool_asked || !bundle_ready)
                {
                    queue_create_item = false;
                    publish_spawn_status(spawn_status::kind::loading,
                        "not spawned into the world: " + template_id + "'s prefab is not in this "
                        "raid's asset pool -- asking the game to build it");
                    static std::unordered_set<std::string> reported_precheck;
                    if (reported_precheck.insert(bundle_path).second)
                    {
                        logger::warn("item spawn: not spawned into the world -- the prefab "
                            + bundle_path + " is not loaded in this raid; the item was NOT "
                            "created, and the game was asked to build the pool");
                    }
                    return;
                }
                // ELSE: the bundle is loaded, the pool is missing and the game's
                // pool builder refused -- the fall-through direct throw is the
                // intended path (see the fallback comment above). The pending
                // was disarmed so the per-frame retry cannot place a second copy.
            }
        }

        // The build the player picked (or the template's own default). This is
        // the same GetPresetItem the game calls, with the chosen saved build
        // borrowed into the dictionary entry it reads -- see
        // create_item_from_preset.
        Il2CppObject* item = create_item_from_preset(
            item_factory, item_id->get(), preset_source_index, preset_name);
        if (!item)
        {
            // GetPresetItem is the game's preferred path, but it resolves by
            // name + arity and its preset internals can refuse a template (or
            // a build change can move it).  CreateItem("", templateId, null)
            // is the bare factory path the nested-stack code already uses; it
            // produces the same template without a saved build.
            Il2CppObjectInstance factory_instance(item_factory);
            if (const auto create_bare = factory_instance.get_method<
                    Il2CppObject* (*)(Il2CppObject*, Il2CppString*, Il2CppString*, Il2CppObject*)>(
                    "CreateItem", 3, false))
            {
                item = managed_call("ItemFactory.CreateItem(fallback)", create_bare,
                    (Il2CppObject*)nullptr, item_factory.get(),
                    eft_api::cached_string(""),
                    il2cpp::il2cpp_string_new(item_id->get().c_str()),
                    (Il2CppObject*)nullptr);
                if (item && eft_api::is_il2cpp_object_likely_valid(item)) {
                    logger::info("item spawn: GetPresetItem returned null for " + item_id->get()
                        + " -- used bare ItemFactory.CreateItem instead");
                } else {
                    item = nullptr;
                }
            }
        }

        if (!item)
        {
            queue_create_item = false;
            queue_create_quest_item = false;
            queue_transit_item = false;
            logger::warn("item spawn: factory returned no item for " + item_id->get()
                + " (GetPresetItem and CreateItem fallback both failed)");
            publish_spawn_status(spawn_status::kind::failed,
                "not spawned: the game returned no item for that id");
            return;
        }

        // The item exists. Fill any empty stack slots (e.g. an ammo box's
        // Cartridges) from the slot's own Filters before reporting -- a bare
        // CreateItem builds containers empty, while the game's own loot path
        // fills them from the flat item tree.
        fill_empty_stack_slots(item);

        // The item exists. Ask its own stack slots whether it came with its
        // contents before anything is placed: the answer is the difference
        // between a spawned ammo box and a found one, and it is cheap -- one
        // getter, one field, one accessor.
        note_empty_contents(item_id->get(), item);

        Il2CppObjectInstance inventory_controller(
            main_player.get_field<Il2CppObject*>("_inventoryController"));

        Il2CppObjectInstance inventory(
            inventory_controller.call_or<Il2CppObject*>("get_Inventory", 0, nullptr));

        // The queue_drop_mode==0 branch needs the inventory; a world drop does
        // not, and reading it for a drop would resolve (and then abandon) three
        // more managed references for no reason. `world_drop` is decided ABOVE,
        // by the pre-check, because the pre-check has to know which mode this
        // request is before it can decide whether to create anything.

        // create into inventory
        if (queue_create_item && !world_drop)
        {
            queue_create_item = false;

            // Do NOT prewarm the world bundle or the raid asset pool here.
            // Inventory placement is data-only, and starting an asset load for
            // an item outside the current map's pool config (LEDX and M995 on
            // Factory are measured) causes multi-second hitches, background
            // bundle IO, and ConvertResourceInfo blocking the game thread.
            // World-drop mode keeps its own bundle/pool retry path instead.

            Il2CppObjectInstance equipment(
                inventory.get_field<Il2CppObject*>("Equipment"));

            // DIAGNOSTIC, added 2026-10-13 after the report "searching and
            // selecting still doesn't allow spawning items into inventory".
            //
            // The log showed the search working (GetPresetItem logged a real
            // template id three times, so item_id is being filled and the
            // factory resolves) and "Placed Item" NEVER appearing -- the item
            // was created and then dropped by this branch, in silence. Three
            // silent no-ops, and the player is none the wiser while the game
            // holds three orphaned items.
            //
            // Each step below says which one it is, because the branch has
            // four ways to do nothing that look identical from the menu: a
            // null slot, an empty slot (no contained item to hold the grids --
            // the default target is the backpack, so a player with no backpack
            // lands here), a container with no grids at all, and a grid with
            // no free space for this item. The chosen slot is also now a FIRST
            // choice with the rest of the gear as a fallback, so the last case
            // no longer drops an item the player has already paid for.
            const int slot_index = item_slot->get_value();
            Il2CppObject* slot_obj = equipment.call_or<Il2CppObject*>(
                "GetSlot", 1, nullptr, slot_index);
            logger::debug("item spawn: target slot={} slot_obj={} replace_slot={}", slot_index,
                (slot_obj ? "ok" : "NULL"), (replace_slot->get_value() ? "on" : "off"));

            // The placement itself is place_into_gear(), because the world-drop
            // fallback needs the same placement and a second copy of that loop
            // is how these two paths drifted the first time -- see the comment
            // on the helper.
            //
            // The status is published HERE as well as there: this branch used to
            // be silent, so a successful spawn into the gear produced no line and
            // the empty-contents note (publish_spawn_status attaches it) would
            // never reach the menu on the path players use most.
            if (place_into_gear(inventory, item, slot_index, replace_slot->get_value()))
            {
                logger::info("item spawn: placed " + item_id->get()
                    + " into equipment slot " + std::to_string(slot_index));
                publish_spawn_status(spawn_status::kind::ok,
                    "placed into the equipment slot " + std::to_string(slot_index));
            }
            else
            {
                logger::warn("item spawn: " + item_id->get() + " was created but NO equipment "
                    "slot accepted it (slot=" + std::to_string(slot_index)
                    + ", replace=" + (replace_slot->get_value() ? "on" : "off")
                    + ") -- its size may exceed every grid it fits in");
                publish_spawn_status(spawn_status::kind::failed,
                    "created, but no equipment slot accepted it -- its size may exceed "
                    "every grid it fits in");
            }
        }
        // drop into the world -- at the player's feet or in front of them
        //
        // This is the OTHER answer to "the created item was owned by nothing":
        // instead of hunting for a grid that will take it, hand it to the game
        // and let it make the loot entity. The position comes from the player's
        // own transform rather than the camera on purpose -- the camera
        // resolver is render-thread-cached (see the note in
        // eft_api::resolve_esp_camera) and this runs on the GAME thread, so
        // reading it here would race with the ESP. Body facing and aim direction
        // are the same vector in any situation that matters for a drop, and a
        // 2.5 m throw distance is what the feature is for.
        else if (world_drop)
        {
            queue_create_item = false;

            unity::vector3 drop_position{};
            const bool have_position = world_drop_position(main_player, queue_drop_mode,
                queue_apply_physics != 0, drop_position);

            if (!have_position)
            {
                logger::error("item spawn: no player transform, cannot place a world drop "
                    "-- nothing was created into the world");
                publish_spawn_status(spawn_status::kind::failed,
                    "not spawned into the world: the player's position could not be read");
            }
            else
            {
                // A pending drop for a DIFFERENT template is a different bundle,
                // so it cannot be satisfied by the load in flight: cancel it.
                //
                // A pending drop for the SAME template is the SAME bundle. The
                // previous version cancelled it whenever the drop MODE differed
                // too, which threw away a load that was already in progress
                // because the player switched from "in front" to "at my feet" --
                // and the 2026-10-20 log shows exactly that: the pending was
                // cancelled with the SAME item id on both sides of the message.
                // The mode and position are updated instead, so the retry places
                // the item where the player last asked for it.
                if (g_pending_drop.active && g_pending_drop.template_id != item_id->get())
                {
                    logger::debug("item spawn: cancelled pending drop for {}"
                        " -- a different item was requested: {}",
                        g_pending_drop.template_id, item_id->get());
                    g_pending_drop = {};
                }
                else if (g_pending_drop.active)
                {
                    g_pending_drop.position = drop_position;
                    g_pending_drop.mode = queue_drop_mode;
                    g_pending_drop.apply_physics = queue_apply_physics != 0;
                    // The build is part of "what the player last asked for",
                    // exactly like the position and the mode.
                    g_pending_drop.preset_source_index = preset_source_index;
                    g_pending_drop.preset_name = preset_name;
                }

                // A modded weapon's throw instantiates a prefab PER SLOTTED MOD
                // too (ObjectsFactory.CreateItemAsync -> AssembleMods; the
                // 2026-11-02 mirror has a missing suppressor bundle refusing
                // the whole M4A1 drop). The pre-check only covers the ROOT
                // bundle + pool, so walk the slot tree and hold the drop --
                // with the same pending machinery one level down -- until
                // every child's bundle is in. Throwing early is what produced
                // the refusal-and-exception storm that lagged the raid.
                std::vector<std::string> child_paths;
                if (!ensure_child_bundles(game_world_instance.get_instance(), item, child_paths))
                {
                    g_pending_drop.active = true;
                    g_pending_drop.template_id = item_id->get();
                    g_pending_drop.bundle_path = game_items::prefab_path_by_id(item_id->get());
                    g_pending_drop.position = drop_position;
                    g_pending_drop.mode = queue_drop_mode;
                    g_pending_drop.apply_physics = queue_apply_physics != 0;
                    g_pending_drop.preset_source_index = preset_source_index;
                    g_pending_drop.preset_name = preset_name;
                    g_pending_drop.child_bundles = std::move(child_paths);
                    g_pending_drop.load_started = true;
                    g_pending_drop.requested_ms = GetTickCount64();
                    g_pending_drop.last_poll_ms = 0;
                    publish_spawn_status(spawn_status::kind::loading,
                        "not spawned into the world yet: waiting for "
                        + std::to_string(g_pending_drop.child_bundles.size())
                        + " mod prefab bundle(s) to load");
                }
                else
                {
                // Taken IMMEDIATELY before the call, so `since()` below answers
                // "what did the game say while it was refusing?" -- which is the
                // whole point of the mirror. It used to be unfalsifiable:
                // `ObjectsFactory.CreateItem` swallows the real cause
                // (`…bundle is not loaded. You should load it first.`) into a
                // `Debug.LogError` and returns null, so our log saw a refusal
                // and the game had already written down exactly what it was.
                const std::uint64_t mirror_mark = game_log_mirror::mark();

                const throw_result thrown = throw_item_in_world(game_world_instance.get_instance(),
                    main_player.get_instance(), item, drop_position);
                if (thrown.loot)
                {
                    if (!queue_apply_physics)
                        loot_physics::freeze(thrown.loot);
                    // The LootItem is logged rather than used: the game owns it
                    // from here, and holding the pointer across frames is exactly
                    // the "owned by nobody" problem in the other direction.
                    (void)thrown.loot;
                    // The id rides along because "dropped in the world" alone
                    // could not be tied back to a template when one log held
                    // several drops (2026-11-02: a [placed] drop the player
                    // never saw, with no way to say WHICH item it was). And
                    // the mirror is read on success too, not only on refusal:
                    // a throw can return a LootItem whose prefab build faulted
                    // inside the game and was swallowed -- the game writes
                    // that down, and this path used to discard it unread.
                    logger::info(std::format(
                        "item spawn: dropped {} in the world at {} [{}]",
                        item_id->get(), format_drop(drop_position), throw_outcome_name(thrown.outcome)));
                    if (game_log_mirror::captured_count(mirror_mark) > 0)
                        logger::warn("item spawn: the game said this while placing "
                            + item_id->get() + " -- the drop may be a broken entity:\n"
                            + game_log_mirror::since(mirror_mark));
                    // The item is placed, so any pending retry for it is
                    // redundant -- and leaving it armed would place a SECOND
                    // copy, because the per-frame block above polls it.
                    g_pending_drop = {};
                    publish_spawn_status(spawn_status::kind::ok,
                        "spawned into the world at " + format_drop(drop_position));
                }
                else if (thrown.outcome == throw_outcome::game_returned_null)
                {
                    // The item exists but is owned by nothing. Kick off an async
                    // load of its prefab bundle and queue a retry for a later
                    // frame, so the item does not stay orphaned. EFT has the same
                    // bug with its own ThrowItem -- see Player.log:112716.
                    g_pending_drop.active = true;
                    g_pending_drop.position = drop_position;
                    g_pending_drop.mode = queue_drop_mode;
                    g_pending_drop.apply_physics = queue_apply_physics != 0;
                    g_pending_drop.template_id = item_id->get();
                    g_pending_drop.preset_source_index = preset_source_index;
                    g_pending_drop.preset_name = preset_name;
                    {
                        Il2CppObjectInstance item_inst(item);
                        if (auto get_prefab = item_inst.get_method<Il2CppObject* (*)(Il2CppObject*, const MethodInfo*)>(
                                "get_Prefab", 0, false))
                        {
                            if (Il2CppObject* prefab = get_prefab(item, nullptr))
                            {
                                if (FieldInfo* f = il2utils::resolve_field(prefab->klass, "path"))
                                {
                                    if (Il2CppString* path_str =
                                            *reinterpret_cast<Il2CppString**>(
                                                reinterpret_cast<uintptr_t>(prefab) + f->offset))
                                    {
                                        g_pending_drop.bundle_path = il2utils::conv_string(path_str);
                                    }
                                }
                            }
                        }
                    }
                    g_pending_drop.load_started = true;
                    g_pending_drop.requested_ms = GetTickCount64();
                    const bundle_state::load_state before = bundle_loader::request_load(
                        game_world_instance.get_instance(), g_pending_drop.bundle_path);
                    logger::error("item spawn: GameWorld.ThrowItem did not place "
                        + item_id->get()
                        + " mode=" + (queue_drop_mode == 2 ? "front" : "feet")
                        + " at " + format_drop(drop_position)
                        + " -- it is created but owned by nothing"
                        + "\n  reason: " + throw_outcome_name(thrown.outcome)
                        + "\n  bundle: " + g_pending_drop.bundle_path
                        + "\n  bundle load requested (state was "
                        + bundle_state::name(before) + ")"
                        + "\n" + game_log_mirror::since(mirror_mark));
                    publish_spawn_status(spawn_status::kind::loading,
                        "not spawned into the world: " + item_id->get()
                        + "'s prefab bundle was not loaded -- loading it now");
                }
                else
                {
                    // Some other failure (no game world, resolve miss, etc.) --
                    // nothing to load, nothing to retry.
                    logger::error("item spawn: GameWorld.ThrowItem did not place "
                        + item_id->get()
                        + " mode=" + (queue_drop_mode == 2 ? "front" : "feet")
                        + " at " + format_drop(drop_position)
                        + " -- it is created but owned by nothing"
                        + "\n  reason: " + throw_outcome_name(thrown.outcome)
                        + "\n" + game_log_mirror::since(mirror_mark));
                    publish_spawn_status(spawn_status::kind::failed,
                        "not spawned into the world: " + std::string(throw_outcome_name(thrown.outcome)));
                }
                }
            }
        }
        // create into quest inventory
        else if (queue_create_quest_item)
        {
            queue_create_quest_item = false;

            Il2CppObjectInstance quest_raid_items(inventory.get_field<Il2CppObject*>("QuestRaidItems"));
            Il2CppObjectInstance stash_grid(
                quest_raid_items.call_or<Il2CppObject*>("get_Grid", 0, nullptr));

            Il2CppObject* space = stash_grid.call_or<Il2CppObject*>(
                "FindFreeSpace", 1, nullptr, item);

            if (space)
            {
                stash_grid.call_or_void<void (*)(Il2CppObject*, Il2CppObject*, Il2CppObject*)>(
                    "PlaceItem", 2, item, space);
                logger::debug("Placed Quest Item");
            }
            else
            {
                logger::debug("item spawn: quest stash refused it -- no free space, or its "
                    "Grid did not resolve");
            }
        }
        // create into transit inventory
        else if (queue_transit_item)
        {
            queue_transit_item = false;
            exec_transit_item(game_world_instance, main_player, item);
        }

        Il2CppObjectInstance item_instance(item);

        if (override_max_amount->get_value())
        {
            item_instance.set_field("StackObjectsCount", amount->get_value());
        }
        else
        {
            // A zero max_size is the fail-closed value, and it is also the one
            // input to this min that means "not an item stack at all" -- every
            // real stack has a maximum of at least 1, so clamping to it would
            // write 0 and empty the stack. An unresolvable property therefore
            // leaves the count alone, which is the same as the override branch
            // above rather than a third behaviour nobody asked for.
            //
            // GUARDED like the fill's calls: a template whose property getters
            // throw (the 2026-11-03 box NREs) must not unwind past a placement
            // that already succeeded and take the menu's answer with it.
            const auto get_max = item_instance.get_method<int (*)(Il2CppObject*)>(
                "get_StackMaxSize", 0, false);
            const int max_size = get_max
                ? managed_call("Item.get_StackMaxSize", get_max, 0, item) : 0;
            // std::min<int>, not std::min: see the note in il2cpp/unity.h on the
            // <Windows.h> min/max macros.
            const int requested = amount->get_value();
            item_instance.set_field("StackObjectsCount",
                max_size > 0 ? std::min<int>(requested, max_size) : requested);
        }

        if (fir->get_value())
        {
            const auto set_fir = item_instance.get_method<void (*)(Il2CppObject*, bool)>(
                "set_SpawnedInSession", 1, false);
            if (set_fir)
                managed_call_void("Item.set_SpawnedInSession", set_fir, item, true);
        }
    }
}

void ItemModule::init() {
    sync_item_controls_lock();

    // First, and before any of the hooks below: the world-drop refusal line
    // reads game_log_mirror's ring, and a refusal that arrives before the
    // mirror is installed would report "0 captured" for a reason that has
    // nothing to do with the game. Installed here rather than lazily at the
    // first refusal so the capture window covers the whole session.
    game_log_mirror_hooks::install();

    const Il2CppImage* assembly = il2utils::resolve_image("Assembly-CSharp.dll");

    // The ItemFactory publication hook (GameWorld.InitLevel) now lives in
    // common_hooks::init(), so game_state::item_factory is populated even when this
    // module is disabled. Resolve GameWorld here only for the drop-collision probe.
    const Il2CppClass* game_world_class = il2utils::resolve_class(assembly, "EFT", "GameWorld");

    // What the game actually built, rather than what the spawn path expected.
    // ThrowItem is the single funnel for every world drop -- ours and the
    // inventory's own discard -- so one hook sees both paths. Silent unless
    // the Debug Log module is on; see drop_collision_probe.h.
    drop_collision_probe::install(game_world_class);

    // slot limitss
    const Il2CppClass* item_controller_class = il2utils::resolve_class(
        assembly, "EFT.InventoryLogic", "ItemController");
    const Il2CppClass* inventory_controller_class = il2utils::resolve_class(
        assembly, "EFT.InventoryLogic", "InventoryController");
    const Il2CppClass* backend_inventory_controller_class = il2utils::resolve_class(
        assembly, "EFT.InventoryLogic", "BackEndInventoryController");

    // IsLimitedAtAddress is overloaded at the SAME arity (3) on ItemController and
    // InventoryController: (Item, ItemAddress, out int) and (string, ItemAddress,
    // out int). resolve_method(...,3) returns the FIRST match in method-table order,
    // which is the string overload (slot 81) — the wrong one for the no-slot-limits
    // toggle, which must intercept the (Item, ...) overload (slot 82). Select it by
    // its first parameter type: Item is IL2CPP_TYPE_CLASS, string is IL2CPP_TYPE_STRING.
    // BackEndInventoryController declares only the string overload, so it keeps the
    // plain name+argc resolution.
    //
    // Every install below is DEFERRED: the trampoline slots populate when the game
    // initializes the declaring class, not synchronously here. init() succeeds as
    // long as the classes RESOLVED (resolve_class reads the type table, which is
    // ready before Class::Init); the deferred install runs each hook the moment its
    // class is initialized (il2cpp/pending_resolve.h + class_init_observe.h). The
    // synchronous hook_method/hook_method_by_param calls these replaced FAILED at
    // boot with "no method table" / "null method" because the class was not
    // initialized yet.
    il2utils::hook_method_by_param_deferred(item_controller_class, "IsLimitedAtAddress", 3, 0, IL2CPP_TYPE_CLASS,
        hk_limited_at_address_item, &o_limited_at_address_item);
    il2utils::hook_method_by_param_deferred(inventory_controller_class, "IsLimitedAtAddress", 3, 0, IL2CPP_TYPE_CLASS,
        hk_limited_at_address_inventory, &o_limited_at_address_inventory);
    il2utils::hook_method_deferred(backend_inventory_controller_class, "IsLimitedAtAddress", 3,
        hk_limited_at_address_backend,
        &o_limited_at_address_backend);

    const Il2CppClass* stack_slot_class = il2utils::resolve_class(assembly, "EFT.InventoryLogic", "StackSlot");
    il2utils::hook_method_deferred(stack_slot_class, "CheckCompatibility", 1, hk_check_compat_stack_slot,
        &o_check_compat_stack_slot);

    il2utils::hook_method_deferred(item_controller_class, "CheckCompatibility", 1, hk_check_compat_item_controller,
        &o_check_compat_item_controller);
    il2utils::hook_method_deferred(item_controller_class, "CheckRestrictions", 2, hk_check_restrictions,
        &o_check_restrictions);
    il2utils::hook_method_deferred(item_controller_class, "CheckForOnlySpecialSlotsItem", 2, hk_check_special_slot,
        &o_check_special_slot);
    il2utils::hook_method_deferred(item_controller_class, "CheckSlotRestrictions", 2, hk_check_slot_restrictions,
        &o_check_slot_restrictions);

    // The discard gate lives in the UI layer, not InventoryLogic: CanDiscard is
    // what refuses quest items before ThrowItem is ever reached. CompoundItem
    // is resolved beside it so the hook can keep the container-contents check.
    const Il2CppClass* base_item_context_interactions = il2utils::resolve_class(
        assembly, "EFT.UI", "BaseItemContextInteractions");
    compound_item_class = il2utils::resolve_class(assembly, "EFT.InventoryLogic", "CompoundItem");
    il2utils::hook_method_deferred(base_item_context_interactions, "CanDiscard", 0, hk_can_discard, &o_can_discard);

    const Il2CppClass* magazine_class = il2utils::resolve_class(assembly, "EFT.InventoryLogic", "Magazine");
    il2utils::hook_method_deferred(magazine_class, "CheckCompatibility", 1, hk_check_compat_magazine,
        &o_check_compat_magazine);
    il2utils::hook_method_deferred(magazine_class, "IsAmmoCompatible", 1, hk_is_ammo_compatible,
        &o_is_ammo_compatible);

    const Il2CppClass* virtual_container_class = il2utils::resolve_class(
        assembly, "EFT.InventoryLogic", "VirtualContainer");
    il2utils::hook_method_deferred(virtual_container_class, "CheckCompatibility", 1, hk_check_compat_virtual_container,
        &o_check_compat_virtual_container);

    const Il2CppClass* grid_class = il2utils::resolve_class(assembly, "EFT.InventoryLogic", "Grid");
    il2utils::hook_method_deferred(grid_class, "CheckCompatibility", 1, hk_check_compat_grid, &o_check_compat_grid);

    const Il2CppClass* slot_class = il2utils::resolve_class(assembly, "EFT.InventoryLogic", "Slot");
    il2utils::hook_method_deferred(slot_class, "CheckCompatibility", 1, hk_check_compat_slot, &o_check_compat_slot);
    il2utils::hook_method_deferred(slot_class, "CheckConditions", 3, hk_slot_check_conditions, &o_slot_check_conditions);

    // IL2CPP type names must stay literal — never use i18n keys here.
    const Il2CppClass* weapon_class = il2utils::resolve_class(assembly, "EFT.InventoryLogic", "Weapon");
    il2utils::hook_method_deferred(weapon_class, "IsModSuitable", 1, hk_is_mod_suitable, &o_is_mod_suitable);

    const Il2CppClass* mod_class = il2utils::resolve_class(assembly, "EFT.InventoryLogic", "Mod");
    il2utils::hook_method_deferred(mod_class, "get_RaidModdable", 0, hk_get_mod_raid_moddable, &o_get_mod_raid_moddable);
    il2utils::hook_method_deferred(mod_class, "CanBeMoved", 1, hk_mod_can_be_moved, &o_mod_can_be_moved);

    // grid size
    const Il2CppClass* transfer_items_controller = il2utils::resolve_class(
        assembly, "EFT", "TransferItemsController");
    il2utils::hook_method_deferred(transfer_items_controller, "GetGridSizeForProfileId", 1, hk_get_grid_size,
        &o_get_grid_size);

    // EftClientBackendSession.LocalRaidEnded (the is_in_raid false edge) now lives in
    // common_hooks::init(), so the raid-end event edge fires even when this module is
    // disabled. The Item-specific teardown inside hk_local_raid_ended is a no-op then.
}
