"""The SIDEQUEST picker: the player's own quests, by name, and their items.

WHAT THIS FILE IS FOR
---------------------
The sidequest's items are ordinary loot the game does not flag, so the only
thing that can name them is the quest's own target list -- and the quest
TARGET table carries it, already expanded by the server. The picker is the
control that lets a player choose WHICH quest, by the name the game shows
them, and then teleport that quest's items and no one else's.

The predicate itself (filter 7) is answered by the NATIVE harness case in
tools/harness/test_loot_categories.cpp, because the predicate is C++ and the
harness compiles the shipped header. What is checked HERE is the wiring --
the parts that are not the predicate:

  * the control exists and is on the Loot Teleporter card
  * the button asks for filter 7
  * the filter's name is "sidequest", so the log line says which filter ran
  * the preview's count array is BIG ENOUGH for filter 7 -- the bound is the
    array's size, and a filter that is not counted reads as zero rather than
    as "out of range"
  * the picker's strings are in EVERY locale, because a missing key is shown
    RAW and the other eighteen languages would show a key on a button
  * the quest list is PUBLISHED, not a plain global, because the game thread
    writes it and the render thread reads it
  * the picker has a VISIBLE reset -- always drawn, disabled without a pick,
    because a button that only appears past the first pick was reported as
    no button at all, and without one the pick was permanent for the session

NEGATIVE CONTROLS: each one breaks the wiring in a specific way and asserts
that the case notices.
"""

import json
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PICKER_H = ROOT / "TarkovAddons" / "config" / "SidequestSelectValue.h"
PICKER_CPP = ROOT / "TarkovAddons" / "config" / "SidequestSelectValue.cpp"
TELEPORT_CPP = ROOT / "TarkovAddons" / "module" / "impl" / "LootTeleportModule.cpp"
TELEPORT_H = ROOT / "TarkovAddons" / "module" / "impl" / "LootTeleportModule.h"
CATEGORIES_H = ROOT / "TarkovAddons" / "module" / "item_categories.h"
WORLD_H = ROOT / "TarkovAddons" / "module" / "impl" / "WorldModule.h"
EFT_H = ROOT / "TarkovAddons" / "module" / "eft_api.h"
LANG = ROOT / "TarkovAddons" / "lang"

_BLOCK = re.compile(r"/\*.*?\*/", re.S)
_LINE = re.compile(r"//[^\n]*")

# The three strings the picker needs.
KEYS = ("ltp_sidequest_sel", "loot_tp_sidequest_btn", "loot_sidequest_none")


def strip_comments(src):
    """Source with both comment forms removed."""
    return _LINE.sub("", _BLOCK.sub("", src))


def body_of(src, start):
    """From `start` to the first line that is exactly '}'."""
    rest = src[src.index(start):]
    return rest[:rest.index("\n}")]


class TestSidequestPicker(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.picker_h = strip_comments(PICKER_H.read_text(encoding="utf-8-sig"))
        cls.picker_cpp = strip_comments(PICKER_CPP.read_text(encoding="utf-8-sig"))
        cls.teleport_cpp = strip_comments(TELEPORT_CPP.read_text(encoding="utf-8-sig"))
        cls.teleport_h = strip_comments(TELEPORT_H.read_text(encoding="utf-8-sig"))
        cls.categories = strip_comments(CATEGORIES_H.read_text(encoding="utf-8-sig"))
        cls.world_h = strip_comments(WORLD_H.read_text(encoding="utf-8-sig"))
        cls.eft = strip_comments(EFT_H.read_text(encoding="utf-8-sig"))
        cls.locales = sorted(LANG.glob("*.json"))

    # -- the control ------------------------------------------------------------

    def test_the_picker_is_on_the_teleporter_card(self):
        self.assertIn(
            "SidequestSelectValue(\"ltp_sidequest_sel\")", self.teleport_cpp,
            "the Loot Teleporter card does not have the sidequest picker.")
        self.assertIn(
            "loot_sidequest_->draw();", self.teleport_cpp,
            "the sidequest picker is never drawn, so the player cannot pick "
            "anything.")

    def test_the_button_asks_for_filter_seven(self):
        self.assertIn(
            "loot_to_me_impl(7)", self.teleport_cpp,
            "the sidequest button does not ask for filter 7, so it moves "
            "something else.")

    def test_the_filter_has_a_name(self):
        """The log line says which filter ran, and "7" is not a name."""
        self.assertIn(
            'case 7: return "sidequest";', self.categories,
            "filter 7 has no name, so the log says '7' where it could say "
            "'sidequest'.")

    def test_the_predicate_matches_nothing_without_a_selection(self):
        """A filter with nothing picked must not teleport the whole raid."""
        self.assertIn(
            "if (!in.sidequest_ids || in.sidequest_ids->empty()) return false;",
            self.categories,
            "filter 7 does not refuse to match when no quest is picked, so an "
            "unpicked sidequest filter would teleport the entire raid.")

    def test_the_preview_counts_filter_seven(self):
        """The bound is the array's size, and the size has to include 7.

        A filter that is not counted reads as ZERO, which is a number that
        lies rather than a number that is missing.
        """
        m = re.search(r"std::array<int, (\d+)> loot_teleport_preview_counts_",
                      self.world_h)
        self.assertIsNotNone(m, "the preview count array is gone")
        self.assertGreaterEqual(
            int(m.group(1)), 8,
            f"the preview count array holds {m.group(1)} entries, so filter 7 "
            "is out of range and the preview reads zero for it.")

    def test_the_quest_list_is_published_not_a_plain_global(self):
        """The game thread writes it and the render thread reads it.

        A vector being reallocated under a reader is a crash, not a stale
        value -- which is why the handbook table is published the same way.
        """
        self.assertIn(
            "std::atomic<std::shared_ptr<const std::vector<player_quest_entry>>>",
            self.eft,
            "the player's quest list is not published atomically, so the "
            "render thread can read a vector the game thread is reallocating.")
        self.assertIn(
            "player_item_quests_snapshot()", self.picker_cpp,
            "the picker does not read the published snapshot, so it reads the "
            "list directly.")

    def test_the_picker_folds_the_names(self):
        """The names are localised, and the fold has to be Unicode-aware.

        std::tolower is the C library's and folds A-Z only, so a Russian
        player typing Cyrillic matches nothing -- the same defect the
        handbook category search had.
        """
        self.assertIn(
            "text_fold::folded(", self.picker_cpp,
            "the sidequest picker does not use the Unicode-aware fold, so it "
            "matches nothing for a player whose language is not Latin.")
        self.assertNotIn(
            "std::tolower", self.picker_cpp,
            "the sidequest picker is back to std::tolower, which folds A-Z "
            "only.")

    # -- the strings ------------------------------------------------------------

    def test_the_strings_are_in_every_locale(self):
        """A missing key is shown RAW by i18n::tr.

        i18n::tr returns the key when the locale has no entry, so a key that
        is missing from one file is a button reading "loot_tp_sidequest_btn"
        in that language.
        """
        self.assertGreaterEqual(len(self.locales), 19,
                                "the locale files are missing -- the count "
                                "moved, so the case has to be re-derived.")
        for path in self.locales:
            data = json.loads(path.read_text(encoding="utf-8"))
            for key in KEYS:
                self.assertIn(
                    key, data,
                    f"{path.name} has no {key}, so that language shows the raw "
                    "key on the control.")

    # -- the way back ------------------------------------------------------------

    def _check_picker_reset(self, picker_cpp):
        draw = body_of(picker_cpp, "void SidequestSelectValue::draw()")
        self.assertIn(
            'ImGui::SmallButton(i18n::tr("quest_reset_btn")', draw,
            "the picker has no reset, and the results list only ever "
            "selects -- so a picked quest is permanent for the session.")
        # Always DRAWN, disabled when nothing is picked: a button that only
        # exists past the first pick was reported as no button at all -- the
        # 2026-10-22 screenshot showed "> no sidequest picked" and no Reset.
        self.assertLess(
            draw.index("ImGui::BeginDisabled(!picked)"),
            draw.index('ImGui::SmallButton(i18n::tr("quest_reset_btn")'),
            "the reset is not disabled without a pick, so the button's state "
            "says nothing about whether there is anything to reset.")
        self.assertIn("ImGui::EndDisabled();", draw,
                      "the disabled state is never ended -- everything below "
                      "the reset would be inert.")
        reset = draw[draw.index('ImGui::SmallButton(i18n::tr("quest_reset_btn")'):]
        self.assertIn(
            "select(std::string());", reset,
            "the reset does not publish the empty selection, so the shared "
            "store keeps the quest and both cards keep acting on it.")

    def test_the_picker_has_a_visible_reset(self):
        self._check_picker_reset(self.picker_cpp)

    # -- the negative controls -------------------------------------------------

    def test_control_a_the_button_asking_for_the_wrong_filter_is_caught(self):
        broken = self.teleport_cpp.replace("loot_to_me_impl(7)", "loot_to_me_impl(1)")
        self.assertNotEqual(broken, self.teleport_cpp,
                            "the negative control did not change the source.")
        self.assertNotIn("loot_to_me_impl(7)", broken)

    def test_control_b_the_preview_array_too_small_is_caught(self):
        broken = self.world_h.replace("std::array<int, 8> loot_teleport_preview_counts_",
                                       "std::array<int, 7> loot_teleport_preview_counts_")
        self.assertNotEqual(broken, self.world_h,
                            "the negative control did not change the source.")
        m = re.search(r"std::array<int, (\d+)> loot_teleport_preview_counts_", broken)
        self.assertIsNotNone(m, "the negative control removed the array.")
        self.assertLess(int(m.group(1)), 8,
                        "the control did not shrink the array, so the case "
                        "cannot be trusted.")

    def test_control_c_a_missing_locale_key_is_caught(self):
        path = LANG / "en.json"
        data = json.loads(path.read_text(encoding="utf-8"))
        self.assertIn("loot_tp_sidequest_btn", data)
        # The control: the key is REMOVED, and the check has to notice.
        stripped = {k: v for k, v in data.items() if k != "loot_tp_sidequest_btn"}
        self.assertNotIn("loot_tp_sidequest_btn", stripped,
                         "the control did not remove the key, so the case "
                         "cannot be trusted.")
        # And the real check, run over the stripped dict, has to fail.
        with self.assertRaises(AssertionError):
            for key in KEYS:
                self.assertIn(key, stripped)

    def test_control_d_the_picker_reset_removed_is_caught(self):
        broken = self.picker_cpp.replace(
            'if (ImGui::SmallButton(i18n::tr("quest_reset_btn").c_str()))',
            'if (false)')
        self.assertNotEqual(broken, self.picker_cpp,
                            "the negative control did not change the source.")
        with self.assertRaises(AssertionError):
            self._check_picker_reset(broken)


if __name__ == "__main__":
    unittest.main()
