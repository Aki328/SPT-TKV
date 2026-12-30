"""A projection with no screen size must draw nothing, not an uncorrected point.

What this checks
----------------
`world_to_screen_fps` converts Unity's bottom-left render-target pixels into the
overlay's top-left menu pixels using the camera's pixel size:

    screen_point.y = menu_h - screen_point.y * (menu_h / cam_h);

If `cam_w`/`cam_h` cannot be read -- `unity::camera_pixel_width/_height` return
0 when their managed method resolve misses, and `cached_method` deliberately
does not cache a miss -- then the conversion has no scale and no flip to apply,
and the old code returned `screen_point` anyway. That value is still
bottom-left and unscaled, but `is_visible()` accepts it because `z` is
untouched, so the label was drawn: same column, mirrored vertically.

Because the camera size is read PER PROJECTED POINT, a resolve miss that opens
and closes inside one frame moved only the points projected inside it. That is
the reported "some labels are one frame out of place, somewhere else entirely"
with nothing left stale afterwards.

The fix is the sentinel both optic paths already return for "no honest screen
position", plus a counter so the condition is not silent:

    return {0.f, 0.f, -1.f};

What this file pins is the decision, not the arithmetic: the guard must refuse
with the sentinel and must count, and the sentinel must be something
`is_visible()` drops.

Why a source test
-----------------
A standalone include of `eft_camera.h` cannot exercise the live camera objects
reached through `unity::`; that needs the game rather than a compile-only check.
The facts being checked are structural and all present in the source -- "which value does
the degenerate guard return", "does it count", "is the counter declared before
its use", "does is_visible reject the sentinel on z" -- so this reads those.

The negative control
--------------------
`test_the_check_fails_when_the_branch_draws_the_raw_point` runs the REAL check
against the REAL branch with only its return statement mutated back to the old
`return screen_point;`, and again with the counter removed. A check that cannot
fail is worse than no check, and this repository has three separate tools that
shipped green while comparing nothing.
"""

import re
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
EFT_CAMERA = REPO / "TarkovAddons" / "module" / "eft_camera.h"

_COUNTER = "eye_proj_no_screen_size()"
_SENTINEL = "return {0.f, 0.f, -1.f};"
_GUARD = re.compile(
    r"if\s*\(\s*cam_w\s*<\s*1\.f\s*\|\|\s*cam_h\s*<\s*1\.f\s*\|\|\s*menu_w\s*<\s*1\.f\s*\|\|\s*menu_h\s*<\s*1\.f\s*\)"
)


def _strip_comments(source: str) -> str:
    """Comments out.

    A checker that can pass on a comment is not a checker: this branch's
    rationale is a long comment that quotes `return screen_point` while
    explaining why it is wrong. Reading that as code would make the check
    below pass on the old behaviour.
    """
    source = re.sub(r"/\*.*?\*/", "", source, flags=re.S)
    source = re.sub(r"//[^\n]*", "", source)
    return source


def _block_after(source: str, open_brace: int) -> str:
    """The braced block starting at `open_brace`, to its matching close.

    String and char literals are skipped, because the branch's log format
    contains `{}` placeholders that would otherwise be counted as braces.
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


def _header() -> str:
    return _strip_comments(EFT_CAMERA.read_text(encoding="utf-8", errors="replace"))


def _degenerate_branch_in(header: str) -> str:
    """The guard and the decision under it, braced or not.

    Both shapes are accepted on purpose. A braced branch is judged by its whole
    body; an unbraced one by the single statement it guards. That is what makes
    the pre-change source -- `if (...) return screen_point;` on one line --
    fail with "returns the raw point" rather than "no such guard", which would
    send the next reader looking for a missing block instead of the bug.
    """
    match = _GUARD.search(header)
    if not match:
        return ""
    rest = header[match.end():].lstrip()
    if rest.startswith("{"):
        return _block_after(header, header.find("{", match.end()))
    semi = header.find(";", match.end())
    if semi < 0:
        return ""
    return header[match.end():semi + 1]


def _refuses_without_a_screen_size(branch: str) -> bool:
    """The check itself, factored out so the control can run the real one."""
    return (
        _SENTINEL in branch
        and "return screen_point" not in branch
        and _COUNTER in branch
    )


def test_the_guard_exists_and_is_where_the_screen_size_is_decided():
    """The premise: there is a degenerate branch to judge."""
    branch = _degenerate_branch_in(_header())
    assert branch, (
        "no `if (cam_w < 1.f || cam_h < 1.f || menu_w < 1.f || menu_h < 1.f)` guard "
        "in eft_camera.h. If the guard was rewritten, re-derive this check against the new "
        "shape -- do not delete it."
    )
    assert "return" in branch, "the guard was found but decides nothing"


def test_a_missing_screen_size_draws_nothing_and_is_counted():
    branch = _degenerate_branch_in(_header())
    assert _SENTINEL in branch, (
        "world_to_screen_fps's no-screen-size branch does not return the "
        "{0.f, 0.f, -1.f} sentinel. Returning the raw screen_point draws the label at a "
        "mirrored, unscaled position for one frame -- is_visible() accepts it because z "
        "is untouched."
    )
    assert "return screen_point" not in branch, (
        "the no-screen-size branch still returns the raw Unity point; that is the "
        "uncorrected draw this branch exists to stop"
    )
    assert _COUNTER in branch, (
        "the no-screen-size branch does not increment eye_proj_no_screen_size(); the "
        "condition would then be completely silent, which is how it went unnoticed"
    )


def test_the_sentinel_is_what_drops_the_point():
    """The fix only works because is_visible() rejects z, before bounds.

    Without this premise the sentinel would be drawn at (0, 0) instead of not
    drawn at all -- a different bug wearing the same fix.
    """
    body = _body(_header(), "inline bool is_visible(")
    assert body, "is_visible() was not found in eft_camera.h"
    assert "screen_point.z > 0.01f" in body, (
        "is_visible() no longer rejects on z. The {0, 0, -1} sentinel returned by the "
        "degenerate projection branch is dropped by that test and nothing else; if it "
        "moved, every sentinel site must be re-checked, not this assertion."
    )


def test_the_counter_is_declared_before_it_is_used():
    """It is an inline function, so definition order is a compile error."""
    header = _header()
    at = header.find("inline std::atomic<unsigned long long>& eye_proj_no_screen_size()")
    assert at >= 0, "eye_proj_no_screen_size() is gone; the projection has no counter"
    assert at < header.find("inline unity::vector3 world_to_screen_fps("), (
        "eye_proj_no_screen_size() is declared after world_to_screen_fps(), so the "
        "branch that calls it cannot see it"
    )


def test_the_check_fails_when_the_branch_draws_the_raw_point():
    """Negative control: the old behaviour, run through the real check."""
    branch = _degenerate_branch_in(_header())
    assert _refuses_without_a_screen_size(branch), "control premise: the real branch must pass"
    planted = branch.replace(_SENTINEL, "return screen_point;")
    assert planted != branch, "negative control did not change the branch"
    assert not _refuses_without_a_screen_size(planted), (
        "returning the raw point still satisfied the guard"
    )


def test_the_check_fails_when_the_branch_stops_counting():
    """Negative control: sentinel kept, counter removed."""
    branch = _degenerate_branch_in(_header())
    planted = branch.replace(_COUNTER, "eye_proj_no_screen_size_MUTATED")
    assert planted != branch, "negative control did not change the branch"
    assert not _refuses_without_a_screen_size(planted), (
        "a silent refuse still satisfied the guard"
    )
