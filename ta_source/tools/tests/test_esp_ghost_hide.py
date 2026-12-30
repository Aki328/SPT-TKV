"""ESP ghost handling: quest items no started quest wants are HIDDEN again.

2026-11-03, end of day. The demote-to-ordinary-colour pass shipped for one
session and the player's screenshot showed why it was wrong: quest documents
(Папка, Посылка, Письмо, Отчёт, Флешка УЗ ...) covered the ground in the QUEST
colour. Those are the leftovers of FINISHED or awaiting-turn-in quests; the
game keeps the loot objects in the world and does not render them, so every
label pointed at nothing grabbable.

The signal the demotion used cannot see them. `is_ghost_quest_spawn` requires
a hit in `g_spawned_quest_item_ids`, and the raid log for that very session
(2026-11-03 21:29-21:41, 22 started quests) never printed a spawned-set line
at all -- the set stayed empty, so the predicate was false for every ground
item. The items are quest-DESIGNATED by the template flag, which is static:
`is_quest_required_item` answers true for them forever.

So the rule pinned here is `eft_api::is_unwanted_quest_item`: quest-designated
(instance get_QuestItem or the template flag) AND not named by any started
quest (`is_active_quest_item_id`, which carries the condition walk plus the
started-quest target table, completed objectives skipped). Money, bolts and
hose carry no QuestItem flag, so the rule has no opinion on them -- the
2026-11-03 "Деньги" 581-pile incident belonged to the deleted global
`quest_targets` fallback, which must not come back.

All four ESP paths must hide: the two container/corpse row predicates, the
cache fill that dominates those rows, and the ground-label scan.
Text checks run against COMMENT-STRIPPED source -- a checker that can pass on a
comment is not a checker -- and each one is negative-controlled by mutating a
copy into the shape the check exists to catch.
"""

import unittest
from pathlib import Path

try:
    from tools.tests.test_loot_teleport_ghost_gate import function_body, strip_comments
except ImportError:  # pytest may put tools/tests on sys.path instead
    from test_loot_teleport_ghost_gate import function_body, strip_comments

ROOT = Path(__file__).resolve().parents[2]
ESP_CPP = ROOT / "TarkovAddons" / "module" / "impl" / "EspModule.cpp"
EFT_H = ROOT / "TarkovAddons" / "module" / "eft_api.h"

CONTAINER_SHOW_SIG = "bool EspModule::should_show_container_item("
CORPSE_SHOW_SIG = "bool EspModule::should_show_corpse_item("
CONTAINER_CACHE_SIG = "void EspModule::fill_item_cache_entries("
GROUND_SCAN_SIG = "void EspModule::gameworld_update("
PRED_SIG = "inline bool is_unwanted_quest_item("
BROAD_PRED_DEF = "inline bool is_ghost_quest_item("
SPAWN_PRED_CALL = "eft_api::is_ghost_quest_spawn("
DEMOTION_CLAUSE = "&& !eft_api::is_ghost_quest_spawn("


def guard_returns(src, signature, call, action):
    """True when the function guards on `call` and takes `action` on a hit."""
    body = function_body(src, signature)
    i = body.find(call)
    if i < 0:
        return False
    return action in body[i:body.find(";", i)]


def container_row_hides_ghosts(src):
    return guard_returns(src, CONTAINER_SHOW_SIG,
                         "eft_api::is_unwanted_quest_item(item.template_id)",
                         "return false")


def corpse_row_hides_ghosts(src):
    return guard_returns(src, CORPSE_SHOW_SIG,
                         "eft_api::is_unwanted_quest_item(item.template_id)",
                         "return false")


def cache_fill_drops_ghosts(src):
    return guard_returns(src, CONTAINER_CACHE_SIG,
                         "eft_api::is_unwanted_quest_item(template_id, item_obj)",
                         "return true")


def ground_scan_skips_ghosts(src):
    return guard_returns(src, GROUND_SCAN_SIG,
                         "eft_api::is_unwanted_quest_item(item_template_id, item_obj)",
                         "continue")


def predicate_uses_started_quest_set(src):
    body = function_body(src, PRED_SIG)
    return ("is_active_quest_item_id(template_id)" in body
            and "try_get_item_is_quest(item_obj)" in body
            and "game_items::is_quest_item_id(template_id)" in body)


def predicate_avoids_the_global_target_table(src):
    return "quest_targets" not in function_body(src, PRED_SIG)


def esp_has_no_demotion_left(src):
    return DEMOTION_CLAUSE not in src and SPAWN_PRED_CALL not in src


def broad_predicate_defined(src):
    return BROAD_PRED_DEF in src


class TestEspGhostHide(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.esp = strip_comments(ESP_CPP.read_text(encoding="utf-8-sig"))
        cls.eft = strip_comments(EFT_H.read_text(encoding="utf-8-sig"))

    def test_predicate_asks_the_started_quest_set_not_the_static_flag_alone(self):
        self.assertTrue(
            predicate_uses_started_quest_set(self.eft),
            "is_unwanted_quest_item no longer subtracts the started-quest set. "
            "is_quest_required_item's static fallbacks answer true for every "
            "quest-only template forever -- that is what kept the finished-quest "
            "leftovers pink on 2026-11-03.")

        # NEGATIVE CONTROL: the 2026-11-03 bug -- ask is_quest_required_item,
        # whose flag fallback cannot see a ghost.
        mutated = self.eft.replace(
            "if (is_active_quest_item_id(template_id)) return false;",
            "if (is_quest_required_item(template_id, nullptr)) return false;", 1)
        self.assertNotEqual(mutated, self.eft, "the negative control's anchor moved")
        self.assertFalse(predicate_uses_started_quest_set(mutated))

    def test_predicate_does_not_consult_the_global_target_table(self):
        self.assertTrue(
            predicate_avoids_the_global_target_table(self.eft),
            "the quest_targets fallback is back in the ESP ghost rule -- that "
            "table is global, so money/bolts/hose read as ghosts whenever no "
            "started quest needs them (2026-11-03: 581 piles refused).")

        # NEGATIVE CONTROL: the fallback resurrected.
        body = function_body(self.eft, PRED_SIG)
        mutated = self.eft.replace(
            body, body.replace("return try_get_item_is_quest(item_obj)",
                               "if (quest_targets::kItemCount > 0) return true;\n"
                               "        return try_get_item_is_quest(item_obj)"), 1)
        self.assertNotEqual(mutated, self.eft, "the negative control's anchor moved")
        self.assertFalse(predicate_avoids_the_global_target_table(mutated))

    def test_container_and_corpse_rows_hide_ghosts(self):
        for helper, check, sig in (
                ("container", container_row_hides_ghosts, CONTAINER_SHOW_SIG),
                ("corpse", corpse_row_hides_ghosts, CORPSE_SHOW_SIG)):
            with self.subTest(path=helper):
                self.assertTrue(
                    check(self.esp),
                    f"{sig} no longer hides is_unwanted_quest_item rows. "
                    "A ghost row marks loot the game does not render.")

                # NEGATIVE CONTROL: the guard deleted from the function body.
                body = function_body(self.esp, sig)
                guard = body[body.find("if (eft_api::is_unwanted_quest_item"):]
                guard = guard[:guard.find(";") + 1]
                mutated = self.esp.replace(body, body.replace(guard, "", 1), 1)
                self.assertNotEqual(mutated, self.esp, "the negative control's anchor moved")
                self.assertFalse(check(mutated))

    def test_cache_fill_drops_ghost_rows(self):
        self.assertTrue(
            cache_fill_drops_ghosts(self.esp),
            "fill_item_cache_entries no longer drops is_unwanted_quest_item "
            "rows -- this is the site that actually dominates the container "
            "and corpse lists, so the show-time guards would be decoration.")

        # NEGATIVE CONTROL: the drop removed.
        anchor = ("if (eft_api::is_unwanted_quest_item(template_id, item_obj))\n"
                  "            return true;")
        self.assertIn(anchor, self.esp, "the negative control's anchor moved")
        mutated = self.esp.replace(anchor, "", 1)
        self.assertFalse(cache_fill_drops_ghosts(mutated))

    def test_ground_labels_hide_ghosts(self):
        self.assertTrue(
            ground_scan_skips_ghosts(self.esp),
            "the ground loot scan no longer skips is_unwanted_quest_item "
            "items. The 2026-11-03 screenshot -- quest documents in the quest "
            "colour over empty ground -- is exactly this guard missing.")

        # NEGATIVE CONTROL: the skip removed.
        anchor = ("if (eft_api::is_unwanted_quest_item(item_template_id, item_obj))\n"
                  "                        continue;")
        self.assertIn(anchor, self.esp, "the negative control's anchor moved")
        mutated = self.esp.replace(anchor, "", 1)
        self.assertFalse(ground_scan_skips_ghosts(mutated))

    def test_the_demotion_is_gone(self):
        self.assertTrue(
            esp_has_no_demotion_left(self.esp),
            "a ghost spawn DEMOTION is back in EspModule. The demotion relied "
            "on g_spawned_quest_item_ids, which was empty for the whole "
            "2026-11-03 raid, so it never fired and the ghosts stayed pink.")

        # NEGATIVE CONTROL: the demotion clause put back on the ground scan.
        anchor = ("const bool item_is_quest =\n"
                  "                        eft_api::is_quest_required_item(item_template_id, item_obj);")
        self.assertIn(anchor, self.esp, "the negative control's anchor moved")
        mutated = self.esp.replace(
            anchor,
            anchor.replace(";", "\n                        " + DEMOTION_CLAUSE
                           + "item_template_id);"), 1)
        self.assertFalse(esp_has_no_demotion_left(mutated))

    def test_the_broad_predicate_stays_deleted(self):
        self.assertFalse(
            broad_predicate_defined(self.eft),
            "is_ghost_quest_item is back in eft_api.h -- its quest_targets "
            "fallback is global, the exact predicate deleted on 2026-11-03 "
            "after the 'Деньги' press refused 581 piles")

        # NEGATIVE CONTROL: the definition resurrected.
        mutated = (self.eft + "\ninline bool is_ghost_quest_item("
                   "const std::string& template_id) { return false; }\n")
        self.assertTrue(broad_predicate_defined(mutated))


if __name__ == "__main__":
    unittest.main()
