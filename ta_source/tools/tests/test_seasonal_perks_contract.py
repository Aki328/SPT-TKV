"""The Seasonal Perks card's three load-bearing contracts.

WHY THIS FILE EXISTS. On 2026-11-09 a user reported that the checked seasonal
perks did nothing: energy and hydration drain were unchanged, and the stamina
and run-speed perks were not visible either. Two independent defects were
behind that, and both are *invisible* from the card, which went on painting
"applied locally" next to values it never wrote.

1. THE STAT ID IS ONE BYTE, AND THE DETOUR SAID `int`.
   `PerkRuntimeState.GetNumericValue` / `GetBoolValue` take an
   `EPerkRuntimeStatId`, which is byte-backed, and the generated signature says
   so:

       EFT_NumericPerkRuntimeValue_o* EFT_PerkRuntimeState__GetNumericValue (
           EFT_PerkRuntimeState_o* __this, uint8_t valueId, const MethodInfo* method);

   (ISIL-references/130148558/il2cpp-pdb/script.json). The game's own callers
   set only DL -- `ActiveHealthController.get_EnergyDrainMultiplier` is
   `mov dl,1`, and the getter itself reads `movzx ebx,dl`. Windows x64 leaves
   the upper 24 bits of EDX UNDEFINED for a sub-32-bit argument, so a detour
   declared `int id` compares a value the caller never set, `id >= 22` fires,
   and the override is skipped. Every checked perk was skipped that way, on
   every read, including the energy and hydration drains that are read
   per-frame.

   `TestStatIdAbi` compiles both spellings and runs the SAME poisoned input
   through each, so the negative control is the pre-fix signature itself: the
   byte parameter reads the id, and the `int` parameter -- the code that
   shipped -- rejects it.

2. THE OVERRIDE IS WRITTEN BEFORE THE GAME IS TOLD, OR NOT AT ALL.
   Several consumers do not read a statistic on every frame: `Physical`
   copies stats 7 and 21 into `Stamina.ConsumptionMultiplier`, dirties the
   capacity `Compute<float>` objects for stats 8-11, and re-caches the run-
   speed curve through `WeightRelatedValuesUpdated` -- all of it once, inside
   `OnPerksChanged`, which runs when `PerkManager.OnChanged` fires. A getter
   hook can never reach a copy that was taken before the checkbox was
   ticked. The card must therefore rebuild the aggregate from neutral values,
   WRITE the checked statistics, and THEN fire `OnChanged`. The order is the
   contract: writing before the rebuild loses the write, and notifying before
   writing leaves the consumers with the previous aggregate.

3. THE READOUT SHOWS THE ENTRY, NOT THE INTENT.
   The status lines used to print `forced_number(...)` -- what the checked set
   says a statistic SHOULD be -- and appended "applied locally" because a
   checkbox was on. A perk that never reached the entry still read as applied.
   A readout that cannot disagree with the code is not a readout.

The negative controls for (1) and (2)-(3) are different in kind, on purpose.
For the ABI the control is compiled and run. For the source contract
`test_each_contract_notices_the_pre_fix_spelling` mutates the shipped file back
to the pre-fix spelling, one rule at a time, and asserts the matching rule --
and only that rule -- goes red. A checker that can pass on the bug it was
written for is not a checker.
"""

from __future__ import annotations

import re
import subprocess
import tempfile
import unittest
from pathlib import Path

try:
    from tools.tests.test_playerless_frame import blank_comments, fn_body
    from tools.tests.test_zone_site_expansion import find_cl, find_vcvars64, msvc_env
except ImportError:  # pytest may put tools/tests on sys.path instead
    from test_playerless_frame import blank_comments, fn_body
    from test_zone_site_expansion import find_cl, find_vcvars64, msvc_env

ROOT = Path(__file__).resolve().parents[2]
MODULE = ROOT / "TarkovAddons" / "module" / "impl" / "SeasonalPerksModule.cpp"
ABI_TEST_TIMEOUT_S = 120


# ---------------------------------------------------------------------------
# The source contract: one rule per property, so a failure names the thing
# that broke instead of "the file changed".
# ---------------------------------------------------------------------------

def _params(text: str) -> list[str]:
    return [p.strip() for p in text.split(",")]


def _body(src: str, signature: str) -> str:
    """The function's text, or "" when it is not there.

    A missing function is a violated rule, not an error: the test's job is to
    say the contract is broken, and a traceback from a helper says the checker
    broke.
    """
    try:
        return fn_body(src, signature)
    except AssertionError:
        return ""


def _alias_is_byte(src: str) -> bool:
    """`get_value_t`'s stat-id parameter is a one-byte type."""
    match = re.search(
        r"using\s+get_value_t\s*=\s*[^;]*?\(\s*\*\s*\)\s*\(([^)]*)\)\s*;", src, re.S)
    if not match:
        return False
    params = _params(match.group(1))
    return len(params) == 3 and params[1] == "std::uint8_t"


def _hooks_are_byte(src: str) -> bool:
    """Both detours take the id as `std::uint8_t`."""
    for name in ("hook_numeric", "hook_bool"):
        match = re.search(rf"Il2CppObject\*\s+{name}\s*\(([^)]*)\)", src)
        if not match:
            return False
        params = _params(match.group(1))
        if len(params) != 3 or "std::uint8_t" not in params[1]:
            return False
    return True


def _getter_gate_checks_width(src: str) -> bool:
    """The stat-id gate accepts a byte-backed ENUM via its value__ field.

    An enum parameter's Il2CppType is IL2CPP_TYPE_VALUETYPE; the one-byte
    guarantee is the type of the enum's own `value__` field (IL2CPP_TYPE_U1).
    Two spellings are defects, and the rule rejects both:

    * Demanding IL2CPP_TYPE_U1 on the PARAMETER is never true for an enum and
      refused every install (2026-11-13).
    * Reading the width off the class's `actualSize` is never true either:
      this runtime's size-init stamps actualSize = 0x11 on every valuetype --
      a marker, not a width (measured 2026-11-18 on build 1.3.0.2.48779,
      GameAssembly.dll 0x5D4110; the enum logged actualSize=17, size_inited=1,
      and both the startup and the hideout-open install attempts refused).
    """
    gate = _body(src, "bool valid_getter(")
    helper = _body(src, "bool stat_id_is_byte(")
    return (
        "stat_id_is_byte(" in gate
        and "IL2CPP_TYPE_VALUETYPE" in helper
        and '"value__"' in helper
        and "underlying->type->type == IL2CPP_TYPE_U1" in helper
        and "actualSize" not in helper
        and not re.search(r"(?<!underlying->)type->type\s*==\s*IL2CPP_TYPE_U1", helper)
    )


def _refresh_order(src: str) -> bool:
    """refresh() = rebuild from neutral, then write, then notify."""
    body = _body(src, "void refresh(")
    try:
        rebuilt = body.index("rebuild(")
        written = body.index("apply_all(")
        notified = body.index("notify(")
    except ValueError:
        return False
    return rebuilt < written < notified


def _refresh_is_reached_on_both_paths(src: str) -> bool:
    """The first-acquisition path AND the toggled-set path refresh."""
    body = _body(src, "void SeasonalPerksModule::gameworld_update(")
    return body.count("refresh(") >= 2


def _notification_is_the_games(src: str) -> bool:
    """notify() reads PerkManager's OnChanged and invokes the delegate."""
    body = _body(src, "void notify(")
    if "on_changed_field" not in body:
        return False
    return '"Invoke"' in body or "Il2CppDelegate" in body


def _readout_reports_the_entry(src: str) -> bool:
    """capture() displays the entry's Value, not the checked set's intent.

    `forced_number` is still used inside capture -- to decide whether the
    actual value IS the checked set's target -- so the rule is about what is
    stored for display: both element shapes must carry `actual`.
    """
    body = _body(src, "void SeasonalPerksModule::capture(")
    return "row.value = actual;" in body and "row.bool_value = actual;" in body


def _debug_readout_is_guarded_and_edge_only(src: str) -> bool:
    """The debug readout builds nothing with DEBUG off, and never per frame.

    Three properties, one rule: the debug_enabled() guard precedes any string
    building (the logger's plain overload takes an already-built string, so a
    guard inside it would be too late); the per-stat verdict is the snapshot's
    `applied` flag, not the checked set's intent; and gameworld_update reaches
    it exactly twice -- the state-acquisition edge and the checked-set-change
    edge -- because the steady-state path runs every frame.
    """
    body = _body(src, "void SeasonalPerksModule::debug_readout(")
    guard = body.find("logger::debug_enabled()")
    build = body.find("std::string")
    if guard < 0 or build < 0 or guard > build:
        return False
    if "row.applied" not in body:
        return False
    update = _body(src, "void SeasonalPerksModule::gameworld_update(")
    return update.count("debug_readout(") == 2


RULES = {
    "alias is a byte": _alias_is_byte,
    "hooks are bytes": _hooks_are_byte,
    "getter gate checks width": _getter_gate_checks_width,
    "refresh order": _refresh_order,
    "refresh on both paths": _refresh_is_reached_on_both_paths,
    "notification is the game's": _notification_is_the_games,
    "readout reports the entry": _readout_reports_the_entry,
    "debug readout guarded and edge-only": _debug_readout_is_guarded_and_edge_only,
}


def violations(source: str) -> list[str]:
    src = blank_comments(source)
    return sorted(name for name, rule in RULES.items() if not rule(src))


# The pre-fix spelling of each contract, applied to the shipped file. Keeping
# them here, next to the rules, is what makes the negative control a control:
# it reverts the exact defect, not an arbitrary mutation.
PRE_FIX_SPELLINGS = {
    "alias is a byte": ("std::uint8_t, const MethodInfo*", "int, const MethodInfo*"),
    "hooks are bytes": ("const std::uint8_t id", "const int id"),
    "getter gate checks width": (
        "underlying->type->type == IL2CPP_TYPE_U1",
        "underlying->type->type == IL2CPP_TYPE_I4",
    ),
    "refresh order": ("notify(manager);", ""),
    "refresh on both paths": ("refresh(manager, state);", "", 1),
    "notification is the game's": ('"Invoke"', '"InvokeNot"'),
    "readout reports the entry": (
        "row.value = actual;",
        "row.value = forced_number(id, neutral);",
    ),
    "debug readout guarded and edge-only": (
        "if (!logger::debug_enabled())\n        return;\n",
        "",
    ),
}


class TestSeasonalPerksContract(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.source = MODULE.read_text(encoding="utf-8-sig")

    def test_the_shipped_module_satisfies_every_rule(self):
        self.assertEqual(violations(self.source), [])

    def test_the_rule_table_is_not_empty(self):
        """A rule table that matched nothing would pass the check vacuously."""
        self.assertEqual(len(RULES), 8)

    def test_each_contract_notices_the_pre_fix_spelling(self):
        """The negative control: revert one contract at a time, expect its rule.

        Each mutation is a string substitution that reproduces exactly the
        shipped defect named in that rule, so "the rule fired" means "the rule
        would have caught this bug". Only the mutated rule may fire: a rule
        that also goes red on an unrelated mutation would be matching the
        wrong text.
        """
        for rule, spelling in PRE_FIX_SPELLINGS.items():
            old, new = spelling[0], spelling[1]
            count = spelling[2] if len(spelling) > 2 else -1
            self.assertIn(old, self.source, f"the control's anchor is gone: {old!r}")
            mutated = self.source.replace(old, new, count)
            self.assertNotEqual(mutated, self.source, f"the control did not mutate: {rule}")
            found = violations(mutated)
            self.assertIn(
                rule, found,
                f"the pre-fix spelling of {rule!r} was not reported; the checker "
                f"reported {found}",
            )
            self.assertEqual(
                found, [rule],
                f"mutating {rule!r} also tripped {sorted(set(found) - {rule})}; "
                "that rule is matching more than its own contract",
            )


# ---------------------------------------------------------------------------
# The ABI, compiled and run.
# ---------------------------------------------------------------------------

ABI_PROBE = r"""
#include <cstdint>
#include <cstdio>

struct Il2CppObject;
struct MethodInfo;

// The two detour signatures. The first is the card's; the second is what it
// shipped with until 2026-11-09.
using byte_hook_t = Il2CppObject* (*)(Il2CppObject*, std::uint8_t, const MethodInfo*);
using int_hook_t  = Il2CppObject* (*)(Il2CppObject*, int, const MethodInfo*);

// The game's caller passes uint64_t-shaped bits with only DL defined, so the
// harness reaches both hooks through a wider pointer type.
using poisoned_caller_t = Il2CppObject* (*)(Il2CppObject*, std::uint64_t, const MethodInfo*);

static int byte_ok = 0, byte_rejected = 0;
static int int_ok = 0, int_rejected = 0;

// What each hook does with the id: anything that is not a real
// EPerkRuntimeStatId (0..21) is not this module's business.
static Il2CppObject* byte_hook(Il2CppObject*, std::uint8_t id, const MethodInfo*) {
    if (id >= 22) { ++byte_rejected; return nullptr; }
    ++byte_ok;
    return reinterpret_cast<Il2CppObject*>(1);
}

static Il2CppObject* int_hook(Il2CppObject*, int id, const MethodInfo*) {
    if (id < 0 || id >= 22) { ++int_rejected; return nullptr; }
    ++int_ok;
    return reinterpret_cast<Il2CppObject*>(1);
}

int main() {
    // EPerkRuntimeStatId.EnergyDrainMultiplier is 1. The caller sets DL; the
    // rest of RDX is a leftover, reproduced here as 0xDEADBEEF.
    const std::uint64_t dirty = 0xDEADBEEF01ull;
    reinterpret_cast<poisoned_caller_t>(byte_hook)(nullptr, dirty, nullptr);
    reinterpret_cast<poisoned_caller_t>(int_hook)(nullptr, dirty, nullptr);

    std::printf("byte ok=%d rejected=%d\n", byte_ok, byte_rejected);
    std::printf("int ok=%d rejected=%d\n", int_ok, int_rejected);
    return (byte_ok == 1 && byte_rejected == 0 && int_ok == 0 && int_rejected == 1) ? 0 : 1;
}
"""


# ---------------------------------------------------------------------------
# The width gate, compiled and run against facsimile metadata.
# ---------------------------------------------------------------------------

WIDTH_PROBE = r"""
#include <cstdint>
#include <cstdio>
#include <cstring>

// Facsimiles of the vendored metadata shapes, laid out as the mod reads them.
struct Il2CppType {
    void* data;
    unsigned attrs : 16;
    unsigned type : 8;
    unsigned num_mods : 5;
    unsigned byref : 1;
    unsigned pinned : 1;
    unsigned valuetype : 1;
};
struct FieldInfo { const char* name; const Il2CppType* type; };
struct Il2CppClass {
    const char* name;
    FieldInfo* fields;
    unsigned short field_count;
    unsigned char enumtype;
    unsigned actualSize;   // the sentinel the runtime stamps: 0x11, not a width
};

enum { IL2CPP_TYPE_U1 = 0x05, IL2CPP_TYPE_I4 = 0x08, IL2CPP_TYPE_VALUETYPE = 0x11 };

static Il2CppClass* stat_id_class = nullptr;

static FieldInfo* resolve_field(Il2CppClass* k, const char* name) {
    if (!k) return nullptr;
    for (int i = 0; i < k->field_count; ++i)
        if (k->fields[i].name && std::strcmp(k->fields[i].name, name) == 0)
            return &k->fields[i];
    return nullptr;
}

// The shipped predicate, spelled as SeasonalPerksModule.cpp spells it.
static bool stat_id_is_byte(const Il2CppType* type) {
    if (!type || type->byref || type->type != IL2CPP_TYPE_VALUETYPE) return false;
    if (!stat_id_class || !stat_id_class->enumtype) return false;
    const FieldInfo* underlying = resolve_field(stat_id_class, "value__");
    return underlying && underlying->type && !underlying->type->byref
        && underlying->type->type == IL2CPP_TYPE_U1;
}

int main() {
    Il2CppType byte_underlying{}, int_underlying{}, param{};
    byte_underlying.type = IL2CPP_TYPE_U1;
    int_underlying.type = IL2CPP_TYPE_I4;
    param.type = IL2CPP_TYPE_VALUETYPE;   // an enum parameter is NEVER U1

    FieldInfo byte_fields[] = {{"value__", &byte_underlying}};
    FieldInfo int_fields[] = {{"value__", &int_underlying}};
    Il2CppClass byte_enum{"EPerkRuntimeStatId", byte_fields, 1, 1, 0x11};
    Il2CppClass int_enum{"EPerkRuntimeStatId", int_fields, 1, 1, 0x11};

    stat_id_class = &byte_enum;
    const bool byte_ok = stat_id_is_byte(&param);
    stat_id_class = &int_enum;
    const bool int_ok = stat_id_is_byte(&param);

    std::printf("byte-backed accepted=%d int-backed accepted=%d\n", byte_ok, int_ok);
    return (byte_ok && !int_ok) ? 0 : 1;
}
"""


class TestStatIdAbi(unittest.TestCase):
    """The same call, both signatures. The int one is the negative control."""

    @classmethod
    def setUpClass(cls):
        vcvars = find_vcvars64()
        if not vcvars:
            raise unittest.SkipTest("MSVC compile-driver: vcvars64.bat not found")
        cls.env = msvc_env(vcvars)
        cls.cl = find_cl(cls.env)
        if not cls.cl:
            raise unittest.SkipTest("MSVC compile-driver: cl.exe not on PATH")

    def compile_and_run(self, source=ABI_PROBE):
        with tempfile.TemporaryDirectory() as tmp:
            cpp = Path(tmp) / "abi.cpp"
            cpp.write_text(source, encoding="utf-8")
            exe = Path(tmp) / "abi.exe"
            build = subprocess.run(
                [self.cl, "/nologo", "/EHsc", "/std:c++17", "/W3",
                 f"/Fe:{exe}", f"/Fo{Path(tmp) / 'abi.obj'}", str(cpp)],
                capture_output=True, text=True, cwd=tmp, timeout=ABI_TEST_TIMEOUT_S,
                env=self.env,
            )
            if build.returncode != 0 or not exe.exists():
                self.fail(f"ABI probe failed to compile:\n{build.stdout}\n{build.stderr}")
            run = subprocess.run([str(exe)], capture_output=True, text=True,
                                 timeout=ABI_TEST_TIMEOUT_S)
            return run

    def test_the_byte_signature_reads_the_id_the_int_one_rejects(self):
        run = self.compile_and_run()
        self.assertEqual(
            run.returncode, 0,
            "the ABI probe's expectations did not hold -- this is the 2026-11-09 "
            "defect, not a style point:\n" + run.stdout + run.stderr,
        )
        self.assertIn("byte ok=1 rejected=0", run.stdout)
        self.assertIn(
            "int ok=0 rejected=1", run.stdout,
            "the pre-fix signature did NOT reject the id, so the harness is not "
            "reproducing the caller's dirty upper bits and proves nothing",
        )

    def test_the_width_gate_accepts_the_byte_enum_and_rejects_the_widened_one(self):
        """The value__ oracle, both arms. The int-backed enum is the control.

        Both classes carry actualSize = 0x11 -- the sentinel this runtime
        stamps on every valuetype -- so a gate reading actualSize cannot tell
        the two apart, which is exactly how the shipped actualSize == 1 check
        refused every install on build 1.3.0.2.48779 (2026-11-18).
        """
        run = self.compile_and_run(WIDTH_PROBE)
        self.assertEqual(
            run.returncode, 0,
            "the width gate did not separate the byte-backed enum from the "
            "widened one:\n" + run.stdout + run.stderr,
        )
        self.assertIn("byte-backed accepted=1 int-backed accepted=0", run.stdout)


if __name__ == "__main__":
    unittest.main()
