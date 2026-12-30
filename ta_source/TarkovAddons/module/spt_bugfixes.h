#pragma once
#include "../config/CheckboxValue.h"

// spt_bugfixes.h -- the single place where the Raid Dashboard's "SPT Bugfixes"
// card publishes one saved toggle per ported SPT patch.
//
// always_on::init() runs AFTER ModuleManager::init() (which loads the config),
// so the pointers here are set by SptBugfixesModule's constructor and already
// carry the user's saved values when install_offline_and_spt() snapshots them.
// A null pointer answers ON: a build without the card still gets the ports, and
// a module that fails to construct cannot silently disable a bugfix.
//
// These are hook-install gates. Changing a toggle takes effect on the next
// launch -- the card says so. Runtime toggling would need an unhook, and a
// half-unhooked deferred install is worse than a restart.
//
// NOT PORTED from the SPT local-client set, deliberately:
//   * ElectricalCabinetSelectorPatch is ported WITHOUT SPT's
//     SubscribeOnEvent<CutSceneEndEvent>: that needs an Action<T> managed
//     delegate no helper here builds. spt_electrical_cabinet_patch.h defers the
//     selector's Start and runs its own SetupCabinets() from the client
//     controller's StopCutscene postfix for Final_trkv_2 instead.
//   * CutsceneSkipPatches replaces IcebreakerScenarioModule's custom F-hold
//     overlay and prompt watcher whenever the port is installed
//     (spt_cutscene_skip::g_installed). Icebreaker's one cutscene-specific duty,
//     emitting reset_environment before an early stop of Icebreaker_1, runs from
//     its StopCutscene prefix so the SPT skip path still performs it.
//   * The Terminal "strip the profile before spawn" patch (LocalGame.Create
//     prefix) is excluded by request; the final-mission port's inventory strip
//     stays observe-only.
//   * BotDifficultyPatch / BotSettingsLoadPatch are NOT ported yet -- and this
//     is a SECOND CHECK, not a settled "server-only" dismissal.
//
//     HOW SPT DOES IT. BotSettingsLoadPatch prefixes
//     BotInternalSettingsController.LoadInternal(): it fetches
//     /singleplayer/settings/bot/difficulties into a static
//     role->difficulty->JSON map, then its postfix replaces the static
//     BotInternalSettingsController.Core with the JSON from
//     /singleplayer/settings/bot/difficulty/core/core. BotDifficultyPatch
//     prefixes LoadDifficultyStringInternal(botDifficulty, role, isPve) and
//     returns that map's JSON for the role instead of the game's own text; for
//     PvE it returns null so the game skips merging its PvP string. Both depend
//     on SPTushonka.Common.Http.RequestHandler -- a managed HTTP client with an
//     SPT backend behind those two routes.
//
//     HOW THE LIVE CLIENT DOES IT (second check). GameDump/1.3.5.1.48982's
//     BotInternalSettingsController (TypeDefIndex 1621) has corePath =
//     "Settings/{0}_{1}_BotGlobalSettings" and PATH_INTERNAL / EXTERNAL /
//     PvE variants, plus LoadCoreByString, LoadInternalCoreByString and
//     LoadExternal. That is a LOCAL resource load, not the SPT HTTP API. The
//     mod has no RequestHandler and no /singleplayer/settings/... backend
//     (deploy.py stages none); ports of these two patches would replace a
//     populated Core with null from an endpoint that does not answer here.
//
//     The counter-evidence that prompted the check is the existing Bot Behavior
//     card: BotBehaviorModule.cpp resolves the LIVE
//     BotInternalSettingsController.Core static and writes 37 fields onto it,
//     and constants::bots pins the card's defaults to the SPT server core.json.
//     So a live client does have Core settings in hand by raid start -- what is
//     NOT yet measured is whether per-role difficulty STRINGS come from the
//     same local source or arrive over the network. Before deciding whether a
//     scoped port is possible, observe LoadInternal / LoadDifficultyStringInternal
//     at runtime (their returned JSON, and where Core came from) on a live
//     offline raid; a port must feed the SAME values through a provider this
//     mod owns, not through RequestHandler. Until then, leave both unported.

namespace spt_bugfixes {

    struct toggles {
        CheckboxValue* offline_raid = nullptr;
        CheckboxValue* bsg_servers_checkbox = nullptr;
        CheckboxValue* ready_buttons = nullptr;
        CheckboxValue* preview_buttons = nullptr;
        CheckboxValue* skill_manager = nullptr;
        CheckboxValue* cutscene_update_guard = nullptr;
        CheckboxValue* black_screen_fix = nullptr;
        CheckboxValue* timeline = nullptr;
        CheckboxValue* cutscene_actions = nullptr;
        CheckboxValue* final_mission = nullptr;
        CheckboxValue* tripwire_manager = nullptr;
        CheckboxValue* cutscene_skip = nullptr;
        CheckboxValue* loot_container = nullptr;
        CheckboxValue* electrical_cabinet = nullptr;

        [[nodiscard]] static bool on(const CheckboxValue* value) {
            return value == nullptr || value->get_value();
        }
    };

    inline toggles g_toggles{};

} // namespace spt_bugfixes
