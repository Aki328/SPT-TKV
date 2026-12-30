#pragma once
#include "../Module.h"
#include "../ModuleCategory.h"
#include "../../config/CheckboxValue.h"

// The Raid Dashboard card for the SPT-originated local-client bugfixes the mod
// ports. Every port has its own toggle, all ON by default, so a player who
// started without SPT gets the same behaviour as before this card existed.
//
// The toggles are read once at boot (always_on::init()), after ConfigModule has
// loaded the saved values. They gate HOOK INSTALLATION, not a per-frame branch,
// so a change applies on the next launch; the card says so in its note.

class SptBugfixesModule final : public Module
{
  public:
    SptBugfixesModule();

    void draw_menu_extra() override;

  private:
    CheckboxValue* offline_raid;
    CheckboxValue* bsg_servers_checkbox;
    CheckboxValue* ready_buttons;
    CheckboxValue* preview_buttons;
    CheckboxValue* skill_manager;
    CheckboxValue* cutscene_update_guard;
    CheckboxValue* black_screen_fix;
    CheckboxValue* timeline;
    CheckboxValue* cutscene_actions;
    CheckboxValue* final_mission;
    CheckboxValue* tripwire_manager;
    CheckboxValue* cutscene_skip;
    CheckboxValue* loot_container;
    CheckboxValue* electrical_cabinet;
};
