"""The four grenade knobs must use the game's own mechanisms, not plausible ones.

THE DEFECTS THIS EXISTS TO KEEP FIXED
=====================================

1. THE FUSE WAS A NO-OP. The first version of the fuse knob wrote
   `Grenade._timeSpent` after the grenade had been thrown, on the theory
   that the game checks the age every tick. It does not. `EFT.Grenade
   .StartTimer` computes `GetExplDelay() - _timeSpent` ONCE, when the timer
   starts, and hands the result to a coroutine
   (`MonoBehaviourExtensions.StartBehaviourTimer`). The duration is fixed at
   that moment, so a later write to the age changes nothing at all: the
   grenade went off on the game's own schedule and the slider did nothing.
   The counter nobody measured, wearing a slider.

2. THE CARD ONLY UPDATED IN A RAID. The mode -> option visibility table was
   in the `else` arm of `if (!game_state::is_in_raid)`, so changing the mode
   in the menu -- in the hideout, between raids -- left the card showing the
   previous mode's options until the next raid. A setting whose card does
   not follow it is a setting you cannot read.

3. THE GRENADE KNOBS WERE NOT LAST. The card is a walk over the config
   values in DECLARATION order, and `aim_bone` was declared after the
   grenade group, so the grenade knobs were not the last thing in the card
   after all.

4. THE HIDER ONLY HID THE MESH. Its own comment said the AI's reaction to a
   grenade is a visibility check, so turning the renderers off would stop
   it. It is not. `EFT.Grenade.GetVisibilityCheckerForObserved` is used
   only by `ObservedGrenade` (network culling of another player's grenade);
   the AI is TOLD about a throw by `BotsController.OnGrenadeThrow`, which
   predicts the danger point from the throw and hands it to
   `BotBewareGrenade.AddGrenadeDanger(danger, grenade)` for every bot in
   range. A hidden renderer changed none of that, so the grenade was
   invisible and the bots still ran from it.

WHAT THIS CHECKS
================

  1. The fuse is a MULTIPLIER (0.1 .. 2.0, default 1.0), not a number of
     seconds, and it is applied inside the hook on `EFT.Grenade.StartTimer`.
  2. The hook is INSTALLED, not merely written.
  3. `_timeSpent` is written in exactly one place -- the hook -- and it is
     written as `delay * (1 - multiplier)`, which is the age that makes the
     game's own arithmetic land on `multiplier * ExplDelay`.
  4. The contact knob writes the game's own `_needExplodeByContact`.
  5. The hider disables the renderers.
  6. The throw knob rewrites the velocity toward the target and KEEPS the
     speed, so it is the same throw aimed elsewhere.
  7. The visibility table is not inside the raid branch.
  8. The grenade group is the last block of config values in the header.
  9. The hider's AI half: `BotBewareGrenade.AddGrenadeDanger` is hooked, the
     hook drops only the player's own grenades and drops them BEFORE the
     original is called, the original receives the caller's arguments
     unchanged, and the toggle is published for the hook to read.

WHY COMMENTS ARE EXEMPT
=======================

Checks 1, 3, 4, 5, 6 and the hider-hook checks look for identifiers that
this file's own prose also uses, so they run against COMMENT-STRIPPED
source. A checker that matches its own explanation and calls it a hit is
the failure mode this repository has paid for before; `test_profile_path.py`
exists because of it.

NEGATIVE CONTROL
================

Every check is a function over TEXT, so the negative control feeds it a
doctored copy of the same text and asserts the check goes red. Nothing here
mutates the shared tree, which is the failure mode the canary tests in this
repo had to work around: a control that edits a source file races every other
session reading it.
"""

import re
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
PROBE = REPO / "TarkovAddons" / "module" / "grenade_throw_probe.h"
AIMBOT_H = REPO / "TarkovAddons" / "module" / "impl" / "AimbotModule.h"
AIMBOT_CPP = REPO / "TarkovAddons" / "module" / "impl" / "AimbotModule.cpp"
COMMON_HOOKS_CPP = REPO / "TarkovAddons" / "module" / "common_hooks.cpp"
LANG = REPO / "TarkovAddons" / "lang"

LOCALES = [
    "br", "ch", "cs", "en", "es", "fr", "ge", "hu", "it", "jp", "kr", "pl",
    "po", "ro", "ru", "sk", "sr", "tu", "tw",
]


def strip_comments(text: str) -> str:
    """Remove C++ comments, keeping string literals.

    The point is that a check must not be able to pass on prose. A `//` inside
    a string literal would be mangled by this, and there is none in the files
    it is used on -- but the function says so rather than leaving the
    difference to be discovered.
    """
    out = []
    i = 0
    n = len(text)
    while i < n:
        c = text[i]
        if c == '"':
            j = i + 1
            while j < n and text[j] != '"':
                if text[j] == "\\":
                    j += 1
                j += 1
            out.append(text[i:j + 1])
            i = j + 1
            continue
        if c == "/" and i + 1 < n and text[i + 1] == "/":
            j = text.find("\n", i)
            i = n if j < 0 else j
            continue
        if c == "/" and i + 1 < n and text[i + 1] == "*":
            j = text.find("*/", i + 2)
            i = n if j < 0 else j + 2
            continue
        out.append(c)
        i += 1
    return "".join(out)


def read(path: Path) -> str:
    return path.read_text(encoding="utf-8")


# ---- the checks ----------------------------------------------------------


def check_fuse_is_a_multiplier(cpp: str) -> bool:
    """The slider is a multiple of the grenade's own fuse, 0.1x .. 2.0x."""
    m = re.search(
        r"grenade_fuse\(conf\(new FloatSliderEditableValue\(([^)]*)\)\)\)",
        strip_comments(cpp))
    if not m:
        return False
    args = [a.strip() for a in m.group(1).split(",")]
    if len(args) < 3:
        return False
    # default, min, max
    return args[0] == "1.f" and args[1] == "0.1f" and args[2] == "2.f"


def check_fuse_is_applied_in_the_timer_hook(probe: str) -> bool:
    """The multiplier is applied inside the hook on StartTimer."""
    code = strip_comments(probe)
    if "hk_grenade_start_timer" not in code:
        return False
    m = re.search(r"inline void hk_grenade_start_timer\(.*?\n    \}", code, re.S)
    if not m:
        return False
    body = m.group(0)
    return "g_fuse_multiplier" in body and "set_grenade_age" in body


def check_hook_is_installed(cpp: str) -> bool:
    """The hook is installed on EFT.Grenade.StartTimer."""
    code = strip_comments(cpp)
    return bool(re.search(
        r"hook_method_deferred\(\s*grenade_class\s*,\s*\"StartTimer\"\s*,\s*0\s*,", code))


def check_time_spent_written_once_in_the_hook(probe: str) -> bool:
    """The age is written in exactly one place: the hook.

    A second write would be the old no-op back: writing the age after the
    timer has been given its duration changes nothing, and if it is written
    somewhere else as well then one of the two is the no-op.
    """
    code = strip_comments(probe)
    # The definition and exactly one call.
    if len(re.findall(r"set_grenade_age\(", code)) != 2:
        return False
    m = re.search(r"inline void hk_grenade_start_timer\(.*?\n    \}", code, re.S)
    if not m:
        return False
    return "set_grenade_age" in m.group(0)


def check_age_is_scaled_by_the_multiplier(probe: str) -> bool:
    """The age written is `delay * (1 - multiplier)`.

    That is the only value that makes the game's own
    `remaining = ExplDelay - _timeSpent` land on `multiplier * ExplDelay`.
    """
    code = strip_comments(probe)
    return bool(re.search(
        r'delay\s*\*\s*\(\s*1\.f\s*-\s*g_fuse_multiplier\s*\)', code))


def check_contact_uses_the_games_flag(probe: str) -> bool:
    """The contact knob writes EFT.Grenade._needExplodeByContact."""
    code = strip_comments(probe)
    return bool(re.search(
        r'set_grenade_field_bool\(\s*\w+\s*,\s*"_needExplodeByContact"\s*,\s*true\s*\)',
        code))


def _tune_grenades_body(probe: str) -> str:
    """The body of tune_grenades, comments stripped.

    The per-frame walk is one function, and the file has other functions with
    a similar shape, so the check below is about THIS one.
    """
    code = strip_comments(probe)
    m = re.search(r"inline void tune_grenades\(.*?\n    \}", code, re.S)
    return m.group(0) if m else ""


def _detonate_body(probe: str) -> str:
    """The body of detonate_on_contact, comments stripped."""
    code = strip_comments(probe)
    m = re.search(r"inline bool detonate_on_contact\(.*?\n    \}", code, re.S)
    return m.group(0) if m else ""


def check_contact_flag_is_written_once_and_only_on_a_landing(probe: str) -> bool:
    """The contact flag is written in ONE place, and it is the landing path.

    THE DEFECT THIS EXISTS TO KEEP FIXED
    ====================================

    EFT.Grenade._needExplodeByContact is not a switch that arms a feature.
    The game's own disassembly writes it in exactly one place --
    ProcessContactExplodeCollision, at the END of the game's own
    contact-explosion decision -- and reads it in exactly one place,
    LateUpdate, which detonates the grenade when it sees it. So the byte
    means "the contact already counted, blow it up".

    The first version of this knob wrote it on every live grenade every
    frame, which is not "arm the feature" but "the contact already
    counted": the grenade was gone on the next LateUpdate, in mid-air,
    with no contact at all. That is the report of "the nade explodes
    immediately", and it is why the fuse could never be tested.

    So: one write, and it is in the landing path.
    """
    code = strip_comments(probe)
    writes = re.findall(
        r'set_grenade_field_bool\(\s*\w+\s*,\s*"_needExplodeByContact"\s*,\s*true\s*\)',
        code)
    if len(writes) != 1:
        return False
    if "_needExplodeByContact" not in _detonate_body(probe):
        return False
    # And the per-frame walk must not write it at all.
    return "_needExplodeByContact" not in _tune_grenades_body(probe)


def check_landing_test_gates_the_detonation(probe: str) -> bool:
    """The flag is written only after a landing has been detected."""
    body = _tune_grenades_body(probe)
    if not body:
        return False
    return "contact_arrested(" in body and "detonate_on_contact(" in body


def check_landing_test_is_about_the_fall(probe: str) -> bool:
    """The landing test is a physical one: a fall that was arrested.

    A landing is a change in the VERTICAL motion -- the grenade was falling
    and now it is not. A test that asked only "did the velocity change"
    would fire on a grenade that hit a wall, and one that asked "is the
    speed zero" would fire on a grenade that is merely resting. The test
    has to be about the vertical component and about the grenade having
    been on its way DOWN.
    """
    code = strip_comments(probe)
    m = re.search(r"inline bool contact_arrested\(.*?\n    \}", code, re.S)
    if not m:
        return False
    body = m.group(0)
    if not re.search(r"prev_vy\s*<\s*-", body):
        return False
    if not re.search(r"vy\s*-\s*prev_vy", body):
        return False
    return "prev_vy" in body and "vy" in body


def check_a_grenade_is_detonated_once(probe: str) -> bool:
    """A grenade is detonated once, not once per frame.

    The walk has to SKIP a grenade it has already detonated, and it has to
    MARK it when it does. Both halves are needed: the mark without the skip
    is a flag nobody reads, and the skip without the mark means the grenade
    is never detonated at all.
    """
    body = _tune_grenades_body(probe)
    if not body:
        return False
    if not re.search(r"state\s*&&\s*state->armed", body):
        return False
    return "state->armed = true" in body


def check_the_knob_counters_reach_the_log(cpp: str) -> bool:
    """The grenade knobs' counters are printed.

    report_fuse, report_steer and report_hider all existed and were all
    never called, so every counter in the probe file stayed at zero and the
    log said nothing about any of the grenade knobs. A knob that does
    nothing and says nothing is the worst of both: from the log it is
    indistinguishable from a knob that works.

    The call lives at the raid-end edge (common_hooks.cpp set_in_raid(false)),
    not on a per-frame clock: the tallies are cumulative, so printing them once
    per raid carries the same information as printing them every 5 s without
    filling the log.
    """
    code = strip_comments(cpp)
    return "grenade_probe::report_knobs()" in code


def check_the_scope_is_decided_by_the_raid_id(probe: str) -> bool:
    """The knobs' scope is a raid-id comparison.

    Every grenade in the raid carries the raid id of whoever threw it, and
    so does the local player, so "is this mine" is a comparison of two ids
    from the same server-assigned space. A class check would not do it: the
    AI's grenades are the same class.
    """
    code = strip_comments(probe)
    if "get_RaidId" not in code:
        return False
    if "<PlayerRaidId>k__BackingField" not in code:
        return False
    m = re.search(r"inline ownership classify_grenade\(.*?\n    \}", code, re.S)
    if not m:
        return False
    body = m.group(0)
    if not re.search(r"owner\s*==\s*g_local_raid_id", body):
        return False
    return "ownership::ours" in body and "ownership::theirs" in body


def check_the_ownership_offsets_are_resolved_per_class(probe: str) -> bool:
    """The ownership offsets are resolved for the class at hand.

    The live list holds THROWABLES, not grenades: another human's grenades
    arrive as ObservedGrenade, which is a different class with its own
    layout, and reading EFT.Grenade's offsets on one of those reads
    whatever happens to be at 0x90 in a different object.
    """
    code = strip_comments(probe)
    return bool(re.search(r"resolve_ownership_fields\(grenade->klass\)", code))


def check_the_contact_walk_skips_foreign_grenades(probe: str) -> bool:
    """The contact walk touches only the player's own grenades.

    A world-scoped contact knob detonates the AI's nades when THEY land,
    which changes the fight rather than the player's own throw.
    """
    body = _tune_grenades_body(probe)
    if not body:
        return False
    return bool(re.search(
        r"classify_counted\(grenade\)\s*!=\s*ownership::ours", body))


def check_the_fuse_hook_skips_foreign_grenades(probe: str) -> bool:
    """The fuse hook touches only the player's own grenades.

    The hook is on EFT.Grenade, which is the class the AI's grenades are
    too, so a world-scoped multiplier scales the AI's fuses as well.
    """
    code = strip_comments(probe)
    m = re.search(r"inline void hk_grenade_start_timer\(.*?\n    \}", code, re.S)
    if not m:
        return False
    return "ownership::ours" in m.group(0)


def check_the_steer_skips_foreign_grenades(probe: str) -> bool:
    """The steer touches only the player's own grenades.

    The steer aims a grenade at the aimbot's target, which is the player's
    enemy -- and the AI's enemy is the PLAYER.
    """
    code = strip_comments(probe)
    m = re.search(r"inline void steer_new_grenades\(.*?\n    \}", code, re.S)
    if not m:
        return False
    return "ownership::ours" in m.group(0)


def check_the_local_player_is_published(cpp: str) -> bool:
    """The aimbot publishes the local player.

    Without the local player there is no local raid id, so the scope has
    nothing to compare against and every grenade is unidentifiable.
    """
    code = strip_comments(cpp)
    return "grenade_probe::publish_local_player(" in code


def check_hider_disables_renderers(probe: str) -> bool:
    """The hider turns the renderers off."""
    code = strip_comments(probe)
    return bool(re.search(r'set_enabled\(\s*\w+\s*,\s*false\s*,\s*mi\s*\)', code))


def _add_grenade_danger_hook_body(probe: str) -> str:
    """The body of the AddGrenadeDanger hook, comments stripped."""
    code = strip_comments(probe)
    m = re.search(r"inline void hk_add_grenade_danger\(.*?\n    \}", code, re.S)
    return m.group(0) if m else ""


def check_the_hider_hook_is_installed(cpp: str) -> bool:
    """The hider's AI half is a hook on BotBewareGrenade.AddGrenadeDanger.

    The AI is told about a throw by this method, not shown the mesh, so the
    renderer walk cannot be the whole knob. A hook that is written and never
    installed is a function nobody calls.
    """
    code = strip_comments(cpp)
    return bool(re.search(
        r'hook_method_deferred\(\s*beware_grenade_class\s*,\s*"AddGrenadeDanger"\s*,\s*2\s*,',
        code))


def check_the_hider_mutes_only_the_players_grenades(probe: str) -> bool:
    """The hook drops the player's own throw, and drops it BEFORE the relay.

    The return has to come before the call to the trampoline: a hook that
    classifies the grenade and then calls the original anyway changes
    nothing, and that is exactly the shape a no-op would have.
    """
    body = _add_grenade_danger_hook_body(probe)
    if not body:
        return False
    mute = body.find("ownership::ours")
    relay = body.find("o_add_grenade_danger(")
    if mute < 0 or relay < 0:
        return False
    return mute < relay and "return;" in body[mute:relay]


def check_the_hider_hook_relays_everything_else(probe: str) -> bool:
    """The original is called with the caller's own arguments, unchanged.

    The hook is inside the game's throw dispatch, so the relay is the
    difference between "mutes one grenade" and "corrupts every throw". The
    arguments must be forwarded as received.
    """
    body = _add_grenade_danger_hook_body(probe)
    if not body:
        return False
    return bool(re.search(
        r"o_add_grenade_danger\(\s*self\s*,\s*danger\s*,\s*grenade\s*,\s*mi\s*\)",
        body))


def check_the_hider_ai_toggle_is_published(cpp: str) -> bool:
    """The aimbot publishes the toggle the hook reads.

    The hook runs on the game's thread at the game's moment, so the value it
    acts on has to be published; if nothing publishes it, the hook is inert.
    """
    code = strip_comments(cpp)
    return "grenade_probe::g_hider_ai = grenade_hider->get_value()" in code


def check_throw_keeps_the_speed(probe: str) -> bool:
    """The throw knob redirects the grenade and keeps the speed.

    A redirect that kept the magnitude would be a different throw; a redirect
    that kept the direction would be nothing at all.
    """
    code = strip_comments(probe)
    m = re.search(r"inline bool steer_grenade\(.*?\n    \}", code, re.S)
    if not m:
        return False
    body = m.group(0)
    return ("get_velocity" in body and "set_velocity" in body
            and re.search(r"direction\s*\*\s*speed", body) is not None)


def check_throw_aims_at_the_target(probe: str) -> bool:
    """The new direction comes from the target, not from a constant."""
    code = strip_comments(probe)
    m = re.search(r"inline bool steer_grenade\(.*?\n    \}", code, re.S)
    if not m:
        return False
    return "target - pos" in m.group(0)


def _application_update_body(cpp: str) -> str:
    """The body of AimbotModule::application_update, comments stripped.

    The check below is about ONE function. The file has other `is_in_raid`
    tests in it, and a whole-file search would compare the table against the
    wrong one.
    """
    code = strip_comments(cpp)
    start = code.find("void AimbotModule::application_update")
    if start < 0:
        return ""
    end = code.find("void AimbotModule::", start + 10)
    return code[start:end if end > 0 else len(code)]


def check_visibility_table_is_not_in_the_raid_branch(cpp: str) -> bool:
    """The mode -> option table runs whether or not a raid is running.

    The table is the `apply(...)` calls. If the last one comes after the
    `if (!game_state::is_in_raid)` line, the table is inside that branch (or
    after the whole function), and the card stops following the mode outside
    a raid.
    """
    body = _application_update_body(cpp)
    if not body:
        return False
    applies = [m.start() for m in re.finditer(r"^\s*apply\(", body, re.M)]
    if not applies:
        return False
    branch = body.find("if (!game_state::is_in_raid)")
    if branch < 0:
        return False
    return max(applies) < branch


def check_grenade_group_is_last(header: str) -> bool:
    """The grenade knobs are the last config values in the header.

    The card is a walk over the config values in DECLARATION order, so this
    is the order the user sees.
    """
    code = strip_comments(header)
    members = [(m.start(), m.group(1)) for m in re.finditer(
        r"^\s*\w+Value\s*\*\s*(\w+)\s*=\s*nullptr\s*;", code, re.M)]
    if len(members) < 5:
        return False
    names = [name for _, name in members]
    grenade = ["sep_grenade", "section_grenade", "grenade_hider",
               "grenade_explode_on_landing", "grenade_fuse",
               "grenade_throw_at_enemy"]
    for name in grenade:
        if name not in names:
            return False
    # The grenade block is the tail of the list, in this order.
    return names[-len(grenade):] == grenade


class GrenadeKnobs(unittest.TestCase):
    def test_fuse_is_a_multiplier_not_a_number_of_seconds(self):
        self.assertTrue(
            check_fuse_is_a_multiplier(read(AIMBOT_CPP)),
            "the fuse knob must be a 0.1x..2.0x multiple of the grenade's own "
            "fuse, defaulting to 1.0")

    def test_fuse_is_applied_inside_the_timer_hook(self):
        self.assertTrue(
            check_fuse_is_applied_in_the_timer_hook(read(PROBE)),
            "the fuse must be applied in the hook on EFT.Grenade.StartTimer, "
            "because the game's countdown duration is fixed when the timer "
            "starts and cannot be changed afterwards")

    def test_the_hook_is_installed(self):
        self.assertTrue(
            check_hook_is_installed(read(AIMBOT_CPP)),
            "the StartTimer hook must be installed, or the fuse knob is a "
            "function nobody calls")

    def test_the_age_is_written_once_and_only_in_the_hook(self):
        self.assertTrue(
            check_time_spent_written_once_in_the_hook(read(PROBE)),
            "`_timeSpent` must be written in exactly one place -- the hook -- "
            "or one of the writes is the no-op this knob already was once")

    def test_the_age_is_scaled_by_the_multiplier(self):
        self.assertTrue(
            check_age_is_scaled_by_the_multiplier(read(PROBE)),
            "the age must be `delay * (1 - multiplier)`, which is what makes "
            "the game's own `ExplDelay - _timeSpent` land on the requested "
            "fuse")

    def test_contact_uses_the_games_own_flag(self):
        self.assertTrue(
            check_contact_uses_the_games_flag(read(PROBE)),
            "the contact knob must write EFT.Grenade._needExplodeByContact")

    def test_the_contact_flag_is_written_once_and_only_on_a_landing(self):
        self.assertTrue(
            check_contact_flag_is_written_once_and_only_on_a_landing(read(PROBE)),
            "the contact flag must be written in exactly one place -- the "
            "landing path -- because the game reads that byte and detonates "
            "the grenade, so writing it every frame detonates it in mid-air")

    def test_the_detonation_is_gated_on_a_landing(self):
        self.assertTrue(
            check_landing_test_gates_the_detonation(read(PROBE)),
            "the flag must only be written after a landing has been detected")

    def test_the_landing_test_is_about_the_fall(self):
        self.assertTrue(
            check_landing_test_is_about_the_fall(read(PROBE)),
            "the landing test must be about the vertical motion being "
            "arrested, so a wall or a ceiling is not a landing")

    def test_a_grenade_is_detonated_once(self):
        self.assertTrue(
            check_a_grenade_is_detonated_once(read(PROBE)),
            "a grenade must be detonated once, not once per frame")

    def test_the_knob_counters_reach_the_log(self):
        self.assertTrue(
            check_the_knob_counters_reach_the_log(read(COMMON_HOOKS_CPP)),
            "the grenade knobs' counters must be printed, or the log cannot "
            "tell a working knob from an inert one")

    def test_the_scope_is_decided_by_the_raid_id(self):
        self.assertTrue(
            check_the_scope_is_decided_by_the_raid_id(read(PROBE)),
            "the knobs' scope must be the raid id comparison, because the "
            "AI's grenades are the same class as the player's")

    def test_the_ownership_offsets_are_resolved_per_class(self):
        self.assertTrue(
            check_the_ownership_offsets_are_resolved_per_class(read(PROBE)),
            "the ownership offsets must be resolved for the class at hand, "
            "because the live list holds throwables and not only grenades")

    def test_the_contact_walk_skips_foreign_grenades(self):
        self.assertTrue(
            check_the_contact_walk_skips_foreign_grenades(read(PROBE)),
            "the contact walk must only touch the player's own grenades, or "
            "the AI's nades detonate when they land")

    def test_the_fuse_hook_skips_foreign_grenades(self):
        self.assertTrue(
            check_the_fuse_hook_skips_foreign_grenades(read(PROBE)),
            "the fuse hook must only touch the player's own grenades, or the "
            "AI's fuses are scaled too")

    def test_the_steer_skips_foreign_grenades(self):
        self.assertTrue(
            check_the_steer_skips_foreign_grenades(read(PROBE)),
            "the steer must only touch the player's own grenades, or the "
            "AI's nades are thrown at the player")

    def test_the_local_player_is_published(self):
        self.assertTrue(
            check_the_local_player_is_published(read(AIMBOT_CPP)),
            "the aimbot must publish the local player, or the scope has no "
            "local raid id to compare against")

    def test_the_hider_disables_the_renderers(self):
        self.assertTrue(
            check_hider_disables_renderers(read(PROBE)),
            "the hider must turn the grenade's renderers off")

    def test_the_hider_hook_is_installed(self):
        self.assertTrue(
            check_the_hider_hook_is_installed(read(AIMBOT_CPP)),
            "the hider must hook BotBewareGrenade.AddGrenadeDanger, because the "
            "AI is told about a throw rather than shown the mesh -- a renderer "
            "walk alone leaves an invisible grenade the bots still run from")

    def test_the_hider_mutes_only_the_players_grenades(self):
        self.assertTrue(
            check_the_hider_mutes_only_the_players_grenades(read(PROBE)),
            "the hook must drop only the player's own grenades, and must return "
            "before relaying: classifying and then calling the original anyway "
            "is a no-op wearing a hook")

    def test_the_hider_hook_relays_everything_else(self):
        self.assertTrue(
            check_the_hider_hook_relays_everything_else(read(PROBE)),
            "the hook must forward the caller's own arguments unchanged, or it "
            "corrupts every throw it was meant to pass through")

    def test_the_hider_ai_toggle_is_published(self):
        self.assertTrue(
            check_the_hider_ai_toggle_is_published(read(AIMBOT_CPP)),
            "the aimbot must publish the hider toggle, or the hook is inert")

    def test_the_throw_keeps_the_speed(self):
        self.assertTrue(
            check_throw_keeps_the_speed(read(PROBE)),
            "the throw knob must redirect the grenade at the speed it was "
            "thrown with")

    def test_the_throw_aims_at_the_target(self):
        self.assertTrue(
            check_throw_aims_at_the_target(read(PROBE)),
            "the new direction must come from the target's position")

    def test_the_card_updates_outside_a_raid(self):
        self.assertTrue(
            check_visibility_table_is_not_in_the_raid_branch(read(AIMBOT_CPP)),
            "the mode -> option table must not be inside the raid branch, or "
            "the card keeps the previous mode's options until the next raid")

    def test_the_grenade_knobs_are_last_in_the_card(self):
        self.assertTrue(
            check_grenade_group_is_last(read(AIMBOT_H)),
            "the grenade knobs must be the last config values in the header, "
            "because the card's order is the declaration order")

    def test_every_locale_has_the_keys(self):
        for locale in LOCALES:
            with self.subTest(locale=locale):
                text = read(LANG / f"{locale}.json")
                for key in ("grenade_sec", "grenade_hider_cb",
                            "grenade_explode_on_landing_cb", "grenade_fuse_itm",
                            "grenade_throw_at_enemy_cb"):
                    self.assertIn(f'"{key}"', text)


class NegativeControl(unittest.TestCase):
    """Every check must go red on a doctored copy of the same text."""

    def test_a_broken_fuse_slider_is_caught(self):
        broken = read(AIMBOT_CPP).replace(
            "FloatSliderEditableValue(1.f, 0.1f, 2.f, \"grenade_fuse_itm\")",
            "FloatSliderEditableValue(0.f, 0.f, 5.f, \"grenade_fuse_itm\")")
        self.assertFalse(check_fuse_is_a_multiplier(broken))

    def test_a_fuse_applied_outside_the_hook_is_caught(self):
        probe = read(PROBE)
        # The old no-op: the age written after the throw, in the per-frame walk.
        broken = probe.replace(
            "inline void tune_grenades(Il2CppObject* game_world, const bool explode_on_landing) {",
            "inline void tune_grenades(Il2CppObject* game_world, const bool explode_on_landing) {\n"
            "        set_grenade_age(game_world, 0.f);")
        self.assertFalse(check_time_spent_written_once_in_the_hook(broken))

    def test_an_unscaled_age_is_caught(self):
        broken = read(PROBE).replace(
            "delay * (1.f - g_fuse_multiplier)", "delay")
        self.assertFalse(check_age_is_scaled_by_the_multiplier(broken))

    def test_a_missing_hook_install_is_caught(self):
        broken = read(AIMBOT_CPP).replace(
            'hook_method_deferred(grenade_class, "StartTimer", 0,',
            'hook_method_deferred(grenade_class, "StartTimerX", 0,')
        self.assertFalse(check_hook_is_installed(broken))

    def test_the_old_every_frame_write_is_caught(self):
        """The bug: the flag written on every live grenade every frame."""
        broken = read(PROBE).replace(
            "            if (contact_arrested(state->prev_vy, vy)) {",
            "            if (true) {\n"
            "                set_grenade_field_bool(grenade, \"_needExplodeByContact\", true);")
        self.assertFalse(
            check_contact_flag_is_written_once_and_only_on_a_landing(broken))

    def test_a_second_write_of_the_flag_is_caught(self):
        broken = read(PROBE).replace(
            "    inline void report_fuse() {",
            "    inline void write_it_again(Il2CppObject* grenade) {\n"
            "        set_grenade_field_bool(grenade, \"_needExplodeByContact\", true);\n"
            "    }\n\n"
            "    inline void report_fuse() {")
        self.assertFalse(
            check_contact_flag_is_written_once_and_only_on_a_landing(broken))

    def test_an_ungated_detonation_is_caught(self):
        broken = read(PROBE).replace(
            "            if (contact_arrested(state->prev_vy, vy)) {",
            "            if (true) {")
        self.assertFalse(check_landing_test_gates_the_detonation(broken))

    def test_a_landing_test_that_ignores_the_fall_is_caught(self):
        broken = read(PROBE).replace(
            "        if (!(prev_vy < -kContactFallSpeed)) return false;",
            "        if (false) return false;")
        self.assertFalse(check_landing_test_is_about_the_fall(broken))

    def test_a_landing_test_that_ignores_the_change_is_caught(self):
        broken = read(PROBE).replace(
            "        return (vy - prev_vy) > kContactFallSpeed;",
            "        return true;")
        self.assertFalse(check_landing_test_is_about_the_fall(broken))

    def test_a_grenade_detonated_every_frame_is_caught(self):
        broken = read(PROBE).replace(
            "            if (state && state->armed) continue;",
            "            if (false) continue;")
        self.assertFalse(check_a_grenade_is_detonated_once(broken))

    def test_knob_counters_that_never_reach_the_log_are_caught(self):
        broken = read(COMMON_HOOKS_CPP).replace(
            "grenade_probe::report_knobs();", "/* grenade_probe::report_knobs(); */")
        self.assertFalse(check_the_knob_counters_reach_the_log(broken))

    def test_a_scope_without_the_id_comparison_is_caught(self):
        broken = read(PROBE).replace(
            "            return (owner == g_local_raid_id) ? ownership::ours : ownership::theirs;",
            "            return ownership::ours;")
        self.assertFalse(check_the_scope_is_decided_by_the_raid_id(broken))

    def test_ownership_offsets_assumed_across_classes_are_caught(self):
        broken = read(PROBE).replace(
            "resolve_ownership_fields(grenade->klass)", "g_own_class")
        self.assertFalse(check_the_ownership_offsets_are_resolved_per_class(broken))

    def test_a_world_scoped_contact_walk_is_caught(self):
        broken = read(PROBE).replace(
            "            if (classify_counted(grenade) != ownership::ours) {\n"
            "                ++g_fuse_foreign;",
            "            if (false) {\n"
            "                ++g_fuse_foreign;")
        self.assertFalse(check_the_contact_walk_skips_foreign_grenades(broken))

    def test_a_world_scoped_fuse_hook_is_caught(self):
        broken = read(PROBE).replace(
            "            if (classify_counted(instance) == ownership::ours) {",
            "            if (true) {")
        self.assertFalse(check_the_fuse_hook_skips_foreign_grenades(broken))

    def test_a_world_scoped_steer_is_caught(self):
        broken = read(PROBE).replace(
            "            if (classify_counted(grenade) != ownership::ours) {\n"
            "                ++g_steer_foreign;",
            "            if (false) {\n"
            "                ++g_steer_foreign;")
        self.assertFalse(check_the_steer_skips_foreign_grenades(broken))

    def test_an_unpublished_local_player_is_caught(self):
        broken = read(AIMBOT_CPP).replace(
            "grenade_probe::publish_local_player(local_player_store);",
            "/* grenade_probe::publish_local_player(local_player_store); */")
        self.assertFalse(check_the_local_player_is_published(broken))

    def test_a_visibility_table_inside_the_raid_branch_is_caught(self):
        body = _application_update_body(read(AIMBOT_CPP))
        branch = body.find("if (!game_state::is_in_raid)")
        first_apply = body.find("apply(")
        self.assertGreater(branch, 0)
        self.assertGreater(first_apply, 0)
        # Put the raid test where the table is, the way it was: the table
        # ends up inside the branch that only runs while a raid is running.
        doctored = (body[:first_apply] + "if (!game_state::is_in_raid) { "
                    + body[first_apply:])
        self.assertFalse(
            check_visibility_table_is_not_in_the_raid_branch(doctored))

    def test_a_grenade_group_that_is_not_last_is_caught(self):
        # A config value declared AFTER the grenade group puts something else
        # last in the card, which is the defect the ordering is there to stop.
        broken = read(AIMBOT_H).replace(
            "    CheckboxValue *grenade_throw_at_enemy = nullptr;",
            "    CheckboxValue *grenade_throw_at_enemy = nullptr;\n"
            "    CheckboxValue *aim_bone_extra = nullptr;")
        self.assertFalse(check_grenade_group_is_last(broken))

    def test_a_throw_that_drops_the_speed_is_caught(self):
        broken = read(PROBE).replace("direction * speed", "direction")
        self.assertFalse(check_throw_keeps_the_speed(broken))

    def test_a_contact_knob_that_writes_the_wrong_field_is_caught(self):
        broken = read(PROBE).replace('"_needExplodeByContact"', '"_someOtherFlag"')
        self.assertFalse(check_contact_uses_the_games_flag(broken))

    def test_a_missing_hider_hook_install_is_caught(self):
        broken = read(AIMBOT_CPP).replace(
            'hook_method_deferred(beware_grenade_class, "AddGrenadeDanger", 2,',
            'hook_method_deferred(beware_grenade_class, "AddGrenadeDangerX", 2,')
        self.assertFalse(check_the_hider_hook_is_installed(broken))

    def test_a_hider_hook_that_mutes_nothing_is_caught(self):
        broken = read(PROBE).replace(
            "if (own == ownership::ours) {", "if (false) {")
        self.assertFalse(check_the_hider_mutes_only_the_players_grenades(broken))

    def test_a_hider_hook_that_mutes_and_still_relays_is_caught(self):
        broken = read(PROBE).replace(
            "                ++g_hide_ai_muted;\n                return;",
            "                ++g_hide_ai_muted;")
        self.assertFalse(check_the_hider_mutes_only_the_players_grenades(broken))

    def test_a_hider_hook_that_loses_an_argument_is_caught(self):
        broken = read(PROBE).replace(
            "o_add_grenade_danger(self, danger, grenade, mi);",
            "o_add_grenade_danger(self, nullptr, grenade, mi);")
        self.assertFalse(check_the_hider_hook_relays_everything_else(broken))

    def test_an_unpublished_hider_toggle_is_caught(self):
        broken = read(AIMBOT_CPP).replace(
            "grenade_probe::g_hider_ai = grenade_hider->get_value();",
            "/* grenade_probe::g_hider_ai = grenade_hider->get_value(); */")
        self.assertFalse(check_the_hider_ai_toggle_is_published(broken))


if __name__ == "__main__":
    unittest.main()
