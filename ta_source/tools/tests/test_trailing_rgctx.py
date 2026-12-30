"""The IL2CPP trailing-hidden-argument rule and its hook wiring.

WHAT THIS PINS
==============

Every IL2CPP-managed `methodPointer` ends in a hidden trailing
`const MethodInfo* method`. The dangerous case is a body that is SHARED across
generic instantiations (a generic method, a method on a generic type, or a
method inflated into a generic class context): that body reads its generic
context (the "rgctx") FROM the trailing MethodInfo*, so a hook whose signature
dropped the argument hands the body the leftover register/stack slot and it
faults. The 2026-11-28 `InitiateShot`/`Shot.Tick` fix is the worked example:
both hook signatures dropped the trailing MethodInfo*, the trampoline's 9th
stack slot held garbage, and the shared-generic wrapper dereferenced it -- the
shot vanished on all modes.

`il2utils::method_has_trailing_rgctx` is the rule, read off the real
`Il2CppMethod`/`Il2CppClass` bit-fields (`is_generic`, `is_inflated`,
`klass->is_generic`). It lives in `il2cpp/il2cpp_method_abi.h`, separate from
`il2utils.h`, precisely so a compiled probe can include it against the real
structs without dragging in Windows.h, safetyhook, the logger and Tracy.

Two halves, matching the repo's "a count nobody measured is an assertion" habit:

  1. a COMPILED probe that includes the real `il2cpp-class-internals.h` and
     asserts the predicate returns false for a non-generic method and true for
     each shared-generic shape (generic method, inflated method, method on a
     generic class);
  2. a TEXT check that `hook_resolved_method` actually WIRES the predicate and
     the arity check into the hook install path, with a negative control.
"""

from __future__ import annotations

import re
import subprocess
import tempfile
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
ABI_HEADER = REPO / "TarkovAddons" / "il2cpp" / "il2cpp_method_abi.h"
IL2UTILS = REPO / "TarkovAddons" / "il2cpp" / "il2utils.h"

_COMMENTS_AND_LITERALS = re.compile(
    r'"(?:\\.|[^"\\])*"'
    r"|'(?:\\.|[^'\\])*'"
    r"|/\*.*?\*/"
    r"|//[^\n]*",
    re.DOTALL,
)


def code_only(text: str) -> str:
    """Comments and string literals blanked, so a check cannot pass on prose."""
    out, pos = [], 0
    for m in _COMMENTS_AND_LITERALS.finditer(text):
        out.append(text[pos:m.start()])
        out.append(" " * (m.end() - m.start()))
        pos = m.end()
    out.append(text[pos:])
    return "".join(out)


def brace_body(code: str, anchor: str) -> str:
    """Brace-matched body starting at `anchor`'s first `{`, braces excluded."""
    i = code.find(anchor)
    assert i != -1, f"anchor not found: {anchor!r}"
    start = code.index("{", i)
    depth = 0
    for j in range(start, len(code)):
        if code[j] == "{":
            depth += 1
        elif code[j] == "}":
            depth -= 1
            if depth == 0:
                return code[start + 1:j]
    pytest.fail(f"braces unbalanced after {anchor!r}")


# --------------------------------------------------------------------------
# The compiled probe: predicate logic against the real structs.
# --------------------------------------------------------------------------

_PROBE = r'''
#include <cstdio>
#include <cstdlib>
#include <cstring>

// The vendored class-internals header references PVOID (interopData) but does
// not include windows.h; this probe compiles it standalone, so provide the one
// Windows typedef it needs.
#define PVOID void*
#include "il2cpp/il2cpp_method_abi.h"

int main() {
    int failures = 0;
    const auto check = [&](bool good, const char* name) {
        if (!good) { std::printf("FAIL %s\n", name); ++failures; }
    };

    // MSVC refuses to declare an Il2CppClass local: its trailing vtable[0] is a
    // zero-length array (C2466). malloc returns max-aligned memory, so back the
    // class with a zeroed heap buffer instead.
    auto fresh_klass = []() -> Il2CppClass* {
        void* p = std::malloc(sizeof(Il2CppClass));
        std::memset(p, 0, sizeof(Il2CppClass));
        return static_cast<Il2CppClass*>(p);
    };

    check(!il2utils::method_has_trailing_rgctx(nullptr), "null method");

    {   // Non-generic method on a non-generic class: the body ignores the arg.
        MethodInfo m{};
        m.klass = fresh_klass();
        check(!il2utils::method_has_trailing_rgctx(&m), "non-generic method");
    }

    {   // A generic method definition reads its own type params from the rgctx.
        MethodInfo m{};
        m.klass = fresh_klass();
        m.is_generic = 1;
        check(il2utils::method_has_trailing_rgctx(&m), "generic method definition");
    }

    {   // A generic instance (declaring type or method inflated) is shared.
        MethodInfo m{};
        m.klass = fresh_klass();
        m.is_inflated = 1;
        check(il2utils::method_has_trailing_rgctx(&m), "inflated method");
    }

    {   // A method declared on a generic type definition reads the class rgctx.
        Il2CppClass* klass = fresh_klass();
        klass->is_generic = 1;
        MethodInfo m{};
        m.klass = klass;
        check(il2utils::method_has_trailing_rgctx(&m), "method on a generic class");
    }

    {   // A klassless method with neither generic bit is not shared-generic.
        MethodInfo m{};
        check(!il2utils::method_has_trailing_rgctx(&m), "klassless non-generic method");
    }

    return failures ? 1 : 0;
}
'''


@pytest.fixture(scope="module")
def msvc_compiler():
    from tools.tests.test_zone_site_expansion import find_cl, find_vcvars64, msvc_env

    env = msvc_env(find_vcvars64())
    return find_cl(env), env


def _run_probe(directory, compiler):
    source = directory / "probe.cpp"
    exe = directory / "probe.exe"
    source.write_text(_PROBE, encoding="utf-8")
    cl, env = compiler
    include_dirs = (
        REPO / "TarkovAddons", REPO / "TarkovAddons/include",
        REPO / "TarkovAddons/external", REPO / "shared", REPO,
    )
    build = subprocess.run(
        [cl, "/nologo", "/std:c++latest", "/EHsc", "/W3", "/O2", "/MT",
         *(f"/I{path}" for path in include_dirs),
         str(source), f"/Fe:{exe}"],
        cwd=directory, env=env, capture_output=True, text=True, timeout=180,
    )
    assert build.returncode == 0, build.stdout + build.stderr
    return subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)


@pytest.fixture
def probe_directory():
    parent = REPO / "build" / "trailing-rgctx-tests"
    parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=parent) as tmp:
        yield Path(tmp)


def test_predicate_compiles_and_classifies_the_real_structs(msvc_compiler, probe_directory):
    result = _run_probe(probe_directory, msvc_compiler)
    assert result.returncode == 0, result.stdout + result.stderr


# --------------------------------------------------------------------------
# The text check: hook_resolved_method wires the rule into the install path.
# --------------------------------------------------------------------------

def _hook_resolved_body_raw() -> str:
    # Raw brace body, so the diagnostic STRING LITERAL is visible.
    return brace_body(IL2UTILS.read_text(encoding="utf-8"), "void hook_resolved_method(")


def _hook_resolved_body_code() -> str:
    # Comment/literal-blanked brace body, so CODE markers cannot be faked by prose.
    return brace_body(code_only(IL2UTILS.read_text(encoding="utf-8")),
                      "void hook_resolved_method(")


def _wiring_verdict(il2utils_text: str) -> bool:
    code = brace_body(code_only(il2utils_text), "void hook_resolved_method(")
    return (
        "method_has_trailing_rgctx(method)" in code
        and "function_arity_v<T>" in code
    )


def test_hook_resolved_method_verifies_the_arity() -> None:
    code = _hook_resolved_body_code()
    raw = _hook_resolved_body_raw()
    assert "method_has_trailing_rgctx(method)" in code, (
        "hook_resolved_method does not call the trailing-rgctx predicate")
    assert "function_arity_v<T>" in code, (
        "hook_resolved_method does not compare the hook signature arity")
    assert "hook_method arity mismatch" in raw, (
        "hook_resolved_method has no arity-mismatch diagnostic")


def test_hook_resolved_method_arity_check_negative_control() -> None:
    # Remove the predicate call: the wiring verdict must go false, or the check
    # is vacuous.
    text = IL2UTILS.read_text(encoding="utf-8")
    doctored = text.replace(
        "const bool needs_rgctx = method_has_trailing_rgctx(method);", "", 1)
    assert doctored != text
    assert not _wiring_verdict(doctored)
    assert _wiring_verdict(text)


def test_method_abi_header_carries_the_rule_bits() -> None:
    # The predicate must read the real struct bit-fields, not a heuristic: the
    # source-level half of the compiled probe.
    code = code_only(ABI_HEADER.read_text(encoding="utf-8"))
    body = brace_body(code, "inline bool method_has_trailing_rgctx")
    assert "m->is_generic" in body and "m->is_inflated" in body
    assert "m->klass->is_generic" in body
