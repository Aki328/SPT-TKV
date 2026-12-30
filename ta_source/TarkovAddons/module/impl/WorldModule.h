#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <Windows.h>
#include <imgui.h>

#include "../game_state.h"
#include "../Module.h"
#include "../ModuleCategory.h"
#include "../eft_api.h"
#include "../weak_object_cache.h"
#include "../../config/ActionRowValue.h"
#include "../../config/CheckboxValue.h"
#include "../../config/CountedActionRowValue.h"
#include "../../config/FloatSliderEditableValue.h"
#include "../../config/InfoDrawValue.h"
#include "../../config/IntSliderEditableValue.h"
#include "../../config/MenuSectionValue.h"
#include "../../config/SelectValue.h"
#include "../../il2cpp/Il2CppObjectInstance.h"
#include "../../il2cpp/exports.h"
#include "../../il2cpp/il2utils.h"
#include "../../il2cpp/unity.h"
#include "../../util/logger.h"
#include "../../util/globals.h"
#include "../../util/utils.h"
#include "../../gui/menu/menu.h"

// What one container pass did. Deliberately a POD of ints and bools, and
// deliberately NOT a formatted std::string.
//
// The pass runs on the game thread (GameWorld.Update, dispatched at
// common_hooks.cpp:445) while the Loot Teleporter card reads it on the render thread
// (dxhook::draw_imgui -> menu::draw() at gui/dxhook/dxhook.cpp:1284, whose own comment
// calls it "the game's object model on this thread", -> menu.cpp:1276). An int or an
// aligned ULONGLONG tears into "a stale number for one frame", which is what
// loot_teleport_preview_counts_ below already relies on; a std::string tears into a
// reader following a heap pointer the writer just freed -- and the try/catch around
// menu::draw() only catches std::exception, not the access violation that would be.
// So the string is formatted on the reading side, in get_loot_tp_container_report(),
// and only these counters cross.
//
// The reap outcome enum lives HERE, at namespace scope, rather than in the .cpp's
// anonymous namespace, because container_loot_stats below sizes an array by it. An
// enum the array cannot see is an enum the array can fall behind, and this one has
// already been 6, then 9, then 10.
//
// Every value: what a reap can be, and -- after the 15:12 and 15:50 readings --
// which step of the fallback failed.
//
// `unreadable` and `resolver_missed` are separate on purpose. Both used to be
// `not_resolved`, which read as "a method lookup failed" even when the failure was
// that LootItems._iteration could not be read at all -- and those two want
// different fixes, which is the whole reason the outcomes are counted apart.
enum class reap_outcome : uint8_t {
    destroyed = 0,
    hidden,           // SetActive(false) succeeded
    no_game_object,   // the item had no GameObject
    resolver_missed,  // neither DestroyLoot nor SetActive could be resolved
    unreadable,       // LootItems._iteration could not be read, so liveness is unknown
    guarded,          // refused: it IS the container we walked
    faulted,          // Destroy faulted and the fallback did not save it
    // The fallback's own steps, one value each.
    fallback_no_game_object,
    fallback_unreadable,
    fallback_unresolved,
    fallback_go_faulted,
    fallback_setactive_faulted,
};

inline const char* reap_outcome_name(const reap_outcome o) {
    switch (o) {
    case reap_outcome::destroyed:   return "destroyed";
    case reap_outcome::hidden:      return "hidden(SetActive)";
    case reap_outcome::no_game_object: return "no-game-object";
    case reap_outcome::resolver_missed: return "resolver-missed";
    case reap_outcome::unreadable:      return "list-unreadable";
    case reap_outcome::guarded:        return "GUARDED-container-root";
    case reap_outcome::faulted:        return "faulted";
    case reap_outcome::fallback_no_game_object: return "fb-no-go";
    case reap_outcome::fallback_unreadable:    return "fb-unreadable";
    case reap_outcome::fallback_unresolved:    return "fb-unresolved";
    case reap_outcome::fallback_go_faulted:    return "fb-go-faulted";
    case reap_outcome::fallback_setactive_faulted: return "fb-setactive-faulted";
    }
    return "?";
}

struct container_loot_stats {
    int found = 0;         // LootableContainer components in the scene
    int walked = 0;        // of those, placed (non-ghost) and readable
    // Where the walk dropped the rest, one counter per stage and in the order the
    // stages run. Added 2026-10-18 because "does the container pull check that the
    // container is live" was a question the report could not answer and the code's
    // answer to it was no: this pass had the roll check but not the liveness check
    // EspModule runs. A non-zero `not_alive` means containers were being reached whose
    // GameObject no longer has a Transform -- objects the scene has already torn down.
    int rejected_not_strict = 0;  // failed is_il2cpp_object_strict
    int rejected_not_alive = 0;   // no GameObject, or no Transform on it
    int rejected_unrolled = 0;    // the spawner never rolled this container (the ghost filter)
    // Items the walk CONSIDERED -- not everything inside every container. Both
    // walks are outermost-first, so a matching container is one considered item
    // and its contents are never looked at, because they travel inside it.
    int seen = 0;
    int matched = 0;       // of those, passing the active filter
    int detached = 0;      // taken out of their container
    int thrown = 0;        // and recreated as ground loot
    int detach_refused = 0;
    int detach_faulted = 0;
    int no_template = 0;
    int throw_refused = 0;
    // Items PUT BACK into their container after the world refused to take them.
    //
    // A refused throw used to leave the item out of its container and nowhere
    // else -- an orphan, which is what a player sees as a ghost. The detach has
    // to come first (ThrowItem performs no ownership check), so the fix is to
    // UNDO the detach when the throw is refused, and the address the item came
    // out of is what makes that possible.
    int reattached = 0;
    // THE IDS THAT WERE ABSORBED, as a fixed buffer rather than a vector:
    // container_loot_stats is a POD, and it is a POD for a reason (it is sized
    // and copied by value across the game thread and the render thread), so a
    // std::vector member would break that.
    //
    // These are the GHOST CANDIDATES: an absorbed extra is detached from its
    // container and folded into the carrier's count, and the container path
    // deliberately does not reap it -- the reap it used to do was handed an
    // EFT.Item (no GameObject) and once destroyed a PLAYER CONTAINER, which is
    // why the guard that recorded WHICH object was destroyed was removed with
    // it. So the ids that went in are the ones to look at when a ghost appears.
    char absorbed_ids[256] = {0};
    int throw_faulted = 0;
    // CORPSES. Bodies are not LootableContainers -- EFT.Interactive.Corpse derives from
    // LootItem and lives in GameWorld.LootItems._iteration, a different collection from
    // the scene objects FindObjectsOfType returns -- so the container pass could never
    // reach one and every item inside a body was invisible to the teleporter. That is
    // where scav masks, hats and PMC gear live, so it is not an edge case.
    //
    // Counted separately from the crate counters on purpose. `seen` counts corpse items
    // too, because `matched` is derived from the candidate list and a report whose
    // denominator disagrees with its numerator is the thing this struct exists to
    // prevent. But a press that matched 30 items and reports only "1213 boxes" is
    // unreadable: these three say how many of them came out of a body.
    int corpses_seen = 0;          // Corpse entries in LootItems
    int corpses_no_inventory = 0;  // no lootable inventory root could be resolved
    // Items CONSIDERED across all corpses, not items found. The corpse walk is
    // outermost-first, so a worn rig that matches is one considered item and its
    // contents are never looked at -- they travel inside it. The other reading,
    // "everything inside every body", is the number this counter had before the
    // outermost rule and it stopped describing what the pass does.
    int corpse_items_seen = 0;
    // Items of a NON-STACKABLE template, thrown one at a time because there is no
    // stack to fold them into.
    //
    // This counter exists because the behaviour it counts was previously invisible
    // AND wrong: the old code jumped to the end of a same-template group when the
    // template did not stack, which silently dropped every extra item of that
    // template -- matched, counted, and left where it was. "32 moved / 120 matched"
    // with no counter for the other 88 is what it looked like from outside.
    int nonstackable_individually = 0;
    // Stack merge. `merged` counts the carrier groups that absorbed at least one extra
    // stack; `merge_absorbed` counts the extras themselves, so
    // merged + absorbed = the throws saved.
    //
    // THERE IS NO `merge_clamped` ANY MORE, because nothing clamps. The old path summed
    // the group's counts, wrote the total onto the carrier and zeroed the extras, then
    // clamped the carrier to StackMaxSize -- which silently discarded the overflow
    // units. Merges now go through the game's ItemManipulator.Merge and only happen
    // when the WHOLE source fits; an overflowing source is left intact and becomes the
    // next carrier in the same group, so every unit stays accounted for.
    int merged = 0;
    int merge_absorbed = 0;
    // How many groups had their absorb loop cut short by kContainerPassBudgetMs, and
    // how many extras in the last cut group were left unmerged -- still in their
    // containers, untouched. This is the counter that says the freeze fix is working,
    // and it is also the one that says the fix is costing merges: a non-zero value
    // means a press left some stacks folded no further, which is the deliberate trade
    // (see the budget check in teleport_container_loot's absorb loop).
    int merge_groups_cut = 0;
    int merge_cut_pending_extras = 0;
    // Reap outcomes, indexed by WorldModule.cpp's reap_outcome. A bare
    // "unreaped" count is consistent with every way a reap can fail, and they
    // need different fixes, so they are counted separately.
    //
    // (The container path's copy of this counter is gone -- see above. What is
    // left is the loose path's, on WorldModule itself.)
    // NO REAP COUNTERS HERE, and their absence is the fix.
    //
    // This struct used to carry merge_shells_reaped, a hand-sized failure array
    // indexed by reap_outcome, and a std::vector<std::string> of failure details.
    // All three are gone, and each of them was wrong:
    //
    //  - The counters described a reap that could not happen. The container path
    //    was reaping an EFT.Item, which has no base class and therefore no
    //    GameObject, so the call read a Nullable<int> as a pointer and faulted
    //    every time. There was never a shell to reap: a grid item has no world
    //    representation, and removing it from the grid is the whole job.
    //  - The array's size was a number to remember, and it had been 6, then 9,
    //    then 10 -- with the name table and the print loop beside it hand-
    //    maintained each time, and one of those times they were not all updated.
    //  - The detail vector broke this struct's own POD contract, which the
    //    comment at the top of the file states in full: the struct is written on
    //    the GAME thread and read on the RENDER thread, so a vector of strings
    //    is a race over heap buffers the render thread may be iterating while
    //    the game thread frees them, inside a menu::draw() whose catch does not
    //    cover the access violation that produces. The report STRING is already
    //    formatted on the reading side for exactly this reason; the detail was
    //    missed.
    //
    // The reap that IS legal -- the loose path's merged-away LootItem, where the
    // receiver is a Component -- has its own counters on WorldModule, sized by
    // the same enum.
    bool capped = false;
    bool timed_out = false;
    ULONGLONG elapsed_ms = 0;
};

// What the ground probe under a teleport destination found. THREE outcomes, not
// two, and the split is the fix for a real misdiagnosis: as a bool, a probe whose
// sampler had never resolved looked exactly like a probe that found no floor, and
// "no-ground on every bot" was read as a physics problem for a whole session when
// the mask was the problem. `unavailable` says the sampler is not resolved (a
// code/resolution bug); `no_ground` says it ran and there is nowhere standable.
enum class ground_probe : uint8_t {
    ok = 0,
    no_ground,
    unavailable,
};

// Port of Stupid.Solutions SpawnBot:
//   LocalGame (IBotGame) → BotsController.GetSpawner() → SpawnBotByTypeForce
class WorldModule : public Module
{
  public:
    WorldModule();

    void application_update() override;

    void init() override;

    // --- Bot spawn (local raid force spawn) ---------------------------------
    MenuSectionValue* section_spawn_;
    // Labels are display-only (not translated). Index maps to spawn_bot_types_[] below.
    // WildSpawnType values: GameDump/135148982 (build 1.3.5.1.48982) dump.cs:288552
    SelectValue* spawn_bot_type;

    IntSliderEditableValue* spawn_bot_count;
    SelectValue* spawn_bot_difficulty;

    ActionRowValue* spawn_bot;
    bool queue_spawn_bot = false;

    void spawn_bot_impl();

    // Poll/show game's SpawnDelaysService queue (can be heavy / noisy — optional).
    CheckboxValue* show_game_delayed;

    // Live queue status (our requests + optional game delay list).
    InfoDrawValue* spawn_queue_info_;

    // --- Loot TP -------------------------------------------------------------
    // There is no section header here. The card that draws these values is
    // the Loot Teleporter card, and that card's own title is the same string
    // this header used to carry ("loot_tp_sec"), so a header would have
    // printed "Loot Teleporter" at the top of the "Loot Teleporter" card.
    // It was hidden and drawn nowhere, and it is gone rather than restored.
    //
    // teleport every loose loot item on the map into rings around the player for easy looting
    FloatSliderEditableValue* loot_circle_radius;
    FloatSliderEditableValue* loot_height_offset;
    // A counted button: it reads preview filter 0 (everything loose) when it
    // is drawn, so the label and the press cannot disagree about what "all
    // loot" means.
    CountedActionRowValue* loot_to_me;
    // Also pull matching items out of placed LootableContainers (crates, safes,
    // duffels, weapon boxes) AND off enemy bodies -- the guns, rigs, armour and
    // headwear still worn, plus what those containers hold -- instead of only loose
    // ground loot.
    //
    // OUTERMOST FIRST. A container that matches is taken WHOLE, with its contents
    // inside it; only an unmatched container is opened. So under "all loot" a body
    // loses its rig and keeps its ammo, rather than being stripped item by item.
    //
    // DEFAULT OFF, and that is deliberate. Loose loot is moved by writing a
    // transform; this branch detaches items from container inventories and creates
    // new ground-loot entities, which is the only part of the teleporter that mutates
    // game inventory state. The first attempt at it (a2a04695c, reverted in
    // 961527747) shipped default-ON, called a removal API that does not exist, and
    // locked the game for 20 s before a managed throw ended the process.
    CheckboxValue* loot_tp_from_containers;
    // Hard cap on how many container items ONE button press will move. Creating a
    // ground-loot entity per item is not free, and a big map can hold thousands of
    // container items; without a cap one press is an unbounded stall.
    IntSliderEditableValue* loot_tp_container_cap;
    // THE PENDING PRESS, as ONE value.
    //
    // It used to be two members -- `queue_loot_to_me` (a bool) and
    // `queued_loot_filter_` (an int) -- and a THIRD piece of state lived
    // somewhere else entirely: `loot_batch_filter_`, the filter the RUNNING
    // batch is for. Three pieces, and the phase machine could only read two
    // of them, so "a press is waiting" and "a batch is running" were
    // separate facts that happened to be checked in two places.
    //
    // The deferral of a mid-batch press was an emergent property of the bool
    // surviving rather than a state anyone could read off the machine: the
    // press block tested `queue_loot_to_me && phase == idle`, and the press
    // was simply not consumed while a batch ran.
    //
    // So the pending press is one value now, and it is the ONLY thing that
    // says "a press is waiting". The running batch's filter is the batch's
    // own, and lives with the batch.
    struct loot_request {
        // 0 All, 1 Quest Items, 2 Wishlisted, 3 Selected Item, 4 Selected Category.
        int filter = 0;
        // True when a press is waiting for the batch machine to pick it up.
        // A press that arrives mid-batch is DEFERRED, not dropped: the flag
        // survives, and the batch picks it up when it finishes.
        bool pending = false;
        // THE HANDBOOK CATEGORY THE QUEST PRESS IS SCOPED TO, as its display
        // label, captured at click time. Filter 1 composes with the card's
        // handbook dropdown (item_categories::matches_teleport_filter case 1),
        // and a category left picked by an earlier handbook teleport silently
        // narrows every later quest press to that one category -- which read,
        // in the 2026-10-22 log, as "quest teleport stops working after some
        // time". The label rides the press so the batch report can name the
        // scope on the line the player actually reads, instead of the filter
        // quietly matching nothing.
        std::string handbook_scope;
    };
    loot_request loot_request_{};
    std::function<bool(int, const std::string&, const std::string&, bool, Il2CppObject*)>
        loot_teleport_filter_matcher_;
    // SEVEN, for filters 0..6: all, quest, category+wishlist, by-name, category,
    // wishlist, and the HANDBOOK CATEGORY axis.
    //
    // It was 6, and the preview loop wrote counts_[filter] for a filter index that
    // did not exist -- an out-of-bounds write into the next member, which is the
    // exact shape the handoff named for the reap outcome array. The loop is now
    // bounded by the array's size, so the two cannot disagree again.
    // Seven filters are counted (0 = all, 1 = quest, 2 = category+wishlist,
    // 3 = by-name, 4 = category, 5 = wishlist, 6 = handbook category) and
    // filter 7 is the SIDEQUEST axis, so the array holds EIGHT. The bound the
    // preview pass uses is this array's size, so a new filter cannot write
    // past it -- and a filter that is NOT counted here would read as zero
    // rather than as "out of range", which is the difference between a
    // number that lies and a number that is missing.
    std::array<int, 8> loot_teleport_preview_counts_{};
    ULONGLONG loot_teleport_preview_refresh_ms_ = 0;
    // The counts are written by refresh_loot_teleport_preview on the GAME thread
    // and read by get_loot_teleport_preview_count on the RENDER thread (the card
    // and the counted buttons draw there). The refresh used to fill(0) the member
    // and then spend seconds re-counting it in place, so a reader landing in that
    // window saw zeros or a half-counted mix -- the counter "fluctuated beyond
    // reason". The refresh now counts into a LOCAL array and publishes the whole
    // array under this lock, so a reader sees only complete snapshots: the
    // previous one or the new one. NOT thread_local, deliberately: writer and
    // reader are different threads, so a thread_local copy would show the render
    // thread its own never-updated zero forever.
    mutable std::mutex loot_teleport_preview_mutex_;
    // Result of the most recent container pass, for the Loot Teleporter card. Not a
    // ConfigValue: it is a result, not a setting. See container_loot_stats above for
    // why this is counters and a has-run flag rather than a ready-made string.
    container_loot_stats loot_tp_container_stats_{};
    bool loot_tp_container_has_run_ = false;
    // The running batch's handbook scope, moved out of loot_request_ when the
    // press is consumed. Cleared with the batch, so a later press without a
    // scope cannot inherit one.
    std::string loot_batch_handbook_scope_;

    void loot_to_me_impl(const int filter = 0, std::string handbook_scope = {});

    void set_loot_teleport_filter_matcher(
        std::function<bool(int, const std::string&, const std::string&, bool, Il2CppObject*)> matcher);

    [[nodiscard]] int get_loot_teleport_preview_count(const int filter) const;

    [[nodiscard]] std::string get_loot_tp_container_report() const;

    void refresh_loot_teleport_preview(Il2CppObjectInstance game_world_instance,
        Il2CppObjectInstance main_player);

    // --- Bot control / TP ----------------------------------------------------
    MenuSectionValue* section_bot_tp_;
    ActionRowValue* kill_all;
    bool queue_kill_all = false;

    void kill_all_impl();

    // A counted button, like loot_to_me: it reads get_teleportable_bot_count()
    // when it is drawn, so the number on the label is the number tp_all_players
    // would move with the role checkboxes as they stand right now.
    CountedActionRowValue* tp_all;
    bool queue_tp_all = false;

    // How many players tp_all_players would move RIGHT NOW: every entry in
    // AllAlivePlayersList that is not the local player and passes
    // tp_role_allowed.
    //
    // Refreshed on the game thread from gameworld_update (500 ms, menu open
    // only) because it walks the managed list; the card reads the cached
    // number on the render thread. It is an upper bound on "moved", not a
    // promise: a destination with no standable ground under it is skipped by
    // the press, and the count cannot know that without running the probes it
    // exists to preview.
    int teleportable_bot_count_ = 0;
    ULONGLONG teleportable_bot_refresh_ms_ = 0;

    [[nodiscard]] int get_teleportable_bot_count() const;

    void refresh_teleportable_bot_count(Il2CppObjectInstance game_world_instance);

    void tp_all_impl();

    // Teleport a single target in front of you (Stupid.Solutions TeleportEntityToCrosshair style).
    // Mode: 0 = closest by world distance, 1 = closest to screen crosshair.
    SelectValue* tp_one_mode;
    ActionRowValue* tp_one;
    bool queue_tp_one = false;

    void tp_one_impl();

    // Role allow-list for TP All / TP One. When every filter is OFF → teleport all except BTR.
    // When any is ON → only matching kinds (BTR always excluded).
    CheckboxValue* tp_scav;
    CheckboxValue* tp_boss;
    CheckboxValue* tp_guard;
    CheckboxValue* tp_cultist;
    CheckboxValue* tp_raider;
    CheckboxValue* tp_rogue;
    CheckboxValue* tp_defector;
    CheckboxValue* tp_black_division;
    CheckboxValue* tp_pmc;
    // Zombies (WildSpawnType.IsInfected + infectedScreamer). Its own row because
    // the Halloween event spawns them as their own faction: they are not scavs
    // to teleport by association, and before this row existed an infected PMC
    // answered to the PMC filter instead.
    CheckboxValue* tp_infected;

    void draw_overlay(ImDrawList* draw_list) override;

    static bool is_local_player(Il2CppObjectInstance& player_instance);

    // Flat XZ destination in front of the player (ignore look pitch so bots don't end in floor/ceiling).
    // out_right is a unit horizontal vector for multi-bot spacing; the forward
    // vector it was derived from is {-out_right.z, 0, out_right.x}.
    static bool try_teleport_pos_in_front(Il2CppObjectInstance& main_player, unity::vector3& out,
        unity::vector3* out_right = nullptr, const float distance = 5.f);

    // The standable point nearest a teleport destination, read with
    // UnityEngine.AI.NavMesh.SamplePosition -- the same query the game's own
    // BotMover.CastFromPos (RVA 0x3D140D0) runs before it accepts a position:
    // SamplePosition within 0.15 m, then a Physics.Raycast over the result.
    // Snapping onto the navmesh is what keeps a bot off a ledge AND keeps the
    // mover from overriding the placement afterwards, because a point that is
    // already on the navmesh passes CastFromPos's own gate. `no_ground` means the
    // caller MUST skip the destination.
    //
    // The destination carries the PLAYER's feet height, which says nothing about
    // the ground six metres ahead -- so the probe sweeps the vertical through
    // the aim point (0, +-2, +-4, +-6 m) instead of sampling only at that
    // height. Sampling only at the player's height refused every bot in a press
    // on walkable dirt slopes, where the ground ahead is a few metres higher or
    // lower and the sampler's 2 m reach in each axis missed it.
    //
    // It is deliberately NOT a downward Physics.Raycast against
    // BotMover.terrainMask. That field holds NAVMESH AREA bits, not physics layer
    // bits -- BotMover's ctor computes `1 << NavMesh.GetAreaFromName("Terrain")`
    // (RVA 0x21E6200) -- so a raycast given it matches essentially no collider.
    // That is what made every destination report `no-ground` in the 2026-10-30
    // raid: the probe was asking for the wrong thing, not failing to find floor.
    static ground_probe resolve_ground_destination(const unity::vector3& dest, unity::vector3& out);

    // Cancel the bot's current movement, drop its goals, and put it on `dest`
    // through the game's own mover.
    //
    // Returns whether BotMover.Teleport accepted the point. False means the mover
    // refused it (or could not be resolved at all), and then only the caller's own
    // Player.Teleport has moved the body -- a distinction the rubberband report
    // needed and nothing recorded.
    //
    // Stop() is more than "stop walking". 1.3.0.0.48484's body (RVA 0x3E7FFE0)
    // clears IsMoving and forwards to BotMoverStateMachine.CurrentMoverState
    // .PathController.Stop (0x2818920), which nulls the controller's _curPath
    // after moving it to _lastPath -- so the bot does not resume the route it was
    // on. BotMover has no StopMove in this build; that call resolved to nothing
    // and has been removed.
    //
    // AiLimitModule::bot_clear_goals is what stops the brain re-pathing to the
    // enemy it was chasing: without it a bot with GoalEnemy set walks straight
    // back to where it came from once the mover's pause expires.
    static bool try_teleport_bot_path(Il2CppObject* player_object, const unity::vector3& dest);

    static void try_set_movement_transform_pos(Il2CppObject* player_object, const unity::vector3& dest);

    // Move a player object onto `dest` (which must already be ground-checked).
    // Returns the last BotMover.Teleport result, and logs when the bot is left
    // more than 1.5 m from where it was asked to go -- the falsifier for
    // "teleporting sometimes puts them back where they were".
    static bool teleport_player_to(Il2CppObject* player_object, const unity::vector3& dest);

    void kill_all_players(Il2CppObjectInstance& game_world_instance);

    bool tp_role_allowed(const eft_api::npc_kind kind) const;

    // Move every eligible player into ONE tight cluster in front of the local
    // player (a golden-angle disc, so the shape stays a clump rather than the
    // row the first implementation produced), each snapped onto the navmesh.
    void tp_all_players(Il2CppObjectInstance& game_world_instance, Il2CppObjectInstance& main_player);

    // Pick one eligible player and teleport them to ~5m in front of local player,
    // on a point the navmesh confirms a bot can stand on. A destination with no
    // standable point is refused rather than used (see resolve_ground_destination).
    void tp_one_player(Il2CppObjectInstance& game_world_instance, Il2CppObjectInstance& main_player);

    void gameworld_update(const Il2CppClass* game_world_class, Il2CppObjectInstance game_world_instance,
        Il2CppObjectInstance main_player) override;


  private:
    struct pending_spawn_entry
    {
        std::string label;
        int role = 0;
        int count = 1;
        int difficulty = 1;
        ULONGLONG request_ms = 0;
    };

    struct game_delay_entry
    {
        std::string text;
        int count = 0;
        float created_time = 0.f; // Unity Time.time when queued
        float waited_s = 0.f;
    };

    // TWO THREADS, ONE SNAPSHOT. refresh_game_spawn_queue() rebuilds these on the
    // game thread (gameworld_update, once a second); draw_spawn_queue_info()
    // copies them on the render thread (menu::draw). A vector replaced under a
    // reader is the same use-after-free shape as the ESP skeleton cache, so the
    // poll is the only writer and every read or write takes this lock. It is
    // held across the copy only -- never across an ImGui call or an IL2CPP call.
    std::mutex game_delay_mutex_;
    std::vector<pending_spawn_entry> pending_spawns_;
    std::vector<game_delay_entry> game_delay_lines_;
    int game_bots_delayed_ = 0;
    int game_in_spawn_process_ = 0;
    int game_wait_count_ = 0;
    ULONGLONG last_queue_poll_ms_ = 0;
    // Hysteresis: don't flash 30→0→30 when poll fails or list is mid-mutation.
    int empty_poll_streak_ = 0;
    // The cached BotSpawner, held through a weak GC link so a collected
    // (recycled) instance is re-resolved instead of read/written through.
    eft_api::weak_object_cache<Il2CppObject* (*)()> cached_spawner_;

    // The spawnable WildSpawnType ids and their labels, re-derived from the
    // GameDump/135148982 (build 1.3.5.1.48982) dump. ONE table: the SelectValue options, the id passed to
    // SpawnBotByTypeForce and the pending-queue label all read it, so a new bot
    // type is added in exactly one place.
    struct spawn_bot_entry
    {
        int role;
        // Initialised for the same reason test_pointer_members_initialised exists:
        // this struct has no constructor, so an initialiser-less pointer member is
        // exactly the indeterminate-pointer shape that rule is about. Every element
        // of the table below sets it, but the rule does not read tables.
        const char* label = nullptr;
    };

    static constexpr spawn_bot_entry spawn_bot_types_[] = {
        // Regular / scav
        {1, "Scav"},           // assault
        {0, "Sniper Scav"},    // marksman
        {10, "Cursed Scav"},   // cursedAssault
        {19, "Assault Group"}, // assaultGroup
        // PMC / raiders
        {9, "Raider"},       // pmcBot
        {24, "Rogue"},       // exUsec
        {75, "Rogue Free"},  // exUsecFree
        {52, "USEC PMC"},    // pmcUSEC
        {51, "BEAR PMC"},    // pmcBEAR
        // Reshala
        {3, "Reshala"},       // bossBully
        {5, "Reshala Guard"}, // followerBully
        // Killa / Shturman
        {6, "Killa"},           // bossKilla
        {7, "Shturman"},        // bossKojaniy
        {8, "Shturman Guard"},  // followerKojaniy
        // Glukhar + guards
        {11, "Glukhar"},           // bossGluhar
        {12, "Glukhar Assault"},   // followerGluharAssault
        {13, "Glukhar Security"},  // followerGluharSecurity
        {14, "Glukhar Scout"},     // followerGluharScout
        {15, "Glukhar Sniper"},    // followerGluharSnipe
        // Sanitar
        {17, "Sanitar"},       // bossSanitar
        {16, "Sanitar Guard"}, // followerSanitar
        // Tagilla
        {22, "Tagilla"},       // bossTagilla
        {23, "Tagilla Guard"}, // followerTagilla
        // Goons
        {26, "Knight"},      // bossKnight
        {27, "Big Pipe"},    // followerBigPipe
        {28, "BirdEye"},     // followerBirdEye
        // Kaban
        {32, "Kaban"},          // bossBoar
        {33, "Kaban Guard"},    // followerBoar
        {36, "Kaban Sniper"},   // bossBoarSniper
        {41, "Kaban Gus"},      // followerBoarClose1
        {42, "Kaban Basmach"},  // followerBoarClose2
        // Kollontay
        {43, "Kollontay"},           // bossKolontay
        {44, "Kollontay Assault"},   // followerKolontayAssault
        {45, "Kollontay Security"},  // followerKolontaySecurity
        // Zryachiy
        {29, "Zryachiy"},             // bossZryachiy
        {30, "Zryachiy Guard"},       // followerZryachiy
        {38, "Peaceful Zryachiy"},    // peacefullZryachiyEvent
        {40, "Revenge Zryachiy"},     // ravangeZryachiyEvent
        // Partisan
        {47, "Partisan"}, // bossPartisan
        // Cultists
        {21, "Cultist Priest"},       // sectantPriest
        {20, "Cultist Warrior"},      // sectantWarrior
        {39, "Cultist Priest Event"}, // sectactPriestEvent
        {57, "Predvestnik"},          // sectantPredvestnik
        {58, "Prizrak"},              // sectantPrizrak
        {59, "Oni"},                  // sectantOni
        // Events / misc
        {25, "Santa"},            // gifter
        {48, "Spirit Winter"},    // spiritWinter
        {49, "Spirit Spring"},    // spiritSpring
        {50, "Peacemaker"},       // peacemaker
        {53, "Skier"},            // skier
        {34, "Arena Fighter"},    // arenaFighter
        {35, "Arena Cleanup"},    // arenaFighterEvent
        {37, "Crazy Assault"},    // crazyAssaultEvent
        {46, "BTR Gunner"},       // shooterBTR
        // The tutorial raid's bot. It is the only role in the enum with no other
        // home: it never appears in a normal raid, so nothing in the mod would
        // otherwise name it. bossTest(2)/followerTest(4)/test(18) are deliberately
        // left out -- they are test stubs with no bot settings behind them.
        {71, "Assault Tutorial"}, // assaultTutorial
        // Infected
        {60, "Infected Assault"},   // infectedAssault
        {61, "Infected PMC"},       // infectedPmc
        {62, "Infected Civil"},     // infectedCivil
        {63, "Infected Laborant"},  // infectedLaborant
        {64, "Infected Tagilla"},   // infectedTagilla
        {83, "Infected Screamer"},  // infectedScreamer
        // Labyrinth
        {65, "Shadow of Tagilla"},   // bossTagillaAgro
        {66, "Shadow of Killa"},     // bossKillaAgro
        {67, "Labyrinth Guard"},     // tagillaHelperAgro
        {84, "Scourge Boss"},        // bossScourgeEventLab
        {85, "Scourge Follower"},    // followerScourgeEventLab
        // Black Division
        {68, "Black Division"},         // blackDivision
        {77, "Reshala BlackDiv"},       // bossBullyBlackDiv
        {78, "Reshala Guard BlackDiv"}, // followerBullyBlackDiv
        {79, "Raider BlackDiv"},        // pmcBotBlackDiv
        {82, "Raider BlackDiv Season"}, // pmcBotBlackDivSeason
        // VSRF
        {69, "vsRF"},        // vsRF
        {70, "vsRF Sniper"}, // vsRFSniper
        {73, "vsRF Fight"},  // vsRFFight
        // Other
        {72, "Sentry"},          // sentry
        {74, "Civilian"},        // civilian
        {76, "Boss Wedge"},      // bossWedge
        {80, "Boss Wedge Lab"},  // bossWedgeLab
        {81, "Wedge Lab Guard"}, // followerWedgeLab
    };

    static constexpr size_t spawn_bot_type_count_ =
        sizeof(spawn_bot_types_) / sizeof(spawn_bot_types_[0]);

    static constexpr auto spawn_bot_labels_ = [] {
        std::array<const char*, spawn_bot_type_count_> labels{};
        for (size_t i = 0; i < spawn_bot_type_count_; ++i)
            labels[i] = spawn_bot_types_[i].label;
        return labels;
    }();

    static Il2CppObject* try_get_local_game();

    static Il2CppObject* try_get_bots_controller(Il2CppObject* local_game);

    static Il2CppObject* try_get_bot_spawner(Il2CppObject* bots_controller);

    // Resolve the cached BotSpawner (LocalGame -> BotsController -> GetSpawner),
    // observe-only. This is the resolver the weak cache re-runs when the GC
    // collects the cached spawner.
    static Il2CppObject* resolve_cached_spawner();

    static Il2CppObject* try_create_bot_spawn_params(const int trigger_type);

    static bool try_spawn_bot_by_type(const int type_index, int count, int difficulty);

    static const char* role_label(const int type_index);

    static const char* difficulty_label(const int d);

    static float try_unity_time();

    // Requested entries leave when:
    //  1) raid ends (full clear)
    //  2) older than k_pending_max_age_ms (they are history, not live tracking)
    //  3) list cap (oldest dropped when > 24 after a new request)
    static constexpr ULONGLONG k_pending_max_age_ms = 90000; // 90s

    void prune_pending_spawns(const ULONGLONG now);

    void clear_game_delay_snapshot();

    // Apply new snapshot only on successful read. Empty results need N consecutive
    // empty polls before we clear UI (avoids 30→0→30 flicker while list mutates).
    void commit_game_delay_snapshot(
        const bool ok,
        const int wait_count,
        const int bots_delayed,
        const int in_process,
        std::vector<game_delay_entry>&& lines);

    void refresh_game_spawn_queue();

    void draw_spawn_queue_info();

    // --- Loot-to-me frame batcher --------------------------------------------
    //
    // One candidate row of the batcher. The template id is read once in the
    // press-frame scan and carried alongside the pointer: the sort compares ids
    // O(n log n) times and the merge-group walk O(n) times, and re-deriving each
    // through IL2CPP is two boundary crossings plus a string allocation per call.
    struct loot_batch_entry
    {
        Il2CppObject* loot = nullptr;
        std::string template_id;
    };

    // idle → merge_loose → place_loose → finish → idle. `finish` holds the quest
    // walk, the container pass and the summary log, which stay synchronous: the
    // walk is a small hashset, and the container pass's dominant cost is a single
    // atomic IL2CPP call that cannot be chunked (measured, EspModule.cpp).
    enum class loot_batch_phase { idle, merge_loose, place_loose, finish };
    loot_batch_phase loot_batch_phase_ = loot_batch_phase::idle;
    std::vector<loot_batch_entry> loot_batch_items_;
    std::vector<char> loot_batch_merged_away_;
    // Three cursors, because a group is not the resumption unit -- a currency pile
    // can be hundreds of ItemAddress.Add calls, each a full managed inventory op,
    // and stopping between groups would still lock up one frame per pile.
    // `cursor_` is the group start; `group_cursor_` is the next extra-stack index
    // inside the current group (0 = group not yet started); `carrier_cursor_` is the
    // index of the stack currently absorbing the group. It rotates forward to the
    // refused stack when the carrier fills, so the tail keeps folding into a new
    // carrier instead of landing as a run of separate piles -- the same move the
    // container pass makes with `i = next` (0 = the group's first stack).
    size_t loot_batch_cursor_ = 0;
    size_t loot_batch_group_cursor_ = 0;
    size_t loot_batch_carrier_cursor_ = 0;
    int loot_batch_merged_ = 0;
    // WHY A LOOSE GROUP DID NOT FULLY MERGE. `loot_batch_merged_` says how many
    // stacks WERE absorbed and says nothing about the ones that were not, which is
    // the "some stacks weren't merged" report: a refused stack and a stack that
    // never got attempted look identical in that number.
    //
    // `merge_refused` is a stack the carrier would not take -- either it would
    // exceed StackMaxSize (capacity) or the game's Merge refused it -- and
    // `merge_skipped` is a stack never attempted at all, because its LootItem was
    // dead or its GameObject could not be resolved. The two mean different fixes,
    // so they are counted apart.
    int loot_batch_merge_refused_ = 0;
    int loot_batch_merge_skipped_ = 0;
    // The container pass's piles, folded into a same-template pile. Kept apart from
    // `loot_batch_merged_` so "merged N loose stack(s)" keeps meaning the loose
    // phase rather than "some of it was the crate pass";
    // `fold_refused` is a thrown pile that neither a ground pile nor an earlier
    // thrown pile would take, so it stays in the world as its own pile.
    // See WorldModule::fold_thrown_piles.
    int loot_batch_folded_ = 0;
    int loot_batch_fold_refused_ = 0;
    // The LOOSE path's reap of the merged-away LootItem.
    //
    // The loose path is the one where reaping is legal: its candidates are
    // EFT.Interactive.LootItem : InteractableObject : PoolSafeMonoBehaviour, a
    // MonoBehaviour, so Component.get_gameObject is meaningful on them. The
    // container path's candidates are EFT.Item, which has no base class at all
    // and therefore no GameObject -- see the note at the container merge.
    //
    // These counters are the loose path's analogue of the container path's, and
    // they are the falsifier the handoff asks for: `merge_shells_reaped > 0` is
    // what a working reap looks like.
    int loot_tp_merged_shells_reaped_ = 0;
    std::array<int, static_cast<size_t>(reap_outcome::fallback_setactive_faulted) + 1>
        loot_tp_merged_reap_failures_{};
    // The clock for the game's own quest-item list read, which is what makes the
    // sidequest handover items reachable at all. See WorldModule::gameworld_update.
    ULONGLONG spawned_quest_ids_last_ms_ = 0;
    // The stable world identity the loot-teleporter raid state was last reset for.
    //
    // application_update() clears the batch at RAID END (!is_in_raid), but a
    // raid->raid transit keeps is_in_raid true while game_state::begin_world_handover
    // bumps world_epoch, so that clear never fires and the batch / pending press /
    // container report all survive the world swap holding the previous world's
    // pointers. gameworld_update() keys the SAME reset on this epoch so a transit
    // boundary clears the state and the first bring re-walks the NEW world. Keyed
    // on game_world_identity() rather than the raw GameWorld pointer for the same
    // reason EspModule::last_world_epoch_ is (the raw pointer is unstable between
    // frames around a hideout->raid load).
    unsigned long long last_world_epoch_ = 0;
    int loot_batch_moved_ = 0;
    // WHY THE LOOSE PATH MOVED NOTHING, and the three reasons are different
    // failures: an absorbed stack (the shell is left, which is correct), a dead
    // object (the raid moved on), and a LootItem with no GameObject (the object
    // is not in the world).
    //
    // "in-set 6, moved 0" has been the symptom, and the report could not say
    // which of the three it was -- so the count is in the report now.
    int loot_batch_skipped_merged_ = 0;
    int loot_batch_skipped_dead_ = 0;
    int loot_batch_skipped_nogo_ = 0;
    int loot_batch_skipped_notransform_ = 0;
    // How many items the QUEST walk matched, as against how many it moved.
    // "matched 0" and "matched 6, moved 0" are different failures and the
    // report said the same thing for both.
    int loot_batch_quest_matched_ = 0;
    // The LOOSE walk's quest-set probe.
    //
    // MEMBERS, not locals, and the compiler is what taught me that: the scan runs in
    // gameworld_update and the summary line that reports it runs in
    // run_loot_batch_step, on a later frame, because the batch is budgeted. The first
    // version of this was four locals at the scan and did not compile -- which is a
    // better failure than a stale reading, but only by accident.
    //
    // The container probe's twin, over LootItems instead of crate contents. It exists
    // because sidequest handover items lie on the floor, and a probe that only walks
    // crates reports `in-set 0` faithfully forever while never once looking where the
    // item actually is.
    int loot_batch_quest_seen_ = 0;
    int loot_batch_quest_in_set_ = 0;
    int loot_batch_quest_empty_ids_ = 0;
    std::vector<std::string> loot_batch_quest_sample_;
    // THE RING CURSOR, as one value.
    //
    // It was four loose members -- the radius, the index within the ring, the
    // items per ring, and the centre -- and their joint invariant (in_ring <
    // per_ring, and per_ring derived from the radius) was re-established in
    // three places and asserted nowhere. A struct makes the invariant local:
    // it cannot be half-updated without the compiler seeing it.
    //
    // It is carried as members so the container pass CONTINUES the rings the
    // loose loot started, across frames. That part was always right.
    struct ring_cursor {
        float radius = 0.f;
        int in_ring = 0;
        int per_ring = 0;
        unity::vector3 center{};
        // The position next_position last handed out, so a same-template stack
        // can reuse its X/Z and only raise Y. Only read through
        // stacked_position, which is only called after next_position, so a
        // default-zero `last` is never observed.
        unity::vector3 last{};

        // How many items fit in one ring, for a given radius. The spacing is
        // fixed, so this is a function of the radius alone.
        [[nodiscard]] int items_per_ring(const float spacing) const;

        // Start a new set of rings around a centre.
        void reset(const unity::vector3& at, const float ring_radius, const float spacing);

        // The next ring position, advancing the cursor. The caller writes it
        // to the item's transform. `height_offset` is the player's vertical
        // lift, applied to the centre's Y.
        [[nodiscard]] unity::vector3 next_position(float height_offset);

        // The last slot's X/Z at a caller-chosen height offset, WITHOUT advancing
        // the cursor. This is the stacked-item twin of next_position: a run of the
        // same template reuses one slot and only raises Y. The height is an OFFSET
        // added to the centre's Y, exactly like next_position's height_offset --
        // without the centre the stack lands at world Y ~ 0 + offset.
        [[nodiscard]] unity::vector3 stacked_position(const float height) const {
            return { last.x, center.y + height, last.z };
        }
    };
    ring_cursor loot_batch_rings_{};
    // The vertical stack's identity and depth, carried as members so a
    // budgeted place phase resumes the same stack across frames. A run of
    // equal template ids shares one ring slot: the first item advances the
    // ring, each later one reuses that slot and raises Y by k_loot_stack_step.
    std::string loot_batch_stack_id_;
    int loot_batch_stack_height_ = 0;
    // How many items landed on a same-template sibling rather than on a fresh
    // ring slot. Reported on the summary line so the stacking is visible in
    // the log, not just in the world.
    int loot_batch_stacked_ = 0;
    int loot_batch_filter_ = 0;

    // QPC, not GetTickCount64: ~15.6 ms timer granularity against a ~3 ms budget
    // is a budget that never expires. The deadline itself is computed fresh per
    // step call, never stored -- the reverted batching attempt stored its t0 at
    // trigger time and every later frame inherited it.
    static constexpr int k_loot_batch_budget_ms = 3;

    // Runs at most ~3 ms of the pending merge/place work; safe to call every
    // gameworld_update while the phase is not idle.
    void run_loot_batch_step(Il2CppObjectInstance& game_world_instance,
        Il2CppObjectInstance& main_player);

    // Clears every raid-scoped loot-teleporter value: the running batch (which may
    // hold LootItem* from the previous world), the pending press, the spawned
    // quest-item set, and the container report flag. Idempotent and observe-only;
    // called from application_update() at raid end and from gameworld_update() on a
    // world_epoch change (a transit keeps is_in_raid true, so the raid-end call
    // alone does not cover it).
    void reset_loot_raid_state();

    // world_reset-registry thunk. A raw function pointer in the registry cannot capture
    // `this`, so the thunk reaches the instance through the file-local slot set in the
    // constructor (WorldModule.cpp). Declared here (not free) so it may call the private
    // reset_loot_raid_state() above.
    static void world_reset_thunk() noexcept;

    // Folds each pile the container pass just threw into a ground pile of the same
    // template, reaping the thrown shell.
    //
    // THIS EXISTS BECAUSE OF THE PHASE ORDER, and the order is not obvious. A press
    // runs idle -> merge_loose -> place_loose -> finish, and the container pass runs
    // inside `finish` -- so by the time a crate's roubles become a pile in the ring,
    // the loose merge has long since finished, and two piles of the same template,
    // both comfortably under StackMaxSize, sit side by side unmerged. That is the
    // "some stacks still didn't merge while under the maximum stack limit" report:
    // neither pile was ever a merge candidate, and no counter could say so because
    // nothing attempted them.
    //
    // The ground pile absorbs the thrown one (the direction the loose path already
    // proves works between two ground piles), and the thrown shell is reaped with
    // the loose path's reap -- the thrown object is a LootItem, a Component, so that
    // reap is legal here in a way it never was for a container grid item.
    void fold_thrown_piles(Il2CppObject* game_world,
        const std::vector<loot_batch_entry>& thrown_piles);

    // The predicate shared by the press-frame scan, the quest walk and the
    // container pass -- one body, so the three call sites cannot drift.

    // THE HIDEOUT COUNT is INFORMATION, not a budget. The ESP row says "need 7";
    // the hideout teleport filter moves every matching item it can reach. The
    // player pressed a button that says "take all of this", and an addon-side
    // cap on how much to take was a second, invisible rule on top of it.

    // HOW MANY ITEMS THE DEV/TEST GATE REFUSED this press, and the first few ids
    // so a refusal can be read rather than counted.
    //
    // It exists because that gate is the one refusal on the press path that
    // could not be named. The 2026-10-31 log had two candidate causes for a
    // press that matched nothing -- "the set is wrong" and "the items are not
    // there" -- and the gate was a third that neither the set-size line nor the
    // per-item probe could see: it refuses before the predicate runs, so a
    // swallowed quest item looks exactly like an item that did not match.
    //
    // MEMBERS, not locals, for the same reason as the quest probe below: the
    // scan runs in run_loot_batch_step and the summary is built in a later step.
    mutable int loot_batch_dev_refused_ = 0;
    mutable std::vector<std::string> loot_batch_dev_refused_sample_;
    // THE GHOST GATE'S REFUSALS, counted for the same reason as the dev gate
    // above: it answers before the predicate runs, so without a counter a
    // swallowed handed-over quest item reads as "did not match". Reset per
    // press in loot_to_me_impl, like the dev counter.
    mutable int loot_batch_ghost_refused_ = 0;
    // THE RIGGED-SPAWN GATE'S REFUSALS, counted for the same reason as the two
    // above: it answers before the predicate runs, so a swallowed bait item
    // would otherwise read as "did not match". Reset per press in loot_to_me_impl.
    mutable int loot_batch_honeypot_refused_ = 0;

    // loot_obj is the LootItem, and is null on the container path: an item inside
    // a crate has no world position of its own, so the rigged-spawn gate has
    // nothing to test there. Only the loose-loot callers pass it.
    [[nodiscard]] bool loot_item_matches(Il2CppObject* item_obj, const std::string& template_id,
        int loot_filter, bool force_quest, Il2CppObject* main_player,
        Il2CppObject* loot_obj = nullptr) const;
};
