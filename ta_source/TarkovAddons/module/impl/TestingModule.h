#pragma once
#include "../Module.h"
#include "../../config/CheckboxValue.h"

// Consolidated home for miscellaneous, non-theme-fitting testing tweaks plus the
// diagnostic and raid-transit switches that used to live on the Raid Dashboard
// and Debug Log cards:
//
//   * the debug-log toggle (was the dashboard's "Enable Debug Log"; the in-game
//     log viewer is gone, so it now only toggles DEBUG-level log output),
//   * the manual Garbage Collector pause/resume control (was on Raid Dashboard),
//   * the Tracy profiler start/stop control (was on Debug Log),
//   * the transit keep/drop-serverId switch (was on Raid Dashboard),
//   * the transit keep/drop-transitionHash switch (was on Raid Dashboard),
//   * the write-localRaidSettings-after-RPC bisect switch (was on Raid Dashboard),
//   * a "bullets and enemies ignore walls" toggle that reproduces the
//     masks-read-0 bug-feature deliberately (new).
//
// Registered at the Debug Log card's old position in ModuleManager.h — right
// after RaidDashboardModule and before ConfigModule — so ConfigModule's
// get_modules() snapshot includes it and its settings persist.
class TestingModule final : public Module
{
  public:
    TestingModule();

    void init() override;
    void application_update() override;
    void gameworld_update(const Il2CppClass* game_world_class,
        Il2CppObjectInstance game_world, Il2CppObjectInstance main_player) override;
    void draw_menu_extra() override;

  private:
    // Toggles DEBUG-level log output (logger::set_debug_enabled). The card this
    // used to reveal is gone; the toggle now controls only on-disk log verbosity.
    CheckboxValue* debug_log;

    // Keep/drop the serverId on LocalRaidStarted(). The flag itself lives in
    // always_on (keep_original_server_id); this card owns the toggle and pushes
    // the value each raid frame, exactly as RaidDashboardModule used to.
    CheckboxValue* keep_server_id;

    // Keep/drop the transitionHash on Transit(), moved from RaidDashboardModule.
    // The flag lives in always_on (keep_transition_hash).
    CheckboxValue* keep_hash;

    // Write localRaidSettings after the post-RPC call (a bisect switch), moved
    // from RaidDashboardModule. Sampled in application_update() because it gates
    // a write that happens during raid START, not once a GameWorld exists.
    CheckboxValue* write_local_raid_settings;

    // Reproduces the masks-read-0 bug-feature deliberately: zeroes the game's
    // bullet HitMask and the AI vision mask so bullets ignore walls and bots
    // see/aim through them. Off by default; restores the masks when switched off.
    CheckboxValue* ignore_walls;

    // Diagnostic: short-circuits ClientBackendSession.SendMetrics and
    // SendMetricsJson so the game's telemetry/analytics send never reaches the
    // general HTTPS backend. Off by default; exists to test whether the
    // `execute of nullptr` crash in UnityWebSender's DownloadHandler.GetData
    // (vtable slot 7) is the game's analytics/metrics handling. Logs once on
    // first engage.
    CheckboxValue* disable_telemetry;
};
