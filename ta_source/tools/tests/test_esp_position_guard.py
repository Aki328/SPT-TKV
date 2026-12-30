"""A world position that is not a place in this raid never becomes a label.

What this checks
----------------
The ESP reads a position from a transform and draws a label where it projects.
During the raid-entry window those reads return garbage: measured 2026-11-01
from `cam-choice`, the local-player-to-camera distance read 1.1-2.3 MILLION
metres on all six raid entries of one session (`dist_mean` 1.43M-2.32M m),
while every settled window read 0.5-1.9 m. The camera path already refuses
those -- `kCamTrustRadius` is 6 m -- which is why the overlay blanks instead of
drawing through a broken camera.

A registry entry had no equivalent gate. `is_valid_pos` (finite, |v| < 1e6)
existed and was applied only to skeleton bone points, so a position from such a
read became a label that projects to a plausible on-screen point, sits somewhere
else for a frame, and snaps back when the read is good. That is the reported
artefact.

So the guard is applied where a position ENTERS, not at each draw: the
container/corpse position updater, the grenade collection, the corpse-loot
merge, and the player collection. Each rejection is counted and rate-limited,
because the bound is otherwise unobservable -- zero means the downstream
distance gates were already covering this and the guard costs three comparisons.

Why a source test
-----------------
`EspModule.cpp` cannot be compiled standalone by the harness: it reaches the
live game through `eft_api`/`unity` and has no stub. Everything checked here is
structural and present in the source -- which call wraps the read, what the
guard returns, which counter it bumps, whether the head repair keeps the body
position -- so this reads those, with comments stripped first.

The negative controls
---------------------
Every check below is run against a MUTATED copy of the real source in-process:
the grenade guard deleted, the counter replaced with a no-op, the head repair
pointed at the body's own position left out, and the camera-link log wrapped
back in the old `n <= 3 || (n % 256) == 0` throttle. A check that cannot fail is
worse than no check, and this repository has three separate tools that shipped
green while comparing nothing.
"""

import re
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
ESP_MODULE = REPO / "TarkovAddons" / "module" / "impl" / "EspModule.cpp"

_POS_COUNTER = "g_esp_pos_rejected"
_HEAD_COUNTER = "g_esp_head_rejected"


def _strip_comments(source: str) -> str:
    """Comments out.

    A checker that can pass on a comment is not a checker. These sites are
    surrounded by explanations that quote the very call names being searched
    for -- `is_valid_pos_counted` appears in the comment above its own
    definition -- so reading comments as code would let the checks pass against
    deliberately reverted source.
    """
    source = re.sub(r"/\*.*?\*/", "", source, flags=re.S)
    source = re.sub(r"//[^\n]*", "", source)
    return source


def _block_after(source: str, open_brace: int) -> str:
    """The braced block starting at `open_brace`, to its matching close.

    String and char literals are skipped: the log formats in these blocks carry
    `{}` placeholders that would otherwise be counted as braces.
    """
    depth = 0
    i = open_brace
    while i < len(source):
        ch = source[i]
        if ch in "\"'":
            quote = ch
            i += 1
            while i < len(source) and source[i] != quote:
                i += 2 if source[i] == "\\" else 1
        elif ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                return source[open_brace:i + 1]
        i += 1
    return ""


def _body(source: str, header: str) -> str:
    """The body of the function whose declaration starts with `header`."""
    at = source.find(header)
    if at < 0:
        return ""
    return _block_after(source, source.find("{", at))


def _source() -> str:
    return _strip_comments(ESP_MODULE.read_text(encoding="utf-8", errors="replace"))


# Each of these is a position read that becomes a drawn coordinate, and the
# store/use it must not reach unguarded. The marker after the guard is what
# makes the pattern specific: the grenade and corpse loops differ ONLY in the
# distance test that follows, so a pattern that stopped at `continue;` would
# match twice and prove nothing about either.
#
# The four are listed rather than counted on purpose. A count of call sites says
# a guard was deleted; it cannot say WHICH registry lost it.
_SITES = {
    "container/corpse registry updater": re.compile(
        r"const unity::vector3 pos = unity::transform_get_pos\(transform\);\s*"
        r"if \(!is_valid_pos_counted\(pos\)\)\s*return false;\s*"
        r"entry\.pos3d = pos;\s*entry\.has_pos = true;"
    ),
    "grenade collection": re.compile(
        r"const unity::vector3 pos = unity::transform_get_pos\(transform\);\s*"
        r"if \(!is_valid_pos_counted\(pos\)\)\s*continue;\s*"
        r"const float dx = player_pos\.x - pos\.x;[\s\S]{0,220}?"
        r"if \(dist_sq > max_dist_sq\)"
    ),
    "corpse-loot merge": re.compile(
        r"const unity::vector3 pos = unity::transform_get_pos\(transform\);\s*"
        r"if \(!is_valid_pos_counted\(pos\)\)\s*continue;\s*"
        r"const float dx = player_pos\.x - pos\.x;[\s\S]{0,220}?"
        r"if \(dist_sq < min_dist_sq \|\| dist_sq > max_dist_sq\)"
    ),
    "player collection": re.compile(
        r"const unity::vector3 player_pos = unity::transform_get_pos\(player_transform\);\s*"
        r"if \(!is_valid_pos_counted\(player_pos\)\)\s*return;\s*"
        r"const float distance = my_pos\.distance\(player_pos\);"
    ),
}


def _unguarded_sites(source: str) -> list[str]:
    """The sites whose position read no longer goes through the guard."""
    return [name for name, pattern in _SITES.items() if not pattern.search(source)]


def _guard_bounds_positions(source: str) -> bool:
    """The guard is `is_valid_pos` and not a second, weaker opinion.

    `is_valid_pos` is the one place the bounds live (finite, |v| < 1e6). A guard
    that re-implemented its own check could accept a value the rest of the file
    rejects, and nothing would say so.
    """
    body = _body(source, "inline bool is_valid_pos_counted(")
    return bool(body) and "if (is_valid_pos(pos))" in body and "return true;" in body


def _guard_counts_and_reports(source: str) -> bool:
    """A rejection bumps the counter, prints the running total, and returns false."""
    body = _body(source, "inline bool is_valid_pos_counted(")
    return (
        bool(body)
        and f"{_POS_COUNTER}.fetch_add(1" in body
        and "logger::warn" in body
        and "return false;" in body
        and "return true;" in body
    )


def _camera_link_log_is_unthrottled(source: str):
    """True / False, or None when the block is not where it was.

    The first cut of this log printed the first three changes and then every
    256th, and the 2026-11-01 session had six raid entries -- so changes 4, 5 and
    6 were counted and never printed. Six events in eighty-three minutes is not
    a flood, and half the record is worse than none of it.
    """
    match = re.search(
        r"const bool new_camera = fps_cam != s_link_cam;\s*"
        r"if \(new_camera \|\| cam_w != s_link_cam_w \|\| cam_h != s_link_cam_h\)\s*\{",
        source,
    )
    if not match:
        return None
    body = _block_after(source, source.find("{", match.end() - 1))
    at = body.find('"esp: camera link changed')
    if at < 0:
        return None
    before_the_log = body[:at]
    return "% 256" not in before_the_log and "n <= 3" not in before_the_log


def test_the_guard_is_defined_before_any_registry_uses_it():
    """It is an inline function, so definition order is a compile error."""
    source = _source()
    definition = source.find("inline bool is_valid_pos_counted(")
    assert definition >= 0, (
        "is_valid_pos_counted() is gone. Positions from a not-yet-built raid "
        "have no gate again; re-derive this check against whatever replaced it, "
        "do not delete it."
    )
    first_use = source.find("is_valid_pos_counted(", definition + 1)
    assert 0 <= first_use, "the guard is defined and never called"
    assert definition < first_use, (
        "is_valid_pos_counted() is defined after its first call site, so that "
        "call cannot see it"
    )


def test_the_guard_is_the_bounded_position_check():
    """The premise: a guard that is not `is_valid_pos` proves nothing."""
    assert _guard_bounds_positions(_source()), (
        "is_valid_pos_counted() no longer starts from is_valid_pos(pos). The "
        "bounds (finite, |v| < 1e6) live in is_valid_pos and nowhere else; a "
        "second opinion here can accept what the rest of the file rejects."
    )
    planted = _source().replace("if (is_valid_pos(pos))", "if (true)", 1)
    assert not _guard_bounds_positions(planted), (
        "a guard that accepts every position still satisfied the check"
    )


def test_every_position_that_becomes_a_label_is_checked():
    source = _source()
    assert _unguarded_sites(source) == [], (
        "these position reads reach a label or a box coordinate without "
        f"is_valid_pos_counted: {_unguarded_sites(source)}. That is the "
        "raid-entry artefact -- a garbled read projects to a plausible point, "
        "lands somewhere else for a frame, and snaps back."
    )


def test_the_check_notices_a_registry_that_lost_its_guard():
    """Negative control: one site, one specific mutation."""
    source = _source()
    assert _unguarded_sites(source) == [], "control premise: the real source must pass"
    planted = source.replace(
        "if (!is_valid_pos_counted(pos))\n            continue;\n"
        "        const float dx = player_pos.x - pos.x;",
        "const float dx = player_pos.x - pos.x;",
        1,
    )
    assert planted != source, "negative control did not change the source"
    assert _unguarded_sites(planted) == ["grenade collection"], (
        "deleting the grenade guard was not reported as that site -- a checker "
        "that fails for the wrong reason sends the next reader to the wrong file"
    )


def test_a_dropped_position_is_counted_and_reported():
    source = _source()
    assert _guard_counts_and_reports(source), (
        "is_valid_pos_counted() no longer counts and logs its rejection. A "
        "silent drop is how the raid-entry garbage went unnoticed: the bound "
        "costs three comparisons and its only evidence is the number it prints."
    )
    planted = source.replace(
        f"{_POS_COUNTER}.fetch_add(1, std::memory_order_relaxed) + 1", "0u + 1", 1
    )
    assert planted != source, "negative control did not change the source"
    assert not _guard_counts_and_reports(planted), (
        "a silent drop still satisfied the check"
    )


def test_a_bad_head_is_repaired_to_the_body_and_counted_separately():
    """A garbage head read moves the label and the box top, not the entity.

    The repair keeps the owner (`head_pos = player_pos`); the counter is its own
    because "this entity had no position" and "its head was not a position" are
    different findings, and one total over both reads as "the scan lost players"
    when half of it is a moved box edge.
    """
    source = _source()
    branch = _body(source, "if (!is_valid_pos(head_pos))")
    assert branch, (
        "the head-position repair is gone. A bad head read now anchors the name "
        "and the box top at a point that is not in this raid."
    )
    assert "head_pos = player_pos;" in branch, (
        "the head repair no longer falls back to the body, so the label keeps "
        "the garbage anchor it was meant to reject"
    )
    assert f"{_HEAD_COUNTER}.fetch_add(1" in branch, (
        "the head repair is no longer counted, or was folded into "
        f"{_POS_COUNTER} -- which conflates a moved label with a lost entity"
    )
    assert f"{_POS_COUNTER}.fetch_add(1" not in branch, (
        "the head repair bumps the dropped-entry counter; a repaired entity is "
        "not a dropped one"
    )


def test_the_head_repair_check_fails_when_the_body_fallback_is_removed():
    """Negative control: the repair half."""
    source = _source()
    branch = _body(source, "if (!is_valid_pos(head_pos))")
    planted = source.replace("    head_pos = player_pos;", "    head_pos = head_pos;", 1)
    assert planted != source, "negative control did not change the source"
    planted_branch = _body(planted, "if (!is_valid_pos(head_pos))")
    assert planted_branch != branch
    assert "head_pos = player_pos;" not in planted_branch, (
        "removing the body fallback still satisfied the check"
    )


def test_each_camera_link_change_is_printed():
    source = _source()
    verdict = _camera_link_log_is_unthrottled(source)
    assert verdict is not None, (
        "the camera-link change log is not inside the `new_camera || new size` "
        "branch. If the block was rewritten, re-derive this check against the "
        "new shape -- do not delete it."
    )
    assert verdict, (
        "the camera-link log is behind a `n <= 3 || (n % 256) == 0` throttle "
        "again. Measured 2026-11-01: six raid entries in eighty-three minutes, "
        "of which changes 4-6 were counted and never printed."
    )


def test_the_camera_link_check_fails_when_the_throttle_returns():
    """Negative control: the old first-3-then-every-256 gate, planted back."""
    source = _source()
    assert _camera_link_log_is_unthrottled(source), "control premise: the real block must pass"
    planted = source.replace(
        "logger::warn(std::format(\n                    \"esp: camera link changed",
        "if (n <= 3 || (n % 256) == 0)\n"
        "                    logger::warn(std::format(\n                    \"esp: camera link changed",
        1,
    )
    assert planted != source, "negative control did not change the source"
    assert not _camera_link_log_is_unthrottled(planted), (
        "a throttled camera-link log still satisfied the check"
    )
