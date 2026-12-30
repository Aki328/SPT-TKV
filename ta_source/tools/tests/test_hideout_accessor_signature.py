"""A method reached by NAME is only callable through the signature it is cast to.

WHY THIS FILE EXISTS. On 2026-11-07 (build 0x6AEEF35B) the game thread died with
an AV READ of 0x0:

    hk_tarkov_application_update -> ModuleManager::apply
      -> HideoutModule::application_update -> refresh_hideout_state
      -> refresh_recipes -> hideout_read_schemes
      -> hideout_scheme_requirement_label (hideout_reflection.h:1881)

The frame was `EFT.InventoryLogic.Item$$get_TemplateId` at GameAssembly+0x10D417C,
`movq (%rdx), %rdx` -- a read of a null `this`. The element in the array was an
`EFT.InventoryLogic.PistolGrip`, i.e. an Item, inside a `BaseHideoutScheme.requirements`
that is declared `Requirement[]`. `get_ItemName` does not exist on an Item, so the
fallback asked for `get_TemplateId`; `hideout_cached_method` walks parents, and the
Item DOES have a member by that name -- but it returns `MongoID`, a 24-byte struct by
value, not a string. The call site cast it to `Il2CppString* (*)(Il2CppObject*)`, which
puts the hidden result buffer in RCX and moves `this` to RDX; the real `this` was never
written, so RDX was 0.

THE INVARIANT THIS FILE CHECKS. In `hideout_scheme_requirement_label` every element must
first BE the type the array declares -- `EFT.Hideout.Requirement`, the test `OfType<T>`
makes -- and every name-resolved accessor on it is passed through `hideout_string_getter()`,
which returns the method ONLY when its declared return type is `IL2CPP_TYPE_STRING`; and every
string-ABI call site casts a variable assigned from it. A name is not a type -- EFT has two
unrelated `get_TemplateId` members with different ABIs -- and neither is an inheritance
relation: `PistolGrip` really does inherit `Item.get_TemplateId`, so a check on the method's
declaring class would have passed. The identity gate asks about the OBJECT, the signature
guard asks about the ABI, and the crash needed both questions.

WHY IT IS A TEXT CHECK, AND HOW IT STAYS HONEST. The header cannot be compiled alone:
it includes the IL2CPP runtime, the crash probe and `eft_api`. So the SHIPPED source is
read with `strip_code()` (comments and string literals blanked, offsets preserved) and
every control runs against a MUTATED copy of that same source. A checker that can pass
on a comment is not a checker, and this repository has paid for that lesson: one
control here unwraps an accessor and then spells the guard in a comment beside it, and
the lookup must STILL be reported unguarded.

NEGATIVE CONTROLS, each breaking one thing and asserting the same predicate notices:

  1. `get_ItemName` unwrapped -> reported unguarded.
  2. `get_TemplateId` unwrapped -> reported unguarded.
  3. the guard's null test reduced to `if (!method)` -> a null methodPointer is
     callable again, which is the other half of the crash.
  4. the guard's type test weakened to `method->return_type ? method : nullptr` ->
     the guard no longer proves the ABI the call site assumes.
  5. the guard's `IL2CPP_TYPE_STRING` replaced with `IL2CPP_TYPE_OBJECT` -> same, and
     it shows the test is really reading the type, not the comment above it.
  6. a lookup unwrapped AND a comment naming both the guard and the lookup inserted
     beside it -> still reported, and the comment contributes no lookup of its own.
  7. the guard-assigned variable renamed so the string cast no longer resolves to a
     guarded method -> reported as a cast site with no guard.
  8. the identity gate deleted -> an element of any type is used again, which is the
     crash's own shape.
  9. the gate's class changed from `EFT.Hideout.Requirement` to `EFT.InventoryLogic.Item`
     -> the PistolGrip element would pass the gate.
 10. the gate moved below the first accessor lookup -> it runs after the call it is
     supposed to prevent.

SCOPE, deliberately. This covers `hideout_scheme_requirement_label`, the frame the
crash named. Other name-resolved accessors in the header (`get_Name` on a boxed Type,
`get_Error` on an IResult) are separate call sites with their own casts; widening the
checker would report them without fixing them. This is an audit of the fixed path, not
a survey of the file.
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

LABEL_FN = "hideout_scheme_requirement_label"
GUARD_FN = "hideout_string_getter"
IDENTITY_FN = "hideout_requirement_class"
DERIVES_FN = "hideout_class_derives_from"

# What the field declares: BaseHideoutScheme.requirements is `Requirement[]` (+0x48).
DECLARED_ELEMENT_TYPE = ("EFT.Hideout", "Requirement")

# The two accessors the requirement walk resolves by name. Order matters: the label
# prefers the requirement's own name and only falls back to the template id.
STRING_ACCESSORS = ("get_ItemName", "get_TemplateId")

# `if (requirement_class && !hideout_class_derives_from(requirement->klass, requirement_class))`
_REQUIREMENT_GATE = re.compile(
    r"if\s*\(\s*requirement_class\s*&&\s*!\s*" + DERIVES_FN + r"\s*\(\s*"
    r"requirement\s*->\s*klass\s*,\s*requirement_class\s*\)\s*\)"
)

_CLASS_RESOLVE = re.compile(
    r"\bresolve_class\s*\(\s*[^,]+,\s*\"([^\"]*)\"\s*,\s*\"([^\"]*)\"\s*\)"
)

# `hideout_cached_method(obj->klass, "get_X", ...)`. Matched on the RAW source because
# strip_code blanks string literals -- the accessor's name is a literal.
_NAME_RESOLVED = re.compile(
    r'\bhideout_cached_method\s*\(\s*[^,]*,\s*"([A-Za-z_]\w*)"'
)

# The string-ABI call site: il2utils::bind_method<Il2CppString* (*)(Il2CppObject*)>(var),
# or the legacy static_cast<...>(var->methodPointer).
_STRING_CAST_CALL = re.compile(
    r"(?:static_cast|bind_method)\s*<\s*Il2CppString\s*\*\s*\(\s*\*\s*\)\s*\(\s*Il2CppObject\s*\*\s*\)\s*>"
    r"\s*\(\s*([A-Za-z_]\w*)\s*(?:->\s*methodPointer\s*)?\)"
)

_GUARDED_DECL = re.compile(
    r"const\s+MethodInfo\s*\*\s*([A-Za-z_]\w*)\s*=\s*" + GUARD_FN + r"\s*\("
)

_GUARD_NULL_TEST = re.compile(
    r"if\s*\(\s*!method\s*\|\|\s*!method\s*->\s*methodPointer\s*\|\|\s*"
    r"!method\s*->\s*return_type\s*\)\s*return\s+nullptr\s*;"
)

_GUARD_STRING_TEST = re.compile(
    r"return\s+method\s*->\s*return_type\s*->\s*type\s*==\s*IL2CPP_TYPE_STRING\s*\?"
    r"\s*method\s*:\s*nullptr\s*;"
)


def body_slices(src: str, name: str = LABEL_FN) -> tuple[str, str]:
    """(raw body, stripped body) of `name`, as slices of the SAME offsets.

    The stripped body decides the boundaries -- a brace in a comment or a literal
    would answer for the wrong block -- and the raw slice at those offsets supplies
    the string literals, which strip_code blanks.
    """
    code = strip_code(src)
    code_body = function_body(code, name)
    if code_body is None:
        raise AssertionError(
            f"{name} is not defined in the header any more, so this audit checks "
            f"nothing. The crash this file guards was in that path; if it was "
            f"renamed, rename the constant with it.")
    start = code.find(code_body)
    if start < 0:  # defensive: find() on a body that came from this text
        raise AssertionError("the stripped body is not a slice of the stripped source")
    return src[start:start + len(code_body)], code_body


def guard_spans(code_body: str) -> list[tuple[int, int]]:
    """(start, end) of every `hideout_string_getter( ... )` call in a stripped body."""
    spans: list[tuple[int, int]] = []
    for m in re.finditer(r"\b" + GUARD_FN + r"\s*\(", code_body):
        open_idx = code_body.index("(", m.start())
        depth = 0
        for i in range(open_idx, len(code_body)):
            if code_body[i] == "(":
                depth += 1
            elif code_body[i] == ")":
                depth -= 1
                if depth == 0:
                    spans.append((m.start(), i + 1))
                    break
    return spans


def analyse(src: str) -> dict:
    """What the requirement walk does with name-resolved methods, as the audit sees it."""
    raw_body, code_body = body_slices(src)
    spans = guard_spans(code_body)

    lookups = []
    for m in _NAME_RESOLVED.finditer(raw_body):
        # A match inside a comment or literal survives in `raw_body` but is blanked in
        # `code_body`; requiring live code at that offset is what makes the checker
        # immune to a comment that spells the right thing.
        if not code_body.startswith("hideout_cached_method", m.start()):
            continue
        lookups.append((m.group(1), m.start()))

    guarded = [(n, p) for n, p in lookups if any(s <= p < e for s, e in spans)]
    unguarded = [(n, p) for n, p in lookups if not any(s <= p < e for s, e in spans)]

    guarded_vars = {m.group(1) for m in _GUARDED_DECL.finditer(code_body)}
    cast_vars = [m.group(1) for m in _STRING_CAST_CALL.finditer(code_body)]
    cast_without_guard = [v for v in cast_vars if v not in guarded_vars]

    # The identity gate: an element must be the declared type before any member of it is
    # resolved, so the gate has to precede the first lookup textually, not merely exist.
    gate = _REQUIREMENT_GATE.search(code_body)
    first_lookup = min((p for _, p in lookups), default=None)
    gate_before_accessors = (
        gate is not None and first_lookup is not None and gate.start() < first_lookup
    )

    identity_raw, _ = body_slices(src, IDENTITY_FN)
    class_targets = [tuple(m.groups()) for m in _CLASS_RESOLVE.finditer(identity_raw)]

    derives_body = function_body(strip_code(src), DERIVES_FN)
    derives_walks_parents = bool(
        derives_body and "->parent" in derives_body and "== base" in derives_body
    )

    return {
        "lookups": [n for n, _ in lookups],
        "guarded": [n for n, _ in guarded],
        "unguarded": [n for n, _ in unguarded],
        "cast_vars": cast_vars,
        "cast_without_guard": cast_without_guard,
        "identity_gate": gate is not None,
        "gate_before_accessors": gate_before_accessors,
        "class_targets": class_targets,
        "derives_walks_parents": derives_walks_parents,
        "warns": [key for key in ("req_class_unresolved", "req_foreign")
                  if '"' + key + '"' in raw_body],
    }


def guard_analysis(src: str) -> dict:
    """Whether the guard itself tests what its call sites assume."""
    body = function_body(strip_code(src), GUARD_FN)
    if body is None:
        return {"present": False, "null_test": False, "string_test": False}
    return {
        "present": True,
        "null_test": bool(_GUARD_NULL_TEST.search(body)),
        "string_test": bool(_GUARD_STRING_TEST.search(body)),
    }


def unwrap_accessor(src: str, accessor: str) -> str:
    """The guard removed from one lookup. Fails loudly if the source shape moved."""
    pattern = re.compile(
        GUARD_FN + r"\s*\(\s*(hideout_cached_method\([^;]*?"
        + re.escape('"' + accessor + '"') + r"[^;]*?\))\s*\)"
    )
    broken, count = pattern.subn(r"\1", src, count=1)
    if count != 1:
        raise AssertionError(
            f"the control could not unwrap {accessor}: the lookup is not written as "
            f"{GUARD_FN}(hideout_cached_method(..., \"{accessor}\", ...)). Update the "
            f"control before trusting a green run.")
    return broken


def gate_span(src: str) -> tuple[int, int]:
    """Absolute (start, end) of the identity-gate if-block, block included."""
    raw_body, code_body = body_slices(src)
    base = src.find(raw_body)
    m = _REQUIREMENT_GATE.search(code_body)
    if m is None:
        raise AssertionError(
            "the identity gate is not written as `if (requirement_class && "
            f"!{DERIVES_FN}(requirement->klass, requirement_class))`; update this "
            "control before trusting a green run.")
    brace = code_body.index("{", m.end())
    depth = 0
    close = None
    for i in range(brace, len(code_body)):
        if code_body[i] == "{":
            depth += 1
        elif code_body[i] == "}":
            depth -= 1
            if depth == 0:
                close = i
                break
    if close is None:
        raise AssertionError("the identity gate's block is unbalanced")
    return base + m.start(), base + close + 1


class HideoutAccessorSignatureTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.shipped = HEADER.read_text(encoding="utf-8-sig")

    def _assert_guarded(self, result, label):
        self.assertEqual(
            result["unguarded"], [],
            f"[{label}] these name-resolved accessors reach a managed call without a "
            f"return-type guard: {result['unguarded']}. A same-named member on another "
            f"type can be invoked through the wrong ABI -- that is the null-this AV "
            f"this file exists for.")
        self.assertEqual(
            result["cast_without_guard"], [],
            f"[{label}] these string-ABI call sites cast a method pointer that did not "
            f"come from {GUARD_FN}: {result['cast_without_guard']}.")

    # -- the shipped behaviour -------------------------------------------------

    def test_every_name_resolved_accessor_passes_the_signature_guard(self):
        result = analyse(self.shipped)
        self.assertEqual(
            result["lookups"], list(STRING_ACCESSORS),
            "the requirement walk resolves a different set of accessors than this "
            "audit knows about; add the new one to STRING_ACCESSORS or guard it.")
        self.assertEqual(
            result["guarded"], list(STRING_ACCESSORS),
            "an accessor lookup is not inside a hideout_string_getter() call.")
        self._assert_guarded(result, "shipped")

    def test_every_string_abi_call_site_uses_a_guarded_method(self):
        result = analyse(self.shipped)
        self.assertEqual(
            len(result["cast_vars"]), 2,
            f"expected the two string-ABI invocations the label makes (name, then "
            f"template id); found {result['cast_vars']}. A third would need the same "
            f"guard, and a missing one means the walk changed shape.")
        self._assert_guarded(result, "shipped")

    def test_the_guard_tests_the_declared_return_type(self):
        guard = guard_analysis(self.shipped)
        self.assertTrue(guard["present"],
                        f"{GUARD_FN} no longer exists, so nothing proves the ABI the "
                        f"call sites cast to.")
        self.assertTrue(
            guard["null_test"],
            f"{GUARD_FN} does not reject a null method, a null methodPointer, or a "
            f"null return_type before it is used. A method that resolved by name but "
            f"has no entry point is a call through 0.")
        self.assertTrue(
            guard["string_test"],
            f"{GUARD_FN} does not require return_type->type == IL2CPP_TYPE_STRING. "
            f"That comparison is the whole fix: Item.get_TemplateId returns MongoID by "
            f"value, and calling it through the string cast is what faulted on 0x0.")

    def test_the_guard_is_defined_before_its_callers(self):
        code = strip_code(self.shipped)
        guard_at = code.find("inline const MethodInfo* " + GUARD_FN)
        caller_at = code.find(LABEL_FN)
        self.assertNotEqual(guard_at, -1, f"{GUARD_FN} is not defined inline.")
        self.assertLess(
            guard_at, caller_at,
            f"{GUARD_FN} is defined after {LABEL_FN}; a header-inline helper has to be "
            f"declared before the function that calls it.")

    def test_an_element_must_be_the_declared_type_before_its_members_are_used(self):
        """The identity half: `PistolGrip` is not a Requirement, whatever it inherits.

        The signature guard alone still resolves `get_ItemName` / `get_TemplateId` on an
        item and only the return type stops the call. The array's declared element type
        is the authority on what may be in it, and it must be consulted FIRST.
        """
        result = analyse(self.shipped)
        self.assertTrue(
            result["identity_gate"],
            "the requirement walk resolves members on an element without first checking "
            "that the element is an EFT.Hideout.Requirement. On 2026-11-07 that element "
            "was a PistolGrip.")
        self.assertTrue(
            result["gate_before_accessors"],
            "the identity gate runs at or after the first accessor lookup, so a foreign "
            "element's members are reached before the check that would reject it.")
        self.assertEqual(
            result["class_targets"], [DECLARED_ELEMENT_TYPE],
            f"the gate resolves {result['class_targets']} instead of "
            f"{DECLARED_ELEMENT_TYPE}. The field is `Requirement[]`; gating on a "
            f"different type is either stricter than the data or, for Item, no check at "
            f"all on the class that crashed.")
        self.assertTrue(
            result["derives_walks_parents"],
            f"{DERIVES_FN} does not walk ->parent, so it cannot answer whether the "
            f"element's class derives from the declared type.")
        self.assertEqual(
            result["warns"], ["req_class_unresolved", "req_foreign"],
            "the gate's degraded and rejected cases are not both logged. A check that "
            "silently stops working (the type does not resolve) or silently drops "
            "elements (the array holds foreign types) is how the 2026-11-07 array went "
            "unnoticed.")
        code = strip_code(self.shipped)
        identity_at = code.find("inline const Il2CppClass* " + IDENTITY_FN)
        self.assertNotEqual(identity_at, -1, f"{IDENTITY_FN} is not defined inline.")
        self.assertLess(identity_at, code.find(LABEL_FN),
                        f"{IDENTITY_FN} is defined after its caller.")

    # -- the negative controls -------------------------------------------------

    def test_control_1_unwrapping_get_item_name_is_caught(self):
        broken = unwrap_accessor(self.shipped, "get_ItemName")
        self.assertNotEqual(broken, self.shipped,
                            "the control did not change the header.")
        result = analyse(broken)
        self.assertEqual(
            result["unguarded"], ["get_ItemName"],
            "the control removed the guard from get_ItemName and the checker did not "
            "notice, so the positive test proves nothing.")
        self.assertEqual(result["cast_without_guard"], ["get_name"],
                         "the cast-site check did not notice the unguarded variable.")

    def test_control_2_unwrapping_get_template_id_is_caught(self):
        """The crash's own accessor. This is the exact fallback that faulted."""
        broken = unwrap_accessor(self.shipped, "get_TemplateId")
        self.assertNotEqual(broken, self.shipped,
                            "the control did not change the header.")
        result = analyse(broken)
        self.assertEqual(
            result["unguarded"], ["get_TemplateId"],
            "THE CRASH REPRODUCED AND NOT CAUGHT: get_TemplateId reaches the string "
            "cast without its return type being checked, which is how a MongoID "
            "accessor became a null-this call on 2026-11-07.")
        self.assertEqual(result["cast_without_guard"], ["get_tpl"],
                         "the cast-site check did not notice the unguarded variable.")

    def test_control_3_a_weakened_null_test_is_caught(self):
        broken = self.shipped.replace(
            "if (!method || !method->methodPointer || !method->return_type) return nullptr;",
            "if (!method) return nullptr;")
        self.assertNotEqual(broken, self.shipped,
                            "the control did not change the guard.")
        guard = guard_analysis(broken)
        self.assertFalse(
            guard["null_test"],
            "the guard was reduced to a null-method check and still read as complete: "
            "a resolved method with a null methodPointer would be called through 0.")

    def test_control_4_a_weakened_type_test_is_caught(self):
        broken = self.shipped.replace(
            "return method->return_type->type == IL2CPP_TYPE_STRING ? method : nullptr;",
            "return method->return_type ? method : nullptr;")
        self.assertNotEqual(broken, self.shipped,
                            "the control did not change the guard.")
        self.assertFalse(
            guard_analysis(broken)["string_test"],
            "the guard accepts any return type and still read as checking for a "
            "string: struct-returning accessors would pass it.")

    def test_control_5_the_wrong_type_constant_is_caught(self):
        broken = self.shipped.replace("IL2CPP_TYPE_STRING", "IL2CPP_TYPE_OBJECT")
        self.assertNotEqual(broken, self.shipped,
                            "the control did not change the guard.")
        self.assertFalse(
            guard_analysis(broken)["string_test"],
            "the guard's comparison was changed to a different type and still read as "
            "the string test, so the test is not reading the comparison.")

    def test_control_6_a_comment_is_not_a_guard(self):
        """Unwrap one accessor and spell the guard around it in a comment.

        A checker that can pass on a comment is not a checker; and a comment must not
        contribute a lookup of its own either.
        """
        broken = unwrap_accessor(self.shipped, "get_ItemName")
        marker = "std::string name;"
        at = broken.index(marker) + len(marker)
        broken = (broken[:at]
                  + '\n        // hideout_string_getter('
                    'hideout_cached_method(klass, "get_ItemName", 0))'
                  + broken[at:])
        result = analyse(broken)
        self.assertEqual(
            result["unguarded"], ["get_ItemName"],
            "a comment spelling hideout_string_getter(...) satisfied the checker: it "
            "is passing on text that does not run.")
        self.assertEqual(
            result["lookups"], list(STRING_ACCESSORS),
            "the lookup written in a comment was counted as a real one, so the "
            "checker is reading comments.")

    def test_control_7_a_cast_of_an_unguarded_variable_is_caught(self):
        """The lookup stays wrapped, but the variable the cast uses does not.

        A refactor can pass the guard's result to one name and cast another. The
        variable-level check is what notices that the invocation is not the guarded
        method."""
        broken = self.shipped.replace(
            "const MethodInfo* get_tpl = hideout_string_getter(",
            "const MethodInfo* guarded_tpl = hideout_string_getter(", 1)
        self.assertNotEqual(broken, self.shipped,
                            "the control did not change the header.")
        result = analyse(broken)
        self.assertEqual(
            result["unguarded"], [],
            "the lookups are still wrapped; this control is not about them.")
        self.assertEqual(
            result["cast_without_guard"], ["get_tpl"],
            "the string cast of get_tpl was no longer resolvable to a guarded method "
            "and the checker accepted it: the guard was applied to a different "
            "variable than the one that is called.")

    def test_control_8_deleting_the_identity_gate_is_caught(self):
        """The crash's own shape: an element of any type gets its members resolved."""
        start, end = gate_span(self.shipped)
        broken = self.shipped[:start] + self.shipped[end:]
        self.assertNotEqual(broken, self.shipped,
                            "the control did not change the header.")
        result = analyse(broken)
        self.assertFalse(
            result["identity_gate"],
            "the identity gate was deleted and the checker still read as gated.")
        self.assertEqual(
            result["unguarded"], [],
            "the controls are conflated: this one only removes the identity gate.")

    def test_control_9_gating_on_the_wrong_class_is_caught(self):
        """`EFT.InventoryLogic.Item` would admit the PistolGrip that faulted."""
        broken = self.shipped.replace(
            '"EFT.Hideout", "Requirement"', '"EFT.InventoryLogic", "Item"', 1)
        self.assertNotEqual(broken, self.shipped,
                            "the control did not change the resolved class.")
        result = analyse(broken)
        self.assertEqual(
            result["class_targets"], [("EFT.InventoryLogic", "Item")],
            "the checker did not read the class the gate actually resolves.")
        self.assertNotEqual(
            result["class_targets"], [DECLARED_ELEMENT_TYPE],
            "changing the resolved class from Requirement to Item still satisfied the "
            "declared-type assertion, so the assertion is not reading the arguments.")

    def test_control_10_a_gate_after_the_first_call_is_caught(self):
        """Ordering is the whole point: a gate after the invocation prevents nothing."""
        start, end = gate_span(self.shipped)
        block = self.shipped[start:end]
        broken = self.shipped[:start] + self.shipped[end:]
        anchor = "if (name.empty())"
        at = broken.index(anchor)
        broken = broken[:at] + block + "\n        " + broken[at:]
        result = analyse(broken)
        self.assertTrue(result["identity_gate"],
                        "the control moved the gate instead of removing it.")
        self.assertFalse(
            result["gate_before_accessors"],
            "the gate was moved below the first accessor lookup and still read as "
            "running first, so the ordering check is vacuous.")


if __name__ == "__main__":
    unittest.main()
