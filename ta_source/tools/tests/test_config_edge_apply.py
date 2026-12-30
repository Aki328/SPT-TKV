"""Config re-apply on edges: BotBehavior latch, Weather read-back.

Why this file exists. Both modules re-wrote their game fields every tick:
BotBehavior resolved 36+ field names per tick to assert values that (per
ISIL) no per-frame game writer ever resets, and Weather re-resolved and
re-stored six fields per tick although only weather events reset them.

The two shapes differ because the oracles differ:

  * BotGlobalsCoreSettings has no per-frame writer (ctor/Create write it,
    Update derives only SQRT fields) -- so a snapshot latch
    (core ptr + epoch + the 37 config values) applies once per change.
  * WeatherDebug IS rewritten on weather events (CopyParams + isEnabled
    cleared by SetWeatherForce/SetWeatherNodes) -- so Weather reads the
    live field back and writes only on mismatch. isEnabled read-back alone
    catches every event reset; a bridge LateUpdate writer, if active in a
    scene, is fought exactly as the old per-tick writes fought it.

No config-change notification exists in the config framework (values
change from widgets, hotkeys, loader and reset alike), so both shapes
poll -- but poll cheap scalars/state, not field resolution + stores.

Text/shape checks on comment-stripped source, with negative controls.
"""

import re
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
ADDONS = REPO / "TarkovAddons"
BOT_CPP = ADDONS / "module" / "impl" / "BotBehaviorModule.cpp"
BOT_H = ADDONS / "module" / "impl" / "BotBehaviorModule.h"
WEATHER_CPP = ADDONS / "module" / "impl" / "WeatherModule.cpp"

_COMMENT_BLOCK = re.compile(r"/\*.*?\*/", re.S)
_COMMENT_LINE = re.compile(r"//[^\n]*")


def stripped(text: str) -> str:
    return _COMMENT_LINE.sub("", _COMMENT_BLOCK.sub("", text))


def function_body(text: str, signature: str) -> str:
    m = re.search(re.escape(signature), text)
    if not m:
        raise AssertionError(f"function {signature!r} is missing")
    open_at = text.find("{", m.end())
    depth = 1
    i = open_at + 1
    while i < len(text) and depth:
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
        i += 1
    return text[open_at + 1:i - 1]


def assert_bot_latch(bot_cpp: str, bot_h: str) -> None:
    header = stripped(bot_h)
    assert re.search(r"struct\s+applied_snapshot\b", header), (
        "BotBehavior has no applied-snapshot latch struct")
    assert re.search(r"std::array<int,\s*7>", header), "snapshot int array is not 7 wide"
    assert re.search(r"std::array<float,\s*28>", header), "snapshot float array is not 28 wide"
    assert re.search(r"std::array<bool,\s*2>", header), "snapshot bool array is not 2 wide"

    body = function_body(stripped(bot_cpp), "void BotBehaviorModule::gameworld_update(")
    assert re.search(r"wanted\.core\s*==\s*applied_\.core", body), (
        "the bot tick does not key the latch on the Core instance")
    assert re.search(r"wanted\.epoch\s*==\s*applied_\.epoch", body), (
        "the bot latch is not epoch-keyed -- a recycled Core address in a "
        "new raid would be served the old raid's latch")
    settled = re.search(r"if\s*\([^)]*applied_\.valid[^)]*\)\s*(?:\{[^}]*\})?\s*return;", body, re.S)
    assert settled, "the bot tick has no settled early-out -- it re-applies every tick"
    assert re.search(r"applied_\s*=\s*wanted\s*;", body), (
        "the bot tick never latches the applied snapshot")

    clear = function_body(stripped(bot_cpp), "void BotBehaviorModule::clear_core_cache(")
    assert re.search(r"applied_\s*=", clear), (
        "clear_core_cache does not reset the latch -- a world boundary would "
        "keep the old Core's applied values")


def assert_weather_readback(weather_cpp: str) -> None:
    text = stripped(weather_cpp)
    function_body(text, "bool weather_read_float(")
    function_body(text, "bool weather_read_bool(")
    function_body(text, "bool weather_get_hour(")

    body = function_body(text, "void WeatherModule::gameworld_update(")
    assert re.search(r"if\s*\(!weather_read_bool\(debug[^)]*\)\s*\|\|\s*!live_enabled\)", body), (
        "isEnabled is written unconditionally -- a weather event clearing it "
        "would go unnoticed until... it would not: nothing re-reads it")
    pairs = re.findall(
        r"if\s*\(!weather_read_float\(debug[^)]*\)\s*\|\|\s*live\s*!=\s*wanted\)", body)
    assert len(pairs) >= 4, (
        f"only {len(pairs)} weather float(s) are read-back-guarded -- every "
        "float the card writes must compare live-vs-desired before storing")
    assert re.search(r"if\s*\(!weather_get_hour\(debug[^)]*\)\s*\|\|\s*live_hour\s*!=\s*hour\)", body), (
        "the hour is written without read-back")


class TestConfigEdgeApply(unittest.TestCase):
    def setUp(self):
        self.bot_cpp = BOT_CPP.read_text(encoding="utf-8", errors="replace")
        self.bot_h = BOT_H.read_text(encoding="utf-8", errors="replace")
        self.weather_cpp = WEATHER_CPP.read_text(encoding="utf-8", errors="replace")

    def test_bot_latch(self):
        assert_bot_latch(self.bot_cpp, self.bot_h)

    def test_weather_readback(self):
        assert_weather_readback(self.weather_cpp)

    # ---- negative controls

    def test_negative_control_bot_without_latch_is_caught(self):
        broken = re.sub(r"if\s*\([^)]*applied_\.valid[^)]*\)[^\n]*\n", "", self.bot_cpp, count=1)
        self.assertNotEqual(broken, self.bot_cpp)
        with self.assertRaises(AssertionError):
            assert_bot_latch(broken, self.bot_h)

    def test_negative_control_bot_latch_never_reset_is_caught(self):
        broken = self.bot_cpp.replace("applied_ = applied_snapshot{};", "", 1)
        self.assertNotEqual(broken, self.bot_cpp)
        with self.assertRaises(AssertionError):
            assert_bot_latch(broken, self.bot_h)

    def test_negative_control_weather_unconditional_write_is_caught(self):
        broken = self.weather_cpp.replace(
            "if (!weather_read_float(debug, \"_cloudDensity\"",
            "if (false && !weather_read_float(debug, \"_cloudDensity\"", 1)
        self.assertNotEqual(broken, self.weather_cpp)
        with self.assertRaises(AssertionError):
            assert_weather_readback(broken)

    def test_negative_control_weather_no_is_enabled_readback_is_caught(self):
        broken = self.weather_cpp.replace(
            "if (!weather_read_bool(debug,", "if (false && !weather_read_bool(debug,", 1)
        self.assertNotEqual(broken, self.weather_cpp)
        with self.assertRaises(AssertionError):
            assert_weather_readback(broken)


if __name__ == "__main__":
    unittest.main()
