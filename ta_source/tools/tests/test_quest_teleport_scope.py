"""The QUEST TELEPORT's handbook scope, and the rule that it no longer has one.

WHAT THIS FILE IS FOR
---------------------
"Quest item teleport stops working after some time" -- the 2026-10-22 log
answers it. In pid=23344 the quest presses moved 110, 88 and 145 items; the
first handbook-category press came at 18:24; every quest press after that
moved 0, while the wishlist teleport on the same card moved 239. In pid=21416
the same shape: handbook presses at 13:50 and 14:04, quest presses at 14:42
dead from the first one.

The mechanism: filter 1 composed with the card's handbook-category dropdown
(item_categories::matches_teleport_filter case 1). The composition was
deliberate -- "the quest items, from this handbook category" is a question a
player asks -- but the dropdown is a MODE, and nothing clears it when the
player moves on: a category left picked by an earlier handbook teleport
narrowed every later quest press to that one category, and a restriction
nobody can see is indistinguishable from a break.

2026-10-31 08:19:22 is the measurement that closed it: four money-category
presses, then
  containers [filter 1/quest, scoped to handbook category "Деньги"]:
  0 moved / 0 matched ... corpses 15 items 162
with three in-set quest items in the same raid.

The first fix made the composition VISIBLE (the report named the scope). That
was a diagnosis, not a cure: the player still had to clear a dropdown on
another row to make the quest button work. The cure is that case 1 reads
`is_quest` and nothing else, so the tests that used to assert the hand-off now
assert its absence:

  * the quest button hands NO scope to the press
  * the HANDBOOK button hands its label, because filter 6 is the one filter
    the dropdown actually restricts
  * the press report names the scope for filter 6 and never for filter 1
  * the card's preview count marks the scope on the handbook line, where it
    applies, and not on the quest line

The rest of the file is unchanged and still holds: the scope plumbing, the
quest-matched reset, the skipped QuestItemsList line, and the dropdown's
visible reset, which is now the only way the handbook filter changes mode.

NEGATIVE CONTROLS: each one breaks the wiring in a specific way and asserts
that the case notices.
"""

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WORLD_CPP = ROOT / "TarkovAddons" / "module" / "impl" / "WorldModule.cpp"
WORLD_H = ROOT / "TarkovAddons" / "module" / "impl" / "WorldModule.h"
TELEPORT_CPP = ROOT / "TarkovAddons" / "module" / "impl" / "LootTeleportModule.cpp"
HBCAT_H = ROOT / "TarkovAddons" / "config" / "HandbookCategorySelectValue.h"
HBCAT_CPP = ROOT / "TarkovAddons" / "config" / "HandbookCategorySelectValue.cpp"
CATEGORIES_H = ROOT / "TarkovAddons" / "module" / "item_categories.h"

_BLOCK = re.compile(r"/\*.*?\*/", re.S)
_LINE = re.compile(r"//[^\n]*")


def strip_comments(src):
    """Source with both comment forms removed."""
    return _LINE.sub("", _BLOCK.sub("", src))


def body_of(src, start, last=False):
    """From `start` to the first line that is exactly '}'.

    `last` anchors the LAST occurrence: some statements ('loot_batch_items_
    .clear();') appear in the raid reset AND the batch finish, and the finish
    is the one this file means.
    """
    at = src.rindex(start) if last else src.index(start)
    rest = src[at:]
    return rest[:rest.index("\n}")]


class TestQuestTeleportScope(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.world = strip_comments(WORLD_CPP.read_text(encoding="utf-8-sig"))
        cls.world_h = strip_comments(WORLD_H.read_text(encoding="utf-8-sig"))
        cls.teleport = strip_comments(TELEPORT_CPP.read_text(encoding="utf-8-sig"))
        cls.hbcat_h = strip_comments(HBCAT_H.read_text(encoding="utf-8-sig"))
        cls.hbcat_cpp = strip_comments(HBCAT_CPP.read_text(encoding="utf-8-sig"))
        cls.categories = strip_comments(CATEGORIES_H.read_text(encoding="utf-8-sig"))

    # -- the press carries the scope, for the filter that applies it --------------

    def _check_quest_button_hands_no_scope(self, teleport):
        self.assertIn(
            "world_->loot_to_me_impl(1);", teleport,
            "the quest button no longer reads a plain filter-1 press, so it "
            "hands something to the press that filter 1 does not use.")
        self.assertNotIn(
            "world_->loot_to_me_impl(1,", teleport,
            "the quest button hands an argument to the press again -- and the "
            "only argument there is the handbook scope, which narrowed every "
            "quest press to a category picked on another row.")

    def test_the_quest_button_hands_no_scope_to_the_press(self):
        self._check_quest_button_hands_no_scope(self.teleport)

    def _check_handbook_button_hands_the_scope(self, teleport):
        self.assertIn(
            "world_->loot_to_me_impl(6, loot_handbook_category_->get_selected_label());",
            teleport,
            "the handbook button does not hand its scope to the press, so the "
            "one filter the dropdown restricts cannot name the restriction it "
            "matched on.")

    def test_the_handbook_button_hands_its_scope_to_the_press(self):
        self._check_handbook_button_hands_the_scope(self.teleport)

    # -- the rule itself: case 1 reads is_quest and nothing else -----------------

    def _check_case_1_ignores_the_scope(self, categories):
        # Past teleport_filter_name's own `case 1:`, which is a label switch.
        fn = categories.index("matches_teleport_filter(")
        at = categories.index("case 1:", fn)
        end = categories.index("case 2:", at)
        body = categories[at:end]
        self.assertNotIn(
            "handbook_category", body,
            "filter 1 composes with the handbook dropdown again: a category "
            "left picked by an earlier handbook teleport silently narrows every "
            "quest press to it, which is the 'quest teleport stops working' bug.")
        self.assertIn(
            "return in.is_quest;", body,
            "filter 1 no longer decides on is_quest alone, so the answer depends "
            "on something the caller did not name.")

    def test_the_quest_filter_ignores_the_handbook_scope(self):
        self._check_case_1_ignores_the_scope(self.categories)

    def test_the_request_carries_the_scope(self):
        self.assertIn(
            "std::string handbook_scope;", self.world_h,
            "loot_request does not carry the scope, so a press deferred "
            "behind another batch would lose it before it ran.")
        self.assertIn(
            "void loot_to_me_impl(const int filter = 0, std::string handbook_scope = {});",
            self.world_h,
            "loot_to_me_impl takes no scope, so the button has nothing to "
            "hand it.")

    def test_the_impl_stashes_the_scope_on_the_request(self):
        impl = body_of(self.world, "void WorldModule::loot_to_me_impl")
        self.assertIn(
            "loot_request_.handbook_scope = std::move(handbook_scope);", impl,
            "loot_to_me_impl drops the scope, so the press is unscoped and "
            "the report would claim no restriction while the matcher still "
            "applies one.")

    def test_the_press_block_moves_the_scope_to_the_batch(self):
        press = body_of(self.world, "loot_batch_quest_seen_ = 0;")
        self.assertIn(
            "loot_batch_handbook_scope_ = std::move(loot_request_.handbook_scope);",
            press,
            "the press block does not move the scope to the batch, so the "
            "report cannot read it and an unrelated batch finishing between "
            "the click and the press would clear it.")
        # The move happens BEFORE the batch runs, or the first batch reads a
        # scope that has not arrived yet.
        self.assertLess(
            self.world.index("loot_batch_handbook_scope_ = std::move"),
            self.world.index("loot_batch_phase_ = loot_batch_phase::merge_loose;"),
            "the scope arrives at the batch after the batch started, so the "
            "press it belongs to runs unscoped.")

    # -- the report names the scope, for the filter that is scoped ----------------

    def _check_report_names_the_scope(self, world):
        line = body_of(world, 'logger::info("Loot Teleporter [filter "')
        self.assertIn(
            '!loot_batch_handbook_scope_.empty()', line,
            "the batch report does not check the scope, so a scoped handbook "
            "press that moved nothing reads as a break again.")
        self.assertIn(
            "scoped to handbook category", line,
            "the batch report does not name the category, and an id-less "
            "notice is no notice at all.")
        # GATED ON FILTER 6, the only filter the dropdown restricts. While this
        # read `loot_batch_filter_ == 1` the clause claimed a restriction on the
        # quest press -- and once case 1 stopped composing, that claim would be
        # false: the predicate would have moved the items the report said it
        # refused.
        self.assertIn(
            "loot_batch_filter_ == 6", line,
            "the report names the handbook scope for a filter that does not "
            "apply it, so the line describes a restriction the predicate never "
            "made.")
        # The scope is part of the [filter N/name] header, so it is read before
        # the moved count -- the line's first clause answers "which restriction".
        self.assertLess(
            line.index("scoped to handbook category"),
            line.index("]: moved "),
            "the scope is named after the moved count, so a 'moved 0' line "
            "puts its explanation where the reader has already stopped.")

    def test_the_report_names_the_scope_for_the_handbook_filter(self):
        self._check_report_names_the_scope(self.world)

    def test_the_batch_clears_its_scope(self):
        finish = body_of(self.world, "loot_batch_items_.clear();", last=True)
        self.assertIn(
            "loot_batch_handbook_scope_.clear();", finish,
            "the batch keeps its scope after finishing, so the NEXT press "
            "without one would inherit it -- the same stuck-filter bug in a "
            "new shape.")

    def test_the_raid_reset_clears_both_sides(self):
        reset = body_of(self.world, "loot_batch_filter_ = 0;")
        self.assertIn(
            "loot_batch_handbook_scope_.clear();", reset,
            "the raid reset leaves a batch scope behind.")
        self.assertIn(
            "loot_request_.handbook_scope.clear();", reset,
            "the raid reset leaves a pending press's scope behind.")

    # -- the count that lied ------------------------------------------------------

    def _check_press_resets_quest_matched(self, world):
        press = body_of(world, "loot_batch_quest_seen_ = 0;")
        self.assertIn(
            "loot_batch_quest_matched_ = 0;", press,
            "the press does not reset the quest-matched count, so a skipped "
            "QuestItemsList walk prints the PREVIOUS press's match beside "
            "'moved 0' -- the 2026-10-22 18:31 log's most misleading line.")

    def test_the_press_resets_the_quest_matched_count(self):
        self._check_press_resets_quest_matched(self.world)

    # -- the skip that was silent ---------------------------------------------------

    def _check_skip_line(self, world):
        self.assertIn(
            '"Loot Teleporter QuestItemsList: not readable -- "', world,
            "a QuestItemsList walk skipped on a null or unallocated hashset "
            "prints nothing, which is the same silence as 'the walk never "
            "ran' -- the exact ambiguity the unconditional report was written "
            "to remove.")

    def test_a_skipped_quest_list_walk_prints_a_line(self):
        self._check_skip_line(self.world)

    # -- the label the human reads --------------------------------------------------

    def test_the_label_accessor_exists(self):
        self.assertIn(
            "[[nodiscard]] std::string get_selected_label() const;", self.hbcat_h,
            "HandbookCategorySelectValue has no label accessor, so the button "
            "can only hand over a 24-hex MongoID nobody can read.")
        accessor = body_of(self.hbcat_cpp,
                           "std::string HandbookCategorySelectValue::get_selected_label")
        self.assertIn(
            "labels_[static_cast<size_t>(value_)]", accessor,
            "the label accessor does not resolve the display name, so the "
            "report would name the scope by its raw id.")

    def test_the_card_marks_the_scope_on_the_handbook_preview(self):
        quest = self.teleport.index('"Quest item loot: "')
        quest_line = self.teleport[quest:self.teleport.index(";", quest)]
        self.assertNotIn(
            "[scoped: ", quest_line,
            "the quest preview marks a scope filter 1 no longer applies, so the "
            "card explains an unexplained 0 that cannot happen any more.")
        handbook = self.teleport.index('"Handbook category loot: "')
        handbook_block = self.teleport[handbook:self.teleport.index(";", handbook)]
        self.assertIn(
            "[scoped: ", handbook_block,
            "the handbook preview does not mark the scope, so the one filter the "
            "dropdown restricts can still show an unexplained 0.")

    # -- the way back ---------------------------------------------------------------

    def _check_reset_button(self, hbcat_cpp):
        draw = body_of(hbcat_cpp, "void HandbookCategorySelectValue::draw()")
        self.assertIn(
            'ImGui::SmallButton(i18n::tr("quest_reset_btn")', draw,
            "the selection has no visible reset, so the way back to no "
            "restriction is a search for 'All' -- and the composition makes "
            "that search the difference between a quest teleport that works "
            "and one that moves 0.")
        # Always DRAWN, disabled when nothing is picked. The first revision
        # drew the button only past a selection, and that read as NO button:
        # the same day's screenshot showed "> All" and reported its absence.
        self.assertLess(
            draw.index("ImGui::BeginDisabled(!has_selection)"),
            draw.index('ImGui::SmallButton(i18n::tr("quest_reset_btn")'),
            "the reset is not disabled without a selection, so the button "
            "claims there is something to reset when there is not.")
        self.assertIn(
            "ImGui::EndDisabled();", draw,
            "the disabled state is never ended, so everything drawn after "
            "the reset is inert.")
        reset = draw[draw.index('ImGui::SmallButton(i18n::tr("quest_reset_btn")'):]
        self.assertIn(
            "value_ = 0;", reset,
            "the reset leaves the index pointing at the category, so the "
            "label keeps showing it and the matcher keeps applying it.")
        self.assertIn(
            "selected_id_.clear();", reset,
            "the reset leaves the persisted id behind, so the next config "
            "load or label rebuild re-selects the category it never cleared.")

    def test_the_selection_has_a_visible_reset(self):
        self._check_reset_button(self.hbcat_cpp)

    # -- the negative controls --------------------------------------------------------

    def test_control_a_the_report_scope_removed_is_caught(self):
        broken = self.world.replace(
            "!loot_batch_handbook_scope_.empty()", "false")
        self.assertNotEqual(broken, self.world,
                            "the negative control did not change the source.")
        with self.assertRaises(AssertionError):
            self._check_report_names_the_scope(broken)

    def test_control_b_the_press_reset_removed_is_caught(self):
        broken = self.world.replace("loot_batch_quest_matched_ = 0;", "")
        self.assertNotEqual(broken, self.world,
                            "the negative control did not change the source.")
        with self.assertRaises(AssertionError):
            self._check_press_resets_quest_matched(broken)

    def test_control_c_the_handbook_scope_handoff_removed_is_caught(self):
        broken = self.teleport.replace(
            "world_->loot_to_me_impl(6, loot_handbook_category_->get_selected_label());",
            "world_->loot_to_me_impl(6);")
        self.assertNotEqual(broken, self.teleport,
                            "the negative control did not change the source.")
        with self.assertRaises(AssertionError):
            self._check_handbook_button_hands_the_scope(broken)

    def test_control_f_the_quest_scope_handoff_restored_is_caught(self):
        broken = self.teleport.replace(
            "world_->loot_to_me_impl(1);",
            "world_->loot_to_me_impl(1, loot_handbook_category_->get_selected_label());")
        self.assertNotEqual(broken, self.teleport,
                            "the negative control did not change the source.")
        with self.assertRaises(AssertionError):
            self._check_quest_button_hands_no_scope(broken)

    def test_control_g_the_case_1_composition_restored_is_caught(self):
        broken = self.categories.replace(
            "            return in.is_quest;",
            "            if (!in.is_quest) return false;\n"
            "            if (in.handbook_category && in.handbook_category[0])\n"
            "                return in.item_handbook_category == in.handbook_category;\n"
            "            return true;",
            1)
        self.assertNotEqual(broken, self.categories,
                            "the negative control did not change the source.")
        with self.assertRaises(AssertionError):
            self._check_case_1_ignores_the_scope(broken)

    def test_control_d_the_skip_line_removed_is_caught(self):
        broken = re.sub(r'"Loot Teleporter QuestItemsList: not readable -- "',
                        '""', self.world)
        self.assertNotEqual(broken, self.world,
                            "the negative control did not change the source.")
        with self.assertRaises(AssertionError):
            self._check_skip_line(broken)

    def test_control_e_the_reset_button_removed_is_caught(self):
        broken = self.hbcat_cpp.replace(
            'if (ImGui::SmallButton(i18n::tr("quest_reset_btn").c_str()))',
            'if (false)')
        self.assertNotEqual(broken, self.hbcat_cpp,
                            "the negative control did not change the source.")
        with self.assertRaises(AssertionError):
            self._check_reset_button(broken)


if __name__ == "__main__":
    unittest.main()
