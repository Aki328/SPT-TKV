#!/usr/bin/env python3
"""The suspicious-frame report in root_frame_summary() must actually name a bad frame.

Added 2026-10-05. The A/B run (checkbox on and off, corrector disabled for 95
consecutive windows, applied=0 in 93 of them) cleared the root corrector as the
cause of the optic shake.

It also produced a `move` reading of 56,557 mm that looked like proof the root
node was corrupt. It was not: `move` is a delta between consecutive samples and
that reading sits in a window whose longest gap is 45,360 ms, so it is the
difference between the last sample before the optic path stopped running and the
first one after. See f635d7f5 and tools/measure_move_vs_dt.py. The report exists
so that pairing is possible NEXT time rather than being reconstructed afterwards
from two different summary lines.

WHY IT IS A TEXT TEST AND NOT A COMPILED ONE. The obvious approach is a harness
case including the real header, and it does not work: optics_lens_pipeline.h
transitively pulls in safetyhook and the managed-object layer, which fail to link
(LNK2019 on safetyhook::InlineHook::~InlineHook and unity::vector3::vector3).
That is why test_probe_memo.cpp and test_native_memo.cpp RE-DECLARE their shapes
locally -- they test the algorithm, not the real header -- which is the wrong tool
here, because the thing under test IS the real header's output formatting.

So this asserts the wiring textually, and the cold compile is done separately with
cl /std:c++23preview and no PCH (the PCH supplies game_state.h transitively and
masks a missing include -- which is exactly how 94c8a8b6 shipped broken).

NEGATIVE CONTROLS, each run against deliberately broken source and each confirmed
to go red before being believed. Three of the five passed GREEN the first time,
which is the whole reason they are written down:
  A. drop the node-change COMPARISON -> must fail. Passed green first: the check
     was `"node_changed" in text`, which the format specifier alone satisfies, so
     it could not see a dead comparison. Now anchored on the comparison.
  B. delete the whole worst-frame append -> must fail
  C. narrow the caller buffer back to 512 -> must fail. Passed green first: the
     control was in this docstring and no check was ever written for it.
  D. emit "worst:" unconditionally -> must fail. Passed green first: nothing
     asserted the gate existed.
  E. collapse the three-component isfinite test to one always-true predicate
     -> must fail

Exit codes: 0 pass, 1 fail. Never 2 -- a pattern that stops matching is a FAIL,
not a silent pass (AGENTS.md).
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PIPE_H = os.path.join(ROOT, "TarkovAddons", "module", "optics_lens_pipeline.h")
CAMERA_H = os.path.join(ROOT, "TarkovAddons", "module", "eft_camera.h")


def read(path):
    with open(path, encoding="utf-8", errors="replace") as fh:
        return fh.read()


def norm(text):
    return re.sub(r"\s+", "", text)


def strip_comments(text):
    # Preserve literals: NONFINITE is part of the report under test.
    return re.sub(
        r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|/\*.*?\*/|//[^\n]*',
        lambda m: " " if m.group().startswith("/") else m.group(),
        text, flags=re.S,
    )


def caller_buffer_is_wide_enough(camera):
    # Scope the buffer to the real caller, not the first char buf in a header.
    code = strip_comments(camera)
    definition = re.search(r"inline\s+bool\s+optic_lens_ensure_frame\(\)\s*\{", code)
    if not definition:
        return False
    start = definition.end() - 1
    depth = 0
    for token in re.finditer(r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|[{}]', code[start:]):
        if token.group() == "{":
            depth += 1
        elif token.group() == "}":
            depth -= 1
            if depth == 0:
                caller = norm(code[start:start + token.end()])
                buffer = re.search(
                    r"charbuf\[(\d+)\];optics::lens::root_frame_summary\(buf,sizeof\(buf\)\);",
                    caller,
                )
                return buffer is not None and int(buffer.group(1)) >= 1024
    return False


def evaluate():
    pipe, camera = strip_comments(read(PIPE_H)), read(CAMERA_H)
    pn = norm(pipe)

    # The ring must carry the four new fields, or there is nothing to report.
    fields = ["unsignedlonglongnode_ptr;", "unsignedintparent_depth;",
              "floatraw_len;", "unsignedcharfinite;"]
    results = [
        ("ring sample carries node identity",
         all(f in pn for f in fields[:2])),
        ("ring sample carries raw_len and finite",
         all(f in pn for f in fields[2:])),

        # The capture site that filled node identity / hop depth was retired with
        # the GPU-mesh decode (eb1b58430): record_root_frame -- and the
        # hands_self_node_ptr / hands_self_depth locals it consumed -- no longer
        # exist, so there is no per-frame capture to assert. The ring fields and
        # the summary's node/depth verdicts below remain, reading a ring that is
        # no longer populated.

        # The summary must detect and report the worst frame.
        ("summary tracks a worst frame",
         "kSuspiciousMoveMm" in pn and "worst_move_mm" in pn),
        # The GATE. Unasserted until now, and NEG D proved it: removing the
        # condition still left the test green, because nothing checked for it.
        # A permanently-present "worst:" is exactly the noise the comment above
        # the append warns about -- every window carrying a field trains the reader
        # to skip it -- so the gate is part of the contract, not an implementation
        # detail.
        ("worst-frame section is GATED on a real condition",
         "if(worst_idx>=0){" in pn),
        # ANCHORED ON THE COMPARISON, not on the identifier. The first version of
        # this check was `"node_changed" in pn`, and its negative control FAILED to
        # go red: renaming the declaration left the format string and the argument
        # list still containing the substring, so the check passed against code
        # whose comparison had been renamed away. A substring test cannot tell a
        # live comparison from a dead format specifier, so the check names the
        # expression that decides the answer.
        ("node-change verdict comes from a pointer comparison",
         "w.node_ptr!=worst_prev_ptr" in pn),
        ("depth-change verdict comes from a depth comparison",
         "w.parent_depth!=worst_prev_depth" in pn),
        ("both verdicts are passed to the format, not just named",
         re.search(r"node_changed\?1:0,\s*depth_changed\?1:0", pn) is not None),
        ("summary reports the non-finite count",
         "nonfinite_frames" in pn and "NONFINITE" in pn),

        # isfinite, not a threshold compare: a NaN fails every comparison, so
        # `len < kSaneLen` would classify it as fine.
        ("non-finite is detected with isfinite",
         "std::isfinite" in pn),

        # The threshold must not be the spec's 20 mm correction budget, or every
        # weapon-sway frame gets reported.
        ("suspicious threshold is distinct from the 20 mm budget",
         "kSuspiciousMoveMm=1000.f" in pn),

        # The caller's buffer must hold BOTH halves. 512 was the original value and
        # the distribution line alone filled most of it, so the appended worst-frame
        # report was being truncated -- i.e. the field that answers the question was
        # the part cut off. This check existed in the docstring from the start and
        # was never written, so its negative control passed too.
        ("caller buffer widened past the old 512",
         caller_buffer_is_wide_enough(camera)),
    ]
    return results


def test_optic_root_frame_report_is_wired():
    """pytest entry point. No sys.exit: that aborts collection for the suite."""
    failures = []
    for name, passed in evaluate():
        print(("  PASS  " if passed else "  FAIL  ") + name)
        if not passed:
            failures.append(name)
    assert not failures, "failed: " + ", ".join(failures)


def test_narrow_caller_buffer_fails_despite_unrelated_buffers_and_comments():
    camera = read(CAMERA_H)
    assert caller_buffer_is_wide_enough(camera), "control premise: real caller must pass"
    assert caller_buffer_is_wide_enough(
        "inline void unrelated() { char buf[64]; }\n" + camera
    ), "an unrelated small buffer must not stand in for the reporting buffer"
    narrowed, count = re.subn(
        r"char buf\[1024\];(?=\s*optics::lens::root_frame_summary\()",
        "char buf[512];", camera,
    )
    assert count == 1, "negative control did not narrow exactly the reporting buffer"
    distractors = (
        "inline void unrelated() { char buf[4096]; }\n"
        "// char buf[1024]; optics::lens::root_frame_summary(buf, sizeof(buf));\n"
    )
    assert not caller_buffer_is_wide_enough(distractors + narrowed), (
        "an unrelated buffer or comment hid the truncated root-frame report"
    )


def test_commented_out_report_call_does_not_satisfy_the_buffer_check():
    camera = read(CAMERA_H)
    assert caller_buffer_is_wide_enough(camera), "control premise: real caller must pass"
    call = "optics::lens::root_frame_summary(buf, sizeof(buf));"
    assert camera.count(call) == 1, "negative control must replace the reporting call"
    commented = camera.replace(call, "/* " + call + " */")
    assert not caller_buffer_is_wide_enough(commented), (
        "a buffer with only a commented-out report call still satisfied the check"
    )


def main():
    failures = [n for n, ok in evaluate() if not ok]
    print()
    if failures:
        print("FAILED %d check(s): %s" % (len(failures), ", ".join(failures)))
        return 1
    print("OK - suspicious-frame report wired and thresholds distinct")
    return 0


if __name__ == "__main__":
    sys.exit(main())
