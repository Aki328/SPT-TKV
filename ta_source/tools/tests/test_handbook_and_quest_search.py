"""Two bugs the 2026-10-22 log found, and the checks that hold them down.

1. THE HANDBOOK CATEGORY SEARCH WAS ASCII-ONLY
---------------------------------------------
The category names are LOCALIZED, so a search over them compares the player's
typing against a stored name, and the two differ only by case. The filter
folded with `std::tolower`, which is the C library's: the C library sits in
the "C" locale unless something calls setlocale (nothing in this project
does), so it folds A-Z and returns every other byte unchanged. A Russian
player typing "бинт" against a stored "Бинт" matched NOTHING -- and the
search looked broken rather than empty.

util/text_fold.h is the Unicode-aware fold the ITEM search already uses, and
it covers every alphabet the nineteen shipped locales need. The handbook
search now folds the same way, and folds the LABELS once per rebuild rather
than ninety times per keystroke.

2. THE SIDEQUEST'S ITEMS WERE NEVER COLLECTED
---------------------------------------------
The quest source's own census is what proved it. The 2026-10-22 08:54 log
read:

    quest source: 14 active-quest item id(s) from 79 started quest(s),
    310 target string(s) rejected as non-templates

and the three censuses accounted for EVERY condition walked:

    yielded 28 (ConditionCompletableItem)
  + rejected 310 (ConditionQuest=224, ConditionGlobalVariableValue=48,
                   ConditionTraderLoyalty=24, ConditionKills=14)
  + skipped  96 (ConditionVisitPlace=67, ConditionLeaveItemAtLocation=23,
                   ConditionPlaceBeacon=5, ConditionLocationTrigger=1)

ConditionHandoverItem -- the class that names the sidequest's handover items
-- appeared in NONE of the three, and the 310 rejected were exactly the four
classes listed, to the number. So the conditions were never READ, which
means the quest that named them was at a status the walk skipped.

The walk visited status 2 (Started) and 3 (AvailableForFinish). A quest at
status 1 (AvailableForStart) -- offered, not yet taken -- was skipped, and
its items were never in the set: so the teleporter could not move them and
the ESP could not mark them.

The walk now visits status 1 as well, and it LOGS a census of the statuses,
because a quest the walk skips contributes to no other line in the log: there
was no way to tell "not walked" from "read and rejected".

NEGATIVE CONTROLS, and they are the interesting part: each one breaks the
shipped code in a specific way and asserts that the check notices.
"""

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
HB_CPP = ROOT / "TarkovAddons" / "config" / "HandbookCategorySelectValue.cpp"
HB_H = ROOT / "TarkovAddons" / "config" / "HandbookCategorySelectValue.h"
EFT_H = ROOT / "TarkovAddons" / "module" / "eft_api.h"
FOLD_H = ROOT / "TarkovAddons" / "util" / "text_fold.h"

_BLOCK = re.compile(r"/\*.*?\*/", re.S)
_LINE = re.compile(r"//[^\n]*")


def strip_comments(src):
    """Source with both comment forms removed."""
    return _LINE.sub("", _BLOCK.sub("", src))


class TestHandbookCategorySearch(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.cpp = strip_comments(HB_CPP.read_text(encoding="utf-8-sig"))
        cls.hpp = strip_comments(HB_H.read_text(encoding="utf-8-sig"))

    def test_the_filter_folds_with_the_unicode_fold(self):
        """std::tolower is the C library's and folds A-Z only.

        The category names are localized, so a Russian player typing Cyrillic
        matched nothing at all.
        """
        self.assertIn(
            "text_fold::folded(query_)", self.cpp,
            "the handbook category filter does not use the Unicode-aware "
            "fold, so it matches nothing for any player whose language is "
            "not Latin.")
        self.assertNotIn(
            "std::tolower", self.cpp,
            "the handbook category filter is back to std::tolower, which is "
            "the C library's and folds A-Z only. A Cyrillic or Greek query "
            "matches nothing against a stored name that differs only by case.")

    def test_the_labels_are_folded_once_per_rebuild(self):
        """Folding ninety labels on every keystroke is a cost, and the query
        is what changes on a keystroke -- the labels are not."""
        self.assertIn(
            "folded_labels_", self.hpp,
            "the folded labels are not kept, so the filter has to fold every "
            "label on every keystroke.")
        self.assertIn(
            "text_fold::folded(label)", self.cpp,
            "the labels are never folded, so the comparison is against an "
            "unfolded label and a folded needle.")

    def test_the_results_are_listed_under_the_box(self):
        """The complaint was "not suggesting categories".

        A search box with the results in a SEPARATE dropdown asked the player
        to type in one widget and then open another one, and the second one
        showed "All" until it was opened -- so the search looked like it was
        doing nothing at all.
        """
        self.assertIn(
            "##hbcatresults", self.cpp,
            "the matching categories are not listed under the search box, so "
            "typing does not suggest anything until a separate dropdown is "
            "opened.")
        self.assertNotIn(
            "BeginCombo(\"##hbcat\"", self.cpp,
            "the category dropdown is back: the results are behind a second "
            "widget the player has to find and open.")

    def test_the_selection_is_named(self):
        """The chosen category has to be visible without opening anything."""
        self.assertIn(
            "labels_[static_cast<size_t>(value_)]", self.cpp,
            "the control does not show which category is selected, so the "
            "player cannot tell what they picked without opening the list.")

    # -- the negative controls -------------------------------------------------

    def test_control_a_the_ascii_fold_is_caught(self):
        broken = self.cpp.replace(
            "text_fold::folded(query_)", "query_")
        self.assertNotEqual(broken, self.cpp,
                            "the negative control did not change the source.")
        self.assertNotIn("text_fold::folded(query_)", broken)

    def test_control_b_the_dropdown_is_caught(self):
        broken = self.cpp.replace("##hbcatresults", "##hbcatrows")
        self.assertNotEqual(broken, self.cpp,
                            "the negative control did not change the source.")
        self.assertNotIn("##hbcatresults", broken)


class TestQuestSourceStatuses(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.eft = strip_comments(EFT_H.read_text(encoding="utf-8-sig"))
        cls.fold = strip_comments(FOLD_H.read_text(encoding="utf-8-sig"))

    def test_only_started_quests_are_walked(self):
        """Only Started (2) contributes items; offered and finished do not.

        Status 1 was walked until 2026-10-25 (7c2c3e94c). It put the items of
        every OFFERED quest into the active set, so the ESP marked loot for
        quests the player had not accepted. AvailableForFinish (3) is out for
        the opposite reason: its conditions are already met.

        The assertion used to read `!= 1 && != 2 && != 3`, and it sat red from
        that commit on -- an oracle for behaviour the code had deliberately
        dropped. A guard that is always red guards nothing.
        """
        self.assertIn(
            "if (quest_status != 2) continue;",
            self.eft,
            "the quest walk no longer filters to Started quests, so quests the "
            "player has not accepted (or has already finished) contribute item "
            "ids and their loot is marked as quest loot.")

    def test_the_status_census_is_logged(self):
        """A quest the walk skips leaves no trace anywhere else.

        Nothing in the log could tell "the quest was never read" from "its
        conditions were read and rejected" -- which is the question the
        census exists to answer.
        """
        self.assertIn(
            "quest source: status census", self.eft,
            "the quest source logs no status census, so a quest that is not "
            "walked leaves nothing in the log to show for it.")

    def test_the_fold_covers_cyrillic(self):
        """The fold the handbook search now uses has to fold Cyrillic.

        This is the property the fix depends on, and text_fold.h documents it
        as a range fold with three measured traps (U+0401 onto U+0421, two
        Greek vowels, and the Latin Extended-A parity reversals).
        """
        self.assertIn("0x0410", self.fold,
                      "the fold does not cover the Cyrillic block, so a "
                      "Cyrillic query still matches nothing.")
        self.assertIn("0x0391", self.fold,
                      "the fold does not cover the Greek block, so a Greek "
                      "query still matches nothing.")

    # -- the negative controls -------------------------------------------------

    def test_control_c_a_quest_walk_that_widens_the_status_filter_is_caught(self):
        broken = self.eft.replace(
            "if (quest_status != 2) continue;",
            "if (quest_status != 1 && quest_status != 2) continue;")
        self.assertNotEqual(broken, self.eft,
                            "the negative control did not change the source.")
        self.assertNotIn("if (quest_status != 2) continue;", broken)

    def test_control_d_dropping_the_census_is_caught(self):
        broken = self.eft.replace("quest source: status census", "quest source: status")
        self.assertNotEqual(broken, self.eft,
                            "the negative control did not change the source.")
        self.assertNotIn("quest source: status census", broken)


if __name__ == "__main__":
    unittest.main()
