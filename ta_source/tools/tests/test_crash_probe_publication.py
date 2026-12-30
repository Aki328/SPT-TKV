"""The crash probe's publication protocol: three properties of the source.

Why this file exists
--------------------
`util/crash_probe.h` is the crash DIAGNOSTIC. It runs inside a fault handler,
it is manual-mapped, and it is the thing that has to be right when everything
else is already going wrong. Its ring was rewritten three times in a week
(the commits call them "attempt one", "attempt two", "attempt three"), and for
the whole of the third attempt the harness case that covers it did not
compile -- so none of the three was verified by anything that ran.

This file checks the three properties of that protocol that are stated in
the source's own terms rather than in its behaviour, because the behaviour
cannot be reached from a test:

  1. THE PINNED SLOT IS SETTLED ON BOTH ARMS.
     `guarded_enrich()` wraps its body in `__try`/`__except`. The ring slot is
     settled AFTER the handler, so a faulting enrichment still publishes the
     event -- the file's own rule, in its own words: "losing the record is
     worse than losing the enrichment". The PINNED slot is settled on the
     other side of that line, so a faulting pinned walk leaves the pin with
     gen ODD and ready 0, permanently, because the compare_exchange that
     claims the pin lets exactly one thread win and no other thread can take
     it afterwards. Every later report then discarded the pinned event, and
     the report silently lost "what started this".

     The pinned walk is the DEEPEST in the file -- 16 KB of stack scan on
     whichever thread raised the first exception of the run -- so it is the
     walk most likely to be the one that faults. The file records that it
     DID fault, on 2026-10-03, on the main thread with under 160 bytes of
     stack left.

  2. THE PIN IS SETTLED EXACTLY ONCE.
     The settle is now a pair of stores, and the claim is another pair. Three
     or more `g_pinned.gen.fetch_add` calls in that function would mean the
     commit point has moved, and the seqlock's parity is the whole protocol:
     odd means a write is in flight, even means settled. A second commit
     would leave the pin reading as mid-write forever.

  3. A FAILED image_info() DOES NOT TOUCH THE CALLER'S ImageInfo.
     `image_info()` used to zero its output on the way in, so a failed parse
     left the caller's copy empty. `fill_frames()` CACHES that copy and
     re-parses only when the image base changes, so a failed parse left the
     cache empty while the cached base still named the image -- and every
     remaining frame in that image was range-checked against an empty image
     and silently counted as "not in any image" instead. It is not a rare
     shape: `image_info()` fails for any allocation that does not begin with
     a PE header, which includes the manually-mapped image this project
     ships.

Why a source check and not a behaviour check
--------------------------------------------
(1) and (2) have no behaviour check because the fault they are about cannot
be produced on demand. The probe's own `__except` catches the fault, so the
only way to make the pinned walk fault is to exhaust the stack -- which
means running the test on a thread with a nearly-full stack, where the fault
may land in the caller's frame instead of inside the guarded region and take
the test process with it. A test that can crash the harness is worse than no
test, so the property is checked where it is decided instead.

(3) IS checked at runtime, by the harness case
`tools/harness/test_deep_walk_bounds.cpp`, which calls `image_info()` on a
heap block and asserts the caller's copy is untouched. It is checked here as
well because the source is what the rest of the file reasons about, and
because the two checks fail for different reasons: the runtime one needs a
heap block, this one needs the zeroing.

What this file is NOT
---------------------
It is not a substitute for running the harness. It reads the source with the
comments stripped, so it cannot be satisfied by prose -- the comment in
`image_info()` that explains the rule is not the rule. And it is a
structural check, so it says nothing about whether the walk still finds
frames: that is the harness case's job, and the harness case is what
measures the numbers.
"""

from __future__ import annotations

import re
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
HEADER = REPO / "TarkovAddons" / "util" / "crash_probe.h"


def _strip_comments_and_strings(text: str) -> str:
    """Remove comments and string/char literals, keeping the code.

    The comments come off because a checker that can pass on a comment is
    not a checker -- and this file's subject is a rule that the source
    EXPLAINS in a long comment, so a naive substring search would find the
    explanation and call it the rule. The literals come off for the same
    reason from the other side: a "//" inside a string literal would
    otherwise be read as the start of a comment and take the rest of the
    line with it.
    """
    out: list[str] = []
    i = 0
    n = len(text)
    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if ch == "/" and nxt == "/":
            while i < n and text[i] != "\n":
                i += 1
            continue
        if ch == "/" and nxt == "*":
            i += 2
            while i + 1 < n and not (text[i] == "*" and text[i + 1] == "/"):
                i += 1
            i += 2
            continue
        if ch in "\"'":
            quote = ch
            i += 1
            while i < n:
                if text[i] == "\\":
                    i += 2
                    continue
                if text[i] == quote:
                    i += 1
                    break
                i += 1
            out.append('""')
            continue
        out.append(ch)
        i += 1
    return "".join(out)


def _body_of(code: str, signature: str) -> str:
    """The brace-matched body of the function whose definition starts with `signature`."""
    start = code.find(signature)
    assert start >= 0, f"{signature} not found in the header at all"
    brace = code.find("{", start)
    assert brace >= 0, f"{signature} has no body"
    depth = 0
    for i in range(brace, len(code)):
        if code[i] == "{":
            depth += 1
        elif code[i] == "}":
            depth -= 1
            if depth == 0:
                return code[brace + 1 : i]
    raise AssertionError(f"{signature} has an unbalanced body")


def _try_block(body: str) -> str:
    """The body of the `__try` block inside `body`."""
    start = body.find("__try")
    assert start >= 0, "no __try block in the body"
    brace = body.find("{", start)
    assert brace >= 0, "the __try block has no body"
    depth = 0
    for i in range(brace, len(body)):
        if body[i] == "{":
            depth += 1
        elif body[i] == "}":
            depth -= 1
            if depth == 0:
                return body[brace + 1 : i]
    raise AssertionError("the __try block has an unbalanced body")


class TestCrashProbePublication:
    def test_the_header_is_readable(self):
        """Precondition: the file exists and the stripper found the functions.

        Without this, a regex that stopped matching would make every
        assertion below vacuous -- which is the failure this whole file
        exists against.
        """
        assert HEADER.exists(), f"{HEADER} is missing"
        code = _strip_comments_and_strings(HEADER.read_text(encoding="utf-8", errors="replace"))
        assert "guarded_enrich" in code, "guarded_enrich is not in the header"
        assert "image_info" in code, "image_info is not in the header"
        assert len(code) > 1000, (
            f"the stripped header is only {len(code)} characters; the stripper "
            "probably ate the code rather than the comments"
        )

    def test_the_pinned_slot_is_settled_outside_the_guarded_block(self):
        """The pin's settle must run on BOTH arms of the __try/__except.

        This is the check that would have caught the pinned walk leaving the
        pin unpublished when it faulted.
        """
        code = _strip_comments_and_strings(HEADER.read_text(encoding="utf-8", errors="replace"))
        body = _body_of(code, "inline bool guarded_enrich")
        try_block = _try_block(body)

        settle = "g_pinned.ready.store(2"
        assert settle in body, (
            "guarded_enrich() no longer settles the pinned slot at all -- the pin "
            "would never be published"
        )
        assert settle not in try_block, (
            "the pinned slot's settle is INSIDE the __try block. A faulting pinned "
            "walk would jump past it and leave the pin with gen ODD and ready 0, "
            "permanently -- the compare_exchange that claims the pin lets exactly "
            "one thread win, so no other thread could take it afterwards, and every "
            "later report would silently lose the first event of the run."
        )

    def test_the_pinned_slot_is_settled_exactly_once(self):
        """One claim and one commit -- two gen updates, not three.

        The seqlock's parity IS the protocol: odd means a write is in flight,
        even means settled. A third `g_pinned.gen.fetch_add` would mean the
        commit point has moved, and the pin would read as mid-write forever.
        """
        code = _strip_comments_and_strings(HEADER.read_text(encoding="utf-8", errors="replace"))
        body = _body_of(code, "inline bool guarded_enrich")
        count = body.count("g_pinned.gen.fetch_add")
        assert count == 2, (
            f"guarded_enrich() updates the pinned slot's generation {count} time(s); "
            "it must be exactly two -- one to claim it (odd) and one to commit it "
            "(even)"
        )
        assert body.count("g_pinned.ready.store(2") == 1, (
            "guarded_enrich() settles the pinned slot more than once; the second "
            "settle would make the generation odd again and the pin would read as "
            "mid-write forever"
        )

    def test_a_failed_image_info_leaves_the_callers_copy_alone(self):
        """The walk's cache must survive a failed parse.

        fill_frames() caches the ImageInfo and re-parses only when the image
        base changes. If a failed parse empties the cache while the cached
        base still names the image, every later frame in that image is
        range-checked against an empty image and lost.
        """
        code = _strip_comments_and_strings(HEADER.read_text(encoding="utf-8", errors="replace"))
        body = _body_of(code, "inline bool image_info")
        assert "out = ImageInfo{}" not in body, (
            "image_info() zeroes the caller's ImageInfo on the way in, so a FAILED "
            "parse leaves it empty. fill_frames() caches that copy and re-parses "
            "only when the image base changes, so the cache goes empty while the "
            "cached base still names the image, and every remaining frame in that "
            "image is then counted as 'not in any image' and lost. Build the "
            "ImageInfo locally and publish it only on success."
        )
        # The positive half: the fields are still all assigned before the
        # function returns true.
        for field in ("tmp.base =", "tmp.size =", "tmp.ours ="):
            assert field in body, f"image_info() no longer assigns {field}"
        assert re.search(r"out\s*=\s*tmp\s*;", body), (
            "image_info() must publish the ImageInfo it built before returning true"
        )
