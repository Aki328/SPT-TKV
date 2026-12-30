#pragma once

// Which Terminal ending each quest chain earns.
//
// THE ANSWER IS THE BACKEND'S LIST, AND IT IS READ AT RUNTIME.
// `GlobalConfiguration.FinalMissionSettings.FinalCutscenesByQuest` is a
// `CutsceneVariant[]` of {questId, finalCutsceneId} that arrives from the
// backend at login. The Terminal scene's own FinallExitZone carries only a
// placeholder -- level628/level679 serialise
// `finalCutscenesVariants = [{ "testQ1", "" }]` -- and no shipped JSON contains
// the real list; that field is overwritten by FinallExitZone.InitCoroutine at
// zone Start, which is the ending phase, so it is empty at raid entry AND
// placeholder-valued before it. Measured 2026-11-22: the zone path published
// exactly `quest=testQ1 -> cutscene=(none)`.
//
// So the probe reads the backend table first, through the same walk the Quest
// card's Terminal re-arm uses (QuestController.<Session> ->
// ClientBackendSession.<BackEndConfig> -> .Config -> .FinalMissionSettings ->
// .FinalCutscenesByQuest), and the zone's list only as a fallback. Both give
// the same pairs on a live raid; the backend one is available from the first
// world tick. A pair with no cutscene id is the scene's placeholder and is
// dropped, so the card shows the server's real rows without `testQ1 -> (none)`
// sitting at the top of them.
//
// The cutscene side of each pair is the bank's own `cutscene_id`:
// CutscenesClientController.StartShowTimeline compares the id it was handed
// against every MapTimelineData.cutscene_id in the map's MapTimelinesBank, which
// is why a value here reads `Final_trkv_evac_3` and not a database id. The
// raid's own MapTimelinesBank is in the scene, so the probe resolves each id
// against it and gets the asset the ending plays -- for Terminal, a name like
// `Terminal_area_PortCutscene_02_Ending_02`.
//
// Two consumers read one capture: `logger::info` for the log file, and the
// Cutscene Theater card, which draws the rows as labels. The rows are published
// under a mutex because the probe runs on the game thread and the card draws on
// the render thread, and they are cleared on the raid's end edge so a label can
// never outlive the raid whose list it came from.
//
// It runs OUTSIDE ModuleManager::apply on purpose, next to material_catalogue's
// probe: Cutscene Theater is off by default, and a module that is not active
// never sees gameworld_update -- so a probe living there would never fire.
//
// Cost: a handful of field reads in Terminal only, then once per 10 s until the
// list is usable. Every other map costs one location-id string compare.

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <iomanip>
#include <mutex>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "../il2cpp/il2utils.h"
#include "../il2cpp/unity.h"
#include "../util/logger.h"
#include "cutscene_api.h"
#include "eft_api.h"
#include "game_state.h"

namespace final_ending_map {
    // CutsceneVariant is a managed STRUCT, so it sits inline in
    // List<CutsceneVariant>'s backing array with no object header -- the first
    // member is at offset 0. Offsets from il2cpp.h
    // (CommonAssets_Scripts_Cutscenes_CutsceneVariant_Fields).
    struct variant
    {
        Il2CppString *quest_id = nullptr;          // 0x00
        Il2CppString *final_cutscene_id = nullptr; // 0x08
    };

    static_assert(sizeof(variant) == 0x10);
    static_assert(offsetof(variant, final_cutscene_id) == 0x08);

    // The backend's pair list, shared with the Quest card's Terminal re-arm
    // (QuestModule::terminal_finale_ids) so the two readers cannot drift:
    //
    //   QuestController.<Session>                (IQuestSession)
    //     -> ClientBackendSession.<BackEndConfig> (GlobalConfigurationResponse)
    //     -> .Config                              (EFT.GlobalConfiguration)
    //     -> .FinalMissionSettings                (CutscenesGlobalConfig)
    //     -> .FinalCutscenesByQuest               (CutsceneVariant[])
    //
    // Field names measured from the 130248779 dump (QuestControllerClient 0xA0,
    // ClientBackendSession 0x158, GlobalConfigurationResponse 0x10,
    // GlobalConfiguration.FinalMissionSettings 0x238,
    // CutscenesGlobalConfig.FinalCutscenesByQuest 0x28).
    //
    // Empty with *failed_at set means the walk stopped at that hop, once, for a
    // single log line. A hop is checked for readability before the next field
    // read, so a collected or not-yet-initialised object ends the walk instead
    // of faulting.
    inline std::vector<variant> read_backend_pairs(Il2CppObject *quest_controller, const char **failed_at) {
        std::vector<variant> pairs;
        const auto readable = [](Il2CppObject *obj) {
            return obj && obj->klass && eft_api::is_readable_address_cached(obj, sizeof(Il2CppObject));
        };

        if (!readable(quest_controller))
        {
            *failed_at = "QuestController";
            return pairs;
        }
        Il2CppObject *session =
            Il2CppObjectInstance(quest_controller).get_field<Il2CppObject *>("<Session>k__BackingField");
        if (!readable(session))
        {
            *failed_at = "QuestController.<Session>";
            return pairs;
        }
        Il2CppObject *response = Il2CppObjectInstance(session)
            .get_field<Il2CppObject *>("<BackEndConfig>k__BackingField");
        if (!readable(response))
        {
            *failed_at = "ClientBackendSession.<BackEndConfig>";
            return pairs;
        }
        Il2CppObject *config = Il2CppObjectInstance(response).get_field<Il2CppObject *>("Config");
        if (!readable(config))
        {
            *failed_at = "GlobalConfigurationResponse.Config";
            return pairs;
        }
        Il2CppObject *missions = Il2CppObjectInstance(config).get_field<Il2CppObject *>("FinalMissionSettings");
        if (!readable(missions))
        {
            *failed_at = "GlobalConfiguration.FinalMissionSettings";
            return pairs;
        }
        auto *variants = Il2CppObjectInstance(missions).get_field<Il2CppArray *>("FinalCutscenesByQuest");
        if (!variants)
        {
            *failed_at = "CutscenesGlobalConfig.FinalCutscenesByQuest";
            return pairs;
        }
        for (const variant &entry : eft_api::il2cpp_array_range<variant>(variants))
            pairs.push_back(entry);
        return pairs;
    }

    inline std::string lower(std::string value) {
        for (char &c : value)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return value;
    }

    // The location id is the map folder name ("Terminal"); the preset bundle is
    // terminal_preset.bundle and the scene is Terminal_Design_Stuff.unity. The
    // match is a substring so a build that spells it "Terminal_Night" still hits,
    // and it is the cheapest gate there is: every other map stops here.
    inline bool is_terminal(const std::string &location_id) {
        return lower(location_id).find("terminal") != std::string::npos;
    }

    // One row of the mapping, with the bank's own answer filled in when the id
    // is in this map's bank. `cutscene_id` stays raw: it is what the server
    // sent, and the card falls back to it when the bank cannot name the asset.
    struct ending
    {
        std::string quest_id;
        std::string quest_name;
        std::string cutscene_id;
        std::string cutscene_scene;
        float duration = 0.0f;
        bool in_bank = false;
    };

    // The game thread writes here; the render thread draws from it.
    inline std::mutex &state_mutex() {
        static std::mutex mutex;
        return mutex;
    }
    inline std::vector<ending> &state_rows() {
        static std::vector<ending> rows;
        return rows;
    }

    // A copy, so the card never holds the mutex while ImGui draws. Empty means
    // "not a Terminal raid right now" -- the probe is the only writer and it
    // writes nothing on any other map.
    inline std::vector<ending> snapshot() {
        std::lock_guard<std::mutex> lock(state_mutex());
        return state_rows();
    }

    // The controllers the game hangs off GameWorld; Cutscene Theater reads the
    // same two fields. Either one can carry the bank.
    inline Il2CppObject *map_bank(Il2CppObjectInstance game_world) {
        Il2CppObject *client =
            game_world.get_field<Il2CppObject *>("<CutscenesClientController>k__BackingField");
        Il2CppObject *bank = client ? cutscene_api::object_field(client, "_timelinesMapBank") : nullptr;
        if (bank)
            return bank;
        Il2CppObject *server =
            game_world.get_field<Il2CppObject *>("<CutscenesServerController>k__BackingField");
        return server ? cutscene_api::object_field(server, "_timelinesMapBank") : nullptr;
    }

    inline std::string seconds(const float value) {
        std::ostringstream out;
        out << std::fixed << std::setprecision(1) << value << 's';
        return out.str();
    }

    // Reads the zone's own list -- the fallback. Empty until InitCoroutine
    // fills it at the ending phase, and the shipped placeholder pair
    // (`testQ1 -> ""`) is dropped by publish_pairs like any other empty id.
    inline std::vector<variant> zone_pairs(Il2CppObject *zone) {
        std::vector<variant> pairs;
        auto *list = reinterpret_cast<cutscene_api::timeline_list *>(
            cutscene_api::object_field(zone, "finalCutscenesVariants"));
        if (!list || !list->items || list->size <= 0)
            return pairs;

        // _size and the array's max_length are two objects that can disagree;
        // the array's is the harder bound (docs/ARRAY_ACCESS.md).
        const std::int32_t count = std::min<std::int32_t>(
            list->size, static_cast<std::int32_t>(list->items->max_length));
        const variant *entries = eft_api::il2cpp_array_elements<variant>(
            list->items, static_cast<size_t>(count));
        if (!entries)
            return pairs;
        for (std::int32_t i = 0; i < count; ++i)
            pairs.push_back(entries[i]);
        return pairs;
    }

    // Turns one pair list into the card's rows, stores them, and logs them. A
    // pair with an empty quest or cutscene id names nothing -- the zone's
    // placeholder is the second case -- so it is dropped rather than drawn as
    // `testQ1 -> (none)`.
    //
    // `source` is what the log says the pairs came from, because the two
    // sources deliberately carry the same shape and a summary line that
    // claimed one while reading the other is how the placeholder row got
    // mistaken for the server's table on 2026-11-22.
    inline std::size_t publish_pairs(const std::vector<variant> &pairs, Il2CppObject *bank,
        const char *source) {
        std::vector<ending> rows;
        rows.reserve(pairs.size());
        for (const variant &entry : pairs)
        {
            const std::string quest = il2utils::conv_string(entry.quest_id);
            const std::string cutscene = il2utils::conv_string(entry.final_cutscene_id);
            if (quest.empty() || cutscene.empty())
                continue;
            ending row;
            row.quest_id = quest;
            // The name route the quest card uses: QuestTemplate.get_Name() is
            // LocalizationExtensions.Localized(Id + " name").
            row.quest_name = eft_api::try_localize_game_key(quest + " name");
            row.cutscene_id = cutscene;
            if (const auto *found = cutscene_api::find_timeline(bank, cutscene.c_str()))
            {
                row.cutscene_scene = il2utils::conv_string(found->scene_name);
                row.duration = found->duration;
                row.in_bank = true;
            }
            rows.push_back(std::move(row));
        }
        if (rows.empty())
            return 0;

        {
            std::lock_guard<std::mutex> lock(state_mutex());
            state_rows() = rows;
        }

        for (const ending &row : rows)
        {
            std::string line = "final ending map: quest=" + row.quest_id
                + (row.quest_name.empty() ? std::string() : " (" + row.quest_name + ")")
                + " -> cutscene="
                + (row.cutscene_id.empty() ? std::string("(none)") : row.cutscene_id);
            if (row.in_bank)
                line += " (scene=" + row.cutscene_scene + ", " + seconds(row.duration) + ")";
            else
                line += " (not in this map's bank)";
            logger::info(line);
        }
        logger::info("final ending map: " + std::to_string(rows.size())
            + " pair(s) from " + source + ":");
        return rows.size();
    }

    // Once per raid, and only in Terminal. Returns true when the mapping has been
    // logged and published for this raid.
    inline unsigned long long &probed_world_epoch() {
        static unsigned long long epoch = 0;
        return epoch;
    }
    inline il2cpp::weak_object_handle &probed_zone() {
        static il2cpp::weak_object_handle zone;
        return zone;
    }
    inline ULONGLONG &last_try_ms() {
        static ULONGLONG ms = 0;
        return ms;
    }
    inline bool &done() {
        static bool logged = false;
        return logged;
    }
    // The hop the backend walk stopped at, so a repeated failure logs once.
    inline std::string &backend_failure() {
        static std::string why;
        return why;
    }

    // The false edge of game_state::is_in_raid. The GameWorld pointer is NOT a
    // safe "new raid" signal on its own: the IL2CPP heap is committed for the
    // process, so the next raid's GameWorld can land on the address the previous
    // one freed, and the raw pointer is unstable between frames. Keying on
    // game_state::game_world_identity() instead makes "once per raid" true without
    // trusting the pointer. Clearing here re-arms the probe for the next raid.
    inline void reset() {
        probed_world_epoch() = 0;
        probed_zone().reset();
        last_try_ms() = 0;
        done() = false;
        backend_failure().clear();
        std::lock_guard<std::mutex> lock(state_mutex());
        state_rows().clear();
    }

    inline bool probe(const Il2CppClass *game_world_class, Il2CppObjectInstance game_world,
        Il2CppObject *main_player) {
        Il2CppObject *world = game_world.get_instance();
        if (!world)
            return true;

        if (probed_world_epoch() != game_state::game_world_identity())
        {
            probed_world_epoch() = game_state::game_world_identity();
            probed_zone().reset();
            last_try_ms() = 0;
            done() = false;
            backend_failure().clear();
        }
        if (done())
            return true;

        il2cpp::weak_object_handle &zone = probed_zone();
        ULONGLONG &last = last_try_ms();
        const ULONGLONG now = GetTickCount64();
        if (last != 0 && now - last < 10000)
            return false;
        last = now;

        if (!zone)
        {
            const std::string location = eft_api::read_location_id(game_world_class, game_world);
            if (!is_terminal(location))
            {
                // Another map: nothing to read, and no reason to search again.
                done() = true;
                return true;
            }

            Il2CppImage *image = il2utils::resolve_image("Assembly-CSharp.dll");
            Il2CppObject *zone_type = image
                ? il2utils::get_system_type(
                      image, "CommonAssets.Scripts.Cutscenes", "FinallExitZone")
                : nullptr;
            if (!zone_type)
                return false;

            size_t found = 0;
            // include_inactive: the final exit zone is disabled until the ending
            // phase, and its Start -- the call that fills the list -- runs when it
            // is enabled.
            Il2CppObject **zones = unity::find_objects_of_type(zone_type, &found, true);
            if (!zones || found == 0)
                return false;
            zone.attach(zones[0]);
        }

        Il2CppObject *bank = map_bank(game_world);

        // The backend table first: it is complete from login, while the zone's
        // list is a placeholder until the ending phase's Start.
        const char *failed_at = nullptr;
        std::vector<variant> pairs;
        // get_QuestController is a pure field return (`mov rax,[rcx+0B38h];
        // ret`, ISIL): read Player._questController directly.
        const Il2CppObject *controller = main_player
            ? *reinterpret_cast<Il2CppObject *const *>(
                  reinterpret_cast<uintptr_t>(main_player)
                  + game_structs::Player::quest_controller)
            : nullptr;
        if (controller)
            pairs = read_backend_pairs(const_cast<Il2CppObject *>(controller), &failed_at);
        else
            failed_at = "the local player has no quest controller";
        if (publish_pairs(pairs, bank, "FinalMissionSettings.FinalCutscenesByQuest") > 0)
        {
            done() = true;
            return true;
        }

        // The fallback, read from the zone itself. The placeholder pair is
        // dropped, so an empty result here means the ending phase has not run.
        if (publish_pairs(zone_pairs(zone), bank, "the zone's finalCutscenesVariants") > 0)
        {
            done() = true;
            return true;
        }

        // Both sources empty. Name the failed hop once per raid rather than
        // every cadence; the next attempt may still find the table.
        const std::string why = failed_at ? failed_at : "both pair lists are empty";
        if (backend_failure() != why)
        {
            backend_failure() = why;
            logger::info("final ending map: no pairs yet (" + why
                + "); retrying on the next read");
        }
        return false;
    }
} // namespace final_ending_map
