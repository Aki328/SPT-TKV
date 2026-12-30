"""One scene search per type per interval, and nothing quietly bypasses it.

Why this file exists. `unity::find_objects_of_type` is an atomic, scene-wide
`FindObjectsOfType`: it cannot be chunked across frames, and its cost scales with
the map rather than with what it finds. final_3.4_trace (2026-11-04) caught the
SAME LootableContainer walk running on two independent clocks:

    esp_scan::container_find_objects      10 calls   108.4 ms mean
    chams::container_find_objects         63 calls   128.5 ms mean   995.1 ms peak

That is the shape of the defect: not one expensive call, but two clocks paying
for the same answer. module/scene_search.h makes the walk common and leaves the
per-object policy with each caller; the containers (ESP + chams) and the doors
(locked doors, the ESP marker check, the keypad scan, the unlock button) now
share it.

The ratchet is an ALLOWLIST, not "zero". Some callers genuinely want a private
walk -- one `include_inactive` variant per raid edge, one pass per button press,
the SEH-guarded fallback that cannot ride a plain function -- and pretending
otherwise would make this test fail for a correct reason the day someone adds
one. What it must catch is the SILENT regression: the next module that needs
"all Doors" copies the raw one-liner from a file that still has it, and the walk
that was removed comes back with a second clock attached. There is no compiler
diagnostic for that and no other test would notice.

It also pins the two edges the cache is invalidated by. Without them the cache
is worse than the duplicate walks it replaced: a list of raw scene pointers
answered across a world swap is a use-after-free that reads as an ESP bug.

What this file does NOT check: that the cache returns the right objects, or that
a hit is fresh enough. That is behaviour and needs the game. The invariants here
are the ones a source-level text check can honestly hold.

Conventions borrowed from test_chams_scan_accounting.py: comments are stripped
before matching (a checker that can pass on a comment is not a checker), and
every locator is anchored on content, never on a line number -- the file moves.
"""

import re
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
ADDONS = REPO / "TarkovAddons"
SCENE_SEARCH = ADDONS / "module" / "scene_search.h"
GAME_STATE = ADDONS / "module" / "game_state.h"
COMMON_HOOKS = ADDONS / "module" / "common_hooks.cpp"
ALWAYS_ON = ADDONS / "module" / "always_on.h"
LOCKED_DOORS = ADDONS / "module" / "locked_doors.h"
ESP = ADDONS / "module" / "impl" / "EspModule.cpp"
CHAMS = ADDONS / "module" / "impl" / "ChamsModule.cpp"
DOORS = ADDONS / "module" / "impl" / "DoorsModule.cpp"

# Every remaining direct call, with the reason it is allowed to be direct. The
# count matters as much as the file: a second call appearing in an allowed file
# is the same regression as a call appearing in a new file.
ALLOWED_RAW_CALLS = {
    "module/scene_search.h": (1,
        "the cache's own search, at detail::run_search -- this is the one place a "
        "shared walk is performed"),
    "module/common_hooks.cpp": (1,
        "refresh_live_game_state's ranked AbstractGame walk: it wraps the raw "
        "FindObjectsOfType in a gc_pause_guard and ranks the results itself, on "
        "the game-world change edge rather than a shared per-type cadence -- the "
        "cache's generation check could hand it the previous world's list"),
    "module/eft_api.h": (1,
        "guarded_find_objects: the copy that needs __try, which cannot be expressed "
        "in an inline function with destructible locals in scope (AGENTS.md MSVC "
        "traps). Headers that include it want the SEH copy, not the cache"),
    "module/final_ending_map.h": (1,
        "include_inactive=true FinallExitZone, once per raid; a disabled zone is the "
        "point of that search and it is not on any cadence"),
    "module/quest_esp.h": (1,
        "one merged TriggerWithId walk covers ExperienceTrigger/QuestTrigger/"
        "PlaceItemTrigger on each quest refresh, and it needs include_inactive=true "
        "to see the zones the game has disabled. Quest membership is re-read from the "
        "quest list, not polled"),
    "module/impl/CutsceneTheaterModule.cpp": (1,
        "include_inactive=true cutscene director, on a cutscene state edge"),
    "module/impl/IcebreakerScenarioModule.cpp": (6,
        "scenario directors, triggers and zones, include_inactive=true, all on "
        "scripted event edges -- each runs when the scenario reaches a stage, not "
        "per frame"),
    "module/impl/WorldModule.cpp": (1,
        "the loot-to-me container pass: one walk per button press, inside its own "
        "time budget and its own zone, and it must not reuse a list that predates "
        "the press"),
}

# Files that must go through the cache. Each entry is the file and the number of
# scene_search::find_objects calls it must contain -- an entry that loses a call
# has reverted a consolidation, and one that gains a call moved something else
# onto the shared clock (fine) or duplicated a walk (read the diff).
SHARED_CALLERS = {
    "module/impl/ChamsModule.cpp": 1,
    "module/impl/EspModule.cpp": 5,
    "module/impl/DoorsModule.cpp": 1,
    "module/locked_doors.h": 1,
}

RAW_CALL = re.compile(r"unity::\s*find_objects_of_type\s*\(")
SHARED_CALL = re.compile(r"scene_search::\s*find_objects\s*\(")

_BLOCK_COMMENT = re.compile(r"/\*.*?\*/", re.S)
_LINE_COMMENT = re.compile(r"//[^\n]*")
# String and char literals, one line at a time, so a log message that mentions a
# call is not counted as the call. The newline guard keeps a line count intact.
_STRING_LITERAL = re.compile(r'"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'')

FIRST_PARTY_SKIP = {"external", "GameDump", "out", "build"}


def strip_comments(src: str) -> str:
    """Comments and literals removed, line structure preserved."""
    src = _BLOCK_COMMENT.sub(lambda m: "\n" * m.group(0).count("\n"), src)
    src = _LINE_COMMENT.sub("", src)
    return _STRING_LITERAL.sub('""', src)


def _sources() -> list[Path]:
    return sorted(
        p for p in ADDONS.rglob("*")
        if p.suffix in (".h", ".cpp")
        and not (set(p.relative_to(ADDONS).parts) & FIRST_PARTY_SKIP)
    )


def _tokens(path: Path, pattern: re.Pattern) -> list[tuple[int, str]]:
    """(1-based line, stripped line) for every match, comments/literals gone."""
    out = []
    for n, line in enumerate(strip_comments(path.read_text(encoding="utf-8", errors="replace")).splitlines(), 1):
        if pattern.search(line):
            out.append((n, line.strip()))
    return out


def _body(text: str, signature: str) -> str:
    """The brace-balanced body of the function starting at `signature`."""
    start = text.find(signature)
    assert start != -1, f"{signature!r} not found"
    open_brace = text.find("{", start)
    depth = 0
    for i in range(open_brace, len(text)):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return text[open_brace + 1:i]
    raise AssertionError(f"unbalanced braces in {signature!r}")


def assert_settled_policy(scene_text: str, chams_text: str, esp_text: str) -> None:
    """The graded freshness bound, and the forced paths that must bypass it.

    Container membership is fixed once the game's init pass has run, but a re-walk costs the
    same ~52 ms whether or not it finds anything (factory4_day, 2026-11-04: one every 60.1 s
    for a whole raid). So both consumers ask for a bound that grows with raid age, and a
    deliberate refresh still passes 0.
    """
    assert re.search(r"kSettleWindowMs\s*=\s*\d+", scene_text), (
        "scene_search no longer defines kSettleWindowMs"
    )
    assert re.search(r"kSettledRefreshMs\s*=\s*\d+", scene_text), (
        "scene_search no longer defines kSettledRefreshMs"
    )
    assert re.search(r"raid_age_ms\s*<\s*kSettleWindowMs", scene_text), (
        "settling_max_age_ms no longer grades the bound by raid age"
    )
    assert re.search(r"return\s+steady_ms\s*>\s*kSettledRefreshMs\s*\?\s*steady_ms\s*:\s*kSettledRefreshMs", scene_text), (
        "settling_max_age_ms may return a bound fresher than the caller asked for; a consumer "
        "with a slower clock would be sped up by the settle rule"
    )
    for name, text in (("ChamsModule.cpp", chams_text), ("EspModule.cpp", esp_text)):
        assert "scene_search::settling_max_age_ms" in text, (
            f"{name} still asks for its flat steady container bound; the walk stays a "
            "once-a-minute hitch for the whole raid"
        )
    assert re.search(r"container_chams_force_discover_\s*\?\s*0", chams_text), (
        "a forced chams discovery no longer passes max_age 0"
    )
    assert re.search(r"force_esp_refresh\s*\|\|\s*container_registry_\.empty\(\)", esp_text), (
        "a manual refresh or an empty registry no longer forces the ESP's container search"
    )


def assert_event_driven_raid_flag(common_text: str, always_on_text: str) -> None:
    """is_in_raid is purely event-driven: SET on LocalGameCreate, CLEARED on LocalRaidEnded.

    The world-tick-timeout backstop is gone. application_update must not clear the flag
    and must not reference the armed-epoch / tick-timeout machinery; the true edge lives in
    hk_local_game_create (always_on.h) and the false edge in on_local_raid_ended_event
    (set_in_raid(false)).
    """
    update = _body(common_text, "void hk_tarkov_application_update(Il2CppObject* instance)")
    create = _body(always_on_text, "inline void hk_local_game_create(void* sm)")

    # TRUE edge: raised on the game's own create, after the suppression guard and before
    # the game's own create runs.
    assert "game_state::set_in_raid(true)" in create, (
        "hk_local_game_create no longer sets is_in_raid; the flag's event-driven true edge "
        "is gone"
    )
    assert create.find("return;") < create.find("game_state::set_in_raid(true)"), (
        "set_in_raid(true) moved above the suppression early-return; a suppressed create "
        "(no raid world) would still raise the flag"
    )
    assert create.find("game_state::set_in_raid(true)") < create.find("o_local_game_create(sm)"), (
        "set_in_raid(true) must precede o_local_game_create so the flag is raised before the "
        "raid world the create builds runs"
    )

    # FALSE edge: cleared on the end event.
    assert "game_state::set_in_raid(false)" in common_text, (
        "the event-driven false edge (set_in_raid(false)) is gone from common_hooks.cpp"
    )

    # No timer backstop: application_update neither clears the flag nor keeps the
    # armed-epoch / tick-timeout machinery.
    assert "game_state::set_in_raid(false)" not in update, (
        "application_update still clears is_in_raid; the world-tick-timeout backstop was "
        "not removed"
    )
    for token in ("s_raid_armed_epoch", "kRaidWorldTickTimeoutMs", "s_last_world_tick_ms"):
        assert token not in common_text, (
            f"the world-tick-timeout backstop token {token!r} is still present"
        )


class RawCallSites(unittest.TestCase):
    def test_allowlist_matches_the_tree(self):
        found: dict[str, list[tuple[int, str]]] = {}
        for path in _sources():
            hits = _tokens(path, RAW_CALL)
            if hits:
                found[path.relative_to(ADDONS).as_posix()] = hits

        allowed = {k: n for k, (n, _) in ALLOWED_RAW_CALLS.items()}

        unexpected = sorted(set(found) - set(allowed))
        self.assertEqual(unexpected, [], (
            "new direct unity::find_objects_of_type call(s): "
            + "; ".join(f"{f}:{found[f][0][0]}" for f in unexpected)
            + " -- route them through module/scene_search.h (a shared walk plus a "
              "generation check), or add the file to ALLOWED_RAW_CALLS with the "
              "reason it genuinely needs its own search"
        ))

        for name, hits in sorted(found.items()):
            self.assertEqual(len(hits), allowed[name], (
                f"{name} has {len(hits)} direct call(s), allowlist says {allowed[name]}: "
                + ", ".join(f"line {n}: {line}" for n, line in hits)
            ))

        for name, count in sorted(allowed.items()):
            self.assertIn(name, found, (
                f"{name} is listed as having {count} direct call(s) and has none. "
                "If it was consolidated, delete its allowlist entry rather than "
                "leaving a stale exemption"
            ))

    def test_shared_callers_use_the_cache(self):
        for name, expected in sorted(SHARED_CALLERS.items()):
            hits = _tokens(ADDONS / name, SHARED_CALL)
            self.assertEqual(len(hits), expected, (
                f"{name} should call scene_search::find_objects {expected} time(s), "
                f"found {len(hits)}"
            ))

    def test_chams_container_walk_is_fully_shared(self):
        # The module that paid 8 s of FindObjectsOfType in final_3.4_trace has no
        # excuse for a private walk left behind.
        self.assertEqual(_tokens(CHAMS, RAW_CALL), [], (
            "ChamsModule.cpp performs a direct FindObjectsOfType; its only scene "
            "walk (LootableContainer) must go through scene_search"
        ))


class CacheInvalidation(unittest.TestCase):
    def test_world_epoch_is_defined_once_in_game_state(self):
        text = strip_comments(GAME_STATE.read_text(encoding="utf-8", errors="replace"))
        self.assertIn("inline std::atomic<unsigned long long> world_epoch", text)
        self.assertIn("inline void bump_world_epoch()", text)

    def test_raid_flag_transition_bumps_the_epoch(self):
        text = strip_comments(COMMON_HOOKS.read_text(encoding="utf-8", errors="replace"))
        body = _body(text, "bool game_state::set_in_raid(bool value) noexcept")
        self.assertIn("bump_world_epoch()", body, (
            "set_in_raid no longer bumps the world epoch: a scene-search list taken "
            "in the raid that just ended would answer for the next one"
        ))
        # Only on a REAL transition -- the early return for an unchanged flag must
        # stay above the bump, or every per-frame set_in_raid(present) would
        # invalidate the cache every frame and restore the walk it replaced.
        early_return = body.find("return false;")
        bump = body.find("bump_world_epoch()")
        self.assertNotEqual(early_return, -1)
        self.assertLess(early_return, bump, (
            "the bump moved above set_in_raid's unchanged-flag early return; the "
            "cache would be invalidated on every call"
        ))

    def test_transit_handover_bumps_before_the_world_swaps(self):
        text = strip_comments(GAME_STATE.read_text(encoding="utf-8", errors="replace"))
        body = _body(text, "inline void begin_world_handover() noexcept")
        bump = body.find("bump_world_epoch()")
        store = body.find("world_handover.store(true")
        self.assertNotEqual(bump, -1, (
            "begin_world_handover no longer bumps the world epoch: a transit keeps "
            "is_in_raid true, so nothing else on that path invalidates the cache"
        ))
        self.assertNotEqual(store, -1)
        self.assertLess(bump, store, (
            "the epoch bump must come before the handover flag is published, or a "
            "consumer can observe the new world with the old epoch"
        ))

    def test_local_game_create_bumps_the_epoch_before_the_raid_world_ticks(self):
        # The hideout/menu -> raid edge is bumped in hk_local_game_create (always_on.h),
        # the game's own "a LocalGame (raid) is being created" signal, not on the
        # _updateQueue value: both worlds are created with
        # ClientApplication`1.get_PlayerUpdateQueue() == EUpdateQueue.Update (0), so the
        # queue value never changes and a value-change latch cannot see the boundary.
        text = strip_comments(ALWAYS_ON.read_text(encoding="utf-8", errors="replace"))
        body = _body(text, "inline void hk_local_game_create(void* sm)")
        self.assertIn("bump_world_epoch()", body, (
            "hk_local_game_create no longer bumps the world epoch; the hideout->raid edge "
            "leaves the AbstractGame cache answering from the hideout's type-2 game"
        ))
        bump = body.find("bump_world_epoch()")
        create = body.find("o_local_game_create(sm)")
        suppress_return = body.find("return;")
        self.assertNotEqual(create, -1, (
            "hk_local_game_create lost its call to the game's own create"
        ))
        self.assertLess(suppress_return, bump, (
            "the epoch bump moved above the suppression early-return; a suppressed create "
            "(no world created) would still invalidate the cache"
        ))
        self.assertLess(bump, create, (
            "the epoch bump must precede o_local_game_create, so it is already moved when "
            "the raid world the create builds runs its first DoWorldTick"
        ))

    def test_do_world_tick_still_refreshes_without_the_dead_queue_latch(self):
        text = strip_comments(COMMON_HOOKS.read_text(encoding="utf-8", errors="replace"))
        body = _body(text, "void hk_game_world_do_world_tick(")
        self.assertIn("refresh_live_game_state()", body, (
            "hk_game_world_do_world_tick no longer refreshes the live AbstractGame state"
        ))
        self.assertNotIn("s_last_world_queue", body, (
            "the dead _updateQueue value-change latch is still in the world tick; it cannot "
            "fire (both worlds use EUpdateQueue.Update == 0) and it must not masquerade as "
            "the hideout->raid bump"
        ))

    def test_raid_flag_is_event_driven_with_no_timeout_backstop(self):
        assert_event_driven_raid_flag(
            strip_comments(COMMON_HOOKS.read_text(encoding="utf-8", errors="replace")),
            strip_comments(ALWAYS_ON.read_text(encoding="utf-8", errors="replace")),
        )

    def test_negative_control_timeout_backstop_reintroduced_fails(self):
        text = strip_comments(COMMON_HOOKS.read_text(encoding="utf-8", errors="replace"))
        broken = text.replace(
            "ModuleManager::get_instance()->apply([instance](Module* m) {",
            "if (GetTickCount64() > 0) { game_state::set_in_raid(false); }\n"
            "        ModuleManager::get_instance()->apply([instance](Module* m) {",
        )
        assert broken != text, "negative control did not change the source"
        with self.assertRaises(AssertionError):
            assert_event_driven_raid_flag(
                broken, strip_comments(ALWAYS_ON.read_text(encoding="utf-8", errors="replace"))
            )


class CallerSemantics(unittest.TestCase):
    def test_container_discovery_backs_off_after_the_init_window(self):
        assert_settled_policy(
            strip_comments(SCENE_SEARCH.read_text(encoding="utf-8", errors="replace")),
            strip_comments(CHAMS.read_text(encoding="utf-8", errors="replace")),
            strip_comments(ESP.read_text(encoding="utf-8", errors="replace")),
        )

    def test_negative_control_unsettled_consumer_fails(self):
        """A consumer left on its flat steady clock: one ~52 ms walk every minute forever."""
        chams = strip_comments(CHAMS.read_text(encoding="utf-8", errors="replace"))
        chams = chams.replace(
            "scene_search::settling_max_age_ms(raid_age_ms, kContainerChamsSteadyIntervalMs)",
            "kContainerChamsSteadyIntervalMs",
        )
        with self.assertRaises(AssertionError):
            assert_settled_policy(
                strip_comments(SCENE_SEARCH.read_text(encoding="utf-8", errors="replace")),
                chams,
                strip_comments(ESP.read_text(encoding="utf-8", errors="replace")),
            )

    def test_negative_control_settled_bound_shorter_than_steady_fails(self):
        """The graded bound must never be fresher than the caller's own steady clock."""
        scene = strip_comments(SCENE_SEARCH.read_text(encoding="utf-8", errors="replace"))
        scene = scene.replace(
            "return steady_ms > kSettledRefreshMs ? steady_ms : kSettledRefreshMs;",
            "return kSettledRefreshMs;",
        )
        with self.assertRaises(AssertionError):
            assert_settled_policy(
                scene,
                strip_comments(CHAMS.read_text(encoding="utf-8", errors="replace")),
                strip_comments(ESP.read_text(encoding="utf-8", errors="replace")),
            )

    def test_door_freshness_is_one_constant(self):
        text = strip_comments(LOCKED_DOORS.read_text(encoding="utf-8", errors="replace"))
        self.assertRegex(text, r"kDoorSceneShareMs\s*=\s*\d+", (
            "locked_doors::kDoorSceneShareMs is the single freshness bound every "
            "Door consumer shares"
        ))
        esp = strip_comments(ESP.read_text(encoding="utf-8", errors="replace"))
        shared = esp.count("locked_doors::kDoorSceneShareMs")
        self.assertGreaterEqual(shared, 2, (
            "the ESP's door-marker check and its keypad scan must both take the "
            f"freshness bound from locked_doors, found {shared} use(s)"
        ))

    def test_the_unlock_button_forces_a_search(self):
        # A press must not answer from a list that predates it: a door can stream in
        # after the last walk, and "unlock all doors" silently missing one is the
        # failure mode the raw call never had.
        text = strip_comments(DOORS.read_text(encoding="utf-8", errors="replace"))
        self.assertRegex(
            re.sub(r"\s+", " ", text),
            r"scene_search::find_objects\(door_type, false, GetTickCount64\(\), 0\)",
            "DoorsModule must call scene_search::find_objects with max_age 0",
        )


if __name__ == "__main__":
    unittest.main()
