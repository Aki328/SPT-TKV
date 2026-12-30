"""Ratchet on bare `methodPointer` casts in module/ (the ABI-ATTR(B) cleanup).

Direct and local managed calls go through `il2utils::bind_method<FP>(mi)`, which
always forwards the hidden trailing `const MethodInfo*` that Unity 6's
shared-generic bodies read. The 33 sites below are the remaining exceptions:
cached global function pointers whose call sites pass the MethodInfo* (or
non-generic Unity statics), explicit-MethodInfo* calls, and one MidHook target.
New code must not add another bare cast.
"""

import re
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
MODULE_DIR = REPO / "TarkovAddons" / "module"

_CAST_RE = re.compile(
    r"(?:static|reinterpret|const)_cast\s*<[^>]+>\s*\([^;]*?->\s*methodPointer\s*\)",
    re.S,
)
_LINE_COMMENT_RE = re.compile(r"//[^\n]*")
_BLOCK_COMMENT_RE = re.compile(r"/\*.*?\*/", re.S)

ALLOWED_FILES = {
    "eft_api.h",
    "playable_bounds.h",
    "quest_esp.h",
    "skeleton_visibility.h",
    "impl/PlayerActionsModule.h",
    "impl/PlayerModule.cpp",
    "impl/SeasonalPerksModule.cpp",
    "impl/WorldModule.cpp",
}
MAX_REMAINING = 33


def strip_comments(text: str) -> str:
    return _LINE_COMMENT_RE.sub("", _BLOCK_COMMENT_RE.sub("", text))


def find_bare_casts(root: Path = MODULE_DIR) -> list[tuple[str, str]]:
    hits: list[tuple[str, str]] = []
    for path in sorted(root.rglob("*")):
        if path.suffix not in (".h", ".cpp"):
            continue
        code = strip_comments(path.read_text(encoding="utf-8", errors="replace"))
        rel = path.relative_to(root).as_posix()
        for match in _CAST_RE.finditer(code):
            line = code.count("\n", 0, match.start()) + 1
            hits.append((rel, f"{rel}:{line}"))
    return hits


def test_no_new_bare_methodpointer_casts() -> None:
    hits = find_bare_casts()
    files = {rel for rel, _ in hits}
    unexpected = sorted(files - ALLOWED_FILES)
    assert not unexpected, (
        f"new file(s) with bare methodPointer casts: {unexpected}; "
        "use il2utils::bind_method<FP>(mi) instead"
    )
    assert len(hits) <= MAX_REMAINING, (
        f"bare methodPointer casts grew to {len(hits)} (max {MAX_REMAINING}):\n"
        + "\n".join(loc for _, loc in hits)
    )


def test_audit_actually_scans_the_module_tree() -> None:
    assert len(find_bare_casts()) >= 20, "the cast matcher stopped matching the real tree"


def test_negative_control_flags_an_injected_bare_cast(tmp_path: Path) -> None:
    (tmp_path / "impl").mkdir()
    (tmp_path / "impl" / "NewModule.cpp").write_text(
        "// reinterpret_cast<void (*)(int)>(fake->methodPointer)(1); in a comment\n"
        "void f(const MethodInfo* mi) {\n"
        "    reinterpret_cast<void (*)(int)>(mi->methodPointer)(1);\n"
        "}\n",
        encoding="utf-8",
    )
    hits = find_bare_casts(tmp_path)
    assert len(hits) == 1, f"comment was matched or real cast missed: {hits}"
    assert hits[0][0] == "impl/NewModule.cpp"
    assert hits[0][0] not in ALLOWED_FILES
