// Portable test for fast_actions.h -- the arithmetic and on/off decision behind
// the Player Actions card (PlayerActionsModule): per-action multipliers for the
// hands animation speed parameters, the inventory mag load/unload ctor argument
// and the quest plant/marker timer.
//
// This header has no IL2CPP, no Win32 and no ImGui, so it is included directly
// rather than copied -- the point of lifting it out of the module was that the
// scaling decisions are the one part of the feature that can be checked without
// the game. The hooks that call it (PlayerActionsModule.h) are NOT covered here.
//
// The properties that actually matter, in the order they would bite:
//
//   1. 1.0 is exactly "off". The sync unhooks at 1.0 and the game must run at
//      its own speed -- a scale function that touches the value at 1.0 makes the
//      unhooked state still-modded.
//   2. N means exactly N times the game's own value. Both scale functions are
//      specified against the game's formula, not invented here: the animator
//      parameters are multipliers the game already feeds with skill-scaled
//      values, and the mag load/unload per-round delay is proportional to the
//      ctor argument, so "Nx" is multiply for the former and divide for the
//      latter. A swap between the two is the most likely wrong implementation
//      and it still "works" -- it is just 25x slower instead of 5x faster.
//   3. Typed values outside the slider range are clamped. The control is an
//      editable textbox; "1000" must not produce a 1000x animator speed.
//   4. Every guard fails OPEN. NaN, non-positive base, multiplier below 1 --
//      all forward the game's own value. A negative result here reaches
//      Task.Delay, which throws, or an animator, which freezes.
//
// NEGATIVE CONTROL, because a checker that cannot fail is worse than no checker
// (AGENTS.md). Each mutation below was applied to fast_actions.h on 2026-11-05
// and the ones marked [fails] were observed to fail THIS case, by name:
//
//   [fails] active(): `mult > 1.0f` -> `mult >= 1.0f` -- the off state becomes
//           hooked; caught by active(1.0f).
//   [fails] active(): `mult > 1.0f` -> `mult > 0.0f` -- 0.5 becomes "active";
//           caught by !active(0.5f).
//   [fails] scale_param(): `base * clamp_mult(mult)` -> `base * mult` (clamp
//           deleted) -- caught by scale_param(1, 100) == k_max.
//   [fails] scale_param(): `!(base > 0.0f)` guard deleted -- caught by
//           scale_param(-2, 5) == -2.
//   [fails] scale_duration(): `seconds / clamp_mult(mult)` ->
//           `seconds * clamp_mult(mult)` -- multiply instead of
//           divide; caught by scale_duration(1, 5) == 0.2f.
//   [fails] scale_duration(): clamp deleted (same edit as above) -- caught by
//           scale_duration(1, 100) == 0.1f.
//   [fails] scale_duration(): `!(seconds > 0.0f)` guard deleted --
//           caught by scale_duration(-1, 5) == -1.
//
// NOT a control, and it is worth saying why: deleting the `!active(mult)` early
// return in scale_param is UNOBSERVABLE at mult == 1.0 (base * 1 == base, even
// unclamped) and is caught only by the NaN cases, where base * NaN is NaN. The
// 1.0-identity assertions below pin the contract for the off state, but the
// mutation that would break it lives in the hook wiring (a hook installed while
// inactive), which this file cannot reach -- that half of the contract is the
// sync's `want` argument, reviewed by eye in PlayerActionsModule.h.

#include <cstdio>
#include <limits>

#include "../../TarkovAddons/module/fast_actions.h"

namespace {

using fast_actions::active;
using fast_actions::clamp_mult;
using fast_actions::k_max;
using fast_actions::k_min;
using fast_actions::scale_duration;
using fast_actions::scale_param;

int failures = 0;

void check(const bool ok, const char* what) {
    if (!ok) { std::printf("  FAIL  %s\n", what); ++failures; }
    else     { std::printf("  ok    %s\n", what); }
}

void check_near(const float got, const float want, const char* what) {
    // Every value chosen below is exactly representable in binary (powers of
    // two, or products of values that divide exactly), so the comparison is
    // exact on purpose: a tolerance would let a clamp that is merely NEAR the
    // cap pass. scale_duration(1, 5) == 0.2f holds exactly because IEEE
    // division is correctly rounded, the same rounding the literal got.
    if (got == want) { std::printf("  ok    %s\n", what); }
    else { std::printf("  FAIL  %s (got %.9f, want %.9f)\n", what, got, want); ++failures; }
}

} // namespace

int main() {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    std::printf("fast_actions tests (range %.1f .. %.1f)\n\n", k_min, k_max);

    // ---- (1) 1.0 is exactly "off" ------------------------------------------
    check(!active(1.0f), "active: exactly 1.0 is off");
    check(!active(0.5f), "active: below 1.0 is off -- the slider cannot request a slowdown");
    check(!active(0.0f), "active: 0 is off");
    check(!active(-3.0f), "active: negative is off");
    check(!active(nan), "active: NaN is off (poisoned config fails into no change)");
    check(active(1.001f), "active: anything above 1.0 is on");
    check(active(5.0f), "active: 5 is on");

    // ---- (2) N means exactly N times the game's value ----------------------
    // Animator parameters multiply...
    check_near(scale_param(1.0f, 5.0f), 5.0f, "scale_param: unskilled base 1 at 5x is 5");
    check_near(scale_param(1.5f, 2.0f), 3.0f, "scale_param: skill base 1.5 at 2x is 3");
    check_near(scale_param(2.0f, 1.0f), 2.0f, "scale_param: 1.0 forwards the game's own value");
    check_near(scale_param(2.0f, 0.5f), 2.0f, "scale_param: below-1 multiplier is off, not 0.5x");
    // ...the mag load/unload ctor argument divides.
    check_near(scale_duration(1.0f, 5.0f), 0.2f, "scale_duration: 5x divides the per-round delay by 5");
    check_near(scale_duration(2.0f, 4.0f), 0.5f, "scale_duration: 2.0 at 4x is 0.5");
    check_near(scale_duration(0.25f, 2.0f), 0.125f, "scale_duration: exact division at the low end");
    check_near(scale_duration(2.0f, 1.0f), 2.0f, "scale_duration: 1.0 forwards the game's own value");
    check_near(scale_duration(2.0f, 0.5f), 2.0f, "scale_duration: below-1 multiplier is off");
    // ...and so does the quest plant timer, which is a duration in seconds
    // (HandlerPlantAction._plantingTime). Same rule, so the same function.
    check_near(scale_duration(5.0f, 5.0f), 1.0f, "scale_duration: a 5 s plant at 5x is 1 s");

    // ---- (3) typed values outside the slider range clamp --------------------
    check_near(scale_param(1.0f, 100.0f), k_max, "scale_param: 100 typed clamps to k_max");
    check_near(scale_param(1.0f, 1.0e9f), k_max, "scale_param: absurd typed value clamps to k_max");
    check_near(scale_param(1.0f, nan), 1.0f, "scale_param: NaN multiplier forwards base");
    check_near(scale_duration(1.0f, 100.0f), 0.1f, "scale_duration: 100 typed clamps to /k_max");
    check_near(scale_duration(1.0f, 1.0e9f), 0.1f, "scale_duration: absurd typed value clamps to /k_max");
    check_near(scale_duration(0.5f, nan), 0.5f, "scale_duration: NaN multiplier forwards base");
    check_near(clamp_mult(50.0f), k_max, "clamp_mult: above range -> k_max");
    check_near(clamp_mult(-5.0f), k_min, "clamp_mult: below range -> k_min");

    // ---- (4) every guard fails open -----------------------------------------
    check_near(scale_param(0.0f, 5.0f), 0.0f, "scale_param: zero base is passed through");
    check_near(scale_param(-2.0f, 5.0f), -2.0f, "scale_param: negative base is passed through, not scaled");
    check_near(scale_duration(0.0f, 5.0f), 0.0f, "scale_duration: zero base is passed through");
    check_near(scale_duration(-1.0f, 5.0f), -1.0f,
        "scale_duration: negative base is passed through -- Task.Delay would throw on the result");

    std::printf("\n%s\n", failures == 0 ? "ALL PASSED" : "FAILURES PRESENT");
    return failures == 0 ? 0 : 1;
}
