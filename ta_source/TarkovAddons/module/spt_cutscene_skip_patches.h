#pragma once
#include <cstdint>
#include <string>

#include "../il2cpp/Il2CppObjectInstance.h"
#include "../il2cpp/il2utils.h"
#include "../util/logger.h"
#include "game_state.h"

// spt_cutscene_skip_patches.h -- let a solo player skip cutscenes.
//
// Ported from SPTushonka CutsceneSkipPatches (NCSA License, Copyright (c) 2026
// SPTushonka). See spt-modules/LICENSE.md.
//
// The client marks itself offline because every solo raid is a LocalGame.
// Offline it never shows the skip prompt and drops a skip request, since the
// vote it would send has no server to count it. The SPT patches clear
// _offlineMode only for the two methods that decide and send a skip, restore it
// immediately afterwards, and -- because a solo player is the whole vote --
// drive the local server controller's SkipCutscene when an offline intention
// was actually sent.
//
// No managed delegates are built: the original methods are called through
// deferred trampolines, and the server call is a plain by-name instance call.
// Every hook is deferred and observe-only; a missing field or method fails
// closed to the original behaviour.

namespace spt_cutscene_skip {

    inline bool (*o_can_show_cutscene_skip_ui)(Il2CppObject*) = nullptr;
    inline void (*o_send_skip_intention)(Il2CppObject*, bool) = nullptr;

    // The world the client controller is currently ticking. This is the same
    // world the game itself uses on this call, so it beats the shared
    // live_game_world pointer, which alternates between two worlds at a
    // hideout->raid handover. Falls back to the shared pointer when unset.
    inline Il2CppObject* current_world(Il2CppObject* client) {
        if (client) {
            Il2CppObject* world = Il2CppObjectInstance(client)
                .get_field<Il2CppObject*>("_lateUpdateGameWorld");
            if (il2utils::is_plausible_managed_pointer(world)) return world;
        }
        return game_state::live_game_world;
    }

    // A solo player is the whole vote: drive the local server controller once
    // an offline skip intention was sent. Uses the exact field/method names the
    // final-mission port already reads from the same world object.
    inline void skip_locally(Il2CppObject* client, Il2CppObject* world) {
        if (!world) return;
        Il2CppObject* server = Il2CppObjectInstance(world)
            .get_field<Il2CppObject*>("<CutscenesServerController>k__BackingField");
        Il2CppObject* player = Il2CppObjectInstance(world)
            .get_field<Il2CppObject*>("MainPlayer");
        if (!il2utils::is_plausible_managed_pointer(server)
            || !il2utils::is_plausible_managed_pointer(player)) return;
        const int player_id = Il2CppObjectInstance(player).call_or<int>("get_PlayerId", 0, -1);
        if (player_id < 0) return;
        Il2CppObjectInstance(server)
            .call_or_void<void (*)(Il2CppObject*, int)>("SkipCutscene", 1, player_id);
        const int process_id = Il2CppObjectInstance(client).get_field<int>("_cutsceneProcessId");
        logger::info("SPT cutscene skip: local vote sent" +
            std::string(process_id >= 0 ? " (process " + std::to_string(process_id) + ")" : ""));
    }

    inline bool hk_can_show_cutscene_skip_ui(Il2CppObject* instance) {
        // Prefix + postfix in one: the cleared flag is live exactly for the
        // original body, so no other caller can observe it changed.
        Il2CppObjectInstance client(instance);
        const bool offline = client.get_field<bool>("_offlineMode");
        client.set_field<bool>("_offlineMode", false);
        const bool result = o_can_show_cutscene_skip_ui ? o_can_show_cutscene_skip_ui(instance) : false;
        client.set_field<bool>("_offlineMode", offline);
        return result;
    }

    inline void hk_send_skip_intention(Il2CppObject* instance, bool wants_to_skip) {
        Il2CppObjectInstance client(instance);
        const bool offline = client.get_field<bool>("_offlineMode");
        client.set_field<bool>("_offlineMode", false);
        if (o_send_skip_intention) o_send_skip_intention(instance, wants_to_skip);
        client.set_field<bool>("_offlineMode", offline);

        if (!offline || !wants_to_skip) return;
        if (!client.get_field<bool>("_skipIntentionSent")) return;
        skip_locally(instance, current_world(instance));
    }

    // Set when install() runs (and only when the SPT loader gate allowed the
    // port). IcebreakerScenarioModule reads it to retire its own F-hold overlay
    // and custom prompt watcher in favour of this vanilla skip path.
    inline bool g_installed = false;

    inline void install() {
        Il2CppImage* image = il2utils::resolve_image("Assembly-CSharp.dll");
        if (!image) return;
        constexpr const char* ns = "CommonAssets.Scripts.Cutscenes";
        const Il2CppClass* client = il2utils::resolve_class(image, ns, "CutscenesClientController");
        il2utils::hook_method_deferred(client, "CanShowCutsceneSkipUI", 0,
            hk_can_show_cutscene_skip_ui, &o_can_show_cutscene_skip_ui);
        il2utils::hook_method_deferred(client, "SendSkipIntention", 1,
            hk_send_skip_intention, &o_send_skip_intention);
        g_installed = true;
        logger::info("SPT cutscene skip patches installed.");
    }

} // namespace spt_cutscene_skip
