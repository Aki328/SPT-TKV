"""The item db build is event-triggered; its heal path must be bounded and
its build must be serialized.

THE SHAPE
---------
Producer: `hk_init_level` (GameWorld.InitLevel hook, always-on) captures the
ItemFactory, calls the original so the template dictionary populates, then
`game_items::prewarm` builds. That edge is the event.

Two defects lived in the fallback:

1. `snapshot()`'s lazy retry used `g_last_build_fail_ms != 0` as a PERMANENT
   latch: the first failed attempt stored a timestamp and every later call
   returned the empty snapshot without retrying -- until the next raid's
   prewarm. The build comment ("keep retrying") described behaviour the
   code did not have. A heal must be interval-bounded: retry only when the
   factory has been captured and the interval since the last attempt has
   elapsed.

2. `build()` had no mutex. prewarm builds on the game thread while
   snapshot() could build on the render thread -- two concurrent
   enumerations publishing over each other.

Negative controls mutate the source IN MEMORY; comments are stripped first,
so no check can pass on a comment.
"""

from __future__ import annotations

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TA = ROOT / "TarkovAddons"
DB_H = TA / "module" / "game_item_db.h"


def strip_comments(src: str) -> str:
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


def window(src: str, marker: str, size: int = 3000) -> str:
    i = src.find(marker)
    return "" if i < 0 else src[i:i + size]


def check_build_is_serialized(db: str) -> list[str]:
    s = strip_comments(db)
    body = window(s, "inline void build() {", 1200)
    if not body:
        return ["game_item_db.h: build() not found"]
    problems = []
    if "g_build_mutex" not in body:
        problems.append("game_item_db.h: build() never takes g_build_mutex -- prewarm "
                        "(game thread) and snapshot() (render thread) can enumerate "
                        "and publish concurrently")
    # double-checked flag: a second g_built load inside build() itself
    if body.count("g_built.load") < 1:
        problems.append("game_item_db.h: build() does not re-check g_built after taking "
                        "the lock -- a queued second build re-enumerates a built db")
    return problems


def check_heal_is_interval_bounded(db: str) -> list[str]:
    s = strip_comments(db)
    body = window(s, "inline db_snapshot_ptr snapshot() {", 2000)
    if not body:
        return ["game_item_db.h: snapshot() not found"]
    problems = []
    if "kBuildRetryIntervalMs" not in body:
        problems.append("game_item_db.h: snapshot() heal has no kBuildRetryIntervalMs bound")
    if not re.search(r"-\s*last\s*>=", body):
        problems.append("game_item_db.h: snapshot() heal never compares elapsed time "
                        "(now - last >= interval) -- the old permanent != 0 latch is back")
    if "game_state::item_factory" not in body:
        problems.append("game_item_db.h: snapshot() heal attempts builds before the "
                        "factory is captured ( guaranteed-fail attempts)")
    return problems


class TestItemDbBuildEvent(unittest.TestCase):
    def test_build_is_serialized(self):
        self.assertEqual(check_build_is_serialized(read(DB_H)), [])

    def test_control_unlocked_build_is_reported(self):
        doctored = read(DB_H).replace("g_build_mutex", "g_publish_mutex")
        self.assertNotEqual(check_build_is_serialized(doctored), [])

    def test_heal_is_interval_bounded(self):
        self.assertEqual(check_heal_is_interval_bounded(read(DB_H)), [])

    def test_control_permanent_latch_is_reported(self):
        doctored = read(DB_H).replace("kBuildRetryIntervalMs", "kGoneMs")
        self.assertNotEqual(check_heal_is_interval_bounded(doctored), [])


if __name__ == "__main__":
    unittest.main()
