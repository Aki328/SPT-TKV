#!/usr/bin/env python3
"""The scope map: which test can possibly be affected by a change to which file.

WHY THIS EXISTS
---------------
`tools/tests` is 900+ cases and a change is often twenty lines. Running the
whole batch for every edit is the wrong default: it is slow enough that people
stop running it, which is worse than not having it at all.

This answers one question -- "given these changed files, which tests could
possibly notice?" -- and it is MEASURED, not declared:

    python tools/test_scope.py derive

runs the suite under an audit hook that records every repository file each test
opens, and writes `tools/tests/scope.json`. Nothing here is a claim about what a
test "is about"; it is a record of what the test actually read.

THREE SOURCES, UNIONED, because each one alone is wrong in a different way

    READ      -- the files the test opened during the run. Exact for the paths
                 the test took, silent about the ones it did not.
    DECLARED  -- the repository paths named in the test's own source, found by
                 a static scan. A test that names a header it only hands to
                 the compiler reads it in no branch of Python, so the measured
                 set alone would miss it.
    SPAWNED   -- the repository paths a child process read, measured BY THE
                 CHILD. A child is another interpreter in another address
                 space: an in-process audit hook cannot see its reads, so the
                 child writes them down itself.

THE INCLUDE GRAPH
-----------------
Changing a header can break a test that never opens it: the test compiles a
translation unit, and that unit includes the header. So the changed set is
expanded through the first-party `#include "..."` graph before it is matched --
for HEADERS only, because nobody includes a .cpp and expanding one would drag
in `common.h`, which everything includes.

TREE-WIDE TESTS
---------------
A test whose scope covers a large part of the tree reads everything, so every
change selects it, and it is most of the suite's wall time. Those are
reported separately and left out of a scoped run by default: a scoped run is
for the edit, and the full suite is for the merge.

THE HONEST LIMIT
----------------
A test can read a file in a branch this run did not take, and a child process
can read a file nobody named. The map is therefore evidence, not a proof, and
`tools/test_scope.py check` exists to keep it honest: a test file that is not
in the map at all is a hole, because scoping would silently skip it. The map
is a fast path, never a replacement for the full run before a merge.

EXIT CODES (of the CLI that wraps this module)
    0  a selection was made and it is not empty
    1  a problem was found (stale map, unmapped path in --strict, ...)
    2  NOTHING was checked -- no map, no git, no selection
"""
from __future__ import annotations

import json
import os
import re
import subprocess
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
MAP_VERSION = 1
MAP_PATH = REPO / "tools" / "tests" / "scope.json"
TESTS_DIR = REPO / "tools" / "tests"

# Directories that own first-party code. `external/` inside them is vendored
# and is not ours to scope.
FIRST_PARTY_ROOTS = (
    "TarkovAddons",
    "TarkovLauncherBypass",
    "TarkovLauncherEntrypoint",
    "shared",
)
# Directories under a first-party root that are NOT first-party code: the
# vendored trees, the game dump, the ISIL reference trees.
EXCLUDED_DIRS = ("external", "GameDump", "ISIL-references", "x64", "out",
                 "build", "obj", ".git", "__pycache__", "node_modules")
EXCLUDED_DIR_PREFIXES = ("libil2cpp-archive-",)
# Directories whose ENTRIES are never interesting, whatever reads them. The
# git database and the build tree are the two that matter: a change to
# `.git/` is not a change to the project, and the build tree holds thousands
# of generated directories that would otherwise fill the map with 26 MB of
# noise.
JUNK_DIRS = (".git", "build", "out", "x64", "__pycache__", "node_modules",
             ".pytest_cache", ".vs", ".worktree", "obj", "GameDump",
             "ISIL-references", "external", "EFTMetaDecrypt", "BepInDX",
             "glitter-n-shine", "Il2CppInspectorRedux", "ilspy-tool",
             "bsglauncher-decompiled")
FIRST_PARTY_SUFFIXES = (".h", ".hpp", ".cpp", ".c", ".cc", ".inl", ".ipp")
# The suffixes that are INCLUDED by other files. Only these are worth
# expanding through the include graph: nobody includes a .cpp, and expanding
# one would drag in `common.h` and with it the whole tree.
HEADER_SUFFIXES = (".h", ".hpp", ".hh", ".inl", ".ipp")

# The directories a `#include "..."` is searched in, beyond the including
# file's own directory. These are the project's real include directories (the
# vcxproj's `AdditionalIncludeDirectories`), and they matter: `AimbotModule.cpp`
# spells `../module/ballistics_game.h`, which resolves through
# `TarkovAddons/include/`, not through the including file's directory.
INCLUDE_ROOTS = (
    "TarkovAddons",
    "TarkovAddons/include",
    "TarkovLauncherBypass",
    "TarkovLauncherBypass/include",
    "TarkovLauncherEntrypoint",
    "shared",
)

_INCLUDE_RE = re.compile(r'^[ \t]*#[ \t]*include[ \t]*"([^"]+)"', re.M)
_STRING_RE = re.compile(r'"((?:[^"\\\n]|\\.)*)"')


# ---------------------------------------------------------------------------
# paths
# ---------------------------------------------------------------------------

def repo_root() -> Path:
    """The repository root. `TA_SCOPE_ROOT` overrides it, for the tests."""
    env = os.environ.get("TA_SCOPE_ROOT")
    if env:
        return Path(env).resolve()
    return REPO


def _is_first_party(rel: str) -> bool:
    """True for a repo-relative path that is ours to scope."""
    parts = rel.split("/")
    if not parts:
        return False
    if parts[0] not in FIRST_PARTY_ROOTS:
        return False
    # vendored trees under a first-party root are not first-party
    return "external" not in parts[:-1]


def repo_rel(path) -> str | None:
    """`path` as a repo-relative POSIX path, or None if it is outside the repo.

    The cheap test comes first. This runs on EVERY file the suite opens --
    most of them are in the standard library -- so resolving each one to
    find out that it is somewhere else entirely is the difference between a
    derivation that takes nine minutes and one that takes twenty.
    """
    if isinstance(path, bytes):
        path = path.decode("utf-8", "replace")
    if not isinstance(path, (str, os.PathLike)):
        return None
    try:
        raw = os.fspath(path)
        absolute = os.path.abspath(raw)
    except (TypeError, ValueError, OSError):
        return None
    root = str(repo_root())
    if os.name == "nt":
        if not absolute.lower().startswith(root.lower()):
            return None
    elif not absolute.startswith(root):
        return None
    try:
        resolved = Path(absolute).resolve()
    except (OSError, ValueError, RuntimeError):
        return None
    try:
        rel = resolved.relative_to(root).as_posix()
    except ValueError:
        return None
    if not resolved.exists():
        # A path that was opened and does not exist is a placeholder, not a
        # file. `Path.resolve()` does not raise for the illegal characters
        # Windows allows in a name it will never create, so "<unknown>" would
        # otherwise land in the map as though it were a file.
        return None
    return source_of_pyc(rel)


def is_junk_dir(rel: str) -> bool:
    """True for a directory whose entries nobody cares about.

    EVERY component is checked, because the path IS a directory here: with
    the last one skipped, ".git" and "TarkovAddons/GameDump" both passed,
    and the map grew to 28 MB of generated directories.
    """
    return any(part in JUNK_DIRS or part.startswith(EXCLUDED_DIR_PREFIXES)
               for part in rel.split("/"))


def source_of_pyc(rel: str) -> str:
    """`a/__pycache__/b.cpython-313.pyc` -> `a/b.py`.

    A byte-code cache is not a source file. A child that imported a module
    read the .pyc when it was up to date, but the thing a change can affect is
    the .py next to it.
    """
    parts = rel.split("/")
    if "__pycache__" in parts and rel.endswith(".pyc"):
        name = parts[-1].split(".")[0] + ".py"
        parts = [p for p in parts if p != "__pycache__"]
        parts[-1] = name
        return "/".join(parts)
    return rel


def normalise_nodeid(nodeid: str) -> str:
    """`tools/tests/x.py::C::t` with the file part repo-relative.

    pytest's node id spells the file the way it was invoked (`pytest tools/tests`
    gives `tools/tests/x.py`; an absolute path gives an absolute path), so the
    map is keyed on the normalised spelling and both sides normalise.
    """
    file_part, sep, rest = nodeid.partition("::")
    if os.path.isabs(file_part):
        rel = repo_rel(file_part)
        file_part = rel if rel else file_part.replace("\\", "/")
    else:
        file_part = file_part.replace("\\", "/")
        while file_part.startswith("./"):
            file_part = file_part[2:]
    return file_part + sep + rest


def ancestors(path: str) -> list[str]:
    """Every directory containing `path`, nearest first."""
    parts = path.split("/")[:-1]
    out = []
    for i in range(len(parts), 0, -1):
        out.append("/".join(parts[:i]))
    return out


# ---------------------------------------------------------------------------
# the include graph
# ---------------------------------------------------------------------------

_include_cache: dict[str, list[str]] | None = None


def first_party_files() -> list[str]:
    """Every first-party source file, repo-relative."""
    out = []
    root = repo_root()
    for top in FIRST_PARTY_ROOTS:
        base = root / top
        if not base.is_dir():
            continue
        for dirpath, dirnames, filenames in os.walk(base):
            rel_dir = Path(dirpath).relative_to(root).as_posix()
            dirnames[:] = [d for d in dirnames
                           if d not in EXCLUDED_DIRS
                           and not d.startswith(EXCLUDED_DIR_PREFIXES)]
            for name in filenames:
                if name.endswith(FIRST_PARTY_SUFFIXES):
                    out.append(f"{rel_dir}/{name}")
    return sorted(out)


def include_graph(refresh: bool = False) -> dict[str, list[str]]:
    """`file` -> the first-party files it includes, directly."""
    global _include_cache
    if _include_cache is not None and not refresh:
        return _include_cache
    graph: dict[str, list[str]] = {}
    root = repo_root()
    for rel in first_party_files():
        try:
            text = (root / rel).read_text(encoding="utf-8", errors="replace")
        except OSError:
            continue
        includes = []
        for spec in _INCLUDE_RE.findall(text):
            target = _resolve_include(root, rel, spec)
            if target and target not in includes:
                includes.append(target)
        graph[rel] = includes
    _include_cache = graph
    return graph


def _resolve_include(root: Path, from_rel: str, spec: str) -> str | None:
    """The first-party file an `#include "..."` names, if any."""
    candidates = [(root / from_rel).parent / spec]
    for top in INCLUDE_ROOTS:
        candidates.append(root / top / spec)
    for cand in candidates:
        try:
            resolved = cand.resolve()
        except (OSError, ValueError):
            continue
        if not resolved.is_file():
            continue
        try:
            rel = resolved.relative_to(root).as_posix()
        except ValueError:
            continue
        if _is_first_party(rel):
            return rel
    return None


_reverse_cache: dict[str, list[str]] | None = None


def include_reverse(refresh: bool = False) -> dict[str, list[str]]:
    """`included file` -> the first-party files that include it."""
    global _reverse_cache
    if _reverse_cache is not None and not refresh:
        return _reverse_cache
    reverse: dict[str, list[str]] = {}
    for src, includes in include_graph(refresh=refresh).items():
        for inc in includes:
            reverse.setdefault(inc, []).append(src)
    _reverse_cache = reverse
    return reverse


def includers_closure(paths) -> set[str]:
    """Every first-party file that (transitively) includes one of `paths`.

    A change to a header reaches every translation unit that includes it, and
    a test that compiles such a unit is affected even though it never opens
    the header.

    Only headers are expanded. A `.cpp` is a translation unit: nobody
    includes one, and expanding it would drag in `common.h` -- which
    everything includes -- so a twenty-line change to one module would select
    the whole suite. That is the same over-approximation as running
    everything, wearing a smaller number.
    """
    reverse = include_reverse()
    if not reverse:
        return set()
    seeds = [p for p in paths if p.endswith(HEADER_SUFFIXES)]
    if not seeds:
        return set()
    seen: set[str] = set()
    stack = list(seeds)
    while stack:
        current = stack.pop()
        for src in reverse.get(current, ()):
            if src not in seen:
                seen.add(src)
                stack.append(src)
    return seen


# ---------------------------------------------------------------------------
# git
# ---------------------------------------------------------------------------

def git(*args: str) -> str:
    """Run a git command in the repository and return its stdout."""
    proc = subprocess.run(
        ["git", *args],
        cwd=str(repo_root()),
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    if proc.returncode != 0:
        raise RuntimeError(
            f"git {' '.join(args)} failed ({proc.returncode}): {proc.stderr.strip()}")
    return proc.stdout


def changed_files(base: str = "HEAD", include_untracked: bool = True) -> list[tuple[str, str]]:
    """`(status, path)` for everything that differs from `base`.

    `base` is compared against the WORKING TREE, so `base=HEAD` is "what I
    have not committed yet", staged or not. Untracked files count as added:
    a new file is exactly the case where nothing has read it yet.
    """
    out = git("diff", "--name-status", "-z", base)
    fields = out.split("\0")
    changes: list[tuple[str, str]] = []
    i = 0
    while i < len(fields):
        token = fields[i]
        if not token:
            i += 1
            continue
        status = token[0]
        if status in ("R", "C"):
            old, new = fields[i + 1], fields[i + 2]
            i += 3
            changes.append(("D", old))
            changes.append(("A", new))
            continue
        path = fields[i + 1]
        i += 2
        changes.append((status, path))
    if include_untracked:
        untracked = git("ls-files", "--others", "--exclude-standard")
        for line in untracked.splitlines():
            if line.strip():
                changes.append(("A", line.strip().replace("\\", "/")))
    return changes


# ---------------------------------------------------------------------------
# the map
# ---------------------------------------------------------------------------

def load_map(path=os.environ.get("TA_SCOPE_MAP", MAP_PATH)) -> dict:
    """The map, or {} when there is none. Never raises on a missing file."""
    p = Path(path)
    if not p.is_file():
        return {}
    try:
        data = json.loads(p.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        raise ValueError(f"the scope map at {p} is not readable JSON: {exc}") from exc
    if not isinstance(data, dict):
        raise ValueError(f"the scope map at {p} is not an object")
    return data


def save_map(data: dict, path=MAP_PATH) -> None:
    p = Path(path)
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(json.dumps(data, indent=1, sort_keys=True) + "\n", encoding="utf-8")


def empty_map() -> dict:
    return {
        "version": MAP_VERSION,
        "generated_at": "",
        "head": "",
        "files": {},        # repo-relative file -> [node id]
        "scope_dirs": {},   # repo-relative dir  -> [node id] (the whole dir is in scope)
        "listings": {},     # repo-relative dir  -> [node id] (the dir was listed)
        "nodes": {},        # node id -> {"reads": [...], "declared": [...], "spawned": [...]}
    }


# ---------------------------------------------------------------------------
# selection
# ---------------------------------------------------------------------------

class Selection:
    """What a set of changes selects, and what it does not.

    THREE buckets, and the difference between them is the whole point:

    TARGETED -- the test is about the change. It runs.
    WIDE     -- the test reads a large part of the tree, so every change
                selects it, and it is an INVARIANT rather than a check of
                the change. It is left out of a scoped run by default.
    UNKNOWN  -- the test started a child whose scope could not be measured.
                It might be about anything, so it ALWAYS runs. Leaving it
                out would be guessing, and guessing small is what a scope
                map is not allowed to do.
    """

    def __init__(self, selected, per_change, uncovered, affected, wide=None,
                 unknown=None):
        self.selected = selected              # set of node ids
        self.per_change = per_change          # path -> set of node ids
        self.uncovered = uncovered            # [path] -- nothing reads these
        self.affected = affected              # set of paths, after expansion
        self.wide = wide or set()             # the tree-wide ones among them
        self.unknown = unknown or set()       # the unmeasurable ones

    def files(self) -> set[str]:
        """The test FILES the selection touches."""
        return {node.split("::", 1)[0] for node in self.selected}

    def targeted(self) -> set[str]:
        """The selection without the tree-wide and the unmeasurable ones."""
        return self.selected - self.wide - self.unknown

    def runnable(self) -> set[str]:
        """The selection WITHOUT the tree-wide ones -- which is what a scoped
        run executes. The unmeasurable ones stay in: their scope is unknown,
        and an unknown scope is not a reason to skip a test."""
        return self.selected - self.wide

    def wide_files(self) -> set[str]:
        """The test FILES whose tests scan the whole tree."""
        return {node.split("::", 1)[0] for node in self.wide}

    def unknown_files(self) -> set[str]:
        return {node.split("::", 1)[0] for node in self.unknown}


# A test whose scope covers at least this fraction of the first-party tree is
# a TREE-WIDE invariant: it reads everything, so every change selects it, and
# it is what makes a scoped run slow. It is reported separately rather than
# silently included or silently dropped.
WIDE_FRACTION = 0.2


def node_scope(data: dict, node: str) -> set[str]:
    """The paths one test depends on.

    The node's own record is the authority, but the inverted indexes are
    consulted as well: they are what a hand-made map carries, and a scope
    that is only in one of the two places is still a scope.
    """
    scope: set[str] = set()
    record = (data.get("nodes") or {}).get(node)
    if record is not None:
        scope |= (set(record.get("reads") or [])
                  | set(record.get("declared") or [])
                  | set(record.get("spawned") or [])
                  | set(record.get("scope_dirs") or []))
    for index in ("files", "scope_dirs", "listings"):
        for path, nodes in (data.get(index) or {}).items():
            if node in nodes:
                scope.add(path)
    return scope


def is_unknown(data: dict, node: str) -> bool:
    """True for a test that started a child whose scope could not be measured."""
    return "" in node_scope(data, node)


def is_wide(data: dict, node: str, tree_size: int | None = None) -> bool:
    """True for a test that reads (a large part of) the whole tree."""
    if tree_size is None:
        tree_size = len(first_party_files())
    if tree_size <= 0:
        return False
    if is_unknown(data, node):
        # Its scope is not "the tree"; it is "we do not know". That is a
        # different thing, and it is handled differently.
        return False
    scope = node_scope(data, node)
    return len(scope) >= max(20, int(tree_size * WIDE_FRACTION))


def select(data: dict, changes) -> Selection:
    """The tests that could be affected by `changes`.

    `changes` is `[(status, path)]`; the status matters because a file that
    was ADDED or DELETED changes the ENTRY SET of its directory, which a test
    that merely lists that directory cares about, and a file that was MODIFIED
    does not.
    """
    files_map = data.get("files") or {}
    scope_dirs = data.get("scope_dirs") or {}
    listings = data.get("listings") or {}

    affected: set[str] = set()
    for status, path in changes:
        affected.add(path)
        affected |= includers_closure([path])

    selected: set[str] = set()
    per_change: dict[str, set[str]] = {}
    uncovered: list[str] = []

    for status, path in changes:
        hits: set[str] = set()
        for affected_path in ({path} | includers_closure([path])):
            hits |= set(files_map.get(affected_path, ()))
            for ancestor in ancestors(affected_path):
                hits |= set(scope_dirs.get(ancestor, ()))
            hits |= set(scope_dirs.get("", ()))
        if status != "M":
            # An added or deleted file changes the directory's entry set, which
            # a test that LISTS the directory cares about.
            for ancestor in ancestors(path):
                hits |= set(listings.get(ancestor, ()))
        per_change[path] = hits
        selected |= hits
        if not hits:
            uncovered.append(path)

    tree_size = len(first_party_files())
    wide = {node for node in selected if is_wide(data, node, tree_size)}
    unknown = {node for node in selected if is_unknown(data, node)}

    return Selection(selected, per_change, uncovered, affected, wide, unknown)


# ---------------------------------------------------------------------------
# the static "declared" scan
# ---------------------------------------------------------------------------

def declared_paths(source: str, module_rel: str) -> set[str]:
    """The repository paths a test's own source NAMES.

    A test that hands a header to the compiler names it in a string literal.
    That read happens in the child process, where an in-process audit hook
    cannot see it, so the literal is the only evidence there is.

    A literal with a directory in it is taken literally. A bare file name is
    resolved by NAME against the first-party tree, and every match is taken:
    a literal that cannot be resolved to anything real is dropped, and one
    that resolves to several files is over-inclusive rather than under-
    inclusive, because the cost of a wrong extra path is a slower run and the
    cost of a missing one is a test that does not run.
    """
    root = repo_root()
    module_dir = (root / module_rel).parent if module_rel else root
    found: set[str] = set()
    for raw in _STRING_RE.findall(source):
        spec = raw.strip().replace("\\", "/")
        if not spec or len(spec) > 200:
            continue
        if "/" in spec:
            candidates = [root / spec, module_dir / spec]
            for cand in candidates:
                try:
                    resolved = cand.resolve()
                except (OSError, ValueError):
                    continue
                if not resolved.is_file():
                    continue
                rel = repo_rel(resolved)
                if rel and _is_first_party(rel):
                    found.add(rel)
                    break
        elif spec.endswith(FIRST_PARTY_SUFFIXES):
            found |= basename_candidates(spec)
    return found


def basename_candidates(spec: str) -> set[str]:
    """Every first-party file with this basename (for a literal like `x.h`)."""
    return {rel for rel in first_party_files() if Path(rel).name == spec}
