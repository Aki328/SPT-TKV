"""The palette must stay readable under every colour-vision deficiency.

What this checks
================
`TarkovAddons/module/color_schemes.h` is the single source for the colours the
Appearance card applies to the ESP labels and the chams. Every scheme defines
one colour per role. The pairs a player has to read at a glance are checked in
four simulated vision models -- protanopia, deuteranopia, tritanopia and
monochromacy -- by their CIE L* difference. Lightness is the one channel every
model keeps, so a pair separated in L* survives all four; a pair separated only
by hue does not.

Why lightness and not hue
-------------------------
Protanopia and deuteranopia collapse red/green, tritanopia collapses blue/
yellow, and monochromacy keeps only luminance. Verifying a pair in L* verifies
it for all four at once. Partial deficiencies (protanomaly, deuteranomaly,
tritanomaly) lie between normal vision and the full-dichromat model, so a pair
that clears the full model clears the partial one too -- the matrices here are
the worst case, not a sample of it.

The negative control
--------------------
`test_a_planted_identical_pair_is_reported` overwrites one colour of every
critical pair with its partner in the parsed table and asserts each vision
model reports the collapse. A perceptual check that cannot fail is worse than
no check at all.

What this does NOT claim
------------------------
It does not claim all 50 roles are mutually distinguishable under monochromacy
-- they are not, and no palette of this size could be. The labels name the
role. The critical pairs below are the ones where colour is the only signal
(visible vs occluded, high vs low health) or the comparison players make most
often (enemy player, scav, boss).

The price ladders are checked differently: not pairwise against each other, but
for ORDER. Both price modes are ladders where a brighter row must be worth
more, so each ladder is asserted to rise by at least 5 L* per step in every
vision model. Swapping two steps is the negative control.
"""

from __future__ import annotations

import re
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
HEADER = REPO / "TarkovAddons" / "module" / "color_schemes.h"
ESP = REPO / "TarkovAddons" / "module" / "impl" / "EspModule.cpp"
CHAMS = REPO / "TarkovAddons" / "module" / "impl" / "ChamsModule.cpp"
MINIMAP = REPO / "TarkovAddons" / "module" / "impl" / "MinimapModule.cpp"
APPEARANCE = REPO / "TarkovAddons" / "module" / "impl" / "AppearanceModule.cpp"
LANGS = REPO / "TarkovAddons" / "lang"

# (role, role, minimum L* separation). The first group is the on/off signal --
# colour is the only thing that says "you can shoot it" or "this crate is
# visible" -- so it needs a large gap. The second group is identity, where the
# label also helps.
VISIBILITY_PAIRS = (
    ("BoxVisible", "BoxOccluded", 18.0),
    ("Health", "HealthLow", 18.0),
    ("SkeletonVisible", "SkeletonOccluded", 18.0),
    ("ChamsVisible", "ChamsInvisible", 18.0),
    ("ChamsItemVisible", "ChamsItemOccluded", 18.0),
    ("ChamsContainerVisible", "ChamsContainerOccluded", 18.0),
)
IDENTITY_PAIRS = (
    ("Player", "Scav", 10.0),
    ("Player", "Boss", 10.0),
    ("Scav", "Boss", 10.0),
    ("Boss", "Guard", 10.0),
    ("Loot", "Container", 8.0),
    ("Extracts", "Transits", 8.0),
    # The close-range tripwire marker is a warning, so it is the one label pair
    # whose whole job is to be noticed against its own ordinary colour.
    ("Tripwire", "TripwireDanger", 8.0),
)
CRITICAL_PAIRS = VISIBILITY_PAIRS + IDENTITY_PAIRS

BAND_ROLES = tuple(f"LootBand{i}" for i in range(1, 7))
PRICE_RAMP_ROLES = ("LootPriceCheap", "LootPriceExpensive", "LootPriceAboveMax")

# Simulation matrices operating on linear RGB. Viénot/Yang/Mollon (protan,
# deutan) and the usual Machado tritan approximation; they preserve luminance,
# which is why the L* comparison is meaningful after the transform.
PROTAN = ((0.152286, 1.052583, -0.204868),
          (0.114503, 0.786281, 0.099216),
          (-0.003882, -0.048116, 1.051998))
DEUTAN = ((0.367322, 0.860646, -0.227968),
          (0.280085, 0.672501, 0.047413),
          (-0.011820, 0.042940, 0.968881))
TRITAN = ((1.255528, -0.076749, -0.178779),
          (-0.078411, 0.930809, 0.147602),
          (0.004733, 0.691367, 0.303900))
VISION_MODELS = {"protan": PROTAN, "deutan": DEUTAN, "tritan": TRITAN}

_TUPLE = re.compile(r"\{\s*([0-9.]+)f?\s*,\s*([0-9.]+)f?\s*,\s*([0-9.]+)f?\s*,\s*([0-9.]+)f?\s*\}")
_SCHEME = re.compile(r"^\s*//\s*Scheme\s+(\d+):\s*(.+?)\s*$", re.MULTILINE)
_ROLE_LINE = re.compile(r"^\s*([A-Za-z]\w*)\s*(?:=\s*0)?,\s*$", re.MULTILINE)


def _linear(channel: float) -> float:
    return channel / 12.92 if channel <= 0.04045 else ((channel + 0.055) / 1.055) ** 2.4


def luminance(rgb: tuple[float, float, float]) -> float:
    r, g, b = (_linear(c) for c in rgb)
    return 0.2126 * r + 0.7152 * g + 0.0722 * b


def lstar(rgb: tuple[float, float, float]) -> float:
    y = luminance(rgb)
    return _lstar_from_linear(y)


def _lstar_from_linear(y: float) -> float:
    return 116 * y ** (1 / 3) - 16 if y > 0.008856 else 903.3 * y


def simulate(rgb: tuple[float, float, float], matrix) -> tuple[float, float, float]:
    """The vision model, applied in LINEAR rgb, returning LINEAR rgb.

    The matrices are defined on linear light and preserve luminance, so the
    result is fed straight to `_lstar_from_linear`. Applying `lstar`, which
    de-gammas its input, to an already-linear triple would de-gamma twice:
    it compressed the light end, and it made a grey simulate DIFFERENTLY from
    the same grey under "normal" (grey is a fixed point of every matrix), so
    the four models were not measuring the same thing.
    """
    r, g, b = (_linear(c) for c in rgb)
    out = [matrix[i][0] * r + matrix[i][1] * g + matrix[i][2] * b for i in range(3)]
    return tuple(min(1.0, max(0.0, c)) for c in out)


def perceived_lightness(rgb: tuple[float, float, float], model: str) -> float:
    if model in ("normal", "mono"):
        return lstar(rgb)
    r, g, b = simulate(rgb, VISION_MODELS[model])
    return _lstar_from_linear(0.2126 * r + 0.7152 * g + 0.0722 * b)


MODELS = ("normal", "protan", "deutan", "tritan", "mono")


def _read_header() -> tuple[list[str], dict[str, list[tuple[tuple[float, float, float, float], str]]]]:
    text = HEADER.read_text(encoding="utf-8")

    role_block = text.split("enum class Role", 1)[1].split("Count", 1)[0]
    roles = _ROLE_LINE.findall(role_block)
    assert roles, "parsed no roles from the Role enum"

    table = text.split("kSwatches", 1)[1]
    schemes: dict[str, list[tuple[tuple[float, float, float, float], str]]] = {}
    current: list | None = None
    for line in table.splitlines():
        marker = _SCHEME.match(line)
        if marker:
            current = []
            schemes[marker.group(2)] = current
            continue
        if current is None:
            continue
        for match in _TUPLE.finditer(line):
            rgba = tuple(float(match.group(i)) for i in range(1, 5))
            comment = re.search(r"//\s*(\w+)", line)
            current.append((rgba, comment.group(1) if comment else ""))
    return roles, schemes


ROLES, SCHEMES = _read_header()


def _by_role(scheme: str) -> dict[str, tuple[float, float, float, float]]:
    return {role: rgba for role, (rgba, _) in zip(ROLES, SCHEMES[scheme])}


# ---------------------------------------------------------------- structure

def test_every_scheme_defines_every_role_in_enum_order():
    assert len(ROLES) == 50, (
        f"the Role enum has {len(ROLES)} entries; the palette is built around 50. "
        "If a role was added, add its colour to all four schemes in the same "
        "position -- the binding sites in AppearanceModule.cpp name roles, so a "
        "missing row silently shifts every later colour onto the wrong control.")
    assert set(SCHEMES) == {"Blue / orange (vivid)", "Purple / teal (vivid)",
                            "Natural (muted)", "High contrast"}, set(SCHEMES)
    for name, rows in SCHEMES.items():
        assert len(rows) == len(ROLES), (
            f"{name} defines {len(rows)} colours for {len(ROLES)} roles")
        for role, (_, label) in zip(ROLES, rows):
            assert label == role, (
                f"{name}: row {ROLES.index(role)} is commented {label!r} but the "
                f"enum says {role!r}. The comment is what a human reads to keep "
                "the tables aligned; a stale one hides a shifted colour.")


def test_colour_components_are_in_range():
    for name, rows in SCHEMES.items():
        for role, (rgba, _) in zip(ROLES, rows):
            assert all(0.0 <= c <= 1.0 for c in rgba), f"{name}/{role}: {rgba}"
            assert rgba[3] > 0.0, f"{name}/{role} is fully transparent"


# ------------------------------------------------------------ accessibility

def _collapsed_pairs(schemes: dict[str, dict[str, tuple[float, float, float, float]]]) -> list[str]:
    problems = []
    for name, table in schemes.items():
        for a, b, need in CRITICAL_PAIRS:
            for model in MODELS:
                delta = abs(perceived_lightness(table[a][:3], model)
                            - perceived_lightness(table[b][:3], model))
                if delta < need:
                    problems.append(f"{name}: {a}/{b} {model} L* gap {delta:.1f} < {need}")
    return problems


def test_critical_pairs_separate_in_every_vision_model():
    problems = _collapsed_pairs({name: _by_role(name) for name in SCHEMES})
    assert not problems, (
        "a pair of colours collapses for some viewers:\n  " + "\n  ".join(problems)
        + "\nSeparate the pair by lightness, which survives every model, rather "
          "than by hue, which does not.")


def test_a_planted_identical_pair_is_reported():
    """Negative control: the check that just passed must report a planted collapse."""
    base = {name: dict(_by_role(name)) for name in SCHEMES}
    for a, b, _ in CRITICAL_PAIRS:
        planted = {name: dict(table) for name, table in base.items()}
        for table in planted.values():
            table[b] = table[a]
        reported = _collapsed_pairs(planted)
        assert any(f"{a}/{b}" in line for line in reported), (
            f"identical colours for {a}/{b} were not reported by the same check "
            "that passes on the real palette, so it is not looking at them")


# ------------------------------------------------------- price ladders

MIN_STEP = 5.0


def _ladder_problems(schemes, roles, label):
    problems = []
    for name, table in schemes.items():
        for model in MODELS:
            values = [perceived_lightness(table[role][:3], model) for role in roles]
            for i in range(len(values) - 1):
                gap = values[i + 1] - values[i]
                if gap < MIN_STEP:
                    problems.append(f"{name}: {label} {roles[i]}->{roles[i + 1]} "
                                    f"{model} rises {gap:.1f} L*, needs {MIN_STEP}")
    return problems


def test_price_ladders_rise_in_every_vision_model():
    """A brighter row must be worth more, in every scheme and every model."""
    tables = {name: _by_role(name) for name in SCHEMES}
    problems = (_ladder_problems(tables, BAND_ROLES, "bands")
                + _ladder_problems(tables, PRICE_RAMP_ROLES, "gradient"))
    assert not problems, (
        "a price ladder does not rise with price:\n  " + "\n  ".join(problems)
        + "\nReorder the ladder by lightness, which survives every model, "
          "rather than by hue.")


def test_a_planted_ladder_inversion_is_reported():
    """Negative control: swap two steps and the same check must say so."""
    tables = {name: _by_role(name) for name in SCHEMES}
    for table in tables.values():
        table["LootBand4"], table["LootBand5"] = table["LootBand5"], table["LootBand4"]
    reported = _ladder_problems(tables, BAND_ROLES, "bands")
    assert any("LootBand4->LootBand5" in line for line in reported), (
        "an inverted step was not reported by the check that passes on the real "
        f"ladders, so it is not looking at them: {reported}")


# ------------------------------------------------------------- wiring

def test_the_module_defaults_come_from_the_table():
    esp = ESP.read_text(encoding="utf-8")
    chams = CHAMS.read_text(encoding="utf-8")
    minimap = MINIMAP.read_text(encoding="utf-8")
    roles = _by_role("Blue / orange (vivid)")
    # Where each role's picker is constructed. A role whose owner is not listed
    # here is expected on the ESP card, which is where most of them live.
    sources = {"Chams": chams, "Corpse": minimap}
    for role in ROLES:
        owner = next((text for prefix, text in sources.items() if role.startswith(prefix)), esp)
        assert f"color_schemes::Role::{role}" in owner, (
            f"{role} has no default taken from color_schemes.h, so 'restore "
            "defaults' would disagree with the applied palette.")
    assert roles["ChamsVisible"][3] == 0.75 and roles["ChamsContainerOccluded"][3] == 0.60, (
        "the chams alphas moved; they are part of the look and the shader's "
        "transparency, so changing them is a behaviour change, not a palette one.")


def test_apply_reaches_the_esp_and_the_chams():
    source = APPEARANCE.read_text(encoding="utf-8")
    for role in ROLES:
        assert f"color_schemes::Role::{role}" in source, (
            f"the palette apply path does not name {role}, so pressing Apply "
            "leaves that control on its old colour.")
    assert "chams_module_self" in source, (
        "the chams colours are not reached from the Appearance card, so Apply "
        "restyles the labels and leaves the models vivid.")


def test_the_dropdown_offers_one_entry_per_scheme():
    """A scheme the dropdown omits is a scheme Apply can never select."""
    source = APPEARANCE.read_text(encoding="utf-8")
    match = re.search(r"new SelectValue\(0,\s*\{(.*?)\}\s*,\s*\"a11y_palette\"\)",
                      source, re.DOTALL)
    assert match, (
        "the palette dropdown's initialiser moved or was rewritten; this check "
        "is no longer looking at it, so it would pass without checking anything")
    keys = re.findall(r'"([^"]+)"', match.group(1))
    assert len(keys) == len(SCHEMES), (
        f"the dropdown offers {len(keys)} palettes but the table defines "
        f"{len(SCHEMES)}: {keys}")
    assert len(set(keys)) == len(keys), f"the dropdown names a palette twice: {keys}"


def test_every_scheme_is_offered_in_every_locale():
    offered = ["a11y_blue_orange", "a11y_purple_teal", "a11y_natural",
               "a11y_palette_high_contrast"]
    source = APPEARANCE.read_text(encoding="utf-8")
    for key in offered:
        assert f'"{key}"' in source, f"the palette dropdown does not offer {key}"
    missing = {}
    for path in sorted(LANGS.glob("*.json")):
        text = path.read_text(encoding="utf-8")
        gone = [key for key in offered if f'"{key}"' not in text]
        if gone:
            missing[path.name] = gone
    assert not missing, (
        f"these locales would show raw keys: {missing}")
