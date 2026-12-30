"""The loot teleporter's ghost gate and the preview counter's snapshot publish.

2026-11-03, two player reports:

1. "Ghost items should not be touched." Handed-over quest objectives lying in
   the world (quest-designated items no started quest names any more --
   eft_api::is_unwanted_quest_item) were teleported by every filter, including
   0 (all loot), because the press path never consulted the guard. The gate now
   lives in loot_item_matches, BEFORE the filter-0 short-circuit, so no filter
   touches a ghost -- mirroring the dev gate's placement, with the same
   reasoning. The gate first keyed on the spawned-set test
   (is_ghost_quest_spawn); that test was deleted on 2026-11-03, evening,
   because the spawned set was empty for a whole raid and the gate refused
   nothing while the preview card counted every ghost (see the predicate's
   comment in eft_api.h).

2. "The counter fluctuates beyond reason" and "it says 30 but teleports items
   it should not". Two distinct defects: the preview counted items the press
   would refuse (no ghost gate in the preview), and the counts array was
   fill(0)'d and re-counted in place on the game thread while the render thread
   read it, so a reader mid-refresh saw zeros or a half-counted mix. The
   preview now counts into a local array and publishes the whole array under a
   mutex; the reader takes the same lock and sees only complete snapshots.
   thread_local was the wrong tool and was deliberately not used: writer and
   reader are DIFFERENT threads, so a thread_local copy would show the render
   thread its own never-updated zero forever.

Text checks run against COMMENT-STRIPPED source -- a checker that can pass on
a comment is not a checker -- and each check is negative-controlled by
mutating a copy into the shape the check exists to catch.
"""

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WORLD_CPP = ROOT / "TarkovAddons" / "module" / "impl" / "WorldModule.cpp"
EFT_H = ROOT / "TarkovAddons" / "module" / "eft_api.h"
WORLD_H = ROOT / "TarkovAddons" / "module" / "impl" / "WorldModule.h"

_BLOCK = re.compile(r"/\*.*?\*/", re.S)
_LINE = re.compile(r"//[^\n]*")

MATCHES_SIG = "bool WorldModule::loot_item_matches("
PREVIEW_SIG = "void WorldModule::refresh_loot_teleport_preview("
GETTER_SIG = "int WorldModule::get_loot_teleport_preview_count("

GHOST_GATE = "if (eft_api::is_unwanted_quest_item(template_id, item_obj))"
GHOST_GATE_OLD = "if (eft_api::is_ghost_quest_item(template_id))"
SPAWN_PRED_CALL = "is_ghost_quest_spawn"
GHOST_COUNT = "++loot_batch_ghost_refused_;"
FILTER0 = "if (loot_filter == 0) return true;"


def strip_comments(src):
    return _LINE.sub("", _BLOCK.sub("", src))


def function_body(src, signature):
    """The body of a function, brace-matched from its signature."""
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


# -- the ghost gate -------------------------------------------------------------

def press_refuses_ghosts_before_filter0(src):
    body = function_body(src, MATCHES_SIG)
    gate = body.find(GHOST_GATE)
    return (gate >= 0
            and body.find(FILTER0) > gate
            and GHOST_COUNT in body)


def preview_count_match_refuses_ghosts_before_counting(src):
    body = function_body(src, PREVIEW_SIG)
    count_match = function_body(body, "const auto count_match = [&](Il2CppObject* loot_obj")
    gate = count_match.find(GHOST_GATE + " return;")
    return gate >= 0 and count_match.find("++counts[0];") > gate


def preview_qil_loop_refuses_ghosts(src):
    body = function_body(src, PREVIEW_SIG)
    qil = body[body.find("quest_set->get_slots()"):]
    return GHOST_GATE + " continue;" in qil


# -- the snapshot publish ---------------------------------------------------------

def preview_publishes_only_through_locked_swap(src):
    body = function_body(src, PREVIEW_SIG)
    # The member is written in exactly one place -- the publish lambda -- and
    # the lambda holds the lock. Any other write (or an unlocked one) is the
    # torn-read shape this exists to prevent.
    writes = [m.start() for m in re.finditer(r"loot_teleport_preview_counts_\s*=", body)]
    if len(writes) != 1:
        return False
    publish = function_body(body, "auto publish = [&]()")
    return ("loot_teleport_preview_counts_ = counts;" in publish
            and "std::lock_guard<std::mutex> lock(loot_teleport_preview_mutex_);" in publish)


def getter_takes_the_lock(src):
    body = function_body(src, GETTER_SIG)
    return "std::lock_guard<std::mutex> lock(loot_teleport_preview_mutex_);" in body


def header_documents_why_not_thread_local(src):
    # The wrong fix must stay named as the wrong fix, or a later pass will
    # "helpfully" apply it and freeze the UI count at zero.
    return "NOT thread_local" in src and "never-updated zero" in src


class TestGhostGateAndSnapshotPublish(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.world = strip_comments(WORLD_CPP.read_text(encoding="utf-8-sig"))
        cls.eft = strip_comments(EFT_H.read_text(encoding="utf-8-sig"))
        cls.header = WORLD_H.read_text(encoding="utf-8-sig")

    def test_press_refuses_ghosts_before_the_filter0_short_circuit(self):
        self.assertTrue(
            press_refuses_ghosts_before_filter0(self.world),
            "loot_item_matches no longer refuses is_unwanted_quest_item before "
            "the filter-0 short-circuit. Without the ordering, 'Teleport All "
            "Loot' moves handed-over quest objectives again -- the gate must "
            "hold for EVERY filter, like the dev gate above it.")

        # NEGATIVE CONTROL: gate moved AFTER the filter-0 return -- filter 0
        # takes ghosts again, and the check must catch it.
        # AND: the BROAD predicate back at the gate is the 2026-11-03
        # "581 roubles piles refused" regression; the check must catch it too.
        #
        # The block is cut out of the body rather than spelled as a literal
        # anchor: other gates now sit between the ghost gate and the
        # short-circuit (the rigged-spawn gate, 2026-11-14), and a literal
        # "gate immediately followed by FILTER0" silently matched nothing --
        # the control passed on unmutated source. Hence the two premises below.
        body = function_body(self.world, MATCHES_SIG)
        gate_start = body.index(GHOST_GATE)
        gate_block = body[gate_start:body.index("}", body.index("{", gate_start)) + 1]
        moved = body.replace(gate_block, "", 1).replace(
            FILTER0, FILTER0 + "\n\t" + gate_block, 1)
        self.assertNotEqual(moved, body, "the negative control changed nothing")
        mutated = self.world.replace(body, moved, 1)
        self.assertNotEqual(mutated, self.world, "the negative control's anchor moved")
        self.assertFalse(press_refuses_ghosts_before_filter0(mutated))

    def test_press_counts_ghost_refusals(self):
        # A gate that answers before the predicate runs is invisible in the
        # report without its own counter -- the dev gate exists for exactly
        # this reason and the ghost gate reuses the reasoning.
        body = function_body(self.world, MATCHES_SIG)
        self.assertIn(GHOST_COUNT, body,
                      "the ghost gate no longer counts its refusals; "
                      "'the press matched nothing' and 'ghosts were refused' "
                      "become indistinguishable again")

    def test_preview_count_match_refuses_ghosts_before_counting(self):
        self.assertTrue(
            preview_count_match_refuses_ghosts_before_counting(self.world),
            "the preview counts an item the press will refuse. The card's number "
            "is a promise of what the button takes; a ghost counted here is a "
            "promise the button no longer keeps.")

        # NEGATIVE CONTROL: the gate deleted -- counting resumes ahead of the
        # refusal.
        anchor = GHOST_GATE + " return;"
        self.assertIn(anchor, self.world, "the negative control's anchor moved")
        mutated = self.world.replace(anchor, "", 1)
        self.assertFalse(preview_count_match_refuses_ghosts_before_counting(mutated))

    def test_preview_quest_list_loop_refuses_ghosts(self):
        self.assertTrue(
            preview_qil_loop_refuses_ghosts(self.world),
            "the QuestItemsList preview loop counts ghosts the quest press's "
            "loot_item_matches path refuses -- the filter-1 preview lies the "
            "same way the loose one did.")

    def test_preview_publishes_through_a_locked_single_swap(self):
        self.assertTrue(
            preview_publishes_only_through_locked_swap(self.world),
            "refresh_loot_teleport_preview writes loot_teleport_preview_counts_ "
            "somewhere other than one locked publish. fill(0)-then-count-in-place "
            "is the torn-read shape: the render thread saw zeros or a half-counted "
            "mix mid-refresh, which is the 'fluctuates beyond reason' report.")

        # NEGATIVE CONTROL: the lock dropped from the publish -- an unlocked
        # swap is no better than the fill(0) it replaced.
        anchor = "auto publish = [&]() {\n\t\tstd::lock_guard<std::mutex> lock(loot_teleport_preview_mutex_);"
        self.assertIn(anchor, self.world, "the negative control's anchor moved")
        mutated = self.world.replace(anchor, "auto publish = [&]() {", 1)
        self.assertFalse(preview_publishes_only_through_locked_swap(mutated))

    def test_the_gate_uses_the_narrow_predicate_not_the_broad_one(self):
        """is_ghost_quest_item's quest_targets fallback is GLOBAL (any quest in
        the pool targets money, bolts, hose), so at the teleporter gate it
        refuses ordinary loot -- 2026-11-03: 'Деньги' press, 'ghost-refused
        581 item(s)', moved 0. The gate must use is_unwanted_quest_item, which
        has no target-table fallback: it needs the item's own QuestItem
        designation."""
        matches = function_body(self.world, MATCHES_SIG)
        self.assertNotIn(GHOST_GATE_OLD, matches,
                         "the broad is_ghost_quest_item is back at the press gate -- "
                         "its global quest-target fallback refuses common loot "
                         "(money, bolts) once no STARTED quest needs it")
        count_match = function_body(
            function_body(self.world, PREVIEW_SIG),
            "const auto count_match = [&](Il2CppObject* loot_obj")
        self.assertNotIn(GHOST_GATE_OLD, count_match,
                         "the broad predicate is back in the preview count -- the "
                         "card would again promise 0 for ordinary categories")

    def test_the_gate_does_not_fall_back_to_the_empty_spawned_set(self):
        """g_spawned_quest_item_ids stayed empty for the whole 2026-11-03 raid
        (the log never printed a spawned-set line), so is_ghost_quest_spawn
        refused nothing while the preview card counted every ghost -- and the
        press would move them. The rule keys on the item's designation, not on
        a set the game may never populate."""
        self.assertNotIn(SPAWN_PRED_CALL, self.world,
                         "the gate is back on is_ghost_quest_spawn -- with an "
                         "empty spawned set it refuses nothing, so the preview "
                         "counts ghosts the press then teleports")

        # NEGATIVE CONTROL: the spawned-set gate put back.
        mutated = self.world.replace(
            GHOST_GATE, "if (eft_api::is_ghost_quest_spawn(template_id))", 1)
        self.assertNotEqual(mutated, self.world, "the negative control's anchor moved")
        self.assertIn(SPAWN_PRED_CALL, mutated)

    def test_getter_takes_the_same_lock(self):
        self.assertTrue(
            getter_takes_the_lock(self.world),
            "get_loot_teleport_preview_count reads the counts without the mutex. "
            "A lock on only one side of a hand-off is decoration.")

    def test_header_records_why_thread_local_is_wrong(self):
        self.assertTrue(
            header_documents_why_not_thread_local(self.header),
            "the header no longer records why the counter is NOT thread_local. "
            "Without the note, a later pass can 'fix' the sharing with thread_local "
            "and freeze every displayed count at zero -- writer and reader are "
            "different threads.")


if __name__ == "__main__":
    unittest.main()
