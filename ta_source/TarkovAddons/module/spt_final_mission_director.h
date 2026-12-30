#pragma once
#include <cctype>
#include <cmath>
#include <cstdint>
#include <format>
#include <string>
#include <vector>

#include "../il2cpp/Il2CppObjectInstance.h"
#include "../il2cpp/il2utils.h"
#include "../il2cpp/unity.h"
#include "../util/logger.h"
#include "cutscene_api.h"
#include "game_state.h"
#include "constants.h"

// spt_final_mission_director.h -- the Terminal final-mission offline director.
//
// Ported from SPTushonka FinalMissionDirectorPatches (NCSA License, Copyright (c)
// 2026 SPTushonka). See spt-modules/LICENSE.md.
//
// The dedicated server owns four steps of the Terminal ending offline: strip the
// player's gear, start the intro cutscene, arm the exit zone when the pier gate
// opens, and evacuate when the zone's clock runs out. This port drives the same
// sequence from the local game thread via two postfix hooks --
// GameWorld.OnGameStarted (Reset + Begin) and TarkovApplication.Update (Tick).
//
// PORTED (this pass): the whole OUTER state machine -- OnGameStarted/Tick, the
// intro frame logic (TryStartIntro: 120-frame delay + both banks ready, then
// server.StartCutscene through cutscene_api), gate discovery (FindGates by the
// pier key 6866adbe09b973bf45094339), and zone arming (FinallExitZone.InitZoneServer
// when the pier gate is open). Also ported: the collider-bounds zone-membership
// test (InZone, via the get_bounds sret ABI teleport_area_game.h / playable_bounds.h
// already pin) and the OnQuest quest-status read (Profile.QuestsData walk). Every
// read is by-name (fault-safe: a miss logs and skips, never guesses an offset) and
// every hook is deferred/observe-only.
//
// STUBBED (log + skip, precise reason at each site): the deep inventory strip
// (ItemManipulator.Move/Remove return OperationResult<T> by hidden sret and route
// through IOperationResult.CanExecute + TryRunNetworkTransaction, a
// struct-by-value + interface-virtual ABI this module does not yet reach), and
// the HasItem/HasRequiredItems ending check (Inventory.GetAllItemByTemplate
// returns a lazily-evaluated IEnumerable<Item>). The three evacuation ACTIONS
// (ChangeFinalExitStateEvent.Invoke, FinallExitZone.GetVariantCutsceneId /
// ActivateCutsceneForPlayer / ImmediateBadEndForPlayer) are PORTED in
// evacuation() below; because has_required_items stays false-closed, the good
// ending is unreachable and the bad end only fires on a PROVEN "outside the
// zone" (never on an unknown item check). Ending a raid on a wrong guess is
// worse than skipping it.

namespace spt_final_mission {

    // ---- constants (from FinalMissionDirectorPatches) -------------------------
    // intro_delay_frames / lag_compensation_seconds / gate_poll_interval_frames
    // live in module/constants.h (constants::spt_final_mission).
    inline constexpr const char* kPierDoorKey = "6866adbe09b973bf45094339";
    // EDoorState.Open (EFT.Interactive, [Flags] byte enum). dump.cs:512996.
    inline constexpr std::uint8_t kDoorStateOpen = 4;

    // ---- director state (game-thread only, like the SPT statics) ------------
    // g_world / g_bank / g_zone are held across the raid and DEREFERENCED by the
    // cutscene/evacuation drives below, so they are weak_object_handle: the GC's own
    // "collected?" answer replaces the null checks, which a recycled address passes.
    inline il2cpp::weak_object_handle g_world;   // GameWorld, captured at OnGameStarted
    inline il2cpp::weak_object_handle g_bank;    // MapTimelinesBank
    inline il2cpp::weak_object_handle g_zone;    // FinallExitZone
    inline std::string g_timer_cutscene_id;      // StartCutsceneByTimer.cutsceneId
    inline unsigned long long g_epoch = 0;       // game_state::game_world_identity at Begin
    inline int g_frames = 0;
    inline bool g_inventory_taken = false;
    inline bool g_intro_started = false;
    inline bool g_timer_cutscene_seen = false;
    inline bool g_zone_initialised = false;
    inline bool g_state_sent = false;
    inline bool g_evacuated = false;
    inline bool g_gates_scanned = false;         // FindGates runs at most once per raid
    inline std::vector<Il2CppObject*> g_gates;   // WorldInteractiveObject with the pier key

    // ---- small helpers --------------------------------------------------------

    inline Il2CppImage* image() {
        return il2utils::resolve_image("Assembly-CSharp.dll");
    }

    // Case-insensitive "terminal" substring, the cheapest Terminal gate there is.
    inline bool is_terminal(const std::string& location_id) {
        std::string lower = location_id;
        for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return lower.find("terminal") != std::string::npos;
    }

    // First scene object of a CommonAssets.Scripts.Cutscenes / EFT type. Returns
    // nullptr (not a crash) when the System.Type or the search does not resolve.
    // MAIN-THREAD ONLY, and every caller here runs on the game thread.
    inline Il2CppObject* find_first(const char* ns, const char* name, bool include_inactive) {
        Il2CppImage* img = image();
        if (!img) return nullptr;
        Il2CppObject* type = il2utils::get_system_type(img, ns, name);
        if (!type) return nullptr;
        const scene_search::view view = scene_search::find_objects(
            type, include_inactive, GetTickCount64(), 0);
        return view.objects.empty() ? nullptr : view.objects.front();
    }

    inline Il2CppObject* world_server() {
        return cutscene_api::object_field(g_world, "<CutscenesServerController>k__BackingField");
    }
    inline Il2CppObject* world_client() {
        return cutscene_api::object_field(g_world, "<CutscenesClientController>k__BackingField");
    }
    inline Il2CppObject* world_main_player() {
        return cutscene_api::object_field(g_world, "MainPlayer");
    }

    inline int player_id(Il2CppObject* player) {
        if (!player) return -1;
        return Il2CppObjectInstance(player).call_or<int>("get_PlayerId", 0, -1);
    }

    // CheckPlayerInCutscene(IPlayer, out CutsceneProcess). The `out` reference is a
    // CutsceneProcess** in the native ABI; a miss fails closed to "not in cutscene".
    inline bool check_player_in_cutscene(Il2CppObject* server, Il2CppObject* player,
        std::string& out_cutscene_id) {
        out_cutscene_id.clear();
        if (!server || !player) return false;
        Il2CppObject* process = nullptr;
        const bool in_cutscene = Il2CppObjectInstance(server).call_or<bool>(
            "CheckPlayerInCutscene", 2, false, player, &process);
        if (process) out_cutscene_id = cutscene_api::string_field(process, "currentCutsceneId");
        return in_cutscene;
    }

    // ---- Reset / Begin ---------------------------------------------------------

    inline void reset() {
        g_world.reset();
        g_bank.reset();
        g_zone.reset();
        g_timer_cutscene_id.clear();
        g_epoch = 0;
        g_frames = 0;
        g_inventory_taken = false;
        g_intro_started = false;
        g_timer_cutscene_seen = false;
        g_zone_initialised = false;
        g_state_sent = false;
        g_evacuated = false;
        g_gates_scanned = false;
        g_gates.clear();
    }

    inline void begin(Il2CppObject* world) {
        Il2CppObject* bank = find_first("CommonAssets.Scripts.Cutscenes", "MapTimelinesBank", false);
        Il2CppObject* server = cutscene_api::object_field(world, "<CutscenesServerController>k__BackingField");
        Il2CppObject* client = cutscene_api::object_field(world, "<CutscenesClientController>k__BackingField");
        if (!bank || !server || !client) {
            // The controllers' own Init is async; without both there is nothing to drive.
            logger::info(std::format(
                "final mission: bank/controllers not ready (bank={}, server={}, client={}); not starting",
                bank ? "found" : "missing", server ? "found" : "missing", client ? "found" : "missing"));
            return;
        }

        g_world.attach(world);
        g_bank.attach(bank);
        g_epoch = game_state::game_world_identity();
        g_zone.attach(find_first("CommonAssets.Scripts.Cutscenes", "FinallExitZone", /*include_inactive=*/true));
        Il2CppObject* timer = find_first("CommonAssets.Scripts.Cutscenes", "StartCutsceneByTimer", false);
        g_timer_cutscene_id = timer ? cutscene_api::string_field(timer, "cutsceneId") : std::string();

        logger::info(std::format("final mission: {} timeline(s), exit zone {}, timer cutscene '{}'",
            cutscene_api::timeline_count(g_bank),
            g_zone ? "found" : "missing",
            g_timer_cutscene_id));
    }

    // ---- inventory strip (STUB -- see header note) ------------------------------

    // The dedicated server moves the player's gear into a free private container
    // before the intro. NOT PORTED: the strip routes through ItemManipulator.Move
    // (OperationResult<MoveResult>) / Remove (OperationResult<RemoveResult>) --
    // static methods returning a 16-byte struct via the hidden sret buffer, whose
    // result is then handed to IOperationResult.CanExecute (interface-virtual
    // dispatch) and InventoryController.TryRunNetworkTransaction. dump.cs:462716 /
    // 462816. The mod's existing item helpers (detach_item_from_owner, add_item,
    // merge_item_into) move an item for ThrowItem, not into a live container grid
    // through that transaction path, and reusing them here would be a guess that
    // can lose or orphan gear -- worse than leaving it on the player. So this pass
    // only observes: it finds the scene's taker and logs how many private
    // containers are available, then lets the intro proceed with gear still on.
    inline void take_away_inventory(Il2CppObject* player) {
        Il2CppObject* taker = find_first("CommonAssets.Scripts.Cutscenes",
            "TakeInventoryFromConnectedPlayer", false);
        if (!taker) {
            logger::info("final mission: no TakeInventoryFromConnectedPlayer in the scene; gear left on the player");
            return;
        }
        auto* containers = reinterpret_cast<unity::list*>(
            cutscene_api::object_field(taker, "containers"));
        const int container_count = containers ? containers->m_i_size : -1;
        logger::info(std::format(
            "final mission: inventory strip NOT ported yet; {} private container(s) available, gear left on player (observe-only)",
            container_count));
    }

    // ---- intro -----------------------------------------------------------------

    inline void try_start_intro(Il2CppObject* server, Il2CppObject* client, Il2CppObject* player) {
        // The controllers' own Init runs async; both must have found the bank first.
        if (g_frames < constants::spt_final_mission::intro_delay_frames
            || !cutscene_api::object_field(server, "_timelinesMapBank")
            || !cutscene_api::object_field(client, "_timelinesMapBank")) {
            return;
        }

        if (!g_inventory_taken) {
            g_inventory_taken = true;
            take_away_inventory(player);
        }

        g_intro_started = true;
        float* lag = cutscene_api::field_address<float>(server, "_lagTimeCompensation");
        if (lag) *lag = constants::spt_final_mission::lag_compensation_seconds;

        Il2CppObject* start_raid = find_first("CommonAssets.Scripts.Cutscenes",
            "StartCutsceneByStartRaid", false);
        if (!start_raid) {
            logger::info("final mission: no start-raid marker, intro skipped");
            return;
        }

        const cutscene_api::timeline_data* intro = cutscene_api::timeline_at(g_bank, 0);
        if (!intro || !intro->cutscene_id) {
            logger::info("final mission: bank has no intro timeline, intro skipped");
            return;
        }
        const std::string intro_id = il2utils::conv_string(intro->cutscene_id);

        Il2CppObject* ids = cutscene_api::make_player_id_list(client, player_id(player), "final mission");
        if (!ids) {
            logger::warn("final mission: could not build the player-id list; intro skipped");
            return;
        }

        const cutscene_api::methods m = cutscene_api::resolve_methods();
        if (!m.start_ready()) {
            logger::warn("final mission: server.StartCutscene did not resolve; intro skipped");
            return;
        }
        Il2CppObject* process = m.start_cutscene(server,
            il2cpp::il2cpp_string_new(intro_id.c_str()), ids, false, false, 0.0f,
            m.start_cutscene_mi);
        logger::info(std::format("final mission: intro '{}' {}", intro_id,
            process ? "started" : "refused"));
    }

    // ---- gates / arming ---------------------------------------------------------

    // Find the pier gate (the WorldInteractiveObject whose KeyId is the pier key).
    // Runs once per raid; an empty result means "arm on zone entry" which this pass
    // does not yet do (InZone is stubbed), so an empty result arms on gate-open only.
    inline void find_gates() {
        g_gates_scanned = true;
        g_gates.clear();
        Il2CppImage* img = image();
        if (!img) return;
        Il2CppObject* door_type = il2utils::get_system_type(img, "EFT.Interactive", "WorldInteractiveObject");
        if (!door_type) return;
        const scene_search::view doors = scene_search::find_objects(
            door_type, true, GetTickCount64(), 0);
        if (doors.objects.empty()) return;
        for (Il2CppObject* door : doors.objects) {
            if (!door) continue;
            const std::string key = cutscene_api::string_field(door, "KeyId");
            if (key != kPierDoorKey) continue;
            g_gates.push_back(door);
            const std::uint8_t state = Il2CppObjectInstance(door).call_or<std::uint8_t>(
                "get_DoorState", 0, std::uint8_t{0});
            logger::info(std::format("final mission: pier gate '{}' state={}",
                cutscene_api::string_field(door, "Id"), static_cast<int>(state)));
        }
        if (g_gates.empty())
            logger::info("final mission: no door takes the pier key; arming on zone entry");
    }

    // PORTED: whether the player's world position lies inside any of the exit
    // zone's colliders. Mirrors the SPT InZone -- GetComponentsInChildren<Collider>
    // then Bounds.Contains(position). Collider.get_bounds() returns the value-type
    // Bounds (2xVector3) through IL2CPP's hidden sret buffer, the exact ABI
    // teleport_area_game.h and playable_bounds.h already pin; Contains is the AABB
    // test |p - center| <= extents per axis. Fault-safe: any unresolved read returns
    // `unknown`, and callers treat `unknown` as "not in zone", so a wrong guess can
    // never end a raid.
    enum class zone_membership { inside, outside, unknown };
    inline zone_membership in_zone(Il2CppObject* player) {
        if (!g_zone) return zone_membership::unknown;

        unity::vector3 pos{};
        if (!unity::component_world_position(player, pos))
            return zone_membership::unknown;

        Il2CppObject* go = unity::component_get_game_object(g_zone);
        if (!go) return zone_membership::unknown;

        Il2CppImage* physics = il2utils::resolve_image("UnityEngine.PhysicsModule.dll");
        static Il2CppObject* collider_type = nullptr;
        if (!collider_type && physics)
            collider_type = il2utils::get_system_type(physics, "UnityEngine", "Collider");
        const Il2CppClass* collider_class = physics
            ? il2utils::resolve_class(physics, "UnityEngine", "Collider") : nullptr;
        if (!collider_type || !collider_class)
            return zone_membership::unknown;

        using get_bounds_sig = void (*)(unity::bounds*, Il2CppObject*, const MethodInfo*);
        const MethodInfo* bounds_mi = nullptr;
        const auto get_bounds = il2utils::get_method<get_bounds_sig>(
            collider_class, "get_bounds", 0, false, false, &bounds_mi);
        if (!get_bounds || !bounds_mi)
            return zone_membership::unknown;

        Il2CppArray* colliders = unity::gameobject_get_components_in_children(
            go, collider_type, /*include_inactive=*/true);
        if (!colliders || colliders->max_length <= 0)
            return zone_membership::unknown;

        bool saw_any = false;
        for (Il2CppObject* collider : eft_api::il2cpp_array_range<Il2CppObject*>(colliders)) {
            if (!il2utils::is_plausible_managed_pointer(collider)) continue;
            unity::bounds b{};
            get_bounds(&b, collider, bounds_mi);
            saw_any = true;
            if (std::fabs(pos.x - b.m_v_center.x) <= b.m_v_extents.x
                && std::fabs(pos.y - b.m_v_center.y) <= b.m_v_extents.y
                && std::fabs(pos.z - b.m_v_center.z) <= b.m_v_extents.z) {
                return zone_membership::inside;
            }
        }
        return saw_any ? zone_membership::outside : zone_membership::unknown;
    }

    // Arm the exit zone once the pier gate is open, or -- when no gate takes the
    // pier key -- once the player is in the zone (InZone). InitZoneServer is the
    // game's own public arming API.
    inline void arm_when_gate_opens(Il2CppObject* player) {
        if (g_frames % constants::spt_final_mission::gate_poll_interval_frames != 0) return;

        if (!g_gates_scanned) find_gates();
        bool open = false;
        for (Il2CppObject* gate : g_gates) {
            if (!gate) continue;
            const std::uint8_t state = Il2CppObjectInstance(gate).call_or<std::uint8_t>(
                "get_DoorState", 0, std::uint8_t{0});
            if ((state & kDoorStateOpen) != 0) { open = true; break; }
        }
        if (!open && !(g_gates.empty() && in_zone(player) == zone_membership::inside)) return;

        g_zone_initialised = true;
        if (!g_zone) {
            logger::warn("final mission: pier gate open but the exit zone is missing; cannot arm");
            return;
        }
        Il2CppObjectInstance(g_zone).call_or_void<void (*)(Il2CppObject*)>("InitZoneServer", 0);

        auto* requirements = reinterpret_cast<unity::list*>(
            cutscene_api::object_field(g_zone, "questItemsRequirements"));
        const int req_count = requirements ? requirements->m_i_size : 0;
        logger::info(std::format("final mission: exit zone armed, quest requirements={} seats={} timer={}",
            req_count,
            cutscene_api::value_field<int>(g_zone, "_playersToEvacuate"),
            cutscene_api::value_field<float>(g_zone, "evacuateTimer")));
    }

    // ---- evacuation (STUB for the actions -- see header note) --------------------

    // PORTED: whether the player is on `quest_id` (Started or AvailableForFinish).
    // Mirrors the SPT OnQuest: walk Profile.QuestsData (List<QuestStatusData>) and
    // match each entry's Id string + Status enum. EQuestStatus: Started = 2,
    // AvailableForFinish = 3 (dump.cs:638981). Read-only and fault-safe: any miss
    // returns false ("not on this quest"), which can only steer the ending away
    // from an item the player provably does not need.
    inline bool on_quest(Il2CppObject* player, const std::string& quest_id) {
        if (!player || quest_id.empty()) return false;
        Il2CppObjectInstance inst(player);
        Il2CppObject* profile = inst.call_or<Il2CppObject*>("get_Profile", 0, nullptr);
        if (!profile) return false;

        auto* quests = reinterpret_cast<unity::list*>(
            cutscene_api::object_field(profile, "QuestsData"));
        if (!quests || !quests->m_p_list_array) return false;
        const size_t count = quests->live_count();
        const auto entries = eft_api::il2cpp_array_range<Il2CppObject*>(quests->m_p_list_array, count);
        for (Il2CppObject* quest : entries) {
            if (!il2utils::is_plausible_managed_pointer(quest)) continue;
            if (cutscene_api::string_field(quest, "Id") != quest_id) continue;
            const int status = cutscene_api::value_field<int>(quest, "Status");
            return status == 2 || status == 3;
        }
        return false;
    }

    // STUB: does the player carry an item of `template_id`? The SPT HasItem calls
    // Profile.Inventory.GetAllItemByTemplate(string) (dump.cs:456312), which returns
    // a lazily-evaluated IEnumerable<Item> (a compiler-generated iterator state
    // machine). Enumerating it means driving MoveNext/Current on that state machine,
    // and walking the inventory's grids/slots by hand instead would guess which
    // containers hold quest items. A wrong `true` here picks the wrong ending, so
    // this fails closed to false rather than guess.
    inline bool has_item(Il2CppObject* /*player*/, const std::string& /*template_id*/) {
        return false; // not ported (IEnumerable<Item> lazy enumeration)
    }

    // STUB: every required quest item is carried. Depends on has_item, so it is
    // stubbed transitively; a wrong answer would send `available` instead of
    // `noItem` and start the good-ending cutscene for a player without the item.
    inline bool has_required_items(Il2CppObject* /*player*/) {
        return false; // not ported (depends on has_item)
    }

    // ---- evacuation actions (PORTED) --------------------------------------------

    // EFinalExitStatus (CommonAssets.Scripts.Cutscenes, dump.cs:5584). The value
    // ChangeFinalExitStateEvent.exitStatus carries to the client's exit panel.
    enum class final_exit_status : std::int32_t {
        available = 0,
        no_item = 1,
        over_count = 2,
        not_in_zone = 3,
    };

    // Send the exit-panel state. ChangeFinalExitStateEvent (SyncEventFromServer)
    // declares public Invoke(int idPlayer, EFinalExitStatus status); its body
    // writes the playerId/exitStatus backing fields (0x18 / 0x1C) then tail-jmps
    // to BaseEvent.Invoke(), which dispatches through CommonEventData.Dispatch --
    // the same broadcast the dedicated server makes. The SPT source builds a fresh
    // instance (`new ChangeFinalExitStateEvent { ... }`), so a fresh
    // il2cpp_object_new instance is allocated per send. Observe-only: the class
    // must already be initialised (FinallExitZone registers it in Start()).
    inline bool send_final_exit_state(int player_id, int status) {
        Il2CppImage* img = image();
        if (!img) return false;
        const Il2CppClass* evt_class = il2utils::resolve_class(
            img, "CommonAssets.Scripts.Cutscenes", "ChangeFinalExitStateEvent");
        if (!evt_class || !il2cpp::il2cpp_class_initialized(evt_class)) return false;

        Il2CppObject* evt = il2cpp::il2cpp_object_new(evt_class);
        if (!evt) return false;

        // Invoke is a plain instance method (this, int, int): it reads edx
        // (idPlayer) and r8d (status) and tail-jmps to BaseEvent.Invoke() -- no
        // shared-generic MethodInfo* is consumed, so call the raw pointer at the
        // exact arity rather than through the with_methodinfo wrapper.
        using invoke_sig = void (*)(Il2CppObject*, int, int);
        const auto invoke = il2utils::get_method<invoke_sig>(
            evt_class, "Invoke", 2, true, false);
        if (!invoke.get()) return false;
        invoke.get()(evt, player_id, status);
        return true;
    }

    // Drive the exit zone's clock: send the exit-panel state on the
    // outside->inside edge, then -- once the zone's own clock has run out --
    // start the good-ending cutscene or the bad end. PORTED from the SPT
    // Evacuation(), with one safety change: has_required_items is still
    // false-closed (has_item is stubbed), so its `false` means "cannot tell" as
    // much as "lacks the item". The bad end therefore only fires on a PROVEN
    // "outside the zone"; a player inside the zone with an unknown item check
    // logs and returns rather than guess an ending.
    inline void evacuation(Il2CppObject* player) {
        if (g_frames % constants::spt_final_mission::gate_poll_interval_frames != 0) return;
        if (!g_zone) return;

        const zone_membership membership = in_zone(player);
        const bool has_items = has_required_items(player);

        // Exit-panel state. The zone's own enter callback is server-only, so the
        // offline client sends ChangeFinalExitStateEvent on the outside->inside
        // edge (SPT `_stateSent`). SPT sends `hasItems ? available : noItem`; with
        // has_required_items false-closed that shape would always send `noItem`
        // and tell a player who DOES carry the item that they are missing it.
        // Send `available` (the one provable fact -- the player is in the zone)
        // and log the item check as unknown.
        if (membership == zone_membership::inside) {
            if (!g_state_sent) {
                g_state_sent = true;
                const int pid = player_id(player);
                if (pid <= 0) {
                    logger::warn("final mission: exit panel state not sent -- player Id unreadable");
                } else if (send_final_exit_state(pid, static_cast<int>(final_exit_status::available))) {
                    logger::info("final mission: exit panel state sent (available; quest-item check unknown)");
                } else {
                    logger::warn("final mission: ChangeFinalExitStateEvent did not resolve; exit panel state not sent");
                }
            }
        } else if (membership == zone_membership::outside) {
            g_state_sent = false;   // re-arm the edge for a later re-entry
        }

        if (g_evacuated) return;
        const bool evac_initialized = cutscene_api::value_field<bool>(g_zone, "_evacuateInitialized");
        if (!evac_initialized) return;
        g_evacuated = true;

        switch (membership) {
        case zone_membership::outside:
            // Proven outside the zone: bad end, independent of the item (SPT !inZone).
            Il2CppObjectInstance(g_zone).call_or_void<void (*)(Il2CppObject*, Il2CppObject*)>(
                "ImmediateBadEndForPlayer", 1, player);
            logger::info("final mission: player outside the zone, bad end");
            return;

        case zone_membership::inside:
            if (has_items) {
                // Unreachable until has_item is ported: the good ending.
                Il2CppString* cutscene = Il2CppObjectInstance(g_zone)
                    .call_or<Il2CppString*>("GetVariantCutsceneId", 1, nullptr, player);
                if (!cutscene) {
                    logger::warn("final mission: GetVariantCutsceneId returned no cutscene; good ending skipped");
                    return;
                }
                Il2CppObjectInstance(g_zone).call_or_void<void (*)(Il2CppObject*, Il2CppObject*, Il2CppString*)>(
                    "ActivateCutsceneForPlayer", 2, player, cutscene);
                logger::info(std::format("final mission: evacuating with '{}'", il2utils::conv_string(cutscene)));
                return;
            }
            // has_items is false but the item check is UNKNOWN (has_item stubbed):
            // never guess a bad end, never guess a good ending.
            logger::info(std::format("final mission: player in zone but the quest-item check "
                "(has_item) is not ported; neither ending is started (timer={})",
                cutscene_api::value_field<float>(g_zone, "evacuateTimer")));
            return;

        case zone_membership::unknown:
        default:
            // The zone or the player's position could not be read. Fail closed:
            // without a membership verdict there is no ending to choose safely.
            logger::info(std::format("final mission: zone membership unreadable; neither ending is started (timer={})",
                cutscene_api::value_field<float>(g_zone, "evacuateTimer")));
            return;
        }
    }

    // ---- Tick -------------------------------------------------------------------

    inline void tick() {
        Il2CppObject* server = world_server();
        Il2CppObject* client = world_client();
        Il2CppObject* player = world_main_player();
        if (!server || !client || !player) {
            // A half-built or torn-down world: drop it and wait for the next OnGameStarted.
            reset();
            return;
        }

        g_frames++;

        if (!g_intro_started) {
            try_start_intro(server, client, player);
            return;
        }

        if (g_zone_initialised) {
            evacuation(player);
            return;
        }

        if (!g_zone) return;

        // The exit only matters once the attack cutscene has run.
        std::string current_cutscene;
        const bool in_cutscene = check_player_in_cutscene(server, player, current_cutscene);
        if (!g_timer_cutscene_seen) {
            g_timer_cutscene_seen = in_cutscene
                && !g_timer_cutscene_id.empty()
                && current_cutscene == g_timer_cutscene_id;
            return;
        }

        if (!in_cutscene) arm_when_gate_opens(player);
    }

    // ---- hooks ------------------------------------------------------------------

    inline void (*o_final_on_game_started)(Il2CppObject*) = nullptr;
    inline void hk_final_on_game_started(Il2CppObject* instance) {
        if (o_final_on_game_started) o_final_on_game_started(instance);

        reset();
        const std::string location = cutscene_api::string_field(instance, "<LocationId>k__BackingField");
        if (!is_terminal(location)) return;
        begin(instance);
    }

    inline void (*o_final_update)(Il2CppObject*) = nullptr;
    inline void hk_final_update(Il2CppObject* instance) {
        // Postfix semantics: run the original (which chains into the existing
        // TarkovApplication.Update hook and then the game) first, then tick.
        if (o_final_update) o_final_update(instance);

        // Idle early-return: a single null test every frame outside a Terminal raid.
        if (g_world == nullptr) return;
        // The world is only valid while the epoch it was captured at is current.
        if (g_epoch != game_state::game_world_identity()) { reset(); return; }
        tick();
    }

    // ---- install ----------------------------------------------------------------

    // Deferred, observe-only, idempotent -- the same contract as every always-on
    // hook. hook_method_deferred installs immediately when the class is already
    // initialized, else queues the install on Class::Init; it never forces init.
    inline void install() {
        Il2CppImage* img = image();
        if (!img) return;

        const Il2CppClass* game_world = il2utils::resolve_class(img, "EFT", "GameWorld");
        il2utils::hook_method_deferred(game_world, "OnGameStarted", 0,
            hk_final_on_game_started, &o_final_on_game_started);

        const Il2CppClass* tarkov_application = il2utils::resolve_class(img, "EFT", "TarkovApplication");
        il2utils::hook_method_deferred(tarkov_application, "Update", 0,
            hk_final_update, &o_final_update);

        logger::info("SPT final-mission director installed (Terminal offline director).");
    }

} // namespace spt_final_mission
