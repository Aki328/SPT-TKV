"""Which per-frame module bodies have no Tracy zone, ranked by where to look first.

WHY THIS EXISTS. `tools/tracy/README.md` records the finding that shapes the whole
profiling practice here: `frame::AimbotModule::gameworld_update` measured 174.84 s
of self time with 99.92% of it inside regions that had no zone at all, and eleven
zones later the answer was in the next capture. "Unzoned" is the single most
expensive state a hot function can be in, and it is invisible from the source --
nothing warns you, and the module still shows up as one tidy row in the export
because `ModuleManager::apply` names every module dynamically.

This is a HEAD START for the next capture, not a substitute for one.

WHAT IT IS NOT. A cost ranking. Method length is a *size*, not a measurement, and
this project has measured 83x swings in call count between sessions on the same
binary. Nothing here says a region is expensive; it says that if it were, you would
not be able to tell from the export. Those are different questions and only a
capture answers the second.

WHY NOT A CALL GRAPH. Per-frame dispatch reaches every module through
`std::function<void(Module*)>` over a `std::vector<PVOID>` of `Module*`, then a
virtual call; IL2CPP entry points are runtime-resolved function pointers; hooks are
installed by string name. A static analyser resolves none of that and would report
the whole mod as dead. See docs/CLEANUP_AUDIT.md 19.2 for the same failure against ISIL.

EXIT CODES
    0  measured, and no unzoned per-frame body over --min-lines
    1  measured, and at least one such body was found
    2  it checked NOTHING -- the same contract as dup_scan.py and map_icf.py.
       Exit 2 is not 0. A tool that cannot report a gap must not report a clean tree.

USAGE
    python tools/zone_gap.py
    python tools/zone_gap.py --min-lines 40
    python tools/zone_gap.py --json
    python tools/zone_gap.py --list-zones          # the current zone inventory
"""
from __future__ import annotations

import argparse
import json
import os
import re
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
IMPL = os.path.join(REPO, "TarkovAddons", "module", "impl")
MANAGER_H = os.path.join(REPO, "TarkovAddons", "module", "ModuleManager.h")

# The three hooks ModuleManager drives every frame. A zone is worth adding inside
# one of these; a zone inside a menu handler that runs on a click is not the same
# investment, which is why only these are scanned.
HOT = ("draw_overlay", "application_update", "gameworld_update")

# Registered in ModuleManager as `module(new XModule(...))`.
REGISTERED_RE = re.compile(r"module\(new\s+([A-Za-z_][A-Za-z0-9_]*)")

# A member-function DEFINITION. The leading `Class::` requirement is load-bearing:
# without it this matches every call site too, which on the first run reported a
# 194-line "function" in a 1287-line file and thirty-odd phantom definitions in a
# 463-line one. Both were call sites.
DEF_RE = re.compile(
    r"^\s*(?:[A-Za-z_][A-Za-z0-9_:<>*&\s]*?\s)?"      # optional return type
    r"([A-Za-z_][A-Za-z0-9_]*)::(" + "|".join(HOT) + r")\s*\(")


def registered_modules() -> list[str]:
    """Module names from ModuleManager.h -- the registration list is ground truth.

    Globbing impl/*.h instead would pick up BotControlModule and LockedDoorsModule
    (both registered, neither a Module subclass) alongside every type that is never
    constructed, and a "which modules are unzoned" answer built on that is answering
    a different question.
    """
    if not os.path.exists(MANAGER_H):
        return []
    text = open(MANAGER_H, encoding="utf-8", errors="replace").read()
    return sorted(set(REGISTERED_RE.findall(text)))


def zone_count(path: str) -> int:
    if not os.path.exists(path):
        return 0
    with open(path, encoding="utf-8", errors="replace") as fh:
        return fh.read().count("TA_ZONE_N(")


def hot_definitions(path: str) -> list[tuple[str, int, int]]:
    """[(method, start_line, body_lines)] for hot-method DEFINITIONS in one file."""
    if not os.path.exists(path):
        return []
    src = open(path, encoding="utf-8", errors="replace").read().splitlines()
    found = []
    for i, line in enumerate(src):
        m = DEF_RE.match(line)
        if not m:
            continue
        depth = 0
        opened = False
        end = None
        for j in range(i, min(i + 600, len(src))):
            depth += src[j].count("{") - src[j].count("}")
            if "{" in src[j]:
                opened = True
            if opened and depth <= 0:
                end = j
                break
        if end is not None:
            found.append((m.group(2), i + 1, end - i + 1))
    return found


def scan(min_lines: int) -> tuple[list[dict], list[str], list[dict]]:
    mods = registered_modules()
    if not mods:
        return [], [], []
    rows: list[dict] = []
    zoned: list[str] = []
    for m in mods:
        cpp = os.path.join(IMPL, m + ".cpp")
        hdr = os.path.join(IMPL, m + ".h")
        if zone_count(cpp) + zone_count(hdr):
            zoned.append(m)
            continue
        for path in (cpp, hdr):
            for meth, line, n in hot_definitions(path):
                if n >= min_lines:
                    rows.append({
                        "module": m,
                        "method": meth,
                        "file": os.path.relpath(path, REPO).replace(os.sep, "/"),
                        "line": line,
                        "lines": n,
                    })
    rows.sort(key=lambda r: -r["lines"])
    return rows, zoned, mods


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--min-lines", type=int, default=10,
                    help="report a body only at or above this length (default 10)")
    ap.add_argument("--json", action="store_true")
    ap.add_argument("--list-zones", action="store_true",
                    help="print the zone inventory instead of the gap scan")
    ap.add_argument("--names", action="store_true",
                    help="with --list-zones, also print every live zone name")
    args = ap.parse_args()

    if args.list_zones:
        return list_zones(show_names=args.names)

    if args.min_lines < 1:
        print("--min-lines must be >= 1", file=sys.stderr)
        return 2

    rows, zoned, mods = scan(args.min_lines)

    # Fail closed. The three conditions below each produced a clean-looking report
    # while measuring nothing, which is the whole reason exit 2 exists.
    if not mods:
        print("no registered modules found in ModuleManager.h -- "
              "the scan looked at nothing", file=sys.stderr)
        return 2
    if not os.path.isdir(IMPL):
        print(f"module/impl not found at {IMPL} -- the scan looked at nothing",
              file=sys.stderr)
        return 2
    # Every module unzoned AND every body unaccounted for means the definition
    # matcher stopped matching -- e.g. the return-type regex met something it does
    # not cover. That is a broken scanner, not a clean tree.
    if not zoned and not rows:
        print("matched no zones AND no bodies: the definition matcher is broken, "
              "not the tree. Refusing to report a clean scan.", file=sys.stderr)
        return 2

    if args.json:
        print(json.dumps({
            "registered_modules": len(mods),
            "modules_with_own_zones": len(zoned),
            "min_lines": args.min_lines,
            "gaps": rows,
        }, indent=2))
        return 1 if rows else 0

    print("Unzoned per-frame bodies, largest first.\n")
    print("  SIZE IS NOT COST. This ranks where to instrument, not what is slow.\n")
    if rows:
        for r in rows:
            print("  %5d lines  %-24s %-18s %s:%d"
                  % (r["lines"], r["module"], r["method"], r["file"], r["line"]))
    else:
        print("  (none at or above --min-lines %d)" % args.min_lines)
    print("\n%d registered module(s); %d carry a TA_ZONE_N in their own .cpp/.h; "
          "%d unzoned body/bodies over %d lines."
          % (len(mods), len(zoned), len(rows), args.min_lines))
    print("A module with no zone of its own is still measured: ModuleManager::apply")
    print("names every module dynamically, so it gets a row. What is missing is the")
    print("decomposition -- which is what found aimbot::fireport_resolve.")
    return 1 if rows else 0


def strip_comments(text: str) -> str:
    """Remove // and /* */ comments, preserving line structure.

    Load-bearing, not tidiness. `util/tracy_bridge.h:29` contains, inside its own
    usage example:

        //         TA_ZONE_N("item_db::build");     // named span

    A textual scan that does not strip comments counts that as a live zone, and it
    did: the rg recipe in tools/tracy/README.md reported 158 distinct names when 157
    of them are code. That is the same defect test_profile_path.py exists to catch --
    a checker that can match its own documentation is not a checker -- reached by a
    *different* route than the one that file was written for.

    Newlines are kept so reported line numbers still point at the source. String
    literals are preserved, because a zone name IS a string literal; a `//` inside
    one must not truncate the rest of the file.
    """
    out: list[str] = []
    i, n = 0, len(text)
    state = None  # None | 'line' | 'block' | '"' | "'"
    while i < n:
        c = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if state is None:
            if c == "/" and nxt == "/":
                state = "line"
                out.append("  ")
                i += 2
                continue
            if c == "/" and nxt == "*":
                state = "block"
                out.append("  ")
                i += 2
                continue
            if c == '"':
                state = '"'
            out.append(c)
            i += 1
            continue
        if state == "line":
            if c == "\n":
                state = None
                out.append("\n")
            else:
                out.append(" ")
            i += 1
            continue
        if state == "block":
            if c == "*" and nxt == "/":
                state = None
                out.append("  ")
                i += 2
                continue
            out.append("\n" if c == "\n" else " ")
            i += 1
            continue
        # inside a string or char literal
        out.append(c)
        if c == "\\":
            if i + 1 < n:
                out.append(nxt)
                i += 2
                continue
        elif (state == '"' and c == '"') or (state == "'" and c == "'"):
            state = None
        i += 1
    return "".join(out)


def list_zones(show_names: bool = False) -> int:
    """The zone inventory, recounted rather than quoted.

    A name that stops appearing is indistinguishable from one that was deleted, and
    nothing fails when a zone is added. tools/tracy/README.md records this count
    being wrong as 65, 79, 82, 93 and 113 across revisions.
    """
    root = os.path.join(REPO, "TarkovAddons")
    literal_re = re.compile(r'TA_ZONE_N\("([^"]+)"\)')
    # The one site that is NOT a literal: TA_ZONE_N(module->name.data()). Needs the
    # negative lookahead. A plain literal search misses it, which is how a count can
    # look checked and be short by one.
    dynamic_re = re.compile(r'TA_ZONE_N\((?!")')
    skip_dirs = {"x64", "out", "GameDump", "external"}

    names: set[str] = set()
    literal_sites = 0
    all_sites = 0
    files: set[str] = set()
    dynamic: list[str] = []
    macro_hits = 0

    for dp, dns, fns in os.walk(root):
        dns[:] = [d for d in dns if d not in skip_dirs]
        for fn in fns:
            if not fn.endswith((".h", ".cpp")):
                continue
            p = os.path.join(dp, fn)
            raw = open(p, encoding="utf-8", errors="replace").read()
            if "TA_ZONE_N(" not in raw:
                continue
            rel = os.path.relpath(p, root).replace(os.sep, "/")
            text = strip_comments(raw)
            n_sites = text.count("TA_ZONE_N(")
            # The macro definition and its no-op twin are not call sites.
            if rel.endswith("util/tracy_bridge.h"):
                macro_hits += n_sites
                continue
            files.add(rel)
            all_sites += n_sites
            literal_sites += len(literal_re.findall(text))
            names.update(literal_re.findall(text))
            for i, line in enumerate(text.splitlines(), 1):
                if "TA_ZONE_N(" in line and dynamic_re.search(line):
                    dynamic.append("%s:%d: %s" % (rel, i, line.strip()[:68]))

    if not names and not all_sites:
        print("no TA_ZONE_N sites found -- the scan looked at nothing", file=sys.stderr)
        return 2

    print("distinct literal zone names : %d" % len(names))
    print("literal-name sites           : %d" % literal_sites)
    print("all TA_ZONE_N( call sites    : %d" % all_sites)
    print("files carrying a call site   : %d" % len(files))
    print("dynamically-named sites      : %d  (a literal search cannot see these)"
          % len(dynamic))
    print("excluded from the above      : %d TA_ZONE_N in util/tracy_bridge.h "
          "(the macro + its no-op twin)" % macro_hits)
    for d in dynamic:
        print("    " + d)
    if show_names:
        print()
        print("all %d live zone names:" % len(names))
        for n in sorted(names):
            print("  " + n)
    print()
    print("COMMENTS ARE STRIPPED before counting. tracy_bridge.h's own usage example")
    print('lives inside a // comment, and a plain rg scan counts it -- that is where')
    print("the 158 in older revisions came from. The independent cross-check is:")
    print("  rg -oP 'TA_ZONE_N\\(\"\\K[^\"]+' TarkovAddons -g '!x64/**' \\")
    print("    | sed 's/^[^:]*://' | sort -u | wc -l")
    print("NOTE the sed: rg -o prints file:match, so without it you count distinct")
    print("LOCATIONS, not distinct names. They differ whenever one name is used twice.")
    return 0


if __name__ == "__main__":
    sys.exit(main())