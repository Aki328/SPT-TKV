#pragma once
#include <cstdint>
#include <string>

#include "../il2cpp/Il2CppObjectInstance.h"
#include "../il2cpp/gchandle.h"
#include "../il2cpp/il2utils.h"
#include "../util/logger.h"
#include "cutscene_api.h"
#include "game_state.h"

// spt_electrical_cabinet_patch.h -- break the Terminal cabinets when the base
// attack cutscene ends, not while the scene loads.
//
// Ported from SPTushonka ElectricalCabinetSelectorPatch (NCSA License,
// Copyright (c) 2026 SPTushonka). See spt-modules/LICENSE.md.
//
// SPT subscribes to GlobalEventsController's CutSceneEndEvent through a managed
// Action<T> delegate, which this mod cannot build (the same blocker that keeps
// TriggersEmitter.Subscribe stubbed in spt_cutscene_action_patches.h). The same
// behaviour is reachable without any subscription: skip the selector's Start
// body in a local raid (that is where the client breaks the cabinets too early),
// remember the selector, and run its OWN SetupCabinets() from the client
// controller's StopCutscene postfix once the "Final_trkv_2" cutscene ends. Both
// natural director stops and the mod's forced stops go through StopCutscene.
//
// Deferred + observe-only: no Class::Init is forced, Fika's own Start is left
// alone (its world is not a ClientLocalGameWorld), and a missing field/method
// fails closed to the game's original timing.

namespace spt_electrical_cabinet {

    inline constexpr const char* kBaseAttackCutsceneId = "Final_trkv_2";

    inline void (*o_selector_start)(Il2CppObject*) = nullptr;
    inline void (*o_client_stop_cutscene)(Il2CppObject*, Il2CppObject*, bool) = nullptr;

    // Scene-rooted selector, held weakly: a collected selector is never written
    // through, and the handle is cleared after the one deferred setup.
    inline il2cpp::weak_object_handle g_selector;

    inline void hk_selector_start(Il2CppObject* instance) {
        // Fika's host/client worlds break their own cabinets. At scene Start the
        // new raid's world may not have ticked yet, so only an explicit online
        // world runs the original; the local check is repeated at StopCutscene.
        if (cutscene_api::is_class_or_parent(game_state::live_game_world, "ClientNetworkGameWorld")) {
            if (o_selector_start) o_selector_start(instance);
            return;
        }
        g_selector.attach(instance);
        logger::info("SPT electrical cabinets: deferred to the base-attack cutscene end");
        // Original Start deliberately not called: it breaks the cabinets while
        // the scene loads, before any cabinet handler is listening.
    }

    inline void hk_client_stop_cutscene(Il2CppObject* instance,
        Il2CppObject* director, bool skip) {
        // Capture before the original clears the controller's state.
        const std::string ended = cutscene_api::string_field(instance, "_cutsceneId");
        if (o_client_stop_cutscene) o_client_stop_cutscene(instance, director, skip);
        if (ended != kBaseAttackCutsceneId) return;
        if (!cutscene_api::is_local_world(game_state::live_game_world)) return;

        Il2CppObject* selector = g_selector.live();
        if (!selector) return;
        Il2CppObject* pinned = g_selector.pin();
        if (!pinned) {
            g_selector.reset();
            return;
        }
        Il2CppObjectInstance(pinned).call_or_void<void (*)(Il2CppObject*)>("SetupCabinets", 0);
        logger::info("SPT electrical cabinets: SetupCabinets ran at the cutscene end");
        g_selector.reset(); // one-shot: a repeated StopCutscene must not run it twice
    }

    inline void install() {
        Il2CppImage* image = il2utils::resolve_image("Assembly-CSharp.dll");
        if (!image) return;
        const Il2CppClass* selector = il2utils::resolve_class(image,
            "CommonAssets.Scripts.Game.Terminal", "ElectricalCabinetSelector");
        il2utils::hook_method_deferred(selector, "Start", 0,
            hk_selector_start, &o_selector_start);

        const Il2CppClass* client = il2utils::resolve_class(image,
            "CommonAssets.Scripts.Cutscenes", "CutscenesClientController");
        il2utils::hook_method_deferred(client, "StopCutscene", 2,
            hk_client_stop_cutscene, &o_client_stop_cutscene);
        logger::info("SPT electrical cabinet patch installed.");
    }

} // namespace spt_electrical_cabinet
