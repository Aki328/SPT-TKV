"""sitecustomize: trace the repository files a CHILD process reads.

This file is on `PYTHONPATH` only for the children `tools/scope_trace.py`
spawns, and only while a scope map is being derived. It is picked up by
Python's `site` module at startup, so it is installed before the child's own
code runs -- which is the only point at which it can see anything.

An in-process audit hook cannot see a child process's reads: the child has its
own address space and its own interpreter. What the parent CAN see is the
child's COMMAND LINE, which names the files that matter for a compiler and
the module for `python -m tools.deploy`. What neither can see is a tool that
scans a whole tree because it was asked to.

So the child traces itself. It appends one line per repository file it opens
to the file named by `TA_SCOPE_CHILD_TRACE`, and the parent reads that file
when the map is built. A child that could not be traced -- because it was not
Python, or because it was started with an environment that dropped the
variable -- leaves no lines, and the parent then treats its scope as UNKNOWN
and selects it for every change. That is the honest default: a scope that
guesses small is a scope that misses.

The environment it reads:

    TA_SCOPE_CHILD_TRACE   a PREFIX for the file to write. The child's own
                           pid is appended, so two children writing at the
                           same time cannot interleave into one file.
    TA_SCOPE_ROOT          the repository root; reads outside it are ignored
"""
import os
import sys

_TRACE = os.environ.get("TA_SCOPE_CHILD_TRACE")
_ROOT = os.environ.get("TA_SCOPE_ROOT")

if _TRACE and _ROOT:
    import pathlib

    _root = pathlib.Path(_ROOT)
    _busy = False
    _file = f"{_TRACE}.{os.getpid()}.log"

    # The directories whose entries nobody cares about. The git database and
    # the build tree are the two that matter: without this the trace file
    # grows by tens of megabytes of generated directories.
    _JUNK = (".git", "build", "out", "x64", "__pycache__", "node_modules",
             ".pytest_cache", ".vs", ".worktree", "obj", "GameDump",
             "ISIL-references", "external")

    def _junk(rel):
        return any(part in _JUNK for part in rel.split("/"))

    def _rel(raw):
        """`raw` as a path relative to the repository root, or None.

        The cheap test comes first: this runs on every file the child opens,
        and most of them are in the standard library.
        """
        try:
            if isinstance(raw, int):
                return None
            if isinstance(raw, bytes):
                raw = raw.decode("utf-8", "replace")
            absolute = os.path.abspath(os.fspath(raw))
        except Exception:
            return None
        root = str(_root)
        if os.name == "nt":
            if not absolute.lower().startswith(root.lower()):
                return None
        elif not absolute.startswith(root):
            return None
        try:
            resolved = pathlib.Path(absolute).resolve()
            if not resolved.exists():
                return None
            rel = resolved.relative_to(_root).as_posix()
        except Exception:
            return None
        # A byte-code cache is not a source file. The child read the .pyc
        # because it was up to date, but the thing a change can affect is the
        # .py next to it.
        parts = rel.split("/")
        if "__pycache__" in parts and rel.endswith(".pyc"):
            name = parts[-1].split(".")[0] + ".py"
            parts = [p for p in parts if p != "__pycache__"]
            parts[-1] = name
            return "/".join(parts)
        return rel

    def _write(line):
        global _busy
        if _busy:
            return
        _busy = True
        try:
            with open(_file, "a", encoding="utf-8") as handle:
                handle.write(line)
        except Exception:
            pass
        finally:
            _busy = False

    def _hook(event, args):
        if event == "open":
            path, mode, flags = args[0], args[1], args[2]
            if isinstance(mode, str):
                if not ("r" in mode or "+" in mode):
                    return
            elif isinstance(flags, int) and (flags & 3) == 1:
                return
            rel = _rel(path)
            if rel is not None:
                _write("R " + rel + "\n")
        elif event in ("os.listdir", "os.scandir"):
            rel = _rel(args[0])
            if rel is not None and not _junk(rel):
                _write("L " + rel + "\n")

    sys.addaudithook(_hook)
    # Say that this child IS tracing. Without it, a child that read nothing
    # in the repository is indistinguishable from a child that never started,
    # and the parent has to treat the second as "unknown" -- which would make
    # every child that reads nothing look like it reads everything.
    _write("C\n")
