"""A frame with no local player must not call into a managed getter. 2026-10-12.

THE BUG THIS EXISTS TO KEEP FIXED. `EspModule::gameworld_update` and
`PlayerModule::gameworld_update` both resolve `get_Profile` off the hook's
player argument and then CALL it on that same argument. When the game hands
either hook a null player, the managed stub is entered with a null `this`:

    GameAssembly+0x419B0E0   mov rax, qword ptr [rcx + 0x9c0]   ; rcx == NULL
    GameAssembly+0x419B0E7   ret

That is the crash in pid 15628 (EscapeFromTarkov.exe.15628.dmp): 0xC0000005,
READ of exactly 0x9C0. The value is the FIELD OFFSET, not a sentinel --
`Player.<Profile>k__BackingField` sits at +0x9C0 (dump.cs:276606) -- so the
null `this` is added straight to the displacement with nothing to carry. That
is why this signature reads 0x9C0 while the other crash family in this
investigation reads 0xFFFFFFFFFFFFFFFF.

Note the game's own asymmetry, which is why the call is worth gating: the
neighbouring getter `get_ProfileId` at +0x419B0C0 reads the SAME offset and
DOES test it first (`test rax,rax; je ...`) before dereferencing. One accessor
on the class is null-safe and the one we call is not.

WHY THE ESP GUARD IS A LAYER GATE, NOT AN EARLY RETURN (2026-11-28). The crash
is prevented by the null-guarded `profile_of` shim -- it tests `p` before
calling the game's non-null-checked get_Profile -- and the player-label layer
is then gated on a `has_local_player` flag so `GameWorld.AllAlivePlayersList`
is only dereferenced once a local player exists. The world-object layers
(doors/items/exfil/transit/quest ESP) run regardless, so
TA_DISABLE_MODULES=Player -- which leaves the local player absent -- stops only
the enemy labels, never the world lines.

WHY THE GUARD IS NOT AT THE TOP OF THE FUNCTION. The work above it is not
player-dependent and is wanted on a playerless frame: the quest-item-id cache,
the minimap config scan, price loading, and the location/world-change detection
that drives `reset_raid_context()`. An early return at the top would silently
stop all of it. So the assertions here pin the guard's POSITION, not just its
presence -- a guard that migrates to the top of the function is a regression,
and a presence-only test would not notice.

WHY A SOURCE TEST AND NOT A LOG TEST. The log is one session on one map and is
gone when it rotates. What must hold is a property of the code: these functions
cannot enter a managed getter without a player. The assertions are on the
source with COMMENTS BLANKED, because both guards carry a long comment
explaining the crash that names the exact expressions being policed -- and an
unblanked search would satisfy itself.
"""

from __future__ import annotations

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
ESP = ROOT / "TarkovAddons" / "module" / "impl" / "EspModule.cpp"
PLAYER = ROOT / "TarkovAddons" / "module" / "impl" / "PlayerModule.cpp"

# Both guards are written across two lines in the source (the condition, then an
# indented `return;`), so every match is whitespace-insensitive rather than a literal
# substring. A literal is what the first version of this file used, and it reported the
# guard MISSING while the guard was plainly on the page -- a false negative that reads
# exactly like a regression.
# The ESP no longer early-returns on a null player: the world-object layers must
# keep collecting when the Player module is disabled. The crash the old guard
# existed for is now prevented by the null-guarded profile_of() shim, and the
# player-label layer is gated on a `has_local_player` flag instead.
HAS_LOCAL_PLAYER = r"const\s+bool\s+has_local_player\s*=\s*main_player_\.load\(std::memory_order_acquire\)\s*!=\s*nullptr\s*;"
NEED_PLAYERS_GATE = r"need_players\s*=\s*has_local_player\s*&&"
PLAYER_GUARD = r"if\s*\(\s*!main_player\.get_instance\(\)\s*\)\s*return\s*;"


def blank_comments(src: str) -> str:
    """Blank `//` and `/* */` comments, preserving length. String literals KEPT.

    Both guards document the crash in prose and name the very expressions the
    assertions look for, so an unblanked search finds its own explanation.
    Strings stay because they are how the functions are located.
    """
    out = list(src)
    i, n = 0, len(src)
    while i < n:
        c = src[i]
        if c == '"':
            i += 1
            while i < n and src[i] != '"':
                i += 2 if src[i] == "\\" else 1
            i += 1
        elif src.startswith("//", i):
            while i < n and src[i] != "\n":
                out[i] = " "
                i += 1
        elif src.startswith("/*", i):
            while i < n and not src.startswith("*/", i):
                if src[i] != "\n":
                    out[i] = " "
                i += 1
            for j in range(i, min(i + 2, n)):
                out[j] = " "
            i += 2
        else:
            i += 1
    return "".join(out)


def fn_body(src: str, signature: str) -> str:
    """The text of the function whose declaration contains `signature`."""
    start = src.find(signature)
    if start < 0:
        raise AssertionError(f"signature not found: {signature!r}")
    # Walk forward to the opening brace, then brace-match. Comments are already blanked,
    # so no brace can hide inside one.
    i = src.index("{", start)
    depth, n = 0, len(src)
    while i < n:
        if src[i] == "{":
            depth += 1
        elif src[i] == "}":
            depth -= 1
            if depth == 0:
                return src[start:i]
        i += 1
    raise AssertionError(f"unbalanced braces after {signature!r}")


class TestPlayerlessFrame(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        esp = blank_comments(ESP.read_text(encoding="utf-8-sig"))
        player = blank_comments(PLAYER.read_text(encoding="utf-8-sig"))
        cls.esp = fn_body(esp, "void EspModule::gameworld_update(")
        cls.player = fn_body(player, "void PlayerModule::gameworld_update(")

    # -- EspModule -------------------------------------------------------

    def test_esp_gates_the_player_label_layer_on_a_local_player(self):
        """`main_player_` must be tested before the player-label layer runs.

        The enemy-label layer dereferences GameWorld.AllAlivePlayersList and calls
        Player.get_Profile per row; both are only safe once a local player exists.
        The pre-2026-11-28 guard was `if (!main_player_) return;`, which also
        stopped every world-object layer on a playerless frame. The pid 15628
        null-`this` get_Profile crash it existed for is now prevented by the
        null-guarded profile_of() shim, and the player-label layer is gated on the
        `has_local_player` flag so the world layers can keep running.
        """
        flag = re.search(HAS_LOCAL_PLAYER, self.esp)
        self.assertIsNotNone(
            flag, "gameworld_update never records has_local_player; with a null "
                  "player the alive-player scan dereferences AllAlivePlayersList")
        gate = re.search(NEED_PLAYERS_GATE, self.esp)
        self.assertIsNotNone(
            gate, "need_players is not gated on has_local_player; the player-label "
                  "layer runs with no local player to anchor it")
        self.assertLess(
            flag.start(), gate.start(),
            "has_local_player is decided after the layer that reads it")

    def test_esp_does_not_call_an_unresolved_getter(self):
        """The profile fetch must null-check its receiver before the field read.

        get_Profile is a pure `mov rax,[rcx+0xAB0]; ret` field return, so the
        profile is read straight off game_structs::Player::profile. Both call
        sites go through one `profile_of` shim, and the shim must test `p` -- a
        null receiver on a playerless frame is dereferenced at the field offset.
        """
        shim = self.esp.find("profile_of = [")
        self.assertNotEqual(shim, -1,
                            "the profile read is not routed through a null-safe shim; "
                            "the call sites dereference a possibly-null player")
        body = self.esp[shim:shim + 400]
        self.assertRegex(
            body, r"return\s+p\s*\?",
            "the shim does not test the receiver; a null p is dereferenced by the field read")
        self.assertIn(
            "game_structs::Player::profile", body,
            "the shim never reads the profile backing field; it is not doing the work")

    def test_the_esp_player_gate_is_not_at_the_top_of_the_function(self):
        """The playerless frame must still do its non-player work.

        refresh_active_quest_item_ids, the minimap config scan, price loading and
        the world-change detection that drives reset_raid_context() all sit above
        the player gate and are wanted whether or not there is a player. The gate
        is now the `has_local_player` flag, not an early return, so this asserts
        the flag sits below that work.
        """
        flag = re.search(HAS_LOCAL_PLAYER, self.esp)
        self.assertIsNotNone(flag, "precondition: the has_local_player flag exists")
        for needed in ("refresh_active_quest_item_ids", "scan_configs",
                       "reset_raid_context()"):
            self.assertIn(needed, self.esp,
                          f"{needed} vanished from gameworld_update entirely")
            self.assertLess(
                self.esp.find(needed), flag.start(),
                f"{needed} moved BELOW the player gate, so a frame with no "
                "player silently stops doing it")

    # -- PlayerModule ----------------------------------------------------

    def test_player_checks_the_player_before_resolving_get_profile(self):
        """The `->klass` read and the call are both after the test.

        `resolve_method(main_player.get_instance()->klass, ...)` dereferences the
        player before anything tests it, so the test has to precede the RESOLUTION
        as well as the call.
        """
        guard = re.search(PLAYER_GUARD, self.player)
        self.assertIsNotNone(
            guard, "gameworld_update never tests the player it was handed; a null one "
                   "is dereferenced by ->klass")
        resolve = self.player.find('resolve_method(main_player.get_instance()->klass')
        self.assertNotEqual(resolve, -1,
                            "precondition: the get_Profile resolution is present")
        self.assertLess(
            guard.start(), resolve,
            "the player is tested AFTER it is dereferenced by ->klass")

    def test_player_only_calls_get_profile_when_it_resolved(self):
        """The player is tested before the profile field is read."""
        guard = re.search(PLAYER_GUARD, self.player)
        read = self.player.find("game_structs::Player::profile")
        self.assertIsNotNone(guard, "precondition: the guard exists")
        self.assertNotEqual(read, -1, "precondition: the profile field read is present")
        self.assertLess(
            guard.start(), read,
            "the profile field is read before the player is tested")

    # -- negative controls ----------------------------------------------

    def test_negative_control_ungating_the_player_label_layer_goes_red(self):
        """Deleting the has_local_player gate on need_players must be noticed."""
        self.assertRegex(self.esp, NEED_PLAYERS_GATE,
                         "precondition: need_players is gated on has_local_player")
        mutated = self.esp.replace("need_players = has_local_player &&",
                                   "need_players = ", 1)
        self.assertIsNone(re.search(NEED_PLAYERS_GATE, mutated),
                          "the mutated function still gates need_players on the player")

    def test_negative_control_a_player_gate_at_the_top_goes_red(self):
        """Moving the has_local_player flag to the top must fail the position assertion.

        DELETING the flag is caught by the presence test, but MOVING it is only
        caught by the position test -- and a flag moved to the top would stop the
        non-player work on a playerless frame, which is the regression the position
        test exists to keep fixed.
        """
        flag = re.search(HAS_LOCAL_PLAYER, self.esp)
        self.assertIsNotNone(flag, "precondition: the has_local_player flag exists")
        top = self.esp.find("TA_ZONE_N(")
        self.assertGreater(top, 0, "precondition: the zone marker is present")
        self.assertLess(top, flag.start(),
                        "precondition: the flag currently sits below the non-player work")

        # Move the declaration to the very top of the function body.
        decl = self.esp[flag.start():flag.end()]
        body = self.esp[:flag.start()] + self.esp[flag.end():]
        moved = body[:top] + decl + " " + body[top:]
        new_flag = re.search(HAS_LOCAL_PLAYER, moved)
        self.assertIsNotNone(new_flag,
                             "control is not self-consistent: the moved flag was lost")
        self.assertLess(new_flag.start(), moved.find("refresh_active_quest_item_ids"),
                        "control is not self-consistent: the moved flag is not above "
                        "the non-player work it should not gate")

    def test_negative_control_removing_the_player_guard_goes_red(self):
        """The PlayerModule control is separate -- different file, different crash site."""
        self.assertRegex(self.player, PLAYER_GUARD,
                         "precondition: the guard is present")
        mutated = re.sub(PLAYER_GUARD, "if (false) return;", self.player)
        self.assertIsNone(re.search(PLAYER_GUARD, mutated),
                          "the mutated function still guards the player")


if __name__ == "__main__":
    unittest.main()
