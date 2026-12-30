"""Guards for the big map's step 6/7 work (tools/plan_bigmap_and_minimap.md 4.3).

Everything here checks something a raid cannot: the member that was read but
never written, the source-order mistake that cost a build, the control that
silently does nothing, and the i18n keys in all nineteen locales. None of it
substitutes for playing the map -- these only mean the obvious regressions have
somewhere to fail.

The source-text checks strip comments and string literals before searching,
which is the rule the project already learned the hard way: a checker that can
match its own explanatory comment is not a checker.
"""
from __future__ import annotations

import json
import re
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
MINIMAP = REPO / "TarkovAddons" / "module" / "minimap.h"
MARKER_MODEL = REPO / "TarkovAddons" / "module" / "big_map_markers.h"
MAP_CPP = REPO / "TarkovAddons" / "module" / "impl" / "MapModule.cpp"
MAP_H = REPO / "TarkovAddons" / "module" / "impl" / "MapModule.h"
ESP_CPP = REPO / "TarkovAddons" / "module" / "impl" / "EspModule.cpp"
ESP_H = REPO / "TarkovAddons" / "module" / "impl" / "EspModule.h"
EFT_API = REPO / "TarkovAddons" / "module" / "eft_api.h"
MGR_H = REPO / "TarkovAddons" / "module" / "ModuleManager.h"
MINIMAP_CPP = REPO / "TarkovAddons" / "module" / "impl" / "MinimapModule.cpp"
MINIMAP_H = REPO / "TarkovAddons" / "module" / "impl" / "MinimapModule.h"
HOTKEYS_H = REPO / "TarkovAddons" / "module" / "hotkeys.h"
HOTKEYS_REG = REPO / "TarkovAddons" / "module" / "hotkeys_register.cpp"
HOTKEY_INPUT_H = REPO / "TarkovAddons" / "module" / "hotkey_input.h"
DXHOOK_CPP = REPO / "TarkovAddons" / "gui" / "dxhook" / "dxhook.cpp"
MENU_CPP = REPO / "TarkovAddons" / "gui" / "menu" / "menu.cpp"
CONFIG_CPP = REPO / "TarkovAddons" / "module" / "impl" / "ConfigModule.cpp"
LANG = REPO / "TarkovAddons" / "lang"

LOCALES = [
    "br", "ch", "cs", "en", "es", "fr", "ge", "hu", "it", "jp",
    "kr", "pl", "po", "ro", "ru", "sk", "sr", "tu", "tw",
]

# The keys this work added. Named rather than derived from the source so that
# deleting a call site AND its keys still fails here -- a test that re-derives
# its own expectations from the code it is checking checks nothing.
BIG_MAP_KEYS = [
    "big_map_quest_cb",
    "big_map_extracts_cb",
    "big_map_transits_cb",
    "big_map_players_cb",
    "big_map_static_cb",
    "big_map_loc_itm",
    "big_map_loc_current",
    "big_map_loc_raid_locked",
    "big_map_floor_prev",
    "big_map_floor_next",
    "big_map_floor_follow",
    "big_map_centre_me",
    "big_map_zoom_itm",
    "big_map_click_teleport_cb",
    "big_map_click_teleport_tip",
]

# Added by the same work but on the Minimap card, so it is held to the same
# "exists in every locale" rule without being counted as a big-map key.
MINIMAP_KEYS = ["radar_zoom_itm"]

# The legend's own keys: what each marker on the map MEANS.
#
# Kept apart from BIG_MAP_KEYS rather than appended to it because the
# "no locale is left showing English" check works on a majority, and folding
# twelve more keys into one list would raise that list's tolerable number of
# identical values without anyone deciding to. This list is also cross-checked
# against the literals in big_map_markers.h's label_key(), which is the table
# the legend actually renders from.
LEGEND_KEYS = [
    "big_map_legend_you",
    "big_map_legend_entity",
    "big_map_legend_quest_visit",
    "big_map_legend_quest_find",
    "big_map_legend_quest_place",
    "big_map_legend_exfil",
    "big_map_legend_transit",
    "big_map_legend_locked_door",
    "big_map_legend_switch",
    "big_map_legend_secret",
    "big_map_legend_marker",
    "big_map_legend_place",
]


def _strip_comments_only(text: str) -> str:
    """Blank out // and /* */ comments, KEEPING string literal contents.

    This is the mode for checking that a key was passed to i18n::tr(): the
    literal is the thing under test, so blanking it would make the check pass on
    anything. Comments are still removed, which is the half that matters -- a
    checker that matches its own explanatory comment is not a checker.
    """
    out = list(text)
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if c == "/" and i + 1 < n and text[i + 1] == "/":
            while i < n and text[i] != "\n":
                out[i] = " "
                i += 1
        elif c == "/" and i + 1 < n and text[i + 1] == "*":
            while i < n and not (text[i] == "*" and i + 1 < n and text[i + 1] == "/"):
                if text[i] != "\n":
                    out[i] = " "
                i += 1
            for _ in range(2):
                if i < n:
                    out[i] = " "
                    i += 1
        else:
            i += 1
    return "".join(out)


def _strip_comments(text: str) -> str:
    """Blank out // and /* */ comments AND string/char literal contents.

    Contents, not the quotes: a name must not be matchable from inside a literal,
    because a literal quoting a retired identifier is exactly the shape that
    makes a source-text check lie. Newlines are preserved so line numbers stay
    usable. Use _strip_comments_only() when the literal IS the subject.
    """
    out = list(text)
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if c == "/" and i + 1 < n and text[i + 1] == "/":
            while i < n and text[i] != "\n":
                out[i] = " "
                i += 1
        elif c == "/" and i + 1 < n and text[i + 1] == "*":
            while i < n and not (text[i] == "*" and i + 1 < n and text[i + 1] == "/"):
                if text[i] != "\n":
                    out[i] = " "
                i += 1
            for _ in range(2):
                if i < n:
                    out[i] = " "
                    i += 1
        elif c in ('"', "'"):
            quote = c
            i += 1
            while i < n and text[i] != quote:
                if text[i] == "\\":
                    out[i] = " "
                    i += 1
                    if i < n:
                        out[i] = " "
                        i += 1
                    continue
                if text[i] != "\n":
                    out[i] = " "
                i += 1
            i += 1
        else:
            i += 1
    return "".join(out)


# ---------------------------------------------------------------------------
# The bug that started this: a member read every frame and written nowhere.
# ---------------------------------------------------------------------------


def test_the_big_map_writes_the_player_position_it_reads():
    """player_pos_ is read by draw_overlay and floor picking.

    It was declared, read in three places, and never assigned anywhere:
    gameworld_update took main_player as [[maybe_unused]]. The dot therefore
    rendered at world origin, which on Customs is INSIDE the playable area, so it
    looked like a position rather than like missing data.
    """
    clean = _strip_comments(MAP_CPP.read_text(encoding="utf-8"))
    body = clean[clean.index("MapModule::gameworld_update") :]

    assert "[[maybe_unused]] Il2CppObjectInstance main_player" not in body, (
        "gameworld_update is back to ignoring the player it must read the "
        "position from"
    )
    assert re.search(r"player_pos_\s*=", body), (
        "gameworld_update never assigns player_pos_ -- the map is reading a "
        "default-constructed vector"
    )
    assert "transform_get_pos" in body, (
        "player_pos_ is assigned, but not from a transform: it must come from "
        "unity::transform_get_pos on the player's transform"
    )
    assert re.search(r"has_player_pos_\s*=\s*true", body), (
        "player_pos_ is written without setting has_player_pos_, so the draw "
        "side cannot tell 'at the origin' from 'no position yet'"
    )


def test_the_zero_vector_is_not_used_as_a_missing_position_sentinel():
    """The guard is a bool, not a zero test. State why in the test's own terms:
    (0,0,0) is a legal position on Customs' map bounds, so `pos != {}` would be
    false for a real player standing there."""
    header = MAP_H.read_text(encoding="utf-8")
    assert "bool has_player_pos_ = false;" in header
    draw = _strip_comments(MAP_CPP.read_text(encoding="utf-8"))
    draw = draw[draw.index("MapModule::draw_overlay") :]
    assert "have_player_pos" in draw, "draw_overlay never reads has_player_pos_"


# ---------------------------------------------------------------------------
# Source order in minimap.h -- the mistake that cost a build.
# ---------------------------------------------------------------------------


def _define_before_use_scan(text: str) -> tuple[dict[str, int], dict[str, list[tuple[int, int]]]]:
    """(definitions, use-before-definition) over a header of inline functions.

    A definition is `inline ... name(` whose next `;`/`{` is a `{` -- i.e. a body,
    not a declaration. Templates and class/struct definitions are skipped: their
    bodies instantiate later, so a textual scan says nothing useful about them.
    """
    defined: dict[str, int] = {}
    for m in re.finditer(r"\binline\b(?![^\n;{]*\b(?:class|struct)\b)[^;{()]*?\b(\w+)\s*\(", text):
        name = m.group(1)
        tail = text[m.end() : m.end() + 600]
        semi = tail.find(";")
        brace = tail.find("{")
        if brace != -1 and (semi == -1 or brace < semi):
            defined.setdefault(name, text.count("\n", 0, m.start()) + 1)

    early: dict[str, list[tuple[int, int]]] = {}
    for m in re.finditer(r"(?<![\w:.>])(\w+)\s*\(", text):
        name = m.group(1)
        if name not in defined:
            continue
        line = text.count("\n", 0, m.start()) + 1
        if line < defined[name]:
            early.setdefault(name, []).append((line, defined[name]))
    return defined, early


def test_minimap_inline_functions_are_defined_before_they_are_called():
    """minimap.h is ~2800 lines of inline functions with NO forward declarations.

    That is legal C++ as long as nothing calls forward. One new helper that did
    (`floor_cycle_label` calling `format_overlay_floor_label`, which sat 2400
    lines below it) took a full rebuild to find out, and would have been a
    first-use surprise in every TU that includes the header.

    NEGATIVE CONTROL: the tree as of the failing build reported
    format_overlay_floor_label used at 320 and defined at 2735; this scan found
    143 definitions and 0 forward uses after the move, so a one-line revert makes
    this go red rather than merely making it feel covered.
    """
    clean = _strip_comments(MINIMAP.read_text(encoding="utf-8"))
    defined, early = _define_before_use_scan(clean)

    assert len(defined) >= 140, (
        f"the scan only found {len(defined)} inline definitions; it has stopped "
        f"recognising them and would pass on anything"
    )
    assert not early, (
        "these inline functions are called above their own definition in "
        "minimap.h (name: used at line N, defined at line M): "
        + "; ".join(f"{n}: {h[:3]}" for n, h in sorted(early.items()))
    )


def test_the_floor_override_block_is_self_contained():
    """The four helpers the big map needs, plus the one it borrows.

    Named rather than range-scanned: the block is identified by its first
    function so a comment above it cannot make the test vacuous.
    """
    clean = _strip_comments(MINIMAP.read_text(encoding="utf-8"))
    start = clean.index("inline int& manual_floor_index()")
    end = clean.index("inline void update_active_layers(")
    block = clean[start:end]
    for name in (
        "manual_floor_index",
        "has_floor_override",
        "floor_cycle_order",
        "floor_cycle_label",
        "cycle_manual_floor",
        "set_manual_floor",
        "clear_floor_override",
    ):
        assert name in block, f"the floor-override block lost {name}"


def test_the_override_beats_the_player_derived_floor():
    """update_active_layers recomputes the floor from the player every frame, so
    the override has to be consumed there or a keypress would be undone on the
    next frame.

    NEGATIVE CONTROL: the first version of this only asserted the NAME appeared
    in the body, and it stayed green through `if (false && has_floor_override())`
    -- the branch existed and did nothing, which is the same as not existing. It
    now requires the bare condition and rejects the two shapes that make it dead
    (short-circuit, negation).
    """
    clean = _strip_comments(MINIMAP.read_text(encoding="utf-8"))
    start = clean.index("inline void update_active_layers(")
    end = clean.find("\n    inline ", start)
    body = clean[start : end if end != -1 else len(clean)]

    # Bare, standing on its own: this is the live branch.
    assert re.search(r"^\s*if \(has_floor_override\(\)\)\s*$", body, re.M), (
        "update_active_layers does not test has_floor_override() as a live "
        "condition"
    )
    for dead_shape in ("&& has_floor_override()", "!has_floor_override()", "false && has_floor_override"):
        assert dead_shape not in body, (
            f"the override branch is dead: {dead_shape!r} appears in "
            f"update_active_layers, so a manual floor pick would be discarded"
        )
    assert "manual_floor_index()" in body
    # ...and the derived answer is still the fallback, not deleted.
    assert "pick_overlay_layer_index" in body, (
        "the player-derived floor was removed instead of being demoted to the "
        "fallback when there is no override"
    )


def test_a_location_change_clears_the_floor_override():
    """A stored override is an index into ONE map's overlay_layers. Carried across
    maps it either names an unrelated layer or lands out of range."""
    clean = _strip_comments(MINIMAP.read_text(encoding="utf-8"))
    body = clean[clean.index("inline void notify_location_changed(") :]
    body = body[: body.index("\n    inline ")]
    assert "clear_floor_override()" in body


# ---------------------------------------------------------------------------
# The shared renderer: the big map must not grow a second one.
# ---------------------------------------------------------------------------


def test_the_big_map_draws_its_markers_through_esp_module():
    """One renderer, two views. A second implementation in MapModule would be a
    second set of colours, glyph sizes and label anchors that could drift from
    the radar's without anything noticing."""
    esp_h = _strip_comments(ESP_H.read_text(encoding="utf-8"))
    assert "struct big_map_marker_context" in esp_h
    assert "void draw_big_map_markers(const big_map_marker_context" in esp_h

    esp_cpp = _strip_comments(ESP_CPP.read_text(encoding="utf-8"))
    assert "void EspModule::draw_big_map_markers(" in esp_cpp

    map_cpp = _strip_comments(MAP_CPP.read_text(encoding="utf-8"))
    assert "esp_->draw_big_map_markers(" in map_cpp
    # And MapModule draws no marker of its own.
    for helper in ("draw_minimap_symbol_marker", "draw_radar_marker_label", "quest_poi_color"):
        assert helper not in map_cpp, (
            f"MapModule calls {helper} directly -- that is the duplicated "
            f"renderer this test exists to stop"
        )


def test_the_constructor_pointer_is_not_a_global():
    """Constructor-injected, like AiLimitModule(world_module, player_module).
    A global would be reachable before EspModule's own constructor ran."""
    assert "class EspModule;" in MAP_H.read_text(encoding="utf-8")
    mgr = _strip_comments(MGR_H.read_text(encoding="utf-8"))
    assert "new MapModule(esp_module)" in mgr
    # Declared after esp_module, or the pointer is handed over before it exists.
    assert mgr.index("EspModule* esp_module") < mgr.index("new MapModule(esp_module)")


def test_the_picker_is_rebuilt_when_the_map_set_changes():
    """The picker stores INDICES, so a stale list is not an error -- it is a
    different map with the same index and nothing to complain about.

    scan_configs() and reload_map_configs_from_disk() each publish a NEW
    config_set shared_ptr, so pointer identity is the signal. A one-shot
    `location_options_built_` flag alone would survive a reload and quietly
    repoint the pick, which is the desync this project keeps paying for.
    """
    cpp = _strip_comments(MAP_CPP.read_text(encoding="utf-8"))
    start = cpp.index("void MapModule::refresh_location_options()")
    end = cpp.index("std::string MapModule::location_for_index(")
    body = cpp[start:end]

    assert "options_built_from_" in body, (
        "refresh_location_options does not remember which config set it built "
        "from, so it cannot tell a reload from a repeat"
    )
    guard = "if (location_options_built_ && options_built_from_ == configs)"
    assert guard in body, (
        "the rebuild guard does not compare the config set -- a reload would "
        "leave the stored index meaning a different map"
    )
    assert "options_built_from_ = configs;" in body, "the set is compared but never recorded"


def test_the_picker_is_disabled_in_a_raid_rather_than_ignored():
    """A control that silently does nothing reads as a bug. It is disabled, and
    there is a note row saying why.

    The raid is the ONLY reason it is disabled. Gating it on the map being on
    made the whole card unconfigurable while the map was off, and the map is
    full-screen, so configuring it in place was not possible either.
    """
    cpp = _strip_comments(MAP_CPP.read_text(encoding="utf-8"))
    assert re.search(r"big_map_location->set_disabled\(in_raid\)", cpp), (
        "the picker is not disabled in a raid; it would accept a pick and ignore it"
    )
    start = cpp.index("void MapModule::prepare_menu_draw()")
    body = cpp[start : cpp.index("\nvoid ", start + 1)]
    assert "!on" not in body, (
        "a control in prepare_menu_draw is still gated on the map being on; the "
        "card cannot be configured while the map is disabled"
    )
    # The key is a STRING LITERAL here, so this check runs against the
    # comment-stripped-but-literals-intact text. Matching it in the fully blanked
    # text can never succeed and would have "passed" a deleted note.
    assert 'i18n::tr("big_map_loc_raid_locked")' in _strip_comments_only(
        MAP_CPP.read_text(encoding="utf-8")
    ), "the note explaining the lock is gone"
    header = MAP_H.read_text(encoding="utf-8")
    assert "InfoDrawValue* big_map_loc_note;" in header


# ---------------------------------------------------------------------------
# The picker index that names no map.
#
# The picker's option list is ["current", map1, map2, ...] -- "current" is
# index 0 and the map ids are 1..N. The reader used to treat index 0 as
# INVALID and index -1 as "current", because the widget was constructed with a
# -1 sentinel. The sentinel could not survive: SelectValue::clamp_value()
# forces any negative value to 0 and runs from the constructor and from
# draw() every frame. So the one entry that should name the map you are in
# resolved to an empty string, and out of raid the big map had no location to
# show at all -- which is what "the picker does nothing" looked like.
# ---------------------------------------------------------------------------


def test_the_picker_does_not_rely_on_a_negative_sentinel():
    """A SelectValue cannot hold a negative value, so the sentinel was dead.

    The index and the option list have to be the same thing, or the one entry
    that means "the map I am in" means nothing.
    """
    header = MAP_H.read_text(encoding="utf-8")
    cpp = _strip_comments(MAP_CPP.read_text(encoding="utf-8"))

    assert "kFollowLocationIndex" not in header, (
        "the -1 sentinel is back: SelectValue::clamp_value() forces any negative "
        "value to 0, so the sentinel can never be read"
    )
    assert "kFollowLocationIndex" not in cpp, (
        "the -1 sentinel is back in the implementation"
    )
    assert re.search(r"kCurrentLocationIndex\s*=\s*0", header), (
        "the 'current map' index must be 0, because that is where the option "
        "list puts it"
    )


def test_the_current_entry_names_a_location_and_not_nothing():
    """Index 0 must resolve to the current location.

    NEGATIVE CONTROL: the old body had `if (index < 1 ...) return {};`, which
    sent index 0 -- the "current" entry -- to an empty string.
    """
    clean = _strip_comments(MAP_CPP.read_text(encoding="utf-8"))
    start = clean.index("std::string MapModule::location_for_index(")
    end = clean.index("std::string MapModule::first_config_id(")
    body = clean[start:end]

    assert "index < 1" not in body, (
        "location_for_index still sends index 0 to an empty string, so the "
        "'current map' entry names no map"
    )
    assert re.search(r"if \(index <= kCurrentLocationIndex\)\s*\n\s*return current_location_id_;", body), (
        "index 0 does not resolve to the current location"
    )
    # ...and the concrete maps are still one-based against the sorted ids.
    assert re.search(r"ids\[static_cast<size_t>\(index\) - 1\]", body), (
        "the concrete maps are no longer read as ids[index-1], so the picker "
        "index and the option list would disagree"
    )


def test_there_is_a_location_to_fall_back_on_out_of_raid():
    """Before the first raid there is no current location, so the big map had
    nothing to show. Plan section 6.3 asked for this decision and it was never
    taken; it is taken here, and the fallback is the first map in the list.

    It is deliberately NOT applied in a raid: a wrong map under a live raid is
    worse than no map.
    """
    header = MAP_H.read_text(encoding="utf-8")
    clean = _strip_comments(MAP_CPP.read_text(encoding="utf-8"))

    assert "first_config_id" in header, "the fallback is not declared"
    assert "MapModule::first_config_id(" in clean, "the fallback is not defined"

    start = clean.index("void MapModule::sync_shown_location()")
    end = clean.find("\nvoid ", start + 10)
    body = clean[start : end if end != -1 else len(clean)]

    assert re.search(r"if \(wanted\.empty\(\) && !in_raid\)\s*\n\s*wanted = first_config_id\(\);", body), (
        "there is no out-of-raid fallback location, so the big map is blank "
        "before the first raid"
    )
    # The raid case must NOT take the fallback.
    assert "!in_raid" in body, (
        "the fallback is applied in a raid as well, which would draw the wrong "
        "map under a live raid"
    )


def test_the_raid_note_is_only_shown_in_a_raid():
    """The note explains that the picker is inert IN A RAID. Showing it out of
    raid -- next to a picker that works -- states a rule that is not in force.

    The key is a string literal, so this runs against the literals-intact text.
    """
    only = _strip_comments_only(MAP_CPP.read_text(encoding="utf-8"))
    start = only.index("big_map_loc_note(conf(new InfoDrawValue(")
    end = only.index("big_map_loc_note", start + 20)
    body = only[start:end]

    assert "is_in_raid" in body, (
        "the raid note is shown unconditionally, so out of raid it claims a "
        "restriction that is not in force"
    )
    assert 'i18n::tr("big_map_loc_raid_locked")' in body, "the note lost its text"


def test_the_location_read_has_the_property_fallback():
    """The big map asks for the location id; the radar asks EspModule for it.

    The get_LocationId PROPERTY fallback used to live only in EspModule, so on
    a build where the id is exposed only as a property the radar got an id and
    the big map got "", and the big map's window never opened. One reader, so
    the two views cannot disagree.

    The literal is the subject here, so this runs against the
    literals-intact text.
    """
    only = _strip_comments_only(EFT_API.read_text(encoding="utf-8"))
    start = only.index("inline std::string read_location_id(")
    end = only.find("\n    inline ", start + 10)
    body = only[start : end if end != -1 else len(only)]

    assert "get_LocationId" in body, (
        "eft_api::read_location_id has no get_LocationId property fallback, so "
        "a build that exposes the id only as a property gives the big map an "
        "empty location"
    )
    assert "resolve_method" in body, "the property fallback does not resolve a method"


def test_the_big_map_reports_what_it_drew():
    """One line per map, with the available and drawn counts side by side.

    "The big map shows no static markers" has two answers that look identical
    on screen: the config it resolved has none, or the draw path culled them.
    Only a number tells them apart.
    The "markers=" and "drawn=" labels are STRING LITERALS in the log line, so
    this runs against the literals-intact text.
    """
    only = _strip_comments_only(MAP_CPP.read_text(encoding="utf-8"))
    assert "logged_location_" in only, (
        "the big map has no one-shot diagnostic, so 'no static markers' can "
        "only be answered by looking"
    )
    assert "big_map_static_drawn()" in only, "the diagnostic does not report the drawn count"
    assert "markers=" in only and "drawn=" in only, (
        "the diagnostic does not report the available and drawn counts"
    )
    # The three user-switchable layers report STORE SIZE and DRAWN COUNT as a
    # pair. A transit snapshot that is empty and a transit draw path that culls
    # everything look the same on the map, which is exactly the report that
    # prompted this ("no transit points light up").
    for layer in ("exfils=", "transits=", "players="):
        assert layer in only, (
            f"the diagnostic does not report {layer!r}; an empty snapshot and a "
            f"draw-path cull stay indistinguishable"
        )
    assert "big_map_stores()" in only, (
        "the diagnostic reports counts but does not take them from the locked snapshot"
    )

    # It must be ONE-SHOT. A per-frame trace builds its string every frame,
    # and DEBUG being off does not stop the caller from building the argument.
    assert re.search(r"if \(location != logged_location_\)", only), (
        "the diagnostic is not guarded by the last-logged location, so it "
        "builds a string every frame"
    )


# ---------------------------------------------------------------------------
# Click to teleport.
#
# A click on a marker moves the player there. What makes this easy to get wrong
# is not the teleport itself -- TeleportModule has done that for ages -- but
# telling a click from a pan: every pan ends with the button over the map, and
# most pans end over a building that has a marker on it.
# ---------------------------------------------------------------------------


def test_a_click_that_did_not_drag_is_the_only_thing_that_teleports():
    """The release is what counts, and only when the press stayed put.

    NEGATIVE CONTROL: the first shape of this keyed off the `dragging_` latch,
    which a tap inside one frame never sets -- so the commonest way to click a
    marker (a fast tap) did nothing, while a pan still ended in a teleport.
    """
    clean = _strip_comments(MAP_CPP.read_text(encoding="utf-8"))
    start = clean.index("void MapModule::handle_map_input(")
    end = clean.index("void MapModule::handle_map_click(")
    body = clean[start:end]

    gate = re.search(
        r"if \(io\.MouseReleased\[0\] && !press_moved_ && press_on_map\)\s*\n\s*handle_map_click\(mouse\);",
        body,
    )
    assert gate, (
        "the click path is not gated on 'released, never dragged, and pressed "
        "on the map' -- a pan would end in a teleport"
    )
    for wrong in (
        r"if \(dragging_\)\s*\n\s*handle_map_click",
        r"io\.MouseClicked\[0\]\s*&&[^\n]*handle_map_click",
    ):
        assert not re.search(wrong, body), (
            f"the click is detected by {wrong!r}, which fires on a pan or on a "
            f"press rather than a completed click"
        )

    # "Did the press start on the map" has to come from ImGui's own record of
    # where the button went down; `hovered` describes the mouse NOW, which is
    # the release position, and is true for a drag that began on a menu button.
    assert "io.MouseClickedPos[0]" in body, (
        "the press position is not taken from io.MouseClickedPos; a drag that "
        "started outside the map and ended over it would teleport"
    )

    # A pan let go OUTSIDE the window never reaches the release branch, so the
    # early return has to end the gesture itself; otherwise the drag flag stays
    # set and the next click on the map is swallowed.
    assert re.search(r"if \(!hovered\)\s*\{[^{}]*press_moved_ = false;", body), (
        "releasing off the map does not clear press_moved_, so a pan that ends "
        "outside the window makes the next marker click do nothing"
    )


def test_the_click_and_the_hover_share_one_hit_test():
    """Two markers a pixel apart must resolve the same way every time -- and the
    marker whose ring brightens must be the one a click moves the player to.

    NEGATIVE CONTROL: v1 wrote the nearest-marker loop out inside
    handle_map_click. The hover ring then needs a second copy of the same loop,
    and the failure that produces is the worst kind: a ring around one marker
    while the click teleports to its neighbour. The loop lives on EspModule now,
    and this test fails if either caller grows its own again.
    """
    clean = _strip_comments(MAP_CPP.read_text(encoding="utf-8"))
    body = _slice(clean, "void MapModule::handle_map_click(", "bool MapModule::point_in_legend(")

    assert "esp_->big_map_pickable_at(mouse, marker_pick_radius())" in body, (
        "the click does not go through the shared hit test, so it can disagree "
        "with the ring drawn around the hovered marker"
    )
    assert "big_map_click_teleport->get_value()" in body, (
        "the click-to-teleport toggle is not consulted"
    )
    assert "dist_sq" not in body, (
        "the nearest-marker loop has been copied back into the click; it belongs "
        "in EspModule::big_map_pickable_at, which the ring asks as well"
    )

    esp = _strip_comments(ESP_CPP.read_text(encoding="utf-8"))
    picker = _slice(esp, "const EspModule::big_map_pickable *EspModule::big_map_pickable_at(",
                    "ImVec4 EspModule::big_map_marker_color(")
    assert "big_map_pickables_" in picker and "dist_sq <= best_sq" in picker, (
        "the shared hit test no longer walks the draw pass's own pickables and "
        "keeps the nearest -- two adjacent markers would resolve by draw order"
    )


def test_the_ring_and_the_tooltip_ask_the_same_hit_test():
    """The affordance and its explanation are one answer drawn twice.

    A ring that comes from one list and a tooltip that comes from another is how
    a user ends up hovering a marker that says "Extract" while the click goes to
    the quest objective behind it.
    """
    clean = _strip_comments(MAP_CPP.read_text(encoding="utf-8"))
    for start, end in (
        ("void MapModule::draw_teleport_rings(", "void MapModule::draw_legend("),
        ("void MapModule::draw_marker_hover(", "bool MapModule::teleport_player_to("),
    ):
        body = _slice(clean, start, end)
        assert "esp_->big_map_pickable_at(hover_point, marker_pick_radius())" in body, (
            f"{start.split('(')[0]} does not use the shared hit test, so the ring "
            f"and the tooltip can name different markers on the same frame"
        )

    # One radius, shared by the click and the hover: a ring that never lights up
    # where the click works is worse than no ring at all.
    assert ", marker_pick_radius())" in clean, "the pick radius is not a shared value"


def test_the_legend_and_the_rings_read_one_layer_description():
    """The marker pass, the rings and the legend read the SAME `layers`.

    Three copies of the same checkboxes is how a legend ends up naming a layer
    the map is not drawing -- and the legend is the only thing telling the user
    what those dots are, so a stale row is a lie about the map.
    """
    clean = _strip_comments(MAP_CPP.read_text(encoding="utf-8"))
    overlay = clean[clean.index("void MapModule::draw_overlay(") :]

    assert overlay.count("big_map_markers::layers layers;") == 1, (
        "draw_overlay does not build exactly one layer description"
    )
    assert "note_static_categories(layers, cfg);" in overlay, (
        "the static-category flags are not filled from the config being drawn, "
        "so the legend cannot know which categories this map carries"
    )

    # Every context switch comes from `layers`, never from a checkbox directly:
    # that is the property that makes one description the only description.
    for line in re.findall(r"^\s*ctx\.show_\w+\s*=\s*([^;]+);", overlay, re.MULTILINE):
        assert "->get_value()" not in line, (
            f"draw_overlay feeds the marker pass from a checkbox ({line.strip()}) "
            f"instead of from the layer description the legend reads"
        )
    assert "ctx.show_labels = layers.show_place_names;" in overlay, (
        "place names are not fed from the layer description"
    )

    # Out of a raid there is no player to move, so nothing may promise a
    # teleport: the ring, the legend's mini-ring and its footer all hang off
    # this one value.
    assert re.search(r"layers\.click_teleport\s*=\s*big_map_click_teleport->get_value\(\)"
                     r"[^;]*is_in_raid", overlay), (
        "the click promise is not combined with 'in a raid'; out of raid the map "
        "would ring markers that teleport_player_to() refuses to reach"
    )

    rings = _slice(clean, "void MapModule::draw_teleport_rings(", "void MapModule::draw_legend(")
    assert "big_map_markers::reachable(layers, pick.what)" in rings, (
        "the rings do not ask the shared predicate, so a ring and its legend row "
        "can disagree about the same marker"
    )
    legend = _slice(clean, "void MapModule::draw_legend(", "void MapModule::draw_marker_hover(")
    assert "big_map_markers::legend_rows(layers)" in legend, (
        "the legend does not take its rows from the layer description"
    )
    assert "row.teleportable" in legend, (
        "the legend does not mark the rows a click can reach, so the mini rings "
        "on the swatches would be gone"
    )


def test_the_legend_is_not_part_of_the_map_it_covers():
    """A click on the legend must not fall through to the marker behind it.

    The legend is drawn OVER the map, so both the hover test and the
    press-origin test have to exclude it -- and the release gate itself
    (`!press_moved_ && press_on_map`) is deliberately left alone, which is what
    keeps the click semantics unchanged.
    """
    clean = _strip_comments(MAP_CPP.read_text(encoding="utf-8"))
    body = _slice(clean, "void MapModule::handle_map_input(", "void MapModule::handle_map_click(")

    assert re.search(r"const bool hovered = !point_in_legend\(mouse\)", body), (
        "the hover test does not exclude the legend, so the wheel zooms and the "
        "map drags under a panel that is not part of the map"
    )
    assert re.search(r"const bool press_on_map = !point_in_legend\(press\)", body), (
        "the press-origin test does not exclude the legend, so pressing on a "
        "legend row and releasing over the map teleports"
    )
    assert re.search(
        r"if \(io\.MouseReleased\[0\] && !press_moved_ && press_on_map\)\s*\n\s*handle_map_click\(mouse\);",
        body,
    ), "the release gate changed shape; the legend exclusion belongs on press_on_map"

    # The rect is published by the draw and must be cleared before any early
    # return, or a skipped legend leaves the previous frame's rect eating clicks.
    overlay = clean[clean.index("void MapModule::draw_overlay(") :]
    assert overlay.index("has_legend_rect_ = false;") < overlay.index("if (location.empty()) return;"), (
        "the legend rect is cleared after draw_overlay's early returns, so a "
        "frame that draws no map can leave a stale rect behind"
    )
    pih = _slice(clean, "bool MapModule::point_in_legend(", "static void note_static_categories(")
    assert "if (!has_legend_rect_)" in pih, (
        "point_in_legend does not check whether a legend was drawn, so an empty "
        "rect at the origin would still swallow a click"
    )


def test_the_legend_key_table_matches_the_model():
    """Every kind in big_map_markers.h names a key, and every key is in the dict.

    The harness case proves the header's own table is complete and distinct; this
    is the other half -- that the keys it names are the ones the locales were
    given. Without it a kind could carry a key nobody translated, and i18n::tr
    has no fallback: the user would read `big_map_legend_foo` on the map.
    """
    header = _strip_comments_only(MARKER_MODEL.read_text(encoding="utf-8"))
    keys = set(re.findall(r'return "(big_map_legend_\w+)";', header))
    assert keys == set(LEGEND_KEYS), (
        f"big_map_markers.h names {sorted(keys)} but the test expects "
        f"{sorted(LEGEND_KEYS)}; update both, and translate any new key"
    )


def _slice(text: str, start: str, end: str) -> str:
    """The text from `start` up to (not including) the next `end`."""
    at = text.index(start)
    return text[at : text.index(end, at)]


def test_a_click_can_only_reach_a_marker_that_is_on_the_screen():
    """The pickables are cleared BEFORE the null-draw-list guard.

    A frame that draws no window at all still runs this function, and stale
    targets would leave the previous frame's markers clickable -- a teleport to
    something the user cannot see.
    """
    clean = _strip_comments(ESP_CPP.read_text(encoding="utf-8"))
    start = clean.index("void EspModule::draw_big_map_markers(")
    end = clean.find("\nvoid EspModule::", start + 10)
    body = clean[start : end if end != -1 else len(clean)]

    clear_at = body.index("big_map_pickables_.clear();")
    guard_at = body.index("if (!ctx.draw_list)")
    assert clear_at < guard_at, (
        "big_map_pickables_ is cleared after the null-draw-list early return, "
        "so a frame that draws nothing leaves the last frame's markers clickable"
    )
    assert body.count("big_map_pickables_.push_back(") >= 3, (
        "fewer than three marker kinds publish a click target, so whole "
        "categories of marker are not clickable"
    )


def test_the_teleport_refuses_before_it_touches_a_pointer():
    """Out of raid there is no player, and a pointer from the last raid is dead.

    Both refusals must happen BEFORE the Il2CppObject* is dereferenced: that is
    the only way this can fault.
    """
    clean = _strip_comments(MAP_CPP.read_text(encoding="utf-8"))
    start = clean.index("bool MapModule::teleport_player_to(")
    body = clean[start:]

    raid_at = body.index("game_state::is_in_raid")
    load_at = body.index("main_player_.load(")
    assert raid_at < load_at, (
        "the in-raid check runs after the player pointer is loaded, so the "
        "order no longer guarantees anything about the dereference"
    )

    assert "is_il2cpp_object_strict" in body, (
        "the cached player pointer is not strictly validated before use; it can "
        "outlive the raid that produced it"
    )
    assert "is_il2cpp_object_likely_valid" not in body, (
        "the range test only asks whether the pointer LOOKS managed; the strict "
        "form is what proves the object and its class are readable"
    )

    assert "unity::transform_set_pos(transform, target)" in body
    assert re.search(r"target\.y \+= ", body), (
        "the destination is not lifted off the floor, so arrival drops through "
        "the trigger origin"
    )


def test_the_player_pointer_is_republished_every_frame_and_cleared_at_the_raid_edge():
    """The click runs on the render thread; the pointer is only valid in a raid.

    A stale pointer is the one way this path could fault, so the raid boundary
    has to clear it rather than leave it for the strict check to reject.
    """
    clean = _strip_comments(MAP_CPP.read_text(encoding="utf-8"))

    world = clean[clean.index("MapModule::gameworld_update") :]
    world = world[: world.index("\nvoid ")]
    assert re.search(r"main_player_\.store\(main_player\.get_instance\(\),", world), (
        "gameworld_update does not publish the player for the click path"
    )

    app = clean[clean.index("MapModule::application_update") :]
    app = app[: app.index("\nvoid ")]
    assert re.search(r"main_player_\.store\(nullptr", app), (
        "nothing clears the cached player when the raid ends, so the click path "
        "holds a pointer from the previous raid"
    )
    assert "is_in_raid" in app


# ---------------------------------------------------------------------------
# Zoom.
#
# The big map's zoom predates this work; the radar's was dead. The bug was not
# a missing control -- it was `radar_range`, a slider that stored 400 m while
# the renderer hardcoded 75 m. A control that moves and changes nothing is the
# worst kind of bug, because it reads as working.
# ---------------------------------------------------------------------------


def test_the_radar_renders_the_range_the_zoom_control_names():
    """One function combines base range and zoom, and the renderer calls it.

    NEGATIVE CONTROL: the renderer used to carry `constexpr float range = 75.f;`
    beside a live slider, and both this file's grep and the screen said the
    slider worked.
    """
    esp = _strip_comments(ESP_CPP.read_text(encoding="utf-8"))
    assert "constexpr float range = 75.f" not in esp, (
        "the radar renderer is back to a hardcoded 75 m range, so the zoom "
        "control changes nothing"
    )
    assert esp.count("render_range_meters()") >= 2, (
        "the range is read by only one caller; the picture and the corpse cull "
        "would be free to disagree about what is on screen"
    )

    minimap = _strip_comments(MINIMAP_CPP.read_text(encoding="utf-8"))
    start = minimap.index("float MinimapModule::render_range_meters()")
    body = minimap[start : minimap.index("\nvoid MinimapModule::", start)]
    assert "radar_zoom->get_value()" in body, (
        "render_range_meters does not read the zoom"
    )
    assert "base_range_m / zoom" in body, (
        "the zoom is not applied as a divisor of the base range"
    )
    assert "zoom > 0.01f" in body, (
        "the divisor is trusted; a value from a hand-edited config file can be "
        "zero"
    )


def test_the_radar_wheel_moves_the_zoom_and_the_old_range_is_gone():
    """The wheel must write the control the renderer reads.

    The lying slider was first kept and hidden, and `test_no_orphan_values.py`
    went red: a value hidden from its card and drawn nowhere is a setting
    nothing can change. It is deleted now, and this pins that -- a hidden
    replacement would sit one edit away from being visible again beside a
    zoom that does the same job.
    """
    esp = _strip_comments(ESP_CPP.read_text(encoding="utf-8"))
    start = esp.index("void EspModule::handle_radar_window_input(")
    body = esp[start : esp.index("\nvoid EspModule::", start + 10)]
    assert "radar_zoom" in body, (
        "the radar wheel does not write radar_zoom; it is back to writing a "
        "value the renderer ignores"
    )
    assert re.search(r"radar_zoom", body) and re.search(r"zoom->set_value\(", body), (
        "the wheel reads the zoom but never writes it"
    )
    assert "radar_range" not in body, "the wheel is back to writing radar_range"

    minimap = _strip_comments(MINIMAP_CPP.read_text(encoding="utf-8"))
    header = _strip_comments(MINIMAP_H.read_text(encoding="utf-8"))
    assert "radar_range" not in minimap and "radar_range" not in header, (
        "the legacy Range control is back; it stored 400 m while the renderer "
        "drew 75 m, so it is a control that changes nothing"
    )
    assert '"range_itm"' not in _strip_comments_only(MINIMAP_CPP.read_text(encoding="utf-8")), (
        "range_itm is registered as a config value again"
    )


def test_the_big_map_zoom_wheel_is_multiplicative_against_the_slider():
    """Zooming is a ratio, so a fixed step crawls at 8x and leaps at 1x.

    The wheel multiplies the slider's value rather than replacing it, and
    clamps to the slider's own ceiling so the two cannot disagree.
    """
    clean = _strip_comments(MAP_CPP.read_text(encoding="utf-8"))
    start = clean.index("void MapModule::handle_map_input(")
    body = clean[start : clean.index("void MapModule::handle_map_click(")]
    assert "big_map_zoom->get_value()" in body
    assert re.search(r"current \* \(1\.f \+ io\.MouseWheel", body), (
        "the big map's wheel is not multiplicative"
    )
    assert "big_map_zoom->set_value(next)" in body


# ---------------------------------------------------------------------------
# The default key: ','.
#
# M is the game's recorder and N is ToggleGoggles -- both measured from the
# game's own Control.ini, not assumed -- so the map toggle takes the comma,
# which nothing binds. The floor shortcuts used to be ',' and '.', and had to
# move: a comma that both opens the map and steps a floor is one key doing two
# things in the same window.
# ---------------------------------------------------------------------------


def test_the_big_map_defaults_to_the_comma():
    """Registered with VK_OEM_COMMA, and not with a key the game already owns.

    The ids are string literals, so this runs against the literals-intact text
    and the scan is bounded to register_map's own body.
    """
    only = _strip_comments_only(HOTKEYS_REG.read_text(encoding="utf-8"))
    start = only.index("void hotkeys::register_map(")
    end = only.index("\nvoid ", start + 10)
    body = only[start:end]

    assert "VK_OEM_COMMA" in body, "the big map's default key is not the comma"
    for taken in ("VK_M", "VK_N"):
        assert not re.search(rf"\b{taken}\b(?!_)", body), (
            f"{taken} is bound by the game (record / goggles), so it cannot be "
            f"the default"
        )


def test_the_map_toggle_is_refused_out_of_a_raid():
    """',' is the Russian layout's "б", and the game's own search boxes are the
    keystroke source hotkey_input cannot see -- stash, flea market and handbook
    search all live out of a raid. So the binding carries a can_enable of
    game_state::is_in_raid: out of a raid the key does nothing, and the map is
    opened from its menu checkbox (MapModule::sync_shown_location browses out of
    raid on purpose).

    The predicate is read at press time, so it has to be a callable rather than
    a bool captured at registration.

    NEGATIVE CONTROL: the binding shipped without a can_enable, and with the
    comma as its key, so a "б" typed into the stash search opened the map. Drop
    the lambda and this fails on the first two assertions; make it a captured
    bool and the third one fails.
    """
    only = _strip_comments_only(HOTKEYS_REG.read_text(encoding="utf-8"))
    start = only.index('add_toggle("map.big_map"')
    call = only[start : only.index(");", start)]

    assert "VK_OEM_COMMA" in call, (
        "the big map's default key changed; this test's premise is that it is ','"
    )
    assert "game_state::is_in_raid" in call, (
        "the big map's hotkey is not scoped to a raid, so a 'б' typed into a "
        "stash/flea/handbook search box still opens the map"
    )
    assert re.search(r"\[\s*\]\s*\(\)\s*\{[^}]*is_in_raid", call), (
        "the raid test is not a predicate evaluated at press time, so a map left "
        "open out of a raid could not be closed with the key"
    )
    assert call.index("VK_OEM_COMMA") < call.index("game_state::is_in_raid"), (
        "the raid predicate is not in the can_enable argument position"
    )


def test_the_floor_shortcuts_no_longer_use_the_map_toggle_key():
    """',' opens the map, so it cannot also step a floor."""
    clean = _strip_comments(MAP_CPP.read_text(encoding="utf-8"))
    assert "ImGuiKey_Comma" not in clean, (
        "the comma is still a floor shortcut, so one press both opens the map "
        "and changes the floor"
    )
    assert "ImGuiKey_Period" not in clean, (
        "the period shortcut survived without its comma partner"
    )
    for kept in ("ImGuiKey_LeftBracket", "ImGuiKey_RightBracket", "ImGuiKey_Backslash"):
        assert kept in clean, f"the floor shortcut {kept} is gone"


def test_a_stored_zero_cannot_erase_a_compiled_default():
    """An existing config carries `HK:map.big_map;0;` from before the default.

    Loading that verbatim would cancel the new default for every install that
    has ever saved a config -- which is all of them, and is the only place the
    default is worth having.

    NEGATIVE CONTROL: fly_up/fly_down's keys must keep loading a stored 0, or
    clearing one of those stops persisting; they own their storage, which is
    why the rule tests key_storage as well.
    """
    clean = _strip_comments(HOTKEYS_H.read_text(encoding="utf-8"))
    assert "int default_key = 0;" in clean, (
        "the compiled default is not recorded separately from the live key, so "
        "load() cannot tell what a fresh config would hold"
    )
    assert clean.count("b.default_key = default_key;") == 4, (
        "not all four add_* helpers record the default"
    )
    assert "const bool has_compiled_default = b.default_key != 0 && b.key_storage == nullptr;" in clean, (
        "the stored-zero rule is not scoped to bindings with a compiled default "
        "that do not own their storage"
    )
    assert "if (stored != 0 || !has_compiled_default)" in clean

    config = _strip_comments(CONFIG_CPP.read_text(encoding="utf-8"))
    assert "hotkeys::binding_key(binding) = binding.default_key;" in config, (
        "Reset Defaults restores its own hardcoded copy of the keys instead of "
        "the defaults the bindings were registered with"
    )


# ---------------------------------------------------------------------------
# The keybind gate: is this keystroke ours at all?
#
# tick() reads GetAsyncKeyState, which is process-global and focus-blind. ','
# is now a default binding, so a comma typed into the item search box opened
# the big map, and every binding fired while the player typed in another
# application. The decision itself (three causes, one truth table, an edge
# latch) is covered by tools/harness/test_hotkey_input.cpp; what is checked
# here is that the three causes are actually GATHERED and that the result is
# actually consulted, because a correct header nobody calls guards nothing.
# ---------------------------------------------------------------------------


def _hotkeys_tick_body() -> str:
    clean = _strip_comments(HOTKEYS_H.read_text(encoding="utf-8"))
    start = clean.index("inline void tick()")
    end = clean.index("\n    inline ", start)
    return clean[start:end]


def test_the_gate_is_asked_who_owns_the_keyboard():
    """Foreground window, by process id.

    NEGATIVE CONTROL: tick() used to consult nothing but GetAsyncKeyState, so
    the check below cannot pass on the old body -- `gate.foreground =
    this_process_is_foreground()` is neither in it nor derivable from it.
    """
    clean = _strip_comments(HOTKEYS_H.read_text(encoding="utf-8"))
    start = clean.index("inline bool this_process_is_foreground()")
    helper = clean[start : clean.index("\n    inline ", start)]

    assert "GetForegroundWindow()" in helper, (
        "there is no foreground-window test, so every binding fires while the "
        "player is typing in another application"
    )
    assert "GetWindowThreadProcessId(" in helper, (
        "the foreground window is not resolved to a process; a window belonging "
        "to this process but not the game would be indistinguishable"
    )
    assert "GetCurrentProcessId()" in helper, (
        "the owner id is not compared against this process"
    )

    body = _hotkeys_tick_body()
    for cause in (
        "gate.foreground = this_process_is_foreground();",
        "gate.text_input = hotkey_input::text_input_active.load(",
        "gate.rebind_armed = waiting_for_key.load(",
    ):
        assert cause in body, f"tick() does not gather {cause!r}"


def test_a_text_field_owns_the_keyboard_while_it_is_open():
    """io.WantTextInput, published from the render thread.

    It is read right after ImGui::NewFrame() -- where ImGui computes it -- and
    BEFORE the menu stage that may be silenced, so a thrown card cannot leave
    the flag stale. WantCaptureKeyboard is deliberately not used: it is also
    true whenever any menu item is active, and the hotkeys are meant to work
    with the menu open.
    """
    clean = _strip_comments(DXHOOK_CPP.read_text(encoding="utf-8"))
    after_frame = clean.index("ImGui::NewFrame();")
    assert "hotkey_input::text_input_active.store(" in clean[after_frame:], (
        "the text-input flag is not published after ImGui::NewFrame(), which is "
        "the only place io.WantTextInput has a value for this frame"
    )
    published = clean.index("hotkey_input::text_input_active.store(", after_frame)
    menu_stage = clean.index("if (overlay_stage_live(g_stage_menu))", after_frame)

    assert after_frame < published < menu_stage, (
        "the text-input flag is not published between ImGui::NewFrame() and the "
        "menu stage: before NewFrame it reads the previous-previous frame, and "
        "inside the stage a silenced card leaves it stale"
    )
    assert "ImGui::GetIO().WantTextInput" in clean[after_frame:menu_stage], (
        "the published value is not io.WantTextInput"
    )
    assert "WantCaptureKeyboard" not in clean, (
        "WantCaptureKeyboard is too broad for this: it is true whenever any menu "
        "item is active, which would disable the hotkeys while the menu is open"
    )

    body = _hotkeys_tick_body()
    assert "hotkey_input::take_press(down, pressed[key_code], gate)" in body, (
        "tick() gathers the gate but never consults it, so every cause above is "
        "bookkeeping"
    )


def test_a_new_binding_is_only_captured_from_this_process():
    """Rebinding is the same poll, with the same blind spot.

    Clicking "[ ... ]" arms a capture loop over keys 3..255. GetAsyncKeyState is
    process-global, so alt-tabbing to look something up and typing "abc" there
    used to bind 'a' -- the binding is REGISTERED out of focus, which is the
    reported symptom, and it is a different path from dispatching one.

    NEGATIVE CONTROL: the loop was unguarded; removing the
    `if (this_process_is_foreground())` around it makes this go red and names
    the missing gate.
    """
    clean = _strip_comments(HOTKEYS_H.read_text(encoding="utf-8"))
    start = clean.index("inline void draw_keybind_button(")
    body = clean[start : clean.index("\n    inline ", start)]

    assert "if (this_process_is_foreground())" in body, (
        "the rebind capture loop (keys 3..255) has no foreground check around "
        "it, so a key typed in another application while '[ ... ]' is armed "
        "becomes the binding"
    )
    gate = body.index("if (this_process_is_foreground())")
    loop = body.index("for (int i = 3; i < 256; ++i)")

    # The loop has to be INSIDE the gate, not merely after it: two statements in
    # the same block in the right order would pass a bare index comparison.
    open_brace = body.index("{", gate)
    depth = 0
    close_brace = None
    for i in range(open_brace, len(body)):
        if body[i] == "{":
            depth += 1
        elif body[i] == "}":
            depth -= 1
            if depth == 0:
                close_brace = i
                break
    assert close_brace is not None and open_brace < loop < close_brace, (
        "the rebind capture loop is not inside the foreground check, so a key "
        "typed in another application while the button is armed becomes the "
        "binding"
    )


def test_the_menu_toggle_reads_its_edge_every_frame():
    """Insert must not open the menu from another application -- not even late.

    The low-order bit is "pressed since the previous call", so the read has to
    happen on every frame and the RESULT be gated. Skipping the call while out
    of focus would leave the bit set and open the menu on the frame focus
    returned, which is the same bug with a delay.
    """
    clean = _strip_comments(MENU_CPP.read_text(encoding="utf-8"))
    assert "const bool insert_edge = (GetAsyncKeyState(VK_INSERT) & 1) != 0;" in clean, (
        "the menu-toggle edge is no longer read into a value that can be gated; "
        "a short-circuit on the foreground test would leave the edge pending and "
        "open the menu when focus came back"
    )
    assert "if (insert_edge && hotkeys::this_process_is_foreground())" in clean, (
        "the Insert edge is not gated on this process owning the keyboard, so an "
        "Insert typed into another application opens the menu over it"
    )
    assert not re.search(r"if \(GetAsyncKeyState\(VK_INSERT\) & 1\)", clean), (
        "the ungated form is back"
    )


def test_a_rebind_consumes_the_press_it_is_waiting_for():
    """The key being bound must not also fire the feature it is bound to.

    NEGATIVE CONTROL: tick() used to open with
    `if (waiting_for_key.load(...) != nullptr) return;` -- which skipped the
    loop entirely, so the edge was never latched. A key bound while held then
    fired on the very next frame, which is the reported "I bound ',' to the map
    and it opened the map at the same time".
    """
    body = _hotkeys_tick_body()

    assert not re.search(r"if \(waiting_for_key[^;]*\) return;", body), (
        "tick() still returns before the loop while a rebind is armed, so the "
        "edge is never latched and the key fires as soon as the rebind lands"
    )
    assert re.search(r"if \(!hotkey_input::take_press\(down, pressed\[key_code\], gate\)\)\s*\n\s*continue;", body), (
        "the press is not taken through take_press, which is the function that "
        "latches the edge even while the gate refuses it"
    )


def test_the_gate_header_stays_free_of_win32():
    """hotkey_input.h is compiled by tools/harness/test_hotkey_input.cpp.

    That case is portable -- run.sh runs it with a C++23 compiler and nothing
    else -- so a <Windows.h> here would silently remove the only executable
    coverage of the truth table. The Win32 half (GetForegroundWindow) lives in
    hotkeys.h instead, which the harness cannot compile anyway.
    """
    header = _strip_comments(HOTKEY_INPUT_H.read_text(encoding="utf-8"))
    assert "#include <atomic>" in header, "the published flag is not atomic"
    for forbidden in ("Windows.h", "GetAsyncKeyState", "GetForegroundWindow", "ImGui"):
        assert forbidden not in header, (
            f"hotkey_input.h pulls in {forbidden}, which the portable harness "
            f"case cannot compile"
        )
    assert "inline std::atomic<bool> text_input_active" in header, (
        "the render thread has nothing to publish into"
    )


# ---------------------------------------------------------------------------
# Overlay input ownership
# ---------------------------------------------------------------------------


def _wndproc_body() -> str:
    clean = _strip_comments(DXHOOK_CPP.read_text(encoding="utf-8"))
    start = clean.index("LRESULT WINAPI dxhook::WndProc(")
    end = clean.index("HWND dxhook::create_window(", start)
    return clean[start:end]


def _mutated_wndproc(old: str, new: str) -> str:
    body = _wndproc_body()
    broken = body.replace(old, new, 1)
    assert broken != body, (
        f"the mutation did not apply: {old!r} is not in WndProc any more, so this "
        "control is measuring nothing"
    )
    return broken


def _assert_overlay_owns_input(body: str):
    """One gate decides whether the game sees the message at all.

    The menu counts while it is on screen, close fade included, and the Big Map
    counts while it is open. ImGui still receives every message either way --
    the gate only removes the game from the path.
    """
    assert re.search(
        r"const\s+bool\s+overlay_owns_input\s*=\s*menu::is_visible\(\)\s*\|\|\s*"
        r"menu::big_map_is_open\(\)\s*;",
        body,
    ), (
        "WndProc does not gate on 'menu visible OR Big Map open'; clicks on the "
        "menu (including its close fade) or the Big Map can still reach the game"
    )
    assert re.search(
        r"if\s*\(\s*!overlay_owns_input\s*\)\s*\{\s*"
        r"oWndProc\(hWnd,\s*msg,\s*wParam,\s*lParam\)\s*;\s*\}",
        body,
    ), (
        "oWndProc is not inside the negated ownership gate, so the game receives "
        "messages the overlay should have consumed"
    )
    assert "ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam);" in body, (
        "ImGui no longer receives the window messages, so the overlay itself "
        "would stop responding while it owns input"
    )
    assert body.count("oWndProc(") == 1, (
        "there is a second path to the original window procedure; the ownership "
        "gate can be bypassed"
    )


def test_the_overlay_owns_game_input_while_it_is_on_screen():
    _assert_overlay_owns_input(_wndproc_body())


def test_input_gate_goes_red_when_the_big_map_is_left_out():
    broken = _mutated_wndproc(
        "menu::is_visible() || menu::big_map_is_open()", "menu::is_visible()"
    )
    with pytest.raises(AssertionError, match="Big Map"):
        _assert_overlay_owns_input(broken)


def test_input_gate_goes_red_when_the_menu_is_left_out():
    broken = _mutated_wndproc(
        "menu::is_visible() || menu::big_map_is_open()", "menu::big_map_is_open()"
    )
    with pytest.raises(AssertionError, match="menu"):
        _assert_overlay_owns_input(broken)


def test_input_gate_goes_red_when_the_close_fade_is_excluded():
    broken = _mutated_wndproc("menu::is_visible()", "menu::is_active()")
    with pytest.raises(AssertionError, match="close fade"):
        _assert_overlay_owns_input(broken)


def test_input_gate_goes_red_when_oWndProc_is_ungated():
    broken = _mutated_wndproc(
        "if (!overlay_owns_input)\n    {\n        oWndProc(hWnd, msg, wParam, lParam);\n    }",
        "oWndProc(hWnd, msg, wParam, lParam);",
    )
    with pytest.raises(AssertionError, match="ownership gate"):
        _assert_overlay_owns_input(broken)


# ---------------------------------------------------------------------------
# i18n
# ---------------------------------------------------------------------------


def test_every_big_map_key_exists_in_every_locale():
    files = sorted(p.stem for p in LANG.glob("*.json"))
    assert files == sorted(LOCALES), (
        f"the locale set moved: on disk {files}, in the test {sorted(LOCALES)}. "
        f"Update BOTH -- the point is that no locale is quietly skipped."
    )
    for locale in LOCALES:
        data = json.loads((LANG / f"{locale}.json").read_text(encoding="utf-8"))
        for key in BIG_MAP_KEYS + MINIMAP_KEYS:
            assert key in data, f"{locale}.json is missing {key}"
            assert isinstance(data[key], str) and data[key].strip(), f"{locale}.json has an empty {key}"


def test_no_locale_is_left_showing_english_for_the_new_keys():
    """Each non-English locale must be MOSTLY different from English.

    Not "every key differs": "Zoom", "Follow", "Auto", "Up", "Down" and "Map"
    are cognates that are correct translations in Portuguese, Czech, Slovak,
    Serbian, Italian and Hungarian, and a test that flags them would push the
    next translator into writing "Ampliação" where "Zoom" is the word. The
    number that is meaningful is the bulk: a script that copied the English
    block wholesale leaves only the accidental-cognate keys matching, so
    requiring a majority to differ catches that and does not punish a correct
    cognate. Measured on this tree the worst locale has 3 identical of 15, so
    the limit below leaves room for two more cognates.
    """
    english = json.loads((LANG / "en.json").read_text(encoding="utf-8"))
    minimum_differing = 10  # of len(BIG_MAP_KEYS) == 15
    for locale in LOCALES:
        if locale == "en":
            continue
        data = json.loads((LANG / f"{locale}.json").read_text(encoding="utf-8"))
        identical = [k for k in BIG_MAP_KEYS if data[k] == english[k]]
        assert len(identical) <= len(BIG_MAP_KEYS) - minimum_differing, (
            f"{locale}.json has {len(identical)}/{len(BIG_MAP_KEYS)} of the new "
            f"keys byte-identical to English ({', '.join(identical)}) -- that is "
            f"a copied block, not a translation"
        )

def test_every_legend_key_exists_in_every_locale():
    """The legend is text on the screen, so a missing key is a missing word.

    i18n::tr has no fallback: a key that is not in the file is rendered AS the
    key, which is how a user ends up reading `big_map_legend_quest_find` in the
    corner of the map. BIG_MAP_KEYS are checked the same way; this is the list
    that names the markers themselves.
    """
    for locale in LOCALES:
        data = json.loads((LANG / f"{locale}.json").read_text(encoding="utf-8"))
        for key in LEGEND_KEYS:
            assert key in data, f"{locale}.json is missing {key}"
            assert isinstance(data[key], str) and data[key].strip(), (
                f"{locale}.json has an empty {key}; the legend would draw a blank row"
            )


def test_no_locale_is_left_showing_english_for_the_legend_keys():
    """Same rule as the controls above, on the same grounds: a bulk check.

    "Transit" is the correct German, French and Turkish word, and "Secret" is
    the correct Romanian one, so requiring all twelve to differ would push a
    translator into writing something worse. What must not happen is the block
    being copied wholesale -- measured on this tree, the worst locale has 1
    identical of 12, so the limit below leaves room for three cognates.
    """
    english = json.loads((LANG / "en.json").read_text(encoding="utf-8"))
    minimum_differing = 9  # of len(LEGEND_KEYS) == 12
    for locale in LOCALES:
        if locale == "en":
            continue
        data = json.loads((LANG / f"{locale}.json").read_text(encoding="utf-8"))
        identical = [k for k in LEGEND_KEYS if data[k] == english[k]]
        assert len(identical) <= len(LEGEND_KEYS) - minimum_differing, (
            f"{locale}.json has {len(identical)}/{len(LEGEND_KEYS)} of the legend "
            f"keys byte-identical to English ({', '.join(identical)}) -- that is "
            f"a copied block, not a translation"
        )


# ---------------------------------------------------------------------------
# Extracts and transits are TWO layers, and the map does not borrow its data
# from the ESP card.
# ---------------------------------------------------------------------------


def test_extracts_and_transits_are_two_switches():
    """The card, the two legend rows and the draw pass agree on the split.

    They shared one value (and one label, "Extracts & Transits") until
    2026-11-09: the card's checkbox and BOTH legend rows threw the same
    boolean, so turning the exits off took the transit points with them and a
    user could not see one without the other.

    The check spans the three files that have to agree, because agreeing is
    the property -- any one of them alone can be consistent and wrong.
    """
    only = _strip_comments_only(MAP_CPP.read_text(encoding="utf-8"))
    assert 'new CheckboxValue(true, "big_map_extracts_cb")' in only, (
        "the card has no extract switch of its own"
    )
    assert 'new CheckboxValue(true, "big_map_transits_cb")' in only, (
        "the card has no transit switch of its own"
    )
    assert "big_map_exfils" not in only, "the shared extract/transit value is back"

    clean = _strip_comments(MAP_CPP.read_text(encoding="utf-8"))
    overlay = clean[clean.index("void MapModule::draw_overlay(") :]
    assert "layers.show_extracts = big_map_extracts->get_value();" in overlay, (
        "the extract layer is not fed from its own control"
    )
    assert "layers.show_transits = big_map_transits->get_value();" in overlay, (
        "the transit layer is not fed from its own control"
    )

    toggle = _slice(clean, "void MapModule::toggle_legend_row(", "void MapModule::draw_marker_hover(")
    assert "case big_map_markers::kind::exfil:" in toggle and "target = big_map_extracts;" in toggle, (
        "the extract legend row no longer throws the extract switch"
    )
    assert "case big_map_markers::kind::transit:" in toggle and "target = big_map_transits;" in toggle, (
        "the transit legend row no longer throws the transit switch"
    )

    model = (REPO / "TarkovAddons" / "module" / "big_map_markers.h").read_text(encoding="utf-8")
    assert "add(kind::exfil, in.show_extracts);" in model, (
        "the legend's extract row is not driven by show_extracts"
    )
    assert "add(kind::transit, in.show_transits);" in model, (
        "the legend's transit row is not driven by show_transits"
    )


def test_the_transit_scan_does_not_depend_on_the_extract_switch():
    """`need_transits` asked `need_exfils`, which made the split cosmetic.

    The draw pass could be split and still collect nothing whenever the extract
    layer was off -- the same bug one layer deeper than the checkbox.
    """
    clean = _strip_comments(ESP_CPP.read_text(encoding="utf-8"))
    statements = [line.strip() for line in clean.splitlines() if "const bool need_transits" in line]
    assert len(statements) == 1, "the transit scan gate is missing or duplicated"
    gate = statements[0]
    assert "big_map_transits_on" in gate, (
        "the transit scan does not consult the big map's transit switch"
    )
    assert "big_map_extracts_on" not in gate and "need_exfils" not in gate, (
        "the transit scan still depends on the extract layer: turning exits off "
        "would leave the transit snapshot empty"
    )


def test_the_big_map_gets_its_data_with_every_esp_toggle_off():
    """The two gates that made the map empty when the ESP card was off.

    1. `need_players` did not mention the big map, so the player snapshot the
       map draws from was never published.
    2. `EspModule::is_active()` listed only ESP toggles, and ModuleManager::apply
       skips an inactive module entirely -- so gameworld_update never ran, and
       NO store (extracts, transits, players, switches) was published at all.

    Both are about the map's data source, not about how it is drawn: a second
    scanner in MapModule is the duplication this project already refused.
    """
    clean = _strip_comments(ESP_CPP.read_text(encoding="utf-8"))
    gate_match = re.search(r"const bool need_players\s*=.*?;", clean, re.S)
    assert gate_match, "the player scan gate is missing"
    assert "big_map_on" in gate_match.group(0), (
        "the player snapshot is not collected for the big map, so the map shows "
        "no players unless an ESP toggle happens to be on"
    )

    active = _slice(clean, "bool EspModule::is_active() const", "\nvoid EspModule::")
    assert "minimap_module_self->radar->get_value()" in active, (
        "the radar is not in is_active(): ModuleManager::apply skips the module, "
        "and the radar draws from stores this module publishes"
    )
    assert "map_module_self->big_map->get_value()" in active, (
        "the big map is not in is_active(): turning every ESP toggle off leaves "
        "the map with no extracts, no transits and no players"
    )


def test_the_view_cone_culls_the_esp_draw_not_the_shared_snapshot():
    """The cone is a performance cull for ESP work, not a statement about who
    exists. Erasing off-cone entries before publishing made the radar and the
    big map show only the slice of the raid the camera faced -- the exact
    "depends on ESP's range" behaviour this work removes.

    The ESP box and label loops keep the cull, so nothing ESP-side changed.
    """
    clean = _strip_comments(ESP_CPP.read_text(encoding="utf-8"))
    world = clean[clean.index("EspModule::gameworld_update") :]
    assert "remove_if(temp_players.begin()" not in world, (
        "the view cone erases from the player snapshot again; the radar and the "
        "big map read that snapshot"
    )
    assert clean.count("if (!entry.in_view_cone)") >= 2, (
        "the box and label loops no longer apply the view cone themselves, so "
        "removing it from the store made ESP draw players behind the camera"
    )


def test_the_marker_glyphs_come_from_a_font_that_has_them():
    """◈ (transit) and ◉ (extract) are not in Inter, and the fallback is '?'.

    Measured from the font's cmap, not assumed: Inter carries ■ ▲ ▼ ∆ but not
    U+25C8 or U+25C9 or U+26A1. Both marker layers therefore rendered as the
    same character, which is why the map looked like it had no transit points
    at all. Segoe UI Symbol carries all of them and is merged into the faces
    that draw marker text.
    """
    only = _strip_comments_only(MENU_CPP.read_text(encoding="utf-8"))
    assert "merge_symbol_fallbacks(" in only, "no symbol font is merged"
    assert "seguisym.ttf" in only, "Segoe UI Symbol is not the face that is merged"
    # The HUD face is the one draw_minimap_symbol_marker paints with.
    hud = only[only.index("hud_font_face = load_hud_font"):]
    assert "merge_symbol_fallbacks(hud_font_face" in hud, (
        "the marker font (the HUD face) does not get the symbol fallback"
    )
    # The ranges the merge asks for must include the two missing blocks.
    assert "0x25A0, 0x25FF" in only and "0x2600, 0x26FF" in only, (
        "the merge range does not cover Geometric Shapes / Miscellaneous Symbols"
    )
    # The primary range array is kept for the life of the process: ImFontConfig
    # holds a POINTER to it and setup() returns before the atlas is built.
    assert "static ImVector<ImWchar> unicode_glyph_ranges;" in only, (
        "the glyph-range array is a local again; ImFontConfig keeps a pointer "
        "to it after setup() returns"
    )
