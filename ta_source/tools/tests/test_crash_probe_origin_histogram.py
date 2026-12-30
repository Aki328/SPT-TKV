"""The origin histogram must key on the CALLER, not on ExceptionAddress.

Why this file exists. On 2026-10-18, pid 3852, the per-code histogram ended a
session with:

    0x40010006 DBG_PRINTEXCEPTION_C   x13536
    0xE06D7363 C++ exception          x2469
    0xC0000005 ACCESS_VIOLATION         x61

which says how many and nothing about where. Enumerating that session's distinct
ExceptionAddress values gives:

    79  0x40010006  00007FFA1EDF408A
    42  0xE06D7363  00007FFA1EDF408A
    14  0xC000070E  00007FFA21B65E5F
     6  0xC0000005  three distinct

0xC408A is RaiseException, and BOTH 0x40010006 and 0xE06D7363 are raised there.
So for 16,005 of the session's 16,566 exceptions ExceptionAddress is the SAME
value -- it is already captured as Event::site and already printed in every
report, and it attributes nothing at all. A table keyed on it would print two
rows and tell a reader nothing they did not already have.

The attribution is one frame up. Frame 0 is the raise site; frame 1 splits that
flood across UnityPlayer.dll+0x2144E6, GameAssembly.dll+0x52CBC40,
ntdll.dll+0x25E5F and +0x32144, UnityPlayer.dll+0xE2B7A4 -- different code,
different causes.

So the property under test is a control-flow property of the shipped table: two
exceptions that share an ExceptionAddress but differ in caller must land in
DIFFERENT buckets and count separately. That is what a site-keyed table cannot
do, and the negative control below is exactly that table -- it must fail, which
is what proves this test can see the bug rather than passing vacuously.

The text under test is extracted from the header and compiled, per the same
argument as test_crash_probe_confirmed_report.py: a regex cannot tell whether
the probe will actually separate two events, and running it can.

    tools/tests/test_zone_site_expansion.py is the sibling of this file and is
    where the MSVC discovery helpers come from.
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
PROBE = ROOT / "TarkovAddons" / "util" / "crash_probe.h"
TIMEOUT_S = 60

# The naive implementation this replaces, verbatim in shape: key the bucket on
# rec->ExceptionAddress alone. Used as the negative control. With this text in
# place, the discrimination scenario MUST fail.
OLD_COUNT_ORIGIN = """\
inline void count_origin(const EXCEPTION_RECORD* rec, uintptr_t sp) {
    if (!rec) return;
    const uint32_t code = rec->ExceptionCode;
    const uintptr_t addr = reinterpret_cast<uintptr_t>(rec->ExceptionAddress);
    const size_t home = origin_slot(code, addr);
    for (size_t i = 0; i < kOriginSlots; ++i) {
        const size_t slot = (home + i) & (kOriginSlots - 1);
        const uintptr_t cur = g_origin_addr[slot].load(std::memory_order_relaxed);
        if (cur == addr) {
            g_origin_count[slot].fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if (cur == 0) {
            uintptr_t expected = 0;
            if (g_origin_addr[slot].compare_exchange_strong(expected, addr,
                    std::memory_order_acq_rel, std::memory_order_relaxed)) {
                g_origin_count[slot].fetch_add(1, std::memory_order_relaxed);
                return;
            }
            continue;
        }
    }
    g_origin_unattributed.fetch_add(1, std::memory_order_relaxed);
}
"""

# self-contained harness. first_caller is STUBBED and driven from `sp`, because
# what is under test is the table's keying and its counting, not the stack walk
# (that reuses fill_frames' helpers and is covered by the probe's own frames).
# The stub is deliberately dumb: sp==1 -> caller A, sp==2 -> caller B, sp==3 ->
# "no code frame found", which is what an unreached bound looks like.
PROBE_SRC = r"""
#include <cstdio>
#include <cstdint>
#include <atomic>
#include <cstddef>

struct EXCEPTION_RECORD {
    uint32_t ExceptionCode;
    uint32_t ExceptionFlags;
    void* ExceptionAddress;
    uint32_t NumberParameters;
};

constexpr int kOriginSlots = 32;
constexpr int kOriginWords = 96;

static std::atomic<uintptr_t> g_origin_addr[kOriginSlots]{};
static std::atomic<uint32_t> g_origin_code[kOriginSlots]{};
static std::atomic<uintptr_t> g_origin_base[kOriginSlots]{};
static std::atomic<uint32_t> g_origin_count[kOriginSlots]{};
static std::atomic<uint32_t> g_origin_unattributed{};

__ORIGIN_SLOT__

// Stub standing in for the real bounded stack walk.
static bool first_caller(uintptr_t sp, uintptr_t site,
                         uintptr_t& outAddr, uintptr_t& outBase) {
    (void)site;
    if (sp == 1) { outAddr = 0x7FFB0000AAAAull; outBase = 0x7FFB00000000ull; return true; }
    if (sp == 2) { outAddr = 0x7FFB0000BBBBull; outBase = 0x7FFB00000000ull; return true; }
    return false;   // no code frame inside the bound
}

__COUNT_ORIGIN__

static int nonzero_buckets() {
    int n = 0;
    for (int i = 0; i < kOriginSlots; ++i)
        if (g_origin_count[i].load(std::memory_order_relaxed)) ++n;
    return n;
}

static uint32_t bucket_count_for(uintptr_t addr) {
    for (int i = 0; i < kOriginSlots; ++i)
        if (g_origin_addr[i].load(std::memory_order_relaxed) == addr)
            return g_origin_count[i].load(std::memory_order_relaxed);
    return 0;
}

int main() {
    const uint32_t DBG = 0x40010006;
    const uint32_t CPP = 0xE06D7363;
    // One shared ExceptionAddress for both -- this is the whole point: it is
    // RaiseException on a real log, identical across 16,005 exceptions.
    void* RAISE = reinterpret_cast<void*>(0x7FFA1EDF408Aull);

    EXCEPTION_RECORD a{ DBG, 0, RAISE, 0 };
    EXCEPTION_RECORD b{ DBG, 0, RAISE, 0 };
    EXCEPTION_RECORD c{ CPP, 0, RAISE, 0 };

    for (int i = 0; i < 10; ++i) count_origin(&a, 1);   // 10 x caller A, DBG
    for (int i = 0; i < 7; ++i) count_origin(&b, 2);    // 7 x caller B, DBG
    for (int i = 0; i < 3; ++i) count_origin(&c, 1);    // 3 x caller A, C++
    count_origin(&c, 3);                                 // no code frame -> unattributed

    std::printf("buckets            : %d\n", nonzero_buckets());
    std::printf("count_caller_A_dbg : %u\n",
                unsigned(bucket_count_for(0x7FFB0000AAAAull)));
    std::printf("count_caller_B_dbg : %u\n",
                unsigned(bucket_count_for(0x7FFB0000BBBBull)));
    std::printf("unattributed       : %u\n",
                unsigned(g_origin_unattributed.load(std::memory_order_relaxed)));
    return 0;
}
"""


def extract_fn(src, signature):
    """The body of `signature` in the shipped header, verbatim.

    Brace-balanced rather than sliced to the next blank line, because a comment
    block inside the function would otherwise be taken as the end of it.
    """
    start = src.find(signature)
    if start < 0:
        raise AssertionError(f"{signature!r} not found in crash_probe.h")
    open_at = src.find("{", start)
    depth, i, n = 0, open_at, len(src)
    while i < n:
        if src[i] == "{":
            depth += 1
        elif src[i] == "}":
            depth -= 1
            if depth == 0:
                return src[start: i + 1]
        i += 1
    raise AssertionError(f"unbalanced braces after {signature!r}")


def build_and_run(count_origin, origin_slot, label):
    src = (PROBE_SRC
           .replace("__COUNT_ORIGIN__", count_origin)
           .replace("__ORIGIN_SLOT__", origin_slot))
    with tempfile.TemporaryDirectory() as tmp:
        cpp = Path(tmp) / "origin.cpp"
        cpp.write_text(src, encoding="utf-8")
        exe = Path(tmp) / "origin.exe"
        vcvars, cl = find_vcvars64(), find_cl(msvc_env(find_vcvars64()))
        build = subprocess.run(
            [cl, "/nologo", "/EHsc", "/std:c++17", "/W3",
             f"/Fe:{exe}", f"/Fo{Path(tmp) / 'origin.obj'}", str(cpp)],
            capture_output=True, text=True, cwd=tmp, timeout=180,
            env=msvc_env(vcvars),
        )
        if build.returncode != 0 or not exe.exists():
            raise AssertionError(
                f"[{label}] origin harness did not build:\n{build.stdout}\n"
                f"{build.stderr}")
        try:
            run = subprocess.run([str(exe)], capture_output=True, text=True,
                                 timeout=TIMEOUT_S)
        except subprocess.TimeoutExpired:
            raise AssertionError(f"[{label}] origin probe did not terminate")
        return run.stdout, run.returncode


def parse(out):
    vals = {}
    for line in out.splitlines():
        if ":" in line:
            k, v = line.split(":", 1)
            vals[k.strip()] = v.strip()
    return vals


class TestOriginHistogramKeysOnCaller(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.src = PROBE.read_text(encoding="utf-8-sig")
        cls.count_origin = extract_fn(cls.src, "inline void count_origin(")
        cls.origin_slot = extract_fn(cls.src, "inline size_t origin_slot(")

    def test_same_raise_site_two_callers_are_separate_buckets(self):
        """Ten and seven exceptions, one ExceptionAddress, two callers.

        This is the 2026-10-18 session in miniature. Both groups are
        DBG_PRINTEXCEPTION_C and both were raised inside RaiseException; the only
        thing that can tell them apart is the caller, so a probe that merged them
        is the probe that was already shipped and attributed nothing.
        """
        out, code = build_and_run(self.count_origin, self.origin_slot, "shipped")
        self.assertEqual(code, 0, f"the shipped origin table failed:\n{out}")
        v = parse(out)
        for line in out.splitlines():
            print("   ", line)
        self.assertEqual(v["count_caller_A_dbg"], "10")
        self.assertEqual(v["count_caller_B_dbg"], "7")
        self.assertEqual(
            v["buckets"], "3",
            "the shipped table did not produce three buckets (10x DBG@A, 7x DBG@B, "
            f"3x C++@A); two of the three share an ExceptionAddress, so fewer than "
            f"three means the key ignored the caller:\n{out}")

    def test_negative_control_a_site_keyed_table_cannot_separate(self):
        """The pre-fix table must FAIL the discrimination scenario.

        Without this, `test_same_raise_site_two_callers_are_separate_buckets`
        could pass because the harness never produced two callers at all.
        """
        out, code = build_and_run(OLD_COUNT_ORIGIN, self.origin_slot, "site-keyed")
        self.assertEqual(code, 0, f"the OLD table failed to even run:\n{out}")
        v = parse(out)
        for line in out.splitlines():
            print("   ", line)
        # Two buckets, one per CODE -- and the 17 DBG events share both their code
        # and their ExceptionAddress, so the ten raised from caller A and the seven
        # from caller B collapsed into a single row. The shipped table makes three
        # buckets from the same input: 10x DBG@A, 7x DBG@B, 3x C++@A.
        self.assertEqual(
            v["buckets"], "2",
            "the ExceptionAddress-keyed table did not merge the two caller "
            "populations that share a raise site, so this probe cannot detect the "
            f"bug it guards against:\n{out}")
        # And it named no caller at all -- the stronger form of the same failure.
        # It cannot answer 'where did this come from', only 'how many'.
        self.assertEqual(
            v["count_caller_A_dbg"], "0",
            "the ExceptionAddress-keyed table recorded a caller address, so it "
            f"would name an origin after all:\n{out}")
        self.assertEqual(
            v["count_caller_B_dbg"], "0",
            "the ExceptionAddress-keyed table recorded a caller address, so it "
            f"would name an origin after all:\n{out}")

    # -- static guards, so CI without a toolchain still sees the shape --------

    def test_caller_walk_is_bounded_far_below_the_frame_budget(self):
        """The bound is the whole reason this is affordable.

        The 2026-10-04 regression that pinned a thread at 100% and made the game
        unresponsive was this same walk at kStackWords (2048) per exception. The
        measured depth to the first caller on the 2026-10-18 log was word 47, so
        kOriginWords must stay well under kStackWords or the change re-creates
        that regression while looking identical on paper.
        """
        m = re.search(r"constexpr int kOriginWords\s*=\s*(\d+)", self.src)
        self.assertIsNotNone(m, "kOriginWords is gone; the walk is unbounded")
        words = int(m.group(1))
        m2 = re.search(r"constexpr int kStackWords\s*=\s*(\d+)", self.src)
        self.assertIsNotNone(m2, "kStackWords is gone")
        self.assertLess(
            words * 10, int(m2.group(1)),
            f"kOriginWords={words} is no longer an order of magnitude below "
            f"kStackWords={m2.group(1)}; re-measure the per-exception cost before "
            "raising it, because 2048 words/event is what made the probe a CPU hog "
            "on 2026-10-04.")

    def test_first_caller_stops_at_the_first_code_frame_and_skips_the_site(self):
        body = re.sub(r"//[^\n]*", "", self.count_origin)
        self.assertIn("first_caller", body,
                      "count_origin no longer derives a caller; it must not fall "
                      "back to the raise site")
        fn = extract_fn(self.src, "inline bool first_caller(")
        fn = re.sub(r"//[^\n]*", "", fn)
        self.assertRegex(fn, r"value\s*==\s*site",
                         "first_caller does not skip the raise site, so frame 0 "
                         "becomes the 'origin' and the table reproduces the code "
                         "histogram one row per code")
        self.assertRegex(fn, r"return\s+true",
                         "first_caller never succeeds; it would report every "
                         "exception as unattributed")

    def test_unattributed_is_counted_not_dropped(self):
        """A bound too short to reach the caller must be visible.

        Otherwise 'we found no caller' and 'every exception came from one place'
        print the same thing, which is the checker-that-cannot-fail shape this
        project has been bitten by.
        """
        self.assertIn("g_origin_unattributed", self.src)
        self.assertRegex(
            self.count_origin,
            r"g_origin_unattributed\.fetch_add",
            "count_origin can fail to attribute without recording it")
        self.assertRegex(
            self.src,
            r"g_origin_unattributed\.load",
            "g_origin_unattributed is never read, so a shortfall would be silent")

    def test_capture_head_counts_the_origin_before_the_ring_write(self):
        """A torn ring slot must not be able to lose the count.

        count_code has always been called before the ring write for this reason,
        and count_origin has to follow the same rule or a concurrent exception
        can overwrite the slot and take the attribution with it.
        """
        cap = extract_fn(self.src, "inline uint32_t capture_head(")
        self.assertIn("count_origin(rec, sp)", cap,
                      "capture_head does not call count_origin; the origin table "
                      "would never be populated")
        self.assertLess(
            cap.find("count_origin(rec, sp)"), cap.find("fill_head("),
            "count_origin runs after fill_head, so a ring slot torn by a concurrent "
            "exception can lose the attribution")

    def test_emitted_after_the_code_histogram(self):
        """The origin table is the same data sliced one axis further.

        It has to print next to the code histogram, or a reader sees
        'x13536 DBG_PRINTEXCEPTION_C' and stops reading before the line that
        would have told them where they came from.
        """
        self.assertIn("inline void emit_origin_histogram(", self.src)
        m = re.search(r"emit_ring\(upto\);\s*\n\s*emit_action_ring\(\);\s*\n\s*emit_code_histogram\(\);"
                      r"(?:\s*\n\s*emit_origin_histogram\(\);)?", self.src)
        self.assertIsNotNone(m, "the report path no longer emits the histograms")
        self.assertIn("emit_origin_histogram()", m.group(0),
                      "emit_origin_histogram is not called next to "
                      "emit_code_histogram, so it never prints")


# ---------------------------------------------------------------------------
# The rule inside first_caller: leave the RAISE SITE's module.
#
# The 2026-10-18 pid 24444 report is what forced this. The shipped rule was "the
# first code frame above the site", and for a raised exception the frame above the
# site is the raise helper's own plumbing: 11,451 of that session's 11,820
# DBG_PRINTEXCEPTION_C landed on KERNELBASE+0x8A901 and +0xC3D2C, both inside the
# helper that raised them. The caller of OutputDebugString is never in KERNELBASE.
#
# So this compiles the shipped first_caller against a fake stack and three stand-in
# modules, and asserts it returns the first frame that has LEFT the site module. The
# negative control is the previous rule, verbatim in shape, and it must return the
# plumbing frame instead.
# ---------------------------------------------------------------------------

# The pre-fix first_caller: stop at the first acceptable frame, wherever it is.
OLD_FIRST_CALLER = """\
inline bool first_caller(uintptr_t sp, uintptr_t site,
                         uintptr_t& outAddr, uintptr_t& outBase) {
    if (!sp) return false;
    ImageInfo cached;
    uintptr_t cachedBase = 0;
    bool haveCached = false;
    for (int i = 0; i < kOriginWords; ++i) {
        const uintptr_t at = sp + (static_cast<uintptr_t>(i) * sizeof(uintptr_t));
        if (!readable(reinterpret_cast<const void*>(at))) continue;
        uintptr_t value = 0;
        if (!safe_read(reinterpret_cast<const void*>(at), &value)) continue;
        if (value < 0x10000ull || value >= 0x7FFFFFFFFFFFull) continue;
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<const void*>(value), &mbi, sizeof(mbi)) != sizeof(mbi)
            || mbi.State != MEM_COMMIT
            || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))) continue;
        const uintptr_t base = reinterpret_cast<uintptr_t>(mbi.AllocationBase);
        if (!base) continue;
        if (!haveCached || base != cachedBase) {
            if (!image_info(base, cached)) continue;
            cachedBase = base;
            haveCached = true;
        }
        if (value < cached.base || value >= cached.base + cached.size) continue;
        if (value == site) continue;
        if (!in_executable_section_at(value, cached.base)) continue;
        outAddr = value;
        outBase = base;
        return true;
    }
    return false;
}
"""

# Self-contained harness. read/safe_read/VirtualQuery/image_info are fakes over a
# global array, so the ONLY thing under test is the shipped function's control flow.
# Module A stands in for the raise machinery (KERNELBASE), B for the engine, C for
# us. Each is 1 MB with executable code only in [0x1000, 0x80000), so a word inside
# a module but outside that range is a DATA word and must be rejected.
FIRST_CALLER_SRC = r"""
#include <cstdio>
#include <cstdint>
#include <cstddef>

struct MEMORY_BASIC_INFORMATION {
    void* BaseAddress;
    void* AllocationBase;
    uint32_t AllocationProtect;
    uint64_t RegionSize;
    uint32_t State;
    uint32_t Protect;
    uint32_t Type;
};
enum { MEM_COMMIT = 0x1000, PAGE_NOACCESS = 0x01, PAGE_GUARD = 0x100,
       PAGE_EXECUTE_READ = 0x20 };

static const uintptr_t MOD_A = 0x7FFB00000000ull;
static const uintptr_t MOD_B = 0x7FFC00000000ull;
static const uintptr_t MOD_C = 0x7FFD00000000ull;
static const uintptr_t MOD_SIZE = 0x100000ull;
static const uintptr_t TEXT_LO  = 0x1000ull;
static const uintptr_t TEXT_HI  = 0x80000ull;

static const uintptr_t MODS[3] = { MOD_A, MOD_B, MOD_C };

static uintptr_t g_stack[64];
static int g_stackLen = 0;
static uintptr_t g_sp = 0;

static bool readable(const void* p) {
    const uintptr_t a = reinterpret_cast<uintptr_t>(p);
    return g_sp != 0 && a >= g_sp && a < g_sp + (uintptr_t)g_stackLen * sizeof(uintptr_t);
}
static bool safe_read(const void* p, uintptr_t* out) {
    if (!readable(p)) return false;
    *out = *reinterpret_cast<const uintptr_t*>(p);
    return true;
}
static std::size_t VirtualQuery(const void* p, MEMORY_BASIC_INFORMATION* mbi,
                                std::size_t n) {
    (void)n;
    const uintptr_t v = reinterpret_cast<uintptr_t>(p);
    uintptr_t base = 0;
    for (int i = 0; i < 3; ++i)
        if (v >= MODS[i] && v < MODS[i] + MOD_SIZE) { base = MODS[i]; break; }
    if (!base) return 0;                       // unmapped
    *mbi = MEMORY_BASIC_INFORMATION{};
    mbi->AllocationBase = reinterpret_cast<void*>(base);
    mbi->State = MEM_COMMIT;
    mbi->Protect = PAGE_EXECUTE_READ;
    return sizeof(MEMORY_BASIC_INFORMATION);
}

struct ImageInfo { uintptr_t base = 0; uintptr_t size = 0; bool ours = false; };
static bool image_info(uintptr_t base, ImageInfo& out) {
    bool known = false;
    for (int i = 0; i < 3; ++i) if (MODS[i] == base) known = true;
    if (!known) return false;
    out = ImageInfo{};
    out.base = base;
    out.size = MOD_SIZE;
    out.ours = (base == MOD_C);
    return true;
}
static bool in_executable_section_at(uintptr_t addr, uintptr_t imageBase) {
    if (!addr || !imageBase) return false;
    const uintptr_t off = addr - imageBase;
    return off >= TEXT_LO && off < TEXT_HI;
}

constexpr int kOriginWords = 96;

__FIRST_CALLER__

static void reset() {
    g_sp = reinterpret_cast<uintptr_t>(&g_stack[0]);
    for (int i = 0; i < 64; ++i) g_stack[i] = 0;
}

int main() {
    uintptr_t addr = 0, base = 0;

    // 1. Raise in MOD_A, plumbing frames in MOD_A, the real caller in MOD_B.
    //    Word 4 is inside MOD_B but outside its text: a data word, must be skipped.
    reset();
    g_stack[0] = 0x1234;                      // not a pointer
    g_stack[1] = MOD_A + 0x50000;             // the site
    g_stack[2] = MOD_A + 0x50100;             // plumbing
    g_stack[3] = MOD_A + 0x50200;             // plumbing
    g_stack[4] = MOD_B + 0x90000;             // DATA word in the caller's module
    g_stack[5] = MOD_B + 0x1000;              // the real caller
    g_stack[6] = MOD_C + 0x1000;              // ours, further up
    g_stackLen = 7;
    const uintptr_t SITE_A = MOD_A + 0x50000;
    bool ok = first_caller(g_sp, SITE_A, addr, base);
    std::printf("s1_ok    : %d\n", ok ? 1 : 0);
    std::printf("s1_left  : %d\n", (ok && base == MOD_B && addr == MOD_B + 0x1000) ? 1 : 0);

    // 2. Nothing ever leaves the site module -> fall back to the immediate caller.
    reset();
    g_stack[0] = MOD_A + 0x50000;             // the site
    g_stack[1] = MOD_A + 0x50100;             // immediate caller, same module
    g_stack[2] = MOD_A + 0x50200;
    g_stackLen = 3;
    ok = first_caller(g_sp, MOD_A + 0x50000, addr, base);
    std::printf("s2_ok    : %d\n", ok ? 1 : 0);
    std::printf("s2_fallbk: %d\n", (ok && base == MOD_A && addr == MOD_A + 0x50100) ? 1 : 0);

    // 3. An AV in MOD_B whose caller is also in MOD_B: the origin is the boundary,
    //    which is what makes "did WE call in" answerable at all.
    reset();
    g_stack[0] = MOD_B + 0x50000;             // the site (the faulting instruction)
    g_stack[1] = MOD_B + 0x50100;             // same module
    g_stack[2] = MOD_C + 0x1000;              // leaves into us
    g_stackLen = 3;
    ok = first_caller(g_sp, MOD_B + 0x50000, addr, base);
    std::printf("s3_ok    : %d\n", ok ? 1 : 0);
    std::printf("s3_ours  : %d\n", (ok && base == MOD_C && addr == MOD_C + 0x1000) ? 1 : 0);

    // 4. Nothing usable at all -> false, not a guess.
    reset();
    g_stack[0] = 0;
    g_stack[1] = 0x99;                        // too small to be a pointer
    g_stack[2] = 0x7FFFFFFFFFFF0000ull;        // not user space
    g_stackLen = 3;
    addr = 0xDEAD; base = 0xBEEF;
    ok = first_caller(g_sp, MOD_A + 0x50000, addr, base);
    std::printf("s4_none  : %d\n", (ok == false) ? 1 : 0);
    return 0;
}
"""


def build_first_caller(first_caller, label):
    src = FIRST_CALLER_SRC.replace("__FIRST_CALLER__", first_caller)
    with tempfile.TemporaryDirectory() as tmp:
        cpp = Path(tmp) / "fc.cpp"
        cpp.write_text(src, encoding="utf-8")
        exe = Path(tmp) / "fc.exe"
        vcvars = find_vcvars64()
        build = subprocess.run(
            [find_cl(msvc_env(vcvars)), "/nologo", "/EHsc", "/std:c++17", "/W3",
             f"/Fe:{exe}", f"/Fo{Path(tmp) / 'fc.obj'}", str(cpp)],
            capture_output=True, text=True, cwd=tmp, timeout=180, env=msvc_env(vcvars),
        )
        if build.returncode != 0 or not exe.exists():
            raise AssertionError(
                f"[{label}] first_caller harness did not build:\n{build.stdout}\n{build.stderr}")
        run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=TIMEOUT_S)
        return run.stdout, run.returncode


class TestOriginLeavesTheRaiseModule(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.src = PROBE.read_text(encoding="utf-8-sig")
        cls.shipped = extract_fn(cls.src, "inline bool first_caller(")

    def test_shipped_rule_skips_the_raise_plumbing(self):
        out, _ = build_first_caller(self.shipped, "shipped")
        v = parse(out)
        for line in out.splitlines():
            print("   ", line)
        self.assertEqual(v["s1_ok"], "1", f"first_caller found nothing:\n{out}")
        self.assertEqual(
            v["s1_left"], "1",
            "first_caller did not skip the raise site's own module, so the origin "
            "table will name the raise helper instead of its caller. This is the "
            f"2026-10-18 defect: 11,451 of 11,820 DBG_PRINTEXCEPTION_C landed on "
            f"KERNELBASE frames.\n{out}")

    def test_falls_back_to_the_immediate_caller_when_the_bound_is_hit_first(self):
        """No frame leaves the module -> the immediate caller, never nothing.

        Dropping to false here would put a whole exception class into the
        unattributed bucket for a reason that has nothing to do with the bound
        reaching.
        """
        out, _ = build_first_caller(self.shipped, "shipped")
        v = parse(out)
        for line in out.splitlines():
            print("   ", line)
        self.assertEqual(v["s2_ok"], "1", f"first_caller found nothing:\n{out}")
        self.assertEqual(
            v["s2_fallbk"], "1",
            "first_caller returned nothing when every frame stayed in the site "
            f"module, instead of falling back to the immediate caller:\n{out}")

    def test_an_av_whose_caller_is_same_module_resolves_to_the_boundary(self):
        """This is the case that makes 'is it us' answerable.

        If an ACCESS_VIOLATION's origin comes back outside GameAssembly and
        outside TarkovAddons, the game faulted inside its own code. If it comes
        back in TarkovAddons, we called in. A rule that stopped at the immediate
        caller could not tell those apart whenever the call was also internal.
        """
        out, _ = build_first_caller(self.shipped, "shipped")
        v = parse(out)
        for line in out.splitlines():
            print("   ", line)
        self.assertEqual(v["s3_ours"], "1",
                         "first_caller did not leave the faulting module, so a "
                         f"same-module call chain resolves to the wrong frame:\n{out}")

    def test_reports_nothing_rather_than_guessing(self):
        out, _ = build_first_caller(self.shipped, "shipped")
        v = parse(out)
        for line in out.splitlines():
            print("   ", line)
        self.assertEqual(
            v["s4_none"], "1",
            "first_caller returned a frame from a stack with no usable code words, "
            f"so the table would attribute an exception to an address it invented:\n{out}")

    def test_negative_control_the_old_rule_stops_inside_the_plumbing(self):
        """The pre-fix rule must land on a KERNELBASE frame and fail scenario 1.

        Without this, scenario 1 could pass because the harness never built a
        stack with plumbing frames in the site module -- which is precisely the
        shape the real session had.
        """
        out, _ = build_first_caller(OLD_FIRST_CALLER, "old-rule")
        v = parse(out)
        for line in out.splitlines():
            print("   ", line)
        self.assertEqual(
            v["s1_left"], "0",
            "the pre-fix rule ALSO skipped the raise module, so this test cannot "
            f"detect the bug it guards against:\n{out}")


if __name__ == "__main__":
    unittest.main()