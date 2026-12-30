"""Extracts, switches and transits refresh on their own clocks, and hold.

WHY THIS FILE EXISTS. `gameworld_update` runs once per GameWorld.Update -- per
frame, in raid -- and it used to rebuild every layer on every call. Three of
those layers are almost entirely STATIC for the duration of a raid:

  * an extract's name, position and kind are fixed; only its phase, eligibility
    and countdown move (and those move on the scale of seconds);
  * a switch's name and position are fixed; only `is_on` moves;
  * the transit dictionary is populated at raid start and its points do not
    move at all (they merely *enable* about a minute in).

Rebuilding them per frame cost a FindObjectOfType for the raid clock, a
refresh_exfil_eligibility pass, and a `unity::get_name` per switch -- 60 times
a second, on the IL2CPP thread, for data that changes once a second.

THE TWO PROPERTIES, and both are easy to lose in a later edit:

  1. The layer has a CLOCK. The scan reads a member interval from the header
     (a literal in the comparison is the per-frame rebuild coming back), and
     the clock is reset at the raid edge, where every other cadence is reset.
  2. The publish is GUARDED by "did we collect this layer this frame". A layer
     that was skipped must HOLD its previous snapshot, not publish an empty
     one -- the old unconditional `publish(std::move(temp_*))` wiped the store
     and allocated an empty vector every frame the layer was off.

Kept honest by blanking comments and string literals before matching (a check
that can pass on a comment is not a check), and by negative controls that
re-introduce each defect.

The switch scan's own backoff is a different property and has its own file
(test_switch_scan_backoff.py); this one is about the per-frame rebuild that
sat AFTER that scan, on the mutable `is_on` half.
"""

from __future__ import annotations

import re
from pathlib import Path

import pytest

IMPL = Path(__file__).resolve().parents[2] / "TarkovAddons" / "module" / "impl"
CPP = IMPL / "EspModule.cpp"
HEADER = IMPL / "EspModule.h"

def code_only(text: str) -> str:
    """Blank comments and literals, keeping offsets and line structure.

    A state machine rather than the alternation used by test_switch_scan_backoff.py:
    that one matches a char literal as `'...'`, so an apostrophe in prose ("doesn't")
    opens a span that swallows real code until the next apostrophe -- which in this
    file is hundreds of lines away, and it silently ate the definition being looked
    for. Scanning left to right knows which state it is in and cannot derail.
    """
    out = list(text)
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if c == "/" and i + 1 < n and text[i + 1] == "/":
            j = text.find("\n", i)
            j = n if j < 0 else j
            for k in range(i, j):
                out[k] = " "
            i = j
        elif c == "/" and i + 1 < n and text[i + 1] == "*":
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
            for k in range(i, j):
                if out[k] != "\n":
                    out[k] = " "
            i = j
        elif c in ('"', "'"):
            j = i + 1
            while j < n:
                if text[j] == "\\":
                    j += 2
                    continue
                if text[j] == c:
                    j += 1
                    break
                if text[j] == "\n":
                    break
                j += 1
            for k in range(i, j):
                if out[k] != "\n":
                    out[k] = " "
            i = j
        else:
            i += 1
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


def constant(header_src: str, name: str) -> int:
    m = re.search(rf"\b{re.escape(name)}\s*=\s*(\d+)", code_only(header_src))
    if not m:
        pytest.fail(f"{name} is no longer a literal, so the cadence cannot be read")
    return int(m.group(1))


def publish_guarded_by(code: str, store: str, temp: str, guard: str) -> bool:
    """True when the layer's publish sits directly under `if (guard)`.

    Two publish spellings exist. The original moved a per-frame temp buffer into
    an immutable snapshot: `store = publish(std::move(temp))`. The snapshot-pool
    conversion (apply-offload-impl) publishes the pooled buffer instead:
    `store = <layer>_pool_.publish()`, which no longer carries the temp name.
    The pool name is the store name with `_store` -> `_pool_`, so the store
    argument is what ties the publish to the right layer in both spellings; the
    guard is the load-bearing half.
    """
    pool = re.sub(r"_store$", "_pool_", store)
    return bool(
        re.search(
            rf"if\s*\(\s*{re.escape(guard)}\s*\)\s*"
            rf"{re.escape(store)}\s*=\s*(?:"
            rf"publish\s*\(\s*std::move\s*\(\s*{re.escape(temp)}\s*\)\s*\)"
            rf"|{re.escape(pool)}\s*\.\s*publish\s*\(\s*\)"
            rf")",
            code,
            re.S,
        )
    )


def assert_cadence(cpp_src: str, header_src: str) -> None:
    body = function_body(cpp_src, "gameworld_update")
    header = code_only(header_src)

    # 1. Each of the three layers has its own interval, and it is a member, not a
    #    literal in the comparison.
    exfil_ms = constant(header_src, "kExfilStateIntervalMs")
    transit_ms = constant(header_src, "kTransitSetIntervalMs")
    switch_ms = constant(header_src, "kSwitchStateIntervalMs")
    assert 250 <= exfil_ms <= 2000, (
        f"kExfilStateIntervalMs={exfil_ms} ms: below a quarter second the scan is the "
        "per-frame rebuild again, and above two seconds the countdown visibly lags"
    )
    assert transit_ms >= exfil_ms, (
        f"kTransitSetIntervalMs={transit_ms} ms is faster than the extract state tick; "
        "the transit set is the most static layer of the three"
    )
    assert 250 <= switch_ms <= 2000, (
        f"kSwitchStateIntervalMs={switch_ms} ms: `is_on` is gameplay state, so it must "
        "not lag a second or two"
    )
    for clock in ("exfil_state_ms_", "transit_set_ms_", "switch_state_ms_"):
        assert re.search(rf"ULONGLONG\s+{clock}\s*=\s*0", header), (
            f"{clock} is not declared in the header; the cadence cannot be remembered "
            "across frames"
        )

    assert re.search(r"exfil_state_ms_\s*\+\s*kExfilStateIntervalMs|"
                     r"kExfilStateIntervalMs\s*<=", body) or re.search(
        r"now\w*\s*-\s*exfil_state_ms_\s*>=?\s*kExfilStateIntervalMs", body
    ), "the extract scan has no due-time check against kExfilStateIntervalMs"
    assert re.search(r"now\w*\s*-\s*transit_set_ms_\s*>=?\s*kTransitSetIntervalMs", body), (
        "the transit scan has no due-time check against kTransitSetIntervalMs"
    )
    assert re.search(r"now\w*\s*-\s*switch_state_ms_\s*>=?\s*kSwitchStateIntervalMs", body), (
        "the switch state has no due-time check against kSwitchStateIntervalMs"
    )

    # 2. The switch SET (name + position) is resolved with the scene scan, and the
    #    per-frame-ish path only reads `is_on`. `unity::get_name` inside the state
    #    tick is the managed string read per switch per tick coming back.
    assert "switch_set_" in body, "the switch set cache is gone; names are re-read every tick"
    assert re.search(r"if\s*\(\s*switch_set_rebuilt", body), (
        "the switch set is not rebuilt on the scan edge"
    )
    m = re.search(r"if\s*\(\s*switch_state_due\s*\)\s*\{(.*?)\n        \}", body, re.S)
    assert m, "the switch state tick is gone"
    tick = m.group(1)
    assert "try_get_switch_is_on" in tick, "the state tick does not read `is_on`"
    assert "unity::get_name" not in tick, (
        "the state tick calls unity::get_name, so the name is re-read per tick instead "
        "of once per location"
    )

    # 3. Hold-previous: every layer publishes only when it was collected this frame.
    assert publish_guarded_by(body, "exfil_store", "temp_exfils", "exfil_scanned"), (
        "exfil_store is published unconditionally; a skipped extract scan would blank it"
    )
    assert publish_guarded_by(body, "transits_store", "temp_transits", "transit_scanned"), (
        "transits_store is published unconditionally; a skipped transit scan would blank it"
    )
    assert publish_guarded_by(body, "player_store", "temp_players", "need_players"), (
        "player_store is published unconditionally; holding the last snapshot is the point"
    )
    assert publish_guarded_by(body, "grenade_store", "temp_grenades", "grenade_esp->get_value()"), (
        "grenade_store is published unconditionally; the layer holds when it is off"
    )
    assert publish_guarded_by(body, "tripwire_store", "temp_tripwires", "tripwire_esp->get_value()"), (
        "tripwire_store is published unconditionally; the layer holds when it is off"
    )
    assert publish_guarded_by(body, "skeleton_store", "temp_skeletons", "skeleton->get_value()"), (
        "skeleton_store is published unconditionally; the layer holds when it is off"
    )
    assert re.search(r"if\s*\(\s*switch_state_due\s*\)[^{]*\{(?:(?!\n        \}).)*?switch_store\s*=\s*publish",
                     body, re.S), "switch_store is published outside the state tick"

    # 4. And the clocks are reset where every other cadence is reset, so a new raid
    #    starts with an immediate scan instead of inheriting the old raid's clock.
    clear = function_body(cpp_src, "clear_runtime_cache")
    for clock in ("exfil_state_ms_", "transit_set_ms_", "switch_state_ms_"):
        assert re.search(rf"{clock}\s*=\s*0", clear), (
            f"{clock} is not reset in clear_runtime_cache(); the next raid would wait up "
            "to one interval for its first scan"
        )


def test_layers_refresh_on_their_own_clocks_and_hold():
    assert_cadence(
        CPP.read_text(encoding="utf-8", errors="replace"),
        HEADER.read_text(encoding="utf-8", errors="replace"),
    )


def test_negative_control_unconditional_extract_publish_fails():
    """The shipped defect: a skipped scan published an empty extract store."""
    src = CPP.read_text(encoding="utf-8", errors="replace")
    src = re.sub(
        r"if\s*\(\s*exfil_scanned\s*\)\s*\n\s*exfil_store",
        "exfil_store",
        src,
        count=1,
    )
    with pytest.raises(AssertionError):
        assert_cadence(src, HEADER.read_text(encoding="utf-8", errors="replace"))


def test_negative_control_name_read_in_the_state_tick_fails():
    """The shipped defect: `unity::get_name` per switch, 60 times a second."""
    src = CPP.read_text(encoding="utf-8", errors="replace")
    src = src.replace(
        "temp_switches.push_back({s.name, s.pos3d, eft_api::try_get_switch_is_on(s.object)});",
        "temp_switches.push_back({unity::get_name(s.object), s.pos3d, "
        "eft_api::try_get_switch_is_on(s.object)});",
    )
    with pytest.raises(AssertionError):
        assert_cadence(src, HEADER.read_text(encoding="utf-8", errors="replace"))


def test_negative_control_missing_clock_reset_fails():
    """A new raid inheriting the previous raid's clock: up to one interval of nothing."""
    src = CPP.read_text(encoding="utf-8", errors="replace")
    src = src.replace("        exfil_state_ms_ = 0;\n", "", 1)
    with pytest.raises(AssertionError):
        assert_cadence(src, HEADER.read_text(encoding="utf-8", errors="replace"))
