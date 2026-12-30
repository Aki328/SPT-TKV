#pragma once

#include <array>

#include "imgui.h"
#include "menu_style.h"

// The three ImGui *backend* headers used to be included here. Nothing in
// this header referenced any of them, and the only translation unit that
// does -- gui/dxhook/dxhook.cpp, which initialises whichever backend the
// game is using -- now includes them directly. They were being parsed by
// 36 translation units that had no use for them.

namespace menu {
    float get_width();
    float get_height();
    float get_hud_font_size();
    ImFont* get_hud_font();
    // JetBrains Mono at HUD size, for overlay text that is pure numbers (the
    // ammo block). Null when not embedded -- see the note on get_mono_font().
    ImFont* get_hud_mono_font();
    ImFont* get_bold_font();
    // get_mono_font() (the numeric face) is declared in menu_style.h, which
    // this header includes, and in the namespace below -- see the note there
    // for why it does not live here.
    bool is_active();
    // True while the menu window is on screen, INCLUDING the close fade. dxhook
    // uses it for input routing so a click during the fade cannot reach the game;
    // overlays use it to stay hidden until the fade has actually finished.
    bool is_visible();
    // True while the Big Map overlay is switched on. dxhook uses it, together with
    // is_visible(), to keep game input away from the map while it is open.
    bool big_map_is_open();
    void setup();
    void draw();

    // WHICH CARD IS BEING DRAWN RIGHT NOW, so an exception thrown inside draw() can be
    // reported against the card rather than against "menu::draw".
    //
    // WHY THIS IS A GLOBAL AND NOT A PARAMETER. The throw happens anywhere below a card:
    // in its ConfigValue draws, in prepare_menu_draw, in draw_menu_extra, or -- the case
    // that actually happened -- in the m->draw_overlay() dispatch that runs after the card
    // loop. Threading a "current card" parameter through all of that means changing every
    // frame of the menu and every card's signature to serve a diagnostic. A file-scope
    // string set immediately before each card costs one assignment and touches nothing.
    //
    // WHY IT IS SAFE. One writer and one reader, both on the render thread, both inside the
    // same draw_imgui() call -- the writer during the draw, the reader in the catch that
    // unwinds out of it. No lock, no atomic, and no cross-thread reader exists. It is
    // deliberately NOT reset on the way out of a card: if the card throws, the reset is
    // skipped by the unwind, and that skip is the entire point -- the reader must still see
    // the name of the card that threw.
    //
    // The pointed-to string must outlive the frame. Every caller passes either a string
    // literal or Module::name's c_str(), and a Module outlives every frame it draws in.
    //
    // WHY TWO SETTERS AND NOT ONE. The first version passed Module::name for both the card
    // loop and the m->draw_overlay() dispatch, so a throw in either reported as just "ESP"
    // -- and those are completely different code. The card's body draws ConfigValues and
    // nothing else; the dispatch runs every frame whether or not the menu is open and is
    // where all the managed reads live. A label that cannot tell them apart is not a label,
    // it is a coincidence, and the run on 2026-10-04 14:27 proved it: it said "ESP" and the
    // only way to tell which half that was, was to reason that the card cannot throw at all.
    const char* draw_stage();
    void set_draw_stage(const char* stage);
    // "<module> card" -- set before draw_card(), i.e. the menu's own card body.
    void set_draw_stage_card(const char* module);
    // "<module>::draw_overlay" -- set before the per-frame dispatch in draw()'s tail.
    void set_draw_stage_overlay(const char* module);

    // Which cards are folded lives in card_fold_state.h, not here: it has no
    // ImGui dependency, it is written to and read from the config file by
    // ConfigModule, and keeping it out of this header is what lets
    // tools/harness test the file format for real.

    constexpr std::array<const char*, 165> KeyNames = {
        "Unknown",
        "LBUTTON",
        "RBUTTON",
        "CANCEL",
        "MBUTTON",
        "XBUTTON1",
        "XBUTTON2",
        "Unknown",
        "BACK",
        "TAB",
        "Unknown",
        "Unknown",
        "CLEAR",
        "RETURN",
        "Unknown",
        "Unknown",
        "SHIFT",
        "CONTROL",
        "MENU",
        "PAUSE",
        "CAPITAL",
        "KANA",
        "Unknown",
        "JUNJA",
        "FINAL",
        "KANJI",
        "Unknown",
        "ESCAPE",
        "CONVERT",
        "NONCONVERT",
        "ACCEPT",
        "MODECHANGE",
        "SPACE",
        "PRIOR",
        "NEXT",
        "END",
        "HOME",
        "LEFT",
        "UP",
        "RIGHT",
        "DOWN",
        "SELECT",
        "PRINT",
        "EXECUTE",
        "SNAPSHOT",
        "INSERT",
        "DELETE",
        "HELP",
        "0",
        "1",
        "2",
        "3",
        "4",
        "5",
        "6",
        "7",
        "8",
        "9",
        "Unknown",
        "Unknown",
        "Unknown",
        "Unknown",
        "Unknown",
        "Unknown",
        "Unknown",
        "A",
        "B",
        "C",
        "D",
        "E",
        "F",
        "G",
        "H",
        "I",
        "J",
        "K",
        "L",
        "M",
        "N",
        "O",
        "P",
        "Q",
        "R",
        "S",
        "T",
        "U",
        "V",
        "W",
        "X",
        "Y",
        "Z",
        "LWIN",
        "RWIN",
        "APPS",
        "Unknown",
        "SLEEP",
        "NUMPAD0",
        "NUMPAD1",
        "NUMPAD2",
        "NUMPAD3",
        "NUMPAD4",
        "NUMPAD5",
        "NUMPAD6",
        "NUMPAD7",
        "NUMPAD8",
        "NUMPAD9",
        "MULTIPLY",
        "ADD",
        "SEPARATOR",
        "SUBTRACT",
        "DECIMAL",
        "DIVIDE",
        "F1",
        "F2",
        "F3",
        "F4",
        "F5",
        "F6",
        "F7",
        "F8",
        "F9",
        "F10",
        "F11",
        "F12",
        "F13",
        "F14",
        "F15",
        "F16",
        "F17",
        "F18",
        "F19",
        "F20",
        "F21",
        "F22",
        "F23",
        "F24",
        "Unknown",
        "Unknown",
        "Unknown",
        "Unknown",
        "Unknown",
        "Unknown",
        "Unknown",
        "Unknown",
        "NUMLOCK",
        "SCROLL",
        "OEM_NEC_EQUAL",
        "OEM_FJ_MASSHOU",
        "OEM_FJ_TOUROKU",
        "OEM_FJ_LOYA",
        "OEM_FJ_ROYA",
        "Unknown",
        "Unknown",
        "Unknown",
        "Unknown",
        "Unknown",
        "Unknown",
        "Unknown",
        "Unknown",
        "LSHIFT",
        "RSHIFT",
        "LCONTROL",
        "RCONTROL",
        "LMENU",
        "RMENU"};

    inline void theme() {
        ImGuiStyle& style = ImGui::GetStyle();

        style.Alpha = 1.0f;
        style.DisabledAlpha = 0.6000000238418579f;
        style.WindowPadding = ImVec2(8.0f, 8.0f);
        style.WindowRounding = 10.0f;
        style.WindowBorderSize = 0.0f;
        style.WindowMinSize = ImVec2(32.0f, 32.0f);
        style.WindowTitleAlign = ImVec2(0.5f, 0.5f);
        style.WindowMenuButtonPosition = ImGuiDir_Left;
        style.ChildRounding = 5.0f;
        style.ChildBorderSize = 1.0f;
        style.PopupRounding = 10.0f;
        style.PopupBorderSize = 0.0f;
        style.FramePadding = ImVec2(4.0f, 3.0f);
        style.FrameRounding = 5.0f;
        style.FrameBorderSize = 0.0f;
        style.ItemSpacing = ImVec2(8.0f, 6.0f);
        style.ItemInnerSpacing = ImVec2(4.0f, 4.0f);
        style.CellPadding = ImVec2(4.0f, 2.0f);
        style.IndentSpacing = 21.0f;
        style.ColumnsMinSpacing = 6.0f;
        style.ScrollbarSize = 14.0f;
        style.ScrollbarRounding = 9.0f;
        style.GrabMinSize = 10.0f;
        style.GrabRounding = 5.0f;
        style.TabRounding = 5.0f;
        style.TabBorderSize = 0.0f;
        style.TabCloseButtonMinWidthSelected = 0.0f;
        style.TabCloseButtonMinWidthUnselected = 0.0f;
        style.ColorButtonPosition = ImGuiDir_Right;
        style.ButtonTextAlign = ImVec2(0.5f, 0.5f);
        style.SelectableTextAlign = ImVec2(0.0f, 0.0f);

        style.Colors[ImGuiCol_Text] = ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
        style.Colors[ImGuiCol_TextDisabled] = ImVec4(125 / 255.f, 125 / 255.f, 125 / 255.f, 255 / 255.f);
        style.Colors[ImGuiCol_WindowBg] = ImVec4(0.03921568766236305f, 0.03921568766236305f, 0.03921568766236305f,
            1.0f);
        style.Colors[ImGuiCol_ChildBg] = ImVec4(0.05490196123719215f, 0.05490196123719215f, 0.05490196123719215f, 1.0f);
        style.Colors[ImGuiCol_PopupBg] = ImVec4(0.0784313753247261f, 0.0784313753247261f, 0.0784313753247261f,
            0.8583691120147705f);
        style.Colors[ImGuiCol_Border] = ImVec4(0.0f, 0.0f, 0.0f, 1.0f);
        style.Colors[ImGuiCol_BorderShadow] = ImVec4(0.0f, 0.0f, 0.0f, 0.6995707750320435f);
        style.Colors[ImGuiCol_FrameBg] = ImVec4(0.05490196123719215f, 0.05490196123719215f, 0.05490196123719215f, 1.0f);
        style.Colors[ImGuiCol_FrameBgHovered] = ImVec4(0.06666667014360428f, 0.06666667014360428f, 0.06666667014360428f,
            1.0f);
        style.Colors[ImGuiCol_FrameBgActive] = ImVec4(0.05490196123719215f, 0.05490196123719215f, 0.05490196123719215f,
            0.05490196123719215f);
        style.Colors[ImGuiCol_TitleBg] = ImVec4(0.1843137294054031f, 0.1921568661928177f, 0.2117647081613541f, 1.0f);
        style.Colors[ImGuiCol_TitleBgActive] = ImVec4(0.03921568766236305f, 0.03921568766236305f, 0.03921568766236305f,
            1.0f);
        style.Colors[ImGuiCol_TitleBgCollapsed] = ImVec4(0.05490196123719215f, 0.05490196123719215f,
            0.05490196123719215f, 1.0f);
        style.Colors[ImGuiCol_MenuBarBg] = ImVec4(0.0784313753247261f, 0.0784313753247261f, 0.0784313753247261f,
            0.9399999976158142f);
        style.Colors[ImGuiCol_ScrollbarBg] = ImVec4(0.01960784383118153f, 0.01960784383118153f, 0.01960784383118153f,
            0.5299999713897705f);
        style.Colors[ImGuiCol_ScrollbarGrab] = ImVec4(0.3098039329051971f, 0.3098039329051971f, 0.3098039329051971f,
            1.0f);
        style.Colors[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.407843142747879f, 0.407843142747879f, 0.407843142747879f,
            1.0f);
        style.Colors[ImGuiCol_ScrollbarGrabActive] = ImVec4(0.5098039507865906f, 0.5098039507865906f,
            0.5098039507865906f, 1.0f);
        style.Colors[ImGuiCol_CheckMark] = ImVec4(0.373f, 0.843f, 0.902f, 1.0f);
        style.Colors[ImGuiCol_SliderGrab] = ImVec4(0.561f, 0.635f, 1.0f, 1.0f);
        style.Colors[ImGuiCol_SliderGrabActive] = ImVec4(0.373f, 0.843f, 0.902f, 1.0f);
        style.Colors[ImGuiCol_Button] = ImVec4(0.05490196123719215f, 0.05490196123719215f, 0.05490196123719215f, 1.0f);
        style.Colors[ImGuiCol_ButtonHovered] = ImVec4(0.407843142747879f, 0.407843142747879f, 0.407843142747879f, 1.0f);
        style.Colors[ImGuiCol_ButtonActive] = ImVec4(0.0784313753247261f, 0.0784313753247261f, 0.0784313753247261f,
            1.0f);
        style.Colors[ImGuiCol_Header] = ImVec4(0.05490196123719215f, 0.05490196123719215f, 0.05490196123719215f, 1.0f);
        style.Colors[ImGuiCol_HeaderHovered] = ImVec4(0.06666667014360428f, 0.06666667014360428f, 0.06666667014360428f,
            1.0f);
        style.Colors[ImGuiCol_HeaderActive] = ImVec4(0.0784313753247261f, 0.0784313753247261f, 0.0784313753247261f,
            1.0f);
        style.Colors[ImGuiCol_Separator] = ImVec4(0.0784313753247261f, 0.0784313753247261f, 0.0784313753247261f,
            0.501960813999176f);
        style.Colors[ImGuiCol_SeparatorHovered] = ImVec4(0.0784313753247261f, 0.0784313753247261f, 0.0784313753247261f,
            0.6695278882980347f);
        style.Colors[ImGuiCol_SeparatorActive] = ImVec4(0.0784313753247261f, 0.0784313753247261f, 0.0784313753247261f,
            0.9570815563201904f);
        style.Colors[ImGuiCol_Tab] = ImVec4(0.1843137294054031f, 0.1921568661928177f, 0.2117647081613541f, 1.0f);
        style.Colors[ImGuiCol_TabHovered] = ImVec4(0.2352941185235977f, 0.2470588237047195f, 0.2705882489681244f, 1.0f);
        style.Colors[ImGuiCol_TabActive] = ImVec4(0.2588235437870026f, 0.2745098173618317f, 0.3019607961177826f, 1.0f);
        style.Colors[ImGuiCol_TabUnfocused] = ImVec4(0.06666667014360428f, 0.06666667014360428f, 0.06666667014360428f,
            0.9725490212440491f);
        style.Colors[ImGuiCol_TabUnfocusedActive] = ImVec4(0.06666667014360428f, 0.06666667014360428f,
            0.06666667014360428f, 1.0f);
        style.Colors[ImGuiCol_PlotLines] = ImVec4(0.6078431606292725f, 0.6078431606292725f, 0.6078431606292725f, 1.0f);
        style.Colors[ImGuiCol_PlotLinesHovered] = ImVec4(0.373f, 0.843f, 0.902f, 1.0f);
        style.Colors[ImGuiCol_PlotHistogram] = ImVec4(0.373f, 0.843f, 0.902f, 1.0f);
        style.Colors[ImGuiCol_PlotHistogramHovered] = ImVec4(0.4274509847164154f, 0.3607843220233917f,
            0.3607843220233917f, 1.0f);
        style.Colors[ImGuiCol_TableHeaderBg] = ImVec4(0.1882352977991104f, 0.1882352977991104f, 0.2000000029802322f,
            1.0f);
        style.Colors[ImGuiCol_TableBorderStrong] = ImVec4(0.3098039329051971f, 0.3098039329051971f, 0.3490196168422699f,
            1.0f);
        style.Colors[ImGuiCol_TableBorderLight] = ImVec4(0.2274509817361832f, 0.2274509817361832f, 0.2470588237047195f,
            1.0f);
        style.Colors[ImGuiCol_TableRowBg] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
        style.Colors[ImGuiCol_TableRowBgAlt] = ImVec4(1.0f, 1.0f, 1.0f, 0.05999999865889549f);
        style.Colors[ImGuiCol_TextSelectedBg] = ImVec4(1.0f, 0.8784313797950745f, 0.8784313797950745f, 1.0f);
        style.Colors[ImGuiCol_DragDropTarget] = ImVec4(0.2588235437870026f, 0.2705882489681244f, 0.3803921639919281f,
            1.0f);
        style.Colors[ImGuiCol_NavHighlight] = ImVec4(0.1803921610116959f, 0.2274509817361832f, 0.2784313857555389f,
            1.0f);
        style.Colors[ImGuiCol_NavWindowingHighlight] = ImVec4(1.0f, 1.0f, 1.0f, 0.699999988079071f);
        style.Colors[ImGuiCol_NavWindowingDimBg] = ImVec4(0.800000011920929f, 0.800000011920929f, 0.800000011920929f,
            0.2000000029802322f);
        style.Colors[ImGuiCol_ModalWindowDimBg] = ImVec4(0.800000011920929f, 0.800000011920929f, 0.800000011920929f,
            0.3499999940395355f);
    }

    // Cool blue/steel theme matched to the Reloaded artwork.
    // Applied AFTER theme()/StyleColorsClassic so it wins.
    inline void apply_modern_style() {
        using namespace palette;
        ImGuiStyle& s = ImGui::GetStyle();

        // NOTE: do NOT change padding/spacing/indent here — the widget helpers in
        // imgui_addons.h hard-code a 200px control width tuned to theme()'s metrics.
        // Larger padding overflows color pickers and triggers a scrollbar that
        // overlaps the ENABLED/DISABLED labels. Only rounding/borders/colors here.
        s.WindowRounding = 6.0f;
        s.ChildRounding = 5.0f;
        s.FrameRounding = 4.0f;
        s.PopupRounding = 9.0f;
        s.GrabRounding = 6.0f;
        s.TabRounding = 7.0f;
        s.ScrollbarRounding = 8.0f;
        s.WindowBorderSize = 1.0f;
        s.ChildBorderSize = 1.0f;
        s.FrameBorderSize = 0.0f;
        s.PopupBorderSize = 1.0f;

        ImVec4* c = s.Colors;
        c[ImGuiCol_Text] = txt;
        c[ImGuiCol_TextDisabled] = muted;
        c[ImGuiCol_WindowBg] = bg;
        c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
        c[ImGuiCol_PopupBg] = surface;
        c[ImGuiCol_Border] = with_alpha(line, 0.82f);
        c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
        c[ImGuiCol_FrameBg] = bg;
        c[ImGuiCol_FrameBgHovered] = surface2;
        c[ImGuiCol_FrameBgActive] = with_alpha(accent, 0.28f);
        c[ImGuiCol_TitleBg] = surface2;
        c[ImGuiCol_TitleBgActive] = surface2;
        c[ImGuiCol_TitleBgCollapsed] = surface2;
        c[ImGuiCol_MenuBarBg] = surface;
        c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0.20f);
        c[ImGuiCol_ScrollbarGrab] = with_alpha(line, 0.9f);
        c[ImGuiCol_ScrollbarGrabHovered] = with_alpha(accent2, 0.6f);
        c[ImGuiCol_ScrollbarGrabActive] = accent;
        c[ImGuiCol_CheckMark] = accent;
        c[ImGuiCol_SliderGrab] = accent2;
        c[ImGuiCol_SliderGrabActive] = accent;
        c[ImGuiCol_Button] = surface2;
        c[ImGuiCol_ButtonHovered] = with_alpha(accent, 0.22f);
        c[ImGuiCol_ButtonActive] = with_alpha(accent, 0.38f);
        c[ImGuiCol_Header] = with_alpha(accent, 0.18f);
        c[ImGuiCol_HeaderHovered] = with_alpha(accent, 0.34f);
        c[ImGuiCol_HeaderActive] = with_alpha(accent, 0.32f);
        c[ImGuiCol_Separator] = with_alpha(line, 0.6f);
        c[ImGuiCol_SeparatorHovered] = with_alpha(accent2, 0.6f);
        c[ImGuiCol_SeparatorActive] = accent2;
        c[ImGuiCol_Tab] = with_alpha(surface2, 0.0f);
        c[ImGuiCol_TabHovered] = with_alpha(accent2, 0.22f);
        c[ImGuiCol_TabActive] = with_alpha(accent, 0.28f);
        c[ImGuiCol_TabUnfocused] = with_alpha(surface2, 0.0f);
        c[ImGuiCol_TabUnfocusedActive] = with_alpha(accent, 0.20f);
        c[ImGuiCol_TextSelectedBg] = with_alpha(accent, 0.35f);
        c[ImGuiCol_NavHighlight] = with_alpha(accent, 0.6f);
        // The menu is a resizable floating panel; give ImGui's corner grip a
        // quiet resting state and a visible hover/active state.
        c[ImGuiCol_ResizeGrip] = with_alpha(line, 0.38f);
        c[ImGuiCol_ResizeGripHovered] = with_alpha(accent2, 0.65f);
        c[ImGuiCol_ResizeGripActive] = accent;
    }
} // namespace menu
