#pragma once
#include <atomic>
#include <cstdint>
#include <format>
#include <string>
#include <vector>
#include "../il2cpp/il2utils.h"
#include "../il2cpp/unity.h"
#include "../util/logger.h"
#include "cutscene_api.h"
#include "eft_api.h"

// spt_timeline_patches.h -- two medium SPT cutscene patches ported into the C++
// mod. Both are deferred (hook_method_deferred / hook_async_method_deferred),
// observe-only (never force Class::Init) and idempotent, matching the always-on
// hook convention. Each section carries its SPT provenance at the top.

namespace spt_timeline {

    // GameStatus (EFT). dump.cs:246536. SPT's IsRunning gate accepts the states a
    // raid reports once it is actually driving the world: Runned=2, Starting=3,
    // Started=4. Running=1 is the pre-raid loading state and is deliberately NOT
    // in the gate (the game's own coroutine waited for exactly Runned=2; the port
    // widens that to the three states that persist past the one-frame Runned
    // window, matching SPT rather than the game).
    inline constexpr int k_status_runned = 2;
    inline constexpr int k_status_starting = 3;
    inline constexpr int k_status_started = 4;

    inline bool game_status_is_running(const int status) {
        return status == k_status_runned || status == k_status_starting || status == k_status_started;
    }

    // ---------------------------------------------------------------------
    // GameObject.activeSelf, read through the get_activeSelf getter. Returns true
    // when the getter cannot be resolved so a caller still attempts its action.
    inline bool game_object_active_self(Il2CppObject* game_object) {
        if (!game_object || !game_object->klass) return false;
        const auto get_active = il2utils::get_method<bool (*)(Il2CppObject*)>(
            game_object->klass, "get_activeSelf", 0, false, false);
        return get_active ? get_active(game_object) : true;
    }

    // ---------------------------------------------------------------------
    // Patch 1: TimelineBankPatches
    // Ported from SPTushonka TimelineBankPatches (NCSA License, Copyright (c) 2026 SPTushonka). See spt-modules/LICENSE.md.
    //
    // SPT prefixes MapTimelinesBank.<SearchObjectsCoroutine>d__4.MoveNext (a
    // coroutine state machine): clear <>2__current, and when the game is not yet
    // in a running state, keep the machine alive (result=true); otherwise run the
    // bank's rig search and complete (result=false). The original MoveNext polls
    // once per frame for exactly Runned, which the offline game passes through
    // within a single frame, so nothing was ever hidden.
    //
    // ADAPTATIONS (dump.cs/ISIL for build 135148982):
    //   * the state machine here is named <SearchObjectsCoroutine>d__4 (Unity 6's
    //     angle-bracket convention, not SPT's legacy _SearchObjectsCoroutine_d__4);
    //     MoveNext is a MidHook `bool (void* sm)` that returns the __result directly
    //     and never calls the trampoline, exactly as the Harmony prefix returned
    //     false to skip. MoveNext's `this` IS the object base -- verified in the
    //     d__4 disassembly (mov rbx,rcx; mov rsi,[rbx+20h]; mov ecx,[rbx+10h];
    //     mov [rbx+18h],rsi), so field offsets are used as resolve_field returns
    //     them, with no object-header shift.
    //   * SPT reads Singleton<AbstractGame>.Instance.Status; this port reads
    //     game_state::live_game_status (the codebase's per-frame AbstractGame
    //     status oracle, refreshed by refresh_live_game_state). The granularity is
    //     equivalent for the gate this patch cares about: a running state persists
    //     for many frames, and a not-yet-populated (-1) oracle simply keeps the
    //     machine polling one more frame, exactly as the original coroutine did.
    //   * SPT's FindInScene (SceneManager.GetSceneByName + GetRootGameObjects +
    //     GetComponentsInChildren<Transform>) is replaced by the codebase's single
    //     scene-wide Transform walk (scene_search::find_objects), the same pattern
    //     CutsceneTheaterModule::fill_timeline_objects uses; it matches by name AND
    //     the entry's sceneName, which is what FindInScene was for.
    //   * SPT's `new List<GameObject>()` when timelineObjects is null is omitted:
    //     constructing the closed generic list would need Il2CppType.data.
    //     generic_class, which this codebase deliberately avoids. The visible
    //     effect (SetActive(false)) still runs, and a found rig is added to the
    //     entry's list only when that serialized list already exists.
    inline bool (*o_search_objects_movenext)(void*) = nullptr;

    // State-machine field cache. Offsets from dump.cs <SearchObjectsCoroutine>d__4:
    // <>1__state @0x10, <>2__current @0x18, <>4__this @0x20.
    inline const Il2CppClass* g_bank_sm_class = nullptr;
    inline FieldInfo* g_bank_sm_current = nullptr; // <>2__current (object)
    inline FieldInfo* g_bank_sm_this = nullptr;    // <>4__this (MapTimelinesBank)

    inline void resolve_bank_sm() {
        if (g_bank_sm_class != nullptr) return;
        const Il2CppImage* image = il2utils::resolve_image("Assembly-CSharp.dll");
        if (!image) return;
        const Il2CppClass* bank = il2utils::resolve_class(
            image, "CommonAssets.Scripts.Cutscenes", "MapTimelinesBank");
        if (!bank) return;
        const Il2CppClass* sm = il2utils::find_state_machine_class(bank, "SearchObjectsCoroutine");
        if (!sm) return;
        g_bank_sm_class = sm;
        g_bank_sm_current = il2utils::resolve_field(sm, "<>2__current");
        g_bank_sm_this = il2utils::resolve_field(sm, "<>4__this");
    }

    inline void search_bank(Il2CppObject* bank) {
        const int count = cutscene_api::timeline_count(bank);
        if (count <= 0) return;

        struct wanted_entry {
            Il2CppObject* list = nullptr;           // List<GameObject>, may be null
            std::vector<std::string> names;         // timelineObjectsName entries
            std::string scene;                      // sceneName
        };
        std::vector<wanted_entry> pending;
        for (int i = 0; i < count; ++i) {
            cutscene_api::timeline_data* entry = cutscene_api::timeline_at_mut(bank, i);
            if (!entry) continue;
            auto* names_list = reinterpret_cast<unity::list*>(entry->timeline_object_names);
            if (!names_list || !names_list->m_p_list_array || names_list->m_i_size <= 0) continue;
            wanted_entry want;
            want.list = entry->timeline_objects;
            want.scene = il2utils::conv_string(entry->scene_name);
            const auto strings = eft_api::il2cpp_array_range<Il2CppString*>(
                names_list->m_p_list_array, names_list->live_count());
            for (size_t k = 0; k < strings.size(); ++k) {
                const std::string name = il2utils::conv_string(strings[k]);
                if (!name.empty()) want.names.push_back(std::move(name));
            }
            if (!want.names.empty()) pending.push_back(std::move(want));
        }
        if (pending.empty()) return;

        if (!unity::transform_type) return;
        // One shared scene-wide walk (find_objects with max_age_ms 0 forces a
        // fresh FindObjectsOfType under a GC pause), then every entry matches the
        // found transforms by name + scene.
        const scene_search::view view = scene_search::find_objects(
            unity::transform_type, true, GetTickCount64(), 0);
        int hidden = 0;
        for (Il2CppObject* transform : view.objects) {
            Il2CppObject* game_object = unity::transform_get_game_object(transform);
            if (!game_object) continue;
            const std::string name = unity::get_name(game_object);
            if (name.empty()) continue;
            std::string scene;
            bool scene_read = false;
            for (wanted_entry& want : pending) {
                bool named = false;
                for (const std::string& wanted : want.names) {
                    if (wanted == name) { named = true; break; }
                }
                if (!named) continue;
                if (!want.scene.empty()) {
                    if (!scene_read) {
                        scene = cutscene_api::gameobject_scene_name(game_object);
                        scene_read = true;
                    }
                    if (scene != want.scene) continue;
                }
                if (want.list) cutscene_api::list_add_object(want.list, game_object);
                cutscene_api::gameobject_set_active(game_object, false);
                ++hidden;
            }
        }
        logger::info(std::format("timeline bank: hid {} rig(s) across {} named entrie(s)", hidden, pending.size()));
    }

    inline bool hk_search_objects_movenext(void* sm) {
        resolve_bank_sm();
        if (!g_bank_sm_class || !g_bank_sm_current || !g_bank_sm_this
            || !il2utils::is_plausible_managed_pointer(sm))
            return false; // cannot drive the machine: complete it without searching

        // Hardened base: `sm` is the boxed <SearchObjectsCoroutine>d__4 state
        // machine -- a GC-managed Il2CppObject* typed `void*` only by the MidHook
        // signature (MoveNext's `this` IS the object base). The field OFFSET is
        // constant; the boxed base can be recycled mid-coroutine, so gate it on
        // klass liveness before the store. Observe-only, never forces Class::Init.
        if (!eft_api::is_il2cpp_object_likely_valid(reinterpret_cast<Il2CppObject*>(sm)))
            return false;

        // __2__current = null (the "yield return null" slot SPT clears first).
        // Routed through the shared hardened store: same klass-liveness + bounds
        // gate, and a reference-field write goes through il2cpp_gc_wbarrier_set_field.
        (void)il2utils::try_write_field(reinterpret_cast<Il2CppObject*>(sm), g_bank_sm_current,
            static_cast<Il2CppObject*>(nullptr)); // ABI-ATTR(D): resolve_field()->offset write — hardened via try_write_field

        // game == null || !IsRunning(game.Status) -> __result = true (keep polling).
        const int status = game_state::live_game_status.load(std::memory_order_relaxed);
        if (!game_status_is_running(status))
            return true;

        // Else run Search(bank) and complete (__result = false). Search tolerates
        // a null bank; the guarded read just clears an implausible pointer to null.
        Il2CppObject* bank = *reinterpret_cast<Il2CppObject**>(
            static_cast<uint8_t*>(sm) + g_bank_sm_this->offset);
        if (!il2utils::is_plausible_managed_pointer(bank)) bank = nullptr;
        search_bank(bank);
        return false;
    }

    // ---------------------------------------------------------------------
    // Patch 2: TimelineRigPatches
    // Ported from SPTushonka TimelineRigPatches (NCSA License, Copyright (c) 2026 SPTushonka). See spt-modules/LICENSE.md.
    //
    // Keep a cutscene's rig hidden until its timeline is about to play: the client
    // controller turns the rig back on before it waits out the look reset and fade
    // frames, and a rig the timeline has not evaluated yet stands in bind pose.
    // HoldPatch hides the still-active rigs after the LAST start action and tracks
    // them; RevealPatch re-shows the tracked rigs once the signal tracks are set up.
    //
    // ADAPTATIONS (dump.cs 135148982):
    //   * InitAction is InitAction(string actionId, List<int> playersId) -- TWO
    //     parameters -- where SPT's postfix declared only actionId; and
    //     SetupSignalTracks is SetupSignalTracks(TimelineAsset, PlayableDirector),
    //     two parameters where SPT's postfix declared none. Both hooks declare the
    //     full build-accurate arity and ignore the extra parameters.
    //   * _currentTimelineData is a MapTimelineData STRUCT embedded in the
    //     controller at 0x28, so its members are read through cutscene_api's
    //     field_address + timeline_data layout (startActionsId @0x18 -> 0x40,
    //     timelineObjects @0x48 -> 0x70), not a managed reference.
    inline std::vector<Il2CppObject*> g_held_rigs;

    inline void (*o_init_action)(Il2CppObject*, Il2CppString*, Il2CppObject*) = nullptr;

    inline void hk_init_action(Il2CppObject* instance, Il2CppString* actionId, Il2CppObject* playersId) {
        if (o_init_action) o_init_action(instance, actionId, playersId);

        cutscene_api::timeline_data* data =
            cutscene_api::field_address<cutscene_api::timeline_data>(instance, "_currentTimelineData");
        if (!data) return;
        Il2CppArray* start_actions = data->start_actions;
        if (!start_actions || start_actions->max_length == 0) return;
        const auto actions = eft_api::il2cpp_array_range<Il2CppString*>(start_actions);
        Il2CppString* last = actions[start_actions->max_length - 1];
        if (!last || !actionId) return;
        if (il2utils::conv_string(last) != il2utils::conv_string(actionId)) return;

        g_held_rigs.clear();
        auto* objects = reinterpret_cast<unity::list*>(data->timeline_objects);
        if (!objects || !objects->m_p_list_array) return;
        const auto items = eft_api::il2cpp_array_range<Il2CppObject*>(
            objects->m_p_list_array, objects->live_count());
        for (size_t i = 0; i < items.size(); ++i) {
            Il2CppObject* rig = items[i];
            if (!rig) continue;
            if (!game_object_active_self(rig)) continue;
            cutscene_api::gameobject_set_active(rig, false);
            g_held_rigs.push_back(rig);
        }
    }

    inline void (*o_setup_signal_tracks)(Il2CppObject*, Il2CppObject*, Il2CppObject*) = nullptr;

    inline void hk_setup_signal_tracks(Il2CppObject* instance, Il2CppObject* timelineAsset, Il2CppObject* director) {
        if (o_setup_signal_tracks) o_setup_signal_tracks(instance, timelineAsset, director);
        for (Il2CppObject* rig : g_held_rigs) {
            if (rig) cutscene_api::gameobject_set_active(rig, true);
        }
        g_held_rigs.clear();
    }

    // ---------------------------------------------------------------------
    // install() -- deferred, observe-only, idempotent. Called from
    // always_on::init(). hook_method_deferred / hook_async_method_deferred install
    // immediately when the class is already initialized, else queue the install on
    // Class::Init; they never force Class::Init, so a not-yet-initialized class
    // simply waits.
    inline void install() {
        Il2CppImage* image = il2utils::resolve_image("Assembly-CSharp.dll");
        if (!image) return;

        // Patch 1: the bank rig search's status gate.
        {
            const Il2CppClass* bank = il2utils::resolve_class(
                image, "CommonAssets.Scripts.Cutscenes", "MapTimelinesBank");
            il2utils::hook_async_method_deferred(bank, "SearchObjectsCoroutine", 0,
                hk_search_objects_movenext, &o_search_objects_movenext);
        }

        // Patch 2: hold/reveal the rig around the timeline's own activation.
        {
            const Il2CppClass* client = il2utils::resolve_class(
                image, "CommonAssets.Scripts.Cutscenes", "CutscenesClientController");
            il2utils::hook_method_deferred(client, "InitAction", 2,
                hk_init_action, &o_init_action);
            il2utils::hook_method_deferred(client, "SetupSignalTracks", 2,
                hk_setup_signal_tracks, &o_setup_signal_tracks);
        }

        logger::info("SPT timeline patches installed.");
    }

} // namespace spt_timeline
