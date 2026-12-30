#pragma once
#include <Windows.h>

#include "../eft_api.h"
#include "../game_enums.h"
#include "../constants.h"
#include "../eft_camera.h"
#include "../game_state.h"
#include "../game_structs.h"
#include "../Module.h"
#include "../ModuleCategory.h"
#include "../../config/CheckboxValue.h"
#include "../../config/FloatSliderEditableValue.h"
#include "../../config/MenuSectionValue.h"
#include "../../config/ActionRowValue.h"
#include "../../config/IntSliderEditableValue.h"
#include "../../config/SelectValue.h"
#include "../../config/ColorpickerValue.h"
#include "../../il2cpp/Il2CppObjectInstance.h"
#include "../../il2cpp/exports.h"
#include "../../il2cpp/il2utils.h"
#include "../../il2cpp/unity.h"
#include "../../util/logger.h"
#include "../../util/debug_gate.h"
#include "../../util/utils.h"
#include "../../gui/menu/menu.h"
#include <cmath>
#include <format>
// For std::size, used by the static_asserts that tie the *_KEYS / *_API pairs
// together below. This header reaches five translation units, one of them via
// ModuleManager.h, and std::size is declared in <iterator> -- relying on it
// arriving transitively through <format> or <vector> is how a header that
// compiles in one TU stops compiling in another.
#include <iterator>
#include "../always_on.h"
#include "../survival_clamp.h"

inline bool do_speed;
inline int speed_value;

// The noclip fly path dereferences this every frame (noclip_tick), so it is a
// weak_object_handle: the GC's "collected?" answer replaces the null check, which
// a recycled player address passes.
inline il2cpp::weak_object_handle fly_main_player;

inline const FieldInfo* g_fi_freefall_time = nullptr;
inline const FieldInfo* g_fi_is_grounded = nullptr;

inline bool should_survive;

// "Permanent mule stimulant": neutralises the overweight penalty and optionally
// scales jump lift.
//
// There is no M.U.L.E. method in the build to call: stimulants are data-driven
// (StimulatorBuffSettings) and EStimulatorBuffType.WeightLimit only selects which
// number a buff touches. The game's own no-overweight primitive is
// PhysicalBase.EncumberDisabled:
// set_EncumberDisabled writes the flag, re-runs UpdateWeightLimits -- which with
// the flag set installs 9000/10000 as all four overweight limits -- then re-runs
// OnWeightUpdated virtually, which recomputes Overweight/WalkSpeedLimit/Inertia
// and raises WeightRelatedValuesUpdated for MovementContext to rebuild from.
//
// That leaves ONE ramp alive, and it is the one the player feels: the disabled
// branch of UpdateWeightLimits returns before it writes BaseInertiaLimits
// (PhysicalBase+0xB4), so those limits keep their last skill-derived value, and
// OnWeightUpdated derives Inertia (+0x28) from them and the total weight --
// still weight / inertia-limit, i.e. heavy = sluggish start. MovementContext's
// UpdateInertiaCurveCache samples that Inertia, which is the movement-start lag.
// So the limits are widened to the same 9000/10000 the overweight pair gets
// BEFORE the setter runs: the disabled branch leaves them alone (it skips 0xB4),
// and the setter's own OnWeightUpdated then computes Inertia = 0 -- the value an
// empty inventory gets. The z curve is left as the skill set it. Disabling calls
// the setter again, whose normal branch rewrites 0xB4 from the skill, so vanilla
// inertia comes back with no extra bookkeeping.
inline bool mule_stimulant_enabled = false;
inline float jump_height_multiplier_value = 1.0f;

// PhysicalBase.BaseInertiaLimits (0xB4, Vector3) and _encumberDisabled (0x128,
// bool) offsets are consolidated in module/game_structs.h
// (game_structs::PhysicalBase). Vector semantics are unchanged: x = limit
// start, y = limit end, z = curve exponent; only x and y are written, z is
// skill-derived and is not part of the weight ramp.

// The same pair EncumberDisabled installs in the overweight limits (the values
// live in constants::movement::mule_inertia_limit_low/_high), so total weight
// can never reach the inertia ramp's knee in a real raid.

// The _encumberDisabled flag is read back so the apply stays idempotent per
// Physical: a new raid constructs a new Physical, and reading the field covers
// that without caching a pointer that would dangle between raids.

// Resolved once in init(); called on the player's Physical.
inline const MethodInfo* set_encumber_disabled_method = nullptr;

using jump_state_enter_sig = void (*)(Il2CppObject*, bool);
inline jump_state_enter_sig o_jump_state_enter = nullptr;

inline void hk_jump_state_enter(Il2CppObject* instance, bool isFromSameState) {
    if (o_jump_state_enter)
        o_jump_state_enter(instance, isFromSameState);
    if (!instance) return;
    const uintptr_t base = reinterpret_cast<uintptr_t>(instance);
    if (jump_height_multiplier_value <= 1.0001f)
        return;
    const float k = jump_height_multiplier_value;
    *reinterpret_cast<float*>(base + game_structs::JumpPlayerState::potential_h) *= k;  // _potentialH (height)
    *reinterpret_cast<float*>(base + game_structs::JumpPlayerState::skilled_boost) *= k;  // _skilledBoost
    // _initialMagnitude -- the horizontal half of the boost, and the reason the
    // ApplyMotion/DirectApplyMotion one-shot hooks are GONE. Measured in ISIL
    // (build 135148982, JumpPlayerState.ProcessJumpMovement): every frame of the
    // jump lerps _currentMagnitude (+0xB4) toward _initialMagnitude (+0xB8)
    // times an air-control factor, then displaces horizontally by
    // _currentMagnitude * _initialNormalizedDirection.xz * dt. Nothing rewrites
    // _initialMagnitude until the next Enter, so scaling it ONCE here scales the
    // lerp's target for the WHOLE arc -- a sustained horizontal boost, instead
    // of the old one-shot multiply of the first jump-state frame's displacement
    // (which read in game as "rise, then a forward lurch", sometimes nothing).
    // _currentMagnitude itself is left alone: Enter sets it equal to
    // _initialMagnitude, and the per-frame lerp is the ramp-up.
    *reinterpret_cast<float*>(base + game_structs::JumpPlayerState::initial_magnitude) *= k;  // _initialMagnitude (horizontal)
}

inline void init_fly_hack_offsets() {
    if (g_fi_freefall_time && g_fi_is_grounded) return;

    const Il2CppImage* image = il2utils::resolve_image("Assembly-CSharp.dll");
    if (!image) return;

    const Il2CppClass* movement_context_class = il2utils::resolve_class(image, "EFT", "MovementContext");
    if (!movement_context_class) return;

    if (const FieldInfo* freefall_field = il2utils::resolve_field(movement_context_class, "FreefallTime"))
        g_fi_freefall_time = freefall_field;
    if (const FieldInfo* grounded_field = il2utils::resolve_field(movement_context_class, "_isGrounded"))
        g_fi_is_grounded = grounded_field;
}

inline void try_set_freefall_time(Il2CppObject* movement_ctx, const float value) {
    if (!movement_ctx || !g_fi_freefall_time) return;
    (void)il2utils::try_write_field(movement_ctx, g_fi_freefall_time, value);
}

inline void try_set_is_grounded(Il2CppObject* movement_ctx, const bool grounded) {
    if (!movement_ctx || !movement_ctx->klass) return;

    const MethodInfo* set_grounded = il2utils::resolve_method(movement_ctx->klass, "set_IsGrounded", 1);
    if (set_grounded && set_grounded->methodPointer)
        il2utils::bind_method<void (*)(Il2CppObject*, bool)>(set_grounded)(movement_ctx, grounded);
    else if (g_fi_is_grounded)
        (void)il2utils::try_write_field(movement_ctx, g_fi_is_grounded, grounded);
}

inline Il2CppObject* try_get_player_bifacial_transform(Il2CppObject* movement_ctx) {
    if (!movement_ctx || !movement_ctx->klass) return nullptr;
    const FieldInfo* player_transform_field = il2utils::resolve_field(movement_ctx->klass, "_playerTransform");
    if (!player_transform_field) return nullptr;
    Il2CppObject* out = nullptr;
    return il2utils::try_read_field<Il2CppObject*>(movement_ctx, player_transform_field, out) ? out : nullptr;
}

inline bool try_get_movement_position(Il2CppObject* movement_ctx, unity::vector3& out) {
    if (!movement_ctx || !movement_ctx->klass) return false;

    const MethodInfo* get_pos = il2utils::resolve_method(movement_ctx->klass, "get_TransformPosition", 0);
    if (get_pos && get_pos->methodPointer)
    {
        il2utils::bind_method<unity::vector3* (*)(unity::vector3*, Il2CppObject*, const MethodInfo*)>(get_pos)(&out, movement_ctx, get_pos);
        return true;
    }

    if (Il2CppObject* bifacial = try_get_player_bifacial_transform(movement_ctx))
    {
        // Bifacial path: delegated to the single reader, as the three sibling copies are.
        // The get_TransformPosition branch above is deliberately NOT folded in -- that is a
        // different method on a different object (the movement context, not a
        // BifacialTransform), so it is not the same access function, only the same shape.
        return eft_api::try_get_managed_position(bifacial, out);
    }

    return false;
}

inline bool try_set_movement_position(Il2CppObject* movement_ctx, Il2CppObject* player, const unity::vector3& pos) {
    if (movement_ctx && movement_ctx->klass)
    {
        const MethodInfo* set_pos = il2utils::resolve_method(movement_ctx->klass, "set_TransformPosition", 1);
        if (set_pos && set_pos->methodPointer)
        {
            il2utils::bind_method<void (*)(Il2CppObject*, const unity::vector3*, const MethodInfo*)>(set_pos)(movement_ctx, &pos, set_pos);
            return true;
        }
    }

    if (movement_ctx)
    {
        Il2CppObject* bifacial = try_get_player_bifacial_transform(movement_ctx);
        // The BifacialTransform is a raw object read from the MovementContext's
        // _playerTransform field; its slot can be recycled before the set_position
        // call lands. Weakly hold it for that write: attach at obtain time (while
        // alive), pin for the call. Untracked degrade -> pin() returns the raw
        // pointer and the existing klass/methodPointer gates stay the liveness check.
        il2cpp::weak_object_handle bifacial_held;
        bifacial_held.attach(bifacial);
        Il2CppObject* held_bifacial = bifacial_held.pin();
        if (held_bifacial && held_bifacial->klass)
        {
            const MethodInfo* set_position = il2utils::resolve_method(held_bifacial->klass, "set_position", 1);
            if (set_position && set_position->methodPointer)
            {
                il2utils::bind_method<void (*)(Il2CppObject*, const unity::vector3*, const MethodInfo*)>(set_position)(held_bifacial, &pos, set_position);
                return true;
            }
        }
    }

    if (player && player->klass)
    {
        const MethodInfo* set_position = il2utils::resolve_method(player->klass, "set_Position", 1);
        if (set_position && set_position->methodPointer)
        {
            il2utils::bind_method<void (*)(Il2CppObject*, const unity::vector3*, const MethodInfo*)>(set_position)(player, &pos, set_position);
            return true;
        }
    }

    return false;
}

inline bool is_fly_key_held(const int key_code) {
    if (key_code == 0) return false;
    if (key_code == VK_CONTROL)
        return (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0
            || (GetAsyncKeyState(VK_LCONTROL) & 0x8000) != 0
            || (GetAsyncKeyState(VK_RCONTROL) & 0x8000) != 0;
    return (GetAsyncKeyState(key_code) & 0x8000) != 0;
}

inline void noclip_tick(Il2CppObject* player, const int speed, const int up_key, const int down_key) {
    init_fly_hack_offsets();

    if (!player || !player->klass) return;

    // Pin the weak-held player before re-resolving MovementContext. `player` is
    // fly_main_player.live() from application_update -- the GC's own "alive now"
    // answer, but not yet a lifetime guarantee. pin() upgrades the weak oracle to a
    // strong pin so the collector cannot free (or move) the player while we resolve
    // and write through its MovementContext below. Untracked (older-profile) degrade
    // -> pin() returns the raw cached pointer and the existing null/klass gates stay
    // the liveness check (no behaviour change).
    Il2CppObject* pinned_player = fly_main_player.pin();
    if (!pinned_player) return;   // collected since live() -- skip this frame

    Il2CppObject* camera = unity::get_current_camera();
    if (!camera) return;

    // get_MovementContext is a pure `mov rax,[rcx+0x60]; ret` field return --
    // read <MovementContext>k__BackingField directly instead of the managed call.
    Il2CppObject* movement_ctx_raw = *reinterpret_cast<Il2CppObject**>(
        reinterpret_cast<uintptr_t>(pinned_player) + game_structs::Player::movement_context);
    if (!movement_ctx_raw) return;

    // The MovementContext is a raw object the game can collect/recycle between its
    // resolution and the set_IsGrounded / set_TransformPosition / set_position writes
    // below. Weakly hold it for those writes: attach at obtain time (while alive),
    // pin for the write's duration. Untracked degrade -> pin() returns the raw
    // pointer and the existing klass/methodPointer gates stay the liveness check.
    il2cpp::weak_object_handle movement_ctx_held;
    movement_ctx_held.attach(movement_ctx_raw);
    Il2CppObject* movement_ctx = movement_ctx_held.pin();
    if (!movement_ctx) return;   // collected since obtain -- skip this frame

    // Stand still in place even off the ground / out of bounds: never freefall,
    // always grounded, so the pose is "standing" while the coordinate flies.
    // This replaces the old jump-state hack (FreefallTime = -0.4 while ascending)
    // because the coordinate is now moved directly instead of through jump physics.
    try_set_freefall_time(movement_ctx, 0.f);
    try_set_is_grounded(movement_ctx, true);

    // WASD (the same input regular movement uses) plus the existing SPACE/CTRL
    // vertical. The keys are read directly, the same way fly_up/fly_down always
    // were, rather than through Player.get_InputDirection() -- that returns a
    // Unity Vector2 by value and there is no other Vector2-returning call in the
    // tree to prove the ABI on the current build; GetAsyncKeyState has none of
    // that risk and matches the two vertical keys below.
    const bool fwd_held = is_fly_key_held('W');
    const bool back_held = is_fly_key_held('S');
    const bool left_held = is_fly_key_held('A');
    const bool right_held = is_fly_key_held('D');
    const bool up_held = is_fly_key_held(up_key);
    const bool down_held = is_fly_key_held(down_key);

    if (!fwd_held && !back_held && !left_held && !right_held && !up_held && !down_held)
        return;

    // Movement basis is the camera: forward/right/up, so the coordinate moves the
    // way walking is relative to the look direction -- but in full 3D, so looking
    // up and holding W climbs. get_forward/get_right/get_up all return Unity
    // Vector3 through IL2CPP's hidden sret buffer (RCX = buffer, RDX = this), not
    // by value -- the stable IL2CPP x64 ABI, already the Unity 2022 convention.
    Il2CppObject* cam_go = unity::component_get_game_object(camera);
    Il2CppObject* cam_tr = cam_go ? unity::gameobject_get_transform(cam_go) : nullptr;
    unity::vector3 fwd{0.f, 0.f, 1.f};
    unity::vector3 right{1.f, 0.f, 0.f};
    unity::vector3 up{0.f, 1.f, 0.f};
    if (cam_tr)
    {
        Il2CppObjectInstance tr(cam_tr);
        using get_dir_sig = unity::vector3* (*)(unity::vector3*, Il2CppObject*);
        if (const auto get_fwd = tr.get_method<get_dir_sig>("get_forward", 0, false))
            get_fwd(&fwd, cam_tr);
        if (const auto get_right = tr.get_method<get_dir_sig>("get_right", 0, false))
            get_right(&right, cam_tr);
        if (const auto get_up = tr.get_method<get_dir_sig>("get_up", 0, false))
            get_up(&up, cam_tr);
    }

    unity::vector3 pos;
    if (!try_get_movement_position(movement_ctx, pos)) return;

    const float step = constants::movement::noclip_step_per_frame * static_cast<float>(speed);

    unity::vector3 delta{0.f, 0.f, 0.f};
    if (fwd_held) delta = delta + fwd * step;
    if (back_held) delta = delta - fwd * step;
    if (right_held) delta = delta + right * step;
    if (left_held) delta = delta - right * step;
    if (up_held) delta = delta + up * step;
    if (down_held) delta = delta - up * step;

    pos = pos + delta;
    try_set_movement_position(movement_ctx, pinned_player, pos);
}

// The Player speed feature's FixedUpdate step. The PlayerCameraController.FixedUpdate
// hook itself is owned by always_on (see always_on.h) so the ESP/optics camera cache keeps
// refreshing even when this module is disabled by TA_DISABLE_MODULES; this module registers
// this step with always_on::register_player_speed_step() in init(). do_speed and speed_value
// are refreshed by gameworld_update() each frame, so when this module is disabled the step is
// still registered but the globals stay at their default (off) and the step is a no-op.
inline void player_speed_step(Il2CppObject* instance) {
    if (!do_speed) return;

    // speed_value is the movement multiplier (1 = no boost). Bail before any
    // call-through so the no-op case costs nothing and can never re-apply motion.
    if (speed_value <= 1) return;

    // Gate on the live raid state before any player resolution. PlayerCameraController.
    // FixedUpdate still fires in the hideout/menu (is_in_raid false) and during the
    // loading/deployment screen (in-raid true but the raid not yet Running), where
    // re-resolving and moving the player is meaningless -- it was the ~8x/frame
    // get_Player flood the action log shows in the hideout. Same gate the camera cache
    // (refresh_camera_cache_on_main_thread) applies, so the two FixedUpdate consumers
    // always agree about whether a player exists this frame.
    if (!game_state::is_in_raid
        || !game_state::live_game_is_raid()
        || game_state::world_handover_suspended())
        return;

    // Observe-only liveness gate for the raid-load transition: FixedUpdate can
    // still fire while the old PlayerCameraController is torn down and before
    // gameworld_update has refreshed do_speed/speed_value, so this step can be
    // handed a destroyed (m_CachedPtr == 0) Unity object. Feeding its stale
    // _characterController chain to Move is a garbage-address crash
    // (the 2x -> 1x -> raid-load repro). Bail before any call-through.
    if (!instance || !unity::is_unity_object_alive(instance)) return;

    // The call-throughs in this step were swept to the checked accessor on
    // 2026-10-14 (handoff_call_through_null_crash.md's open bug class). Each used to
    // resolve and invoke in one expression, so a miss was a call to address 0x0 -- the
    // shape that killed the process on 2026-10-04. get_MovementContext and Move are
    // per-frame reads, and a null fail-closed value here means the speed nudge quietly
    // does nothing this frame rather than killing the process.
    //
    // The local player is REUSED from the once-per-world cache resolved by
    // refresh_camera_cache_on_main_thread earlier this FixedUpdate (the two call sites
    // share one resolve; see eft_api::resolve_local_player_once). pin() returns the
    // rooted pointer -- nullptr when out-of-raid/not-ready -- so this never issues a
    // second get_Player on the same tick.
    Il2CppObject* main_player = eft_api::resolve_local_player_once(instance);
    if (!main_player) return;
    Il2CppObjectInstance main_player_inst(main_player);
    Il2CppObjectInstance character_controller(main_player_inst.get_field<Il2CppObject*>("_characterController"));

    // ROOT CAUSE OF THE ICE-SLIDE: the old step read CharacterController.get_velocity()
    // -- the physics engine's RESIDUAL velocity (momentum/inertia + gravity), not the
    // input-driven motion -- scaled it, and re-applied it as a fresh Move every frame.
    // Re-applying the residual keeps the controller's momentum alive indefinitely (the
    // slide in the last input direction) and, with y zeroed and no gravity pull-out,
    // re-enters the collision solver until depenetration lands a NaN in the transform.
    // The game's own input-driven velocity is MovementContext.InputMotion (0x338):
    // DirectApplyMotion stores motion / deltaTime there right before its single
    // collision-safe Move (see motion_nan_guard.h for the chokepoint). Read THAT
    // instead, so a released key leaves InputMotion ~0 and the game's inertia decay
    // (the natural stop) is untouched.
    // get_MovementContext is a pure `mov rax,[rcx+0x60]; ret` field return --
    // read <MovementContext>k__BackingField directly instead of the managed call.
    Il2CppObjectInstance movement_ctx(*reinterpret_cast<Il2CppObject**>(
        reinterpret_cast<uintptr_t>(main_player) + game_structs::Player::movement_context));
    unity::vector3 input_motion = movement_ctx.get_field<unity::vector3>("InputMotion");

    // Finite check BEFORE the velocity reaches Move. The old stacked-Move design
    // fed the collision solver `speed_value` small steps; a step that landed the
    // controller inside geometry it could not vertically fit was depenetrated to
    // a NaN, and the next Move carried that NaN into the transform (NaN position
    // = the far-teleport). Bailing keeps a poisoned velocity out of the solver
    // entirely. Log once so a bad frame is greppable without a per-frame flood.
    const bool velocity_non_finite = !std::isfinite(input_motion.x)
        || !std::isfinite(input_motion.y) || !std::isfinite(input_motion.z);
    if (velocity_non_finite)
    {
        static bool logged_once = false;
        if (!logged_once)
        {
            logged_once = true;
            logger::warn(std::format(
                "speed-hack: rejected non-finite InputMotion ({}, {}, {}); speed multiplier not applied this frame",
                input_motion.x, input_motion.y, input_motion.z));
        }
        return;
    }

    // Input gate: InputMotion is the input-DRIVEN velocity, so its horizontal
    // magnitude is ~0 while the player is not moving. Skip the boost in that case
    // instead of scaling and re-applying whatever residual the controller still
    // carries -- that re-apply was the ice-slide (the controller kept sliding in
    // the last input direction and never came to rest). With the gate, zero input
    // stops naturally. Only the horizontal plane is measured, so a vertical-only
    // jump/fall is not mistaken for movement.
    const float horizontal = std::sqrt(input_motion.x * input_motion.x + input_motion.z * input_motion.z);
    if (horizontal < constants::movement::speed_input_motion_threshold) return;

    // Same single-integration shape as before: scale the per-frame displacement once
    // and Move it ONCE (never stacked), so the whole scaled displacement is resolved
    // in one collision solve. The 1/100 is the fixed-timestep normalization the old
    // design carried; speed_value == 1 (the no-op) is already excluded above.
    const float k = static_cast<float>(speed_value) / 100.0f;

    // Snapshot the pre-scale velocity so the debug dump below can show the exact
    // quantity the game handed us (InputMotion = DirectApplyMotion's motion /
    // deltaTime, units/sec -- see motion_nan_guard.h) BEFORE the multiplier and the
    // y-zero, next to the vector actually re-applied to Move.
    const float pre_scale_x = input_motion.x;
    const float pre_scale_y = input_motion.y;
    const float pre_scale_z = input_motion.z;

    input_motion.x *= k;
    input_motion.y = 0.0f;
    input_motion.z *= k;
    // y is ZEROED, not preserved: this step re-applies the input-driven displacement
    // through its own CharacterController.Move every FixedUpdate, and Move adopts the
    // passed motion's vertical as the controller's vertical velocity for that call.
    // Feeding it InputMotion.y (which carries the game's gravity accumulation while
    // airborne) made this extra Move the vertical authority and gravity stopped
    // acting in normal amounts (2026-12-14). Zeroing y makes the boost step
    // contribute nothing vertically -- jump/fall/ladder come solely from the game's
    // own DirectApplyMotion Move, at unmodified strength. This mirrors the game's own
    // motion limiter: MovementContext.LimitMotionXZ (ISIL 135148982
    // Assembly-CSharp/EFT/MovementContext.txt:72096) computes its clamp on the vector
    // (x, 0.0f, z) -- xorps xmm8,xmm8; addss xmm1,xmm8 for the squared magnitude,
    // unpcklps xmm0,xmm8 for the clamp input -- and writes the correction back to x/z
    // only, leaving motion.y untouched. DirectApplyMovement (:23709) then hands the
    // full vector, gravity included, to ICharacterController.Move. Vertical is always
    // the game's own; a horizontal boost must not touch it.

    // ---- TA_DEBUG_VISION=1: speed-hack apply value dump ----------------------
    //
    // The NaN still occurs with the speed-hack on even after motion_nan_guard clamps
    // deltaTime to 1 ms, so the non-finite value is produced somewhere in THIS step.
    // On the first N applies after a raid settles -- then every ~2 s -- dump the exact
    // quantities read and re-applied: the configured multiplier (speed_value and
    // k = speed_value/100), the InputMotion the game stored (DirectApplyMotion's
    // motion / deltaTime, units/sec), and the scaled vector handed to Move, each
    // component tagged with its std::isfinite answer ('1' = finite, 'X' = NaN/Inf) so a
    // bad value is flagged inline rather than surfacing later as a far-teleport.
    // deltaTime is NOT read here: InputMotion is already motion/deltaTime (see
    // motion_nan_guard.h), so a tiny dt shows up as a huge InputMotion.
    {
        static const bool on = debug_gate("TA_DEBUG_VISION");
        if (on)
        {
            static constexpr int kFirstN = 8;
            static constexpr ULONGLONG kIntervalMs = 2000;
            static unsigned long long s_epoch = 0;
            static int s_logged = 0;
            static ULONGLONG s_last_ms = 0;

            const unsigned long long epoch = game_state::game_world_identity();
            if (s_epoch != epoch)
            {
                s_epoch = epoch;
                s_logged = 0;
                s_last_ms = 0;
            }

            const ULONGLONG now_ms = GetTickCount64();
            const bool in_first_window = s_logged < kFirstN;
            const bool interval_due = (s_last_ms == 0) || (now_ms - s_last_ms >= kIntervalMs);
            if (in_first_window || interval_due)
            {
                const int idx = s_logged;
                ++s_logged;
                s_last_ms = now_ms;
                const auto fin = [](float v) { return std::isfinite(v) ? '1' : 'X'; };
                logger::info(std::format(
                    "speed-apply[{}] speed_value={} k={} (mult-finite={}) in=({},{},{}) in-finite=({}{}{}) move=({},{},{}) move-finite=({}{}{}) dt=not-read",
                    idx, speed_value, k, fin(k),
                    pre_scale_x, pre_scale_y, pre_scale_z,
                    fin(pre_scale_x), fin(pre_scale_y), fin(pre_scale_z),
                    input_motion.x, input_motion.y, input_motion.z,
                    fin(input_motion.x), fin(input_motion.y), fin(input_motion.z)));
            }
        }
    }

    // Capture the position before the boost Move so a non-finite OUTPUT can
    // be rolled back below. A failed read (or a non-finite pre-move position,
    // i.e. the game already handed us a poisoned transform) disables the
    // rollback for this frame rather than guessing a restore point.
    unity::vector3 pre_move_position{};
    const bool have_pre_move_position =
        try_get_movement_position(movement_ctx.get_instance(), pre_move_position)
        && std::isfinite(pre_move_position.x) && std::isfinite(pre_move_position.y)
        && std::isfinite(pre_move_position.z);

    // ICharacterController.Move(Vector3 motion, float deltaTime): the Vector3
    // goes by reference (motion @ rdx), deltaTime rides in xmm2, and
    // call_or_void appends the trailing MethodInfo* (r9). Declaring the float
    // matters even though the local player's PlayerCharacterController.Move
    // never reads it (it forwards only the motion to the native
    // CharacterController.Move_Injected, 0x1D70000): the
    // SimpleCharacterController implementation of the same interface divides
    // by deltaTime for its velocity store and its CheckSpeedLimit position
    // rewrite, and the old 1-arg declaration handed it whatever the caller
    // happened to leave in xmm2 (with the MethodInfo* in r8 instead of r9).
    // 0.02f is the fixed timestep this step already assumes (k = speed_value
    // / 100 above, and this step runs in FixedUpdate).
    character_controller.call_or_void<int (*)(Il2CppObject*, unity::vector3*, float)>(
        "Move", 2, &input_motion, constants::movement::speed_fixed_delta_time);

    // Roll back a non-finite OUTPUT of the boost Move. The finite check above
    // covers the motion INPUT, but the local player's Move lands in the
    // NATIVE Unity CharacterController solver, which depenetrates/steps
    // internally and commits the native transform itself -- a finite motion
    // into a slight height difference (a step edge the y=0 boost cannot step
    // onto cleanly) can come back as -nan(ind) with no managed code touching
    // it. None of the NaN guards sees that output: motion_nan_guard checks
    // DirectApplyMotion's motion input, sc_position_guard hooks
    // SimpleCharacterController.SingleMove's store (a different
    // ICharacterController implementation than the player's), and the
    // transform_position guards hook the managed set_position wrappers the
    // native Move bypasses. A NaN native position also persists -- every
    // later finite Move integrates from it -- so restore the captured
    // pre-move position (a managed set, which the transform guard passes
    // because it is finite) and drop this frame's boost.
    if (have_pre_move_position)
    {
        unity::vector3 post_move_position{};
        if (try_get_movement_position(movement_ctx.get_instance(), post_move_position)
            && (!std::isfinite(post_move_position.x) || !std::isfinite(post_move_position.y)
                || !std::isfinite(post_move_position.z)))
        {
            static bool logged_once = false;
            if (!logged_once)
            {
                logged_once = true;
                logger::warn(std::format(
                    "speed-hack: boost Move produced a non-finite position ({}, {}, {}); restored pre-move position ({}, {}, {})",
                    post_move_position.x, post_move_position.y, post_move_position.z,
                    pre_move_position.x, pre_move_position.y, pre_move_position.z));
            }
            try_set_movement_position(movement_ctx.get_instance(), main_player, pre_move_position);
        }
    }
}

using local_game_stop_sig = void (*)(Il2CppObject*, Il2CppString*, int, Il2CppString*, float);

inline local_game_stop_sig o_local_game_stop;

// EExitStatus (EFT.ExitStatus) lives in module/game_enums.h with its dump.cs
// provenance. The numbering is corroborated by the ISIL, not just the dump:
// MatchEndSettings switches on it (GetReward's 0..5 jump table, GetMultiplier's
// Survived/Killed/Left/Runner/Mia arms with 5 falling through to the
// transitCount multiplier), and BaseStatisticsManager.EndStatisticsSession tests
// `exitStatus == 0 || exitStatus == 5` as one branch against the death branch.

// "Always Survive" only rewrites the DEATH outcomes. It must leave a transit alone:
// LocalTransitController.Transit ends the outgoing raid through this very override
// (ISIL LocalTransitController.Transit: `mov r8d,5` / `mov r9,[r9+18h]` / `call r10`
// -> Stop(profileId, ExitStatus.Transit, destinationLocationName, 0)), and the game
// keys the rest of the hop off that status. Rewriting 5 -> 0 reports the transfer as a
// successful extraction instead, so the transfer/carry-over bookkeeping never runs and
// the destination raid inherits nothing. It also desyncs always_on's transit tracking
// (g_raid_start_guard stays armed on a raid that is supposed to transition).
// Every other status the game can hand us -- Killed (InitiateGameStopping, the Spawn
// damage action), Left (LocalLeaveGame), MissingInAction (EndByTimerScenario.StopGame,
// BufferInnerZone) -- is a real death/leave outcome and still gets forced to Survived.
inline void hk_local_game_stop(Il2CppObject* instance, Il2CppString* profile_id, int exit_status,
    Il2CppString* exit_name, float delay) {
    if (should_survive && exit_status != kExitStatusTransit)
    {
        logger::debug("Always Survive: {} -> {}", exit_status,
            static_cast<int>(kExitStatusSurvived));
        exit_status = kExitStatusSurvived;
    }
    else if (should_survive)
    {
        if (logger::debug_enabled())
            logger::debug("Always Survive: transit exit kept (exit_name={})",
                il2utils::conv_string(exit_name));
    }

    always_on::raid_start_guard_disarm("hk_local_game_stop");

    o_local_game_stop(instance, profile_id, exit_status, exit_name, delay);
}

// The game-facing half of the three survival modes: the two hooks, the local
// player tracking, and the walk that reads a bodypart's current health.
//
// The decision table and the floor arithmetic are NOT here -- they are in
// module/survival_clamp.h, which has no il2cpp in it and is covered by
// tools/harness/test_survival_clamp.cpp. This namespace calls into it.
//
// Why hooks at all: the previous implementation hooked ApplyDamage and returned 0
// for the vital body parts. Live logging proved that a dead end -- the hook fires
// with the right instance and the right body part, and the health is still
// subtracted, because ApplyDamage's return value is not what applies the damage.
// ChangeHealth takes the delta as an argument, so modifying the argument is what
// actually changes the health.
//
// Death funnels through ActiveHealthController.Kill, so hook_kill gates it, and
// it gates it for all three modes. hook_change_health is what separates them.
namespace semi_god {
    using kill_sig = void (*)(Il2CppObject*, int);
    using change_health_sig = void (*)(Il2CppObject*, int, float, void*);
    using mode = survival_clamp::mode;

    inline kill_sig original_kill = nullptr;
    inline change_health_sig original_change_health = nullptr;
    inline bool installed = false;
    inline bool damage_hook_installed = false;
    inline Il2CppObject* local_health_controller = nullptr;
    inline const Il2CppClass* hooked_class = nullptr;
    inline mode active_mode = mode::off;

    // Edge state for apply_mode_state below: the (controller, mode) pair the
    // transition writes last ran for, plus the fall-safe height captured from
    // fall_owner.
    inline Il2CppObject* applied_controller = nullptr;
    inline mode applied_mode = mode::off;
    inline Il2CppObject* fall_owner = nullptr;
    inline float saved_fall_height = 0.0f;
    inline bool fall_saved = false;

    inline int diag_budget = 8;
    inline int diag_total_calls = 0;
    // Separate budget for the clamp. This fires per DAMAGE EVENT, not per frame,
    // but a raid full of bleed ticks would still emit thousands of lines, and
    // logger::debug's argument is built by the caller whether or not DEBUG is on
    // (TestingModule::init disables the sink, not the formatting).
    inline int clamp_diag_budget = 8;
    inline int clamp_total = 0;

    // Current health of one body part, read straight out of the controller's own
    // _bodyState dictionary.
    //
    // The clamp needs the part's CURRENT value to work out how much of `delta`
    // is still safe, and reading it through the game's GetBodyPartHealth would be
    // a managed call on every damage event. This is the same dictionary walk
    // eft_api already uses for limb health, against the same dump-verified entry
    // layout (int key + object value, 4-byte pad on x64), and the field lookups
    // go through cached_field so this is not a per-event reflection walk.
    //
    // Returns false rather than guessing when the part cannot be read. A caller
    // that clamps on a miss would clamp the wrong number, and one that passes the
    // damage through is no worse than not hooking at all.
    inline bool try_read_part_current(Il2CppObject* health_controller, const int body_part, float& out_current) {
        if (!eft_api::is_il2cpp_object_likely_valid(health_controller)) return false;

        Il2CppObject* body_state_obj = eft_api::try_get_field_object(health_controller, "_bodyState");
        if (!eft_api::is_il2cpp_object_likely_valid(body_state_obj)) return false;

        auto* body_state = reinterpret_cast<unity::dict<int, Il2CppObject*>*>(body_state_obj);
        if (!eft_api::is_plausible_managed_pointer(body_state->m_p_entries)) return false;
        if (body_state->m_p_entries->max_length == 0) return false;

        const int entry_count = static_cast<int>(body_state->m_p_entries->max_length);
        if (entry_count <= 0 || entry_count > 64) return false;

        const auto* entries = eft_api::il2cpp_array_elements<const eft_api::body_state_dict_entry>(body_state->m_p_entries, body_state->m_p_entries->max_length);
        if (!entries) return false;

        for (int i = 0; i < entry_count; ++i)
        {
            const auto& entry = entries[i];
            if (entry.hash_code < 0) continue;
            if (entry.key != body_part) continue;
            if (!eft_api::is_il2cpp_object_likely_valid(entry.part_state)) return false;

            Il2CppObject* health_value = eft_api::try_get_field_object(entry.part_state, "Health");
            if (!eft_api::is_il2cpp_object_likely_valid(health_value)) return false;

            // HealthValue.Value is a ValueStruct whose first float is Current
            // (dump.cs 439030). Read the field rather than calling get_Current:
            // Il2CppObjectInstance::get_method has no cache and walks the method
            // table on every call, which is the thing worth avoiding here.
            const FieldInfo* value_field = eft_api::cached_field(health_value->klass, "Value");
            if (!value_field) return false;

            float current = 0.0f;
            if (!il2utils::try_read_field<float>(health_value, value_field, current))
                return false;
            out_current = current;
            return std::isfinite(out_current) && out_current > 0.0f;
        }
        return false;
    }

    // The delta to actually forward, given what the game wanted to apply.
    // All the deciding is survival_clamp::apply; this only supplies `current`.
    inline float clamped_delta(Il2CppObject* self, const int body_part, const float delta) {
        if (!eft_api::is_il2cpp_object_likely_valid(self)) return delta;
        if (!survival_clamp::part_is_protected(active_mode, body_part)) return delta;
        if (delta >= 0.0f) return delta; // healing, never clamped

        // God mode denies without a current-health read: apply() returns 0 for
        // any negative delta, so the _bodyState walk (and its fail-open on a
        // miss) must not sit in front of it.
        if (active_mode == mode::god)
            return survival_clamp::apply(active_mode, body_part, survival_clamp::k_unknown_hp, delta);

        float current = survival_clamp::k_unknown_hp;
        if (!try_read_part_current(self, body_part, current)) return delta;

        return survival_clamp::apply(active_mode, body_part, current, delta);
    }

    inline void hook_change_health(Il2CppObject* self, const int body_part,
        const float delta, void* change_info) {
        if (!original_change_health) return;

        // Guard against a stale/dangling self before any dereference. The
        // comparison below is pointer-only, but clamped_delta (and the
        // original_change_health call) dereference self.
        if (!eft_api::is_il2cpp_object_likely_valid(self)) {
            if (original_change_health) original_change_health(self, body_part, delta, change_info);
            return;
        }

        // Only the local player. `self` is the ActiveHealthController the game
        // called ChangeHealth on, and it is a singleton per raid -- every bot,
        // every AI -- so without this test the clamp would freeze the lobby.
        if (self == local_health_controller) {
            const float applied = clamped_delta(self, body_part, delta);
            if (applied != delta) {
                ++clamp_total;
                if (clamp_diag_budget > 0 && logger::debug_enabled()) {
                    --clamp_diag_budget;
                    char buf[160];
                    sprintf_s(buf,
                        "semi_god[%s]: ChangeHealth #%d part=%d  delta=%.3f -> %.3f",
                        survival_clamp::name(active_mode), clamp_total, body_part, delta, applied);
                    logger::debug(buf);
                }
            }
            original_change_health(self, body_part, applied, change_info);
            // God mode denied this hit at the event. Clear negative effects
            // here, per denied damage event, instead of the old per-tick
            // RemoveNegativeEffects sweep: the original has already run, so
            // this hit's effects have landed and are cleared now, and quiet
            // ticks pay no sweep at all.
            if (active_mode == mode::god && delta < 0.0f)
                Il2CppObjectInstance(self).call_or_void<void (*)(Il2CppObject*, int)>(
                    "RemoveNegativeEffects", 1, 7); // 7 = Common
            return;
        }

        original_change_health(self, body_part, delta, change_info);
    }

    // The kill gate. Installed for all three modes and, unlike the clamp above, it
    // is unconditional: a mode that holds the vitals at 1 HP should already make
    // this unreachable, so anything that still arrives here is a death path that
    // bypassed ChangeHealth entirely.
    inline void hook_kill(Il2CppObject* self, const int damage_type) {
        ++diag_total_calls;

        // Guard against a stale/dangling self before any dereference.
        if (!eft_api::is_il2cpp_object_likely_valid(self)) {
            if (original_kill) original_kill(self, damage_type);
            return;
        }

        const bool is_us = self == local_health_controller;

        if (diag_budget > 0 && logger::debug_enabled())
        {
            --diag_budget;
            char buf[192];
            sprintf_s(buf,
                "semi_god: Kill #%d  self=0x%llX  tracked=0x%llX  match=%s  damage_type=%d  -> %s",
                diag_total_calls,
                reinterpret_cast<unsigned long long>(self),
                reinterpret_cast<unsigned long long>(local_health_controller),
                is_us ? "YES" : "no",
                damage_type,
                is_us ? "BLOCKED" : "passthrough");
            logger::debug(buf);
        }

        // Swallow our own death. Everyone else dies normally.
        if (is_us)
            return;

        if (original_kill)
            original_kill(self, damage_type);
    }

    // Installs or removes both hooks for `m`, and points them at the local
    // player. Called once per tick with whichever of the three toggles is on;
    // they are mutually exclusive (PlayerModule::sync_god_mode_state), so at most
    // one is ever non-off. The per-tick call is cheap by design --
    // set_method_hook early-outs when the installed state already matches and
    // resolution is logged on the transition only -- which is the
    // alive-players store pattern: tracked every tick, expensive work only on
    // edges. Damage denial/clamping itself lives in the hooks above;
    // apply_mode_state below owns the edge writes.
    inline void sync(Il2CppObject* health_controller, const mode m) {
        const bool enabled = m != mode::off;
        active_mode = m;

        // Validate the controller before trusting it. A dangling or stale pointer
        // (e.g. from a freed health controller after a raid transition) must not
        // be stored or dereferenced -- doing so faults inside the ChangeHealth/Kill
        // hooks that fire on the next damage event.
        const bool controller_ok = enabled
            && eft_api::is_il2cpp_object_likely_valid(health_controller);

        local_health_controller = controller_ok ? health_controller : nullptr;

        // Only update hooked_class on enable with a valid controller.
        // On disable, keep hooked_class so we can unhook below.
        if (enabled) {
            if (controller_ok && health_controller->klass
                && eft_api::is_plausible_managed_pointer(health_controller->klass))
                hooked_class = health_controller->klass;
            else
                hooked_class = nullptr;  // invalid controller: don't hook
        }

        if (!hooked_class)
            return;

        // Report resolution once, on the transition only, so this stays off the per-frame path.
        if (enabled != installed || enabled != damage_hook_installed)
        {
            const MethodInfo* kill_method = il2utils::resolve_method(hooked_class, "Kill", 1);
            const MethodInfo* change_method = il2utils::resolve_method(hooked_class, "ChangeHealth", 3);
            logger::debug("semi_god: {} on class={} Kill/1={} ChangeHealth/3={}",
                (enabled ? std::string("enabling ") + survival_clamp::name(m) : "disabling"),
                (hooked_class->name ? hooked_class->name : "(null)"),
                (kill_method ? "resolved" : "NOT FOUND"),
                (change_method ? "resolved" : "NOT FOUND"));
        }

        il2utils::set_method_hook(hooked_class, "Kill", 1,
            hook_kill, &original_kill, &installed, enabled);
        il2utils::set_method_hook(hooked_class, "ChangeHealth", 3,
            hook_change_health, &original_change_health, &damage_hook_installed, enabled);
    }

    // Edge-driven mode application -- the writes that used to run every tick,
    // now only on an (mode, controller) transition: a toggle flip, or a new
    // local health controller (new raid / respawn) with a mode already on.
    // Damage protection itself is NOT here: it is event-driven in the hooks
    // above (god denies negative deltas at ChangeHealth, buddha/semi clamp,
    // Kill is gated for every mode). What remains here are the persistent
    // fields the game reads between events -- fall-safe height (god/buddha)
    // and the damage coefficient (god edge sets -1 as an upstream belt for
    // paths that fold the coefficient into delta before ChangeHealth, and
    // restores 1.0 on the way out). RestoreFullHealth runs once on the god
    // edge so damage taken before the toggle heals whole immediately, as the
    // old first tick did; after that, denied hits never move health.
    inline void apply_mode_state(Il2CppObject* health_controller, const mode m) {
        if (!eft_api::is_il2cpp_object_likely_valid(health_controller)) return;

        const bool new_controller = health_controller != applied_controller;
        if (!new_controller && m == applied_mode) return; // settled: no per-tick writes

        const bool prev_fall = applied_mode == mode::god || applied_mode == mode::buddha;
        const bool new_fall = m == mode::god || m == mode::buddha;

        Il2CppObjectInstance hc(health_controller);

        // Leaving god mode on the same controller: restore the coefficient
        // the god edge set. A new controller starts at the game's own
        // default, so there is nothing to restore on it.
        if (applied_mode == mode::god && m != mode::god && !new_controller)
            hc.call_or_void<void (*)(Il2CppObject*, float)>("SetDamageCoeff", 1, 1.0f);

        // Leaving a fall-raising mode: put the captured fall-safe height back
        // on the controller it was captured from.
        if (prev_fall && !new_fall && fall_saved && fall_owner == health_controller) {
            hc.set_field("_fallSafeHeight", saved_fall_height);
            fall_saved = false;
            fall_owner = nullptr;
        }
        if (new_controller) {
            fall_saved = false;
            fall_owner = nullptr;
        }

        if (new_fall) {
            if (!fall_saved) {
                saved_fall_height = hc.get_field<float>("_fallSafeHeight");
                fall_saved = true;
                fall_owner = health_controller;
            }
            hc.set_field("_fallSafeHeight", 99999999.0f);
        }

        if (m == mode::god) {
            hc.call_or_void<void (*)(Il2CppObject*, float)>("SetDamageCoeff", 1, -1.0f);
            hc.call_or_void<void (*)(Il2CppObject*, int)>("RemoveNegativeEffects", 1, 7); // 7 = Common
            hc.call_or_void<void (*)(Il2CppObject*)>("RestoreFullHealth", 0);
        }

        applied_mode = m;
        applied_controller = health_controller;
    }
} // namespace semi_god

class PlayerModule : public Module
{
  public:
    // bots treat the player as one of their own.

    PlayerModule();

    // --- Survival / raid helpers ---------------------------------------------
    MenuSectionValue* section_survival_;
    CheckboxValue* god_mode;
    CheckboxValue* semi_god_mode;
    // "Buddha Mode". Named god_mode2 for config compatibility: the config key is
    // `god_mode_negative_on_cb##player_mod` (ConfigValue::get_config_key), so
    // renaming the string would silently reset every user's saved setting. Only
    // the display strings in lang/*.json were renamed.
    CheckboxValue* god_mode2;
    CheckboxValue* infinite_stamina;
    CheckboxValue* no_hunger_thirst;
    CheckboxValue* instant_search;
    // The Search skill's Elite sub-perk (SkillManager.SearchDouble, a
    // BooleanBuff, not the FloatBuff Lucky Search uses). Labelled "Double
    // Search" after the game's own field name, the way Lucky Search is labelled
    // after AttentionEliteLuckySearch.
    CheckboxValue* double_search;
    CheckboxValue* always_survive;

    // Permanent mule stimulant: neutralises the overweight penalty and
    // optionally boosts jump height.
    CheckboxValue* permanent_mule_stimulant;
    FloatSliderEditableValue* jump_height_multiplier;

    // --- Profile modifiers (exp / rep / skills) ------------------------------
    //
    // There is no section header here. The values below are drawn on the
    // Trader Editor and Experience Editor cards, not on this one, so a
    // "Profile Modifiers" header on the Player card would head nothing --
    // which is exactly what it did: the header was hidden, and a hidden,
    // undrawn header is a value nobody can see and nothing reads. It is gone
    // rather than restored.
    static constexpr const char* EXP_TYPE_KEYS[] = {"exp_door_breached_sel", "exp_item_looting_sel", "exp_damage_sel", "exp_heal_sel", "exp_examine_sel", "exp_kill_base_sel", "exp_item_looting_2_sel"};
    static constexpr const char* EXP_TYPE_API[] = {"ExpDoorBreached", "ExpItemLooting", "ExpDamage", "ExpHeal", "ExpExamine", "ExpKillBase", "ExpItemLooting"};
    // Trader names stay in English in every locale; this array is both the
    // display list and the index parallel to TRADER_API below.
    static constexpr const char* TRADER_KEYS[] = {"Lightkeeper", "Ragman", "Arena Manager", "Peacekeeper", "Skier", "Prapor", "Jaeger", "Mechanic", "Therapist", "BTR"};
    static constexpr const char* TRADER_API[] = {"LIGHT_KEEPER_TRADER", "RAGMAN_TRADER", "ARENA_MANAGER_TRADER", "PEACEKEEPER", "SKIER", "PRAPOR_TRADER", "JAEGER_TRADER", "MECHANIC_TRADER", "TERAPEVT_TRADER", "BTR_TRADER"};
    static constexpr const char* SKILL_KEYS[] = {"skill_pistol_sel", "skill_revolver_sel", "skill_smg_sel", "skill_assault_sel", "skill_shotgun_sel", "skill_sniper_sel", "skill_lmg_sel", "skill_hmg_sel", "skill_launcher_sel", "skill_attached_launcher_sel", "skill_misc_sel", "skill_melee_sel", "skill_dmr_sel", "skill_throwing_sel", "skill_aim_drills_sel", "skill_recoil_control_sel", "skill_trouble_shooting_sel", "skill_perception_sel", "skill_attention_sel", "skill_intellect_sel", "skill_immunity_sel", "skill_charisma_sel", "skill_memory_sel", "skill_endurance_sel", "skill_strength_sel", "skill_vitality_sel", "skill_health_sel", "skill_metabolism_sel", "skill_stress_resistance_sel", "skill_sniping_sel", "skill_covert_movement_sel", "skill_prone_movement_sel", "skill_light_vests_sel", "skill_heavy_vests_sel", "skill_weapon_modding_sel", "skill_advanced_modding_sel", "skill_lockpicking_sel", "skill_surgery_sel", "skill_search_sel", "skill_weapon_treatment_sel", "skill_mag_drills_sel", "skill_freetrading_sel", "skill_barter_sel", "skill_crafting_sel", "skill_hideout_management_sel", "skill_bear_assaultoperations_sel", "skill_bear_authority_sel", "skill_bear_aksystems_sel", "skill_bear_heavycaliber_sel", "skill_bear_rawpower_sel", "skill_usec_arsystems_sel", "skill_usec_deepweaponmodding_sel", "skill_usec_longrangeoptics_sel", "skill_usec_negotiations_sel", "skill_usec_tactics_sel"};
    static constexpr const char* SKILL_API[] = {"Pistol", "Revolver", "SMG", "Assault", "Shotgun", "Sniper", "LMG", "HMG", "Launcher", "AttachedLauncher", "Misc", "Melee", "DMR", "Throwing", "AimDrills", "RecoilControl", "TroubleShooting", "Perception", "Attention", "Intellect", "Immunity", "Charisma", "Memory", "Endurance", "Strength", "Vitality", "Health", "Metabolism", "StressResistance", "Sniping", "CovertMovement", "ProneMovement", "LightVests", "HeavyVests", "WeaponModding", "AdvancedModding", "Lockpicking", "Surgery", "Search", "WeaponTreatment", "MagDrills", "Freetrading", "Barter", "Crafting", "HideoutManagement", "BearAssaultoperations", "BearAuthority", "BearAksystems", "BearHeavycaliber", "BearRawpower", "UsecArsystems", "UsecDeepweaponmodding", "UsecLongrangeoptics", "UsecNegotiations", "UsecTactics"};

    // These three pairs must stay the same length, and nothing in the language
    // enforces it. Each *_KEYS array is the option list a SelectValue is built
    // from, and SelectValue::clamp_value() bounds its index to that list's
    // length -- so *_API[select->get_value()] is in range exactly while the two
    // arrays agree. Today they are 7, 10 and 55.
    //
    // Add a key without its API entry and the clamp still permits the new index,
    // so the read runs one element past a `constexpr const char*[]`. That does
    // not fault at the read: it yields a garbage pointer, which faults later and
    // somewhere else entirely, inside resolve_field or get_static_field, with
    // nothing in the stack to connect it back to this line. Three index sites
    // reach SKILL_API and one of them (:600) is the error path, so the
    // out-of-range read can happen while reporting a *different* failure.
    //
    // These are asserts rather than a comment because the failure mode is silent
    // and the fix is otherwise a bisect through a game update. They cost nothing
    // when they hold, which is now.
    static_assert(std::size(EXP_TYPE_KEYS) == std::size(EXP_TYPE_API),
        "EXP_TYPE_KEYS is the option list exp_type's SelectValue clamps to, and "
        "EXP_TYPE_API is indexed by that same value. If these lengths differ, "
        "EXP_TYPE_API[exp_type->get_value()] can read past the end. Add the key "
        "and the API name together.");
    static_assert(std::size(TRADER_KEYS) == std::size(TRADER_API),
        "TRADER_KEYS and TRADER_API are a parallel pair, indexed by "
        "trader_select->get_value(). Keep them the same length.");
    static_assert(std::size(SKILL_KEYS) == std::size(SKILL_API),
        "SKILL_KEYS and SKILL_API are a parallel pair, indexed by "
        "skill_select->get_value() at three sites. Keep them the same length.");


    SelectValue* exp_type;
    IntSliderEditableValue* exp_amount;
    ActionRowValue* add_exp;

    SelectValue* fence_rep_source;
    FloatSliderEditableValue* fence_rep_amount;
    ActionRowValue* add_fence_rep;

    SelectValue* trader_select;
    FloatSliderEditableValue* trader_rep_amount;
    ActionRowValue* add_trader_rep;

    SelectValue* skill_select;
    IntSliderEditableValue* skill_level;
    ActionRowValue* set_skill;

    // --- Vision / camera -----------------------------------------------------
    MenuSectionValue* section_vision_;
    CheckboxValue* thermal_vision;
    // Forced-thermal look: palette mode + ramp coefficients, read live by the
    // write paths (thermal_cfg_snapshot in PlayerModule.cpp). Defaults are the
    // measured game class defaults (constants::vision). thermal_profile is a
    // preset loader only (see apply_thermal_profile).
    SelectValue* thermal_profile;
    SelectValue* thermal_palette;
    FloatSliderEditableValue* thermal_depth_fade;
    FloatSliderEditableValue* thermal_main_coef;
    FloatSliderEditableValue* thermal_min_temp;
    FloatSliderEditableValue* thermal_ramp_shift;
    CheckboxValue* night_vision;
    // Forced-NVG look: device profile preset + tint picker + intensity/noise,
    // read live by the write paths (night_cfg_snapshot in PlayerModule.cpp).
    // NV color is a per-device Color32 in the item templates, not a mode enum.
    SelectValue* night_vision_profile;
    ColorpickerValue* night_vision_tint;
    FloatSliderEditableValue* night_vision_intensity;
    FloatSliderEditableValue* night_vision_noise_intensity;
    FloatSliderEditableValue* night_vision_noise_scale;
    CheckboxValue* no_visor;
    CheckboxValue* third_person;
    // Distance behind player (local -Z). Higher Y lifts camera out of head mesh.
    FloatSliderEditableValue* third_person_distance;
    FloatSliderEditableValue* third_person_height;

    // --- Misc exploits -------------------------------------------------------
    MenuSectionValue* section_player_misc_;
    CheckboxValue* far_reach;
    CheckboxValue* flares; // call airdrop on hotkey
    bool queue_call_airdrop = false;

    // Movement controls intentionally sit at the bottom of the Player card.
    MenuSectionValue* section_movement_;
    CheckboxValue* speed_hack;
    IntSliderEditableValue* speed;
    CheckboxValue* fly_hack;
    IntSliderEditableValue* fly_speed;
    int fly_up_key = VK_SPACE;
    int fly_down_key = VK_CONTROL;

    bool queue_add_exp = false;
    bool queue_add_fence_rep = false;
    bool queue_add_trader_rep = false;
    bool queue_set_skill = false;

    void add_exp_impl();

    void add_fence_rep_impl();

    void add_trader_rep_impl();

    void set_skill_impl();

    void sync_profile_mod_controls_lock();

    void sync_movement_controls_lock();

    void sync_vision_controls_lock();

    // Device-profile presets: switching the profile dropdown loads the
    // device's measured values over the sliders/picker; tweaks made after a
    // load are discarded by the next switch (see sync_vision_controls_lock).
    void apply_night_vision_profile(int index);
    void apply_thermal_profile(int index);

    // ---- Camera / vision helpers ------------------------------------------
    static Il2CppObject* try_get_camera_component(Il2CppObject* camera, const char* ns, const char* cls_name);

    // The NVG/thermal toggle is a full-screen effect written directly onto the
    // camera-side effect component: `_on` flips the shader global, and the tint /
    // ramp fields (constants::vision) are written straight onto the component and
    // pushed into the material with the parameterless ApplySettings /
    // SetMaterialProperties. No equipped device and no template -- the effect
    // renders with no goggles and no eyecup/vignette mask.
    static void apply_thermal(Il2CppObject* thermal, const bool on);

    // BSG.CameraEffects.NightVision is the camera-side NVG component, the sibling
    // of ThermalVision (both are fetched by CameraManager.InitCamera off the FPS
    // camera). Its On state lives in the private _on backing field -- set_On is
    // itself a bare field write -- and OnPreCull/OnPostRender gate the render
    // path on that byte. That byte is the toggle only; the tint fields are written
    // directly (no ApplyTemplate), so the material never renders black.
    static void apply_night_vision(Il2CppObject* night_vision_component, const bool on);

    // apply_visor writes VisorEffect.Intensity directly; it shares the
    // two-argument apply signature apply_vision_edge invokes through its
    // function pointer.
    static void apply_visor(Il2CppObject* visor, const bool remove);

    // RS backend: the live visor effect is the RenderStack image effect the
    // VisorEffectController fetched in its Initialize (GetImageEffect), NOT
    // the MonoBehaviour VisorEffect on the FPS camera -- writing the Mono
    // Intensity field is inert on RS builds. The controller's own
    // SetIntensity(float) writes the RS effect's <Intensity>k__BackingField
    // and its <IsEnabled> gate (49322 ISIL, VisorEffectController::
    // SetIntensity), so drive that, guarded on the wrapped _visorEffect
    // having been fetched (SetIntensity dereferences it unconditionally).
    static void apply_visor_rs(Il2CppObject* visor_controller, const bool remove);

    // ---- RenderStack ("RS") backend (Unity 6 / 1.3.5.0.48914+) --------------
    // On the RS camera path NightVision/ThermalVision are NOT MonoBehaviours on
    // the FPS camera; they are plain controllers owned by the camera manager's
    // effect controller (CameraManager._instance -> CameraManagerRs._effectController
    // -> EmptyEffectController._nightVisionController/_thermalVisionController), so
    // GetComponent cannot reach them and there is no `_on` field to write. The
    // controllers expose StartSwitch(bool) -- the interface toggle -- as their own
    // instant-set API; the wrapped Mono effect (_nightVisionEffect / _thermalVision)
    // then receives the same direct field writes as the Mono path. The visor takes
    // the same controller route (EmptyEffectController._visorEffectController ->
    // SetIntensity) since 49322; see apply_visor_rs.
    enum class vision_backend { unknown, mono, rs };

    // Resolve CameraManager._instance once and report which backend is live; on
    // `rs` it also fills the three effect controllers (night-vision, thermal,
    // visor; null on any miss). Class and field resolution are memoised, so the
    // per-frame cost is one static read and two klass compares.
    static vision_backend probe_vision_backend(Il2CppObject*& rs_night_vision, Il2CppObject*& rs_thermal,
        Il2CppObject*& rs_visor);

    static void apply_vision_rs(Il2CppObject* controller, const bool on);

    // nv_bug fix: the vision toggles are edge-triggered, not per-frame. ON
    // means "force the effect every frame"; OFF means "hands off the
    // component" -- write the neutral value once on the falling edge so a
    // forced effect does not linger, and never otherwise. The old call site
    // wrote `false`/`1.0f` here every frame with the toggle off, reverting
    // `_on`/`On` the same frame the game's own NV/Thermal path set them, so
    // real goggles never lit. forced_target keys the one-shot clear to the
    // exact component we forced, so a camera/raid change never clears a
    // fresh component the game's own path owns.
    struct vision_edge_latch {
        Il2CppObject* forced_target = nullptr;
        bool forced = false;
    };

    static void apply_vision_edge(Il2CppObject* target, const bool enabled, const bool neutral_value,
        vision_edge_latch& latch, void (*apply)(Il2CppObject*, const bool));

    vision_edge_latch thermal_latch_;
    vision_edge_latch night_vision_latch_;
    vision_edge_latch visor_latch_;

    // Last vision backend reported, so a backend switch (or first detection) is
    // logged once instead of every frame.
    vision_backend logged_backend_ = vision_backend::unknown;

    // dump: Player.get_CameraPosition() → Transform (backing field <CameraPosition>k__BackingField)
    static Il2CppObject* try_get_player_camera_position_transform(Il2CppObject* player);

    static void apply_point_of_view(Il2CppObject* player, const int pov,
        const float tp_distance, const float tp_height);

    static void apply_far_reach();

    static bool player_is_aiming(Il2CppObject* player);


    static void try_call_airdrop(Il2CppObjectInstance& game_world, Il2CppObject* local_player);


    void sync_god_mode_state();

    void application_update() override;

    void gameworld_update(const Il2CppClass* game_world_class, Il2CppObjectInstance game_world_instance,
        Il2CppObjectInstance main_player) override;

    void init() override;

    [[nodiscard]] bool is_active() const override {
        return god_mode->get_value() || semi_god_mode->get_value() || god_mode2->get_value()
            || infinite_stamina->get_value() || no_hunger_thirst->get_value() || instant_search->get_value()
            || double_search->get_value()
            || always_survive->get_value() || thermal_vision->get_value() || night_vision->get_value() || no_visor->get_value()
            || third_person->get_value() || far_reach->get_value() 
            || flares->get_value() || speed_hack->get_value() || fly_hack->get_value();
    }
};
