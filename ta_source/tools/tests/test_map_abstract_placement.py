"""The abstract (plan) map must land on the world, not near it.

`map_assets` ship an SVG per map plus a json that says how to draw it. Two
numbers decide whether the plan art lines up with the world:

* `coordinate_rotation` -- the satellite tiles' frame (the world's north is not
  up on every map, so the game's own map art is rotated per map).
* `abstract_coordinate_rotation` -- the same thing for the SVG plan, which is
  authored in the GAME's frame and has to be turned back to the world frame to
  be drawn into the world-aligned rect the draw path uses.

The two frames are inverses of each other, so a map whose tiles are rotated by
`c` needs an abstract rotation of (360 - c) % 360. Get it wrong and the plan
still renders -- it is just upside down, or 90 deg out, or squashed into the
wrong rect -- and nothing logs an error.

Laboratory shipped with no `abstract_coordinate_rotation` at all, so its plan
inherited the tiles' 270 and came out 180 deg out: the art is authored rotated
90 deg clockwise (the game frame for a 270 map), and drawing it with another
270 adds up to 180.

This test MEASURES the orientation instead of trusting a number, because the
number is the thing that was wrong. The measurement: the map's own LockedDoor
markers carry world coordinates, and the SVG's `Doors` group draws a glyph on
each of those doors. Project the markers into the SVG's file space under each
candidate orientation and see which one puts them on the glyphs.

The negative control at the bottom runs the same measurement against the
pre-fix rotation and asserts it does NOT fit, so this test is known to be able
to fail.
"""

import json
import math
import re
from pathlib import Path

MAPS_DIR = Path(__file__).resolve().parents[2] / "TarkovAddons" / "assets" / "maps"

# How many arguments each path command takes.
_ARGC = {"M": 2, "L": 2, "H": 1, "V": 1, "C": 6, "S": 4, "Q": 4, "T": 2, "A": 7}


def _path_subpaths(d: str) -> list[list[tuple[float, float]]]:
    """Point lists, one per moveto segment, for an SVG path `d` attribute.

    Curves contribute their control points rather than their exact outline:
    this is a placement test, and the control points of a door glyph are the
    door.
    """
    tokens = re.findall(r"([A-Za-z])|(-?\d*\.?\d+(?:[eE][-+]?\d+)?)", d)
    seq = [("C", t[0]) if t[0] else ("N", float(t[1])) for t in tokens]

    out: list[list[tuple[float, float]]] = []
    cur: list[tuple[float, float]] = []
    x = y = sx = sy = 0.0
    cmd = None
    i = 0
    while i < len(seq):
        kind, val = seq[i]
        if kind == "C":
            cmd = val
            i += 1
            if cmd in "Zz":
                if len(cur) >= 2:
                    out.append(cur)
                cur = []
                x, y = sx, sy
            continue

        args = []
        while i < len(seq) and seq[i][0] == "N":
            args.append(seq[i][1])
            i += 1
        if cmd is None:
            cmd = "L"
        need = _ARGC.get(cmd.upper(), 2)
        rel = cmd.islower()
        j = 0
        while j + need <= len(args):
            a = args[j:j + need]
            j += need
            u = cmd.upper()
            if u == "M":
                if len(cur) >= 2:
                    out.append(cur)
                x, y = (x + a[0], y + a[1]) if rel else (a[0], a[1])
                cur = [(x, y)]
                sx, sy = x, y
                cmd = "l" if rel else "L"
            elif u == "L":
                x, y = (x + a[0], y + a[1]) if rel else (a[0], a[1])
                cur.append((x, y))
            elif u == "H":
                x = x + a[0] if rel else a[0]
                cur.append((x, y))
            elif u == "V":
                y = y + a[0] if rel else a[0]
                cur.append((x, y))
            elif u == "C":
                p = [(x + a[0], y + a[1]), (x + a[2], y + a[3]), (x + a[4], y + a[5])]
                cur.extend(p)
                x, y = p[2]
            elif u == "S":
                p = [(x + a[0], y + a[1]), (x + a[2], y + a[3])]
                cur.extend(p)
                x, y = p[1]
            elif u == "Q":
                p = [(x + a[0], y + a[1]), (x + a[2], y + a[3])]
                cur.extend(p)
                x, y = p[1]
            elif u == "T":
                x, y = (x + a[0], y + a[1]) if rel else (a[0], a[1])
                cur.append((x, y))
            elif u == "A":
                x, y = (x + a[5], y + a[6]) if rel else (a[5], a[6])
                cur.append((x, y))
    if len(cur) >= 2:
        out.append(cur)
    return out


def _canvas(svg_text: str) -> tuple[float, float]:
    m = re.search(r'viewBox\s*=\s*"?\s*[-\d.]+\s+[-\d.]+\s+([-\d.]+)\s+([-\d.]+)', svg_text)
    assert m, "svg has no viewBox"
    return float(m.group(1)), float(m.group(2))


def _door_glyphs(svg_text: str) -> list[tuple[float, float]]:
    """Centres of the small marks in every `Doors` group."""
    glyphs: list[tuple[float, float]] = []
    stack: list[str] = []
    for m in re.finditer(r"<(g|path)\b([^>]*)>|</g>", svg_text):
        token = m.group(0)
        if token.startswith("</g>"):
            if stack:
                stack.pop()
            continue
        if m.group(1) == "g":
            gid = re.search(r'id="([^"]*)"', m.group(2))
            stack.append(gid.group(1) if gid else "")
            continue
        if not "/".join([s for s in stack if s]).endswith("Doors"):
            continue
        d = re.search(r'\sd="([^"]*)"', m.group(2))
        if not d:
            continue
        for sp in _path_subpaths(d.group(1)):
            xs = [p[0] for p in sp]
            ys = [p[1] for p in sp]
            w, h = max(xs) - min(xs), max(ys) - min(ys)
            if 0.5 < w <= 14 and 0.5 < h <= 14:
                glyphs.append((sum(xs) / len(xs), sum(ys) / len(ys)))
    return glyphs


def _project(wx: float, wz: float, rect: tuple[float, float, float, float],
             canvas: tuple[float, float], art: str) -> tuple[float, float]:
    """Where a world point sits in the SVG's file space, for a given art orientation.

    `art` is how the artwork is authored relative to the world frame:
      world      -- upright in the world frame
      game90cw   -- the world turned 90 degrees clockwise (a game frame of 270)
      game90ccw  -- the world turned 90 degrees counter-clockwise (a game frame of 90)
      game180    -- the world turned 180 degrees
    """
    min_x, max_x, min_z, max_z = rect
    w, h = canvas
    u = (wx - min_x) / (max_x - min_x)   # world +x, left to right
    v = (wz - min_z) / (max_z - min_z)   # world +z, bottom to top
    if art == "world":
        return u * w, (1.0 - v) * h
    if art == "game90cw":
        return v * w, u * h
    if art == "game90ccw":
        return (1.0 - v) * w, (1.0 - u) * h
    if art == "game180":
        return (1.0 - u) * w, v * h
    raise ValueError(art)


# The art orientation a given abstract rotation implies: the artwork is
# authored in the game's frame, and the draw rotation turns it back.
_ART_FOR_ROTATION = {0: "world", 90: "game90cw", 180: "game180", 270: "game90ccw"}


def _fit(doors, glyphs, rect, canvas, art) -> list[float]:
    out = []
    for wx, wz in doors:
        fx, fy = _project(wx, wz, rect, canvas, art)
        out.append(min(math.hypot(gx - fx, gy - fy) for gx, gy in glyphs))
    return sorted(out)


def _laboratory_measurement():
    cfg = json.loads((MAPS_DIR / "laboratory.json").read_text(encoding="utf-8"))
    svg_text = (MAPS_DIR / "laboratory.svg").read_text(encoding="utf-8", errors="replace")
    canvas = _canvas(svg_text)
    glyphs = _door_glyphs(svg_text)
    assert glyphs, "no door glyphs parsed out of laboratory.svg"

    doors = [
        (m["position"]["x"], m["position"]["z"])
        for m in cfg.get("static_markers", [])
        if m.get("category") == "LockedDoor"
    ]
    assert len(doors) >= 10, f"expected the locked-door markers, found {len(doors)}"

    rect = cfg.get("svg_bounds_corners") or cfg["bounds_corners"]
    xs = [c[0] for c in rect]
    zs = [c[1] for c in rect]
    world_rect = (min(xs), max(xs), min(zs), max(zs))

    rotation = cfg.get("abstract_coordinate_rotation") or cfg.get("coordinate_rotation") or 0
    rotation = ((rotation % 360) + 360) % 360
    return cfg, doors, glyphs, world_rect, canvas, rotation


# ---------------------------------------------------------------------------
# The same rule, every map
# ---------------------------------------------------------------------------
#
# The artwork of every map is authored in the GAME's map frame -- the world
# turned by `coordinate_rotation` -- so drawing it back into the world-aligned
# rect needs the inverse: (360 - coordinate_rotation) % 360. That rule is what
# the shipped configs encode, and Laboratory and Labyrinth are the two that
# broke it: both have coordinate_rotation 270, so both needed 90, and both
# inherited the tiles' 270 and came out 180 degrees out.
#
# This test checks the rule for every map, and checks the ART against the rule
# by aspect: a quarter turn inverts the artwork's aspect against its world
# rect, a half turn preserves it. A map whose artwork is quarter-turned but
# whose config asks for a half turn (or the reverse) fails here even though
# every number in the json is individually plausible.

def _map_configs() -> list[tuple[str, dict]]:
    out = []
    for path in sorted(MAPS_DIR.glob("*.json")):
        cfg = json.loads(path.read_text(encoding="utf-8"))
        if cfg.get("svg"):
            out.append((path.name, cfg))
    return out


def _effective_abstract_rotation(cfg: dict) -> int:
    rotation = cfg.get("abstract_coordinate_rotation") or cfg.get("coordinate_rotation") or 0
    return ((rotation % 360) + 360) % 360


def _world_rect(cfg: dict) -> tuple[float, float, float, float]:
    rect = cfg.get("svg_bounds_corners") or cfg["bounds_corners"]
    xs = [c[0] for c in rect]
    zs = [c[1] for c in rect]
    return (min(xs), max(xs), min(zs), max(zs))


def test_every_map_draws_its_plan_in_the_frame_its_rotation_implies():
    """abstract_coordinate_rotation must undo coordinate_rotation, on every map.

    The artwork is authored in the game's frame, so the plan has to be turned
    back. Laboratory and Labyrinth both shipped with the tiles' 270 instead of
    the 90 they needed -- 180 degrees out, silently.
    """
    wrong = []
    for name, cfg in _map_configs():
        c = cfg.get("coordinate_rotation", 0) % 360
        want = (360 - c) % 360
        got = _effective_abstract_rotation(cfg)
        if got != want:
            wrong.append(f"{name}: draws its plan at {got}, needs {want} (coordinate_rotation {c})")
    assert not wrong, (
        "a map draws its plan in the wrong frame: " + "; ".join(wrong)
    )


def test_every_maps_artwork_matches_the_frame_its_rotation_implies():
    """The artwork's aspect must agree with the rotation it is drawn at.

    A quarter turn (coordinate_rotation 90 or 270) inverts the artwork against
    its world rect; a half turn (0 or 180) preserves it. The tolerance is
    loose because the artwork is not always drawn to the rect's exact aspect
    -- Laboratory's plan is 10% off, because the art itself is stretched
    inside its canvas -- but a map on the wrong side is 20% off or worse.
    """
    bad = []
    for name, cfg in _map_configs():
        svg_text = (MAPS_DIR / cfg["svg"]).read_text(encoding="utf-8", errors="replace")
        w, h = _canvas(svg_text)
        assert w > 0 and h > 0, f"{name}: {cfg['svg']} has no usable viewBox"
        min_x, max_x, min_z, max_z = _world_rect(cfg)
        art = w / h
        rect = (max_x - min_x) / (max_z - min_z)
        c = cfg.get("coordinate_rotation", 0) % 360
        want_quarter = c % 180 == 90
        err_quarter = abs(art - 1.0 / rect) / (1.0 / rect)
        err_straight = abs(art - rect) / rect
        err = err_quarter if want_quarter else err_straight
        if err > 0.15:
            bad.append(
                f"{name}: artwork aspect {art:.3f} against world rect {rect:.3f} "
                f"(quarter-turn error {err_quarter * 100:.1f}%, straight error "
                f"{err_straight * 100:.1f}%) does not match a coordinate_rotation of {c}"
            )
    assert not bad, "; ".join(bad)


def test_the_laboratory_plan_is_drawn_in_the_frame_its_own_doors_say():
    """The config's abstract rotation must be the one the artwork is authored in.

    Measured, not asserted: the four candidate orientations are each fitted
    against the map's own door markers, and the best fit has to be the one the
    config asks for, with the markers landing on the door glyphs.
    """
    _cfg, doors, glyphs, rect, canvas, rotation = _laboratory_measurement()

    fits = {art: _fit(doors, glyphs, rect, canvas, art) for art in _ART_FOR_ROTATION.values()}
    medians = {art: d[len(d) // 2] for art, d in fits.items()}

    best = min(medians, key=lambda a: medians[a])
    expected = _ART_FOR_ROTATION[rotation]

    assert best == expected, (
        f"laboratory.json draws the plan with an abstract rotation of {rotation}, "
        f"which means the artwork is authored {expected}, but the door markers fit "
        f"{best} instead (medians: "
        + ", ".join(f"{a}={medians[a]:.1f}px" for a in sorted(medians))
        + ")"
    )

    distances = fits[expected]
    within = sum(1 for d in distances if d <= 16)
    assert distances[len(distances) // 2] <= 12.0, (
        f"laboratory's locked doors land {distances[len(distances) // 2]:.1f}px from the "
        f"nearest door glyph; the plan is not on its own doors"
    )
    assert within >= len(distances) - 2, (
        f"only {within} of {len(distances)} laboratory doors land within 16px of a "
        f"door glyph: {['%.1f' % d for d in distances]}"
    )


def test_the_pre_fix_laboratory_rotation_would_not_have_fit():
    """NEGATIVE CONTROL for the test above.

    The rotation Laboratory shipped with (the tiles' 270) implies an artwork
    authored 90 degrees counter-clockwise. This asserts that fit is bad, so
    the test above is known to reject the configuration that was in the tree
    before 2026-10-19.
    """
    _cfg, doors, glyphs, rect, canvas, _rotation = _laboratory_measurement()

    pre_fix = _ART_FOR_ROTATION[270]
    distances = _fit(doors, glyphs, rect, canvas, pre_fix)
    median = distances[len(distances) // 2]
    within = sum(1 for d in distances if d <= 16)

    good = _fit(doors, glyphs, rect, canvas, "game90cw")
    good_median = good[len(good) // 2]

    assert median > 3.0 * good_median or within < len(distances) - 2, (
        f"the pre-fix orientation ({pre_fix}) fits almost as well as the shipped one "
        f"({median:.1f}px vs {good_median:.1f}px) -- the measurement cannot tell them "
        f"apart, so the test above would not have caught the bug"
    )
