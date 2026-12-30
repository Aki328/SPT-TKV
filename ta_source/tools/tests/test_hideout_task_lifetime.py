"""The outstanding GetProductionRecipes task must not be held for ever.

Why this file exists. The 2026-10-18 19:17 crash, pid 15076, and this is the ROOT
CAUSE rather than a symptom of it. TarkovAddons.dll+0x22004A read
0xFFFFFFFFFFFFFFFF, which disassembles to `cmp qword ptr [rcx+10h], r15` with
rcx == 0xFFFFFFFFFFFFFFEF -- so obj->klass was a GC poison fill and the read of
klass->name landed one byte below the top of the address space.

The pointer was schemes_task_, and it is a raw managed pointer:

    HideoutModule.h:205  Il2CppObject* schemes_task_ = nullptr;

held across refresh passes with NOTHING rooting it. The IL2CPP GC does not scan
heap-resident member fields, so a conservative collector does not keep the Task alive
for us, and the pointer is a collection candidate for as long as we hold it.

The log times the exposure exactly:

    19:16:49.465  recipes: request -> task issued
    19:16:49.466  recipes: poll -> pending
    19:16:59.472  recipes: due via task-stuck, poll -> pending
    19:17:09.470  recipes: due via task-stuck   <-- dead

and the healthy cycles in the same session settle at the FIRST re-poll, ten seconds
after issue. So the task got two polls, both pending, and the third poll is the one
that faulted.

WHAT IS AND IS NOT FIXED HERE, because the two are different and only one of them
stops a crash:

  * is_il2cpp_object_strict in hideout_poll_task is what stops the CRASH. It turns a
    freed object into a failed poll. That is in 048d8e190.
  * The bound tested here is what stops the ROOT CAUSE from recurring: it makes the
    window in which an unrooted pointer is held FINITE, and it stops the third poll
    -- the one that faulted -- from happening at all. It cannot make holding an
    unrooted pointer safe; a collection can still happen inside the window.

THE SCENARIO HERE WALKS THE 2026-10-18 TIMELINE and asks the SHIPPED policy what it
would do. The arithmetic is test scaffolding; the decision is the shipped helper,
compiled from the header. The negative control is the same timeline with the bound
disabled, and it is the crash: the third poll happens and the task is 20 s old.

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
HIDE_OUT_H = ROOT / "TarkovAddons" / "module" / "impl" / "HideoutModule.h"
HIDE_OUT_CPP = ROOT / "TarkovAddons" / "module" / "impl" / "HideoutModule.cpp"
TIMEOUT_S = 60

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


# The two helpers, compiled, plus a walk of the 2026-10-18 timeline that asks the
# SHIPPED policy what it would do. `settles` says whether the task has completed by
# the given poll, which is the only difference between the healthy cycle and the one
# that killed the process.
BOUND_SRC = r"""
#include <cstdio>
#include <cstdint>

typedef unsigned long long ULONGLONG;

// The SHIPPED constants, read out of HideoutModule.cpp and injected here. Hardcoding
// them in the harness would mean the harness tested its own copy of the policy, and
// changing the constant in the module would move nothing -- which is the checker
// that cannot fail.
static const int kShippedMaxPolls = __MAX_POLLS__;
static const ULONGLONG kShippedMaxAgeMs = __MAX_AGE__;

__POLLS__

__EXPIRED__

// One refresh pass of the recipes loop, in miniature: the bound check, then the
// poll. The thing worth reporting is NOT "did a poll happen" -- a poll always
// happens, because a fresh task is issued in the same pass -- but "how old was the
// task that was polled". The crash is a poll of a 20 s old task, so that is the
// number the assertions are about.
struct Walk {
    int polls = 0;              // polls made against the CURRENT task
    ULONGLONG issued = 0;       // when the current task was issued
    ULONGLONG now = 0;          // the clock
    bool have_task = false;
    long long max_age_polled = -1;   // the oldest task that was ever polled
    int max_polls = kShippedMaxPolls;
    ULONGLONG max_age = kShippedMaxAgeMs;
    bool bound_enabled = true;
};

static void walk_pass(Walk& w, bool settles_now) {
    if (w.have_task && w.bound_enabled
        && (hideout_recipes_task_polls_exhausted(w.polls, w.max_polls)
            || hideout_recipes_task_expired(w.issued, w.now, w.max_age))) {
        w.have_task = false;
        w.polls = 0;
        w.issued = 0;
    }
    if (!w.have_task) {
        w.have_task = true;
        w.issued = w.now;
        w.polls = 0;
    }
    // Poll. A healthy task settles; a stuck one does not.
    ++w.polls;
    const long long age = (long long)(w.now - w.issued);
    if (age > w.max_age_polled) w.max_age_polled = age;
    if (settles_now) {
        w.have_task = false;
        w.polls = 0;
        w.issued = 0;
    }
}

int main() {
    // --- the poll-count helper ---
    std::printf("p_0_of_2  : %d\n", hideout_recipes_task_polls_exhausted(0, 2) ? 1 : 0);
    std::printf("p_1_of_2  : %d\n", hideout_recipes_task_polls_exhausted(1, 2) ? 1 : 0);
    std::printf("p_2_of_2  : %d\n", hideout_recipes_task_polls_exhausted(2, 2) ? 1 : 0);
    std::printf("p_3_of_2  : %d\n", hideout_recipes_task_polls_exhausted(3, 2) ? 1 : 0);
    std::printf("p_0_of_0  : %d\n", hideout_recipes_task_polls_exhausted(0, 0) ? 1 : 0);

    // --- the age helper ---
    std::printf("e_never   : %d\n", hideout_recipes_task_expired(0, 100000, 1000) ? 1 : 0);
    std::printf("e_inside  : %d\n", hideout_recipes_task_expired(1000, 1500, 1000) ? 1 : 0);
    std::printf("e_outside : %d\n", hideout_recipes_task_expired(1000, 2001, 1000) ? 1 : 0);
    std::printf("e_disabled: %d\n", hideout_recipes_task_expired(1000, 999999, 0) ? 1 : 0);

    // A non-zero base time, so `issued` is never 0 -- which the age helper reads as
    // "never issued" and would refuse to expire. That is the helper's contract, and
    // a walk that started at t=0 would be testing that instead of the bound.
    const ULONGLONG T0 = 1000000;

    // --- THE TIMELINE. The 10 s refresh interval, from the real log. ---
    // Healthy: issued at t=0, pending on the issuing pass, settled on the next.
    {
        Walk w; w.now = T0;
        walk_pass(w, false);            // issue + poll 1 -> pending
        w.now = T0 + 10000;
        walk_pass(w, true);             // poll 2 -> settled
        std::printf("h_settled : %d\n", w.have_task ? 0 : 1);
        std::printf("h_maxage  : %lld\n", w.max_age_polled);
    }
    // The crash: issued at t=0, pending twice, and the third pass is where the
    // process died. The bound must stop the 20 s old task from being polled.
    {
        Walk w; w.now = T0;
        walk_pass(w, false);            // issue + poll 1 -> pending (age 0)
        w.now = T0 + 10000;
        walk_pass(w, false);            // poll 2 -> pending (age 10 s)
        w.now = T0 + 20000;
        walk_pass(w, false);            // poll 3 -- THE ONE THAT FAULTED
        std::printf("c_maxage  : %lld\n", w.max_age_polled);
    }
    // The negative control: the same timeline with the bound disabled is the crash.
    {
        Walk w; w.now = T0; w.bound_enabled = false;
        walk_pass(w, false);
        w.now = T0 + 10000;
        walk_pass(w, false);
        w.now = T0 + 20000;
        walk_pass(w, false);
        std::printf("n_maxage  : %lld\n", w.max_age_polled);
    }
    return 0;
}
"""


def build_bound(polls_fn, expired_fn, label, max_polls, max_age_ms):
    src = (BOUND_SRC.replace("__POLLS__", polls_fn)
                      .replace("__EXPIRED__", expired_fn)
                      .replace("__MAX_POLLS__", str(max_polls))
                      .replace("__MAX_AGE__", str(max_age_ms)))
    with tempfile.TemporaryDirectory() as tmp:
        cpp = Path(tmp) / "bound.cpp"
        cpp.write_text(src, encoding="utf-8")
        exe = Path(tmp) / "bound.exe"
        vcvars = find_vcvars64()
        build = subprocess.run(
            [find_cl(msvc_env(vcvars)), "/nologo", "/EHsc", "/std:c++17", "/W3",
             f"/Fe:{exe}", f"/Fo{Path(tmp) / 'bound.obj'}", str(cpp)],
            capture_output=True, text=True, cwd=tmp, timeout=180, env=msvc_env(vcvars),
        )
        if build.returncode != 0 or not exe.exists():
            raise AssertionError(
                f"[{label}] bound harness did not build:\n{build.stdout}\n{build.stderr}")
        run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=TIMEOUT_S)
        return run.stdout, run.returncode


def parse(out):
    vals = {}
    for line in out.splitlines():
        if ":" in line:
            k, v = line.split(":", 1)
            vals[k.strip()] = v.strip()
    return vals


class TestTaskLifetimeBound(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.h = strip_comments(HIDE_OUT_H.read_text(encoding="utf-8-sig"))
        cls.cpp = strip_comments(HIDE_OUT_CPP.read_text(encoding="utf-8-sig"))
        cls.polls_fn = extract_fn(cls.h, "inline bool hideout_recipes_task_polls_exhausted(")
        cls.expired_fn = extract_fn(cls.h, "inline bool hideout_recipes_task_expired(")
        cls.refresh = extract_fn(cls.cpp, "void HideoutModule::refresh_recipes(")
        cls.publish = extract_fn(cls.cpp, "void HideoutModule::publish_empty(")
        # The SHIPPED constants, so the timeline below is driven by the module's
        # policy rather than by a copy of it in the harness.
        m = re.search(r"kRecipesTaskMaxPolls\s*=\s*(\d+)", cls.cpp)
        cls.max_polls = int(m.group(1)) if m else 0
        m2 = re.search(r"kRecipesTaskMaxAgeMs\s*=\s*(\d+)", cls.cpp)
        cls.max_age_ms = int(m2.group(1)) if m2 else 0

    def _build(self, label="shipped"):
        return build_bound(self.polls_fn, self.expired_fn, label,
                           self.max_polls, self.max_age_ms)

    def test_the_poll_count_boundary(self):
        out, code = self._build()
        v = parse(out)
        for line in out.splitlines():
            print("   ", line)
        self.assertEqual(code, 0, f"the harness did not run:\n{out}")
        self.assertEqual(v["p_0_of_2"], "0", f"a fresh task was declared exhausted:\n{out}")
        self.assertEqual(
            v["p_1_of_2"], "0",
            "a task that has had ONE poll was declared exhausted, but one poll is "
            f"the healthy state -- a request cannot have completed since it was "
            f"made, so the issuing pass always polls pending:\n{out}")
        self.assertEqual(v["p_2_of_2"], "1", f"a twice-polled task was not exhausted:\n{out}")
        self.assertEqual(v["p_3_of_2"], "1", f"a thrice-polled task was not exhausted:\n{out}")
        self.assertEqual(
            v["p_0_of_0"], "0",
            "max_polls == 0 must disable the bound, not exhaust every task at once:\n{out}")

    def test_the_age_boundary(self):
        out, _ = self._build()
        v = parse(out)
        for line in out.splitlines():
            print("   ", line)
        self.assertEqual(
            v["e_never"], "0",
            "a task with no issue timestamp was declared expired, so a task issued "
            f"before the timestamp was tracked would be dropped alive:\n{out}")
        self.assertEqual(v["e_inside"], "0", f"a task inside its window expired:\n{out}")
        self.assertEqual(v["e_outside"], "1", f"a task past its window did not expire:\n{out}")
        self.assertEqual(
            v["e_disabled"], "0",
            "timeout_ms == 0 must disable the bound, not expire every task:\n{out}")

    def test_the_healthy_cycle_still_settles(self):
        """The bound must not break the case that works.

        A healthy task settles at the first re-poll, ten seconds after issue. If the
        bound fired before that, the recipes list would never arrive at all and the
        fix would have replaced a crash with a permanently empty card.
        """
        out, _ = self._build()
        v = parse(out)
        for line in out.splitlines():
            print("   ", line)
        self.assertEqual(
            v["h_settled"], "1",
            "the healthy cycle did not settle under the bound, so the bound breaks "
            f"the case that works:\n{out}")

    def test_the_third_poll_never_happens(self):
        """The 2026-10-18 timeline, and the poll that killed the process.

        The task was issued at t=0, pending at t=0 and t=10 s, and the process died
        on the poll at t=20 s. The bound has to stop that poll from happening, so the
        OLDEST task that was ever polled must be the 10 s one, not the 20 s one.
        """
        out, _ = self._build()
        v = parse(out)
        for line in out.splitlines():
            print("   ", line)
        self.assertEqual(
            v["c_maxage"], "10000",
            "the oldest task polled under the shipped bound was not the 10 s one, so "
            f"the 20 s task WAS polled -- and that is the poll the 2026-10-18 "
            f"process died on:\n{out}")

    def test_negative_control_without_the_bound_the_third_poll_happens(self):
        """Without the bound, the same timeline reaches the faulting poll.

        Without this, c_maxage could be 10000 because the harness never modelled a
        third pass -- which is the checker-that-cannot-fail shape this project keeps
        getting bitten by.
        """
        out, _ = self._build()
        v = parse(out)
        for line in out.splitlines():
            print("   ", line)
        self.assertEqual(
            v["n_maxage"], "20000",
            "with the bound DISABLED the 20 s task was never polled either, so the "
            f"timeline is not exercising what it claims to:\n{out}")


class TestTheBoundIsActuallyWiredUp(unittest.TestCase):
    """The helpers are pure, so they are only worth anything if they are called.

    A compiled helper nobody calls is the shape of a guard that checks nothing, and
    this file's whole subject is a guard that did not fire.
    """

    @classmethod
    def setUpClass(cls):
        cls.cpp = strip_comments(HIDE_OUT_CPP.read_text(encoding="utf-8-sig"))
        cls.refresh = extract_fn(cls.cpp, "void HideoutModule::refresh_recipes(")
        cls.publish = extract_fn(cls.cpp, "void HideoutModule::publish_empty(")

    def test_refresh_recipes_checks_the_bound_before_polling(self):
        """The check has to come BEFORE the poll, or the faulting poll still happens.

        A bound consulted after the poll is a bound that has already let the stale
        pointer be dereferenced.
        """
        check = self.refresh.find("hideout_recipes_task_polls_exhausted(")
        poll = self.refresh.find("hideout_poll_task(")
        self.assertNotEqual(check, -1, "refresh_recipes never consults the poll bound")
        self.assertNotEqual(poll, -1, "refresh_recipes no longer polls the task")
        self.assertLess(
            check, poll,
            "the bound is consulted AFTER the poll, so the poll that dereferences "
            "the stale pointer has already happened")

    def test_the_poll_counter_is_incremented_only_on_pending(self):
        """A count that also advanced on success would expire healthy tasks.

        The counter is what the bound reads, and a counter that moves on the settled
        path would make a task that succeeded look like it had been polled twice.
        """
        pending = self.refresh.find("hideout_task_state::pending")
        self.assertNotEqual(pending, -1, "the pending branch is gone")
        tail = self.refresh[pending:]
        self.assertIn(
            "++schemes_task_polls_", tail,
            "the pending branch does not count the poll, so the bound can never see "
            "it and the faulting third poll still happens")

    def test_every_path_that_drops_the_task_clears_the_counter(self):
        """Every path that nulls the pointer must clear the counter with it.

        A counter that survives its task counts the NEXT task's polls against the
        PREVIOUS task's budget, so the new task would be abandoned on its first
        poll. This is asserted POSITIONALLY rather than by counting, because the
        issue path clears the counter too -- once more than the number of drops --
        and a count would have to encode that coincidence.
        """
        drops = [m.start() for m in re.finditer(r"schemes_task_ = nullptr;", self.refresh)]
        self.assertGreaterEqual(
            len(drops), 2, "the task is expected to be dropped on more than one path")
        for at in drops:
            window = self.refresh[at:at + 400]
            self.assertIn(
                "schemes_task_polls_ = 0;", window,
                "a path drops the task without clearing its poll counter, so the "
                "next task inherits the previous one's budget")
        # And the issue path must start the new task's count from zero.
        issued = self.refresh.find("schemes_task_issued_ms_ = now;")
        self.assertNotEqual(issued, -1, "the issue path does not stamp the task")
        self.assertIn(
            "schemes_task_polls_ = 0;", self.refresh[issued:issued + 200],
            "the issue path stamps the task but does not reset its poll counter, so "
            "a new task starts with the old task's budget")

    def test_publish_empty_drops_the_task_too(self):
        """The hideout closing is the other way the pointer outlives its owner.

        publish_empty already clears live_hideout_ for exactly this reason -- a raw
        pointer into a hideout the game has destroyed -- and schemes_task_ is a raw
        pointer to a Task issued against that same session. Clearing it there closes
        the long-hold case at its source rather than waiting the age backstop out.
        """
        self.assertIn(
            "schemes_task_ = nullptr;", self.publish,
            "publish_empty does not drop the outstanding task, so a task issued "
            "against a session that is being torn down stays unrooted and unpolled "
            "for as long as the player stays away")
        self.assertIn(
            "schemes_task_polls_ = 0;", self.publish,
            "publish_empty drops the task but not its poll counter")


if __name__ == "__main__":
    unittest.main()
