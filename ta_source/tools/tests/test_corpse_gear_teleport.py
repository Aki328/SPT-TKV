"""TELEPORT ALL takes the TOP-MOST matching container, on bodies and in crates.

THE TWO REPORTS (2026-11-01)
----------------------------
1. The round's quest target was a rig. Rigs stripped off bodies by hand
   teleported; rigs still on the enemies did not move. The log says the pass was
   reaching the bodies -- every press reported `corpses 29 items 291` and the
   by-name presses matched 0 -- so the walk ran and the rig was never one of the
   things it looked AT. `append_contained_loot_items(..., grid_contents_only=true)`
   yields a worn container's GRID CONTENTS and falls back to the container itself
   only when that grid is empty: right for a corpse's item label, where the rig is
   noise beside the four magazines, and wrong for a teleporter, where a rig
   holding one magazine is invisible.

2. "Teleport ALL should bring top-most containers where possible (bodies should
   not get stripped)." That is the rule the whole pass now follows, and it is why
   the rig fix is not "also yield a worn item's contents". Doing that would have
   swung the other way under "all loot": the rig would move AND every item inside
   it be torn out separately, leaving the body stripped and the rig it produced
   empty. Outermost-first is the rule that makes both reports right:

     * `foreach_outermost_container_item` offers a child that MATCHES and does not
       descend into it; only an unmatched child is opened.
     * `foreach_corpse_outermost_item` offers each worn slot item whole and leaves
       only the pockets (8) contents-only, because the pockets container belongs
       to the character; the secured container (5) is not walked at all.
     * the teleporter calls those two, and no longer calls the contents walk.
     * no de-duplication set remains, and that its absence is correct is the
       point: a matched node is never descended into, so nothing can be offered
       twice. The set existed only because the old pass offered an item AND its
       contents.
     * ESP's corpse label and crate registry still read contents only -- they
       answer "what can be taken out", which is not this question.

Text checks run against COMMENT-STRIPPED source -- a checker that can pass on a
comment is not a checker -- and every check is negative-controlled by mutating a
copy into the shape the check exists to catch.
"""

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
EFT_H = ROOT / "TarkovAddons" / "module" / "eft_api.h"
WORLD_CPP = ROOT / "TarkovAddons" / "module" / "impl" / "WorldModule.cpp"
ESP_CPP = ROOT / "TarkovAddons" / "module" / "impl" / "EspModule.cpp"

_BLOCK = re.compile(r"/\*.*?\*/", re.S)
_LINE = re.compile(r"//[^\n]*")

CONTAINER_SIGNATURE = "inline bool foreach_outermost_container_item("
CORPSE_SIGNATURE = "inline bool foreach_corpse_outermost_item("
WALK_SIGNATURE = "container_loot_stats teleport_container_loot("
ESP_CORPSE_SIGNATURE = "void EspModule::refresh_corpse_item_cache("
ESP_CRATE_SIGNATURE = "void EspModule::refresh_container_item_cache("

# What a player can take off a body, from the dump's EquipmentSlot. 5 (Secured)
# and 8 (Pockets) are absent on purpose: the secure container refuses to be
# looted and the pockets container belongs to the character -- layout, not loot.
#   0 FirstPrimary  1 SecondPrimary  2 Holster   3 Scabbard    4 Backpack
#   5 Secured       6 TacticalVest   7 ArmorVest 8 Pockets
#   9 Eyewear      10 FaceCover     11 Headwear  12 Earpiece
#  13 Dogtag       14 ArmBand
WEARABLE_SLOTS = {0, 1, 2, 3, 4, 6, 7, 9, 10, 11, 12, 13, 14}


def strip_comments(src):
    """Source with both comment forms removed."""
    return _LINE.sub("", _BLOCK.sub("", src))


def function_body(src, signature):
    """The body of a function or lambda, brace-matched from its signature.

    A header function closes with an indented `}`, so searching for a line that
    closes at column 0 takes everything to the end of the namespace -- an
    assertion would then pass on text the function never contained. A lambda's
    body opens at the first `{` after its parameter list, which is the same rule.
    """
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


# -- the walk that makes "top-most" true ---------------------------------------

def outermost_offers_a_match_and_stops(src):
    """A matching child is offered INSTEAD of being opened."""
    body = function_body(src, CONTAINER_SIGNATURE)
    offer = body.find("if (matches(child)) return !visitor(child);")
    recurse = body.find(
        "foreach_outermost_container_item(child, matches, visitor, depth + 1)")
    return offer >= 0 and recurse > offer


def outermost_walks_grids_and_slots(src):
    body = function_body(src, CONTAINER_SIGNATURE)
    return ('try_get_array_field(root_item, "Grids")' in body
            and 'try_get_array_field(root_item, "Slots")' in body)


def corpse_walk_offers_worn_gear_whole(src):
    body = function_body(src, CORPSE_SIGNATURE)
    return ("if (matches(worn)) return !visitor(worn);" in body
            and "return foreach_outermost_container_item(worn, matches, visitor);" in body)


def corpse_slots(src):
    body = function_body(src, CORPSE_SIGNATURE)
    m = re.search(r"kGearSlots\[\]\s*=\s*\{([^}]*)\}", body)
    assert m, "the corpse walk no longer declares its slot table"
    return {int(x) for x in re.findall(r"\d+", m.group(1))}


def corpse_walk_leaves_the_pockets_contents_only(src):
    body = function_body(src, CORPSE_SIGNATURE)
    return ("try_get_equipment_slot_object(inventory_root, 8)" in body
            and "foreach_outermost_container_item(pockets, matches, visitor)" in body
            and "offer_worn(try_get_slot_contained_item(pockets_slot))" not in body)


# -- the teleporter's use of it ------------------------------------------------

def teleporter_walks_corpses_outermost_first(src):
    body = function_body(src, WALK_SIGNATURE)
    call = re.search(
        r"foreach_corpse_outermost_item\(\s*corpse_inv,\s*corpse_item_matches,"
        r"\s*offer_corpse_item\)", body)
    return (call is not None
            and "foreach_corpse_lootable_item" not in body
            and "offered.insert" not in body)


def teleporter_walks_crates_outermost_first(src):
    body = function_body(src, WALK_SIGNATURE)
    return ("foreach_outermost_container_item(root_item, consider_item,"
            in body
            and "foreach_container_item(root_item" not in body)


def teleporter_counts_what_it_considered(src):
    walk = function_body(src, WALK_SIGNATURE)
    corpse = function_body(walk, "const auto corpse_item_matches = [&](Il2CppObject* item_obj)")
    crate = function_body(walk, "const auto consider_item = [&](Il2CppObject* item_obj)")
    return ("++st.corpse_items_seen;" in corpse
            and "++st.seen;" in corpse
            and "item_matches(item_obj)" in corpse
            and "++st.seen;" in crate
            and "item_matches(item_obj)" in crate)


# -- what must NOT change ------------------------------------------------------

def esp_corpse_label_reads_contents_only(src):
    body = function_body(src, ESP_CORPSE_SIGNATURE)
    return ("foreach_corpse_lootable_item" in body
            and "foreach_corpse_outermost_item" not in body)


def esp_crate_registry_reads_everything(src):
    body = function_body(src, ESP_CRATE_SIGNATURE)
    return ("foreach_container_item" in body
            and "foreach_outermost_container_item" not in body)


class TestOutermostTeleport(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.eft = strip_comments(EFT_H.read_text(encoding="utf-8-sig"))
        cls.world = strip_comments(WORLD_CPP.read_text(encoding="utf-8-sig"))
        cls.esp = strip_comments(ESP_CPP.read_text(encoding="utf-8-sig"))

    # -- "top-most, not stripped" ---------------------------------------------

    def test_a_matching_child_is_taken_instead_of_opened(self):
        self.assertTrue(
            outermost_offers_a_match_and_stops(self.eft),
            "the container walk offers a matching child AND descends into it. That "
            "is the body-stripping shape: the rig moves and then every item inside "
            "it is torn out separately, leaving the body stripped and the rig it "
            "produced empty.")

        # NEGATIVE CONTROL: the old visitor-only walk, which could not express
        # "stop here" at all -- every matching item was yielded and walked past.
        anchor = "if (matches(child)) return !visitor(child);"
        self.assertIn(anchor, self.eft, "the negative control's anchor moved")
        mutated = self.eft.replace(anchor, "if (matches(child)) visitor(child);", 1)
        self.assertFalse(outermost_offers_a_match_and_stops(mutated))

    def test_the_walk_reads_both_grids_and_slots(self):
        self.assertTrue(
            outermost_walks_grids_and_slots(self.eft),
            "the outermost walk no longer reads both Grids and Slots. Rigs and "
            "backpacks keep contents in grids; armour, weapons and headwear keep "
            "plates, mods and attachments in slots. Walking one of the two leaves "
            "half a container's contents unreachable.")

        # NEGATIVE CONTROL: the grids-only walk the old collector's shape allows.
        anchor = 'try_get_array_field(root_item, "Slots")'
        self.assertIn(anchor, self.eft, "the negative control's anchor moved")
        mutated = self.eft.replace(anchor, 'try_get_array_field(root_item, "Slots_")', 1)
        self.assertFalse(outermost_walks_grids_and_slots(mutated))

    def test_the_corpse_walk_offers_worn_gear_whole(self):
        self.assertTrue(
            corpse_walk_offers_worn_gear_whole(self.eft),
            "the corpse walk descends into a worn item instead of offering it. "
            "That is the 2026-11-01 report exactly: a rig named as the round's "
            "quest target could not be a candidate because the walk yielded its "
            "contents, so the rigs lying on the floor moved and the rigs on the "
            "bodies did not.")

        # NEGATIVE CONTROL: the pre-fix shape -- collect the grid, never offer
        # the item.
        anchor = "if (matches(worn)) return !visitor(worn);"
        self.assertIn(anchor, self.eft, "the negative control's anchor moved")
        mutated = self.eft.replace(
            anchor, "collect_compound_items_recursive(worn, items);", 1)
        self.assertFalse(corpse_walk_offers_worn_gear_whole(mutated))

    def test_the_corpse_walk_covers_every_wearable_slot(self):
        self.assertEqual(
            corpse_slots(self.eft), WEARABLE_SLOTS,
            "the corpse walk's slot table changed. 6 is TacticalVest -- the rig "
            "in the report -- 7 is ArmorVest, 11 is Headwear and 13 is Dogtag, "
            "the one worn item no contents walk can ever reach; 5 (Secured) and "
            "8 (Pockets) are not takeable gear and must stay out.")

        # NEGATIVE CONTROL: the exact omission from the report -- the rig slot.
        table = "{ 0, 1, 2, 3, 4, 6, 7, 9, 10, 11, 12, 13, 14 }"
        self.assertIn(table, self.eft, "the negative control's anchor moved")
        mutated = self.eft.replace(
            table, "{ 0, 1, 2, 3, 4, 7, 9, 10, 11, 12, 13, 14 }", 1)
        self.assertNotIn(6, corpse_slots(mutated))

    def test_the_pockets_are_walked_but_never_offered(self):
        self.assertTrue(
            corpse_walk_leaves_the_pockets_contents_only(self.eft),
            "the pockets container is offered as a worn item. It belongs to the "
            "character, not to the body -- what is inside it can be taken, the "
            "pockets themselves cannot.")

        # NEGATIVE CONTROL: offering the pockets the way a rig is offered.
        anchor = "foreach_outermost_container_item(pockets, matches, visitor)"
        self.assertIn(anchor, self.eft, "the negative control's anchor moved")
        mutated = self.eft.replace(
            anchor, "offer_worn(try_get_slot_contained_item(pockets_slot))", 1)
        self.assertFalse(corpse_walk_leaves_the_pockets_contents_only(mutated))

    # -- the teleporter's use of it -------------------------------------------

    def test_the_teleporter_takes_the_outermost_corpse_match(self):
        self.assertTrue(
            teleporter_walks_corpses_outermost_first(self.world),
            "the container pass no longer walks corpses outermost-first. Either it "
            "went back to the contents-only walk -- which cannot see a worn rig at "
            "all -- or the de-duplication set came back, which means something is "
            "being offered twice again.")

        # NEGATIVE CONTROL: the pre-fix shape, contents only.
        call = re.compile(
            r"eft_api::foreach_corpse_outermost_item\(\s*corpse_inv,\s*"
            r"corpse_item_matches,\s*offer_corpse_item\);")
        self.assertRegex(self.world, call, "the negative control's anchor moved")
        mutated = call.sub(
            "eft_api::foreach_corpse_lootable_item(corpse_inv, offer_corpse_item);",
            self.world, count=1)
        self.assertFalse(teleporter_walks_corpses_outermost_first(mutated))

    def test_the_teleporter_takes_the_outermost_crate_match(self):
        self.assertTrue(
            teleporter_walks_crates_outermost_first(self.world),
            "the crate walk no longer goes through the outermost-first helper. "
            "Under \"all loot\" that empties a matching backpack onto the floor "
            "item by item instead of bringing the backpack, which is the behaviour "
            "the outermost rule exists to prevent.")

        # NEGATIVE CONTROL: the flat walk the pass used before.
        anchor = "foreach_outermost_container_item(root_item, consider_item,"
        self.assertIn(anchor, self.world, "the negative control's anchor moved")
        mutated = self.world.replace(
            anchor, "foreach_container_item(root_item, consider_item,", 1)
        self.assertFalse(teleporter_walks_crates_outermost_first(mutated))

    def test_the_report_counts_what_the_walk_considered(self):
        self.assertTrue(
            teleporter_counts_what_it_considered(self.world),
            "a counter that feeds the report line no longer increments where the "
            "walk decides. `items N` is the denominator for `matched M`, and a "
            "denominator that stops at the outermost match without counting the "
            "match itself reports 0 items on a press that moved a rig.")

        # NEGATIVE CONTROL: the corpse counter incremented in the visitor instead
        # of in the matcher -- i.e. only for items already known to match, which
        # makes `items` equal `matched` and says nothing about the walk.
        anchor = "\t\t\t\t\t\t\t++st.corpse_items_seen;\n"
        self.assertIn(anchor, self.world, "the negative control's anchor moved")
        mutated = self.world.replace(anchor, "", 1)
        self.assertFalse(teleporter_counts_what_it_considered(mutated))

    # -- what must NOT change -------------------------------------------------

    def test_the_esp_corpse_label_still_reads_contents_only(self):
        self.assertTrue(
            esp_corpse_label_reads_contents_only(self.esp),
            "ESP's corpse label now walks worn gear too. That walk answers a "
            "different question -- what can be taken OUT -- and putting the rig "
            "on a label whose point is its contents is an ESP behaviour change "
            "this card did not make.")

        # NEGATIVE CONTROL: the shared-helper merge the separation forbids.
        anchor = "eft_api::foreach_corpse_lootable_item(inventory_root, visitor);"
        self.assertIn(anchor, self.esp, "the negative control's anchor moved")
        mutated = self.esp.replace(
            anchor, "eft_api::foreach_corpse_outermost_item(inventory_root, visitor);", 1)
        self.assertFalse(esp_corpse_label_reads_contents_only(mutated))

    def test_the_esp_crate_registry_still_lists_contents(self):
        self.assertTrue(
            esp_crate_registry_reads_everything(self.esp),
            "ESP's crate registry now stops at the outermost match. A container's "
            "label lists what is inside it; collapsing that to 'the bag, with no "
            "mention of the four magazines' removes the reason the registry exists.")

        # NEGATIVE CONTROL: the outermost walk substituted in.
        anchor = "eft_api::foreach_container_item(root_item, visitor)"
        self.assertIn(anchor, self.esp, "the negative control's anchor moved")
        mutated = self.esp.replace(
            anchor, "eft_api::foreach_outermost_container_item(root_item, visitor)", 1)
        self.assertFalse(esp_crate_registry_reads_everything(mutated))


if __name__ == "__main__":
    unittest.main()
