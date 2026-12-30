"""The hideout's OUTSTANDING count: a DISPLAYED number, never a budget.

THE REPORT
----------
"Let's scrap that and just show that we need X of item, teleport all of said
item, not count how many we actually have on our player in raid."

There were three separate behaviours folded into one number:

  * the ESP rows and labels show "[need N]";
  * `hideout_outstanding_count` subtracted the player's in-raid inventory, so
    the number moved as loot crossed into a backpack, and it disagreed with
    the world label, which read the raw map;
  * the hideout teleport filter ("filter 5") spent that same number as a
    STACK BUDGET, so a press moved exactly as many as the requirement said and
    left the rest on the ground -- while the preview counter on the next press
    climbed past it indefinitely.

The decision is now one sentence: the count is INFORMATION. It is the
requirement less what the STASH holds (the profile-side number the game
already evaluates), it does not subtract what the player is carrying, and it
does not cap anything.

WHAT THIS FILE HOLDS
--------------------
The rule, as a check over the shipped sources:

  * every DISPLAYED hideout count goes through `hideout_outstanding_count`,
    computed at draw time rather than read from a cached entry;
  * `hideout_outstanding_count` reads the requirement map and nothing else;
  * the in-raid inventory walk is gone, and nothing references it;
  * the teleport path has no hideout cap of any kind.

The rule is a TEXT check, so it is run against COMMENT-STRIPPED source -- a
checker that can pass on a comment is not a checker. The negative controls are
what make it worth anything: each one puts the old shape back and the case has
to notice.
"""

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
ESP_CPP = ROOT / "TarkovAddons" / "module" / "impl" / "EspModule.cpp"
WORLD_CPP = ROOT / "TarkovAddons" / "module" / "impl" / "WorldModule.cpp"
EFT_H = ROOT / "TarkovAddons" / "module" / "eft_api.h"

_BLOCK = re.compile(r"/\*.*?\*/", re.S)
_LINE = re.compile(r"//[^\n]*")


def strip_comments(src):
    """Source with both comment forms removed."""
    return _LINE.sub("", _BLOCK.sub("", src))


def function_body(src, signature):
    """The body of a function, from its signature to the next line that closes it."""
    i = src.find(signature)
    assert i >= 0, f"{signature} not found"
    # A function body ends at the first line that is exactly "}".
    end = src.index("\n}", i)
    return src[i:end]


def count_subtracts_carried(eft):
    """True when the outstanding count subtracts the in-raid inventory again."""
    body = function_body(eft, "inline int hideout_outstanding_count(")
    return "g_player_raid_item_counts" in body


def teleport_caps_against_hideout(world):
    """True when the teleport predicate bounds itself by the hideout count."""
    body = function_body(world, "bool WorldModule::loot_item_matches(")
    return "hideout_cap_allows" in body or "hideout_outstanding_count" in body


class TestHideoutOutstandingCount(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.esp = strip_comments(ESP_CPP.read_text(encoding="utf-8-sig"))
        cls.world = strip_comments(WORLD_CPP.read_text(encoding="utf-8-sig"))
        cls.eft = strip_comments(EFT_H.read_text(encoding="utf-8-sig"))

    # -- the rule ---------------------------------------------------------------

    def test_the_world_label_reads_the_outstanding_count(self):
        """THE REPORT.

        The world label is the one the player watches -- the item on the
        ground in front of them -- and it read the RAW map, which cannot move
        while they are in a raid.
        """
        body = function_body(self.esp, "void EspModule::draw_overlay(ImDrawList *draw_list)")
        self.assertIn(
            "hideout_outstanding_count(l.template_id)", body,
            "the world label does not read the outstanding count, so its "
            "[need N] is the requirement less the stash -- a number that "
            "cannot move while the player is in a raid.")

    def test_the_dig_rows_read_the_outstanding_count(self):
        body = function_body(self.esp, "void EspModule::fill_item_cache_entries(")
        self.assertIn(
            "hideout_outstanding_count(template_id)", body,
            "the dig rows do not read the outstanding count.")

    def test_the_world_label_computes_the_count_at_draw_time(self):
        """A right number that is stale reads the same as a wrong one."""
        body = function_body(self.esp, "void EspModule::draw_overlay(ImDrawList *draw_list)")
        # The count must not be read straight out of the scanned entry.
        self.assertNotIn(
            "if (l.need_count > 0)", body,
            "the world label reads the count from the SCANNED entry, which is "
            "as old as the last time the loot scan passed that item -- the "
            "scan visits the map in chunks, so that is tens of seconds on a "
            "big map.")

    def test_the_dig_rows_compute_the_count_at_draw_time(self):
        body = function_body(self.esp, "void EspModule::draw_inventory_list_entry(")
        self.assertNotIn(
            "if (item->need_count > 0)", body,
            "the dig rows read the count from the CACHED entry, which is as "
            "old as the last container refresh.")

    # -- the count is the requirement less the stash, and nothing else ----------

    def test_the_outstanding_count_reads_the_requirement_map(self):
        body = function_body(self.eft, "inline int hideout_outstanding_count(")
        self.assertIn("g_hideout_required_item_counts.find(template_id)", body,
                      "the outstanding count does not read the requirement map.")

    def test_the_outstanding_count_does_not_subtract_carried_items(self):
        """The report: do not count how many the player has on them in a raid."""
        self.assertFalse(
            count_subtracts_carried(self.eft),
            "the outstanding count subtracts what the player is carrying, so "
            "[need N] moves as loot crosses into a backpack and the teleporter "
            "stops after 'enough' has been carried.")

    def test_the_in_raid_inventory_walk_is_gone(self):
        """No walk, no map, no throttle, no log line: the whole mechanism."""
        for gone in ("refresh_player_raid_item_counts", "g_player_raid_item_counts",
                     "g_player_raid_counts_ms", "player raid items: "):
            self.assertNotIn(gone, self.eft,
                             f"{gone} survives the rework; the in-raid inventory "
                             "is no longer what the count is measured against.")

    # -- the teleport moves every matching item --------------------------------

    def test_the_teleport_has_no_hideout_cap(self):
        """The button says "take all of this"; the requirement is not a limit."""
        self.assertNotIn("hideout_cap_allows", self.world,
                         "the hideout cap function survives.")
        self.assertFalse(
            teleport_caps_against_hideout(self.world),
            "the teleport predicate is still bounded by the hideout count, so "
            "a press moves only as many as the requirement says.")

    def test_the_preview_does_not_spend_a_cap(self):
        self.assertNotIn("hideout_cap_refusals_", self.world,
                         "the refusal counter survives, so the report still "
                         "claims a cap exists.")

    # -- the negative controls -------------------------------------------------

    def test_control_a_subtracting_carried_items_is_caught(self):
        """The old shape, exactly: the requirement less the in-raid inventory."""
        broken = self.eft.replace(
            "return it->second > 0 ? it->second : 0;",
            "return it->second - g_player_raid_item_counts.find(template_id)->second;")
        self.assertNotEqual(broken, self.eft,
                            "the negative control did not change the source.")
        self.assertTrue(count_subtracts_carried(broken))

    def test_control_b_a_capped_teleport_predicate_is_caught(self):
        broken = self.world.replace(
            "if (!loot_teleport_filter_matcher_(\n"
            "\t\tloot_filter, template_id, {}, is_quest, main_player))\n"
            "\t\treturn false;\n"
            "\treturn true;",
            "if (!loot_teleport_filter_matcher_(\n"
            "\t\tloot_filter, template_id, {}, is_quest, main_player))\n"
            "\t\treturn false;\n"
            "\tif (loot_filter == 5 && !hideout_cap_allows(template_id, taken_))\n"
            "\t\treturn false;\n"
            "\treturn true;")
        self.assertNotEqual(broken, self.world,
                            "the negative control did not change the source.")
        self.assertTrue(teleport_caps_against_hideout(broken))

    def test_control_c_a_restored_inventory_walk_is_caught(self):
        broken = self.eft.replace(
            "inline int hideout_outstanding_count(",
            "inline void refresh_player_raid_item_counts(Il2CppObject*) {}\n"
            "inline int hideout_outstanding_count(")
        self.assertNotEqual(broken, self.eft,
                            "the negative control did not change the source.")
        self.assertIn("refresh_player_raid_item_counts", broken)


if __name__ == "__main__":
    unittest.main()
