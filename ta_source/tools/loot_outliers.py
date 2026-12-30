"""Flag anomalous loose-loot spawn points in SPT's per-location server data.

WHY THIS EXISTS. The Labs LEDX honeypot (tools/handoff_honeypot_loot_oob.md) was
found by statistics, not by a flag: BSG authors 15 of the 20 weighted group
positions of `loot_LEDx_5vs25` at ONE coordinate 24 m below the map floor, so 75%
of that LEDX spawns somewhere no player can reach. There is no per-item honeypot
field anywhere in the client IL, so the authored spawn table is the only offline
oracle for "is this placement legitimate".

This tool asks the same question of every location, so a new rigged spawn is a
re-run away rather than a screenshot away.

THREE SIGNALS, all measured against the map's OWN population -- a fixed threshold
would flag Shoreline's and Reserve's genuine underground levels, which are
populated, and miss Labs' single buried item, which is not.

  height-gap   the largest discontinuity in the sorted spawn heights, when the
               far side holds <2% of the population. Labs: a 23.3 m gap with one
               point below it. A real lower level has many points below it.
  isolated     3D nearest-neighbour distance above 3x the map's own p99. Labs'
               buried LEDX is the most isolated of 1429 points (25.88 m against
               a 0.66 m median) while its HORIZONTAL neighbour is 0.74 m away --
               directly underneath ordinary loot.
  group-repeat one coordinate appearing >=3 times inside a single spawn point's
               weighted GroupPositions. This is probability weighting by hand,
               and it is the signal that proved intent rather than accident.

A finding is a REPORT, not a verdict: it says the placement is anomalous, not
that the live server bans on pickup. Nothing here reads the game process.

Usage:
    python -m pip install numpy scipy
    python tools/loot_outliers.py <SPT_Data/database>
    python tools/loot_outliers.py <SPT_Data/database> --json

Exit: 0 = no findings, 1 = findings, 2 = checked nothing (no data, or no scipy).
"""

import argparse
import json
import os
import sys
from collections import Counter

try:
    import numpy as np
    from scipy.spatial import cKDTree
except ImportError:
    print("loot_outliers needs numpy and scipy: python -m pip install numpy scipy",
          file=sys.stderr)
    sys.exit(2)

# A gap smaller than this is floor-to-floor variation, not a void.
MIN_GAP_M = 8.0
# The far side of a gap must be this small a share of the population to count as
# an anomaly rather than a level.
MINORITY_SHARE = 0.02
ISOLATION_P99_MULT = 3.0
ISOLATION_FLOOR_M = 5.0
GROUP_REPEAT_MIN = 3


def load_json(path):
    with open(path, encoding="utf-8") as fh:
        return json.load(fh)


def item_namer(database):
    """tpl -> display name, from the English locale with the raw _name as fallback."""
    names = {}
    items_path = os.path.join(database, "templates", "items.json")
    locale_path = os.path.join(database, "locales", "global", "en.json")
    if os.path.isfile(items_path):
        for tpl, item in load_json(items_path).items():
            if isinstance(item, dict):
                names[tpl] = item.get("_name") or tpl
    if os.path.isfile(locale_path):
        locale = load_json(locale_path)
        for tpl in list(names):
            pretty = locale.get(tpl + " Name")
            if pretty:
                names[tpl] = pretty
    return lambda tpl: names.get(tpl, tpl)


def position(template):
    p = template.get("Position") or {}
    return (float(p.get("x", 0.0)), float(p.get("y", 0.0)), float(p.get("z", 0.0)))


def nearest_neighbours(pts):
    """Exact 3D nearest-neighbour distance for every point.

    k=2 because the first hit is the point itself. Coincident spawn points
    therefore yield 0, which is the truth about the nearest OTHER point.
    """
    a = np.asarray(pts, dtype=float)
    d, _ = cKDTree(a).query(a, k=2)
    return d[:, 1].tolist()


def percentile(values, frac):
    s = sorted(values)
    return s[min(len(s) - 1, int(len(s) * frac))]


def height_gap_outliers(pts):
    """Indices on the minority side of the largest qualifying height discontinuity."""
    order = sorted(range(len(pts)), key=lambda i: pts[i][1])
    ys = [pts[i][1] for i in order]
    best = None
    for k in range(len(ys) - 1):
        gap = ys[k + 1] - ys[k]
        if gap < MIN_GAP_M:
            continue
        below, above = k + 1, len(ys) - (k + 1)
        for side, count in (("below", below), ("above", above)):
            if count == 0 or count > MINORITY_SHARE * len(ys):
                continue
            if best is None or gap > best[0]:
                best = (gap, side, count)
    if best is None:
        return [], None
    gap, side, count = best
    idx = order[:count] if side == "below" else order[-count:]
    return idx, {"gap_m": round(gap, 3), "side": side, "count": count}


def group_repeats(spawnpoint):
    """Coordinates repeated inside this spawn point's own weighted group."""
    groups = spawnpoint.get("template", {}).get("GroupPositions") or []
    counts = Counter(position(g) for g in groups)
    return {p: n for p, n in counts.items() if n >= GROUP_REPEAT_MIN}


def scan_location(path, name_of):
    data = load_json(path)
    findings = []
    checked = 0
    for list_name in ("spawnpoints", "spawnpointsForced"):
        sps = data.get(list_name) or []
        if len(sps) < 2:
            continue
        checked += len(sps)
        pts = [position(sp.get("template", {})) for sp in sps]
        nn = nearest_neighbours(pts)
        p99 = percentile(nn, 0.99)
        iso_cut = max(ISOLATION_P99_MULT * p99, ISOLATION_FLOOR_M)
        gap_idx, gap_info = height_gap_outliers(pts)
        gap_set = set(gap_idx)

        for i, sp in enumerate(sps):
            template = sp.get("template", {})
            signals = {}
            if i in gap_set:
                signals["height-gap"] = gap_info
            if nn[i] > iso_cut:
                signals["isolated"] = {"nn_m": round(nn[i], 2), "p99_m": round(p99, 2),
                                       "cut_m": round(iso_cut, 2)}
            repeats = group_repeats(sp)
            if repeats:
                signals["group-repeat"] = {
                    "repeats": [{"position": list(p), "count": n} for p, n in repeats.items()],
                    "group_size": len(template.get("GroupPositions") or []),
                }
            if not signals:
                continue
            tpls = [it.get("_tpl") for it in template.get("Items", []) if it.get("_tpl")]
            findings.append({
                "list": list_name,
                "id": template.get("Id", "?"),
                "position": list(pts[i]),
                "probability": sp.get("probability"),
                "always_spawn": template.get("IsAlwaysSpawn"),
                "use_gravity": template.get("useGravity"),
                "items": [{"tpl": t, "name": name_of(t)} for t in dict.fromkeys(tpls)],
                "signals": signals,
            })
    return checked, findings


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("database", help="path to SPT_Data/database")
    ap.add_argument("--json", action="store_true", help="emit machine-readable findings")
    args = ap.parse_args()

    locations = os.path.join(args.database, "locations")
    if not os.path.isdir(locations):
        print("no locations directory under %s -- checked nothing" % args.database, file=sys.stderr)
        return 2
    name_of = item_namer(args.database)

    total_checked = 0
    locations_scanned = 0
    all_findings = {}
    for loc in sorted(os.listdir(locations)):
        path = os.path.join(locations, loc, "looseLoot.json")
        if not os.path.isfile(path):
            continue
        checked, findings = scan_location(path, name_of)
        total_checked += checked
        locations_scanned += 1
        if findings:
            all_findings[loc] = findings

    if total_checked == 0:
        print("no looseLoot.json with spawn points under %s -- checked nothing" % locations,
              file=sys.stderr)
        return 2

    if args.json:
        print(json.dumps({"checked": total_checked, "locations": locations_scanned,
                          "findings": all_findings}, indent=1))
        return 1 if all_findings else 0

    print("checked %d spawn points across %d location(s); %d with findings"
          % (total_checked, locations_scanned, len(all_findings)))
    if not all_findings:
        print("no anomalies")
        return 0
    for loc, findings in all_findings.items():
        print("\n=== %s (%d) ===" % (loc, len(findings)))
        for f in findings:
            p = f["position"]
            print("  (%9.3f,%9.3f,%9.3f)  %s" % (p[0], p[1], p[2], f["id"].split(" [")[0]))
            print("      list=%s prob=%s always=%s gravity=%s"
                  % (f["list"], f["probability"], f["always_spawn"], f["use_gravity"]))
            for it in f["items"]:
                print("      item %s  %s" % (it["tpl"], it["name"]))
            for sig, info in f["signals"].items():
                print("      %-13s %s" % (sig, json.dumps(info)))
    return 1


if __name__ == "__main__":
    sys.exit(main())