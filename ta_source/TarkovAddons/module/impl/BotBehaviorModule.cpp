#include "common.h"
#include "BotBehaviorModule.h"

#include "../constants.h"
#include "../game_state.h"
#include "../../il2cpp/il2utils.h"
#include "../../il2cpp/exports.h"
#include "../../util/i18n.h"
#include "../../util/tracy_bridge.h"
#include <imgui.h>

// The "Bot Behavior" override.
//
// RESOLUTION. The live BotGlobalsCoreSettings instance is the static field
// BotInternalSettingsController.Core (dump.cs TypeDefIndex 1621, field @0x38).
// It is a STATIC class, not a singleton: BotSettingsController (1628) holds
// BotLocationModifier / _CurvSettings / SettingsExample, none of which is the
// core settings object. So the resolve path is
//
//   Assembly-CSharp.dll -> BotInternalSettingsController -> static field "Core"
//   -> read the static slot -> validate the instance is a plausible managed
//   pointer with a plausible klass.
//
// Every step is observe-only: resolve_class / il2cpp_class_get_field_from_name /
// il2cpp_class_static_fields all gate on the class being `initialized` and never
// force Class::Init, so a not-yet-ready class fails closed (null) and is retried
// next frame. The resolved instance is cached per world (core_cache_ + core_epoch_)
// behind a weak GC link, and the cache is cleared by the world_reset registry on
// every world/raid boundary.
//
// OVERRIDE. For each field, write the control's value only when it differs from
// the server default. A value left at its default is a no-op (the live field
// already holds that value), and the master checkbox gates the whole card so a
// disabled card leaves every field untouched. Each write is an isolated
// __try/__except raw store (AGENTS.md: __try is illegal in a frame with
// destructible objects, so the store lives in try_set_field below), and the
// field is resolved by name so a future build that moves it is handled.
namespace {
    Il2CppObject* resolve_core_instance() {
        const Il2CppImage* img = il2utils::resolve_image("Assembly-CSharp.dll");
        const Il2CppClass* cls = img
            ? il2utils::resolve_class(img, "", "BotInternalSettingsController")
            : nullptr;
        if (!cls) return nullptr;

        FieldInfo* core_field = il2cpp::il2cpp_class_get_field_from_name(
            const_cast<Il2CppClass*>(cls), "Core");
        if (!core_field) return nullptr;

        void* sf = il2cpp::il2cpp_class_static_fields(const_cast<Il2CppClass*>(cls));
        if (!sf) return nullptr;

        Il2CppObject* core = nullptr;
        std::memcpy(&core, static_cast<const char*>(sf) + core_field->offset, sizeof(void*));
        if (!il2utils::is_plausible_managed_pointer(core)
            || !il2utils::is_plausible_managed_pointer(core->klass))
            return nullptr;
        return core;
    }

    // __try-isolated value-type field store. Resolves the field observe-only,
    // then delegates the store to il2utils::try_write_field, the shared
    // hardened gate (klass-compare liveness + instance_size bounds + __try) so a
    // raced unmap / GC-recycle degrades to a false return instead of an AV.
    template <typename T>
    bool try_set_field(Il2CppObject* inst, const char* name, T value) {
        if (!il2utils::is_plausible_managed_pointer(inst)
            || !il2utils::is_plausible_managed_pointer(inst->klass))
            return false;
        const FieldInfo* field = il2utils::resolve_field(inst->klass, name);
        if (!field) return false;
        return il2utils::try_write_field(inst, field, value);
    }

    void write_int(Il2CppObject* core, IntSliderEditableValue* c, const int def, const char* field) {
        if (c->get_value() != def) try_set_field(core, field, c->get_value());
    }
    void write_float(Il2CppObject* core, FloatSliderEditableValue* c, const float def, const char* field) {
        if (c->get_value() != def) try_set_field(core, field, c->get_value());
    }
    void write_bool(Il2CppObject* core, CheckboxValue* c, const bool def, const char* field) {
        if (c->get_value() != def) try_set_field(core, field, c->get_value());
    }

    void group_header(const char* key) {
        ImGui::SeparatorText(i18n::tr(key).c_str());
    }

    BotBehaviorModule* g_bot_behavior_instance = nullptr;
} // namespace

BotBehaviorModule::BotBehaviorModule()
    : Module("Bot Behavior", BotSpawner, "bot_behavior_sec"),
      core_cache_(resolve_core_instance),
      bot_behavior_enabled(conf(new CheckboxValue(false, "bot_behavior_enabled_cb"))),
      // --- Lethality / Aim ---
      gunshot_spread(conf(new IntSliderEditableValue(constants::bots::gunshot_spread_default, 0, 1000, "bot_behavior_GUNSHOT_SPREAD"))),
      gunshot_spread_silence(conf(new IntSliderEditableValue(constants::bots::gunshot_spread_silence_default, 0, 1000, "bot_behavior_GUNSHOT_SPREAD_SILENCE"))),
      shotgun_power(conf(new FloatSliderEditableValue(constants::bots::shotgun_power_default, 0.f, 200.f, "bot_behavior_SHOTGUN_POWER"))),
      rifle_power(conf(new FloatSliderEditableValue(constants::bots::rifle_power_default, 0.f, 200.f, "bot_behavior_RIFLE_POWER"))),
      pistol_power(conf(new FloatSliderEditableValue(constants::bots::pistol_power_default, 0.f, 200.f, "bot_behavior_PISTOL_POWER"))),
      smg_power(conf(new FloatSliderEditableValue(constants::bots::smg_power_default, 0.f, 200.f, "bot_behavior_SMG_POWER"))),
      snipe_power(conf(new FloatSliderEditableValue(constants::bots::snipe_power_default, 0.f, 200.f, "bot_behavior_SNIPE_POWER"))),
      moving_aim_coef(conf(new FloatSliderEditableValue(constants::bots::moving_aim_coef_default, 0.f, 2.f, "bot_behavior_MOVING_AIM_COEF"))),
      delta_supress_distance(conf(new FloatSliderEditableValue(constants::bots::delta_supress_distance_default, 0.f, 50.f, "bot_behavior_DELTA_SUPRESS_DISTANCE"))),
      can_shoot_to_head(conf(new CheckboxValue(constants::bots::can_shoot_to_head_default, "bot_behavior_CAN_SHOOT_TO_HEAD"))),
      // --- Detection / Aggression ---
      savage_kill_dist(conf(new IntSliderEditableValue(constants::bots::savage_kill_dist_default, 0, 500, "bot_behavior_SAVAGE_KILL_DIST"))),
      max_danger_care_dist(conf(new FloatSliderEditableValue(constants::bots::max_danger_care_dist_default, 0.f, 1000.f, "bot_behavior_MAX_DANGER_CARE_DIST"))),
      dead_agr_dist(conf(new FloatSliderEditableValue(constants::bots::dead_agr_dist_default, 0.f, 500.f, "bot_behavior_DEAD_AGR_DIST"))),
      min_max_person_search(conf(new IntSliderEditableValue(constants::bots::min_max_person_search_default, 0, 20, "bot_behavior_MIN_MAX_PERSON_SEARCH"))),
      percent_person_search(conf(new FloatSliderEditableValue(constants::bots::percent_person_search_default, 0.f, 1.f, "bot_behavior_PERCENT_PERSON_SEARCH"))),
      look_times_to_kill_player(conf(new IntSliderEditableValue(constants::bots::look_times_to_kill_player_default, 0, 20, "bot_behavior_LOOK_TIMES_TO_KILL_PLAYER"))),
      max_warns_before_kill(conf(new IntSliderEditableValue(constants::bots::max_warns_before_kill_default, 0, 20, "bot_behavior_MAX_WARNS_BEFORE_KILL"))),
      care_enemy_only_time(conf(new FloatSliderEditableValue(constants::bots::care_enemy_only_time_default, 0.f, 300.f, "bot_behavior_CARE_ENEMY_ONLY_TIME"))),
      // --- Movement ---
      move_speed_coef_max(conf(new FloatSliderEditableValue(constants::bots::move_speed_coef_max_default, 0.f, 10.f, "bot_behavior_MOVE_SPEED_COEF_MAX"))),
      move_coef(conf(new FloatSliderEditableValue(constants::bots::move_coef_default, 0.f, 5.f, "bot_behavior_MOVE_COEF"))),
      stay_coef(conf(new FloatSliderEditableValue(constants::bots::stay_coef_default, 0.f, 5.f, "bot_behavior_STAY_COEF"))),
      sit_coef(conf(new FloatSliderEditableValue(constants::bots::sit_coef_default, 0.f, 5.f, "bot_behavior_SIT_COEF"))),
      lay_coef(conf(new FloatSliderEditableValue(constants::bots::lay_coef_default, 0.f, 5.f, "bot_behavior_LAY_COEF"))),
      prone_pose(conf(new FloatSliderEditableValue(constants::bots::prone_pose_default, 0.f, 2.f, "bot_behavior_PRONE_POSE"))),
      min_dist_to_run_while_attack_moving(conf(new FloatSliderEditableValue(constants::bots::min_dist_to_run_while_attack_moving_default, 0.f, 100.f, "bot_behavior_MIN_DIST_TO_RUN_WHILE_ATTACK_MOVING"))),
      min_dist_to_stop_run(conf(new FloatSliderEditableValue(constants::bots::min_dist_to_stop_run_default, 0.f, 100.f, "bot_behavior_MIN_DIST_TO_STOP_RUN"))),
      // --- Hearing ---
      sound_door_breach_meters(conf(new FloatSliderEditableValue(constants::bots::sound_door_breach_meters_default, 0.f, 200.f, "bot_behavior_SOUND_DOOR_BREACH_METERS"))),
      sound_door_open_meters(conf(new FloatSliderEditableValue(constants::bots::sound_door_open_meters_default, 0.f, 200.f, "bot_behavior_SOUND_DOOR_OPEN_METERS"))),
      step_noise_delta(conf(new FloatSliderEditableValue(constants::bots::step_noise_delta_default, 0.f, 10.f, "bot_behavior_STEP_NOISE_DELTA"))),
      jump_noise_delta(conf(new FloatSliderEditableValue(constants::bots::jump_noise_delta_default, 0.f, 10.f, "bot_behavior_JUMP_NOISE_DELTA"))),
      vertical_dist_to_ignore_sound(conf(new FloatSliderEditableValue(constants::bots::vertical_dist_to_ignore_sound_default, 0.f, 500.f, "bot_behavior_VERTICAL_DIST_TO_IGNORE_SOUND"))),
      // --- Spawning / Count ---
      local_bots_count(conf(new IntSliderEditableValue(constants::bots::local_bots_count_default, 0, 500, "bot_behavior_LOCAL_BOTS_COUNT"))),
      wave_coef_low(conf(new FloatSliderEditableValue(constants::bots::wave_coef_low_default, 0.f, 5.f, "bot_behavior_WAVE_COEF_LOW"))),
      wave_coef_mid(conf(new FloatSliderEditableValue(constants::bots::wave_coef_mid_default, 0.f, 5.f, "bot_behavior_WAVE_COEF_MID"))),
      wave_coef_high(conf(new FloatSliderEditableValue(constants::bots::wave_coef_high_default, 0.f, 5.f, "bot_behavior_WAVE_COEF_HIGH"))),
      wave_coef_horde(conf(new FloatSliderEditableValue(constants::bots::wave_coef_horde_default, 0.f, 5.f, "bot_behavior_WAVE_COEF_HORDE"))),
      scav_groups_together(conf(new CheckboxValue(constants::bots::scav_groups_together_default, "bot_behavior_SCAV_GROUPS_TOGETHER"))) {
    // The card draws every control by hand (group headers + controls), so keep
    // the framework's automatic value list empty. Config round-trip still sees
    // them: hiding only affects the menu, not ConfigModule's save/load.
    ConfigValue* values[] = {
        bot_behavior_enabled,
        gunshot_spread, gunshot_spread_silence, shotgun_power, rifle_power,
        pistol_power, smg_power, snipe_power, moving_aim_coef,
        delta_supress_distance, can_shoot_to_head,
        savage_kill_dist, max_danger_care_dist, dead_agr_dist,
        min_max_person_search, percent_person_search, look_times_to_kill_player,
        max_warns_before_kill, care_enemy_only_time,
        move_speed_coef_max, move_coef, stay_coef, sit_coef, lay_coef,
        prone_pose, min_dist_to_run_while_attack_moving, min_dist_to_stop_run,
        sound_door_breach_meters, sound_door_open_meters, step_noise_delta,
        jump_noise_delta, vertical_dist_to_ignore_sound,
        local_bots_count, wave_coef_low, wave_coef_mid, wave_coef_high,
        wave_coef_horde, scav_groups_together,
    };
    for (ConfigValue* value : values)
        value->set_hidden_in_owner_menu(true);
}

void BotBehaviorModule::world_reset_thunk() noexcept {
    if (g_bot_behavior_instance)
        g_bot_behavior_instance->clear_core_cache();
}

void BotBehaviorModule::init() {
    g_bot_behavior_instance = this;
    // The per-world Core instance cache is cleared uniformly at every world
    // boundary (raid start, raid end, transit) instead of relying only on the
    // epoch pull in current_core_instance().
    game_state::register_world_reset(&BotBehaviorModule::world_reset_thunk,
        "BotBehaviorModule::clear_core_cache");
}

void BotBehaviorModule::clear_core_cache() {
    core_cache_.reset();
    core_epoch_ = 0;
    applied_ = applied_snapshot{};
}

Il2CppObject* BotBehaviorModule::current_core_instance() {
    const unsigned long long epoch = game_state::game_world_identity();
    if (core_epoch_ != epoch) {
        core_epoch_ = epoch;
        core_cache_.reset();
    }
    // get_or_resolve() returns the weakly-linked instance, or re-resolves (and
    // re-links) it when the GC collected it -- never a stale recycled pointer.
    return core_cache_.get_or_resolve();
}

void BotBehaviorModule::gameworld_update(const Il2CppClass*, Il2CppObjectInstance,
    Il2CppObjectInstance) {
    TA_ZONE_N("bot_behavior::gameworld_update");
    if (!bot_behavior_enabled->get_value()) return;

    Il2CppObject* core = current_core_instance();
    if (!core) return;

    // Edge latch: apply only when (Core, epoch, config values) changed since
    // the last apply. Polling the configs' own scalars is the cheap half;
    // the 37 field resolves+writes below run on the edge only.
    applied_snapshot wanted;
    wanted.core = core;
    wanted.epoch = core_epoch_;
    wanted.ints = {
        gunshot_spread->get_value(), gunshot_spread_silence->get_value(),
        savage_kill_dist->get_value(), min_max_person_search->get_value(),
        look_times_to_kill_player->get_value(), max_warns_before_kill->get_value(),
        local_bots_count->get_value(),
    };
    wanted.floats = {
        shotgun_power->get_value(), rifle_power->get_value(), pistol_power->get_value(),
        smg_power->get_value(), snipe_power->get_value(), moving_aim_coef->get_value(),
        delta_supress_distance->get_value(), max_danger_care_dist->get_value(),
        dead_agr_dist->get_value(), percent_person_search->get_value(),
        care_enemy_only_time->get_value(), move_speed_coef_max->get_value(),
        move_coef->get_value(), stay_coef->get_value(), sit_coef->get_value(),
        lay_coef->get_value(), prone_pose->get_value(),
        min_dist_to_run_while_attack_moving->get_value(), min_dist_to_stop_run->get_value(),
        sound_door_breach_meters->get_value(), sound_door_open_meters->get_value(),
        step_noise_delta->get_value(), jump_noise_delta->get_value(),
        vertical_dist_to_ignore_sound->get_value(), wave_coef_low->get_value(),
        wave_coef_mid->get_value(), wave_coef_high->get_value(), wave_coef_horde->get_value(),
    };
    wanted.bools = {
        can_shoot_to_head->get_value(), scav_groups_together->get_value(),
    };
    if (applied_.valid && wanted.core == applied_.core && wanted.epoch == applied_.epoch &&
        wanted.ints == applied_.ints && wanted.floats == applied_.floats &&
        wanted.bools == applied_.bools)
        return;

    // --- Lethality / Aim ---
    write_int(core, gunshot_spread, constants::bots::gunshot_spread_default, "GUNSHOT_SPREAD");
    write_int(core, gunshot_spread_silence, constants::bots::gunshot_spread_silence_default, "GUNSHOT_SPREAD_SILENCE");
    write_float(core, shotgun_power, constants::bots::shotgun_power_default, "SHOTGUN_POWER");
    write_float(core, rifle_power, constants::bots::rifle_power_default, "RIFLE_POWER");
    write_float(core, pistol_power, constants::bots::pistol_power_default, "PISTOL_POWER");
    write_float(core, smg_power, constants::bots::smg_power_default, "SMG_POWER");
    write_float(core, snipe_power, constants::bots::snipe_power_default, "SNIPE_POWER");
    write_float(core, moving_aim_coef, constants::bots::moving_aim_coef_default, "MOVING_AIM_COEF");
    write_float(core, delta_supress_distance, constants::bots::delta_supress_distance_default, "DELTA_SUPRESS_DISTANCE");
    write_bool(core, can_shoot_to_head, constants::bots::can_shoot_to_head_default, "CAN_SHOOT_TO_HEAD");

    // --- Detection / Aggression ---
    write_int(core, savage_kill_dist, constants::bots::savage_kill_dist_default, "SAVAGE_KILL_DIST");
    write_float(core, max_danger_care_dist, constants::bots::max_danger_care_dist_default, "MAX_DANGER_CARE_DIST");
    write_float(core, dead_agr_dist, constants::bots::dead_agr_dist_default, "DEAD_AGR_DIST");
    write_int(core, min_max_person_search, constants::bots::min_max_person_search_default, "MIN_MAX_PERSON_SEARCH");
    write_float(core, percent_person_search, constants::bots::percent_person_search_default, "PERCENT_PERSON_SEARCH");
    write_int(core, look_times_to_kill_player, constants::bots::look_times_to_kill_player_default, "LOOK_TIMES_TO_KILL_PLAYER");
    write_int(core, max_warns_before_kill, constants::bots::max_warns_before_kill_default, "MAX_WARNS_BEFORE_KILL");
    write_float(core, care_enemy_only_time, constants::bots::care_enemy_only_time_default, "CARE_ENEMY_ONLY_TIME");

    // --- Movement ---
    write_float(core, move_speed_coef_max, constants::bots::move_speed_coef_max_default, "MOVE_SPEED_COEF_MAX");
    write_float(core, move_coef, constants::bots::move_coef_default, "MOVE_COEF");
    write_float(core, stay_coef, constants::bots::stay_coef_default, "STAY_COEF");
    write_float(core, sit_coef, constants::bots::sit_coef_default, "SIT_COEF");
    write_float(core, lay_coef, constants::bots::lay_coef_default, "LAY_COEF");
    write_float(core, prone_pose, constants::bots::prone_pose_default, "PRONE_POSE");
    write_float(core, min_dist_to_run_while_attack_moving, constants::bots::min_dist_to_run_while_attack_moving_default, "MIN_DIST_TO_RUN_WHILE_ATTACK_MOVING");
    write_float(core, min_dist_to_stop_run, constants::bots::min_dist_to_stop_run_default, "MIN_DIST_TO_STOP_RUN");

    // --- Hearing ---
    write_float(core, sound_door_breach_meters, constants::bots::sound_door_breach_meters_default, "SOUND_DOOR_BREACH_METERS");
    write_float(core, sound_door_open_meters, constants::bots::sound_door_open_meters_default, "SOUND_DOOR_OPEN_METERS");
    write_float(core, step_noise_delta, constants::bots::step_noise_delta_default, "STEP_NOISE_DELTA");
    write_float(core, jump_noise_delta, constants::bots::jump_noise_delta_default, "JUMP_NOISE_DELTA");
    write_float(core, vertical_dist_to_ignore_sound, constants::bots::vertical_dist_to_ignore_sound_default, "VERTICAL_DIST_TO_IGNORE_SOUND");

    // --- Spawning / Count ---
    write_int(core, local_bots_count, constants::bots::local_bots_count_default, "LOCAL_BOTS_COUNT");
    write_float(core, wave_coef_low, constants::bots::wave_coef_low_default, "WAVE_COEF_LOW");
    write_float(core, wave_coef_mid, constants::bots::wave_coef_mid_default, "WAVE_COEF_MID");
    write_float(core, wave_coef_high, constants::bots::wave_coef_high_default, "WAVE_COEF_HIGH");
    write_float(core, wave_coef_horde, constants::bots::wave_coef_horde_default, "WAVE_COEF_HORDE");
    write_bool(core, scav_groups_together, constants::bots::scav_groups_together_default, "SCAV_GROUPS_TOGETHER");

    wanted.valid = true;
    applied_ = wanted;
}

void BotBehaviorModule::draw_menu_extra() {
    bot_behavior_enabled->draw();

    group_header("bot_behavior_sec_aim");
    gunshot_spread->draw();
    gunshot_spread_silence->draw();
    shotgun_power->draw();
    rifle_power->draw();
    pistol_power->draw();
    smg_power->draw();
    snipe_power->draw();
    moving_aim_coef->draw();
    delta_supress_distance->draw();
    can_shoot_to_head->draw();

    group_header("bot_behavior_sec_detect");
    savage_kill_dist->draw();
    max_danger_care_dist->draw();
    dead_agr_dist->draw();
    min_max_person_search->draw();
    percent_person_search->draw();
    look_times_to_kill_player->draw();
    max_warns_before_kill->draw();
    care_enemy_only_time->draw();

    group_header("bot_behavior_sec_move");
    move_speed_coef_max->draw();
    move_coef->draw();
    stay_coef->draw();
    sit_coef->draw();
    lay_coef->draw();
    prone_pose->draw();
    min_dist_to_run_while_attack_moving->draw();
    min_dist_to_stop_run->draw();

    group_header("bot_behavior_sec_hear");
    sound_door_breach_meters->draw();
    sound_door_open_meters->draw();
    step_noise_delta->draw();
    jump_noise_delta->draw();
    vertical_dist_to_ignore_sound->draw();

    group_header("bot_behavior_sec_spawn");
    local_bots_count->draw();
    wave_coef_low->draw();
    wave_coef_mid->draw();
    wave_coef_high->draw();
    wave_coef_horde->draw();
    scav_groups_together->draw();
}
