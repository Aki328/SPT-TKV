"""The shared SIDEQUEST selection, and the ESP axis that reads it.

WHAT THIS FILE IS FOR
---------------------
Two cards, one quest. The ESP card and the Loot Teleporter card both show a
sidequest picker and both act on the same selection, and the reason is a
failure mode rather than a preference: with two independent pickers, the
teleporter's "Teleport Sidequest Loot" button would move NOTHING while the
ESP card showed a perfectly good quest -- because the teleporter's picker had
nothing picked. A control that is inert for a reason nobody can see is the
failure this project keeps paying for.

So the selection is a process-global (module/sidequest_selection.h), published
whole, and both pickers are views of it.

AND THE TREATMENT SWITCH, the third report: the magenta labels had no
checkbox anywhere. loot_sidequest_labels (default ON) gates every ESP-side
decision -- and the magenta marks every QUEST-REQUIRED row (documents,
instruments, handover items) with NO sidequest pick needed. Keyed to a pick
alone, nothing was magenta unless the player had happened to pick one, and
toggling the switch changed nothing they could see. OFF makes quest-required
rows ordinary loot rows -- the ordinary marker, the ordinary thresholds;
only a pick's filter axis still does anything. The teleporter's filter 7
deliberately does not read it.

AND THE CONTAINER QUESTION, which is the second half of the report:

    "ESP can also dig into containers' contents, will that work for those as
     well?"

Yes -- and it is ONE place, not three. The world loot rows, the container dig
and the corpse dig all call EspModule::loot_ui_filter_allowed, so the axis
added there covers all three. The dig was never a separate filter: it was
always that predicate applied to a row built from a container's inventory.

NEGATIVE CONTROLS: each one breaks the wiring in a specific way and asserts
that the case notices.
"""

import re
import subprocess
import tempfile
import unittest
from pathlib import Path

try:
    from tools.tests.test_zone_site_expansion import msvc_env, find_vcvars64, find_cl
except ImportError:  # pytest may put tools/tests on sys.path instead
    from test_zone_site_expansion import msvc_env, find_vcvars64, find_cl

ROOT = Path(__file__).resolve().parents[2]
SEL_H = ROOT / "TarkovAddons" / "module" / "sidequest_selection.h"
PICKER_CPP = ROOT / "TarkovAddons" / "config" / "SidequestSelectValue.cpp"
ESP_CPP = ROOT / "TarkovAddons" / "module" / "impl" / "EspModule.cpp"
ESP_H = ROOT / "TarkovAddons" / "module" / "impl" / "EspModule.h"
TELEPORT_CPP = ROOT / "TarkovAddons" / "module" / "impl" / "LootTeleportModule.cpp"
APPEAR_CPP = ROOT / "TarkovAddons" / "module" / "impl" / "AppearanceModule.cpp"
LANG = ROOT / "TarkovAddons" / "lang"
TIMEOUT_S = 120

_BLOCK = re.compile(r"/\*.*?\*/", re.S)
_LINE = re.compile(r"//[^\n]*")


def strip_comments(src):
    """Source with both comment forms removed."""
    return _LINE.sub("", _BLOCK.sub("", src))


# The shared selection, compiled, plus a driver that asks the questions.
#
# The header is included AS IT IS -- the whole point is that the decision
# under test is the shipped one, not a copy of it.
DRIVER = r"""
#include "sidequest_selection.h"
#include <cstdio>
#include <memory>
#include <string>
#include <unordered_set>

int main() {
    // 1. THE EMPTY SELECTION IS A VALUE, not a null the caller can forget.
    std::printf("empty_quest      : [%s]\n", sidequest_selection::quest_id().c_str());
    std::printf("empty_ids_null   : %d\n",
        sidequest_selection::item_ids() ? 1 : 0);

    // 2. A SELECTION PUBLISHES ITS ID AND ITS ITEMS together.
    auto ids = std::make_shared<std::unordered_set<std::string>>();
    ids->insert("5bc9b355d4351e6d1509862a");
    ids->insert("56742c284bdc2d98058b456d");
    sidequest_selection::publish("5a0327ba86f77456b9154236", ids);
    std::printf("quest_id         : %s\n",
        sidequest_selection::quest_id().c_str());
    const auto read = sidequest_selection::item_ids();
    std::printf("ids_count        : %zu\n", read ? read->size() : 0);
    std::printf("ids_has_first    : %d\n",
        (read && read->count("5bc9b355d4351e6d1509862a")) ? 1 : 0);
    std::printf("ids_has_other    : %d\n",
        (read && read->count("64aceafcb5bf5e95f50a4c20")) ? 1 : 0);

    // 3. THE READER HOLDS THE SET ALIVE, so a swap cannot pull it away.
    const auto held = sidequest_selection::item_ids();
    sidequest_selection::clear();
    std::printf("held_survives    : %d\n", (held && held->size() == 2) ? 1 : 0);
    std::printf("cleared_quest   : [%s]\n", sidequest_selection::quest_id().c_str());

    // 4. A QUEST WITH NO ITEMS is a selection with an empty set, and an
    //    empty set is "no restriction" for the ESP and "matches nothing" for
    //    the teleporter -- the two conventions differ, and that is deliberate.
    sidequest_selection::publish("5a0327ba86f77456b9154236",
        std::make_shared<std::unordered_set<std::string>>());
    const auto empty_set = sidequest_selection::item_ids();
    std::printf("empty_set_null   : %d\n", empty_set ? 1 : 0);
    std::printf("empty_set_count  : %zu\n", empty_set ? empty_set->size() : 0);
    std::printf("quest_still_set  : %d\n",
        sidequest_selection::quest_id().empty() ? 0 : 1);

    // 5. THE TWO QUESTIONS THE DISPLAY THRESHOLDS ASK. `held` is the 2-item set
    //    from step 3, still alive after the swap that cleared the store.
    std::printf("has_sel_two      : %d\n",
        sidequest_selection::has_selection(held) ? 1 : 0);
    std::printf("wants_member     : %d\n",
        sidequest_selection::wants(held, "5bc9b355d4351e6d1509862a") ? 1 : 0);
    std::printf("wants_stranger   : %d\n",
        sidequest_selection::wants(held, "64aceafcb5bf5e95f50a4c20") ? 1 : 0);
    std::printf("wants_empty_id   : %d\n",
        sidequest_selection::wants(held, "") ? 1 : 0);
    // AN EMPTY SET IS NOT A SELECTION. This is the case that would otherwise
    // turn "a quest that named no items" into an ESP that shows no loot at all.
    std::printf("has_sel_empty    : %d\n",
        sidequest_selection::has_selection(empty_set) ? 1 : 0);
    std::printf("wants_on_empty   : %d\n",
        sidequest_selection::wants(empty_set, "5bc9b355d4351e6d1509862a") ? 1 : 0);
    // And a null one -- the store was cleared in step 3 and never republished
    // with items.
    const std::shared_ptr<const std::unordered_set<std::string>> null_set;
    std::printf("has_sel_null     : %d\n",
        sidequest_selection::has_selection(null_set) ? 1 : 0);
    std::printf("wants_on_null    : %d\n",
        sidequest_selection::wants(null_set, "5bc9b355d4351e6d1509862a") ? 1 : 0);
    return 0;
}
"""


def build_driver(header_text, label="shipped"):
    """Compile the header plus the driver and return the parsed output."""
    with tempfile.TemporaryDirectory() as tmp:
        tmp_path = Path(tmp)
        (tmp_path / "sidequest_selection.h").write_text(
            header_text, encoding="utf-8")
        (tmp_path / "driver.cpp").write_text(DRIVER, encoding="utf-8")
        exe = tmp_path / "driver.exe"
        vcvars = find_vcvars64()
        build = subprocess.run(
            [find_cl(msvc_env(vcvars)), "/nologo", "/EHsc", "/std:c++20", "/W3",
             f"/Fe:{exe}", f"/Fo{tmp_path / 'driver.obj'}",
             str(tmp_path / "driver.cpp")],
            capture_output=True, text=True, cwd=tmp, timeout=TIMEOUT_S,
            env=msvc_env(vcvars),
        )
        if build.returncode != 0 or not exe.exists():
            raise AssertionError(
                f"[{label}] the selection harness did not build:\n"
                f"{build.stdout}\n{build.stderr}")
        run = subprocess.run([str(exe)], capture_output=True, text=True,
                             timeout=TIMEOUT_S)
        vals = {}
        for line in run.stdout.splitlines():
            if ":" in line:
                k, v = line.split(":", 1)
                vals[k.strip()] = v.strip()
        return vals, run.returncode


class TestSharedSidequestSelection(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.shipped = SEL_H.read_text(encoding="utf-8-sig")
        cls.picker = strip_comments(PICKER_CPP.read_text(encoding="utf-8-sig"))
        cls.esp = strip_comments(ESP_CPP.read_text(encoding="utf-8-sig"))
        cls.esp_h = strip_comments(ESP_H.read_text(encoding="utf-8-sig"))
        cls.teleport = strip_comments(TELEPORT_CPP.read_text(encoding="utf-8-sig"))
        cls.appear = strip_comments(APPEAR_CPP.read_text(encoding="utf-8-sig"))
        cls.locales = sorted(LANG.glob("*.json"))

    def _run(self, header_text, label="shipped"):
        vals, code = build_driver(header_text, label)
        for k, v in sorted(vals.items()):
            print(f"    {k} = {v}")
        self.assertEqual(code, 0, f"the harness did not run cleanly:\n{vals}")
        return vals

    def _body(self, fn):
        return body_of(self.esp, fn)

    # -- the shipped behaviour -------------------------------------------------

    def test_the_empty_selection_is_a_value(self):
        """A null the caller can forget to handle is not a state."""
        v = self._run(self.shipped)
        self.assertEqual(v["empty_quest"], "[]",
                         "the empty selection has a quest id, so it is not "
                         "empty.")
        self.assertEqual(v["empty_ids_null"], "0",
                         "the empty selection has no item set, so a caller "
                         "that dereferences it crashes.")

    def test_a_selection_publishes_its_id_and_its_items(self):
        v = self._run(self.shipped)
        self.assertEqual(v["quest_id"], "5a0327ba86f77456b9154236",
                         "the selection did not publish its quest id.")
        self.assertEqual(v["ids_count"], "2",
                         "the selection did not publish its items.")
        self.assertEqual(v["ids_has_first"], "1",
                         "the published set does not hold the first id.")
        self.assertEqual(v["ids_has_other"], "0",
                         "the published set holds an id it should not.")

    def test_a_reader_holds_the_set_alive(self):
        """The set is SWAPPED, so a reader must not lose it mid-read."""
        v = self._run(self.shipped)
        self.assertEqual(v["held_survives"], "1",
                         "a reader's set did not survive a swap, so the "
                         "predicate could read a freed set.")
        self.assertEqual(v["cleared_quest"], "[]",
                         "clear() did not clear the quest id.")

    def test_a_quest_with_no_items_is_still_a_selection(self):
        v = self._run(self.shipped)
        self.assertEqual(v["empty_set_count"], "0",
                         "a quest with no items published a non-empty set.")
        self.assertEqual(v["quest_still_set"], "1",
                         "a quest with no items lost its id, so the two "
                         "conventions -- 'no restriction' for the ESP and "
                         "'matches nothing' for the teleporter -- could not "
                         "be told apart.")

    # -- the wiring ------------------------------------------------------------

    def test_both_cards_read_the_shared_selection(self):
        """The picker is a VIEW of the shared selection, not an owner."""
        self.assertIn(
            "sidequest_selection::publish(", self.picker,
            "the picker does not publish into the shared selection, so the "
            "two cards would each have their own quest.")
        self.assertIn(
            "sidequest_selection::quest_id()", self.picker,
            "the picker does not read the shared selection.")

    def test_the_esp_has_the_axis(self):
        self.assertIn(
            "SidequestSelectValue(\"loot_sidequest_sel\")", self.esp,
            "the ESP card has no sidequest picker.")
        self.assertIn(
            "SidequestSelectValue *loot_sidequest;", self.esp_h,
            "the ESP card does not hold a sidequest picker.")
        # It is drawn by the AUTOMATIC pass, so it must NOT be drawn by hand:
        # a value drawn twice in one frame gets the same ImGui ID twice.
        self.assertNotIn(
            "loot_sidequest->draw();", self.esp,
            "the ESP card draws its sidequest picker by hand AND the "
            "automatic pass draws it again -- the double-draw bug.")

    def test_the_esp_axis_is_in_the_one_predicate(self):
        """THE CONTAINER ANSWER: one predicate, three call sites."""
        self.assertIn(
            "sidequest_selection::item_ids()", self.esp,
            "the ESP's sidequest axis is not in the shared loot predicate.")
        # The three call sites: the world rows, the container dig and the
        # corpse dig. The digs go THROUGH the shared predicate, which is what
        # makes the answer to the container question "yes, automatically".
        for caller, what in (
                ("should_show_container_item", "the container dig"),
                ("should_show_corpse_item", "the corpse dig")):
            self.assertIn(caller, self.esp,
                          f"{what} is gone from the ESP.")
            dig = self.esp[body_index(self.esp, f"bool EspModule::{caller}"):]
            dig = dig[:dig.index("\n}")]
            self.assertIn(
                "loot_ui_filter_allowed(item.template_id, item.name)", dig,
                f"{what} does not go through the shared loot predicate, so "
                "the sidequest axis would not reach it.")

    def test_the_esp_axis_admits_everything_without_a_selection(self):
        """The ESP's convention, and it is the opposite of the teleporter's.

        A filter that hides everything looks like a broken ESP, so no
        selection means no restriction. The teleporter's filter 7 matches
        NOTHING without a selection, because a teleport that moves the whole
        raid is worse than one that moves nothing.
        """
        body = self._body("loot_ui_filter_allowed")
        self.assertIn(
            "sidequest_selection::has_selection(ids)", body,
            "the ESP's sidequest axis does not distinguish an empty selection "
            "from a selection with no items -- so a quest that named no items "
            "would hide EVERY loot row instead of restricting nothing.")
        self.assertIn(
            "!sidequest_selection::wants(ids, template_id)", body,
            "the ESP's sidequest axis does not ask the shared membership "
            "question, so it and the threshold bypass below could disagree "
            "about what the picked quest wants.")

    def test_has_selection_and_wants_are_compiled_not_just_present(self):
        """The two questions the thresholds ask, asked of the shipped header."""
        v = self._run(self.shipped)
        self.assertEqual(v["has_sel_two"], "1")
        self.assertEqual(v["wants_member"], "1",
                         "the picked quest does not recognise its own item.")
        self.assertEqual(v["wants_stranger"], "0",
                         "membership matched an id that is not in the set.")
        self.assertEqual(v["wants_empty_id"], "0",
                         "an empty template id matched, so an unresolved item "
                         "would be treated as wanted.")
        self.assertEqual(v["has_sel_empty"], "0",
                         "an EMPTY set reads as a selection, so a quest that "
                         "named no items would hide every loot row.")
        self.assertEqual(v["wants_on_empty"], "0")
        self.assertEqual(v["has_sel_null"], "0")
        self.assertEqual(v["wants_on_null"], "0",
                         "a null set dereferenced, or matched.")

    # -- the display thresholds, which all run BEFORE the axis ------------------

    def test_the_world_thresholds_bypass_the_quest_rows(self):
        """THE REPORTED BUG: quest items got no ESP label.

        Three gates in the world loot scan `continue` past a row before
        loot_ui_filter_allowed() -- where the sidequest axis lives -- is ever
        reached. Provisions (Show Food & Water is off by default), the minimum
        value slider (the user's sits at 10,000, and documents and instruments
        are usually under it), and the beyond-normal-distance gate (which keeps
        only high-value rows). With no bypass the quest-required rows die here
        and the magenta downstream is colouring rows that never arrive.
        """
        for gate, what in (
                ("if (is_provision && !wants_provisions && !sidequest_bypass)",
                 "the provisions gate"),
                ("bool bypass_filter = is_money || is_corpse_loot || sidequest_bypass ||",
                 "the minimum-value gate"),
                ("if (dist_sq > loot_normal_max_sq && !sidequest_bypass)",
                 "the beyond-normal-distance gate")):
            self.assertIn(
                gate, self.esp,
                f"{what} does not bypass a picked sidequest, so it can drop a "
                "row the player explicitly asked for before the sidequest "
                "axis is reached.")

    def test_the_bypass_is_resolved_before_the_axis_runs(self):
        """The ordering IS the bug, so the ordering is what gets asserted."""
        i_resolved = self.esp.index(
            "const bool in_sidequest = sidequest_wants(item_template_id);")
        i_axis = self.esp.index(
            "if (!loot_ui_filter_allowed(template_id, item_name))")
        self.assertLess(
            i_resolved, i_axis,
            "the sidequest answer is resolved AFTER the shared predicate runs, "
            "so the thresholds in front of it cannot consult it.")

    def test_the_selection_is_resolved_once_per_item_not_once_per_gate(self):
        """Each question is an atomic shared_ptr load, on a 256-item chunk."""
        i0 = self.esp.index(
            "const bool in_sidequest = sidequest_wants(item_template_id);")
        i1 = self.esp.index(
            "if (!loot_ui_filter_allowed(template_id, item_name))")
        self.assertEqual(
            self.esp[i0:i1].count("sidequest_wants("), 1,
            "the world scan asks the sidequest question more than once per "
            "item, so three thresholds cost three atomic loads.")

    def test_both_digs_bypass_the_provisions_threshold(self):
        for caller, what in (("should_show_container_item", "the container dig"),
                             ("should_show_corpse_item", "the corpse dig")):
            body = self._body(caller)
            gate = next((ln for ln in body.splitlines()
                         if "item.is_provision" in ln), None)
            self.assertIsNotNone(gate, f"{what} has no provisions gate any more, "
                                       "so this case has to be re-derived.")
            # The gate may span a continuation line; the bypass lives anywhere
            # in the gate, so the whole gate is what gets searched.
            gate_and_tail = body[body.index(gate):]
            gate_and_tail = gate_and_tail[:gate_and_tail.index("return")]
            self.assertIn(
                "sidequest", gate_and_tail,
                f"{what}'s provisions gate does not bypass a picked sidequest, "
                "so an edible quest item stays hidden in the dig while Show "
                "Food & Water is off.")

    def test_the_container_dig_answers_before_its_minimum_value_gate(self):
        """Ordering again: the early-out has to precede the price floor."""
        body = self._body("should_show_container_item")
        self.assertIn(
            "if (sidequest_active)", body,
            "the container dig has no early-out for a picked sidequest, so its "
            "minimum-value gate still eats the cheap quest items.")
        self.assertLess(
            body.index("if (sidequest_active)"),
            body.index("loot_min_value->get_value()"),
            "the container dig's sidequest early-out comes AFTER its price "
            "floor, so the floor still runs first and the bypass does nothing.")

    # -- the draw site, where the reported labels actually died -----------------

    def test_the_draw_site_hands_a_row_to_the_quest_esp_only_when_it_draws_it(self):
        """THE DOUBLE-LABEL GUARD, and nothing more.

        The skip used to delegate EVERY quest-required row to the Quest Item
        ESP on the theory that it labels those -- and hid the documents the
        moment no sidequest was picked and the quest ESP was off (the
        2026-10-22 report). The skip now asks ONE question: is the Quest Item
        ESP actually drawing this template? Nothing about picks or switches.
        """
        self.assertIn(
            "if (l.is_quest && quest_labelled.count(l.template_id) > 0)",
            self.esp,
            "the draw site's quest-ownership skip does not compare against "
            "what the Quest Item ESP actually draws, so a row it is drawing "
            "gets two labels.")
        skip = self.esp[self.esp.index(
            "if (l.is_quest && quest_labelled.count(l.template_id) > 0)"):]
        skip = skip[:skip.index("continue;")]
        self.assertNotIn(
            "in_sidequest", skip,
            "the quest-ownership skip still asks the sidequest question, so a "
            "quest-required row with no sidequest picked stays label-less.")
        self.assertIn(
            "quest_labelled.insert(q.template_id)", self.esp,
            "the draw site does not collect what the Quest Item ESP actually "
            "draws, so the skip cannot tell ownership from absence.")
        self.assertIn(
            "qe.template_id = std::move(item_template_id);", self.esp,
            "the quest item scan does not carry the template id, so the draw "
            "site has nothing to compare a loot row against.")

    def test_the_draw_site_distance_gate_admits_a_sidequest_row(self):
        """The scan's copy of this threshold is bypassed; the draw's was not.

        A row dropped between the two gates is a row the fix scanned and the
        player never saw, which is the same silent nothing as before.
        """
        self.assertIn(
            "((l.in_sidequest || l.is_quest) && sidequest_labels_on && show_loot)",
            self.esp,
            "the draw site's distance gate does not admit a bypassed quest row "
            "-- picked sidequest or, with no pick, quest-required -- so it "
            "re-applies the threshold the scan already bypassed.")

    def test_the_row_carries_the_sidequest_answer_from_the_scan(self):
        """Resolved once per item at scan time, not per row per frame at draw."""
        self.assertIn(
            "bool in_sidequest = false;", self.esp_h,
            "the loot row does not carry the sidequest answer, so the draw "
            "path would re-ask the shared selection per row per frame.")
        self.assertIn(
            "le.in_sidequest = in_sidequest;", self.esp,
            "the world scan does not store the sidequest answer on the row it "
            "already resolved it for.")

    # -- the sidequest's own colour ---------------------------------------------

    def test_the_sidequest_has_its_own_esp_color(self):
        """The row carries no badge and no prefix, so the colour is the signal."""
        self.assertIn(
            "ColorpickerValue *loot_sidequest_color;", self.esp_h,
            "the ESP card does not hold a sidequest colour.")
        self.assertIn(
            '"loot_sidequest_color_clr"', self.esp,
            "the sidequest colour has no config key, so it cannot be saved.")
        self.assertIn(
            "dis(loot_sidequest_color, !loot_on);", self.esp,
            "the sidequest colour is not disabled with the loot ESP, so the "
            "card shows a colour picker for a feature that is off.")
        self.assertIn(
            "color = loot_sidequest_color->get_value();", self.esp,
            "nothing paints a row in the sidequest colour, so the picker "
            "changes nothing on screen.")
        self.assertGreaterEqual(
            self.appear.count("esp_->loot_sidequest_color,"), 2,
            "the sidequest colour is not on the Appearance card's loot list "
            "and its palette preset, so neither the card nor the colour-blind "
            "preset can reach it.")
        for path in self.locales:
            self.assertIn(
                "loot_sidequest_color_clr",
                path.read_text(encoding="utf-8"),
                f"{path.name} has no sidequest colour key, so that language "
                "shows the raw key beside the picker.")

    def test_the_sidequest_color_is_decided_last(self):
        """It is an identity colour, so it wins over price and over category."""
        i_cat = self.esp.index("color = color_for_loot_category(l.cat);")
        i_sq = self.esp.index("color = loot_sidequest_color->get_value();")
        self.assertLess(
            i_cat, i_sq,
            "the sidequest colour is applied BEFORE the hideout/wishlist "
            "override, so a row that is both loses the colour that names the "
            "picked quest.")

    # -- the treatment's own switch ---------------------------------------------

    def test_the_treatment_has_a_switch_default_on(self):
        """The magenta labels' on/off, beside the picker, and it exists.

        The user's report: "There's no checkbox to enable magenta labels; and
        they should be on by default if ESP for loose loot is on." Without it
        the feature had no visible control anywhere, and a player could not
        tell "off" from "broken".
        """
        self.assertIn(
            "CheckboxValue *loot_sidequest_labels;", self.esp_h,
            "the ESP card does not hold the sidequest treatment switch.")
        self.assertIn(
            'loot_sidequest_labels(conf(new CheckboxValue(true, '
            '"loot_sidequest_labels_cb")))', self.esp,
            "the switch is missing or not default ON, so the labels are off "
            "with no way to see why.")
        self.assertIn(
            "dis(loot_sidequest_labels, !loot_on);", self.esp,
            "the switch is not disabled with the loot ESP, so the card shows "
            "a control for a feature that is off.")
        for path in self.locales:
            self.assertIn(
                "loot_sidequest_labels_cb",
                path.read_text(encoding="utf-8"),
                f"{path.name} has no key for the treatment switch, so that "
                "language shows the raw key on the card.")

    def test_the_switch_gates_the_whole_esp_side(self):
        """OFF = no special treatment for any quest-required row.

        The user's clarification: with the checkbox disabled the loot keeps
        its usual marker -- the ordinary loot colour (cyan by default) and
        the item's own short name. So the scan's bypass flag, the draw-site
        distance gate and the colour all read the switch. The filter axis
        reads it too, and the TELEPORTER's filter 7 does not: a teleport
        button is its own switch.
        """
        body = self._body("loot_ui_filter_allowed")
        self.assertIn(
            "if (loot_sidequest_labels->get_value())", body,
            "the filter axis does not read the treatment switch, so turning "
            "the labels off still restricts the loot list to a picked quest.")
        self.assertIn(
            "(in_sidequest || item_is_quest) &&", self.esp,
            "the scan's bypass flag does not read the quest-required bit, so "
            "with no pick the minimum-value slider still eats the documents.")
        for gate, what in (
                ("((l.in_sidequest || l.is_quest) && sidequest_labels_on && show_loot)",
                 "the draw-site distance gate"),
                ("(l.in_sidequest || l.is_quest))", "the colour")):
            self.assertIn(
                gate, self.esp,
                f"{what} does not read the treatment switch, so it still "
                "applies with the labels off and quest items are not the "
                "ordinary rows the user asked for.")

    def test_the_magenta_needs_no_pick(self):
        """THE 2026-10-22 REPORT: "still no labels; with labels switch either
        on or off."

        With the colour keyed to a PICKED sidequest alone, nothing was magenta
        unless the player had happened to pick one -- and the log + saved
        config prove no pick existed in the reported raid. The documents and
        instruments ARE the feature: the scan's bypass, the draw's distance
        gate and the colour all take the quest-required bit, and the
        ownership skip no longer asks the sidequest question at all.
        """
        self.assertIn(
            "(in_sidequest || item_is_quest) &&", self.esp,
            "the scan's bypass does not include quest-required rows, so a "
            "document under the minimum-value slider dies before the draw.")
        self.assertIn(
            "((l.in_sidequest || l.is_quest) && sidequest_labels_on && show_loot)",
            self.esp,
            "the draw-site distance gate drops quest-required rows the scan "
            "bypassed, so they die between the two gates.")
        self.assertIn(
            "(l.in_sidequest || l.is_quest))", self.esp,
            "the colour keys to a picked sidequest alone, so with nothing "
            "picked nothing is magenta -- the reported state.")
        skip = self.esp[self.esp.index(
            "if (l.is_quest && quest_labelled.count(l.template_id) > 0)"):]
        skip = skip[:skip.index("continue;")]
        self.assertNotIn(
            "in_sidequest", skip,
            "with no pick the skip still hides quest-required rows, so the "
            "magenta has nothing to colour and the report reproduces.")

    # -- the negative controls -------------------------------------------------

    def test_control_a_the_esp_axis_removed_is_caught(self):
        body = self._body("loot_ui_filter_allowed")
        broken = re.sub(r"sidequest_selection::(has_selection|wants)\(",
                        "removed_", body)
        self.assertNotEqual(broken, body,
                            "the negative control did not change the source.")
        with self.assertRaises(AssertionError):
            self.assertIn("sidequest_selection::has_selection(ids)", broken)

    def test_control_d_a_threshold_bypass_removed_is_caught(self):
        """Each of the three world gates, with its bypass taken back out."""
        for gate, weakened in (
                ("if (is_provision && !wants_provisions && !sidequest_bypass)",
                 "if (is_provision && !wants_provisions)"),
                ("bool bypass_filter = is_money || is_corpse_loot || sidequest_bypass ||",
                 "bool bypass_filter = is_money || is_corpse_loot ||"),
                ("if (dist_sq > loot_normal_max_sq && !sidequest_bypass)",
                 "if (dist_sq > loot_normal_max_sq)")):
            broken = self.esp.replace(gate, weakened)
            self.assertNotEqual(broken, self.esp,
                                f"the negative control did not change {gate!r}.")
            with self.assertRaises(AssertionError, msg=gate):
                self.assertIn(gate, broken)

    def test_control_e_the_dig_bypass_removed_is_caught(self):
        """Both digs, with their provisions bypass taken back out."""
        for caller, gate, weakened in (
                ("should_show_container_item",
                 "if (item.is_provision && !wants_provisions && !sidequest_active)",
                 "if (item.is_provision && !wants_provisions)"),
                ("should_show_corpse_item",
                 "if (item.is_provision && !show_provisions->get_value()\n"
                 "        && !(loot_sidequest_labels->get_value() "
                 "&& sidequest_wants(item.template_id)))",
                 "if (item.is_provision && !show_provisions->get_value())")):
            broken = self.esp.replace(gate, weakened)
            self.assertNotEqual(broken, self.esp,
                                f"the negative control did not change {caller}.")
            line = next(ln for ln in body_of(broken, caller).splitlines()
                        if "item.is_provision" in ln)
            self.assertNotIn(
                "sidequest", line,
                f"the control did not actually remove {caller}'s bypass, so "
                "the case cannot be trusted.")

    def test_control_f_the_container_early_out_moved_after_the_floor(self):
        """The ordering claim, broken by swapping the two answers."""
        body = self._body("should_show_container_item")
        early = body.index("if (sidequest_active)")
        floor = body.index("loot_min_value->get_value()")
        swapped = body[:early] + body[floor:] + body[early:floor]
        self.assertNotEqual(swapped, body,
                            "the negative control did not change the source.")
        self.assertGreater(
            swapped.index("if (sidequest_active)"),
            swapped.index("loot_min_value->get_value()"),
            "the control did not move the early-out after the floor.")

    def test_control_g_the_blanket_quest_skip_restored_is_caught(self):
        """The skip, put back to hiding every quest-required row."""
        broken = self.esp.replace(
            "if (l.is_quest && quest_labelled.count(l.template_id) > 0)",
            "if (l.is_quest)")
        self.assertNotEqual(broken, self.esp,
                            "the negative control did not change the source.")
        with self.assertRaises(AssertionError):
            self.assertIn(
                "if (l.is_quest && quest_labelled.count(l.template_id) > 0)",
                broken)

    def test_control_h_the_sidequest_color_unwired_is_caught(self):
        """The colour, present in the picker but never applied to a row."""
        broken = self.esp.replace(
            "if (!l.is_container && !l.is_corpse_loot && sidequest_labels_on &&\n"
            "                        (l.in_sidequest || l.is_quest))\n"
            "                        color = loot_sidequest_color->get_value();",
            "")
        self.assertNotEqual(broken, self.esp,
                            "the negative control did not change the source.")
        with self.assertRaises(AssertionError):
            self.assertIn("color = loot_sidequest_color->get_value();", broken)

    def test_control_k_the_quest_row_bypass_removed_is_caught(self):
        """The scan's bypass, put back to a picked-sidequest-only treatment."""
        broken = self.esp.replace(
            "(in_sidequest || item_is_quest) &&", "in_sidequest &&")
        self.assertNotEqual(broken, self.esp,
                            "the negative control did not change the source.")
        with self.assertRaises(AssertionError):
            self.assertIn("(in_sidequest || item_is_quest) &&", broken)

    def test_control_i_the_treatment_default_flipped_to_off_is_caught(self):
        """The switch shipped OFF, which is the report's complaint in code."""
        on = ('loot_sidequest_labels(conf(new CheckboxValue(true, '
              '"loot_sidequest_labels_cb")))')
        off = on.replace("CheckboxValue(true", "CheckboxValue(false")
        broken = self.esp.replace(on, off)
        self.assertNotEqual(broken, self.esp,
                            "the negative control did not change the source.")
        with self.assertRaises(AssertionError):
            self.assertIn(on, broken)

    def test_control_j_the_axis_gate_removed_is_caught(self):
        """The switch no longer gating the filter axis."""
        body = self._body("loot_ui_filter_allowed")
        broken = body.replace(
            "if (loot_sidequest_labels->get_value())", "if (true)")
        self.assertNotEqual(broken, body,
                            "the negative control did not change the source.")
        with self.assertRaises(AssertionError):
            self.assertIn("if (loot_sidequest_labels->get_value())", broken)

    def test_control_b_the_picker_not_publishing_is_caught(self):
        broken = self.picker.replace(
            "sidequest_selection::publish(quest_id, std::move(set));",
            "(void)quest_id; (void)set;")
        self.assertNotEqual(broken, self.picker,
                            "the negative control did not change the source.")
        self.assertNotIn("sidequest_selection::publish(", broken)

    def test_control_c_the_selection_not_clearing_is_caught(self):
        broken = self.shipped.replace(
            "    inline void clear() {\n"
            "        publish(std::string(), "
            "std::shared_ptr<const std::unordered_set<std::string>>());\n"
            "    }",
            "    inline void clear() {\n"
            "        // (control) the selection is never cleared.\n"
            "    }")
        self.assertNotEqual(broken, self.shipped,
                            "the negative control did not change the header.")
        v = self._run(broken, "control-c")
        self.assertNotEqual(
            v["cleared_quest"], "[]",
            "the control did not stop the selection clearing, so the case "
            "cannot be trusted.")


def body_index(src, needle):
    i = src.find(needle)
    assert i >= 0, needle
    return i


def body_of(src, fn):
    """The comment-stripped body of `bool EspModule::<fn>(...)`.

    Cut at the first line-start close brace, which is the same convention the
    rest of this file already used -- these bodies are not nested one level
    deeper, so `\\n}` is the end of the function and not of a block inside it.
    """
    rest = src[body_index(src, f"bool EspModule::{fn}"):]
    return rest[:rest.index("\n}")]


if __name__ == "__main__":
    unittest.main()
