// Coverage for TarkovAddons/module/hotkey_input.h -- when a keystroke belongs
// to a hotkey, and when it belongs to whatever has the keyboard.
//
// WHY THIS EXISTS
//
// hotkeys::tick() reads GetAsyncKeyState, which is process-global and
// focus-blind. ',' is the big map's default toggle, so a comma typed into the
// item search box opened the map; and while the player was typing in another
// application with the game in the background, every binding fired.
//
// The header under test is three bools and an edge latch, which is exactly the
// shape this project lifts out of a .cpp so it can be checked without the game:
// the decision is a TRUTH TABLE, and a truth table is the one thing a source
// grep cannot check. The latch is here for the same reason -- "does a key held
// across a suppression window fire when control returns" is a sequence, not a
// line of code.
//
// WHAT THE ASSERTIONS ARE PROTECTING
//
//   - allowed() is true only when nothing is suppressing, and each of the three
//     causes suppresses ON ITS OWN. Three hand-written `if (x) return;` guards
//     would be the same behaviour and could each be deleted independently; this
//     table makes deleting any of the three fail by name.
//   - the DOWN edge is consumed while suppressed, so a key that was already
//     held when the rebind landed (or when the menu stole the keyboard) does not
//     fire on the frame that returns control. This is the half the old code got
//     wrong: it returned BEFORE latching, so the first frame after the rebind
//     saw a fresh press.
//
// NEGATIVE-CONTROLLED 2026-10-30, five mutations of hotkey_input.h, each failing
// by name and none of them a one-character mutation of a tautology:
//   - `return !rebind_armed && !text_input && foreground;` -> drop `!rebind_armed`
//   - ... -> drop `!text_input`
//   - ... -> drop `foreground`
//   - take_press: move `latched = true;` below `return gate.allowed();` (the
//     pre-fix shape, where a suppressed press is not latched)
//   - take_press: return true without consulting the gate

#include <iostream>

#include "../../TarkovAddons/module/hotkey_input.h"

namespace hi = hotkey_input;

static int g_pass = 0;
static int g_fail = 0;

static void check(const bool condition, const char* what) {
    if (condition) ++g_pass;
    else {
        ++g_fail;
        std::cout << "  FAIL: " << what << "\n";
    }
}

static hi::state make(const bool rebind, const bool text, const bool foreground) {
    hi::state s;
    s.rebind_armed = rebind;
    s.text_input = text;
    s.foreground = foreground;
    return s;
}

int main() {
    // ---- 1. the baseline ------------------------------------------------------
    {
        // A default-constructed state must ALLOW: every caller that has nothing
        // to say about the keyboard leaves the bindings working.
        const hi::state nothing;
        check(nothing.allowed(), "a state with nothing set allows the keystroke");
        check(!nothing.rebind_armed && !nothing.text_input && nothing.foreground,
            "the defaults are 'not rebinding, no text field, we have focus'");
    }

    // ---- 2. each cause suppresses ON ITS OWN ----------------------------------
    {
        check(!make(true, false, true).allowed(), "an armed rebind suppresses on its own");
        check(!make(false, true, true).allowed(), "a text field suppresses on its own");
        check(!make(false, false, false).allowed(), "another process having focus suppresses on its own");
    }

    // ---- 3. the whole truth table ---------------------------------------------
    //
    // Eight rows, and exactly one of them allows. Counted rather than listed as
    // eight asserts so a future "add a cause" cannot silently also make a row
    // that used to suppress allow again.
    {
        int allowed_rows = 0;
        for (int mask = 0; mask < 8; ++mask) {
            const bool rebind = (mask & 1) != 0;
            const bool text = (mask & 2) != 0;
            const bool foreground = (mask & 4) != 0;
            if (make(rebind, text, foreground).allowed()) ++allowed_rows;
            const bool expected = !rebind && !text && foreground;
            check(make(rebind, text, foreground).allowed() == expected,
                "every row of the three-cause truth table agrees with its own definition");
        }
        check(allowed_rows == 1, "exactly one of the eight states allows a keystroke");
    }

    // ---- 4. the edge fires once ----------------------------------------------
    {
        const hi::state open;
        bool latched = false;
        check(hi::take_press(false, latched, open) == false, "a released key does not fire");
        check(hi::take_press(true, latched, open) == true, "the first frame of a press fires");
        check(hi::take_press(true, latched, open) == false, "holding the key does not repeat");
        check(hi::take_press(true, latched, open) == false, "still held, still silent");
        check(hi::take_press(false, latched, open) == false, "release is silent");
        check(hi::take_press(true, latched, open) == true, "pressing again fires again");
    }

    // ---- 5. a suppressed press is CONSUMED ------------------------------------
    //
    // The old shape returned before latching, so this sequence ended in a
    // teleport: the rebind lands, the key is still held, and the next tick sees
    // a press it has never seen before.
    {
        bool latched = false;
        const hi::state rebinding = make(true, false, true);
        check(hi::take_press(true, latched, rebinding) == false, "a press during a rebind does not fire");
        check(latched, "...but it IS latched, so it cannot fire later either");

        // The rebind lands on this frame; the key has not been released.
        const hi::state open;
        check(hi::take_press(true, latched, open) == false,
            "a key still held when the rebind lands does not fire on the frame control returns");

        // Released and pressed again: that is a new keystroke and it fires.
        check(hi::take_press(false, latched, open) == false, "the release is silent");
        check(hi::take_press(true, latched, open) == true, "a fresh press afterwards does fire");
    }

    // ---- 6. the same for a text field and for lost focus ----------------------
    //
    // Same shape, different cause, because the three causes reach take_press by
    // different routes in hotkeys::tick and one of them being wired and another
    // forgotten is exactly the defect this file exists to catch.
    {
        for (const hi::state& closed : {make(false, true, true), make(false, false, false)}) {
            bool latched = false;
            check(hi::take_press(true, latched, closed) == false, "a press while suppressed does not fire");
            const hi::state open;
            check(hi::take_press(true, latched, open) == false,
                "and it does not fire when the suppression ends while the key is held");
            check(hi::take_press(false, latched, open) == false, "release");
            check(hi::take_press(true, latched, open) == true, "a new press does");
        }
    }

    // ---- 7. the latch is per key ----------------------------------------------
    //
    // tick() keeps one latch per key code, so two bound keys must not share
    // state: pressing one must not swallow the other.
    {
        const hi::state open;
        bool comma = false;
        bool f2 = false;
        check(hi::take_press(true, comma, open) == true, "the first key fires");
        check(hi::take_press(true, f2, open) == true, "a different key fires on the same frame");
        check(hi::take_press(true, comma, open) == false, "and the first key still does not repeat");
    }

    // ---- 8. the published flag ------------------------------------------------
    //
    // The one piece of cross-thread state here. It must start FALSE: a build
    // that never published anything must not leave every hotkey dead.
    {
        check(!hi::text_input_active.load(), "no text field until the render thread says so");
        hi::text_input_active.store(true);
        check(hi::text_input_active.load(), "the flag the render thread publishes is the one tick reads");
        hi::text_input_active.store(false);
        check(!hi::text_input_active.load(), "and clearing it puts the bindings back");
    }

    std::cout << (g_fail ? "FAILED " : "ok ") << (g_pass + g_fail)
              << " assertions, " << g_fail << " failed\n";
    return g_fail ? 1 : 0;
}
