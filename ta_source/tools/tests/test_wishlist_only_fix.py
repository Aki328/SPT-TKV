"""The three fixes from esp+teleport_bug_and_fix.md, pinned as source audits.

WHAT THIS FILE IS FOR
---------------------
The report (esp+teleport_bug_and_fix.md, 2026-11-07) names three bugs:

  1. THE MACHINE-GUN SCAV STAYS ON ESP AFTER DEATH. A Scav killed while
     manning a stationary weapon stays in GameWorld.AllAlivePlayersList -- the
     game's own list, wrong for exactly that body -- so the ESP scan iterated
     it, drew the corpse's box/name/prompt, and only the health bar's ratio
     noticed anything (and only when the health toggle was on). The fix
     re-verifies the body's own HealthController.IsAlive
     (eft_api::is_player_provably_dead, fail-open) and skips the entry.
  2. "WISHLIST ONLY" SHOWED EVERY ITEM. EspModule::loot_category_allowed
     returned true the moment the group dropdown sat at All (index 0), so the
     toggle narrowed nothing. All groups is a restriction ("any wishlist
     group"), not a pass-through: the wishlist-membership test must still run,
     with mask 0 admitting every group (wishlist_allows' documented contract).
  3. THE WISHLIST TELEPORT MOVED 0 ITEMS. matches_teleport_filter case 5
     carried `in.wl_mask != 0 &&` before wishlist_allows, so the dropdown's
     All option (mask 0) matched nothing -- the exact opposite of
     wishlist_allows' "zero mask admits every group". Behavioral coverage of
     the predicate lives in tools/harness/test_loot_categories.cpp; this file
     pins the source shape so neither defect can be re-introduced by a
     "defensive" guard.

NEGATIVE CONTROLS: each one restores a defect in a specific way and asserts
that the matching check notices.
"""

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CATEGORIES_H = ROOT / "TarkovAddons" / "module" / "item_categories.h"
ESP_CPP = ROOT / "TarkovAddons" / "module" / "impl" / "EspModule.cpp"
EFT_API_H = ROOT / "TarkovAddons" / "module" / "eft_api.h"

_BLOCK = re.compile(r"/\*.*?\*/", re.S)
_LINE = re.compile(r"//[^\n]*")


def strip_comments(src):
    """Source with both comment forms removed."""
    return _LINE.sub("", _BLOCK.sub("", src))


def body_of(src, start):
    """From `start` to the first line that is exactly '}'."""
    at = src.index(start)
    rest = src[at:]
    return rest[:rest.index("\n}")]


def indented_body_of(src, start):
    """From `start` to the first line that is exactly '    }' (4-space close).

    eft_api.h's functions live inside the eft_api namespace and close at
    4-space indent, so body_of's column-0 anchor would swallow the rest of
    the namespace.
    """
    at = src.index(start)
    rest = src[at:]
    end = rest.index("\n    }") + len("\n    }")
    return rest[:end]


class TestWishlistOnlyFix(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.categories = strip_comments(CATEGORIES_H.read_text(encoding="utf-8-sig"))
        cls.esp = strip_comments(ESP_CPP.read_text(encoding="utf-8-sig"))
        cls.eft = strip_comments(EFT_API_H.read_text(encoding="utf-8-sig"))

    # -- fix 3: teleport filter case 5 reads "All groups" as all groups --------

    def _case_5_body(self, categories):
        fn = categories.index("matches_teleport_filter(")
        at = categories.index("case 5:", fn)
        end = categories.index("case 6:", at)
        return categories[at:end]

    def _check_case_5_allows_all_groups(self, categories):
        body = self._case_5_body(categories)
        self.assertNotIn(
            "wl_mask != 0", body,
            "filter 5 gates on the mask being non-zero again: the dropdown's "
            "All option produces mask 0, so the wishlist teleport matches "
            "nothing -- the 'moves 0 items' bug.")
        self.assertIn(
            "return wishlist_allows(in.wl_group, in.wl_mask);", body,
            "filter 5 no longer delegates to wishlist_allows alone, so the "
            "zero-mask = all-groups contract cannot decide it.")

    def test_filter_5_allows_all_groups(self):
        self._check_case_5_allows_all_groups(self.categories)

    # -- fix 2: the ESP wishlist axis filters at All groups --------------------

    def _check_loot_category_allowed(self, esp):
        body = body_of(esp, "bool EspModule::loot_category_allowed(")
        self.assertNotIn(
            "loot_wl_filter->get_value() == 0", body,
            "loot_category_allowed passes everything through when the group "
            "dropdown is at All again: 'Wishlist Only' shows every item.")
        self.assertIn(
            "wishlist_allows(group, wishlist_mask())", body,
            "loot_category_allowed no longer consults wishlist_allows, so "
            "the All-groups reading is decided nowhere.")

    def test_the_esp_wishlist_axis_filters_at_all_groups(self):
        self._check_loot_category_allowed(self.esp)

    # -- fix 1: the scan does not trust AllAlivePlayersList --------------------

    def _player_scan_region(self, esp):
        # The scan is now the event-driven alive-players store: `maybe_heal`
        # re-reads AllAlivePlayersList on a cadence and `for_each_live` walks the
        # surviving entries. The dead-body re-verify lives inside that lambda.
        at = esp.index("for_each_live([&](Il2CppObject *player_object) {")
        end = esp.index("temp_players.push_back(", at)
        return esp[at:end]

    def _check_dead_body_skip(self, esp):
        region = self._player_scan_region(esp)
        self.assertIn(
            "ident.dead = eft_api::is_player_provably_dead(player_object)", region,
            "the player scan does not re-verify IsAlive, so a bot the game "
            "left in AllAlivePlayersList (the machine-gun Scav) keeps its "
            "ESP box, name and prompt after death.")
        skip = "if (ident.dead)"
        self.assertIn(
            skip, region,
            "the dead-body read is not followed by a skip test, so the entry "
            "is still published and drawn.")
        self.assertLess(
            region.index(skip), region.index("return;", region.index(skip)),
            "the dead-body check is not followed by a skip, so the entry is "
            "still published and drawn.")

    def _check_the_helper_fails_open(self, eft):
        body = indented_body_of(eft, "inline bool is_player_provably_dead(")
        self.assertIn(
            "get_IsAlive", body,
            "is_player_provably_dead no longer reads HealthController.IsAlive "
            "-- it cannot answer the question its name asks.")
        self.assertIn(
            "return !get_is_alive(health_controller);", body,
            "the helper has no positive dead read: 'provably dead' becomes "
            "'never dead', and the machine-gun Scav is back.")
        self.assertNotIn(
            "return true;", body,
            "the helper can return true without a measurement, so an "
            "unresolvable controller hides a live player.")

    def test_the_scan_skips_provably_dead_bodies(self):
        self._check_dead_body_skip(self.esp)
        self._check_the_helper_fails_open(self.eft)

    # -- the negative controls ---------------------------------------------------

    def test_control_a_the_mask_zero_guard_restored_is_caught(self):
        # The leading \n anchors the needle to line start: case 2 holds the
        # same return at 16-space indent, and an unanchored 12-space needle
        # matches INSIDE that line (first), rewiring the wrong case.
        broken = self.categories.replace(
            "\n            return wishlist_allows(in.wl_group, in.wl_mask);",
            "\n            return in.wl_mask != 0 && wishlist_allows(in.wl_group, in.wl_mask);",
            1)
        self.assertNotIn(
            "return in.wl_mask != 0 && wishlist_allows",
            self._case_5_body(self.categories),
            "the control's guard landed in case 2 again -- the needle is "
            "matching the 16-space line inside case 2 instead of case 5.")
        self.assertNotEqual(broken, self.categories,
                            "the negative control did not change the source.")
        with self.assertRaises(AssertionError):
            self._check_case_5_allows_all_groups(broken)

    def test_control_b_the_all_groups_pass_through_restored_is_caught(self):
        body = body_of(self.esp, "bool EspModule::loot_category_allowed(")
        needle = "    if (!loot_wishlist_filter_enabled->get_value())\n        return true;\n"
        self.assertIn(needle, body,
                      "the toggle guard this control rewires is gone.")
        broken = self.esp.replace(needle, needle +
                                  "    if (loot_wl_filter->get_value() == 0)\n"
                                  "        return true;\n", 1)
        self.assertNotEqual(broken, self.esp,
                            "the negative control did not change the source.")
        with self.assertRaises(AssertionError):
            self._check_loot_category_allowed(broken)

    def test_control_c_the_dead_body_skip_removed_is_caught(self):
        broken = self.esp.replace(
            "                    ident.dead = eft_api::is_player_provably_dead(player_object);\n"
            "                    if (ident.dead)\n"
            "                    {\n"
            "                        ident.valid = true;\n"
            "                        return;\n"
            "                    }\n", "", 1)
        self.assertNotEqual(broken, self.esp,
                            "the negative control did not change the source.")
        with self.assertRaises(AssertionError):
            self._check_dead_body_skip(broken)

    def test_control_d_the_helpers_positive_read_removed_is_caught(self):
        broken = self.eft.replace(
            "        return !get_is_alive(health_controller);\n    }",
            "        return false;\n    }", 1)
        self.assertNotEqual(broken, self.eft,
                            "the negative control did not change the source.")
        with self.assertRaises(AssertionError):
            self._check_the_helper_fails_open(broken)


if __name__ == "__main__":
    unittest.main()
