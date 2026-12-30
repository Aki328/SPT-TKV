// The capture policy for the two string-carrying print codes.
//
// THE COST THIS EXISTS FOR, measured 2026-10-10 (build/scratch_dbg/
// crashprobe_cost.cpp, direct calls into the real handler, no debugger):
//
//     0x40010006   shallow stack    788 us per event, and 1985 us behind a
//                  game-shaped one (200 junk-filled frames) -- because the VEH
//                  path captured every print with a shallow 24-frame stack scan
//                  whose output no report reads. On this delivery model every
//                  OutputDebugString raises in-process (see the gate comment at
//                  crash_probe.h's is_debugger_signalled), so a print flood
//                  pays that per event. The 2026-10-09 100%-CPU session is a
//                  print flood doing exactly this.
//     0xE06D7363   the same two shapes stay at ~790 / ~1990 us -- the control.
//
// The fix is a capture policy, not a gate: routine prints are captured by HEAD
// ONLY (histogram + ring + the {length, pointer} params, where the string
// lives), and fill_frames() is not run. `Event::walked` records which of the
// two happened, so a report can say "not scanned" instead of printing zeroes
// that read as "scanned and found nothing".
//
// WHAT THIS CASE ASSERTS, and why each one can fail:
//
//   1. is_print_payload() is exactly the two string-carrying codes. If a
//      non-print code joins it, the walk silently disappears for a fault; if a
//      print leaves it, the flood cost comes back.
//   2. THE CROSS-LINK: what handler() CONSUMES while a debugger is attached is
//      exactly what this policy defers while none is. The two decisions hang
//      off the same predicate; a divergence between them would mean a print is
//      either consumed-but-walked or searched-but-not-captured, and this is the
//      only place the equality is asserted.
//   3. A routine print reads back from the ring as walked == false, frames == 0,
//      AND with its payload intact -- param[0]/param[1] are the string's length
//      and pointer, which is what emit_debug_string() later reads. A deferral
//      that lost the string would trade one blind spot for another.
//   4. The SAME print record, marked FATAL, DOES walk: the deferral covers
//      routine traffic only. `fatal` is what the unhandled filter passes, and
//      on a machine where kernel32's frame handler does not absorb the print
//      raise, that path is real.
//   5. THE WALK IS GATED ON `fatal` ALONE, for every code, since 2026-11-02
//      (a handled managed exception raised at 2 Hz paid a 16 KB walk per raise
//      and the raid stuttered). So a routine 0xE06D7363 is NOT walked either,
//      and the same code marked FATAL is -- that pair is what proves the
//      predicate is `fatal` rather than `is_print_payload`. A direct
//      guarded_enrich() call with the walk ENABLED still finds frames on this
//      very stack, which is the negative control: it proves the empty frame
//      lists above are the policy suppressing the walk, not a stack the walk
//      could not read anyway.
//
// The ring is read directly (crash_probe::g_ring / g_seq / kRing are reachable
// through the header's anonymous namespace, the same way the gate case already
// reaches crash_probe::handler). Nothing here goes through the handler's
// disposition: capture_and_maybe_report is called directly, so this case means
// the same thing with or without a debugger attached to it.

#include "../../TarkovAddons/util/crash_probe.h"

#include <cstdio>
#include <cstring>
#include <windows.h>

static int g_failures = 0;
static void check(bool cond, const char* what) {
    std::printf(cond ? "  [PASS] %s\n" : "  [FAIL] %s\n", what);
    if (!cond) ++g_failures;
}

// The payload every print capture below carries. Static so the pointer stays
// valid for the whole run.
static const char kPayload[] = "print capture policy: this string must survive the walk";

// Capture through the REAL wiring -- capture_and_maybe_report is what both the
// VEH and the unhandled filter call, so the policy under test is the policy
// that ships, not a facsimile. `fatal=false` for routine codes is also what
// keeps this side-effect free for them; the fatal case below is documented
// where it is used.
static void capture_code(uint32_t code, bool with_payload, bool fatal) {
    EXCEPTION_RECORD rec{};
    rec.ExceptionCode = code;
    rec.ExceptionAddress = reinterpret_cast<void*>(&capture_code);
    if (with_payload) {
        rec.NumberParameters = 2;
        rec.ExceptionInformation[0] = sizeof(kPayload);  // {length, pointer}: measured order
        rec.ExceptionInformation[1] = reinterpret_cast<ULONG_PTR>(kPayload);
    }
    CONTEXT ctx{};
    RtlCaptureContext(&ctx);
    crash_probe::capture_and_maybe_report(&rec, &ctx, static_cast<uintptr_t>(ctx.Rsp),
                                          "harness", fatal, /*confirmed=*/false);
}

// The event with sequence number `seq`, read the way a REPORT reads it.
//
// The ring is a Slot[] since the seqlock landed, not an Event[]: the record
// lives inside a Slot, and the only way to copy a slot that might be being
// rewritten is snapshot_event(), which is what emit_ring() and the pinned
// reader both call. The previous version of this helper read slot.e in place
// and checked a `ready` flag that has since moved out of Event and into Slot
// -- which is the torn read the seqlock exists to prevent, so the case now
// goes through the shipped reader rather than a facsimile of it.
//
// Single-threaded here, so a false means the test itself is broken, which must
// fail rather than silently skip the assertions.
static bool ring_event(uint32_t seq, crash_probe::Event& out) {
    const crash_probe::Slot& slot = crash_probe::g_ring[seq % crash_probe::kRing];
    if (slot.ready.load(std::memory_order_acquire) != 2) return false;
    return crash_probe::snapshot_event(slot, seq, out);
}

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("print capture policy\n");

    std::printf("  is_print_payload: exactly the two string-carrying codes\n");
    check(crash_probe::is_print_payload(0x40010006u),
          "0x40010006 DBG_PRINTEXCEPTION_C IS a print payload");
    check(crash_probe::is_print_payload(0x4001000Au),
          "0x4001000A DBG_PRINTEXCEPTION_WIDE_C IS a print payload");
    check(!crash_probe::is_print_payload(0x40010007u),
          "0x40010007 DBG_RIPEXCEPTION is NOT (it carries no string)");
    check(!crash_probe::is_print_payload(0x80000003u),
          "0x80000003 BREAKPOINT is NOT");
    check(!crash_probe::is_print_payload(0xE06D7363u),
          "0xE06D7363 C++ throw is NOT");
    check(!crash_probe::is_print_payload(0xC0000005u),
          "0xC0000005 ACCESS_VIOLATION is NOT");

    {
        // The cross-link to the gate: consumed == attached && print payload. The
        // gate case asserts each disposition separately; THIS asserts they are
        // the same set, which is the property a later edit could break while
        // both individual tests stay green.
        bool linked = true;
        for (uint32_t code : { 0x40010006u, 0x4001000Au, 0x40010007u, 0x80000003u,
                               0x80000004u, 0xE06D7363u, 0xC0000005u, 0xDEADBEEFu }) {
            if (crash_probe::debugger_gate_consumes(code, /*attached=*/true) !=
                crash_probe::is_print_payload(code))
                linked = false;
        }
        check(linked, "the set handler() consumes while attached IS the set this "
                      "policy defers with no debugger");
    }

    std::printf("  a routine print: head-only, payload intact\n");
    const uint32_t seq_print = crash_probe::g_seq.load(std::memory_order_relaxed);
    capture_code(0x40010006u, /*with_payload=*/true, /*fatal=*/false);
    crash_probe::Event e{};
    const bool have_print = ring_event(seq_print, e);
    check(have_print, "the print event was captured into the ring");
    if (have_print) {
        check(!e.walked, "print event: walked == false -- fill_frames did NOT run");
        check(e.nframes == 0 && e.ndata == 0 && e.nout == 0,
              "print event: no frame bookkeeping, so the report can say 'not scanned'");
        check(e.param[0] == sizeof(kPayload) &&
              e.param[1] == reinterpret_cast<uintptr_t>(kPayload),
              "print event: {length, pointer} captured at head time -- the string "
              "survives the deferral, which is where emit_debug_string reads it");
        check(e.tid == GetCurrentThreadId(), "print event: tid captured");
        check(e.code == 0x40010006u, "print event: code captured");
    }

    std::printf("  a routine C++ throw: head-only too, since the 2026-11-02 lag fix\n");
    const uint32_t seq_throw = crash_probe::g_seq.load(std::memory_order_relaxed);
    capture_code(0xE06D7363u, /*with_payload=*/false, /*fatal=*/false);
    crash_probe::Event t{};
    const bool have_throw = ring_event(seq_throw, t);
    check(have_throw, "the throw event was captured into the ring");
    if (have_throw) {
        check(!t.walked,
              "0xE06D7363 routine: walked == false -- the walk is gated on `fatal`, "
              "not on the code (2026-11-02: a 2 Hz handled exception cost a 16 KB "
              "walk per raise and the raid stuttered)");
        check(t.nframes == 0,
              "0xE06D7363 routine: no frames collected -- and the report must say "
              "'not scanned' rather than print a zero count");
    }

    std::printf("  the control: the SAME throw, marked FATAL, does walk this stack\n");
    const uint32_t seq_throw_fatal = crash_probe::g_seq.load(std::memory_order_relaxed);
    capture_code(0xE06D7363u, /*with_payload=*/false, /*fatal=*/true);
    crash_probe::Event tf{};
    const bool have_throw_fatal = ring_event(seq_throw_fatal, tf);
    check(have_throw_fatal, "the fatal throw event was captured into the ring");
    if (have_throw_fatal) {
        check(tf.walked,
              "FATAL 0xE06D7363: walked == true -- a reportable event is walked, "
              "whatever its code");
        check(tf.nframes > 0,
              "FATAL 0xE06D7363: the scan FOUND code frames on this stack -- so the "
              "routine throw's empty list is the policy, not an unreadable stack");
    }

    std::printf("  the same print, FATAL: walks (routine traffic only is deferred)\n");
    // fatal=true means "report this now": capture_and_maybe_report forwards that
    // to report_fatal(), which in this harness writes through emit() with no log
    // open -- a no-op, not a side effect. This is the disposition the unhandled
    // filter passes, and the assertion is that it wins over the print policy.
    const uint32_t seq_fatal = crash_probe::g_seq.load(std::memory_order_relaxed);
    capture_code(0x40010006u, /*with_payload=*/true, /*fatal=*/true);
    crash_probe::Event f{};
    const bool have_fatal = ring_event(seq_fatal, f);
    check(have_fatal, "the fatal print event was captured into the ring");
    if (have_fatal) {
        check(f.walked, "FATAL print: walked == true -- the deferral covers routine traffic only");
        check(f.deep, "FATAL print: deep == true -- a reported event keeps the full walk");
        check(f.nframes > 0, "FATAL print: frames were collected for the report");
    }

    std::printf("  negative control: the walk, when asked for, DOES produce frames\n");
    {
        // The same print record, the same stack, but with_frames=true passed
        // straight into guarded_enrich -- the exact call capture_and_maybe_report
        // made before 2026-10-10. If this finds nothing, assertion (3)'s
        // walked==false proves nothing (an unreadable stack would also give
        // frames=0), and this case must fail rather than pass vacuously.
        //
        // The slot is claimed the way capture_head() claims one -- gen odd,
        // ready 0, head written, ready 1 -- so the control runs against a slot
        // in the state production puts it in rather than against one that was
        // never claimed at all. A never-claimed slot is not a state the code
        // ever produces, and testing one would test a fiction.
        EXCEPTION_RECORD rec{};
        rec.ExceptionCode = 0x40010006u;
        rec.ExceptionAddress = reinterpret_cast<void*>(&capture_code);
        rec.NumberParameters = 2;
        rec.ExceptionInformation[0] = sizeof(kPayload);
        rec.ExceptionInformation[1] = reinterpret_cast<ULONG_PTR>(kPayload);
        CONTEXT ctx{};
        RtlCaptureContext(&ctx);
        const uintptr_t sp = static_cast<uintptr_t>(ctx.Rsp);

        // A sequence number that cannot collide with a real one: the ring's
        // sequence numbers start at 0, and this slot is not in the ring.
        constexpr uint32_t kControlSeq = 0xFFFFFFFEu;

        crash_probe::Slot control;
        control.gen.fetch_add(1, std::memory_order_acq_rel);
        control.ready.store(0, std::memory_order_relaxed);
        crash_probe::fill_head(control.e, kControlSeq, &rec, sp, GetCurrentThreadId());
        control.ready.store(1, std::memory_order_release);
        crash_probe::guarded_enrich(&rec, control, sp, /*deep=*/false, /*with_frames=*/true);

        crash_probe::Event control_event{};
        const bool have_control =
            control.ready.load(std::memory_order_acquire) == 2 &&
            crash_probe::snapshot_event(control, kControlSeq, control_event);
        check(have_control, "control: the claimed slot settled itself and reads back");
        if (have_control) {
            check(control_event.walked,
                  "control: guarded_enrich(with_frames=true) marks the event walked");
            check(control_event.nframes > 0,
                  "control: the SAME print record with the walk enabled yields frames -- "
                  "so (3)'s empty frame list is the policy suppressing the walk");
        }
    }

    std::printf("%s (%d failure(s))\n", g_failures ? "FAILED" : "OK", g_failures);
    return g_failures ? 1 : 0;
}
