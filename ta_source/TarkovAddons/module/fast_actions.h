#pragma once
#include <algorithm>

// The arithmetic and the on/off decision behind the Player Actions card
// (PlayerActionsModule): per-action multipliers for the hands animation speed
// parameters, the inventory magazine load/unload cooldown and the quest
// plant/marker timer. The direction differs by what is being scaled, and this is
// the one place it is decided:
//
//   * the animator parameters are a SPEED the game multiplies with -> multiply
//     (scale_param), so 5 stays 5.
//   * the magazine per-round delay and _plantingTime are DURATIONS the game
//     waits out -> divide (scale_duration), so 5 turns 5 s into 1 s. A duration
//     is never lengthened by a slider: k_min is 1.0 and 1.0 is off.
//
// No il2cpp, no Win32, no ImGui -- this is a pure function of (base value, user
// multiplier), which is why it lives here rather than inside the hook namespace.
// The hooks that call it (PlayerActionsModule.h) are NOT covered by the harness;
// what is covered is "does multiplier N mean exactly N times the game's own
// speed, and does 1.0 mean no change at all".
//
// What is being scaled, per action (build 1.3.0.1.48558, ISIL references):
//
//   hands actions (heal, reload, draw, holster, jam repair) are paced by four
//   animator parameters the game itself uses for skill bonuses:
//
//     FirearmsAnimator.SetSpeedParameters(reload = 1, draw = 1)
//        set on weapon equip from skill data (Player/FirearmController.txt:8692),
//        reset to (1,1) on holster (:8783). Drives reload and weapon-swap state
//        speed. PlayerAnimator.SetSpeedParameters is the body-side mirror (:8756).
//     FirearmsAnimator.SetUseTimeMultiplier(speed)
//        set by MedsController setup (:4001) and by MedsInHandsOperation per body
//        part (:2686). Drives the med-use animation the heal application is
//        gated on.
//     ObjectInHandsAnimator.SetAnimationSpeed(speed)
//        per-operation show/hide speed (weapon holster via FirearmController,
//        meds spawn/drop via MedsController). Inherited by FirearmsAnimator.
//     FirearmsAnimator.SetMalfRepairSpeed(fix = 1)
//        zero game callers in this build; the jam-repair state speed reads the
//        parameter at its controller default of 1. Pushed once per
//        SetSpeedParameters call while the multiplier is > 1 (chained, from the
//        hook), which is the only moment that matters because the value is never
//        re-applied afterwards.
//
//   inventory magazine load/unload (dragging ammo to/from a mag in raid) paces
//   rounds with a plain Task.Delay -- LoadMagazineProcess.<LoadProcess>g__CoolDown|
//   18_0 is Task.Delay((int)(_cooldown * 1000)), and _cooldown derives from the
//   loadOneAmmoSpeed ctor argument (Player_NestedType_PlayerInventoryController_
//   NestedType_LoadMagazineProcess.txt:1848). UnloadMagazineProcess is the same
//   shape. Scaling the ctor argument scales every round's delay.
//
// Every guard fails OPEN, returning the game's own value untouched. That is the
// same contract as survival_clamp.h: a speed hook that fires on a bad read makes
// the game visibly wrong (Task.Delay throws on a negative delay; an animator
// speed of NaN freezes the hands), whereas passing the original value through is
// exactly what the unmodded game would have done.

namespace fast_actions {

// The range every multiplier slider on the card exposes. The UI control is an
// editable slider, so values outside this range can be TYPED; every scale
// function clamps here because this is the one place the range decision lives.
inline constexpr float k_min = 1.0f;
inline constexpr float k_max = 10.0f;

// Exactly 1.0 is "off": the sync unhooks at that point and the game runs at its
// own speed. The slider bottoms out at 1.0, so 1.0 is the only reachable off
// state. NaN compares false everywhere, so a poisoned config value lands on
// "no change" rather than on a hook with a NaN multiplier.
inline constexpr bool active(const float mult) { return mult > 1.0f; }

inline float clamp_mult(const float mult) { return (std::max)(k_min, (std::min)(mult, k_max)); }

// Animator speed parameters: `base` is the game's own skill-scaled value (1.0
// unskilled, higher with reload/heal skill bonuses), the hook forwards
// base * mult. base <= 0 is passed through: the setters also carry control
// values the game expects verbatim, and a non-positive speed has no meaningful
// "faster".
inline float scale_param(const float base, const float mult) {
    if (!active(mult)) return base;
    if (!(base > 0.0f)) return base;
    return base * clamp_mult(mult);
}

// A DURATION the game waits out or paces against, in the same units the game
// uses (seconds for the plant timer, a per-round delay for the magazine ctor).
// Two consumers:
//
//   * LoadMagazineProcess / UnloadMagazineProcess ctor: the per-round delay is
//     proportional to the ctor argument.
//   * HandlerPlantAction._plantingTime: the quest "place the item / marker
//     here" zone reads it for BOTH the on-screen countdown and the plant
//     state's own timer.
//
// "N times faster" divides, so the result can never go negative or NaN from the
// multiplier: both inputs are checked > 0 first. That guard is load-bearing --
// Task.Delay throws ArgumentOutOfRange on a negative delay, and a plant state
// with a non-positive duration completes on its first tick or never.
inline float scale_duration(const float seconds, const float mult) {
    if (!active(mult)) return seconds;
    if (!(seconds > 0.0f)) return seconds;
    return seconds / clamp_mult(mult);
}

} // namespace fast_actions
