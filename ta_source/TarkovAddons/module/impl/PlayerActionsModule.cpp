#include "common.h"
#include "PlayerActionsModule.h"
#include "../game_state.h"

PlayerActionsModule::PlayerActionsModule() : Module("Player Actions", Exploit, "player_actions_mod"),
    section_(conf(new MenuSectionValue("player_actions_sec"))),
    reload_speed(conf(new FloatSliderEditableValue(1.0f, fast_actions::k_min, fast_actions::k_max,
        "reload_speed_sld", "reload_speed_tip"))),
    draw_holster_speed(conf(new FloatSliderEditableValue(1.0f, fast_actions::k_min, fast_actions::k_max,
        "draw_holster_speed_sld", "draw_holster_speed_tip"))),
    med_use_speed(conf(new FloatSliderEditableValue(1.0f, fast_actions::k_min, fast_actions::k_max,
        "med_use_speed_sld", "med_use_speed_tip"))),
    jam_repair_speed(conf(new FloatSliderEditableValue(1.0f, fast_actions::k_min, fast_actions::k_max,
        "jam_repair_speed_sld", "jam_repair_speed_tip"))),
    mag_load_speed(conf(new FloatSliderEditableValue(1.0f, fast_actions::k_min, fast_actions::k_max,
        "mag_load_speed_sld", "mag_load_speed_tip"))),
    plant_speed(conf(new FloatSliderEditableValue(1.0f, fast_actions::k_min, fast_actions::k_max,
        "plant_speed_sld", "plant_speed_tip"))) {
}

void PlayerActionsModule::draw_overlay(ImDrawList* draw_list) {
    (void)draw_list;
}

void PlayerActionsModule::application_update() {
    TA_ZONE_N("PlayerActionsModule::application_update");
    // Keep hooks in sync with the UI even outside a raid, so disabling a
    // multiplier unhooks immediately instead of on the next raid.
    player_actions_hooks::sync(reload_speed->get_value(), draw_holster_speed->get_value(),
        med_use_speed->get_value(), jam_repair_speed->get_value(), mag_load_speed->get_value(),
        plant_speed->get_value());
    // The identity pointers name objects of the raid that just ended; holding them
    // past the edge is the dangling-pointer defect class the world-cache audit
    // exists for. gameworld_update re-establishes them on the next raid's first frame.
    if (!game_state::is_in_raid)
        player_actions_hooks::reset_local_identity();
}

namespace player_actions_hooks {
    void reset_local_identity() {
        g_main_player.reset();
        g_local_animator = nullptr;
        g_local_body_animator = nullptr;
    }
} // namespace player_actions_hooks

void PlayerActionsModule::gameworld_update(const Il2CppClass* game_world_class,
    Il2CppObjectInstance game_world_instance, Il2CppObjectInstance main_player) {
    TA_ZONE_N("PlayerActionsModule::gameworld_update");
    (void)game_world_class;
    (void)game_world_instance;
    player_actions_hooks::sync(reload_speed->get_value(), draw_holster_speed->get_value(),
        med_use_speed->get_value(), jam_repair_speed->get_value(), mag_load_speed->get_value(),
        plant_speed->get_value());

    // Local-player identity for the shared-setter guard (see the header comment).
    player_actions_hooks::g_main_player.attach(main_player.get_instance());
    player_actions_hooks::g_local_body_animator = main_player.get_field<Il2CppObject*>("PlayerAnimator");
    // Shared accessor: field-validated cache hit on the steady tick, managed
    // getters only when the hands identity actually changed.
    player_actions_hooks::g_local_animator =
        eft_api::hands_state::live_firearms_animator(main_player.get_instance());
}

