"""The repository root's pytest configuration.

Two jobs, both small:

1. Put `tools/` on `sys.path`, so `import scope_map` works from a test and
   from `tools/scope_plugin.py` alike. `tools/tests/conftest.py` does the same
   for the test directory; this copy is here because a ROOT conftest is the
   only one whose `pytest_addoption` is called for every invocation, including
   a bare `python -m pytest` with no arguments.

2. Load the scope plugin, so that

       python -m pytest tools/tests --scope-changed

   works from anywhere in the tree. The plugin does nothing unless one of its
   options is given: an ordinary run is unchanged.

Why a root conftest at all: `pytest_addoption` in a non-initial conftest is
not called, so an option declared in `tools/tests/conftest.py` would exist for
`pytest tools/tests` and vanish for a bare `pytest`. A disappearing option is
a trap, and this file is the fix.
"""
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent
TOOLS = ROOT / "tools"
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))

pytest_plugins = ["scope_plugin"]
