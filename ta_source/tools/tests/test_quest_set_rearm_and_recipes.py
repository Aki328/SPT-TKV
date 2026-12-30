"""The quest list's failed walk must not spend the re-arm, and the hideout's
recipes task must not become a request loop.

What this file exists for
------------------------
`tools/handoff_hideout_quest_set.md` (filed 2026-10-19) found two defects that
are the same shape -- a guard that was meant to stop something expensive
instead became the thing that caused the failure -- plus a third that is a
per-frame cost.

  1. THE QUEST RE-ARM WAS SPENT BY A FAILED WALK.
     `QuestModule.cpp` consumed `quest_list_refresh_requested_` on the
     failure path (`_questsData unavailable`), so a raid whose quest book was
     not ready on the first `gameworld_update` published an empty list,
     spent the re-arm, and showed nothing for the WHOLE raid. The re-arm is
     what makes the first scan of a raid happen at all.

  2. THE RECIPES TASK BOUND BECAME A REQUEST LOOP.
     `HideoutModule.cpp` dropped the outstanding task when the bound tripped
     and then fell straight through to the `if (!schemes_task_)` block and
     issued a FRESH request in the same pass. So: issue -> poll -> poll ->
     bound trips -> abandon -> issue again in the same pass -> poll ... one
     new managed round trip every two passes, forever, while the hideout was
     open and the endpoint was slow.

  3. THE QUEST ROWS LINE WAS BUILT EVERY FRAME.
     The line was gated on "did the string change", which means the string
     had to EXIST to be compared -- and building it cost five
     `std::to_string` allocations, six appends, and a
     `quest_select->get_options()` that returns a `std::vector` BY VALUE
     (so it heap-allocated), every frame, for the whole raid.

WHY THESE ARE CHECKED AS TEXT AND NOT COMPILED. The first and third are
control flow inside a function that cannot be compiled standalone (it walks
managed objects), and the second is a sequence inside `refresh_recipes`,
which is also IL2CPP-bound. So these are TEXT checks -- but they are
anchored on the exact statements, and each one has a NEGATIVE CONTROL: the
check is run against a deliberately broken copy of the file and must go red.
A text check that cannot fail is not a checker, and that rule is the reason
the controls are here.

WHAT THE CONTROLS PROVE
-----------------------
  A. the quest re-arm spent on the failure path put back -> the re-arm
     check goes red.
  B. the recipes fresh request in the same pass put back -> the request
     loop check goes red.
  C. the per-frame string construction put back -> the cost check goes
     red.
"""

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
QUEST_CPP = ROOT / "TarkovAddons" / "module" / "impl" / "QuestModule.cpp"
QUEST_H = ROOT / "TarkovAddons" / "module" / "impl" / "QuestModule.h"
HIDEOUT_CPP = ROOT / "TarkovAddons" / "module" / "impl" / "HideoutModule.cpp"
SELECT_H = ROOT / "TarkovAddons" / "config" / "SelectValue.h"

_BLOCK = re.compile(r"/\*.*?\*/", re.S)
_LINE = re.compile(r"//[^\n]*")


def strip_comments(src):
    """Source with both comment forms removed."""
    return _LINE.sub("", _BLOCK.sub("", src))


def extract_fn(src, signature):
    """The body of a function, by its signature. Used to scope a check."""
    start = src.find(signature)
    if start < 0:
        raise AssertionError(f"{signature!r} not found")
    open_at = src.find("{", start)
    depth, i, n = 0, open_at, len(src)
    while i < n:
        if src[i] == "{":
            depth += 1
        elif src[i] == "}":
            depth -= 1
            if depth == 0:
                return src[start:i + 1]
        i += 1
    raise AssertionError(f"unbalanced braces after {signature!r}")


class TestQuestRearmSurvivesAFailedWalk(unittest.TestCase):
    """The quest re-arm is what makes the first scan of a raid happen."""

    @classmethod
    def setUpClass(cls):
        cls.quest_cpp = strip_comments(QUEST_CPP.read_text(encoding="utf-8-sig"))
        cls.quest_h = strip_comments(QUEST_H.read_text(encoding="utf-8-sig"))
        cls.hideout_cpp = strip_comments(HIDEOUT_CPP.read_text(encoding="utf-8-sig"))

    def _failure_path(self, src):
        """The `_questsData unavailable` branch, with comments stripped.

        It lives in `gameworld_update`, which is where the list walk runs.
        """
        body = extract_fn(src, "void QuestModule::gameworld_update(")
        marker = "_questsData unavailable"
        at = body.find(marker)
        self.assertNotEqual(at, -1, "the failure path is gone; the check is stale")
        # From the marker to the end of that `if` block.
        depth = 0
        started = False
        for i in range(at, len(body)):
            if body[i] == "{":
                depth += 1
                started = True
            elif body[i] == "}":
                depth -= 1
                if started and depth == 0:
                    return body[at:i + 1]
        raise AssertionError("unbalanced braces in the failure path")

    def test_the_failure_path_keeps_the_rearm_armed(self):
        branch = self._failure_path(self.quest_cpp)
        self.assertNotIn(
            "quest_list_refresh_requested_ = false;",
            branch,
            "the failure path still SPENDS the re-arm. The walk failed, so "
            "the request was NOT serviced -- and the re-arm is what makes "
            "the first scan of a raid happen at all. A raid whose quest "
            "book was not ready on the first frame published an empty list "
            "and showed nothing for the whole raid.")

    def test_the_failure_path_is_bounded(self):
        """A quest book that never becomes readable must not walk every frame."""
        branch = self._failure_path(self.quest_cpp)
        self.assertIn(
            "quest_list_read_retries_",
            branch,
            "the failure path has no retry bound, so a quest book that never "
            "becomes readable walks the quest list every frame for the whole "
            "raid.")
        self.assertIn(
            "kQuestListMaxReadRetries",
            self.quest_h,
            "the retry bound is not declared.")

    def test_the_retry_budget_is_reset_at_the_raid_boundary(self):
        """A raid whose book was late must not inherit the last raid's budget.

        Otherwise "the book took a while" becomes "the book is never read",
        which is the bug the re-arm exists to fix.
        """
        boundary = extract_fn(self.quest_cpp, "void QuestModule::draw_overlay(")
        self.assertIn(
            "quest_list_read_retries_ = 0;",
            boundary,
            "the retry budget is not reset at the raid boundary, so a raid "
            "whose quest book was slow to appear inherits the previous "
            "raid's exhausted budget and never reads the list at all.")

    def test_control_a_putting_the_spent_rearm_back_is_caught(self):
        """The negative control: the defect, reintroduced, must be caught."""
        original = QUEST_CPP.read_text(encoding="utf-8-sig")
        broken = original.replace(
            "if (quest_list_read_retries_ < kQuestListMaxReadRetries) {",
            "quest_list_refresh_requested_ = false;\n"
            "        if (quest_list_read_retries_ < kQuestListMaxReadRetries) {")
        self.assertNotEqual(broken, original,
                            "the negative control did not change the file.")
        branch = self._failure_path(strip_comments(broken))
        self.assertIn(
            "quest_list_refresh_requested_ = false;",
            branch,
            "the control did not reintroduce the spent re-arm, so the "
            "positive check cannot be trusted.")


class TestRecipesTaskDoesNotLoop(unittest.TestCase):
    """The bound must end the pass, not re-request in it."""

    @classmethod
    def setUpClass(cls):
        cls.hideout_cpp = strip_comments(
            HIDEOUT_CPP.read_text(encoding="utf-8-sig"))

    def _abandon_branch(self, src):
        body = extract_fn(src, "void HideoutModule::refresh_recipes(")
        at = body.find("hideout_recipes_task_polls_exhausted(")
        self.assertNotEqual(at, -1, "the bound is gone; the check is stale")
        start = body.rfind("if (schemes_task_", 0, at)
        depth = 0
        started = False
        for i in range(start, len(body)):
            if body[i] == "{":
                depth += 1
                started = True
            elif body[i] == "}":
                depth -= 1
                if started and depth == 0:
                    return body[start:i + 1]
        raise AssertionError("unbalanced braces in the abandon block")

    def test_the_abandon_does_not_re_request_in_the_same_pass(self):
        branch = self._abandon_branch(self.hideout_cpp)
        self.assertIn(
            "return;",
            branch,
            "the abandon block does not END THE PASS, so the code falls "
            "straight into the `if (!schemes_task_)` block and issues a "
            "FRESH managed request in the same pass. That turns the bound "
            "into a request LOOP: one new round trip every two passes, "
            "forever, for as long as the hideout is open and the endpoint "
            "is slow.")

    def test_the_abandon_drops_the_pointer(self):
        """The crash exposure is the UNROOTED pointer, so it must be dropped."""
        branch = self._abandon_branch(self.hideout_cpp)
        self.assertIn(
            "schemes_task_ = nullptr;",
            branch,
            "the abandon block does not drop the outstanding task, so the "
            "unrooted managed pointer is held across another pass -- the "
            "2026-10-18 crash class.")

    def test_control_b_putting_the_fresh_request_back_is_caught(self):
        original = HIDEOUT_CPP.read_text(encoding="utf-8-sig")
        # Remove the `return;` that ends the abandon pass, so the code falls
        # through to the `if (!schemes_task_)` block and issues a fresh
        # request in the same pass -- the defect, reintroduced.
        broken, n = re.subn(
            r"(// that actually removes the crash exposure\.\n)(\s*)return;",
            r"\1\2/* control: the request loop is back */",
            original, count=1)
        self.assertEqual(n, 1,
                         "the negative control did not change the file, so it "
                         "would prove nothing.")
        branch = self._abandon_branch(strip_comments(broken))
        self.assertNotIn(
            "return;",
            branch,
            "the control did not reintroduce the request loop, so the "
            "positive check cannot be trusted.")


class TestQuestRowsLineIsNotBuiltEveryFrame(unittest.TestCase):
    """The per-frame cost: a line that changes rarely must not be built often."""

    @classmethod
    def setUpClass(cls):
        cls.quest_cpp = strip_comments(QUEST_CPP.read_text(encoding="utf-8-sig"))
        cls.select_h = strip_comments(SELECT_H.read_text(encoding="utf-8-sig"))

    def test_the_line_is_not_built_outside_the_change_gate(self):
        body = extract_fn(self.quest_cpp, "void QuestModule::draw_overlay(")
        at = body.find("quest rows:")
        self.assertNotEqual(at, -1, "the quest rows line is gone; the check is stale")
        # The line's construction, and the gate it must sit inside.
        block = body[max(0, at - 1500):at + 400]
        self.assertIn(
            "option_count()",
            block,
            "the quest rows line does not use option_count(), so it still "
            "calls get_options() -- which returns a std::vector BY VALUE and "
            "heap-allocates it -- every frame.")
        self.assertNotIn(
            "get_options()",
            block,
            "the quest rows line still calls get_options(), which copies a "
            "vector on every frame for a number it only wants the size of.")

    def test_the_construction_is_inside_the_change_gate(self):
        """The gate has to come FIRST, or the string is built to be compared."""
        body = extract_fn(self.quest_cpp, "void QuestModule::draw_overlay(")
        at = body.find("last_kept")
        self.assertNotEqual(at, -1, "the change gate is gone; the check is stale")
        # The first construction of the logged string must come AFTER the
        # comparison that decides to log it.
        logged_at = body.find("logger::info(", at)
        self.assertNotEqual(logged_at, -1, "the log call is gone")
        before = body[at:logged_at]
        self.assertIn(
            "if (", before,
            "the string is built before the change gate, so it is built every "
            "frame to be compared.")
        self.assertNotIn(
            "std::to_string(",
            before.split("if (")[-1] if "if (" in before else before,
            "the string is still built before the gate that decides to log it.")

    def test_select_value_exposes_a_count_without_a_copy(self):
        self.assertIn(
            "option_count()",
            self.select_h,
            "SelectValue has no option_count(), so a caller that only wants "
            "the size has to copy the vector.")
        self.assertIn(
            "options.size()",
            self.select_h,
            "option_count() does not return the size of the option list.")

    def test_control_c_putting_the_per_frame_construction_back_is_caught(self):
        original = QUEST_CPP.read_text(encoding="utf-8-sig")
        broken = original.replace(
            "        const size_t options_count = quest_select->option_count();",
            "        const size_t options_count = quest_select->get_options().size();")
        self.assertNotEqual(broken, original,
                            "the negative control did not change the file.")
        body = extract_fn(strip_comments(broken),
                          "void QuestModule::draw_overlay(")
        at = body.find("quest rows:")
        block = body[max(0, at - 1500):at + 400]
        self.assertIn(
            "get_options()",
            block,
            "the control did not reintroduce the per-frame vector copy, so "
            "the positive check cannot be trusted.")


if __name__ == "__main__":
    unittest.main()
