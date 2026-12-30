#pragma once

#include "../Module.h"
#include "../../config/FloatSliderEditableValue.h"
#include "../../config/CheckboxValue.h"
#include "../../config/SelectValue.h"

class EspModule;

// Accessibility controls are owned here. Existing ESP appearance values remain
// owned and serialized by EspModule, and are presented here as borrowed controls.
class AppearanceModule final : public Module
{
  public:
    explicit AppearanceModule(EspModule* esp);

    [[nodiscard]] bool draw_menu_extra_before_values() const override;

    void draw_menu_extra() override;
    void draw_preview();
    FloatSliderEditableValue* menu_zoom;
    FloatSliderEditableValue* overlay_scale;
    CheckboxValue* high_contrast;
    CheckboxValue* show_preview;
    SelectValue* color_preset;

  private:
    EspModule* esp_ = nullptr;
    void apply_color_preset(bool defaults);

    // The borrowed values, in the order they are drawn. The order is the
    // order the ESP card groups them in -- world, players, box, health,
    // skeleton, loot, quests -- so the two cards read as two halves of one
    // thing rather than as two unrelated lists.
    std::vector<ConfigValue*> values_;
};
