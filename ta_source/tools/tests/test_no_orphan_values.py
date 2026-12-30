"""A value hidden from its owner's card must be drawn somewhere, or be exempt.

What this checks
----------------
`ConfigValue::set_hidden_in_owner_menu(true)` takes a value out of TWO places
and no others:

  * `gui/menu/menu.cpp:1278` -- the card's automatic value list, and
  * `gui/menu/menu.cpp:154`  -- the quick-jump search index.

A value is still REACHABLE after that only if some module draws it by hand.
The idiom for that is the bridge card: the owner keeps the value, hides it,
and another card's `draw_menu_extra()` calls `->draw()` on it -- which is what
`ProfileModifiersModule`, `ExperienceEditorModule`, `ItemSpawnerBridgeModule`,
`LootTeleportModule`, `BotControlModule` and the new `AppearanceModule` all
do.

Hide a value and draw it NOWHERE and it is an orphan: still registered, still
saved to the config file, still read at runtime, and with no control anywhere
that can change it.

The defect this was written for
-------------------------------
Sixty of them, found by listing the values that were hidden and never drawn.
The worst cases were not cosmetic:

  * `QuestModule`'s `start` button -- `start_impl()` was the only thing that
    ever set `queue_start`, so the force-start branch could not run at all.
  * `BotControlModule` hid `tp_one_mode` and `tp_one` and then drew a list
    that did not contain them, so "teleport one bot" was a live feature with
    no way to reach it.
  * `WorldModule`'s `show_game_delayed` and `spawn_bot_difficulty` -- the
    spawn queue reads both.

The sibling check, and why this one was needed alongside it
-----------------------------------------------------------
`test_menu_double_draw.py` enforces the OTHER half of the same arrangement: a
value a module draws by hand must be hidden from the framework, or it renders
twice under one ImGui ID. The two rules are not mirrors of each other, and
the gap between them is where sixty orphans lived:

    hidden AND drawn     -> double draw (the sibling test catches this)
    hidden AND NOT drawn -> orphan     (this file catches this)

Before this file, the first half was checked and the second was not, so the
asymmetry was invisible: a value could be hidden with nobody drawing it and
nothing failed.

Three parser rules, and why each one is here
--------------------------------------------
The scanner reads SOURCE, and source is full of things that look like a hide
and are not one. Each of these rules was added because leaving it out made
the scanner report something that was not there:

  1. COMMENTS ARE STRIPPED. `EspModule.cpp` carries a commented-out block of
     fifteen `set_hidden_in_owner_menu(true)` calls, and `MinimapModule.cpp`
     and `ConfigModule.cpp` carry two more. Reading those as live would
     report forty-five orphans that do not exist.
  2. A HIDE IS ONLY A HIDE OF A CONFIG VALUE. The pattern
     `world_->loot_to_me->set_hidden_in_owner_menu(true)` names two things:
     the control `loot_to_me` and the handle `world_`. Only the control is
     one. Likewise the loop variable in `for (ConfigValue* value : values)`
     is not a control.
  3. EVERY MODULE SOURCE IS SCANNED, not only the ones that call `conf()`.
     The bridge cards -- `ProfileModifiersModule`, `ExperienceEditorModule`,
     `AppearanceModule` -- own no values of their own, so they never call
     `conf()`. A scanner that skipped them would report every borrowed
     value as an orphan, which is the opposite of the truth.

The negative control
--------------------
`test_the_scanner_finds_a_planted_orphan` plants a hidden-and-undrawn value
in a synthetic source pair and asserts the scanner reports it, and
`test_the_scanner_stops_reporting_a_planted_orphan_once_it_is_drawn` asserts
it goes quiet again when the draw appears. A checker that compares nothing
must fail loudly rather than pass; see `tools/verify/README.md` for the
module-level reason.

The exempt list
---------------
A value that is hidden and undrawn on purpose goes in `EXEMPT`, with a reason
that says WHY. The list is checked for being short, for every entry carrying
a reason, and for every entry still existing -- so it cannot become a place
to park new orphans quietly.
"""

import re
from pathlib import Path

# The sibling scanner's PARSING RULES, imported rather than copied: two copies
# of "what counts as hidden" would drift, and a drift in either direction is
# a silent pass. The sibling's own source list is NOT used -- see rule 3
# above.
from tools.tests.test_menu_double_draw import (  # noqa: E402
    _HIDDEN_DIRECT,
    _HIDE_LOOP_BODY,
    _IDENTIFIER,
    _INLINE_LIST_HIDDEN,
    _LIST_DECL,
    _LIST_HIDDEN,
    _STOPWORDS as _SIBLING_STOPWORDS,
    _identifiers_in,
    _norm,
)

REPO = Path(__file__).resolve().parents[2]
IMPL = REPO / "TarkovAddons" / "module" / "impl"

# `name->draw()` -- the hand-drawn form. The name is the last identifier
# before the arrow, so `world_->loot_to_me->draw()` yields `loot_to_me`.
_DRAWN = re.compile(r"([A-Za-z_]\w*)\s*->\s*draw\s*\(\s*\)")
# A range-for header: `for (ConfigValue* value : values)`.
_FOR_RANGE = re.compile(r"for\s*\(\s*([^)]*?)\s*:\s*([A-Za-z_]\w*)\s*\)")
# A range-for over a braced list: `for (ConfigValue* v : {a, b})`.
_FOR_RANGE_INLINE = re.compile(r"for\s*\(\s*[^:()]*?:\s*\{([^}]*)\}\s*\)")
# `LIST = { a, b, c };` -- the braced list a loop iterates. It covers both
# `ConfigValue* values[] = {...}` and `values_ = {...}`.
_LIST_ASSIGN = re.compile(r"([A-Za-z_]\w*)\s*(?:\[\s*\])?\s*=\s*\{([^}]*)\}")
# `name(conf(new T(...)))` and `name = conf(...)` -- how a value is
# REGISTERED. A name that is not registered is not a control, whatever else
# the source does with it.
_REGISTERED = re.compile(
    r"\b([A-Za-z_]\w*)\s*\(\s*conf\s*\(|\b([A-Za-z_]\w*)\s*=\s*conf\s*\("
)

# Words that appear inside a braced list and name no control.
_STOPWORDS = frozenset(_SIBLING_STOPWORDS) | {
    "world_", "player_", "esp_", "chams_", "items_",
    "world", "player", "esp", "chams", "items",
}

# Values that are hidden and undrawn ON PURPOSE, with the reason.
#
# Every entry needs a reason, the list cannot exceed a handful of entries,
# and every entry must still be hidden somewhere -- so it cannot outlive the
# thing it was excusing.
EXEMPT = {
    # AimbotModule decides the visibility of its target-marker controls from
    # the aim TYPE, every frame: `apply(target_size, false, true, true, true)`
    # in AimbotModule::application_update. A static scan cannot follow that --
    # the values are re-shown and re-hidden at runtime -- so they are exempt
    # from a rule about STATIC hiding.
    "target_size": "runtime-governed by the aim-type table (AimbotModule.cpp:194)",
    "target_color": "runtime-governed by the aim-type table (AimbotModule.cpp:194)",
    "target_opacity": "runtime-governed by the aim-type table (AimbotModule.cpp:194)",
    # The Watermark card is `hidden_in_category_menu`, so it is not drawn and
    # its four values are not either. The module is retained on purpose -- it
    # is what prints the build title on the screen -- and the values it owns
    # are not user settings (the watermark's colour and font size are not
    # read by the renderer, and its `enabled` is forced true every frame).
    # Named here rather than left to a parser gap, so the hole is visible.
    "enabled": "the Watermark card is hidden by design; the value is forced true every frame",
    "text": "the Watermark card is hidden by design; the value is written, never read",
    "color": "the Watermark card is hidden by design; the renderer uses the palette accent",
    "font_size": "the Watermark card is hidden by design; the value is read but has no control",
    # The big map opens showing every layer, and its top-right legend IS the
    # control surface: clicking a legend row calls toggle_legend_row, which
    # flips the layer's value. The values are hidden from the card so the same
    # boolean does not grow a second control (and the card does not grow two
    # checkboxes the map itself already offers).
    "big_map_switches": "toggled from the big map's legend rows (MapModule::toggle_legend_row)",
    "big_map_place_names": "toggled from the big map's legend rows (MapModule::toggle_legend_row)",
}


def _strip_comments(source: str) -> str:
    """Comments out, so a commented-out hide is not read as a live one."""
    source = re.sub(r"/\*.*?\*/", "", source, flags=re.S)
    source = re.sub(r"//[^\n]*", "", source)
    return source


def _all_sources() -> dict[str, str]:
    """Every module implementation file, comments stripped.

    NOT the sibling's `_sources()`, which keeps only the files that call
    `conf()` -- the bridge cards do not, and skipping them would report
    every borrowed value as an orphan.
    """
    return {
        path.name: _strip_comments(path.read_text(encoding="utf-8", errors="replace"))
        for path in sorted(IMPL.glob("*.cpp"))
    }


def _registered_names(sources: dict[str, str]) -> set[str]:
    """Every control name in the tree, normalised.

    A name that is not registered is not a config value, so it is not
    something the menu can fail to show.
    """
    names = set()
    for text in sources.values():
        for match in _REGISTERED.finditer(text):
            names.add(match.group(1) or match.group(2))
    return _norm(names)


def _loop_variables(source: str) -> set[str]:
    """The loop variables of every range-for in the file.

    `value->draw()` inside `for (ConfigValue* value : values)` names the
    LOOP VARIABLE, not a control. Treating it as a control would add a name
    to the drawn set that matches nothing, and a name that matches nothing
    is exactly how an orphan gets waved through.
    """
    variables = set()
    for match in _FOR_RANGE.finditer(source):
        name = re.search(r"([A-Za-z_]\w*)\s*$", match.group(1))
        if name:
            variables.add(name.group(1))
    for match in _FOR_RANGE_INLINE.finditer(source):
        before = match.group(0).split("{", 1)[0]
        idents = re.findall(r"([A-Za-z_]\w*)\s*$", before)
        if idents:
            variables.add(idents[-1])
    return variables


def _list_before(source: str, name: str, position: int) -> set[str]:
    """The member names in the braced list called `name` NEAREST BEFORE `position`.

    The nearest one, not the first and not the union, and the reason is
    `BotControlModule`: it declares TWO arrays called `values` -- the one the
    constructor hides, and the one `draw_menu_extra` draws -- and they differ
    by exactly the two entries (`tp_one_mode` and `tp_one`) that were hidden
    and never drawn. Resolving the wrong one, or the union of the two, hides
    the defect the scanner exists to find: with the union, every hidden name
    is also a drawn name and the orphan never appears.
    """
    best = None
    best_pos = -1
    for match in _LIST_ASSIGN.finditer(source):
        if match.group(1) != name:
            continue
        if match.start() >= position:
            continue
        if match.start() > best_pos:
            best_pos = match.start()
            best = match.group(2)
    if best is None:
        return set()
    found = {
        ident for ident in _IDENTIFIER.findall(best) if ident not in _STOPWORDS
    }
    return _norm(found)


def _hidden_in(source: str, registered: set[str]) -> set[str]:
    """The control names this file hides.

    `registered` is the TREE-WIDE set of registered control names, not this
    file's own: a bridge file hides values that belong to another module
    (`BotControlModule` hides twelve of `WorldModule`'s, and lives in
    `LootTeleportModule.cpp` with three of its own). Filtering against the
    file's own registrations would drop every one of them, and the orphans
    hiding among them would never be reported.
    """
    names = set()
    loop_vars = _loop_variables(source)

    for match in _HIDDEN_DIRECT.finditer(source):
        if match.group(1) not in loop_vars:
            names.add(match.group(1))

    for block in _INLINE_LIST_HIDDEN.findall(source):
        names.update(
            ident for ident in _identifiers_in(block) if ident not in loop_vars
        )

    # A hide loop over a NAMED list: `for (ConfigValue* v : values)
    # v->set_hidden_in_owner_menu(true);`. The list is resolved to the one
    # declared nearest above the loop -- see _list_before for why.
    for match in _LIST_HIDDEN.finditer(source):
        names.update(
            ident
            for ident in _list_before(source, match.group(1), match.start())
            if ident not in loop_vars
        )

    # `for (ConfigValue* value : config_values) value->set_hidden_in_owner_menu(true);`
    # hides EVERY value the module owns. Resolving it is what makes the rule
    # complete: without it, a module could hide its whole card's contents in
    # one line and the scanner would see nothing.
    own = set()
    for match in _REGISTERED.finditer(source):
        own.add(match.group(1) or match.group(2))
    for match in _FOR_RANGE.finditer(source):
        if match.group(2) != "config_values":
            continue
        body = source[match.end() : match.end() + 400].split("}", 1)[0]
        if not re.search(_HIDE_LOOP_BODY, body):
            continue
        names |= own

    return {name for name in _norm(names) if name in registered}


def _drawn_in(source: str) -> set[str]:
    """The control names this file draws by hand.

    Two shapes:
      * `name->draw();` -- the name is the control.
      * `for (... : LIST) value->draw();` -- the controls are the members of
        LIST. This is the bridge idiom, and it is the ONLY way most of the
        borrowed values are ever drawn.
    """
    drawn = set()
    loop_vars = _loop_variables(source)

    for match in _DRAWN.finditer(source):
        name = match.group(1)
        if name in loop_vars:
            continue
        drawn.add(name)

    for match in _FOR_RANGE.finditer(source):
        body = source[match.end() : match.end() + 400].split("}", 1)[0]
        if "->draw(" not in body:
            continue
        drawn |= _list_before(source, match.group(2), match.start())

    for match in _FOR_RANGE_INLINE.finditer(source):
        body = source[match.end() : match.end() + 400].split("}", 1)[0]
        if "->draw(" not in body:
            continue
        found = {
            ident for ident in _IDENTIFIER.findall(match.group(1))
            if ident not in _STOPWORDS
        }
        drawn |= _norm(found)

    return _norm(drawn)


def _orphans(sources: dict[str, str]) -> dict[str, set[str]]:
    """file -> the values IT hides that nothing in the tree draws."""
    # Stripped HERE as well as in _all_sources(), so the function is correct
    # for whatever it is handed -- the negative control hands it raw source.
    sources = {name: _strip_comments(text) for name, text in sources.items()}
    registered = _registered_names(sources)

    hidden = {
        name: _hidden_in(text, registered) for name, text in sources.items()
    }
    drawn_anywhere = set()
    for text in sources.values():
        drawn_anywhere |= _drawn_in(text)

    orphans = {}
    for name in sources:
        unaccounted = {
            value
            for value in hidden[name]
            if value not in drawn_anywhere and value not in EXEMPT
        }
        if unaccounted:
            orphans[name] = unaccounted
    return orphans


def test_the_scanner_sees_the_hidden_values_at_all():
    """The premise. A scanner that matches nothing passes every other test.

    Sixty values were hidden and undrawn; if the scanner cannot see the
    hidden ones, it cannot see the orphans either, and every check below it
    is vacuous.
    """
    sources = _all_sources()
    total = sum(len(_hidden_in(text, _registered_names(sources)))
                for text in sources.values())
    assert total >= 50, (
        f"the scanner found only {total} hidden value(s) across "
        f"{len(sources)} module sources; it is not seeing the hides at all"
    )


def test_no_hidden_value_is_left_without_a_drawer():
    """A hidden value must be drawn by hand somewhere, or be exempt."""
    sources = _all_sources()
    orphans = _orphans(sources)
    assert not orphans, (
        "these values are hidden from their owner's card and drawn nowhere, so "
        "nothing in the menu can change them:\n"
        + "\n".join(
            f"  {name}: {', '.join(sorted(values))}"
            for name, values in sorted(orphans.items())
        )
    )


def test_the_scanner_finds_a_planted_orphan():
    """The negative control.

    A synthetic owner that hides a value, and a synthetic bridge that draws
    something else. The orphan must be reported, and named.
    """
    owner = """
    struct Owner : Module {
        Owner() : Module("Owner", Exploit, "owner_mod") {
            loose_value->set_hidden_in_owner_menu(true);
        }
        CheckboxValue* loose_value = conf(new CheckboxValue(false, "loose_cb"));
    };
    """
    bridge = """
    struct Bridge : Module {
        void draw_menu_extra() {
            for (ConfigValue* value : drawn_values)
                value->draw();
        }
        ConfigValue* drawn_values[] = {some_other_value};
    };
    """
    orphans = _orphans({"owner.cpp": owner, "bridge.cpp": bridge})
    assert "owner.cpp" in orphans, (
        "a hidden-and-undrawn value was planted and the scanner did not report "
        f"it; it reported {orphans}"
    )
    assert "loose_value" in orphans["owner.cpp"], (
        f"the planted orphan was reported under the wrong name: {orphans}"
    )


def test_the_scanner_stops_reporting_a_planted_orphan_once_it_is_drawn():
    """The other half of the control.

    Planting the orphan must make the scanner red, and adding the draw must
    make it green again. A scanner that reports everything is as useless as
    one that reports nothing.
    """
    owner = """
    struct Owner : Module {
        Owner() : Module("Owner", Exploit, "owner_mod") {
            loose_value->set_hidden_in_owner_menu(true);
        }
        CheckboxValue* loose_value = conf(new CheckboxValue(false, "loose_cb"));
    };
    """
    bridge = """
    struct Bridge : Module {
        void draw_menu_extra() {
            loose_value->draw();
        }
        CheckboxValue* loose_value;
    };
    """
    orphans = _orphans({"owner.cpp": owner, "bridge.cpp": bridge})
    assert "owner.cpp" not in orphans, (
        f"a hidden value that IS drawn by hand was reported as an orphan: {orphans}"
    )


def test_a_planted_comment_is_not_read_as_a_hide():
    """A commented-out hide must not make the scanner report an orphan.

    The tree carries several commented-out blocks of
    `set_hidden_in_owner_menu(true)` calls. Reading those as live would
    report forty-five orphans that do not exist -- and a scanner that cries
    wolf is a scanner that gets switched off.
    """
    owner = """
    struct Owner : Module {
        Owner() : Module("Owner", Exploit, "owner_mod") {
            // loose_value->set_hidden_in_owner_menu(true);
            /* loose_value->set_hidden_in_owner_menu(true); */
        }
        CheckboxValue* loose_value = conf(new CheckboxValue(false, "loose_cb"));
    };
    """
    orphans = _orphans({"owner.cpp": owner})
    assert "owner.cpp" not in orphans, (
        f"a commented-out hide was read as a live one: {orphans}"
    )


def test_the_exempt_list_is_short_and_every_entry_says_why():
    """The exempt list must not become a place to park new orphans.

    Every entry carries a reason, and the list cannot grow without one
    being written down.
    """
    for value, reason in EXEMPT.items():
        assert reason.strip(), f"{value} is exempt with no reason"
        assert len(reason) > 20, (
            f"{value} is exempt with a reason too short to mean anything: {reason!r}"
        )
    assert len(EXEMPT) <= 10, (
        f"the exempt list has {len(EXEMPT)} entries; every one of them is a hole "
        "in the rule, and a growing list is how this check stops meaning anything"
    )


def test_the_exempt_entries_are_still_exempt_in_the_source():
    """An exempt entry that no longer exists must be removed, not left.

    The list is allowed to name real values only. A name that has stopped
    being hidden makes the exemption pointless, and a name that has stopped
    existing makes the exemption a lie.
    """
    sources = _all_sources()
    registered = _registered_names(sources)
    hidden = set()
    for name, text in sources.items():
        hidden |= _hidden_in(text, registered)
    stale = sorted(set(EXEMPT) - hidden)
    assert not stale, (
        f"these exempt values are not hidden anywhere any more, so the exemption "
        f"is stale: {stale}"
    )
