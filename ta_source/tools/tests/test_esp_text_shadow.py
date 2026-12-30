"""The ESP text shadow: a toggle that has to be wired all the way through.

What this checks
----------------
A new readability effect for the in-game-world ESP text, on the Configs
card on the Raid Dashboard tab, next to the outline and the background it
sits beside.

Three of the four things that can go wrong here are not visible on the
screen, and one of them is invisible even in the code:

  1. `visual_effects_enabled()` does not mention the shadow. This is the
     subtle one. `draw_simple`, `draw_simple_two_line` and
     `draw_simple_topleft` each have a fast path that draws the text
     DIRECTLY and skips `draw_text_at` entirely -- the one function that
     knows how to draw a shadow. That fast path is taken when
     `visual_effects_enabled()` is false, so a shadow-only configuration
     (outline OFF, background OFF, shadow ON) would be silently dropped and
     the toggle would do nothing at all.

  2. `current_settings()` does not read the config value. The toggle is
     registered and translated and the setting still does nothing.

  3. The shadow is drawn AFTER the text, so the text is covered by its own
     shadow.

  4. The config value is not registered, or is registered under a key no
     locale carries.

Why a source test and not a runtime one
---------------------------------------
`esp_text.h` is not ImGui-free -- it draws into an `ImDrawList` with an
`ImFont` -- so it cannot be compiled standalone in `tools/harness` the way
`column_layout.h` and `ConfigValue.h` are. The harness's stubs cover
`i18n::tr` and nothing else. So this reads the source, which is also what
the sibling checks (`test_menu_double_draw.py`, `test_no_orphan_values.py`)
do for the parts of the menu that only exist as source.

The negative control
--------------------
`test_the_check_fails_when_the_shadow_leaves_visual_effects_enabled` plants
the exact defect from (1) in a synthetic copy of the header and asserts the
check goes red and names it. A check that cannot fail is worse than no
check.
"""

import json
import re
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
ESP_TEXT_H = REPO / "TarkovAddons" / "module" / "esp_text.h"
ESP_TEXT_CPP = REPO / "TarkovAddons" / "module" / "esp_text.cpp"
CONFIG_MODULE_H = REPO / "TarkovAddons" / "module" / "impl" / "ConfigModule.h"
CONFIG_MODULE_CPP = REPO / "TarkovAddons" / "module" / "impl" / "ConfigModule.cpp"
LANGS = REPO / "TarkovAddons" / "lang"

KEY = "text_shadow_cb"


def _strip_comments(source: str) -> str:
    """Comments out.

    A checker that can pass on a comment is not a checker: this header
    explains the shadow at length, in comments that name `s.shadow`,
    `visual_effects_enabled` and the draw order. Reading those as code
    would make every check below pass without the feature existing.
    """
    source = re.sub(r"/\*.*?\*/", "", source, flags=re.S)
    source = re.sub(r"//[^\n]*", "", source)
    return source


def _body(source: str, header: str) -> str:
    """The text of a function body, from its opening brace to the matching close.

    Brace matching rather than a regex, because the bodies here contain
    lambdas and initialiser lists whose braces do not balance the way a
    regular expression expects.
    """
    at = source.find(header)
    if at < 0:
        return ""
    open_brace = source.find("{", at)
    if open_brace < 0:
        return ""
    depth = 0
    for i in range(open_brace, len(source)):
        if source[i] == "{":
            depth += 1
        elif source[i] == "}":
            depth -= 1
            if depth == 0:
                return source[open_brace:i + 1]
    return ""


def _header() -> str:
    return _strip_comments(ESP_TEXT_H.read_text(encoding="utf-8", errors="replace"))


def _settings_struct() -> str:
    header = _header()
    at = header.find("struct settings")
    if at < 0:
        return ""
    return _body(header[at:], "struct settings")


def _visual_effects_body_in(header: str) -> str:
    return _body(header, "visual_effects_enabled")


def _visual_effects_body() -> str:
    return _visual_effects_body_in(_header())


def _shadow_is_counted(header: str) -> bool:
    """Whether `visual_effects_enabled` in `header` mentions the shadow.

    This is the check itself, factored out so the negative control can run
    the REAL check against a mutated source. A control that re-implements
    the check proves that the control's own copy works, which is nothing.
    """
    return "s.shadow" in _visual_effects_body_in(header)


def _draw_text_at_body() -> str:
    return _body(_header(), "draw_text_at")


def _current_settings_body() -> str:
    source = _strip_comments(ESP_TEXT_CPP.read_text(encoding="utf-8", errors="replace"))
    return _body(source, "current_settings")


def test_the_settings_struct_carries_a_shadow():
    """The premise: there is a shadow to configure."""
    struct = _settings_struct()
    assert struct, "the settings struct was not found in esp_text.h"
    assert re.search(r"\bbool\s+shadow\b", struct), (
        "esp_text::settings has no `shadow` member, so there is nothing for "
        "the toggle to set"
    )


def test_the_shadow_goes_on_all_sides():
    """All eight, not one.

    The first version of this was a single copy one pixel down and right --
    a classic directional drop shadow -- and that was wrong: it left the
    top-left edge of the text bare against a bright background, which is
    exactly the edge a readability option is supposed to protect. A shadow
    that is supposed to make text legible has to be on ALL sides.
    """
    header = _header()
    body = _body(header, "shadow_offsets")
    assert body, "the shadow_offsets table was not found in esp_text.h"
    offsets = re.findall(r"\{\s*(-?[\d.]+)f\s*,\s*(-?[\d.]+)f\s*\}", body)
    assert len(offsets) == 8, (
        f"the shadow has {len(offsets)} offset(s), expected eight -- one per "
        "side of the glyph"
    )
    pairs = {(float(x), float(y)) for x, y in offsets}
    expected = {
        (-1.0, -1.0), (0.0, -1.0), (1.0, -1.0),
        (-1.0, 0.0), (1.0, 0.0),
        (-1.0, 1.0), (0.0, 1.0), (1.0, 1.0),
    }
    assert pairs == expected, (
        f"the shadow's offsets are {sorted(pairs)}, expected the eight "
        "one-pixel neighbours of the glyph"
    )


def test_the_shadow_is_soft_where_the_outline_is_hard():
    """The shadow and the outline share a ring, so they must differ in
    hardness -- otherwise the two settings are the same switch twice."""
    header = _header()
    shadow = _body(header, "shadow_color")
    outline = _body(header, "outline_color")
    assert shadow and outline, "the two colour helpers were not found"

    def alpha_of(body: str) -> float:
        match = re.search(r"([\d.]+)f\s*\}", body)
        return float(match.group(1)) if match else -1.0

    shadow_alpha = alpha_of(shadow)
    outline_alpha = alpha_of(outline)
    assert shadow_alpha < outline_alpha, (
        f"the shadow is {shadow_alpha} and the outline is {outline_alpha}; the "
        "shadow has to be the SOFTER of the two, or it is the outline again"
    )


def test_visual_effects_enabled_counts_the_shadow():
    """The subtle one.

    The three fast paths in esp_text.h skip `draw_text_at` -- the only
    function that draws a shadow -- when `visual_effects_enabled()` is
    false. So the shadow MUST be in that predicate or a shadow-only
    configuration is silently dropped.
    """
    header = _header()
    assert header, "esp_text.h could not be read"
    assert _shadow_is_counted(header), (
        "visual_effects_enabled() does not mention s.shadow. The fast paths "
        "in draw_simple / draw_simple_two_line / draw_simple_topleft skip "
        "draw_text_at when this returns false, and draw_text_at is the only "
        "place a shadow is drawn -- so a shadow with the outline and the "
        "background off would do NOTHING at all."
    )


def test_the_shadow_is_drawn_before_the_text():
    """A shadow drawn after the text is a shadow that hides the text."""
    body = _draw_text_at_body()
    assert body, "draw_text_at was not found in esp_text.h"
    shadow_at = body.find("draw_shadowed(")
    assert shadow_at >= 0, (
        "draw_text_at never calls draw_shadowed(), so the shadow setting "
        "would have no effect on any text drawn through it"
    )
    # The main text is drawn by the outline path or the plain AddText, both
    # of which come after the shadow.
    text_at = body.find("draw_outlined(")
    plain = body.find("AddText(font, font_size, top_left, ImGui::GetColorU32(col)")
    if plain >= 0:
        text_at = min(x for x in (text_at, plain) if x >= 0)
    assert text_at > shadow_at, (
        "the shadow is drawn AFTER the text in draw_text_at, so it covers the "
        "text it is supposed to sit under"
    )


def test_current_settings_reads_the_shadow():
    """The toggle has to be read, or it does nothing."""
    body = _current_settings_body()
    assert body, "current_settings was not found in esp_text.cpp"
    assert "esp_text_shadow" in body, (
        "current_settings() does not read config_module->esp_text_shadow, so "
        "the toggle never reaches the renderer"
    )


def test_the_config_value_is_registered_under_the_translated_key():
    """Registered, named, and translated."""
    header = _strip_comments(CONFIG_MODULE_H.read_text(encoding="utf-8", errors="replace"))
    assert re.search(r"CheckboxValue\s*\*\s*esp_text_shadow\s*;", header), (
        "ConfigModule has no `esp_text_shadow` member"
    )
    cpp = _strip_comments(CONFIG_MODULE_CPP.read_text(encoding="utf-8", errors="replace"))
    assert re.search(r'esp_text_shadow\s*\(\s*conf\s*\(\s*new\s+CheckboxValue\s*\([^)]*"'
                     + KEY + r'"', cpp), (
        f"the config value is not registered under the key {KEY!r}, so it "
        "cannot be saved or translated"
    )


def test_every_locale_carries_the_key():
    """`i18n::tr()` has no fallback chain: a missing key is echoed back."""
    missing = []
    for path in sorted(LANGS.glob("*.json")):
        have = json.loads(path.read_text(encoding="utf-8"))
        if KEY not in have:
            missing.append(path.stem)
    assert not missing, (
        f"these locales have no {KEY!r} translation, so i18n::tr() echoes the "
        f"raw key back to the user: {missing}"
    )


def test_the_check_fails_when_the_shadow_leaves_visual_effects_enabled():
    """The negative control.

    The exact defect from (1), planted in a synthetic copy of the header,
    and the REAL check is run against it. A control that re-implements the
    check proves that the control's own copy works, which is nothing.
    """
    header = _header()
    assert header, "esp_text.h could not be read"
    assert _shadow_is_counted(header), (
        "the real source does not satisfy the check, so this control has "
        "nothing to contradict"
    )

    broken = header.replace("|| s.shadow", "")
    assert broken != header, (
        "the mutation did not apply -- the source no longer contains "
        "'|| s.shadow', so this control is measuring nothing"
    )
    assert not _shadow_is_counted(broken), (
        "the planted defect was NOT detected: the same check still passes "
        "after s.shadow was removed from visual_effects_enabled"
    )
