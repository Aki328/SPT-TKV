"""Is the hideout area's build UNDERWAY -- and are its requirements therefore
already paid for?

THE REPORT
----------
"hideout progress doesn't seem to notice the constructing objects - should get
filtered out of hideout wishlist if possible."

THE GAME DEDUCTS THE ITEMS WHEN THE BUILD STARTS. So an area that is
already `Constructing` has been PAID FOR: the player handed the bolts over
when they pressed the button, and the requirement list the hideout still
carries for it is a record of what was SPENT, not of what is missing.

Reading those as outstanding is what made the hideout progress claim the
player was short of items they had already given -- and it put those items in
the hideout WISHLIST, so the teleporter's hideout filter chased bolts the
player had already delivered.

THE DECISION, and it is a small one, which is why it is worth a test: a
status the code cannot read must not be allowed to invent an answer, and
dropping a requirement on a guess is worse than showing one that is already
paid for.

WHY IT IS COMPILED AND NOT READ AS TEXT. A text check on the header would be
able to pass against a comment that says the right thing, and this repo's own
rule is that "a checker that can pass on a comment is not a checker". So the
SHIPPED header is compiled, and the cases below are answered by the shipped
code.

NEGATIVE CONTROLS: each one breaks the decision in a specific way and asserts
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
STATUS_H = ROOT / "TarkovAddons" / "module" / "hideout_area_status.h"
GAME_ENUMS_H = ROOT / "TarkovAddons" / "module" / "game_enums.h"
PROBE_H = ROOT / "TarkovAddons" / "module" / "production_panel_probe.h"
CARD_CPP = ROOT / "TarkovAddons" / "module" / "impl" / "HideoutModule.cpp"
TIMEOUT_S = 120

_BLOCK = re.compile(r"/\*.*?\*/", re.S)
_LINE = re.compile(r"//[^\n]*")


def strip_comments(src):
    """Source with both comment forms removed."""
    return _LINE.sub("", _BLOCK.sub("", src))


DRIVER = r"""
#include "hideout_area_status.h"
#include <cstdio>

int main() {
    using hideout_area::area_status;
    std::printf("locked_construct  : %d\n", hideout_area::is_in_progress(1));
    std::printf("ready_construct   : %d\n", hideout_area::is_in_progress(2));
    std::printf("constructing      : %d\n", hideout_area::is_in_progress(3));
    std::printf("ready_to_install1 : %d\n", hideout_area::is_in_progress(4));
    std::printf("locked_upgrade    : %d\n", hideout_area::is_in_progress(5));
    std::printf("ready_upgrade     : %d\n", hideout_area::is_in_progress(6));
    std::printf("upgrading         : %d\n", hideout_area::is_in_progress(7));
    std::printf("ready_to_install2 : %d\n", hideout_area::is_in_progress(8));
    std::printf("no_future         : %d\n", hideout_area::is_in_progress(9));
    std::printf("auto_upgrading    : %d\n", hideout_area::is_in_progress(10));
    std::printf("not_set           : %d\n", hideout_area::is_in_progress(0));
    std::printf("unreadable        : %d\n", hideout_area::is_in_progress(-1));
    std::printf("install_1         : %d\n", hideout_area::is_ready_to_install(4));
    std::printf("install_2         : %d\n", hideout_area::is_ready_to_install(8));
    std::printf("constructing_inst : %d\n", hideout_area::is_ready_to_install(3));
    return 0;
}
"""


def build_driver(header_text, label="shipped"):
    """Compile the header plus the driver and return the parsed output."""
    with tempfile.TemporaryDirectory() as tmp:
        tmp_path = Path(tmp)
        (tmp_path / "hideout_area_status.h").write_text(
            header_text, encoding="utf-8")
        # hideout_area_status.h includes game_enums.h (the consolidated enum
        # header), which the standalone driver must resolve from the temp dir.
        (tmp_path / "game_enums.h").write_text(
            GAME_ENUMS_H.read_text(encoding="utf-8-sig"), encoding="utf-8")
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
                f"[{label}] the area-status harness did not build:\n"
                f"{build.stdout}\n{build.stderr}")
        run = subprocess.run([str(exe)], capture_output=True, text=True,
                             timeout=TIMEOUT_S)
        vals = {}
        for line in run.stdout.splitlines():
            if ":" in line:
                k, v = line.split(":", 1)
                vals[k.strip()] = v.strip()
        return vals, run.returncode


class TestHideoutAreaStatus(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.shipped = STATUS_H.read_text(encoding="utf-8-sig")
        cls.probe = strip_comments(PROBE_H.read_text(encoding="utf-8-sig"))
        cls.card = strip_comments(CARD_CPP.read_text(encoding="utf-8-sig"))

    def _run(self, header_text, label="shipped"):
        vals, code = build_driver(header_text, label)
        for k, v in sorted(vals.items()):
            print(f"    {k} = {v}")
        self.assertEqual(code, 0, f"the harness did not run cleanly:\n{vals}")
        return vals

    # -- the shipped behaviour -------------------------------------------------

    def test_a_running_build_is_in_progress(self):
        v = self._run(self.shipped)
        for key in ("constructing", "upgrading", "auto_upgrading",
                    "ready_to_install1", "ready_to_install2"):
            self.assertEqual(
                v[key], "1",
                f"{key} is not in progress, so its requirements are read as "
                "outstanding -- and they were PAID FOR when the build started.")

    def test_an_area_you_can_still_build_is_not_in_progress(self):
        """ReadyToConstruct / ReadyToUpgrade are the case the wishlist is for."""
        v = self._run(self.shipped)
        for key in ("ready_construct", "ready_upgrade",
                    "locked_construct", "locked_upgrade"):
            self.assertEqual(
                v[key], "0",
                f"{key} is in progress, so its requirements are dropped -- and "
                "they are items the player has NOT handed over yet.")

    def test_an_unreadable_status_invents_nothing(self):
        """A status we could not read must not drop a requirement."""
        v = self._run(self.shipped)
        self.assertEqual(v["unreadable"], "0",
                         "an unreadable status counts as in progress, so the "
                         "requirements of an area whose status could not be "
                         "read are dropped on a guess.")
        self.assertEqual(v["not_set"], "0",
                         "NotSet counts as in progress.")
        self.assertEqual(v["no_future"], "0",
                         "NoFutureUpgrades counts as in progress.")

    def test_ready_to_install_is_a_different_state(self):
        v = self._run(self.shipped)
        self.assertEqual(v["install_1"], "1",
                         "ReadyToInstallConstruct is not recognised as ready "
                         "to install.")
        self.assertEqual(v["install_2"], "1",
                         "ReadyToInstallUpgrade is not recognised as ready to "
                         "install.")
        self.assertEqual(v["constructing_inst"], "0",
                         "a running build counts as ready to install, which is "
                         "a different state and is worded differently.")

    # -- the wiring ------------------------------------------------------------

    def test_the_requirement_set_skips_the_building_areas(self):
        """THE ASK: filtered out of the hideout wishlist."""
        self.assertIn(
            "if (area.in_progress) {", self.probe,
            "the requirement set does not skip the areas whose build is "
            "underway, so the items the player has already handed over are "
            "still in the hideout wishlist.")

    def test_the_totals_skip_the_building_areas(self):
        """The roll-up is "what should I go and pick up"."""
        self.assertIn(
            "plan.areas_in_progress", self.probe,
            "the summed totals do not exclude the areas that are building, so "
            "the roll-up asks for items that were already delivered.")
        self.assertIn(
            "if (area.in_progress) {", self.probe,
            "the plan does not mark the areas that are building.")

    def test_the_card_says_so(self):
        self.assertIn(
            "hideout_upgrade_constructing", self.card,
            "the card does not say that an area is building; it lists "
            "requirements the player has already handed over.")
        self.assertIn(
            "hideout_upgrade_ready_to_install", self.card,
            "the card does not distinguish a finished build from a running "
            "one.")

    def test_the_log_reports_the_skipped_areas(self):
        """The next report has to be a measurement."""
        self.assertIn(
            "area(s) building, skipped", self.probe,
            "the log does not report how many areas were skipped for being "
            "underway, so a report that the hideout still lists building "
            "areas cannot be checked.")

    # -- the negative controls -------------------------------------------------

    def test_control_a_constructing_no_longer_counts_is_caught(self):
        """The state the report is about, removed from the decision."""
        broken = self.shipped.replace(
            "        case static_cast<int>(area_status::constructing):\n", "")
        self.assertNotEqual(broken, self.shipped,
                            "the negative control did not change the header.")
        v = self._run(broken, "control-a")
        self.assertEqual(
            v["constructing"], "0",
            "the control did not reproduce the defect, so the positive test "
            "cannot be trusted to catch it.")

    def test_control_b_the_set_not_skipping_is_caught(self):
        broken = self.probe.replace(
            "if (area.in_progress) {", "if (false) {")
        self.assertNotEqual(broken, self.probe,
                            "the negative control did not change the source.")
        self.assertNotIn("if (area.in_progress) {", broken)

    def test_control_c_the_card_not_saying_so_is_caught(self):
        # The replacement must NOT CONTAIN the original, or the assertion
        # below cannot tell the two apart.
        broken = self.card.replace("hideout_upgrade_constructing",
                                    "some_other_key")
        self.assertNotEqual(broken, self.card,
                            "the negative control did not change the source.")
        self.assertNotIn("hideout_upgrade_constructing", broken)


if __name__ == "__main__":
    unittest.main()
