"""The ring's slot publication protocol: ready as a gate, gen as a seqlock.

Why this file exists. On 2026-10-18, pid 15076, the one capture that mattered came
out self-contradictory:

    captured #4184 code=0xC0000005 ... frames=28
             (head-only capture: this OutputDebugString event was not stack-scanned)
    #4184 frame 2  KERNEL32.DLL+0x12A26       <this module>
    #4184 frame 4  <unnamed image>+0xE5FA     <this module> (name unreadable)

    walked == false with frames == 28 is impossible on a whole Event: want_frames is
    `fatal || !is_print_payload(code)`, is_print_payload(0xC0000005) is false, so an
    ACCESS_VIOLATION must have been walked and must have set walked=true. And
    image_info() sets `ours` only when `base == g_base`, so KERNEL32.DLL cannot be
    marked <this module>. Plus an fbase that produced an offset of 0xE5FA.

    That is the fingerprint of a slot read while it was being rewritten. So the
    access violation that killed the process arrived with no usable stack, and the
    diagnosis took two symbolizations from two different lines.

THE THIRD ATTEMPT, and the two before it, because the sequence is the lesson:

  1. `ready` 0 -> 2, published from inside fill_head. Torn the slot mid-TAIL: the
     reader was admitted before walked, deep and the frames existed.
  2. `ready` 0 -> 1 -> 2, published from guarded_enrich. Closed the mid-tail window
     and the #4184 tear survived, because the check and the ~20 field reads after it
     are not one operation: a slot recycled for the NEXT event between the check and
     the reads still tore. Two null checks in a row are not a lock.
  3. `ready` as a cheap gate plus `gen` as a seqlock, with the Event copied and
     re-validated. This one.

So the guards here are not decoration. Each of the three claims is checkable, and
each was checkable before it was implemented and was wrong anyway.

WHAT THESE TESTS ARE. Two kinds, and the distinction is stated rather than blurred.
The `TestReadyMeansComplete` class is SOURCE-SHAPE: comments are stripped before
every match, because a protocol described at length directly above the code
implementing it would otherwise be matchable by its own prose. The
`TestSnapshotRejectsATornCopy` class COMPILES the shipped `snapshot_event` against a
stand-in Slot whose copy operator runs a writer midway through, which is the only
honest way to test a seqlock: a threading test would be flaky, and a flaky check in
this repo is worse than no check, because a check that fails a green tree teaches its
reader to re-run it.

    tools/tests/test_crash_probe_origin_histogram.py is the sibling for the
    exception-origin table; the MSVC discovery helpers come from
    tools/tests/test_zone_site_expansion.py.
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
    """Source with both comment forms removed.

    Mandatory rather than stylistic. A checker that can be satisfied by a comment is
    not a checker, and this file's subject is a protocol described at length in the
    comment directly above the code implementing it -- an unstripped search would find
    `gen.fetch_add` in the prose first and pass against code that never commits.
    """
    return _LINE.sub("", _BLOCK.sub("", src))


def extract_fn(src, signature):
    """Brace-balanced body starting at `signature`, from comment-stripped text.

    On stripped text, because a brace inside a comment would otherwise end the
    function early and the result would be a fragment that compiles for the wrong
    reason.
    """
    start = src.find(signature)
    if start < 0:
        raise AssertionError(f"{signature!r} not found in crash_probe.h")
    open_at = src.find("{", start)
    if open_at < 0:
        raise AssertionError(f"no opening brace after {signature!r}")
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


class TestReadyMeansComplete(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        raw = PROBE.read_text(encoding="utf-8-sig")
        cls.raw = raw
        cls.src = strip_comments(raw)
        cls.head = extract_fn(cls.src, "inline void fill_head(")
        cls.capture = extract_fn(cls.src, "inline uint32_t capture_head(")
        cls.enrich = extract_fn(cls.src, "inline bool guarded_enrich(")
        cls.snapshot = extract_fn(cls.src, "inline bool snapshot_event(")

    # -- the head owns no publication state ---------------------------------

    def test_fill_head_publishes_nothing(self):
        """fill_head must not touch ready or gen at all.

        It is documented as the half that cannot fail. Every cross-cutting concern
        it carries is a chance of it being the thing that changes one, and both of
        the earlier attempts put the publication stores in here.
        """
        for word in ("ready", "gen"):
            self.assertNotRegex(
                self.head, rf"\b{word}\.(store|load|fetch_add)",
                f"fill_head touches {word}, so the publication protocol is split "
                f"across two functions and cannot be read in one place")

    def test_fill_head_clears_the_two_tail_written_flags(self):
        """walked and deep are written by the tail, so the head must clear them.

        Without this a head-only capture inherits them from the slot's previous
        occupant, and the report says "scan of stack words, 0 skipped" about a stack
        nobody looked at.
        """
        for field in ("walked", "deep"):
            self.assertRegex(
                self.head, rf"e\.{field}\s*=\s*false",
                f"fill_head does not clear e.{field}, so a head-only capture "
                f"inherits it from the ring slot's previous occupant")

    # -- the two publication points -----------------------------------------

    def test_capture_head_marks_the_slot_in_flight_before_it_writes(self):
        """gen goes odd FIRST, or a reader can copy a slot that is already stale.

        Order is the whole mechanism: odd means "a write is in flight", so it has to
        be visible before any field moves. ready 0 then 1 brackets the head write.
        """
        gen_odd = self.capture.find("gen.fetch_add(1")
        ready_zero = self.capture.find("ready.store(0")
        head = self.capture.find("fill_head(")
        ready_one = self.capture.find("ready.store(1")
        for name, at in (("gen.fetch_add(1", gen_odd), ("ready.store(0", ready_zero),
                         ("fill_head(", head), ("ready.store(1", ready_one)):
            self.assertNotEqual(at, -1, f"capture_head no longer does {name}")
        self.assertLess(gen_odd, ready_zero,
                        "the slot is not marked in-flight until after it was claimed")
        self.assertLess(ready_zero, head,
                        "ready is published as claimed after the head was written")
        self.assertLess(head, ready_one,
                        "ready is published as head-written before the head exists")

    def test_guarded_enrich_commits_last_and_on_both_arms(self):
        """ready 2 then gen even, after the __except, so the tail's failure still lands.

        A tail that faults leaves a usable head. If the slot stayed mid-write the
        reader would discard it and the event would be lost entirely, which is the
        inversion of the 2026-10-03 lesson this probe already records: losing the
        record is worse than losing the enrichment.
        """
        walk = self.enrich.find("fill_frames(e, sp")
        handler = self.enrich.find("EXCEPTION_EXECUTE_HANDLER")
        ready_two = self.enrich.find("slot.ready.store(2")
        # `slot.`, not `gen.`: the pinned block earlier in this same function also
        # commits a gen, and matching the bare word would find THAT one and pass on
        # the wrong store.
        commit = self.enrich.find("slot.gen.fetch_add(1")
        for name, at in (("fill_frames(e, sp", walk),
                         ("EXCEPTION_EXECUTE_HANDLER", handler),
                         ("ready.store(2", ready_two), ("gen.fetch_add(1", commit)):
            self.assertNotEqual(at, -1, f"guarded_enrich no longer does {name}")
        self.assertLess(walk, ready_two,
                        "ready=2 is published before the walk finished")
        self.assertLess(handler, ready_two,
                        "ready=2 is published INSIDE the __try, so a tail that "
                        "faults strands the head and the event is never reported")
        self.assertLess(ready_two, commit,
                        "gen is committed before ready=2, so the commit is not the "
                        "last store and a reader can accept a slot whose tail is "
                        "still being written")

    # -- why gen exists at all ----------------------------------------------

    def test_event_holds_no_atomics(self):
        """Event must be trivially copyable, or the seqlock's copy is not correct.

        `out = slot.e` is only safe because it is the compiler-generated copy. Put a
        std::atomic back inside Event and that assignment stops compiling -- which is
        the intended outcome, because the alternative is a hand-written copy ctor that
        silently forgets any field added to Event in future, and a snapshot that
        quietly loses it. This test asserts the property that makes the copy complete
        by construction rather than by someone's memory.
        """
        body = extract_fn(self.src, "struct Event {")
        self.assertNotIn(
            "std::atomic", body,
            "Event holds an atomic, so `out = slot.e` is not the compiler-generated "
            "copy and snapshot_event can no longer be correct by construction")

    def test_snapshot_event_revalidates_after_the_copy(self):
        """The post-copy re-read is the seqlock. Without it there is no seqlock.

        A flag would fail here: a writer that ran entirely between the pre-check and
        the re-check would put the flag back where it started. Incrementing gen means
        any write at all changes it.
        """
        copy = self.snapshot.find("out = ")
        self.assertNotEqual(copy, -1, "snapshot_event never copies the Event")
        after = self.snapshot[copy:]
        self.assertRegex(
            after, r"gen\.load\([^)]*\)\s*!=\s*g0",
            "snapshot_event does not re-read gen after the copy, so a slot rewritten "
            "during the copy is accepted")
        self.assertRegex(
            after, r"out\.seq\s*!=\s*expectSeq",
            "snapshot_event does not re-check seq after the copy, so a slot whose "
            "seq changed mid-copy is accepted")

    def test_every_ring_reader_goes_through_the_snapshot(self):
        """No reader may touch a slot's Event in place.

        One reader left reading live fields is one reader that can print a torn
        record, and the reader that matters is whichever one nobody re-checked.
        """
        for pattern, why in (
            (r"const\s+Event\s*&\s*\w+\s*=\s*g_ring\[", "binds a live ring Event"),
            (r"g_ring\[[^\]]*\]\.\w", "reads a field of a live ring Event"),
            (r"const\s+Event\s*&\s*\w+\s*=\s*g_pinned\b", "binds the pinned Event"),
        ):
            hit = re.search(pattern, self.src)
            # Built conditionally: an f-string referencing hit.group() is evaluated
            # even when the assertion is about to PASS, which is its own small
            # version of the checker-that-cannot-fail.
            self.assertIsNone(
                hit, "a reader bypasses snapshot_event"
                if hit is None else
                f"a reader ({why}) at {hit.group(0)!r} bypasses snapshot_event")

    def test_there_are_exactly_two_committers(self):
        """Every writer of the commit must be accounted for.

        `gen` even is the single word that publishes a slot, so a writer of it that
        nobody reviewed is a reader's trust handed to an unexamined hand.
        """
        committers = sorted(set(re.findall(r"(\w+)\.gen\.fetch_add\(1", self.src)))
        self.assertEqual(
            committers, ["g_pinned", "s", "slot"],
            f"unexpected set of gen commit sites: {committers}")

    def test_this_class_is_source_shape_and_says_so(self):
        """If these ever stop being source checks, the docstring must change too."""
        self.assertIn(
            "SOURCE-SHAPE", Path(__file__).read_text(encoding="utf-8-sig"),
            "the module docstring no longer states what these tests actually check")


# ---------------------------------------------------------------------------
# The compiled half: does snapshot_event actually reject a torn copy?
#
# The stand-in Event's copy operator runs a writer HALFWAY THROUGH itself, which is
# the only way to produce a genuine tear deterministically. It rewrites the source
# slot's seq and code and commits its gen, and then finishes copying -- so the
# destination holds the OLD seq/code and the NEW nframes/frames. That is a torn
# record, not a simulated one.
#
# The negative control is the pre-seqlock reader, verbatim in shape: validate ready
# and seq, then read the fields in place. On the same interleaving it accepts, and
# the fields it ends up holding disagree with the seq it validated.
# ---------------------------------------------------------------------------

SNAPSHOT_SRC = r"""
#include <cstdio>
#include <cstdint>
#include <atomic>

// Forward declaration only: Event's copy operator needs these, and Slot's definition
// needs Event's. A pointer to an incomplete type is fine, a definition is not.
struct Slot;
static Slot* g_writer = nullptr;
static bool g_fire = false;
// Deferred, not defined here: Event's operator= needs to run a writer on a Slot, and
// a Slot is not defined until after Event. A member function body is compiled as if
// after its class but NOT after later classes, so touching g_writer->e inline is a
// C2027 incomplete-type error.
static void run_writer();

struct Event {
    uint32_t seq = 0;
    uint32_t code = 0;
    uint8_t nframes = 0;
    uintptr_t frames[8] = {};

    Event() = default;

    // Stands in for Event's compiler-generated copy, plus the one thing it cannot
    // express: a writer landing midway through it.
    Event& operator=(const Event& o) {
        seq = o.seq;
        code = o.code;
        if (g_fire) run_writer();            // <-- the writer, mid-copy
        nframes = o.nframes;
        for (int i = 0; i < 8; ++i) frames[i] = o.frames[i];
        return *this;
    }
};

struct Slot {
    std::atomic<uint32_t> ready{ 0 };
    std::atomic<uint32_t> gen{ 0 };
    Event e;
};

// The writer that lands midway through a copy: it rewrites the source slot and
// commits its gen, which is exactly what makes the destination torn.
static void run_writer() {
    g_writer->e.seq = 9999;
    g_writer->e.code = 0xDEADBEEFu;
    g_writer->e.nframes = 3;
    g_writer->e.frames[0] = 0xAAAA;
    g_writer->gen.fetch_add(1, std::memory_order_acq_rel);
    g_fire = false;
}

__SNAPSHOT__

// The pre-seqlock reader, verbatim in shape: validate, then read in place. This is
// what shipped from 2026-10-03 until 2026-10-18 and it is the reason #4184 tore.
static bool old_read(const Slot& s, uint32_t expectSeq, Event& out) {
    if (s.ready.load(std::memory_order_acquire) != 2) return false;
    if (s.e.seq != expectSeq) return false;
    if (g_fire) {
        g_writer->e.seq = 9999;
        g_writer->e.code = 0xDEADBEEFu;
        g_writer->e.nframes = 3;
        g_writer->e.frames[0] = 0xAAAA;
        g_writer->gen.fetch_add(1, std::memory_order_acq_rel);
        g_fire = false;
    }
    out.seq = s.e.seq;
    out.code = s.e.code;
    out.nframes = s.e.nframes;
    for (int i = 0; i < 8; ++i) out.frames[i] = s.e.frames[i];
    return true;
}

static void settle(Slot& s, uint32_t seq, uint32_t code, uint8_t nf) {
    s.gen.fetch_add(1, std::memory_order_acq_rel);   // odd: write in flight
    s.e.seq = seq;
    s.e.code = code;
    s.e.nframes = nf;
    s.e.frames[0] = 0x1000 + nf;
    s.ready.store(1, std::memory_order_release);
    s.ready.store(2, std::memory_order_release);
    s.gen.fetch_add(1, std::memory_order_release);   // even: settled
}

int main() {
    Slot s;
    g_writer = &s;

    // 1. Settled slot, nobody wrote: accepted, and the copy is intact.
    settle(s, 42, 0xC0000005u, 7);
    { Event out; g_fire = false;
      const bool ok = snapshot_event(s, 42, out);
      std::printf("s1_ok   : %d\n", ok ? 1 : 0);
      std::printf("s1_intact: %d\n", (out.seq == 42 && out.code == 0xC0000005u
                                      && out.nframes == 7 && out.frames[0] == 0x1007) ? 1 : 0); }

    // 2. A writer holds the slot (gen odd): refused.
    s.gen.fetch_add(1, std::memory_order_acq_rel);
    { Event out; std::printf("s2_refused: %d\n", snapshot_event(s, 42, out) ? 0 : 1); }
    s.gen.fetch_add(1, std::memory_order_release);

    // 3. Slot holds a different sequence: refused.
    { Event out; std::printf("s3_refused: %d\n", snapshot_event(s, 41, out) ? 0 : 1); }

    // 4. THE CASE: settled, correct seq, but a writer runs during the copy.
    settle(s, 42, 0xC0000005u, 7);
    { Event out; g_fire = true;
      const bool ok = snapshot_event(s, 42, out);
      std::printf("s4_refused: %d\n", ok ? 0 : 1);
      std::printf("s4_tornseq: %d\n", (out.seq != 42 || out.code != 0xC0000005u
                                       || out.nframes != 3 || out.frames[0] != 0xAAAA) ? 1 : 0); }

    // 5. The same interleaving through the pre-seqlock reader. It ACCEPTS, and what
    //    it accepts disagrees with the seq it validated -- which is the #4184 shape.
    settle(s, 42, 0xC0000005u, 7);
    { Event out; g_fire = true;
      const bool ok = old_read(s, 42, out);
      std::printf("s5_accepted: %d\n", ok ? 1 : 0);
      std::printf("s5_mismatch: %d\n", (out.seq != 42 || out.code != 0xC0000005u) ? 1 : 0); }

    return 0;
}
"""


def build_snapshot(snapshot, label):
    src = SNAPSHOT_SRC.replace("__SNAPSHOT__", snapshot)
    with tempfile.TemporaryDirectory() as tmp:
        cpp = Path(tmp) / "snap.cpp"
        cpp.write_text(src, encoding="utf-8")
        exe = Path(tmp) / "snap.exe"
        vcvars = find_vcvars64()
        build = subprocess.run(
            [find_cl(msvc_env(vcvars)), "/nologo", "/EHsc", "/std:c++17", "/W3",
             f"/Fe:{exe}", f"/Fo{Path(tmp) / 'snap.obj'}", str(cpp)],
            capture_output=True, text=True, cwd=tmp, timeout=180, env=msvc_env(vcvars),
        )
        if build.returncode != 0 or not exe.exists():
            raise AssertionError(
                f"[{label}] snapshot harness did not build:\n{build.stdout}\n{build.stderr}")
        run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=TIMEOUT_S)
        return run.stdout, run.returncode


def parse(out):
    vals = {}
    for line in out.splitlines():
        if ":" in line:
            k, v = line.split(":", 1)
            vals[k.strip()] = v.strip()
    return vals


class TestSnapshotRejectsATornCopy(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        raw = PROBE.read_text(encoding="utf-8-sig")
        cls.src = strip_comments(raw)
        cls.snapshot = extract_fn(cls.src, "inline bool snapshot_event(")

    def test_a_settled_slot_is_accepted_and_copied_intact(self):
        out, code = build_snapshot(self.snapshot, "shipped")
        v = parse(out)
        for line in out.splitlines():
            print("   ", line)
        self.assertEqual(code, 0, f"the harness did not run:\n{out}")
        self.assertEqual(v["s1_ok"], "1", f"a settled slot was refused:\n{out}")
        self.assertEqual(
            v["s1_intact"], "1",
            "the accepted copy did not carry every field across, so snapshot_event "
            f"is copying something other than the whole Event:\n{out}")

    def test_in_flight_and_wrong_sequence_are_both_refused(self):
        out, _ = build_snapshot(self.snapshot, "shipped")
        v = parse(out)
        for line in out.splitlines():
            print("   ", line)
        self.assertEqual(
            v["s2_refused"], "1",
            "snapshot_event accepted a slot with an odd gen, i.e. one a writer is "
            f"actively filling:\n{out}")
        self.assertEqual(
            v["s3_refused"], "1",
            "snapshot_event accepted a slot holding a different sequence:\n{out}")

    def test_a_writer_during_the_copy_is_refused_even_though_the_copy_tore(self):
        """The whole mechanism, and the reason it is a seqlock and not a flag.

        The destination really does hold a torn record here -- old seq and code with
        the new nframes and frames -- so the refusal cannot be coming from the copy
        happening to be atomic. It comes from the post-copy re-read of gen, and
        scenario 4's `s4_tornseq` line is what proves the tear was real.
        """
        out, _ = build_snapshot(self.snapshot, "shipped")
        v = parse(out)
        for line in out.splitlines():
            print("   ", line)
        self.assertEqual(
            v["s4_tornseq"], "0",
            f"the harness did not actually produce a torn copy, so the refusal in "
            f"s4 proves nothing:\n{out}")
        self.assertEqual(
            v["s4_refused"], "1",
            "snapshot_event ACCEPTED a slot that was rewritten while it was copying "
            "it. That is the #4184 tear, and it is the fault this whole protocol "
            f"exists to prevent:\n{out}")

    def test_negative_control_the_pre_seqlock_reader_accepts_the_torn_slot(self):
        """The old reader must fail scenario 5, or nothing above is a real test.

        Without this, s4 could be passing because the harness never built a torn
        copy -- which is exactly the checker-that-cannot-fail shape this project keeps
        getting bitten by.
        """
        out, _ = build_snapshot(self.snapshot, "shipped")
        v = parse(out)
        for line in out.splitlines():
            print("   ", line)
        self.assertEqual(
            v["s5_accepted"], "1",
            "the pre-seqlock reader REFUSED the torn slot, so the seqlock is not "
            f"what rejects it and scenario 4 tests nothing:\n{out}")
        self.assertEqual(
            v["s5_mismatch"], "1",
            "the pre-seqlock reader accepted fields that agree with the sequence it "
            f"validated, so the interleaving was not actually torn:\n{out}")


if __name__ == "__main__":
    unittest.main()