"""What the hideout card prints for a requirement that is NOT an item.

The complaint this file exists for
------------------------------
The hideout card's requirement list printed, for the gates that are not
items:

    Area
    -1 / 0
    Skill
    -1 / 0

"Area" and "Skill" are CLASS NAMES -- the card took the requirement's class
name, stripped the "Requirement" suffix, and printed what was left. The
"-1 / 0" is the have/need pair's "not evaluated" sentinel, printed where no
quantity had ever been asked for: a gate is not an item, so it has no count.

So the row said nothing at all, and there were three of them on one card.

The fix
-------
`TarkovAddons/module/hideout_gate_label.h` holds the DECISION -- which gate
can be named, and what it says -- with no dependencies at all (no IL2CPP, no
Windows headers, no project headers). `production_panel_probe.h` reads the
requirement's fields and the two lookups that need the game's tables, and
asks the header. `HideoutModule.cpp` skips a requirement with an empty label
and skips the count for a gate.

WHY IT IS COMPILED AND NOT READ AS TEXT. A text check on the header would be
able to pass against a comment that says the right thing, and this repo's own
rule is that "a checker that can pass on a comment is not a checker". So the
SHIPPED header is compiled, and the cases below are answered by the shipped
code.

NEGATIVE CONTROLS, and they are the interesting part. Each one breaks the
shipped decision in a specific way and asserts that the case notices:

  A. the Mongo-id guard removed from the skill case
     -> an id is printed as if it were a name.
  B. the quest case no longer dropped
     -> a quest id comes back as a row.
  C. the card's empty-label skip removed
     -> the card prints a row for a gate it could not name.
  D. the card's no-count-for-a-gate skip removed
     -> the "-1 / 0" comes back.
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
GATE_H = ROOT / "TarkovAddons" / "module" / "hideout_gate_label.h"
PROBE_H = ROOT / "TarkovAddons" / "module" / "production_panel_probe.h"
CARD_CPP = ROOT / "TarkovAddons" / "module" / "impl" / "HideoutModule.cpp"
TIMEOUT_S = 120

_BLOCK = re.compile(r"/\*.*?\*/", re.S)
_LINE = re.compile(r"//[^\n]*")

# A quest id in the game's data: MongoDB's ObjectId is 12 bytes, so 24 hex
# characters. The same shape as an item template id.
QUEST_ID = "5a0327ba86f77456b9154236"


def strip_comments(src):
    """Source with both comment forms removed."""
    return _LINE.sub("", _BLOCK.sub("", src))


# The shipped header, compiled, plus a driver that asks the questions.
#
# The header is included AS IT IS -- the whole point is that the decision
# under test is the shipped one, not a copy of it.
DRIVER = r"""
#include "hideout_gate_label.h"
#include <cstdio>
#include <string>

static void print(const char* key, const std::string& value) {
    std::printf("%s : %s\n", key, value.empty() ? "<empty>" : value.c_str());
}

int main() {
    // -- the kind of each requirement class ------------------------------------
    std::printf("kind_area           : %d\n",
        static_cast<int>(hideout_gate::kind_of("AreaRequirement")));
    std::printf("kind_skill          : %d\n",
        static_cast<int>(hideout_gate::kind_of("SkillRequirement")));
    std::printf("kind_resource       : %d\n",
        static_cast<int>(hideout_gate::kind_of("ResourceRequirement")));
    std::printf("kind_tool           : %d\n",
        static_cast<int>(hideout_gate::kind_of("ToolRequirement")));
    std::printf("kind_trader         : %d\n",
        static_cast<int>(hideout_gate::kind_of("TraderUnlockRequirement")));
    std::printf("kind_trader_loyalty : %d\n",
        static_cast<int>(hideout_gate::kind_of("TraderLoyaltyRequirement")));
    std::printf("kind_quest          : %d\n",
        static_cast<int>(hideout_gate::kind_of("QuestRequirement")));
    std::printf("kind_other          : %d\n",
        static_cast<int>(hideout_gate::kind_of("HealthRequirement")));

    // -- an AREA says WHICH area ----------------------------------------------
    {
        hideout_gate::input in;
        in.gate = hideout_gate::kind::area;
        in.area_name = "Bitcoin";
        in.level = 2;
        print("area_named", hideout_gate::label_of(in));
    }
    {
        // The game's LocalizeAreaName could not be reached: no name, no row.
        hideout_gate::input in;
        in.gate = hideout_gate::kind::area;
        in.level = 2;
        print("area_unnamed", hideout_gate::label_of(in));
    }

    // -- a SKILL says WHICH skill ---------------------------------------------
    {
        hideout_gate::input in;
        in.gate = hideout_gate::kind::skill;
        in.raw_name = "5d5b1a1a2f0f4a3b2c1d0e9f";
        in.localized = "Medic";
        in.level = 3;
        print("skill_localized", hideout_gate::label_of(in));
    }
    {
        // No locale entry: the raw name is still a skill, and still a name.
        hideout_gate::input in;
        in.gate = hideout_gate::kind::skill;
        in.raw_name = "FieldMedicine";
        in.level = 1;
        print("skill_raw_fallback", hideout_gate::label_of(in));
    }
    {
        // The raw name IS an id, and an id is not a name.
        hideout_gate::input in;
        in.gate = hideout_gate::kind::skill;
        in.raw_name = "5a0327ba86f77456b9154236";
        in.level = 1;
        print("skill_mongo_id", hideout_gate::label_of(in));
    }
    {
        hideout_gate::input in;
        in.gate = hideout_gate::kind::skill;
        in.level = 1;
        print("skill_empty", hideout_gate::label_of(in));
    }

    // -- a RESOURCE says WHICH item -------------------------------------------
    {
        hideout_gate::input in;
        in.gate = hideout_gate::kind::resource;
        in.item_name = "Fuel";
        in.amount = 10;
        print("resource_named", hideout_gate::label_of(in));
    }
    {
        hideout_gate::input in;
        in.gate = hideout_gate::kind::resource;
        in.amount = 10;
        print("resource_unnamed", hideout_gate::label_of(in));
    }

    // -- a TOOL is an item, and is named like one ------------------------------
    {
        hideout_gate::input in;
        in.gate = hideout_gate::kind::tool;
        in.item_name = "Screwdriver";
        in.amount = 1;
        print("tool_named", hideout_gate::label_of(in));
    }
    {
        hideout_gate::input in;
        in.gate = hideout_gate::kind::tool;
        in.amount = 1;
        print("tool_unnamed", hideout_gate::label_of(in));
    }

    // -- a TRADER says WHICH trader -------------------------------------------
    {
        hideout_gate::input in;
        in.gate = hideout_gate::kind::trader;
        in.raw_name = "Prapor";
        print("trader", hideout_gate::label_of(in));
    }
    {
        hideout_gate::input in;
        in.gate = hideout_gate::kind::trader_loyalty;
        in.raw_name = "Prapor";
        in.loyalty = 2;
        print("trader_loyalty", hideout_gate::label_of(in));
    }
    {
        hideout_gate::input in;
        in.gate = hideout_gate::kind::trader;
        in.raw_name = "5a0327ba86f77456b9154236";
        print("trader_mongo_id", hideout_gate::label_of(in));
    }

    // -- a QUEST is left out ---------------------------------------------------
    {
        hideout_gate::input in;
        in.gate = hideout_gate::kind::quest;
        in.raw_name = "5a0327ba86f77456b9154236";
        print("quest", hideout_gate::label_of(in));
    }

    // -- anything this mod has not been taught about --------------------------
    {
        hideout_gate::input in;
        in.gate = hideout_gate::kind::other;
        in.raw_name = "Prapor";
        print("unknown", hideout_gate::label_of(in));
    }
    return 0;
}
"""


def build_driver(header_text, label="shipped"):
    """Compile the header plus the driver and return the parsed output."""
    with tempfile.TemporaryDirectory() as tmp:
        tmp_path = Path(tmp)
        (tmp_path / "hideout_gate_label.h").write_text(
            header_text, encoding="utf-8")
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
                f"[{label}] the gate-label harness did not build:\n"
                f"{build.stdout}\n{build.stderr}")
        run = subprocess.run([str(exe)], capture_output=True, text=True,
                             timeout=TIMEOUT_S)
        vals = {}
        for line in run.stdout.splitlines():
            if ":" in line:
                k, v = line.split(":", 1)
                vals[k.strip()] = v.strip()
        return vals, run.returncode


# ---------------------------------------------------------------------------
# The card's own rules, as assertions over the SHIPPED card source.
#
# They are text checks, so they are run against COMMENT-STRIPPED source: a
# checker that can pass on a comment is not a checker. The behaviour they
# describe lives in the compiled header above; these two are about the card's
# DRAW, which is not in the header.
# ---------------------------------------------------------------------------

def card_skips_unnamed_gates(card_body):
    """The card must not print a requirement it could not name."""
    assert "if (req.label.empty()) continue;" in card_body, (
        "the card no longer skips a requirement with an empty label, so a gate "
        "this mod cannot name is printed as an empty row."
    )


def card_gives_a_gate_no_count(card_body):
    """A gate is not a quantity, so it must not carry the item's have/need."""
    assert "if (!req.is_item) continue;" in card_body, (
        "the card prints a have/need count for a gate again, so the '-1 / 0' "
        "comes back next to the gate's name."
    )


class TestGateLabel(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.shipped = GATE_H.read_text(encoding="utf-8-sig")
        cls.probe = strip_comments(
            PROBE_H.read_text(encoding="utf-8-sig"))
        cls.card = strip_comments(
            CARD_CPP.read_text(encoding="utf-8-sig"))

    def _run(self, header_text, label="shipped"):
        vals, code = build_driver(header_text, label)
        for k, v in sorted(vals.items()):
            print(f"    {k} = {v}")
        self.assertEqual(code, 0, f"the harness did not run cleanly:\n{vals}")
        return vals

    # -- the shipped behaviour -------------------------------------------------

    def test_an_area_says_which_area(self):
        v = self._run(self.shipped)
        self.assertEqual(
            v["area_named"], "Bitcoin, level 2",
            "an area gate did not say which area. 'Area' is a CLASS NAME, and "
            "a row carrying one says nothing.")
        self.assertEqual(
            v["area_unnamed"], "<empty>",
            "an area gate with no resolvable name printed a row. It should "
            "leave no row behind rather than a row that says nothing.")

    def test_a_skill_says_which_skill(self):
        v = self._run(self.shipped)
        self.assertEqual(
            v["skill_localized"], "Medic, level 3",
            "a skill gate did not say which skill. 'Skill' is a CLASS NAME.")
        self.assertEqual(
            v["skill_raw_fallback"], "FieldMedicine, level 1",
            "a skill gate with no locale entry fell back to nothing. The raw "
            "name IS a skill identifier, so it is better than the class name.")
        self.assertEqual(
            v["skill_empty"], "<empty>",
            "a skill gate with no name at all printed a row.")

    def test_a_resource_says_which_item(self):
        v = self._run(self.shipped)
        self.assertEqual(
            v["resource_named"], "Fuel x10",
            "a resource gate did not say which item, or not how many.")
        self.assertEqual(
            v["resource_unnamed"], "<empty>",
            "a resource gate whose item cannot be named printed a row.")

    def test_a_tool_says_which_item(self):
        """A TOOL is an ItemRequirement subclass, so it can be named like one."""
        v = self._run(self.shipped)
        self.assertEqual(
            v["tool_named"], "Screwdriver x1",
            "a tool gate did not say which item, or not how many. A tool used "
            "to print the word 'Tool', which is a class name.")
        self.assertEqual(
            v["tool_unnamed"], "<empty>",
            "a tool gate whose item cannot be named printed a row.")

    def test_a_trader_says_which_trader(self):
        v = self._run(self.shipped)
        self.assertEqual(
            v["trader"], "Prapor",
            "a trader gate did not say which trader.")
        self.assertEqual(
            v["trader_loyalty"], "Prapor, loyalty 2",
            "a trader-loyalty gate did not say which trader, or at what "
            "loyalty.")

    def test_an_id_is_not_a_name(self):
        """The rule that keeps an unresolvable id off the card."""
        v = self._run(self.shipped)
        self.assertEqual(
            v["skill_mongo_id"], "<empty>",
            f"a skill gate whose name is an id ({QUEST_ID}) printed that id. "
            "An id is not a name: it asks the player to recognise 24 hex "
            "characters, which is nothing with the look of an answer.")
        self.assertEqual(
            v["trader_mongo_id"], "<empty>",
            "a trader gate whose id is an id printed that id.")

    def test_a_quest_and_an_unknown_gate_leave_no_row(self):
        v = self._run(self.shipped)
        self.assertEqual(
            v["quest"], "<empty>",
            "a quest gate printed a row. Its QuestId is a Mongo id and this "
            "mod does not resolve quest ids here, so the row has to go.")
        self.assertEqual(
            v["unknown"], "<empty>",
            "a gate this mod has not been taught about printed a row. A gate "
            "whose name is unreachable must leave nothing behind.")

    def test_the_class_names_map_to_the_right_gates(self):
        v = self._run(self.shipped)
        self.assertEqual(
            (v["kind_area"], v["kind_skill"], v["kind_resource"],
             v["kind_tool"]),
            ("0", "1", "2", "3"),
            "the requirement classes stopped mapping to their gates, so a "
            "gate is read as an unknown one and dropped.")
        self.assertEqual(
            (v["kind_trader"], v["kind_trader_loyalty"], v["kind_quest"],
             v["kind_other"]),
            ("4", "5", "6", "7"),
            "the trader, quest and unknown gates stopped mapping apart. The "
            "two trader classes differ in what they ask for, and the quest "
            "class is the one that must be dropped.")

    # -- the wiring ------------------------------------------------------------

    def test_the_reader_asks_the_shipped_decision(self):
        """The reader must ASK the header, not re-implement it."""
        self.assertIn(
            "hideout_gate::label_of(", self.probe,
            "the requirement reader does not call the shipped decision, so "
            "the header and the caller can disagree.")
        self.assertIn(
            "hideout_gate::kind_of(", self.probe,
            "the requirement reader does not use the shipped mapping from a "
            "class name to a gate.")
        # The old behaviour must be gone: the class name is not a label.
        self.assertNotIn(
            "out.label = cls;", self.probe,
            "the requirement reader is back to labelling a gate with its "
            "CLASS NAME, which is what printed 'Area' and 'Skill'.")

    def test_the_card_skips_what_it_cannot_name(self):
        card_skips_unnamed_gates(self.card)
        card_gives_a_gate_no_count(self.card)

    # -- the negative controls -------------------------------------------------

    def test_control_a_removing_the_id_guard_is_caught(self):
        """The Mongo-id guard removed from the skill case.

        This is what puts an id back on the card: the skill's raw name IS an
        id, and without the guard the card prints it.
        """
        broken = self.shipped.replace(
            "\t\tif (in.raw_name.empty() || is_mongo_id(in.raw_name)) return {};\n"
            "\t\treturn in.raw_name + \", level \" + std::to_string(in.level);",
            "\t\tif (in.raw_name.empty()) return {};\n"
            "\t\treturn in.raw_name + \", level \" + std::to_string(in.level);")
        self.assertNotEqual(
            broken, self.shipped,
            "the negative control did not change the header, so it would "
            "prove nothing.")
        v = self._run(broken, "control-a")
        self.assertNotEqual(
            v["skill_mongo_id"], "<empty>",
            "the control did not reproduce the id-on-the-card defect, so the "
            "positive test cannot be trusted to catch it.")

    def test_control_b_the_quest_case_coming_back_is_caught(self):
        """The quest gate no longer dropped.

        A quest's QuestId is a Mongo id. The drop is what keeps a 24-character
        hex string off the card.
        """
        broken = self.shipped.replace(
            "\tcase kind::quest:\n\tcase kind::other:\n\tdefault:\n\t\treturn {};",
            "\tcase kind::quest: {\n"
            "\t\tif (in.raw_name.empty()) return {};\n"
            "\t\tconst std::string& name = in.localized.empty() ? in.raw_name : in.localized;\n"
            "\t\treturn name;\n"
            "\t}\n"
            "\tcase kind::other:\n\tdefault:\n\t\treturn {};")
        self.assertNotEqual(broken, self.shipped,
                            "the negative control did not change the header.")
        v = self._run(broken, "control-b")
        self.assertNotEqual(
            v["quest"], "<empty>",
            "the control did not bring the quest row back, so the positive "
            "test cannot be trusted to catch it.")

    def test_control_c_the_card_printing_an_unnamed_gate_is_caught(self):
        """The card's empty-label skip removed."""
        broken = self.card.replace("if (req.label.empty()) continue;", "")
        self.assertNotEqual(
            broken, self.card,
            "the negative control did not change the card.")
        with self.assertRaises(AssertionError):
            card_skips_unnamed_gates(broken)

    def test_control_d_the_card_counting_a_gate_is_caught(self):
        """The card's no-count-for-a-gate skip removed -- the '-1 / 0' back."""
        broken = self.card.replace("if (!req.is_item) continue;", "")
        self.assertNotEqual(
            broken, self.card,
            "the negative control did not change the card.")
        with self.assertRaises(AssertionError):
            card_gives_a_gate_no_count(broken)


if __name__ == "__main__":
    unittest.main()
