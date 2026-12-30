#include "common.h"
#include "RaidDashboardModule.h"

RaidDashboardModule::RaidDashboardModule() : Module("Raid Dashboard", RaidDashboard, "raid_dashboard_mod") {
    // Every checkbox this card used to own has moved off it (see the header).
    // The card is now a read-only status view, so there is nothing to register.
}

void RaidDashboardModule::draw_menu_extra() {
    if (!game_state::is_in_raid)
    {
        ImGui::TextColored(menu::palette::accent2, "%s",
            i18n::tr("raid_waiting").c_str());
        imgui_addons::status_line(i18n::tr("raid_enter_hint"));
        // THE FEATURES THAT NEED THE HIDEOUT, in their own words.
        //
        // The hideout card's line is about the UPGRADES, and this card is about
        // the mod's own state -- three different features with one cause, so
        // the message names all three and says what to do about it.
        //
        // It is shown while it is still true: the handbook table is published
        // when the hideout opens, and the requirement counts come from the
        // hideout's areas, which the game fills in as the stations build up.
        {
            const bool handbook_missing = !eft_api::handbook_table_snapshot();
            const bool counts_missing = eft_api::g_hideout_required_item_counts.empty();
            if (handbook_missing || counts_missing) {
                // WRAPPED, because the sentence is longer than the card and the
                // end of it -- which is the part that says what to do -- is the
                // part that used to run off the side.
                imgui_addons::status_line(i18n::tr("mod_features_need_hideout"),
                    /*highlight=*/false, /*wrap=*/true);
            }
        }
        return;
    }

    ImGui::TextColored(menu::palette::accent2, "%s",
        location_display_.empty() ? i18n::tr("raid_local").c_str() : location_display_.c_str());
    ImGui::Separator();
    ImGui::Text("%s", i18n::tr("raid_status_label").c_str());
    ImGui::SameLine();
    ImGui::TextColored(menu::palette::accent2, "%s", i18n::tr("raid_status_active").c_str());
    ImGui::Text(i18n::tr("raid_coordinates_fmt").c_str(),
        player_pos_.x, player_pos_.y, player_pos_.z);
    ImGui::Text(i18n::tr("raid_fps_fmt").c_str(), ImGui::GetIO().Framerate);
    ImGui::Text(i18n::tr("item_factory_status_fmt").c_str(),
        game_state::item_factory ? i18n::tr("item_factory_ready").c_str()
                                 : i18n::tr("item_factory_loading").c_str());
}

void RaidDashboardModule::gameworld_update(const Il2CppClass* game_world_class, Il2CppObjectInstance game_world,
    Il2CppObjectInstance main_player) {
    TA_ZONE_N("raiddashboard::gameworld_update");
    if (!game_state::is_in_raid)
    {
        clear_runtime_cache();
        return;
    }

    const ULONGLONG now = GetTickCount64();
    if (now - last_sample_ms_ < 250) return;
    last_sample_ms_ = now;

    location_display_ = eft_api::try_get_location_display_name(read_location_id(game_world_class, game_world));
    Il2CppObject* player_go = unity::component_get_game_object(main_player.get_instance());
    Il2CppObject* player_transform = player_go ? unity::gameobject_get_transform(player_go) : nullptr;
    if (player_transform)
        player_pos_ = unity::transform_get_pos(player_transform);
}

void RaidDashboardModule::clear_runtime_cache() {
    location_display_.clear();
    player_pos_ = {};
    last_sample_ms_ = 0;
}

// Was its own copy of the location probe, reading ONE class through
// Il2CppObjectInstance::get_field. Consolidated 2026-10-14 into
// eft_api::read_location_id, which tries both classes and guards a field whose
// offset is <= 0. get_field did not: at offset 0 it would read the object header
// and reinterpret it as a pointer. Strictly more capable, same value wherever
// the old one returned one.
std::string RaidDashboardModule::read_location_id(const Il2CppClass* world_class, Il2CppObjectInstance& world) {
    return eft_api::read_location_id(world_class, world);
}
