#pragma once

#include <array>

#include "../../config/CheckboxValue.h"
#include "../../config/FloatSliderEditableValue.h"
#include "../../config/IntSliderEditableValue.h"
#include "../Module.h"
#include "../weak_object_cache.h"

// "Bot Behavior" card: writes the user's overrides onto the live
// BotGlobalsCoreSettings instance the game deserialized from the SPT server's
// bot-core JSON. Every control starts at the server default; a control left at
// its default writes nothing (the live field already holds that value), and the
// master checkbox gates the whole card so a disabled card leaves every field
// untouched. See the block comment at the top of BotBehaviorModule.cpp for the
// static-class -> instance resolution and why it is
// BotInternalSettingsController.Core (not BotSettingsController).
class BotBehaviorModule final : public Module
{
  public:
    BotBehaviorModule();

    void init() override;
    void gameworld_update(const Il2CppClass*, Il2CppObjectInstance, Il2CppObjectInstance) override;
    void draw_menu_extra() override;

    // The card's only per-frame work is writing the overrides, so the module is
    // active exactly while the card is enabled. The menu draws the card through
    // apply_all (not apply), so returning false here never hides the controls.
    [[nodiscard]] bool is_active() const override { return bot_behavior_enabled->get_value(); }

  private:
    // Resolve the live BotGlobalsCoreSettings instance (observe-only) and cache
    // it for the current world. Returns the cached instance, or nullptr while it
    // is not yet available.
    Il2CppObject* current_core_instance();

    // Cleared by the world_reset registry on every world/raid boundary, and by
    // current_core_instance() when the cached pointer stops being plausible.
    void clear_core_cache();

    static void world_reset_thunk() noexcept;

    // Per-world resolution cache: the BotGlobalsCoreSettings instance and the
    // world epoch it was resolved for. Cleared on world_epoch change and on the
    // world_reset registry. The object is held through a weak GC link so a
    // collected (recycled) instance is re-resolved instead of written through.
    eft_api::weak_object_cache<Il2CppObject* (*)()> core_cache_;
    unsigned long long core_epoch_ = 0;

    // Edge latch: the last applied (Core, epoch, config values). The game
    // has no per-frame writer to these fields (ISIL: ctor/Create write them,
    // Update derives only SQRT fields), so the tick applies only when the
    // latch differs instead of resolving 37 field names every frame. The
    // arrays mirror the config members below by type (7 int, 28 float,
    // 2 bool); values are the configs' own stored scalars, exact-compared.
    struct applied_snapshot {
        Il2CppObject* core = nullptr;
        unsigned long long epoch = 0;
        std::array<int, 7> ints{};
        std::array<float, 28> floats{};
        std::array<bool, 2> bools{};
        bool valid = false;
    };
    applied_snapshot applied_;

    CheckboxValue* bot_behavior_enabled;

    // --- Lethality / Aim ---
    IntSliderEditableValue* gunshot_spread;
    IntSliderEditableValue* gunshot_spread_silence;
    FloatSliderEditableValue* shotgun_power;
    FloatSliderEditableValue* rifle_power;
    FloatSliderEditableValue* pistol_power;
    FloatSliderEditableValue* smg_power;
    FloatSliderEditableValue* snipe_power;
    FloatSliderEditableValue* moving_aim_coef;
    FloatSliderEditableValue* delta_supress_distance;
    CheckboxValue* can_shoot_to_head;

    // --- Detection / Aggression ---
    IntSliderEditableValue* savage_kill_dist;
    FloatSliderEditableValue* max_danger_care_dist;
    FloatSliderEditableValue* dead_agr_dist;
    IntSliderEditableValue* min_max_person_search;
    FloatSliderEditableValue* percent_person_search;
    IntSliderEditableValue* look_times_to_kill_player;
    IntSliderEditableValue* max_warns_before_kill;
    FloatSliderEditableValue* care_enemy_only_time;

    // --- Movement ---
    FloatSliderEditableValue* move_speed_coef_max;
    FloatSliderEditableValue* move_coef;
    FloatSliderEditableValue* stay_coef;
    FloatSliderEditableValue* sit_coef;
    FloatSliderEditableValue* lay_coef;
    FloatSliderEditableValue* prone_pose;
    FloatSliderEditableValue* min_dist_to_run_while_attack_moving;
    FloatSliderEditableValue* min_dist_to_stop_run;

    // --- Hearing ---
    FloatSliderEditableValue* sound_door_breach_meters;
    FloatSliderEditableValue* sound_door_open_meters;
    FloatSliderEditableValue* step_noise_delta;
    FloatSliderEditableValue* jump_noise_delta;
    FloatSliderEditableValue* vertical_dist_to_ignore_sound;

    // --- Spawning / Count ---
    IntSliderEditableValue* local_bots_count;
    FloatSliderEditableValue* wave_coef_low;
    FloatSliderEditableValue* wave_coef_mid;
    FloatSliderEditableValue* wave_coef_high;
    FloatSliderEditableValue* wave_coef_horde;
    CheckboxValue* scav_groups_together;
};
