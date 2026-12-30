"""launcher.cfg must be read from ta/, not from the process CWD.

The file ships under `<deploy>/ta/` -- the vcxproj post-build copies it there,
`deploy.py`'s DATA_FILES writes it there, and `migrate_legacy.BESIDE_DLL` moves
a pre-3.2 copy in there. Every reader nevertheless opened the bare relative
name `"launcher.cfg"`, which resolves against the *working directory*:

  * the launcher found the deployed copy only when it happened to be started
    from the deployment folder;
  * a stale copy left beside the DLLs by an old install shadowed the real one,
    so edits to `ta/launcher.cfg` did nothing;
  * the game process -- launched with its own working directory -- found no
    config at all, silently disabling the `langDir=` / `mapsDir=` /
    `marketJson=` overrides.

The fix is one accessor, `module_paths::launcher_config_path()`, composed from
`data_directory_wide()`. These tests hold every reader to it.

The negative control
--------------------
Revert any reader to `cfg.load("launcher.cfg")` (or reopen it as
`std::ifstream file("launcher.cfg")`) and both the per-reader case and the
tree-wide sweep go red, naming the file. Comments are stripped before matching:
`i18n.cpp`'s own comment names the old spelling, and a checker that passes on
prose is not a checker (`test_profile_path.py` exists for that exact failure).
"""

import re
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
MODULE_PATHS = REPO / "shared" / "module_paths.h"

# Every file that reads launcher.cfg. Listed explicitly so deleting a read is a
# deliberate act, not a way to satisfy the "no bare relative open" sweep.
READERS = (
    "TarkovAddons/util/i18n.cpp",
    "TarkovAddons/module/minimap.h",
    "TarkovAddons/module/item_pricing.h",
    "TarkovLauncherBypass/feature/injector.cpp",
    "TarkovLauncherBypass/feature/spoofer.cpp",
    "TarkovLauncherBypass/feature/disabler.cpp",
    "TarkovLauncherEntrypoint/vk_swiftshader/dllmain.cpp",
)

SOURCE_ROOTS = (
    REPO / "shared",
    REPO / "TarkovAddons",
    REPO / "TarkovLauncherBypass",
    REPO / "TarkovLauncherEntrypoint",
)

# Vendored trees, build output and the deployed artefact folder. None of these
# is first-party code, and `build/` in particular holds copies of every file.
SKIP_PARTS = frozenset({
    "external", "GameDump", "ISIL-references", "out", "x64", "Debug",
    "Release", "build", "node_modules",
})

# The shapes that mean "open the file relative to the process CWD".
FORBIDDEN = (
    re.compile(r'\.load\(\s*"launcher\.cfg"\s*\)'),
    re.compile(r'\b(?:ifstream|ofstream|fstream)\s+\w+\s*\(\s*"launcher\.cfg"\s*\)'),
    re.compile(r'\bDLL_CONFIG_FILE\b'),
)


def _strip_comments(text: str) -> str:
    """Remove // and /* */ comments so an assertion cannot pass on prose."""
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.DOTALL)
    text = re.sub(r"//[^\n]*", " ", text)
    return text


def _code(relative: str) -> str:
    path = REPO / relative
    assert path.is_file(), f"reader {relative} does not exist"
    return _strip_comments(path.read_text(encoding="utf-8", errors="replace"))


def _function_body(text: str, signature: str) -> str:
    start = text.find(signature)
    assert start != -1, f"{signature!r} not found"
    start = text.find("{", start)
    assert start != -1, f"{signature!r} has no body"
    depth = 0
    for index in range(start, len(text)):
        if text[index] == "{":
            depth += 1
        elif text[index] == "}":
            depth -= 1
            if depth == 0:
                return text[start:index + 1]
    raise AssertionError(f"{signature!r} has an unbalanced body")


class TestTheAccessor:
    def test_accessor_is_built_from_the_data_directory(self):
        body = _function_body(_strip_comments(MODULE_PATHS.read_text(encoding="utf-8")),
                             "std::filesystem::path launcher_config_path()")
        assert "data_directory_wide" in body, (
            "launcher_config_path() no longer resolves through "
            "data_directory_wide(). That accessor is what picks ta/ when it "
            "exists and falls back to the DLL directory when it does not -- the "
            "two layouts deploy.py supports."
        )
        assert "launcher.cfg" in body, (
            "launcher_config_path() does not name launcher.cfg; it is not the "
            "accessor this test is about (did it get renamed?)."
        )


class TestEveryReaderUsesIt:
    @pytest.mark.parametrize("relative", READERS, ids=lambda p: p.rsplit("/", 1)[-1])
    def test_reader_uses_the_accessor(self, relative):
        code = _code(relative)
        assert "launcher_config_path" in code, (
            f"{relative} reads launcher.cfg but does not use "
            "module_paths::launcher_config_path(). The file lives in ta/; a bare "
            "relative name resolves against the process CWD instead, which is the "
            "defect this test was written for."
        )

    def test_no_first_party_code_opens_the_bare_name(self):
        """A tree-wide sweep, so a NEW reader cannot quietly reintroduce it."""
        offenders = []
        for root in SOURCE_ROOTS:
            for path in root.rglob("*"):
                if path.suffix not in {".cpp", ".h", ".hpp", ".c"}:
                    continue
                if SKIP_PARTS.intersection(path.relative_to(REPO).parts):
                    continue
                code = _strip_comments(path.read_text(encoding="utf-8", errors="replace"))
                for pattern in FORBIDDEN:
                    for match in pattern.finditer(code):
                        offenders.append(
                            f"{path.relative_to(REPO)}: {match.group(0)}")
        assert not offenders, (
            "these sites open launcher.cfg relative to the working directory:\n  "
            + "\n  ".join(sorted(offenders))
            + "\nUse module_paths::launcher_config_path()."
        )


class TestDeploymentAgrees:
    def test_deploy_still_ships_it_under_ta(self):
        """The accessor's ta/ is only right while deploy keeps putting it there."""
        text = (REPO / "tools" / "deploy.py").read_text(encoding="utf-8")
        data_files = re.search(r"DATA_FILES\s*=\s*\((.*?)\)", text, flags=re.DOTALL)
        assert data_files is not None, "deploy.py no longer defines DATA_FILES"
        assert '"launcher.cfg"' in data_files.group(1), (
            "deploy.py stopped shipping launcher.cfg; the runtime accessor and "
            "the installer must agree on the deployed layout."
        )
        assert re.search(r'\("ta", name\)', text), (
            "deploy.py no longer writes DATA_FILES under ta/. If the layout "
            "moved, module_paths::launcher_config_path() must move with it."
        )
