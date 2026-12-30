#include "common.h"
#include "AppearanceModule.h"
#include "EspModule.h"
#include "ChamsModule.h"
#include "MinimapModule.h"
#include "ConfigModule.h"
#include "../color_schemes.h"
#include "../../gui/menu/accessibility.h"

// Accessibility settings are owned here; existing ESP colours remain borrowed.
AppearanceModule::AppearanceModule(EspModule* esp)
    : Module("Appearance", Visuals, "appearance_mod"),
      menu_zoom(conf(new FloatSliderEditableValue(1.f, 0.75f, 1.5f, "a11y_menu_zoom"))),
      overlay_scale(conf(new FloatSliderEditableValue(1.f, 0.75f, 1.5f, "a11y_overlay_scale"))),
      high_contrast(conf(new CheckboxValue(false, "a11y_high_contrast"))),
      show_preview(conf(new CheckboxValue(false, "a11y_show_preview"))),
      color_preset(conf(new SelectValue(0, {"a11y_blue_orange", "a11y_purple_teal",
                                            "a11y_natural", "a11y_palette_high_contrast"},
                                         "a11y_palette"))),
      esp_(esp) {
    for (ConfigValue* value : config_values) value->set_hidden_in_owner_menu(true);
    if (!esp_) return;

    values_ = {
        // --- Exfils and transits -------------------------------------------
        esp_->extracts_color,
        esp_->transits_color,

        // --- World objects ---------------------------------------------------
        esp_->grenade_color,
        esp_->tripwire_color,
        esp_->tripwire_danger_color,
        esp_->keypanel_color,

        // --- Players and NPCs -----------------------------------------------
        esp_->player_color,
        esp_->scav_color,
        esp_->boss_color,
        esp_->guard_color,
        esp_->cultist_color,
        esp_->raider_color,
        esp_->defector_color,
        esp_->civilian_color,
        esp_->infected_color,
        esp_->black_division_color,
        esp_->btr_color,

        // --- Player box ------------------------------------------------------
        esp_->box_color,
        esp_->box_thickness,
        esp_->box_visible_color,
        esp_->box_occluded_color,

        // --- Health ----------------------------------------------------------
        esp_->health_color,
        esp_->health_low_color,

        // --- Skeleton --------------------------------------------------------
        // The limb-health toggle is here because it is meaningless without the
        // skeleton colours beside it: it decides whether the per-limb health
        // colouring replaces the skeleton colour or tints it.
        esp_->skeleton_health_colors,
        esp_->skeleton_color,
        esp_->skeleton_thickness,
        esp_->skeleton_visible_color,
        esp_->skeleton_occluded_color,

        // --- Loot and containers ---------------------------------------------
        esp_->loot_color,
        esp_->loot_hideout_color,
        esp_->loot_wishlist_color,
        esp_->loot_sidequest_color,
        // Price colouring. The bands are a luminance ladder, so a brighter row
        // is worth more in every scheme; the gradient's two stops are the ends
        // of the same ladder.
        esp_->loot_gradient_cheap,
        esp_->loot_gradient_expensive,
        esp_->loot_gradient_above_max,
        esp_->loot_bracket_color_1,
        esp_->loot_bracket_color_2,
        esp_->loot_bracket_color_3,
        esp_->loot_bracket_color_4,
        esp_->loot_bracket_color_5,
        esp_->loot_bracket_color_6,
        esp_->container_color,

        // --- Radar -----------------------------------------------------------
        minimap_module_self ? minimap_module_self->radar_minimap_bot_corpse_color : nullptr,

        // --- Quest items ------------------------------------------------------
        esp_->quest_item_color,
        esp_->quest_visit_color,
        esp_->quest_find_color,
        esp_->quest_place_color,
    };
}





// Draw the accessibility controls before the borrowed ESP appearance values.
// Registered accessibility values are hidden from the automatic list.
[[nodiscard]] bool AppearanceModule::draw_menu_extra_before_values() const { return true; }

void AppearanceModule::draw_menu_extra() {
    // The heading says WHOSE these are. A colour picker on its own does not
    // say what it colours, and the whole reason these values are here rather
    // than on the ESP card is that the ESP card could not hold them -- so the
    // panel has to name the card it is restyling, or it is just a list of
    // swatches. The ESP card is one column away, on this same tab.
    imgui_addons::status_line(i18n::tr("a11y_heading").c_str(), true);
    menu_zoom->draw();
    overlay_scale->draw();
    high_contrast->draw();
    show_preview->draw();
    color_preset->draw();
    ImGui::TextWrapped("%s", i18n::tr("a11y_palette_help").c_str());
    if (ImGui::Button(i18n::tr("a11y_apply_palette").c_str())) apply_color_preset(false);
    if (ImGui::Button(i18n::tr("a11y_reset_colors").c_str())) apply_color_preset(true);
    if (ImGui::Button(i18n::tr("a11y_reset_display").c_str())) {
        menu_zoom->set_value(1.f);
        overlay_scale->set_value(1.f);
        high_contrast->set_value(false);
    }
    ImGui::Separator();
    imgui_addons::status_line("ESP", true);
    for (ConfigValue* value : values_)
        if (value) value->draw();
}

void AppearanceModule::apply_color_preset(const bool defaults) {
    if (!esp_) return;

    // One row per colour, each naming the semantic role it plays. The role is
    // what makes the four schemes interchangeable: a role's meaning does not
    // change when the hues do, so a new scheme is a column in color_schemes.h
    // rather than another list of fifty assignments here.
    struct binding {
        ColorpickerValue* value;
        color_schemes::Role role;
    };
    const binding appearance[] = {
        {esp_->extracts_color, color_schemes::Role::Extracts},
        {esp_->transits_color, color_schemes::Role::Transits},
        {esp_->grenade_color, color_schemes::Role::Grenade},
        {esp_->tripwire_color, color_schemes::Role::Tripwire},
        {esp_->tripwire_danger_color, color_schemes::Role::TripwireDanger},
        {esp_->keypanel_color, color_schemes::Role::Keypanel},
        {esp_->player_color, color_schemes::Role::Player},
        {esp_->scav_color, color_schemes::Role::Scav},
        {esp_->boss_color, color_schemes::Role::Boss},
        {esp_->guard_color, color_schemes::Role::Guard},
        {esp_->cultist_color, color_schemes::Role::Cultist},
        {esp_->raider_color, color_schemes::Role::Raider},
        {esp_->defector_color, color_schemes::Role::Defector},
        {esp_->civilian_color, color_schemes::Role::Civilian},
        {esp_->infected_color, color_schemes::Role::Infected},
        {esp_->black_division_color, color_schemes::Role::BlackDivision},
        {esp_->btr_color, color_schemes::Role::Btr},
        {esp_->box_color, color_schemes::Role::Box},
        {esp_->box_visible_color, color_schemes::Role::BoxVisible},
        {esp_->box_occluded_color, color_schemes::Role::BoxOccluded},
        {esp_->health_color, color_schemes::Role::Health},
        {esp_->health_low_color, color_schemes::Role::HealthLow},
        {esp_->skeleton_color, color_schemes::Role::Skeleton},
        {esp_->skeleton_visible_color, color_schemes::Role::SkeletonVisible},
        {esp_->skeleton_occluded_color, color_schemes::Role::SkeletonOccluded},
        {esp_->loot_color, color_schemes::Role::Loot},
        {esp_->loot_hideout_color, color_schemes::Role::LootHideout},
        {esp_->loot_wishlist_color, color_schemes::Role::LootWishlist},
        {esp_->loot_sidequest_color, color_schemes::Role::LootSidequest},
        {esp_->loot_gradient_cheap, color_schemes::Role::LootPriceCheap},
        {esp_->loot_gradient_expensive, color_schemes::Role::LootPriceExpensive},
        {esp_->loot_gradient_above_max, color_schemes::Role::LootPriceAboveMax},
        {esp_->loot_bracket_color_1, color_schemes::Role::LootBand1},
        {esp_->loot_bracket_color_2, color_schemes::Role::LootBand2},
        {esp_->loot_bracket_color_3, color_schemes::Role::LootBand3},
        {esp_->loot_bracket_color_4, color_schemes::Role::LootBand4},
        {esp_->loot_bracket_color_5, color_schemes::Role::LootBand5},
        {esp_->loot_bracket_color_6, color_schemes::Role::LootBand6},
        {esp_->container_color, color_schemes::Role::Container},
        // The radar's corpse marker lives on the Minimap card, the same way the
        // chams colours live on Chams: borrowed, not moved, but still restyled.
        {minimap_module_self ? minimap_module_self->radar_minimap_bot_corpse_color : nullptr,
         color_schemes::Role::Corpse},
        {esp_->quest_item_color, color_schemes::Role::QuestItem},
        {esp_->quest_visit_color, color_schemes::Role::QuestVisit},
        {esp_->quest_find_color, color_schemes::Role::QuestFind},
        {esp_->quest_place_color, color_schemes::Role::QuestPlace},
    };
    // The chams colours live on their own card, next to the toggles that turn
    // them on, so they are borrowed from there rather than moved here. Applying
    // a palette still has to reach them, or "apply" would restyle the labels
    // and leave the models the jarring colours it was pressed to replace. The
    // radar's corpse marker is borrowed the same way.
    const binding chams[] = {
        {chams_module_self ? chams_module_self->visible_color : nullptr,
         color_schemes::Role::ChamsVisible},
        {chams_module_self ? chams_module_self->invisible_color : nullptr,
         color_schemes::Role::ChamsInvisible},
        {chams_module_self ? chams_module_self->item_visible_color : nullptr,
         color_schemes::Role::ChamsItemVisible},
        {chams_module_self ? chams_module_self->item_occluded_color : nullptr,
         color_schemes::Role::ChamsItemOccluded},
        {chams_module_self ? chams_module_self->container_visible_color : nullptr,
         color_schemes::Role::ChamsContainerVisible},
        {chams_module_self ? chams_module_self->container_occluded_color : nullptr,
         color_schemes::Role::ChamsContainerOccluded},
    };

    const auto scheme = color_schemes::scheme_for_index(color_preset->get_value());
    const auto apply = [&](const binding* rows, const size_t count) {
        for (size_t i = 0; i < count; ++i) {
            ColorpickerValue* value = rows[i].value;
            if (!value) continue;
            if (defaults)
                value->set(value->get_default());
            else
                value->set_value(color_schemes::to_imvec4(color_schemes::swatch(scheme, rows[i].role)));
        }
    };
    apply(appearance, sizeof(appearance) / sizeof(appearance[0]));
    apply(chams, sizeof(chams) / sizeof(chams[0]));
}

void AppearanceModule::draw_preview() {
    if (!menu::is_active() || !show_preview->get_value() || !esp_) return;
    bool open = true;
    ImGui::SetNextWindowSize(ImVec2(360.f * menu::get_menu_scale_factor(), 0.f), ImGuiCond_Always);
    if (ImGui::Begin((i18n::tr("a11y_preview") + "###accessibility_preview").c_str(), &open,
            ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::SetWindowFontScale(menu::get_menu_zoom());
        ImGui::TextWrapped("%s", i18n::tr("a11y_preview_help").c_str());
        ImGui::TextDisabled("%s", i18n::tr("a11y_secondary_text").c_str());
        ImGui::Separator();
        const float px = esp_text::esp_font_size();
        ImFont* font = menu::get_hud_font();
        if (!font) font = ImGui::GetFont();
        auto sample = [&](const char* key, ColorpickerValue* color) {
            const ImVec2 pos = ImGui::GetCursorScreenPos();
            const std::string label = i18n::tr(key);
            esp_text::draw_topleft(ImGui::GetWindowDrawList(), font, px, pos,
                color->get_value(), label, esp_text::current_settings());
            ImGui::Dummy(ImVec2(0.f, px + 12.f));
        };
        sample("a11y_visible_sample", esp_->box_visible_color);
        sample("a11y_occluded_sample", esp_->box_occluded_color);
        sample("a11y_health_sample", esp_->health_color);
        sample("a11y_low_health_sample", esp_->health_low_color);
        sample("a11y_loot_sample", esp_->loot_color);
        if (config_module_self) {
            config_module_self->esp_text_outline->draw();
            config_module_self->esp_text_shadow->draw();
            config_module_self->esp_text_background->draw();
        }
    }
    ImGui::End();
    if (!open) show_preview->set_value(false);
}
