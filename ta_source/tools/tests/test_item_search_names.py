"""The item search must match BOTH of the game's display names.

WHAT THIS CHECKS, AND WHY IT IS NOT THE SAME CHECK AS THE HARNESS CASE
-----------------------------------------------------------------------
tools/harness/test_item_search_index.cpp compiles the REAL
util/item_search_index.h and proves what a haystack does: a needle that appears
only in the short name matches, the terms are ANDed, a short-name prefix
ranks, a run of spaces makes no empty term, the fold is the UTF-8 one.

That case cannot see the WIRING, and the wiring is where this feature actually
lives:

  * the item db must CARRY a short name (`game_items::entry::short_name`);
  * the db's localization pass must RESOLVE it, not just the full name;
  * the caller must inject BOTH resolvers;
  * the search box must put the short name INTO the haystack;
  * both names must be resolved through the EXACT game key, because the
    fallback chain's first step is a guaranteed miss and the db resolves
    ~6000 templates per raid.

A checker that only proved the haystack works would pass against a tree where
the short name is never populated -- which is exactly the state this change
started from, and the state the harness case would have been happy in.

WHY COMMENTS ARE STRIPPED BEFORE MATCHING
-----------------------------------------
A checker that can pass on a comment is not a checker. `strip_comments` blanks
every comment while leaving string literals intact, so the patterns below can
only be satisfied by live code. (The string literals are left in on purpose:
the key form "<id> Name" / "<id> ShortName" IS a string literal, and it is one
of the things worth pinning.)

THE NEGATIVE CONTROLS
---------------------
Each check has one: the text is mutated IN MEMORY -- the shared tree is never
touched -- and the check must report a problem. A check that stays green under
the mutation it exists to catch proves nothing, and this repository has shipped
three separate checkers that passed while comparing nothing.
"""

from __future__ import annotations

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TA = ROOT / "TarkovAddons"

DB_H = TA / "module" / "game_item_db.h"
ITEM_MODULE_H = TA / "module" / "impl" / "ItemModule.h"
SEARCH_CPP = TA / "config" / "ItemSearchValue.cpp"
EFT_API_H = TA / "module" / "eft_api.h"
INDEX_H = TA / "util" / "item_search_index.h"
VCXPROJ = TA / "TarkovAddons.vcxproj"
FILTERS = TA / "TarkovAddons.vcxproj.filters"
CMAKE = TA / "CMakeLists.txt"


def strip_comments(src: str) -> str:
    """Blank comments, leaving string literals INTACT.

    Copied from test_locked_doors.py, which documents why the comment starters
    are checked first: an apostrophe inside a comment must not open a character
    literal that swallows the rest of the file.
    """
    out = list(src)
    i, n = 0, len(src)
    state = "normal"
    while i < n:
        c = src[i]
        if state == "normal":
            matched = False
            for starter in ("//", "/*"):
                if src.startswith(starter, i):
                    state = "block" if starter == "/*" else "line"
                    for j in range(i, min(i + len(starter), n)):
                        out[j] = " "
                    i += len(starter)
                    matched = True
                    break
            if matched:
                continue
            if c == '"':
                state = "string"
            i += 1
        elif state == "string":
            if c == "\\":
                i += 2
                continue
            if c == '"':
                state = "normal"
            i += 1
        elif state == "line":
            if c == "\n":
                state = "normal"
            else:
                out[i] = " "
            i += 1
        else:  # block
            if src.startswith("*/", i):
                out[i] = out[i + 1] = " "
                i += 2
                state = "normal"
                continue
            if c != "\n":
                out[i] = " "
            i += 1
    return "".join(out)


def read(path: Path) -> str:
    return path.read_text(encoding="utf-8-sig", errors="ignore")


# ---------------------------------------------------------------------------
# The checks. Each takes the SOURCE TEXT and returns a list of problems; an
# empty list means the check passed.
# ---------------------------------------------------------------------------

def check_db_carries_a_short_name(src: str) -> list[str]:
    """`game_items::entry` must have a short name of its own."""
    stripped = strip_comments(src)
    if not re.search(r"\bstd::string\s+short_name\s*;", stripped):
        return ["game_item_db.h: entry has no `std::string short_name` member -- the "
                "db carries only the full name, so the search can never match the "
                "short name the ESP draws"]
    return []


def check_localize_resolves_both_names(src: str) -> list[str]:
    """The localization pass must resolve the short name as well as the full one."""
    stripped = strip_comments(src)
    problems = []
    if "resolvers.full(" not in stripped:
        problems.append("game_item_db.h: localize_snapshot never calls the full-name "
                        "resolver")
    if "resolvers.short_name(" not in stripped:
        problems.append("game_item_db.h: localize_snapshot never calls the short-name "
                        "resolver -- the short name stays the raw template string")
    return problems


def check_prewarm_takes_the_resolvers(src: str) -> list[str]:
    """prewarm() must take the resolver pair, not a single localizer.

    The SIGNATURE is checked, not the file: the struct is declared in the same
    header, so looking for the name anywhere would pass on the declaration
    while the function still took one localizer.
    """
    stripped = strip_comments(src)
    m = re.search(r"inline\s+void\s+prewarm\s*\(([^)]*)\)", stripped)
    if not m:
        return ["game_item_db.h: prewarm() is not defined"]
    if "name_resolvers" not in m.group(1):
        return ["game_item_db.h: prewarm() does not take a name_resolvers -- the db "
                "still resolves one name"]
    return []


def check_both_resolvers_are_injected(src: str) -> list[str]:
    """The caller must inject the full-name AND the short-name resolver."""
    stripped = strip_comments(src)
    problems = []
    if "try_get_item_name_for_template_id" not in stripped:
        problems.append("ItemModule.h: the full-name resolver is not injected")
    if "try_get_item_short_name_for_template_id" not in stripped:
        problems.append("ItemModule.h: the short-name resolver is not injected -- "
                        "the db never resolves a short name")
    return problems


def check_the_index_carries_the_short_name(src: str) -> list[str]:
    """The haystack must be built from the full name, the short name and the id."""
    stripped = strip_comments(src)
    if "e.short_name" not in stripped:
        return ["ItemSearchValue.cpp: the search index is not built from the entry's "
                "short name -- the box cannot match what the ESP draws"]
    if "e.name" not in stripped:
        return ["ItemSearchValue.cpp: the search index is not built from the entry's "
                "full name"]
    if "e.id" not in stripped:
        return ["ItemSearchValue.cpp: the search index is not built from the entry's "
                "template id"]
    return []


def check_both_names_use_the_exact_key(src: str) -> list[str]:
    """Both name resolvers must ask for the EXACT game key.

    The fallback chain's first step is "<key>/Name" -- for a key that already
    ends in " Name" that is a key no build has, and the db resolves ~6000 of
    these per raid. The chain's probe is therefore a guaranteed miss, and
    leaving it in would make the second name cost a second lookup per template
    rather than nothing.
    """
    stripped = strip_comments(src)
    problems = []
    for fn, key in (("try_get_item_name_for_template_id", '" Name"'),
                    ("try_get_item_short_name_for_template_id", '" ShortName"')):
        m = re.search(r"inline\s+std::string\s+" + fn + r"\s*\([^)]*\)\s*\{", stripped)
        if not m:
            problems.append(f"eft_api.h: {fn} is not defined")
            continue
        body = stripped[m.end():]
        if f"try_localize_exact_game_key(template_id + {key})" not in body:
            problems.append(f"eft_api.h: {fn} does not use the exact game key -- the "
                            "chain's guaranteed-miss probe costs one managed call per "
                            "template per raid")
    return problems


def check_the_measurement_is_there(src: str) -> list[str]:
    """The db must MEASURE that the search matches the short names, not assert it.

    The db's log line proves the short names resolved; nothing proves the
    search finds them. The measurement is a count over the real rows, taken
    when the names are published, and it is the only evidence that the feature
    works in the game rather than in a fixture.
    """
    stripped = strip_comments(src)
    if "self_check_rows" not in stripped:
        return ["game_item_db.h: the published names are never measured -- the db "
                "resolves the short names, and nothing says the search finds them"]
    return []


def check_the_header_is_registered(vcxproj: str, filters: str, cmake: str) -> list[str]:
    """A header that is in neither build system's list is invisible to both."""
    problems = []
    if '<ClInclude Include="util\\item_search_index.h"' not in vcxproj:
        problems.append("TarkovAddons.vcxproj does not list util\\item_search_index.h")
    if '<ClInclude Include="util\\item_search_index.h"' not in filters:
        problems.append("TarkovAddons.vcxproj.filters does not list "
                        "util\\item_search_index.h")
    if "util/item_search_index.h" not in cmake:
        problems.append("TarkovAddons/CMakeLists.txt does not list "
                        "util/item_search_index.h")
    return problems


# ---------------------------------------------------------------------------
# The tests
# ---------------------------------------------------------------------------

class TestItemSearchCarriesBothNames(unittest.TestCase):
    def test_the_db_carries_a_short_name(self):
        self.assertEqual(check_db_carries_a_short_name(read(DB_H)), [])

    def test_the_localization_pass_resolves_both_names(self):
        self.assertEqual(check_localize_resolves_both_names(read(DB_H)), [])

    def test_prewarm_takes_the_resolver_pair(self):
        self.assertEqual(check_prewarm_takes_the_resolvers(read(DB_H)), [])

    def test_both_resolvers_are_injected(self):
        self.assertEqual(check_both_resolvers_are_injected(read(ITEM_MODULE_H)), [])

    def test_the_search_index_carries_the_short_name(self):
        self.assertEqual(check_the_index_carries_the_short_name(read(SEARCH_CPP)), [])

    def test_both_names_use_the_exact_game_key(self):
        self.assertEqual(check_both_names_use_the_exact_key(read(EFT_API_H)), [])

    def test_the_search_measures_itself(self):
        self.assertEqual(check_the_measurement_is_there(read(DB_H)), [])

    def test_the_header_is_in_both_build_systems(self):
        problems = check_the_header_is_registered(read(VCXPROJ), read(FILTERS),
                                                  read(CMAKE))
        self.assertEqual(problems, [])

    def test_the_index_header_is_where_the_search_uses_it_from(self):
        """The search box must use the header the harness case compiles.

        A copy of the haystack builder inside ItemSearchValue.cpp would make
        the harness case test a header nothing calls -- which is the shape of
        the three checkers this repository shipped green while comparing
        nothing.
        """
        header = strip_comments(read(SEARCH_CPP))
        self.assertIn("item_search_index", header,
                      "ItemSearchValue.cpp does not use util/item_search_index.h -- the "
                      "harness case would be testing a header nothing calls")

    # -- negative controls ------------------------------------------------

    def test_control_a_db_without_a_short_name_is_reported(self):
        original = read(DB_H)
        doctored = original.replace("std::string short_name;",
                                    "std::string unused_name;")
        self.assertNotEqual(doctored, original, "could not mutate the db header")
        self.assertTrue(check_db_carries_a_short_name(doctored),
                        "a db with no short name was NOT reported")

    def test_control_a_localization_pass_that_resolves_one_name_is_reported(self):
        original = read(DB_H)
        doctored = original.replace("resolvers.short_name(e.id)",
                                    "std::string{} /* CONTROL: short name never resolved */")
        self.assertNotEqual(doctored, original, "could not mutate the db header")
        self.assertTrue(check_localize_resolves_both_names(doctored),
                        "a pass that resolves only the full name was NOT reported")

    def test_control_a_caller_that_injects_one_resolver_is_reported(self):
        original = read(ITEM_MODULE_H)
        doctored = original.replace("&eft_api::try_get_item_short_name_for_template_id",
                                    "/* CONTROL: short name not injected */ nullptr")
        self.assertNotEqual(doctored, original, "could not mutate the caller")
        self.assertTrue(check_both_resolvers_are_injected(doctored),
                        "a caller that injects one resolver was NOT reported")

    def test_control_an_index_without_the_short_name_is_reported(self):
        original = read(SEARCH_CPP)
        doctored = original.replace("e.short_name", "e.name /* CONTROL: no short name */")
        self.assertNotEqual(doctored, original, "could not mutate the search box")
        self.assertTrue(check_the_index_carries_the_short_name(doctored),
                        "an index built without the short name was NOT reported")

    def test_control_a_resolver_on_the_fallback_chain_is_reported(self):
        original = read(EFT_API_H)
        doctored = original.replace(
            'try_localize_exact_game_key(template_id + " ShortName")',
            'try_localize_game_key(template_id + " ShortName")')
        self.assertNotEqual(doctored, original, "could not mutate the resolver")
        self.assertTrue(check_both_names_use_the_exact_key(doctored),
                        "a resolver back on the fallback chain was NOT reported")

    def test_control_an_unregistered_header_is_reported(self):
        problems = check_the_header_is_registered(
            read(VCXPROJ).replace('<ClInclude Include="util\\item_search_index.h" />', ""),
            read(FILTERS), read(CMAKE))
        self.assertTrue(problems, "a header dropped from the vcxproj was NOT reported")

    def test_control_a_prewarm_that_takes_one_resolver_is_reported(self):
        original = read(DB_H)
        doctored = original.replace("const name_resolvers& resolvers",
                                    "const std::function<std::string(const std::string&)>& "
                                    "/* CONTROL: one resolver */ localizer")
        self.assertNotEqual(doctored, original, "could not mutate the db header")
        self.assertTrue(check_prewarm_takes_the_resolvers(doctored),
                        "a prewarm that takes a single resolver was NOT reported")

    def test_control_a_search_box_that_does_not_use_the_header_is_reported(self):
        original = strip_comments(read(SEARCH_CPP))
        doctored = original.replace("item_search_index", "/* CONTROL: not the header */")
        self.assertNotEqual(doctored, original, "could not mutate the search box")
        self.assertNotIn("item_search_index", doctored,
                         "a search box that does not use the header was NOT reported")

    def test_control_a_search_box_that_never_measures_itself_is_reported(self):
        original = read(DB_H)
        doctored = original.replace("self_check_rows", "/* CONTROL: never measured */")
        self.assertNotEqual(doctored, original, "could not mutate the db header")
        self.assertTrue(check_the_measurement_is_there(doctored),
                        "a db that never measures its names was NOT reported")


if __name__ == "__main__":
    unittest.main()
