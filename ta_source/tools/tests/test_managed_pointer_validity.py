"""A non-null managed pointer is not a managed pointer.

Why this file exists. On 2026-10-18 at 19:17, pid 15076, TarkovAddons.dll+0x22004A
took an ACCESS_VIOLATION reading 0xFFFFFFFFFFFFFFFF, in hideout_poll_task+0x4A. The
disassembly is the whole diagnosis:

    0000000180220035: test  rcx,rcx
    0000000180220038: je    ...
    000000018022003E: mov   rcx,qword ptr [rcx]      ; rcx = obj->klass
    0000000180220041: test  rcx,rcx
    0000000180220044: je    ...
    000000018022004A: cmp   qword ptr [rcx+10h],r15  ; FAULT: klass->name

so obj->klass was 0xFFFFFFFFFFFFFFEF, `klass + 0x10` was the faulting address, and
every null test on the way there had passed -- because a GC poison fill is not zero.
The three non-null tests in the old is_il2cpp_object_likely_valid asserted that the
pointers were not zero, which a freed object satisfies every time.

That is the same failure docs/AGENTS_TODO.md already records twice -- a managed call on a
freed collider at the 17:54 crash, and the walk that followed it -- except those had
NO guard at all. This one had a guard that looked like one, at 107 call sites, which
is why fixing the one call site that happened to crash would have been the wrong
move.

WHAT THE NEGATIVE CONTROL HERE IS, and it is the strongest one available here: the
pre-fix body is compiled and run against the SAME input, under SEH, and it FAULTS.
That is the point -- a test asserting "the old code returns true" would have to fake
the read it performs, and faking the read is exactly what a crash cannot do. So the
control demonstrates the fault instead of asserting a return value, and the pair
(shipped rejects cleanly, pre-fix faults) is what says the guard is load-bearing.

    tools/tests/test_zone_site_expansion.py is where the MSVC discovery helpers come
    from.
"""

import re
import subprocess
import tempfile
import unittest
from pathlib import Path

try:
    from tools.tests.test_zone_site_expansion import msvc_env, find_vcvars64, find_cl
except ImportError:  # pytest may put tools/tests on sys.path instead
    from test_zone_site_expansion import msvc_env, find_vcvars64, find_cl

ROOT = Path(__file__).resolve().parents[2]
EFT_API = ROOT / "TarkovAddons" / "module" / "eft_api.h"
HIDEOUT = ROOT / "TarkovAddons" / "module" / "hideout_reflection.h"
IL2UTILS = ROOT / "TarkovAddons" / "il2cpp" / "il2utils.h"
TIMEOUT_S = 60

# The exact value from the 19:17 crash: obj->klass == 0xFFFFFFFFFFFFFFEF, so the read
# of klass->name lands at 0xFFFFFFFFFFFFFFFF.
CRASH_KLASS = 0xFFFFFFFFFFFFFFEF

_BLOCK = re.compile(r"/\*.*?\*/", re.S)
_LINE = re.compile(r"//[^\n]*")


def strip_comments(src):
    """Source with both comment forms removed."""
    return _LINE.sub("", _BLOCK.sub("", src))


def extract_fn(src, signature):
    start = src.find(signature)
    if start < 0:
        raise AssertionError(f"{signature!r} not found")
    open_at = src.find("{", start)
    depth, i, n = 0, open_at, len(src)
    while i < n:
        if src[i] == "{":
            depth += 1
        elif src[i] == "}":
            depth -= 1
            if depth == 0:
                return src[start:i + 1]
        i += 1
    raise AssertionError(f"unbalanced braces after {signature!r}")


VALIDITY_SRC = r"""
#include <cstdio>
#include <cstdint>
#include <windows.h>          // EXCEPTION_EXECUTE_HANDLER, for the SEH control

struct Il2CppClass { const char* name; };
struct Il2CppObject { Il2CppClass* klass; };

// The value from the 19:17 crash. Kept as a C++ constant rather than a Python one
// spliced in, so the number in the harness and the number in the test are one.
static const uintptr_t CRASH_KLASS_VALUE = 0xFFFFFFFFFFFFFFEFull;

static Il2CppClass g_klass{ "System.Threading.Tasks.Task`1" };
static Il2CppObject g_obj{};

// The implementation lives in il2utils now -- it needs no IL2CPP types and every
// module that walks managed memory needs it -- and eft_api's copy is a thin alias
// for it. The harness mirrors that shape, because a harness that mirrors a
// DIFFERENT shape is a harness testing something else.
namespace il2utils {
__PLAUSIBLE__
}
using il2utils::is_plausible_managed_pointer;

__LIKELY__

// The pre-fix body, verbatim, which is what shipped until 2026-10-18. Run under SEH
// below, because on the crash's input it does not return -- it reads klass->name at
// 0xFFFFFFFFFFFFFFFF and faults. That is the demonstration.
static bool old_likely_valid(Il2CppObject* obj) {
    return obj && obj->klass && obj->klass->name;
}

static int guarded(bool (*fn)(Il2CppObject*), Il2CppObject* o) {
    int r = -1;
    __try {
        r = fn(o) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        r = 2;                      // faulted
    }
    return r;
}

int main() {
    // 1. Null object.
    std::printf("s1_null      : %d\n", guarded(is_il2cpp_object_likely_valid, nullptr));

    // 2. THE CRASH: obj is mapped, obj->klass is the poison value.
    g_obj.klass = reinterpret_cast<Il2CppClass*>(CRASH_KLASS_VALUE);
    std::printf("s2_poisoned  : %d\n",
                guarded(is_il2cpp_object_likely_valid, &g_obj));
    std::printf("s2_prefixfault: %d\n", guarded(old_likely_valid, &g_obj));

    // 3. Null klass, which the old one-liner already caught.
    g_obj.klass = nullptr;
    std::printf("s3_nullklass : %d\n",
                guarded(is_il2cpp_object_likely_valid, &g_obj));

    // 4. A real object must still be accepted, or the guard is useless.
    g_obj.klass = &g_klass;
    std::printf("s4_real      : %d\n",
                guarded(is_il2cpp_object_likely_valid, &g_obj));

    // 5. The object pointer itself is garbage.
    std::printf("s5_badobj    : %d\n",
                guarded(is_il2cpp_object_likely_valid,
                        reinterpret_cast<Il2CppObject*>(~uintptr_t(0))));

    // 6. plausibility on its own, since any future caller uses it directly.
    std::printf("s6_poisoned_p: %d\n",
                is_plausible_managed_pointer(reinterpret_cast<void*>(CRASH_KLASS_VALUE)) ? 1 : 0);
    std::printf("s6_top_p     : %d\n",
                is_plausible_managed_pointer(reinterpret_cast<void*>(~uintptr_t(0))) ? 1 : 0);
    std::printf("s6_null_p    : %d\n",
                is_plausible_managed_pointer(nullptr) ? 1 : 0);
    std::printf("s6_real_p    : %d\n",
                is_plausible_managed_pointer(&g_obj) ? 1 : 0);
    return 0;
}
"""


def build_validity(plausible, likely, label):
    src = (VALIDITY_SRC.replace("__PLAUSIBLE__", plausible)
                       .replace("__LIKELY__", likely))
    with tempfile.TemporaryDirectory() as tmp:
        cpp = Path(tmp) / "valid.cpp"
        cpp.write_text(src, encoding="utf-8")
        exe = Path(tmp) / "valid.exe"
        vcvars = find_vcvars64()
        build = subprocess.run(
            [find_cl(msvc_env(vcvars)), "/nologo", "/EHsc", "/std:c++17", "/W3",
             f"/Fe:{exe}", f"/Fo{Path(tmp) / 'valid.obj'}", str(cpp)],
            capture_output=True, text=True, cwd=tmp, timeout=180, env=msvc_env(vcvars),
        )
        if build.returncode != 0 or not exe.exists():
            raise AssertionError(
                f"[{label}] validity harness did not build:\n{build.stdout}\n{build.stderr}")
        run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=TIMEOUT_S)
        return run.stdout, run.returncode


def parse(out):
    vals = {}
    for line in out.splitlines():
        if ":" in line:
            k, v = line.split(":", 1)
            vals[k.strip()] = v.strip()
    return vals


class TestManagedPointerValidity(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        raw = EFT_API.read_text(encoding="utf-8-sig")
        cls.src = strip_comments(raw)
        cls.plausible = extract_fn(cls.src, "inline bool is_plausible_managed_pointer(")
        cls.likely = extract_fn(cls.src, "inline bool is_il2cpp_object_likely_valid(")
        cls.hideout = strip_comments(HIDEOUT.read_text(encoding="utf-8-sig"))
        # The IMPLEMENTATION moved to il2utils on 2026-10-19, because it needs no
        # IL2CPP types and every module that walks managed memory needs it. What is
        # under test is the implementation, wherever it lives; what eft_api keeps is
        # an alias, and that is asserted separately below.
        cls.il2utils = strip_comments(IL2UTILS.read_text(encoding="utf-8-sig"))
        cls.plausible_impl = extract_fn(
            cls.il2utils, "inline bool is_plausible_managed_pointer(")

    def test_eft_api_delegates_to_the_il2utils_implementation(self):
        """One implementation, one set of numbers.

        Two copies of the bound would be two answers to "what is user space", and
        the second one would be the one nobody updated.
        """
        self.assertRegex(
            self.plausible, r"il2utils::is_plausible_managed_pointer",
            "eft_api's copy of the plausibility test is no longer a delegation, so "
            "there are two implementations of the bound")
        self.assertRegex(
            self.plausible_impl, r"0x00007FFFFFFFFFFF",
            "the il2utils implementation no longer carries the user/kernel bound, "
            "so the two copies could disagree about what user space is")

    def test_the_poisons_are_rejected_and_a_real_object_is_not(self):
        out, code = build_validity(self.plausible_impl, self.likely, "shipped")
        v = parse(out)
        for line in out.splitlines():
            print("   ", line)
        self.assertEqual(code, 0, f"the harness did not run:\n{out}")
        for key, why in (
            ("s1_null", "a null object"),
            ("s2_poisoned", "the crash's poisoned klass, 0xFFFFFFFFFFFFFFEF"),
            ("s3_nullklass", "a null klass"),
            ("s5_badobj", "an object pointer of ~0"),
        ):
            self.assertEqual(
                v[key], "0",
                f"is_il2cpp_object_likely_valid accepted {why}, so a freed object "
                f"still reaches a dereference:\n{out}")
        self.assertEqual(
            v["s4_real"], "1",
            "is_il2cpp_object_likely_valid rejected a real object with a real class "
            f"and a name. A guard that rejects valid input is worse than none:\n{out}")

    def test_plausibility_is_true_for_user_space_and_false_otherwise(self):
        out, _ = build_validity(self.plausible_impl, self.likely, "shipped")
        v = parse(out)
        for line in out.splitlines():
            print("   ", line)
        self.assertEqual(v["s6_poisoned_p"], "0", f"0x{CRASH_KLASS:X} accepted:\n{out}")
        self.assertEqual(v["s6_top_p"], "0", "~0 accepted:\n{out}")
        self.assertEqual(v["s6_null_p"], "0", "nullptr accepted:\n{out}")
        self.assertEqual(v["s6_real_p"], "1", f"a real address was rejected:\n{out}")

    def test_negative_control_the_pre_fix_body_faults_on_the_crashes_input(self):
        """The old body does not return true. It faults, and that is the control.

        A test asserting `old_likely_valid(...) == true` could not be written without
        faking the read it performs, and faking the read is the one thing a crash
        cannot do. So the control runs the real pre-fix body under SEH on the real
        crash input and requires it to fault. If it ever stops faulting, the input no
        longer describes the bug and every other case here is measuring the wrong
        thing.
        """
        out, _ = build_validity(self.plausible_impl, self.likely, "shipped")
        v = parse(out)
        for line in out.splitlines():
            print("   ", line)
        self.assertEqual(
            v["s2_prefixfault"], "2",
            "the pre-fix body did NOT fault on the crash's input, so this suite is "
            f"not exercising the bug it exists for. Re-derive CRASH_KLASS from the "
            f"log and the disassembly:\n{out}")
        self.assertEqual(
            v["s2_poisoned"], "0",
            "the shipped guard faulted on the crash's input, so it is not "
            f"preventing the read:\n{out}")

    def test_klass_is_tested_before_it_is_used_as_a_base(self):
        """The one-liner read obj->klass twice and used the value as an address.

        So the shape guard is not only "is there a range check" but "is the loaded
        value checked before anything dereferences through it" -- which is the
        difference between rejecting the poison and faulting on it.
        """
        self.assertNotRegex(
            self.likely, r"obj->klass->name",
            "is_il2cpp_object_likely_valid still dereferences through obj->klass "
            "inline, so a poisoned klass faults before any check can see it")
        self.assertRegex(
            self.likely, r"is_plausible_managed_pointer\(klass\)",
            "the loaded klass is not tested for plausibility, so a poisoned value "
            "is used as a base address")
        self.assertNotIn(
            "return obj && obj->klass", self.likely,
            "the pre-fix one-liner is back; three non-null tests are not a validity "
            "check and a freed object passes all three")


class TestHideoutPollUsesTheStrongGuard(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.hideout = strip_comments(HIDEOUT.read_text(encoding="utf-8-sig"))
        cls.body = extract_fn(cls.hideout, "inline hideout_task_state hideout_poll_task(")

    def test_both_object_dereferences_use_the_strict_guard(self):
        """`task` is a raw managed pointer held across 10 s ticks, unrooted.

        It is the pointer the 19:17 crash was on. The result object comes out of a
        managed call ON that task, so it inherits the same exposure and gets the same
        guard.
        """
        self.assertEqual(
            len(re.findall(r"is_il2cpp_object_strict\(", self.body)), 2,
            "hideout_poll_task must gate BOTH the task and the result with "
            f"is_il2cpp_object_strict. Body:\n{self.body}")
        self.assertNotIn(
            "is_il2cpp_object_likely_valid", self.body,
            "hideout_poll_task still uses the weak guard on the pointer that killed "
            f"the process on 2026-10-18:\n{self.body}")

    def test_negative_control_swapping_the_guard_back_is_detectable(self):
        """A guard that cannot be un-guarded is not a guard.

        Rather than mutate the shipped file, this asserts the substitution is a
        one-token change that a reader can make and a reviewer can see -- which is
        the property that makes the guard reviewable at all.
        """
        reverted = self.body.replace("is_il2cpp_object_strict(", "is_il2cpp_object_likely_valid(")
        self.assertNotEqual(
            reverted, self.body,
            "hideout_poll_task no longer calls is_il2cpp_object_strict, so the "
            "reversion this documents would be a no-op and the guard is already gone")
        self.assertIn("is_il2cpp_object_likely_valid", reverted)
        self.assertNotIn("is_il2cpp_object_strict", reverted)


if __name__ == "__main__":
    unittest.main()