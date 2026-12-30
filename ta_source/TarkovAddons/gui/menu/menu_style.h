#pragma once

// The part of menu.h that imgui_addons.h needs, and nothing else.
//
// Why this header exists
// ----------------------
// imgui_addons.h used to include menu.h for six symbols: four palette constants,
// with_alpha, and get_scale_factor. menu.h in turn includes three ImGui *backend*
// headers -- imgui_impl_win32.h, imgui_impl_dx11.h and imgui_impl_dx12.h -- which
// no caller of a palette constant needs. imgui_addons.h is reached by 49 of the
// project's 71 first-party translation units, so all three backends were being
// parsed 49 times over, and menu.h itself by 55.
//
// None of that is a correctness problem. It is purely rebuild cost: every edit to
// a backend header, or to anything menu.h includes, invalidated all of them.
//
// get_scale_factor is only *declared* here; it is defined in menu.cpp, because it
// reads live UI state. That is fine for a header dependency -- a declaration is
// all a caller needs -- but it does mean imgui_addons.cpp still links against
// menu.cpp. The win is in what has to be parsed, not in what has to be linked.

#include "imgui.h"

namespace menu {

    float get_scale_factor();
    float get_menu_zoom();
    float get_menu_scale_factor();
    float get_overlay_text_scale();
    bool high_contrast_enabled();

    // JetBrains Mono, the numeric face. Declared HERE rather than in menu.h
    // for the reason this header exists at all: imgui_addons.h needs it to
    // push the face around a slider readout, and imgui_addons.h includes
    // this header precisely so it does not have to include menu.h -- which
    // pulls in three ImGui *backend* headers that no caller of a palette
    // constant or a font pointer needs. menu.h includes this one, so every
    // caller that sees get_mono_font() through menu.h sees it too.
    //
    // Null when the face is not embedded. PushFont(nullptr) asserts, so go
    // through imgui_addons::push_mono_font() rather than calling this raw.
    ImFont* get_mono_font();

    namespace palette {
        // Glacier Slate: midnight navy surfaces with a single icy-cyan
        // selection accent and a soft periwinkle secondary. No warm reds or
        // yellows in the shell; surfaces stay cool and low-glare so the game
        // world behind the floating panel remains readable.
        inline ImVec4 accent = ImVec4(0.400f, 0.851f, 0.910f, 1.000f);   // #66D9E8
        inline ImVec4 accent2 = ImVec4(0.561f, 0.635f, 1.000f, 1.000f);  // #8FA2FF
        inline ImVec4 bg = ImVec4(0.043f, 0.051f, 0.071f, 1.000f);       // #0B0D12
        inline ImVec4 surface = ImVec4(0.078f, 0.090f, 0.118f, 1.000f);  // #14171E
        inline ImVec4 surface2 = ImVec4(0.114f, 0.129f, 0.165f, 1.000f); // #1D212A
        inline ImVec4 line = ImVec4(0.188f, 0.216f, 0.267f, 1.000f);     // #303744
        inline ImVec4 txt = ImVec4(0.933f, 0.949f, 0.969f, 1.000f);      // #EEF2F7
        inline ImVec4 muted = ImVec4(0.596f, 0.643f, 0.702f, 1.000f);    // #98A4B3
        inline void set_high_contrast(bool enabled) {
            accent = enabled ? ImVec4(0.514f, 0.914f, 0.961f, 1.f) : ImVec4(0.400f, 0.851f, 0.910f, 1.f);
            accent2 = enabled ? ImVec4(0.686f, 0.753f, 1.000f, 1.f) : ImVec4(0.561f, 0.635f, 1.000f, 1.f);
            bg = enabled ? ImVec4(0.024f, 0.031f, 0.047f, 1.f) : ImVec4(0.043f, 0.051f, 0.071f, 1.f);
            surface = enabled ? ImVec4(0.063f, 0.078f, 0.102f, 1.f) : ImVec4(0.078f, 0.090f, 0.118f, 1.f);
            surface2 = enabled ? ImVec4(0.094f, 0.118f, 0.153f, 1.f) : ImVec4(0.114f, 0.129f, 0.165f, 1.f);
            line = enabled ? ImVec4(0.294f, 0.345f, 0.420f, 1.f) : ImVec4(0.188f, 0.216f, 0.267f, 1.f);
            txt = enabled ? ImVec4(1.f, 1.f, 1.f, 1.f) : ImVec4(0.933f, 0.949f, 0.969f, 1.f);
            muted = enabled ? ImVec4(0.761f, 0.816f, 0.867f, 1.f) : ImVec4(0.596f, 0.643f, 0.702f, 1.f);
        }
    } // namespace palette

    inline ImVec4 with_alpha(ImVec4 c, float a) {
        c.w = a;
        return c;
    }

} // namespace menu
