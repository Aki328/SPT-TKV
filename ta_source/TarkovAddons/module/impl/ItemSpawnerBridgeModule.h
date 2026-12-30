#pragma once

#include "ItemModule.h"

// Reuses the primary item-spawner controls in Weapon Builder. Runtime spawning
// remains owned by ItemModule; this is only an additional view of its settings.
class ItemSpawnerBridgeModule final : public Module
{
  public:
    explicit ItemSpawnerBridgeModule(ItemModule* items);

    [[nodiscard]] bool draw_menu_extra_before_values() const override;
    void draw_menu_extra() override;

  private:
    ItemModule* items_ = nullptr;
};
