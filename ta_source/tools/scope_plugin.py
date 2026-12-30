"""A pytest plugin that runs only the tests a change can affect.

    python -m pytest tools/tests --scope-changed
    python -m pytest tools/tests --scope-paths TarkovAddons/module/x.cpp
    python -m pytest tools/tests --scope-nodes-file build/scope/selected_nodes.txt

WITHOUT one of these options the plugin does nothing at all: the ordinary
`python -m pytest tools/tests` run is unchanged.

The scope comes from `tools/tests/scope.json`, which is MEASURED -- see
`tools/scope_map.py` and `python tools/test_scope.py derive`. A missing map is
not an error here: the plugin says so and runs everything, because a plugin
that silently runs nothing is worse than no plugin.

The report is deliberately loud. A scoped run that says "37 selected, 868
deselected" is a different claim from a green run of 905, and a reader who
does not see the second number could take it for the first.
"""
from __future__ import annotations

import os
import sys
from pathlib import Path

import pytest

_TOOLS = Path(__file__).resolve().parent
if str(_TOOLS) not in sys.path:
    sys.path.insert(0, str(_TOOLS))

from scope_map import (  # noqa: E402  (the path has to be set first)
    MAP_PATH,
    changed_files,
    load_map,
    normalise_nodeid,
    select,
)
import scope_map  # noqa: E402  (the path has to be set first)

_STATE_ATTR = "_ta_scope_selection"


def pytest_addoption(parser):
    group = parser.getgroup("scope", "run only the tests a change can affect")
    group.addoption(
        "--scope-changed",
        action="store_true",
        default=False,
        help="run only the tests that could be affected by the changed files",
    )
    group.addoption(
        "--scope-base",
        action="store",
        default="HEAD",
        help="compare the working tree against this (default: %(default)s)",
    )
    group.addoption(
        "--scope-paths",
        action="store",
        nargs="*",
        default=None,
        help="scope to these paths instead of the git diff",
    )
    group.addoption(
        "--scope-nodes-file",
        action="store",
        default=None,
        help="a file with the node ids to keep, one per line",
    )
    group.addoption(
        "--scope-report",
        action="store_true",
        default=False,
        help="print what was selected and what was deselected",
    )
    group.addoption(
        "--scope-with-wide",
        action="store_true",
        default=False,
        help="also run the tests that read the whole tree",
    )


def _map_path(config) -> Path:
    env = os.environ.get("TA_SCOPE_MAP")
    return Path(env) if env else MAP_PATH


def _set(config, value):
    setattr(config, _STATE_ATTR, value)
    return value


def _compute(config):
    """The node ids to keep, and what was changed. Cached on the config."""
    cached = getattr(config, _STATE_ATTR, None)
    if cached is not None:
        return cached

    nodes_file = config.getoption("--scope-nodes-file")
    if nodes_file:
        path = Path(nodes_file)
        try:
            ids = [line.strip() for line in
                   path.read_text(encoding="utf-8").splitlines() if line.strip()]
        except OSError as exc:
            return _set(config, (None, [], f"cannot read {path}: {exc}"))
        return _set(config, (set(ids), [], None))

    if not config.getoption("--scope-changed") and not config.getoption("--scope-paths"):
        return _set(config, (None, [], None))

    paths = config.getoption("--scope-paths")
    try:
        if paths:
            changes = [("M", p.replace("\\", "/")) for p in paths]
        else:
            changes = changed_files(config.getoption("--scope-base"))
    except RuntimeError as exc:
        return _set(config, (None, [], str(exc)))

    map_path = _map_path(config)
    try:
        data = load_map(map_path)
    except ValueError as exc:
        return _set(config, (None, changes, str(exc)))
    if not data:
        return _set(config, (
            None, changes,
            f"there is no scope map at {map_path}; run the whole suite "
            f"(python tools/test_scope.py derive writes one)"))

    selection = select(data, changes)
    if not config.getoption("--scope-with-wide"):
        selection.selected = selection.runnable()
    return _set(config, (selection.selected, changes, selection))


def pytest_collection_modifyitems(config, items):
    keep, _changes, _detail = _compute(config)
    if keep is None:
        return
    keep_norm = {normalise_nodeid(node) for node in keep}
    deselected = []
    for item in items:
        if normalise_nodeid(item.nodeid) not in keep_norm:
            deselected.append(item)
    if not deselected:
        return
    remaining = [item for item in items if item not in deselected]
    config.hook.pytest_deselected(items=deselected)
    items[:] = remaining


def pytest_report_header(config):
    keep, changes, detail = _compute(config)
    if keep is None:
        if detail:
            return [f"scope: NOT APPLIED -- {detail}"]
        return []
    lines = [
        f"scope: {len(keep)} test(s) selected"
        + (f" from {len(changes)} changed path(s)" if changes else
           " by the scope map")
        + "; everything else is deselected"
    ]
    selection = detail if isinstance(detail, scope_map.Selection) else None
    if selection is not None and selection.wide and not config.getoption("--scope-with-wide"):
        lines.append(
            f"scope: {len(selection.wide)} tree-wide test(s) left out -- they "
            f"read the whole tree, so every change selects them "
            f"(--scope-with-wide runs them too)")
    if selection is not None and selection.unknown:
        lines.append(
            f"scope: {len(selection.unknown)} test(s) have an unmeasurable "
            f"scope (an untraced child process); they always run")
    return lines


def pytest_terminal_summary(terminalreporter, exitstatus, config):
    keep, _changes, _detail = _compute(config)
    if keep is None:
        return
    deselected = terminalreporter.stats.get("deselected")
    if deselected:
        terminalreporter.write_line(
            f"scope: {len(keep)} test(s) ran, {len(deselected)} were deselected "
            f"because no test reads the files that changed.")
