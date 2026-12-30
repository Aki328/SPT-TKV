#pragma once
#include <cstdint>
#include "../il2cpp/Il2CppObjectInstance.h"
#include "../il2cpp/il2utils.h"
#include "../util/logger.h"
#include "spt_bugfixes.h"

// spt_cutscene_matchmaker_patches.h -- four small SPT UI/cutscene fixes ported
// into the C++ mod. All are deferred (hook_method_deferred), observe-only
// (never force Class::Init) and idempotent, matching the always-on hook
// convention. Each section carries its SPT provenance at the top.

namespace spt_cutscene_matchmaker {

    // ---------------------------------------------------------------------
    // Unity Time.frameCount, the single clock the two OnUpdate guards share.
    //
    // Time.frameCount is a native-property getter (`public static int
    // frameCount { get; }` with no managed backing field), so it is read through
    // UnityEngine.Time.get_frameCount() rather than get_static_field. Mirrors
    // ai_limit_unity_time() in module/impl/AiLimitModule.cpp. Returns -1 when the
    // method cannot be resolved; the callers then pass the frame through instead
    // of guessing.
    inline int unity_frame_count() {
        static const Il2CppImage* img = il2utils::resolve_image("UnityEngine.CoreModule.dll");
        if (!img) return -1;
        const Il2CppClass* time_class = il2utils::resolve_class(img, "UnityEngine", "Time");
        if (!time_class) return -1;
        const MethodInfo* get_frame = il2utils::resolve_method(time_class, "get_frameCount", 0);
        if (!get_frame || !get_frame->methodPointer) return -1;
        return il2utils::bind_method<int (*)(const MethodInfo*)>(get_frame)(get_frame);
    }

    // ---------------------------------------------------------------------
    // Patch 1: CutsceneUpdateGuardPatches
    // Ported from SPTushonka CutsceneUpdateGuardPatches (NCSA License, Copyright (c) 2026 SPTushonka). See spt-modules/LICENSE.md.
    //
    // Both cutscene controllers end up subscribed to the world's late update
    // twice offline, so the server's fixed clock ran at double speed. Only the
    // first update in a frame is let through; the per-hook last-frame is what
    // dedupes the two subscriptions (and never the other controller's).
    inline void (*o_cutscenes_server_on_update)(Il2CppObject*, float) = nullptr;
    inline void (*o_cutscenes_client_on_update)(Il2CppObject*, float) = nullptr;
    inline int g_cutscene_server_last_frame = -1;
    inline int g_cutscene_client_last_frame = -1;

    inline void hk_cutscenes_server_on_update(Il2CppObject* instance, float deltaTime) {
        const int frame = unity_frame_count();
        if (frame >= 0) {
            if (frame == g_cutscene_server_last_frame) return; // already ran this frame
            g_cutscene_server_last_frame = frame;
        }
        if (o_cutscenes_server_on_update) o_cutscenes_server_on_update(instance, deltaTime);
    }

    inline void hk_cutscenes_client_on_update(Il2CppObject* instance, float deltaTime) {
        const int frame = unity_frame_count();
        if (frame >= 0) {
            if (frame == g_cutscene_client_last_frame) return;
            g_cutscene_client_last_frame = frame;
        }
        if (o_cutscenes_client_on_update) o_cutscenes_client_on_update(instance, deltaTime);
    }

    // ---------------------------------------------------------------------
    // Patch 2: BlackScreenShowPatch
    // Ported from SPTushonka BlackScreenShowPatch (NCSA License, Copyright (c) 2026 SPTushonka). See spt-modules/LICENSE.md.
    //
    // The preloader's fade to black runs until the image alpha passes one, which
    // the image never reports, so the callback that ends a skipped cutscene never
    // fires and the screen stays black until the timeline runs out on its own.
    // While the client handles a skip, a fade to full black is applied at once
    // instead. Every other caller keeps the original fade.
    //
    // ADAPTATION: SPT prefixes StartBlackScreenShow(float to, Action callback).
    // Build 135148982 has one 4-arg overload -- StartBlackScreenShow(float to,
    // float step, Action callback, bool raycast = False). `to` is arg 1 and
    // `callback` is arg 3; the `to >= 1f` gate and the SetBlackImageAlpha(1f) +
    // callback.Invoke() tail are otherwise unchanged.
    inline bool g_black_screen_skipping = false;

    inline void (*o_on_skip_event)(Il2CppObject*, Il2CppObject*) = nullptr;

    inline void hk_on_skip_event(Il2CppObject* instance, Il2CppObject* skipEvent) {
        // Prefix + postfix in one: the flag is live exactly for the original
        // body, so a synchronous StartBlackScreenShow inside it short-circuits.
        g_black_screen_skipping = true;
        if (o_on_skip_event) o_on_skip_event(instance, skipEvent);
        g_black_screen_skipping = false;
    }

    inline void (*o_start_black_screen_show)(Il2CppObject*, float, float, Il2CppObject*, bool) = nullptr;

    inline void hk_start_black_screen_show(Il2CppObject* instance, float to, float step,
        Il2CppObject* callback, bool raycast) {
        if (g_black_screen_skipping && to >= 1.0f) {
            Il2CppObjectInstance preloader(instance);
            preloader.call_or_void<void (*)(Il2CppObject*, float)>("SetBlackImageAlpha", 1, 1.0f);
            if (callback)
                Il2CppObjectInstance(callback).call_or_void<void (*)(Il2CppObject*)>("Invoke", 0);
            return; // skip the original fade
        }
        if (o_start_black_screen_show)
            o_start_black_screen_show(instance, to, step, callback, raycast);
    }

    // ---------------------------------------------------------------------
    // Patch 3: DisableMatchmakerPlayerPreviewButtonsPatch
    // Ported from SPTushonka DisableMatchmakerPlayerPreviewButtonsPatch (NCSA License, Copyright (c) 2026 SPTushonka). See spt-modules/LICENSE.md.
    //
    // Clear the group-context interactions with a null to stop the "looking for
    // group / create group" buttons; the preview handles a null context.
    //
    // ADAPTATION: SPT prefixes Show(ref RaidGroupContextInteractions). This
    // build's Show is async `Task Show(MatchmakerPlayersController, RaidSettings,
    // RaidPlayer, RaidGroupContextInteractions)` -- the interactions are the 4th
    // by-value parameter, so the hook passes null through instead of clearing a
    // ref argument.
    inline Il2CppObject* (*o_matchmaker_player_preview_show)(Il2CppObject*, Il2CppObject*, Il2CppObject*, Il2CppObject*, Il2CppObject*) = nullptr;

    inline Il2CppObject* hk_matchmaker_player_preview_show(Il2CppObject* instance,
        Il2CppObject* matchmaker, Il2CppObject* raidSettings, Il2CppObject* player,
        Il2CppObject* contextInteractions) {
        (void)contextInteractions;
        if (o_matchmaker_player_preview_show)
            return o_matchmaker_player_preview_show(instance, matchmaker, raidSettings, player, nullptr);
        return nullptr;
    }

    // ---------------------------------------------------------------------
    // Patch 4: DisableReadyButtonPatches
    // Ported from SPTushonka DisableReadyButtonPatches (NCSA License, Copyright (c) 2026 SPTushonka). See spt-modules/LICENSE.md.
    //
    // Disable the 'ready' button on the selection, offline-raid and insurance
    // screens; clicking it has various unwanted effects offline. The button is a
    // DefaultUIButton, whose Interactable property is `! InteractableElement.
    // _unavailable` (get_Interactable is `cmp byte [rcx+70h],0; sete al`), so the
    // field write goes through set_field -- type/bounds/liveness gated and
    // idempotent.
    inline void (*o_matchmaker_selection_location_awake)(Il2CppObject*) = nullptr;
    inline void (*o_matchmaker_offline_raid_awake)(Il2CppObject*) = nullptr;
    inline void (*o_matchmaker_insurance_awake)(Il2CppObject*) = nullptr;

    inline void disable_ready_button(Il2CppObject* screen) {
        if (!screen) return;
        Il2CppObjectInstance inst(screen);
        Il2CppObject* button = inst.get_field<Il2CppObject*>("_readyButton");
        if (!il2utils::is_plausible_managed_pointer(button) || button->klass == nullptr) return;
        Il2CppObjectInstance button_inst(button);
        button_inst.set_field<bool>("_unavailable", true); // Interactable = false
    }

    inline void hk_matchmaker_selection_location_awake(Il2CppObject* instance) {
        if (o_matchmaker_selection_location_awake) o_matchmaker_selection_location_awake(instance);
        disable_ready_button(instance);
    }

    inline void hk_matchmaker_offline_raid_awake(Il2CppObject* instance) {
        if (o_matchmaker_offline_raid_awake) o_matchmaker_offline_raid_awake(instance);
        disable_ready_button(instance);
    }

    inline void hk_matchmaker_insurance_awake(Il2CppObject* instance) {
        if (o_matchmaker_insurance_awake) o_matchmaker_insurance_awake(instance);
        disable_ready_button(instance);
    }

    // ---------------------------------------------------------------------
    // install() -- deferred, observe-only, idempotent. Called from
    // always_on::init(). hook_method_deferred installs immediately when the class
    // is already initialized, else queues the install on Class::Init; it never
    // forces Class::Init, so a not-yet-initialized class simply waits.
    // Each of the four patches consults its own saved toggle from the SPT
    // Bugfixes card. A null pointer means ON (a build without the card).
    inline void install(const spt_bugfixes::toggles& gates) {
        Il2CppImage* image = il2utils::resolve_image("Assembly-CSharp.dll");
        if (!image) return;

        // Cutscenes (patch 1: CutsceneUpdateGuardPatches).
        if (spt_bugfixes::toggles::on(gates.cutscene_update_guard)) {
            constexpr const char* ns = "CommonAssets.Scripts.Cutscenes";
            const Il2CppClass* server = il2utils::resolve_class(image, ns, "CutscenesServerController");
            il2utils::hook_method_deferred(server, "OnUpdate", 1,
                hk_cutscenes_server_on_update, &o_cutscenes_server_on_update);

            const Il2CppClass* client = il2utils::resolve_class(image, ns, "CutscenesClientController");
            il2utils::hook_method_deferred(client, "OnUpdate", 1,
                hk_cutscenes_client_on_update, &o_cutscenes_client_on_update);
        }

        // PreloaderUI.StartBlackScreenShow (patch 2: BlackScreenShowPatch).
        if (spt_bugfixes::toggles::on(gates.black_screen_fix)) {
            constexpr const char* ns = "CommonAssets.Scripts.Cutscenes";
            const Il2CppClass* client = il2utils::resolve_class(image, ns, "CutscenesClientController");
            il2utils::hook_method_deferred(client, "OnSkipEvent", 1,
                hk_on_skip_event, &o_on_skip_event);

            const Il2CppClass* preloader = il2utils::resolve_class(image, "EFT.UI", "PreloaderUI");
            il2utils::hook_method_deferred(preloader, "StartBlackScreenShow", 4,
                hk_start_black_screen_show, &o_start_black_screen_show);
        }

        // Patch 3: DisableMatchmakerPlayerPreviewButtonsPatch.
        if (spt_bugfixes::toggles::on(gates.preview_buttons)) {
            constexpr const char* ns = "EFT.UI.Matchmaker";
            const Il2CppClass* preview = il2utils::resolve_class(image, ns, "MatchMakerPlayerPreview");
            il2utils::hook_method_deferred(preview, "Show", 4,
                hk_matchmaker_player_preview_show, &o_matchmaker_player_preview_show);
        }

        // Patch 4: DisableReadyButtonPatches.
        if (spt_bugfixes::toggles::on(gates.ready_buttons)) {
            constexpr const char* ns = "EFT.UI.Matchmaker";
            const Il2CppClass* selection = il2utils::resolve_class(image, ns, "MatchMakerSelectionLocationScreen");
            il2utils::hook_method_deferred(selection, "Awake", 0,
                hk_matchmaker_selection_location_awake, &o_matchmaker_selection_location_awake);

            const Il2CppClass* offline = il2utils::resolve_class(image, ns, "MatchmakerOfflineRaidScreen");
            il2utils::hook_method_deferred(offline, "Awake", 0,
                hk_matchmaker_offline_raid_awake, &o_matchmaker_offline_raid_awake);

            const Il2CppClass* insurance = il2utils::resolve_class(image, ns, "MatchmakerInsuranceScreen");
            il2utils::hook_method_deferred(insurance, "Awake", 0,
                hk_matchmaker_insurance_awake, &o_matchmaker_insurance_awake);
        }

        logger::info("SPT cutscene/matchmaker patches installed.");
    }

} // namespace spt_cutscene_matchmaker
