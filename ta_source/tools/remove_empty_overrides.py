#!/usr/bin/env python3
"""Remove the now-redundant empty per-module overrides of the four defaulted hooks.

WHY THIS EXISTS. ``Module.h`` made ``draw_overlay``, ``application_update()``,
``gameworld_update()`` and ``init()`` defaulted no-ops (not pure virtual). Every
module that did nothing on a hook therefore still carries an empty override that
is now redundant: it overrides a no-op with a no-op. ``map_icf.py`` measured ~99
such empty overrides; this tool deletes them so a module that does nothing on a
hook simply stops declaring it.

WHAT IT REMOVES, precisely:
  * out-of-line empty bodies in ``module/impl/*.cpp``:
        void X::init() {}            (and multi-line ``{ /* comment */ }``)
  * inline empty overrides in ``module/impl/*.h``:
        void init() override {}
  * the matching ``... override;`` declarations in the ``.h``, for every hook
    whose out-of-line body was removed (single- and multi-line signatures).

INVARIANTS (read before trusting it):
  * ``Module.h`` MUST already carry the defaulted hooks. This tool only deletes;
    it does not change the base class. Run it only after that commit.
  * Byte-preserving: files are read/written as UTF-8 with NO BOM/line-ending
    rewrite. The BOM (U+FEFF) and CRLF survive exactly as they were. The earlier
    scratch version broke this by using ``utf-8-sig`` text mode -- do not "fix"
    the ``.decode('utf-8')`` / ``.encode('utf-8')`` round-trip back to text mode.
  * Anchored on ``void``: the matcher starts at the return type, so a removal
    does not leave a dangling ``void `` line behind (the earlier scratch version
    matched ``Class::hook`` and left that fragment).

EXCLUDE. Modules another agent was actively editing when this tool was written
(item-spawn/loot-physics workstream) are skipped so a run does not entangle with
in-flight work. Clear the set once the branch is quiescent to process them too.

NOT VERIFIED. No MSVC here. After applying, the change owes a full ``Prod|x64``
build + link (a header-only deletion cannot see a leftover orphan declaration or
a missing definition). Run ``python -m pytest tools/tests -q`` and
``python tools/test_brace_balance.py`` on the way.

USAGE
    python tools/remove_empty_overrides.py            # dry-run: print scope
    python tools/remove_empty_overrides.py --apply    # write
    python tools/remove_empty_overrides.py --exclude=   # include the EXCLUDE set
"""
from __future__ import annotations

import argparse
import collections
import glob
import os
import re
import sys

HOOKS = ("init", "draw_overlay", "application_update", "gameworld_update")
ROOT = os.path.join(os.path.dirname(__file__), "..", "TarkovAddons", "module", "impl")
# Another agent's in-flight files. Clear when the branch is quiescent.
EXCLUDE = {"ItemModule", "WorldModule", "PlayerModule"}


def strip_comments(text: str) -> str:
    text = re.sub(r"//[^\n]*", "", text)
    return re.sub(r"/\*.*?\*/", "", text, flags=re.S)


def is_empty(inner: str) -> bool:
    return strip_comments(inner).strip() == ""


def read_text(path: str) -> str:
    # UTF-8 decode keeps BOM (U+FEFF) and CRLF exactly; text-mode open would not.
    with open(path, "rb") as fh:
        return fh.read().decode("utf-8")


def write_text(path: str, text: str) -> None:
    with open(path, "wb") as fh:
        fh.write(text.encode("utf-8"))


def remove_line_ranges(lines: list[str], ranges: list[tuple[int, int]]) -> list[str]:
    drop = {i for a, b in ranges for i in range(a, b + 1)}
    return [line for i, line in enumerate(lines) if i not in drop]


def find_outofline(cpp: str) -> list[tuple[str, str, int, int]]:
    """Return (class, hook, start_line, end_line) for each empty out-of-line body."""
    src = read_text(cpp)
    out = []
    pat = re.compile(
        r"\bvoid\s+(\w+)::(init|draw_overlay|application_update|gameworld_update)\s*\(([^)]*)\)\s*(\{|$)"
    )
    for m in pat.finditer(src):
        cls, hook, params, _ = m.groups()
        if hook == "application_update" and params.strip() != "":
            continue
        bpos = src.find("{", m.end() - 1)
        if bpos == -1:
            continue
        depth, k = 0, bpos
        while k < len(src):
            c = src[k]
            if c == "{":
                depth += 1
            elif c == "}":
                depth -= 1
                if depth == 0:
                    break
            k += 1
        if k >= len(src) or not is_empty(src[bpos + 1:k]):
            continue
        out.append((cls, hook, src.count("\n", 0, m.start()), src.count("\n", 0, k)))
    return out


def find_inline(h: str) -> list[tuple[str, int, int]]:
    """Return (hook, start_line, end_line) for each inline ``override {}`` body."""
    src = read_text(h)
    out = []
    pat = re.compile(
        r"\bvoid\s+(init|draw_overlay|application_update|gameworld_update)\s*\(([^)]*)\)\s*override\s*\{\s*(?:/\*.*?\*/\s*)?\}"
    )
    for m in pat.finditer(src):
        hook, params = m.groups()
        if hook == "application_update" and params.strip() != "":
            continue
        out.append((hook, src.count("\n", 0, m.start()), src.count("\n", 0, m.end() - 1)))
    return out


def start_re_for(hook: str) -> re.Pattern:
    if hook == "init":
        return re.compile(r"^\s*void\s+init\s*\(\s*\)\s+override\s*;")
    if hook == "application_update":
        return re.compile(r"^\s*void\s+application_update\s*\(\s*\)\s+override\s*;")
    if hook == "draw_overlay":
        return re.compile(r"^\s*void\s+draw_overlay\s*\(")
    if hook == "gameworld_update":
        return re.compile(r"^\s*void\s+gameworld_update\s*\(")
    raise ValueError(hook)


def remove_decls(lines: list[str], hook: str, count: int) -> tuple[list[str], int]:
    if count <= 0:
        return lines, 0
    start_re = start_re_for(hook)
    removed, out, i, n = 0, [], 0, len(lines)
    while i < n:
        if removed < count and start_re.match(lines[i]):
            j = i
            while j < n and "override;" not in lines[j]:
                j += 1
            if j >= n:
                out.append(lines[i]); i += 1
                continue
            i = j + 1
            removed += 1
        else:
            out.append(lines[i]); i += 1
    return out, removed


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--apply", action="store_true", help="write the removals (default: dry-run)")
    ap.add_argument("--exclude", nargs="?", default=",".join(EXCLUDE),
                    help="comma-separated module basenames to skip (default: the EXCLUDE set)")
    args = ap.parse_args()
    exclude = {e for e in args.exclude.split(",") if e}

    cpp_ranges: dict[str, list[tuple[int, int]]] = {}
    decl_counts: dict[str, collections.Counter] = collections.defaultdict(collections.Counter)
    for cpp in sorted(glob.glob(os.path.join(ROOT, "*.cpp"))):
        base = os.path.basename(cpp)[:-4]
        if base in exclude:
            continue
        defs = find_outofline(cpp)
        if defs:
            cpp_ranges[cpp] = [(d[2], d[3]) for d in defs]
            for cls, hook, _, _ in defs:
                decl_counts[cpp[:-4] + ".h"][hook] += 1

    h_inline: dict[str, list[tuple[int, int]]] = {}
    for h in sorted(glob.glob(os.path.join(ROOT, "*.h"))):
        base = os.path.basename(h)[:-2]
        if base in exclude:
            continue
        inl = find_inline(h)
        if inl:
            h_inline[h] = [(s[1], s[2]) for s in inl]

    def report() -> None:
        total = sum(len(v) for v in cpp_ranges.values()) + sum(len(v) for v in h_inline.values())
        print(f"out-of-line bodies to remove : {sum(len(v) for v in cpp_ranges.values())} across {len(cpp_ranges)} .cpp")
        print(f"inline `override {{}}` to remove: {sum(len(v) for v in h_inline.values())} across {len(h_inline)} .h")
        print(f"`override;` decls to remove    : {sum(sum(c.values()) for c in decl_counts.values())} across {len(decl_counts)} .h")
        print(f"TOTAL                         : {total}")
        print("excluded modules              :", sorted(exclude) or "(none)")
        for cpp, ranges in cpp_ranges.items():
            print(f"  {os.path.relpath(cpp)}: {len(ranges)} body/bodies")

    if not args.apply:
        report()
        print("\nDRY RUN -- pass --apply to write.")
        return 0

    for cpp, ranges in cpp_ranges.items():
        lines = read_text(cpp).split("\n")
        write_text(cpp, "\n".join(remove_line_ranges(lines, ranges)))

    for h, ranges in h_inline.items():
        lines = read_text(h).split("\n")
        write_text(h, "\n".join(remove_line_ranges(lines, ranges)))

    for h, counts in decl_counts.items():
        lines = read_text(h).split("\n")
        for hook in HOOKS:
            if counts.get(hook, 0) <= 0:
                continue
            lines, removed = remove_decls(lines, hook, counts[hook])
            if removed != counts[hook]:
                print(f"WARN {h}: wanted {counts[hook]} {hook} decls, removed {removed}", file=sys.stderr)
        write_text(h, "\n".join(lines))

    print("APPLIED.")
    report()
    return 0


if __name__ == "__main__":
    sys.exit(main())
