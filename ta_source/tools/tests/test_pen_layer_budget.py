"""The layer budget is 3, and the evidence for that is a log, not a preference.

`kMaxLayers` in `skeleton_visibility.h` bounds how many collider layers the
penetration walk will classify. It was 4 and is now 3, changed on the user's call
after they reported that the aimbot hitches when a target sits behind several
layers.

The hitches turned out not to be the pen walk -- see the note in the source. The
change is still right on its own terms, and this file exists so that two things
cannot quietly become true:

  1. the cap silently moving again, because it is a bare `constexpr int` with no
     test on it, and
PART 1 -- the cap itself, asserted on the source. Comments and string literals are
blanked first, so the long explanatory block at the walk's exit -- which mentions
"4 -> 3" in prose -- cannot satisfy a numeric assertion by being matched as text.
"""

from __future__ import annotations

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
VIS = ROOT / "TarkovAddons" / "module" / "skeleton_visibility.h"


def strip_noise(src: str) -> str:
    """Blank comments and string literals, preserving length and newlines.

    Same helper shape as test_zone_scope.py, kept local rather than shared: the
    two files assert different things and a shared helper is how a test starts
    passing for the wrong reason.
    """
    out = list(src)
    i, n = 0, len(src)
    while i < n:
        c = src[i]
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
                if out[k] != "\n":
                    out[k] = " "
            i = j
        elif c in ('"', "'"):
            quote = c
            j = i + 1
            while j < n:
                if src[j] == "\\":
                    j += 2
                    continue
                if src[j] == quote:
                    j += 1
                    break
                j += 1
            for k in range(i, min(j, n)):
                if out[k] != "\n":
                    out[k] = " "
            i = j
        else:
            i += 1
    return "".join(out)


class TestLayerBudget(unittest.TestCase):
    def setUp(self):
        self.src = VIS.read_text(encoding="utf-8", errors="replace")
        self.code = strip_noise(self.src)

    def test_kmaxlayers_is_three(self):
        m = re.search(r"kMaxLayers\s*=\s*(\d+)", self.code)
        self.assertIsNotNone(m, "kMaxLayers not found in skeleton_visibility.h")
        self.assertEqual(
            m.group(1),
            "3",
            "kMaxLayers moved. The reduction to 3 was a deliberate, evidenced "
            "change on 2026-10-04; if this fires, either it was reverted by "
            "someone or someone raised it again. Both need a reason.",
        )

    def test_negative_control_cap_of_four_fails(self):
        """If the assertion above were vacuous this would pass, and the test
        would be worth nothing."""
        reverted = self.code.replace("kMaxLayers = 3", "kMaxLayers = 4")
        self.assertNotEqual(reverted, self.code, "control did not apply")
        m = re.search(r"kMaxLayers\s*=\s*(\d+)", reverted)
        self.assertEqual(m.group(1), "4")

    def test_cap_comment_cannot_satisfy_the_numeric_assertion(self):
        """The explanatory block at the walk's exit says '4 -> 3' in prose. If
        comments were not blanked, a regex over the raw source could match a
        number out of the comment instead of the declaration."""
        self.assertRegex(self.src, r"4 -> 3", "expected the prose to be present")
        self.assertNotRegex(
            self.code,
            r"4 -> 3",
            "strip_noise failed to blank the comment; the numeric assertion "
            "above could be satisfied by prose",
        )

    def test_budget_stop_is_recorded_with_the_real_blocking_layer(self):
        """`record_stop` must pass a set `stop_layer` through, or lowering the cap
        silently rewrites the tally -- every blocked walk would be attributed to
        `budget_layers` instead of the layer that actually stopped it. The `pen_stop`
        slots are load-bearing: they sum to the call count."""
        self.assertRegex(
            self.code,
            r"record_stop\s*\(\s*stop_layer\s*<\s*0\s*\?\s*kMaxLayers\s*:\s*stop_layer",
            "record_stop no longer preserves stop_layer; the cap change would "
            "corrupt the pen_stop tally",
        )

    def test_decision_is_derived_from_the_return_value_not_the_note(self):
        """Guard the property the removed log-evidence tests once depended on.

        `finish()` must build its headline from the boolean it returns, never from the
        caller's note. If someone rewrites it to trust the note, both log tests above
        go back to reading verdicts out of prose -- which is the bug the comment above
        `finish()` says it already fixed once, at the cost of 189 records claiming
        PENETRABLE through solid rock.
        """
        src = VIS.read_text(encoding="utf-8", errors="replace")
        # Matches the shape `diag + " | DECISION: " + (penetrable ? ... : ...)`.
        # Deliberately anchored on the DECISION literal and the `penetrable` ternary
        # rather than on the receiving variable's name, which is incidental.
        self.assertRegex(
            src,
            r'DECISION:[^"]*"\s*\+\s*\(\s*penetrable\s*\?',
            "finish() no longer derives DECISION from the returned value; the note is "
            "being trusted instead, which is the 2026-10-02 bug returning",
        )


if __name__ == "__main__":
    unittest.main()
