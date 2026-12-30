"""Every name-resolved primitive/string accessor must pass a return-type signature gate.

WHY THIS FILE EXISTS. docs/IL2CPP_NAME_RESOLUTION.md records the 2026-11-07 crash: a
member resolved BY NAME was cast to an ABI its declared return type did not support, and
the call faulted on a null `this`. The fix there was `hideout_string_getter`, applied to
one walk (the requirement label). The rule, though, is universal: a name is not a type.
This audit extends the same discipline to the OTHER name-resolved casts in
hideout_reflection.h -- the bool/int/double property readers and the string getters.

WHAT THE METADATA SAYS (ISIL 130148558, the build current when this was written). The
gate is not hypothetical insurance; these names genuinely collide across managed classes
whose returns land in different registers or use the hidden result buffer:

  * get_TimeLeft   -> int on EFT.Hideout.ConsumptionTimer, but float/double on other
                      timers. A float read through int(*)(obj) reads EAX, not XMM0.
  * get_Width /    -> int on EFT.InventoryLogic.Item (grid cells), but float on many
    get_Height        Unity/UI classes. Same EAX-vs-XMM0 garbage.
  * MoveNext       -> bool on IEnumerator, but VOID on IAsyncStateMachine state machines.
                      Branching on EAX after a void call is undefined.
  * get_Name       -> string on System.Type, but XmlQualifiedName/BsonString/Name elsewhere.
                      A struct return through a pointer cast leaves `this` (RDX) unset.

So each bool cast must be gated IL2CPP_TYPE_BOOLEAN, each int cast IL2CPP_TYPE_I4, each
double cast IL2CPP_TYPE_R8, and each string cast hideout_string_getter (or the general
predicate with IL2CPP_TYPE_STRING). Object-POINTER casts (Il2CppObject*(*)(obj)) are out
of scope: every name they resolve to in this file returns a reference type (a class), and
a pointer cast is ABI-safe for any reference return -- the hidden-buffer crash needs a
VALUE-type return, which none of them have.

HOW IT STAYS HONEST. The header cannot be compiled alone (it pulls in the IL2CPP runtime,
crash_probe and eft_api), so the SHIPPED source is read with strip_code() -- comments and
string literals blanked, offsets preserved -- and every control runs against a MUTATED
copy of that same source. A checker that can pass on a comment is not a checker: one
control below unwraps a gate and spells the guard in a comment beside it, and the lookup
must STILL be reported unguarded.

The tie from a cast to its gate is the cast variable's NEAREST PRECEDING declaration:
`static_cast<int(*)(Il2CppObject*)>(get_width->methodPointer)` is guarded only if
`const MethodInfo* get_width = hideout_method_returns(..., IL2CPP_TYPE_I4)` is the
declaration that feeds it. Renaming the guarded variable away from the cast breaks the
tie, which is one of the controls.
"""

from __future__ import annotations

import re
import unittest
from pathlib import Path

try:
    from tools.tests.test_world_cache_pointer_reset import function_body, strip_code
except ImportError:  # pytest may put tools/tests on sys.path instead
    from test_world_cache_pointer_reset import function_body, strip_code

ROOT = Path(__file__).resolve().parents[2]
HEADER = ROOT / "TarkovAddons" / "module" / "hideout_reflection.h"

GENERAL_GUARD = "hideout_method_returns"
STRING_GUARD = "hideout_string_getter"

# The return-type enum each primitive cast ABI assumes.
ENUM_FOR = {"bool": "IL2CPP_TYPE_BOOLEAN", "int": "IL2CPP_TYPE_I4", "double": "IL2CPP_TYPE_R8"}

# il2utils::bind_method<T (*)(Il2CppObject*)>(VAR), or the legacy
# static_cast / reinterpret_cast <T (*)(Il2CppObject*)>(VAR->methodPointer).
_PRIMITIVE_CAST = re.compile(
    r"(?:(?:static|reinterpret)_cast|bind_method)\s*<\s*(bool|int|double)\s*\(\s*\*\s*\)\s*"
    r"\(\s*Il2CppObject\s*\*\s*\)\s*>\s*\(\s*([A-Za-z_]\w*)\s*(?:->\s*methodPointer\s*)?\)"
)

# il2utils::bind_method<Il2CppString* (*)(...)>(VAR), or the legacy static_cast.
# The parameter list varies (Il2CppObject* for a getter, int for the static
# LocalizeAreaName), so it is not pinned.
_STRING_CAST = re.compile(
    r"(?:static_cast|bind_method)\s*<\s*Il2CppString\s*\*\s*\(\s*\*\s*\)\s*\([^)]*\)\s*>"
    r"\s*\(\s*([A-Za-z_]\w*)\s*(?:->\s*methodPointer\s*)?\)"
)


def _declaration_rhs(code: str, var: str, before: int) -> str | None:
    """RHS of the nearest `const MethodInfo* var = ...;` / `const auto var = ...;`
    strictly before `before`, or None. `[^;]+` spans newlines, so a guard wrapped onto
    two lines is captured whole."""
    pat = re.compile(
        r"const\s+(?:MethodInfo\s*\*|auto)\s*" + re.escape(var) + r"\s*=\s*([^;]+);"
    )
    best = None
    for m in pat.finditer(code):
        if m.start() < before:
            best = m
        else:
            break
    return best.group(1) if best else None


def analyse(src: str) -> list[tuple[str, str, str]]:
    """(variable, cast type, defect) for every primitive/string cast whose gate is missing
    or wrong. Empty means every such cast in the file is gated with the matching enum."""
    code = strip_code(src)
    findings: list[tuple[str, str, str]] = []

    for m in _PRIMITIVE_CAST.finditer(code):
        typ, var = m.group(1), m.group(2)
        rhs = _declaration_rhs(code, var, m.start())
        want = ENUM_FOR[typ]
        if rhs is None:
            findings.append((var, typ, "no-declaration"))
        elif GENERAL_GUARD + "(" not in rhs:
            findings.append((var, typ, "unguarded"))
        elif not re.search(want + r"\s*\)", rhs):
            findings.append((var, typ, "wrong-enum:" + want))

    for m in _STRING_CAST.finditer(code):
        var = m.group(1)
        rhs = _declaration_rhs(code, var, m.start())
        if rhs is None:
            findings.append((var, "string", "no-declaration"))
        elif STRING_GUARD + "(" in rhs:
            continue
        elif GENERAL_GUARD + "(" in rhs and re.search(r"IL2CPP_TYPE_STRING\s*\)", rhs):
            continue
        else:
            findings.append((var, "string", "unguarded"))

    return findings


def guard_body_ok(src: str) -> bool:
    """The general predicate must null-check method, methodPointer AND return_type, then
    compare the declared type to the caller's enum. Weakening any half re-opens the crash."""
    body = function_body(strip_code(src), GENERAL_GUARD)
    if body is None:
        return False
    null_test = re.search(
        r"if\s*\(\s*!method\s*\|\|\s*!method\s*->\s*methodPointer\s*\|\|\s*"
        r"!method\s*->\s*return_type\s*\)\s*return\s+nullptr\s*;", body)
    type_test = re.search(
        r"return\s+method\s*->\s*return_type\s*->\s*type\s*==\s*ret\s*\?\s*method\s*:\s*nullptr\s*;",
        body)
    return bool(null_test and type_test)


class HideoutPrimitiveSignatureTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.src = HEADER.read_text(encoding="utf-8")

    # ---- positive control: the shipped source is clean -----------------------------
    def test_shipped_source_is_clean(self) -> None:
        self.assertEqual(analyse(self.src), [],
                         "every primitive/string name-resolved cast must be gated")
        self.assertTrue(guard_body_ok(self.src),
                        f"{GENERAL_GUARD} must null-check and compare the declared return type")

    def test_audit_actually_finds_casts(self) -> None:
        # Exit-2 discipline: a checker that matched nothing would pass vacuously. Prove the
        # regexes see the shipped casts before trusting the clean result above.
        code = strip_code(self.src)
        self.assertGreaterEqual(len(_PRIMITIVE_CAST.findall(code)), 8)
        self.assertGreaterEqual(len(_STRING_CAST.findall(code)), 4)

    # ---- negative controls: each breaks one thing, the same predicate must notice ---
    def test_wrong_enum_on_a_bool_gate_is_reported(self) -> None:
        mutant = self.src.replace("IL2CPP_TYPE_BOOLEAN", "IL2CPP_TYPE_I4", 1)
        self.assertNotEqual(mutant, self.src)
        findings = analyse(mutant)
        self.assertTrue(any(d.startswith("wrong-enum") for _, _, d in findings), findings)

    def test_unwrapped_int_gate_is_reported(self) -> None:
        # call_int is the only lambda gated IL2CPP_TYPE_I4 on `o->klass, name, 0`.
        needle = (f"{GENERAL_GUARD}(\n            hideout_cached_method(o->klass, name, 0), "
                  "IL2CPP_TYPE_I4)")
        self.assertIn(needle, self.src)
        mutant = self.src.replace(needle, "hideout_cached_method(o->klass, name, 0)")
        findings = analyse(mutant)
        self.assertTrue(any(t == "int" and d == "unguarded" for _, t, d in findings), findings)

    def test_comment_beside_an_unwrapped_gate_does_not_save_it(self) -> None:
        needle = (f"{GENERAL_GUARD}(\n            hideout_cached_method(o->klass, name, 0), "
                  "IL2CPP_TYPE_I4)")
        # Unwrap, then spell the guard and the enum in a comment beside it. strip_code blanks
        # the comment, so the lookup must still be reported unguarded.
        mutant = self.src.replace(
            needle,
            "hideout_cached_method(o->klass, name, 0) "
            f"/* {GENERAL_GUARD}(..., IL2CPP_TYPE_I4) */")
        findings = analyse(mutant)
        self.assertTrue(any(t == "int" and d == "unguarded" for _, t, d in findings), findings)

    def test_unwrapped_string_gate_is_reported(self) -> None:
        needle = (f"{STRING_GUARD}(\n        hideout_cached_method(boxed->klass, "
                  '"get_Name", 0))')
        self.assertIn(needle, self.src)
        mutant = self.src.replace(needle, 'hideout_cached_method(boxed->klass, "get_Name", 0)')
        findings = analyse(mutant)
        self.assertTrue(any(t == "string" and d == "unguarded" for _, t, d in findings), findings)

    def test_renaming_the_guarded_variable_breaks_the_tie(self) -> None:
        # The int cast reads get_width->methodPointer; rename its declaration so the cast no
        # longer resolves to a guarded method.
        needle = "const MethodInfo* get_width = hideout_method_returns("
        self.assertIn(needle, self.src)
        mutant = self.src.replace(needle, "const MethodInfo* get_width_renamed = hideout_method_returns(")
        findings = analyse(mutant)
        self.assertTrue(any(v == "get_width" for v, _, _ in findings), findings)

    def test_weakened_general_predicate_is_reported(self) -> None:
        # Drop the return_type half of the null guard: a null return_type would deref again.
        mutant = self.src.replace(
            "if (!method || !method->methodPointer || !method->return_type) return nullptr;\n"
            "    return method->return_type->type == ret",
            "if (!method || !method->methodPointer) return nullptr;\n"
            "    return method->return_type->type == ret",
            1)
        self.assertNotEqual(mutant, self.src)
        self.assertFalse(guard_body_ok(mutant))

    def test_inverted_type_comparison_is_reported(self) -> None:
        mutant = self.src.replace("method->return_type->type == ret ?", "method->return_type->type != ret ?", 1)
        self.assertNotEqual(mutant, self.src)
        self.assertFalse(guard_body_ok(mutant))


if __name__ == "__main__":
    unittest.main()