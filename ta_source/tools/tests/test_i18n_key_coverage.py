"""Every config key that renders TEXT must be translated in every locale.

The rule
--------
`i18n::tr()` has no fallback chain. A key missing from a locale is echoed
back verbatim, so a user on that locale sees the raw key -- "text_shadow_cb"
where a label belongs.

Two kinds of config value render no text and are therefore EXEMPT:

  * `SeparatorValue` -- draws a horizontal line and nothing else
    (config/SeparatorValue.h: "It draws a separator ONLY -- no label, no
    text, no state").
  * `MenuSectionValue` -- its `draw()` is empty; the CARD TITLE provides all
    visible grouping (config/MenuSectionValue.cpp: "Card titles provide all
    visible grouping. Section values are kept for config compatibility but no
    longer render sub-card labels.").

A third kind is exempt for a different reason:

  * `InfoDrawValue` -- its key is an internal ID and the CALLBACK renders the
    text, translating its own key (config/InfoDrawValue.cpp: `draw()` calls
    `draw_fn_()` and nothing else). All four in the tree do this: the Big Map
    location note renders `i18n::tr("big_map_loc_raid_locked")`, and the other
    three call a `draw_*_info()` helper that does its own translating.

Every other value type renders its key through `tr()`, so every one of those
keys needs a translation in all nineteen locales.

What this found
---------------
Nothing, at the time of writing -- which is the point of a check that is
expected to stay green. The thirteen keys with no translation in any locale
are all `SeparatorValue`, `MenuSectionValue` or `InfoDrawValue` keys
(`esp_sep_*`, `aimbot_sep_grenade`, `view_sec`, `big_map_loc_note`), and all
three of those types render no text. The check exists so that the next key
that DOES render text cannot be added to sixteen locales and forgotten in
three.

The negative control
--------------------
`test_the_scanner_finds_a_key_with_no_translation` plants a key that is in
no locale and asserts the scanner reports it, and
`test_the_scanner_ignores_a_value_that_draws_no_text` asserts the two exempt
types are not reported. A scanner that reports nothing is worse than one that
reports everything, because the first one is trusted.
"""

import json
import re
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
IMPL = REPO / "TarkovAddons" / "module" / "impl"
LANGS = REPO / "TarkovAddons" / "lang"

# The value types whose key is never rendered as a label.
#
#   SeparatorValue / MenuSectionValue -- draw() renders no text at all.
#   InfoDrawValue                     -- the key is an internal ID; the
#                                        callback renders the text and
#                                        translates its own key.
NO_TEXT_TYPES = {"SeparatorValue", "MenuSectionValue", "InfoDrawValue"}

_CONF_NEW = re.compile(r"conf\s*\(\s*new\s+([A-Za-z0-9_]+)")
_STRING = re.compile(r'"([a-z0-9_]+)"')


def _strip_comments(source: str) -> str:
    """Comments out, so a key mentioned in a comment is not read as a live one.

    A checker that can pass on a comment is not a checker. Several modules
    carry commented-out constructors whose keys are in no locale, and reading
    those as live would report them all.
    """
    source = re.sub(r"/\*.*?\*/", "", source, flags=re.S)
    source = re.sub(r"//[^\n]*", "", source)
    return source


def _match_paren(source: str, start: int) -> int:
    """The index of the ')' that closes the '(' at `start`."""
    depth = 0
    in_string = False
    escape = False
    for i in range(start, len(source)):
        ch = source[i]
        if in_string:
            if escape:
                escape = False
            elif ch == "\\":
                escape = True
            elif ch == '"':
                in_string = False
            continue
        if ch == '"':
            in_string = True
        elif ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
            if depth == 0:
                return i
    return -1


def config_keys_by_type(sources: dict[str, str]) -> dict[str, str]:
    """key -> the value type that owns it.

    The key is the LAST string literal inside the `conf(new T(...))` call,
    which is the shape every constructor in this codebase uses. The call is
    found by paren matching rather than by a regex, because several
    constructors take a lambda and a lambda's braces and parens do not
    balance the way a regex expects.
    """
    out: dict[str, str] = {}
    for name, source in sources.items():
        for match in _CONF_NEW.finditer(source):
            open_paren = source.find("(", match.start())
            close = _match_paren(source, open_paren)
            if close < 0:
                continue
            literals = _STRING.findall(source[open_paren:close])
            if not literals:
                continue
            out.setdefault(literals[-1], match.group(1))
    return out


def _module_sources() -> dict[str, str]:
    return {
        p.name: _strip_comments(p.read_text(encoding="utf-8", errors="replace"))
        for p in sorted(IMPL.glob("*.cpp"))
    }


def _locale_keys() -> dict[str, set[str]]:
    return {
        p.stem: set(json.loads(p.read_text(encoding="utf-8")).keys())
        for p in sorted(LANGS.glob("*.json"))
    }


def missing_translations(keys_by_type: dict[str, str],
                         locales: dict[str, set[str]]) -> dict[str, list[str]]:
    """locale -> the label-bearing keys it is missing."""
    out: dict[str, list[str]] = {}
    for locale, have in locales.items():
        gap = sorted(
            key for key, kind in keys_by_type.items()
            if kind not in NO_TEXT_TYPES and key not in have
        )
        if gap:
            out[locale] = gap
    return out


def test_every_label_bearing_config_key_is_translated_everywhere():
    """The rule itself."""
    keys_by_type = config_keys_by_type(_module_sources())
    locales = _locale_keys()

    # The premise: the scanner found the keys at all, and it found the two
    # exempt types. A scanner that matched nothing would pass the check below
    # vacuously.
    assert len(keys_by_type) > 200, (
        f"the scanner found only {len(keys_by_type)} config keys; it is not "
        "reading the constructors"
    )
    kinds = set(keys_by_type.values())
    assert NO_TEXT_TYPES <= kinds, (
        f"the scanner found none of the exempt types {sorted(NO_TEXT_TYPES)}; "
        f"it saw {sorted(kinds)[:8]}"
    )

    missing = missing_translations(keys_by_type, locales)
    assert not missing, (
        "these config keys render text but have no translation, so i18n::tr() "
        "echoes the raw key back to the user:\n"
        + "\n".join(
            f"  {locale}: {', '.join(gap)}"
            for locale, gap in sorted(missing.items())
        )
    )


def test_the_locales_only_disagree_about_keys_nothing_uses():
    """The locales DO disagree -- and every disagreement has to be harmless.

    They are not identical: en.json carries one key the other eighteen do
    not, and the other eighteen carry three that en.json does not. All four
    are dead -- `get_materials_btn` belongs to a button that was deleted,
    `invisible_to_bots_cb` to the toggle that was split into
    ally/neutral, `hk_invisible_bots_act` to a hotkey id that was replaced,
    and `skeleton_vis_distance_itm` to a control that never shipped.

    A stale key cannot be rendered, because nothing registers it, so the
    drift is harmless -- and THIS is what makes it harmless, stated as a
    check. If a key that a module DOES use were the one that differed, the
    user on the locale missing it would see the raw key, and the first test
    would already have failed.
    """
    keys_by_type = config_keys_by_type(_module_sources())
    live = set(keys_by_type)
    locales = _locale_keys()

    # Every key any locale has.
    everywhere = set().union(*locales.values())
    drifted = set()
    for have in locales.values():
        drifted |= everywhere - have
    drifted &= everywhere

    used_and_drifted = sorted(drifted & live)
    assert not used_and_drifted, (
        "these keys are used by a module but are not in every locale, so the "
        "users of the locales missing them see the raw key: "
        f"{used_and_drifted}"
    )


def test_the_scanner_finds_a_key_with_no_translation():
    """The negative control.

    A synthetic key in a synthetic locale, and the scanner must report it.
    """
    keys_by_type = {"some_visible_key": "CheckboxValue"}
    locales = {"en": {"some_visible_key"}, "fr": set()}
    missing = missing_translations(keys_by_type, locales)
    assert "fr" in missing, f"a missing translation was planted and not reported: {missing}"
    assert "some_visible_key" in missing["fr"], (
        f"the planted key was reported under the wrong name: {missing}"
    )


def test_the_scanner_ignores_a_value_that_draws_no_text():
    """The other half of the control.

    A key that renders no text must NOT be reported, or the check would be
    unusable: every SeparatorValue in the tree is a key with no translation,
    on purpose.
    """
    keys_by_type = {
        "a_separator": "SeparatorValue",
        "a_section": "MenuSectionValue",
        "a_note": "InfoDrawValue",
    }
    locales = {"en": set(), "fr": set()}
    missing = missing_translations(keys_by_type, locales)
    assert not missing, (
        f"keys whose value draws no text were reported as missing: {missing}"
    )


def test_the_scanner_finds_a_key_in_a_locale_that_is_missing_it():
    """The negative control on the locale-agreement half.

    One locale missing a key the others have must be named, when that key is
    one a module uses.
    """
    locales = {
        "en": {"a", "b"},
        "fr": {"a"},
        "de": {"a", "b"},
    }
    live = {"a", "b"}
    everywhere = set().union(*locales.values())
    drifted = set()
    for have in locales.values():
        drifted |= everywhere - have
    used_and_drifted = sorted(drifted & live)
    assert used_and_drifted == ["b"], (
        f"the planted locale gap was not reported: {used_and_drifted}"
    )
