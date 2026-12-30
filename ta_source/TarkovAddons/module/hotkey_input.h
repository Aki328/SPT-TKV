#pragma once

#include <atomic>

// WHEN A KEYSTROKE IS NOT OURS.
//
// hotkeys::tick() dispatches on GetAsyncKeyState, which answers two questions
// that are not the one being asked: it is PROCESS-GLOBAL (it reports a key as
// down no matter who owns the keyboard focus) and it is EDGE-LATCHED only by
// our own map. So a ',', which is the big map's default toggle, fired the map
// while it was being typed into the item search box, and every binding fired
// while the player was typing in another application with the game in the
// background.
//
// Three causes are detectable from inside the process, and each one is a
// separate reason to ignore the keystroke:
//
//   rebind_armed -- draw_keybind_button() is waiting for the next key to become
//     a binding. That key must not ALSO toggle the feature it is being bound to.
//     The old code returned early here, which meant the edge was never latched:
//     a key still held when the rebind landed fired immediately afterwards.
//
//   text_input -- an ImGui text field has the keyboard. io.WantTextInput is
//     published from the render thread after ImGui::NewFrame(), and the widgets
//     that can raise it are the quick-search palette, the item search, the
//     handbook category search, the sidequest picker and the minimap's symbol
//     textboxes. io.WantCaptureKeyboard was rejected as the signal: it is also
//     true whenever any menu item is active, which is most of the time the menu
//     is open, and the hotkeys are supposed to work with the menu open.
//
//   foreground -- the foreground window belongs to another process. The game
//     keeps presenting and the overlay keeps drawing while the player alt-tabs
//     to type elsewhere, so nothing else in the render path notices.
//
// WHAT THIS DOES NOT COVER, stated rather than implied: the game's OWN text
// fields (the flea market search, the chat box). They are managed UI, they
// consume keys through Unity's input system rather than through ImGui, and
// there is no cheap read that says "a game widget currently wants text". A key
// bound to a hotkey and typed into one of those still does both things.
//
// The big map is the one binding that has a cheap answer anyway: its search-box
// collisions are out of a raid (stash, flea market, handbook), and out of a raid
// the map is a menu browser rather than a live map -- so register_map() gives it
// a can_enable of game_state::is_in_raid and the key does nothing there. That is
// a property of THAT binding, not of this gate, and it does not extend to the
// in-raid inventory search box.
//
// No <Windows.h> on purpose: the decision is a truth table over three bools,
// and tools/harness/test_hotkey_input.cpp compiles THIS header to check it.

namespace hotkey_input {
    // Written by the RENDER thread (dxhook::draw_imgui, immediately after
    // ImGui::NewFrame) and read by the GAME thread in hotkeys::tick(). Relaxed
    // both ways: it is a single boolean whose worst outcome is one keystroke
    // handled a frame late, and nothing else is published behind it.
    inline std::atomic<bool> text_input_active{ false };

    struct state {
        bool rebind_armed = false;
        bool text_input = false;
        // Defaults to TRUE so a caller that cannot tell -- and a default-
        // constructed state in the harness -- is "nothing is suppressing us".
        // The one place this is decided against silence is hotkeys::tick, which
        // sets it from GetForegroundWindow() every tick.
        bool foreground = true;

        [[nodiscard]] constexpr bool allowed() const noexcept {
            return !rebind_armed && !text_input && foreground;
        }
    };

    // True exactly once per DOWN edge, and only when the gate allows it.
    //
    // The edge is CONSUMED even when the gate refuses it, and that is the whole
    // point of taking the latch here rather than testing `down` separately: a
    // key held down across a suppression window (typing in another application,
    // or binding it) must not fire the moment control comes back. The old
    // tick() only latched on the frame it dispatched, so a held key fired on
    // every frame the gate would have opened.
    constexpr bool take_press(const bool down, bool& latched, const state& gate) noexcept {
        if (!down) {
            latched = false;
            return false;
        }
        if (latched)
            return false;
        latched = true;
        return gate.allowed();
    }
} // namespace hotkey_input
