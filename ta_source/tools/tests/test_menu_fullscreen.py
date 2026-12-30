"""The menu window is a fixed, full-screen surface -- and both handles are gone.

What this checks
----------------
The window used to be a resizable, movable window whose size was saved in the
config file. It is now forced to the whole render area, and the two user
handles are deliberately disabled:

  * `ImGuiWindowFlags_NoMove` on the main window, so the title bar cannot be
    dragged. Without it the window still tracked the pointer during a drag and
    the old on-screen clamp snapped it back every frame -- the "it moves and
    then returns" report;
  * `ImGuiWindowFlags_NoResize`, so ImGui draws no grip and accepts no resize
    drag;
  * the position and the size are set from `DisplaySize` with `ImGuiCond_Always`,
    so a resolution change cannot leave a stale size behind;
  * no `SetNextWindowSizeConstraints` call, and no `ImGuiCond_Once` size. The
    old constraints capped the window at 1920x1080 scaled by `sf`, not at the
    display -- on a non-16:9 display, or at a menu zoom below 1, that is exactly
    the right margin the window has to leave uncovered;
  * the menu's own diagonal grip strokes are gone, and the palette no longer
    hides ImGui's grip by colour (the invisible-grip trick existed only to make
    the custom handle the only one).

Why a source check
------------------
menu.cpp pulls in ImGui, the module tree and the DX hook, so the harness cannot
link it. Same arrangement as `test_menu_opacity.py`: read the source, strip the
comments first, and assert the call sites say what they must.

The negative control
--------------------
All five checks live in helpers that BOTH the real test and its control call --
a control that re-implements the check proves only that its own copy works.
`test_each_break_goes_red` plants each old behaviour in the real text (NoMove
removed, the size back on `ImGuiCond_Once`, the constraints back, the grip
strokes back, the transparent grip colour back) and asserts the same helper
fails with a message naming that break.
"""

import re
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
MENU_CPP = REPO / "TarkovAddons" / "gui" / "menu" / "menu.cpp"
MENU_H = REPO / "TarkovAddons" / "gui" / "menu" / "menu.h"
STATE_H = REPO / "TarkovAddons" / "gui" / "menu" / "menu_window_state.h"


def _strip_comments(source: str) -> str:
    """Comments out.

    A checker that can pass on a comment is not a checker: menu.cpp's own
    comment explains the NoMove/NoResize pairing and names the old constraints,
    so reading those words as code would make every check below pass against
    deliberately reverted code.
    """
    source = re.sub(r"/\*.*?\*/", "", source, flags=re.S)
    source = re.sub(r"//[^\n]*", "", source)
    return source


def _read(path: Path) -> str:
    return _strip_comments(path.read_text(encoding="utf-8", errors="replace"))


def _main_window_flags(menu: str) -> str:
    """The flags argument of the ONE Begin() that draws the menu window.

    Anchored on `globals::get_display_title()`, which no other window uses, so
    a change to the quick-jump palette's flags cannot satisfy or break this.
    """
    match = re.search(
        r"ImGui::Begin\s*\(\s*globals::get_display_title\s*\(\s*\)\s*\.c_str\s*\(\s*\)\s*,"
        r"\s*&draw_imgui\s*,(?P<flags>[^;]*?)\)\s*\)",
        menu,
        re.DOTALL,
    )
    assert match, (
        "could not find the menu window's Begin() call, so the flags are not "
        "being checked at all"
    )
    return match.group("flags")


# ------------------------------------------------------------------- the checks
#
# Each is a helper so the negative control at the bottom runs the SAME code.

def _assert_flag(menu: str, flag: str):
    flags = _main_window_flags(menu)
    assert flag in flags, (
        f"the menu window has no {flag}: one of its two handles is still live"
    )


def _assert_pinned(menu: str):
    assert re.search(
        r"const\s+ImVec2\s+display\s*=\s*ImGui::GetIO\s*\(\s*\)\s*\.DisplaySize\s*;",
        menu), (
        "menu.cpp does not take the window size from io.DisplaySize, so the "
        "window is not actually full-screen"
    )
    assert re.search(
        r"ImGui::SetNextWindowPos\s*\(\s*ImVec2\s*\(\s*0\.f\s*,\s*0\.f\s*\)\s*,"
        r"\s*ImGuiCond_Always\s*\)",
        menu), (
        "the window position is not pinned to (0,0) with ImGuiCond_Always, so a "
        "resolution change or a restored setting can leave it off the corner"
    )
    assert re.search(
        r"ImGui::SetNextWindowSize\s*\(\s*display\s*,\s*ImGuiCond_Always\s*\)",
        menu), (
        "the window size is not the display size with ImGuiCond_Always, so it "
        "can keep a stale size and leave part of the screen uncovered"
    )


def _assert_no_constraints(menu: str):
    assert "SetNextWindowSizeConstraints" not in menu, (
        "menu.cpp still constrains the window size; the old maximum was "
        "1920x1080 scaled by sf rather than the display, which is what left the "
        "right margin on a non-16:9 display or a zoomed menu"
    )
    assert not re.search(r"SetNextWindowSize\s*\([^)]*ImGuiCond_Once", menu), (
        "a window size is still set with ImGuiCond_Once; a fixed full-screen "
        "window must be sized every frame"
    )


def _assert_no_grip(menu: str):
    assert "grip_pos" not in menu and "grip_size" not in menu, (
        "menu.cpp still draws its own diagonal resize strokes at the window "
        "corner, so a resize handle is visible on a window that cannot resize"
    )


def _assert_no_grip_colour(menu_h: str):
    assert "ImGuiCol_ResizeGrip" not in menu_h, (
        "menu.h still makes ImGui's own grip transparent; that hack existed "
        "only to hide the wedge under the custom handle, and leaving it makes a "
        "future resizable window's grip invisible instead of absent"
    )


def test_the_window_cannot_be_moved():
    _assert_flag(_read(MENU_CPP), "ImGuiWindowFlags_NoMove")


def test_the_window_cannot_be_resized():
    _assert_flag(_read(MENU_CPP), "ImGuiWindowFlags_NoResize")


def test_the_window_is_pinned_to_the_display_every_frame():
    _assert_pinned(_read(MENU_CPP))


def test_nothing_can_clamp_the_full_screen_size():
    _assert_no_constraints(_read(MENU_CPP))


def test_no_resize_handle_is_drawn_or_hidden():
    _assert_no_grip(_read(MENU_CPP))
    _assert_no_grip_colour(_read(MENU_H))


def test_the_saved_size_store_is_gone():
    """A fixed full-screen window has no size to remember.

    This also pins the retraction: re-adding a MENU: record without deciding
    the window can be resized again would restore a config knob nothing reads.
    """
    assert not STATE_H.exists(), (
        "menu_window_state.h is back; the menu window is fixed full-screen, so "
        "a saved size has nothing to restore"
    )
    assert "menu_window::" not in _read(MENU_CPP), (
        "menu.cpp still uses the deleted saved-size store"
    )


# --------------------------------------------------------------- negative controls

def _mutated(path: Path, old: str, new: str) -> str:
    source = path.read_text(encoding="utf-8", errors="replace")
    broken = source.replace(old, new, 1)
    assert broken != source, (
        f"the mutation did not apply: {old!r} is not in {path.name} any more, "
        "so this control is measuring nothing"
    )
    return _strip_comments(broken)


FLAGS_OLD = "ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize"


def test_check_goes_red_when_NoMove_is_removed():
    broken = _mutated(MENU_CPP, FLAGS_OLD, "ImGuiWindowFlags_NoResize")
    with pytest.raises(AssertionError, match="NoMove"):
        _assert_flag(broken, "ImGuiWindowFlags_NoMove")


def test_check_goes_red_when_NoResize_is_removed():
    broken = _mutated(MENU_CPP, FLAGS_OLD, "ImGuiWindowFlags_NoMove")
    with pytest.raises(AssertionError, match="NoResize"):
        _assert_flag(broken, "ImGuiWindowFlags_NoResize")


def test_check_goes_red_when_the_size_is_set_once():
    broken = _mutated(MENU_CPP,
                      "ImGui::SetNextWindowSize(display, ImGuiCond_Always);",
                      "ImGui::SetNextWindowSize(display, ImGuiCond_Once);")
    with pytest.raises(AssertionError, match="stale size"):
        _assert_pinned(broken)


def test_check_goes_red_when_the_constraints_return():
    broken = _mutated(MENU_CPP,
                      "ImGui::SetNextWindowSize(display, ImGuiCond_Always);",
                      "ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), display);\n"
                      "            ImGui::SetNextWindowSize(display, ImGuiCond_Always);")
    with pytest.raises(AssertionError, match="constrains the window size"):
        _assert_no_constraints(broken)


def test_check_goes_red_when_the_grip_strokes_return():
    broken = _mutated(MENU_CPP,
                      "                ImGui::SetWindowFontScale(get_menu_zoom());",
                      "                ImGui::SetWindowFontScale(get_menu_zoom());\n"
                      "                const ImVec2 grip_pos = ImGui::GetWindowPos();")
    with pytest.raises(AssertionError, match="resize handle"):
        _assert_no_grip(broken)


def test_check_goes_red_when_the_grip_colour_is_hidden_again():
    broken = _mutated(
        MENU_H,
        "        // No ImGuiCol_ResizeGrip here: the menu window is fixed full-screen and",
        "        style.Colors[ImGuiCol_ResizeGrip] = ImVec4(0.f, 0.f, 0.f, 0.f);\n"
        "        // No ImGuiCol_ResizeGrip here: the menu window is fixed full-screen and")
    with pytest.raises(AssertionError, match="transparent"):
        _assert_no_grip_colour(broken)
