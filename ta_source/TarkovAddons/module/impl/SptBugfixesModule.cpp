#include "common.h"
#include "SptBugfixesModule.h"

#include "../../gui/menu/imgui_addons.h"
#include "../../util/i18n.h"
#include "../spt_bugfixes.h"

SptBugfixesModule::SptBugfixesModule()
    : Module("SPT Bugfixes", RaidDashboard, "spt_bugfixes_mod"),
      offline_raid(conf(new CheckboxValue(true, "spt_offline_raid_cb"))),
      bsg_servers_checkbox(conf(new CheckboxValue(true, "spt_bsg_servers_checkbox_cb"))),
      ready_buttons(conf(new CheckboxValue(true, "spt_ready_buttons_cb"))),
      preview_buttons(conf(new CheckboxValue(true, "spt_preview_buttons_cb"))),
      skill_manager(conf(new CheckboxValue(true, "spt_skill_manager_cb"))),
      cutscene_update_guard(conf(new CheckboxValue(true, "spt_cutscene_update_guard_cb"))),
      black_screen_fix(conf(new CheckboxValue(true, "spt_black_screen_fix_cb"))),
      timeline(conf(new CheckboxValue(true, "spt_timeline_cb"))),
      cutscene_actions(conf(new CheckboxValue(true, "spt_cutscene_actions_cb"))),
      final_mission(conf(new CheckboxValue(true, "spt_final_mission_cb"))),
      tripwire_manager(conf(new CheckboxValue(true, "spt_tripwire_manager_cb"))),
      cutscene_skip(conf(new CheckboxValue(true, "spt_cutscene_skip_cb"))),
      loot_container(conf(new CheckboxValue(true, "spt_loot_container_cb"))),
      electrical_cabinet(conf(new CheckboxValue(true, "spt_electrical_cabinet_cb"))) {
    // one decision, one place: the card owns the values and publishes them to
    // the gate struct always_on.h reads. A null gate means "on" for a build
    // without this card.
    auto& gates = spt_bugfixes::g_toggles;
    gates.offline_raid = offline_raid;
    gates.bsg_servers_checkbox = bsg_servers_checkbox;
    gates.ready_buttons = ready_buttons;
    gates.preview_buttons = preview_buttons;
    gates.skill_manager = skill_manager;
    gates.cutscene_update_guard = cutscene_update_guard;
    gates.black_screen_fix = black_screen_fix;
    gates.timeline = timeline;
    gates.cutscene_actions = cutscene_actions;
    gates.final_mission = final_mission;
    gates.tripwire_manager = tripwire_manager;
    gates.cutscene_skip = cutscene_skip;
    gates.loot_container = loot_container;
    gates.electrical_cabinet = electrical_cabinet;
}

void SptBugfixesModule::draw_menu_extra() {
    imgui_addons::status_line(i18n::tr("spt_bugfixes_note"), /*highlight=*/false, /*wrap=*/true);
}
