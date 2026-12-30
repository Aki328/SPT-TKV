"""The item-db localization thread must wake on the game's locale-load event,
not on a Sleep poll -- and a timed-out ready wait must not burn the one-shot.

WHAT WAS THERE
--------------
`game_items::prewarm` spawned a detached thread that polled
`localization_locales_ready()` every Sleep(10) for up to 6 s, then -- on
timeout -- RETURNED with `localize_started` already latched true, so
localization never ran again for the life of the process. The plateau
re-run then slept a blind 1500 ms between full ~6000-key passes.

WHAT THE GAME OFFERS (measured in GameDump/135148982 disassembly)
-----------------------------------------------------------------
`EFT.LocalizationManager.UpdateLocales(localeId, dict, isMainLocale)` is the
choke point: `LocalizationLoader.<LoadLocale>d__1.MoveNext` awaits the
deserialized dictionary, calls UpdateLocales (which ConvertToLocale-builds a
COMPLETE Locale and inserts/merges it into _locales), then
UpdateApplicationLanguage. The `_onLocaleUpdatedEvent`/`AddLocaleUpdateListener`
pair fires only inside UpdateApplicationLanguage on a CULTURE CHANGE, so it
is not a load-complete signal; UpdateLocales-after-original is.

Each check below has a negative control: the source text is mutated IN MEMORY
and the check must report a problem. Comments are stripped before matching,
so no check can pass on a comment.
"""

from __future__ import annotations

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TA = ROOT / "TarkovAddons"

EFT_API_H = TA / "module" / "eft_api.h"
DB_H = TA / "module" / "game_item_db.h"
ITEM_MODULE_H = TA / "module" / "impl" / "ItemModule.h"
ALWAYS_ON_H = TA / "module" / "always_on.h"


def strip_comments(src: str) -> str:
    """Blank comments, leaving string literals intact (copied pattern)."""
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
        else:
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


def window(src: str, marker: str, size: int = 4000) -> str:
    i = src.find(marker)
    return "" if i < 0 else src[i:i + size]


# ---------------------------------------------------------------------------
# Checks: each takes source text, returns a list of problems ([] == pass).
# ---------------------------------------------------------------------------

def check_update_locales_hook(eft: str) -> list[str]:
    s = strip_comments(eft)
    problems = []
    if not re.search(r'hook_method_deferred\([^)]*"UpdateLocales"\s*,\s*3\s*,\s*hk_localization_update_locales',
                     s):
        problems.append("eft_api.h: no deferred hook on LocalizationManager.UpdateLocales "
                        "(3 declared args) -- the locale-load signal is never observed")
    if "install_localization_load_hook" not in s:
        problems.append("eft_api.h: install_localization_load_hook is not defined")
    return problems


def check_hook_notes_after_original(eft: str) -> list[str]:
    """The wake must come AFTER the original ran: before it, _locales has not
    yet been updated and the worker would wake to the old table."""
    s = strip_comments(eft)
    body = window(s, "hk_localization_update_locales(Il2CppObject*")
    if not body:
        return ["eft_api.h: hk_localization_update_locales hook body not found"]
    fwd = body.find("o_localization_update_locales(")
    note = body.find("note_localization_loaded(")
    problems = []
    if fwd < 0:
        problems.append("eft_api.h: the UpdateLocales hook never forwards to the original")
    if note < 0:
        problems.append("eft_api.h: the UpdateLocales hook never notes the load")
    if 0 <= fwd and 0 <= note and note < fwd:
        problems.append("eft_api.h: the load is noted BEFORE the original UpdateLocales ran -- "
                        "the worker wakes against the not-yet-updated _locales table")
    return problems


def check_wait_uses_generation(eft: str) -> list[str]:
    s = strip_comments(eft)
    problems = []
    wait_body = window(s, "bool wait_localization_loaded_since(")
    if not wait_body:
        problems.append("eft_api.h: wait_localization_loaded_since is not defined")
    else:
        if "wait_for" not in wait_body:
            problems.append("eft_api.h: the wait does not block on a condition variable "
                            "(wait_for) -- it is a poll in disguise")
        if "!=" not in wait_body.split("wait_for", 1)[-1]:
            problems.append("eft_api.h: the wait predicate never compares the load generation")
    note_body = window(s, "void note_localization_loaded(")
    if "notify_all" not in note_body:
        problems.append("eft_api.h: note_localization_loaded never wakes waiters (notify_all)")
    return problems


def check_latch_reset_on_timeout(db: str) -> list[str]:
    """A ready-wait timeout must re-arm localize_started: the latch is set
    before the thread spawns, so returning without resetting it burns the
    one-shot for the whole process."""
    s = strip_comments(db)
    body = window(s, "inline void prewarm(", 8000)
    if not body:
        return ["game_item_db.h: prewarm() not found"]
    if "localize_started.store(false" not in body:
        return ["game_item_db.h: prewarm never resets localize_started on the timeout "
                "path -- one slow locale load (>6 s) leaves raw names for the whole process"]
    return []


def check_worker_waits_on_event(db: str) -> list[str]:
    """Both waits in the detached thread (ready wait and plateau re-run gate)
    must be able to block on the load event via the injected wait_load."""
    s = strip_comments(db)
    body = window(s, "inline void prewarm(", 8000)
    if not body:
        return ["game_item_db.h: prewarm() not found"]
    problems = []
    if "wait_load" not in body:
        problems.append("game_item_db.h: prewarm never waits on wait_load -- the thread "
                        "still polls with Sleep")
    if body.count("wait_load(") < 2:
        problems.append("game_item_db.h: wait_load is called fewer than twice in prewarm -- "
                        "either the ready wait or the plateau gate still sleeps blind")
    return problems


def check_wiring(item_module: str, always_on: str) -> list[str]:
    problems = []
    im = strip_comments(item_module)
    call = window(im, "game_items::prewarm(", 600)
    if "localization_load_generation" not in call:
        problems.append("ItemModule.h: prewarm is not wired the load generation")
    if "wait_localization_loaded_since" not in call:
        problems.append("ItemModule.h: prewarm is not wired wait_localization_loaded_since")
    ao = strip_comments(always_on)
    if "install_localization_load_hook" not in ao:
        problems.append("always_on.h: install_localization_load_hook is never installed at boot")
    return problems


# ---------------------------------------------------------------------------
# Tests, each with its negative control.
# ---------------------------------------------------------------------------

class TestLocalizationLoadEvent(unittest.TestCase):
    def test_update_locales_is_hooked(self):
        self.assertEqual(check_update_locales_hook(read(EFT_API_H)), [])

    def test_control_no_hook_is_reported(self):
        doctored = read(EFT_API_H).replace('"UpdateLocales"', '"UpdateLocaleX"', 1)
        # the replace may hit a comment first; strip-then-replace is what the check sees
        doctored = strip_comments(doctored).replace("hk_localization_update_locales", "hk_gone")
        self.assertNotEqual(check_update_locales_hook(doctored), [])

    def test_hook_notes_after_original(self):
        self.assertEqual(check_hook_notes_after_original(read(EFT_API_H)), [])

    def test_control_note_before_forward_is_reported(self):
        src = strip_comments(read(EFT_API_H))
        body_start = src.find("hk_localization_update_locales(Il2CppObject*")
        self.assertGreaterEqual(body_start, 0)
        seg = src[body_start:body_start + 4000]
        fwd = seg.find("o_localization_update_locales(")
        note = seg.find("note_localization_loaded(")
        self.assertGreater(fwd, 0)
        self.assertGreater(note, 0)
        doctored = src[:body_start] + seg[:fwd] + "note_localization_loaded();\n" + seg[fwd:note] + seg[note + len("note_localization_loaded("):] + src[body_start + 4000:]
        self.assertNotEqual(check_hook_notes_after_original(doctored), [])

    def test_wait_uses_generation(self):
        self.assertEqual(check_wait_uses_generation(read(EFT_API_H)), [])

    def test_control_poll_instead_of_wait_is_reported(self):
        doctored = strip_comments(read(EFT_API_H)).replace("wait_for", "Sleep")
        self.assertNotEqual(check_wait_uses_generation(doctored), [])

    def test_latch_reset_on_timeout(self):
        self.assertEqual(check_latch_reset_on_timeout(read(DB_H)), [])

    def test_control_burned_latch_is_reported(self):
        doctored = read(DB_H).replace("localize_started.store(false", "localize_started.store(true", 1)
        self.assertNotEqual(check_latch_reset_on_timeout(doctored), [])

    def test_worker_waits_on_event(self):
        self.assertEqual(check_worker_waits_on_event(read(DB_H)), [])

    def test_control_blind_sleep_is_reported(self):
        doctored = read(DB_H).replace("wait_load(", "Sleep(")
        self.assertNotEqual(check_worker_waits_on_event(doctored), [])

    def test_wiring(self):
        self.assertEqual(check_wiring(read(ITEM_MODULE_H), read(ALWAYS_ON_H)), [])

    def test_control_unwired_is_reported(self):
        doctored = read(ITEM_MODULE_H).replace("wait_localization_loaded_since", "gone")
        self.assertNotEqual(check_wiring(doctored, read(ALWAYS_ON_H)), [])


if __name__ == "__main__":
    unittest.main()
