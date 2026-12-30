#!/usr/bin/env python3
"""A pytest plugin that records what each test READS, so the scope map is measured.

This is not a test and it is not part of the suite. It is loaded only by

    python tools/test_scope.py derive

which runs the suite with `-p scope_trace` and writes `tools/tests/scope.json`.

WHAT IT RECORDS, PER TEST
    reads    -- the repository files the test opened
    listings -- the repository directories the test listed
    spawned  -- the repository files the test handed to a child process
    roots    -- the repository directories a child process ran in, for the
                children that were given no file to read

The child's own reads are invisible here (it is another process), which is why
`spawned` exists: the command line names the file that matters, and a child
that was given nothing is recorded as a ROOT, which makes the test's scope
unbounded and therefore always selected.

THE LIMIT, STATED PLAINLY
    A test that reads a file only in a branch this run did not take is
    under-scoped. The static scan in `scope_map.declared_paths` covers the
    common case (the file is named in the test's own source), and
    `tools/test_scope.py check` reports a test file that is in the map with no
    scope at all, which is the shape of that hole.
"""
from __future__ import annotations

import os
import shlex
import sys
import time
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent))

from scope_map import (  # noqa: E402  (the path has to be set first)
    MAP_VERSION,
    declared_paths,
    empty_map,
    is_junk_dir,
    normalise_nodeid,
    repo_rel,
    repo_root,
    save_map,
)

_state = {
    "node": None,          # the test that is running right now
    "current_import": None,  # the file being imported right now
    "reads": {},           # node id -> set(path)
    "listings": {},        # node id -> set(dir)
    "spawned_files": {},   # node id -> set(path)
    "spawned_dirs": {},    # node id -> set(dir)
    "module_reads": {},    # file -> set(path)   (reads during an import)
    "spawns": [],          # [{"node":..., "id":..., "named": bool}]
    "nodes_seen": set(),   # every node id that ran
    "busy": False,         # the audit hook is writing; do not recurse
    "out": None,
}


# ---------------------------------------------------------------------------
# the audit hook
# ---------------------------------------------------------------------------

def _is_read(mode, flags) -> bool:
    """True when an `open` was a read."""
    if isinstance(mode, str):
        return "r" in mode or "+" in mode
    if isinstance(flags, int):
        return (flags & 3) != 1  # O_WRONLY alone is not a read
    return True


def _rel(path) -> str | None:
    if isinstance(path, int):
        return None  # a file descriptor, not a path
    rel = repo_rel(path)
    if rel is None:
        return None
    return "" if rel == "." else rel


def _record_read(rel: str) -> None:
    if is_junk_dir(rel):
        return
    node = _state["node"]
    if node is not None:
        _state["reads"].setdefault(node, set()).add(rel)
        return
    module = _state["current_import"]
    if module is not None:
        _state["module_reads"].setdefault(module, set()).add(rel)


def _record_listing(rel: str) -> None:
    if is_junk_dir(rel):
        return
    node = _state["node"]
    if node is not None:
        _state["listings"].setdefault(node, set()).add(rel)


def _command_tokens(executable, argv) -> list[str]:
    """The command line as a list of tokens.

    `subprocess` accepts a STRING command, and then the whole line is one
    argument. Splitting a string into characters is not a tokenisation: the
    space in `tasklist /FI "IMAGENAME eq x.exe"` became a path, and
    `Path(" ")` resolves to the CURRENT DIRECTORY on Windows, which is the
    repository. The repository then landed in the scope of a test that only
    wanted to ask the operating system for a process list.
    """
    if isinstance(argv, (bytes, bytearray)):
        argv = argv.decode("utf-8", "replace")
    if isinstance(argv, str):
        try:
            parts = shlex.split(argv, posix=True)
        except ValueError:
            parts = argv.split()
        return parts
    tokens = []
    for item in (argv or []):
        if isinstance(item, (bytes, bytearray)):
            item = item.decode("utf-8", "replace")
        if isinstance(item, str):
            tokens.append(item)
    return tokens


def _record_spawn(executable, argv, cwd) -> None:
    node = _state["node"]
    if node is None:
        return
    base = Path(cwd) if cwd else Path.cwd()
    files: set[str] = set()
    dirs: set[str] = set()
    named_any = False
    is_python = False

    tokens = _command_tokens(executable, argv)
    if executable:
        tokens.insert(0, executable if isinstance(executable, str)
                      else str(executable))
    for index, token in enumerate(tokens):
        if isinstance(token, bytes):
            token = token.decode("utf-8", "replace")
        if not isinstance(token, str) or not token:
            continue
        if Path(token).name.lower().startswith("python"):
            is_python = True
        # An include directory bounds what a compiler can read, and it is
        # spelled as a flag, not as a file.
        flag = None
        if token.startswith("/I") and len(token) > 2:
            flag = token[2:].strip('"')
        elif token.startswith("-I") and len(token) > 2:
            flag = token[2:].strip('"')
        elif token in ("/I", "-I") and index + 1 < len(tokens):
            nxt = tokens[index + 1]
            if isinstance(nxt, bytes):
                nxt = nxt.decode("utf-8", "replace")
            if isinstance(nxt, str):
                flag = nxt.strip('"')
        if flag is not None:
            candidate = Path(flag)
            if not candidate.is_absolute():
                candidate = base / candidate
            named_any = True
            rel = _rel(candidate)
            if rel is not None and candidate.is_dir():
                dirs.add(rel)
            continue

        candidate = Path(token)
        if not candidate.is_absolute():
            candidate = base / candidate
        try:
            resolved = candidate.resolve()
        except (OSError, ValueError):
            continue
        if not resolved.exists():
            continue  # a flag, a version string, a fragment of a command line
        named_any = True
        rel = _rel(resolved)
        if rel is None:
            continue
        if resolved.is_dir():
            dirs.add(rel)
        else:
            files.add(rel)

    named = bool(files or dirs)
    if named:
        _state["spawned_files"].setdefault(node, set()).update(files)
        _state["spawned_dirs"].setdefault(node, set()).update(dirs)

    # Mark the spawn in the parent's own trace file, and point the child at
    # a file of its own. The child inherits the environment at exec time, and
    # the audit event fires before the exec, so the child writes into the
    # file THIS spawn is responsible for -- no ordering, no races.
    spawn_id = len(_state["spawns"])
    session = _state.get("session")
    if session is not None:
        try:
            os.environ["TA_SCOPE_CHILD_TRACE"] = str(session / f"c{spawn_id}")
        except OSError:
            pass
    _state["spawns"].append({
        "node": node,
        "id": spawn_id,
        "named": named,
        # Did the child name ANY path, ours or not? A child that was pointed
        # at a file knows what it is for; a child that was pointed at nothing
        # could be looking at anything.
        "named_any": named_any,
        # A Python child can import anything, so an untraced one is unknown.
        "is_python": is_python,
        # The child's working directory, repo-relative. A child that ran in a
        # TEMP directory cannot read a repository file it was not told about;
        # a child that ran IN the repository might.
        "cwd": _rel(base),
    })
    _write_marker(f"S {spawn_id} {node}\n")


def _write_marker(line: str) -> None:
    """Append to the parent's own trace file, without recursing."""
    session = _state.get("session")
    if session is None:
        return
    path = session / "spawns.log"
    _state["busy"] = True
    try:
        with open(path, "a", encoding="utf-8") as handle:
            handle.write(line)
    except OSError:
        pass
    finally:
        _state["busy"] = False


def _audit(event, args) -> None:
    if _state["busy"]:
        return
    if event == "open":
        if _is_read(args[1], args[2]):
            rel = _rel(args[0])
            if rel:
                _record_read(rel)
    elif event in ("os.listdir", "os.scandir"):
        rel = _rel(args[0])
        if rel:
            _record_listing(rel)
    elif event == "subprocess.Popen":
        _record_spawn(args[0], args[1], args[2])
    elif event == "import":
        filename = args[1] if len(args) > 1 else None
        rel = _rel(filename) if filename else None
        _state["current_import"] = rel


# ---------------------------------------------------------------------------
# pytest plumbing
# ---------------------------------------------------------------------------

def pytest_addoption(parser):
    group = parser.getgroup("scope-trace")
    group.addoption(
        "--scope-trace-out",
        action="store",
        default=None,
        help="write the measured scope map here and exit",
    )


def pytest_configure(config):
    out = config.getoption("--scope-trace-out")
    _state["out"] = out
    if out:
        # The map on disk is, by definition, the OLD one while it is being
        # re-measured. The checks that read it have to know that, or they
        # fail against a map that is about to be replaced.
        os.environ["TA_SCOPE_DERIVING"] = "1"
        _install_child_trace()
        sys.addaudithook(_audit)


def _install_child_trace() -> None:
    """Let the CHILD processes trace themselves.

    The child's reads are the parent's blind spot: a tool that scans a whole
    tree because it was asked to is invisible from the outside. The child
    writes what it read to a file the parent reads when the map is built.

    The trace lives in a directory of its own, named after this process.
    That is not tidiness: a test that runs a pytest of its own (there is one,
    and it is the test for this tool) would otherwise truncate the parent's
    trace file in the middle of the parent's run, and the parent's map would
    lose every spawn that happened after it.
    """
    session = repo_root() / "build" / "scope" / f"session-{os.getpid()}"
    try:
        session.mkdir(parents=True, exist_ok=True)
    except OSError:
        return
    _state["session"] = session
    os.environ["TA_SCOPE_CHILD_TRACE"] = str(session / "c")
    os.environ["TA_SCOPE_ROOT"] = str(repo_root())
    child_dir = str(Path(__file__).resolve().parent / "scope_child")
    existing = os.environ.get("PYTHONPATH", "")
    if child_dir not in existing.split(os.pathsep):
        os.environ["PYTHONPATH"] = (
            child_dir + (os.pathsep + existing if existing else ""))


@pytest.hookimpl(wrapper=True)
def pytest_runtest_protocol(item, nextitem):
    """Attribute every read to the test that caused it."""
    previous = _state["node"]
    _state["node"] = normalise_nodeid(item.nodeid)
    _state["nodes_seen"].add(_state["node"])
    try:
        return (yield)
    finally:
        _state["node"] = previous


def pytest_sessionfinish(session, exitstatus):
    out = _state["out"]
    if not out:
        return
    # pytest's exit codes: 0 all passed, 1 tests failed, 2 INTERRUPTED,
    # 3 internal error, 4 usage error, 5 nothing collected. A run that was
    # interrupted measured only part of the suite, and a map built from half
    # a suite is worse than no map: it would select half the tests and call
    # it a selection.
    if exitstatus not in (0, 1):
        print(f"the run exited {exitstatus}; the map was NOT written",
              file=sys.stderr)
        _state["out"] = None
        return
    if not _state["nodes_seen"]:
        print("no test protocols were observed; the map was NOT written",
              file=sys.stderr)
        _state["out"] = None
        return
    try:
        data = build_map()
        save_map(data, out)
    finally:
        _state["out"] = None


# ---------------------------------------------------------------------------
# the map
# ---------------------------------------------------------------------------

def _invert(pairs: dict[str, set[str]]) -> dict[str, list[str]]:
    """`node -> paths` becomes `path -> [nodes]`.

    The map is looked up by PATH when a change is selected, so the path is
    the key. Getting this backwards does not crash: it produces a map that
    simply never matches anything, and a selection that is always empty.
    """
    out: dict[str, list[str]] = {}
    for node, paths in pairs.items():
        for path in paths:
            out.setdefault(path, []).append(node)
    return {k: sorted(v) for k, v in sorted(out.items())}


def _parse_child_trace() -> list[dict]:
    """The children's own reads, per spawn.

    The parent writes an `S <id> <node>` marker into its own file, and
    points each child at a file of its own (`c<id>.<pid>.log`). The child
    writes `C` when it starts tracing, and then `R <path>` / `L <dir>` for
    what it read. A spawn with no `C` is a spawn whose scope could not be
    measured: it was not Python, or it was started with an environment that
    dropped the variable.
    """
    session = _state.get("session")
    spawns: list[dict] = []
    if session is None:
        return spawns

    # The parent's own markers, in order.
    markers: dict[str, str] = {}
    try:
        text = (session / "spawns.log").read_text(encoding="utf-8", errors="replace")
    except OSError:
        text = ""
    for line in text.splitlines():
        if line.startswith("S "):
            _, spawn_id, node = line.split(" ", 2)
            markers[spawn_id] = node

    # The children's own files, grouped by the spawn they belong to.
    for path in sorted(session.glob("c*.log")):
        stem = path.name.split(".")[0]
        spawn_id = stem[1:]
        if spawn_id not in markers:
            continue
        record = {"node": markers[spawn_id], "id": spawn_id, "reads": set(),
                  "listings": set(), "traced": False}
        try:
            body = path.read_text(encoding="utf-8", errors="replace")
        except OSError:
            body = ""
        for line in body.splitlines():
            kind, _, rest = line.partition(" ")
            if kind == "C":
                record["traced"] = True
            elif kind == "R":
                if _under_repo(rest):
                    record["reads"].add(rest)
            elif kind == "L" and not is_junk_dir(rest) and _under_repo(rest):
                record["listings"].add(rest)
        spawns.append(record)
    return spawns


def _under_repo(rel: str) -> bool:
    """True for a path that is in THIS repository.

    A child may be tracing a different tree: the test for this tool runs a
    pytest in a throwaway directory, and that child reports paths relative
    to its own root. They are not this repository's files, and a map that
    lists them is a map that will be stale the moment the temporary
    directory is deleted.
    """
    if not rel:
        return False
    try:
        return (repo_root() / rel).exists()
    except (OSError, ValueError):
        return False


def build_map() -> dict:
    """The map, from what this run measured."""
    data = empty_map()
    data["generated_at"] = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())
    try:
        import subprocess
        data["head"] = subprocess.run(
            ["git", "rev-parse", "HEAD"],
            capture_output=True, text=True, cwd=str(repo_root()),
        ).stdout.strip()
    except Exception:  # a missing git is not a reason to lose the map
        data["head"] = ""

    reads = {k: set(v) for k, v in _state["reads"].items()}
    spawned_files = {k: set(v) for k, v in _state["spawned_files"].items()}
    spawned_dirs = {k: set(v) for k, v in _state["spawned_dirs"].items()}
    listings = {k: set(v) for k, v in _state["listings"].items()}

    # What the children read is the parent's blind spot, and the children
    # measured it themselves.
    by_id = {str(spawn["id"]): spawn for spawn in _state["spawns"]}
    for spawn in _parse_child_trace():
        node = spawn["node"]
        record = by_id.get(str(spawn["id"]), {})
        named = record.get("named", False)
        if spawn["traced"]:
            # The child measured itself. Its scope is what it read, even if
            # that is nothing at all.
            reads.setdefault(node, set()).update(spawn["reads"])
            listings.setdefault(node, set()).update(spawn["listings"])
        elif not named:
            # The child did not trace itself, so its scope has to be argued
            # out rather than measured.
            if record.get("is_python"):
                # A Python child can import anything.
                spawned_dirs.setdefault(node, set()).add("")
            elif not record.get("named_any"):
                # It was pointed at nothing, so it could be looking at
                # anything -- and if it ran in the repository, that anything
                # includes the repository.
                if record.get("cwd") == "":
                    spawned_dirs.setdefault(node, set()).add("")
            # Otherwise it WAS pointed at a file -- a temporary copy, a
            # generated batch file, an SDK script -- and the scope of a child
            # that was told what to read is the scope of what it was told.
            # Saying otherwise would make every test that compiles a copy of
            # a header look tree-wide, and every one of them would be left
            # out of every scoped run.

    # A MODULE's scope belongs to every test in it. The module is imported
    # once, before the first test runs, so a file it read at import time is
    # a file every test in that file depends on -- and a test that read
    # nothing of its own would otherwise have an EMPTY scope, which means it
    # would never be selected, which is the hole this whole tool exists to
    # avoid.
    by_module: dict[str, list[str]] = {}
    for node in _state["nodes_seen"]:
        by_module.setdefault(node.split("::", 1)[0], []).append(node)

    declared: dict[str, set[str]] = {}
    for module, nodes in sorted(by_module.items()):
        path = repo_root() / module
        try:
            source = path.read_text(encoding="utf-8", errors="replace")
        except OSError:
            source = ""
        paths = declared_paths(source, module)
        module_reads = _state["module_reads"].get(module, set())
        for node in nodes:
            if paths:
                declared.setdefault(node, set()).update(paths)
            if module_reads:
                reads.setdefault(node, set()).update(module_reads)

    # A file named by a test is a file the test cares about, whether it read
    # it or only mentioned it.
    merged: dict[str, set[str]] = {}
    for node in _state["nodes_seen"]:
        merged[node] = (reads.get(node, set()) | spawned_files.get(node, set())
                        | declared.get(node, set()))

    data["files"] = _invert(merged)
    data["scope_dirs"] = _invert({k: set(v) for k, v in spawned_dirs.items()})
    data["listings"] = _invert({k: set(v) for k, v in listings.items()})
    data["nodes"] = {
        node: {
            "reads": sorted(reads.get(node, set())),
            "declared": sorted(declared.get(node, set())),
            "spawned": sorted(spawned_files.get(node, set())),
            "scope_dirs": sorted(spawned_dirs.get(node, set())),
        }
        for node in sorted(set(merged) | set(spawned_dirs))
    }
    data["version"] = MAP_VERSION
    return data
