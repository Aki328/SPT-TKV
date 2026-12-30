// The deep walk's general frame list must stay inside its array.
//
// TWO DEFECTS, ONE CASE
//
// 1. THE UNBOUNDED GENERAL LIST.
//
// `fill_frames()` collects code frames into Event::frames[], whose size is
// kFramesPerEvent (24). Nothing else bounds the index into it. The only bound
// was the loop TERMINATOR:
//
//     if (deep ? (frames_filled && ours_filled) : frames_filled) break;
//
// In the DEEP walk the loop only stops when BOTH budgets are full. `ours` --
// the count of frames inside THIS module -- is filled on its own budget of
// kOurFrames (12), and a stack that does not carry twelve of our own frames
// never fills it. So on a stack with more than 24 code frames and fewer than
// 12 of ours, the deep walk kept going with the index already past 24, and
// every further iteration wrote FOUR arrays one element past their end:
//
//     e.frames[e.nframes] = value;                  // 24 entries
//     e.slot[e.nframes] = ...;                      // 24 entries
//     e.fbase[e.nframes] = cached.base;             // 24 entries
//     e.frame_ours[e.nframes] = cached.ours ? 1:0; // 24 entries
//
// That is not a wrong number in a report. It is a write past the end of a
// 656-byte struct that lives in .bss, and it is a write past the end of the
// SLOT, because Event is the last member of Slot and the slots are adjacent
// in an array. So the overflow lands in the NEXT slot's publication state.
//
// Measured on this case with the bound removed: the walk wrote fbase[27] at
// Event offset 528 -- which is `deep` (528), `walked` (529) and `nours`
// (530). The event came back claiming it had not been walked, and carrying a
// `nours` of 127, which is byte 2 of an image base. And that corrupted
// `nours` then satisfied the loop's own `ours_filled` terminator, so the
// walk stopped at 28 frames instead of running to the end of the window --
// the overflow corrupted the loop that was running it.
//
// The evidence that this was not theoretical: the report for event #4184
// (2026-10-18 19:07, pid 15076 -- the access violation that killed the
// process) said "frames=28". frames[] holds 24. The report also showed
// "<this module>" against KERNEL32.DLL and an fbase of
// "<unnamed image>+0xF6E876F10461555F" -- impossible on a whole Event, and
// exactly what a neighbouring slot's contents look like when they are read as
// this one's.
//
// 2. THE CACHE THAT LOST THE FRAMES.
//
// image_info() used to zero its output on the way in, so a FAILED parse left
// the caller's ImageInfo empty. fill_frames() caches that ImageInfo and
// re-parses only when the image base changes, so a failed parse left the
// cache empty while the cached base still named the image -- and every
// remaining frame in that image was then range-checked against an empty one
// and silently counted as "not in any image" instead.
//
// It is not a rare shape. image_info() fails for any allocation that does not
// begin with a PE header: a heap block, a JIT region, and the manually-mapped
// image this project ships, whose DOS and NT headers were never copied. So
// the first non-image word on the stack was enough to cost every frame after
// it in the same image. Measured on this case before the fix: the walk found
// FIVE frames out of the 64 code words on the stack. After the fix: it found
// all of them.
//
// WHY THE STACK IS BUILT HERE
//
// The overflow needs a stack with more code frames than the general list can
// hold, and fewer than twelve of ours. Both are arranged here:
//
//   * more than 24 code frames -- a block of code addresses is put on the
//     stack, because the walk counts a stack WORD as a frame when it is a
//     code address in a mapped image. A block is used rather than a
//     recursion because a block's size is exact: a recursion's depends on
//     the compiler's frame layout, and a case whose threshold moves with the
//     optimiser is a case that stops testing anything;
//   * fewer than 12 of ours -- the probe decides "this frame is ours" by
//     comparing the frame's image base against g_base, and g_base is set by
//     install(), which a harness case never calls. So `ours` is FALSE for
//     every frame here, `nours` stays 0, the `ours` budget never fills, and
//     the deep walk runs the whole window. That is the ordinary shape of a
//     crash in game or IL2CPP code, which is why the separate `ours` budget
//     exists -- and it is the condition that made the general list overrun.
//
// WHAT IS ASSERTED, AND WHY EACH ONE CAN FAIL
//
//   1. The deep capture really happened and reads back through the shipped
//      reader (snapshot_event). Without this the rest could pass vacuously.
//   2. nframes <= kFramesPerEvent. The invariant: the count of collected
//      frames never exceeds the size of the array they were collected into.
//   3. nframes == kFramesPerEvent EXACTLY, not merely <=. This is what makes
//      (2) a statement about the cap rather than about a short stack: the
//      walk had 64 code words available and the list may keep 24, so the
//      list must have stopped at the cap. It is also what covers defect 2:
//      with the cache losing the frames, the walk finds five and this fails.
//   4. nours == 0, which is the precondition the whole case rests on and
//      the reason the deep walk runs past the general budget.
//   5. deep and walked are still true on the event that came back. These are
//      at Event offsets 528 and 529 -- inside the region the overflow wrote.
//      A capture cannot unset them; only the overflow can.
//   6. EVERY slot's `ready` flag is still 0, 1 or 2. This is the direct
//      memory check rather than a proxy for one: `ready` is a uint32 at the
//      front of a Slot, and the overflow lands in the next Slot, so a stack
//      address written over a neighbour's flag leaves it as something that is
//      not 0, 1 or 2. The protocol defines exactly those three values, so
//      this asserts a property of the publication protocol and not a
//      particular struct layout.
//   7. A FAILED image_info() leaves the caller's ImageInfo untouched. This
//      is defect 2 checked directly, at the function that has the bug, so it
//      does not depend on the stack happening to contain a non-image word
//      between two frames of the same image -- which is why it is a separate
//      assertion and not folded into (3). With the zeroing restored, the
//      block of code words below is still found (they are all one image, so
//      the cache is set once and stays), and only (7) goes red.
//   8. The PINNED event, which does the same deep walk, is published, is
//      settled, and its own frame list is inside its array.
//
// The negative control for all of it is the fixes themselves: delete the
// `if (e.nframes < kFramesPerEvent)` guard, and this case fails on (2), (3),
// (4) and (5); restore the zeroing of the ImageInfo inside image_info(), and
// it fails on (7). Both were run, and both name the right thing.

#include "../../TarkovAddons/util/crash_probe.h"

#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <windows.h>

static int g_failures = 0;
static void check(bool cond, const char* what) {
    std::printf(cond ? "  [PASS] %s\n" : "  [FAIL] %s\n", what);
    if (!cond) ++g_failures;
}

// The payload every capture below carries. Static so the pointer stays valid
// for the whole run.
static const char kPayload[] = "deep walk bounds: this string must survive the walk";

// A sink, so the address-taking function below is not a leaf.
//
// RtlLookupFunctionEntry -- which is how the walk decides whether a word is
// code -- finds a function's unwind record, and a linker emits no record for
// a function the optimizer gave no frame. So the address this case puts on
// the stack has to belong to a function that HAS a frame, or every word
// holding it is rejected as data and the case measures nothing.
//
// Measured, twice: a target whose only body was a call was turned into a
// tail call and got no record; a target with a single volatile int was given
// no record either. The 256-byte volatile pad below is what settles it --
// the frame is too big to optimise away, so the record exists.
//
// The address of capture_fatal() would serve too (it carries a CONTEXT, which
// is 1.2 KB of frame), but a dedicated target keeps the thing being pointed
// at independent of the size of the capture's own frame.
static volatile int g_sink = 0;
__declspec(noinline) static void code_word_leaf(int x) { g_sink += x; }
__declspec(noinline) static void code_word_target(int x) {
    volatile char pad[256];
    pad[0] = static_cast<char>(x);
    code_word_leaf(pad[0]);
}

// How many code addresses to put on the stack. More than kFramesPerEvent by
// a wide margin, and more than the 44 that are needed for the overflow to
// reach the NEXT slot's `ready` flag -- so assertion (6) has something to
// bite on.
constexpr int kCodeWords = 64;

// Capture through the REAL wiring. fatal=true is what makes the walk DEEP:
// capture_and_maybe_report passes `fatal` through as the `deep` argument to
// guarded_enrich, so the deep terminator -- the one that only stops when both
// budgets are full -- is the one under test.
//
// fatal=true also calls report_fatal(), which in this harness writes through
// emit() with no log open. That is a no-op, not a side effect: the existing
// print_capture_policy case already drives the same path.
//
// noinline, and not for tidiness. A CONTEXT is ~1.2 KB, and if this function
// were inlined into a caller that also carried one then every frame of that
// caller would be 1.2 KB bigger -- and the walk's own window is 16 KB, so
// the frames would fall out of it and the case would be measuring a short
// stack while claiming to measure a deep one.
__declspec(noinline) static void capture_fatal() {
    // The code addresses. volatile on the ELEMENTS, so every store is a
    // real store into this frame and the compiler cannot keep the block in
    // registers or shorten it.
    void* volatile code_words[kCodeWords];
    for (int i = 0; i < kCodeWords; ++i) {
        code_words[i] = reinterpret_cast<void*>(&code_word_target);
    }

    EXCEPTION_RECORD rec{};
    rec.ExceptionCode = 0xC0000005u;
    rec.ExceptionAddress = reinterpret_cast<void*>(&capture_fatal);
    rec.NumberParameters = 2;
    rec.ExceptionInformation[0] = sizeof(kPayload);  // {length, pointer}: measured order
    rec.ExceptionInformation[1] = reinterpret_cast<ULONG_PTR>(kPayload);
    CONTEXT ctx{};
    RtlCaptureContext(&ctx);
    crash_probe::capture_and_maybe_report(&rec, &ctx, static_cast<uintptr_t>(ctx.Rsp),
                                          "harness", /*fatal=*/true, /*confirmed=*/false);
}

// The event with sequence number `seq`, read the way a REPORT reads it.
static bool ring_event(uint32_t seq, crash_probe::Event& out) {
    const crash_probe::Slot& slot = crash_probe::g_ring[seq % crash_probe::kRing];
    if (slot.ready.load(std::memory_order_acquire) != 2) return false;
    return crash_probe::snapshot_event(slot, seq, out);
}

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("deep walk bounds\n");

    std::printf("  a failed image_info must not touch the caller's ImageInfo\n");
    {
        // A heap block: an allocation that does not begin with a PE header,
        // which is exactly what image_info() is asked to parse and refuses.
        void* heap = std::malloc(4096);
        if (!heap) {
            std::printf("         [FAIL] could not allocate a heap block\n");
            ++g_failures;
        } else {
            MEMORY_BASIC_INFORMATION mbi{};
            const uintptr_t heap_base =
                VirtualQuery(heap, &mbi, sizeof(mbi)) == sizeof(mbi)
                    ? reinterpret_cast<uintptr_t>(mbi.AllocationBase)
                    : 0;
            crash_probe::ImageInfo info{};
            info.base = 0x1122334455667788ull;
            info.size = 0x99AABBCCull;
            info.ours = true;
            const bool parsed = crash_probe::image_info(heap_base, info);
            check(!parsed, "image_info() refuses an allocation with no PE header");
            check(info.base == 0x1122334455667788ull && info.size == 0x99AABBCCull
                      && info.ours,
                  "and it leaves the caller's ImageInfo untouched -- otherwise the walk's "
                  "cache goes empty and every later frame in that image is lost");
            std::free(heap);
        }
    }

    const uint32_t seq = crash_probe::g_seq.load(std::memory_order_relaxed);
    capture_fatal();

    crash_probe::Event e{};
    const bool have = ring_event(seq, e);
    check(have, "the deep capture was captured into the ring and reads back");
    if (have) {
        check(e.nframes <= crash_probe::kFramesPerEvent,
              "the general frame list is inside its array");
        if (e.nframes != crash_probe::kFramesPerEvent) {
            std::printf("         nframes=%u, the array holds %d\n",
                        unsigned(e.nframes), crash_probe::kFramesPerEvent);
        }
        check(e.nframes == crash_probe::kFramesPerEvent,
              "the general frame list stopped at exactly the cap -- the stack carried "
              "more code words than the list may keep, so this is the cap and not a "
              "short stack");
        check(e.nours == 0,
              "no frames of ours: this executable is not the probe's module, so the "
              "`ours` budget never fills -- which is the condition that makes the deep "
              "walk run past the general budget");
        check(e.deep && e.walked,
              "the event still says it was walked DEEP -- `deep` and `walked` sit at "
              "the Event offsets the overflow wrote, and a capture cannot unset them");
    }

    std::printf("  the publication state every slot must still be in\n");
    {
        bool ready_ok = true;
        int bad = -1;
        uint32_t bad_value = 0;
        for (int i = 0; i < crash_probe::kRing; ++i) {
            const uint32_t r = crash_probe::g_ring[i].ready.load(std::memory_order_relaxed);
            if (r > 2) {
                ready_ok = false;
                bad = i;
                bad_value = r;
            }
        }
        check(ready_ok, "every ring slot's ready flag is still 0, 1 or 2 -- nothing "
                        "wrote past an Event into the next slot");
        if (!ready_ok) {
            std::printf("         slot %d has ready=%u\n", bad, bad_value);
        }
    }

    std::printf("  the pinned event does the same deep walk\n");
    {
        const uint32_t pinned_ready = crash_probe::g_pinned.ready.load(std::memory_order_relaxed);
        const uint32_t pinned_gen = crash_probe::g_pinned.gen.load(std::memory_order_relaxed);
        check(pinned_ready == 2,
              "the pinned first event is published -- ready == 2");
        check((pinned_gen & 1u) == 0,
              "the pinned slot's generation is even, i.e. settled rather than mid-write");
        check(crash_probe::g_pinned.e.nframes <= crash_probe::kFramesPerEvent,
              "the pinned event's general frame list is inside its array too");
    }

    std::printf("%s (%d failure(s))\n", g_failures ? "FAILED" : "OK", g_failures);
    return g_failures ? 1 : 0;
}
