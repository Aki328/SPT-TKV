"""The empty switch scan retries on a backoff, and not at all outside a raid.

WHY THIS FILE EXISTS. `unity::find_objects_of_type(EFT.Interactive.Switch, true)` is a
scene-wide walk and measured ~160 ms per call in the 2026-11-04 capture:

    381 calls, 62.0 s of the trace, p50 160.7 ms, p90 168.7 ms
    367 of the 380 inter-call gaps were 2.0 s  <- the retry-empty path

So the cost was not the once-per-location scan; it was a flat 2 s retry that fires on
every map with no switches (or before they stream in), 367 times in 2.1 h. Each retry
is a visible frame hitch, which is why this is worth a test rather than a comment.

TWO PROPERTIES, and both are easy to lose in a later edit:

  1. The wait GROWS while the scan stays empty, from a base to a cap. A literal 2 s in
     the comparison is the defect coming back.
  2. The scan does not run outside a raid. A hideout or menu session can sit still for
     hours, and the ladder's own cap would then fire every 30 s forever -- the fix for
     a raid hitch must not become a menu hitch.

AND A THIRD, measured the same day on factory4_day: backing off is not enough, because
the CAP never stops. That raid paid 20 empty scans (61.5 ms mean) in 14 minutes -- one
walk every 30 s at the cap for a map that has no switches at all. So the retries are
BOUNDED, and the budget is returned by a hit, a new location and a new raid.

Kept honest by comments and string literals being blanked before matching, and by
negative controls that re-introduce each half of every defect.
"""

from __future__ import annotations

import re
from pathlib import Path

import pytest

IMPL = Path(__file__).resolve().parents[2] / "TarkovAddons" / "module" / "impl"
CPP = IMPL / "EspModule.cpp"
HEADER = IMPL / "EspModule.h"

_COMMENTS_AND_LITERALS = re.compile(
    r'"(?:\\.|[^"\\])*"'
    r"|'(?:\\.|[^'\\])*'"
    r"|/\*.*?\*/"
    r"|//[^\n]*",
    re.DOTALL,
)


def code_only(text: str) -> str:
    out, pos = [], 0
    for m in _COMMENTS_AND_LITERALS.finditer(text):
        out.append(text[pos:m.start()])
        out.append(" " * (m.end() - m.start()))
        pos = m.end()
    out.append(text[pos:])
    return "".join(out)


def function_body(src: str, name: str) -> str:
    code = code_only(src)
    m = re.search(r"\b" + re.escape(name) + r"\s*\([^;{]*\)\s*(?:const\s*)?(?:override\s*)?\{", code)
    if not m:
        pytest.fail(f"{name}() definition not found")
    start = m.end() - 1
    depth = 0
    for i in range(start, len(code)):
        if code[i] == "{":
            depth += 1
        elif code[i] == "}":
            depth -= 1
            if depth == 0:
                return code[start + 1:i]
    pytest.fail(f"{name}() braces unbalanced")


def switch_block(cpp_src: str) -> str:
    """The `if (need_switches)` block, from its condition to the per-tick refresh.

    Anchored on `need_switches` and cut at the refresh loop rather than at the block's
    closing brace: the scan and its scheduler are what this file is about, and the
    brace needs a real parser to find.
    """
    code = code_only(cpp_src)
    start = code.find("const bool need_switches")
    if start < 0:
        pytest.fail("the switch scan no longer starts at `const bool need_switches`")
    end = code.find("temp_switches.reserve", start)
    if end < 0:
        pytest.fail("the switch block no longer ends at `temp_switches.reserve`")
    return code[start:end]


def constant(header_src: str, name: str) -> int:
    m = re.search(rf"\b{re.escape(name)}\s*=\s*(\d+)", code_only(header_src))
    if not m:
        pytest.fail(f"{name} is no longer a literal, so the cadence cannot be read")
    return int(m.group(1))


def assert_backoff(cpp_src: str, header_src: str) -> None:
    block = switch_block(cpp_src)
    base = constant(header_src, "kSwitchRetryBaseMs")
    cap = constant(header_src, "kSwitchRetryCapMs")

    # A retry is a ~160 ms stall, so the base must not be shorter than a second; and a
    # cap that barely exceeds the base is the flat timer with extra steps.
    assert base >= 1000, f"kSwitchRetryBaseMs={base} ms retries far too eagerly"
    assert cap >= 4 * base, (
        f"kSwitchRetryCapMs={cap} is not meaningfully above kSwitchRetryBaseMs={base}; "
        "the ladder would reach its ceiling after one step"
    )

    # The due-time comparison must read the member, not a literal.
    assert re.search(r"switch_last_scan_ms_\s*\)\s*>\s*switch_retry_interval_ms_", block), (
        "the retry due-time is not measured against switch_retry_interval_ms_ -- a "
        "literal interval here is the 2 s hitch coming back"
    )
    assert not re.search(r"switch_last_scan_ms_\s*\)\s*>\s*\d", block), (
        "the retry due-time still compares against a literal interval"
    )

    # Growth, and the cap it grows to.
    assert re.search(
        r"switch_retry_interval_ms_\s*=\s*\(\s*std::min\s*\)\s*\(\s*"
        r"switch_retry_interval_ms_\s*\*\s*2\s*,\s*kSwitchRetryCapMs\s*\)",
        block,
    ), "the empty retry does not double the wait, capped at kSwitchRetryCapMs"

    # A hit resets the ladder -- in the scan block and, for a same-map re-raid, at the
    # raid edge.
    assert re.search(r"if\s*\(\s*switch_scan_found_any_\s*\)\s*\{\s*"
                     r"switch_retry_interval_ms_\s*=\s*kSwitchRetryBaseMs\s*;", block), (
        "a successful scan does not reset the backoff, so a map that streams in late "
        "would keep its stretched interval"
    )
    edge = function_body(cpp_src, "application_update")
    assert "switch_retry_interval_ms_ = kSwitchRetryBaseMs;" in edge, (
        "the raid edge does not reset the backoff; a same-map re-raid would inherit "
        "the cap the previous raid climbed to"
    )

    # And the whole scan is gated on being in a raid.
    assert re.search(r"if\s*\(\s*switch_in_raid\s*&&", block), (
        "the switch scan is not gated on `switch_in_raid`. Outside a raid there are no "
        "exfils, and the ladder's cap would otherwise scan every 30 s for hours in the "
        "hideout or the menu"
    )
    assert re.search(r"switch_in_raid\s*=\s*game_state::is_in_raid\b", block), (
        "`switch_in_raid` is not read from game_state::is_in_raid"
    )

    # The retries are BOUNDED. A ladder that only backs off still walks once per cap
    # forever, which is what a switchless map paid for a whole raid (factory4_day,
    # 2026-11-04: 20 empty scans, one every 30 s).
    retries = constant(header_src, "kSwitchEmptyScanRetries")
    assert retries >= 3, (
        f"kSwitchEmptyScanRetries={retries} is too few for a scene that streams in late"
    )
    assert re.search(r"switch_empty_scans_\s*<\s*kSwitchEmptyScanRetries", block), (
        "the retry budget is not consulted; an empty scan still retries at the cap forever"
    )
    assert re.search(r"\+\+\s*switch_empty_scans_", block), (
        "an empty retry is never counted, so the budget can never be spent"
    )
    # Every edge that gives the retries back: a hit, a new location, a new raid.
    assert re.search(r"if\s*\(\s*switch_scan_found_any_\s*\)\s*\{[^}]*"
                     r"switch_empty_scans_\s*=\s*0\s*;", block), (
        "a successful scan does not return the retry budget"
    )
    assert re.search(r"if\s*\(\s*switch_location_flipped\s*\)\s*\{[^}]*"
                     r"switch_empty_scans_\s*=\s*0\s*;", block), (
        "a location flip does not return the retry budget; the next map would be left "
        "unscanned after inheriting the previous map's spent retries"
    )
    assert "switch_empty_scans_ = 0;" in edge, (
        "the raid edge does not return the retry budget; a same-map re-raid would never "
        "retry after the previous raid spent it"
    )


def test_switch_scan_backs_off_and_stays_in_raid():
    assert_backoff(
        CPP.read_text(encoding="utf-8", errors="replace"),
        HEADER.read_text(encoding="utf-8", errors="replace"),
    )


def test_negative_control_flat_two_second_retry_fails():
    """The shipped defect: a flat 2 s retry that the ladder replaced."""
    src = CPP.read_text(encoding="utf-8", errors="replace")
    src = src.replace(
        "(now - switch_last_scan_ms_) > switch_retry_interval_ms_",
        "(now - switch_last_scan_ms_) > 2000",
    )
    with pytest.raises(AssertionError):
        assert_backoff(src, HEADER.read_text(encoding="utf-8", errors="replace"))


def test_negative_control_no_growth_fails():
    """Doubling removed: a member interval that never changes is still a flat timer."""
    src = CPP.read_text(encoding="utf-8", errors="replace")
    src = src.replace(
        "switch_retry_interval_ms_ = (std::min)(switch_retry_interval_ms_ * 2, kSwitchRetryCapMs);",
        "switch_retry_interval_ms_ = kSwitchRetryBaseMs;",
    )
    with pytest.raises(AssertionError):
        assert_backoff(src, HEADER.read_text(encoding="utf-8", errors="replace"))


def test_negative_control_unconditional_scan_fails():
    """No in-raid gate: the hideout would keep scanning at the cap forever."""
    src = CPP.read_text(encoding="utf-8", errors="replace")
    src = src.replace(
        "if (switch_in_raid && (switch_location_flipped",
        "if ((switch_location_flipped",
    )
    with pytest.raises(AssertionError):
        assert_backoff(src, HEADER.read_text(encoding="utf-8", errors="replace"))


def test_negative_control_unbounded_retries_fail():
    """Backoff without a budget: the map with no switches walks once per cap forever."""
    src = CPP.read_text(encoding="utf-8", errors="replace")
    src = src.replace(
        "const bool switch_retry_budget = switch_empty_scans_ < kSwitchEmptyScanRetries;",
        "const bool switch_retry_budget = true;",
    )
    with pytest.raises(AssertionError):
        assert_backoff(src, HEADER.read_text(encoding="utf-8", errors="replace"))


def test_negative_control_uncounted_retries_fail():
    """Budget read but never spent: the cap counts up to nothing."""
    src = CPP.read_text(encoding="utf-8", errors="replace")
    src = src.replace("++switch_empty_scans_;", "")
    with pytest.raises(AssertionError):
        assert_backoff(src, HEADER.read_text(encoding="utf-8", errors="replace"))
