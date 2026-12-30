"""The Labs LEDX honeypot: a named coordinate fixture, and the census detectors.

WHAT THIS PINS. On 2026-11-14 BSG's authored server loot tables (as dumped by SPT)
showed that `loot_LEDx_5vs25` on Laboratory carries ONE group of 20 weighted
positions, of which 15 are the SAME coordinate 24 m below the map floor. So 75% of
that LEDX spawns somewhere no player can reach. See
tools/handoff_honeypot_loot_oob.md, section "2026-11-14".

LABS_LEDX_VOID below is the known-positive input for the in-raid verification of
playable_bounds.h: a raid log that flags this coordinate is working, and one that
does not is not. It is a fixture for that comparison, NOT a unit test of the C++
probe -- the probe reads the live game and cannot be exercised offline. What CAN
be checked offline is that the server-data claim behind it stays true, and that
the hand-off and the fixture never drift apart.

The SPT database is external and absent on most hosts, so the data-backed checks
SKIP when it is not there (override with SPT_DATABASE). They are READ-ONLY: every
negative control mutates an in-memory copy, never the user's files.

The detector checks use synthetic clouds and always run.
"""

import copy
import importlib.util
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
HANDOFF = ROOT / "tools/handoff_honeypot_loot_oob.md"
CENSUS_TOOL = ROOT / "tools/loot_outliers.py"


def load_census():
    """The tool exits 2 at import when scipy is absent; that is a skip, not an error."""
    spec = importlib.util.spec_from_file_location("loot_outliers", CENSUS_TOOL)
    module = importlib.util.module_from_spec(spec)
    try:
        spec.loader.exec_module(module)
    except SystemExit:
        return None
    return module


census = load_census()

# The one rigged coordinate, measured 2026-11-14. ASCII so it can be pasted into
# code or compared against a raid log verbatim.
LABS_LEDX_VOID = (-164.019, -27.768002, -342.966)
LABS_LEDX_VOID_TEXT = "(-164.019, -27.768002, -342.966)"
LEDX_TPL = "5c0530ee86f774697952d952"
GROUP_SIZE = 20
VOID_REPEATS = 15
REAL_SPOTS = 5

DEFAULT_SPT = Path("D:/server-csharp/Libraries/SPTushonka.Server.Assets/SPT_Data/database")
SPT = Path(os.environ.get("SPT_DATABASE", str(DEFAULT_SPT)))
LABS_LOOT = SPT / "locations" / "laboratory" / "looseLoot.json"


def load_labs():
    with open(LABS_LOOT, encoding="utf-8") as fh:
        return json.load(fh)


def ledx_entries(data):
    return [sp for sp in data["spawnpoints"]
            if LEDX_TPL in [i.get("_tpl") for i in sp["template"].get("Items", [])]
            and "ledx" in sp["template"].get("Id", "").lower()]


def pos(template):
    p = template["Position"]
    return (p["x"], p["y"], p["z"])


def group_is_rigged(data):
    """The claim: one shared 20-position group, 15 of them the void coordinate."""
    entries = ledx_entries(data)
    if len(entries) != REAL_SPOTS + 1:
        return False
    groups = [sp["template"].get("GroupPositions") or [] for sp in entries]
    if any(len(g) != GROUP_SIZE for g in groups):
        return False
    first = [pos(g) for g in groups[0]]
    if any([pos(g) for g in other] != first for other in groups[1:]):
        return False
    if any(g.get("Weight") != 1 for g in groups[0]):
        return False
    if first.count(LABS_LEDX_VOID) != VOID_REPEATS:
        return False
    return len(set(first)) == REAL_SPOTS + 1


def void_is_the_only_deep_outlier(data):
    """The claim: the void point is the global minimum height and the only one < -5."""
    pts = [pos(sp["template"]) for sp in data["spawnpoints"]]
    if not pts:
        return False
    deepest = min(pts, key=lambda p: p[1])
    if deepest != LABS_LEDX_VOID:
        return False
    return sum(1 for p in pts if p[1] < -5.0) == 1


class TestLabsLedxFixture(unittest.TestCase):
    """Data-backed checks. Skip when the external SPT database is absent."""

    @classmethod
    def setUpClass(cls):
        if not LABS_LOOT.is_file():
            raise unittest.SkipTest("SPT database not present at %s" % SPT)
        cls.data = load_labs()

    def test_the_void_coordinate_is_the_rigged_group_majority(self):
        self.assertTrue(
            group_is_rigged(self.data),
            "the Labs LEDX group is no longer 15 void copies out of 20 uniform "
            "weights. That weighting is the evidence the spawn is a deliberate "
            "honeypot rather than an unreachable accident; if BSG changed it, "
            "re-derive the hand-off section instead of editing this assertion.")

        # NEGATIVE CONTROL: the duplicates spread out into distinct real spots,
        # which is what an honest 20-position group looks like.
        mutated = copy.deepcopy(self.data)
        group = ledx_entries(mutated)[0]["template"]["GroupPositions"]
        seen = 0
        for g in group:
            if pos(g) == LABS_LEDX_VOID:
                g["Position"]["y"] = 1.0 + seen
                seen += 1
        self.assertFalse(group_is_rigged(mutated))

        # NEGATIVE CONTROL: the weighting made explicit instead of by duplication.
        mutated = copy.deepcopy(self.data)
        ledx_entries(mutated)[0]["template"]["GroupPositions"][5]["Weight"] = 15
        self.assertFalse(group_is_rigged(mutated))

    def test_the_void_point_is_the_maps_only_deep_outlier(self):
        self.assertTrue(
            void_is_the_only_deep_outlier(self.data),
            "the void coordinate is no longer Laboratory's unique deep outlier. "
            "The whole map's loot lives in a 10.9 m band and this point sits "
            "23.3 m below the next lowest -- a discontinuity, not a tail.")

        # NEGATIVE CONTROL: a second deep point, i.e. a real lower level.
        mutated = copy.deepcopy(self.data)
        extra = copy.deepcopy(mutated["spawnpoints"][0])
        extra["template"]["Position"] = {"x": -164.0, "y": -30.0, "z": -343.0}
        mutated["spawnpoints"].append(extra)
        self.assertFalse(void_is_the_only_deep_outlier(mutated))

class TestHandoffFixture(unittest.TestCase):
    """Doc consistency. Needs no external data, so it never skips."""

    def test_the_handoff_names_the_same_coordinate(self):
        text = HANDOFF.read_text(encoding="utf-8")
        self.assertIn(
            LABS_LEDX_VOID_TEXT, text,
            "the hand-off no longer names the fixture coordinate verbatim. The "
            "in-raid verification compares a raid log against this exact string; "
            "a prose-only or Unicode-minus spelling cannot be pasted or matched.")

        # NEGATIVE CONTROL: the coordinate removed from the doc.
        self.assertNotIn(LABS_LEDX_VOID_TEXT, text.replace(LABS_LEDX_VOID_TEXT, ""))


class TestCensusDetectors(unittest.TestCase):
    """Synthetic clouds for tools/loot_outliers.py. Always run."""

    @classmethod
    def setUpClass(cls):
        if census is None:
            raise unittest.SkipTest("loot_outliers needs numpy/scipy")

    def test_height_gap_flags_a_lone_buried_point_not_a_level(self):
        cloud = [(float(i % 10), float(i % 5), float(i // 10)) for i in range(100)]
        buried = cloud + [(-164.019, -27.768002, -342.966)]
        idx, info = census.height_gap_outliers(buried)
        self.assertEqual(idx, [100])
        self.assertEqual(info["side"], "below")
        self.assertEqual(info["count"], 1)

        # NEGATIVE CONTROL: a populated lower level is geography, not a trap.
        level = cloud + [(-164.0, -27.0, -343.0)] * 50
        idx, info = census.height_gap_outliers(level)
        self.assertEqual(idx, [])
        self.assertIsNone(info)

        # NEGATIVE CONTROL: a gap too small to be a void.
        shallow = cloud + [(-164.0, -7.0, -343.0)]
        idx, _ = census.height_gap_outliers(shallow)
        self.assertEqual(idx, [])

    def test_group_repeat_needs_three_copies(self):
        def sp(positions):
            return {"template": {"GroupPositions": [
                {"Position": {"x": p[0], "y": p[1], "z": p[2]}, "Weight": 1} for p in positions]}}

        void = LABS_LEDX_VOID
        real = [(float(i), 1.0, 0.0) for i in range(5)]
        rigged = sp(real + [void] * 15)
        self.assertEqual(census.group_repeats(rigged), {void: 15})

        # NEGATIVE CONTROL: an honest group of distinct positions.
        self.assertEqual(census.group_repeats(sp(real + [void])), {})

        # NEGATIVE CONTROL: two copies is below the intent threshold.
        self.assertEqual(census.group_repeats(sp(real + [void] * 2)), {})

    def test_nearest_neighbour_excludes_the_point_itself(self):
        pts = [(0.0, 0.0, 0.0), (1.0, 0.0, 0.0), (5.0, 0.0, 0.0)]
        self.assertEqual(census.nearest_neighbours(pts), [1.0, 1.0, 4.0])

        # Coincident spawn points: the nearest OTHER point is at distance 0.
        self.assertEqual(census.nearest_neighbours([pts[0], pts[0]]), [0.0, 0.0])


class TestCensusCli(unittest.TestCase):
    """The exit-code contract, exercised as a child process.

    Spawning is also what makes the scope map record the dependency: the tracer
    cannot see an in-process import, and its static `declared` scan only covers
    C++ first-party suffixes, so without a child a change to the tool would
    select no test at all.
    """

    def run_tool(self, *args):
        return subprocess.run([sys.executable, str(CENSUS_TOOL), *args],
                              capture_output=True, text=True)

    def write_db(self, root, spawnpoints):
        loc = root / "locations" / "synthetic"
        loc.mkdir(parents=True)
        (loc / "looseLoot.json").write_text(
            json.dumps({"spawnpoints": spawnpoints}), encoding="utf-8")
        return root

    @staticmethod
    def point(x, y, z, group=None):
        template = {"Id": "synthetic", "Position": {"x": x, "y": y, "z": z},
                    "IsAlwaysSpawn": False, "useGravity": True, "Items": []}
        if group is not None:
            template["IsGroupPosition"] = True
            template["GroupPositions"] = [
                {"Position": {"x": p[0], "y": p[1], "z": p[2]}, "Weight": 1} for p in group]
        return {"probability": 0.5, "template": template}

    def compact_cloud(self):
        return [self.point(float(i % 10), float(i % 5), float(i // 10)) for i in range(100)]

    def test_no_data_is_exit_2_not_0(self):
        with tempfile.TemporaryDirectory() as td:
            r = self.run_tool(td)
            self.assertEqual(r.returncode, 2, r.stderr)
            self.assertIn("checked nothing", r.stderr)

    def test_a_clean_map_is_exit_0(self):
        with tempfile.TemporaryDirectory() as td:
            db = self.write_db(Path(td), self.compact_cloud())
            r = self.run_tool(str(db))
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn("no anomalies", r.stdout)

    def test_a_rigged_map_is_exit_1(self):
        cloud = self.compact_cloud()
        cloud.append(self.point(*LABS_LEDX_VOID,
                                group=[(float(i), 1.0, 0.0) for i in range(5)]
                                      + [LABS_LEDX_VOID] * 15))
        with tempfile.TemporaryDirectory() as td:
            db = self.write_db(Path(td), cloud)
            r = self.run_tool(str(db), "--json")
            self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
            payload = json.loads(r.stdout)
            signals = {s for f in payload["findings"]["synthetic"] for s in f["signals"]}
            self.assertEqual(signals, {"height-gap", "isolated", "group-repeat"})


if __name__ == "__main__":
    unittest.main()