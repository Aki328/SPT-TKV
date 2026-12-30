"""The menu window's opacity: one slider, one reader.

What this checks
----------------
The window was translucent at a hard-coded 0.8, which is not a setting the
user could change. It is now a percent slider on the Configs card, range
0..100, default 80 -- 80 keeps the old look, and 0 is stated in the tooltip
because it leaves the window invisible.

menu.cpp and ConfigModule.cpp pull in ImGui and the whole module tree, so
the harness cannot link them; these are source checks:

  * the slider is constructed on the Configs card with the documented
    range and default, and with both i18n keys;
  * menu.cpp reads it for BOTH alpha surfaces (the window background and
    the style alpha that makes the panels translucent), dividing percent
    by 100, and keeps no second hard-coded copy of the constant;
  * both keys are in all nineteen locales -- the coverage check in
    test_i18n_key_coverage.py only sees the LAST literal of a
    `conf(new T(...))`, so it checks the tooltip key and never the label.

The negative control
--------------------
`test_the_check_fails_when_the_opacity_is_hardcoded_again` plants the old
`ease * 0.8f` in the real menu.cpp text and asserts the same check goes red.
A checker that cannot fail is worse than no checker.
"""

import json
import re
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
MENU_CPP = REPO / "TarkovAddons" / "gui" / "menu" / "menu.cpp"
CONFIG_CPP = REPO / "TarkovAddons" / "module" / "impl" / "ConfigModule.cpp"
LANGS = REPO / "TarkovAddons" / "lang"

CONSTRUCT = re.compile(
    r"menu_opacity\s*\(\s*conf\s*\(\s*new\s+FloatSliderEditableValue\s*\(\s*"
    r"([\d.]+)f\s*,\s*([\d.]+)f\s*,\s*([\d.]+)f\s*,\s*"
    r'"([a-z0-9_]+)"\s*,\s*"([a-z0-9_]+)"\s*\)\s*\)\s*\)')


def _strip_comments(source: str) -> str:
    """Comments out.

    A checker that can pass on a comment is not a checker: the strings
    these checks look for are named in the comments around them.
    """
    source = re.sub(r"/\*.*?\*/", "", source, flags=re.S)
    source = re.sub(r"//[^\n]*", "", source)
    return source


def _read(path: Path) -> str:
    return _strip_comments(path.read_text(encoding="utf-8", errors="replace"))


def test_the_slider_is_built_with_the_documented_range():
    """Percent, 0..100, defaulting to the 0.8 the constant used to be."""
    match = CONSTRUCT.search(_read(CONFIG_CPP))
    assert match, (
        "ConfigModule does not construct `menu_opacity` as a "
        "FloatSliderEditableValue with a tooltip; the slider is not on the "
        "Configs card"
    )
    default, low, high, label_key, tip_key = match.groups()
    assert (float(low), float(high)) == (0.0, 100.0), (
        f"menu_opacity ranges {low}..{high}, not 0..100 percent"
    )
    assert float(default) == 80.0, (
        f"menu_opacity defaults to {default}, not 80 -- the window would "
        "open at a different opacity than it had before the slider existed"
    )
    assert (label_key, tip_key) == ("menu_opacity_sld", "menu_opacity_tip"), (
        f"menu_opacity is keyed {label_key!r}/{tip_key!r}"
    )


def _assert_menu_draws_at_the_configured_opacity(menu: str):
    assert "k_menu_opacity" not in menu, (
        "menu.cpp still holds a hard-coded opacity constant; the slider can "
        "be moved without the window changing"
    )
    assert re.search(r"const float opacity\s*=\s*ease\s*\*\s*get_menu_opacity\s*\(\s*\)", menu), (
        "menu.cpp does not multiply the fade by get_menu_opacity()"
    )
    assert re.search(r"SetNextWindowBgAlpha\s*\(\s*opacity\s*\)", menu), (
        "the window background is not drawn at the configured opacity"
    )
    assert re.search(r"PushStyleVar\s*\(\s*ImGuiStyleVar_Alpha\s*,\s*opacity\s*\)", menu), (
        "the style alpha is not the configured opacity, so the window "
        "background fades but its text and panels stay solid"
    )
    assert re.search(
        r"configs\s*->\s*menu_opacity\s*->\s*get_value\s*\(\s*\)\s*/\s*100\.f",
        menu), (
        "get_menu_opacity() does not read the slider and convert percent to "
        "a 0..1 alpha"
    )


def test_the_menu_draws_at_the_configured_opacity():
    _assert_menu_draws_at_the_configured_opacity(_read(MENU_CPP))


def test_the_check_fails_when_the_opacity_is_hardcoded_again():
    """The negative control, run against the real file's text."""
    source = MENU_CPP.read_text(encoding="utf-8", errors="replace")
    broken = source.replace(
        "const float opacity = ease * get_menu_opacity();",
        "const float opacity = ease * 0.8f;")
    assert broken != source, (
        "the mutation did not apply -- menu.cpp no longer multiplies the fade "
        "by get_menu_opacity(), so this control is measuring nothing"
    )
    with pytest.raises(AssertionError, match="does not multiply the fade"):
        _assert_menu_draws_at_the_configured_opacity(_strip_comments(broken))


def test_both_keys_are_translated_in_every_locale():
    """JSON presence for both keys, not just the one the coverage check sees."""
    keys = ("menu_opacity_sld", "menu_opacity_tip")
    locales = sorted(LANGS.glob("*.json"))
    assert len(locales) == 19, f"expected 19 locales, found {len(locales)}"

    for path in locales:
        data = json.loads(path.read_text(encoding="utf-8"))
        for key in keys:
            value = data.get(key, "")
            assert value and value != key, (
                f"{path.name} has no translation for {key!r}, so i18n::tr() "
                "echoes the raw key back to the user"
            )
