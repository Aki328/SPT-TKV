#pragma once
// Consolidated human-tuned magic numbers (domain-decision constants), one per
// feature area, so a future tune changes ONE number instead of re-grepping the
// tree for a bare literal. Each carries a `// source:` (where the value came
// from) and a `// why change:` (the condition under which it moves) on the
// lines above it.
//
// SCOPE: only the numbers a human tunes. IL2CPP RVAs stay in
// il2cpp/il2cpp_offsets.h, field offsets in module/game_structs.h, and the
// procured game-derived enums in module/game_enums.h -- this header holds
// decisions, not the layout of the game or the enum values.
//
// PURE: <cstdint> only. No IL2CPP, no Windows, no project headers, so this can
// be included anywhere without pulling in the IL2CPP type surface.

#include <cstdint>

namespace constants {

    // ---------------------------------------------------------------------
    // spt_trigger -- the game's own trigger-id string hash, kept byte-identical
    // to TriggersEmitter so the mod's trigger->cutscene map keys match
    // TriggerEvent.TriggerId exactly.
    namespace spt_trigger {
        // source: measured in TriggersEmitter.Subscribe / Local/ServerTriggersEmitter.Emit
        //   (build 135148982 ISIL): hash = 0x17; then per UTF-16 char c: hash = hash * 0x1F + c.
        // why change: only if BSG changes the hash in a new build.
        inline constexpr int trigger_hash_seed = 0x17;
        inline constexpr int trigger_hash_multiplier = 0x1F;

        // source: the fixed capacity of the mod's trigger->cutscene map
        //   (g_trigger_map[N]), the bounded substitute for the blocked
        //   TriggersEmitter.Subscribe(triggerId, Action<TriggerEvent>) delegate.
        // why change: if more concurrent HandlerStartCutscene triggers must be
        //   remembered before their trigger fires.
        inline constexpr int trigger_map_capacity = 32;
    } // namespace spt_trigger

    // ---------------------------------------------------------------------
    // spt_final_mission -- the Terminal final-mission director's timing, ported
    // from SPTushonka FinalMissionDirectorPatches.
    namespace spt_final_mission {
        // source: SPT FinalMissionDirectorPatches.cs -- IntroDelayFrames = 120, read from the server.
        // why change: server tune -- how many frames to wait for both bank
        //   controllers before starting the intro cutscene.
        inline constexpr int intro_delay_frames = 120;

        // source: SPT FinalMissionDirectorPatches.cs -- LagCompensation = 2f, read from the server.
        // why change: server tune -- the client/server lag compensation, in seconds.
        inline constexpr float lag_compensation_seconds = 2.0f;

        // source: the director's per-frame tick polls gate-open and evacuation at a
        //   60-frame (about 1 s) interval (g_frames % 60) in arm_when_gate_opens and
        //   evacuation.
        // why change: responsiveness vs. per-frame cost of the door-state walk and
        //   zone-membership test.
        inline constexpr int gate_poll_interval_frames = 60;
    } // namespace spt_final_mission

    // ---------------------------------------------------------------------
    // movement -- balancing and NaN-tolerance thresholds.
    namespace movement {
        // source: movement_speed_guard.h -- the RunSpeedMultiplier perk is ~1.0
        //   (neutral); 4.0 is 4x headroom and unreachable by gameplay.
        // why change: balancing / NaN tolerance -- widen only if a legitimate perk
        //   exceeds 4x (the clamp is [0, max]).
        inline constexpr float speed_multiplier_max = 4.0f;

        // source: the same 9000/10000 pair the game's EncumberDisabled installs as
        //   the overweight limits (PhysicalBase.BaseInertiaLimits x/y).
        // why change: balancing -- keep the inertia ramp unreachable in a real raid.
        inline constexpr float mule_inertia_limit_low = 9000.0f;
        inline constexpr float mule_inertia_limit_high = 10000.0f;

        // source: the fly/noclip per-frame displacement at speed 1 (units/frame).
        // why change: fly-hack speed feel.
        inline constexpr float noclip_step_per_frame = 0.012f;

        // source: MovementContext.InputMotion (0x338) is DirectApplyMotion's
        //   motion / deltaTime (units/sec). While the player is stationary the
        //   horizontal component decays to ~0; the slowest real move is still an
        //   order of magnitude above 0.01 m/s. The speed step's input gate skips
        //   the boost when horizontal magnitude is below this, so zero input lets
        //   the controller's inertia decay (the ice-slide fix) instead of
        //   re-applying residual momentum every frame.
        // why change: only if the gate wrongly boosts while standing (raise it),
        //   or fails to boost the slowest move (lower it).
        inline constexpr float speed_input_motion_threshold = 0.01f;

        // source: module/motion_nan_guard.h -- DirectApplyMotion divides the per-frame motion by
        //   deltaTime into InputMotion (velocity = motion/dt). A frame spike on
        //   debris/ladders/backing-into-a-wall can deliver a near-zero (or NaN) deltaTime, which
        //   turns finite motion into a huge/Inf/NaN velocity; the speed-hack re-applies that as a
        //   Move and lands it as the -nan(ind) transform position. This is the floor the guard
        //   clamps deltaTime to BEFORE that division. 1e-3 s (1 ms) is far below any real frame
        //   (1/240 s ~= 4.2 ms), so normal frame times are never changed.
        // why change: NaN tolerance -- never raise it to a value a real frame could hit (that would
        //   alter the speed-hack at high framerates); lower it only if a legitimate dt below 1 ms
        //   must still divide through unchanged.
        inline constexpr float motion_min_delta_time = 1e-3f;

        // source: player_speed_step's boost Move declares
        // ICharacterController.Move(Vector3, float) and passes this as the
        // deltaTime. It is the fixed timestep the step already assumes
        // (k = speed_value / 100, and the step runs in FixedUpdate): 1/50 s.
        // PlayerCharacterController.Move ignores deltaTime, but the
        // SimpleCharacterController implementation divides by it; the old
        // 1-arg call declaration left xmm2 = caller garbage instead.
        // why change: only together with the /100 normalization in
        // player_speed_step -- the two are the same fixed-timestep assumption.
        inline constexpr float speed_fixed_delta_time = 0.02f;
    } // namespace movement

    // ---------------------------------------------------------------------
    // exfil -- the exfil-eligibility re-take timing.
    namespace exfil {
        // source: eft_api.h consume_exfil_camera_edge_due -- the +2s window after the
        //   first successful FPS camera resolve before the one-shot exfil re-take.
        // why change: server/patch tune -- how long to wait for the game to populate
        //   (choose) the exfils after the camera resolves.
        inline constexpr long long camera_edge_delay_ms = 2000;
    } // namespace exfil

    // ---------------------------------------------------------------------
    // vision -- the full-screen NVG/thermal effect written directly onto the
    // camera-side effect components, so the toggle renders with no equipped
    // device and no eyecup/vignette mask.
    namespace vision {
        // ---- NightVision (BSG.CameraEffects.NightVision) -------------------
        // source: the classic phosphor-green tint. Intensity is the flat
        //   multiplier the NightVision shader applies to Color (0 = black,
        //   1 = the tint at full strength); the colour channels are a Unity
        //   Color (r,g,b,a) with alpha = 1.
        // why change: the tint this mod forces when no device supplies one.
        inline constexpr float nvg_intensity = 1.0f;
        inline constexpr float nvg_color_r = 0.0f;
        inline constexpr float nvg_color_g = 1.0f;
        inline constexpr float nvg_color_b = 0.0f;
        inline constexpr float nvg_color_a = 1.0f;


        // source: NoiseIntensity/NoiseScale drive the shader's grain pass; 0
        //   disables it, which is what a full-screen "clean tint" wants.
        // why change: re-enable grain by raising both (e.g. 0.5 and 10).
        inline constexpr float nvg_noise_intensity = 0.0f;
        inline constexpr float nvg_noise_scale = 0.0f;

        // source: the shader's circular eyecup pass is driven by the Mask
        //   texture and MaskSize; null + 0 collapses it to the full frame.
        // why change: only if a subtle vignette is wanted (raise MaskSize).
        inline constexpr float nvg_mask_size = 0.0f;

        // ---- ThermalVision (ThermalVisionUtilities / ValuesCoefs) ---------
        // source: ThermalVisionComponent.SelectablePalette (dump.cs TypeDefIndex
        //   11704): Fusion = 0, Rainbow = 1, WhiteHot = 2, BlackHot = 3.
        //   WhiteHot is the classic "hot = bright" heatmap.
        // why change: which ramp GetRampTexture() returns. The ramp textures
        //   themselves are already populated on the component at Init, so only
        //   the selection is written here.
        inline constexpr int thermal_ramp_palette = 2; // WhiteHot

        // source: the game's own class defaults, measured in 49322 ISIL --
        //   ValuesCoefs.ctor: MainTexColorCoef 0.2, MinimumTemperatureValue
        //   0.25 (RampShift untouched, 0); ThermalVisionUtilities.ctor:
        //   DepthFade 0.03. The previous "neutral" 1.0/0.0/1.0 triple sat
        //   far outside these: 5x coefficient + minimum temperature at 0
        //   saturates the ramp and DepthFade 1.0 blends the whole frame to
        //   white. Per-device template assets (ThermalVisionTemplate) carry
        //   their own values over these defaults when a real device is
        //   equipped; the vision-real observer logs the live activeState so
        //   a specific device's values can replace these if needed.
        // why change: heatmap look/feel -- DepthFade blends the heatmap out
        //   with scene depth, MainTexColorCoef scales ramp brightness, and
        //   MinimumTemperatureValue/RampShift re-map the temperature range.
        inline constexpr float thermal_depth_fade = 0.03f;
        inline constexpr float thermal_main_tex_color_coef = 0.2f;
        inline constexpr float thermal_minimum_temperature = 0.25f;
        inline constexpr float thermal_ramp_shift = 0.0f;

        // ---- TextureMask overlay (the eyecup circle) ----------------------
        // source: TextureMask MonoBehaviour (dump.cs TypeDefIndex 4854) --
        //   Size = 0 with Stretch = false collapses the eyecup circle to the
        //   full frame, so the overlay draws nothing.
        // why change: never for a "full-screen effect" toggle; raise Size only
        //   if a specific eyecup vignette is wanted.
        inline constexpr float mask_size_fullscreen = 0.0f;
        inline constexpr bool mask_stretch_fullscreen = false;
    } // namespace vision

    // ---------------------------------------------------------------------
    // offline_force -- the offline-raid forcing values written to RaidSettings.
    namespace offline_force {
        // source: SPTushonka ForceRaidModeToLocalPatch -- raidSettings.RaidMode = ERaidMode.Local.
        // why change: only if BSG renumbers ERaidMode (Online = 0, Local = 1 today).
        inline constexpr int raid_mode_local = 1;

        // source: SPTushonka ForceRaidModeToLocalPatch -- raidSettings.IsPveOffline = true
        //   (instantiate the raid as a local / offline world).
        // why change: only if the offline-forcing semantics change (always true today).
        inline constexpr bool is_pve_offline = true;
    } // namespace offline_force

    // ---------------------------------------------------------------------
    // bots -- the Bot Behavior card's defaults, i.e. the "no override" baseline.
    //
    // The live BotGlobalsCoreSettings instance is deserialized once per raid from
    // the SPT server's bot-core JSON. The card starts every control at that
    // server value, and a control left at its default is a no-op (the live field
    // already holds it). Each default is that JSON value verbatim; the override
    // compares get_value() against it, so it must match the server exactly.
    namespace bots {
        // source: tools/_meta_rev/spt-server/project/assets/database/bots/core.json
        //   (IBotCore). Field names are the dump.cs BotGlobalsCoreSettings fields;
        //   LOOK_TIMES_TO_KILL in the JSON is LOOK_TIMES_TO_KILL_PLAYER on the
        //   client, and TOTAL_TIME_KILL has no client field at all (boss-only).
        // why change: server bot-difficulty balance -- only if the server core.json
        //   default moves, so the card's baseline and the server stay in agreement.

        // Lethality / Aim
        inline constexpr int gunshot_spread_default = 280;
        inline constexpr int gunshot_spread_silence_default = 60;
        inline constexpr float shotgun_power_default = 30.0f;
        inline constexpr float rifle_power_default = 60.0f;
        inline constexpr float pistol_power_default = 20.0f;
        inline constexpr float smg_power_default = 45.0f;
        inline constexpr float snipe_power_default = 55.0f;
        inline constexpr float moving_aim_coef_default = 0.23f;
        inline constexpr float delta_supress_distance_default = 5.0f;
        inline constexpr bool can_shoot_to_head_default = true;

        // Detection / Aggression
        inline constexpr int savage_kill_dist_default = 90;
        inline constexpr float max_danger_care_dist_default = 230.0f;
        inline constexpr float dead_agr_dist_default = 60.0f;
        inline constexpr int min_max_person_search_default = 2;
        inline constexpr float percent_person_search_default = 0.3f;
        inline constexpr int look_times_to_kill_player_default = 4;
        inline constexpr int max_warns_before_kill_default = 4;
        inline constexpr float care_enemy_only_time_default = 30.0f;

        // Movement
        inline constexpr float move_speed_coef_max_default = 2.1f;
        inline constexpr float move_coef_default = 1.2f;
        inline constexpr float stay_coef_default = 1.0f;
        inline constexpr float sit_coef_default = 0.8f;
        inline constexpr float lay_coef_default = 0.8f;
        inline constexpr float prone_pose_default = 0.7f;
        inline constexpr float min_dist_to_run_while_attack_moving_default = 7.5f;
        inline constexpr float min_dist_to_stop_run_default = 23.5f;

        // Hearing
        inline constexpr float sound_door_breach_meters_default = 35.0f;
        inline constexpr float sound_door_open_meters_default = 10.0f;
        inline constexpr float step_noise_delta_default = 1.0f;
        inline constexpr float jump_noise_delta_default = 1.0f;
        inline constexpr float vertical_dist_to_ignore_sound_default = 116.0f;

        // Spawning / Count
        inline constexpr int local_bots_count_default = 100;
        inline constexpr float wave_coef_low_default = 1.0f;
        inline constexpr float wave_coef_mid_default = 1.0f;
        inline constexpr float wave_coef_high_default = 1.0f;
        inline constexpr float wave_coef_horde_default = 2.0f;
        inline constexpr bool scav_groups_together_default = true;
    } // namespace bots

    // ---------------------------------------------------------------------
    // weather -- the in-raid weather override's enum -> live-state mapping.
    //
    // The card writes the game's own in-raid IWeatherDebug object
    // (WeatherController.Instance -> get_WeatherDebug), the same state the
    // game's weather debug overlay drives. Each control's index 0 is "keep"
    // (write nothing). The float targets and their ranges are the fields the
    // game's WeatherControllerRs.ControlComponents / ControlRain /
    // ControlScattering / ControlWind read while the debug override is Enabled.
    namespace weather {
        // CloudDensity (WeatherDebug._cloudDensity, Range(-1,1)). Values are the
        // game's own CloudinessTypeExtensions.ToValue (dump.cs TypeDefIndex
        // 10045): Clear=-1, PartlyCloudy=-0.5, Cloudy=-0.3, Thundercloud=1.
        // why change: which cloud cover each card option forces.
        inline constexpr float cloudiness_clear = -1.0f;
        inline constexpr float cloudiness_partly = -0.5f;
        inline constexpr float cloudiness_cloudy = -0.3f;
        inline constexpr float cloudiness_thunder = 1.0f;

        // Rain (WeatherDebug._rain, Range(0,1)). Normalized from ERainType
        // (NoRain/Drizzling/Rain/Heavy/Shower, dump.cs TypeDefIndex 10048); the
        // WeatherDebug field is 0..1, not RainTypeExtensions.ToValue's int.
        // why change: rain strength feel.
        inline constexpr float rain_none = 0.0f;
        inline constexpr float rain_light = 0.3f;
        inline constexpr float rain_medium = 0.6f;
        inline constexpr float rain_heavy = 1.0f;

        // Fog (WeatherDebug._fog). FogTypeExtensions.ToValue (dump.cs TypeDefIndex
        // 10051): NoFog=0.004, Faint=0.015, Fog=0.035, Heavy=0.075.
        // why change: fog density feel.
        inline constexpr float fog_none = 0.004f;
        inline constexpr float fog_light = 0.015f;
        inline constexpr float fog_medium = 0.035f;
        inline constexpr float fog_heavy = 0.075f;

        // WindMagnitude (WeatherDebug._windMagnitude, Range(0,1)). Normalized from
        // EWindSpeed (Light/Moderate/Strong/VeryStrong/Hurricane, dump.cs
        // TypeDefIndex 10046); the card offers Calm/Light/Medium/Strong.
        // why change: wind strength feel.
        inline constexpr float wind_calm = 0.2f;
        inline constexpr float wind_light = 0.4f;
        inline constexpr float wind_medium = 0.7f;
        inline constexpr float wind_strong = 1.0f;
    } // namespace weather

} // namespace constants
