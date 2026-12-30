"""The Locked Doors card must not know any door or any key.

THE DEFECT THIS EXISTS TO KEEP FIXED
===================================

The card used to be "Marked Rooms", and it used to carry its own answer to
"which doors on this map are locked behind which key":

    const std::string key_id = eft_api::try_read_string_field(door, "KeyId");
    if (key_id == "5780cf7f2459777de4559322")
        label = "Dorms 314 Marked Room";
    else if (key_id == "5d80c62a86f7744036212b3f")
        label = "RB-VO Marked Room";

Two hard-coded MongoIDs and two hard-coded English room names. The game
renumbers its ids between builds, so that list went stale on its own: the card
kept offering two rooms that no longer existed, while the ESP's keypad overlay
-- reading the same doors LIVE -- kept working. Nothing in the tree said so,
because nothing in the tree compared the two.

The card is now "Locked Doors", it lists every door the game says is locked
behind a key, and it names each one by the key's own name, read live.

WHAT THIS CHECKS
================

  1. The shared core and the card name no id. A MongoID inside a string
     literal is a runtime dependency on a number the game owns, and that is the
     defect itself.
  2. The core names no GAME OBJECT in prose. Every string literal in
     module/locked_doors.h is either an include path, a game identifier the
     code looks UP (a type name, a field name, an assembly, a namespace), or the
     separator that joins two key names. A literal like "RB-VO Marked Room"
     would be the old defect wearing a different hat.
  3. There is ONE definition of the answer. The ESP's keypad overlay and the
     card both read module/locked_doors.h, and the ESP's private copies of the
     same walk are gone.
  4. The card is wired in and translated: registered in ModuleManager.h, its
     header in the vcxproj, and the i18n key in all 19 locales -- with the old
     key gone from all 19.

WHY COMMENTS ARE EXEMPT FROM CHECK 1
===================================

A commented-out MongoID is documentation ("the id used to be ..."), and a
literal one is a dependency. The check therefore looks at string LITERALS and
not at the raw text, and it says so here rather than leaving the difference to
be discovered. The opposite mistake -- a checker that matches a comment and
calls it a hit -- is the one this repository has paid for before.

NEGATIVE CONTROL
================

Every check is a function over TEXT, so the negative control feeds it a
doctored copy of the same text and asserts the check goes red. Nothing here
mutates the shared tree, which is the failure mode the canary tests in this
repo had to work around: a control that edits a source file races every other
session reading it. `test_pointer_members_initialised.py` documents that
history at length; this file does not repeat it.
"""

from __future__ import annotations

import json
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TA = ROOT / "TarkovAddons"

CORE = TA / "module" / "locked_doors.h"
CARD_CPP = TA / "module" / "impl" / "TeleportModule.cpp"
CARD_H = TA / "module" / "impl" / "TeleportModule.h"
ESP_CPP = TA / "module" / "impl" / "EspModule.cpp"
ESP_H = TA / "module" / "impl" / "EspModule.h"
MANAGER_H = TA / "module" / "ModuleManager.h"
VCXPROJ = TA / "TarkovAddons.vcxproj"
LANG_DIR = TA / "lang"

NEW_KEY = "locked_doors_mod"
OLD_KEY = "marked_rooms_mod"

# A MongoID: 24 hex digits. The game's own ids are 24 hex digits, so this is
# the shape of the thing the card must not carry.
MONGOID = re.compile(r'"[0-9a-fA-F]{24}"')

# Every string literal the core is allowed to contain.
#
#   * include paths -- how the file finds its own dependencies;
#   * game identifiers the code LOOKS UP: a type name, a field name, an
#     assembly, a namespace. These are the game telling us where to look, not
#     the game telling us what to call something;
#   * the separator that joins two key names into one label.
#
# Anything else is a name the mod invented, which is the defect.
CORE_LITERALS_ALLOWED = {
    "../il2cpp/il2utils.h",
    "../il2cpp/unity.h",
    "eft_api.h",
    "game_item_db.h",
    "quest_esp.h",
    "Assembly-CSharp.dll",
    "Door",
    "KeycardDoor",
    "EFT.Interactive",
    "KeyId",
    "_additionalKeys",
    "_keyMap",
    " / ",
    # the numbering that keeps two doors from carrying the same name
    " (",
    ")",
}

# The ESP's private copies of the walk that locked_doors.h now owns. Each of
# these was a place where the overlay and the card could disagree.
ESP_DEAD_COPIES = (
    "resolve_key_requirement_name",
    "looks_like_door_code",
    "lookup_item_db_name",
    "collect_string_array_ids",
    "collect_card_reader_key_ids",
)


# ---------------------------------------------------------------------------
# Source reading
# ---------------------------------------------------------------------------

# A preprocessor include, which names a file this header compiles against rather
# than a string it carries into the game. Removed before literals are collected.
INCLUDE_LINE = re.compile(r'(?m)^[ \t]*#[ \t]*include[ \t]*[<"][^>\n]*[>"]')

def strip_comments(src: str) -> str:
    """Blank comments, leaving string literals INTACT.

    Copied from test_new_modules_wired.py, which documents why the state
    machine checks the comment starters first: an apostrophe inside a comment
    must not open a character literal that swallows the rest of the file.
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
    return path.read_text(encoding="utf-8-sig", errors="replace")


# ---------------------------------------------------------------------------
# The checks, as functions over text
# ---------------------------------------------------------------------------

def check_no_literal_ids(source: str, where: str) -> list[str]:
    """No MongoID may sit in a string literal."""
    stripped = strip_comments(source)
    found = sorted(set(MONGOID.findall(stripped)))
    if found:
        return [f"{where} hard-codes the id(s) {found} -- the game renumbers its ids "
                f"between builds, so a literal id is a list that goes stale on its own"]
    return []


def check_core_literals(source: str) -> list[str]:
    """The core may look things up, but it may not name them.

    `#include` lines are removed first. An include names a FILE this header
    compiles against, not a string the header carries into the game, and the
    invariant is about the second: no hard-coded class, method or location
    name. The core gained its first local include (module/scene_search.h) on
    2026-11-04 and this checker reported it as an invented name, which is the
    checker being wrong about what it was measuring.
    """
    stripped = strip_comments(source)
    stripped = INCLUDE_LINE.sub("", stripped)
    literals = sorted(set(re.findall(r'"([^"]*)"', stripped)))
    unexpected = [lit for lit in literals if lit not in CORE_LITERALS_ALLOWED]
    if unexpected:
        return [f"module/locked_doors.h contains the literal(s) {unexpected} -- the core is "
                f"allowed to look a name up, not to carry one"]
    return []


def check_uses_core(source: str, symbol: str, where: str) -> list[str]:
    """The surface must read the shared core."""
    if symbol not in strip_comments(source):
        return [f"{where} does not call {symbol} -- the overlay and the card must read "
                f"the same definition, or they will drift apart again"]
    return []


def check_no_dead_copies(source: str, where: str) -> list[str]:
    """The ESP's private copies of the walk must be gone."""
    stripped = strip_comments(source)
    alive = [name for name in ESP_DEAD_COPIES if name in stripped]
    if alive:
        return [f"{where} still carries {alive} -- the ESP and the card would then have "
                f"two definitions of which key a door wants"]
    return []


def check_scan_dedupes(source: str) -> list[str]:
    """The door scan must list each OBJECT once.

    Unity's FindObjectsOfType returns the DERIVED types as well, so a
    `KeycardDoor` comes back from the "Door" query AND from the "KeycardDoor"
    one. The ESP's keypad scan keeps a set of the object pointers it has
    already listed for exactly that reason; the first version of this card
    did not, and every card door in the list appeared TWICE, with the same
    name and the same position.
    """
    stripped = strip_comments(source)
    at = stripped.find("inline std::vector<door> scan_doors()")
    if at < 0:
        return ["scan_doors is not in the core -- the card has nothing to scan"]
    end = stripped.find("\n}", at)
    body = stripped[at:end if end > 0 else len(stripped)]
    if "std::unordered_set<uintptr_t>" not in body:
        return ["scan_doors keeps no set of the object pointers it has already listed -- "
                "FindObjectsOfType returns derived types, so every KeycardDoor comes back "
                "from BOTH type queries and is listed twice"]
    if "seen.insert" not in body:
        return ["scan_doors never inserts into that set, so it cannot de-duplicate"]
    return []


def check_card_numbers_its_names(source: str) -> list[str]:
    """Two doors must never carry the same name in the list.

    The key's own name is the label, the door's own name breaks a tie
    between two doors that want the same key, and the game's door names
    repeat -- so the last tie-break is a number.
    """
    if "locked_doors::unique_name" not in strip_comments(source):
        return ["TeleportModule.cpp does not call locked_doors::unique_name -- two doors "
                "can want the same key and be called the same thing, and then the list "
                "shows the same name twice and the player cannot tell them apart"]
    return []


def check_registered(manager: str, module_type: str) -> list[str]:
    if not re.search(r"new\s+" + re.escape(module_type) + r"\s*\(", strip_comments(manager)):
        return [f"ModuleManager.h never constructs {module_type} -- the card never appears"]
    return []


def check_vcxproj_header(vcxproj: str, rel: str) -> list[str]:
    if f'<ClInclude Include="{rel}"' not in vcxproj:
        return [f"TarkovAddons.vcxproj does not list {rel} as a ClInclude"]
    return []


def check_locale_key(locale: str, key: str, where: str) -> list[str]:
    data = json.loads(locale)
    if key not in data:
        return [f"{where} is missing {key} -- i18n::tr answers an unknown key with the key "
                f"itself, so the player sees the raw key"]
    return []


def check_locale_lacks_key(locale: str, key: str, where: str) -> list[str]:
    data = json.loads(locale)
    if key in data:
        return [f"{where} still carries {key} -- that card is gone; a dead key is a hole "
                f"someone will eventually translate"]
    return []


# ---------------------------------------------------------------------------
# The tests
# ---------------------------------------------------------------------------

class TestTheLockedDoorsCardNamesNoDoor(unittest.TestCase):
    """The card reads the game. It does not carry the game's ids."""

    def test_the_core_hard_codes_no_id(self):
        problems = check_no_literal_ids(read(CORE), "module/locked_doors.h")
        self.assertEqual(problems, [], "\n".join(problems))

    def test_the_card_hard_codes_no_id(self):
        problems = check_no_literal_ids(read(CARD_CPP), "TeleportModule.cpp")
        self.assertEqual(problems, [], "\n".join(problems))

    def test_the_card_header_hard_codes_no_id(self):
        problems = check_no_literal_ids(read(CARD_H), "TeleportModule.h")
        self.assertEqual(problems, [], "\n".join(problems))

    def test_the_core_names_no_game_object(self):
        problems = check_core_literals(read(CORE))
        self.assertEqual(problems, [], "\n".join(problems))

    def test_the_scan_lists_each_door_once(self):
        """FindObjectsOfType returns derived types, so both type queries bring
        the same KeycardDoor back. Without a pointer set, every card door is
        in the list twice."""
        problems = check_scan_dedupes(read(CORE))
        self.assertEqual(problems, [], "\n".join(problems))

    def test_two_doors_never_carry_the_same_name(self):
        problems = check_card_numbers_its_names(read(CARD_CPP))
        self.assertEqual(problems, [], "\n".join(problems))


class TestThereIsOneDefinition(unittest.TestCase):
    """The overlay and the card read the same core."""

    def test_the_esp_reads_the_core(self):
        problems = check_uses_core(read(ESP_CPP), "locked_doors::collect_requirements",
                                   "EspModule.cpp")
        self.assertEqual(problems, [], "\n".join(problems))

    def test_the_card_reads_the_core(self):
        source = read(CARD_CPP)
        problems = check_uses_core(source, "locked_doors::scan_doors", "TeleportModule.cpp")
        problems += check_uses_core(source, "locked_doors::label_for", "TeleportModule.cpp")
        self.assertEqual(problems, [], "\n".join(problems))

    def test_the_esp_private_copies_are_gone(self):
        problems = check_no_dead_copies(read(ESP_CPP), "EspModule.cpp")
        problems += check_no_dead_copies(read(ESP_H), "EspModule.h")
        self.assertEqual(problems, [], "\n".join(problems))

    def test_the_world_position_reader_is_defined_once(self):
        """One copy of "where is this component in the world".

        The core wanted it and the ESP already had one, and `dup_scan` found
        the pair -- a thirteen-line clone -- on its first run over the tree.
        The clone count is not pinned by a test, so nothing would have stopped
        it coming back; this does.
        """
        problems: list[str] = []
        unity_h = read(TA / "il2cpp" / "unity.h")
        if "inline bool component_world_position(" not in unity_h:
            problems.append("unity.h does not define component_world_position -- the "
                            "shared reader is gone")
        for path in (ESP_CPP, ESP_H, CARD_CPP, CORE):
            if "try_component_world_pos" in strip_comments(read(path)):
                problems.append(f"{path.name} still carries a private world-position "
                                f"reader -- there is one, in unity.h")
        self.assertEqual(problems, [], "\n".join(problems))


class TestTheCardIsWiredIn(unittest.TestCase):
    """Registered, listed in the build, translated in every locale."""

    def test_the_card_is_registered(self):
        problems = check_registered(read(MANAGER_H), "LockedDoorsModule")
        self.assertEqual(problems, [], "\n".join(problems))

    def test_the_core_is_in_the_vcxproj(self):
        problems = check_vcxproj_header(read(VCXPROJ), "module\\locked_doors.h")
        self.assertEqual(problems, [], "\n".join(problems))

    def test_the_new_key_is_in_every_locale(self):
        locales = sorted(LANG_DIR.glob("*.json"))
        self.assertGreaterEqual(len(locales), 19, f"expected 19 locale files, found {len(locales)}")
        problems: list[str] = []
        for path in locales:
            problems += check_locale_key(read(path), NEW_KEY, path.name)
        self.assertEqual(problems, [], "\n".join(problems))

    def test_the_old_key_is_in_no_locale(self):
        problems: list[str] = []
        for path in sorted(LANG_DIR.glob("*.json")):
            problems += check_locale_lacks_key(read(path), OLD_KEY, path.name)
        self.assertEqual(problems, [], "\n".join(problems))


class TestTheCheckerCanFail(unittest.TestCase):
    """Negative controls. A checker that cannot go red checks nothing."""

    def test_a_hard_coded_id_in_the_card_is_reported(self):
        source = read(CARD_CPP)
        self.assertEqual(check_no_literal_ids(source, "TeleportModule.cpp"), [],
                         "precondition: the card hard-codes no id, so the control is meaningful")
        # Appended rather than substituted: a substitution needs an anchor that
        # the next edit to the card can remove, and a control that stops
        # doctoring anything stops testing anything.
        doctored = source + '\nconst char* kOldRoomKey = "5780cf7f2459777de4559322";\n'
        self.assertNotEqual(doctored, source,
                            "precondition: the doctored text really differs")
        problems = check_no_literal_ids(doctored, "TeleportModule.cpp")
        self.assertTrue(problems, "a hard-coded MongoID was NOT reported")

    def test_a_hard_coded_id_in_a_comment_is_not_a_dependency(self):
        """A commented id is documentation. A literal one is a dependency."""
        source = '// the id used to be "5780cf7f2459777de4559322"\n'
        self.assertEqual(check_no_literal_ids(source, "x.cpp"), [],
                         "a commented id was reported as a dependency")

    def test_an_invented_name_in_the_core_is_reported(self):
        source = read(CORE)
        self.assertEqual(check_core_literals(source), [],
                         "precondition: the core invents no name")
        doctored = source + '\nconst char* kRoom = "RB-VO Marked Room";\n'
        self.assertNotEqual(doctored, source, "precondition: the doctored text really differs")
        problems = check_core_literals(doctored)
        self.assertTrue(problems, "an invented name in the core was NOT reported")

    def test_a_missing_core_call_is_reported(self):
        source = read(ESP_CPP)
        self.assertEqual(check_uses_core(source, "locked_doors::collect_requirements",
                                         "EspModule.cpp"), [],
                         "precondition: the ESP DOES read the core")
        doctored = source.replace("locked_doors::collect_requirements", "collect_requirements")
        problems = check_uses_core(doctored, "locked_doors::collect_requirements", "EspModule.cpp")
        self.assertTrue(problems, "the ESP reading its own copy was NOT reported")

    def test_a_live_esp_copy_is_reported(self):
        source = read(ESP_CPP)
        self.assertEqual(check_no_dead_copies(source, "EspModule.cpp"), [],
                         "precondition: no private copy is alive")
        doctored = source + "\nstd::string EspModule::resolve_key_requirement_name(const std::string&) { return {}; }\n"
        problems = check_no_dead_copies(doctored, "EspModule.cpp")
        self.assertTrue(problems, "a private copy of the walk was NOT reported")

    def test_a_second_world_position_reader_is_reported(self):
        source = read(ESP_CPP)
        self.assertNotIn("try_component_world_pos", strip_comments(source),
                         "precondition: the ESP has no private world-position reader")
        doctored = source + "\nbool EspModule::try_component_world_pos(Il2CppObject*, unity::vector3&) { return false; }\n"
        problems = []
        if "try_component_world_pos" in strip_comments(doctored):
            problems.append("a private world-position reader is back")
        self.assertTrue(problems, "a second world-position reader was NOT reported")

    def test_a_scan_without_de_duplication_is_reported(self):
        """The duplicate-door bug, as a doctored copy of the core."""
        source = read(CORE)
        self.assertEqual(check_scan_dedupes(source), [],
                         "precondition: the scan de-duplicates")
        doctored = source.replace("seen.insert(reinterpret_cast<uintptr_t>(obj))", "obj")
        problems = check_scan_dedupes(doctored)
        self.assertTrue(problems, "a scan that lists the same door twice was NOT reported")

    def test_a_card_without_numbering_is_reported(self):
        source = read(CARD_CPP)
        self.assertEqual(check_card_numbers_its_names(source), [],
                         "precondition: the card numbers its names")
        doctored = source.replace("locked_doors::unique_name", "keep")
        problems = check_card_numbers_its_names(doctored)
        self.assertTrue(problems, "a card that can show the same name twice was NOT reported")

    def test_a_missing_locale_key_is_reported(self):
        locale = read(LANG_DIR / "en.json")
        self.assertEqual(check_locale_key(locale, NEW_KEY, "en.json"), [],
                         "precondition: the key IS present")
        problems = check_locale_key(locale, "not_a_real_key", "en.json")
        self.assertTrue(problems, "a missing locale key was NOT reported")

    def test_a_dead_locale_key_is_reported(self):
        locale = read(LANG_DIR / "en.json")
        self.assertEqual(check_locale_lacks_key(locale, OLD_KEY, "en.json"), [],
                         "precondition: the old key IS gone")
        doctored = json.dumps({**json.loads(locale), OLD_KEY: "Marked Rooms"})
        problems = check_locale_lacks_key(doctored, OLD_KEY, "en.json")
        self.assertTrue(problems, "a dead locale key was NOT reported")


if __name__ == "__main__":
    unittest.main()
