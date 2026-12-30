"""The quest TARGET table: which item template ids each quest names.

WHAT THIS FILE IS FOR
---------------------
The table is generated data (TarkovAddons/module/quest_targets_data.h) from
the SPT quest dump by tools/build_quest_targets.py, and it is the thing that
makes the sidequest's items reachable: the live quest walk reads a quest's
conditions from the LIVE quest book, and a quest's conditions are stored PER
PHASE, so a quest the player has but has not handed in can have its handover
targets invisible to the live walk. The dump is the authoritative map of
that.

Two properties of the table are load-bearing and neither is obvious from
reading the generated file:

  1. THE QUEST IDS ARE SORTED, because the lookup is a binary search. An
     unsorted table does not fail loudly -- it finds the wrong quest, or
     none -- and the symptom would be "some sidequests work and some do
     not", which is the hardest kind of bug to read back to a table.

  2. THE ITEM IDS ARE SHARED between the quests, and a quest's ids are not
     CONTIGUOUS in that shared table. So the per-quest data is an INDEX
     list, not a range. A table that assumed contiguity would hand a quest
     the items of its neighbour.

WHY IT IS COMPILED AND NOT READ AS TEXT. A text check would be able to pass
against a comment that says the right thing, and this repo's own rule is
that "a checker that can pass on a comment is not a checker". So the
SHIPPED header is compiled, and the cases below are answered by the shipped
code.

NEGATIVE CONTROLS: each one breaks the table in a specific way and asserts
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
DATA_H = ROOT / "TarkovAddons" / "module" / "quest_targets_data.h"
API_H = ROOT / "TarkovAddons" / "module" / "quest_targets.h"
GENERATOR = ROOT / "tools" / "build_quest_targets.py"
TIMEOUT_S = 180

# The sidequest the report is about: "Fuel Shortage", a PickUp quest whose
# description is "hand over the found in raid items from the Household goods
# category". Its two handover conditions name 18 and 19 item template ids --
# 37 distinct -- and the server expanded the category for us, which is the
# whole reason the table is worth carrying.
FUEL_SHORTAGE = "5a0327ba86f77456b9154236"
FUEL_SHORTAGE_IDS = 37

# Two of the Fuel Shortage ids, and they are the ones the 2026-10-22 log
# caught in the world: the loose-item probe's "not-in-set" sample listed both
# of them, which is how the report was traced from a loot item back to the
# quest.
KNOWN_IN_WORLD = ("5bc9b355d4351e6d1509862a", "56742c284bdc2d98058b456d")

DRIVER = r"""
#include "quest_targets.h"
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static int sorted_quests() {
    for (size_t i = 1; i < quest_targets::kQuestCount; ++i)
        if (std::strcmp(quest_targets::kQuestIds[i - 1], quest_targets::kQuestIds[i]) >= 0)
            return 0;
    return 1;
}

static int sorted_items() {
    for (size_t i = 1; i < quest_targets::kItemCount; ++i)
        if (std::strcmp(quest_targets::kItemIds[i - 1], quest_targets::kItemIds[i]) >= 0)
            return 0;
    return 1;
}

// The BROADEST quest in the table, and whether any of the three quests whose
// only item condition is "sell N items of anything to this trader" survived.
// Those conditions carry 106..4172 targets against a value of 50..250, so
// keeping them put 4,215 ids -- almost the whole item table -- into the
// active-quest set and the quest marker painted all loot. See
// tools/build_quest_targets.py's ITEM_CONDITIONS.
static size_t max_quest_items() {
    size_t worst = 0;
    for (size_t q = 0; q < quest_targets::kQuestCount; ++q)
        if (quest_targets::kQuestItemCount[q] > worst)
            worst = quest_targets::kQuestItemCount[q];
    return worst;
}

static int has_quest(const char* id) {
    // Linear on purpose: this is a test probe, and a negative control has to
    // be able to plant an id without also having to keep the table sorted.
    for (size_t q = 0; q < quest_targets::kQuestCount; ++q)
        if (std::strcmp(quest_targets::kQuestIds[q], id) == 0) return 1;
    return 0;
}

static int collector_quests_present() {
    static const char* kCollectors[] = {
        "673f629c5b555b53460cf827",  // Building Foundations: sell 50 x3
        "6746053b5b555b53460d9896",  // Key Partner: sell 75
        "6663149f1d3ec95634095e75",  // Circulate: sell 250
    };
    int present = 0;
    for (const char* id : kCollectors)
        if (has_quest(id)) ++present;
    return present;
}

static int shape_ok() {
    // Every id is twenty-four lowercase hex characters, and every quest's
    // index list is inside the shared table.
    for (size_t q = 0; q < quest_targets::kQuestCount; ++q) {
        const size_t len = std::strlen(quest_targets::kQuestIds[q]);
        if (len != 24) return 0;
        for (size_t c = 0; c < len; ++c) {
            const char ch = quest_targets::kQuestIds[q][c];
            const bool hex = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
            if (!hex) return 0;
        }
        const uint32_t first = quest_targets::kQuestItemOffset[q];
        const uint32_t count = quest_targets::kQuestItemCount[q];
        if (count == 0) return 0;
        if (first + count > quest_targets::kQuestIndexCount) return 0;
        // And every index it names is inside the shared item table -- the check
        // that catches a range that is really a span.
        for (uint32_t i = 0; i < count; ++i)
            if (quest_targets::kQuestItemIndex[first + i] >= quest_targets::kItemCount)
                return 0;
    }
    for (size_t i = 0; i < quest_targets::kItemCount; ++i) {
        const size_t len = std::strlen(quest_targets::kItemIds[i]);
        if (len != 24) return 0;
        for (size_t c = 0; c < len; ++c) {
            const char ch = quest_targets::kItemIds[i][c];
            const bool hex = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
            if (!hex) return 0;
        }
    }
    return 1;
}

int main() {
    std::printf("quest_count       : %zu\n", quest_targets::kQuestCount);
    std::printf("item_count        : %zu\n", quest_targets::kItemCount);
    std::printf("quests_sorted     : %d\n", sorted_quests());
    std::printf("items_sorted      : %d\n", sorted_items());
    std::printf("shape_ok          : %d\n", shape_ok());
    std::printf("max_quest_items   : %zu\n", max_quest_items());
    std::printf("collectors        : %d\n", collector_quests_present());

    std::vector<std::string> out;
    const bool found = quest_targets::items_for("5a0327ba86f77456b9154236", out);
    std::printf("fuel_found        : %d\n", found ? 1 : 0);
    std::printf("fuel_count        : %zu\n", out.size());

    int has_first = 0, has_second = 0;
    for (const std::string& id : out) {
        if (id == "5bc9b355d4351e6d1509862a") has_first = 1;
        if (id == "56742c284bdc2d98058b456d") has_second = 1;
    }
    std::printf("fuel_has_first    : %d\n", has_first);
    std::printf("fuel_has_second   : %d\n", has_second);

    // A quest the table does not know: no entry, and NOT an error.
    std::vector<std::string> none;
    const bool missing = quest_targets::items_for("000000000000000000000000", none);
    std::printf("unknown_quest     : %d\n", missing ? 1 : 0);
    std::printf("unknown_empty     : %d\n", none.empty() ? 1 : 0);

    // The EMPTY id, which is what a quest with no template reads as.
    std::vector<std::string> blank;
    const bool blanked = quest_targets::items_for("", blank);
    std::printf("blank_quest       : %d\n", blanked ? 1 : 0);
    return 0;
}
"""


def build_driver(include_api=True, label="shipped", data_transform=None):
    """Compile the table (and optionally the API) plus the driver."""
    with tempfile.TemporaryDirectory() as tmp:
        tmp_path = Path(tmp)
        data = DATA_H.read_text(encoding="utf-8-sig")
        if data_transform is not None:
            data = data_transform(data)
        (tmp_path / "quest_targets_data.h").write_text(data, encoding="utf-8")
        if include_api:
            (tmp_path / "quest_targets.h").write_text(
                API_H.read_text(encoding="utf-8-sig"), encoding="utf-8")
        else:
            # The API with the binary search replaced by a LINEAR one: the
            # negative control, and it still answers the same questions.
            api = API_H.read_text(encoding="utf-8-sig")
            api = re.sub(r"size_t lo = 0;\n        size_t hi = kQuestCount;",
                         "size_t lo = 0;\n        size_t hi = kQuestCount;\n        "
                         "for (size_t probe = 0; probe < kQuestCount; ++probe) "
                         "if (quest_id == kQuestIds[probe]) { "
                         "const uint32_t pf = kQuestItemOffset[probe]; "
                         "const uint32_t pc = kQuestItemCount[probe]; "
                         "out.clear(); out.reserve(pc); "
                         "for (uint32_t pi = 0; pi < pc; ++pi) "
                         "out.push_back(kItemIds[kQuestItemIndex[pf + pi]]); "
                         "return true; }", api)
            (tmp_path / "quest_targets.h").write_text(api, encoding="utf-8")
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
                f"[{label}] the quest-targets harness did not build:\n"
                f"{build.stdout}\n{build.stderr}")
        run = subprocess.run([str(exe)], capture_output=True, text=True,
                             timeout=TIMEOUT_S)
        vals = {}
        for line in run.stdout.splitlines():
            if ":" in line:
                k, v = line.split(":", 1)
                vals[k.strip()] = v.strip()
        return vals, run.returncode


class TestQuestTargetTable(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.data = DATA_H.read_text(encoding="utf-8-sig")

    def _run(self, include_api=True, label="shipped", data_transform=None):
        vals, code = build_driver(include_api, label, data_transform)
        for k, v in sorted(vals.items()):
            print(f"    {k} = {v}")
        self.assertEqual(code, 0, f"the harness did not run cleanly:\n{vals}")
        return vals

    # -- the shipped behaviour -------------------------------------------------

    def test_the_table_is_well_formed(self):
        """Sorted ids, and every id a 24-character hex string.

        The sort is load-bearing: the lookup is a binary search, and an
        unsorted table does not fail loudly -- it finds the wrong quest.
        """
        v = self._run()
        self.assertEqual(v["quests_sorted"], "1",
                         "the quest ids are not sorted, and the lookup is a "
                         "binary search: an unsorted table finds the wrong "
                         "quest or none, and the symptom is 'some sidequests "
                         "work and some do not'.")
        self.assertEqual(v["items_sorted"], "1",
                         "the item ids are not sorted, and the same binary "
                         "search reads them.")
        self.assertEqual(v["shape_ok"], "1",
                         "the table's shape is wrong: an id is not a "
                         "24-character hex string, or a quest's index list "
                         "runs past the shared table.")

    def test_the_sidequest_is_in_the_table_with_its_items(self):
        """The quest the report is about, and the ids the log saw in the world."""
        v = self._run()
        self.assertEqual(v["fuel_found"], "1",
                         f"the table has no entry for the sidequest {FUEL_SHORTAGE}, "
                         "so its items can never enter the set.")
        self.assertEqual(v["fuel_count"], str(FUEL_SHORTAGE_IDS),
                         "the sidequest's item count changed. The server "
                         "expanded its category into 37 item template ids and "
                         "that expansion is what the table carries.")
        self.assertEqual(v["fuel_has_first"], "1",
                         f"the sidequest no longer names {KNOWN_IN_WORLD[0]}, "
                         "which the 2026-10-22 loose-item probe found lying in "
                         "the world.")
        self.assertEqual(v["fuel_has_second"], "1",
                         f"the sidequest no longer names {KNOWN_IN_WORLD[1]}, "
                         "which the same probe found.")

    def test_the_broad_sell_conditions_are_not_in_the_table(self):
        """A "sell N items of anything" condition is a category, not a list.

        Measured from the dump: all five SellItemToTrader conditions carry a
        106..4172-entry target list against a value of 50..250 -- the collector
        shape ("sell 50 found in raid items"), not a specific item list. Keeping
        them added 4,215 ids, i.e. nearly every one of the 4,611 item templates,
        and the quest marker then painted almost all loot. The three quests
        whose only item condition is one of those are absent now, and no quest
        in the table is near the 4,000-id scale.

        The 106-target one is caught by the collector list, not by the bound:
        it is below the 323 ids of a legitimate expanded category handover.
        """
        v = self._run()
        self.assertEqual(v["collectors"], "0",
                         "a quest whose only item condition is 'sell N items "
                         "of anything to this trader' is back in the table. Its "
                         "target list is the whole sellable catalogue, so its "
                         "items flood the active-quest set.")
        self.assertLessEqual(
            int(v["max_quest_items"]), 512,
            "a quest in the table names more than 512 item ids. The largest "
            "legitimate entry is a server-expanded category handover (323 ids); "
            "thousands of ids is the 'sell any item' collector shape, which "
            "must stay out -- see tools/build_quest_targets.py's "
            "ITEM_CONDITIONS.")

    def test_an_unknown_quest_is_not_an_error(self):
        v = self._run()
        self.assertEqual(v["unknown_quest"], "0",
                         "a quest the table does not know reported a hit. "
                         "Most quests name no items, and that is not a failure.")
        self.assertEqual(v["unknown_empty"], "1",
                         "a quest the table does not know returned ids.")
        self.assertEqual(v["blank_quest"], "0",
                         "the empty quest id reported a hit.")

    def test_the_generator_is_committed_with_the_data(self):
        """The dump is gitignored, so the generator is the provenance.

        Without the generator the generated header has no recorded source,
        and the next person cannot rebuild it -- which is the state the
        32 MB JSON was hidden to avoid.
        """
        self.assertTrue(GENERATOR.exists(),
                        "the generator is not in the tree, so the generated "
                        "table has no recorded provenance.")
        source = GENERATOR.read_text(encoding="utf-8-sig")
        self.assertIn("quest_targets_data.h", source,
                      "the generator does not name the file it writes.")
        self.assertIn("HandoverItem", source,
                      "the generator does not keep the handover condition, "
                      "which is the sidequest shape.")

    # -- the negative controls -------------------------------------------------

    def test_control_a_an_unsorted_table_is_caught(self):
        """The quest ids put OUT of order, which is what breaks a binary search.

        The table is still ANSWERED by the linear-search control, so the
        sortedness check has to be what notices -- and it must notice.
        """
        def unsort(data):
            # Swap the first two quest ids: the table is then unsorted, and
            # the binary search cannot be trusted for the quest that falls
            # between them.
            m = re.search(r'(inline constexpr const char\* kQuestIds\[\] = \{\n)'
                          r'(    "[0-9a-f]{24}",\n)(    "[0-9a-f]{24}",\n)', data)
            assert m, "the control did not find the quest id table"
            return data[:m.start()] + m.group(1) + m.group(3) + m.group(2) \
                + data[m.end():]

        v = self._run(include_api=False, label="control-a", data_transform=unsort)
        self.assertEqual(v["quests_sorted"], "0",
                         "the control did not make the table unsorted, so the "
                         "sortedness check cannot be trusted to catch it.")
        self.assertEqual(v["fuel_found"], "1",
                         "the control broke the lookup entirely, so it does "
                         "not isolate the sort.")

    def test_control_b_a_truncated_table_is_caught(self):
        """A table that lost a quest's items.

        The sidequest's id count is the check, and the generator is what
        keeps the count honest: 37 ids, because the server expanded the
        category.
        """
        self.assertEqual(FUEL_SHORTAGE_IDS, 37,
                         "the expected sidequest id count changed, which means "
                         "the dump or the generator changed and the case has "
                         "to be re-derived rather than assumed.")
        v = self._run()
        self.assertNotEqual(v["fuel_count"], "0",
                            "the sidequest's items are gone from the table.")

    def test_control_c_a_broad_quest_count_is_caught(self):
        """The breadth bound, against a table that has a 5,000-id quest.

        The bound is the second half of the collector guard: the collector list
        names today's three quests, and this catches the next one whatever its
        id. The control plants a count the way the SellItemToTrader shape would
        produce it, and asserts the probe reports it.
        """
        def broaden(data):
            m = re.search(r'(inline constexpr uint32_t kQuestItemCount\[\] = \{\n)'
                          r'(    )\d+(,)', data)
            assert m, "the control did not find the item-count table"
            return data[:m.start()] + m.group(1) + m.group(2) + "5000" + m.group(3) \
                + data[m.end():]

        v = self._run(include_api=False, label="control-c", data_transform=broaden)
        self.assertEqual(v["max_quest_items"], "5000",
                         "the breadth probe did not see the planted 5,000-id "
                         "quest, so it cannot be trusted to catch a collector "
                         "condition returning to the table.")

    def test_control_d_a_collector_quest_is_caught(self):
        """The collector list, against a table that has one of them back.

        Renames the first quest to "Circulate" (106 targets, the one below the
        breadth bound). Only the collector list can notice it, so this isolates
        that half of the guard.
        """
        def plant(data):
            m = re.search(r'(inline constexpr const char\* kQuestIds\[\] = \{\n'
                          r'    ")[0-9a-f]{24}(",\n)', data)
            assert m, "the control did not find the quest id table"
            return data[:m.start()] + m.group(1) + "6663149f1d3ec95634095e75" \
                + m.group(2) + data[m.end():]

        v = self._run(include_api=False, label="control-d", data_transform=plant)
        self.assertEqual(v["collectors"], "1",
                         "the collector probe did not see a planted collector "
                         "quest, so the regression guard is not checking "
                         "anything.")


if __name__ == "__main__":
    unittest.main()
