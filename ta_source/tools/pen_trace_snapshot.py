"""Pen-trace snapshots: capture and diff the pen-walk's forensic log lines.

Why this exists: `.opencode/handoff-archive/handoff_skeleton_vis_clone_merge.md` §5.4 conditions the
`skeleton_visibility.h` clone merge on "a 500 ms trace dump before and after and
diff the two dumps byte for byte. A trace diff is the only thing that proves the
strings survived." The walk's dump is already gated to at most one window per
500 ms (`log_dump` in skeleton_visibility.h) and lands in the addon log as
`pen-check:` lines (full per-layer trace, only with DEBUG on) plus `pen:` summary
lines (bucket counts). This tool extracts those lines from a shipped log,
normalises the volatile record prefix, and diffs two snapshots.

The strings and the per-block variable assignments are pinned at source level by
`tools/tests/test_pen_diagnostic_strings.py`; this is the empirical half of the
guard. A before/after raid pair is NOT byte-identical input (different shots,
different distances), so `diff` runs verbatim by default and `--shapes` compares
the line grammar with every number blanked -- the level at which a string-changing
merge actually shows up.

Exit codes: 0 identical / clean, 1 differences found (or findings, for extract:
nothing matched), 2 usage error. The 2 = checked nothing convention follows
`tools/audit_config_pointers.py`.

Usage:
  python tools/pen_trace_snapshot.py extract <log> [-o OUT]
  python tools/pen_trace_snapshot.py shapes <snapshot>
  python tools/pen_trace_snapshot.py diff <a> <b> [--shapes]
"""

from __future__ import annotations

import argparse
import difflib
import re
import sys
from pathlib import Path

# The volatile per-record prefix the logger prepends:
#   [2026-11-02 21:35:56.554 pid=15948 tid=18644 DEBUG] pen-check: ...
# Two bracket groups also occur in older log shapes; strip any leading
# bracketed run that ends right before the message.
_PREFIX_RE = re.compile(r"^(?:\[[^\]]*\]\s*)+")

# Lines the two clone blocks can influence. `pen-check:` is the full per-layer
# trace (DECISION/TRACED verdicts come from the two gates); `pen:` is the
# per-window bucket summary (sibling_unreadable vs unreadable still split there).
_TRACE_PREFIXES = ("pen-check:", "pen:")

_HEX_RE = re.compile(r"0x[0-9A-Fa-f]+")
_NUM_RE = re.compile(r"(?<![\w.])-?\d+(?:\.\d+)?(?:[eE][+-]?\d+)?")


def normalise(line: str) -> str:
    """Strip the volatile logger prefix; keep the message verbatim."""
    return _PREFIX_RE.sub("", line.rstrip("\n"))


def is_trace_line(line: str) -> bool:
    msg = normalise(line)
    return msg.startswith(_TRACE_PREFIXES)


def to_shape(line: str) -> str:
    """Blank every number, keep names, structure and quoted strings.

    `L0`/`L1` survive (digit preceded by a letter); `dist=7.97` becomes
    `dist=#`; `presetId=-900` becomes `presetId=#`. Quoted game-object names
    stay -- they are the evidence the sibling sweep ran, not noise.
    """
    s = _HEX_RE.sub("#", line)
    return _NUM_RE.sub("#", s)


def extract(log_path: Path, out_path: Path | None) -> list[str]:
    lines = [
        normalise(line)
        for line in log_path.read_text(encoding="utf-8", errors="replace").splitlines()
        if is_trace_line(line)
    ]
    if out_path is not None:
        out_path.write_text("\n".join(lines) + ("\n" if lines else ""), encoding="utf-8")
    return lines


def diff(a_path: Path, b_path: Path, shapes: bool) -> list[str]:
    def load(p: Path) -> list[str]:
        lines = p.read_text(encoding="utf-8", errors="replace").splitlines()
        if shapes:
            lines = sorted({to_shape(line) for line in lines})
        return lines

    a, b = load(a_path), load(b_path)
    return list(
        difflib.unified_diff(a, b, fromfile=str(a_path), tofile=str(b_path), lineterm="")
    )


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_extract = sub.add_parser("extract", help="pull pen trace lines out of a log")
    p_extract.add_argument("log", type=Path)
    p_extract.add_argument("-o", "--out", type=Path, default=None,
                           help="write the snapshot here (default: stdout)")

    p_shapes = sub.add_parser("shapes", help="print the number-blanked grammar of a snapshot")
    p_shapes.add_argument("snapshot", type=Path)

    p_diff = sub.add_parser("diff", help="compare two snapshots")
    p_diff.add_argument("a", type=Path)
    p_diff.add_argument("b", type=Path)
    p_diff.add_argument("--shapes", action="store_true",
                        help="compare number-blanked grammar instead of verbatim lines")

    args = parser.parse_args(argv)

    # Raid logs carry non-ASCII object names (Cyrillic item names appear in
    # quoted spans); a cp1252 console cannot encode them. Display-only escape:
    # files are always written UTF-8.
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(errors="backslashreplace")

    if args.cmd == "extract":
        lines = extract(args.log, args.out)
        if not lines:
            print("extract: no pen-check:/pen: lines in %s -- nothing captured "
                  "(DEBUG off, or no pen walk ran)" % args.log, file=sys.stderr)
            return 2
        if args.out is None:
            print("\n".join(lines))
        else:
            print("extract: %d line(s) -> %s" % (len(lines), args.out))
        return 0

    if args.cmd == "shapes":
        lines = [
            normalise(line)
            for line in args.snapshot.read_text(encoding="utf-8", errors="replace").splitlines()
        ]
        if not lines:
            print("shapes: %s is empty -- nothing to shape" % args.snapshot, file=sys.stderr)
            return 2
        for shape in sorted({to_shape(line) for line in lines}):
            print(shape)
        return 0

    # diff
    if not args.a.exists() or not args.b.exists():
        print("diff: snapshot file missing", file=sys.stderr)
        return 2
    delta = diff(args.a, args.b, args.shapes)
    for line in delta:
        print(line)
    if delta:
        print("diff: %d delta line(s)" % len(delta), file=sys.stderr)
        return 1
    print("diff: identical")
    return 0


if __name__ == "__main__":
    sys.exit(main())
