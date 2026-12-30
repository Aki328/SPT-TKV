#pragma once

#include "../Module.h"
#include "../ModuleCategory.h"
#include "../../config/CheckboxValue.h"
#include "../../config/ColorpickerValue.h"
#include "../../config/CompactTextboxValue.h"
#include "../../config/FloatSliderEditableValue.h"
#include "../../config/IntSliderEditableValue.h"
#include "../../config/MenuSectionValue.h"
#include "../../config/SelectValue.h"

class MinimapModule;

inline MinimapModule* minimap_module_self = nullptr;

class MinimapModule : public Module
{
  public:
    MinimapModule();

    MenuSectionValue* section_general_;
    CheckboxValue* radar;
    CheckboxValue* radar_exfils;
    // Exit-adjacent switch objects, split from the extracts toggle so the
    // radar can show exits without the switch markers.
    CheckboxValue* radar_switches;
    CheckboxValue* radar_minimap_quest_esp;
    CheckboxValue* radar_minimap_quest_names;
    CheckboxValue* radar_minimap_bots;
    CheckboxValue* radar_minimap_bot_names;
    CheckboxValue* radar_minimap_bot_corpses;
    ColorpickerValue* radar_minimap_bot_corpse_color;

    MenuSectionValue* section_map_;
    CheckboxValue* radar_minimap;
    SelectValue* radar_minimap_style;
    CheckboxValue* radar_minimap_rotate;
    CheckboxValue* radar_minimap_grid;
    FloatSliderEditableValue* radar_minimap_grid_opacity;
    CheckboxValue* radar_minimap_compass;
    CheckboxValue* radar_minimap_backdrop;
    ColorpickerValue* radar_minimap_backdrop_color;
    FloatSliderEditableValue* radar_minimap_opacity;
    CheckboxValue* radar_minimap_static_markers;
    CheckboxValue* radar_minimap_labels;

    MenuSectionValue* section_layout_;
    SelectValue* radar_minimap_corner;
    FloatSliderEditableValue* radar_size;
    // Metres-from-centre-to-edge is BASE / zoom, so 1.0 is the 75 m view the
    // radar has always drawn, 4.0 is four times closer. A MULTIPLIER rather
    // than a radius in metres because the question the user answers is "how
    // much closer", and render_range_meters() is the one place a ratio becomes
    // a distance.
    //
    // This replaces a `radar_range` slider that stored 400 m while the
    // renderer hardcoded 75 m: the control moved and nothing changed. Deleted
    // rather than kept hidden -- an unread value with a control on it is the
    // same lie in a quieter form, and `range_itm` in an old config is simply
    // ignored. `tools/tests/test_no_orphan_values.py` is what caught the
    // hidden version.
    FloatSliderEditableValue* radar_zoom;
    FloatSliderEditableValue* radar_margin_x;
    FloatSliderEditableValue* radar_margin_y;

    MenuSectionValue* section_text_;
    IntSliderEditableValue* minimap_text_font_size;
    CheckboxValue* minimap_marker_outline;

    MenuSectionValue* section_symbols_;
    CompactTextboxValue* minimap_sym_player;
    IntSliderEditableValue* minimap_sym_player_size;
    CompactTextboxValue* minimap_sym_entity;
    IntSliderEditableValue* minimap_sym_entity_size;
    CompactTextboxValue* minimap_sym_quest;
    IntSliderEditableValue* minimap_sym_quest_size;
    CompactTextboxValue* minimap_sym_exfil;
    IntSliderEditableValue* minimap_sym_exfil_size;
    CompactTextboxValue* minimap_sym_transit;
    IntSliderEditableValue* minimap_sym_transit_size;
    CompactTextboxValue* minimap_sym_switch;
    IntSliderEditableValue* minimap_sym_switch_size;
    CompactTextboxValue* minimap_sym_height_up;
    IntSliderEditableValue* minimap_sym_height_up_size;
    CompactTextboxValue* minimap_sym_height_down;
    IntSliderEditableValue* minimap_sym_height_down_size;

    void init() override;

    [[nodiscard]] bool is_active() const override { return radar->get_value(); }

    // Metres from the radar's centre to its edge, i.e. what build_map_view is
    // given as its range. The ONE place the base view distance and the zoom
    // control are combined, because three call sites need the answer and a
    // second copy of "/ zoom" is how the corpse cull and the picture end up
    // disagreeing about what is on screen.
    [[nodiscard]] float render_range_meters() const;

    void prepare_menu_draw() override;



};