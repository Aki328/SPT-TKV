#pragma once
#include "../Module.h"
#include "../../config/IntSliderEditableValue.h"
#include "../ModuleCategory.h"
#include "../../config/CheckboxValue.h"
#include "../../config/ColorpickerValue.h"
#include "../../config/TextboxValue.h"
#include "../../util/globals.h"

class WatermarkModule : public Module
{
  public:
    WatermarkModule();

    CheckboxValue* enabled;
    TextboxValue* text;
    ColorpickerValue* color;
    IntSliderEditableValue* font_size;

    void draw_overlay(ImDrawList* draw_list) override;

    void application_update() override;


    void init() override;

    void prepare_menu_draw() override;
};