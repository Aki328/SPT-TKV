"""The hideout requirement set's state machine, and the decisions it makes.

What this file exists for
------------------------
`tools/handoff_hideout_quest_set.md` (filed 2026-10-19) found that the
requirement set's refresh had THREE related defects, all in
`production_panel_probe.h::refresh_hideout_required_item_ids`:

  1. The failed-read guard tested `plan.representation_found` instead of
     `plan.reachable`. The hideout's area list is filled by a lazy allocator
     in the game, so the NORMAL FIRST READ of a freshly opened hideout has
     the representation and NOT its area list. That middle state passed the
     guard, built an empty `next`, and published it over the set -- so every
     re-entry into the hideout EMPTIED it, and if the player left before a
     later collect succeeded the set stayed empty for the rest of the
     process.
  2. `if (!force) return;` sat between the latch and the walk, which made
     the latch unreachable: the latch gated nothing, and the two in-raid
     consumers -- which pass force=false -- could never read the set once.
  3. The latch was set on the wrong side of the guard, so a FAILED read
     consumed the attempt.

The decision now lives in `TarkovAddons/module/hideout_requirement_state.h`,
which has NO dependencies -- no IL2CPP, no Windows headers, no project
headers. That is the point: the decision is a pure function of five
values, so it can be compiled and asked the questions that decide whether
the refresh is correct.

WHY IT IS COMPILED AND NOT READ AS TEXT. A text check on the header would
be able to pass against a comment that says the right thing, and this
repo's own rule is that "a checker that can pass on a comment is not a
checker". So the SHIPPED header is compiled, and the cases below are
answered by the shipped code.

NEGATIVE CONTROLS, and they are the interesting part. Each one breaks the
shipped decision in a specific way and asserts that the case notices:

  A. the failed-read guard put back (reachable -> representation_found)
     -> the "first read" case publishes over a good set. THIS IS THE BUG
     THE HAND-OFF FOUND, reproduced and caught.
  B. the partial-read guard removed
     -> a partial read wipes a set that knows more than it does.
  C. the latch ignored (an already-read set is re-published un-forced)
     -> the set is re-walked on every call, which is the cost the latch
     exists to avoid.
  D. the empty-answer case turned into a skip
     -> "All at maximum" is never published, so a player who finished
     every upgrade keeps seeing stale requirements.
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
STATE_H = ROOT / "TarkovAddons" / "module" / "hideout_requirement_state.h"
PROBE_H = ROOT / "TarkovAddons" / "module" / "production_panel_probe.h"
TIMEOUT_S = 120

_BLOCK = re.compile(r"/\*.*?\*/", re.S)
_LINE = re.compile(r"//[^\n]*")


def strip_comments(src):
    """Source with both comment forms removed."""
    return _LINE.sub("", _BLOCK.sub("", src))


# The shipped header, compiled, plus a driver that asks the questions.
#
# The header is included AS IT IS -- the whole point is that the decision
# under test is the shipped one, not a copy of it.
DRIVER = r"""
#include "hideout_requirement_state.h"
#include <cstdio>

// skip == 0, publish == 1
static int action_of(const hideout_requirement_state state, const int force,
                     const int representation_found, const int reachable,
                     const int areas_unknown, const int previous_empty) {
    const hideout_read_outcome outcome = hideout_read_outcome_from(
        representation_found ? true : false, reachable ? true : false);
    return hideout_requirement_decide(state, force ? true : false, outcome,
                                      areas_unknown, previous_empty ? true : false)
        == hideout_requirement_action::publish ? 1 : 0;
}

int main() {
    // NEVER_READ = 0, READ = 1
    //
    // 1. THE CARD'S FIRST READ OF A FRESHLY OPENED HIDEOUT. The object is
    //    there; the area list is not, because the game fills it lazily. This is
    //    the normal state of the first collect, and it must NOT publish --
    //    publishing it is the bug: it wrote an empty set over a good one.
    //    (The card is the caller that forces the read, so this is force=true.)
    std::printf("first_read_object_only   : %d\n",
        action_of(hideout_requirement_state::never_read, 1, 1, 0, 0, 1));
    // 2. THE SAME, BUT THE SET ALREADY HOLDS GOOD DATA. Also must not publish.
    std::printf("first_read_over_good_set : %d\n",
        action_of(hideout_requirement_state::never_read, 1, 1, 0, 0, 0));
    // 3. A READ THAT REACHED NOTHING AT ALL. Must not publish.
    std::printf("no_hideout_at_all        : %d\n",
        action_of(hideout_requirement_state::never_read, 1, 0, 0, 0, 0));
    // 4. A COMPLETE READ THAT FOUND NOTHING PENDING. MUST publish: that is
    //    the "All at maximum" answer.
    std::printf("all_at_maximum          : %d\n",
        action_of(hideout_requirement_state::never_read, 1, 1, 1, 0, 1));
    // 5. A COMPLETE READ WITH SOMETHING PENDING. Publishes.
    std::printf("has_requirements        : %d\n",
        action_of(hideout_requirement_state::never_read, 1, 1, 1, 0, 1));
    // 6. ALREADY READ, AND NOT FORCED. Skips: the set describes the profile.
    std::printf("already_read_unforced   : %d\n",
        action_of(hideout_requirement_state::read, 0, 1, 1, 0, 1));
    // 7. ALREADY READ, AND FORCED (the card). Publishes: the player is
    //    looking at it and wants it now.
    std::printf("already_read_forced     : %d\n",
        action_of(hideout_requirement_state::read, 1, 1, 1, 0, 1));
    // 8. A PARTIAL READ (some areas unreadable) OVER A NON-EMPTY SET. Must
    //    not publish: the partial read knows less than the set does.
    std::printf("partial_over_good_set   : %d\n",
        action_of(hideout_requirement_state::never_read, 1, 1, 1, 3, 0));
    // 9. A PARTIAL READ OVER AN EMPTY SET. Publishes: it is the best
    //    answer there is, and strictly more than nothing.
    std::printf("partial_over_empty_set  : %d\n",
        action_of(hideout_requirement_state::never_read, 1, 1, 1, 3, 1));
    // 10. AN UN-FORCED CALLER THAT ARRIVES BEFORE ANYTHING WAS READ. This is
    //     the second defect: the old `if (!force) return;` sat between the
    //     latch and the walk, so the latch gated nothing and an un-forced
    //     caller NEVER read the set. The two in-raid consumers pass
    //     force=false, so they could not read it even once. This must publish.
    std::printf("unforced_first_read     : %d\n",
        action_of(hideout_requirement_state::never_read, 0, 1, 1, 0, 1));
    return 0;
}
"""


def build_driver(header_text, label="shipped"):
    """Compile the header plus the driver and return the parsed output."""
    with tempfile.TemporaryDirectory() as tmp:
        tmp_path = Path(tmp)
        (tmp_path / "hideout_requirement_state.h").write_text(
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
                f"[{label}] the state-machine harness did not build:\n"
                f"{build.stdout}\n{build.stderr}")
        run = subprocess.run([str(exe)], capture_output=True, text=True,
                             timeout=TIMEOUT_S)
        vals = {}
        for line in run.stdout.splitlines():
            if ":" in line:
                k, v = line.split(":", 1)
                vals[k.strip()] = v.strip()
        return vals, run.returncode


class TestRequirementSetStateMachine(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.shipped = STATE_H.read_text(encoding="utf-8-sig")
        cls.probe = PROBE_H.read_text(encoding="utf-8-sig")

    def _run(self, header_text, label="shipped"):
        vals, code = build_driver(header_text, label)
        for k, v in sorted(vals.items()):
            print(f"    {k} = {v}")
        self.assertEqual(code, 0, f"the harness did not run cleanly:\n{vals}")
        return vals

    # -- the shipped behaviour -------------------------------------------------

    def test_a_failed_read_never_publishes(self):
        """The invariant the hand-off is about: a failed read leaves the set alone.

        Three shapes of "failed", and all three must not publish:
        the normal first read (the object without its area list), a read that
        found nothing at all, and a read over a set that already holds data.
        """
        v = self._run(self.shipped)
        self.assertEqual(
            v["first_read_object_only"], "0",
            "a read that reached the hideout's object but NOT its area list "
            "published. That is the NORMAL first read of a freshly opened "
            "hideout -- the game fills the area list lazily -- and publishing "
            "it empties the set.")
        self.assertEqual(
            v["no_hideout_at_all"], "0",
            "a read that reached nothing at all published, so an in-raid "
            "consumer wiped the set for the whole process.")
        self.assertEqual(
            v["first_read_over_good_set"], "0",
            "a failed read published over a set that already held data.")

    def test_a_complete_read_publishes(self):
        v = self._run(self.shipped)
        self.assertEqual(
            v["has_requirements"], "1",
            "a complete read with requirements pending did not publish.")
        self.assertEqual(
            v["all_at_maximum"], "1",
            "a complete read that found NOTHING pending did not publish. That "
            "is the 'All at maximum' answer, and it is a real answer the "
            "player needs to see -- publishing it is correct.")

    def test_the_latch_gates_the_unforced_path(self):
        v = self._run(self.shipped)
        self.assertEqual(
            v["already_read_unforced"], "0",
            "an already-read set was re-published by an un-forced caller, so "
            "every in-raid consumer re-walked the hideout graph on every call.")
        self.assertEqual(
            v["already_read_forced"], "1",
            "the forced path -- the hideout card, which is the only caller "
            "with a hideout loaded -- did not publish, so the card would "
            "never show a fresh answer.")

    def test_a_partial_read_does_not_shrink_a_good_set(self):
        v = self._run(self.shipped)
        self.assertEqual(
            v["partial_over_good_set"], "0",
            "a partial read (some areas unreadable) published over a "
            "non-empty set, silently dropping the requirements of the areas "
            "it could not read.")
        self.assertEqual(
            v["partial_over_empty_set"], "1",
            "a partial read over an EMPTY set did not publish, so a raid "
            "that never opened the hideout learned nothing from a read that "
            "did reach part of the graph.")

    def test_an_unforced_caller_can_read_before_anything_was_read(self):
        """The second defect: the dead latch.

        The old `if (!force) return;` sat between the latch and the walk, so
        the latch gated nothing -- an un-forced caller returned before the
        walk whether the latch was set or not. The two in-raid consumers pass
        force=false, so they could never read the set even once.
        """
        v = self._run(self.shipped)
        self.assertEqual(
            v["unforced_first_read"], "1",
            "an un-forced caller arriving before anything was read was "
            "refused, so the two in-raid consumers could never populate the "
            "set at all. The latch has to gate the walk, not replace it.")

    # -- the wiring ------------------------------------------------------------

    def test_the_probe_uses_the_shipped_decision(self):
        """The refresh must ASK the state machine, not re-implement it.

        A checker that can pass on a comment is not a checker, and this one
        would pass on a comment: the header is where the decision lives, but
        the CALLER is what makes it the shipped behaviour.
        """
        body = strip_comments(self.probe)
        self.assertIn(
            "hideout_requirement_decide(", body,
            "refresh_hideout_required_item_ids does not call the shipped "
            "decision, so the header and the caller can disagree.")
        self.assertIn(
            "hideout_requirement_state_ref()", body,
            "refresh_hideout_required_item_ids does not read the shipped "
            "state, so the latch is not the shipped one.")
        self.assertIn(
            "hideout_read_outcome_from(", body,
            "refresh_hideout_required_item_ids does not use the shipped "
            "mapping from a read to its state, so the wrong field can be "
            "passed again.")
        # The wrong field must be gone. `representation_found` is the field the
        # hand-off names as the bug, and it must not be what gates the publish.
        self.assertNotIn(
            "if (!plan.representation_found) return;", body,
            "the failed-read guard still tests representation_found, which is "
            "true for the normal first read.")
        # And the dead latch must be gone.
        self.assertNotIn(
            "if (!force) return;", body,
            "the `if (!force) return;` is back between the latch and the "
            "walk, which is what made the latch unreachable.")

    def test_the_card_passes_its_own_plan(self):
        """The card already collects a plan, so it must not collect a second.

        collect_upgrade_plan is ~8 ms and the card's tick is 2 s, so a second
        walk is ~16 ms of game-thread time in one frame for two answers to
        the same question.
        """
        card = (ROOT / "TarkovAddons" / "module" / "impl" / "HideoutModule.cpp")
        body = strip_comments(card.read_text(encoding="utf-8-sig"))
        self.assertIn(
            "refresh_hideout_required_item_ids(", body,
            "the card no longer refreshes the requirement set at all.")
        call = body[body.index("refresh_hideout_required_item_ids("):]
        call = call[:call.index(";")]
        self.assertIn(
            "&plan", call,
            "the card does not pass the plan it already collected, so the "
            "upgrade graph is walked twice for one tick.")

    # -- the negative controls -------------------------------------------------

    def test_control_a_putting_the_wrong_field_back_is_caught(self):
        """THE HAND-OFF'S BUG, reproduced and caught.

        The old code tested `representation_found` where it meant `reachable`,
        so the middle state -- the object without its area list, which is the
        NORMAL first read -- was treated as a successful read. That is exactly
        what this control puts back: the mapping collapses the middle state
        into "complete", so the first read publishes over a good set.
        """
        broken = self.shipped.replace(
            "\tif (!reachable) return hideout_read_outcome::object_only;",
            "\treturn hideout_read_outcome::complete;")
        self.assertNotEqual(
            broken, self.shipped,
            "the negative control did not change the header, so it would "
            "prove nothing.")
        v = self._run(broken, "control-a")
        self.assertEqual(
            v["first_read_object_only"], "1",
            "the control did not reproduce the hand-off's defect, so the "
            "positive test cannot be trusted to catch it.")

    def test_control_b_removing_the_partial_guard_is_caught(self):
        broken = self.shipped.replace(
            "\tif (areas_unknown > 0 && !previous_empty)\n"
            "\t\treturn hideout_requirement_action::skip;",
            "")
        self.assertNotEqual(broken, self.shipped,
                            "the negative control did not change the header.")
        v = self._run(broken, "control-b")
        self.assertEqual(
            v["partial_over_good_set"], "1",
            "the control did not reproduce the partial-read defect.")

    def test_control_c_ignoring_the_latch_is_caught(self):
        broken = self.shipped.replace(
            "\tif (state == hideout_requirement_state::read && !force)\n"
            "\t\treturn hideout_requirement_action::skip;",
            "")
        self.assertNotEqual(broken, self.shipped,
                            "the negative control did not change the header.")
        v = self._run(broken, "control-c")
        self.assertEqual(
            v["already_read_unforced"], "1",
            "the control did not reproduce the missing latch.")

    def test_control_e_the_dead_latch_is_caught(self):
        """The `if (!force) return;` that made the latch unreachable.

        This is the defect in its shipped form: the guard returns before the
        walk whether the latch is set or not, so the latch gates nothing and
        an un-forced caller never reads.
        """
        broken = self.shipped.replace(
            "\t// 1. The latch. `force` is the only thing that re-reads an already-read set.\n"
            "\tif (state == hideout_requirement_state::read && !force)\n"
            "\t\treturn hideout_requirement_action::skip;",
            "\t// 1. (control) the dead latch: refuse every un-forced caller.\n"
            "\tif (!force)\n"
            "\t\treturn hideout_requirement_action::skip;")
        self.assertNotEqual(broken, self.shipped,
                            "the negative control did not change the header.")
        v = self._run(broken, "control-e")
        self.assertEqual(
            v["unforced_first_read"], "0",
            "the control did not reproduce the dead latch.")

    def test_control_d_never_publishing_an_empty_answer_is_caught(self):
        broken = self.shipped.replace(
            "\t// 4. Publish, including an empty answer.\n"
            "\treturn hideout_requirement_action::publish;",
            "\t// 4. (control) never publish an empty answer.\n"
            "\treturn hideout_requirement_action::skip;")
        self.assertNotEqual(broken, self.shipped,
                            "the negative control did not change the header.")
        v = self._run(broken, "control-d")
        self.assertEqual(
            v["all_at_maximum"], "0",
            "the control did not reproduce the missing empty answer.")


if __name__ == "__main__":
    unittest.main()
