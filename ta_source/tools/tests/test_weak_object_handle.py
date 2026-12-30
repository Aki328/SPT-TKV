"""The weak_object_handle must check the GC's weak link BEFORE pinning.

THE DEFECT THIS EXISTS TO KEEP FIXED
====================================

The klass heuristics (is_live_object / is_il2cpp_object_likely_valid) inspect an
object's CURRENT contents. A collected object whose address has been recycled
into a DIFFERENT live object has perfectly valid contents -- a live klass, a
name, a klass in a writable region -- so every one of those checks passes and a
write through the stale handle lands in the recycled object. The only thing that
knows "THIS specific object was collected" is the GC's own disappearing link:
il2cpp_gchandle_new_weakref + il2cpp_gchandle_get_target returns null once the
tracked object dies, independent of address recycling.

weak_object_handle bundles that oracle (a weak_link) with the strong pin
(gchandle_owner) needed to make a check-then-write safe: a weak link proves
"alive now" but does not keep the object alive, so pin() must consult link_.get()
(the GC's answer) and only pin when that answer is authoritative.

WHY A TEXT TEST
---------------
The pin/check ordering is a statement about where `link_.get()` sits relative to
`pin_.acquire()`, and the failure mode (a write through a recycled object) is not
observable without a live game + a forced GC. What the text test protects is the
ordering surviving the next edit. Same tool as test_aimbot_shot_origin.py.

Kept honest by stripping comments/strings before matching, and by negative
controls that re-introduce the defect (pin without the oracle; pin a raw pointer
on the untracked degrade path) and MUST fail.
"""

from __future__ import annotations

import re
from pathlib import Path

import pytest

GCHANDLE = (
    Path(__file__).resolve().parents[2] / "TarkovAddons" / "il2cpp" / "gchandle.h"
)

_COMMENTS_AND_LITERALS = re.compile(
    r'"(?:\\.|[^"\\])*"'
    r"|'(?:\\.|[^'\\])*'"
    r"|/\*.*?\*/"
    r"|//[^\n]*",
    re.DOTALL,
)


def code_only(text: str) -> str:
    out, pos = [], 0
    for m in _COMMENTS_AND_LITERALS.finditer(text):
        out.append(text[pos : m.start()])
        out.append(" " * (m.end() - m.start()))
        pos = m.end()
    out.append(text[pos:])
    return "".join(out)


def function_body(src: str, name: str) -> str:
    """The braced body of one member function in `name`, comments/strings blanked."""
    code = code_only(src)
    m = re.search(
        r"\b" + re.escape(name) + r"\s*\([^;{]*\)\s*(?:const\s*)?(?:noexcept\s*)?\{",
        code,
    )
    if not m:
        pytest.fail(f"{name}() not found in gchandle.h")
    start = m.end() - 1
    depth = 0
    for i in range(start, len(code)):
        if code[i] == "{":
            depth += 1
        elif code[i] == "}":
            depth -= 1
            if depth == 0:
                return code[start + 1 : i]
    pytest.fail(f"{name}() braces unbalanced")


def class_body(src: str, name: str) -> str:
    """The braced body of `class name`, comments/strings blanked."""
    code = code_only(src)
    m = re.search(r"\bclass\s+" + re.escape(name) + r"\s*(?::[^{]*)?\{", code)
    if not m:
        pytest.fail(f"class {name} not found in gchandle.h")
    start = code.index("{", m.start())
    depth = 0
    for i in range(start, len(code)):
        if code[i] == "{":
            depth += 1
        elif code[i] == "}":
            depth -= 1
            if depth == 0:
                return code[start + 1 : i]
    pytest.fail(f"class {name} braces unbalanced")


def assert_handle_owns_oracle_and_pin(src: str) -> None:
    """The handle must bundle the weak oracle and the strong pin.

    Without BOTH members the class is a name: a handle with only a pin is the old
    raw-pointer behaviour (pin a possibly-collected object), and one with only a
    weak link cannot keep the object alive across the write.
    """
    body = class_body(src, "weak_object_handle")
    assert re.search(r"\bweak_link\s+\w+\s*;", body), (
        "weak_object_handle has no weak_link member -- the oracle is missing"
    )
    assert re.search(r"\bgchandle_owner\s+\w+\s*;", body), (
        "weak_object_handle has no gchandle_owner member -- the pin is missing"
    )


def assert_pin_consults_the_oracle(src: str) -> None:
    """pin() must read the weak link's answer before it pins.

    `pin_.acquire(obj)` on a recycled pointer registers a handle to freed memory;
    the only thing that says "this pointer is not recycled" is `link_.get()`.
    The body must therefore obtain `obj` from the link and test it for null
    before any acquire.
    """
    body = function_body(src, "pin")
    assert re.search(r"=\s*link_\.get\s*\(\s*\)", body), (
        "pin() does not read link_.get() -- the weak-link oracle is not consulted"
    )
    assert re.search(r"if\s*\(\s*!\s*\w+\s*\)", body), (
        "pin() does not null-check the oracle's answer before pinning"
    )
    assert "pin_.acquire" in body, "pin() never takes the strong pin"


def assert_pin_only_when_authoritative(src: str) -> None:
    """On the untracked degrade path pin() must NOT pin a raw pointer.

    Before the runtime resolves il2cpp_gchandle_new_weakref (or on a profile that
    predates it) link_.get() returns the raw cached pointer, not a liveness answer.
    Pinning that pointer would register a handle to a possibly-collected object.
    pin() must gate the acquire on link_.gc_tracked() and otherwise return the raw
    pointer for the caller's existing is_live_object re-acquire.
    """
    body = function_body(src, "pin")
    assert re.search(r"link_\.gc_tracked\s*\(\s*\)", body), (
        "pin() does not gate the acquire on link_.gc_tracked()"
    )
    # The acquire must be INSIDE the gc_tracked() branch; a bare acquire at the
    # end of the body is the defect (pins the untracked raw pointer too).
    tracked_idx = body.find("link_.gc_tracked")
    acquire_idx = body.find("pin_.acquire")
    assert tracked_idx != -1 and acquire_idx != -1, "pin() structure changed"
    assert acquire_idx > tracked_idx, (
        "pin_.acquire() precedes the gc_tracked() gate -- the raw pointer is pinned"
    )


def assert_live_delegates_to_the_link(src: str) -> None:
    """live() must be the weak link's answer, not a cached raw pointer."""
    body = function_body(src, "live")
    assert "link_.get()" in body, "live() does not delegate to link_.get()"


# --------------------------------------------------------------------------
# negative controls
# --------------------------------------------------------------------------


def _pin_without_oracle(src: str) -> str:
    """pin() that acquires the cached pointer directly, never consulting the link."""
    return src.replace(
        "Il2CppObject* obj = link_.get();",
        "Il2CppObject* obj = nullptr;",
    )


def _pin_untracked_pointer(src: str) -> str:
    """pin() that drops the gc_tracked() gate, so the raw pointer is always pinned."""
    body = class_body(src, "weak_object_handle")
    # Replace the whole pin() body's gating with an unconditional acquire of obj.
    src_doctored = src.replace(
        "            if (link_.gc_tracked()) {\n"
        "                pin_.acquire(obj);   // authoritative live -> safe to pin\n"
        "                return pin_.get();\n"
        "            }\n"
        "            return obj;              // untracked degrade: raw pointer, caller gates",
        "            pin_.acquire(obj);\n"
        "            return pin_.get();",
    )
    return src_doctored


def test_handle_owns_oracle_and_pin():
    assert_handle_owns_oracle_and_pin(GCHANDLE.read_text(encoding="utf-8", errors="replace"))


def test_pin_consults_the_oracle():
    assert_pin_consults_the_oracle(GCHANDLE.read_text(encoding="utf-8", errors="replace"))


def test_pin_only_when_authoritative():
    assert_pin_only_when_authoritative(GCHANDLE.read_text(encoding="utf-8", errors="replace"))


def test_live_delegates_to_the_link():
    assert_live_delegates_to_the_link(GCHANDLE.read_text(encoding="utf-8", errors="replace"))


def test_negative_control_pin_without_oracle_fails():
    with pytest.raises(AssertionError):
        assert_pin_consults_the_oracle(
            _pin_without_oracle(GCHANDLE.read_text(encoding="utf-8", errors="replace"))
        )


def test_negative_control_pin_untracked_pointer_fails():
    with pytest.raises(AssertionError):
        assert_pin_only_when_authoritative(
            _pin_untracked_pointer(GCHANDLE.read_text(encoding="utf-8", errors="replace"))
        )


if __name__ == "__main__":
    import sys

    sys.exit(pytest.main([__file__, "-q"]))
