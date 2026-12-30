"""The player chams path must run the SAME pipeline as the item and container paths.

What this checks
----------------
The item and container chams surfaces were rebuilt in 2026-10 into one
pipeline: enumerate, collect renderers, SAVE what each renderer looked like,
paint EVERY material slot, carry the original texture across, restore on the
OFF edge, re-apply on a cadence, and take the paint off when the toggle is
switched off.

The player path was the last surface still on the old one-way paint, and it
was rebuilt on 2026-10-21 to the same shape. This file holds that shape in
place, because the failures it is built against are all failures a source
change can silently reintroduce:

  * a paint that touches material[0] only, so a multi-submesh mesh renders as
    a patchwork;
  * a paint with no saved originals, so the OFF edge cannot restore anything;
  * a toggle whose OFF -> ON edge does not clear the applied set, so the
    checkbox is DEAD once it has been used;
  * a paint that re-reads the material it is about to overwrite, so the
    original texture is lost on every re-paint.

None of those are visible in a screenshot of the menu. They are visible in the
source, and that is what is checked here.

The weapon path
---------------
The weapon chams path painted the LOCAL player's own weapon. It is gone, and
its five settings are gone with it -- including the two locale keys that
nobody would have noticed still being translated. A half-removed feature is
worse than a removed one: the checkbox is not on the card, so the value is
unreachable, and the i18n coverage check reads the key as live.

The negative controls
---------------------
Each group has one. A checker that cannot fail is worse than no checker, and
this repo has shipped three of them (tools/README.md and
tools/verify/README.md document the two others plus this one's sibling in
test_chams_scan_accounting.py).

Comments are stripped before anything is read. A checker that can pass on a
comment is not a checker: the source under test is full of prose that names
the very functions and keys this file looks for, and a scanner that reads
comments would report every one of those as live code.
"""

from __future__ import annotations

import json
import re
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
IMPL = REPO / "TarkovAddons" / "module" / "impl"
CHAMS = IMPL / "ChamsModule.cpp"
CHAMS_H = IMPL / "ChamsModule.h"
ESP = IMPL / "EspModule.cpp"
LANGS = REPO / "TarkovAddons" / "lang"

# The five settings the weapon path owned. All of them are gone.
DEAD_WEAPON_KEYS = (
    "weapon_chams_cb",
    "weapon_chams_type_sel",
    "weapon_color_clr",
    "include_scope_cb",
    "include_arms_cb",
)

# The counter names that make up `accounted` in the PLAYER scan's
# reconciliation. If the scan loop gains a branch, this is the list that must
# gain a term -- and this is the test that fails when it does not.
EXPECTED_SUM_TERMS = {
    "null_obj",
    "self",
    "already",
    "no_skins",
    "all_gear",
    "applied",
}

# Counters that must NOT appear in the sum, with the reason each is excluded.
FORBIDDEN_IN_SUM = {
    "zero_renderer": "the ELSE of the applied branch, so those players are "
    "already counted as `applied`",
    "gear_skipped": "an attribute of the gear filter, not a branch of the loop",
    "renderers": "an accumulator over renderers, not players",
    "materials": "an accumulator over material slots, not players",
    "swept": "a count from the end of the pass, not a branch of the loop",
    "examined": "the total the sum is compared against; adding it is circular",
}

# Where the player scan loop starts and stops. Anchored on content rather than
# line numbers, because the file moves.
LOOP_START = "++st.examined"
LOOP_END = "report_player_scan(st,"


def _strip_comments(source: str) -> str:
    """Comments out, so a commented-out branch is not read as a live one."""
    source = re.sub(r"/\*.*?\*/", "", source, flags=re.S)
    source = re.sub(r"//[^\n]*", "", source)
    return source


def _read(path: Path) -> str:
    return path.read_text(encoding="utf-8", errors="replace")


def _slice(text: str, start_marker: str, end_markers: tuple[str, ...]) -> str:
    """The text from `start_marker` up to the nearest `end_marker`.

    The nearest one, not the first and not the union: the file holds several
    functions and several sums, and reading the wrong one is a checker that
    reports on something else.
    """
    start = text.index(start_marker)
    rest = text[start + len(start_marker) :]
    end = len(rest)
    for marker in end_markers:
        idx = rest.find(marker)
        if idx != -1:
            end = min(end, idx)
    return rest[:end]


def _scan_loop_lines() -> list[str]:
    """The player scan's loop, and only that loop.

    The scan is located FIRST and the loop inside it second: the item scan
    carries a `++st.examined` of its own, and a locator that finds the first
    one in the file reads the item loop and every function between the two.
    """
    text = _strip_comments(_read(CHAMS))
    scan = _slice(text, "void ChamsModule::scan_player_chams",
                  ("\nint ChamsModule::", "\nvoid ChamsModule::"))
    lines = scan.splitlines()
    start = next((i for i, l in enumerate(lines) if LOOP_START in l), None)
    assert start is not None, (
        f"{CHAMS.name} no longer contains {LOOP_START!r} in scan_player_chams; "
        "this test is looking at the wrong loop or the loop was renamed. Fix "
        "the locator rather than deleting the assertion."
    )
    end = next((i for i, l in enumerate(lines) if i > start and LOOP_END in l), None)
    assert end is not None, f"{CHAMS.name}: no {LOOP_END!r} after the scan loop"
    return lines[start:end]


def _accounted_terms() -> list[str]:
    """The counter names summed in the PLAYER scan's reconciliation."""
    text = _strip_comments(_read(CHAMS))
    body = _slice(text, "void ChamsModule::report_player_scan", ("\n}",))
    m = re.search(r"const size_t accounted\s*=\s*(.*?);", body, re.DOTALL)
    assert m, f"{CHAMS.name}: no `const size_t accounted = ...` in the player trace"
    return re.findall(r"st\.(\w+)", m.group(1))


def _indent_of(line: str) -> int:
    return len(line) - len(line.lstrip(" "))


def _uncounted_continue_branches(lines: list[str], indent: int) -> list[str]:
    """The `continue` branches that increment no counter of their own.

    A branch that counts nothing is invisible to the sum test, because the sum
    test only knows which counters ARE summed.

    ONLY THE LOOP'S OWN BRANCHES. The scan body contains an inner loop (the
    merge into the saved state), and its `continue` is not a branch of the scan
    -- it skips one renderer, not one player. The branches that count are the
    ones at the loop body's own indentation, so that is what is checked.

    The counter has to be ON the branch, not merely somewhere above it: the
    line above a branch is usually the PREVIOUS branch, complete with its own
    counter, and a scanner that reaches back over it would call every branch
    counted. The one form that reaches back is the block form --

        if (x) {
            ++st.branch;
            continue;
        }

    -- where the line above is the counter itself. That line contains neither
    "if (" nor "continue;", so it is distinguishable from a previous branch.
    """
    uncounted: list[str] = []
    for i, line in enumerate(lines):
        if "continue;" not in line:
            continue
        if _indent_of(line) != indent:
            continue
        if "++st." in line:
            continue
        above = lines[i - 1] if i > 0 else ""
        block_form = (
            above.strip() != ""
            and "if (" not in above
            and "continue;" not in above
            and "++st." in above
        )
        if not block_form:
            uncounted.append(line.strip())
    return uncounted


class TestThePlayerScanReconciles:
    def test_sum_covers_every_branch(self):
        """The documented invariant, asserted rather than asserted-in-prose."""
        counted = _accounted_terms()
        assert len(counted) == len(set(counted)), f"a term is summed twice: {counted}"
        missing = EXPECTED_SUM_TERMS - set(counted)
        assert not missing, (
            f"the accounted sum is missing {sorted(missing)}. Every branch of the "
            "scan loop must appear in the sum or `unaccounted` reports a "
            "non-zero value on a healthy tick."
        )

    def test_sum_has_no_extras(self):
        """A term in the sum that is not a branch is the double-count bug."""
        counted = set(_accounted_terms())
        extra = counted - EXPECTED_SUM_TERMS
        assert not extra, (
            f"the accounted sum contains {sorted(extra)}, which is not a branch "
            "of the scan loop. See FORBIDDEN_IN_SUM for why zero_renderer and "
            "gear_skipped must not be summed: they are attributes of a branch "
            "already counted, so summing them double-counts."
        )

    def test_every_continue_branch_counts_itself(self):
        """A branch that does not count itself is the defect the sum exists for."""
        lines = _scan_loop_lines()
        uncounted = _uncounted_continue_branches(lines, _indent_of(lines[0]))
        assert not uncounted, (
            "these `continue` branches do not increment a counter of their own, "
            "so the players that take them are unattributable:\n  "
            + "\n  ".join(uncounted)
        )

    def test_the_scanner_finds_a_planted_uncounted_branch(self):
        """The negative control.

        A loop with a branch that counts nothing must be reported.
        """
        planted = [
            "    ++st.examined;",
            "    if (!player_obj) { ++st.null_obj; continue; }",
            "    if (player_obj == main_player.get_instance()) { ++st.self; continue; }",
            "    if (applied_players.contains(player_key)) { ++st.already; continue; }",
            "    if (all_renderers.empty()) { ++st.no_skins; continue; }",
            "    if (renderers.empty()) { continue; }",
            "    ++st.applied;",
        ]
        uncounted = _uncounted_continue_branches(planted, _indent_of(planted[0]))
        assert uncounted, (
            "a branch that counts nothing was planted and the scanner did not "
            f"report it; it reported {uncounted}"
        )


class TestThePlayerPathSavesAndRestores:
    def test_the_paint_goes_through_the_shared_list_primitive(self):
        """One paint path, not a second one.

        The item and container surfaces paint through paint_renderer_list; the
        player surface must too, or the three drift apart and a fix to one does
        not reach the others.
        """
        text = _strip_comments(_read(CHAMS))
        scan = _slice(text, "void ChamsModule::scan_player_chams",
                      ("\nint ChamsModule::", "\nvoid ChamsModule::"))
        assert "paint_renderer_list(" in scan, (
            "the player scan does not paint through paint_renderer_list, so it "
            "has its own paint path"
        )

    def test_the_restore_goes_through_the_shared_list_primitive(self):
        """The same argument for the restore."""
        text = _strip_comments(_read(CHAMS))
        body = _slice(text, "int ChamsModule::unpaint_chams_to_player",
                      ("\nint ChamsModule::", "\nvoid ChamsModule::"))
        assert "restore_renderer_list(" in body, (
            "the player restore does not go through restore_renderer_list"
        )

    def test_the_paint_carries_the_saved_originals_not_a_fresh_capture(self):
        """A re-paint must not re-read the material it is about to overwrite.

        get_materials is the INSTANTIATING accessor: once it has run, the
        pristine originals are gone from the renderer. A re-read would capture
        our own chams as the thing to restore, and the original texture would
        be lost on every re-paint.
        """
        text = _strip_comments(_read(CHAMS))
        paint = _slice(text, "int ChamsModule::apply_chams_to_renderer",
                       ("\nint ChamsModule::", "\nstatic ", "\nvoid ChamsModule::"))
        assert "capture_renderer_materials" not in paint, (
            "the paint captures the originals itself, so a re-paint would "
            "capture our own chams as the thing to restore"
        )

    def test_the_capture_is_not_the_instantiating_accessor(self):
        """The capture reads get_sharedMaterials, never get_materials.

        get_materials instantiates, and once it has run the pristine originals
        are gone from the renderer.
        """
        text = _strip_comments(_read(CHAMS))
        capture = _slice(text, "static int capture_renderer_materials",
                         ("\nint ChamsModule::", "\nstatic ", "\nvoid ChamsModule::"))
        assert "get_sharedMaterials" in capture, (
            "the capture does not read get_sharedMaterials, so it reads "
            "whatever the renderer has bound -- which, after a paint, is our "
            "own chams"
        )
        assert "get_materials" not in capture, (
            "the capture uses get_materials, which instantiates"
        )

    def test_the_off_edge_restores(self):
        """Turning the toggle off must take the paint off.

        The old player path never restored anything: the paint stayed on for
        the rest of the raid. The OFF branch has to call the restore.
        """
        text = _strip_comments(_read(CHAMS))
        update = _slice(text, "void ChamsModule::gameworld_update",
                        ("\nvoid ChamsModule::", "\nint ChamsModule::"))
        off = _slice(update, "const bool player_chams_on", ("const bool item_chams_on",))
        assert "unpaint_all_players(" in off, (
            "the player toggle's OFF branch does not restore anything, so the "
            "paint stays on for the rest of the raid"
        )

    def test_the_off_to_on_edge_clears_the_applied_set(self):
        """The OFF -> ON edge, which is what makes the checkbox answer.

        Without it the set still holds every player, the scan skips them all,
        and switching the toggle on again does nothing at all.
        """
        text = _strip_comments(_read(CHAMS))
        update = _slice(text, "void ChamsModule::gameworld_update",
                        ("\nvoid ChamsModule::", "\nint ChamsModule::"))
        on = _slice(update, "const bool player_chams_on", ("const bool item_chams_on",))
        edge = _slice(on, "if (!player_chams_was_enabled_)", ("scan_player_chams",))
        assert "applied_players.clear()" in edge, (
            "the OFF -> ON edge does not clear applied_players, so the toggle "
            "is dead once it has been used"
        )


def _gear_decision_problems(text: str) -> list[str]:
    """Why the gear toggle is deciding on the wrong thing, if it is.

    The decision must come from WHERE a renderer came from -- the body's
    BodySkins, or the worn gear in SlotViews -- and never from what its
    material is called. The name heuristic that used to be here read
    material[0] and matched "belt", so it classed the BD Operator PANTS as gear
    (their first material is the Warbelt) and left the legs unpainted whenever
    the toggle was off, which was its default.
    """
    problems: list[str] = []
    if "renderer_materials_are_gear" in text:
        problems.append("a material-name gear heuristic is back")
    scan = _slice(text, "void ChamsModule::scan_player_chams",
                  ("\nint ChamsModule::", "\nvoid ChamsModule::"))
    if ".gear" not in scan:
        problems.append("the scan does not gate on the renderer's source")
    collector = _slice(text, "int ChamsModule::collect_player_renderers",
                       ("\nint ChamsModule::", "\nvoid ChamsModule::"))
    if "collect_gear_renderers(" not in collector:
        problems.append("the collector never reads the worn-gear SlotViews")
    return problems


class TestGearIsDecidedBySource:
    def test_the_gear_toggle_reads_the_source_not_the_material_name(self):
        problems = _gear_decision_problems(_strip_comments(_read(CHAMS)))
        assert not problems, problems

    def test_the_negative_control_fires_on_a_name_heuristic(self):
        """A name-based gear filter, planted in the scan, must be reported."""
        text = _strip_comments(_read(CHAMS))
        broken = text.replace(
            "if (!include_gear && pr.gear) {",
            "if (!include_gear && renderer_materials_are_gear(materials[r])) {",
        )
        assert broken != text, "the negative control did not change the source."
        assert _gear_decision_problems(broken), (
            "a name-based gear filter was planted and was not reported"
        )


class TestTheWeaponPathIsGone:
    def test_no_module_registers_a_weapon_chams_value(self):
        """No value, in any module."""
        for path in sorted(IMPL.glob("*.cpp")):
            text = _strip_comments(_read(path))
            for key in DEAD_WEAPON_KEYS:
                assert f'"{key}"' not in text, (
                    f"{path.name} still registers the removed key {key!r}"
                )

    def test_no_locale_carries_a_removed_key(self):
        """No locale carries a key for a control that no longer exists.

        A stale key cannot be rendered -- nothing registers it -- so the drift
        is harmless in itself. It is still worth removing: the i18n coverage
        check reads a key that is USED as live, and a half-removed feature is
        the state where that stops being true.
        """
        for path in sorted(LANGS.glob("*.json")):
            keys = json.loads(_read(path))
            for key in DEAD_WEAPON_KEYS:
                assert key not in keys, f"{path.name} still carries {key!r}"

    def test_the_removal_is_not_merely_a_rename(self):
        """A rename would leave the feature alive under another name.

        The weapon path had a paint of its own; the shared primitives are the
        only paint path now.
        """
        text = _strip_comments(_read(CHAMS))
        assert "chams::weapon" not in text, (
            "the weapon path still has its own Tracy zone, so it is still there"
        )

    def test_the_negative_control_fires_on_a_planted_weapon_value(self):
        """The negative control.

        A module that registers one of the removed keys must be reported.
        """
        planted = 'weapon_chams(conf(new CheckboxValue(false, "weapon_chams_cb")));'
        reported = [key for key in DEAD_WEAPON_KEYS if f'"{key}"' in planted]
        assert reported, (
            "a removed key was planted and the scanner did not report it; it "
            f"reported {reported}"
        )


def _headline_body(text: str) -> str:
    return _slice(text, "EspModule::label_block EspModule::build_player_headline_block",
                  ("\nvoid EspModule::", "\nEspModule::"))


def _weapon_body(text: str) -> str:
    return _slice(text, "EspModule::label_block EspModule::build_player_weapon_block",
                  ("\nvoid EspModule::",))


def _health_body(text: str) -> str:
    return _slice(text, "void EspModule::draw_player_health_bar", ("\nEspModule::",))


def _optic_body(text: str) -> str:
    return _slice(text, "void EspModule::draw_player_label_text_optic",
                  ("\nvoid EspModule::", "\nImVec4 EspModule::"))


def _layout_problems(text: str) -> list[str]:
    """What is wrong with the player label pieces, as the layout was asked for.

    ABOVE the box: distance, type, name. LEFT of the box: the health bar and
    its number. BELOW the box: the weapon.
    """
    problems: list[str] = []

    headline = _headline_body(text)
    for token in ("entry.dist_utf8", "entry.role_utf8", "entry.nickname_utf8"):
        if token not in headline:
            problems.append(f"the headline never mentions {token}")
    # ... and nothing else: the health has the bar to sit with, the weapon has
    # the space under the box.
    if "entry.weapon_utf8" in headline or "hp_pct" in headline:
        problems.append("the headline carries the weapon or the health")

    weapon = _weapon_body(text)
    if "entry.weapon_utf8" not in weapon:
        problems.append("the weapon piece never mentions the weapon")

    health = _health_body(text)
    for token in ("entry.hp_pct", "std::format", "draw_simple", "bar_x"):
        if token not in health:
            problems.append(f"the health bar never mentions {token}")

    # Placement, as coordinates rather than as prose: the headline's BOTTOM
    # edge above the box's top, the weapon's TOP edge under the box's bottom.
    if "box_pos.y - 4.f * sf - headline.height" not in text:
        problems.append("the headline is not placed above the box")
    if "feet_y + 6.f * sf" not in text:
        problems.append("the weapon is not placed under the box")

    return problems


def _weapon_name_problems(text: str) -> list[str]:
    """How the held weapon gets its NAME -- the half that read wrong."""
    problems: list[str] = []
    if "try_get_equipped_weapon_item" not in text:
        problems.append("the ESP does not resolve the held weapon item")
    if "resolve_localized_item_name(weapon_item)" not in text:
        problems.append("the held weapon is not named through the item resolver")
    if "try_get_equipped_weapon_name" in text:
        problems.append("the ESP still asks the template for the weapon's name")
    return problems


def _optic_problems(text: str) -> list[str]:
    optic = _optic_body(text)
    return [name for name in ("build_player_headline_block", "build_player_weapon_block")
            if name not in optic]


class TestTheEspWeaponLine:
    def test_the_toggle_exists_and_is_registered(self):
        """The control has to be on the card, or the feature is unreachable."""
        text = _strip_comments(_read(ESP))
        assert "show_player_weapon_cb" in text, (
            "the ESP has no `show_player_weapon_cb` value, so the weapon line "
            "has no control"
        )

    def test_the_weapon_is_resolved_from_the_player(self):
        """The name has to come from the game, not from a guess."""
        problems = _weapon_name_problems(_strip_comments(_read(ESP)))
        assert not problems, problems

    def test_the_pieces_are_where_the_user_asked(self):
        """Distance + type + name above, health left, weapon under.

        This is the layout that was asked for. The three-line block it
        replaced drew the name INSIDE the box, on top of the body it was
        describing, with the health and the weapon stacked under it.
        """
        problems = _layout_problems(_strip_comments(_read(ESP)))
        assert not problems, problems

    def test_both_draw_paths_draw_both_pieces(self):
        """The plain path and the optic path must draw the same two pieces.

        They are separate functions, and a piece added to only one of them is
        invisible for every player whose labels take the other path.
        """
        problems = _optic_problems(_strip_comments(_read(ESP)))
        assert not problems, problems

    # ---- negative controls ----
    def test_control_a_a_weapon_on_the_headline_is_caught(self):
        text = _strip_comments(_read(ESP))
        broken = text.replace("line.text = std::move(first);",
                              "line.text = std::move(first); line.text += entry.weapon_utf8;")
        assert broken != text, "the negative control did not change the source."
        assert _layout_problems(broken), (
            "a weapon appended to the headline was not reported"
        )

    def test_control_b_a_headline_inside_the_box_is_caught(self):
        text = _strip_comments(_read(ESP))
        broken = text.replace("{centre_x, box_pos.y - 4.f * sf - headline.height}",
                              "{centre_x, box_pos.y + 10.f * sf}")
        assert broken != text, "the negative control did not change the source."
        assert _layout_problems(broken), (
            "a headline drawn inside the box was not reported"
        )

    def test_control_c_a_health_number_left_out_of_the_bar_is_caught(self):
        text = _strip_comments(_read(ESP))
        broken = text.replace(
            "    esp_text::draw_simple(draw_list, hud_font, font,\n"
            "                          {bar_x - 3.f * sf - size.x * 0.5f, (bar_top + bar_bottom) * 0.5f}, col, text, entry.distance,\n"
            "                          esp_text::draw_layer::combat);\n",
            "")
        assert broken != text, "the negative control did not change the source."
        assert _layout_problems(broken), (
            "a health bar with no number beside it was not reported"
        )

    def test_control_d_a_weapon_name_from_the_template_is_caught(self):
        text = _strip_comments(_read(ESP))
        broken = text.replace("resolve_localized_item_name(weapon_item)",
                              "eft_api::try_get_item_display_name(weapon_item)")
        assert broken != text, "the negative control did not change the source."
        assert _weapon_name_problems(broken), (
            "a weapon named from the template's own field was not reported"
        )

    def test_control_e_an_optic_path_with_only_the_headline_is_caught(self):
        text = _strip_comments(_read(ESP))
        broken = text.replace(
            "const auto weapon_block = build_player_weapon_block(entry, color);\n"
            "    if (!weapon_block.lines.empty())\n"
            "        draw_player_label_block(draw_list, {label_screen.x, label_screen.y + 4.f * sf}, "
            "weapon_block, entry.distance);",
            "")
        assert broken != text, "the negative control did not change the source."
        assert _optic_problems(broken), (
            "an optic path that draws no weapon was not reported"
        )
