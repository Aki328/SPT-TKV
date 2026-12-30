#pragma once
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include "../il2cpp/Il2CppObjectInstance.h"
#include "../il2cpp/il2utils.h"
#include "../il2cpp/unity.h"
#include "../util/logger.h"
#include "game_state.h"
#include "eft_api.h"
#include "scene_search.h"
#include "constants.h"

// spt_cutscene_action_patches.h -- two SPT cutscene action patches ported into
// the C++ mod: TriggerCutscenePatches and ServerActionPatches. All hooks are
// deferred (hook_method_deferred), observe-only (never force Class::Init) and
// idempotent, matching the always-on hook convention. Each section carries its
// SPT provenance at the top.
//
// NOT PORTED:
//   * RallyZonePatches + QuestGatePatches are skipped on purpose -- the mod's
//     IcebreakerScenarioModule already owns the rally-zone half of that flow.
//   * TriggerCutscenePatches' `TriggersEmitter.Subscribe(triggerId, Action<TriggerEvent>)`
//     is stubbed: it needs a managed System.Action<TriggerEvent> delegate wrapping
//     a native callback (reverse-P/Invoke), which no helper in this mod builds.
//     Hooking HandlerStartCutscene.OnTrigger is NOT an alternative -- its body is
//     the shared 0x6C2000 empty stub, so an inline hook there would patch every
//     empty method in the image. The behavioral substitute is a native
//     trigger->cutscene map: the Start postfix records hash(triggerId)->cutsceneId
//     (the SAME int hash the game keys TriggersEmitter._actionsMap on), and a
//     TriggersEmitter.OnTriggerEvent hook consumes it when the trigger fires.
//   * CutsceneActionChangeBotActiveState's `new CutSceneChangeBotState{...}.Invoke()`
//     (SyncEventFromServer broadcast) is stubbed for the same reason: no native
//     event-emission pattern exists in this mod.

namespace spt_cutscene_actions {

    // ---------------------------------------------------------------------
    // Trampoline slots (hook_method_deferred contract: pass the ADDRESS).
    inline void (*o_handler_start_cutscene_start)(Il2CppObject*) = nullptr;
    inline void (*o_client_init_action)(Il2CppObject*, Il2CppString*, Il2CppObject*) = nullptr;
    inline void (*o_server_init_actions)(Il2CppObject*, Il2CppArray*, Il2CppObject*, Il2CppString*) = nullptr;
    inline void (*o_abstract_application_update)(Il2CppObject*) = nullptr;
    inline void (*o_on_trigger_event)(Il2CppObject*, Il2CppObject*) = nullptr;

    // ---------------------------------------------------------------------
    // Shared state (game-thread-only, exactly like the SPT statics: every writer
    // and reader runs on the game thread's MonoBehaviour/controller methods).
    struct pending_state {
        float at;              // Time.time at which the state change is due
        Il2CppObject* timer = nullptr;   // HandlerStateTimer (scene-rooted MonoBehaviour)
        bool state;            // the target state to SetState()
    };
    inline std::vector<pending_state> g_pending_states;
    inline int g_pending_stop = -1;   // EFT.ExitStatus, or -1 when none queued

    // ---------------------------------------------------------------------
    // Trigger -> cutscene map (Patch 1's behavioral substitute for the blocked
    // TriggersEmitter.Subscribe(triggerId, Action<TriggerEvent>)).
    //
    // SPT subscribes one managed Action<TriggerEvent> per HandlerStartCutscene;
    // that delegate cannot be built natively (reverse-P/Invoke). The Start postfix
    // therefore records (hash(triggerId), cutsceneId) here and the
    // TriggersEmitter.OnTriggerEvent hook below consumes it. Keyed by the SAME int
    // the game uses: TriggersEmitter hashes the trigger string with
    //
    //     hash = 0x17; for each UTF-16 char c: hash = hash * 0x1F + c
    //
    // (measured in TriggersEmitter.Subscribe and Local/ServerTriggersEmitter.Emit,
    // build 135048914 ISIL), stores it in TriggerEvent.TriggerId (+0x18) and looks
    // it up in _actionsMap.
    //
    // Bounded (fixed capacity, silent drop on overflow), idempotent (a repeated
    // Start overwrites the same entry), one-shot (the OnTriggerEvent hook removes
    // the entry it fires), and cleared per raid by reset_trigger_map() on the
    // game's raid-start signal (always_on.h hk_local_game_create). Game-thread-only,
    // like g_pending_states.

    struct trigger_cutscene_entry {
        int trigger_id = 0;
        std::string cutscene_id;
    };
    inline trigger_cutscene_entry g_trigger_map[constants::spt_trigger::trigger_map_capacity];
    inline int g_trigger_map_count = 0;

    // The game's own trigger-id hash. Read the RAW UTF-16 code units -- conv_string()
    // round-trips through UTF-8, which would hash any non-ASCII id differently.
    inline int trigger_id_hash(const Il2CppString* trigger_id) {
        if (!il2utils::is_plausible_managed_pointer(trigger_id)) return 0;
        if (trigger_id->length <= 0) return 0;
        int hash = constants::spt_trigger::trigger_hash_seed;
        for (int i = 0; i < trigger_id->length; ++i)
            hash = hash * constants::spt_trigger::trigger_hash_multiplier + trigger_id->chars[i];
        return hash;
    }

    inline void reset_trigger_map() {
        for (int i = 0; i < constants::spt_trigger::trigger_map_capacity; ++i) g_trigger_map[i] = {};
        g_trigger_map_count = 0;
    }

    // Idempotent insert: refresh the existing entry if the trigger was already
    // recorded, else append up to the fixed capacity.
    inline void record_trigger_cutscene(int trigger_id, const std::string& cutscene_id) {
        if (cutscene_id.empty()) return;
        for (int i = 0; i < g_trigger_map_count; ++i) {
            if (g_trigger_map[i].trigger_id == trigger_id) {
                g_trigger_map[i].cutscene_id = cutscene_id;
                return;
            }
        }
        if (g_trigger_map_count >= constants::spt_trigger::trigger_map_capacity) return;
        g_trigger_map[g_trigger_map_count++] = { trigger_id, cutscene_id };
    }

    // One-shot lookup + remove (matching SPT's subscribe-then-fire semantics: the
    // handler fires once, then the subscription is spent).
    inline std::string take_trigger_cutscene(int trigger_id) {
        for (int i = 0; i < g_trigger_map_count; ++i) {
            if (g_trigger_map[i].trigger_id != trigger_id) continue;
            std::string cutscene_id = std::move(g_trigger_map[i].cutscene_id);
            g_trigger_map[i] = std::move(g_trigger_map[g_trigger_map_count - 1]);
            g_trigger_map[g_trigger_map_count - 1] = {};
            --g_trigger_map_count;
            return cutscene_id;
        }
        return {};
    }

    // ---------------------------------------------------------------------
    // Small helpers. All reads are observe-only and fail closed.

    inline std::string safe_str(const Il2CppString* s) {
        if (!il2utils::is_plausible_managed_pointer(s)) return {};
        return il2utils::conv_string(s);
    }

    inline bool is_class(const Il2CppObject* obj, const char* name) {
        if (!name) return false;
        for (const Il2CppClass* k = obj ? obj->klass : nullptr; k; k = k->parent) {
            if (k->name && std::strcmp(k->name, name) == 0) return true;
        }
        return false;
    }

    // TriggersEmitter.get_Instance (static, non-generic): resolve once, call with
    // the hidden trailing MethodInfo* (the unity_frame_count static-call shape).
    inline Il2CppObject* trigger_emitter() {
        static const MethodInfo* get_inst_mi = nullptr;
        static Il2CppObject* (*get_inst)(const MethodInfo*) = nullptr;
        if (!get_inst) {
            const Il2CppImage* img = il2utils::resolve_image("Assembly-CSharp.dll");
            const Il2CppClass* cls = img
                ? il2utils::resolve_class(img, "EFT.GameTriggers", "TriggersEmitter") : nullptr;
            get_inst_mi = cls ? il2utils::resolve_method(cls, "get_Instance", 0) : nullptr;
            if (get_inst_mi && get_inst_mi->methodPointer)
                get_inst = il2utils::bind_method<Il2CppObject* (*)(const MethodInfo*)>(get_inst_mi);
        }
        return get_inst ? get_inst(get_inst_mi) : nullptr;
    }

    // UnityEngine.Time.get_time (static). Returns 0 on an unresolved/missing API.
    inline float unity_time() {
        static const MethodInfo* get_time_mi = nullptr;
        static float (*get_time)(const MethodInfo*) = nullptr;
        if (!get_time) {
            const Il2CppImage* img = il2utils::resolve_image("UnityEngine.CoreModule.dll");
            const Il2CppClass* cls = img
                ? il2utils::resolve_class(img, "UnityEngine", "Time") : nullptr;
            get_time_mi = cls ? il2utils::resolve_method(cls, "get_time", 0) : nullptr;
            if (get_time_mi && get_time_mi->methodPointer)
                get_time = il2utils::bind_method<float (*)(const MethodInfo*)>(get_time_mi);
        }
        return get_time ? get_time(get_time_mi) : 0.0f;
    }

    inline Il2CppString* array_string_at(Il2CppArray* arr, il2cpp_array_size_t i) {
        if (!arr || i >= arr->max_length) return nullptr;
        const auto strings = eft_api::il2cpp_array_range<Il2CppString*>(arr);
        return strings[i];
    }

    inline Il2CppString* list_string_at(unity::list* list, int i) {
        if (!list || !list->m_p_list_array || i < 0 || i >= list->m_i_size) return nullptr;
        const auto strings = eft_api::il2cpp_array_range<Il2CppString*>(list->m_p_list_array);
        return strings[static_cast<size_t>(i)];
    }

    inline bool list_contains_string(unity::list* list, const std::string& needle) {
        if (!list || needle.empty()) return false;
        for (int i = 0; i < list->m_i_size; ++i) {
            if (safe_str(list_string_at(list, i)) == needle) return true;
        }
        return false;
    }

    // Look up an action by its string id inside a controller's
    // Dictionary<string, CutsceneBaseAction> (`_actions`). get_value_by_key compares
    // POINTERS, which is wrong for string keys, so the live entries are walked and
    // compared by content instead.
    inline Il2CppObject* find_action(Il2CppObject* controller, const char* dict_field, Il2CppString* action_id) {
        if (!controller || !action_id) return nullptr;
        Il2CppObject* dict_obj = Il2CppObjectInstance(controller).get_field<Il2CppObject*>(dict_field);
        auto* dict = reinterpret_cast<unity::dict<Il2CppString*, Il2CppObject*>*>(dict_obj);
        if (!dict || !dict->m_p_entries) return nullptr;
        const std::string needle = safe_str(action_id);
        if (needle.empty()) return nullptr;
        for (int i = 0; i < dict->m_i_count; ++i) {
            Il2CppString* key = dict->get_key_by_index(i);
            if (key && safe_str(key) == needle) return dict->get_value_by_index(i);
        }
        return nullptr;
    }

    // The closed List<int> StartCutscene takes, cloned from a live instance (the
    // same il2cpp_object_new + .ctor + Add shape cutscene_api::make_list_like uses).
    inline Il2CppObject* make_int_list_like(Il2CppObject* template_list) {
        if (!template_list || !template_list->klass) return nullptr;
        const Il2CppClass* list_class = template_list->klass;
        if (!il2cpp::il2cpp_class_initialized(list_class)) return nullptr;
        Il2CppObject* list = il2cpp::il2cpp_object_new(list_class);
        if (!list) return nullptr;
        const MethodInfo* ctor_mi = nullptr;
        const auto ctor = il2utils::get_method<il2utils::with_methodinfo_t<void (*)(Il2CppObject*)>>(
            list_class, ".ctor", 0, true, false, &ctor_mi);
        if (!ctor || !ctor_mi) return nullptr;
        ctor(list, ctor_mi);
        return list;
    }

    inline bool int_list_add(Il2CppObject* list, int value) {
        if (!list || !list->klass) return false;
        const MethodInfo* add_mi = nullptr;
        const auto add = il2utils::get_method<il2utils::with_methodinfo_t<void (*)(Il2CppObject*, int)>>(
            list->klass, "Add", 1, true, false, &add_mi);
        if (!add || !add_mi) return false;
        add(list, value, add_mi);
        return true;
    }

    // ---------------------------------------------------------------------
    // Patch 1: TriggerCutscenePatches
    // Ported from SPTushonka TriggerCutscenePatches (NCSA License, Copyright (c) 2026 SPTushonka). See spt-modules/LICENSE.md.
    //
    // Start the cutscene a scene's HandlerStartCutscene asks for when its trigger
    // fires. The handler subscribes to its trigger, but its OnTrigger is empty in
    // the client build, so nothing follows offline.
    //
    // `Start` helper: start a cutscene on the server controller for every alive
    // human player (Fika lets only the host start one).

    inline void start_cutscene_for_trigger(const std::string& cutscene_id) {
        if (cutscene_id.empty()) return;
        Il2CppObject* world = game_state::live_game_world;
        if (!world || !il2utils::is_plausible_managed_pointer(world)) return;

        Il2CppObjectInstance world_inst(world);
        Il2CppObject* server = world_inst.get_field<Il2CppObject*>("<CutscenesServerController>k__BackingField");
        Il2CppObject* client = world_inst.get_field<Il2CppObject*>("<CutscenesClientController>k__BackingField");
        Il2CppObject* main_player = world_inst.get_field<Il2CppObject*>("MainPlayer");
        if (!server || !client || !main_player) return;

        // The closed List<int> template lives on the client controller (_playersIDs);
        // its class is the dependable source for the server's StartCutscene list type.
        Il2CppObject* template_list = Il2CppObjectInstance(client).get_field<Il2CppObject*>("_playersIDs");
        Il2CppObject* ids = make_int_list_like(template_list);
        if (!ids) return;

        auto* players_list = reinterpret_cast<unity::list*>(
            world_inst.get_field<Il2CppObject*>("AllAlivePlayersList"));
        if (players_list && players_list->m_p_list_array) {
            const auto players = eft_api::il2cpp_array_range<Il2CppObject*>(
                players_list->m_p_list_array, players_list->live_count());
            for (size_t i = 0; i < players.size(); ++i) {
                Il2CppObject* player = players[i];
                if (!player || !il2utils::is_plausible_managed_pointer(player)) continue;
                Il2CppObjectInstance player_inst(player);
                const auto get_is_ai = player_inst.get_method<bool (*)(Il2CppObject*)>("get_IsAI", 0, false, false);
                const auto get_player_id = player_inst.get_method<int (*)(Il2CppObject*)>("get_PlayerId", 0, false, false);
                if (!get_is_ai || !get_player_id) continue;
                if (get_is_ai(player)) continue;   // humans only
                const int player_id = get_player_id(player);
                if (player_id > 0) int_list_add(ids, player_id);
            }
        }

        // StartCutscene reaches InitAction -> Dictionary<string, CutsceneBaseAction>, a
        // shared-generic body, so it owes the hidden trailing MethodInfo* (the same
        // reason cutscene_api wraps it in with_methodinfo_t).
        const MethodInfo* start_cutscene_mi = nullptr;
        const auto start_cutscene = il2utils::get_method<
            il2utils::with_methodinfo_t<Il2CppObject* (*)(Il2CppObject*, Il2CppString*, Il2CppObject*, bool, bool, float)>>(
            server->klass, "StartCutscene", 5, false, false, &start_cutscene_mi);
        if (!start_cutscene || !start_cutscene_mi) return;

        Il2CppObject* process = start_cutscene(server,
            il2cpp::il2cpp_string_new(cutscene_id.c_str()), ids, false, false, 0.0f,
            start_cutscene_mi);
        logger::info(std::format("trigger cutscene: '{}' {}", cutscene_id,
            process ? "started" : "refused"));
    }

    inline void hk_handler_start_cutscene_start(Il2CppObject* instance) {
        if (o_handler_start_cutscene_start) o_handler_start_cutscene_start(instance);

        Il2CppObjectInstance inst(instance);
        Il2CppString* trigger_id_str = inst.get_field<Il2CppString*>("_triggerId");
        Il2CppString* cutscene_id_str = inst.get_field<Il2CppString*>("_cutsceneId");
        const std::string trigger_id = safe_str(trigger_id_str);
        const std::string cutscene_id = safe_str(cutscene_id_str);
        if (trigger_id.empty() || cutscene_id.empty()) return;

        // Behavioral substitute for the blocked
        // `TriggersEmitter.Subscribe(triggerId, Action<TriggerEvent> => Start(cutsceneId))`:
        // record hash(triggerId) -> cutsceneId for the OnTriggerEvent hook to consume.
        record_trigger_cutscene(trigger_id_hash(trigger_id_str), cutscene_id);
        logger::debug("trigger cutscene: '{}' starts '{}'", trigger_id, cutscene_id);
    }

    // OnTriggerEvent(TriggerEvent) on TriggersEmitter (private, non-virtual; the body
    // is shared by Local/Server/ClientTriggersEmitter). Fires for every trigger the
    // game emits, with the trigger's int id in TriggerEvent.TriggerId (+0x18, read by
    // name). Look up the recorded cutscene and start it, then clear the entry (one-shot).
    inline void hk_on_trigger_event(Il2CppObject* instance, Il2CppObject* trigger_event) {
        if (o_on_trigger_event) o_on_trigger_event(instance, trigger_event);
        if (!trigger_event) return;
        const int trigger_id = Il2CppObjectInstance(trigger_event).get_field<int>("<TriggerId>k__BackingField");
        const std::string cutscene_id = take_trigger_cutscene(trigger_id);
        if (cutscene_id.empty()) return;
        start_cutscene_for_trigger(cutscene_id);
    }

    // ---------------------------------------------------------------------
    // Patch 2: ServerActionPatches
    // Ported from SPTushonka ServerActionPatches (NCSA License, Copyright (c) 2026 SPTushonka). See spt-modules/LICENSE.md.
    //
    // Ten cutscene action types have an empty Init in the client build; the dedicated
    // server handles those by type when it hands the action out. This does the same
    // for the ones Terminal uses, offline.

    // The exit action runs inside the cutscene's own stop sequence, so the stop waits
    // for the next frame (only the first stop counts, matching `_pendingStop ??=`).
    inline void queue_stop(int status) {
        if (g_pending_stop < 0) g_pending_stop = status;
    }

    inline void run_pending_stop() {
        if (g_pending_stop < 0) return;
        const int status = g_pending_stop;
        g_pending_stop = -1;

        Il2CppObject* game = game_state::bound_game.get();
        Il2CppObject* world = game_state::live_game_world;
        Il2CppObject* player = world && il2utils::is_plausible_managed_pointer(world)
            ? Il2CppObjectInstance(world).get_field<Il2CppObject*>("MainPlayer") : nullptr;
        if (!game || !is_class(game, "LocalGame") || !player) return;

        // game.Status == GameStatus.Started (4).
        const int game_status = Il2CppObjectInstance(game).get_field<int>("<Status>k__BackingField");
        if (game_status != game_state::k_game_status_started) return;

        Il2CppObjectInstance player_inst(player);
        Il2CppString* profile_id = player_inst.call_or<Il2CppString*>("get_ProfileId", 0, nullptr);
        if (!profile_id) return;

        // LocalGame.Stop(string profileId, ExitStatus status, string exitName, float delay).
        // FINAL_EXIT_NAME is "FinalEvacuateExit" (FinallExitZone private const).
        Il2CppObjectInstance game_inst(game);
        game_inst.call_or_void<void (*)(Il2CppObject*, Il2CppString*, int, Il2CppString*, float)>(
            "Stop", 4, profile_id, status, il2cpp::il2cpp_string_new("FinalEvacuateExit"), 0.0f);
        logger::info(std::format("cutscene exit: Stop(profile, status={})", status));
    }

    // The dedicated-server Init for each action type Terminal uses. Fields live at
    // 0x40 on every action subclass (CutsceneBaseAction's own fields end at 0x3F).
    inline void emulate_action(Il2CppObject* action) {
        Il2CppObjectInstance inst(action);

        if (is_class(action, "CutsceneActionChangeBotActiveState")) {
            const bool state = inst.get_field<bool>("BotActiveState");
            // STUB: SPT emits `new CutSceneChangeBotState { IsActive = state }.Invoke()`
            // (a SyncEventFromServer broadcast). No native event-emission pattern exists
            // in this mod, so the bot-state change is logged and otherwise skipped.
            logger::debug("server action: bots would be {} (event emission not wired)", state ? "activated" : "deactivated");
            return;
        }

        if (is_class(action, "CutsceneActionInitTimerToCutscene")) {
            Il2CppObject* timer = inst.get_field<Il2CppObject*>("startCutsceneByTimer");
            if (timer && il2utils::is_plausible_managed_pointer(timer)) {
                Il2CppObjectInstance timer_inst(timer);
                const std::string timer_cutscene = safe_str(timer_inst.get_field<Il2CppString*>("cutsceneId"));
                const float timer_time = timer_inst.get_field<float>("time");
                timer_inst.call_or_void<void (*)(Il2CppObject*)>("StartTimer", 0);
                logger::info(std::format("server action: timer to '{}' started, {}s", timer_cutscene, timer_time));
            }
            return;
        }

        if (is_class(action, "CutsceneActionActivateStateTimer")) {
            Il2CppObject* timer = inst.get_field<Il2CppObject*>("stateTimer");
            if (timer && il2utils::is_plausible_managed_pointer(timer)) {
                Il2CppObjectInstance timer_inst(timer);
                const float now = unity_time();
                const float start_delay = timer_inst.get_field<float>("_startDelaySeconds");
                const float work = timer_inst.get_field<float>("_workDurationSeconds");
                const bool target = timer_inst.get_field<bool>("_targetState");
                const std::string id = safe_str(timer_inst.get_field<Il2CppString*>("_id"));
                g_pending_states.push_back({ now + start_delay, timer, target });
                if (work > 0.0f)
                    g_pending_states.push_back({ now + start_delay + work, timer, !target });
                logger::info(std::format("server action: state timer '{}' in {}s for {}s", id, start_delay, work));
            }
            return;
        }

        if (is_class(action, "CutsceneActionsActivateLamp")) {
            auto* ids = inst.get_field<unity::list*>("triggersId");
            Il2CppObject* emitter = trigger_emitter();
            if (!emitter || !ids) return;
            Il2CppObjectInstance emitter_inst(emitter);
            const auto set_state = emitter_inst.get_method<void (*)(Il2CppObject*, Il2CppString*, bool)>(
                "SetTriggerState", 2, false, false);
            if (!set_state) return;
            int set = 0;
            for (int i = 0; i < ids->m_i_size; ++i) {
                Il2CppString* id = list_string_at(ids, i);
                if (!id) continue;
                set_state(emitter, id, true);
                ++set;
            }
            logger::info(std::format("server action: lamps via {} trigger(s)", set));
            return;
        }

        if (is_class(action, "CutsceneActionOpenDoors")) {
            auto* ids = inst.get_field<unity::list*>("doorsId");
            if (!ids) return;

            static const Il2CppClass* wio_class = [] {
                Il2CppImage* img = il2utils::resolve_image("Assembly-CSharp.dll");
                return img ? il2utils::resolve_class(img, "EFT.Interactive", "WorldInteractiveObject") : nullptr;
            }();
            if (!wio_class) return;

            // Resolved on the base WorldInteractiveObject class: `Interact` is
            // non-virtual and declared there, so a subclass's method table does not
            // carry it. `DoorState` is virtual but the base accessor reads/writes
            // _doorState, which is what plain cutscene doors use.
            const auto get_door_state = il2utils::get_method<uint8_t (*)(Il2CppObject*)>(
                wio_class, "get_DoorState", 0, false, false);
            const auto set_door_state = il2utils::get_method<void (*)(Il2CppObject*, uint8_t)>(
                wio_class, "set_DoorState", 1, false, false);
            const auto interact = il2utils::get_method<void (*)(Il2CppObject*, int)>(
                wio_class, "Interact", 1, false, false);
            if (!get_door_state || !set_door_state || !interact) return;

            Il2CppObject* door_type = il2utils::get_system_type(
                il2utils::resolve_image("Assembly-CSharp.dll"), "EFT.Interactive", "WorldInteractiveObject");
            const scene_search::view doors = scene_search::find_objects(
                door_type, true, GetTickCount64(), 0);
            int opened = 0;
            for (Il2CppObject* door : doors.objects) {
                if (!door || !il2utils::is_plausible_managed_pointer(door)) continue;
                const std::string door_id = safe_str(Il2CppObjectInstance(door).get_field<Il2CppString*>("Id"));
                if (door_id.empty() || !list_contains_string(ids, door_id)) continue;

                if (get_door_state(door) == 1 /* EDoorState.Locked */)
                    set_door_state(door, 2 /* EDoorState.Shut */);
                interact(door, 0 /* EInteractionType.Open */);
                ++opened;
                logger::info(std::format("server action: door '{}' opened", door_id));
            }
            logger::info(std::format("server action: {} of {} door(s) opened", opened, ids->m_i_size));
            return;
        }

        if (is_class(action, "CutsceneActionExitAfterCutscene")) {
            const int status = inst.get_field<int>("ExitStatus");
            queue_stop(status);
            return;
        }
    }

    // Prefix on CutscenesServerController.InitActions(string[] actionsId,
    // List<int> playersId, string cutsceneId): stamps each action and emulates the
    // server-side effect, then skips the original body (SPT returns false).
    inline void hk_server_init_actions(Il2CppObject* instance, Il2CppArray* actions_id,
        Il2CppObject* players_id, Il2CppString* cutscene_id) {
        if (!actions_id) return;
        Il2CppObjectInstance server_inst(instance);
        if (!server_inst.get_field<Il2CppObject*>("_actions")) return;

        for (il2cpp_array_size_t i = 0; i < actions_id->max_length; ++i) {
            Il2CppString* action_id = array_string_at(actions_id, i);
            if (!action_id) continue;
            Il2CppObject* action = find_action(instance, "_actions", action_id);
            if (!action) continue;

            // `action` was walked out of the `_actions` dictionary, so its slot
            // can be GC-recycled before the string write below; the klass-compare
            // gate in set_field cannot tell a recycled slot from a live object.
            // The weak oracle is the authoritative liveness answer, and pin()
            // keeps the target alive (and fixed) across the writes. On an
            // untracked (older-profile) degrade, pin() returns the raw pointer and
            // the klass-compare gate in set_field stays the liveness check.
            il2cpp::weak_object_handle action_held;
            action_held.attach(action);
            Il2CppObject* held = action_held.pin();
            if (!held) continue;

            Il2CppObjectInstance action_inst(held);
            // Stamp (the offline server side only stamps; the client runs the actions).
            action_inst.set_field<Il2CppObject*>("playersId", players_id);
            action_inst.set_field<Il2CppString*>("cutsceneId", cutscene_id);
            emulate_action(held);
        }
    }

    // Postfix on CutscenesClientController.InitAction(string actionId, List<int> playersId).
    // ADAPTATION: this build's InitAction has TWO parameters (string, List<int>); SPT's
    // postfix declares only (__instance, string actionId) because its build had one. The
    // actionId is still the first argument, so the lookup and exit check are unchanged.
    inline void hk_client_init_action(Il2CppObject* instance, Il2CppString* action_id, Il2CppObject* players_id) {
        if (o_client_init_action) o_client_init_action(instance, action_id, players_id);
        (void)players_id;

        Il2CppObject* action = find_action(instance, "_actions", action_id);
        if (!action || !is_class(action, "CutsceneActionExitAfterCutscene")) return;
        const int status = Il2CppObjectInstance(action).get_field<int>("ExitStatus");
        queue_stop(status);
    }

    inline void run_pending_states() {
        if (g_pending_states.empty()) return;
        const float now = unity_time();
        for (int i = static_cast<int>(g_pending_states.size()) - 1; i >= 0; --i) {
            const pending_state& ps = g_pending_states[i];
            if (now < ps.at) continue;
            const bool state = ps.state;
            Il2CppObject* timer = ps.timer;
            g_pending_states.erase(g_pending_states.begin() + i);
            if (timer && il2utils::is_plausible_managed_pointer(timer)) {
                Il2CppObjectInstance(timer).call_or_void<void (*)(Il2CppObject*, bool)>("SetState", 1, state);
                logger::debug("server action: state timer '{}' set {}", safe_str(Il2CppObjectInstance(timer).get_field<Il2CppString*>("_id")), state);
            }
        }
    }

    // Postfix on TarkovApplication.Update. ADAPTATION: TarkovApplication does not
    // declare Update itself -- it inherits AbstractApplication.Update (protected
    // virtual, slot 10), so the hook installs on that body and observes every
    // application frame.
    inline void hk_abstract_application_update(Il2CppObject* instance) {
        if (o_abstract_application_update) o_abstract_application_update(instance);
        run_pending_stop();
        run_pending_states();
    }

    // ---------------------------------------------------------------------
    // install() -- deferred, observe-only, idempotent. Called from
    // always_on::init().
    inline void install() {
        Il2CppImage* image = il2utils::resolve_image("Assembly-CSharp.dll");
        if (!image) return;

        // TriggerCutscenePatches: HandlerStartCutscene.Start (patch 1).
        {
            const Il2CppClass* handler = il2utils::resolve_class(image, "EFT.GameTriggers", "HandlerStartCutscene");
            il2utils::hook_method_deferred(handler, "Start", 0,
                hk_handler_start_cutscene_start, &o_handler_start_cutscene_start);

            // The fire side of patch 1: TriggersEmitter.OnTriggerEvent consumes the
            // trigger->cutscene map (recorded above) when a trigger fires.
            const Il2CppClass* emitter = il2utils::resolve_class(image, "EFT.GameTriggers", "TriggersEmitter");
            il2utils::hook_method_deferred(emitter, "OnTriggerEvent", 1,
                hk_on_trigger_event, &o_on_trigger_event);
        }

        // ServerActionPatches (patch 2).
        {
            constexpr const char* ns = "CommonAssets.Scripts.Cutscenes";
            const Il2CppClass* client = il2utils::resolve_class(image, ns, "CutscenesClientController");
            il2utils::hook_method_deferred(client, "InitAction", 2,
                hk_client_init_action, &o_client_init_action);

            const Il2CppClass* server = il2utils::resolve_class(image, ns, "CutscenesServerController");
            il2utils::hook_method_deferred(server, "InitActions", 3,
                hk_server_init_actions, &o_server_init_actions);
        }

        // TickPatch: TarkovApplication.Update == AbstractApplication.Update (slot 10).
        {
            const Il2CppClass* app = il2utils::resolve_class(image, "EFT", "AbstractApplication");
            il2utils::hook_method_deferred(app, "Update", 0,
                hk_abstract_application_update, &o_abstract_application_update);
        }

        logger::info("SPT cutscene action patches installed.");
    }

} // namespace spt_cutscene_actions
