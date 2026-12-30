#!/usr/bin/env python3
"""Run only the tests a change can actually affect.

    python tools/test_scope.py select          # what WOULD run
    python tools/test_scope.py run             # run it
    python tools/test_scope.py explain <path>  # why
    python tools/test_scope.py report          # every test file's scope
    python tools/test_scope.py derive          # re-measure the map
    python tools/test_scope.py check           # is the map honest

THE PROBLEM THIS SOLVES
-----------------------
`tools/tests` is 900+ cases. A change is often twenty lines. Running the whole
batch for every edit is slow enough that people stop running it, and a suite
that is not run is worth nothing.

THE ANSWER
----------
A MAP, measured rather than declared. `derive` runs the suite under an audit
hook that records every repository file each test opens, and writes
`tools/tests/scope.json`. `select` then answers "given these changed files,
which tests could possibly notice?" and `run` runs exactly those.

THREE BUCKETS, AND THE DIFFERENCE BETWEEN THEM IS THE POINT
------------------------------------------------------------
    TARGETED  the test is about the change. It runs.
    WIDE      the test reads a large part of the tree, so every change
              selects it. It is an INVARIANT, not a check of this change,
              and it is most of the suite's wall time. It is left out of a
              scoped run by default; `--with-wide` runs it too.
    UNKNOWN   the test started a child whose scope could not be measured.
              It might be about anything, so it ALWAYS runs. Skipping an
              unknown is guessing, and this tool does not guess small.

WHAT THE SELECTION IS NOT
-------------------------
It is not a proof that nothing else was affected. It is a fast path that is
MEASURED, and `check` exists to keep it honest: a test file that is missing
from the map is a hole, because scoping would silently skip it. The full suite
still runs before a merge.

EXIT CODES
    0  a selection was made, and it was not empty
    1  a problem was found (stale map, a hole, an unmapped path in --strict)
    2  NOTHING was checked -- no map, no git, no selection
"""
from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from scope_map import (  # noqa: E402  (the path has to be set first)
    MAP_PATH,
    MAP_VERSION,
    TESTS_DIR,
    REPO,
    Selection,
    ancestors,
    changed_files,
    empty_map,
    first_party_files,
    includers_closure,
    load_map,
    normalise_nodeid,
    repo_rel,
    save_map,
    select,
)

NODES_FILE = REPO / "build" / "scope" / "selected_nodes.txt"


# ---------------------------------------------------------------------------
# helpers
# ---------------------------------------------------------------------------

def _resolve_changes(args) -> list[tuple[str, str]]:
    """The `(status, path)` list the selection is computed from."""
    if args.paths:
        return [("M", p.replace("\\", "/")) for p in args.paths]
    return changed_files(args.base)


def _load_map(path) -> tuple[dict, str | None]:
    try:
        data = load_map(path)
    except ValueError as exc:
        return {}, str(exc)
    if not data:
        return {}, f"there is no scope map at {path}"
    return data, None


def _print_selection(selection: Selection, changes, as_json: bool) -> None:
    if as_json:
        print(json.dumps({
            "selected": sorted(selection.selected),
            "targeted": sorted(selection.targeted()),
            "wide": sorted(selection.wide),
            "files": sorted(selection.files()),
            "uncovered": selection.uncovered,
            "affected": sorted(selection.affected),
        }, indent=1))
        return
    print(f"changed: {len(changes)} path(s)")
    for status, path in changes:
        hits = selection.per_change.get(path, set())
        mark = "" if hits else "   <-- NOTHING READS THIS"
        print(f"  {status} {path}  -> {len(hits)} test(s){mark}")
        for node in sorted(hits)[:12]:
            print(f"        {node}")
        if len(hits) > 12:
            print(f"        ... and {len(hits) - 12} more")
    print()
    print(f"selected {len(selection.selected)} test(s) in "
          f"{len(selection.files())} file(s)")
    if selection.wide:
        print(f"  of which {len(selection.wide)} are TREE-WIDE (they read the "
              f"whole tree, so every change selects them, and they are "
              f"invariants rather than checks of this change), in "
              f"{len(selection.wide_files())} file(s):")
        for module in sorted(selection.wide_files()):
            print(f"      {module}")
    if selection.unknown:
        print(f"  of which {len(selection.unknown)} have an UNMEASURABLE scope "
              f"(a child process that could not be traced) -- they always run, "
              f"in {len(selection.unknown_files())} file(s):")
        for module in sorted(selection.unknown_files()):
            print(f"      {module}")
    if selection.uncovered:
        print(f"UNCOVERED: {len(selection.uncovered)} changed path(s) that no "
              f"test reads -- the selection says nothing about them:")
        for path in selection.uncovered:
            print(f"    {path}")


# ---------------------------------------------------------------------------
# commands
# ---------------------------------------------------------------------------

def cmd_select(args) -> int:
    data, problem = _load_map(args.map)
    if problem:
        print(f"ERROR: {problem}", file=sys.stderr)
        print("Run `python tools/test_scope.py derive` first.", file=sys.stderr)
        return 2
    changes = _resolve_changes(args)
    if not changes:
        print("nothing changed -- every test is a candidate, so run the suite")
        return 2
    selection = select(data, changes)
    _print_selection(selection, changes, args.json)
    if not selection.selected:
        print("ERROR: the selection is empty -- nothing was checked", file=sys.stderr)
        return 2
    if selection.uncovered and args.strict:
        print("ERROR: --strict: some changed paths are read by no test",
              file=sys.stderr)
        return 1
    return 0


def cmd_explain(args) -> int:
    data, problem = _load_map(args.map)
    if problem:
        print(f"ERROR: {problem}", file=sys.stderr)
        return 2
    for path in args.paths:
        if "::" in path:
            _explain_node(data, path)
            continue
        rel = path.replace("\\", "/")
        closure = sorted(includers_closure([rel]))
        print(f"{rel}")
        print(f"  include-closure: {len(closure)} file(s) include it")
        for inc in closure[:20]:
            print(f"      {inc}")
        if len(closure) > 20:
            print(f"      ... and {len(closure) - 20} more")
        hits = set(data.get("files", {}).get(rel, ()))
        print(f"  tests that read it: {len(hits)}")
        for node in sorted(hits):
            print(f"      {node}")
        print()
    return 0


def _explain_node(data, nodeid) -> None:
    """What a single test's scope is."""
    node = (data.get("nodes") or {}).get(nodeid)
    if node is None:
        print(f"{nodeid}")
        print("  not in the map -- re-derive it")
        print()
        return
    print(f"{nodeid}")
    for key in ("reads", "declared", "spawned", "scope_dirs"):
        values = node.get(key) or []
        print(f"  {key}: {len(values)}")
        for value in values[:20]:
            print(f"      {value}")
        if len(values) > 20:
            print(f"      ... and {len(values) - 20} more")
    print()


def cmd_report(args) -> int:
    """What each test file's scope is, widest first."""
    data, problem = _load_map(args.map)
    if problem:
        print(f"ERROR: {problem}", file=sys.stderr)
        return 2
    nodes = data.get("nodes") or {}
    per_file: dict[str, set[str]] = {}
    for node, scope in nodes.items():
        module = node.split("::", 1)[0]
        paths = set(scope.get("reads") or []) | set(scope.get("declared") or []) \
            | set(scope.get("spawned") or []) | set(scope.get("scope_dirs") or [])
        per_file.setdefault(module, set()).update(paths)
    rows = sorted(per_file.items(), key=lambda kv: (-len(kv[1]), kv[0]))
    print(f"{len(per_file)} test file(s); the scope each one covers")
    for module, paths in rows:
        print(f"  {len(paths):4d}  {module}")
    return 0


def cmd_run(args) -> int:
    data, problem = _load_map(args.map)
    if problem:
        print(f"ERROR: {problem}", file=sys.stderr)
        print("Run `python tools/test_scope.py derive` first.", file=sys.stderr)
        return 2
    changes = _resolve_changes(args)
    if not changes:
        print("nothing changed -- running everything")
        return _pytest(args, [])
    selection = select(data, changes)
    if not selection.selected:
        print("ERROR: the selection is empty -- nothing would be checked",
              file=sys.stderr)
        return 2
    if selection.uncovered:
        print(f"WARNING: {len(selection.uncovered)} changed path(s) are read by "
              f"no test; the run below says nothing about them:")
        for path in selection.uncovered:
            print(f"    {path}")
        if args.strict:
            return 1
    nodes = sorted(selection.selected if args.with_wide else selection.runnable())
    if selection.wide and not args.with_wide:
        print(f"NOTE: {len(selection.wide)} TREE-WIDE test(s) were left out -- "
              f"they read the whole tree, so every change selects them, and "
              f"they are most of the suite's time. Pass --with-wide to run them "
              f"too:")
        for module in sorted(selection.wide_files()):
            print(f"    {module}")
    print(f"running {len(nodes)} of the suite's tests "
          f"(from {len(changes)} changed path(s))")
    return _pytest(args, nodes)


def _pytest(args, nodes) -> int:
    """Run pytest with the selection."""
    cmd = [sys.executable, "-m", "pytest", str(TESTS_DIR)]
    if nodes:
        NODES_FILE.parent.mkdir(parents=True, exist_ok=True)
        NODES_FILE.write_text("\n".join(nodes) + "\n", encoding="utf-8")
        cmd += ["--scope-nodes-file", str(NODES_FILE)]
    extra = list(args.pytest_args or [])
    if extra and extra[0] == "--":
        extra = extra[1:]
    cmd += extra
    env = dict(os.environ)
    env["PYTHONPATH"] = str(REPO / "tools") + os.pathsep + env.get("PYTHONPATH", "")
    print(" ".join(cmd))
    return subprocess.run(cmd, cwd=str(REPO), env=env).returncode


def cmd_derive(args) -> int:
    out = Path(args.out)
    cmd = [sys.executable, "-m", "pytest", str(TESTS_DIR),
           "-p", "scope_trace", "--scope-trace-out", str(out)]
    extra = list(args.pytest_args or [])
    if extra and extra[0] == "--":
        extra = extra[1:]
    if any(arg == "-n" or arg.startswith("-n")
           or arg == "--numprocesses" or arg.startswith("--numprocesses=")
           for arg in extra):
        print("scope derivation cannot run under xdist: test protocols execute in "
              "workers, so the controller would write an empty map", file=sys.stderr)
        return 2
    cmd += extra
    env = dict(os.environ)
    env["PYTHONPATH"] = str(REPO / "tools") + os.pathsep + env.get("PYTHONPATH", "")
    print(" ".join(cmd))
    code = subprocess.run(cmd, cwd=str(REPO), env=env).returncode
    if not out.is_file():
        print(f"the measured run failed ({code}) and wrote no map", file=sys.stderr)
        return code or 1
    data = load_map(out)
    nodes = data.get("nodes") or {}
    files = data.get("files") or {}
    print(f"wrote {out}")
    print(f"  {len(nodes)} test(s) measured")
    print(f"  {len(files)} repository file(s) named by them")
    if code != 0:
        # A failure elsewhere in the suite does not make the MEASUREMENT
        # wrong -- it makes the suite red. The map is kept, and the failure
        # is reported rather than swallowed, because a derivation that
        # quietly discards its own work is how a stale map survives.
        print(f"NOTE: the suite exited {code}; the map was measured anyway. "
              f"See the failures above -- they are not the map's business, "
              f"but they are not nothing either.", file=sys.stderr)
    return code


def cmd_check(args) -> int:
    data, problem = _load_map(args.map)
    if problem:
        print(f"ERROR: {problem}", file=sys.stderr)
        return 2
    version = data.get("version")
    problems: list[str] = []

    if version != MAP_VERSION:
        problems.append(f"the map's version is {version}, this tool writes "
                        f"{MAP_VERSION}; re-derive it")

    files_map = data.get("files") or {}
    scope_dirs = data.get("scope_dirs") or {}
    listings = data.get("listings") or {}

    # Every test file must be in the map, or scoping would skip it silently.
    measured_files = {path.split("::", 1)[0] for path in (data.get("nodes") or {})}
    measured_files |= {path for path in files_map}
    on_disk = {p.name for p in TESTS_DIR.glob("test_*.py")}
    holes = sorted(on_disk - {Path(f).name for f in measured_files})
    for name in holes:
        problems.append(f"tools/tests/{name} is not in the map -- a change it "
                        f"cares about would select nothing; re-derive")

    # A node whose file is gone is stale.
    for path in sorted(files_map):
        if not (REPO / path).exists():
            problems.append(f"the map names {path}, which no longer exists")

    # A node whose test file is gone is stale.
    for node in sorted(data.get("nodes") or {}):
        module = node.split("::", 1)[0]
        if not (REPO / module).exists():
            problems.append(f"the map names {node}, whose file is gone")

    # A directory the map scopes over must still be there.
    for path in sorted(scope_dirs):
        if path and not (REPO / path).exists():
            problems.append(f"the map scopes over the directory {path}, which "
                            f"is gone")

    covered = set(files_map)
    uncovered = [f for f in first_party_files() if f not in covered]

    print(f"scope map: {args.map}")
    print(f"  version      : {version}")
    print(f"  generated at : {data.get('generated_at')}")
    print(f"  head         : {data.get('head')}")
    print(f"  tests        : {len(data.get('nodes') or {})}")
    print(f"  files named  : {len(covered)}")
    print(f"  test files   : {len({p.split('::', 1)[0] for p in (data.get('nodes') or {})})}")
    print(f"  first-party source files no test names: {len(uncovered)}")
    for path in uncovered[:15]:
        print(f"      {path}")
    if len(uncovered) > 15:
        print(f"      ... and {len(uncovered) - 15} more")
    if problems:
        print()
        print(f"{len(problems)} problem(s):")
        for problem in problems:
            print(f"  - {problem}")
        return 1
    return 0


# ---------------------------------------------------------------------------
# entry point
# ---------------------------------------------------------------------------

def main(argv=None) -> int:
    parser = argparse.ArgumentParser(
        prog="test_scope.py",
        description="run only the tests a change can actually affect")
    parser.add_argument("--map", default=str(MAP_PATH),
                        help="the scope map to use (default: %(default)s)")
    sub = parser.add_subparsers(dest="command", required=True)

    p = sub.add_parser("select", help="print the tests a change selects")
    p.add_argument("--base", default="HEAD",
                   help="compare the working tree against this (default: HEAD)")
    p.add_argument("--paths", nargs="*", default=None,
                   help="these paths instead of the git diff")
    p.add_argument("--json", action="store_true")
    p.add_argument("--strict", action="store_true",
                   help="fail when a changed path is read by no test")
    p.set_defaults(func=cmd_select)

    p = sub.add_parser("explain", help="why a path selects what it selects")
    p.add_argument("paths", nargs="+")
    p.set_defaults(func=cmd_explain)

    p = sub.add_parser("report", help="what each test file's scope is")
    p.set_defaults(func=cmd_report)

    p = sub.add_parser("run", help="run the tests a change selects")
    p.add_argument("--base", default="HEAD")
    p.add_argument("--paths", nargs="*", default=None)
    p.add_argument("--strict", action="store_true")
    p.add_argument("--with-wide", action="store_true",
                   help="also run the tests that read the whole tree")
    p.add_argument("pytest_args", nargs=argparse.REMAINDER)
    p.set_defaults(func=cmd_run)

    p = sub.add_parser("derive", help="re-measure the scope map")
    p.add_argument("--out", default=str(MAP_PATH))
    p.add_argument("pytest_args", nargs=argparse.REMAINDER)
    p.set_defaults(func=cmd_derive)

    p = sub.add_parser("check", help="is the map honest")
    p.set_defaults(func=cmd_check)

    args = parser.parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
