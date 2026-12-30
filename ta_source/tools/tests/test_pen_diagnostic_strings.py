"""The pen-walk's layer gate: ONE shared decision, TWO distinct state writes.

History: `tools/handoff_skeleton_vis_clone_merge.md` (2026-10-10) found two
clones in `skeleton_visibility.h` -- the ancestor ballistic-walk's per-layer
gate and the sibling sweep's copy. They aimed identically and printed
differently, and the note deliberately reverted a merge because the divergent
wording was load-bearing for reading a log.

POLICY CHANGE, 2026-10-14 (the user's call): **unify the strings.** Both paths
render the ancestor's wording; the cost is stated in the handoff and in
`CHANGELOG.md`.

MERGE, 2026-11-03: with the strings already unified and the before/after trace
dumps captured (`tracy_traces/pen_trace_before_*.log.txt`), the DECISION half
moved into one shared lambda, `layer_gate_decision`. What stays at each call
site, and what this file pins, is the part that was never shared:

  * the ancestor writes the BOOL `layer_is_ballistic`, which gates whether the
    sibling sweep runs at all;
  * the sibling writes the POINTER `layer_ballistic`, which `same_collider`
    reads on the NEXT iteration.

A merge that collapsed those writes would compile and quietly change behaviour
-- that was the handoff's §2.2 warning, and it is still the load-bearing
check. The unified forensic strings now exist EXACTLY ONCE each (inside the
helper); a count of two would mean the deduplication was undone.

Comments are blanked, strings are NOT, so the explanatory prose above either
block cannot satisfy an assertion made about it.
"""

from __future__ import annotations

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
VIS = ROOT / "TarkovAddons" / "module" / "skeleton_visibility.h"


def blank_comments_keep_strings(src: str):
    """Blank `//` and `/* */` comments, keep string literals, preserve length.

    Comments must go: the merge rationale sits directly above these blocks and
    its own text quotes the format strings. Strings stay because every
    assertion below is about a string literal.
    """
    out = list(src)
    i, n = 0, len(src)
    while i < n:
        c = src[i]
        if c == '"':  # skip the whole literal, honouring escapes
            i += 1
            while i < n and src[i] != '"':
                i += 2 if src[i] == "\\" else 1
            i += 1
            continue
        if c == "/" and i + 1 < n and src[i + 1] == "/":
            j = src.find("\n", i)
            j = n if j < 0 else j
            for k in range(i, j):
                out[k] = " "
            i = j
        elif c == "/" and i + 1 < n and src[i + 1] == "*":
            j = src.find("*/", i + 2)
            j = n if j < 0 else j + 2
            for k in range(i, j):
                out[k] = " "
            i = j
        else:
            i += 1
    return "".join(out)


def fuse_adjacent_literals(code):
    """Join adjacent string literals the way the C++ preprocessor does."""
    prev = None
    while prev != code:
        prev = code
        code = re.sub(
            r'"((?:\\.|[^"\\])*)"\s+"((?:\\.|[^"\\])*)"',
            lambda m: '"' + m.group(1) + m.group(2) + '"',
            code,
        )
    return code


def real_literals(code):
    """The string literals actually in the code, in source order."""
    return re.findall(r'"((?:\\.|[^"\\])*)"', code)


def function_body(src, signature):
    """The body of a function or lambda, brace-matched from its signature."""
    i = src.find(signature)
    assert i >= 0, f"{signature} not found"
    start = src.index("{", i)
    depth = 0
    in_string = in_char = False
    j = start
    while j < len(src):
        c = src[j]
        if in_string or in_char:
            if c == "\\":
                j += 2
                continue
            if in_string and c == '"':
                in_string = False
            elif in_char and c == "'":
                in_char = False
        elif c == '"':
            in_string = True
        elif c == "'":
            in_char = not (j and src[j - 1].isdigit() and src[j + 1:j + 2].isdigit())
        elif c == "{":
            depth += 1
        elif c == "}":
            depth -= 1
            if depth == 0:
                return src[i:j + 1]
        j += 1
    raise AssertionError(f"unbalanced braces after {signature}")


HELPER_SIG = "const auto layer_gate_decision = [&](penetration_result r"
CALL_SITE = "layer_gate_decision(r, gate, reason, stopped_result)"


class TestOneSharedDecision(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.raw = VIS.read_text(encoding="utf-8", errors="replace")
        cls.code = blank_comments_keep_strings(cls.raw)
        cls.lits = real_literals(fuse_adjacent_literals(cls.code))

    def assert_literal(self, needle, count=1):
        hits = [lit for lit in self.lits if needle in lit]
        self.assertEqual(
            len(hits), count,
            "expected the format string containing %r exactly %d time(s) in "
            "skeleton_visibility.h, found %d: %r" % (needle, count, len(hits), hits),
        )

    def assert_literal_absent(self, needle):
        hits = [lit for lit in self.lits if needle in lit]
        self.assertEqual(
            hits, [],
            "the retired sibling spelling %r is still a string literal (found %r). "
            "The two layer gates were unified on 2026-10-14; re-diverging them is "
            "a policy decision, not an accident." % (needle, hits),
        )

    # ------------------------------------------------ the unified strings, once
    def test_dead_stop_string_exists_once(self):
        # Once because the 2026-11-03 merge moved the DECISION into
        # layer_gate_decision -- a count of two means the deduplication was
        # undone, not that the strings are still unified.
        self.assert_literal("blocked at layer {} ({})", count=1)

    def test_dead_stop_string_lives_in_the_helper(self):
        body = function_body(self.code, HELPER_SIG)
        self.assertIn('"blocked at layer {} ({})"', body,
                      "the dead-stop verdict moved out of layer_gate_decision -- "
                      "the two paths render it from one place since 2026-11-03")

    def test_ricochet_tally_string_exists_once(self):
        self.assert_literal("ricochet {:.3f} >= {:.2f}", count=1)

    def test_old_sibling_spellings_are_gone(self):
        self.assert_literal_absent("blocked at layer {} (sibling; {})")
        self.assert_literal_absent("sibling: {}")
        self.assert_literal_absent("sibling ricochet {:.3f} >= {:.2f}")
        self.assert_literal_absent("sibling layer {} is a deflection candidate")

    def test_the_suffix_is_present_in_the_verdict(self):
        hits = [lit for lit in self.lits if "round likely skips off" in lit]
        self.assertEqual(
            len(hits), 1,
            "expected '; round likely skips off' in exactly ONE verdict string "
            "(the shared layer_gate_decision helper) after the 2026-11-03 merge, "
            "found %d: %r" % (len(hits), hits),
        )
        for hit in hits:
            self.assertIn("deflection candidate", hit)
            self.assertNotIn("sibling", hit)

    # ------------------------------ the helper is used from BOTH layer gates
    def test_the_helper_is_called_from_both_paths(self):
        calls = self.code.count(CALL_SITE)
        self.assertEqual(
            calls, 2,
            "expected layer_gate_decision at exactly 2 call sites (ancestor walk "
            "and sibling sweep), found %d. Zero means a path regained its own "
            "copy; one means the other path silently stopped grading." % calls)

    # ------------------------------------------- the two variables, still not one
    def _call_site_region(self, occurrence):
        """From one helper call site to just past its state write."""
        ms = list(re.finditer(re.escape(CALL_SITE), self.code))
        self.assertTrue(ms, "no layer_gate_decision call site found")
        m = ms[min(occurrence, len(ms) - 1)]
        # The region ends at the path's own state write, whichever comes first.
        end = len(self.code)
        for anchor in ("layer_is_ballistic = true;", "layer_ballistic = ballistic;"):
            a = self.code.find(anchor, m.end())
            if a >= 0:
                end = min(end, a + len(anchor))
        return self.code[m.start():end]

    def test_ancestor_call_site_keeps_the_bool(self):
        """`layer_is_ballistic` gates the sibling sweep; the merge must not
        drop it from the ancestor path. A file-wide check cannot see this --
        the name is also assigned by the exit-face path -- so the region is
        anchored at the call site. See handoff_skeleton_vis_clone_merge.md 2.2.
        """
        region = self._call_site_region(0)
        self.assertIn("layer_is_ballistic = true;", region,
                      "the ancestor layer gate no longer assigns layer_is_ballistic "
                      "at its own call site; without it the sibling sweep no longer runs")
        self.assertNotIn("layer_ballistic = ballistic;", region,
                         "the ancestor call site now assigns the sibling's pointer "
                         "too -- the two writes belong to different paths on purpose")

    def test_sibling_call_site_keeps_the_pointer(self):
        """`layer_ballistic` is read by same_collider next iteration; the
        sibling path must keep writing it. Complement-anchored: the region
        from the SECOND call site (source order: sibling is deeper, later)."""
        ms = list(re.finditer(re.escape(CALL_SITE), self.code))
        self.assertEqual(len(ms), 2, "call-site count moved; re-anchor this test")
        region = self._call_site_region(1)
        self.assertIn("layer_ballistic = ballistic;", region,
                      "the sibling layer gate no longer assigns layer_ballistic at "
                      "its own call site; same_collider degrades silently without it")
        self.assertNotIn("layer_is_ballistic = true;", region,
                         "the sibling call site now assigns the ancestor's bool "
                         "too -- duplicated state with two readers, one stale")

    def test_the_bodies_of_the_state_writes_survived(self):
        # Region-level, so a write that moved OUT of the call-site region
        # (e.g. into the helper, where it would execute for the wrong path)
        # fails here rather than passing on a distant same-named assignment.
        helper = function_body(self.code, HELPER_SIG)
        self.assertNotIn("layer_is_ballistic = true;", helper,
                         "the helper now writes the ancestor's bool -- it would "
                         "execute on the sibling path too, where the sweep-gate "
                         "semantics do not apply")
        self.assertNotIn("layer_ballistic = ballistic;", helper,
                         "the helper now writes the sibling's pointer -- it would "
                         "execute on the ancestor path too, where `ballistic` is "
                         "not the sibling component")


if __name__ == "__main__":
    unittest.main()
