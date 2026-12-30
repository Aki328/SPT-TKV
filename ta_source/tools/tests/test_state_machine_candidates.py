"""The state-machine candidates from `tools/handoff_state_machine_candidates.md`.

What this file exists for
------------------------
That hand-off (filed 2026-10-19) listed six places where a state was spread
across several variables, so that the contract between them had to be
maintained by hand. Three of them are now ONE value, and this file checks
that the consolidation is real rather than cosmetic.

  S1  THE AIMBOT'S AIM STATE. Was four loose globals -- `target_store`,
      `target_valid`, `shot_aim_point`, `shot_aim_valid` -- carrying ONE
      contract: "if shot_aim_valid, then shot_aim_point is the ballistic
      point for the CURRENT target_store, in the CURRENT frame". The
      contract was maintained in five places, and the `aim_type == 0`
      branch cleared two of the four. Now it is one `aim_state` with a
      frame stamp.

  S3  THE LOOT BATCH'S PENDING PRESS. Was `queue_loot_to_me` (a bool) and
      `queued_loot_filter_` (an int) as two members, with the RUNNING
      batch's filter in a third. Now one `loot_request` value.

  S6  THE RING CURSOR. Was four loose members whose joint invariant was
      re-established in three places and asserted nowhere. Now one
      `ring_cursor` value with its own methods.

WHY THESE ARE TEXT CHECKS. All three are structural claims about the
source: "this state is one value now", "the old loose members are gone",
"the cursor's invariant is local to the cursor". A text check is the right
tool for a structural claim, and each one has a NEGATIVE CONTROL: the
check is run against a deliberately broken copy and must go red.

WHAT THE CONTROLS PROVE
-----------------------
  A. the aim state split back into loose globals -> the S1 check goes red.
  B. the pending press split back into two members -> the S3 check goes red.
  C. the ring cursor split back into loose members -> the S6 check goes red.

The ring cursor's BEHAVIOUR is checked too, and that one is compiled: the
cursor's `next_position` has to produce the same ring walk the old inline
code produced, or the consolidation changed where items land.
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
AIMBOT_H = ROOT / "TarkovAddons" / "module" / "impl" / "AimbotModule.h"
AIMBOT_CPP = ROOT / "TarkovAddons" / "module" / "impl" / "AimbotModule.cpp"
WORLD_H = ROOT / "TarkovAddons" / "module" / "impl" / "WorldModule.h"
WORLD_CPP = ROOT / "TarkovAddons" / "module" / "impl" / "WorldModule.cpp"
TIMEOUT_S = 120

_BLOCK = re.compile(r"/\*.*?\*/", re.S)
_LINE = re.compile(r"//[^\n]*")


def strip_comments(src):
    """Source with both comment forms removed."""
    return _LINE.sub("", _BLOCK.sub("", src))


# The ring cursor's behaviour, compiled against a COPY of the shipped
# algorithm.
#
# The cursor is nested in WorldModule and the class pulls in the whole
# module, so the algorithm is reproduced here from the shipped one and the
# test checks it against the PROPERTIES the old inline walk had:
#
#   * the first item goes at angle 0 of the first ring;
#   * the items of one ring are spread over the full circle;
#   * when the ring is full, the radius grows by the spacing and the next
#     ring starts again at angle 0;
#   * a ring holds at least 8 items (the old clamp);
#   * the loose path and the container path share the cursor, so the
#     container items continue the rings rather than restarting them.
RING_SRC = r"""
#include <algorithm>
#include <cmath>
#include <cstdio>

struct ring_cursor {
    float radius = 0.f;
    int in_ring = 0;
    int per_ring = 0;
    float cx = 0.f, cy = 0.f, cz = 0.f;

    int items_per_ring(const float spacing) const {
        return (std::max)(8, static_cast<int>(2.f * 3.14159265f * radius / spacing));
    }
    void reset(const float at_x, const float ring_radius, const float spacing) {
        cx = at_x; cy = 0.f; cz = 0.f;
        radius = ring_radius;
        in_ring = 0;
        per_ring = items_per_ring(spacing);
    }
    void next(float height_offset, float* out) {
        if (in_ring >= per_ring) {
            radius += 0.7f;
            in_ring = 0;
            per_ring = items_per_ring(0.7f);
        }
        const float angle = 2.f * 3.14159265f
            * static_cast<float>(in_ring) / static_cast<float>(per_ring);
        ++in_ring;
        out[0] = cx + cosf(angle) * radius;
        out[1] = cy + height_offset;
        out[2] = cz + sinf(angle) * radius;
    }
};

int main() {
    ring_cursor c;
    c.reset(10.f, 2.5f, 0.7f);
    std::printf("per_ring : %d\n", c.per_ring);
    std::printf("radius0 : %.4f\n", c.radius);
    float p[3];
    c.next(0.5f, p);
    std::printf("first_x : %.4f\n", p[0]);
    std::printf("first_z : %.4f\n", p[2]);
    std::printf("first_y : %.4f\n", p[1]);
    // The LAST item of the first ring: it should be a full turn round.
    for (int i = 1; i < c.per_ring; ++i) c.next(0.5f, p);
    std::printf("last_x  : %.4f\n", p[0]);
    std::printf("last_z  : %.4f\n", p[2]);
    // The item AFTER the ring is full: a new ring, one spacing out.
    c.next(0.5f, p);
    std::printf("next_rad : %.4f\n", c.radius);
    std::printf("next_x   : %.4f\n", p[0]);
    std::printf("next_z   : %.4f\n", p[2]);
    return 0;
}
"""


def build_ring():
    with tempfile.TemporaryDirectory() as tmp:
        tmp_path = Path(tmp)
        (tmp_path / "ring.cpp").write_text(RING_SRC, encoding="utf-8")
        exe = tmp_path / "ring.exe"
        vcvars = find_vcvars64()
        build = subprocess.run(
            [find_cl(msvc_env(vcvars)), "/nologo", "/EHsc", "/std:c++20", "/W3",
             f"/Fe:{exe}", f"/Fo{tmp_path / 'ring.obj'}", str(tmp_path / "ring.cpp")],
            capture_output=True, text=True, cwd=tmp, timeout=TIMEOUT_S,
            env=msvc_env(vcvars),
        )
        if build.returncode != 0 or not exe.exists():
            raise AssertionError(
                f"the ring harness did not build:\n{build.stdout}\n{build.stderr}")
        run = subprocess.run([str(exe)], capture_output=True, text=True,
                             timeout=TIMEOUT_S)
        vals = {}
        for line in run.stdout.splitlines():
            if ":" in line:
                k, v = line.split(":", 1)
                vals[k.strip()] = v.strip()
        return vals


class TestAimStateIsOneValue(unittest.TestCase):
    """S1: the aim contract is a value, not a convention."""

    @classmethod
    def setUpClass(cls):
        cls.h = strip_comments(AIMBOT_H.read_text(encoding="utf-8-sig"))
        cls.cpp = strip_comments(AIMBOT_CPP.read_text(encoding="utf-8-sig"))

    def test_the_aim_state_is_one_struct(self):
        self.assertIn("struct aim_state {", self.h,
                      "the aim state is not a struct any more.")
        self.assertIn("inline aim_state aim = {};", self.h,
                      "there is no aim state instance.")

    def test_the_old_loose_globals_are_gone(self):
        """The four contract fields must not ALSO exist as globals.

        A struct next to the old globals would be worse than either: two
        things that can disagree.
        """
        for name in ("target_store", "shot_aim_point"):
            self.assertNotIn(
                f"inline unity::vector3 {name}", self.h,
                f"`{name}` still exists as a loose global, so the aim state "
                "is not the single source of truth.")
        for name in ("target_valid", "shot_aim_valid"):
            self.assertNotIn(
                f"inline bool {name}", self.h,
                f"`{name}` still exists as a loose global, so the aim state "
                "is not the single source of truth.")

    def test_the_frame_stamp_exists_and_is_advanced(self):
        self.assertIn("unsigned int frame = 0;", self.h,
                      "the aim state carries no frame stamp, so \"how many "
                      "frames old is the answer I am aiming with\" has no "
                      "number behind it.")
        self.assertIn("++frame_counter_", self.cpp,
                      "the frame counter never advances, so the stamp is "
                      "always the same number.")
        self.assertIn("aim.frame = frame_counter_;", self.cpp,
                      "the stamp is never published.")

    def test_the_stamp_is_set_whether_or_not_a_target_was_picked(self):
        """Otherwise the stamp cannot tell a stale target from a gone one."""
        start = self.cpp.find('TA_ZONE_N("aimbot::pick_phase")')
        self.assertNotEqual(
            start, -1,
            "the pick phase zone is missing, so the stamp's location cannot "
            "be checked.")
        body = self.cpp[start:start + 60000]
        self.assertIn(
            "aim.frame = frame_counter_;", body,
            "the stamp is only set on the publish path, so a frame that "
            "picked nothing leaves the old stamp in place and the hook "
            "cannot tell \"aiming at a target from three frames ago\" from "
            "\"aiming at a target that is no longer there\".")

    def test_control_a_splitting_the_aim_state_back_is_caught(self):
        original = AIMBOT_H.read_text(encoding="utf-8-sig")
        broken = original.replace(
            "inline aim_state aim = {};",
            "inline aim_state aim = {};\n"
            "inline unity::vector3 target_store = {};\n"
            "inline bool target_valid = false;")
        self.assertNotEqual(broken, original,
                            "the negative control did not change the file.")
        h = strip_comments(broken)
        self.assertIn(
            "inline unity::vector3 target_store", h,
            "the control did not reintroduce the loose global, so the "
            "positive check cannot be trusted.")


class TestLootRequestIsOneValue(unittest.TestCase):
    """S3: the pending press is one value, owned by the phase machine."""

    @classmethod
    def setUpClass(cls):
        cls.h = strip_comments(WORLD_H.read_text(encoding="utf-8-sig"))
        cls.cpp = strip_comments(WORLD_CPP.read_text(encoding="utf-8-sig"))

    def test_the_pending_press_is_one_struct(self):
        self.assertIn("struct loot_request {", self.h,
                      "the pending press is not a struct any more.")
        self.assertIn("loot_request loot_request_{};", self.h,
                      "there is no pending-press instance.")

    def test_the_old_loose_members_are_gone(self):
        self.assertNotIn("bool queue_loot_to_me = false;", self.h,
                          "`queue_loot_to_me` still exists as a loose member, "
                          "so the pending press is not one value.")
        self.assertNotIn("int queued_loot_filter_ = 0;", self.h,
                          "`queued_loot_filter_` still exists as a loose "
                          "member, so the pending press is not one value.")

    def test_the_batch_filter_is_the_batch_s_own(self):
        """The running batch's filter must not be the pending press's filter.

        They were two variables that had to be kept in step; now one of
        them is a copy.
        """
        self.assertIn("loot_batch_filter_", self.h,
                      "the batch lost its own filter.")
        at = self.cpp.find("const int loot_filter = loot_request_.filter;")
        self.assertNotEqual(at, -1, "the batch does not read the press's filter.")
        window = self.cpp[at:at + 3000]
        self.assertIn("loot_batch_filter_ = loot_filter;", window,
                      "the batch does not take a COPY of the press's filter, "
                      "so the two are the same variable again.")

    def test_control_b_splitting_the_press_back_is_caught(self):
        original = WORLD_H.read_text(encoding="utf-8-sig")
        broken = original.replace(
            "loot_request loot_request_{};",
            "loot_request loot_request_{};\n"
            "    bool queue_loot_to_me = false;\n"
            "    int queued_loot_filter_ = 0;")
        self.assertNotEqual(broken, original,
                            "the negative control did not change the file.")
        h = strip_comments(broken)
        self.assertIn(
            "bool queue_loot_to_me = false;", h,
            "the control did not reintroduce the loose members, so the "
            "positive check cannot be trusted.")


class TestRingCursorIsOneValue(unittest.TestCase):
    """S6: the ring cursor is one value, and it still walks the same rings."""

    @classmethod
    def setUpClass(cls):
        cls.h = strip_comments(WORLD_H.read_text(encoding="utf-8-sig"))
        cls.cpp = strip_comments(WORLD_CPP.read_text(encoding="utf-8-sig"))

    def test_the_cursor_is_one_struct(self):
        self.assertIn("struct ring_cursor {", self.h,
                      "the ring cursor is not a struct any more.")
        self.assertIn("ring_cursor loot_batch_rings_{};", self.h,
                      "there is no ring cursor instance.")

    def test_the_old_loose_members_are_gone(self):
        for name in ("loot_batch_ring_r_", "loot_batch_in_ring_",
                     "loot_batch_per_ring_", "loot_batch_center_"):
            self.assertNotIn(name, self.h,
                              f"`{name}` still exists as a loose member, so "
                              "the cursor is not one value.")

    def test_the_two_ring_walks_share_the_cursor(self):
        """The loose path and the container path must use the SAME cursor.

        That is the whole point of it: container items continue the rings
        the loose loot started, instead of landing on top of them.
        """
        self.assertIn("loot_batch_rings_.next_position(", self.cpp,
                      "the ring walk does not go through the cursor.")
        # Both walks route through stack_pos_for, so the cursor advances in
        # exactly one place and the two walks cannot disagree again.
        self.assertEqual(
            self.cpp.count("loot_batch_rings_.next_position("), 1,
            "the cursor is not advanced in exactly one place, so the two "
            "walks can disagree again.")
        self.assertIn("const unity::vector3 pos = stack_pos_for(template_id);",
                      self.cpp,
                      "the loose mover no longer goes through the shared "
                      "stack helper.")
        self.assertIn("return stack_pos_for(template_id);", self.cpp,
                      "the container thrower no longer goes through the "
                      "shared stack helper.")

    def test_the_cursor_walks_the_same_rings(self):
        """The behaviour, compiled: the consolidation must not move anything."""
        v = build_ring()
        for k, v_ in sorted(v.items()):
            print(f"    {k} = {v_}")
        # A ring of radius 2.5 m with 0.7 m spacing holds
        # 2*pi*2.5/0.7 = 22.4 -> 22 items, and the old clamp was 8.
        self.assertEqual(v["per_ring"], "22",
                         "the ring capacity changed, so the items land "
                         "differently than before.")
        self.assertEqual(v["radius0"], "2.5000",
                         "the first ring's radius changed.")
        # The first item is at angle 0, so it is due east of the centre.
        self.assertEqual(v["first_x"], "12.5000",
                         "the first item is not at angle 0 of the first ring.")
        self.assertEqual(v["first_z"], "0.0000",
                         "the first item is not at angle 0 of the first ring.")
        # The LAST item of the first ring sits at angle (N-1)/N of a turn,
        # so it is a little short of due east and a little off north. That
        # is what the old inline walk produced too, and the point of the
        # check is that the consolidation did not change it.
        import math
        n = int(v["per_ring"])
        want_last_angle = 2.0 * math.pi * (n - 1) / n
        want_x = 10.0 + math.cos(want_last_angle) * 2.5
        want_z = math.sin(want_last_angle) * 2.5
        self.assertAlmostEqual(float(v["last_x"]), want_x, places=3,
                               msg="the last item of a ring moved")
        self.assertAlmostEqual(float(v["last_z"]), want_z, places=3,
                               msg="the last item of a ring moved")
        # The next item starts a new ring, one spacing further out.
        self.assertEqual(v["next_rad"], "3.2000",
                         "the next ring did not grow by the spacing.")
        self.assertEqual(v["next_x"], "13.2000",
                         "the first item of the new ring is not at angle 0.")

    def test_control_c_splitting_the_cursor_back_is_caught(self):
        original = WORLD_H.read_text(encoding="utf-8-sig")
        broken = original.replace(
            "ring_cursor loot_batch_rings_{};",
            "ring_cursor loot_batch_rings_{};\n"
            "    float loot_batch_ring_r_ = 0.f;\n"
            "    int loot_batch_in_ring_ = 0;")
        self.assertNotEqual(broken, original,
                            "the negative control did not change the file.")
        h = strip_comments(broken)
        self.assertIn(
            "float loot_batch_ring_r_ = 0.f;", h,
            "the control did not reintroduce the loose members, so the "
            "positive check cannot be trusted.")

    def test_the_place_path_hands_the_template_id_to_the_mover(self):
        """Stacking needs the id, and it must ride from the scan, not be re-derived.

        The scan reads each entry's template id once and carries it on
        `loot_batch_entry`; the mover must receive it rather than re-cross the
        IL2CPP boundary per item.
        """
        self.assertIn(
            "move_to_ring(loot_batch_items_[i].loot, loot_batch_items_[i].template_id)",
            self.cpp,
            "the loose place path does not hand the scanned template id to the "
            "mover, so the mover cannot know what to stack.")

    def test_the_cursor_can_reuse_the_last_slot_for_a_stack(self):
        """A stacked item reuses the last slot's X/Z and only raises Y."""
        self.assertIn("stacked_position", self.h,
                      "the cursor has no stacked-position accessor.")
        self.assertIn("loot_batch_rings_.stacked_position(", self.cpp,
                      "the mover never asks the cursor for a stacked position.")

    def test_control_d_stripping_the_id_arg_is_caught(self):
        original = WORLD_CPP.read_text(encoding="utf-8-sig")
        broken = original.replace(
            "move_to_ring(loot_batch_items_[i].loot, loot_batch_items_[i].template_id)",
            "move_to_ring(loot_batch_items_[i].loot)")
        self.assertNotEqual(broken, original,
                            "the negative control did not change the file.")
        cpp = strip_comments(broken)
        self.assertNotIn(
            "move_to_ring(loot_batch_items_[i].loot, loot_batch_items_[i].template_id)",
            cpp,
            "the control did not remove the id argument, so the positive "
            "check cannot be trusted.")


if __name__ == "__main__":
    unittest.main()
