#pragma once

#include "PlayerModule.h"

// Presentation-only card. The live profile operations remain owned by
// PlayerModule; this separates their controls without duplicating settings.
//
// It also now owns the PvE-force ("lock game mode to PvE") switch, moved here
// from the Raid Dashboard card, along with the deferred hook install that
// enforces the lock.
class ProfileModifiersModule final : public Module
{
  public:
    explicit ProfileModifiersModule(PlayerModule* player);

    void init() override;

    [[nodiscard]] bool draw_menu_extra_before_values() const override;

    void draw_menu_extra() override;

  private:
    PlayerModule* player_ = nullptr;
    std::vector<ConfigValue*> profile_values_;

    // "Lock game mode to PvE" -- moved from RaidDashboardModule. The hooks live
    // in auto_pve_detail (ProfileModifiersModule.cpp); this publishes the value
    // into their enabled atomic.
    CheckboxValue* auto_select_pve = nullptr;
    bool auto_pve_available_ = false;
};
