"""The scope tool: which tests a change can affect, and whether that is honest.

WHAT THIS FILE IS FOR
---------------------
`tools/test_scope.py` decides which of the suite's tests could be affected by
a change. A tool that decides that WRONG is worse than no tool: it runs a
handful of tests, calls it green, and the test that would have caught the
regression never ran. So the cases below are mostly NEGATIVE CONTROLS -- each
one proves the selection can EXCLUDE, that an uncovered file is reported
rather than swallowed, and that the measurement the tool trusts is really
measuring something.

THE MEASUREMENT IS END TO END
-----------------------------
`test_the_trace_records_the_file_a_test_reads` runs a real pytest session in
a throwaway tree, with the trace plugin loaded, and checks that the map the
plugin wrote names the file the test read -- and does NOT name a file next to
it that the test never opened. A plugin that recorded nothing would pass a
map-shaped assertion, so the map is checked against the tree it was made in.

THE PLUGIN IS EXERCISED IN A SUBPROCESS
---------------------------------------
Running a second pytest inside a pytest is possible and is a trap: the inner
session installs an audit hook that cannot be removed, and the outer session's
own reads would be recorded by it. The subprocess keeps the two apart.
"""
from __future__ import annotations

import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
TOOLS = ROOT / "tools"
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))

import scope_map  # noqa: E402  (the path has to be set first)
import scope_trace  # noqa: E402  (the path has to be set first)
import test_scope  # noqa: E402


def _map(files=None, scope_dirs=None, listings=None):
    """A hand-made map, for the selection rules."""
    return {
        "version": scope_map.MAP_VERSION,
        "generated_at": "2026-01-01T00:00:00Z",
        "head": "",
        "files": files or {},
        "scope_dirs": scope_dirs or {},
        "listings": listings or {},
        "nodes": {},
    }


class TestSelection(unittest.TestCase):
    """The selection rules."""

    def test_a_change_selects_the_test_that_read_the_file(self):
        data = _map(files={"TarkovAddons/module/impl/HideoutModule.cpp":
                           ["tools/tests/test_hideout_gate_label.py::test_card"]})
        selection = scope_map.select(data, [("M", "TarkovAddons/module/impl/HideoutModule.cpp")])
        self.assertIn("tools/tests/test_hideout_gate_label.py::test_card",
                      selection.selected)

    def test_control_a_change_does_not_select_everything(self):
        """The negative control: the selection EXCLUDES.

        A selection that cannot exclude is not a selection. If this case ever
        fails, the tool has started returning the whole suite, and the number
        it prints will be a lie.
        """
        data = _map(files={"TarkovAddons/module/impl/HideoutModule.cpp":
                           ["tools/tests/test_hideout_gate_label.py::test_card"],
                           "TarkovAddons/module/impl/WeaponModule.cpp":
                           ["tools/tests/test_weapon.py::test_other"]})
        selection = scope_map.select(data, [("M", "TarkovAddons/module/impl/HideoutModule.cpp")])
        self.assertNotIn("tools/tests/test_weapon.py::test_other",
                         selection.selected)

    def test_a_file_no_test_reads_is_reported_as_uncovered(self):
        """Not swallowed.

        A changed file that no test reads is the case where scoping says
        nothing about the change. It has to be reported, because the whole
        point of the tool is to say which tests could notice.
        """
        data = _map(files={"TarkovAddons/module/impl/HideoutModule.cpp": ["node_a"]})
        selection = scope_map.select(data, [("M", "TarkovAddons/module/impl/WeaponModule.cpp")])
        self.assertEqual(selection.uncovered,
                         ["TarkovAddons/module/impl/WeaponModule.cpp"])
        self.assertEqual(selection.selected, set())

    def test_an_added_file_selects_a_test_that_listed_the_directory(self):
        """A new file changes the directory's ENTRIES, which a listing test
        cares about."""
        data = _map(listings={"TarkovAddons/module/impl": ["node_listing"]})
        selection = scope_map.select(data, [("A", "TarkovAddons/module/impl/NewModule.cpp")])
        self.assertIn("node_listing", selection.selected)

    def test_a_modified_file_does_not_select_a_test_that_only_listed_the_directory(self):
        """The other half of the rule: an EDIT does not change the entry set.

        This is what keeps the selection tight. Without it, every test that
        lists a directory would run for every change in it.
        """
        data = _map(listings={"TarkovAddons/module/impl": ["node_listing"]})
        selection = scope_map.select(data, [("M", "TarkovAddons/module/impl/HideoutModule.cpp")])
        self.assertNotIn("node_listing", selection.selected)

    def test_changing_a_header_selects_the_test_that_compiled_a_tu_including_it(self):
        """The include graph, on the REAL tree.

        A test that compiles a translation unit is affected by a change to
        any header that unit includes, and it never opens the header. The
        graph is read from the repository as it is, so this case fails if the
        graph breaks -- which is the point of measuring rather than asserting.
        """
        header = "TarkovAddons/util/crash_probe.h"
        includers = scope_map.includers_closure([header])
        self.assertTrue(includers, f"{header} has no includers in the real tree")
        target = sorted(includers)[0]
        data = _map(files={target: ["node_compiler"]})
        selection = scope_map.select(data, [("M", header)])
        self.assertIn("node_compiler", selection.selected)

    def test_a_test_scoped_over_a_whole_directory_is_selected_for_anything_in_it(self):
        """A tool that scanned a directory is affected by anything in it."""
        data = _map(scope_dirs={"TarkovAddons/module/impl": ["node_scanner"]})
        selection = scope_map.select(data, [("M", "TarkovAddons/module/impl/WeaponModule.cpp")])
        self.assertIn("node_scanner", selection.selected)

    def test_a_test_scoped_over_the_whole_repository_is_always_selected(self):
        """The honest default for a child whose scope could not be known."""
        data = _map(scope_dirs={"": ["node_unknown"]})
        selection = scope_map.select(data, [("M", "TarkovAddons/module/impl/WeaponModule.cpp")])
        self.assertIn("node_unknown", selection.selected)

    def test_an_unmeasurable_scope_is_NOT_a_tree_wide_one(self):
        """The two are different things, and they are handled differently.

        A tree-wide test reads the tree and is an INVARIANT, so it is left
        out of a scoped run. A test whose child could not be traced has an
        UNKNOWN scope, and skipping it would be guessing -- so it always
        runs. Conflating them hides a test that might have caught the bug.
        """
        data = _map(scope_dirs={"": ["node_unknown"]})
        selection = scope_map.select(data, [("M", "TarkovAddons/module/impl/WeaponModule.cpp")])
        self.assertIn("node_unknown", selection.unknown)
        self.assertNotIn("node_unknown", selection.wide)
        self.assertIn("node_unknown", selection.runnable(),
                      "an unmeasurable scope must not be skipped")
        self.assertNotIn("node_unknown", selection.targeted(),
                         "an unmeasurable scope is not a scope aimed at the "
                         "change -- but it still has to run")

    def test_a_tree_wide_test_is_left_out_of_a_scoped_run(self):
        """The other half: a tree-wide test IS left out, and says so."""
        # The threshold is a FRACTION of the live tree, so the synthetic wide
        # test has to be built above that fraction rather than above a fixed
        # 60 files -- a growing tree otherwise turns this check into a false
        # negative without any change to the selection logic.
        threshold = max(20, int(len(scope_map.first_party_files())
                                * scope_map.WIDE_FRACTION))
        wide = {f"TarkovAddons/module/impl/File{i}.cpp"
                for i in range(threshold + 5)}
        data = _map(files={"TarkovAddons/module/impl/WeaponModule.cpp": ["node_wide"]})
        data["nodes"] = {"node_wide": {"reads": sorted(wide), "declared": [],
                                       "spawned": [], "scope_dirs": []}}
        selection = scope_map.select(data, [("M", "TarkovAddons/module/impl/WeaponModule.cpp")])
        self.assertIn("node_wide", selection.wide)
        self.assertNotIn("node_wide", selection.runnable())
        self.assertNotIn("node_wide", selection.targeted())


class TestChangedFiles(unittest.TestCase):
    """The git side: what changed, and how it is spelled."""

    def test_a_modified_file_is_reported_as_modified(self):
        changes = scope_map.changed_files("HEAD")
        if not changes:
            self.skipTest("working tree is clean; there is nothing to detect")
        for status, path in changes:
            self.assertIn(status, "MADRC")
            self.assertFalse(path.startswith("/"), f"{path} is absolute")
            self.assertNotIn("\\", path, f"{path} is not a POSIX path")

    def test_the_paths_are_repository_paths_that_exist(self):
        changes = scope_map.changed_files("HEAD")
        if not changes:
            self.skipTest("working tree is clean; there is nothing to spell-check")
        head = subprocess.run(
            ["git", "ls-tree", "-r", "--name-only", "HEAD"],
            cwd=ROOT, capture_output=True, text=True, check=True,
        ).stdout.splitlines()
        for status, path in scope_map.changed_files("HEAD"):
            if path.endswith("/"):
                continue
            if status == "D":
                # A deletion is a repository path too, just not a file here any
                # more. Asserting it exists would make this test fail on every
                # pending deletion, which is why it never ran with one in tree.
                self.assertIn(path, head,
                              f"{path} is reported as deleted but HEAD has no such file")
                continue
            self.assertTrue((ROOT / path).exists(),
                            f"{path} is reported as changed but does not exist")


class TestTheTraceIsMeasured(unittest.TestCase):
    """The measurement itself, end to end, in a throwaway tree."""

    def test_a_session_with_no_test_protocols_does_not_write_a_map(self):
        state = {"out": "scope.json", "nodes_seen": set()}
        with mock.patch.dict(scope_trace._state, state), \
                mock.patch.object(scope_trace, "build_map") as build, \
                mock.patch.object(scope_trace, "save_map") as save:
            scope_trace.pytest_sessionfinish(None, 0)
        build.assert_not_called()
        save.assert_not_called()

    def _run_trace(self, tree: Path, map_path: Path):
        env = dict(os.environ)
        env["TA_SCOPE_ROOT"] = str(tree)
        env["PYTHONPATH"] = str(TOOLS) + os.pathsep + env.get("PYTHONPATH", "")
        result = subprocess.run(
            [sys.executable, "-m", "pytest", str(tree / "tests"), "-q",
             "-p", "scope_trace", "--scope-trace-out", str(map_path),
             "-p", "no:cacheprovider"],
            capture_output=True, text=True, env=env, cwd=str(tree), timeout=300)
        self.assertEqual(result.returncode, 0,
                         f"the traced run failed:\n{result.stdout}\n{result.stderr}")
        return json.loads(map_path.read_text(encoding="utf-8"))

    def test_the_trace_records_the_file_a_test_reads(self):
        with tempfile.TemporaryDirectory() as tmp:
            tree = Path(tmp)
            (tree / "src").mkdir()
            (tree / "tests").mkdir()
            (tree / "src" / "read_me.h").write_text("VALUE 1\n", encoding="utf-8")
            (tree / "src" / "not_read.h").write_text("VALUE 2\n", encoding="utf-8")
            (tree / "tests" / "test_reader.py").write_text(
                "from pathlib import Path\n"
                "\n"
                "def test_reads_one_header():\n"
                "    text = (Path(__file__).resolve().parents[1] / 'src' /\n"
                "             'read_me.h').read_text(encoding='utf-8')\n"
                "    assert 'VALUE 1' in text\n",
                encoding="utf-8")
            map_path = tree / "scope.json"
            data = self._run_trace(tree, map_path)

            self.assertTrue(data["files"], "the trace recorded nothing at all")
            self.assertIn("src/read_me.h", data["files"],
                          f"the file the test read is not in the map: "
                          f"{sorted(data['files'])}")
            self.assertNotIn("src/not_read.h", data["files"],
                             "a file the test never opened is in the map")

    def test_control_the_trace_does_not_record_a_file_nobody_read(self):
        """The negative control for the measurement.

        A map that recorded every file in the tree would also contain the
        file the test read. This is the case that tells the two apart.
        """
        with tempfile.TemporaryDirectory() as tmp:
            tree = Path(tmp)
            (tree / "src").mkdir()
            (tree / "tests").mkdir()
            (tree / "src" / "read_me.h").write_text("VALUE 1\n", encoding="utf-8")
            (tree / "src" / "not_read.h").write_text("VALUE 2\n", encoding="utf-8")
            (tree / "tests" / "test_reader.py").write_text(
                "from pathlib import Path\n"
                "\n"
                "def test_reads_one_header():\n"
                "    text = (Path(__file__).resolve().parents[1] / 'src' /\n"
                "             'read_me.h').read_text(encoding='utf-8')\n"
                "    assert 'VALUE 1' in text\n",
                encoding="utf-8")
            data = self._run_trace(tree, tree / "scope.json")
            recorded = set(data["files"])
            self.assertIn("src/read_me.h", recorded)
            self.assertNotIn("src/not_read.h", recorded)


class TestTheCli(unittest.TestCase):
    """The command line: what it prints, and what it exits with."""

    def test_derive_rejects_xdist_before_starting_pytest(self):
        args = SimpleNamespace(out="scope.json", pytest_args=["-n", "16"])
        with mock.patch.object(test_scope.subprocess, "run") as run:
            code = test_scope.cmd_derive(args)
        self.assertEqual(code, 2)
        run.assert_not_called()

    def test_select_exits_2_when_there_is_no_map(self):
        """Nothing checked is not success.

        The exit-code contract is the repository's: 0 is clean, 1 is a
        problem, 2 is "I checked nothing". A missing map is the last of
        those, and it must not be reported as a clean run.
        """
        with tempfile.TemporaryDirectory() as tmp:
            missing = str(Path(tmp) / "no-such-map.json")
            code = test_scope.main(["--map", missing, "select",
                                    "--paths", "TarkovAddons/module/impl/WeaponModule.cpp"])
            self.assertEqual(code, 2)

    def test_select_exits_2_when_the_selection_is_empty(self):
        with tempfile.TemporaryDirectory() as tmp:
            map_path = Path(tmp) / "scope.json"
            map_path.write_text(json.dumps(_map()), encoding="utf-8")
            code = test_scope.main(["--map", str(map_path), "select",
                                    "--paths", "TarkovAddons/module/impl/WeaponModule.cpp"])
            self.assertEqual(code, 2)

    def test_select_exits_0_and_names_the_test(self):
        with tempfile.TemporaryDirectory() as tmp:
            map_path = Path(tmp) / "scope.json"
            map_path.write_text(json.dumps(_map(
                files={"TarkovAddons/module/impl/WeaponModule.cpp": ["node_a"]})),
                encoding="utf-8")
            code = test_scope.main(["--map", str(map_path), "select",
                                    "--paths", "TarkovAddons/module/impl/WeaponModule.cpp"])
            self.assertEqual(code, 0)

    def test_select_exits_1_in_strict_mode_when_a_path_is_uncovered(self):
        """A covered path and an uncovered one together: 1, not 2.

        The selection is not empty -- one test would run -- but one of the
        changed paths is read by no test, which --strict refuses.
        """
        with tempfile.TemporaryDirectory() as tmp:
            map_path = Path(tmp) / "scope.json"
            map_path.write_text(json.dumps(_map(
                files={"TarkovAddons/module/impl/WeaponModule.cpp": ["node_a"]})),
                encoding="utf-8")
            code = test_scope.main(["--map", str(map_path), "select", "--strict",
                                    "--paths", "TarkovAddons/module/impl/WeaponModule.cpp",
                                    "TarkovAddons/module/impl/OtherModule.cpp"])
            self.assertEqual(code, 1)

    def test_select_exits_2_when_every_path_is_uncovered(self):
        """Nothing selected is "nothing was checked", which is 2 and not 0."""
        with tempfile.TemporaryDirectory() as tmp:
            map_path = Path(tmp) / "scope.json"
            map_path.write_text(json.dumps(_map(
                files={"TarkovAddons/module/impl/WeaponModule.cpp": ["node_a"]})),
                encoding="utf-8")
            code = test_scope.main(["--map", str(map_path), "select",
                                    "--paths", "TarkovAddons/module/impl/OtherModule.cpp"])
            self.assertEqual(code, 2)


class TestAuditFiltering(unittest.TestCase):
    def test_reference_archive_reads_do_not_enter_the_scope_map(self):
        state = scope_trace._state
        saved = {key: state[key] for key in ("node", "current_import", "reads", "module_reads")}
        try:
            state.update(node="node", current_import=None, reads={}, module_reads={})
            scope_trace._record_read("TarkovAddons/libil2cpp-archive-6000.5.7/il2cpp-api.cpp")
            scope_trace._record_read("TarkovAddons/il2cpp/exports.h")
            self.assertEqual(state["reads"], {"node": {"TarkovAddons/il2cpp/exports.h"}})
        finally:
            state.update(saved)


class TestTheCommandLine(unittest.TestCase):
    """A command line is a LIST of tokens, not a string of characters.

    `subprocess` accepts a string command, and then the whole line is one
    argument. Splitting it into characters is not a tokenisation: the SPACE
    in `tasklist /FI "IMAGENAME eq x.exe" /NH` became a path, and
    `Path(" ")` resolves to the current directory on Windows -- which is the
    repository. The repository then landed in the scope of a test that only
    wanted to ask the operating system for a process list, and every test
    that does that became tree-wide.
    """

    def test_a_string_command_is_split_into_words(self):
        tokens = scope_trace._command_tokens(
            None, 'tasklist /FI "IMAGENAME eq EscapeFromTarkov.exe" /NH')
        self.assertIn("/FI", tokens)
        self.assertIn("IMAGENAME eq EscapeFromTarkov.exe", tokens)
        self.assertNotIn(" ", tokens)
        # The whole point: no token is a single character that could be
        # mistaken for a path.
        self.assertFalse([t for t in tokens if len(t) == 1 and not t.isalnum()],
                         f"a one-character token survived the split: {tokens}")

    def test_a_list_command_is_left_alone(self):
        tokens = scope_trace._command_tokens(
            "powershell", ["-NoProfile", "-File", "copy_out.ps1"])
        self.assertEqual(tokens, ["-NoProfile", "-File", "copy_out.ps1"])


class TestTheMapIsHonest(unittest.TestCase):
    """`check`: the map must not have holes.

    A test file that is not in the map is a test that scoping would skip
    silently, for every change, forever. That is the hole this catches.
    """

    def test_check_reports_a_test_file_that_is_not_in_the_map(self):
        with tempfile.TemporaryDirectory() as tmp:
            map_path = Path(tmp) / "scope.json"
            data = _map(files={"tools/tests/test_doc_counts.py": ["node"]})
            map_path.write_text(json.dumps(data), encoding="utf-8")
            code = test_scope.main(["--map", str(map_path), "check"])
            self.assertEqual(code, 1,
                             "a map that is missing a test file was reported as "
                             "clean, which is the hole this case exists for")

    def test_check_exits_0_when_every_test_file_is_in_the_map(self):
        with tempfile.TemporaryDirectory() as tmp:
            map_path = Path(tmp) / "scope.json"
            nodes = {f"tools/tests/{p.name}::test_one": {"reads": [], "declared": [],
                                                         "spawned": [], "scope_dirs": []}
                     for p in sorted((TOOLS / "tests").glob("test_*.py"))}
            data = _map()
            data["nodes"] = nodes
            map_path.write_text(json.dumps(data), encoding="utf-8")
            code = test_scope.main(["--map", str(map_path), "check"])
            self.assertEqual(code, 0)

    def test_check_reports_a_map_that_names_a_file_which_is_gone(self):
        with tempfile.TemporaryDirectory() as tmp:
            map_path = Path(tmp) / "scope.json"
            data = _map(files={"tools/tests/test_gone.py::test_x": ["node"]})
            data["nodes"] = {"tools/tests/test_gone.py::test_x":
                             {"reads": [], "declared": [], "spawned": [],
                              "scope_dirs": []}}
            map_path.write_text(json.dumps(data), encoding="utf-8")
            code = test_scope.main(["--map", str(map_path), "check"])
            self.assertEqual(code, 1)


class TestTheShippedMap(unittest.TestCase):
    """The map that is committed, checked against what it is supposed to be.

    A map that has grown to megabytes of generated directories is still a
    correct map, and it is also a map nobody will look at, re-derive or
    review. The size is therefore a bound, not a preference.
    """

    MAP = ROOT / "tools" / "tests" / "scope.json"

    def _map(self):
        if os.environ.get("TA_SCOPE_DERIVING"):
            self.skipTest("the scope map is being re-measured right now; the "
                          "map on disk is the previous one by definition")
        if not self.MAP.is_file():
            self.skipTest("the scope map has not been derived yet")
        return json.loads(self.MAP.read_text(encoding="utf-8"))

    def test_the_shipped_map_holds_no_junk_directory(self):
        """The negative control for the size bound.

        The first measured map was 28 MB, and every byte of the difference
        was `.git/` and the build tree. A map that records those is a map
        nobody can use.
        """
        data = self._map()
        junk = [path for path in (data.get("listings") or {})
                if scope_map.is_junk_dir(path)]
        self.assertEqual(junk, [], f"the map lists {len(junk)} junk directory(ies)")

    def test_the_shipped_map_is_a_size_somebody_can_review(self):
        data = self._map()
        size = self.MAP.stat().st_size
        self.assertLess(size, 4 * 1024 * 1024,
                        f"the map is {size} bytes; the bound is 4 MB")

    def test_the_shipped_map_knows_every_test_file(self):
        """A test file the map does not know about is a test that scoping
        would skip, silently, for every change."""
        data = self._map()
        known = {node.split("::", 1)[0]
                 for node in (data.get("nodes") or {})}
        known |= set(data.get("files") or {})
        on_disk = {f"tools/tests/{p.name}" for p in (TOOLS / "tests").glob("test_*.py")}
        missing = sorted(on_disk - known)
        self.assertEqual(missing, [],
                         f"the map does not know about {missing}; re-derive it")


if __name__ == "__main__":
    unittest.main()
