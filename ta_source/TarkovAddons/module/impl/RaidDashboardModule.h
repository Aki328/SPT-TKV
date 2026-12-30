#pragma once

#include <string>
#include <Windows.h>
#include <imgui.h>

#include "../Module.h"
#include "../ModuleCategory.h"
#include "../game_state.h"
#include "../eft_api.h"
#include "../../il2cpp/Il2CppObjectInstance.h"
#include "../../il2cpp/il2utils.h"
#include "../../il2cpp/unity.h"
#include "../../gui/menu/menu.h"
#include "../../gui/menu/imgui_addons.h"

// A light, read-only status overview. It samples only existing game-world
// collections and deliberately does not enable or alter any gameplay feature.
//
// Every checkbox it used to own has moved off this card: the debug-log toggle
// and the keep-serverId / keep-transitionHash / write-localRaidSettings bisect
// switches now live on the Testing card, and the PvE-force switch lives on the
// Profile (Trader Editor) card. This card is a status view only.
class RaidDashboardModule final : public Module
{
  public:
    RaidDashboardModule();

    void draw_menu_extra() override;

    void gameworld_update(const Il2CppClass* game_world_class, Il2CppObjectInstance game_world,
        Il2CppObjectInstance main_player) override;

    void
    clear_runtime_cache() override;

  private:
    std::string location_display_;
    unity::vector3 player_pos_{};
    ULONGLONG last_sample_ms_ = 0;

    static std::string read_location_id(const Il2CppClass* world_class, Il2CppObjectInstance& world);
};
