"""A new module that is not WIRED IN is a module that does not exist.

THE DEFECT THIS EXISTS TO KEEP FIXED
====================================

`pull-request.md` proposed three modules -- HideoutGymModule,
GameBackgroundModule and AntiAfkModule -- as six files and nothing else. Not
one of them was:

  * registered in ModuleManager.h, so `new XModule()` never ran, `init()` was
    never called, no hook was ever installed, and the card never appeared;
  * listed in TarkovAddons/CMakeLists.txt's TA_SOURCES, so it was not even
    compiled by the default build;
  * listed in TarkovAddons.vcxproj's ClCompile, so it was not compiled by the
    MSBuild path either;
  * given an i18n key, so the labels it used were English literals that
    `i18n::tr` would answer with the key itself.

Every one of those is invisible in a code review of the six files, and every
one of them makes the feature silently do nothing. A module that is written
but not registered is the exact shape of "the toggle is there and it does
nothing", which is the bug report that produced the second QTE toggle in the
first place.

WHAT THIS CHECKS
================

For each of the three modules:

  1. ModuleManager.h contains `new <Type>()`.
  2. The .cpp is in TarkovAddons/CMakeLists.txt's TA_SOURCES.
  3. The .cpp is in TarkovAddons.vcxproj's ClCompile.
  4. The .h is in TarkovAddons/CMakeLists.txt's TA_HEADERS.
  5. The .h is in TarkovAddons.vcxproj's ClInclude.
  6. Every i18n key the module's source uses is present in en.json AND in all
     19 locale files.

NEGATIVE CONTROL
================

Every check is a function over TEXT, so the negative control feeds it a
doctored copy of the same text and asserts the check goes red. Nothing here
mutates the shared tree, which is the failure mode the canary tests in this
repo had to work around: a control that edits a source file races every other
session reading it. `test_pointer_members_initialised.py` documents that
history at length; this file does not repeat it.

A checker that can pass on a comment is not a checker, so the source read
strips C++ comments before it searches -- otherwise a commented-out
`new HideoutGymModule()` would satisfy check 1.
"""

from __future__ import annotations

import json
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TA = ROOT / "TarkovAddons"

# (module type, source file, header file)
MODULES = (
    ("HideoutGymModule", "module/impl/HideoutGymModule.cpp", "module/impl/HideoutGymModule.h"),
    ("GameBackgroundModule", "module/impl/GameBackgroundModule.cpp", "module/impl/GameBackgroundModule.h"),
    ("AntiAfkModule", "module/impl/AntiAfkModule.cpp", "module/impl/AntiAfkModule.h"),
    ("TestingModule", "module/impl/TestingModule.cpp", "module/impl/TestingModule.h"),
)

LANG_DIR = TA / "lang"

# The config-value names and the card titles are i18n keys too, but they are
# passed as plain string literals rather than through i18n::tr, so the source
# scan cannot find them. They are listed here instead.
CONFIG_KEYS = {
    "hideout_gym_mod", "hideout_gym_always_green_cb",
    "anti_afk_mod", "anti_afk_prevent_shutdown_cb",
    "game_background_mod", "game_background_select_cb", "game_background_apply_btn",
    "testing_mod", "testing_keep_server_id_cb", "testing_ignore_walls_cb",
    "testing_ignore_walls_tip",
    "testing_debug_log_cb", "testing_disable_telemetry_cb",
    "testing_keep_hash_cb", "testing_write_settings_cb",
}


# ---------------------------------------------------------------------------
# Source reading
# ---------------------------------------------------------------------------

def strip_comments(src: str, starters: tuple[str, ...] = ("//", "/*"),
                   block_enders: tuple[str, ...] = ("*/",)) -> str:
    """Blank comments, leaving string literals INTACT.

    Two things this has to get right, and both were got wrong by the first
    version of this file:

      * STRING LITERALS SURVIVE. The first version blanked their contents, and
        then `i18n::tr("some_key")` could not be found at all -- the scan
        silently reported nothing and the key check passed vacuously. That is
        the failure this repo keeps paying for: a checker that checks nothing.

      * A COMMENT STARTER IS RECOGNISED BEFORE A QUOTE. A C++ comment
        containing an apostrophe ("CMake's own defaults") must not open a
        character literal that then swallows the rest of the file. The state
        machine below checks the comment starters first, so the apostrophe is
        already inside the comment when it is reached.

    `starters` and `block_enders` are the comment syntaxes to honour: C++ by
    default, CMake with ("#",), XML with ("<!--",) and ("-->",).
    """
    out = list(src)
    i, n = 0, len(src)
    state = "normal"
    while i < n:
        c = src[i]
        if state == "normal":
            matched = False
            for starter in starters:
                if src.startswith(starter, i):
                    if starter == "/*" or starter == "<!--":
                        state = "block"
                    else:
                        state = "line"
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
        elif state == "block":
            ended = False
            for ender in block_enders:
                if src.startswith(ender, i):
                    for j in range(i, min(i + len(ender), n)):
                        out[j] = " "
                    i += len(ender)
                    ended = True
                    break
            if ended:
                state = "normal"
                continue
            if c != "\n":
                out[i] = " "
            i += 1
    return "".join(out)


def strip_cpp(src: str) -> str:
    return strip_comments(src)


def strip_cmake(src: str) -> str:
    return strip_comments(src, starters=("#",))


def strip_xml(src: str) -> str:
    return strip_comments(src, starters=("<!--",), block_enders=("-->",))


def read(path: Path) -> str:
    return path.read_text(encoding="utf-8-sig", errors="replace")


# ---------------------------------------------------------------------------
# The checks, as functions over text
# ---------------------------------------------------------------------------

def check_registered(manager: str, module_type: str) -> list[str]:
    """The module must be constructed by ModuleManager.h."""
    stripped = strip_cpp(manager)
    if not re.search(r"new\s+" + re.escape(module_type) + r"\s*\(", stripped):
        return [f"ModuleManager.h never constructs {module_type} -- the module is never "
                f"instantiated, so init() never runs and no hook is installed"]
    return []


def check_cmake_sources(cmake: str, rel: str) -> list[str]:
    """The .cpp must be in the CMake source list."""
    stripped = strip_cmake(cmake)
    if rel not in stripped:
        return [f"TarkovAddons/CMakeLists.txt does not list {rel} -- the CMake build does "
                f"not compile it"]
    return []


def check_cmake_headers(cmake: str, rel: str) -> list[str]:
    """The .h must be in the CMake header list."""
    stripped = strip_cmake(cmake)
    if rel not in stripped:
        return [f"TarkovAddons/CMakeLists.txt does not list {rel} -- the CMake build does "
                f"not carry the header"]
    return []


def check_vcxproj(vcxproj: str, rel: str, kind: str) -> list[str]:
    """The file must be in the vcxproj's ClCompile / ClInclude list."""
    stripped = strip_xml(vcxproj)
    windows = rel.replace("/", "\\")
    if f'<{kind} Include="{windows}"' not in stripped:
        return [f"TarkovAddons.vcxproj does not list {windows} as a {kind} -- the MSBuild "
                f"path does not compile it"]
    return []


I18N_USE = re.compile(r'i18n::tr\(\s*"([A-Za-z0-9_.]+)"')


def used_i18n_keys(source: str) -> set[str]:
    """Every i18n key the module's source asks for."""
    return set(I18N_USE.findall(strip_cpp(source)))


def check_keys_in_locale(locale: str, keys: set[str], where: str) -> list[str]:
    data = json.loads(locale)
    missing = sorted(k for k in keys if k not in data)
    if missing:
        return [f"{where} is missing {missing} -- i18n::tr answers an unknown key with the "
                f"key itself, so the player sees the raw key"]
    return []


# ---------------------------------------------------------------------------
# The tests
# ---------------------------------------------------------------------------

class TestNewModulesAreWiredIn(unittest.TestCase):
    """Every module in the tree is built, registered and translated."""

    def test_each_module_is_registered_in_module_manager(self):
        manager = read(TA / "module" / "ModuleManager.h")
        problems: list[str] = []
        for module_type, _, _ in MODULES:
            problems += check_registered(manager, module_type)
        self.assertEqual(problems, [], "\n".join(problems))

    def test_each_module_is_in_both_build_systems(self):
        cmake = read(TA / "CMakeLists.txt")
        vcxproj = read(TA / "TarkovAddons.vcxproj")
        problems: list[str] = []
        for _, cpp, header in MODULES:
            problems += check_cmake_sources(cmake, cpp)
            problems += check_cmake_headers(cmake, header)
            problems += check_vcxproj(vcxproj, cpp, "ClCompile")
            problems += check_vcxproj(vcxproj, header, "ClInclude")
        self.assertEqual(problems, [], "\n".join(problems))

    def test_every_i18n_key_the_new_modules_use_is_in_every_locale(self):
        problems: list[str] = []
        keys: set[str] = set()
        for _, cpp, _ in MODULES:
            path = TA / cpp
            self.assertTrue(path.exists(), f"{cpp} does not exist")
            keys |= used_i18n_keys(read(path))
        # The config-value names and the card title are i18n keys too, and they
        # are passed as plain string literals rather than through i18n::tr.
        keys |= CONFIG_KEYS
        self.assertTrue(keys, "no i18n keys were found -- the scan is broken")
        for path in sorted(LANG_DIR.glob("*.json")):
            problems += check_keys_in_locale(read(path), keys, path.name)
        self.assertEqual(problems, [], "\n".join(problems))

    def test_the_locale_files_agree_on_the_new_key_set(self):
        """A key present in one language and absent in another is a hole.

        i18n::tr falls back to the KEY, so a player on that language sees
        "game_background_ready_inf" where the rest see "Background applied.".

        SCOPED TO THE NEW KEYS ON PURPOSE. The tree carries pre-existing drift
        that this test does not own: en.json is missing three keys the other 18
        files have, and the other 18 are missing one en.json has. Those belong
        to another workstream's in-flight feature, and a test that failed on
        them would be noise about someone else's change.
        """
        sets: dict[str, set[str]] = {}
        for path in sorted(LANG_DIR.glob("*.json")):
            sets[path.stem] = set(json.loads(read(path)))
        self.assertGreaterEqual(len(sets), 19, f"expected 19 locale files, found {len(sets)}")
        problems: list[str] = []
        for code, keys in sorted(sets.items()):
            missing = sorted(CONFIG_KEYS - keys)
            if missing:
                problems.append(f"{code}.json is missing {missing}")
        self.assertEqual(problems, [], "\n".join(problems))


class TestTheCheckerCanFail(unittest.TestCase):
    """Negative controls. A checker that cannot go red checks nothing."""

    def test_an_unregistered_module_is_reported(self):
        manager = read(TA / "module" / "ModuleManager.h")
        self.assertEqual(check_registered(manager, "HideoutGymModule"), [],
                         "precondition: the module IS registered, so the control is meaningful")
        # Take the registration out.
        doctored = manager.replace("new HideoutGymModule()", "new /*HideoutGymModule*/()")
        problems = check_registered(doctored, "HideoutGymModule")
        self.assertTrue(problems, "removing the registration was NOT reported")

    def test_a_commented_out_registration_is_not_a_registration(self):
        manager = read(TA / "module" / "ModuleManager.h")
        doctored = manager.replace("new HideoutGymModule()", "// new HideoutGymModule()")
        problems = check_registered(doctored, "HideoutGymModule")
        self.assertTrue(problems, "a commented-out registration was accepted")

    def test_a_source_missing_from_cmake_is_reported(self):
        cmake = read(TA / "CMakeLists.txt")
        self.assertEqual(check_cmake_sources(cmake, "module/impl/AntiAfkModule.cpp"), [],
                         "precondition: the source IS listed")
        # The replacement must not be a SUPERSTRING of the original: the check
        # is a substring test, so renaming ".cpp" to ".cppx" would still match
        # and the control would prove nothing.
        doctored = cmake.replace("module/impl/AntiAfkModule.cpp",
                                  "module/impl/AntiAfkModule_removed.cpp")
        problems = check_cmake_sources(doctored, "module/impl/AntiAfkModule.cpp")
        self.assertTrue(problems, "a source dropped from CMakeLists was NOT reported")

    def test_a_source_missing_from_the_vcxproj_is_reported(self):
        vcxproj = read(TA / "TarkovAddons.vcxproj")
        self.assertEqual(check_vcxproj(vcxproj, "module/impl/AntiAfkModule.cpp", "ClCompile"), [],
                         "precondition: the source IS listed")
        doctored = vcxproj.replace('<ClCompile Include="module\\impl\\AntiAfkModule.cpp" />', "")
        problems = check_vcxproj(doctored, "module/impl/AntiAfkModule.cpp", "ClCompile")
        self.assertTrue(problems, "a source dropped from the vcxproj was NOT reported")

    def test_a_missing_locale_key_is_reported(self):
        locale = read(LANG_DIR / "en.json")
        self.assertEqual(check_keys_in_locale(locale, {"anti_afk_mod"}, "en.json"), [],
                         "precondition: the key IS present")
        problems = check_keys_in_locale(locale, {"anti_afk_mod", "not_a_real_key"}, "en.json")
        self.assertTrue(problems, "a missing locale key was NOT reported")

    def test_a_commented_out_i18n_use_is_not_a_use(self):
        source = 'const char* k = i18n::tr("real_key");\n// i18n::tr("commented_key")\n'
        keys = used_i18n_keys(source)
        self.assertIn("real_key", keys)
        self.assertNotIn("commented_key", keys)


if __name__ == "__main__":
    unittest.main()
