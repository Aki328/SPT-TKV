"""tools/pen_trace_snapshot.py: extraction, shaping, and diff exit codes.

The tool guards the `skeleton_visibility.h` clone merge (see
`tools/handoff_skeleton_vis_clone_merge.md` §5.4), so the tests pin the three
things a merge or a broken refactor could silently change: which lines count as
pen trace, that the volatile logger prefix is stripped (a diff of two captures
must not report timestamp/pid churn as a string change), and that `shapes`
blanks numbers without erasing the quoted game-object names that identify which
sweep ran.
"""

from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import pen_trace_snapshot as pts  # noqa: E402

FAKE_LOG = """\
[2026-11-02 21:35:56.554 pid=15948 tid=18644 DEBUG] pen-check: ammo power=7 obst=0.400 | L0 go='eurocube_skeleton_01_BALLISTIC_plastic' dist=7.97 ballistic='BallisticCollider' (game-resolved) penLevel=100.000 penChance=0.730000 ricochet=0.120 layerCombined=1.0000 -> BLOCKED (ammo_vs_level) | DECISION: BLOCKED - 3 layers penetrated but more blockers remain (accumulated=0.400) | TRACED: stopped at L0 (ammo_vs_level), 3 further layer(s) behind it, accumulated would have been 0.4000
[2026-11-02 21:35:57.050 pid=15948 tid=18644 DEBUG] pen-check: ammo power=7 obst=0.400 | L0 go='StuckPiece(Clone)' dist=1.69 penLevel=0.000 -> pass (clear) | DECISION: PENETRABLE - hit target after 2 layer(s), accumulated=0.980
[2026-11-02 21:33:34.677 pid=15948 tid=18644 DEBUG] pen: total=8565 ammo_vs_level=7514 ricochet=845 no_ballistic=183 origin_in_mesh=23 [closed] | pen-origin camera=0 fireport=1736 rig=0 | reEntry=46
[2026-11-02 21:33:34.676 pid=15948 tid=18644 DEBUG] vis-breakdown: total=717522 not_ready=0 ray_miss=0 inside_hit=4602 [closed]
optic-route:   lens=0x2115BBF5D80 transform=0x2115BBF5BB0 material=0x213BE9E0940
[13:10:22][ERROR] quest objectives: flood line that must not match
"""


class TestExtract(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.log = Path(self.tmp.name) / "tarkovaddons_log.txt"
        self.log.write_text(FAKE_LOG, encoding="utf-8")

    def test_only_pen_lines_are_extracted(self):
        lines = pts.extract(self.log, None)
        self.assertEqual(len(lines), 3)
        self.assertTrue(all(l.startswith(("pen-check:", "pen:")) for l in lines))

    def test_volatile_prefix_is_stripped(self):
        lines = pts.extract(self.log, None)
        for line in lines:
            self.assertFalse(line.startswith("["), line)
            self.assertNotIn("pid=", line)

    def test_message_body_is_verbatim(self):
        lines = pts.extract(self.log, None)
        self.assertIn("dist=7.97", lines[0])
        self.assertIn("DECISION: BLOCKED", lines[0])
        self.assertIn("ammo_vs_level=7514", lines[2])

    def test_extract_writes_snapshot(self):
        out = Path(self.tmp.name) / "snap.txt"
        pts.extract(self.log, out)
        self.assertEqual(len(out.read_text(encoding="utf-8").splitlines()), 3)


class TestShapes(unittest.TestCase):
    def test_numbers_blanked_names_kept(self):
        shape = pts.to_shape(
            "pen-check: ammo power=7 obst=0.400 | L0 go='eurocube_skeleton_01_BALLISTIC_plastic' "
            "dist=7.97 penLevel=100.000 presetId=-900 scale=(1.00,1.19,1.00) ptr=0x2115BBF5D80 angle=41.5deg"
        )
        self.assertIn("power=#", shape)
        self.assertIn("obst=#", shape)
        self.assertIn("dist=#", shape)
        self.assertIn("presetId=#", shape)
        self.assertIn("ptr=#", shape)
        self.assertIn("angle=#deg", shape)
        # layer tags and quoted object names must survive: they identify the sweep
        self.assertIn("L0 go='eurocube_skeleton_01_BALLISTIC_plastic'", shape)
        # blanking must not eat the separators or parens
        self.assertIn("scale=(#,#,#)", shape)

    def test_layer_index_survives(self):
        self.assertIn("L0", pts.to_shape("L0 go='x' dist=1.0"))
        self.assertIn("L1", pts.to_shape("L1 go='y' dist=2.0"))


class TestDiff(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        d = Path(self.tmp.name)
        self.a = d / "a.txt"
        self.b = d / "b.txt"
        self.a.write_text("pen: total=1 ammo_vs_level=1\ndecoy\n", encoding="utf-8")
        self.b.write_text("pen: total=1 ammo_vs_level=1\ndecoy\n", encoding="utf-8")

    def test_identical_is_exit_0(self):
        self.assertEqual(pts.main(["diff", str(self.a), str(self.b)]), 0)

    def test_difference_is_exit_1(self):
        self.b.write_text("pen: total=2 ammo_vs_level=2\ndecoy\n", encoding="utf-8")
        self.assertEqual(pts.main(["diff", str(self.a), str(self.b)]), 1)

    def test_missing_file_is_exit_2(self):
        self.assertEqual(
            pts.main(["diff", str(self.a), str(self.a.with_name("nope.txt"))]), 2)

    def test_shapes_mode_ignores_numbers(self):
        self.b.write_text("pen: total=999 ammo_vs_level=999\ndecoy\n", encoding="utf-8")
        self.assertEqual(
            pts.main(["diff", str(self.a), str(self.b), "--shapes"]), 0)

    def test_shapes_mode_catches_string_changes(self):
        self.b.write_text("pen: total=1 blocked at layer # (sibling; unreadable)\n",
                          encoding="utf-8")
        self.assertEqual(
            pts.main(["diff", str(self.a), str(self.b), "--shapes"]), 1)


if __name__ == "__main__":
    unittest.main()
