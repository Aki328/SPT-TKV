"""The fatal report must carry a REAL call stack, not a scan of stack words.

Why this file exists. The probe's ring records frames by SCANNING the stack for
words that look like code addresses. That is not an unwind, and on 2026-10-20 at
23:07 it produced a report whose own two frames could not both be true:

    frame 0  rsp+0x078  CloudLayerAnimationBridge$$Awake   (deeper)
    frame 1  rsp+0x0F8  ObjectReader$$ParseObjectEnd        (shallower)

A caller can never sit DEEPER than the function it called, so those two are not a
call chain, and every conclusion drawn from that list has carried the caveat ever
since. The fix is to ask the OS: `CaptureStackBackTrace` is the OS's own stack
walk, it uses the unwind information rather than the frame pointers, and it works
on a thread that is in a fault.

WHAT IS TESTED. The compiled half runs the SHIPPED `capture_stack_words` and
checks that it returns a real stack -- several frames, all of them code addresses
in this module -- and that it does not fault doing it. The source-shape half
checks that the report paths actually CALL it, because a helper nobody calls is
the same defect as a checker that checks nothing.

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
PROBE = ROOT / "TarkovAddons" / "util" / "crash_probe.h"
TIMEOUT_S = 60

_BLOCK = re.compile(r"/\*.*?\*/", re.S)
_LINE = re.compile(r"//[^\n]*")


def strip_comments(src):
    return _LINE.sub("", _BLOCK.sub("", src))


def extract_fn(src, signature):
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
                return src[start:i + 1]
        i += 1
    raise AssertionError(f"unbalanced braces after {signature!r}")


# The shipped helper, compiled against a real Windows, called from a real function.
HARNESS = r"""
#include <cstdio>
#include <cstdint>
#include <windows.h>

__CAPTURE__

static int g_frames = 0;
static int g_in_module = 0;
static int g_non_null = 0;

int main() {
    void* frames[64] = {};
    g_frames = capture_stack_words(frames, 64);
    // The module's own text is around main, so a frame within a megabyte of it is
    // a code address in this module -- which is what a real stack walk returns and
    // what a scan of arbitrary memory would not.
    const uintptr_t here = reinterpret_cast<uintptr_t>(&main);
    for (int i = 0; i < g_frames; ++i) {
        const uintptr_t a = reinterpret_cast<uintptr_t>(frames[i]);
        if (a) ++g_non_null;
        if (a > here - 0x100000 && a < here + 0x100000) ++g_in_module;
    }
    std::printf("frames     : %d\n", g_frames);
    std::printf("non_null   : %d\n", g_non_null);
    std::printf("in_module  : %d\n", g_in_module);
    return 0;
}
"""


class TestRealBacktraceIsCaptured(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.src = strip_comments(PROBE.read_text(encoding="utf-8-sig"))
        cls.capture = extract_fn(cls.src, "inline USHORT capture_stack_words(")

    def test_the_shipped_helper_returns_a_real_stack(self):
        with tempfile.TemporaryDirectory() as tmp:
            cpp = Path(tmp) / "bt.cpp"
            cpp.write_text(HARNESS.replace("__CAPTURE__", self.capture),
                            encoding="utf-8")
            exe = Path(tmp) / "bt.exe"
            vcvars = find_vcvars64()
            build = subprocess.run(
                [find_cl(msvc_env(vcvars)), "/nologo", "/EHsc", "/std:c++17", "/W3",
                 f"/Fe:{exe}", f"/Fo{Path(tmp) / 'bt.obj'}", str(cpp)],
                capture_output=True, text=True, cwd=tmp, timeout=180,
                env=msvc_env(vcvars))
            if build.returncode != 0 or not exe.exists():
                raise AssertionError(
                    f"the harness did not build:\n{build.stdout}\n{build.stderr}")
            run = subprocess.run([str(exe)], capture_output=True, text=True,
                                 timeout=TIMEOUT_S)
        out = run.stdout
        for line in out.splitlines():
            print("   ", line)
        vals = {}
        for line in out.splitlines():
            if ":" in line:
                k, v = line.split(":", 1)
                vals[k.strip()] = v.strip()
        self.assertGreaterEqual(int(vals.get("frames", "0")), 2,
                                f"the capture returned no stack:\n{out}")
        self.assertEqual(vals.get("non_null"), vals.get("frames"),
                         f"the capture returned a null frame:\n{out}")
        self.assertGreaterEqual(int(vals.get("in_module", "0")), 2,
                                f"the capture returned addresses that are not code in "
                                f"this module, so it is not a stack walk:\n{out}")

    def test_it_is_seh_guarded(self):
        """The capture runs on a dying thread, so it must not be able to fault.

        capture_stack_words calls into the OS on a thread that is in a fault, in a
        process that is already failing. A helper that can fault there takes the
        process with it, which is the failure this file is about.
        """
        self.assertRegex(
            self.capture, r"__except\s*\(",
            "capture_stack_words is not SEH-guarded, so a fault inside the OS's "
            "stack walk would take the process down on a thread that is already "
            "dying")

    def test_the_report_paths_call_it(self):
        """A helper nobody calls is the same defect as a checker that checks nothing.

        The fatal report and the terminate report are the two places a reader
        looks, and they are the two places a real stack is worth having.
        """
        self.assertIn("inline void emit_real_backtrace(", self.src,
                      "the real-backtrace emitter is gone")
        # The AV/fatal report and the terminate report.
        self.assertGreaterEqual(
            self.src.count("emit_real_backtrace("), 3,
            "emit_real_backtrace is called from fewer places than it should be: the "
            "definition, the fatal report and the terminate report")

    def test_the_report_says_the_word_scan_is_not_a_call_chain(self):
        """The two lists must be distinguishable to a reader, or they will be confused.

        The word scan's frames are printed as 'frame N [rsp+0x...]', which LOOKS
        like a call chain. The 2026-10-20 report had a reader believe one. The real
        stack has to say what it is, and the word scan has to say what it is not.
        """
        self.assertRegex(
            self.src, r"NOT a call\s*\n?\s*chain|is NOT a call",
            "the real backtrace's header no longer says that the word-scan list is "
            "not a call chain, so a reader will read the two lists as the same kind "
            "of thing and pick the wrong one")


if __name__ == "__main__":
    unittest.main()
