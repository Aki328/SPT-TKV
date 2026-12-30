#pragma once
#include <atomic>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../eft_api.h"
#include "../../config/FloatSliderEditableValue.h"
#include "../../il2cpp/il2utils.h"
#include "../../il2cpp/Il2CppObjectInstance.h"
#include "../../il2cpp/unity.h"
#include "../Module.h"
#include "../../assets/asset_bundles.h"
#include "../../config/ColorpickerValue.h"
#include "../../config/CheckboxValue.h"
#include "../../config/SelectValue.h"

class ColorpickerValue;
class Module;
class FloatSliderEditableValue;
class ChamsModule;

inline ChamsModule* chams_module_self = nullptr;

class ChamsModule : public Module
{
  public:
    ChamsModule();

    CheckboxValue* player_chams;
    CheckboxValue* gear_chams;
    SelectValue* chams_type;
    ColorpickerValue* visible_color;
    ColorpickerValue* invisible_color;

    // WEAPON CHAMS REMOVED (2026-10-21).
    //
    // It painted the LOCAL player's held weapon, which is the one thing in this
    // module that was never about the enemy: it made your own gun visible
    // through walls. The feature is gone, and the weapon the enemies carry is
    // now shown on the ESP card under the player's name instead -- which is the
    // information the chams never gave you.
    //
    // What it cost to keep it, and why removing it was not only a deletion:
    // it painted material[0] of the FIRST renderer on every GameObject under
    // the player, every frame, with no dedup set and no shader cache, and it
    // could not be turned off -- the paint stayed on for the rest of the raid.
    // The removal is in EspModule, not here: see show_player_weapon.

    // Loot chams: swap every in-world item's material over to the bundle's chams
    // shader so the whole model renders as one flat static texture visible
    // through geometry. This offloads loot highlighting from the per-frame ESP
    // drawing to a one-time material pass per item — the GPU depth test does the
    // rest for free.
    CheckboxValue* item_chams;
    SelectValue* item_chams_type;
    ColorpickerValue* item_visible_color;
    ColorpickerValue* item_occluded_color;
    FloatSliderEditableValue* item_chams_distance;

    // Container chams: the same material swap as Loot Chams, applied to the
    // LootableContainer components in the scene (crates, safes, registers).
    //
    // WHY CONTAINERS ARE NOT PART OF LOOT CHAMS. GameWorld.LootItems holds the
    // loose loot -- the LootItem objects scan_item_chams walks. A LootableContainer
    // is a different thing entirely: an EFT.Interactive component that lives on a
    // scene object and has no entry in that list, so the loot scan cannot see one.
    // It also has no _renderers field, which is the field the item path reads to
    // find what to paint. So containers need their own enumeration
    // (FindObjectsOfType, below) and their own renderer collection (the transform
    // walk), sharing the paint/restore primitives with the item path.
    CheckboxValue* container_chams;
    SelectValue* container_chams_type;
    ColorpickerValue* container_visible_color;
    ColorpickerValue* container_occluded_color;
    FloatSliderEditableValue* container_chams_distance;

    // ---- Player chams ----
    //
    // The same pipeline the item and container paths run: enumerate, collect
    // renderers, SAVE what each renderer looked like, paint EVERY material
    // slot, and put the saved materials back on the OFF edge.
    //
    // WHAT CHANGED AND WHY (2026-10-21). This path used to paint material[0]
    // only, null the texture, never restore, and re-apply only while the menu
    // was open. Each of those is a defect the item path had already fixed:
    //
    //   * slot 0 only -- a mesh with N submeshes rendered as a patchwork, which
    //     is the same "some things get the chams and some do not" report the
    //     item path had, and it is per-SUBMESH, not per-object.
    //   * no restore  -- turning the toggle off left the paint on for the rest
    //     of the raid.
    //   * no re-apply -- the game reverts materials on its own, and the only
    //     thing that brought the chams back was OPENING THE MENU, which
    //     cleared the applied set as a side effect of the loop that was
    //     painting.
    //   * OFF -> ON   -- `applied_players` was cleared in exactly two places,
    //     neither of them the OFF edge, so the toggle was DEAD once it had
    //     been used: the set still held the players, the skip at the top of
    //     the loop took them, and nothing was ever repainted.
    //
    // The players are tracked by their managed object, not by name: names are
    // neither unique nor always initialized for AI.
    std::set<uintptr_t> applied_players = std::set<uintptr_t>();

    // What each painted player's materials looked like BEFORE we touched them,
    // so the paint can be taken back off.
    //
    // ONE ENTRY PER RENDERER, index-aligned to `renderers` -- the same shape
    // as original_item_materials and the same reason: a flat list of materials
    // cannot be walked back against the renderer set without an out-of-band
    // count, and every way that count can go wrong shifts every LATER renderer
    // onto the wrong slots.
    //
    // THE RENDERER LIST IS STORED ALONGSIDE, and that is the one thing the
    // item path does not carry. A player's body skins change when they swap
    // gear, so the renderer list at restore time is not necessarily the list
    // at paint time -- and an index-aligned restore would then put slot n's
    // material on renderer n, which is now a DIFFERENT mesh. See
    // align_player_save.
    //
    // Both the renderers and the per-renderer materials are weak_object_handle
    // (weak-link oracle + pin), the same liveness discipline as the item and
    // container saved-material maps below: attach() at capture, pin()/live() at
    // the dereference/write site, null-skip on the collected degrade.
    struct player_skin_save {
        std::vector<il2cpp::weak_object_handle> renderers;
        std::vector<std::vector<il2cpp::weak_object_handle>> materials;
    };
    std::unordered_map<uintptr_t, player_skin_save> original_player_materials =
        std::unordered_map<uintptr_t, player_skin_save>();

    // Snapshot of the player-chams settings the paint was built with; changing
    // them in the menu clears applied_players so the new look is re-applied.
    int player_chams_last_type_ = -1;
    ImU32 player_chams_last_visible_ = 0;
    ImU32 player_chams_last_occluded_ = 0;
    bool player_chams_last_gear_ = false;

    // The re-apply cadence and the OFF -> ON edge, same shape and same reason
    // as the item path's.
    //
    // The cadence exists because the game rebinds materials on its own -- a
    // visual switch, a material rebind after a transit -- which would leave
    // applied_players claiming a player is chams'd when it visually is not.
    // The OFF -> ON edge exists because the item path had the same defect and
    // the same fix: without it, switching the toggle on again does nothing at
    // all, because the set still holds every player.
    ULONGLONG player_chams_last_reapply_ms_ = 0;
    // Last applied-count the reapply line printed; the line is change-gated so a
    // stable population does not re-print "cleared N" every 8 s. SIZE_MAX = never logged.
    size_t player_chams_last_reapply_logged_ = SIZE_MAX;
    ULONGLONG player_chams_last_scan_ms_ = 0;
    bool player_chams_was_enabled_ = false;
    // Set when the GEAR toggle moves, cleared by the scan once it has restored
    // everything. A colour change needs only a repaint; a gear change needs a
    // RESTORE, because the renderers that were painted are no longer the ones
    // that should be.
    bool player_chams_gear_changed_ = false;
    static constexpr ULONGLONG kPlayerChamsReapplyIntervalMs = 8000;
    static constexpr ULONGLONG kPlayerChamsScanIntervalMs = 250;

    // Players seen in the CURRENT pass, so a player that left the alive list
    // can be swept out of the saved map. A member rather than a local so the
    // allocation is not made per pass.
    std::unordered_set<uintptr_t> player_chams_seen_;

    // Loot objects already converted this raid. Keys are raw pointers only —
    // the game destroys the managed object when an item is picked up, and stale
    // keys are harmless because we never dereference them.
    std::unordered_set<uintptr_t> applied_items = std::unordered_set<uintptr_t>();

    // What each painted item's materials looked like BEFORE we touched them, so the
    // paint can be removed again.
    //
    // WHY THIS EXISTS. Painting is one-way in the stock code: set_shader/SetColor/
    // set_mainTexture are called and nothing ever puts the old values back. That is
    // what made the distance slider useless rather than merely coarse -- it read as
    // "paint an item once the player has come within N metres" and then held for the
    // rest of the raid, so lowering it did nothing at all. It is also how a chams
    // material leaks into a view the player did not ask for: the same Material
    // instance is reachable from an item's world renderer and from other renderers
    // the game binds it to, so a paint can show up somewhere the distance gate never
    // considered -- an inventory preview being the obvious one.
    //
    // KEYED BY ITEM, NOT BY RENDERER, and the value is ONE ENTRY PER RENDERER holding that
    // renderer's saved materials. That shape is deliberate: a flat list of materials
    // cannot be walked back against the renderer set without an out-of-band count, and
    // the two ways that count can go wrong -- a null saved slot, or a renderer whose
    // set_material did not resolve -- both silently shift every LATER renderer onto the
    // wrong slots. Nesting makes the alignment exact by construction: the Nth
    // MeshRenderer/SkinnedMeshRenderer in _renderers is saved[N], whatever happened
    // inside it. Keying by renderer instead would multiply the entry count by the
    // submesh count and leave nothing to walk without re-resolving _renderers.
    //
    // The saved values are weak_object_handle (weak-link oracle + pin): attach() at
    // capture time while the material is alive, pin()/live() at the restore/paint
    // dereference site. The weak link is the GC's own "collected?" answer, which the
    // klass heuristics (is_unity_object_alive) cannot give -- a recycled material
    // address reads as a live object. The pin is taken only at the write/read site
    // and released when the entry is consumed (restore) or dropped (sweep / raid
    // boundary); it is NOT a session-lifetime root, unlike asset_bundle /
    // item_factory / item_shader_cache_ (those live across raids, these are
    // raid-bounded and re-captured fresh after clear_runtime_cache).
    //
    // GAME-THREAD-ONLY, same as applied_items above.
    std::unordered_map<uintptr_t, std::vector<std::vector<il2cpp::weak_object_handle>>> original_item_materials =
        std::unordered_map<uintptr_t, std::vector<std::vector<il2cpp::weak_object_handle>>>();

    // ---- Container chams state ----
    //
    // The cached LootableContainer list, rebuilt from a scene-wide
    // FindObjectsOfType on the discovery clock below and painted from on the same
    // 250 ms tick the item path uses. Raw pointers into the managed heap, copied
    // out while the returned array is still on the stack; game-thread only.
    //
    // find_objects_of_type is a SCENE-WIDE search, and the ESP measured it at
    // 8.4 ms average / 135 ms peak (EspModule.cpp:6998-7007). That is why it runs
    // on a slow clock here instead of per paint tick.
    std::vector<Il2CppObject*> container_objs_;

    // Containers painted this raid. Keys are raw pointers and are never
    // dereferenced to decide validity -- only compared and used as map keys, same
    // contract as applied_items.
    std::unordered_set<uintptr_t> applied_containers;

    // What each painted container's materials looked like BEFORE we touched it, so
    // the paint can be taken back off again. Same nesting rule as the item map:
    // one entry per renderer, in renderer order.
    //
    // weak_object_handle, for the same reason as original_item_materials: the weak
    // link is the GC's collected? answer, and the pin is taken only at the
    // write/read site. Dropped wholesale on the boundary reset, same as the item map.
    //
    // DELIBERATELY NOT SWEPT PER SCAN, unlike original_item_materials, and the
    // difference is which list is authoritative. The loot list is re-walked every
    // 250 ms, so an item absent from it is gone and its entry can be dropped. The
    // container cache is only refreshed every DISCOVERY interval, so an entry
    // absent from it during one pass may simply have been missed -- and dropping
    // it is exactly what would let the next re-paint record our own chams as the
    // thing to restore (needs_save goes false->true against a painted renderer).
    // Entries therefore live for the whole raid and are dropped wholesale on the
    // boundary reset, which is where every other per-raid cache is dropped too.
    std::unordered_map<uintptr_t, std::vector<std::vector<il2cpp::weak_object_handle>>> original_container_materials =
        std::unordered_map<uintptr_t, std::vector<std::vector<il2cpp::weak_object_handle>>>();

    // The world epoch the container cache was built against. The raw GameWorld
    // pointer is measured unstable between frames (the game ticks two local
    // worlds alternately around a hideout->raid load -- see
    // common_hooks.cpp::refresh_live_game_state), so keying the transit reset on
    // it fires every DoWorldTick and re-runs the container discovery/paint loop
    // once a frame: the "container-chams: new GameWorld instance" log spam seen
    // with TA_DISABLE_MODULES=esp. game_state::world_epoch moves only on the
    // boundaries that actually replace a scene (set_in_raid both edges,
    // begin_world_handover transit, hk_local_game_create), so it is the stable
    // world-identity signal. Raid end is caught separately, in application_update.
    unsigned long long last_seen_world_epoch_ = 0;

    // Snapshot of the item-chams settings that applied_items was built with;
    // changing them in the menu wipes the cache so the new look is re-applied.
    int item_chams_last_type_ = -1;
    ImU32 item_chams_last_visible_ = 0;
    ImU32 item_chams_last_occluded_ = 0;
    ULONGLONG item_chams_last_scan_ms_ = 0;

    // Last full re-paint cadence + previous toggle state. The game can revert item
    // materials on its own (visual-switch / material rebinds after a transit), which
    // would leave applied_items sticky and the checkbox "doing nothing". Clearing on
    // a slow cadence re-paints everything in range in a few ticks; the OFF->ON edge
    // forces one immediately.
    ULONGLONG item_chams_last_reapply_ms_ = 0;
    // Change-gate for the reapply line; see player_chams_last_reapply_logged_.
    size_t item_chams_last_reapply_logged_ = SIZE_MAX;
    bool item_chams_was_enabled_ = false;
    static constexpr ULONGLONG kItemChamsReapplyIntervalMs = 8000;

    // Per-tick counters for the item-chams trace line. Declared BEFORE
    // report_item_chams_scan() below, which takes one by const reference: a type used in a
    // declaration must exist first, and the declaration is not a member so the usual
    // "members are all visible in the class body" rule does not save it.
    struct scan_stats {
        size_t examined = 0;
        size_t applied = 0;
        size_t renderers = 0;        // sum of paint_renderer_list's return value
        size_t zero_renderer = 0;    // items visited that painted NOTHING
        size_t out_of_range = 0;
        size_t unpainted = 0;        // items restored because they left the radius
        size_t already = 0;
        size_t null_obj = 0;
        size_t corpse = 0;           // skipped: corpses belong to Player Chams, not Loot Chams
        size_t no_game_object = 0;   // component_get_game_object returned null
        size_t no_transform = 0;     // gameobject_get_transform returned null
        size_t materials = 0;        // material SLOTS painted, summed over items
        size_t multi_slot = 0;       // items whose slots exceeded their renderer count
        bool hit_cap = false;
    };
    static constexpr ULONGLONG kItemChamsTraceMs = 2000;

    // The scan cursor, lifted out of scan_item_chams()'s function-local `static` so that
    // every place which clears applied_items can also rewind it.
    //
    // WHY IT MATTERS, and it is the leading suspect for "some items do not get their
    // texture". applied_items.clear() on the 8 s re-paint cadence is supposed to make the
    // next scan re-apply everything in range. It cannot: the scan resumes at
    // last_scanned_index and only ever moves FORWARD, so an item the cursor has already
    // passed is never revisited and the re-paint cannot reach it. The reapply therefore
    // only works for items that happened to spawn after the cursor, which is a small and
    // shrinking fraction of a raid. The cursor rewinds to 0 on every clear, so "clear and
    // repaint" means what it says.
    //
    // It was a function-local static, which is why none of the six clear sites could touch
    // it -- there was no handle to touch.
    size_t item_chams_last_scanned_index_ = 0;

    // Container-chams cadence. Discovery is the SHARED scene clock (module/scene_search.h):
    // the LootableContainer walk runs once per interval for the whole addon, so the ESP and
    // chams no longer pay for it twice. 3.5 s / 60 s is the ESP's own ramp, adopted here for
    // the same reason the ESP has one -- the loot spawner rolls containers over the opening
    // seconds of a raid, so a container that will exist this raid may not be findable yet.
    //
    // The list is re-read on every paint tick (250 ms) because a cache hit is a four-entry
    // scan, and the ghost filter only runs when container_chams_generation_ says the
    // underlying list actually changed. That keeps the data at the search cadence instead of
    // at twice this module's own.
    ULONGLONG container_chams_first_discover_ms_ = 0;
    unsigned long long container_chams_generation_ = 0;
    // Set on the OFF -> ON edge: the checkbox must answer within a tick, not wait out a 60 s
    // steady interval, so the next discovery passes max_age 0 and forces a real search.
    bool container_chams_force_discover_ = false;
    ULONGLONG container_chams_last_scan_ms_ = 0;
    ULONGLONG container_chams_last_reapply_ms_ = 0;
    // Change-gate for the reapply line; see player_chams_last_reapply_logged_.
    size_t container_chams_last_reapply_logged_ = SIZE_MAX;
    bool container_chams_was_enabled_ = false;
    size_t container_chams_last_index_ = 0;

    // Snapshot of the container-chams settings the paint was built with; changing
    // them in the menu clears applied_containers so the new look re-applies.
    int container_chams_last_type_ = -1;
    ImU32 container_chams_last_visible_ = 0;
    ImU32 container_chams_last_occluded_ = 0;

    // Per-tick counters for the container-chams trace line, same reconciliation
    // discipline as the item one: every branch of the scan loop increments
    // exactly one counter, and `unaccounted` is printed so a branch that forgets
    // to is visible rather than silent.
    struct container_scan_stats {
        size_t found = 0;        // FindObjectsOfType results, before any filter
        size_t ghost = 0;        // skipped: prefab in the scene the spawner did not roll
        size_t invalid = 0;      // skipped: managed object failed the validity check
        size_t no_transform = 0; // skipped: no transform -> cannot place or paint
        size_t cached = 0;       // survived the filters into container_objs_
        size_t examined = 0;
        size_t applied = 0;
        size_t renderers = 0;    // sum of paint_renderer_list's return value
        size_t materials = 0;    // material SLOTS painted, summed over containers
        size_t zero_renderer = 0;
        size_t out_of_range = 0;
        size_t unpainted = 0;
        size_t already = 0;
        size_t no_game_object = 0;
        size_t dead_skipped = 0; // out-of-range container whose native object is gone
        bool hit_cap = false;
    };
    static constexpr ULONGLONG kContainerChamsTraceMs = 2000;
    static constexpr ULONGLONG kContainerChamsRampWindowMs = 30000;
    // 2 s -> 3.5 s and 15 s -> 60 s on 2026-11-04, from final_3.4_trace:
    // chams::container_find_objects ran 63 times at a 128.5 ms mean and a 995.1 ms peak --
    // 8.1 s of one raid, 99.9% of it inside the FindObjectsOfType call itself. The ESP makes
    // the same scene-wide call and already runs these clocks for the same reason.
    //
    // This is a straight trade, not a cheaper search: fewer discoveries means a container that
    // spawns after the ramp window is painted later. 3.5 s still fires ~8 times inside the 30 s
    // window, which is where the spawner rolls them, and the steady clock only governs containers
    // that appear once that window has closed.
    static constexpr ULONGLONG kContainerChamsRampIntervalMs = 3500;
    static constexpr ULONGLONG kContainerChamsSteadyIntervalMs = 60000;

    // Per-tick counters for the player-chams trace line, same reconciliation
    // discipline as the other two: every branch of the scan loop increments
    // exactly one counter, and `unaccounted` is printed so a branch that
    // forgets to is visible rather than silent.
    //
    // The branches are different from the item path's, because a player has no
    // loot list, no distance gate and no cursor. What it has instead is a
    // SKIN COUNT: a player with no body (not spawned yet, or a corpse) has
    // nothing to paint, and that is a different outcome from "painted nothing".
    struct player_scan_stats {
        size_t examined = 0;      // players walked in the alive list
        size_t null_obj = 0;      // a null entry in the alive list
        size_t self = 0;          // the local player, which is never painted
        size_t no_skins = 0;      // a body with no body skins
        size_t all_gear = 0;      // every renderer was gear and gear is off
        size_t already = 0;       // already painted this pass cycle
        size_t applied = 0;       // players painted this tick
        size_t renderers = 0;     // sum of paint_renderer_list's return value
        size_t materials = 0;     // material SLOTS painted, summed over players
        size_t zero_renderer = 0; // the ELSE of the applied branch: painted nothing
        size_t gear_skipped = 0;  // gear renderers the toggle held back
        size_t swept = 0;         // saved entries dropped for players that died
        bool hit_cap = false;
    };
    static constexpr ULONGLONG kPlayerChamsTraceMs = 2000;
    // Players painted per tick. A player is EXPENSIVE -- every body skin
    // carries an LOD chain, and every renderer in it costs a material
    // instantiation -- so the paint is spread over ticks rather than done in
    // one. The alive list is short, so this is about the cost of ONE player,
    // not about the length of the list.
    static constexpr int kMaxPlayerChamsPerTick = 2;

    // Shaders come from the embedded chams asset bundle — cache them per type
    // instead of re-loading the asset for every single material.
    // GAME-THREAD-ONLY, like the two sets above: applied_players,
    // applied_items, item_shader_cache_ and the item_chams_last_* members are
    // written from gameworld_update -> scan_item_chams and from
    // clear_runtime_cache, and read nowhere else.
    //
    // The values are PINNED (gchandle_owner): a bare Il2CppObject* in the map is
    // not a GC root, so a shader can be collected and its address recycled while
    // the cache still holds it; is_unity_object_alive() would then read the
    // recycled object's m_CachedPtr and wrongly accept it. The pin keeps the
    // managed Shader wrapper alive for the raid (bounded by clear_runtime_cache),
    // while is_unity_object_alive() still detects the native shader's death.
    //
    // get_runtime_cache_count()/get_runtime_cache_bytes() used to be the
    // exception: they read applied_players/applied_items straight from the
    // render thread (ConfigModule::draw_cache_info) with nothing synchronising
    // the two, so the panel could size() a set mid-rehash. The counts are now
    // computed on the game thread (refresh_cache_stats) and published as
    // atomics; the render thread never touches a container.
    std::unordered_map<int, il2cpp::gchandle_owner> item_shader_cache_;
    std::atomic<size_t> cache_entries_{0};

    void refresh_cache_stats();

    static std::string get_shader_name(const int id);


    void application_update() override;

    static unity::color to_unity_color(const ImVec4& c);

    static ImU32 pack_color(const ImVec4& c);

    // Only mesh/skinned mesh materials are safe to flatten — particle, trail and
    // line renderers exist on some loot (smoke, flares) and would render wrong.
    static bool is_item_renderer(const Il2CppObject* renderer);

    void item_chams_reapply_if_settings_changed();

    Il2CppObject* load_item_chams_shader(const Il2CppImage* unity_image, const int type_id);

    // ---- Shared renderer-list primitives ----
    //
    // Both chams surfaces (loose loot, containers) do the same two things: take a
    // list of MeshRenderer/SkinnedMeshRenderer objects and paint every material
    // slot on each, or put the saved materials back. The lists differ in where
    // they come from -- a LootItem's _renderers field versus a transform walk
    // over a container's children -- and that is the ONLY difference, so it lives
    // in the collectors below and the paint/restore logic exists once.
    //
    // The save/restore alignment rule from apply_chams_to_renderer holds here
    // unchanged: saved[n] belongs to the Nth qualifying renderer in the list,
    // which is only true because the collector produces the SAME list in the same
    // order on both passes. That is why the item collectors are shared functions
    // rather than the two inline loops they replaced.
    // THE ALIGNMENT RULE. saved[n] belongs to the Nth renderer in the list, and
    // the list must be produced in the SAME ORDER on the paint pass and on the
    // restore pass. That is why the collectors are shared functions rather than
    // the inline loops they replaced: two walks would drift.
    //
    // The player path needs one thing the other two do not, and it is why
    // align_player_save exists: a player can swap gear, which REPLACES a
    // renderer in the set, so the list at restore time is not the list at
    // paint time. The player path therefore carries the renderer list with the
    // materials and re-aligns by POINTER.
    //
    // CAPTURE AND PAINT ARE SEPARATE CALLS, and the separation is the point.
    // get_materials is the INSTANTIATING accessor: once it has run, the
    // pristine originals are gone from the renderer and a re-read would capture
    // our own chams as the thing to restore. So the capture happens FIRST, from
    // get_sharedMaterials, which does not instantiate -- and the paint then
    // takes the ALREADY-CAPTURED list as its texture source. A re-paint (the
    // 8 s cadence) passes the SAVED list rather than a fresh capture, so the
    // original texture SURVIVES the re-paint instead of being nulled.
    static int capture_renderer_list(const std::vector<Il2CppObject*>& renderers,
        std::vector<std::vector<il2cpp::weak_object_handle>>& out);

    // Paints every material slot of every renderer in the list.
    //
    // `originals`, when given, is the saved material list for the SAME
    // renderers -- one entry per renderer, index-aligned to `renderers`. It is
    // READ, never written: only its mainTexture is used, to carry the mesh's
    // artwork across the shader swap.
    //
    // Returns the number of RENDERERS painted. slots_out, when given, receives
    // the number of material SLOTS, which is >= the renderer count whenever a
    // mesh has submeshes. The caller needs the pair: a return of 1 renderer
    // with 3 slots is a fully converted object, and conflating the two is how
    // the multi-material bug hid.
    static int paint_renderer_list(const std::vector<Il2CppObject*>& renderers, Il2CppObject* shader,
        const std::string& shader_name,
        const unity::color& visible, const unity::color& occluded, int* slots_out,
        const std::vector<std::vector<il2cpp::weak_object_handle>>* originals);

    // Puts back the materials saved by the paint above, in renderer order.
    // Consumes `originals` (the caller swaps it out of the save map first, so a
    // partial walk cannot leave a half-restored entry behind). Returns how many
    // material slots were actually restored.
    static int restore_renderer_list(const std::vector<Il2CppObject*>& renderers,
        std::vector<std::vector<il2cpp::weak_object_handle>>& originals);

    // A LootItem's renderers, from its _renderers field. Shared by the item paint
    // and un-paint paths so the two can never disagree about the list.
    static int collect_item_renderers(Il2CppObject* loot_obj, std::vector<Il2CppObject*>& out);

    // `original_material` is the renderer's pre-paint material for the SAME slot
    // (index-aligned by apply_chams_to_renderer's save list), or null when the
    // caller has none. It is read but never written: its mainTexture is carried
    // onto the chams material after set_shader so the item keeps its artwork
    // under the two-colour shader instead of rendering as a flat fill -- the
    // 2026-10-14 report that chams "replaces the original texture entirely".
    static void apply_chams_to_material(Il2CppObjectInstance& material_instance, Il2CppObject* shader,
        const std::string& shader_name,
        const unity::color& visible, const unity::color& occluded,
        const il2cpp::weak_object_handle* original_material = nullptr);

    // Asks Material.HasProperty(string) once per shader name and logs it, so
    // "does the chams shader sample _MainTex" is a measurement instead of an
    // inference. The bundle's .shader sources are not in the tree; this is the
    // only honest route to the answer short of a render. Unity 6 removed
    // Shader.HasProperty, so the question is asked on a live material that has
    // just been swapped to the chams shader -- the once-per-shader point where
    // one already exists, avoiding a temporary managed Material.
    static void log_shader_properties_once(Il2CppObjectInstance& material_instance, const std::string& shader_name);

    static int apply_chams_to_renderer(Il2CppObject* renderer, Il2CppObject* shader,
        const std::string& shader_name,
        const unity::color& visible, const unity::color& occluded,
        const std::vector<il2cpp::weak_object_handle>* originals = nullptr);

    // Paints every material slot of every renderer on one in-world item, and remembers
    // what each slot looked like beforehand so the paint can be taken back off.
    //
    // Returns the number of RENDERERS painted. slots_out, when given, receives the
    // number of material SLOTS, which is >= the renderer count whenever a mesh has
    // submeshes. The caller needs the pair: a return of 1 renderer with 3 slots is a
    // fully converted item, and conflating the two is how the multi-material bug hid.
    //
    // `originals`, when given, is the saved material list for the SAME renderers:
    // one entry per renderer, index-aligned to the item's renderer list.
    //
    // REMOVED 2026-10-21. This wrapper collected the item's renderers and then
    // painted them, which made the SCAN collect them a second time -- once to
    // capture the originals and once to paint. Two walks are two chances to
    // disagree about the list, and the alignment rule depends on there being
    // one. The scan now collects once and calls paint_renderer_list directly,
    // which is what the container path already did.

    // Puts back the materials saved by the paint above, in renderer order. A no-op when
    // the item was never painted, and a no-op per slot whose saved material is no longer
    // alive -- the scene can be gone by the time we get here, and writing through a dead
    // material is the same class of fault as writing through a dead shader. Returns how
    // many material slots were actually restored.
    int unpaint_chams_to_item(Il2CppObject* loot_obj);

    // Drops one item's saved materials without touching the game. For the teardown paths
    // -- settings changed, toggle off, raid over -- where the scene is going away or is
    // about to be repainted wholesale, and calling back into a renderer we no longer own
    // is the riskier half of the pair.
    void forget_item_materials(uintptr_t loot_key);

    // Restores every painted item still present in the live loot list, then drops the
    // saved materials wholesale. Used on the OFF edge, where leaving the paint on is
    // the bug. Walks the live list rather than the saved keys on purpose: a saved key
    // can name a destroyed LootItem, and calling into one of those faults.
    void unpaint_all_items(Il2CppObjectInstance& game_world_instance);

    void scan_item_chams(const Il2CppImage* unity_image, Il2CppObjectInstance& game_world_instance,
        Il2CppObjectInstance& main_player);

    // Drops saved materials that name items no longer in the live loot list, so a destroyed
    // item's address being reused cannot cause its materials to be restored onto a
    // different item. Only valid immediately after a scan pass has run to completion.
    // Returns how many were dropped.
    size_t sweep_stale_materials();

    // ---- Player chams ----

    // One renderer on a player, and which half of the player it belongs to.
    //
    // BODY is everything PlayerBody.BodySkins holds: one LoddedSkin per body
    // part, each with an AbstractSkin[] of LOD levels, each LOD handing back one
    // SkinnedMeshRenderer. That is the player's own mesh and the clothing worn
    // on it -- torso, pants, boots, head, hands.
    //
    // GEAR is everything PlayerBody.SlotViews holds: the item models parented to
    // a bone, one SlotView per equipment slot (helmet, armor, rig, backpack).
    //
    // The distinction is STRUCTURAL because the material name cannot carry it.
    // The old filter looked for gear words in material[0] of body renderers and
    // misfired on clothing: the BD Operator pants' first material is
    // `Warbelt_BD_Operator_02` ("belt"), a port jacket's is
    // `item_equipment_rig_civilian_8t_vest_*` ("rig"), and a tank top's is
    // `Top_wild_UnderArmour` ("armour"). All three are the player's own clothing
    // and all three were dropped from the paint with the gear toggle off, which
    // is why some NPCs walked around with unpainted legs -- the pants renderer
    // carries the Warbelt material.
    struct player_renderer {
        Il2CppObject* renderer = nullptr;
        bool gear = false;
    };

    // Every renderer of a player: the body's, then the gear's.
    //
    // Both halves are always collected; the gear flag is what the scan gates on,
    // so the restore path can re-run this same collector and see the same
    // renderers whether the toggle was on or off when they were painted.
    static int collect_player_renderers(Il2CppObject* player_obj, const Il2CppClass* game_world_class,
        std::vector<player_renderer>& out);

    // The BodySkins half: every LOD level of every part, tagged not-gear.
    static void collect_body_skin_renderers(Il2CppObjectInstance& player_body,
        std::vector<player_renderer>& out);

    // The SlotViews half: the worn-gear renderers, tagged gear. Weapons are
    // excluded by slot, and anything the game does not model (a slot we cannot
    // read, a layout that moved) simply contributes nothing.
    static void collect_gear_renderers(Il2CppObjectInstance& player_body,
        std::vector<player_renderer>& out);

    // Appends a renderer unless the list already holds it. A gear mesh can be
    // reached twice (a slot's own `_renderers` and the dress beside it), and one
    // copy per renderer is what keeps the save and the restore index-aligned.
    static void push_player_renderer(std::vector<player_renderer>& out, Il2CppObject* renderer, bool gear);

    // An AbstractSkin[] LOD chain, as the renderers it hands back. Used twice
    // because the shape is the same in both places: a LoddedSkin's body-part
    // chain (not gear) and a SkinDress's own chain (gear). A skin that is not a
    // SkinnedMeshRenderer -- or a chain that is null -- contributes nothing.
    static void push_lod_skin_renderers(Il2CppArray* lods, bool gear, std::vector<player_renderer>& out);

    // Re-aligns a player's saved materials to the renderer list we are about to
    // use, MATCHING BY POINTER rather than by index.
    //
    // WHY POINTER AND NOT INDEX. The item path can align by index because a
    // LootItem's _renderers field does not change during a raid. A player CAN
    // change: swapping a helmet replaces the head skin, which replaces the
    // renderer in the set. An index-aligned restore would then write slot n's
    // material onto renderer n, and renderer n is now a different mesh -- the
    // head would wear the old head's material.
    //
    // So a renderer that is in BOTH lists keeps its saved materials, a renderer
    // that is only in the new list gets an EMPTY entry -- or, for the paint,
    // a capture of what is bound now -- and a renderer that is only in the old
    // list is DROPPED: it is no longer part of this player, so there is nothing
    // to restore onto it.
    //
    // `capture_missing` is the paint/restore difference, and it is a parameter
    // because the two paths want opposite things from a renderer the save does
    // not know:
    //   * the PAINT is about to overwrite it, so it needs the pristine list;
    //   * the RESTORE never painted it, so writing its own materials back is a
    //     no-op that still allocates a managed array, and leaving the entry
    //     empty is what lets the restore drop it.
    // Pass false on the restore path.
    static void align_player_save(const player_skin_save* saved, const std::vector<Il2CppObject*>& renderers,
        std::vector<std::vector<il2cpp::weak_object_handle>>& out, bool capture_missing);

    // Drops the settings snapshot when the player-chams look changes, so the
    // next pass repaints with the new shader and colours. The SAVED materials
    // are kept: they record what the renderer looked like before we ever
    // touched it, which stays true across a repaint.
    void player_chams_reapply_if_settings_changed();

    // The scan. Same shape as the item path: a slow clock, a re-apply cadence,
    // a paint that saves what it is about to overwrite, and a sweep of the
    // players that are no longer alive.
    void scan_player_chams(const Il2CppImage* unity_image, const Il2CppClass* game_world_class,
        Il2CppObjectInstance& game_world_instance, Il2CppObjectInstance& main_player);

    // Puts one player's saved materials back. A no-op when the player was never
    // painted. Returns how many material slots were restored.
    int unpaint_chams_to_player(Il2CppObject* player_obj, const Il2CppClass* game_world_class);

    // Restores every painted player still alive, then drops the bookkeeping.
    // The OFF edge, where leaving the paint on is the bug.
    void unpaint_all_players(const Il2CppClass* game_world_class, Il2CppObjectInstance& game_world_instance,
        Il2CppObjectInstance& main_player);

    // The player scan's reconciliation. Prints ONLY when the counts do not
    // add up -- the per-tick lines were removed as log spam, and a count
    // nobody reads is not a check.
    static void report_player_scan(const player_scan_stats& st, const size_t alive_count, Il2CppObject* shader,
        const size_t applied_set_size, const size_t saved_set_size);

    // ---- Container chams ----
    //
    // Discovery: the SHARED LootableContainer scene walk (module/scene_search.h), ghost-
    // filtered, rebuilding container_objs_. The walk itself is common with the ESP now; this
    // function only decides what to keep from the list it is handed.
    void discover_containers(const Il2CppClass* game_world_class, container_scan_stats& st,
        ULONGLONG now, ULONGLONG max_age_ms);

    // A container's renderers: its own component first, then its children, ACTIVE
    // children only, depth-capped. The depth cap and the active test are both
    // there for the same reason -- a container is usually a child of furniture
    // (a drawer inside a desk), and an unbounded walk would paint the desk, the
    // room, or whatever else the prefab nests under it.
    //
    // ONE ANCESTOR FALLBACK, taken only when the container's own subtree yielded
    // nothing: the bag and corpse families are leaves whose mesh is a normal
    // active child of the immediate parent (measured 2026-10-13, pid 22380 --
    // `_LOD0` / `_SHADOW_LOD0` under `scontainer_medbag_smu06`). One level, not
    // two: the grandparent is a shared prefab root holding the whole corpse set
    // (`LOOTABLE1`, 17 children). A container that finds renderers below itself
    // gets exactly the list it got before, so existing containers cannot change.
    static int collect_container_renderers(Il2CppObject* container_obj, Il2CppObject* renderer_type,
        std::vector<Il2CppObject*>& out);

    static void collect_child_renderers(Il2CppObject* transform, Il2CppObject* renderer_type,
        std::vector<Il2CppObject*>& out, const int depth);

    void container_chams_reapply_if_settings_changed();

    int unpaint_chams_to_container(Il2CppObject* container_obj, Il2CppObject* renderer_type);

    // Restores every painted container still in the cache, then drops the book-
    // keeping. The OFF edge, where leaving the paint on is the bug.
    void unpaint_all_containers(Il2CppObject* renderer_type);

    // Drops one container's saved materials without touching the game, for the
    // paths where the object is gone and restoring is not an option.
    void forget_container_materials(const uintptr_t key);

    // Drops every container-chams map, the cache and the clocks, WITHOUT
    // restoring anything. The transit/exfil/raid-end path.
    //
    // Forget rather than restore, matching clear_runtime_cache's documented
    // trade: at a boundary the renderers these point at are being torn down or
    // rebuilt underneath us, and walking one to write its materials back is the
    // fault the item path already learned to avoid. Whatever is still painted
    // dies with the scene.
    void reset_container_chams_state();

    void scan_container_chams(const Il2CppImage* unity_image, const Il2CppClass* game_world_class,
        Il2CppObjectInstance& main_player);

    static void report_container_scan(const container_scan_stats& st, const size_t cache_size,
        const size_t cursor_at_entry, const size_t cursor_after, Il2CppObject* shader,
        const size_t applied_set_size, const size_t saved_set_size);

    // ---- DEBUG: the interaction probe ----------------------------------------
    //
    // Hooks EFT.Interactive's Interact(InteractionResult) on the classes a player
    // can open and logs ONE line per interaction naming what was opened and
    // whether this module's container pipeline would see it.
    //
    // WHY IT EXISTS. The container-chams trace is an AGGREGATE: it counts per
    // pass, so a single container that never paints looks exactly like one that
    // was merely far away -- which is precisely the ambiguity that made "some
    // containers aren't chams-ed" unanswerable from the log. This probe answers
    // it per-object, from the one event that has no ambiguity: the player opened
    // the thing.
    //
    // WHAT IT REPORTS, and why each field:
    //   cached      -- is the opened object in container_objs_ at all?
    //   ghost_pass  -- would the discovery filter have admitted it?
    //   initialized -- the game's own <IsInitialized>k__BackingField, which is
    //                  what the three proxy fields are proxies FOR
    //   renderers   -- what collect_container_renderers finds for it, the same
    //                  collector the paint walk uses
    //   painted/saved/in_range -- whether the pipeline actually reached it
    //
    // DEBUG-LOG-GATED: the whole line is one std::format, so the gate goes in
    // front of it (AGENTS.md: the caller builds the argument regardless of the
    // level). Installed once per process from the first gameworld_update, which
    // is the first place that holds both a resolved Assembly-CSharp image and a
    // live scene -- see install_interaction_hooks.
    void log_interaction_probe(Il2CppObject* interactable, Il2CppObject* interaction_result);

    // One aggregated trace line per scan tick (throttled by kItemChamsTraceMs), guarded by
    // logger::debug_enabled() so the std::format argument is not built when Debug Log is
    // off. Per-ITEM logging at the 250 ms scan cadence would be hundreds of lines a second,
    // which is the log-flood failure this repo has already had once.
    static void report_item_chams_scan(const scan_stats& st, size_t loot_count,
        size_t cursor_at_entry, size_t cursor_after, Il2CppObject* shader,
        size_t applied_set_size, size_t saved_set_size, size_t swept);

    void gameworld_update(const Il2CppClass* game_world_class, Il2CppObjectInstance game_world_instance,
        Il2CppObjectInstance main_player) override;

    // ---- interaction probe internals ----
    //
    // Interact(InteractionResult) is virtual and every subclass overrides it, so
    // the hook has to be installed per concrete class: hooking the base
    // WorldInteractiveObject slot would never be reached, because the call
    // dispatches to the runtime type's own methodPointer.
    //
    // ONE hook body per target, NOT one shared body: the body must call ITS OWN
    // trampoline, and nothing inside a single function can tell two targets
    // apart. The runtime class name comes from the object itself, so the log line
    // does not need to know which hook fired.
    using interact_sig = void (*)(Il2CppObject*, Il2CppObject*);
    static inline interact_sig o_lootable_container_interact = nullptr;
    static inline interact_sig o_trunk_interact = nullptr;
    static void hk_lootable_container_interact(Il2CppObject* interactable, Il2CppObject* interaction_result);
    static void hk_trunk_interact(Il2CppObject* interactable, Il2CppObject* interaction_result);

    // Set FIRST inside the installer so a failed install cannot retry every
    // tick: the image is resolved by the time gameworld_update runs, so a
    // failure here means a renamed class, and retrying would log the same
    // warning for the rest of the raid.
    bool interaction_hooks_installed_ = false;

    // Last player position, refreshed by gameworld_update so the probe can print
    // a distance. GAME-THREAD-ONLY, same as every other member here: the hook
    // fires from the game's own interaction path.
    unity::vector3 last_player_pos_{};

    void install_interaction_hooks(const Il2CppImage* image);

    void init() override;

    [[nodiscard]] bool is_active() const override {
        return player_chams->get_value() || item_chams->get_value() || container_chams->get_value();
    }

    void clear_runtime_cache() override;

    [[nodiscard]] size_t get_runtime_cache_count() override;

    [[nodiscard]] size_t get_runtime_cache_bytes() override;

    void prepare_menu_draw() override;
};
