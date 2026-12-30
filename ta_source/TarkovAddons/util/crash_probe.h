#pragma once

// STANDING DIAGNOSTIC -- do not remove.
//
// A crash inside this DLL leaves no evidence in tarkovaddons_log.txt beyond the
// last line that happened to be written. That leaves the crash site unrecoverable
// by inspection.
//
// WER WAS DISABLED on this machine (HKLM\...\Windows Error Reporting\Disabled = 1),
// which is why this probe was for weeks the only post-mortem artefact available.
// That premise is now STALE and is corrected here rather than left to rot: WER was
// re-enabled on 2026-10-03 and immediately paid for itself by naming the faulting
// module and offset of a crash this file had been swallowing for a month. But WER
// reports the faulting MODULE, the fault OFFSET and the THREAD -- it does not carry
// EXCEPTION_RECORD::ExceptionInformation[1], the address that was actually
// unreadable or unwritable. That single field is the whole difference between
// "somewhere in here" and a diagnosis, and it is the field this probe exists to
// print. So WER coming back does not retire the probe, it moves the weight onto it.
//
// SECOND STALE PREMISE, corrected 2026-10-04. This file also said "There is still
// no minidump either: no LocalDumps key is set, so %LOCALAPPDATA%\CrashDumps
// does not even exist." That was wrong, and wrong for a while:
//
//   HKLM\SOFTWARE\Microsoft\Windows\Windows Error Reporting\LocalDumps\EscapeFromTarkov.exe
//     DumpFolder = C:\Users\Xeon\AppData\Local\CrashDumps   DumpType = 1 (full)   DumpCount = 10
//
// with seven game dumps on disk dated 2026-10-03 19:10 onward. Full dumps, not
// minidumps.
//
// This matters more than a tidied comment. The premise is what made this file
// argue for itself as the primary post-mortem artefact, and it is not one. A dump
// carries every thread's registers and stack, the module list, AND -- the part
// that decides cases -- the process's live globals at fault time. This probe
// cannot print a register, cannot see another thread, and cannot resolve a
// pointer that was cached in .bss.
//
// Concretely, on 2026-10-04 21:24:50 this probe printed NOTHING for the crash
// that killed the process (see the note on g_reported_code), and the diagnosis
// came out of EscapeFromTarkov.exe.27516.dmp in one command: 0xC0000005,
// operation 8, execute at 0x0, thread 26620, and an unwind through
// unity::camera_fov. Nothing in the log could have produced that. The dump was
// there the whole time.
//
// So the honest ordering for the next crash is: READ THE DUMP FIRST. Use this
// file for what it is uniquely good at -- naming a fault the game's own logging
// never mentions, and surviving the cases where no dump is written (WER absent,
// DumpCount exhausted, or a fault handled before the OS sees it).
//
// It was written to find one specific null-write crash (see docs/AGENTS_TODO.md §0)
// and has outgrown it. It stays because this project builds no standalone
// executable to debug from: there is no harness that can re-run a crash on
// demand, no test that reproduces one, and no debugger attached to a live raid.
// A fault here happens once, inside a third-party process we do not control,
// and dies with the process. This VEH is one of the very few mechanisms that
// can still say anything about it afterwards. Deleting a working diagnostic
// because the crash that justified it is fixed throws away the only tool
// available for the next one.
//
// ---------------------------------------------------------------------------
// WHY IT WAS REWRITTEN -- 2026-09-30 23:24:06
// ---------------------------------------------------------------------------
//
// The previous version classified 0xE06D7363 (an MSVC C++ exception) as
// "routine, do not report", counted it in g_routine_count, and returned
// EXCEPTION_CONTINUE_SEARCH. That reasoning is correct in general -- Unity,
// IL2CPP and the CRT throw constantly and handle it themselves -- and it fixed
// a real earlier bug, where a one-shot latch was spent on a throw the game
// caught two seconds later and the probe then stayed silent through the fault
// that actually killed the process.
//
// But it has a dead end at its core, and this build hit it. Three crashes in
// one evening had code 0xE06D7363, flags 0x81 (EXCEPTION_NONCONTINUABLE), on
// the main thread, thrown from msvcp140. The probe counted all three, printed
// nothing, and the process died. The safety net could not help: the suppressed
// count was only ever printed from INSIDE the fatal branch, so a suppressed
// exception that was itself the crash can never be revealed. Zero CRASH lines
// in the log was not evidence of a clean run; it was the filter working as
// designed against the one case that mattered.
//
// A vectored handler fundamentally cannot know whether a throw will be caught.
// Nothing available at raise time settles it. So this version stops trying to
// decide in the handler, and splits the two questions instead:
//
//   CAPTURE happens for every exception, always, in a lock-free ring. It does
//   no I/O, takes no lock, allocates nothing, and cannot block. A C++ throw
//   costs one ring write. Nothing is discarded, so nothing is lost.
//
//   REPORT happens only where the outcome is already known, and those are the
//   only places it happens:
//     - a VEH sees a code that cannot be continued from (an access violation,
//       a fastfail, a stack overflow) -- the process is dying now;
//     - std::terminate is called -- a C++ exception was NOT caught, and this
//       is the definitive signal the VEH does not have;
//     - SetUnhandledExceptionFilter is reached -- unhandled SEH that is not a
//       C++ exception.
//   Each of those prints the ring, so a fatal event is always accompanied by
//   the suppressed throws that led to it. The net that could not fire now
//   fires.
//
// Every report path then returns, or CHAINS to whatever handler it replaced.
// The probe never changes whether or how the process dies. That is the one
// property that must not regress: a diagnostic that alters the failure is
// worse than no diagnostic, because it also destroys the evidence.
//
// "Chains" is the load-bearing word, and it was misunderstood for a month.
// verify_handlers() used to detect displacement and deliberately not repair it,
// on the documented grounds that re-installing would suppress Battlestate's
// crash dialog and minidump. That treats the slot as a swap. It is not: both
// handlers call g_prev_uef / g_prev_terminate after writing their report, so a
// displaced reporter is demoted to second, not removed. The probe now re-asserts
// unconditionally, and the invariant above still holds -- see the note above
// verify_handlers() for the full correction.
//
// The report path deliberately does NOT use logger::crash. logger.cpp records
// that the 20:56:06 access violation faulted inside
// std::basic_filebuf<char>::_Endwrite, reached from the ESP draw thread -- the
// signature of a filebuf whose handle is gone while a write is still dispatched
// through it. The logger allocates a std::ofstream per call and shares it
// across threads, so calling it from a fault context is calling the thing that
// has already crashed once. This probe therefore keeps its own handle, opened
// once at install, and writes with WriteFile + FlushFileBuffers into a stack
// buffer. No iostreams, no allocation, no shared state, no locks.
//
// The RVAs resolve against out/<config>/TarkovAddons.map, written by the same
// link that produced the DLL, so a reported RVA and a .map line always describe
// the same build. The arming line records the build stamp for exactly this
// reason: a plausible symbol for the wrong instruction is worse than none.
//
// ---------------------------------------------------------------------------
// WHY IT WAS REWRITTEN AGAIN -- 2026-10-03 10:35:14
// ---------------------------------------------------------------------------
//
// WER came back, caught a crash for the first time in a month, and the crash
// turned out to be THIS FILE. Not near it, not adjacent to it -- inside it:
//
//     ExceptionCode   0xC0000005 (ACCESS_VIOLATION)
//     ExceptionAddress TarkovAddons.dll + 0x50DA1   (WER: fault offset
//                     0x7FF866C60DA1, module "unknown" because of the manual
//                     map, base 0x7FF866C10000 per this file's own arming line)
//     faulting thread 0x4A30 = 18992, the process MAIN thread
//
// 0x50DA1 resolves, via the .map of the same link, to fill_event+0x41, and the
// six bytes at that offset in the deployed DLL are:
//
//     ff 15 19 63 26 00      call qword ptr [rip+0x266319]
//
// whose target is RVA 0x2B70C0, which the same .map names __imp_GetCurrentThreadId.
// In the build that crashed, fill_event was reachable from record(), record() from
// handler(), and handler() is this file's vectored exception handler. So the
// process died executing GetCurrentThreadId() INSIDE THE VEH, on the main thread,
// five seconds after boot. (That build's fill_event no longer exists: it is split
// below into fill_head and fill_frames, and the call that killed it is gone.)
//
// That explains "crash_probe never triggers" completely, and the explanation is
// worse than the probe being blind:
//
//   1. handler() called record() -- and therefore fill_event() -- BEFORE it
//      called report_fatal(). The capture is not a passive prelude to the report;
//      on this path it is what runs first, and it is where we died.
//   2. A fault inside a vectored exception handler is not catchable. Windows
//      does not fall through to the next VEH, does not look for a __except, does
//      not call SetUnhandledExceptionFilter and does not call std::terminate. It
//      terminates the process on the spot. There is no SEH guard on this path
//      (there never was one), so nothing could have survived it.
//   3. So every fatal fault on a stack-starved thread was destroyed BY the probe,
//      silently, and the log's last line became the last thing that ever got
//      written. "No CRASH lines in the log" was not evidence of a clean run.
//
// The stack arithmetic says why GetCurrentThreadId() faulted. fill_event's own
// prologue is three pushes and `sub rsp, 0x80` -- 152 bytes below entry RSP. Its
// last successful store is [rsp+0x78], i.e. entry-32; the faulting call pushes
// its return address at entry-160. Both are below entry RSP and the first works
// while the second does not, so under 160 bytes of stack were left on that thread.
// On x64 a `call [mem]` pushes the return address BEFORE loading its target, so
// the push is what faulted: this was not a corrupt IAT slot, and the tid call was
// an innocent bystander standing at the end of a 152-byte prologue that a thread
// with no stack could not afford. GetCurrentThreadId() was working fine -- it is
// called on every single log line by logger.cpp:82.
//
// The outer exception was therefore almost certainly something the probe never
// got to name, on a thread that had already exhausted its stack. It is still
// unknown, and it cannot be recovered from the WER record because WER does not
// carry ExceptionInformation[1]. Which is the field this probe prints first.
//
// The fix is ordering and containment, not cleverness:
//
//   - The cheap half of a capture runs first and unconditionally: the record
//     fields, no import call, no stack walk, about twenty bytes of stack.
//   - The expensive half -- the tid and the frame scan -- runs afterwards inside
//     an SEH guard, where a fault is contained and reported as a missing-frames
//     note instead of killing the process.
//   - The report runs after that, so it runs whether or not the enrichment
//     survived, and it emits its header line before anything that could fail.
//   - emit()'s 1 KB line buffer moves off the stack onto a single static buffer.
//     g_emitting already serialises emit(), so the buffer needs no lock, and a
//     1 KB stack frame is unusable on the thread that needs the report most.
//
// The property that must not regress is unchanged in substance: this stays
// read-only on every path, a real fault is never consumed, and it cannot alter
// whether or how the process dies. There is exactly one deliberate exception to
// "CONTINUE_SEARCH throughout", added 2026-10-10 and bounded: while a debugger is
// attached, the two string-carrying debugger print codes are consumed with
// EXCEPTION_CONTINUE_EXECUTION (see is_debugger_signalled). Survival cannot
// change from it -- those codes are not faults, and on neither measured delivery
// model (see the gate comment at is_debugger_signalled) does the consumption
// decide anyone's fate: with no debugger the unhandled print raise is absorbed
// by kernel32's own frame handler, and with a debug port the kernel converts the
// raise into a debug STRING event before any in-process handler sees it. On a
// model where a print raise does go unhandled to a debugger, the consumption
// replaces "the debugger is asked a second time and stops" with "execution
// carries on". That is what makes the guard above legal to add -- catching a
// fault that would otherwise have killed the process does not change the
// outcome, because the outcome was always going to be that the process dies.

#include <windows.h>
#include <tlhelp32.h>
#include <atomic>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <format>
#include <string>

#include "logger.h"
#include "../../shared/module_paths.h"
#include "debug_gate.h"
// The action ring (module/action_ring.h) is the mod's own breadcrumb of the last
// ~128 WRITES / object collect+use actions. It is dumped in report_fatal() and
// emit_caught_fault_line() so a crash report can answer "was the last thing we
// did a field write?" instead of leaving the reader to guess. Self-contained
// leaf: <atomic>/<cstdint>/<cstdio> only, so this fault-path file can include it
// without dragging anything heavier in.
#include "../module/action_ring.h"
// The class-init ledger (il2cpp/class_init_ledger.h) is a deliberately lightweight
// header -- windows.h + <atomic> only -- so this fault-path file can look a freed
// class up by pointer without dragging in safetyhook / the full Il2CppClass. The
// record side lives in il2cpp/class_init_observe.h; both include the same inline
// objects and merge to one definition at link time.
#include "../il2cpp/class_init_ledger.h"

// IMAGE_DEBUG_RSDS_HEADER is not declared by <windows.h> -- it comes from dbghelp.h or the
// CRT headers, and depending on either just to read four fields out of our own image would be
// a heavy include for a small need. The layout is what the linker writes and has been stable
// since CodeView existed. Guarded so a future header that does define it cannot collide.
#ifndef IMAGE_DEBUG_RSDS_HEADER
typedef struct _IMAGE_DEBUG_RSDS_HEADER {
    DWORD Signature;
    GUID  Guid;
    DWORD Age;
    CHAR  PdbFileName[1];
} IMAGE_DEBUG_RSDS_HEADER;
#endif
#ifndef IMAGE_DEBUG_RSDS_SIGNATURE
#define IMAGE_DEBUG_RSDS_SIGNATURE 0x53445352 // 'RSDS'
#endif

namespace crash_probe {
    // The Unity main thread's id, captured once on the first DoWorldTick (see
    // capture_main_thread, called from common_hooks.cpp) so a worker-thread fault
    // can also report what the main thread was doing at crash time. The id alone
    // is stored, not a handle: the crash path OpenThread()s it on demand, so
    // there is nothing to leak or to keep alive across process teardown.
    //
    // `inline` is load-bearing: common_hooks.cpp is a second includer of this
    // header, and a plain namespace-scope object would emit a second definition
    // and fail the link -- the exact LNK2005 the g_warned_uef note records. It is
    // ALSO what makes capture_main_thread() (common_hooks.cpp) and
    // emit_main_thread_backtrace() (dllmain.cpp's report path) observe the SAME
    // object rather than per-translation-unit copies.
    inline std::atomic<uint32_t> g_main_thread_id{ 0 };

    // One-time, called from hk_game_world_do_world_tick (the Unity main thread).
    // Unconditional, so it captures the main-thread id whether or not any other
    // per-tick instrumentation is active. Steady-state cost is one relaxed atomic
    // load; GetCurrentThreadId() runs only the first time.
    inline void capture_main_thread() {
        if (g_main_thread_id.load(std::memory_order_relaxed) == 0)
            g_main_thread_id.store(static_cast<uint32_t>(GetCurrentThreadId()),
                                   std::memory_order_relaxed);
    }

    namespace {
        // Words of stack to scan for return addresses. Enough to walk out of a
        // few nested calls without spending long in a fault context.
        //
        // 2048 words = 16 KB as of 2026-10-09. The previous 512 (4 KB) was
        // widened once for a throw chain and then left there, and 2026-10-09
        // is what that costs:
        //
        //   crash #2, 18:49, render thread. The probe reported SIX frames, all
        //   in GameAssembly/UnityPlayer/MSVCP140/ucrtbase/dxgi, and none of ours
        //   -- which reads as "our code is not involved". It was: the minidump's
        //   full stack holds 44 words in our image, the innermost six frames
        //   deep, and the real chain was dxhook::dxPresent11 -> draw_imgui ->
        //   menu::draw -> ModuleManager::apply -> EspModule::draw_overlay ->
        //   eft_api::resolve_esp_camera. The first of those sits at rsp+0x18E8,
        //   roughly 6.4 KB down -- past where a 4 KB scan had already stopped.
        //
        //   So the probe did not under-report our frames because it could not
        //   see them. It stopped, and then spent its 12-frame budget on the
        //   innermost foreign frames so that nothing of ours was left to print.
        //   The frame that would have named the crash was never reached.
        //
        // Too deep is harmless: every word is VirtualQuery-gated before it is
        // read (see the note on readable() in fill_frames), so the scan stops
        // at the first unmapped page rather than faulting, and __except is not
        // what makes it safe on the VEH path.
        constexpr int kStackWords = 2048;
        constexpr int kMaxFrames = 24;

        // The ring. Sized so that a whole raid's worth of routine throws cannot
        // scroll the interesting one out: a throw is a few tens of microseconds
        // and frames are ~2 Hz, so 24 entries covers far more than any realistic
        // gap between a cause and its consequence.
        constexpr int kRing = 24;
        constexpr int kFramesPerEvent = 24;
        // OUR frames, collected on a budget of their own, independent of
        // kFramesPerEvent.
        //
        // This is the part that fixes 2026-10-09 rather than mitigating it.
        // The general frame list fills innermost-first, and on a stack that
        // begins in the game's IL2CPP runtime the budget is spent on foreign
        // frames that cannot be symbolized against our .map -- which is how
        // "44 words in our image" became "no frames of ours in the report".
        // A frame in GameAssembly tells a reader almost nothing; a frame in
        // TarkovAddons.dll resolves to a function name. So ours are collected
        // at any depth the scan reaches, and reported separately with their
        // own slot offsets, regardless of what the general list did.
        constexpr int kOurFrames = 12;
        // Out-of-image stack words (the ones fill_frames() counts as `nout`)
        // that the report fully attributes: the word's ADDRESS and its slot
        // offset are kept, so emit time can name the region each lives in
        // (module, or heap/stack/unmapped) instead of only counting them.
        // 16 keeps the report readable and the Event growth small; the words
        // past this window are summarized below, not listed.
        constexpr int kOutImageSamples = 16;
        // Distinct image-region allocation bases summarized when out-of-image
        // words land in a MAPPED IMAGE (a word past a module's SizeOfImage, or
        // a module whose header parse failed). Enough to name the modules the
        // caller actually lives in, without unbounded growth in a fault context.
        constexpr int kOutImageBases = 8;
        constexpr int kLineMax = 1024;

        // How many of the newest captured events get their frames listed in
        // full. Three is enough to see a repeating signature and to name the
        // call site, without turning a 3000-deep burst into 36000 lines.
        constexpr int kDetailedEvents = 3;

        // Longest debug-output string echoed from a DBG_PRINTEXCEPTION_C event.
        //
        // 2026-10-05 23:45:06, pid 27056: the session ended with 5,476 of them,
        // the second-largest code in the histogram behind nothing, and all 5,476
        // at one address (KERNELBASE+0xC41CA). The histogram says how many and
        // the histogram is the whole of what the file had to say about them: a
        // count with no content, for the second most frequent thing that
        // happened in the session. See emit_debug_string().
        constexpr int kMaxDebugString = 256;

    // How often tick_memory() samples. 60 s: long enough that the log stays readable over a
    // 45-minute raid (45 lines each for `mem[]` and `mod-footprint`), and a growth rate is
    // still a rate rather than an anecdote. It was 15 s, which put 450 untagged lines in one
    // hour of play for a figure that does not move that fast.
    constexpr ULONGLONG kMemoryTickIntervalMs = 60000;

        // Base and size of THIS module, captured once at install time so the
        // handler does no module walking of its own while the process faults.
        const std::byte* g_base = nullptr;
        uintptr_t g_size = 0;
        std::atomic<bool> g_installed{ false };

        // Freed-type catch mode, ALWAYS ACTIVE by default (TA_CATCH_FREED_TYPE=0
        // disables it). These are the game's own freed/half-built-class races --
        // swallowing them keeps the game alive -- so the catch is on unless a run
        // explicitly opts out. Read once at install; never re-read on the fault
        // path (GetEnvironmentVariableA is a syscall).
        std::atomic<bool> g_catch_freed_type{ true };

        // All-threads dump latch, for the CATCH path only. The confirmed-FATAL
        // path always dumps (the process is dying, so the cost cannot spam); the
        // catch path can fire many times while the game keeps running, so it
        // dumps only on the FIRST caught fault of the session -- enough to put
        // the corrupting thread on the record while the corruption is fresh,
        // and not one full process walk per occurrence after it.
        std::atomic<bool> g_catch_all_threads_dumped{ false };

        // --- per-code histogram ---------------------------------------------
        //
        // A count for every exception seen, for every code, printed only when something
        // fatal happens. This is the gap 5.11 named: the ring holds the last 24 events
        // and only when one of them is a reportable fault, while 0x80000003 (BREAKPOINT)
        // and 0x80000004 (SINGLE_STEP) are deliberately never reported. So on
        // 2026-10-02 the user saw a "breakpoint encountered" warning, the game did not
        // die, and the log could neither confirm nor refute it -- there was no total
        // anywhere. A user-visible event with no instrumentation behind it is the worst
        // kind: it invites a guess.
        //
        // These make the guess unnecessary. A session that ends cleanly still cannot
        // print them -- no clean-exit hook survives a hard kill -- but the session that
        // CRASHES prints its whole history, which is when it is wanted. Only codes
        // actually seen are listed, so an uneventful raid costs nothing.
        //
        // 16 slots, open-addressed by the code's hash: each code owns its own slot, so
        // two different codes never share one.
        //
        // The first version hashed into 8 slots and kept `fetch_or(code)`, treating a
        // slot as a SET of codes. That is wrong, and it was wrong VISIBLY, on the first
        // real log:
        //     0xE06D7363 ?/?/?/?/?/?/?/?/?/?/?/?/?/?/?/?/? (merged slot) x7
        //     0xC000070E ?/?/?/?/?/?/?/? (merged slot)              x29
        // Two codes in one slot OR to a value whose individual bits are not codes, so the
        // printer could only say "?". The counts were right; the naming was noise, and the
        // naming is the whole point of a histogram.
        constexpr int kCodeSlots = 16;
        std::atomic<uint32_t> g_code[kCodeSlots]{};        // 0 = empty, else the code
        std::atomic<uint32_t> g_code_count[kCodeSlots]{};
        std::atomic<uint32_t> g_code_total{};

        // --- per-(code, origin) histogram ------------------------------------
        //
        // WHY NOT KEYED ON ExceptionAddress, which is already captured.
        //
        // The code histogram above answers "how many". It cannot answer "from
        // where", and on a real session that is the question that decides whether
        // a crash is ours. Measured on 2026-10-18, pid 3852, over the whole
        // session's distinct fault addresses:
        //
        //     79  0x40010006  00007FFA1EDF408A
        //     42  0xE06D7363  00007FFA1EDF408A
        //     14  0xC000070E  00007FFA21B65E5F
        //      6  0xC0000005  three distinct
        //
        // 0xC408A is RaiseException. BOTH 0x40010006 and 0xE06D7363 are *raised*
        // there, so rec->ExceptionAddress -- already in Event::site, already
        // printed in every report -- is IDENTICAL for 16,005 of that session's
        // 16,566 exceptions. A table keyed on it prints two rows and tells the
        // reader nothing they did not already have. That is the whole reason this
        // is keyed on the caller instead.
        //
        // The attribution lives one level up. In the same log frame 0 is the raise
        // site and frame 1 splits the flood across genuinely different code:
        // UnityPlayer.dll+0x2144E6 (the managed throw/debug-print path),
        // GameAssembly.dll+0x52CBC40, ntdll.dll+0x25E5F and +0x32144 (threadpool
        // and unwind machinery), UnityPlayer.dll+0xE2B7A4. Those are different
        // bugs and the code histogram cannot tell them apart. This one can, and
        // for our own image it resolves against the .map and NAMES A FUNCTION --
        // which is the difference between "13,536 debug-print exceptions, cause
        // unknown" and "13,536 debug-print exceptions, all of them from
        // TarkovAddons.dll+0x5F2A3".
        //
        // COST, because this runs on EVERY exception and that session raised
        // ~16,000 of them. The 2026-10-04 scar above the kStackWords loop is
        // exactly this mistake at 2048 words per event: the probe became a CPU
        // hog, one thread pinned at 100%, the game unresponsive. This is a
        // BOUNDED head walk that stops at the first code frame, not a stack walk.
        //
        // The measured distance to that first caller is rsp+0x1A8 on the
        // 2026-10-18 log -- word 47, since frame 0 sat at rsp+0x030. kOriginWords
        // is 96, roughly twice that, so the observed depth is covered with room
        // and the walk still costs ~5% of kStackWords. Do NOT raise it to
        // kStackWords: that is the change that already cost a session its
        // responsiveness, and the ratio is the only reason this is affordable.
        constexpr int kOriginSlots = 32;
        constexpr int kOriginWords = 96;

        std::atomic<uintptr_t> g_origin_addr[kOriginSlots]{};   // 0 = empty
        std::atomic<uint32_t> g_origin_code[kOriginSlots]{};  // 0 = claim not finished
        std::atomic<uintptr_t> g_origin_base[kOriginSlots]{}; // image base, for naming
        std::atomic<uint32_t> g_origin_count[kOriginSlots]{};
        // Events we saw and could NOT attribute: no code frame inside kOriginWords,
        // or the table filled up. Counted separately rather than dropped, because a
        // table that prints a clean total while having attributed nothing is the
        // exact shape of the checker-that-cannot-fail this project has been bitten
        // by before, and 0 here would otherwise be indistinguishable from "every
        // exception came from one place".
        std::atomic<uint32_t> g_origin_unattributed{};

        // Knuth multiplicative hash, masked to the table.
        inline size_t code_slot(const uint32_t code) { return (code * 2654435761u) >> 28; }

        inline const char* code_name(const uint32_t code) {
            switch (code) {
            case 0xC0000005: return "ACCESS_VIOLATION";
            case 0xC000070E: return "THREADPOOL_FREE_LIBRARY_ON_COMPLETION_FAILED";
            case 0xC000001D: return "ILLEGAL_INSTRUCTION";
            case 0xC0000409: return "FAST_FAIL/stack-cookie";
            case 0xC0000374: return "HEAP_CORRUPTION";
            case 0xC00000FD: return "STACK_OVERFLOW";
            case 0xC0000602: return "FAIL_FAST";
            case 0xE06D7363: return "C++ exception";
            case 0x80000003: return "BREAKPOINT";
            case 0x80000004: return "SINGLE_STEP";
            case 0x40010006: return "DBG_PRINTEXCEPTION_C";
            case 0x4001000A: return "DBG_PRINTEXCEPTION_WIDE_C";
            // 0x40010007 was named DBG_PRINTEXCEPTION_STR_C here until
            // 2026-10-10; winnt.h has never defined that name for any value.
            // DBG_RIPEXCEPTION is the documented one.
            case 0x40010007: return "DBG_RIPEXCEPTION";
            default: return "?";
            }
        }

        // Bump the counter for `code`.
        //
        // Lock-free by necessity: this runs inside the vectored exception handler, and a
        // lock taken there can deadlock against whatever already held it. Hence an
        // open-addressed insert with compare_exchange and linear probing -- not a mutex,
        // and not an in-place increment of a shared word.
        inline void count_code(const EXCEPTION_RECORD* rec) {
            if (!rec) return;
            const uint32_t code = rec->ExceptionCode;
            g_code_total.fetch_add(1, std::memory_order_relaxed);
            const size_t home = code_slot(code);
            for (size_t i = 0; i < kCodeSlots; ++i) {
                const size_t slot = (home + i) & (kCodeSlots - 1);
                const uint32_t cur = g_code[slot].load(std::memory_order_relaxed);
                if (cur == code) {                       // already registered here
                    g_code_count[slot].fetch_add(1, std::memory_order_relaxed);
                    return;
                }
                if (cur == 0) {                          // claim it, then count
                    uint32_t expected = 0;
                    if (g_code[slot].compare_exchange_strong(expected, code,
                            std::memory_order_acq_rel, std::memory_order_relaxed)) {
                        g_code_count[slot].fetch_add(1, std::memory_order_relaxed);
                        return;
                    }
                    if (expected == code)                 // lost the race to the same code
                        g_code_count[slot].fetch_add(1, std::memory_order_relaxed);
                    // else: a different code took the slot between our load and the CAS.
                    // Keep probing rather than dropping the count.
                    continue;
                }
            }
            // Table full: 16 distinct exception codes, which no process has produced. The
            // event is still counted in g_code_total, and emit_code_histogram() reports
            // the shortfall, so the two numbers disagree visibly instead of silently.
        }

        // Latches. One per report path, so a fault raised *while reporting*
        // cannot recurse until the stack runs out. They are per-path rather
        // than global because a VEH report and a terminate report are different
        // events and either may legitimately be the first to fire.
        //
        // 2026-10-04: `g_fatal_reported` was ONE bool shared by both the
        // vectored path and the unhandled-filter path -- the exact opposite of
        // what the comment above says it is for. The vectored path reports on
        // `immediately_fatal(code)`, and 0xC0000005 is on that list, so the
        // first access violation of a session spent the latch, including the
        // ones the game handles and continues from, which is most of them.
        //
        // Measured cost, 2026-10-04 21:24:50, pid 27516: a HANDLED first-chance
        // AV at 21:14:37 printed "FATAL (vectored handler)" and took the latch.
        // Ten minutes later the process died of a real one -- execute at 0x0 in
        // unity::camera_fov -- and this probe printed NOTHING, because
        // report_fatal() returned on the spent latch. The dump existed; the log
        // record did not. That is the entire reason that crash took an hour to
        // attribute, and the reason this log's two "FATAL" blocks were both
        // first-chance noise while the one death that mattered had no block.
        //
        // Replaced with duplicate-fault suppression keyed on (code, address): a
        // fault loop at one site still cannot flood the log, and a genuinely
        // different fault later is reported instead of being swallowed. The
        // compare-then-store below is deliberately not a CAS -- two threads
        // faulting simultaneously can both pass, and one duplicated report is a
        // far better outcome than the silence this replaces.
        std::atomic<uint32_t> g_reported_code{ 0 };
        std::atomic<uintptr_t> g_reported_addr{ 0 };

        // A SECOND latch, for confirmed reports only, and the reason one is not
        // enough is that `already_reported` cannot tell two different things apart:
        //
        //   (a) the same fault, seen twice by the SAME observer  -> a loop, suppress it
        //   (b) the same fault, seen by a FIRST-CHANCE observer and then by the
        //       unhandled filter, where it is no longer a maybe            -> REPORT IT
        //
        // (b) is not a duplicate. The vectored handler runs on the fault as it
        // happens and cannot know whether anything will catch it; the unhandled
        // filter runs when the answer is known. Keying both on one (code, address)
        // collapses them, and 2026-10-05 23:45:06 is what that costs:
        //
        //     0xC0000005 EXECUTE at 0x00000254C65C10A0, tid 27320
        //
        // The vectored handler reported it. Twenty milliseconds later the process
        // died of it, the unhandled filter ran, `already_reported` matched on
        // (0xC0000005, 0x254C65C10A0), and report_fatal returned having printed
        // NOTHING. The log's last words about the death were the two unconditional
        // `PROCESS DYING` lines and then silence -- no ring, no histogram, and no
        // frame list for the event that actually killed the process. That is the
        // same defect the kMaxFirstChanceReports cap was removed to fix, and the
        // comment on that cap states the rule this latch exists to keep:
        //
        //   "Confirmed reports are NEVER subject to this cap. That asymmetry is the
        //    whole point: the cap exists to stop unverified noise from burying the
        //    one report that matters, so it must not be able to bury it."
        //
        // The dedup is that same burying, one gate later. Two latches, one per
        // observer class: first-chance noise stays suppressed, and the confirmed
        // report always gets its own block even when the fault repeats.
        std::atomic<uint32_t> g_confirmed_code{ 0 };
        std::atomic<uintptr_t> g_confirmed_addr{ 0 };
        // The old single latch was doing two jobs at once: loop suppression AND
        // flood protection. Removing it fixes the silence but leaves the flood,
        // because "distinct address" is not "rare" -- a game that faults in a loop
        // walks through addresses. So first-chance reports are capped.
        //
        // Confirmed reports are NEVER subject to this cap. That asymmetry is the
        // whole point: the cap exists to stop unverified noise from burying the
        // one report that matters, so it must not be able to bury it.
        constexpr uint32_t kMaxFirstChanceReports = 8;
        std::atomic<uint32_t> g_first_chance_reports{ 0 };
        std::atomic<bool> g_first_chance_capped{ false };
        std::atomic<bool> g_terminate_reported{ false };
        std::atomic_flag g_emitting = ATOMIC_FLAG_INIT;

        // Monotonic event counter, and the ring itself.
        std::atomic<uint32_t> g_seq{ 0 };

        struct Event {
            // 0 = empty, 1 = being written, 2 = complete. MOVED OUT OF Event into Slot;
            // see the note there for why it cannot live inside a struct that has to be
            // copied.
            uint32_t seq = 0;
            uint32_t code = 0;
            uint32_t flags = 0;
            uint32_t tid = 0;
            uintptr_t site = 0;
            uintptr_t sp = 0;
            uintptr_t param[4] = {};
            uint8_t nframes = 0;
            // Stack words that landed in OUR address range but NOT in executable code.
            // Counted rather than dropped: on 2026-10-02 a "frames=7" report was really
            // 3 code frames plus 4 data words, nothing said so, and the data words got
            // symbolized into a call chain that had to be retracted. See
            // in_executable_section().
            //
            // uint16_t, not uint8_t: the deep walk scans up to kStackWords (2048)
            // words and every one of them can land here, so a uint8_t counter
            // wraps and the report prints a count that is not the count. A wrong
            // count in a diagnostic is the species of lie this file exists to
            // prevent, and it is the same defect as the frame list running past
            // its array -- only quieter, because the wrap does not corrupt
            // anything, it just lies.
            uint16_t ndata = 0;
            // Stack words that are in no mapped image at all -- registers, spilled
            // integers, pointers to heap. Added 2026-10-03. Before this, a frame in
            // d3d11 or ntdll was indistinguishable from noise and was dropped
            // silently, so "no frames" and "we filtered your answer out" looked the
            // same. Reported so a reader can tell those apart. uint16_t for the
            // same reason as ndata.
            uint16_t nout = 0;
            // Out-of-image word SAMPLES: the first kOutImageSamples, recorded
            // with the stack word VALUE (the address to attribute) and its slot
            // offset from SP. At emit time each is resolved through VirtualQuery
            // + GetModuleFileNameA so the report names the owning module (or
            // heap/stack/unmapped) instead of only counting them as "skipped".
            // Zero-valued words never reach the region test (the scan drops them
            // first), so 0 in out_addr[i] means "unset", not a real sample.
            uint8_t nout_samp = 0;
            uint16_t out_slot[kOutImageSamples] = {};
            uintptr_t out_addr[kOutImageSamples] = {};
            // A coarse summary of ALL out-of-image words (samples included), so
            // the words past the sample window are still described rather than
            // merged into one count. Image-region words are bucketed by
            // allocation base (resolved to a module name at emit time); the rest
            // fall into a region-type counter. uint16_t for the same reason as
            // nout: the deep scan can classify up to kStackWords words.
            uint16_t nout_unmapped = 0;  // VirtualQuery failed / not committed / guarded / no base
            uint16_t nout_private = 0;   // MEM_PRIVATE: heap, thread stack, JIT code
            uint16_t nout_mapped = 0;    // MEM_MAPPED: shared memory / mapped file section
            uint8_t nout_img_bases = 0;
            uintptr_t out_img_base[kOutImageBases] = {};
            uint16_t out_img_count[kOutImageBases] = {};
            uintptr_t frames[kFramesPerEvent] = {};
            // Byte offset of each frame's slot from the captured SP.
            //
            // This is the field that would have caught the 22:39:37 false lead. Two
            // frames came back symbolized to plausible functions in dxhook, and both
            // disassembled to code that had already run. Nothing in the old Event
            // said how far down the stack each word sat, so there was no way to see
            // that they were 0x20 and 0x28 bytes deep rather than live. Depth is the
            // cheap honest signal; see the note above image_at() for the cheaper
            // signal that was tried and rejected.
            uint16_t slot[kFramesPerEvent] = {};
            // The image each frame belongs to, stored so emit names the module the
            // frame was captured in even if that image is gone by report time.
            uintptr_t fbase[kFramesPerEvent] = {};
            // 1 when the frame is in THIS module. Not decoration: it is the only
            // thing that resolves against our .map, and a report that mixes
            // unresolvable foreign frames with resolvable ones must mark which is
            // which or tools/symbolize.py gets pointed at addresses it cannot name.
            uint8_t frame_ours[kFramesPerEvent] = {};
            // Whether this event was captured with the DEEP scan. A shallow event
            // stops at the frame budget, so its `nours` is empty for a reason
            // that says nothing about whether our frames were on the stack --
            // and a report that says "no frames of ours" for it would be a lie.
            // Set by guarded_enrich, read by emit_our_frames.
            bool deep = false;
            // Whether fill_frames() ran AT ALL. Distinct from `deep`, and the
            // distinction is the point: a routine OutputDebugString event is
            // captured by HEAD ONLY since 2026-10-10 -- the string and the
            // counts are real, but no stack word was ever examined. Printing
            // "0 frame(s) ... out of 2048 scanned" for it would state a scan
            // that did not happen, which is the exact species of lie this file
            // exists to prevent. So the emit paths check this FIRST and say
            // "not scanned" instead of printing zeroes that read as "scanned
            // and found nothing". Set by guarded_enrich; the pin below still
            // walks, and is marked with it.
            bool walked = false;
            // OUR executable frames, at any depth the scan reaches, on their own
            // budget -- see kOurFrames above. A frame in GameAssembly tells a
            // reader almost nothing; a frame in TarkovAddons.dll resolves to a
            // function name. These are the ones that name a call.
            uint8_t nours = 0;
            uintptr_t ours[kOurFrames] = {};
            uint16_t our_slot[kOurFrames] = {};
        };

        // WHY ready AND gen ARE TWO WORDS AND NOT ONE.
        //
        // The comment this replaces said a torn record was "acceptable for a
        // diagnostic". It was not, and 2026-10-18 is the receipt: at 19:07 pid 15076,
        // event #4184 came out of the ring as
        //
        //   captured #4184 code=0xC0000005 ... frames=28
        //            (head-only capture: this OutputDebugString event was not
        //             stack-scanned, by policy)
        //
        // with <this module> on KERNEL32.DLL and VCRUNTIME140.dll, `rsp+0x000`
        // offsets, and an fbase that produced <unnamed image>+0xF6E876F10461555F.
        // Every one of those is impossible on a whole Event, and together they are
        // the fingerprint of a slot read mid-rewrite -- so the ONE capture that
        // mattered, the access violation that killed the process, arrived with no
        // usable stack. It took two symbolizations (the faulting instruction, and the
        // stale klass behind it) to get the diagnosis anyway, from a different line.
        //
        // A single flag cannot fix this. `ready` answers "is a write in flight?"
        // and that is genuinely useful -- it lets a reader skip a slot without
        // copying ~600 bytes for nothing -- but a slot that passed the check can
        // still be recycled before the reader has finished reading it, because the
        // check and the ~20 field reads that follow are not one atomic operation.
        // That is the window this used to lose the fatal AV in.
        //
        // `gen` closes it, and it is a seqlock rather than a flag for the obvious
        // reason: if it were a flag, a writer that ran entirely between the
        // reader's check and its re-check would put the flag back where it started
        // and the reader would never notice (ABA). Incrementing means any write at
        // all during the read changes the value, so the post-copy comparison
        // distinguishes "nothing happened" from "something happened twice".
        //
        // Odd means a write is in flight, even means settled. uint32_t wraps after
        // 2^31 writes to one slot; a session raises ~16,000 exceptions total, so the
        // wrap is not reachable here, and the failure it would cause is a discarded
        // snapshot rather than a torn one.
        struct Slot {
            // 0 = claimed, 1 = head written, 2 = head and tail written. The cheap
            // gate; a reader checks this first and skips anything else.
            std::atomic<uint32_t> ready{ 0 };
            // Odd while a writer holds the slot, even when it is settled.
            std::atomic<uint32_t> gen{ 0 };
            // The record itself. Plain data with no atomics in it, which is the whole
            // point: a copy of an Event is then the compiler-generated one, so it is
            // correct BY CONSTRUCTION -- a field added to Event in future is copied
            // without anyone remembering to add it to a hand-written copy ctor, which
            // is the failure mode a hand-rolled version of this would have had.
            Event e;
        };

        // A consistent copy of one ring slot, or false.
        //
        // The four steps are the seqlock and none of them is optional:
        //   1. read gen, reject odd  -- a write is in flight right now
        //   2. read seq, reject      -- the slot was already recycled
        //   3. copy                 -- MAY TEAR; this is the whole point of steps 1-4
        //   4. re-read gen and seq  -- a write during step 3 changed one of them
        //
        // A false return means "this slot was being rewritten while I looked at it",
        // and the only correct response is to print nothing for it. Reporting a
        // discarded snapshot would be the lie this file exists to prevent; retrying
        // is pointless because the slot is being rewritten again right now.
        inline bool snapshot_event(const Slot& slot, uint32_t expectSeq, Event& out) {
            const uint32_t g0 = slot.gen.load(std::memory_order_acquire);
            if (g0 & 1u) return false;
            if (slot.e.seq != expectSeq) return false;
            out = slot.e;
            if (slot.gen.load(std::memory_order_acquire) != g0) return false;
            if (out.seq != expectSeq) return false;
            return true;
        }

        Slot g_ring[kRing];

        // The first event of the run, kept in a slot of its own.
        //
        // A pure last-N ring answers "what happened just before the crash" and
        // loses "what started this", which is the more useful half when the
        // cause is a loop. At 00:18:37 on 2026-10-01, 24 C++ throws preceded an
        // access violation and the ring held exactly 24 entries, so the first
        // throw survived by arithmetic luck rather than by design -- one more
        // event and it would have been gone.
        //
        // So the oldest event is pinned separately and never overwritten.
        // Together with the tail that answers both questions: where the trouble
        // started, and how it ended. g_pinned_seq records which one it is;
        // UINT32_MAX means "nothing pinned yet". The Event is copied rather than
        // only the sequence number kept, because by the time anything is reported
        // the ring slot for that sequence may itself have wrapped.
        std::atomic<uint32_t> g_pinned_seq{ UINT32_MAX };
        // A Slot like the ring's, not a bare Event: the pin is written by whichever
        // thread claimed it and read by a report that may be running on another
        // thread entirely, so it needs the same publication protocol. It is never
        // recycled, so the ABA arm of the seqlock cannot apply to it -- but the torn
        // arm can, and did: the pinned event's frames are printed by the same code
        // path that prints the ring's.
        Slot g_pinned{};

        // The first event of the run, kept in a slot of its own.
        //
        // A pure last-N ring answers "what happened just before the crash" and
        // loses "what started this", which is the more useful half when the
        // cause is a loop. At 00:18:37 on 2026-10-01, 24 C++ throws preceded an
        // access violation and the ring held exactly 24 entries, so the first
        // throw survived by arithmetic luck rather than by design -- one more
        // event and it would have been gone.
        //
        // So the oldest event is pinned separately and never overwritten.
        // Together with the tail that answers both questions: where the trouble
        // started, and how it ended. g_pinned_seq records which one it is;
        // UINT32_MAX means "no event pinned yet". The Event is copied, rather
        // than only the sequence number kept, because by the time anything is
        // reported the ring slot for that sequence may itself have wrapped.

        // Our own append handle into the same log file the logger writes, so a
        // crash report lands where a reader already looks. Opened once here
        // rather than in the fault path: CreateFileW inside a VEH is a
        // different risk every time, and there is no reason to take it.
        HANDLE g_log = INVALID_HANDLE_VALUE;

        std::terminate_handler g_prev_terminate = nullptr;
        LPTOP_LEVEL_EXCEPTION_FILTER g_prev_uef = nullptr;

        // Re-entry guards for the two chained handlers.
        //
        // Both handlers now run in FRONT of the game's rather than being displaced
        // by it, which puts our own address inside somebody else's chain: the game's
        // reporter may capture the previous filter, and a filter installed on top of
        // ours could call back into us. SetUnhandledExceptionFilter is one slot, so a
        // cycle is one indirection away and the second arrival would recurse until
        // the stack was gone -- the same shape as the bug this file already had, where
        // the probe's own prologue was what killed the process.
        //
        // The guard is deliberately NOT cleared on the way out of on_terminate().
        // That handler is on the terminal path: if it is reached twice, the first
        // arrival has already written the report, and the correct remaining action is
        // to end the process rather than let two handlers chase each other.
        std::atomic<bool> g_in_terminate{ false };
        std::atomic<bool> g_in_uef{ false };

        // DEBUGGER-TRIGGERED EVENTS, AND THE TWO DISPOSITIONS THEY GET.
        //
        // All five of these carry information to a debugger:
        //
        //   0x40010006 DBG_PRINTEXCEPTION_C       OutputDebugStringA's payload
        //   0x4001000A DBG_PRINTEXCEPTION_WIDE_C  OutputDebugStringW's payload
        //       (Windows 10 and later). MISSING from this gate until 2026-10-10,
        //       which left every wide caller exposed to the same hang below.
        //   0x40010007 DBG_RIPEXCEPTION           the debugging subsystem's own
        //       diagnostic event. This file called it DBG_PRINT_EXCEPTION_STR_C
        //       until 2026-10-10 -- not a name winnt.h has ever defined for any
        //       value; winnt.h declares DBG_RIPEXCEPTION for 0x40010007.
        //   0x80000003 BREAKPOINT                 an actual int3 in some thread
        //   0x80000004 SINGLE_STEP
        //
        // HOW THE TWO PRINT CODES ARE DELIVERED -- measured 2026-10-10, with a
        // live debuggee playing both roles. The harness's end-to-end arm
        // (tools/harness/test_debugger_gate.cpp) reproduces and asserts this
        // matrix, and fails if the machine matches neither model:
        //
        //   * NO debugger: kernel32!OutputDebugStringA/W raise 0x40010006 /
        //     0x4001000A IN-PROCESS on every call, ExceptionInformation =
        //     {length, pointer}, and a vectored handler sees each one. The
        //     unhandled raise is absorbed by kernel32's own frame handler --
        //     measured, it never reaches the unhandled filter. So an ODS flood
        //     pays a VEH visit per event even with no debugger attached, and
        //     until 2026-10-10 it paid a stack walk inside that visit too --
        //     which is the shape of the 100%-CPU session this gate comment
        //     used to attribute to "a debugger turned the prints into
        //     exceptions". The visit cannot be removed from in-process code;
        //     the walk now is (capture_and_maybe_report keeps a print by head
        //     only, see is_print_payload). The 2026-10-09 note here claimed
        //     the kernel does not raise 0x40010006 without a debugger; that is
        //     retracted, it does not survive the measurement.
        //   * ANY debug port (started under a debugger, or attached mid-run):
        //     the kernel CONVERTS each 06/0A raise into an
        //     OUTPUT_DEBUG_STRING_EVENT before in-process delivery. The VEH
        //     never sees these two codes, the raise returns as handled, and the
        //     debugger receives a string event, not an exception -- nothing to
        //     stop on. The same 2026-10-09 note claimed attaching a debugger is
        //     when the VEH sees them; also retracted, also backwards.
        //   * Every other code keeps the ordinary protocol in both modes: a
        //     0xE06D7363 calibration throw is delivered to the debugger
        //     first-chance, and if declined it lands in the VEH.
        //
        // THE DISPOSITION THAT IS RIGHT ON EITHER DELIVERY MODEL: the two
        // string-carrying codes are CONSUMED -- EXCEPTION_CONTINUE_EXECUTION --
        // which ends the sequence inside the process: RaiseException returns to
        // its caller and the debugger is never asked again. The VEH is the only
        // in-process point that can do this; after SEH dispatch nothing here
        // sees the event. On the converted model this arm is dormant (the kernel
        // answered first); on the classic two-ask model -- first-chance raise
        // declined by the debugger, unhandled, then asked AGAIN at second
        // chance, where every debugger stops and waits for a human -- the second
        // ask is a stop per OutputDebugString, and this arm is what removes it.
        // The string is not lost: on that model the debugger already read it at
        // the first ask. A debugger explicitly configured to BREAK on first
        // chance still stops -- nothing in-process can prevent that, and the
        // default configurations do not break here.
        //
        // The break codes are deliberately NOT consumed. Continuing execution on
        // an int3 re-executes the int3, forever, and a breakpoint's whole job is
        // to reach the debugger. They keep CONTINUE_SEARCH.
        //
        // What the consumption gives up is the debugger's ability to make this
        // event kill the process -- and nothing in this process reads these codes
        // for any other purpose. The counterfactual is bounded by the measured
        // model: with no debugger the unhandled print raise is absorbed by
        // kernel32's frame handler and never reaches the unhandled filter, so a
        // session without a debugger behaves identically with or without this
        // arm. tools/harness/test_debugger_gate.cpp asserts against a live
        // debuggee which delivery model the machine is running and fails if
        // neither matches, so this paragraph cannot rot into an unverifiable
        // claim again. On a classic-model machine the same harness proves the
        // negative control: a searching handler DOES produce the second-chance
        // stop that consuming removes.
        //
        // Note this is checked at CALL time rather than latched at install: a
        // debugger can be attached and detached mid-session, and IsDebuggerPresent
        // is documented as reading the process's flag directly. It is one memory
        // read from a fixed address, on a path that then does nothing.
        inline bool is_debugger_signalled(uint32_t code) {
            switch (code) {
            case 0x40010006: // DBG_PRINTEXCEPTION_C
            case 0x40010007: // DBG_RIPEXCEPTION
            case 0x4001000A: // DBG_PRINTEXCEPTION_WIDE_C
            case 0x80000003: // BREAKPOINT
            case 0x80000004: // SINGLE_STEP
                return true;
            default:
                return false;
            }
        }

        // The two string-carrying print codes, exactly -- a named predicate
        // rather than a second inline list, because TWO separate decisions now
        // hang off this set and cannot be allowed to drift apart:
        //
        //   * the disposition in handler() (consumed while a debugger is
        //     attached; debugger_gate_consumes() delegates here), and
        //   * the walk policy in capture_and_maybe_report() -- with NO debugger,
        //     kernel32 raises 0x40010006 IN-PROCESS on every OutputDebugString
        //     (measured; see the gate comment), so a flood of prints paid a VEH
        //     visit AND a stack scan per event, for frames no report reads. The
        //     visit cannot be avoided from in-process code; the scan can.
        //
        // The string survives the deferral: it is read from the head-captured
        // params (fill_head copies ExceptionInformation[0..1] before this policy
        // is consulted), which is what emit_debug_string() reads.
        //
        // Cost, measured 2026-10-10 by build/scratch_dbg/crashprobe_cost.cpp
        // (direct handler() calls, no debugger, shallow stack vs a game-shaped
        // one behind 200 junk-filled frames):
        //
        //     0x40010006   shallow   788 us -> 0.01 us per event
        //     0x40010006   deep-junk 1985 us -> 0.01 us per event
        //     0xE06D7363   shallow   791 us ->  787 us   (control, unchanged)
        //     0xE06D7363   deep-junk 1960 us -> 1991 us   (control, unchanged)
        //
        // The controls staying put is the point of the instrument: the deferral
        // removed the walk for prints and nothing else, and after it the stack
        // SHAPE stops mattering for a print because nothing reads the stack.
        // The harness case tools/harness/test_print_capture_policy.cpp asserts
        // this predicate's membership, the head-only capture, and that the SAME
        // event still walks when it is fatal or when a control asks for frames.
        inline bool is_print_payload(uint32_t code) {
            return code == 0x40010006    // DBG_PRINTEXCEPTION_C
                || code == 0x4001000A;   // DBG_PRINTEXCEPTION_WIDE_C
        }

        // The gate handler() calls. Exists as a named function rather than only an
        // inline condition so tools/harness/test_debugger_gate.cpp asserts on THE
        // SAME predicate -- the first version of that test checked the code list
        // directly, its negative control changed the gate instead, and it stayed
        // green. A guard nobody can test is a guard nobody can trust.
        //
        // debugger_attached is passed rather than read from IsDebuggerPresent() here
        // so the test can exercise both branches without launching a debugger.
        inline bool debugger_gate_skips(uint32_t code, bool debugger_attached) {
            return debugger_attached && is_debugger_signalled(code);
        }

        // The subset of the above that is not merely skipped but CONSUMED with
        // EXCEPTION_CONTINUE_EXECUTION -- the 2026-10-10 fix for the second-chance
        // stop. Kept separate from debugger_gate_skips() so the harness can assert
        // the property as a property: every consumed code is also skipped, and the
        // break codes are never in this set (consuming an int3 would loop it).
        // handler() must check THIS one first; a reordering that let skips()
        // answer first would quietly undo the fix -- which is why the harness also
        // calls the real handler and a real debuggee, not just these.
        //
        // Membership is not restated here: it is is_print_payload(), the same
        // predicate the no-debugger walk policy keys on, so the two cannot drift.
        // That the consumed set is exactly the string-carrying set is the
        // property; a second switch with two more case labels would be a second
        // thing to keep in sync, which is how 0x4001000A went missing once.
        inline bool debugger_gate_consumes(uint32_t code, bool debugger_attached) {
            return debugger_attached && is_print_payload(code);
        }

        // A C++ throw is not a crash by itself. 0xE06D7363 is msc::exception,
        // raised by _CxxThrowException and caught by an ordinary try/catch; a
        // VEH sees every one of them because they all arrive as RaiseException.
        //
        // It is still CAPTURED (see the header comment) -- only the immediate
        // report is gated on this list, and only so that a fatal fault is not
        // drowned by routine traffic. Whether a given throw was caught is
        // decided later, by the terminate handler, where the answer is known.
        inline bool immediately_fatal(uint32_t code) {
            switch (code) {
            case 0xC0000005: return true; // ACCESS_VIOLATION
            case 0xC0000006: return true; // IN_PAGE_ERROR
            case 0xC000001D: return true; // ILLEGAL_INSTRUCTION
            case 0xC0000025: return true; // NONCONTINUABLE_EXCEPTION
            case 0xC000008C: return true; // ARRAY_BOUNDS_EXCEEDED
            case 0xC000008D: return true; // FLOAT_DENORMAL_OPERAND
            case 0xC0000094: return true; // INTEGER_DIVIDE_BY_ZERO
            case 0xC00000FD: return true; // STACK_OVERFLOW
            case 0xC0000139: return true; // RANGE_CHECK
            case 0xC0000374: return true; // HEAP_CORRUPTION
            case 0xC0000409: return true; // FAST_FAIL (stack cookie, /GS)
            case 0xC000041D: return true; // FATAL_USER_CALLBACK
            case 0xC0000602: return true; // FAIL_FAST_EXCEPTION
            case 0xE06D7363: return false; // C++ throw -- captured, not reported here
            case 0x80000003: return false; // BREAKPOINT
            case 0x80000004: return false; // SINGLE_STEP
            default: return false;
            }
        }
    }

    // -----------------------------------------------------------------------
    // Reading memory that may not be there
    // -----------------------------------------------------------------------

    inline bool readable(const void* p) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(p, &mbi, sizeof(mbi)) != sizeof(mbi)) return false;
        if (mbi.State != MEM_COMMIT) return false;
        if (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
        const uintptr_t start = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        const uintptr_t end = start + mbi.RegionSize;
        const uintptr_t a = reinterpret_cast<uintptr_t>(p);
        return a >= start && a < end;
    }

    // __try is only legal in a function that needs no object destruction, so
    // these raw dereferences are isolated here and every caller stays clean.
    // VirtualQuery already filters, but a page can be unmapped between the
    // check and the read, hence the handler.
    inline bool safe_read(const void* p, uintptr_t* out) {
        __try {
            *out = *static_cast<const uintptr_t*>(p);
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    inline bool safe_read32(const void* p, uint32_t* out) {
        __try {
            *out = *static_cast<const uint32_t*>(p);
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    // A bounded raw byte copy, isolated for the same reason as the two above:
    // __try needs a frame with no destructible objects, and every caller of this
    // wants to print bytes it does not own.
    inline bool safe_read_bytes(const void* p, char* out, size_t cap) {
        if (!p || !out || cap == 0) return false;
        __try {
            std::memcpy(out, p, cap);
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    // "TarkovAddons.dll+0x<RVA>" for an address inside this module, or false if
    // it is elsewhere. Written into a caller-supplied buffer: no std::string on a
    // fault path. The module name is spelled out because image_name() cannot name
    // a manual-mapped image, but the recorded base/extent always can.
    inline bool rva_of(uintptr_t addr, char* out, size_t cap) {
        if (!g_base || !out || cap < 4) return false;
        const uintptr_t lo = reinterpret_cast<uintptr_t>(g_base);
        if (addr < lo || addr >= lo + g_size) return false;
        std::snprintf(out, cap, "TarkovAddons.dll+0x%llX",
                      static_cast<unsigned long long>(addr - lo));
        return true;
    }

    // The unhandled filter's scoped no-chain predicate: a fault address inside
    // this manual-mapped module is ours, so on_unhandled reports it and does
    // not hand the exception to whatever filter held the slot before us (a
    // foreign crash reporter running in a process whose state is already gone).
    // Addresses anywhere else keep the chain, so the game's own reporter still
    // sees its crashes.
    inline bool fault_in_this_module(uintptr_t addr) {
        if (!g_base || !g_size) return false;
        const uintptr_t lo = reinterpret_cast<uintptr_t>(g_base);
        return addr >= lo && addr - lo < g_size;
    }

    // -----------------------------------------------------------------------
    // Which image is this address in?
    // -----------------------------------------------------------------------
    //
    // Added 2026-10-03, for a crash this file DID report and could not name.
    //
    // 22:39:37, boot + 260 ms, on the injection thread: an execute fault at
    // address 0 (ExceptionInformation[0] == 8), i.e. a call through a null
    // pointer, inside dxhook::init(). Two frames came back, and disassembly
    // showed both were stale stack words -- one in create_window's epilogue
    // after it had already returned, one in the middle of an inlined memcpy.
    // The reason they were stale is the reason this section exists:
    //
    // fill_frames() kept ONLY words that landed in OUR address range. So any
    // frame in d3d11, dxgi, ntdll or KERNELBASE -- which is where the caller of
    // a null call through a COM/D3D boundary actually lives -- was dropped
    // silently, and a deeper word of ours was reported in its place as
    // "frame 0". The filter was hiding the answer.
    //
    // Two constraints shaped the implementation.
    //
    // 1. IT MUST NOT WALK THE PEB. in_executable_section()'s comment records
    //    that RtlLookupFunctionEntry with a null ImageBase walks the loader
    //    lists and that doing so FAULTS from inside a VEH -- measured, not
    //    reasoned. So there is no module enumeration here. Instead one
    //    VirtualQuery gives the allocation base, and the PE header at that base
    //    gives SizeOfImage. No list, no locks, no allocation.
    //
    // 2. IT MUST NOT TRUST __except. This is the bug the first version of this
    //    section had, and it killed the test suite the day it was written, so
    //    the reason is recorded rather than the fix alone.
    //
    //    The first version read foreign PE headers through safe_read16/32,
    //    which are __try/__except. That is a trap here, because a __except does
    //    NOT fire for a fault raised inside a vectored exception handler --
    //    Windows terminates instead (the same measured fact as above, and the
    //    reason guarded_enrich()'s own __except is decorative on the VEH path).
    //    So an uncommitted header page did not become a false "not an image",
    //    it became a dead process. Symptom: tools/probe_test went from 45/45 to
    //    22/45, with the benign `caught` child dying 0xC0000005 on a HANDLED
    //    throw and writing nothing at all.
    //
    //    The rule this section now follows: on the VEH path, VirtualQuery is the
    //    only thing allowed to decide whether a read is safe, because it cannot
    //    fault. __except is a belt-and-braces measure outside this path (emit),
    //    and never the primary guard inside it.
    //
    // 3. THE NAME MUST NOT COME FROM THE LOADER. The arming line prints our own
    //    base as "X3DAudio1_7.dllDAudio1_7.dlll": for a manual-mapped image the
    //    loader entry is unusable, and any name read from it is borrowed from a
    //    neighbour. The PE carries the real one, in its export directory, and
    //    reading it from the image is both safer and more accurate than asking
    //    Windows who it thinks we are.
    //
    // What this still does NOT give is an unwound stack. This is a scan of
    // stack words that happen to be code addresses, and words that are not
    // (data, registers spilled mid-call, anything outside a mapped image) are
    // skipped. The counts of what was skipped are reported alongside the frames
    // so that a reader can see whether a frame is missing rather than having to
    // assume none was.
    //
    // A NOTE ON WHAT WAS DELIBERATELY NOT ADDED. The obvious discriminator for
    // "is this word a live return address or residue" is to check whether a CALL
    // instruction ends at it. It was implemented, measured against the 22:39:37
    // frames, and removed: 0x124542 really is the return address of a
    // `call __security_check_cookie`, so the test would have labelled the stale
    // word as a live frame and made the report MORE confident, not less. The
    // honest signal is the slot offset, which shows depth and lets a gap be seen.

    constexpr int kModNameMax = 28;

    // Is [p, p+n) inside one committed, unguarded region? The only safety test
    // permitted on the capture path -- see note 2 above.
    inline bool readable_range(uintptr_t p, uintptr_t n) {
        if (!p || !n) return false;
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<const void*>(p), &mbi, sizeof(mbi)) != sizeof(mbi))
            return false;
        if (mbi.State != MEM_COMMIT) return false;
        if (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
        const uintptr_t s = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        if (p < s) return false;
        const uintptr_t e = s + mbi.RegionSize;
        return n <= e && p + n <= e;
    }

    inline bool safe_read16(const void* p, uint16_t* out) {
        __try {
            *out = *static_cast<const uint16_t*>(p);
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    // __try-isolated 16-bit write, the write twin of safe_read16. Used by the
    // case-12 continuation to zero a klass field_count word.
    inline bool safe_write16(void* p, uint16_t v) {
        __try {
            *static_cast<volatile uint16_t*>(p) = v;
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    // Everything known about one mapped image.
    struct ImageInfo {
        uintptr_t base = 0;
        uintptr_t size = 0;
        bool ours = false;
    };

    // Parse the PE header at `base`, which must already be an allocation base.
    //
    // Every read below is preceded by readable_range() over the exact span it
    // touches. That is four extra VirtualQuery calls per IMAGE, not per stack
    // word, because fill_frames() caches this and only re-parses when the base
    // changes -- and a run of return addresses is nearly always in one image.
    // The alternative, one parse per candidate word, was measured at roughly
    // 2000 extra VirtualQuery calls per captured event and was rejected.
    inline bool image_info(uintptr_t base, ImageInfo& out) {
        // BUILT LOCALLY AND PUBLISHED ONLY ON SUCCESS.
        //
        // The first version of this zeroed `out` on the way in, so a FAILED
        // parse left the caller's ImageInfo empty. That is harmless for a
        // caller that checks the return value -- and fill_frames() does --
        // but fill_frames() also CACHES: it keeps `cached` and re-parses only
        // when the image base changes. A failed parse therefore left `cached`
        // empty while `cachedBase` still named the image, and the next word
        // in that image skipped the re-parse and was range-checked against an
        // empty image: `value >= cached.base + cached.size` is then true for
        // every value, so every remaining frame in that image was counted as
        // "not in any image" and LOST.
        //
        // It is not a rare shape. image_info() fails for any allocation that
        // does not begin with a PE header -- a heap block, a JIT region, and
        // the manually-mapped image this project ships, whose DOS and NT
        // headers were never copied (see find_image_base). So in the game the
        // first non-image word on the stack was enough to cost every frame
        // after it in the same image.
        ImageInfo tmp;
        if (!base) return false;
        if (!readable_range(base, 0x40)) return false;

        uint16_t dos = 0;
        if (!safe_read16(reinterpret_cast<const void*>(base), &dos) || dos != 0x5A4D) return false;
        uint32_t lfanew = 0;
        if (!safe_read32(reinterpret_cast<const void*>(base + 0x3C), &lfanew)) return false;
        if (lfanew < 0x40 || lfanew > 0x1000) return false;

        // PE signature (4) + COFF header (20) + enough of the optional header to
        // reach SizeOfImage at +0x38.
        if (!readable_range(base + lfanew, 0x58)) return false;
        uint32_t sig = 0;
        if (!safe_read32(reinterpret_cast<const void*>(base + lfanew), &sig) || sig != 0x00004550) return false;
        uint32_t img = 0;
        if (!safe_read32(reinterpret_cast<const void*>(base + lfanew + 0x50), &img)) return false;
        if (img < 0x1000 || img > 0x40000000) return false;

        tmp.base = base;
        tmp.size = img;
        tmp.ours = (g_base != nullptr && base == reinterpret_cast<uintptr_t>(g_base));

        // The name is NOT resolved here. See the note above: the export
        // directory's Name field is not a reliable source (measured: reading it
        // lands ~44 bytes before the real string on ntdll), and the name is only
        // wanted at emit time anyway, which is not the VEH path. image_name()
        // asks the loader there instead.
        out = tmp;
        return true;
    }

    // Forward declaration: image_name() below falls back to the lock-free module
    // table (defined further down this file, next to refresh_module_table) when the
    // loader cannot name a base -- the exact case for GameAssembly, whose decrypted
    // image can be unlinked from the loader lists and so has no loader name to give.
    // The table carries it once note_game_assembly() has published it from the init
    // thread; see that helper for why EnumProcessModules alone cannot be trusted.
    inline bool module_name_from_table(uintptr_t base, char* out, size_t cap);

    // Re-resolve a name at EMIT time from a stored base.
//
// Why here and not on the capture path, which is the whole design of this:
//   - emit() is not called from the vectored handler. It runs from
//     report_fatal / on_unhandled / on_terminate, and by then we are already
//     dying, so a loader query that walks the PEB is a far smaller risk than on
//     the path that measured a PEB walk as fatal.
//   - it produces a better answer. GetModuleFileNameA gives the loader's own
//     path, where reading the export directory gave a wrong string: measured on
//     ntdll, IMAGE_EXPORT_DIRECTORY.Name resolved to an RVA about 44 bytes
//     BEFORE the actual "ntdll.dll", so the name came back as mojibake. The PE
//     layout was not the problem -- it was the wrong assumption that the field
//     holds the module name and nothing else needs validating.
//   - the name is never needed to DECIDE anything. Only in_image, the size and
//     the code/data test decide that; a name is decoration on a line a human
//     reads. Deciding on decoration is how the 0x0 fault lost its caller in the
//     first place.
//
// A module that cannot be named -- including OUR OWN image, which is manual-mapped
// and therefore not in the loader lists -- prints as "<unnamed image>", and a
// frame in it is still marked <this module> so the reader is never left guessing
// whether it resolves against our .map.
inline bool image_name(uintptr_t base, char* out, size_t cap) {
    if (!base || !out || cap < 2) return false;
    out[0] = '\0';
    char path[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameA(reinterpret_cast<HMODULE>(base), path,
        static_cast<DWORD>(sizeof(path)));
    if (!n || n >= sizeof(path)) {
        // The loader has no name for this base. That is not the same as "there is
        // nothing to say": GameAssembly is the decrypted image the mod maps, and it
        // can be unlinked from the loader lists while still mapped and readable, so
        // GetModuleFileNameA fails on it while the mod's own base/SizeOfImage are
        // authoritative. The lock-free table carries it after note_game_assembly(),
        // so try that before giving up -- the histogram and frame lines then read
        // "GameAssembly.dll+0x..." instead of "<unnamed image>".
        return module_name_from_table(base, out, cap);
    }

    // Basename. These names share a 1 KB line buffer with an address, a slot
    // offset and an RVA, and the directory part is what gets truncated.
    unsigned start = 0;
    for (unsigned i = 0; i < n; ++i)
        if (path[i] == '\\' || path[i] == '/') start = i + 1;

    unsigned i = 0;
    const unsigned room = static_cast<unsigned>(cap) - 1;
    for (; i < room && start + i < n && path[start + i]; ++i) out[i] = path[start + i];
    out[i] = '\0';
    return i != 0;
}

    // How format_module_rva() classifies an address for a report line.
    constexpr int kAddrOurs = 1;             // [g_base, g_base+g_size): "TarkovAddons.dll+0x<RVA>"
    constexpr int kAddrForeignNamed = 0;     // another image, loader named it: "<name>+0x<RVA>"
    constexpr int kAddrForeignUnnamed = -1;  // another image, loader could not name it
    constexpr int kAddrOutside = -2;         // in no known image: "<outside this module>"

    // Format an address as "<module>+0x<RVA>" for a report line, checking THIS
    // module first by its recorded base and extent.
    //
    // This exists because of the manual map. Our image is not correctly in the
    // loader lists, so image_name() cannot name it and image_info() may not even
    // find its PE headers (the DOS/NT headers are not guaranteed to have been
    // copied to the allocation base). The probe records its own base and extent at
    // install (g_base / g_size), so the ADDRESS RANGE is the only identity that
    // always works for us.
    //
    // Every other address reuses the existing machinery -- image_info() to find the
    // image, image_name() to name it -- exactly as the frame emitters already do,
    // so foreign frames (GameAssembly, UnityPlayer, ...) keep their names. Only the
    // report path calls this: image_name() asks the loader, and that walk is the
    // same one the frame emitters already accept once the process is dying.
    inline int format_module_rva(uintptr_t addr, char* out, size_t cap) {
        if (!out || cap < 2) return kAddrOutside;
        out[0] = '\0';
        if (!addr) {
            std::snprintf(out, cap, "<outside this module>");
            return kAddrOutside;
        }

        // Ours first, from the recorded extent, before any loader query: the
        // manual map is the one image the loader is guaranteed to get wrong.
        const uintptr_t lo = reinterpret_cast<uintptr_t>(g_base);
        if (g_base && g_size && addr >= lo && addr < lo + g_size) {
            std::snprintf(out, cap, "TarkovAddons.dll+0x%llX",
                          static_cast<unsigned long long>(addr - lo));
            return kAddrOurs;
        }

        // Foreign: resolve the image from the address the same way the real
        // backtrace does, then name it through the loader.
        uintptr_t base = 0;
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi))
            && mbi.AllocationBase)
            base = reinterpret_cast<uintptr_t>(mbi.AllocationBase);
        ImageInfo info{};
        if (!base || !image_info(base, info) || addr < info.base
            || addr >= info.base + info.size) {
            std::snprintf(out, cap, "<outside this module>");
            return kAddrOutside;
        }
        char name[kModNameMax] = {};
        const bool named = image_name(base, name, sizeof(name));
        std::snprintf(out, cap, "%s+0x%llX",
                      named ? name : "<unnamed image>",
                      static_cast<unsigned long long>(addr - info.base));
        return named ? kAddrForeignNamed : kAddrForeignUnnamed;
    }

    // Name the REGION an out-of-image stack word lives in. This is the complement
    // of format_module_rva(): those words FAILED image_info (a heap block, a JIT
    // region, a stripped/manual-mapped module, or a word past a module's
    // SizeOfImage), so no PE header can be assumed here. It asks VirtualQuery for
    // the region type and GetModuleFileNameA (through image_name, which also
    // consults the lock-free module table for GameAssembly) for the name of an
    // image region, and falls back to a plain heap/stack/mapped/unmapped label
    // when there is no module. REPORT path only: image_name takes the loader
    // lock, which is safe once the process is dying and is NOT safe in the VEH.
    inline void format_region_owner(uintptr_t addr, char* out, size_t cap) {
        if (!out || cap < 2) return;
        out[0] = '\0';
        if (!addr) { std::snprintf(out, cap, "null"); return; }
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi)) != sizeof(mbi)
            || mbi.State != MEM_COMMIT || !mbi.AllocationBase) {
            std::snprintf(out, cap, "unmapped");
            return;
        }
        const uintptr_t base = reinterpret_cast<uintptr_t>(mbi.AllocationBase);
        if (mbi.Type == MEM_IMAGE) {
            char name[kModNameMax] = {};
            if (image_name(base, name, sizeof(name)))
                std::snprintf(out, cap, "%s+0x%llX", name,
                              static_cast<unsigned long long>(addr - base));
            else
                std::snprintf(out, cap, "<unnamed image>+0x%llX",
                              static_cast<unsigned long long>(addr - base));
            return;
        }
        if (mbi.Type == MEM_MAPPED) {
            std::snprintf(out, cap, "mapped (shared/file)");
            return;
        }
        // MEM_PRIVATE covers the process heap, every thread stack and JIT code;
        // VirtualQuery cannot tell those three apart, and the label says so
        // rather than pretending to.
        std::snprintf(out, cap, "heap/stack (private)");
    }

    // Is `addr` in EXECUTABLE code of this module, as opposed to data?
    //
    // RtlLookupFunctionEntry is the test, not a section walk. It consults .pdata, which the
    // linker emits only for functions, so it returns non-null for a code address and null
    // for a .rdata/.data one. That is exactly the code-vs-data question, answered by a
    // function the OS already provides -- and it needs no PE headers, which matters
    // because this image is manual-mapped and its headers may not have been copied (the
    // same reason mapped_extent falls back to a VirtualQuery walk).
    //
    // Why this exists: a "frame" that is really a stack *value* landing in our address
    // range gets symbolized to whatever function precedes it and reads as a call chain.
    // That happened on 2026-10-02 -- four of seven reported frames resolved to
    // compiler-generated STRING LITERALs in .rdata -- and the resulting chain was pure
    // invention.
    inline bool in_executable_section(uintptr_t addr) {
        if (!addr) return false;
        // g_base is passed rather than nullptr, and that one argument is worth a
        // crash on its own.
        //
        // With a null ImageBase, RtlLookupFunctionEntry calls RtlPcToFileHeader
        // itself, which walks the PEB's InLoadOrderModuleList to find which module
        // contains `addr`. Called from inside a vectored exception handler that
        // walk faults -- measured, not reasoned: tools/probe_test with this call
        // made the child die 0xC0000005 on its first throw, and passed the instant
        // the base was supplied instead. So the frame walk was not merely useless
        // here, it was one of the ways this VEH killed the process.
        //
        // It also could not have been trusted, and that part of the reasoning was
        // WRONG when this was first written -- corrected 2026-10-03 against the
        // minidump of the 12:38 crash. The claim was that a manual-mapped image
        // is not in the loader lists at all, so the search could never find our
        // base and every one of our return addresses would have been counted as
        // a data word. The dump's module list says otherwise: it carries an entry
        // named `C:\Battlestate Games\BsgLauncher\TarkovAddons.dll` at exactly
        // our base (0x7FFF9AD90000, size 0x9DD000). So an entry exists and the
        // walk might well have succeeded.
        //
        // That does not rescue the null form -- it faulted, reproducibly, and
        // supplying the base stops it -- but it does mean the failure is a fault
        // in the loader-list walk, not a lookup that was bound to come back empty.
        // Which is the more interesting defect and is still unexplained. The
        // arming line's mangled loader name ("X3DAudio1_7.dllDAudio1_7.dlll",
        // for our own base) says the entry WER found is not one the normal path
        // can use, so a walk over a partially-registered entry is a plausible
        // cause; that is a hypothesis, not a measurement.
        //
        // g_base is captured at install time, so passing it is both correct and
        // the cheap option: one .pdata binary search inside a module we already
        // hold open, instead of a list walk over someone else's registration.
        DWORD64 base = reinterpret_cast<DWORD64>(g_base);
        // Takes a control-PC (DWORD64), not a pointer to one: that is the address
        // being asked "is there an unwind record covering you?". A
        // PRUNTIME_FUNCTION* here is a type error (C2664), not a silent miscompile.
        return RtlLookupFunctionEntry(static_cast<DWORD64>(addr), &base, nullptr) != nullptr;
    }

    // The same test, for an arbitrary image.
    //
    // This is the form that makes foreign frames usable, and it is only possible
    // now that image_at() can name the image's base without the PEB. Passing
    // that base is what stops RtlLookupFunctionEntry doing its own loader-list
    // walk, which faults from inside a VEH -- so the fix for our own module and
    // the fix for everyone else's are the same fix.
    //
    // For an image whose linker emitted no .pdata this returns false, and a real
    // foreign frame is dropped. That is a false NEGATIVE, which is the safe
    // direction: it costs a frame, it does not invent one.
    inline bool in_executable_section_at(uintptr_t addr, uintptr_t imageBase) {
        if (!addr || !imageBase) return false;
        DWORD64 base = static_cast<DWORD64>(imageBase);
        return RtlLookupFunctionEntry(static_cast<DWORD64>(addr), &base, nullptr) != nullptr;
    }

    // Hash of the (code, caller) pair, masked to the origin table.
    //
    // Both halves are mixed, not just the address: two codes raised from the same
    // helper would otherwise collide into one slot and have to share a count,
    // which is the same merged-slot mistake kCodeSlots' comment records at 8 slots.
    inline size_t origin_slot(const uint32_t code, const uintptr_t addr) {
        uint64_t h = static_cast<uint64_t>(addr >> 4)
                   ^ (static_cast<uint64_t>(code) * 0x9E3779B97F4A7C15ull);
        h ^= h >> 29;
        return static_cast<size_t>(h & (kOriginSlots - 1));
    }

    // The first stack word at or above `sp` that is a return address into some
    // image's executable section, EXCLUDING the raise site itself.
    //
    // `site` is excluded because for every code that motivates this it IS frame
    // zero: RaiseException for the two floods (0x40010006, 0xE06D7363), the
    // faulting instruction for an AV. Keeping it would rebuild the code histogram
    // one row per code and call it an origin.
    //
    // WHAT "ORIGIN" MEANS, which is the whole content of this function and the
    // thing the first version of it got wrong. It was "the first code frame above
    // the site", and that is the raise PLUMBING for every raised exception: the
    // caller of RaiseException is inside the raise machinery, so a session's two
    // biggest codes both collapsed onto one meaningless KERNELBASE frame -- 11,451
    // of 11,820 DBG_PRINTEXCEPTION_C on 2026-10-18. It is now "the first code frame
    // that has LEFT the site module", with the immediate caller as the fallback
    // when the bound is reached without leaving. The raise site's own module is
    // never where the interesting caller is.
    //
    // Deliberately NOT fill_frames(). That walks kStackWords and fills the ring's
    // frame arrays; this returns one address and leaves the ring alone, because the
    // ring is 24 entries and this runs ~16,000 times. Same VirtualQuery-gated
    // reads, same image cache, same RtlLookupFunctionEntry code-vs-data test --
    // reused rather than reimplemented so the two cannot disagree about what
    // counts as a frame.
    inline bool first_caller(uintptr_t sp, uintptr_t site,
                            uintptr_t& outAddr, uintptr_t& outBase) {
        if (!sp) return false;

        // The site module, so the walk knows when it has left the raise machinery.
        // Best effort: one VirtualQuery, and a site we cannot classify simply means
        // "no module to skip", which degrades to the immediate-caller behaviour.
        uintptr_t siteBase = 0;
        if (site) {
            MEMORY_BASIC_INFORMATION siteMbi{};
            if (VirtualQuery(reinterpret_cast<const void*>(site), &siteMbi, sizeof(siteMbi)) == sizeof(siteMbi)
                && siteMbi.AllocationBase)
                siteBase = reinterpret_cast<uintptr_t>(siteMbi.AllocationBase);
        }

        ImageInfo cached;
        uintptr_t cachedBase = 0;
        bool haveCached = false;
        uintptr_t immediateAddr = 0;
        uintptr_t immediateBase = 0;
        bool haveImmediate = false;

        for (int i = 0; i < kOriginWords; ++i) {
            const uintptr_t at = sp + (static_cast<uintptr_t>(i) * sizeof(uintptr_t));
            if (!readable(reinterpret_cast<const void*>(at))) continue;
            uintptr_t value = 0;
            if (!safe_read(reinterpret_cast<const void*>(at), &value)) continue;

            // Range pre-filter BEFORE the kernel call. A raise frame is mostly small
            // integers, flags and nulls, and VirtualQuery is the expensive part of
            // this walk. Both bounds are user-space on Windows x64: nothing below
            // the first page is a pointer to an image, and nothing at or above
            // 0x7FFFFFFFFFFFull is in user space (that is the 48-bit and 57-bit
            // boundary), so a word outside it cannot be the caller we are after.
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
            if (value == site) continue;                     // the raise site itself
            if (!in_executable_section_at(value, cached.base)) continue;

            // The immediate caller, kept only as the fallback. See the rule above.
            if (!haveImmediate) {
                immediateAddr = value;
                immediateBase = base;
                haveImmediate = true;
            }
            // THE RULE: the first code frame that has LEFT the site module.
            //
            // The caller of OutputDebugString is never inside KERNELBASE, and the
            // caller of RaiseException is never inside wherever RaiseException is.
            // Returning the immediate caller therefore answered "which frame of the
            // raise plumbing did we stop on" for exactly the two codes that dominate
            // a session -- measured 2026-10-18 pid 24444, KERNELBASE+0x8A901 x7425
            // and +0xC3D2C x3994 out of 11820, both inside the helper that raised
            // the event.
            //
            // For an ACCESS_VIOLATION the site is the faulting instruction rather than
            // a helper, and skipping its module gives the module boundary above the
            // fault instead of the exact caller. That is the trade, and it is the
            // right way round for the question this table exists to answer: if an AV's
            // origin lands outside GameAssembly and outside TarkovAddons then the game
            // faulted inside its own code, and if it lands in TarkovAddons then WE
            // called in. The exact game function that made the call is a question for
            // a deep-captured fatal event, which this table is not.
            if (!siteBase || base != siteBase) {
                outAddr = value;
                outBase = base;
                return true;
            }
        }
        // Bound reached without leaving the site module: the immediate caller is a
        // worse answer than nothing only if there isn't one, and there usually is.
        if (haveImmediate) {
            outAddr = immediateAddr;
            outBase = immediateBase;
            return true;
        }
        return false;
    }

    // Bump the (code, caller) bucket. Called once per exception from
    // capture_head(), so it is on the hot path for every raise in the process.
    //
    // Lock-free for the same reason count_code is: this runs inside the vectored
    // exception handler and a lock taken there can deadlock against whatever
    // already held it.
    inline void count_origin(const EXCEPTION_RECORD* rec, uintptr_t sp) {
        if (!rec) return;
        uintptr_t addr = 0;
        uintptr_t base = 0;
        const uintptr_t site = reinterpret_cast<uintptr_t>(rec->ExceptionAddress);
        if (!first_caller(sp, site, addr, base)) {
            // Recorded as unattributed rather than dropped: "we walked 96 words and
            // found no code frame" is information about the walk's reach, and
            // silently folding it into a total would make a too-short bound
            // indistinguishable from perfect attribution.
            g_origin_unattributed.fetch_add(1, std::memory_order_relaxed);
            return;
        }

        const uint32_t code = rec->ExceptionCode;
        const size_t home = origin_slot(code, addr);
        for (size_t i = 0; i < kOriginSlots; ++i) {
            const size_t slot = (home + i) & (kOriginSlots - 1);
            const uintptr_t cur = g_origin_addr[slot].load(std::memory_order_relaxed);
            if (cur == addr) {
                // g_origin_code is 0 until the claiming thread publishes it, so a
                // slot that has been claimed but not finished reads as "not ours"
                // here and is retried by the probe loop below rather than
                // mis-counted under a code that is not yet visible.
                const uint32_t c = g_origin_code[slot].load(std::memory_order_acquire);
                if (c == code) {
                    g_origin_count[slot].fetch_add(1, std::memory_order_relaxed);
                    return;
                }
                continue;
            }
            if (cur == 0) {
                uintptr_t expected = 0;
                if (g_origin_addr[slot].compare_exchange_strong(expected, addr,
                        std::memory_order_acq_rel, std::memory_order_relaxed)) {
                    g_origin_code[slot].store(code, std::memory_order_release);
                    g_origin_base[slot].store(base, std::memory_order_release);
                    g_origin_count[slot].fetch_add(1, std::memory_order_relaxed);
                    return;
                }
                continue;
            }
        }
        // Table full: 32 distinct (code, caller) pairs. Unlike kCodeSlots -- where
        // the comment argues 16 distinct codes is unreachable -- 32 caller pairs is
        // NOT absurd for a long session with several exception sources. Counted as
        // unattributed so the shortfall is visible instead of silently capping.
        g_origin_unattributed.fetch_add(1, std::memory_order_relaxed);
    }

    // -----------------------------------------------------------------------
    // CAPTURE -- split into a cheap head and an expensive tail, because the
    // thread that most needs this code captured is the thread least able to
    // run it. See the 2026-10-03 note at the top of this file.
    // -----------------------------------------------------------------------

    // The head of an Event: every field except the frames.
    //
    // This is the half that must never fault. It makes no import call, walks
    // no stack, and needs no local buffers -- about twenty bytes of stack and
    // nothing else. `tid` is passed in rather than read here precisely so:
    // GetCurrentThreadId() is an IAT call preceded by a return-address push,
    // and on 2026-10-03 that push is the instruction that killed the process.
    // Zero means "not read" and is printed as such.
    inline void fill_head(Event& e, uint32_t slot, const EXCEPTION_RECORD* rec,
                          uintptr_t sp, uint32_t tid) {
        // Nothing here touches ready or gen: the slot's publication protocol belongs
        // to capture_head() and guarded_enrich(), which are the two places that hold a
        // Slot. An Event handed to fill_head is already inside a claimed slot, and
        // this function's whole contract is that it cannot fail -- so the fewer
        // cross-cutting concerns it carries, the smaller the chance of it being the
        // thing that changes one of them.
        e.seq = slot;
        e.code = rec->ExceptionCode;
        e.flags = rec->ExceptionFlags;
        e.tid = tid;
        e.site = reinterpret_cast<uintptr_t>(rec->ExceptionAddress);
        e.sp = sp;
        const ULONG_PTR n = rec->NumberParameters > 4 ? 4 : rec->NumberParameters;
        for (ULONG_PTR i = 0; i < n; ++i)
            e.param[i] = static_cast<uintptr_t>(rec->ExceptionInformation[i]);
        e.nframes = 0;
        e.nours = 0;
        e.ndata = 0;
        e.nout = 0;
        e.nout_samp = 0;
        e.nout_unmapped = 0;
        e.nout_private = 0;
        e.nout_mapped = 0;
        e.nout_img_bases = 0;
        // walked and deep are the two fields the TAIL writes, and until 2026-10-18
        // they were the only two it did not clear here. A head-only capture into a
        // ring slot whose previous occupant had been walked therefore inherited
        // walked=true and deep=true, and the report said "scan of stack words, 0
        // skipped" about a stack nobody looked at. That is the one sentence this
        // file exists not to say, produced by the field that was supposed to
        // prevent it.
        e.walked = false;
        e.deep = false;
    }

    // Record one OUT-OF-IMAGE stack word (a word the scan counted as `nout`
    // rather than collecting as a frame) with its address and slot offset, and
    // fold it into the coarse summary. Runs on the CAPTURE path, so it does
    // nothing but write into the preallocated Event: no API call, no allocation,
    // no lock.
    //
    // The address is the stack WORD VALUE -- a candidate return address or a
    // pointer that landed in a region the scan could not resolve to a PE image.
    // Attribution (which MODULE, or heap/stack/unmapped) is deferred to emit time
    // (format_region_owner), because naming a module takes the loader lock and is
    // exactly what must not run inside a vectored handler.
    //
    // `mbi_state`/`mbi_type`/`mbi_base` are the MEMORY_BASIC_INFORMATION fields
    // the caller already obtained from the one VirtualQuery the scan does per
    // word -- no extra kernel call happens here.
    inline void note_out_image(Event& e, uintptr_t value, uint16_t slotOff,
                               uint32_t mbi_state, uint32_t mbi_type, uintptr_t mbi_base) {
        ++e.nout;
        // Sample the first few, innermost first, so the report can name the
        // region each lives in. Bounded: the scan may classify thousands of
        // words, but only kOutImageSamples are kept as addresses.
        if (e.nout_samp < kOutImageSamples) {
            e.out_slot[e.nout_samp] = slotOff;
            e.out_addr[e.nout_samp] = value;
            ++e.nout_samp;
        }
        // The summary covers EVERY out-of-image word (samples included), so the
        // words past the sample window are still described rather than merged
        // into one count.
        if (mbi_state != MEM_COMMIT || !mbi_base) {
            ++e.nout_unmapped;              // not committed / guarded / no base
        } else if (mbi_type == MEM_IMAGE) {
            // A mapped image whose word fell outside SizeOfImage, or whose
            // header parse failed. Bucket by allocation base; the name is
            // resolved at emit time from the base.
            for (uint8_t i = 0; i < e.nout_img_bases; ++i) {
                if (e.out_img_base[i] == mbi_base) { ++e.out_img_count[i]; return; }
            }
            if (e.nout_img_bases < kOutImageBases) {
                e.out_img_base[e.nout_img_bases] = mbi_base;
                e.out_img_count[e.nout_img_bases] = 1;
                ++e.nout_img_bases;
            }
        } else if (mbi_type == MEM_MAPPED) {
            ++e.nout_mapped;                // shared memory / mapped file section
        } else {
            ++e.nout_private;               // MEM_PRIVATE: heap, thread stack, JIT
        }
    }

    // The tail of an Event: stack words that are code addresses in ANY mapped image,
    // innermost first, each with its slot offset from SP and the image it came from.
    //
    // CHANGED 2026-10-03. This used to keep only words inside OUR address range:
    //
    //     if (!rva_of(value, rva, sizeof(rva))) continue;   // ours or nothing
    //     if (in_executable_section(value)) e.frames[e.nframes++] = value;
    //     else ++e.ndata;
    //
    // which is defensible until it is measured against a real crash. On 22:39:37
    // it reported two frames for an execute fault at address 0 -- a call through
    // a null pointer -- and both were stale words from dxhook that had already
    // run. The real caller was somewhere else entirely, and this filter is the
    // reason it was not in the report: a frame in d3d11, dxgi, ntdll or
    // KERNELBASE was dropped without a word, and a deeper word of OURS was
    // printed in its place with a lower frame number. The filter was not just
    // lossy, it was actively misleading, because it renumbered what survived.
    //
    // Now every word that lands in a mapped image is kept, named by that image.
    // The three skip counts (frames / ndata / nout) are reported together, so a
    // reader can see what was passed over rather than inferring nothing was.
    //
    // The terminator is nframes alone now. It used to be nframes + ndata against
    // kFramesPerEvent, which meant a stack full of data words could consume the
    // whole budget before a single real frame was recorded -- and on a thread
    // whose stack is mostly spilled pointers that is the common case, not the
    // rare one.
    //
    // Cost: one VirtualQuery per candidate word (there was one already, inside
    // readable()), plus one .pdata search per KEPT FRAME rather than per kept
    // frame-in-ours. That is why this half stays behind guarded_enrich(): it is
    // still the expensive half, and the thread that needs the report most is the
    // thread least able to run it.
        // 2026-10-09: `nours` is filled here on its own budget, and the loop terminator
    // is now BOTH budgets rather than the frame budget alone. Reading the
    // crash-#2 report, this is the change that matters most: six foreign frames
    // had consumed the whole 12-frame budget by rsp+0x600, while our first frame
    // sat at rsp+0x18E8 and the innermost real caller at rsp+0x1A38. The loop had
    // already left. Nothing downstream could have fixed that.
    inline void fill_frames(Event& e, uintptr_t sp, bool deep) {
        // One VirtualQuery per candidate word, serving BOTH the readability test
        // and the allocation lookup, because on this path VirtualQuery is the
        // only thing allowed to decide whether a read is safe (see note 2 above).
        ImageInfo cached;
        uintptr_t cachedBase = 0;
        bool haveCached = false;

                for (int i = 0; i < kStackWords; ++i) {
            // THE TERMINATOR, AND THE BUG THAT WAS HERE FOR ONE COMMIT.
            //
            // The first version of the deep scan used
            //     if (e.nframes >= kFramesPerEvent && e.nours >= kOurFrames) break;
            // which quietly changed what every OTHER exception cost. fill_frames
            // runs on EVERY captured event, not only fatal ones -- a session
            // raises ~10,000 of them -- so on any stack without 12 of our frames
            // (nearly all of them; most exceptions are raised in game code) the
            // loop no longer stopped at ~12 foreign frames and ran the full 2048
            // words instead. ~10-20x more VirtualQuery and .pdata work per
            // exception, multiplied by the ~10,000 exceptions of a session.
            //
            // That was invisible without Tracy, where a session raises ~4,000.
            // With a client attached Tracy's symbolizer fails on our
            // manual-mapped, LDR-unlinked image and calls OutputDebugStringA,
            // which raises DBG_PRINT_EXCEPTION_C -- and the count goes to ~10,000.
            // The probe became the CPU hog: one thread pinned at 100% with the
            // game unresponsive, and no crash anywhere.
            //
            // The scan is therefore only deep when it is going to be READ. See
            // the note on `deep` at capture_and_maybe_report.
            const bool frames_filled = e.nframes >= kFramesPerEvent;
            const bool ours_filled = e.nours >= kOurFrames;
            if (deep ? (frames_filled && ours_filled) : frames_filled) break;
            const uintptr_t slotAddr = sp + (static_cast<uintptr_t>(i) * sizeof(uintptr_t));
            if (!readable(reinterpret_cast<const void*>(slotAddr))) continue;
            uintptr_t value = 0;
            if (!safe_read(reinterpret_cast<const void*>(slotAddr), &value)) continue;
            if (!value) continue;

            MEMORY_BASIC_INFORMATION mbi{};
            if (VirtualQuery(reinterpret_cast<const void*>(value), &mbi, sizeof(mbi)) != sizeof(mbi)
                || mbi.State != MEM_COMMIT
                || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))) {
                note_out_image(e, value, static_cast<uint16_t>(i * sizeof(uintptr_t)),
                               mbi.State, mbi.Type,
                               reinterpret_cast<uintptr_t>(mbi.AllocationBase));
                continue;
            }
            const uintptr_t base = reinterpret_cast<uintptr_t>(mbi.AllocationBase);
            if (!base) {
                note_out_image(e, value, static_cast<uint16_t>(i * sizeof(uintptr_t)),
                               mbi.State, mbi.Type, 0);
                continue;
            }

            // Parse the header only when the image changes. A run of return
            // addresses is nearly always in one image, so this is ~1 parse per
            // event rather than ~1 per word.
            if (!haveCached || base != cachedBase) {
                if (!image_info(base, cached)) {
                    note_out_image(e, value, static_cast<uint16_t>(i * sizeof(uintptr_t)),
                                   mbi.State, mbi.Type, base);
                    continue;
                }
                cachedBase = base;
                haveCached = true;
            }
            if (value < cached.base || value >= cached.base + cached.size) {
                note_out_image(e, value, static_cast<uint16_t>(i * sizeof(uintptr_t)),
                               mbi.State, mbi.Type, base);
                continue;
            }

            // Code or not? RtlLookupFunctionEntry is the right question but needs
            // the image base, which we now have -- so it works for foreign images
            // for the same reason it works for ours, which is that supplying the
            // base stops it walking the loader list. An image whose linker emitted
            // no .pdata returns false and loses a real frame: a false NEGATIVE,
            // which is the safe direction, because it costs a frame rather than
            // inventing one.
            if (!in_executable_section_at(value, cached.base)) {
                if (cached.ours) ++e.ndata;   // ours: a literal, a jump table, a constant pool
                continue;
            }

            // OUR executable frame -> the independent list, whatever the general
            // budget still has left. Deliberately collected even once nframes is
            // full: that is the whole point of the separate budget.
            if (cached.ours && e.nours < kOurFrames) {
                e.ours[e.nours] = value;
                e.our_slot[e.nours] = static_cast<uint16_t>(i * sizeof(uintptr_t));
                ++e.nours;
            }

            // THE CAP ON THE GENERAL LIST, AND IT HAS TO BE HERE.
            //
            // kFramesPerEvent is the size of frames[]/slot[]/fbase[]/frame_ours[].
            // Nothing else bounds the index. The loop TERMINATOR used to be the
            // only bound, and that is not one:
            //
            //     if (deep ? (frames_filled && ours_filled) : frames_filled) break;
            //
            // In the DEEP walk the loop only stops when BOTH budgets are full, so
            // a stack with 24-or-more foreign code frames and fewer than 12 of
            // ours -- which is the ordinary case for a crash in game or IL2CPP
            // code, and the exact case the `ours` budget was introduced for --
            // kept the loop running with e.nframes already past 24. Every
            // iteration then wrote FOUR arrays one element past its end.
            //
            // The general list is capped at kFramesPerEvent; the deep walk's
            // extra reach belongs to the `ours` list, which has its own budget
            // and its own bound above. The two lists are independent budgets and
            // the general one was never meant to grow past its array.
            //
            // What that cost, measured from the code rather than argued:
            // e.nframes is a uint8_t and frames[] has 24 entries, so the report
            // could print "frames=28" for an event that is supposed to have at
            // most 24 -- and 28 is what 2026-10-18 19:07 pid 15076 printed for
            // event #4184, the access violation that killed the process. That
            // report was read as "a slot read mid-rewrite"; it is also, and
            // more simply, the fingerprint of this write. The report's other
            // impossible fields -- <this module> on KERNEL32.DLL, an fbase of
            // <unnamed image>+0xF6E876F10461555F -- are the same write landing
            // in a neighbouring slot.
            //
            // The overflow reaches e.frames[2047] at worst, sixteen kilobytes
            // past the start of a ~700-byte struct that lives in .bss, so it
            // corrupts the ring's other slots and, for the pinned event, whatever
            // follows it. It can also reach an unmapped page and take the
            // process down inside the crash handler, which is the worst place
            // to die: the report that would have explained it is the thing that
            // died.
            if (e.nframes < kFramesPerEvent) {
                e.frames[e.nframes] = value;
                e.slot[e.nframes] = static_cast<uint16_t>(i * sizeof(uintptr_t));
                e.fbase[e.nframes] = cached.base;
                e.frame_ours[e.nframes] = cached.ours ? 1 : 0;
                ++e.nframes;
            }
        }
    }

    // Claim a ring slot and record only its head. Returns the sequence number.
    // Cheap enough to be the first thing any capture does.
    inline uint32_t capture_head(const EXCEPTION_RECORD* rec, uintptr_t sp, uint32_t tid) {
        // Before the ring write, so a slot torn by a concurrent exception cannot lose a
        // count that only this path records.
        count_code(rec);
        // After count_code and before fill_head. count_code is four atomics; this one
        // is the bounded head walk. Both are before the ring so neither can be lost
        // to a torn slot, and both are here rather than in fill_frames because
        // fill_frames only runs for events that will actually be PRINTED (deep), and
        // the point of this table is the ~16,000 exceptions that will never be.
        count_origin(rec, sp);
        const uint32_t slot = g_seq.fetch_add(1, std::memory_order_relaxed);
        Slot& s = g_ring[slot % kRing];
        // THE PUBLICATION PROTOCOL, all of it, in three stores.
        //
        //   gen  odd    a write is in flight from here on; no reader may copy
        //   ready 0     claimed, nothing trustworthy yet
        //   ... fill_head writes the head ...
        //   ready 1     the head is there
        //   ... guarded_enrich writes the tail ...
        //   ready 2     head and tail both written
        //   gen  even   settled; a reader that copies and re-checks gen may trust it
        //
        // gen goes odd FIRST and even LAST, so the commit point is the same store
        // that ends the write. The 2026-10-18 version of this had ready alone,
        // published from inside fill_head before the tail existed, and a reader that
        // trusted it got the access violation's stack back torn -- see the note on
        // Slot for that report in full.
        s.gen.fetch_add(1, std::memory_order_acq_rel);
        s.ready.store(0, std::memory_order_relaxed);
        fill_head(s.e, slot, rec, sp, tid);
        s.ready.store(1, std::memory_order_release);
        return slot;
    }

    // The tid and the frames, behind a guard.
    //
    // Everything that costs stack or reaches into the kernel lives in here and
    // nowhere else, so there is exactly one place to look when this faults. On
    // 2026-10-03 it did fault, on the main thread with under 160 bytes of stack
    // left, and it took the process down before report_fatal() was ever reached.
    //
    // The guard is legitimate only because this probe is read-only and returns
    // EXCEPTION_CONTINUE_SEARCH: a fault here was fatal anyway, so catching it
    // loses a report rather than changing the outcome. Wrapping the REPORT path
    // in the same way would be a different proposition and is deliberately not
    // done -- if reporting faults, there is nothing left to say it with.
    //
    // Returns false if the enrichment faulted, so the caller can say so.
    //
    // `with_frames` is the walk policy decision made by the caller (see the note
    // at capture_and_maybe_report): false only for the routine print codes,
    // where the scan is the 2026-10-09 100%-CPU shape -- an ODS flood paying a
    // per-event walk for frames nothing reads. It is recorded on the event as
    // `walked` so the emit paths can distinguish "not scanned" from "scanned,
    // found nothing", which is the difference this file refuses to blur.
    //
    // The pin below is deliberately NOT gated on it. It runs once per process,
    // not per event, so its deep walk is not part of any flood's cost -- and a
    // run that STARTS with a print flood is exactly when the first event's
    // frames are worth having.
    inline bool guarded_enrich(const EXCEPTION_RECORD* rec, Slot& slot, uintptr_t sp,
                               bool deep, bool with_frames) {
        Event& e = slot.e;
        bool ok = true;
        // Whether THIS call won the claim on the pinned slot.
        //
        // volatile because it is written inside the __try and read after the
        // __except: MSVC does not promise that a plain local modified in a
        // __try block keeps its value across the handler, and this flag is the
        // only thing that says the pin is ours to settle. It has no destructor,
        // so it does not make the function one that needs unwinding.
        volatile bool pin_claimed = false;
        __try {
            const uint32_t tid = GetCurrentThreadId();
            e.tid = tid;
            e.deep = deep;
            e.walked = with_frames;
            if (with_frames) fill_frames(e, sp, deep);

            // Pin the first event of the run. compare_exchange so exactly one thread
            // ever claims it, whichever gets there first.
            uint32_t expect = UINT32_MAX;
            if (g_pinned_seq.compare_exchange_strong(expect, e.seq, std::memory_order_acq_rel)) {
                pin_claimed = true;
                g_pinned.gen.fetch_add(1, std::memory_order_acq_rel);
                g_pinned.ready.store(0, std::memory_order_relaxed);
                fill_head(g_pinned.e, e.seq, rec, sp, tid);
                // The pinned walk below IS deep and DOES happen, whatever the
                // ring event's policy was -- say so on it, or a later reader
                // of this slot would be told the opposite by walked/deep.
                g_pinned.e.deep = true;
                g_pinned.e.walked = true;
                fill_frames(g_pinned.e, sp, /*deep=*/true);
                // The settle is NOT here. It is below the __except, on both
                // arms, for the reason the note there gives.
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            ok = false;
        }
        // Settle the PIN, on BOTH arms and LAST.
        //
        // The pin's walk is the deepest in this file -- 16 KB of stack scan, on
        // whichever thread happened to raise the first exception of the run --
        // so it is the walk most likely to fault, and the fault path is exactly
        // what used to skip the settle. With the settle inside the __try, a
        // faulting pinned walk jumped straight past it and left the pin with
        // gen ODD and ready 0. Permanently: g_pinned_seq had already been
        // claimed, and the compare_exchange lets exactly one thread win, so no
        // other thread could ever take the pin afterwards. Every later reader
        // then discarded it -- the report silently lost "what started this",
        // which is the whole half the pin exists to keep.
        //
        // "Is the pin mine to settle?" is answered by the flag above, which is
        // set by the one thread whose compare_exchange won the claim. A thread
        // that lost the compare_exchange therefore cannot settle a pin it does
        // not own, and a thread that faulted before reaching the claim cannot
        // settle one at all.
        //
        // The head is complete by then. fill_head() writes plain fields into a
        // claimed slot and cannot fault, so what a faulting walk leaves behind
        // is a complete head and a partial tail -- the same trade the ring
        // slot makes below, and the one that note calls correct: losing the
        // record is worse than losing the enrichment.
        if (pin_claimed) {
            g_pinned.ready.store(2, std::memory_order_release);
            // The commit. Everything a reader of the pin will read is published
            // above this line.
            g_pinned.gen.fetch_add(1, std::memory_order_release);
        }
        // Settle the slot, on BOTH arms and LAST.
        //
        // On the failure arm this is not optional. A tail that faults still leaves a
        // usable head -- code, flags, tid, site, the exception parameters and the
        // debug string all live there -- and the head is what the report is for. If
        // the slot stayed mid-write the reader would discard it and the event would
        // be lost entirely, which is the precise inversion of the 2026-10-03 lesson
        // this file already records: losing the record is worse than losing the
        // enrichment.
        slot.ready.store(2, std::memory_order_release);
        // The commit. Everything the reader will read is published above this line.
        slot.gen.fetch_add(1, std::memory_order_release);
        return ok;
    }

    // NOTE: there is deliberately no record() any more. It used to capture and
    // enrich in one unguarded call, and it was the first thing handler() ran --
    // see the 2026-10-03 note at the top. capture_head() + guarded_enrich() are
    // the only two ways into the ring, and capture_and_maybe_report() is the only
    // caller of either, so the ordering cannot be got wrong by accident later.

    // -----------------------------------------------------------------------
    // REPORT -- I/O allowed, but still no allocation and no locks
    // -----------------------------------------------------------------------

    inline void emit(const char* fmt, ...) {
        if (g_log == INVALID_HANDLE_VALUE) return;
        // A fault raised while reporting must not recurse.
        if (g_emitting.test_and_set(std::memory_order_acquire)) return;

        // The buffer is static, not on the stack. It used to be a 1 KB
        // automatic array, which is unusable on the thread that needs a report
        // most -- the 2026-10-03 crash happened with under 160 bytes of stack
        // left, and a 1 KB frame cannot fit in that however willing the code
        // is. g_emitting above already guarantees a single writer at a time,
        // so one shared buffer needs no lock of its own and nothing else in
        // this file has to change to accommodate it.
        static char buf[kLineMax];
        va_list ap;
        va_start(ap, fmt);
        const int n = std::vsnprintf(buf, sizeof(buf) - 2, fmt, ap);
        va_end(ap);
        if (n > 0) {
            // Terminate with CRLF. The first version appended nothing, so every
            // probe line ran into the next and the whole report was one
            // enormous line: unreadable in an editor, and invisible to any
            // per-line grep -- which is the only way anyone reads this file.
            DWORD len = static_cast<DWORD>(n < (int)(sizeof(buf) - 2) ? n : (int)(sizeof(buf) - 2));
            buf[len++] = '\r';
            buf[len++] = '\n';
            DWORD written = 0;
            WriteFile(g_log, buf, len, &written, nullptr);
            // The process is usually about to die. Push it to the device, not
            // just to the OS, or the tail is lost with the process.
            FlushFileBuffers(g_log);
        }
        g_emitting.clear(std::memory_order_release);
    }

    // Read a NUL-terminated printable string at a raw address into `out`.
    // Returns false for anything that is not plainly a short ASCII string, so a
    // bad pointer produces "unavailable" rather than a confident wrong answer.
    inline bool read_plain_string(uintptr_t addr, char* out, size_t cap) {
        if (!addr || cap < 2 || !readable(reinterpret_cast<const void*>(addr))) return false;
        bool ok = false;
        __try {
            for (size_t k = 0; k + 1 < cap; ++k) {
                const char c = *reinterpret_cast<const char*>(addr + k);
                if (!c) { ok = (k > 0); break; }
                if (c < 0x20 || c > 0x7E) { ok = false; break; }
                out[k] = c;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            ok = false;
        }
        if (ok) out[cap - 1] = '\0';
        return ok;
    }

    // Extract a type name from a TypeDescriptor.
    //
    // The mangled name is stored INLINE in the TypeDescriptor, not behind a
    // pointer -- which is the mistake this function's earlier version made: it
    // read a pointer from td+8 and treated that as the string address, so it
    // walked off into unrelated memory and reported nothing for every real
    // exception. The x64 layout is
    //
    //     struct TypeDescriptor { void* pVFTable; void* spare; char name[]; };
    //
    // so the name begins at +0x10. The x86 layout puts it at +0x08, and older
    // images have been seen with a pointer there instead. All four are tried and
    // the first that yields a printable string wins, so no layout assumption is
    // load-bearing and a wrong guess cannot produce a wrong answer -- it just
    // falls through to the next candidate.
    // Extract the mangled type name from a TypeDescriptor, or return false.
    //
    // Two things are load-bearing here, and both were got wrong first:
    //
    //  * The name is stored INLINE, not behind a pointer. x64 is
    //        struct TypeDescriptor { void* pVFTable; void* spare; char name[]; };
    //    so the name starts at +0x10. An earlier version read a *pointer* from
    //    td+8 and treated it as the string address.
    //
    //  * A candidate must contain '@' to be accepted. Every MSVC-mangled name
    //    does -- `?AVlength_error@std@@`, `.?AUCustomError@?A0x777e1ae0@@`,
    //    `?$vector@H@std@@` -- and nothing else at that address does. Without
    //    this test the walk accepted whatever printable bytes it happened to
    //    land on and reported them as the type: it emitted ")" for a real
    //    exception, which is worse than emitting nothing because it looks like
    //    an answer. A wrong type name sends the next hour in the wrong
    //    direction; UNRESOLVED at least says "look elsewhere".
    inline bool try_name_from_type_descriptor(uintptr_t td, char* out, size_t cap) {
        if (!td) return false;
        char cand[192] = {};
        // Inline, x64 then x86 layout.
        for (const uintptr_t at : {td + 0x10, td + 0x08}) {
            if (read_plain_string(at, cand, sizeof(cand)) && std::strchr(cand, '@')) {
                std::snprintf(out, cap, "%s", cand);
                return true;
            }
        }
        // Indirect, for images that store a pointer instead.
        for (const uintptr_t slot : {td + 0x08, td, td + 0x10}) {
            uintptr_t namePtr = 0;
            if (!safe_read(reinterpret_cast<const void*>(slot), &namePtr) || !namePtr) continue;
            if (read_plain_string(namePtr, cand, sizeof(cand)) && std::strchr(cand, '@')) {
                std::snprintf(out, cap, "%s", cand);
                return true;
            }
        }
        return false;
    }

    // Name the type behind a _ThrowInfo, if that is what `ti` is.
    //
    //   _ThrowInfo { unsigned attributes; _PMFN pfnCatch; int frameOffset;
    //                int catchableTypeArrayOffset; }
    //   -> header { int nCatchableTypes; ptr pCatchableTypes; }
    //   -> ptr[] _CatchableType { unsigned properties; TypeDescriptor* pType; }
    //
    // `attributes` is deliberately NOT range-checked. An earlier version rejected
    // anything with bits outside 0x1F, assuming a small bitfield; MSVC's
    // _ThrowFlags are _AttributeTrueMask 0x100, _AttributeJITMask 0x4000,
    // _AttributeValueMask 0x70000, so an ordinary throw failed that test. The
    // structure is validated instead: a sane array offset, a plausible type
    // count, and a printable name.
    inline bool try_name_from_throw_info(uintptr_t ti, char* out, size_t cap) {
        uint32_t arrayOff = 0;
        if (!ti || !readable(reinterpret_cast<const void*>(ti))) return false;
        if (!safe_read32(reinterpret_cast<const void*>(ti + 20), &arrayOff)) return false;
        if (arrayOff == 0 || arrayOff > 0x400) return false;
        const uintptr_t hdr = ti + arrayOff;
        uint32_t nTypes = 0;
        uintptr_t arr = 0;
        if (!safe_read32(reinterpret_cast<const void*>(hdr), &nTypes)) return false;
        if (!safe_read(reinterpret_cast<const void*>(hdr + 8), &arr)) return false;
        if (nTypes == 0 || nTypes > 64) return false;
        for (uint32_t i = 0; i < nTypes; ++i) {
            uintptr_t ct = 0;
            if (!safe_read(reinterpret_cast<const void*>(arr + i * sizeof(uintptr_t)), &ct) || !ct)
                return false;
            uintptr_t td = 0;
            if (!safe_read(reinterpret_cast<const void*>(ct + 8), &td) || !td)
                (void)safe_read(reinterpret_cast<const void*>(ct + 4), &td);
            if (try_name_from_type_descriptor(td, out, cap)) return true;
        }
        return false;
    }

    // Name the type a second, independent way: through the exception object's
    // own vtable. A polymorphic C++ exception's first word points at its vtable,
    // whose [-1] entry is a pointer to the RTTICompleteObjectLocator, whose
    // +0x0C is a TypeDescriptor RVA relative to the module base.
    //
    // This exists because the _ThrowInfo route depends on knowing which
    // ExceptionInformation slot holds the ThrowInfo, and that index is a CRT
    // implementation detail that has already been got wrong once here. The
    // vtable route does not care about slot order at all.
    // The base of the image containing `addr`, found by checking for real PE
    // headers rather than by trusting a pointer.
    //
    // RTTI stores pTypeDescriptor as an RVA relative to the module base, so the
    // base has to be known exactly. The obvious sources -- "it is one of the
    // ExceptionInformation values, masked to 64 KB" -- are a guess: an earlier
    // version did that and produced a TypeDescriptor address one field off, from
    // which it read a single ")" and reported that as the type name. A confident
    // one-character answer is worse than none.
    //
    // Image bases are 64 KB aligned, so the true base is `addr & ~0xFFFF` minus
    // some multiple of 64 KB. Each candidate is accepted only if it really does
    // begin a PE image: 'MZ', a sane e_lfanew, and 'PE\0\0' at the NT header.
    // That makes the answer verified rather than assumed.
    inline bool find_image_base(uintptr_t addr, uintptr_t* out) {
        if (!addr) return false;
        uintptr_t candidate = addr & ~static_cast<uintptr_t>(0xFFFF);
        for (int step = 0; step < 1024; ++step, candidate -= 0x10000) {
            if (candidate < 0x10000) break;
            uintptr_t mz = 0;
            if (!readable(reinterpret_cast<const void*>(candidate))) continue;
            if (!safe_read(reinterpret_cast<const void*>(candidate), &mz)) continue;
            if ((mz & 0xFFFF) != 0x5A4D) continue;                 // 'MZ'
            // e_lfanew is a DWORD at 0x3C. It must be read as 32 bits, not as the
            // 8 bytes a uintptr_t load would take: the four bytes after it are DOS
            // stub bytes that are nonzero in a normal linker output (GameAssembly's
            // are `0e 1f ba 0e`), so a 64-bit read makes the value far exceed
            // 0x100000 and the real base is rejected as not-a-PE. That is exactly
            // how the HasParentUnsafe breadcrumb lost GameAssembly's base.
            uint32_t lfanew = 0;
            if (!safe_read32(reinterpret_cast<const void*>(candidate + 0x3C), &lfanew)) continue;
            if (lfanew == 0 || lfanew > 0x100000) continue;
            uintptr_t sig = 0;
            if (!safe_read(reinterpret_cast<const void*>(candidate + lfanew), &sig)) continue;
            if ((sig & 0xFFFFFFFF) != 0x00004550) continue;       // 'PE\0\0'
            *out = candidate;
            return true;
        }
        return false;
    }

    inline bool try_name_from_vtable(const Event& e, char* out, size_t cap) {
        const uintptr_t obj = e.param[1];
        if (!obj || !readable(reinterpret_cast<const void*>(obj))) return false;
        uintptr_t vtable = 0;
        if (!safe_read(reinterpret_cast<const void*>(obj), &vtable) || !vtable) return false;
        uintptr_t col = 0;
        if (!safe_read(reinterpret_cast<const void*>(vtable - sizeof(uintptr_t)), &col) || !col)
            return false;
        uint32_t tdRva = 0;
        if (!safe_read32(reinterpret_cast<const void*>(col + 0x0C), &tdRva) || !tdRva) return false;
        // The TypeDescriptor lives in the same image as the vtable, so the base
        // is found from the vtable. find_image_base verifies PE headers and
        // fails on a manually-mapped image whose DOS/NT headers were never
        // copied, so the parameter-derived base is tried as well; neither is
        // trusted on its own, only the name that comes back is.
        uintptr_t base = 0;
        if (find_image_base(vtable, &base) &&
            try_name_from_type_descriptor(base + tdRva, out, cap))
            return true;
        for (int i = 0; i < 4; ++i) {
            const uintptr_t candidate = e.param[i] & ~static_cast<uintptr_t>(0xFFFF);
            if (!candidate) continue;
            if (try_name_from_type_descriptor(candidate + tdRva, out, cap)) return true;
        }
        return false;
    }

    // This is the answer to "is it a null reference", which the exception code
    // alone cannot give: a managed NullReferenceException and a
    // std::length_error both arrive as 0xE06D7363 and are told apart only by the
    // type behind the throw.
    inline void emit_thrown_type(const Event& e) {
        if (e.code != 0xE06D7363) return;
        char name[192] = {};
        // Every parameter is offered to both walks rather than assuming an index.
        // An earlier version hardcoded ExceptionInformation[2] and, on the real
        // 23:24:06 crash, read attributes=0 and arrayOffset=0 there -- a value
        // that is not a _ThrowInfo at all. Guessing an index is how a diagnostic
        // ends up confidently wrong.
        for (int i = 0; i < 4; ++i) {
            if (try_name_from_throw_info(e.param[i], name, sizeof(name))) {
                emit("crash probe: thrown type: %s  (via _ThrowInfo, ExceptionInformation[%d])",
                    name, i);
                return;
            }
        }
        if (try_name_from_vtable(e, name, sizeof(name))) {
            emit("crash probe: thrown type: %s  (via the exception object's vtable)", name);
            return;
        }
        emit("crash probe: thrown type: UNRESOLVED. ExceptionInformation = "
             "0x%llX 0x%llX 0x%llX 0x%llX",
            static_cast<unsigned long long>(e.param[0]), static_cast<unsigned long long>(e.param[1]),
            static_cast<unsigned long long>(e.param[2]), static_cast<unsigned long long>(e.param[3]));
    }

    // One frame, with the three things that make it checkable: where it sits on the
    // stack, which image it is in, and whether that image is ours.
    //
    // The slot offset is printed FIRST and unconditionally. That ordering is the
    // lesson of 2026-10-03 22:39:37: two frames came back as clean symbolized
    // function names in dxhook and both were dead code, and the only evidence
    // that would have shown it was how deep they sat. A reader should be able to
    // see depth before they see a name that invites them to trust it.
    inline void emit_one_frame(const Event& e, uint8_t i, const char* lead) {
        char label[64] = {};
        const int cls = format_module_rva(e.frames[i], label, sizeof(label));
        emit("crash probe: %s #%u frame %u [rsp+0x%03X] %p %s%s%s",
            lead, e.seq, unsigned(i), unsigned(e.slot[i]),
            reinterpret_cast<void*>(e.frames[i]),
            label,
            cls == kAddrOurs ? " <this module>" : "",
            cls == kAddrForeignUnnamed ? " (name unreadable)" : "");
    }

    // What the counts mean, stated in the report rather than left to the reader.
    //
    // "frames=11" on its own invited a reading that did not exist: that eleven
    // calls were made. They were not. They were eleven stack words that happened
    // to be code addresses, and the number of real call frames among them is not
    // knowable without unwinding, which this file does not do. The skip counts
    // are printed so the gap between "we found this much" and "there was this
    // much" is visible.
    inline void emit_frame_legend(const Event& e, const char* what) {
        emit("crash probe: %s: %u frame word(s), %u in-image non-code word(s) skipped, "
             "%u word(s) in no mapped image skipped, out of %d scanned from RSP -- "
             "this is a SCAN of stack words, not an unwound stack, so it does not "
             "prove these were called in this order",
            what, unsigned(e.nframes), unsigned(e.ndata), unsigned(e.nout), kStackWords);
    }

    // OUR frames, printed after the general list with their RVAs.
    //
    // Kept separate from emit_one_frame rather than folded into the numbered
    // list, because these are the only ones that resolve against our .map and
    // the only ones that can name a function. A reader who wants the call site
    // should not have to pick it out of a list whose other entries are all
    // "GameAssembly.dll+0x2D5F1D6".
    inline void emit_our_frames(const Event& e, const char* what) {
        // Checked before `deep`, because for a not-walked event the `deep`
        // wording below is also wrong ("OUR frames at depth were not collected"
        // invites "they might be in the list above"; there is no list above).
        if (!e.walked) {
            emit("crash probe: %s: stack not scanned (routine OutputDebugString "
                 "event, head-only capture) -- no frames of ours were collected, "
                 "and that is a property of the capture, not of the stack", what);
            return;
        }
        // A shallow capture stops at the frame budget, so an empty `ours` list
        // says nothing about whether our frames were on the stack. Saying
        // "no frames of ours" here would be a lie by omission, which is the
        // exact failure this file exists to prevent.
        if (!e.deep) {
            emit("crash probe: %s: shallow capture (routine event) -- OUR frames "
                 "at depth were not collected; only frames inside the %d-frame "
                 "budget are listed above", what, kFramesPerEvent);
            return;
        }
        if (e.nours == 0) {
            emit("crash probe: %s: NO frame of ours anywhere in %d words of stack -- "
                 "our code is either genuinely absent, or sits deeper than the scan "
                 "reached and this report cannot tell which", what, kStackWords);
            return;
        }
        emit("crash probe: %s: %u frame(s) of OURS, innermost first (RVA resolves "
             "against symbols\\<stamp>\\TarkovAddons.map)", what, unsigned(e.nours));
        for (uint8_t i = 0; i < e.nours; ++i) {
            char label[64] = {};
            format_module_rva(e.ours[i], label, sizeof(label));
            emit("crash probe:   OURS#%u [rsp+0x%X] %p %s", unsigned(i),
                 unsigned(e.our_slot[i]), reinterpret_cast<void*>(e.ours[i]),
                 label);
        }
    }

    // The out-of-image words that fill_frames() counted as "skipped", attributed
    // rather than only counted. "217 out-of-image words skipped" says nothing
    // about where they were; this names the owning region of the first few (the
    // top-of-stack return-address candidates) and summarizes the rest by region
    // kind and, for image regions, by module. Resolution happens here on the
    // REPORT path -- VirtualQuery + GetModuleFileNameA (through image_name) --
    // never on the VEH path, where naming a module would take the loader lock.
    inline void emit_out_image_attribution(const Event& e, const char* what) {
        if (!e.walked || e.nout == 0) return;
        emit("crash probe: %s: out-of-image words attributed -- the %u word(s) the "
             "scan counted as skipped, now named by owning region (first %u in full, "
             "the rest summarized):",
             what, unsigned(e.nout), unsigned(e.nout_samp));
        for (uint8_t i = 0; i < e.nout_samp; ++i) {
            char owner[64] = {};
            format_region_owner(e.out_addr[i], owner, sizeof(owner));
            emit("crash probe:   [rsp+0x%03X] 0x%p -> %s",
                 unsigned(e.out_slot[i]), reinterpret_cast<void*>(e.out_addr[i]), owner);
        }
        emit("crash probe:   region kind (all %u): unmapped=%u heap/stack(private)=%u "
             "mapped(shared/file)=%u",
             unsigned(e.nout), unsigned(e.nout_unmapped), unsigned(e.nout_private),
             unsigned(e.nout_mapped));
        for (uint8_t i = 0; i < e.nout_img_bases; ++i) {
            char name[kModNameMax] = {};
            const bool named = image_name(e.out_img_base[i], name, sizeof(name));
            emit("crash probe:   module %s x%u out-of-image word(s)",
                 named ? name : "<unnamed image>", unsigned(e.out_img_count[i]));
        }
    }

    inline void emit_frames(const Event& e, const char* what) {
        // Before the nframes check, deliberately: a not-walked event has
        // nframes == 0 for a reason the next branch's wording would get wrong
        // ("no code address ... within 2048 words of RSP" -- no words were read).
        if (!e.walked) {
            emit("crash probe: %s: head-only capture (routine OutputDebugString "
                 "event) -- the stack was not scanned, so there is no frame list "
                 "here; the event, its code and its string above are real, and the "
                 "absence of frames says nothing about the stack", what);
            return;
        }
        if (e.nframes == 0) {
            emit("crash probe: %s: no code address in any mapped image within %d words of RSP "
                 "(%u word(s) skipped as in-image non-code, %u as outside every image)",
                what, kStackWords, unsigned(e.ndata), unsigned(e.nout));
            emit_out_image_attribution(e, what);
            return;
        }
        emit_frame_legend(e, what);
        for (uint8_t i = 0; i < e.nframes; ++i) emit_one_frame(e, i, what);
        // Ours last, so the general list is read before the interesting one --
        // but always, and even when the general list is full of foreign frames,
        // because that is the case the separate budget exists for.
        emit_our_frames(e, what);
        emit_out_image_attribution(e, what);
    }

    // The string carried by a DBG_PRINTEXCEPTION_C, if it is still there.
    //
    // WHY THIS IS NOT A NEW FEATURE BUT A MISSING READ. fill_head() has always
    // copied ExceptionInformation[0..3] into Event::param -- four stores, at head
    // time, no extra cost in the VEH -- and emit_thrown_type() has always decoded
    // param[] for 0xE06D7363, where param[1] is the exception object. For
    // 0x40010006 the payload is the string's LENGTH in param[0] and a POINTER to
    // the string in param[1], and nothing read them. So the text of all 5,476
    // events in the 23:45:06 session was collected, held in the ring, and
    // discarded.
    //
    // PARAMETER ORDER, MEASURED 2026-10-10, BECAUSE THE OBVIOUS READING IS
    // BACKWARDS. kernel32!OutputDebugStringA raises
    //     ExceptionInformation[0] = length in chars, INCLUDING the NUL
    //     ExceptionInformation[1] = pointer to the string
    // read straight off a vectored handler that logged both fields, and
    // cross-checked against the kernel: with a debug port present the kernel
    // renders an {length, pointer} raise into a correct OUTPUT_DEBUG_STRING_EVENT,
    // and renders a hand-built RaiseException with the fields transposed into a
    // garbled length beside a valid pointer. The comment here claimed
    // {pointer, length} until this date; that made every real event read an
    // integer as an address and print "no longer readable". OutputDebugStringW
    // raises 0x4001000A {chars, ptr-to-UTF-16, ...} and then a SECOND 0x40010006
    // carrying an ANSI conversion of the same text, so the read below covers
    // wide callers too, through that second event.
    //
    // WHAT IT BUYS. That session's histogram reads
    //
    //     0x40010006 DBG_PRINTEXCEPTION_C   x5476
    //     0xE06D7363 C++ exception          x381
    //     0xC0000005 ACCESS_VIOLATION       x4
    //
    // which ranks the second-largest thing that happened and says nothing about
    // it. With the string, the report says what was being printed, which is the
    // only way to tell a game's own debug spam from a dependency's -- and
    // tracy_bridge.h:101-102 currently ASSERTS the source is Tracy's symbolizer
    // failing. That cannot be right in a build with TRACY_CALLSTACK=0, where the
    // symbolizer is compiled out; imgui's DefaultLogHandler (imgui.cpp:18079) and
    // TracyProfiler.cpp:329 also call OutputDebugStringA. This is how that gets
    // settled rather than argued.
    //
    // THE LIMITS, stated because they are real:
    //   * The buffer belongs to whoever called OutputDebugStringA. By report time
    //     it may be gone, so a failed read prints a note, not a crash. The read
    //     is a fixed-size __try-guarded copy for that reason.
    //   * param[0] is attacker-shaped data in the sense that it is simply a
    //     number the game supplied. It is only ever used to LOWER the cap, never
    //     to raise it, and a length that disagrees with the buffer's own NUL
    //     loses. The pointer is never dereferenced outside the guarded copy.
    //   * Printed only for the events that also get frames (kDetailedEvents), so
    //     a flood cannot turn the report into the flood. The faulting event is
    //     always in that window.
    inline void emit_debug_string(const Event& e) {
        if (e.code != 0x40010006u) return;                 // DBG_PRINTEXCEPTION_C
        const uintptr_t reported = e.param[0];             // length, the game's claim
        const char* ptr = reinterpret_cast<const char*>(e.param[1]);
        if (ptr == nullptr) {
            emit("crash probe:     debug string: none (null payload)");
            return;
        }
        // Only ever lower the cap with the reported length.
        size_t cap = kMaxDebugString;
        if (reported != 0 && reported - 1 < cap) cap = static_cast<size_t>(reported);
        char buf[kMaxDebugString + 1];
        if (!safe_read_bytes(ptr, buf, cap)) {
            emit("crash probe:     debug string: %llu byte(s) at %p, no longer "
                 "readable", static_cast<unsigned long long>(reported),
                 static_cast<const void*>(ptr));
            return;
        }
        buf[cap] = '\0';
        // Printable filter, and the buffer's own terminator wins over the length:
        // a truncated tail is not worth printing as mojibake.
        size_t n = 0;
        while (n < cap && buf[n] >= 0x20 && buf[n] < 0x7F) ++n;
        buf[n] = '\0';
        if (n == 0) {
            emit("crash probe:     debug string: %llu byte(s) at %p, not printable",
                 static_cast<unsigned long long>(reported), static_cast<const void*>(ptr));
            return;
        }
        // What the game CLAIMED and what is actually shown are printed separately
        // whenever they differ. Printing only the claimed figure next to a
        // truncated string is worse than silence: a payload claiming 2 GB while
        // 256 bytes are shown reads as "2 GB were printed", which is the one
        // thing a report must not let a reader conclude.
        if (static_cast<uintptr_t>(n) == reported) {
            emit("crash probe:     debug string (%llu byte(s)): %s",
                 static_cast<unsigned long long>(reported), buf);
        } else {
            emit("crash probe:     debug string (game said %llu byte(s), showing "
                 "%llu): %s",
                 static_cast<unsigned long long>(reported),
                 static_cast<unsigned long long>(n), buf);
        }
    }

    // A REAL call stack, for the reports that matter.
    //
    // The ring's frame list is a scan of stack WORDS, not an unwind, and the
    // difference is not academic. On 2026-10-20 a crash reported
    //
    //     frame 0  rsp+0x078  CloudLayerAnimationBridge$$Awake   (deeper)
    //     frame 1  rsp+0x0F8  ObjectReader$$ParseObjectEnd        (shallower)
    //
    // and a caller can never sit DEEPER than the function it called, so those two
    // cannot be a call chain. Every conclusion drawn from the word scan has carried
    // that caveat, and the caveat has been the size of the answer.
    //
    // CaptureStackBackTrace is the OS's own stack walk, so it uses the unwind
    // information rather than the frame pointers, and it works on a thread that is
    // in a fault. It is called on the REPORT paths only, which are rare: the routine
    // print flood never reaches them, and the VEH path only fires for an exception
    // the game did not swallow.
    inline USHORT capture_stack_words(void** out, const USHORT cap) {
        USHORT n = 0;
        // __try is illegal in a function with destructible objects, so the raw call
        // is isolated in here -- the same rule safe_read() follows, and for the same
        // reason: this runs on a dying thread.
        //
        // RtlCaptureStackBackTrace and not CaptureStackBackTrace, because the
        // three-argument wrapper is not declared in every SDK (2026-10-20's
        // 10.0.26100.0 declares only the four-argument ntdll form, and the
        // three-argument call does not compile against it).
        //
        // FramesToSkip is 1, so the first frame is this helper's CALLER and not the
        // helper itself. Our own frames are deliberately left in: if OUR code is on
        // the stack when the game faults, that is the whole answer, and hiding it
        // would waste the one report that has it.
        __try {
            n = RtlCaptureStackBackTrace(1, static_cast<DWORD>(cap), out, nullptr);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            n = 0;
        }
        return n;
    }

    // A manual x64 stack walk from a CONTEXT, using RtlLookupFunctionEntry +
    // RtlVirtualUnwind. Returns the number of frames written (up to `cap`), and
    // mutates `ctx` in place.
    //
    // WHY NOT RtlCaptureStackBackTrace (capture_stack_words above) for the two
    // threads this report needs. RtlCaptureStackBackTrace only walks the CALLING
    // thread, and -- the reason it drops OUR frames -- it looks every frame up
    // through the loader's module list. This image is MANUAL-MAPPED, so the loader
    // list entry for it is unusable (the arming line's "X3DAudio1_7.dll..." name
    // is the symptom): RtlLookupFunctionEntry returns NULL for our frames, the OS
    // walk treats each of them as a LEAF function, reads [rsp] where a real frame
    // has its return address much deeper, and skips exactly the frames that matter
    // -- localize_snapshot / try_localize_key and the rest of OUR call chain, the
    // "#2..#7 gap" a prewarm-thread crash showed. Supplying OUR image base for
    // addresses in OUR extent (the same trick in_executable_section() already
    // uses) makes RtlLookupFunctionEntry read our .pdata directly, so our frames
    // survive into the report.
    //
    // SAFETY: bounded to `cap`; every leaf-frame stack read is VirtualQuery-gated
    // (readable) and __try-guarded (safe_read); the whole loop sits inside one
    // __try/__except so a faulting unwind (a bad .pdata, a racing unmap) leaves a
    // partial list rather than killing the report.
    inline int capture_stack_from_context(CONTEXT* ctx, uintptr_t* out, int cap) {
        volatile int n = 0;   // volatile: written in __try, read after __except
        __try {
            for (int i = 0; i < cap; ++i) {
                const uintptr_t rip = ctx->Rip;
                // The same user-space bound the word scan uses: nothing below the
                // first page or at/above the 48/57-bit boundary is a code address.
                if (!rip || rip < 0x10000ull || rip >= 0x7FFFFFFFFFFFull) break;
                out[n] = rip;
                ++n;

                DWORD64 imageBase = 0;
                // Our manual-mapped image: supply the base directly so the .pdata
                // lookup never goes through the (unusable) loader entry.
                if (g_base && g_size) {
                    const uintptr_t lo = reinterpret_cast<uintptr_t>(g_base);
                    if (rip >= lo && rip < lo + g_size) imageBase = lo;
                }
                PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(
                    static_cast<DWORD64>(rip), &imageBase, nullptr);
                if (fn) {
                    PVOID handlerData = nullptr;
                    DWORD64 establisherFrame = 0;
                    RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase,
                                     static_cast<DWORD64>(rip), fn, ctx,
                                     &handlerData, &establisherFrame, nullptr);
                    // ctx->Rip / ctx->Rsp now name the caller.
                } else {
                    // Leaf function (no unwind info): the return address is at [Rsp].
                    uintptr_t ret = 0;
                    if (!readable(reinterpret_cast<const void*>(ctx->Rsp))
                        || !safe_read(reinterpret_cast<const void*>(ctx->Rsp), &ret)
                        || !ret)
                        break;
                    ctx->Rip = ret;
                    ctx->Rsp += sizeof(uintptr_t);
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            // n keeps its partial count; the report prints what the unwind reached.
        }
        return n;
    }

    // How many frames each real backtrace captures. A prewarm-thread crash put the
    // interesting frames (our localize_snapshot / try_localize_key chain) between
    // #2 and #7, so this is deliberately well above that: 128 leaves room for a
    // deep prewarm stack without truncating the tail.
    constexpr int kRealFrames = 128;

    inline void emit_real_backtrace(const char* tag, const CONTEXT* fault_ctx) {
        uintptr_t addrs[kRealFrames] = {};
        int n = 0;
        if (fault_ctx) {
            // The faulting thread: walk from the OS-captured fault context. That
            // starts at the actual faulting instruction AND -- because the walk
            // supplies our image base -- keeps our own frames instead of dropping
            // them to the manual-map .pdata gap.
            CONTEXT ctx = *fault_ctx;
            n = capture_stack_from_context(&ctx, addrs, kRealFrames);
        } else {
            // No context (std::terminate): the current thread is the faulting
            // thread, and its throw chain has already been unwound -- so the OS
            // walk of the CURRENT thread is all that is left to show here.
            void* frames[kRealFrames] = {};
            const USHORT got = capture_stack_words(frames, kRealFrames);
            for (USHORT i = 0; i < got; ++i) addrs[i] = reinterpret_cast<uintptr_t>(frames[i]);
            n = got;
        }
        emit("crash probe: %s: REAL call stack, %d frame(s) from the OS unwind. The "
             "'captured #' list below is a scan of stack WORDS and is NOT a call "
             "chain.", tag, n);
        for (int i = 0; i < n; ++i) {
            const uintptr_t addr = addrs[i];
            // format_module_rva() resolves the address from scratch -- there is no
            // stored base for a frame that was not captured -- and checks THIS
            // module's recorded extent first, so a frame in the manual-mapped image
            // prints "TarkovAddons.dll+0x<RVA>" rather than "<unnamed image>+0x0".
            char label[64] = {};
            const int cls = format_module_rva(addr, label, sizeof(label));
            emit("crash probe:   #%u  %p  %s%s",
                 unsigned(i), reinterpret_cast<void*>(addr),
                 label,
                 cls == kAddrOurs ? "  <this module>" : "");
        }
    }

    // The MAIN thread's backtrace, captured for a fault that happened on a
    // DIFFERENT thread.
    //
    // WHY. emit_real_backtrace above names the FAULTING thread; on a worker-thread
    // crash the more interesting question is what the MAIN thread was doing when a
    // worker faulted -- blocked on a lock the worker held, spinning, or idle in the
    // message pump. The ring cannot answer that: it only ever sees the faulting
    // thread's stack words. The main thread's id is captured once on the first
    // DoWorldTick (capture_main_thread), and this walks it on the crash path only.
    //
    // HOW. RtlCaptureStackBackTrace only walks the CALLING thread, so the main
    // thread must be walked cross-thread: OpenThread, SuspendThread,
    // GetThreadContext, then capture_stack_from_context (RtlLookupFunctionEntry +
    // RtlVirtualUnwind, our image base supplied) -- the same walk the faulting
    // thread gets above, and the same two already-imported kernel32 exports
    // in_executable_section() uses. Chosen over StackWalk64 because dbghelp is NOT
    // linked into this manual-mapped image (TRACY_CALLSTACK is 0, so the only
    // dbghelp.lib pragma in the tree is not compiled), and two already-imported
    // kernel32 exports are a smaller risk on a fault path than a new dbghelp
    // import plus its internal state.
    //
    // SAFETY, all of it:
    //   * runs only when the faulting tid is known AND != the main tid, so the
    //     main thread is never suspended from ITSELF (a self-suspend hangs);
    //   * the suspend is held only across GetThreadContext, never across an
    //     emit() (which writes + flushes the log and may block);
    //   * ResumeThread is called exactly once -- undoing exactly our own suspend
    //     and leaving any pre-existing suspension intact -- and CloseHandle runs
    //     on every path that opened;
    //   * the walk itself is bounded and __try-guarded by
    //     capture_stack_from_context.
    inline void emit_main_thread_backtrace(uint32_t faulting_tid) {
        const uint32_t main_tid = g_main_thread_id.load(std::memory_order_relaxed);
        // Not captured yet (boot never reached the first DoWorldTick), the
        // faulting tid is unknown (0), or the fault IS on the main thread -- in
        // all three cases there is nothing to add. The last is the case that must
        // never reach SuspendThread: suspending the thread we are running on hangs.
        if (!main_tid || !faulting_tid || faulting_tid == main_tid) return;

        const HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT,
                                    FALSE, main_tid);
        if (!h) {
            emit("crash probe: main-thread backtrace: OpenThread(tid=%lu) failed "
                 "(win32 error %lu); main-thread frames unavailable",
                 static_cast<unsigned long>(main_tid),
                 static_cast<unsigned long>(GetLastError()));
            return;
        }

        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_FULL;
        const DWORD prev = SuspendThread(h);
        if (prev == (DWORD)-1) {
            emit("crash probe: main-thread backtrace: SuspendThread(tid=%lu) failed "
                 "(win32 error %lu); main-thread frames unavailable",
                 static_cast<unsigned long>(main_tid),
                 static_cast<unsigned long>(GetLastError()));
            CloseHandle(h);
            return;
        }
        // Snapshot the context while suspended, then resume IMMEDIATELY: the
        // suspend must never span the emit() calls below, which write and flush.
        const bool got = GetThreadContext(h, &ctx) != 0;
        const DWORD ctx_err = GetLastError();
        ResumeThread(h);     // undo exactly OUR suspend; a prior suspension stays
        CloseHandle(h);

        if (!got) {
            emit("crash probe: main-thread backtrace: GetThreadContext(tid=%lu) "
                 "failed (win32 error %lu); main-thread frames unavailable",
                 static_cast<unsigned long>(main_tid),
                 static_cast<unsigned long>(ctx_err));
            return;
        }

        uintptr_t addrs[kRealFrames] = {};
        const int n = capture_stack_from_context(&ctx, addrs, kRealFrames);

        if (!n) {
            emit("crash probe: main-thread backtrace: tid=%lu -- no frames could be "
                 "unwound from its suspended context", static_cast<unsigned long>(main_tid));
            return;
        }

        emit("crash probe: main-thread backtrace: tid=%lu, %d frame(s) from an OS "
             "unwind of the SUSPENDED main thread (faulting tid=%lu) -- what the "
             "main thread was doing when this worker faulted.",
             static_cast<unsigned long>(main_tid), n,
             static_cast<unsigned long>(faulting_tid));
        for (int i = 0; i < n; ++i) {
            // format_module_rva() resolves each address from scratch and checks
            // THIS module's recorded extent first, so a frame in the manual-mapped
            // image still prints "TarkovAddons.dll+0x<RVA>" -- the same treatment
            // emit_real_backtrace gives the faulting thread's frames.
            char label[64] = {};
            const int cls = format_module_rva(addrs[i], label, sizeof(label));
            emit("crash probe:   #%u  %p  %s%s",
                 unsigned(i), reinterpret_cast<void*>(addrs[i]),
                 label,
                 cls == kAddrOurs ? "  <this module>" : "");
        }
    }

    // Top N frames per thread in the all-threads dump. Enough to name what each
    // thread is doing -- past the innermost GameAssembly/Unity plumbing into the
    // module that made the call -- without turning one dump into hundreds of
    // lines across the process's threads.
    constexpr int kAllThreadsFrames = 16;

    // EVERY thread's stack, for the paths where the CORRUPTING thread may not be
    // the CRASHING thread.
    //
    // WHY. emit_real_backtrace names the FAULTING thread and
    // emit_main_thread_backtrace adds the MAIN thread; the ring only ever sees
    // the faulting thread's stack words. When a freed-type fault (the
    // TA_CATCH_FREED_TYPE catch path) is swallowed and the game continues, the
    // thread that actually corrupted the freed memory may be a THIRD thread that
    // never touches the fault. This walks every thread in the process so that
    // thread's stack is on the record at the moment of the fault -- and again on
    // a confirmed FATAL, when a different thread has finally crashed from it.
    //
    // HOW. CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD) enumerates the process's
    // threads; for each, OpenThread + SuspendThread + GetThreadContext, then
    // capture_stack_from_context (RtlLookupFunctionEntry + RtlVirtualUnwind,
    // our image base supplied) -- the same cross-thread walk the main thread
    // gets above, and the same already-imported kernel32 exports. Chosen over
    // StackWalk64 for the same reason emit_main_thread_backtrace gives: dbghelp
    // is NOT linked into this manual-mapped image (TRACY_CALLSTACK is 0).
    //
    // SAFETY, all of it:
    //   * runs only on the report paths -- a confirmed FATAL, or the FIRST
    //     caught freed-type fault of the session -- never per caught fault, so
    //     it cannot become the per-exception tax the word scan once was;
    //   * the suspend is held only across GetThreadContext, never across the
    //     walk or the emit() below, which write and flush and may take the
    //     loader lock (format_module_rva -> image_name -> GetModuleFileNameA);
    //   * ResumeThread is called exactly once -- undoing exactly our own suspend
    //     and leaving any pre-existing suspension intact -- and CloseHandle runs
    //     on every path that opened;
    //   * the walk itself is bounded to kAllThreadsFrames and __try-guarded by
    //     capture_stack_from_context; a thread that cannot be opened, suspended
    //     or unwound is skipped, not failed over;
    //   * the current thread and the main thread are skipped: both are already
    //     dumped (emit_real_backtrace / emit_main_thread_backtrace).
    inline void emit_all_threads_backtrace() {
        const DWORD pid = GetCurrentProcessId();
        const uint32_t self_tid = GetCurrentThreadId();
        const uint32_t main_tid = g_main_thread_id.load(std::memory_order_relaxed);

        const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snap == INVALID_HANDLE_VALUE) {
            emit("crash probe: all-threads dump: CreateToolhelp32Snapshot failed "
                 "(win32 error %lu) -- no other thread's stack is available",
                 static_cast<unsigned long>(GetLastError()));
            return;
        }

        THREADENTRY32 te{};
        te.dwSize = sizeof(te);
        if (!Thread32First(snap, &te)) {
            emit("crash probe: all-threads dump: Thread32First failed (win32 error %lu)",
                 static_cast<unsigned long>(GetLastError()));
            CloseHandle(snap);
            return;
        }

        uint32_t dumped = 0;
        do {
            if (te.th32OwnerProcessID != pid) continue;
            const uint32_t tid = te.th32ThreadID;
            if (tid == self_tid) continue;                 // faulting thread: emit_real_backtrace
            if (main_tid && tid == main_tid) continue;     // main thread: emit_main_thread_backtrace

            const HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT,
                                        FALSE, tid);
            if (!h) continue;                              // exited or protected: skip, best effort

            CONTEXT ctx{};
            ctx.ContextFlags = CONTEXT_FULL;
            if (SuspendThread(h) == (DWORD)-1) {
                CloseHandle(h);
                continue;
            }
            const bool got = GetThreadContext(h, &ctx) != 0;
            ResumeThread(h);                               // undo exactly OUR suspend
            CloseHandle(h);
            if (!got) continue;

            uintptr_t addrs[kAllThreadsFrames] = {};
            const int n = capture_stack_from_context(&ctx, addrs, kAllThreadsFrames);
            if (!n) continue;                              // nothing unwindable: no blank block

            // Idle-wait shortcut: a thread parked in ntdll's wait primitives
            // (NtWaitForSingleObject / NtWaitForAlertByThreadId, observed at
            // ntdll+0x166464 / 0x16A054) is idle -- one line, not the whole
            // stack. "Top frame in ntdll" is the close-enough proxy.
            char idle_label[64] = {};
            format_module_rva(addrs[0], idle_label, sizeof(idle_label));
            if (strncmp(idle_label, "ntdll", 5) == 0) {
                emit("crash probe: all-threads dump: tid=%lu idle",
                     static_cast<unsigned long>(tid));
                ++dumped;
                continue;
            }

            emit("crash probe: all-threads dump: tid=%lu, %d frame(s) from an OS "
                 "unwind of the suspended thread",
                 static_cast<unsigned long>(tid), n);
            for (int i = 0; i < n; ++i) {
                char label[64] = {};
                const int cls = format_module_rva(addrs[i], label, sizeof(label));
                emit("crash probe:   #%u  %p  %s%s",
                     unsigned(i), reinterpret_cast<void*>(addrs[i]),
                     label,
                     cls == kAddrOurs ? "  <this module>" : "");
            }
            ++dumped;
        } while (Thread32Next(snap, &te));
        CloseHandle(snap);

        if (!dumped)
            emit("crash probe: all-threads dump: no other thread could be walked");
    }

    // One captured event: the header line, then its frames.
    //
    // The frames are the point. An earlier version printed only "frames=10" and
    // dropped the addresses, so a report said a fault was preceded by 23 C++
    // throws each with ten of our return addresses on the stack -- and then
    // printed none of them. The RVAs are what resolve against the .map and name
    // the call site; the count is a summary of data that was thrown away.
    inline void emit_event(const Event& e, const char* tag, bool with_frames) {
        char site[64] = {};
        char note[192] = {};
        (void)rva_of(e.site, site, sizeof(site));
        // Rejected stack words are reported, not hidden, and the two rejection reasons
        // are separated because they mean different things: an in-image non-code
        // word is a value that was never a return address, while a word outside
        // every mapped image is a word we cannot classify at all -- which is where
        // a frame from a module we failed to identify would have gone.
        //
        // A not-walked event says so INSTEAD of printing zero counts: "0
        // skipped" beside "frames=0" reads as "we looked and there was
        // nothing", and for a head-only print event nobody looked.
        if (e.walked)
            std::snprintf(note, sizeof(note), " (scan of stack words, not an unwound stack;"
                                " %u in-image non-code and %u out-of-image word(s) skipped)",
                unsigned(e.ndata), unsigned(e.nout));
        else
            std::snprintf(note, sizeof(note), " (head-only capture: this OutputDebugString "
                                "event was not stack-scanned, by policy)");
        emit("crash probe:   %s #%u code=0x%08X flags=0x%08X tid=%lu at %p%s frames=%u%s",
            tag, e.seq, e.code, e.flags, e.tid, reinterpret_cast<void*>(e.site),
            site[0] ? site : " <outside this module>", unsigned(e.nframes), note);
        if (!with_frames) return;
        emit_debug_string(e);
        for (uint8_t i = 0; i < e.nframes; ++i) emit_one_frame(e, i, "     ");
        // OUR frames last, so they are read after the general list -- but always,
        // and at the depth the scan reached, which is what 2026-10-09 was missing.
        emit_our_frames(e, tag);
        emit_out_image_attribution(e, tag);
    }

    // The per-code histogram, printed last. Reads g_code/g_code_count/g_code_total, which
    // live next to count_code with the rest of the namespace state.
    //
    // Last on purpose: it is the context for everything above it. "captured #4059" means
    // nothing on its own; "29 of 36 were THREADPOOL_FREE_LIBRARY_ON_COMPLETION_FAILED, on
    // three threads" is a diagnosis.
    inline void emit_code_histogram() {
        const uint32_t total = g_code_total.load(std::memory_order_relaxed);
        if (!total) return;
        uint32_t counted = 0;
        for (int i = 0; i < kCodeSlots; ++i)
            counted += g_code_count[i].load(std::memory_order_relaxed);
        emit("crash probe: %llu exception(s) seen, by code:",
            static_cast<unsigned long long>(total));
        for (int i = 0; i < kCodeSlots; ++i) {
            const uint32_t n = g_code_count[i].load(std::memory_order_relaxed);
            if (!n) continue;
            // One code per slot, so this is the code itself rather than a set of codes.
            const uint32_t code = g_code[i].load(std::memory_order_relaxed);
            emit("crash probe:   0x%08X %-42s x%u", code, code_name(code), unsigned(n));
        }
        // The total and the per-slot sum are maintained separately on purpose, so their
        // disagreement is information rather than a rounding artefact.
        if (counted != total)
            emit("crash probe:   WARNING: %u counted but %u attributed -- the code table "
                 "filled up", unsigned(total - counted), unsigned(total));
        emit("crash probe:   (counts EVERY exception; the 'captured' list above is only "
             "the last %d)", int(kRing));
    }

    // Where the exceptions came from. Printed immediately after the code histogram,
    // because it is the same data sliced one axis further: the code histogram says
    // "13,536 DBG_PRINTEXCEPTION_C", this says which addresses raised them.
    //
    // Without this the code histogram's largest rows are close to contentless. Both
    // 0x40010006 and 0xE06D7363 are raised inside RaiseException, so on
    // 2026-10-18 pid 3852 those two rows accounted for 16,005 of the session's
    // 16,566 exceptions and named one address between them. Every row here is an
    // ORIGIN -- the first code frame that has LEFT the raise site's own module,
    // falling back to the immediate caller if the 96-word bound is hit first -- and
    // not the frame above the site, which is by construction the raise helper's own
    // plumbing: on 2026-10-18 that mistake put 11,451 of the 11,820
    // DBG_PRINTEXCEPTION_C on KERNELBASE frames inside OutputDebugString itself.
    //
    // Names come from image_name() at emit time, not from the VEH path: the
    // loader walk is a far smaller risk once we are already dying, and the same
    // reasoning that put name resolution behind emit_one_frame applies unchanged.
    inline void emit_origin_histogram() {
        const uint32_t unattributed =
            g_origin_unattributed.load(std::memory_order_relaxed);
        uint32_t total = 0;
        for (int i = 0; i < kOriginSlots; ++i)
            total += g_origin_count[i].load(std::memory_order_relaxed);
        if (!total && !unattributed) return;   // an uneventful session costs nothing

        emit("crash probe: %u exception(s) attributed to a caller:", unsigned(total));
        for (int i = 0; i < kOriginSlots; ++i) {
            const uint32_t n = g_origin_count[i].load(std::memory_order_relaxed);
            if (!n) continue;
            const uintptr_t addr = g_origin_addr[i].load(std::memory_order_relaxed);
            const uint32_t code = g_origin_code[i].load(std::memory_order_acquire);
            // code == 0 means a claiming thread has not published it yet. Skipped
            // rather than printed as 0x0: a reader would file it under BREAKPOINT,
            // and the slot will be correct on the next emit.
            if (!addr || !code) continue;
            const uintptr_t base = g_origin_base[i].load(std::memory_order_relaxed);
            char name[kModNameMax] = {};
            const bool named = image_name(base, name, sizeof(name));
            emit("crash probe:   %s+0x%llX  0x%08X %-42s x%u%s",
                named ? name : "<unnamed image>",
                static_cast<unsigned long long>(addr - base),
                code, code_name(code), unsigned(n),
                named ? "" : " (name unreadable)");
        }
        // The two numbers are maintained separately so their disagreement is
        // information rather than a rounding artefact -- same contract as the
        // counted/total check in emit_code_histogram.
        if (unattributed)
            emit("crash probe:   %u NOT attributed (no code frame in the first %d "
                 "stack words, or the table filled) -- extend kOriginWords only after "
                 "re-measuring its cost per exception",
                 unsigned(unattributed), int(kOriginWords));
        emit("crash probe:   (origin = first code frame that has LEFT the raise site's own "
             "module; the raise site is RaiseException for 0xE06D7363 and 0x40010006, "
             "so it is identical across both and the frame above it is that helper's "
             "plumbing, not a caller)");
    }

    // Everything captured before `upto`, oldest first. This is the net that
    // could not fire in the previous version.
    //
    // Frames are printed for the newest few events only. A burst can be
    // thousands deep, and 12 addresses times 3000 events is not a report anyone
    // reads to the end -- it is a report nobody reads. The newest events are the
    // ones nearest the fault, which is where the answer is.
    inline void emit_ring(uint32_t upto) {
        const uint32_t first = upto > kRing ? upto - kRing : 0;
        const uint32_t withFramesFrom =
            (upto > kDetailedEvents) ? upto - kDetailedEvents : first;
        uint32_t printed = 0;
        for (uint32_t s = first; s < upto; ++s) {
            const Slot& slot = g_ring[s % kRing];
            if (slot.ready.load(std::memory_order_acquire) != 2) continue;
            Event e;
            if (!snapshot_event(slot, s, e)) continue;   // rewritten under us
            emit_event(e, "captured", s >= withFramesFrom);
            ++printed;
        }
        // The pinned first event, if the ring has already overwritten it. It
        // usually has not, in which case it is already listed above and this
        // says so rather than printing it twice.
        const uint32_t pinned = g_pinned_seq.load(std::memory_order_acquire);
        if (pinned != UINT32_MAX && pinned < first) {
            emit("crash probe:   PINNED (first event of this run; the ring has since "
                 "wrapped past it)");
            if (g_pinned.ready.load(std::memory_order_acquire) == 2 &&
                g_pinned.e.seq == pinned) {
                Event snap;
                if (snapshot_event(g_pinned, pinned, snap))
                    emit_event(snap, "pinned", false);
            }
        } else if (pinned != UINT32_MAX) {
            emit("crash probe:   (pinned first event #%u is listed above)", pinned);
        }
        if (printed == 0)
            emit("crash probe:   (nothing captured before this event)");
    }

    // Has THIS exact fault already been reported? Loop protection only.
    //
    // The old gate was a single process-lifetime bool, which meant "the first
    // thing that looked fatal wins and everything after it is silent" -- see the
    // note on g_reported_code for what that cost. Keying on (code, address)
    // keeps the property that actually matters, which is that a fault repeating
    // at one site cannot flood the log, while dropping the property that caused
    // the damage, which is that a later and different fault is not reported.
    inline bool already_reported(const EXCEPTION_RECORD* rec) {
        const uintptr_t addr = reinterpret_cast<uintptr_t>(rec->ExceptionAddress);
        if (rec->ExceptionCode == g_reported_code.load(std::memory_order_relaxed)
            && addr == g_reported_addr.load(std::memory_order_relaxed))
            return true;
        g_reported_code.store(rec->ExceptionCode, std::memory_order_relaxed);
        g_reported_addr.store(addr, std::memory_order_relaxed);
        return false;
    }

    // Loop protection for the CONFIRMED path, on its own latch. Same compare-then-
    // store shape and the same deliberate non-CAS: two threads reaching the
    // terminate handler together may both print, and one duplicated death report
    // beats the silence this replaces.
    //
    // The latch is per-observer-class on purpose. Sharing `already_reported` with
    // the first-chance path is what made the 2026-10-05 23:45:06 death print
    // nothing at all -- see the note on g_confirmed_code for the whole shape.
    inline bool confirmed_already_reported(const EXCEPTION_RECORD* rec) {
        const uintptr_t addr = reinterpret_cast<uintptr_t>(rec->ExceptionAddress);
        if (rec->ExceptionCode == g_confirmed_code.load(std::memory_order_relaxed)
            && addr == g_confirmed_addr.load(std::memory_order_relaxed))
            return true;
        g_confirmed_code.store(rec->ExceptionCode, std::memory_order_relaxed);
        g_confirmed_addr.store(addr, std::memory_order_relaxed);
        return false;
    }

    // `confirmed` is the distinction this file previously blurred, and it is the
    // distinction a reader of the log needs most.
    //
    // A vectored handler is called on FIRST-CHANCE exceptions: it sees faults
    // the game goes on to handle and continue from. It cannot know which. So a
    // report from that path says so, and does not claim the process died.
    // Only the unhandled-exception filter and the terminate handler run at a
    // point where the answer is known, and only those set confirmed.
    //
    // This is not a cosmetic relabel. On 2026-10-04 this file printed
    // "===== FATAL (vectored handler) =====" for two first-chance exceptions the
    // process survived -- one of which the log shows continuing for a further
    // 727 lines and ten minutes -- and that is what sent the investigation after
    // the wrong crash while the real one produced no block at all.
    // `upto` is the one-past-the-last captured sequence number, passed in rather
    // than re-read from g_seq so that the caller can report the event it just
    // captured without a second thread's events slipping in between.
    // -----------------------------------------------------------------------
    // Memory state at the fault
    // -----------------------------------------------------------------------
    //
    // WHY THIS EXISTS. Two allocation failures in one session on 2026-10-15 --
    // tracy's `rpmalloc_allocate` returning null for a ~2 MiB request, then the
    // Boehm GC's "VirtualAlloc remapping failed" (GameAssembly.dll+0x5614115) --
    // could not be told apart using anything the log recorded. Everything had to
    // be measured from OUTSIDE the process, after the fact:
    //
    //     commit 28.9 GB of a 65.5 GB limit, 23.6 GB of 31.9 GB RAM free,
    //     and ZERO Resource-Exhaustion-Detector (Event 2004) entries that day
    //     -- the only one on record was 12 days older.
    //
    // So the machine was healthy, something else refused the allocation, and the
    // two candidate explanations were indistinguishable from here: address-space
    // fragmentation inside THIS process, or a real ceiling. The guess available
    // from the log alone was "out of memory", and that guess was wrong.
    //
    // WHAT IT PRINTS, and why two numbers. `commit` near `commit_limit` is a
    // ceiling, and the remedy is the pagefile. `commit` far below it with an
    // allocation still failing is fragmentation, and no amount of RAM fixes it.
    // Those are the same two numbers either way, so this prints both plus the
    // verdict, rather than making the next reader derive it under pressure.
    //
    // RESOLUTION IS ONCE, AT INSTALL, NEVER HERE. Same constraint as the module
    // table above, and it is a constraint this file already learned the hard way:
    // GetModuleHandleW/GetProcAddress take the loader lock, and deadlocking on it
    // at teardown is the exact failure being chased. emit_memory_state() therefore
    // reads cached pointers and calls no loader API, so it is safe to run from
    // the unhandled-exception filter. The K32* names live in kernel32 on Windows
    // 7+; psapi is the fallback. Nothing here adds an import to a manual-mapped
    // DLL.
    //
    // COST. Once per fatal report -- not per frame, and not on the first-chance
    // path, where the probe runs on every access violation the game handles and
    // continues from. GetProcessMemoryInfo is not free (it queries this process's
    // working set), so putting it on the capture path would tax every AV in the
    // process to answer a question that only a death raises. By report_fatal() the
    // process is dying anyway and the surrounding report already costs far more:
    // an RVA table walk, a scan of up to kStackWords stack words, and PDB lookups.
    struct mem_counters {
        DWORD  cb;
        DWORD  page_faults;
        SIZE_T peak_working_set;
        SIZE_T working_set;
        SIZE_T quota_peak_paged;
        SIZE_T quota_paged;
        SIZE_T quota_peak_nonpaged;
        SIZE_T quota_nonpaged;
        SIZE_T pagefile_usage;
        SIZE_T peak_pagefile_usage;
        SIZE_T private_usage;
    };
    static_assert(sizeof(mem_counters) == 80, "PROCESS_MEMORY_COUNTERS_EX layout");

    // CORRECTED 2026-10-15. The first version of this struct was the MSDN sample
    // layout -- fourteen DWORDs, 56 bytes -- and it was WRONG on this machine. Not
    // "possibly wrong on some builds": GetPerformanceInfo returned
    // ERROR_INSUFFICIENT_BUFFER (24) for every size from 56 to 88 and succeeded
    // first at 104. The real layout is a DWORD cb, 4 bytes of padding, then
    // 64-bit fields, with the last three counts back down to DWORD:
    //
    //     +00 cb=104   +08 CommitTotal      +30 PhysicalAvailable
    //     +10 CommitLimit                  +38 SystemCache
    //     +18 CommitPeak                   +40 KernelTotal
    //     +20 PhysicalTotal                +48 KernelPaged
    //                                     +50 KernelNonPaged
    //     +58 PageSize (SIZE_T)            +60 HandleCount (DWORD)
    //                                     +64 ProcessCount (DWORD)
    //                                     +68 ThreadCount (DWORD)
    //
    // What that cost: the process half of the report printed and the system half
    // went SILENT, because the old code only said UNKNOWN when BOTH halves failed.
    // So the discriminator -- the entire reason this function exists -- was absent
    // from a real crash report (pid 7536, 11:47) and nothing said so. Reporting
    // the halves independently is the fix; the layout is the repair.
    //
    // PADDED TO 256 DELIBERATELY. cb above the real size is accepted (104, 112, 128
    // and 256 all returned TRUE), so the tail cannot be written past the buffer if
    // a future Windows extends the struct. The first 104 bytes are read by name
    // from offsets confirmed by a byte dump, not inferred.
    struct perf_info {
        DWORD  cb;
        DWORD  _pad0;
        SIZE_T commit_total;
        SIZE_T commit_limit;
        SIZE_T commit_peak;
        SIZE_T physical_total;
        SIZE_T physical_available;
        SIZE_T system_cache;
        SIZE_T kernel_total;
        SIZE_T kernel_paged;
        SIZE_T kernel_nonpaged;
        SIZE_T page_size;
        DWORD  handle_count;
        DWORD  process_count;
        DWORD  thread_count;
        BYTE   _tail[152]; // tolerate a larger struct; see above
    };
    static_assert(sizeof(perf_info) == 256, "PERFORMANCE_INFORMATION layout + tail");
    // Offsets pinned, because the failure mode is a silently wrong number rather
    // than a compile error. Values cross-checked on 2026-10-15 against an
    // independent source (Win32_PerfFormattedData_PerfOS_Memory):
    // commit_total 20.73 GiB vs 21,522 MB reported; commit_limit 63.92 GiB vs
    // 65,459 MB reported; page_size 4096.
    static_assert(offsetof(perf_info, commit_total) == 8, "perf_info offset");
    static_assert(offsetof(perf_info, commit_peak) == 24, "perf_info offset");
    static_assert(offsetof(perf_info, physical_available) == 40, "perf_info offset");
    static_assert(offsetof(perf_info, page_size) == 80, "perf_info offset");
    static_assert(offsetof(perf_info, thread_count) == 96, "perf_info offset");

    using get_process_memory_info_fn = BOOL(WINAPI*)(HANDLE, mem_counters*, DWORD);
    using get_performance_info_fn = BOOL(WINAPI*)(perf_info*, DWORD);
    inline std::atomic<get_process_memory_info_fn> g_get_process_memory_info{ nullptr };
    inline std::atomic<get_performance_info_fn> g_get_performance_info{ nullptr };

    // SAFE CONTEXT ONLY -- called from install(), never from a fault path.
    inline void resolve_memory_apis() {
        if (HMODULE k32 = GetModuleHandleW(L"kernel32.dll")) {
            g_get_process_memory_info.store(reinterpret_cast<get_process_memory_info_fn>(
                GetProcAddress(k32, "K32GetProcessMemoryInfo")), std::memory_order_relaxed);
            g_get_performance_info.store(reinterpret_cast<get_performance_info_fn>(
                GetProcAddress(k32, "K32GetPerformanceInfo")), std::memory_order_relaxed);
        }
        if (HMODULE ps = GetModuleHandleW(L"psapi.dll")) {
            if (!g_get_process_memory_info.load(std::memory_order_relaxed))
                g_get_process_memory_info.store(reinterpret_cast<get_process_memory_info_fn>(
                    GetProcAddress(ps, "GetProcessMemoryInfo")), std::memory_order_relaxed);
            if (!g_get_performance_info.load(std::memory_order_relaxed))
                g_get_performance_info.store(reinterpret_cast<get_performance_info_fn>(
                    GetProcAddress(ps, "GetPerformanceInfo")), std::memory_order_relaxed);
        }
    }

    inline void emit_memory_state() {
        const auto get_mem = g_get_process_memory_info.load(std::memory_order_relaxed);
        const auto get_perf = g_get_performance_info.load(std::memory_order_relaxed);

        // The two halves report INDEPENDENTLY and each says so when it cannot read.
        // There is no combined "nothing was read" line any more, because there is
        // no longer a combined condition: a live process half must not make a dead
        // system half look like a report with nothing to add.
        if (get_mem) {
            mem_counters m = {};
            m.cb = sizeof(m);
            if (get_mem(GetCurrentProcess(), &m, sizeof(m))) {
                emit("crash probe: memory (this process): working_set=%llu MB peak_ws=%llu MB "
                     "commit=%llu MB peak_commit=%llu MB pagefaults=%lu",
                    static_cast<unsigned long long>(m.working_set >> 20),
                    static_cast<unsigned long long>(m.peak_working_set >> 20),
                    static_cast<unsigned long long>(m.private_usage >> 20),
                    static_cast<unsigned long long>(m.peak_pagefile_usage >> 20),
                    static_cast<unsigned long long>(m.page_faults));
            } else {
                // Half-failures are reported as half-failures. The original
                // version said UNKNOWN only when BOTH halves failed, so a working
                // process half made a dead system half look like a report that
                // simply had nothing to add -- and the system half carries the
                // verdict, which is the whole point of the function.
                emit("crash probe: memory (this process): UNKNOWN -- "
                     "GetProcessMemoryInfo failed (win32 error %lu)", GetLastError());
            }
        } else {
            emit("crash probe: memory (this process): UNKNOWN -- "
                 "GetProcessMemoryInfo was not resolved at install time.");
        }
        if (get_perf) {
            perf_info p = {};
            p.cb = sizeof(p);
            if (get_perf(&p, sizeof(p))) {
                // PAGES, not bytes, and not MB. With the 56-byte struct this read
                // whole DWORDs and happened to look plausible; with the real
                // 64-bit layout CommitTotal is 5,432,948 -- which is 20.7 GiB only
                // once multiplied by page_size. Printing the raw value would have
                // reported "commit=5 MB" beside a process that had committed
                // 40 GB, so the conversion is part of the layout fix rather than
                // a nicety beside it.
                const SIZE_T psz = p.page_size ? p.page_size : 4096;
                const auto to_mb = [psz](SIZE_T pages) -> unsigned long long {
                    return static_cast<unsigned long long>((pages >> 20) * psz);
                };
                const unsigned long long used = p.commit_total;
                const unsigned long long limit = p.commit_limit;
                const unsigned long pct =
                    limit ? static_cast<unsigned long>((used * 100ull) / limit) : 0ul;
                emit("crash probe: memory (system): commit=%llu MB peak_commit=%llu MB "
                     "limit=%llu MB (%lu%%)  ram_free=%llu MB of %llu MB  handles=%lu threads=%lu",
                    to_mb(used), to_mb(p.commit_peak), to_mb(limit), pct,
                    to_mb(p.physical_available), to_mb(p.physical_total),
                    p.handle_count, p.thread_count);
                // The verdict, stated rather than left to be derived under pressure.
                if (pct >= 90)
                    emit("crash probe:   commit is within 10%% of the system limit -- a REAL "
                         "ceiling.\n"
                         "         An allocation failing here is expected and the remedy is the "
                         "pagefile size.");
                else
                    emit("crash probe:   commit is NOT near the system limit -- so an allocation "
                         "failing here is NOT\n"
                         "         system exhaustion. Suspect address-space fragmentation in this "
                         "process, or a per-process\n"
                         "         or job limit; adding RAM will not fix either.");
            } else {
                emit("crash probe: memory (system): UNKNOWN -- GetPerformanceInfo failed "
                     "(win32 error %lu). The commit-vs-limit verdict is therefore\n"
                     "         ABSENT from this report; its absence is not evidence that the "
                     "system had headroom.", GetLastError());
            }
        } else {
            emit("crash probe: memory (system): UNKNOWN -- GetPerformanceInfo was not resolved "
                 "at install time.\n"
                 "         The commit-vs-limit verdict is therefore ABSENT from this report; its "
                 "absence is not evidence\n"
                 "         that the system had headroom.");
        }
    }

    // -----------------------------------------------------------------------
    // Periodic memory sampling
    // -----------------------------------------------------------------------
    //
    // WHY THIS EXISTS. The 11:47 crash produced three memory samples in a
    // 45-minute session, which cannot distinguish a monotonic leak from one
    // spike. What they did show is that this process committed 40,632 MB while
    // only 17,155 MB was resident -- roughly 23 GB sitting on the pagefile --
    // and that commit rose from 26,999 MB to 40,632 MB between two access
    // violations on the same thread. A gap, not a curve. The curve is the thing
    // that would have said which.
    //
    // So: a time series, with the DELTA as a first-class field. The rate is the
    // discriminator, not the absolute value. A sustained positive MB/min is a
    // leak and grows unbounded; a spike is one large delta that then flattens.
    // Three snapshots cannot tell those apart at any threshold.
    //
    // COST. One relaxed clock read per call to decide whether to do anything, and
    // on a 15-second interval two API calls and one log line. The call site is
    // the per-frame application-update hook, so the per-frame cost of this
    // function is a single atomic load -- the same gate TA_ZONE uses, and the
    // reason it is not simply "log the counters every frame".
    inline ULONGLONG g_mem_tick_next_ms = 0;
    inline ULONGLONG g_mem_tick_prev_bytes = 0;
    inline ULONGLONG g_mem_tick_prev_ms = 0;
    inline ULONGLONG g_mem_tick_base_ms = 0;
    inline ULONGLONG g_mem_samples = 0;
    inline std::atomic<bool> g_mem_tick_warned{ false };

    // A hook so the probe can PRINT a number it does not own. The footprint of
    // the mod lives in containers the probe cannot see -- field_cache(),
    // method_cache(), the fixed region tables -- and letting crash_probe.h reach
    // for them would invert the layering and couple a fault handler to the module
    // graph. So the modules register a formatter and the probe calls it.
    //
    // `fn` receives a buffer and the process's private usage in MB, and writes
    // one already-formatted line into the buffer. The MB is passed IN rather than
    // re-read by the provider so the ratio is guaranteed to be against a figure
    // from the same sample; two independently-taken numbers divided by each
    // other give a ratio of two moments, which is not a quantity. `fn` runs on
    // the same 15 s tick as everything else here, so it inherits that budget, and
    // it is read through an atomic rather than called directly: registration
    // happens at module init while the tick runs on the game thread, and that
    // pair needs to be ordered rather than merely likely.
    using footprint_fn = void (*)(char* buf, size_t cap, unsigned long long process_private_mb);
    inline std::atomic<footprint_fn> g_footprint_fn{ nullptr };
    inline void set_footprint_provider(footprint_fn fn) {
        g_footprint_fn.store(fn, std::memory_order_release);
    }

    inline void tick_memory() {
        // Deliberately NOT GetTickCount64 on the hot path. One atomic load to
        // decide, and the clock is only read when the interval has actually
        // elapsed -- the same shape as TA_ZONE's running() gate.
        if (GetTickCount64() < g_mem_tick_next_ms) return;
        g_mem_tick_next_ms = GetTickCount64() + kMemoryTickIntervalMs;

        const auto get_mem = g_get_process_memory_info.load(std::memory_order_relaxed);
        const auto get_perf = g_get_performance_info.load(std::memory_order_relaxed);
        if (!get_mem) return;

        mem_counters m = {};
        m.cb = sizeof(m);
        if (!get_mem(GetCurrentProcess(), &m, sizeof(m))) return;

        const ULONGLONG now = GetTickCount64();
        if (!g_mem_tick_base_ms) g_mem_tick_base_ms = now;
        const double elapsed_s = double(now - g_mem_tick_base_ms) / 1000.0;
        const ULONGLONG commit = static_cast<ULONGLONG>(m.private_usage);
        const ULONGLONG resident = static_cast<ULONGLONG>(m.working_set);
        const ULONGLONG paged_out = commit > resident ? commit - resident : 0;

        // The rate. BUG FOUND 2026-10-15 IN REAL DATA, and it was hiding the most
        // interesting signal in the log: a NEGATIVE rate.
        //
        // This used to read
        //     double rate_mb_min = -1.0;
        //     if (have_prev) rate_mb_min = <delta>;
        //     print (rate_mb_min >= 0) ? "%+.0f" : "n/a (first)";
        // so a falling commit produced a negative rate, fell into the else, and
        // was printed as "n/a (first)" -- a claim that there was no previous
        // sample, at sample 227. It happened 47 times in the first 306 samples
        // of the session that found it, always on a falling edge.
        //
        // The direction is the finding, not an edge case: commit FALLING is
        // what distinguishes the sawtooth from a leak, and the old code printed
        // the one moment that disproved a leak as though it had nothing to say.
        // A sentinel has to be distinguishable from every legal VALUE, not
        // merely from the initial one; -1 was inside the value's range because
        // the rate is signed. Hence the explicit bool rather than a magic value.
        bool have_prev = false;
        double rate_mb_min = 0.0;
        if (g_mem_tick_prev_ms && now > g_mem_tick_prev_ms) {
            const double dt_s = double(now - g_mem_tick_prev_ms) / 1000.0;
            if (dt_s > 0) {
                have_prev = true;
                rate_mb_min = (double(commit) - double(g_mem_tick_prev_bytes)) / (1024.0 * 1024.0)
                              * (60.0 / dt_s);
            }
        }
        g_mem_tick_prev_bytes = commit;
        g_mem_tick_prev_ms = now;
        // ULONGLONG to match g_mem_samples. Declared `unsigned long` this was a
        // narrowing conversion (C4244) that MSVC warns about three times over
        // because the header lands in three translation units -- and the build
        // bar here is zero warnings, not "warnings I did not write myself".
        const ULONGLONG n = ++g_mem_samples;

        unsigned long long sys_pct = 0;
        unsigned long long sys_used_mb = 0, sys_limit_mb = 0;
        if (get_perf) {
            perf_info p = {};
            p.cb = sizeof(p);
            if (get_perf(&p, sizeof(p)) && p.commit_limit) {
                const SIZE_T psz = p.page_size ? p.page_size : 4096;
                sys_used_mb = (p.commit_total >> 20) * psz;
                sys_limit_mb = (p.commit_limit >> 20) * psz;
                sys_pct = static_cast<unsigned long long>(
                    (static_cast<unsigned long long>(p.commit_total) * 100ull) / p.commit_limit);
            }
        }

        char rate_text[48];
        if (have_prev)
            std::snprintf(rate_text, sizeof(rate_text), "%+.0f", rate_mb_min);
        else
            std::snprintf(rate_text, sizeof(rate_text), "n/a");

        emit("mem[%llu] t=%.0fs commit=%llu MB (%llu MB resident, %llu MB paged out) "
             "rate=%s MB/min  faults=%llu  sys=%llu%% of %llu MB",
             n, elapsed_s, commit >> 20, resident >> 20, paged_out >> 20,
             rate_text, static_cast<unsigned long long>(m.page_faults),
             sys_pct, sys_limit_mb);

        // The mod's own footprint, when something has registered to report it.
        // Skipped silently ONLY when nobody registered -- that is an absence of
        // configuration, not a failure, and the registry itself says whether it
        // was ever set.
        if (const auto fp = g_footprint_fn.load(std::memory_order_acquire)) {
            char line[512] = {};
            fp(line, sizeof(line), commit >> 20);
            if (line[0]) emit("%s", line);
        }

        // Once per session, and only on the real thing: the SYSTEM ceiling, not
        // this process's growth. 80% is early enough that the next few minutes
        // can still be observed, which is the entire point of watching.
        if (sys_pct >= 80 && !g_mem_tick_warned.exchange(true))
            emit("mem[%llu] WARNING: system commit has reached %llu%% of its limit "
                 "(%llu MB of %llu MB). An allocation failure from here on is a REAL\n"
                 "         ceiling rather than fragmentation, and this process is holding "
                 "%llu MB of it.", n, sys_pct, sys_used_mb, sys_limit_mb, commit >> 20);
    }

    // Dump the CPU registers at the fault. The vectored handler and the
    // unhandled-exception filter both receive EXCEPTION_POINTERS*, whose
    // ContextRecord holds the registers the OS captured at the faulting
    // instruction. Printing them here is what turns "GameAssembly+0x5FD6B3"
    // (GetTypeInfoFromTypeDefinitionIndex / SetupFieldsLocked) into the
    // type-definition index and class pointer actually sitting in Rcx/Rdx/R8/R9
    // -- the freed Il2CppType* that is not a mod allocation. Rcx is the first integer argument on x64, so for a
    // GetTypeInfoFromTypeDefinitionIndex(index) fault it carries the index and
    // for SetupFieldsLocked(klass, ...) it carries the class.
    //
    // Read-only and allocation-light: emit() already writes into a single static
    // buffer with WriteFile, no std::string and no stack buffer, so this reads
    // the fields straight out of the CONTEXT the OS passed in. A null `ctx` (a
    // report path that carries no context, such as std::terminate) prints nothing.
    inline void emit_registers(const CONTEXT* ctx) {
        if (!ctx) return;
        emit("crash probe: regs rax=0x%llX rcx=0x%llX rdx=0x%llX rbx=0x%llX "
             "rsp=0x%llX rbp=0x%llX rsi=0x%llX rdi=0x%llX r8=0x%llX r9=0x%llX",
            static_cast<unsigned long long>(ctx->Rax),
            static_cast<unsigned long long>(ctx->Rcx),
            static_cast<unsigned long long>(ctx->Rdx),
            static_cast<unsigned long long>(ctx->Rbx),
            static_cast<unsigned long long>(ctx->Rsp),
            static_cast<unsigned long long>(ctx->Rbp),
            static_cast<unsigned long long>(ctx->Rsi),
            static_cast<unsigned long long>(ctx->Rdi),
            static_cast<unsigned long long>(ctx->R8),
            static_cast<unsigned long long>(ctx->R9));
        emit("crash probe: regs rip=0x%llX rflags=0x%llX xmm0=0x%llX xmm1=0x%llX "
             "xmm2=0x%llX xmm3=0x%llX xmm4=0x%llX xmm5=0x%llX",
            static_cast<unsigned long long>(ctx->Rip),
            static_cast<unsigned long long>(ctx->EFlags),
            static_cast<unsigned long long>(ctx->Xmm0.Low),
            static_cast<unsigned long long>(ctx->Xmm1.Low),
            static_cast<unsigned long long>(ctx->Xmm2.Low),
            static_cast<unsigned long long>(ctx->Xmm3.Low),
            static_cast<unsigned long long>(ctx->Xmm4.Low),
            static_cast<unsigned long long>(ctx->Xmm5.Low));
    }

    // -----------------------------------------------------------------------
    // HasParentUnsafe breadcrumb
    // -----------------------------------------------------------------------
    //
    // HasParentUnsafe is the IL2CPP "fast parent check":
    //
    //     static inline bool HasParentUnsafe(const Il2CppClass* klass,
    //                                        const Il2CppClass* parent) {
    //         return klass->typeHierarchyDepth >= parent->typeHierarchyDepth
    //             && klass->typeHierarchy[parent->typeHierarchyDepth - 1] == parent;
    //     }
    //
    // It reads klass->typeHierarchy (Il2CppClass offset 0xB0) and
    // klass->typeHierarchyDepth (offset 0x130), then dereferences
    // klass->typeHierarchy[depth-1]. When `klass` is a freed (stale) class,
    // klass->typeHierarchy holds a stale pointer and that dereference is the
    // fault at GameAssembly+0x646CA1 -- the suspected recurring root cause
    // behind the 1840D / read-of--1 / execute-of-nullptr crash families.
    //
    // The helper is `static inline`, so it is inlined into callers and has no
    // single hookable symbol. Two inlined copies are known for build
    // 1.3.5.1.48982 (GameAssembly 135148982), and each faults in the two
    // instructions that dereference the (possibly stale) hierarchy:
    //
    //   copy A (inlined into the function entered at 0x646C40):
    //       mov rax,[r8+0xb0]         @ 0x646C9A   (reads klass->typeHierarchy)
    //       cmp [rax+rcx*8-8],rdx     @ 0x646CA1   (reads the hierarchy entry)
    //   copy B (inlined into the loop at 0x64676A):
    //       mov rax,[r8+0xb0]         @ 0x6467A3
    //       cmp [rax+rcx*8-8],rdx     @ 0x6467AA
    //
    // Register state at BOTH fault sites, measured from the disassembly: r8 =
    // klass, rdx = parent. The calling-convention guess (klass in rcx) is wrong
    // for the inlined copies -- the code loads klass into r8 before the
    // dereference -- which is why the breadcrumb reads r8/rdx, not rcx/rdx.
    //
    // The RVAs below are build-specific (GameAssembly 135148982); re-derive for
    // a new build exactly like the other per-build offsets. They name only the
    // two faultable dereference instructions per copy, not the whole enclosing
    // function, so a READ fault elsewhere in the caller is not mis-attributed.
    constexpr uintptr_t kHasParentCopyALo = 0x646C9A;
    constexpr uintptr_t kHasParentCopyAHi = 0x646CA6;
    constexpr uintptr_t kHasParentCopyBLo = 0x6467A3;
    constexpr uintptr_t kHasParentCopyBHi = 0x6467AF;
    // The three faultable dereferences those two windows must contain: copy A's
    // cmp at 0x646CA1, and copy B's mov at 0x6467A3 and cmp at 0x6467AA. Pinned
    // at compile time so a re-derivation that moves a bound without moving the
    // fault site it is meant to cover fails the build instead of silently
    // narrowing the region.
    constexpr uintptr_t kHasParentFaultCopyACmp = 0x646CA1;
    constexpr uintptr_t kHasParentFaultCopyBMov = 0x6467A3;
    constexpr uintptr_t kHasParentFaultCopyBCmp = 0x6467AA;

    inline bool in_hasparent_unsafe_region(uintptr_t rva) {
        return (rva >= kHasParentCopyALo && rva < kHasParentCopyAHi)   // copy A
            || (rva >= kHasParentCopyBLo && rva < kHasParentCopyBHi);  // copy B
    }

    static_assert(kHasParentFaultCopyACmp >= kHasParentCopyALo
                  && kHasParentFaultCopyACmp < kHasParentCopyAHi);
    static_assert(kHasParentFaultCopyBMov >= kHasParentCopyBLo
                  && kHasParentFaultCopyBMov < kHasParentCopyBHi);
    static_assert(kHasParentFaultCopyBCmp >= kHasParentCopyBLo
                  && kHasParentFaultCopyBCmp < kHasParentCopyBHi);

    // Read one Il2CppClass's name (offset 0x10) and namespaze (offset 0x18)
    // into caller buffers. Both are `const char*` fields that are always valid
    // for an initialized class; for a freed class they are stale, so every read
    // is VirtualQuery-gated first and __try-guarded second (the same two-stage
    // shape as try_name_from_vtable). A null or failed read yields "<null>" /
    // "<unreadable>", never a fault.
    inline void read_klass_identity(uintptr_t klass, char* name, size_t name_cap,
                                    char* ns, size_t ns_cap) {
        name[0] = ns[0] = '\0';
        if (!name || !ns) return;
        if (!klass) {
            std::snprintf(name, name_cap, "<null>");
            std::snprintf(ns, ns_cap, "<null>");
            return;
        }
        uintptr_t name_ptr = 0;
        uintptr_t ns_ptr = 0;
        const bool name_ok = readable_range(klass + 0x10, sizeof(uintptr_t))
            && safe_read(reinterpret_cast<const void*>(klass + 0x10), &name_ptr);
        const bool ns_ok = readable_range(klass + 0x18, sizeof(uintptr_t))
            && safe_read(reinterpret_cast<const void*>(klass + 0x18), &ns_ptr);
        if (!name_ok) std::snprintf(name, name_cap, "<unreadable>");
        else if (!name_ptr) std::snprintf(name, name_cap, "<null>");
        else if (!read_plain_string(name_ptr, name, name_cap))
            std::snprintf(name, name_cap, "<unreadable>");
        if (!ns_ok) std::snprintf(ns, ns_cap, "<unreadable>");
        else if (!ns_ptr) std::snprintf(ns, ns_cap, "<null>");
        else if (!read_plain_string(ns_ptr, ns, ns_cap))
            std::snprintf(ns, ns_cap, "<unreadable>");
    }

    // Read one Il2CppClass's assembly (image) name into a caller buffer.
    //
    // Il2CppClass::image is offset 0x00 and Il2CppImage::name is offset 0x00
    // within the image (see il2cpp/il2cpp-class-internals.h). Both are "always
    // valid" fields set before Class::Init, so this still names the assembly
    // for a half-built class whose own name (offset 0x10) and namespaze (offset
    // 0x18) are not yet written -- exactly the state the 2026-12-02 transit
    // crash produced (klass name <null>, typeHierarchy 0). Every read is
    // VirtualQuery-gated (readable_range) and __try-guarded (safe_read), the
    // same two-stage shape as read_klass_identity. A null or failed read yields
    // "<null>" / "<unreadable>", never a fault.
    inline void read_klass_image_name(uintptr_t klass, char* out, size_t cap) {
        out[0] = '\0';
        if (!out) return;
        if (!klass) {
            std::snprintf(out, cap, "<null>");
            return;
        }
        uintptr_t image = 0;
        if (!readable_range(klass + 0x00, sizeof(uintptr_t))
            || !safe_read(reinterpret_cast<const void*>(klass + 0x00), &image)) {
            std::snprintf(out, cap, "<unreadable>");
            return;
        }
        if (!image) {
            std::snprintf(out, cap, "<null>");
            return;
        }
        uintptr_t name_ptr = 0;
        if (!readable_range(image + 0x00, sizeof(uintptr_t))
            || !safe_read(reinterpret_cast<const void*>(image + 0x00), &name_ptr)) {
            std::snprintf(out, cap, "<unreadable>");
            return;
        }
        if (!name_ptr) {
            std::snprintf(out, cap, "<null>");
            return;
        }
        if (!read_plain_string(name_ptr, out, cap))
            std::snprintf(out, cap, "<unreadable>");
    }

    // Read one Il2CppClass's parent class name into a caller buffer.
    //
    // Il2CppClass::parent is offset 0x58 and Il2CppClass::name is offset 0x10
    // within the class (see il2cpp/il2cpp-class-internals.h). The parent slot is
    // null for System.Object and interfaces, and can hold a stale/recycled token
    // on a half-built or freed class, so every read is VirtualQuery-gated
    // (readable_range) then __try-guarded (safe_read) -- the same two-stage shape
    // as read_klass_image_name. A null parent, a null name, or a failed read
    // yields "<null>" / "<unreadable>", never a fault.
    inline void read_klass_parent_name(uintptr_t klass, char* out, size_t cap) {
        if (!out) return;
        out[0] = '\0';
        if (!klass) {
            std::snprintf(out, cap, "<null>");
            return;
        }
        uintptr_t parent = 0;
        if (!readable_range(klass + 0x58, sizeof(uintptr_t))
            || !safe_read(reinterpret_cast<const void*>(klass + 0x58), &parent)) {
            std::snprintf(out, cap, "<unreadable>");
            return;
        }
        if (!parent) {
            std::snprintf(out, cap, "<null>");
            return;
        }
        uintptr_t name_ptr = 0;
        if (!readable_range(parent + 0x10, sizeof(uintptr_t))
            || !safe_read(reinterpret_cast<const void*>(parent + 0x10), &name_ptr)) {
            std::snprintf(out, cap, "<unreadable>");
            return;
        }
        if (!name_ptr) {
            std::snprintf(out, cap, "<null>");
            return;
        }
        if (!read_plain_string(name_ptr, out, cap))
            std::snprintf(out, cap, "<unreadable>");
    }

    // Fault-time identity of a (possibly freed) Il2CppClass, read straight from
    // the faulting register r8. A freed class's fields are stale, so every read
    // is VirtualQuery-gated (readable_range) then __try-guarded (safe_read), and
    // a failed read yields "<null>"/"<unreadable>"/0 rather than faulting.
    //
    // Prints:
    //   klass=0x.. name=".." image=0x.. typeHierarchy=0x..
    //   image_name=".." parent_name=".."
    // where `image` is the RAW Il2CppImage* at offset 0x00 and `typeHierarchy` is
    // the RAW pointer at offset 0xB0 -- the two values that separate a freed class
    // (stale pointers) from a half-built one (null fields), which the ledger alone
    // cannot show. `image_name` resolves image->name (Il2CppImage::name, offset
    // 0x00) so a runtime-INFLATED class whose own name (offset 0x10) is null can
    // still be attributed to an assembly, and `parent_name` resolves
    // klass->parent->name (0x58 -> 0x10). Read-only; runs on the VEH catch path,
    // so no destructible objects in this frame (all POD, __try isolated in
    // safe_read).
    inline void emit_klass_fault_identity(uintptr_t klass) {
        if (!klass) {
            emit("crash probe: klass=0x0 name=\"<null>\" image=0x0 typeHierarchy=0x0 image_name=\"<null>\" parent_name=\"<null>\"");
            return;
        }
        uintptr_t name_ptr = 0;
        uintptr_t image = 0;
        uintptr_t type_hier = 0;
        const bool name_slot_ok = readable_range(klass + 0x10, sizeof(uintptr_t))
            && safe_read(reinterpret_cast<const void*>(klass + 0x10), &name_ptr);
        const bool image_slot_ok = readable_range(klass + 0x00, sizeof(uintptr_t))
            && safe_read(reinterpret_cast<const void*>(klass + 0x00), &image);
        const bool type_hier_slot_ok = readable_range(klass + 0xB0, sizeof(uintptr_t))
            && safe_read(reinterpret_cast<const void*>(klass + 0xB0), &type_hier);
        char name[128] = {};
        if (!name_slot_ok) std::snprintf(name, sizeof(name), "<unreadable>");
        else if (!name_ptr) std::snprintf(name, sizeof(name), "<null>");
        else if (!read_plain_string(name_ptr, name, sizeof(name)))
            std::snprintf(name, sizeof(name), "<unreadable>");
        char image_name[128] = {};
        read_klass_image_name(klass, image_name, sizeof(image_name));
        char parent_name[128] = {};
        read_klass_parent_name(klass, parent_name, sizeof(parent_name));
        emit("crash probe: klass=0x%llX name=\"%s\" image=0x%llX typeHierarchy=0x%llX image_name=\"%s\" parent_name=\"%s\"",
             static_cast<unsigned long long>(klass), name,
             static_cast<unsigned long long>(image_slot_ok ? image : 0),
             static_cast<unsigned long long>(type_hier_slot_ok ? type_hier : 0),
             image_name, parent_name);
    }

    // Fault-time identity of the case-15 object (backend/JSON stale-field callee
    // read). rcx is the LIVE object (non-null on this case); [rcx+0x28] is the
    // corrupted pointer that faults (0xE0000 on the 2026-12-06 crash); [rcx] is
    // the object's Il2CppClass*, whose name (offset 0x10) names the managed type.
    //
    // Prints:
    //   obj=0x.. field_28=0x.. klass_name=".."
    // Every read is VirtualQuery-gated (readable_range) then __try-guarded
    // (safe_read), the same two-stage shape as emit_klass_fault_identity, so a
    // corrupt pointer can only yield "<unreadable>"/"<null>", never a fault.
    inline void emit_object_fault_identity(uintptr_t obj) {
        if (!obj) {
            emit("crash probe: obj=0x0 field_28=0x0 klass_name=\"<null>\"");
            return;
        }
        uintptr_t field_28 = 0;
        const bool field_ok = readable_range(obj + 0x28, sizeof(uintptr_t))
            && safe_read(reinterpret_cast<const void*>(obj + 0x28), &field_28);
        uintptr_t klass = 0;
        uintptr_t name_ptr = 0;
        const bool klass_ok = readable_range(obj + 0x00, sizeof(uintptr_t))
            && safe_read(reinterpret_cast<const void*>(obj + 0x00), &klass);
        const bool name_slot_ok = klass
            && readable_range(klass + 0x10, sizeof(uintptr_t))
            && safe_read(reinterpret_cast<const void*>(klass + 0x10), &name_ptr);
        char klass_name[128] = {};
        if (!klass_ok) std::snprintf(klass_name, sizeof(klass_name), "<unreadable>");
        else if (!klass) std::snprintf(klass_name, sizeof(klass_name), "<null>");
        else if (!name_slot_ok) std::snprintf(klass_name, sizeof(klass_name), "<unreadable>");
        else if (!name_ptr) std::snprintf(klass_name, sizeof(klass_name), "<null>");
        else if (!read_plain_string(name_ptr, klass_name, sizeof(klass_name)))
            std::snprintf(klass_name, sizeof(klass_name), "<unreadable>");
        emit("crash probe: obj=0x%llX field_28=0x%llX klass_name=\"%s\"",
             static_cast<unsigned long long>(obj),
             static_cast<unsigned long long>(field_ok ? field_28 : 0),
             klass_name);
    }

    // Raw hex dump of `len` bytes at `addr`, 16 bytes per line, for a (possibly
    // freed) object or class caught on the VEH path. The whole range is
    // VirtualQuery-gated once (readable_range), then read 8 bytes at a time
    // through the existing safe_read (__try-guarded); a word that cannot be read
    // prints "??" for its eight bytes rather than faulting the handler. This
    // surfaces the UTF-16 string fragments, field offsets and stale pointers in
    // the first 128 bytes of a half-dead object at fault time. POD locals only
    // (no destructible objects, no allocation): this runs on the VEH catch path.
    inline void emit_hex_dump(const char* label, uintptr_t addr, size_t len) {
        if (!label || !addr || !len) return;
        if (len > 256) len = 256;
        len &= ~static_cast<size_t>(7); // whole 8-byte words only (128/64 already are)
        if (!len) return;
        const bool whole = readable_range(addr, len);
        const char hex[] = "0123456789abcdef";
        char line[16 * 3 + 1]; // 16 bytes as "xx " = 48 chars + NUL
        for (size_t base = 0; base < len; base += 16) {
            size_t pos = 0;
            for (size_t off = base; off < base + 16 && off < len; off += 8) {
                uintptr_t word = 0;
                const bool ok = whole
                    && safe_read(reinterpret_cast<const void*>(addr + off), &word);
                for (size_t k = 0; k < 8; ++k) {
                    if (ok) {
                        const unsigned char b =
                            static_cast<unsigned char>((word >> (k * 8)) & 0xFF);
                        line[pos++] = hex[(b >> 4) & 0xF];
                        line[pos++] = hex[b & 0xF];
                    } else {
                        line[pos++] = '?';
                        line[pos++] = '?';
                    }
                    line[pos++] = ' ';
                }
            }
            line[pos] = '\0';
            emit("crash probe: %s hex: 0x%llX  %s", label,
                 static_cast<unsigned long long>(addr + base), line);
        }
    }

    // Raw hex of the fault-time object and its Il2CppClass, printed after the
    // identity line for the object-holding cases (3 null-call, 15 stale-field).
    // [obj] is the same offset 0x00 the identity helper resolves the class from,
    // re-read with the proven two-stage shape; a null or failed read just omits
    // the klass line. The obj dump is still attempted when obj is null
    // (emit_hex_dump itself skips a null address).
    inline void emit_object_fault_dump(uintptr_t obj) {
        emit_hex_dump("obj", obj, 128);
        if (!obj) return;
        uintptr_t klass = 0;
        if (readable_range(obj + 0x00, sizeof(uintptr_t))
            && safe_read(reinterpret_cast<const void*>(obj + 0x00), &klass) && klass)
            emit_hex_dump("klass", klass, 128);
    }

    // Emit the HasParentUnsafe breadcrumb for a READ access violation whose RIP
    // is one of the known inlined copies' faultable dereferences. Names the
    // class (r8) and the parent (rdx) the fast check was comparing, so a crash
    // can be correlated with a specific class instead of a bare GameAssembly
    // offset. Read-only: it only reads and reports, never alters the fault.
    inline void emit_hasparent_unsafe_breadcrumb(const EXCEPTION_RECORD* rec,
                                                 const CONTEXT* ctx) {
        if (!rec || !ctx) return;
        if (rec->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return;
        if (rec->NumberParameters < 2 || rec->ExceptionInformation[0] != 0) return; // READ only
        const uintptr_t rip = static_cast<uintptr_t>(ctx->Rip);
        uintptr_t ga_base = 0;
        if (!find_image_base(rip, &ga_base)) return;
        const uintptr_t rva = rip - ga_base;
        if (!in_hasparent_unsafe_region(rva)) return;

        const uintptr_t klass = static_cast<uintptr_t>(ctx->R8);
        const uintptr_t parent = static_cast<uintptr_t>(ctx->Rdx);
        char klass_name[128] = {};
        char klass_ns[128] = {};
        char klass_image[128] = {};
        char parent_name[128] = {};
        char parent_ns[128] = {};
        read_klass_identity(klass, klass_name, sizeof(klass_name), klass_ns, sizeof(klass_ns));
        read_klass_image_name(klass, klass_image, sizeof(klass_image));
        read_klass_identity(parent, parent_name, sizeof(parent_name), parent_ns, sizeof(parent_ns));
        emit("crash probe: HasParentUnsafe (GameAssembly+0x%llX): klass %s::%s "
             "(image=%s, r8=0x%llX), parent %s::%s (rdx=0x%llX)",
            static_cast<unsigned long long>(rva),
            klass_ns, klass_name,
            klass_image,
            static_cast<unsigned long long>(klass),
            parent_ns, parent_name,
            static_cast<unsigned long long>(parent));
    }

    // -----------------------------------------------------------------------
    // SetupFields breadcrumb
    // -----------------------------------------------------------------------
    //
    // SetupFields is the recursive core of il2cpp's Class::Init. SetupFieldsLocked
    // (entered at 0x5D9380) takes a lock and calls SetupFields (entered at
    // 0x5D90F0), which walks up the parent chain. The faulting instruction is the
    // parent "size_inited" probe:
    //
    //       mov  rax,[rcx+0x58]        @ 0x5D911D   (rax = klass->parent)
    //       test byte ptr [rax+0x136],1 @ 0x5D9121  (reads parent->size_inited)
    //
    // Il2CppClass::parent is offset 0x58 and size_inited is bit 0 of offset 0x136
    // (see il2cpp/il2cpp-class-internals.h). When `klass->parent` holds a stale
    // token -- 0x1, an EncodedMethodIndex in a recycled klass slot, on the
    // 2026-12-01 crash -- the test faults with READ of 0x1 + 0x136 = 0x137.
    //
    // Register state at the fault, measured from the disassembly: rcx = klass
    // (the half-initialized class, a live heap pointer), rax = klass->parent (the
    // stale pointer being dereferenced). rdi also carries klass (a copy made at
    // function entry), but rax is the register that actually faults, and the
    // calling-convention guess of rcx/rdx would name the lock pointer that
    // SetupFieldsLocked passes as rdx -- which is why the breadcrumb reads
    // rcx/rax, not rcx/rdx.
    //
    // The RVA below is build-specific (GameAssembly 135148982); re-derive for a
    // new build exactly like the other per-build offsets. It names only the one
    // faultable dereference instruction, not the whole enclosing function, so a
    // READ fault elsewhere in SetupFields is not mis-attributed.
    constexpr uintptr_t kSetupFieldsParentTestLo = 0x5D9121;
    constexpr uintptr_t kSetupFieldsParentTestHi = 0x5D9128; // F6 80 36 01 00 00 01 (7 bytes)
    // The faultable dereference that window must contain, pinned at compile time
    // so a re-derivation that moves a bound without moving the fault site fails
    // the build instead of silently narrowing the region.
    constexpr uintptr_t kSetupFieldsParentTestFault = 0x5D9121;

    inline bool in_setupfields_parent_test_region(uintptr_t rva) {
        return rva >= kSetupFieldsParentTestLo && rva < kSetupFieldsParentTestHi;
    }

    static_assert(kSetupFieldsParentTestFault >= kSetupFieldsParentTestLo
                  && kSetupFieldsParentTestFault < kSetupFieldsParentTestHi);

    // Emit the SetupFields breadcrumb for a READ access violation whose RIP is the
    // parent size_inited probe. Names the class (rcx) and the stale parent pointer
    // (rax) that faulted, so a crash can be correlated with the specific class whose
    // parent slot was recycled. Read-only: it only reads and reports, never alters
    // the fault.
    inline void emit_setupfields_breadcrumb(const EXCEPTION_RECORD* rec,
                                            const CONTEXT* ctx) {
        if (!rec || !ctx) return;
        if (rec->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return;
        if (rec->NumberParameters < 2 || rec->ExceptionInformation[0] != 0) return; // READ only
        const uintptr_t rip = static_cast<uintptr_t>(ctx->Rip);
        uintptr_t ga_base = 0;
        if (!find_image_base(rip, &ga_base)) return;
        const uintptr_t rva = rip - ga_base;
        if (!in_setupfields_parent_test_region(rva)) return;

        const uintptr_t klass = static_cast<uintptr_t>(ctx->Rcx);
        const uintptr_t parent = static_cast<uintptr_t>(ctx->Rax);
        char klass_name[128] = {};
        char klass_ns[128] = {};
        char parent_name[128] = {};
        char parent_ns[128] = {};
        read_klass_identity(klass, klass_name, sizeof(klass_name), klass_ns, sizeof(klass_ns));
        read_klass_identity(parent, parent_name, sizeof(parent_name), parent_ns, sizeof(parent_ns));
        emit("crash probe: SetupFields (GameAssembly+0x%llX): klass %s::%s "
             "(rcx=0x%llX), parent %s::%s (rax=0x%llX)",
            static_cast<unsigned long long>(rva),
            klass_ns, klass_name,
            static_cast<unsigned long long>(klass),
            parent_ns, parent_name,
            static_cast<unsigned long long>(parent));
    }

    // The action ring (module/action_ring.h) is the mod's own breadcrumb of the
    // last ~128 WRITES / object collect+use actions. Dumped newest-first on the
    // fault path so a report can answer "was the last thing we did a field
    // write?" Read-only, allocation-free, lock-free: it iterates the ring's
    // seqlock slots and writes through emit(), never through logger (whose
    // iostreams already faulted once -- see the file header).
    inline void emit_action_ring() {
        emit("crash probe: action ring (newest first):");
        action_ring::for_each_newest([](uint32_t, const char* text) {
            emit("crash probe:   %s", text);
        });
    }

    // Emit the action-ring freed-slot match line for a set of victim addresses
    // (the faulting object/class registers, or a freed class pointer). Reads the
    // ring's recorded obj/extra through action_ring::find_match and emits
    //   "action-ring match: victim=.. seen-as=.. tag=.. (N records ago)"
    // or "action-ring match: no match". Runs only on the crash/skip path, never
    // on the hot record path; allocation-free, fault-safe (emit, not logger).
    inline void emit_action_ring_match(const uintptr_t* victims, size_t nvictims) {
        char line[192];
        action_ring::format_match(victims, nvictims, line, sizeof(line));
        emit("crash probe: %s", line);
    }

    // Emit the CreateClass-ring match line for a set of victim addresses (the
    // faulting registers, one of which may be a freed Boehm-heap klass). Scans
    // il2cpp::g_create_class_ring -- recorded on EVERY GenericClass::CreateClass by
    // il2cpp/class_init_observe.h -- for a klass within 0x1000 of any victim and
    // emits
    //   "create-ring match: victim=0x.. seen-as=0x.. (N creations ago)"
    // or "create-ring match: no match". Runs only on the crash/skip path; the
    // values are compared, never dereferenced, so it is fault-safe (emit, not
    // logger).
    inline void emit_create_class_ring_match(const uintptr_t* victims, size_t nvictims) {
        char line[192];
        il2cpp::create_class_ring_format_match(victims, nvictims, line, sizeof(line));
        emit("crash probe: %s", line);
    }

    // Raw-AV allocator attribution (boehm-alloc match + victim klass identity).
    // Defined further down, after emit_boehm_alloc_match and game_assembly_base();
    // report_fatal() calls it before the all-threads dump, on the path the caught
    // sites (emit_caught_fault_line) never reach.
    inline void emit_av_boehm_attribution(const EXCEPTION_RECORD* rec, const CONTEXT* ctx);

    inline void report_fatal(const EXCEPTION_RECORD* rec, const CONTEXT* ctx,
                             const char* how, uint32_t upto, bool confirmed) {
        // THE GATE, and it is two latches because one cannot do this job.
        //
        // A confirmed report -- unhandled filter or terminate handler, the two
        // callers that run where "the process is going down" is known -- is gated
        // on its OWN latch, never on the first-chance one. Sharing them meant a
        // death whose fault the vectored handler had already seen produced no
        // confirmed report at all: on 2026-10-05 23:45:06 the log ends with the
        // two `PROCESS DYING` lines and then nothing, and the frames for the event
        // that killed the process are the frames nobody got.
        //
        // It still cannot print unboundedly: the confirmed latch suppresses a
        // repeat of the same dying fault (terminate after unhandled filter, say),
        // which is the loop protection the dedup was for in the first place.
        if (confirmed) {
            if (confirmed_already_reported(rec)) return;
        } else if (already_reported(rec)) {
            return;
        }
        if (!confirmed) {
            const uint32_t seen = g_first_chance_reports.fetch_add(1, std::memory_order_relaxed);
            if (seen >= kMaxFirstChanceReports) {
                // Say so ONCE. Going quiet without saying why is the exact defect
                // this whole change exists to remove -- a reader must never have to
                // guess whether "nothing more was printed" means "nothing more
                // happened" or "we stopped printing".
                if (!g_first_chance_capped.exchange(true)) {
                    emit("");
                    emit("crash probe: first-chance reports capped at %u per session; "
                         "further distinct faults will be captured into the ring but "
                         "not printed.\n"
                         "         A confirmed report (unhandled filter / terminate) is "
                         "NOT subject to this cap and will still print in full.",
                         kMaxFirstChanceReports);
                }
                return;
            }
        }

        // The tid comes from the captured event, never from a fresh
        // GetCurrentThreadId(). That call is not free on a faulted thread -- it
        // is a return-address push before anything else happens, and on
        // 2026-10-03 that push was the fault. tid == 0 means the enrichment
        // never got that far, and saying so beats calling into the kernel to
        // find out.
        // Snapshot rather than read in place, even for one field: the slot can be
        // recycled while this line runs, and a tid from a different event is a
        // wrong answer printed as confidently as a right one.
        const Slot& last = g_ring[(upto ? upto - 1 : 0) % kRing];
        uint32_t tid = 0;
        {
            Event snap;
            if (snapshot_event(last, upto ? upto - 1 : 0, snap)) tid = snap.tid;
        }
        char tid_text[16] = "not-read";
        if (tid) std::snprintf(tid_text, sizeof(tid_text), "%lu", tid);

        emit("");
        if (confirmed)
            emit("crash probe: ===== FATAL (%s) =====", how);
        else
            emit("crash probe: ===== EXCEPTION (%s) -- FIRST CHANCE, the process may "
                 "continue =====\n"
                 "         A vectored handler sees every access violation, including "
                 "the ones the\n"
                 "         game handles and continues from, and it cannot tell them "
                 "apart. Do not\n"
                 "         read this as a death: look for a FATAL block from the "
                 "unhandled filter,\n"
                 "         or for log output simply stopping.", how);
        emit("crash probe: code=0x%08X flags=0x%08X%s tid=%s at %p",
            rec->ExceptionCode, rec->ExceptionFlags,
            (rec->ExceptionFlags & EXCEPTION_NONCONTINUABLE) ? " NONCONTINUABLE" : "",
            tid_text, reinterpret_cast<void*>(rec->ExceptionAddress));
        char site[64] = {};
        format_module_rva(reinterpret_cast<uintptr_t>(rec->ExceptionAddress), site, sizeof(site));
        emit("crash probe: faulting rva=%s", site);

        // The registers the OS captured at the fault, so a crash inside
        // GameAssembly names the type-definition index / class pointer directly
        // instead of leaving them to be guessed from the disassembly.
        emit_registers(ctx);

        // If this READ fault is the HasParentUnsafe stale-typeHierarchy
        // dereference, name the class being compared (see the breadcrumb
        // section above). Placed right after the registers so the class names
        // land next to the r8/rdx they decode.
        emit_hasparent_unsafe_breadcrumb(rec, ctx);

        // If this READ fault is the SetupFields parent size_inited probe, name
        // the half-initialized class and the stale parent pointer (see the
        // breadcrumb section above). Placed right after the registers so the
        // class names land next to the rcx/rax they decode.
        emit_setupfields_breadcrumb(rec, ctx);

        // Allocator attribution for the raw-AV path. The caught sites
        // (emit_caught_fault_line) emit "boehm-alloc match" plus a victim-klass
        // identity, but a raw ACCESS_VIOLATION that reaches report_fatal --
        // uncaught, or a first-chance fault whose RIP did not match any catch
        // signature -- never did, so a HasParentUnsafe crash on a worker thread
        // died with no answer to "was this freed klass a Boehm metadata
        // allocation, and by whom". Placed BEFORE the all-threads dump so the
        // attribution sits with the register and breadcrumb lines that decode it.
        emit_av_boehm_attribution(rec, ctx);

        // The REAL stack, before the word scan's list, so a reader meets the
        // trustworthy one first. On the 2026-10-20 23:07 crash the word scan
        // reported a CALLER deeper than the function it called, which is impossible,
        // and that contradiction is the whole reason this call exists.
        emit_real_backtrace(confirmed ? "fatal" : "first chance", ctx);

        // The main thread's backtrace, when the fault is on a DIFFERENT thread.
        // `tid` is the faulting thread's id from the captured event (never a fresh
        // GetCurrentThreadId(); see the note above on why that call is avoided).
        // The helper skips itself when tid is unknown or IS the main thread.
        emit_main_thread_backtrace(tid);

        // Every thread's stack, on the CONFIRMED path only. On the first-chance
        // path the process may continue, and this same walk already fired on the
        // FIRST caught fault of the session (see handler()'s catch arm); running
        // it here too would double-dump the common freed-type case and tax every
        // handled first-chance AV. A confirmed report is the process dying --
        // the one place the full process picture is worth its cost, and the one
        // place it cannot spam.
        if (confirmed)
            emit_all_threads_backtrace();

        if (rec->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && rec->NumberParameters >= 2) {
            const ULONG_PTR op = rec->ExceptionInformation[0];
            const char* kind = (op == 0) ? "READ" : (op == 1) ? "WRITE" : "EXECUTE/other";
            emit("crash probe: ACCESS_VIOLATION %s of 0x%p", kind,
                reinterpret_cast<void*>(rec->ExceptionInformation[1]));

            // State the arithmetic. "null plus a field offset" is the reading that has
            // been right every time (0x8 in the Tracy crash, 0x50 in the 22:0x one), and
            // it took three crashes to notice it was being left implicit.
            if (rec->NumberParameters >= 3 && op != 1) {
                const uintptr_t addr =
                    static_cast<uintptr_t>(rec->ExceptionInformation[1]);
                const ULONG_PTR base = rec->ExceptionInformation[2];
                if (base == 0 && addr < 0x1000)
                    emit("crash probe:   null + 0x%llX -- a field read through a null object",
                        static_cast<unsigned long long>(addr));
                else if (base != 0 && addr >= base && (addr - base) < 0x1000)
                    emit("crash probe:   offset +0x%llX from %p -- a field of an object at "
                         "that base, which is %s", static_cast<unsigned long long>(addr - base),
                        reinterpret_cast<void*>(base),
                        readable(reinterpret_cast<const void*>(base)) ? "readable" : "NOT readable");
            }
        }
        {
            Event snap;
            if (snapshot_event(g_ring[(upto ? upto - 1 : 0) % kRing],
                               upto ? upto - 1 : 0, snap))
                emit_thrown_type(snap);
        }
        // Before the ring, not after: on an allocation failure the ring is 24 events
        // of noise and the question is "how much address space was left", which the
        // reader needs before deciding whether to read the noise at all.
        emit_memory_state();
        emit_ring(upto);
        emit_action_ring();
        emit_code_histogram();
        emit_origin_histogram();
    }

    // -----------------------------------------------------------------------
    // The three entry points
    // -----------------------------------------------------------------------

    // Every entry point captures in the same order, and the order is the fix:
    //
    //   1. the head   -- no import call, no stack walk, ~20 bytes of stack
    //   2. the tail   -- tid and frames, behind an SEH guard
    //   3. the report -- runs whether or not step 2 survived
    //
    // The previous order captured everything and then reported, which on
    // 2026-10-03 meant a 152-byte stack frame and an IAT call ran before
    // report_fatal() was reached at all, and killed the process on the main
    // thread doing it. Capture is not a passive prelude to the report here; on
    // the fatal path it was the thing that ran first, and it was the thing that
    // died. Step 1 is now unconditional and nearly free, so by the time
    // anything can fail, the event is already recorded.
    // Forward declaration only. verify_handlers_throttled() is defined much further
    // down, because it needs to name on_unhandled and on_terminate, which are
    // themselves defined after this point. handler() calls it, so the name has to
    // be visible here.
    inline void verify_handlers_throttled(const char* context);

    // `fatal` means "report this now"; `confirmed` means "nobody caught it". They
    // are separate because only one caller can know the second, and conflating
    // them is what let this file call a handled exception FATAL.
    inline void capture_and_maybe_report(const EXCEPTION_RECORD* rec, const CONTEXT* ctx,
                                         uintptr_t sp, const char* how, bool fatal,
                                         bool confirmed) {
        if (!rec) return;
        const uint32_t slot = capture_head(rec, sp, /*tid=*/0);
        // `deep` is whether this event can possibly be REPORTED. Only a fatal
        // code reaches report_fatal() below; everything else is captured to the
        // ring and never printed. So the expensive half -- the 16 KB walk looking
        // for our own frames at depth -- is only worth its cost on an event a
        // reader will see.
        //
        // This is load-bearing in a way that is not obvious from this line: the
        // routine path is the COMMON path by three orders of magnitude, and a
        // terminator that only stops at BOTH budgets rather than the frame budget
        // made the common path cost as much as the rare one. With Tracy attached
        // that was a thread pinned at 100%.
        //
        // `want_frames` is the second half of the same argument, added
        // 2026-10-10, and it is about the routine path again: with no debugger,
        // kernel32 raises 0x40010006 IN-PROCESS on EVERY OutputDebugString
        // (measured; see the gate comment at is_debugger_signalled), so a print
        // flood -- 5,476 events in the 23:45:06 session -- paid a stack scan per
        // event whose frames no report ever reads. Measured before this line
        // existed: ~0.8 ms per print on a shallow stack, ~2.0 ms on a
        // game-shaped one. A print is captured by HEAD ONLY now: the histogram,
        // the ring entry and the string (emit_debug_string reads it from the
        // head-captured params) are unchanged; the walk is not run, and `walked`
        // on the event says so, so the report can say "not scanned" rather than
        // print zeroes that read as "scanned and found nothing".
        //
        // A FATAL print still walks: `fatal` wins, because then somebody is
        // going to read it. That path is the unhandled filter on a machine where
        // kernel32's frame handler does not absorb the print raise -- not this
        // one, but not every one either.
        //
        // 2026-11-02: the same argument was extended from PRINT payloads to
        // EVERY non-fatal event, and the measurement that forced it was a lag
        // hunt, not a print flood. A handled managed exception raised at 2 Hz
        // (a per-frame managed inventory walk that threw on every 500 ms
        // refresh; the game caught it every time) paid a 16 KB
        // frame walk PER RAISE, and the walk's per-frame readable() probe is a
        // VirtualQuery -- the sampled main thread sat in
        // NtQueryVirtualMemory under fill_frames. The raid stuttered for as
        // long as the throwing state persisted. A non-fatal event's frames are
        // never read by any report -- same predicate as the print case, so the
        // walk is gated on the same thing that decides a reader exists:
        // `fatal` alone. An event that turns out to matter gets its frames
        // from the fatal report's ring context, which is walked.
        const bool want_frames = fatal;
        const bool enriched = guarded_enrich(rec, g_ring[slot % kRing], sp, fatal, want_frames);
        if (!fatal) return;
        // Say plainly that the frames are missing rather than letting "frames=0"
        // read as "there were no return addresses of ours on that stack".
        if (!enriched)
            emit("crash probe: NOTE: the thread did not survive the frame walk "
                 "(no stack, or an unreadable stack region). Everything below is "
                 "still valid; the frame list is empty because it was never "
                 "finished, not because there was nothing in it.");
        report_fatal(rec, ctx, how, slot + 1, confirmed);
    }

    // Forward declarations for the freed-type catch mode. Defined after the
    // lock-free module table (they need GameAssembly.dll's base to validate the RIP
    // region), which is further down this file.
    inline int classify_freed_type_fault(const EXCEPTION_RECORD* rec, const CONTEXT* ctx);
    inline void emit_caught_fault_line(int which, const EXCEPTION_RECORD* rec, const CONTEXT* ctx);
    inline bool apply_caught_fault_continue(int which, CONTEXT* ctx);

    inline LONG CALLBACK handler(EXCEPTION_POINTERS* info) {
        if (!info || !info->ExceptionRecord || !info->ContextRecord)
            return EXCEPTION_CONTINUE_SEARCH;
        const EXCEPTION_RECORD* rec = info->ExceptionRecord;
        const uintptr_t sp = static_cast<uintptr_t>(info->ContextRecord->Rsp);

        // Debugger-triggered events, when a debugger is actually attached.
        //
        // Deliberately an early return rather than a filter further down:
        // capture_head() is nearly free, but guarded_enrich() is where the
        // stack work lives (the walk and the pin), and for these codes it
        // would be spent to keep a report nobody asked for. Skipping also
        // means these events are absent from the ring and the histogram while
        // the gate is live.
        //
        // Two dispositions, and this is the only place in this file that returns
        // anything other than EXCEPTION_CONTINUE_SEARCH:
        //
        //   * the two string-carrying print codes are CONSUMED. On a delivery
        //     model where an unhandled raise goes back to the debugger,
        //     searching instead makes the kernel ask it a SECOND time -- a
        //     stop, once per OutputDebugString, which is the symptom this
        //     exists to remove. See debugger_gate_consumes().
        //   * the break codes are SKIPPED, not consumed: continuing execution on
        //     an int3 re-executes the int3 forever, and a breakpoint must reach
        //     the debugger to do its job. See debugger_gate_skips().
        //
        // consumes() is checked FIRST on purpose; if skips() answered first the
        // print codes would take the SEARCH path and the fix would be gone.
        // With no debugger attached both tests are false for every real fault,
        // so a normal session is unaffected. Which delivery model this machine
        // runs -- kernel-converted or in-process raise -- is measured and
        // asserted by tools/harness/test_debugger_gate.cpp; the gate comment at
        // is_debugger_signalled has both shapes, and why the consumption is the
        // right disposition either way (on the converted model this arm is
        // simply never reached for these codes -- dormant, not wrong).
        const bool debugger_attached = IsDebuggerPresent() != 0;
        if (debugger_gate_consumes(rec->ExceptionCode, debugger_attached))
            return EXCEPTION_CONTINUE_EXECUTION;
        if (debugger_gate_skips(rec->ExceptionCode, debugger_attached))
            return EXCEPTION_CONTINUE_SEARCH;

        // CATCH MODE -- always active by default (TA_CATCH_FREED_TYPE=0 disables).
        //
        // Swallows exactly the four known freed-type / null-dispatch faults so the
        // game keeps running and the pattern can be observed over many occurrences
        // instead of one crash. Classification is keyed on (exception kind) + (fault
        // address) + (RIP, or for the execute case the pushed return address, inside a
        // known GameAssembly region), so no unrelated fault can be eaten. When the
        // context cannot be made safe to continue, this falls through to the normal
        // path instead of looping.
        if (g_catch_freed_type.load(std::memory_order_relaxed)) {
            const int which = classify_freed_type_fault(rec, info->ContextRecord);
            if (which != 0) {
                emit_caught_fault_line(which, rec, info->ContextRecord);
                // First catch of the session also walks EVERY thread, so the
                // thread that actually corrupted the freed memory is on the
                // record now, while the corruption is fresh. Once per session:
                // the catch path can fire many times, and a full process walk
                // per occurrence is the exact spam the gate above is for.
                if (!g_catch_all_threads_dumped.exchange(true, std::memory_order_acq_rel))
                    emit_all_threads_backtrace();
                if (apply_caught_fault_continue(which, info->ContextRecord))
                    return EXCEPTION_CONTINUE_EXECUTION;
            }
        }

        // EVERY exception is captured. Nothing is discarded, so nothing is lost.
        //
        // Only codes that cannot be continued from are reported immediately, and
        // only so routine traffic cannot drown a real fault. A C++ throw reaches
        // here too and is deliberately not reported: whether it will be caught
        // is not knowable yet. The terminate handler below is where that is
        // settled, and it prints this same ring.
        capture_and_maybe_report(rec, info->ContextRecord, sp, "vectored handler",
            immediately_fatal(rec->ExceptionCode), /*confirmed=*/false);

        // Last, and rate-limited to once a minute: is this file's report path
        // still installed? On 2026-10-03 13:26:54 an unhandled C++ exception
        // killed the game and this probe said nothing, because by then one of
        // the two single-slot handlers had been taken by the game and a vectored
        // handler -- the one door that cannot be lost -- is not consulted for it.
        // Doing it here means no game file has to change and no cooperation is
        // needed from anything: exceptions arrive on their own.
        verify_handlers_throttled("vectored handler");

        return EXCEPTION_CONTINUE_SEARCH;
    }

    // An unhandled C++ exception ends here, and this is the signal the VEH
    // cannot produce. std::terminate is called after the stack unwind has failed
    // to find a handler, so by the time this runs the answer is known: nobody
    // caught it.
    //
    // MEASURED 2026-10-03, and it inverts the reading of this file. For an
    // uncaught C++ throw the UNHANDLED EXCEPTION FILTER fires FIRST and this
    // handler fires SECOND -- and terminate is reached at all only because we
    // CHAIN to the filter that was installed before us. The CRT puts one there
    // by default; on_unhandled() hands the exception to it, it declines, and only
    // then does the runtime get round to terminate.
    //
    // So do not read this handler as a second, independent report door. Take the
    // chain away -- replace g_prev_uef's handler instead of calling it -- and
    // this function is never reached at all: the process dies at the filter with
    // the original code (0xE06D7363) and nothing here runs. That was verified by
    // breaking the chain on purpose; the three `uncaught` cases fail as well as
    // the new chained case, which is how the coupling was found.
    //
    // The practical consequence for the game: if Battlestate's reporter does not
    // return EXCEPTION_CONTINUE_SEARCH, we will not see a terminate for that
    // crash -- we will have already reported it from the filter, one step
    // earlier, which is the reason on_unhandled() is the load-bearing half of
    // this file and not this one.
    inline void on_terminate() {
        // Second arrival: a handler is chained back to this one, which is the
        // only way to get here twice. The first arrival already reported, so the
        // report is not repeated and the process is simply ended -- running the
        // chain again would let two terminate handlers chase each other.
        if (g_in_terminate.exchange(true, std::memory_order_acq_rel)) {
            std::abort();
        }
        if (!g_terminate_reported.exchange(true)) {
            const uint32_t upto = g_seq.load(std::memory_order_relaxed);
            emit("");
            emit("crash probe: ===== UNHANDLED C++ EXCEPTION (std::terminate) =====");
            emit("crash probe: an exception propagated to the top of the stack with no "
                 "handler. A vectored\n"
                 "         handler cannot tell this from a routine throw, which is why "
                 "it is reported here\n"
                 "         and not there.");
            // The REAL stack, for the same reason the AV report has one: the ring's
            // frame list is a scan of stack words, and on a terminate it is the only
            // thing that would say who threw.
            emit_real_backtrace("terminate", nullptr);
            // The most recent event is the throw that killed us.
            if (upto) {
                const Slot& slot = g_ring[(upto - 1) % kRing];
                Event e;
                if (slot.ready.load(std::memory_order_acquire) == 2
                    && snapshot_event(slot, upto - 1, e)) {
                    char site[64] = {};
                    (void)rva_of(e.site, site, sizeof(site));
                    emit("crash probe: throw site %p %s tid=%lu raised with flags 0x%08X%s",
                        reinterpret_cast<void*>(e.site), site[0] ? site : "<outside this module>",
                        e.tid, e.flags, (e.flags & EXCEPTION_NONCONTINUABLE) ? " NONCONTINUABLE" : "");
                    emit_thrown_type(e);
                    emit_frames(e, "throw chain");
                }
            }
            emit_ring(upto);
        }

        // Chain, so the process dies exactly as it would have without us. This is
        // the normal path, not a courtesy: verify_handlers() re-asserts this slot
        // when it finds the game has taken it, so the handler that used to run
        // first now runs second, behind the report above.
        if (g_prev_terminate && g_prev_terminate != on_terminate) {
            g_prev_terminate();
        }
        std::abort();
    }

    // Unhandled SEH that is not a C++ throw. Reached for a fault raised on a
    // thread whose stack the OS could not unwind, and for anything that escapes
    // without going through terminate.
    inline LONG WINAPI on_unhandled(EXCEPTION_POINTERS* info) {
        // Second arrival means something is chained back to us. Hand the exception
        // to whatever is left rather than recursing: the first arrival reported,
        // and a filter that keeps calling itself ends in a stack overflow that
        // destroys the report it was trying to write.
        if (g_in_uef.exchange(true, std::memory_order_acq_rel)) {
            return EXCEPTION_CONTINUE_SEARCH;
        }
        if (info && info->ExceptionRecord && info->ContextRecord) {
            // THE ONE LINE THAT MATTERS MOST IN THIS FILE.
            //
            // Unconditional, ungated, ahead of everything else, and deliberately
            // not sharing the latch in report_fatal(). Everything else here can
            // be suppressed, can fail, or can be spent by an earlier event; this
            // is the assertion that the process is going down, and it is the only
            // thing in the file that answers "did the log stop because the game
            // stopped logging, or because this died".
            //
            // It is here, and not only in report_fatal(), because on 2026-10-04
            // 21:24:50 the death produced NO block from this file at all: an
            // earlier handled first-chance AV had already taken the report latch,
            // so report_fatal() returned without a word and the log simply ended.
            // Reading that log, "the probe said nothing" was indistinguishable
            // from "the probe was not there".
            emit("");
            emit("crash probe: ######## PROCESS DYING ########");
            emit("crash probe: reached the UNHANDLED EXCEPTION FILTER, so nothing "
                 "caught this.\n"
                 "         Code 0x%08X at %p. Everything after this point is "
                 "best-effort.", 
                 info->ExceptionRecord->ExceptionCode,
                 info->ExceptionRecord->ExceptionAddress);
            capture_and_maybe_report(info->ExceptionRecord, info->ContextRecord,
                static_cast<uintptr_t>(info->ContextRecord->Rsp),
                "unhandled exception filter", true, /*confirmed=*/true);
        }
        else {
            // No records to report on, but the process is still going down and
            // the log must say so. An unconditional marker is the whole point.
            emit("");
            emit("crash probe: ######## PROCESS DYING ########");
            emit("crash probe: reached the UNHANDLED EXCEPTION FILTER with no "
                 "exception records supplied.");
        }

        // THE LOAD-BEARING LINE. Whoever held the slot before we were installed --
        // on 2026-10-03 that is Battlestate's own reporter -- runs AFTER our
        // report, so its crash dialog and its minidump still happen and the
        // process dies the way it would have if this file did not exist. Taking
        // the slot is not taking the reporter; it is standing in front of it.
        LONG result = EXCEPTION_CONTINUE_SEARCH;
        const bool ours = info && info->ExceptionRecord &&
            fault_in_this_module(
                reinterpret_cast<uintptr_t>(info->ExceptionRecord->ExceptionAddress));
        if (!ours && g_prev_uef && g_prev_uef != on_unhandled) {
            result = g_prev_uef(info);
        }
        g_in_uef.store(false, std::memory_order_release);
        return result;
    }

    // How much of the image is actually mapped, starting at `base`.
    //
    // The PE header is tried first, but this DLL is MANUAL-MAPPED into a
    // foreign process, so the loader never validated it and a mapper is under
    // no obligation to have copied the DOS/NT headers to the base. The first
    // version of this probe assumed they were there and silently fell back to
    // a 16 MB guess (the arming line read "size 0x1000000" when the real
    // SizeOfImage is 0x904000).
    //
    // So fall back to walking the VirtualQuery regions upward from the base
    // while they stay committed and contiguous. A mapper that preserves RVA
    // layout -- which it must, or nothing would run -- produces exactly the
    // image extent, without needing a single header to be present.
    inline uintptr_t mapped_extent(const std::byte* base) {
        const auto lo = reinterpret_cast<uintptr_t>(base);
        // Headers, if they survived the map.
        if (base[0] == static_cast<std::byte>('M') && base[1] == static_cast<std::byte>('Z')) {
            const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
            if (dos->e_magic == IMAGE_DOS_SIGNATURE && dos->e_lfanew > 0) {
                const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
                if (nt->Signature == IMAGE_NT_SIGNATURE && nt->OptionalHeader.SizeOfImage)
                    return nt->OptionalHeader.SizeOfImage;
            }
        }
        uintptr_t end = lo;
        for (int guard = 0; guard < 64; ++guard) {
            MEMORY_BASIC_INFORMATION mbi{};
            if (VirtualQuery(reinterpret_cast<const void*>(end), &mbi, sizeof(mbi)) != sizeof(mbi)) break;
            if (mbi.State != MEM_COMMIT) break;
            const uintptr_t region_end = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
            if (region_end <= end) break;          // no forward progress
            // Sanity cap BEFORE advancing: a foreign image mapped contiguously above
            // ours (e.g. GameAssembly, ~107 MB) must not be counted as part of our
            // extent. Checking after `end = region_end` let one such region inflate
            // the extent (0x66AC000) and made the probe swallow GameAssembly as "ours".
            if (region_end - lo > (16u << 20)) break;
            end = region_end;
        }
        return end - lo;
    }

    inline void open_log() {
        if (king_payload::enabled() && !king_payload::debug_log_enabled()) return;
        if (g_log != INVALID_HANDLE_VALUE) return;
        std::string dir;
        try {
            dir = module_paths::dll_directory_utf8();
        } catch (...) {
            dir.clear();
        }
        if (dir.empty()) return;
        const std::string path = dir + "\\tarkovaddons_log.txt";
        const int n = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
        if (n <= 0) return;
        std::wstring wpath(static_cast<size_t>(n), L'\0');
        if (MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, wpath.data(), n) <= 0) return;
        // FILE_APPEND_DATA rather than GENERIC_WRITE: every write goes to the
        // current end of file, so the probe's lines cannot overwrite the
        // logger's, and the two can share the file without a lock.
        g_log = CreateFileW(wpath.c_str(), FILE_APPEND_DATA,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
            FILE_ATTRIBUTE_NORMAL, nullptr);
    }

    // -----------------------------------------------------------------------
    // Is our report path still OURS?
    // -----------------------------------------------------------------------
    //
    // Why this exists: on 2026-10-03 the game died of an unhandled C++
    // exception twice -- 13:26:54 and 19:55:41, both 0xE06D7363 raised in
    // KERNELBASE.dll+0xC41CA on the main thread, both a few seconds after
    // `Local Raid Ended` / `Transfer Items: 1` -- and this probe reported
    // NOTHING, having printed a complete report for an access violation hours
    // earlier. There were two candidate causes and nothing on disk could
    // separate them, which is the whole problem:
    //
    //   (a) our handlers were displaced. SetUnhandledExceptionFilter and
    //       std::set_terminate are each ONE global slot, last writer wins -- and
    //       unlike AddVectoredExceptionHandler, which is a list and survives,
    //       there is no way back in on our own initiative. We install on our
    //       injected thread; the game then initialises for many more minutes,
    //       and IL2CPP, BsgLauncher or Battlestate's own reporter can take
    //       either slot at any point. That would explain the asymmetry exactly:
    //       the access violations reached us through the VEH (a list), the
    //       terminates did not.
    //
    //   (b) the game's own handler legitimately caught it and exited. In that
    //       case no unhandled filter is ever consulted and no displacement
    //       occurred -- the crash was simply never ours to see.
    //
    // (a) IS CONFIRMED. The warning fired within the hour of the check being
    // added, and in every session since. The terminate handler it displaced is
    // at a byte-identical address across processes (a system DLL); the unhandled
    // filter is per-session (the game's image).
    //
    // THIS FUNCTION NOW RE-ASSERTS, AND THE REASON IT USED NOT TO IS RECORDED
    // HERE BECAUSE IT WAS WRONG. It said: "re-asserting means displacing the
    // game's crash reporter -- suppressing Battlestate's dialog and its minidump
    // -- which would change how the process dies. That is the one property this
    // file must never violate."
    //
    // That reasoning assumed a swap. It is not a swap. on_unhandled() and
    // on_terminate() both call g_prev_uef / g_prev_terminate AFTER writing
    // their report, so the displaced handler is not removed, it is demoted to
    // running second. Battlestate's dialog and its minidump still happen. The
    // correct reading of the invariant is not "do not take the slot" but "do not
    // stop the process's own crash reporting from running", and chaining
    // satisfies the second without violating it.
    //
    // So there is no behaviour trade-off to gate behind a switch, and no switch:
    // the process dies the same way whether this repair happens or not, and a
    // config flag would only be a way to ship the blindness on purpose.
    //
    // Two further facts make this worth more than it looks. The reporting code
    // was never untested -- on_unhandled() has always called the same guarded
    // capture path the vectored handler uses, and tools/probe_test asserts on it.
    // It simply had never been REACHED, because the game took the door first.
    // And the class this buys is the one that produces no artefact at all:
    // measured on 2026-10-03, 3 of 3 crashes of shape 0xE06D7363 produced no
    // minidump, no probe line, and a game Player.log that stopped 3 s before the
    // process died, with its final line an unhandled NullReferenceException
    // carrying NO managed stack.
    //
    // The old read-modify-restore also had a window this does not:
    // SetUnhandledExceptionFilter has no getter, so asking meant passing nullptr,
    // which CLEARS the slot; an exception arriving on another thread between the
    // read and the write-back would have found no filter at all. Asking and
    // setting are now the same call. std::set_terminate(x) returns the previous
    // handler and had the same shape.

    // One warning per displaced slot, so a per-frame caller cannot flood the log.
    // INLINE, load-bearing as of 2026-10-04: common_hooks.cpp became a second includer of
    // this header (to call report_handler_owners at the raid boundary), and these two were
    // plain namespace-scope objects. Each TU emitted a definition and the LINK failed with
    // LNK2005 on both names. It surfaced as a link error rather than a compile error, which
    // is the good failure mode -- an ODR violation cannot pass unnoticed here.

    inline std::atomic<bool> g_warned_uef{ false };
    inline std::atomic<bool> g_warned_terminate{ false };

    // How often verify_handlers_throttled() may actually ask. Sixty seconds is
    // comfortably inside a raid and comfortably outside "every exception".
    constexpr uint64_t kVerifyIntervalMs = 60'000;

    // Returns true if both report doors were ALREADY ours, false if one had been
    // taken and has just been re-installed. Both doors work in either case, so
    // the boolean answers "did something have to be repaired", not "can this
    // file report a crash" -- the property worth asserting is the slot itself,
    // which tools/probe_test reads directly.
    // Forward declarations. verify_handlers() below resolves the taker through the
    // lock-free module table, and that table is defined further down this file -- the same
    // arrangement this file already uses for verify_handlers_throttled at :1414.
    inline bool module_owner_lockfree(void* addr, char* out, size_t out_len,
        unsigned& rva_out);

    inline bool verify_handlers(const char* context) {
        bool repaired = false;

        // RE-ASSERT, AND CHAIN. This is the whole change.
        //
        // It used to read the slot and put it straight back unchanged, on the
        // reasoning -- recorded in the note above, and WRONG -- that re-installing
        // would displace the game's crash reporter and suppress Battlestate's
        // dialog and minidump. It would not. on_unhandled() and on_terminate()
        // both call g_prev_uef / g_prev_terminate after writing their report, so
        // whoever held the slot keeps running, one call later. Taking the slot is
        // not taking the reporter; it is standing in front of it.
        //
        // SetUnhandledExceptionFilter has no getter, so asking and setting are the
        // same call: it returns the previous filter, and passing on_unhandled
        // installs ours in the same breath. There is no window in which the slot is
        // empty, which the old read-modify-restore did have.
        if (LPTOP_LEVEL_EXCEPTION_FILTER prev_uef = SetUnhandledExceptionFilter(on_unhandled);
            prev_uef != on_unhandled) {
            g_prev_uef = prev_uef;
            repaired = true;
            if (!g_warned_uef.exchange(true)) {
            // NAME THE TAKER HERE, in the VEH path. This is the line that has to work at
            // the moment of the crash rather than at a raid boundary: on 2026-10-04 the
            // REPAIRED lines arrived in the same breath as the FATAL, and a process that
            // dies there never reaches another boundary at which to be asked. The lookup is
            // CRT-free and lock-free on purpose -- see module_owner_lockfree's note.
            // ARGUMENT ORDER IS THE FORMAT ORDER. emit() is varargs, so a mismatch is
            // invisible to the compiler and fatal at runtime: the first version of these
            // two lines passed (owner, rva, context, ...) against a format reading
            // (%s)(%s)+0x%x..., so the SECOND %s was handed an `unsigned` and the CRT
            // read a string from it. Measured, twice: both crashing dumps faulted at
            // 0xA5230, and 0xA5230 is the RVA of the foreign handler -- the integer that
            // was passed where a pointer belonged. It faulted INSIDE the vectored
            // handler while reporting the original unhandled C++ exception, which is why
            // the report never appeared and the process died silently.
            char uef_owner[MAX_PATH] = {};
            unsigned uef_rva = 0;
            module_owner_lockfree(reinterpret_cast<void*>(prev_uef), uef_owner,
                sizeof uef_owner, uef_rva);
                emit("crash probe: REPAIRED (%s): the unhandled-exception filter had been "
                     "taken by %s+0x%x (0x%p, not our 0x%p). Re-installed ours in front, chained to "
                     "theirs, so an unhandled SEH exception now appears in THIS log and their "
                     "reporter still runs behind it. Their minidump is unaffected -- do not go "
                     "looking in %%LOCALAPPDATA%%\\CrashDumps expecting to stop finding dumps there.",
                    context ? context : "?", uef_owner, uef_rva, reinterpret_cast<void*>(prev_uef),
                    reinterpret_cast<void*>(on_unhandled));
            }
        } else {
            g_warned_uef.store(false);
        }

        if (std::terminate_handler prev_term = std::set_terminate(on_terminate);
            prev_term != on_terminate) {
            g_prev_terminate = prev_term;
            repaired = true;
            if (!g_warned_terminate.exchange(true)) {
            // Same reasoning as the UEF arm above.
            char term_owner[MAX_PATH] = {};
            unsigned term_rva = 0;
            module_owner_lockfree(reinterpret_cast<void*>(prev_term), term_owner,
                sizeof term_owner, term_rva);
                emit("crash probe: REPAIRED (%s): the terminate handler had been taken "
                     "(%s+0x%x = 0x%p, not our 0x%p). Re-installed ours in front and chained to theirs. "
                     "This is the 0xE06D7363 case, and on 2026-10-03 it was the silent one: two "
                     "crashes of that shape (13:26:54 and 19:55:41) produced NO minidump, NO "
                     "probe report, and a game log that stopped 3 s short of the process dying. "
                     "That is what this line exists to stop.",
                    context ? context : "?", term_owner, term_rva, reinterpret_cast<void*>(prev_term),
                    reinterpret_cast<void*>(on_terminate));
            }
        } else {
            g_warned_terminate.store(false);
        }
        return !repaired;
    }

    // The same check, rate-limited, for a caller that runs constantly.
    //
    // The vectored handler sees every exception the process raises -- thousands
    // per session -- so it is the one place that needs no cooperation from the
    // game and no edit to a game file to answer "are we still installed?". At
    // that frequency the four API calls cannot run every time, so the gate is a
    // GetTickCount64 read: cheap, no syscall on any Windows that matters, and it
    // fires roughly once a raid even on a long session.
    //
    // Called AFTER capture_and_maybe_report rather than inside it, so this stays
    // out of the capture path, and it is a no-op unless the handlers were taken.
    inline void verify_handlers_throttled(const char* context) {
        static std::atomic<uint64_t> g_last{ 0 };
        const uint64_t now = GetTickCount64();
        uint64_t last = g_last.load(std::memory_order_relaxed);
        // last == 0 means "never checked", not "checked at boot". GetTickCount64
        // counts from system start, so a process launched seconds after boot would
        // otherwise sit silent for its first full interval -- which is also what
        // made this untestable until it was fixed.
        if (last != 0 && now - last < kVerifyIntervalMs) return;
        if (!g_last.compare_exchange_strong(last, now,
                std::memory_order_relaxed, std::memory_order_relaxed))
            return;                                     // another thread is doing it
        verify_handlers(context);
    }

    // ===================================================================
    // WHO DISPLACED US -- part 1 of 2: a LOCK-FREE module table.
    // ===================================================================
    //
    // WHY THIS EXISTS, because the first version of this probe was not enough.
    // report_handler_owners() below answers the question at a raid boundary --
    // an ordinary thread, safe to call GetModuleHandleExW. But the 2026-10-04
    // crash showed the REPAIRED lines arriving in the SAME BREATH as the FATAL,
    // i.e. the slots were taken AT teardown, which is AFTER the boundary. A
    // process that dies there never reaches another boundary, so the boundary
    // line would have printed intact=yes and the TAKER WOULD NEVER BE NAMED --
    // the address from the REPAIRED line, and nothing more.
    //
    // So the attribution also has to work from the vectored handler, and THAT is
    // the whole constraint: GetModuleHandleExW takes the loader lock, and
    // deadlocking on the loader lock at teardown is the exact failure being
    // chased. So the names are resolved ONCE from a safe context into a static
    // table, and the VEH-side lookup is a linear scan over that table --
    // no API call, no lock, no allocation, nothing that can block.
    //
    // The table is a CACHE and can go stale: a module loaded after the last
    // refresh is unknown until the next refresh. That is the correct trade --
    // a stale answer that cannot deadlock beats a fresh one that can -- and every
    // unknown is printed as such rather than guessed at.
    struct module_rec {
        uintptr_t base;
        uintptr_t size;
        char name[72];
    };
    constexpr size_t kModuleTableMax = 256;
    inline module_rec g_modules[kModuleTableMax] = {};
    inline std::atomic<size_t> g_module_count{ 0 };

    // SAFE CONTEXTS ONLY. Resolves base -> name via K32EnumProcessModules, which
    // lives in kernel32 on Windows 7+, with the psapi export as the fallback.
    // Resolved dynamically rather than linked so no import library is needed.
    //
    // Our own image is deliberately NOT in this table: it is manual-mapped and
    // may be absent from the loader lists (the boot banner says so), and
    // module_owner_lockfree checks g_base/g_size before consulting the table
    // anyway -- so a displacement BY US can never be misattributed.
    inline void refresh_module_table() {
        using enum_modules_fn = BOOL(WINAPI*)(HANDLE, HMODULE*, DWORD, LPDWORD);
        enum_modules_fn enum_modules = nullptr;
        if (HMODULE k32 = GetModuleHandleW(L"kernel32.dll"))
            enum_modules = reinterpret_cast<enum_modules_fn>(
                GetProcAddress(k32, "K32EnumProcessModules"));
        if (!enum_modules) {
            if (HMODULE ps = GetModuleHandleW(L"psapi.dll"))
                enum_modules = reinterpret_cast<enum_modules_fn>(
                    GetProcAddress(ps, "EnumProcessModules"));
        }
        if (!enum_modules) return;

        HMODULE mods[kModuleTableMax] = {};
        DWORD needed = 0;
        if (!enum_modules(GetCurrentProcess(), mods, sizeof(mods), &needed)) return;

        size_t n = 0;
        const DWORD cap = needed / sizeof(HMODULE);
        const size_t limit = (cap < kModuleTableMax) ? cap : kModuleTableMax;
        for (size_t i = 0; i < limit; ++i) {
            if (!mods[i]) continue;
            // Basename only: a full path is noise in a one-line report.
            char path[MAX_PATH] = {};
            if (!GetModuleFileNameA(mods[i], path, MAX_PATH)) continue;
            const char* leaf = path;
            for (const char* q = path; *q; ++q) if (*q == '\\') leaf = q + 1;
            module_rec& r = g_modules[n];
            r.base = reinterpret_cast<uintptr_t>(mods[i]);
            const auto extent = mapped_extent(reinterpret_cast<const std::byte*>(mods[i]));
            r.size = extent ? static_cast<uintptr_t>(extent) : 0;
            std::snprintf(r.name, sizeof(r.name), "%s", leaf);
            if (++n >= kModuleTableMax) break;
        }
        // Publish AFTER filling, so a concurrent reader sees either the old count
        // or the new one against fully written records -- never a half-written one.
        g_module_count.store(n, std::memory_order_release);
    }

    // SAFE CONTEXTS ONLY (the init thread, not the VEH). refresh_module_table()
    // enumerates the LOADER's module list, and GameAssembly is the decrypted image
    // the mod maps -- it is absent from that list when the enumeration runs too
    // early (the same startup race that makes GetProcAddress fail on its handle with
    // ERROR_MOD_NOT_FOUND), so on those runs the table carries every OTHER module but
    // not GameAssembly, and game_assembly_base()/module_owner_lockfree() cannot
    // resolve a GameAssembly RVA. The mod already knows GameAssembly's base,
    // SizeOfImage and name once the decrypt completes (il2cpp_offsets::init() sets
    // module_base / module_size), so it calls this from the init thread to publish the
    // one entry the loader cannot be trusted to supply.
    //
    // Written fully and the count release-stored, exactly like refresh_module_table(),
    // so a concurrent VEH reader never sees a half-written record; the existing
    // EnumProcessModules entries stay the source for every OTHER module. An entry the
    // enumeration already caught is updated in place (matched by base), so a duplicate
    // never appears and the mod's own base/size/name are authoritative.
    inline void note_game_assembly(uintptr_t base, uintptr_t size, const char* name) {
        if (!base) return;
        const size_t n = g_module_count.load(std::memory_order_acquire);
        for (size_t i = 0; i < n; ++i) {
            if (g_modules[i].base == base) {
                g_modules[i].size = size;
                if (name) std::snprintf(g_modules[i].name, sizeof(g_modules[i].name), "%s", name);
                return;
            }
        }
        if (n >= kModuleTableMax) return;
        module_rec& r = g_modules[n];
        r.base = base;
        r.size = size;
        if (name) std::snprintf(r.name, sizeof(r.name), "%s", name);
        else r.name[0] = '\0';
        g_module_count.store(n + 1, std::memory_order_release);
    }

    // THE VEH-SAFE LOOKUP. A linear scan and pointer compares; no API call, no
    // lock, no allocation. Callable from the vectored handler.
    // *** CRT-FREE, AND THAT IS LOAD-BEARING ***
    //
    // The first version used std::snprintf to copy the name and to format the "not found"
    // text. It crashed the game within seconds of launch, and the mechanism is worth
    // writing down because it is very easy to repeat:
    //
    //   1. EFT throws C++ exceptions constantly, including during startup.
    //   2. The VEH fires and calls verify_handlers_throttled, whose FIRST call is immediate
    //      (last == 0 means "never checked", so the 60 s interval does not delay it).
    //   3. A slot reads as displaced, so this function runs -- INSIDE the vectored handler.
    //   4. std::snprintf re-entered the CRT at the exact point the process was already
    //      unhappy, faulted, and the VEH fired AGAIN from inside the first one.
    //   5. A recursive fault inside a VEH is terminal, and the probe's own report path was
    //      already mid-fault -- so it printed NOTHING AT ALL, which is the detail that made
    //      this look like a mystery rather than a bug.
    //
    // WER recorded it as ucrtbase.dll / c0000005 / +0x65655, the SAME ucrtbase site twice in
    // one report: that repetition is the recursion, not two independent faults. The user's
    // "it crashes immediately" plus "event log says ucrtbase" was the whole diagnosis.
    //
    // So: bounded copies by hand. No printf, no CRT, no allocation, nothing that can block.
    // The RVA is RETURNED to the caller and formatted by emit(), which already runs in this
    // context safely. VirtualQuery is kept -- it is a syscall with no lock -- and hand-hexed,
    // because dropping the region base would drop the diagnosis with it.
    inline void put_bounded(char* out, const size_t out_len, const char* s) {
        if (!out_len) return;
        size_t i = 0;
        if (s) while (s[i] && i + 1 < out_len) { out[i] = s[i]; ++i; }
        out[i] = '\0';
    }

    inline void put_hex_bounded(char* out, const size_t out_len, const uintptr_t v) {
        static const char kHex[] = "0123456789abcdef";
        char tmp[2 + sizeof(uintptr_t) * 2] = {};
        size_t n = 0;
        tmp[n++] = '0';
        tmp[n++] = 'x';
        for (int shift = static_cast<int>(sizeof(uintptr_t) * 8) - 4; shift >= 0; shift -= 4)
            tmp[n++] = kHex[(v >> shift) & 0xF];
        put_bounded(out, out_len, tmp);
    }

    // CRT-free exact-base name lookup in the lock-free module table. image_name()
    // (the frame/histogram emitters) falls back to this when GetModuleFileNameA
    // cannot name a base -- the GameAssembly case: the decrypted image is unlinked
    // from the loader lists, so the loader has no name for it, but
    // note_game_assembly() has published it into the table from the init thread.
    // Exact base rather than a range: the caller hands over the image base and wants
    // the name, not "which module covers this address".
    inline bool module_name_from_table(uintptr_t base, char* out, size_t cap) {
        if (!base || !out || cap < 2) return false;
        out[0] = '\0';
        const size_t n = g_module_count.load(std::memory_order_acquire);
        for (size_t i = 0; i < n; ++i) {
            if (g_modules[i].base == base) {
                put_bounded(out, cap, g_modules[i].name);
                return out[0] != '\0';
            }
        }
        return false;
    }

    // THE VEH-SAFE LOOKUP: bounded copies and a linear scan over the table. No CRT, no
    // blocking API call, no allocation. Callable from the vectored handler.
    inline bool module_owner_lockfree(void* addr, char* out, const size_t out_len,
        unsigned& rva_out) {
        rva_out = 0;
        if (!out_len) return false;
        out[0] = '\0';

        if (!addr) { put_bounded(out, out_len, "(null slot)"); return false; }
        const auto a = reinterpret_cast<uintptr_t>(addr);

        // Ours first: manual-mapped, so likely absent from the table.
        const auto self = reinterpret_cast<uintptr_t>(g_base);
        if (self && g_size && a >= self && a < self + g_size) {
            put_bounded(out, out_len, "TarkovAddons.dll (THIS module, manual map)");
            rva_out = static_cast<unsigned>(a - self);
            return true;
        }

        const size_t n = g_module_count.load(std::memory_order_acquire);
        for (size_t i = 0; i < n; ++i) {
            const module_rec& r = g_modules[i];
            if (a < r.base) continue;
            // size 0 means the extent could not be read; "to the end of the address space"
            // would be wrong, so fall back to an exact base match.
            if (r.size ? (a < r.base + r.size) : (a == r.base)) {
                put_bounded(out, out_len, r.name);
                rva_out = static_cast<unsigned>(a - r.base);
                return true;
            }
        }

        // Unknown, and reported as unknown. Hand-formatted: no printf anywhere in here.
        put_bounded(out, out_len, "(not in the module table; region base 0x");
        if (out_len > 48) {
            MEMORY_BASIC_INFORMATION mbi{};
            const uintptr_t rb = VirtualQuery(addr, &mbi, sizeof(mbi))
                ? reinterpret_cast<uintptr_t>(mbi.AllocationBase) : 0;
            char hex[2 + sizeof(uintptr_t) * 2] = {};
            put_hex_bounded(hex, sizeof hex, rb);
            char tail[8] = {};
            put_bounded(tail, sizeof tail, ")");
            size_t at = 0;
            while (at + 1 < out_len && out[at]) ++at;
            put_bounded(out + at, out_len - at, hex);
            at = 0;
            while (at + 1 < out_len && out[at]) ++at;
            put_bounded(out + at, out_len - at, tail);
        }
        return false;
    }



    // Resolve BOTH chained-to handlers and say who holds them, ONCE per call.
    //
    // `intact` is the direct answer to "is anything displacing us right now":
    // verify_handlers returns false when it had to re-assert a slot, and in that
    // case it has just refreshed g_prev_uef / g_prev_terminate to whoever DID
    // hold it -- so the owner named below is the TAKER. When intact, those two
    // still hold the chain captured at install, which is the useful baseline.
    //
    // Safe to call from any ordinary thread. NOT safe from the vectored handler,
    // for the loader-lock reason above; nothing calls it from there.
    // Reports handler ownership, but ONLY when there is something to say.
    //
    // The first version reported on every call. Its caller is the raid-boundary poll, which
    // runs every menu frame, so it produced **13,547 identical lines** and 3.06 MB of log in
    // one session -- and tools/tracy/README.md's flooding rule applies to our own diagnostics
    // exactly as it does to logger::error. It is also the same mistake the raid-boundary
    // diagnostic made at 16,964 lines, which this file's own game_state.h comment documents.
    // Unchanged ownership is not news.
    //
    // So it speaks on exactly three occasions:
    //   1. the first call, for the baseline
    //   2. whenever verify_handlers() found a slot TAKEN and had to re-assert it -- the
    //      interesting case, and rare
    //   3. whenever the owner CHANGES, so a slot moving from X to Y is visible
    //
    // (2) and (3) are both cheap: one atomic exchange and one pointer compare.
    inline void report_handler_owners(const char* context) {
        static std::atomic<bool> g_reported_once{ false };
        static void* g_last_uef = nullptr;
        static void* g_last_term = nullptr;

        const bool intact = verify_handlers(context);
        void* const uef_slot = reinterpret_cast<void*>(g_prev_uef);
        void* const term_slot = reinterpret_cast<void*>(g_prev_terminate);

        const bool first = !g_reported_once.exchange(true);
        const bool moved = (uef_slot != g_last_uef) || (term_slot != g_last_term);
        if (intact && !first && !moved) return;
        g_last_uef = uef_slot;
        g_last_term = term_slot;

        char uef[MAX_PATH] = {};
        char term[MAX_PATH] = {};
        unsigned rva_uef = 0;
        unsigned term_rva = 0;
        module_owner_lockfree(uef_slot, uef, sizeof uef, rva_uef);
        module_owner_lockfree(term_slot, term, sizeof term, term_rva);

        // "(null slot)" used to be the whole story at the boundary, which reads like a
        // failure and is not one: it means nothing held the slot before us and nothing has
        // displaced us since. Say that, so the line does not have to be re-derived.
        char uef_txt[160] = {};
        char term_txt[160] = {};
        if (uef_slot)
            snprintf(uef_txt, sizeof uef_txt, "%s+0x%x", uef, rva_uef);
        else
            snprintf(uef_txt, sizeof uef_txt, "%s", "(empty -- nothing held it before us)");
        if (term_slot)
            snprintf(term_txt, sizeof term_txt, "%s+0x%x", term, term_rva);
        else
            snprintf(term_txt, sizeof term_txt, "%s", "(empty -- nothing held it before us)");

        emit("crash probe: handler-owner (%s): intact=%s | UEF slot -> %s (0x%p) "
             "| terminate slot -> %s (0x%p) | ours are 0x%p / 0x%p",
            context ? context : "?", intact ? "yes" : "NO, a slot was TAKEN and re-asserted",
            uef_txt, uef_slot, term_txt, term_slot,
            static_cast<void*>(on_unhandled), static_cast<void*>(on_terminate));
    }

    // ===================================================================
    // FREED-TYPE CATCH MODE -- always active by default (TA_CATCH_FREED_TYPE=0 disables)
    // ===================================================================
    //
    // The game crashes with a recurring freed-type read in its own SetupFieldsLocked
    // (READ of 0xFFFFFFFFFFFFFFFF, the freed-type header 0x2001840D + {0,4,8,0xc}, or
    // a small near-null address such as 0x137 at GameAssembly+0x5D9121/0x5FD6B3), and a
    // null-vtable dispatch (EXECUTE of 0x0 from `call rax` whose return address is a
    // valid code site in a known module). This mode swallows exactly those faults, logs
    // one rich line each, and continues, so the game survives its own freed/half-built
    // class races. It is on unless TA_CATCH_FREED_TYPE=0 is set at process start.
    //
    // The signatures, and the per-case continuation:
    //   1. READ, fault in [0x2001840D, 0x2001840D+0x20), or ANY READ fault in the
    //      copy sequence [0x5FD6B3, 0x5FD6E7) (r15 itself can be arbitrary garbage,
    //      e.g. 0xC008DE4F on 2026-12-17). SetupFieldsLocked copies the 16-byte
    //      freed Il2CppType header at 0x2001840D with five dword loads -- mov
    //      eax,[r15] (0x5FD6B3 -> [rbx+0xf8]), mov eax,[r15] (0x5FD6C0 ->
    //      [rbx+0x100]), mov eax,[r15+4] (0x5FD6C9 -> [rbx+0x108]), mov
    //      eax,[r15+8] (0x5FD6D3 -> [rbx+0x10c]), mov eax,[r15+0xc] (0x5FD6DD ->
    //      [rbx+0x110]) -- which fault at 0x2001840D + {0,4,8,0xc} or at garbage.
    //      The continuation jumps to the rejoin point (0x5FD6E7) past the whole
    //      sequence and zeroes rax (the destination eax).
    //   2. READ, fault 0xFFFFFFFFFFFFFFFF, RIP GameAssembly+0x5D9148 or +0x5D9172
    //      (`mov rcx,[rax]`, 3 bytes; rax = klass->generic_class at offset 0x60, which
    //      holds the freed-type marker -1) -> treat the corrupted generic_class as NULL
    //      by jumping to the generic_class == null rejoin (0x5D923D, the `je` target at
    //      0x5D913C), which skips the recursive call into the freed node and the second
    //      deref.
    //   3. EXECUTE, fault 0x0, pushed return address ([Rsp]) a valid code site in ANY
    //      known module (null `call rax`) -> restore the pushed return address into Rip,
    //      pop it, zero rax.
    //   5. READ, ANY fault address, RIP GameAssembly+0x646CA1 or +0x6467AA
    //      (`cmp qword [rax+rcx*8-8], rdx`, 5 bytes) -> the inlined HasParentUnsafe
    //      typeHierarchy dereference. Skip the cmp, clear ZF so the following `jne`
    //      is TAKEN: copy A (jne 0x646CE1) makes HasParentUnsafe return false, and
    //      copy B (jne 0x6467BC) skips adding the freed class to its result list.
    //      RIP-pinned (NOT fault-address-pinned, unlike cases 1-4) because the fault
    //      is klass->typeHierarchy[depth-1], which is garbage (0x0 / 0x65 / 0x2 / a
    //      freed string) on a freed class -- the fault address carries no signal.
    //   6. READ, fault 0x4C, RIP GameAssembly+0x5E3D89 (`test byte ptr [rcx+0x4C], 0x10`,
    //      F6 41 4C 10, 4 bytes) -> the backend/JSON path's null-object field probe:
    //      rcx is the null object, so [rcx+0x4C] faults at 0x4C. Jump to the rejoin
    //      (0x5E3DBB) past the whole `if (field_4C & 0x10)` block AND the follow-on
    //      `call 0x5E3DD0`, whose first instruction `mov rax,[rcx+0x28]` (0x5E3DDF)
    //      re-faults at 0x28 on the same null rcx; the rejoin is the function's own
    //      `xor eax,eax` "return null" block, so the null object yields a null result.
    //   7. READ, ANY fault address, RIP GameAssembly+0x5D9121 (the SetupFields parent
    //      size_inited probe `test byte ptr [rax+0x136],1`, F6 80 36 01 00 00 01, 7
    //      bytes) -> the ONLY operand is [rax+0x136], so a fault here can only mean
    //      klass->parent (rax) is garbage. RVA-pinned ALONE (any fault address), like
    //      cases 8/9/11-17: a small stale token (0x1 -> 0x137, the former case 4), the
    //      -1 sentinel (parent = -0x137 -> fault -1), or a small non-canonical value
    //      (0x2620103 -> 0x2620239 on 2026-12-07) all fault here. Skip the 7-byte test
    //      and clear ZF so the following `jne` (0x5D9128) is TAKEN, skipping the
    //      recursive SetupFields call into the freed parent.
    //   8. READ, ANY fault address, RIP GameAssembly+0x5FD87D (`mov
    //      rcx,[rcx+rax*8]`, 48 8B 0C C1, 3 bytes) -> Class::FromTypeDefinition's
    //      types[declaringTypeIndex] read. The typeDef's declaringTypeIndex is guarded
    //      only by `cmp eax,-1`, which handles the legitimate -1, so this load can ONLY
    //      fault when the index holds garbage: the fault address is then
    //      types_base + garbage_index*8, a variable unmapped address, NOT -1. Jump to
    //      the guard's own `je` rejoin (0x5FD891), which treats the declaring type as
    //      absent (klass->declaringType stays null).
    //   9. READ, ANY fault address, RIP GameAssembly+0x5FD84E (the SAME
    //      3-byte `mov rcx,[rcx+rax*8]` shape) -> the materializer's types[parentIndex]
    //      read, one block earlier. Same garbage-index reasoning as case 8: any fault at
    //      this load is a garbage parentIndex. Jump to its guard's `je` rejoin (0x5FD867),
    //      treating the parent as absent (klass->parent stays null).
    //  10. READ, fault 0xFFFFFFFFFFFFFFFF, RIP GameAssembly+0x5D90F7 (the SetupFields
    //      ENTRY-POINT size_inited probe `test byte ptr [rcx+0x136],1`,
    //      F6 81 36 01 00 00 01, 7 bytes) -> the SAME instruction shape as case 7,
    //      but on rcx = klass ITSELF rather than rax = klass->parent. klass holds the -1
    //      sentinel (-0x137), so [klass+0x136] wraps to -1. Same continuation as
    //      case 7: skip the 7-byte test and clear ZF so the following `jne`
    //      (0x5D9375, the "already size_inited -> return early" guard) is TAKEN.
    //  11. READ, ANY fault address, RIP GameAssembly+0x5D890C (`movzx
    //      ecx,byte ptr [rax+0x135]`, 0F B6 88 35 01 00 00, 7 bytes) -> Class::Init's
    //      parent has_references merge (function entered at 0x5D88D0). rax =
    //      klass->parent (offset 0x58, loaded at 0x5D8908), so a garbage parent (a
    //      UTF-16 fragment like 0x74003A00220064 "d\":t") faults at parent+0x135, a
    //      variable unmapped address. Jump to the parent==null `je` rejoin (0x5D8950,
    //      the `je 0x5d8950` at 0x5D88FF), treating the parent as absent (the
    //      has_references merge and the parent size reads are skipped).
    //  12. READ, ANY fault address, RIP GameAssembly+0x5D899F (`mov
    //      rax,qword ptr [rcx+rax+8]`, 48 8B 44 01 08, 5 bytes) -> Class::Init's
    //      fields[] type read (same function, entered at 0x5D88D0). rax =
    //      klass->fields (offset 0x80, loaded at 0x5D8998 from [rbx+0x80]) and rcx =
    //      i*0x20 (the field index * sizeof(FieldInfo), `shl rcx,5` at 0x5D8994), so
    //      the load reads fields[i].type (FieldInfo.type @+8). A null/garbage fields
    //      pointer (klass->fields == 0) with a nonzero field_count (word [rbx+0x124])
    //      faults at fields + i*0x20 + 8 (0x8 for i=0, null fields). Jump to the
    //      field_count==0 `je` rejoin (0x5D8DC1, the `je 0x5d8dc1` at 0x5D8969),
    //      treating the class as having no fields (ALL field processing is skipped).
    //      Second site (same case): the SetupFields field-build loop load
    //      `movsxd r12,[rcx+rax]` at 0x5D8FA8 (helper entered 0x5D8EA0) -- garbage
    //      offset rcx from [r10+0x90] faults at rcx+rax; its rejoin is that
    //      function's loop-exit restore block (0x5D9095), NOT 0x5D8DC1 (different
    //      frame). 2026-12-15 pid 17908 reached the unhandled filter here.
    //      Third site + loop range (same case): the types-index load
    //      `mov r8,[rax+rcx*8]` at 0x5D9010 (pid 25492 fatal, reached when the
    //      0x5D8FA8 garbage read lands mapped) reproduces the game's
    //      index==-1 arm (r8=0, continue 0x5D9014); any other READ fault inside
    //      the loop body [0x5D8F50,0x5D9095) takes the loop-exit rejoin.
    //   19. READ, ANY fault address, RIP GameAssembly+0x667D8B (`mov
    //      edx,[rbx+8]`, 8B 53 08, 3 bytes) -> downstream null hash-entry deref
    //      in the helper entered at 0x667D60 (called from SetupFields): rbx =
    //      table[r8] is null/garbage, so [rbx+8] faults (0x8 for null). Return
    //      null via the helper's own return block (0x667DA2, rbx zeroed).
    //  13. READ, ANY fault address, RIP GameAssembly+0x5D968A (`mov
    //      rdi,qword ptr [rcx+rdx*8]`, 48 8B 3C D1, 4 bytes) -> the class-init family's
    //      types[byvalTypeIndex] read (function entered at 0x5D93F0). rdx =
    //      sign-extended byvalTypeIndex (the typeDef's TypeIndex at offset 0x08, read
    //      via `movsxd rdx,eax` at 0x5D967C), rcx = types base (loaded at 0x5D9686
    //      from [rax+0x38]). The materializer's own `cmp eax,-1` / `jne` at
    //      0x5D9672/0x5D9675 only skips the legitimate -1, so a garbage NEGATIVE index
    //      (e.g. 0xE5F33F60) sign-extends and reaches the load: the address is
    //      types_base + negative*8, a variable unmapped address. Jump to the rejoin
    //      (0x5D9693, the `mov ecx,0x7fff` after the load's `psrldq xmm1,8`) AND zero
    //      rdi to reproduce the -1 sentinel's `mov rdi,r14` (r14 == 0), so the
    //      downstream `mov [rbx+8],rdi` stores null byval_arg.

    // RVA windows within GameAssembly.dll for build 1.3.5.1.48982, taken from the
    // decrypted GameDump/135148982/GameAssembly_decrypted.dll. They pin the catch to
    // the two known regions, so a fault with a coincidentally-equal address elsewhere
    // in the process is not swallowed.
    constexpr uintptr_t kSetupFieldsRvaLo = 0x5D8000;         // SetupFieldsLocked region
    constexpr uintptr_t kSetupFieldsRvaHi = 0x5FE000;
    constexpr uintptr_t kFreedType1840D = 0x2001840Dull;
    // The freed-type header copy above spans five dword loads ([r15]..[r15+0xc]); a
    // bounded window over that header catches every one of their fault addresses.
    constexpr uintptr_t kFreedType1840DWindow = 0x20;
    // Rejoin RVA: the first instruction AFTER the last store of the copy sequence
    // (mov [rbx+0x110], eax ends at 0x5FD6E7). Build-specific, like the RVAs above.
    constexpr uintptr_t kSetupFieldsReadSeqRejoin = 0x5FD6E7;
    // First of the five header-copy dword loads: `mov eax,[r15]` at 0x5FD6B3.
    // The source pointer r15 is stale/garbage on the freed-type family, so the
    // fault address is variable (2026-12-17: r15 = 0xC008DE4F, not the 0x2001840D
    // sentinel), and the sequence is RVA-pinned [0x5FD6B3, 0x5FD6E7) in classify.
    constexpr uintptr_t kSetupFieldsReadSeqFirst = 0x5FD6B3;
    constexpr uintptr_t kFreedTypeMinusOne = 0xFFFFFFFFFFFFFFFFull;
    // The genuine -1 deref sites in SetupFields: `mov rcx, [rax]` (48 8B 08, 3 bytes),
    // where rax = klass->generic_class (offset 0x60) holds the freed-type marker -1.
    // Two copies: the first generic-class resolution (A, 0x5D9148) and the second
    // (B, 0x5D9172), separated by the recursive SetupFields call at 0x5D9169. A -1
    // generic_class means "freed, no generic instantiation", so the continuation treats
    // it as NULL by jumping to the generic_class == null rejoin -- the exact destination
    // of the `je 0x5D923D` at 0x5D913C.
    constexpr uintptr_t kSetupFieldsGenericClassDerefA = 0x5D9148;
    constexpr uintptr_t kSetupFieldsGenericClassDerefB = 0x5D9172;
    constexpr uintptr_t kSetupFieldsGenericClassNullRejoin = 0x5D923D;
    // The SetupFields ENTRY-POINT size_inited probe: `test byte ptr [rcx+0x136], 1`
    // (F6 81 36 01 00 00 01, 7 bytes) at 0x5D90F7, the first instruction of
    // SetupFields (entered at 0x5D90F0) that dereferences the class. It is the SAME
    // probe as case 7's parent test (0x5D9121, `test byte ptr [rax+0x136],1`), but
    // on rcx = klass itself rather than rax = klass->parent. The garbage klass
    // value is variable: when klass holds the -1 sentinel (0xFFFFFFFFFFFFFEC9),
    // [klass+0x136] wraps to -1 and the read faults at 0xFFFFFFFFFFFFFFFF; when it
    // holds recycled-block bytes (2026-12-14, SPT pid 15184: rcx=0x88606000259),
    // the read faults at garbage+0x136 (0x8860600038F). That crash reached the
    // unhandled filter because this case was gated on fault == -1 alone, so it is
    // now pinned on the RVA like case 7 -- the ONLY operand is [rcx+0x136], so a
    // fault at this instruction can only mean klass itself is garbage.
    constexpr uintptr_t kSetupFieldsKlassTestFault = 0x5D90F7;
    // Case 6 (backend/JSON null-object field probe): the faulting instruction
    // `test byte ptr [rcx+0x4C], 0x10` (F6 41 4C 10, 4 bytes) at 0x5E3D89, where rcx is
    // the null object so the fault address is exactly 0x4C. It sits inside the
    // [kSetupFieldsRvaLo, kSetupFieldsRvaHi) window, so it passes the region gate and is
    // then pinned to its own RVA + the exact fault address so an unrelated 0x4C read
    // elsewhere in the region is not swallowed.
    constexpr uintptr_t kBackendNullObjectReadRva = 0x5E3D89;
    constexpr uintptr_t kBackendNullObjectReadFault = 0x4C;
    // The callee's FIRST null-object read: `mov rax,[rcx+0x28]` (48 8B 41 28, 4 bytes) at
    // 0x5E3DDF, reached only through the outer function's `call 0x5E3DD0` at 0x5E3DB4. The
    // 2026-12-06 crash is this read: case 6 caught the 0x4C read at 0x5E3D89 and rejoined
    // at 0x5E3DAB, which ran the call and re-faulted at 0x28 on the same null rcx.
    constexpr uintptr_t kBackendNullObjectCalleeReadRva = 0x5E3DDF;
    constexpr uintptr_t kBackendNullObjectCalleeCallRva = 0x5E3DB4;
    // Rejoin RVA: 0x5E3DBB, the `xor eax, eax` "return null" block of the SAME outer
    // function (entered at 0x5E3D60), immediately after its `call 0x5E3DD0`. Jumping here
    // skips BOTH the whole `if (field_4C & 0x10)` block (the follow-on
    // `cmp [rcx+0x20], 0` at 0x5E3D8F would otherwise re-fault at 0x20) AND the callee
    // call that would reach 0x5E3DDF, zeroes eax, and returns null -- the game's own
    // "no result" path, which the callers' null-checks already tolerate.
    constexpr uintptr_t kBackendNullObjectReadRejoin = 0x5E3DBB;
    // Case 15 (backend/JSON stale-field callee read): `cmp byte ptr [rax+0xa], 1`
    // (80 78 0A 01, 4 bytes) at 0x5E3DF8, the callee's FIRST dereference of
    // [rcx+0x28]. rax = [rcx+0x28] (loaded at 0x5E3DDF) is a POINTER to a
    // sub-structure; on the 2026-12-06 crash the object (rcx) is NON-null but its
    // field_28 holds a small non-canonical value (0xE0000) instead of a live
    // pointer, so [rax+0xA] faults at 0xE000A. RVA-pinned ALONE (any fault address
    // at this instruction): the ONLY operand is [rax+0xA], so a fault here can only
    // mean field_28 is garbage -- a stale/corrupted pointer, not a length (the callee
    // never reads field_28 as a length; it dereferences it as a pointer only).
    constexpr uintptr_t kBackendStaleFieldCalleeReadRva = 0x5E3DF8;
    // Rejoin RVA: 0x5E3EED, the callee's epilogue entry (the target of the game's own
    // flag==1 fast path `xor eax,eax; jmp 0x5e3eed`). Landing here with rax==0 returns
    // the null (empty) result exactly as that fast path does, and skips BOTH the
    // [rax+8] count read at 0x5E3E20 AND the return-empty path's re-read of [rdi+0x28]
    // at 0x5E3EB1 / [rax+8] at 0x5E3EB5, so the stale pointer is never dereferenced
    // again. rdi/rsi/rbx are restored by the epilogue from the prologue's spill slots.
    constexpr uintptr_t kBackendStaleFieldCalleeEmptyRejoin = 0x5E3EED;
    // Case 16 (class-finalization field walk): `mov rax,[rbx+8]` (48 8B 43 08, 4
    // bytes) at 0x646F54, the FieldInfo.type read in the field-walk pass entered at
    // 0x646E70 -- a SIBLING of the HasParentUnsafe cluster (it calls SetupFieldsLocked
    // at 0x5D9380 per class and carries its OWN inlined HasParentUnsafe copy at
    // 0x64705B-0x647062), but NOT the typeHierarchy cmp itself. rbx = klass->fields
    // (offset 0x80, loaded at 0x646F1A from [rdi+0x80]); a corrupted fields pointer (a
    // UTF-16 fragment, 0x265036B0333 on the crash) makes [rbx+8] fault at fields+8.
    // rdi (NOT r8) carries klass here, unlike case 5. RVA-pinned ALONE (any fault
    // address at this instruction): the ONLY operand is [rbx+8], so a fault here can
    // only mean klass->fields is garbage -- not a length or an index.
    constexpr uintptr_t kFinalizeFieldTypeReadRva = 0x646F54;
    // Rejoin RVA: 0x64709D, the function's own "advance to next class" continuation --
    // the exact destination of the field_count==0 `je 0x64709D` at 0x646F14. It treats
    // the corrupted class as empty (its fields pointer is garbage, so every FieldInfo
    // read would re-fault) and continues the pass with the next class. No register is
    // zeroed: the loop re-initializes rbx/rbp/rdi per class, and the function's return
    // value comes from the tail-call 0x646750 at the epilogue, not from rax.
    constexpr uintptr_t kFinalizeFieldTypeReadRejoin = 0x64709D;
    // Case 19 (downstream null-entry deref): `mov edx,[rbx+8]` (8B 53 08, 3 bytes)
    // at 0x667D8B, in the hash/lookup helper entered at 0x667D60 (called from
    // SetupFields at 0x5D91F9 via 0x667E20). rbx = table[r8] loaded at 0x667D87
    // from the [arg2+8] bucket array; a null/garbage entry faults at entry+8
    // (2026-12-15 pid 6524: rbx=0, READ 0x8 -- downstream of the case-12
    // loop-exit return, whose calloc-zeroed trailing field entries pass a null
    // type pointer here). Same instruction shape as case 16. RVA-pinned ALONE
    // (any fault address): the ONLY operand is [rbx+8]. Checked BEFORE the
    // SetupFields region gate (0x667xxx sits outside it), like case 5/16.
    // Rejoin 0x667DA2 is the helper's own return block (`mov rax,rbx`; restore;
    // ret): with rbx zeroed by the continuation it returns null ("not found"),
    // exactly what the fast path returns for a missing entry.
    constexpr uintptr_t kHashEntryReadRva       = 0x667D8B;
    constexpr uintptr_t kHashEntryReturnNullRva = 0x667DA2;
    // Case 20 (SetupFields field-build metadata unpack helper, entered 0x5DFF40):
    // `mov eax,[rax+rbx]` at 0x5E0062 and its sibling metadata reads. rbx =
    // klass->typeMetadataHandle ([r14+0x68], loaded at 0x5D8F50): on a freed /
    // recycled class it holds garbage (2026-12-17 pid 2192: 0x000C000B000A0009),
    // so [rax+rbx] is a non-canonical address (READ reported as -1). The helper
    // has many call sites; this case is gated on the caller return RVA 0x5D8F68
    // (the call at 0x5D8F63 in the field-build loop entered at 0x5D8EA0), read
    // from the helper frame's saved return address at [rbp+0x58]. Any READ fault
    // in the helper body [0x5DFF76, 0x5E03DE) with that caller takes the caller's
    // loop-exit rejoin (0x5D9095), restoring the caller's frame and returning
    // the calloc base.
    constexpr uintptr_t kUnpackHelperLoRva = 0x5DFF76;     // `movzx eax,[r10]`
    constexpr uintptr_t kUnpackHelperHiRva = 0x5E03DE;     // next function
    constexpr uintptr_t kUnpackHelperCallerRetRva = 0x5D8F68;
    constexpr uintptr_t kUnpackHelperFrameRetOff = 0x58;
    constexpr uintptr_t kUnpackHelperCallerRspOff = 0x60;
    // Case 21 (HasParentUnsafe helper body, entered 0x646C40): the helper
    // dereferences the klass slot `[rcx]` (`mov rax,[rcx]; and rax,~1`) then
    // reads `[rax+0x135]` (flags) at 0x646C6A. On 2026-12-17 transit (pid 27188)
    // the slot held garbage 0x1024508278291, so rax=0x1024508278290 and the read
    // is non-canonical (reported -1). Any READ fault in the helper body before
    // the pinned typeHierarchy cmp (0x646CA1, case 5) returns false via the
    // helper's own return block 0x646CE1.
    constexpr uintptr_t kHasParentHelperBodyLoRva = 0x646C5E;
    constexpr uintptr_t kHasParentHelperBodyHiRva = 0x646CA1;
    constexpr uintptr_t kHasParentHelperReturnFalseRva = 0x646CE1;
    // Case 22 (HasParentUnsafe inlined in the 0x646750 walk loop): reads [r10]
    // (0x646780), target/entry flags (0x646790 / 0x646797) and typeHierarchy
    // (0x6467A3) before the pinned cmp (0x6467AA, case 5). Any READ fault in
    // [0x646780, 0x6467AA) takes the loop's own "not a match" join (0x6467BC):
    // skip this entry, let the iterator advance to the next one, and keep any
    // matches already collected. The loop is a skip-mode scan, so skipping a
    // corrupt entry matches the cmp's `jne 0x6467BC` arm.
    constexpr uintptr_t kHasParentWalkLoopLoRva = 0x646780;
    constexpr uintptr_t kHasParentWalkLoopHiRva = 0x6467AA;
    constexpr uintptr_t kHasParentWalkLoopSkipRva = 0x6467BC;
    // Case 23 (0x646AA0 interface/parent-walk body): direct reads of the class
    // and its fields ([rcx] 0x646AB9, [rdi+0x28] 0x646ACF, fields 0x646B2A,
    // [rdi] 0x646BE0) before the 0x646C40 helper call. Any READ fault in
    // [0x646AB9, 0x646C1A) aborts at the function's own epilogue (0x646C1A);
    // both callers ignore the return value.
    constexpr uintptr_t kHasParentWalkerBodyLoRva = 0x646AB9;
    constexpr uintptr_t kHasParentWalkerBodyHiRva = 0x646C1A;
    constexpr uintptr_t kHasParentWalkerBodyExitRva = 0x646C1A;
    // Case 17 (type-copy source read): `mov eax,[rdx]` (8B 02, 2 bytes) at 0x5DF635,
    // the compressed-Il2CppType -> full-Il2CppType copy/expand helper (function entered
    // at 0x5DF630, a leaf: `mov [rsp+8],rbx` then straight into the copy; returns rax =
    // rcx = the destination). rdx is the SOURCE Il2CppType* (2nd arg): the static
    // callers pass types[index] out of the metadata blob, but the crashing call passes a
    // HEAP type -- a generic instance's type_argv entry (read from [type-context+0x38])
    // freed when the generic class was collected -- so [rdx] faults on a freed/unmapped
    // heap pointer (2026-12-07: READ of 0x1AE5EE7F90C). RVA-pinned ALONE (any fault
    // address at this instruction): the ONLY operand is [rdx], so a fault here can only
    // mean the source type pointer is garbage -- a freed Il2CppType*, not a length or an
    // index. The instruction is the helper's FIRST body read (the type enum at offset 0),
    // BEFORE any byte of the destination is written and BEFORE `mov ebx,0xffff`
    // (0x5DF64D) clobbers rbx, so rbx (the caller's klass in the class-init family) is
    // still intact at the fault.
    constexpr uintptr_t kTypeCopySourceReadRva = 0x5DF635;
    // Rejoin RVA: 0x5DF7AD, the helper's own `ret`. The helper returns rax = r10 = rcx
    // (the destination Il2CppType*); the continuation sets rax = rcx and lands on `ret`,
    // skipping the whole 36-byte copy so the freed source is never read again. rbx needs
    // no restore (the fault precedes `mov ebx,0xffff`), and the destination (rcx) is a
    // committed stack/heap slot, so the caller's post-call reads of it are
    // bogus-but-readable -- the same philosophy as case 14's bogus-but-readable
    // byval_arg -- rather than re-faulting at [0] as a null return would.
    constexpr uintptr_t kTypeCopySourceReadRejoin = 0x5DF7AD;
    // Case 8/9 (the materializer's RAW types[] index reads in Class::FromTypeDefinition):
    // `mov rcx,[rcx+rax*8]` (48 8B 0C C1, 3 bytes) at 0x5FD84E (types[parentIndex]) and
    // 0x5FD87D (types[declaringTypeIndex]). The typeDef TypeIndex fields are guarded only
    // by `cmp ...,-1`, which handles the legitimate -1, so these loads can ONLY fault when
    // the index register holds garbage: the fault address is types_base + garbage_index*8,
    // a variable unmapped address, NOT -1. The rejoin is the guard's own `je` target, which
    // treats the index as "absent" (leaves klass->parent / klass->declaringType null).
    constexpr uintptr_t kTypeClobberParentIdxReadRva       = 0x5FD84E;
    constexpr uintptr_t kTypeClobberParentIdxReadRejoin    = 0x5FD867; // je target at 0x5FD843
    constexpr uintptr_t kTypeClobberDeclaringIdxReadRva    = 0x5FD87D;
    constexpr uintptr_t kTypeClobberDeclaringIdxReadRejoin = 0x5FD891; // je target at 0x5FD873
    // Case 11 (Class::Init's parent has_references merge): `movzx ecx,byte [rax+0x135]`
    // (0F B6 88 35 01 00 00, 7 bytes) at 0x5D890C, where rax = klass->parent (loaded at
    // 0x5D8908 from [rcx+0x58]). A garbage parent (a UTF-16 fragment) makes [rax+0x135]
    // fault at a variable unmapped address. The rejoin is the parent==null `je` target
    // (0x5D8950, the `je 0x5d8950` at 0x5D88FF), which treats the parent as absent.
    constexpr uintptr_t kClassInitParentFlagReadRva    = 0x5D890C;
    constexpr uintptr_t kClassInitParentFlagReadRejoin = 0x5D8950;
    // Case 12 (Class::Init's fields[] type read): `mov rax,[rcx+rax+8]`
    // (48 8B 44 01 08, 5 bytes) at 0x5D899F, where rax = klass->fields (loaded at
    // 0x5D8998 from [rbx+0x80]) and rcx = i*0x20 (shl rcx,5 at 0x5D8994). This reads
    // fields[i].type (FieldInfo.type @+8 in the 0x20-byte FieldInfo). A null/garbage
    // fields pointer (klass->fields == 0) with a nonzero field_count (word [rbx+0x124])
    // faults at fields + i*0x20 + 8 (0x8 for i=0). The rejoin is the field_count==0
    // `je` target (0x5D8DC1, the `je 0x5d8dc1` at 0x5D8969), which skips ALL field
    // processing (this loop and the later 0x5D8C40/0x5D8CA0/0x5D8D10 loops that also
    // dereference [rbx+0x80]).
    constexpr uintptr_t kClassInitFieldsReadRva    = 0x5D899F;
    constexpr uintptr_t kClassInitFieldsReadRejoin = 0x5D8DC1;
    // Case 12, second site (SetupFields field-build loop): `movsxd r12,[rcx+rax]`
    // (4C 63 24 01, 4 bytes) at 0x5D8FA8, in the helper entered at 0x5D8EA0 that
    // MetadataCalloc's the per-field array (field_count @ [rcx+0x124] * 0x20) and
    // fills one 0x20-byte entry per field. rcx = movsxd [r10+0x90] (a metadata
    // offset; garbage when the registration/image block was recycled), rax =
    // r11 + computed index, so the fault address is rcx+rax at a variable
    // unmapped address (2026-12-15 pid 17908: rcx=0x13B6674, rax=0x2CDCB6C1540,
    // fault 0x2CDCCA77BB4 -- the sum exactly). It folds into case 12 (same
    // garbage-fields family) but the rejoin differs: this function's own
    // loop-exit restore block at 0x5D9095, which restores every callee-saved
    // register from the stack slots saved at entry and returns the
    // MetadataCalloc base in rax (entries past the current field stay
    // calloc-zeroed). Case 12's 0x5D8DC1 rejoin is in the OTHER function
    // (entered 0x5D88D0, rbp frame, pops registers this frame never pushed) --
    // jumping there from here would corrupt the stack.
    constexpr uintptr_t kSetupFieldsFieldBuildReadRva     = 0x5D8FA8;
    constexpr uintptr_t kSetupFieldsFieldBuildLoopExitRva = 0x5D9095;
    // Case 12, third site (same helper, same loop): `mov r8,[rax+rcx*8]`
    // (4C 8B 04 C8, 4 bytes) at 0x5D9010. rax = [r9+0x38] (the types[] base),
    // rcx = movsxd eax (the tagged dword read from [rdx+4] at 0x5D8FE5). A
    // garbage index (2026-12-15 pid 25492: rcx=0xFFFFFFFFBEAE88D2, fault
    // base+index*8 wrapped to 0x7FFD21945680) faults here -- reached only
    // because the 0x5D8FA8 garbage read landed in mapped memory that run.
    // The continuation reproduces the game's own index==-1 arm: r8 = 0
    // (`xor r8d,r8d` at 0x5D9004) and fall into 0x5D9014.
    constexpr uintptr_t kSetupFieldsFieldBuildTypesReadRva    = 0x5D9010;
    constexpr uintptr_t kSetupFieldsFieldBuildTypesReadRejoin = 0x5D9014;
    // Case 12, loop-range catch: ANY other READ fault inside the field-build
    // loop body [0x5D8F50, 0x5D9095) takes the loop-exit rejoin. The loop only
    // walks (possibly recycled) metadata tables, and at every loop-body fault
    // the frame is identical to normal loop exit (entry stack slots intact,
    // rsp balanced -- faults inside the 0x5DFF40 callee have RIP outside the
    // range and do not classify). This terminates the downstream chain
    // (0x5D8FBB/0x5D8FD2/0x5D8FE5 tagged reads, 0x5D8FF4, 0x5D905B, 0x5D905F)
    // one site at a time instead of one crash per site.
    constexpr uintptr_t kFieldBuildLoopLoRva = 0x5D8F50; // loop top; hi = LoopExitRva above
    // Case 13 (class-init family's types[byvalTypeIndex] read): `mov rdi,[rcx+rdx*8]`
    // (48 8B 3C D1, 4 bytes) at 0x5D968A, where rdx = sign-extended byvalTypeIndex
    // (typeDef TypeIndex @+0x08) and rcx = types base ([registration+0x38], loaded at
    // 0x5D9686). The rejoin is 0x5D9693 (`mov ecx,0x7fff`), NOT the psrldq at 0x5D968E:
    // the load is a 4-byte instruction and the following `psrldq xmm1,8` is 5 bytes, so
    // the types_inflation_guard MidHook's inline hook relocates BOTH (0x5D968A..0x5D9692,
    // 9 bytes) to fit its 5-byte E9 jump -- which overwrites 0x5D968E with the jump's
    // rel32 high byte. Jumping to 0x5D968E therefore decodes patched garbage and faults
    // (the 2026-12-06 crash: READ of a garbage address with RIP GameAssembly+0x5D968E).
    // 0x5D9693 is the first instruction after the patch, where the valid path (through
    // the trampoline) and the -1 sentinel path (after its own psrldq) both continue.
    // The continuation must ALSO zero rdi: the -1 case does `mov rdi,r14` (r14 == 0) at
    // 0x5D9677 before jumping, so the downstream `mov [rbx+8],rdi` stores null.
    constexpr uintptr_t kClassInitByvalTypeIdxReadRva    = 0x5D968A;
    constexpr uintptr_t kClassInitByvalTypeIdxReadRejoin = 0x5D9693;
    // Case 14 (Class::FromTypeDefinition's FIRST raw types[] index read -- the
    // byvalTypeIndex load): `mov rax,[rax+rcx*8]` (48 8B 04 C8, 4 bytes) at 0x5FD640,
    // where rcx = sign-extended byvalTypeIndex (typeDef TypeIndex @+0x08, via
    // `movd eax,xmm0` @0x5FD627 + `movsxd rcx,eax` @0x5FD639) and rax = types base
    // ([registration+0x38], loaded @0x5FD63C). It is the materializer's EARLIEST raw
    // types[] read, BEFORE the parent (0x5FD84E) and declaringType (0x5FD87D) loads,
    // guarded only by `cmp eax,-1` / `jne 0x5FD639` at 0x5FD62F/0x5FD632. UNLIKE cases
    // 8/9/13 the loaded result is DEREFERENCED at the rejoin (`movups xmm0,[rax]` at
    // 0x5FD644) to copy the 16-byte Il2CppType into klass->byval_arg (0x20) /
    // klass->this_arg (0x30), so the rejoin must run with rax still equal to the types
    // BASE (a committed pointer) -- the faulting load never updated rax. The game's own
    // -1 sentinel (`mov rax,rsi` @0x5FD634 with rsi==0, then `jmp 0x5FD644` @0x5FD637)
    // zeroes rax and would make 0x5FD644 deref [0], so the continuation jumps to the
    // CONVERGENCE (0x5FD644) but leaves rax as the types base: `movups xmm0,[types base]`
    // reads types[0..1] (a committed range) and the class materializes with a
    // bogus-but-readable byval_arg instead of faulting.
    constexpr uintptr_t kTypeClobberByvalTypeIdxReadRva    = 0x5FD640;
    constexpr uintptr_t kTypeClobberByvalTypeIdxReadRejoin = 0x5FD644;
    // Case 18 (Class::FromTypeDefinition's byval_arg DEREF): `movups xmm0,[rax]`
    // (0F 10 00, 3 bytes) at 0x5FD644 -- the instruction IMMEDIATELY after the case-14
    // types[] read, which dereferences the loaded slot types[byvalTypeIndex] and copies
    // the 16-byte Il2CppType into klass->byval_arg (0x20) / klass->this_arg (0x30). It
    // is NOT a second types[] read: the disassembled bytes at 0x5FD640 are
    // `48 8B 04 C8` (the 4-byte case-14 load) followed by `0F 10 00` (this 3-byte
    // deref). It fires when the case-14 load "succeeded" on a corrupted index
    // ("Core" = 0x65726F43) because the OOB address types_base + index*8 happened to be
    // mapped, so rax holds the garbage read there and [rax] faults -- the 2026-12-07
    // crash that slipped past case 14 (pinned to 0x5FD640, not 0x5FD644). RVA-pinned
    // ALONE (any fault address at this instruction): the ONLY operand is [rax].
    //
    // The continuation SKIPS this deref (Rip += 3, to 0x5FD647): re-running it with a
    // "restored" rax re-faults forever when that value is itself non-canonical/unmapped
    // (the 2026-12-10 "Core" crash), so xmm0 keeps its pre-fault (garbage) value and the
    // following stores write that bogus-but-readable 16-byte value into klass->byval_arg
    // (0x20) / this_arg (0x30) -- the same philosophy as case 14's bogus-but-readable
    // byval_arg, whose rejoin is exactly this 0x5FD644.
    constexpr uintptr_t kTypeClobberByvalArgDerefRva = 0x5FD644;

    static_assert(kSetupFieldsReadSeqRejoin >= kSetupFieldsRvaLo
                  && kSetupFieldsReadSeqRejoin < kSetupFieldsRvaHi);
    static_assert(kSetupFieldsGenericClassDerefA >= kSetupFieldsRvaLo
                  && kSetupFieldsGenericClassDerefA < kSetupFieldsRvaHi);
    static_assert(kSetupFieldsGenericClassDerefB >= kSetupFieldsRvaLo
                  && kSetupFieldsGenericClassDerefB < kSetupFieldsRvaHi);
    static_assert(kSetupFieldsGenericClassNullRejoin >= kSetupFieldsRvaLo
                  && kSetupFieldsGenericClassNullRejoin < kSetupFieldsRvaHi);
    // The null rejoin must sit AFTER both deref sites: jumping forward to it is what
    // skips the freed-node recursion and the second generic-class deref.
    static_assert(kSetupFieldsGenericClassDerefA < kSetupFieldsGenericClassNullRejoin);
    static_assert(kSetupFieldsGenericClassDerefB < kSetupFieldsGenericClassNullRejoin);
    static_assert(kSetupFieldsKlassTestFault >= kSetupFieldsRvaLo
                  && kSetupFieldsKlassTestFault < kSetupFieldsRvaHi);
    static_assert(kBackendNullObjectReadRva >= kSetupFieldsRvaLo
                  && kBackendNullObjectReadRva < kSetupFieldsRvaHi);
    static_assert(kBackendNullObjectReadRejoin >= kSetupFieldsRvaLo
                  && kBackendNullObjectReadRejoin < kSetupFieldsRvaHi);
    // The rejoin must sit AFTER the faulting instruction AND after the `call 0x5E3DD0` it
    // skips: jumping forward to it is what skips the faulting flag read, the follow-on
    // [rcx+0x20] read, and the callee's [rcx+0x28] read (0x5E3DDF).
    static_assert(kBackendNullObjectReadRva < kBackendNullObjectReadRejoin);
    static_assert(kBackendNullObjectReadRejoin > kBackendNullObjectCalleeCallRva);
    static_assert(kBackendStaleFieldCalleeReadRva >= kSetupFieldsRvaLo
                  && kBackendStaleFieldCalleeReadRva < kSetupFieldsRvaHi);
    static_assert(kBackendStaleFieldCalleeEmptyRejoin >= kSetupFieldsRvaLo
                  && kBackendStaleFieldCalleeEmptyRejoin < kSetupFieldsRvaHi);
    // The rejoin (the epilogue) must sit AFTER the faulting instruction: jumping
    // forward to it is what skips the [rax+8] read and the [rdi+0x28] re-read.
    static_assert(kBackendStaleFieldCalleeReadRva < kBackendStaleFieldCalleeEmptyRejoin);
    // Case 16 sits OUTSIDE [kSetupFieldsRvaLo, kSetupFieldsRvaHi) (it is in the
    // 0x646xxx cluster like case 5), so it is NOT subject to the region gate. The only
    // ordering that matters is that the rejoin follows the faulting instruction: jumping
    // forward to it is what skips the whole field walk of the corrupted class.
    static_assert(kFinalizeFieldTypeReadRva < kFinalizeFieldTypeReadRejoin);
    static_assert(kTypeCopySourceReadRva >= kSetupFieldsRvaLo
                  && kTypeCopySourceReadRva < kSetupFieldsRvaHi);
    static_assert(kTypeCopySourceReadRejoin >= kSetupFieldsRvaLo
                  && kTypeCopySourceReadRejoin < kSetupFieldsRvaHi);
    static_assert(kTypeCopySourceReadRva < kTypeCopySourceReadRejoin);
    static_assert(kTypeClobberParentIdxReadRva >= kSetupFieldsRvaLo
                  && kTypeClobberParentIdxReadRva < kSetupFieldsRvaHi);
    static_assert(kTypeClobberParentIdxReadRejoin >= kSetupFieldsRvaLo
                  && kTypeClobberParentIdxReadRejoin < kSetupFieldsRvaHi);
    static_assert(kTypeClobberParentIdxReadRva < kTypeClobberParentIdxReadRejoin);
    static_assert(kTypeClobberDeclaringIdxReadRva >= kSetupFieldsRvaLo
                  && kTypeClobberDeclaringIdxReadRva < kSetupFieldsRvaHi);
    static_assert(kTypeClobberDeclaringIdxReadRejoin >= kSetupFieldsRvaLo
                  && kTypeClobberDeclaringIdxReadRejoin < kSetupFieldsRvaHi);
    static_assert(kTypeClobberDeclaringIdxReadRva < kTypeClobberDeclaringIdxReadRejoin);
    static_assert(kClassInitParentFlagReadRva >= kSetupFieldsRvaLo
                  && kClassInitParentFlagReadRva < kSetupFieldsRvaHi);
    static_assert(kClassInitParentFlagReadRejoin >= kSetupFieldsRvaLo
                  && kClassInitParentFlagReadRejoin < kSetupFieldsRvaHi);
    static_assert(kClassInitParentFlagReadRva < kClassInitParentFlagReadRejoin);
    static_assert(kClassInitFieldsReadRva >= kSetupFieldsRvaLo
                  && kClassInitFieldsReadRva < kSetupFieldsRvaHi);
    static_assert(kClassInitFieldsReadRejoin >= kSetupFieldsRvaLo
                  && kClassInitFieldsReadRejoin < kSetupFieldsRvaHi);
    static_assert(kClassInitFieldsReadRva < kClassInitFieldsReadRejoin);
    static_assert(kClassInitByvalTypeIdxReadRva >= kSetupFieldsRvaLo
                  && kClassInitByvalTypeIdxReadRva < kSetupFieldsRvaHi);
    static_assert(kClassInitByvalTypeIdxReadRejoin >= kSetupFieldsRvaLo
                  && kClassInitByvalTypeIdxReadRejoin < kSetupFieldsRvaHi);
    static_assert(kClassInitByvalTypeIdxReadRva < kClassInitByvalTypeIdxReadRejoin);
    static_assert(kTypeClobberByvalTypeIdxReadRva >= kSetupFieldsRvaLo
                  && kTypeClobberByvalTypeIdxReadRva < kSetupFieldsRvaHi);
    static_assert(kTypeClobberByvalTypeIdxReadRejoin >= kSetupFieldsRvaLo
                  && kTypeClobberByvalTypeIdxReadRejoin < kSetupFieldsRvaHi);
    static_assert(kTypeClobberByvalTypeIdxReadRva < kTypeClobberByvalTypeIdxReadRejoin);
    static_assert(kTypeClobberByvalArgDerefRva >= kSetupFieldsRvaLo
                  && kTypeClobberByvalArgDerefRva < kSetupFieldsRvaHi);
    // The deref is the instruction immediately after the case-14 types[] read
    // (`mov rax,[rax+rcx*8]` is exactly 4 bytes), so case 14's rejoin RVA (0x5FD644)
    // and this fault RVA are the same address. The two continuations differ: case 14
    // re-runs the deref there (its faulting load never updated rax, so rax still holds
    // the committed types base), while case 18 SKIPS the deref (Rip += 3) because its
    // rax is the garbage loaded slot.
    static_assert(kTypeClobberByvalArgDerefRva == kTypeClobberByvalTypeIdxReadRva + 4);

    // CRT-free bounded name compare, for the same reason module_owner_lockfree avoids
    // std::snprintf on the fault path.
    inline bool name_is(const char* a, const char* b) {
        if (!a || !b) return false;
        size_t i = 0;
        while (b[i]) { if (a[i] != b[i]) return false; ++i; }
        return a[i] == '\0';
    }

    // CRT-free: is `a` inside any module in the lock-free table (base + size)? Used on
    // the fault path where GetModuleHandleExW would take the loader lock. Same range
    // test as module_owner_lockfree: size 0 falls back to an exact base match, because
    // "to the end of the address space" would be wrong.
    inline bool address_in_known_module(uintptr_t a) {
        const size_t n = g_module_count.load(std::memory_order_acquire);
        for (size_t i = 0; i < n; ++i) {
            const module_rec& r = g_modules[i];
            if (a < r.base) continue;
            if (r.size ? (a < r.base + r.size) : (a == r.base)) return true;
        }
        return false;
    }

    // GameAssembly.dll's base, read from the lock-free module table. 0 when the table
    // does not carry it (stale or not yet enumerated); every caller treats 0 as
    // "cannot validate the region, so do NOT swallow the fault".
    inline uintptr_t game_assembly_base() {
        const size_t n = g_module_count.load(std::memory_order_acquire);
        for (size_t i = 0; i < n; ++i) {
            const module_rec& r = g_modules[i];
            if (r.base && name_is(r.name, "GameAssembly.dll")) return r.base;
        }
        return 0;
    }

    // A 16-byte xmm register as a printable "string fragment": printable bytes are
    // kept, everything else is shown as '.', so a packed type/field name is visible
    // and a non-string register is visibly non-string. CRT-free.
    inline void xmm_fragment(const M128A& x, char* out, size_t cap) {
        const unsigned char* b = reinterpret_cast<const unsigned char*>(&x);
        size_t n = 0;
        for (int i = 0; i < 16 && n + 1 < cap; ++i) {
            const unsigned char c = b[i];
            out[n++] = (c >= 0x20 && c <= 0x7E) ? static_cast<char>(c) : '.';
        }
        out[n] = '\0';
    }

    inline const char* caught_fault_label(int which) {
        switch (which) {
        case 1: return "1840D-freed-type-read";
        case 2: return "minus-one-read";
        case 3: return "null-call-rax";
        case 5: return "hasparent-unsafe-cmp";
        case 6: return "backend-null-object-read";
        case 7: return "garbage-parent-size-inited-read";
        case 8: return "garbage-index-declaring-type-read";
        case 9: return "garbage-index-parent-type-read";
        case 10: return "garbage-klass-test-read";
        case 11: return "garbage-parent-has-references-read";
        case 12: return "garbage-fields-type-read";
        case 13: return "garbage-index-byval-type-read";
        case 14: return "garbage-index-byval-type-read-fromtypedef";
        case 15: return "backend-stale-field-callee-read";
        case 16: return "finalize-fields-type-read";
        case 17: return "garbage-type-copy-source-read";
        case 18: return "garbage-byval-type-deref-fromtypedef";
        case 19: return "garbage-hash-entry-read";
        case 20: return "field-build-unpack-helper-read";
        case 21: return "hasparent-helper-klass-read";
        case 22: return "hasparent-walk-loop-read";
        case 23: return "hasparent-walker-body-read";
        default: return "?";
        }
    }

    // 0 = not one of the catchable signatures; 1/2/3/5..23 = the matching case.
    //
    // The READ arms (1/2/5/6/7/8/9/10/11/12/13/14/15/16/17/18/19) require the fault address AND the RIP to sit inside
    // the known GameAssembly region, so GameAssembly's base must resolve or the fault is
    // NOT swallowed (fail safe). The EXECUTE arm (3) requires the fault to be 0 and the
    // pushed return address to sit inside ANY known module (lock-free table scan).
    inline int classify_freed_type_fault(const EXCEPTION_RECORD* rec, const CONTEXT* ctx) {
        if (!rec || !ctx) return 0;
        if (rec->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return 0;
        if (rec->NumberParameters < 2) return 0;
        const ULONG_PTR op = rec->ExceptionInformation[0];
        const uintptr_t fault = static_cast<uintptr_t>(rec->ExceptionInformation[1]);

        if (op == 0) { // READ
            const uintptr_t ga = game_assembly_base();
            if (!ga) return 0;
            const uintptr_t rip = static_cast<uintptr_t>(ctx->Rip);
            if (rip < ga) return 0;
            const uintptr_t rva = rip - ga;
            // HasParentUnsafe inlined cmp: RIP-pinned on the two known faultable
            // dereference instructions, with ANY fault address (the fault is
            // klass->typeHierarchy[depth-1], garbage on a freed class). Checked
            // BEFORE the SetupFields region gate because 0x646xxx sits outside
            // [kSetupFieldsRvaLo, kSetupFieldsRvaHi).
            if (rva == kHasParentFaultCopyACmp || rva == kHasParentFaultCopyBCmp)
                return 5;
            // Class-finalization field walk: `mov rax,[rbx+8]` (48 8B 43 08, 4 bytes)
            // at 0x646F54. rbx = klass->fields (offset 0x80), so a corrupted fields
            // pointer faults at fields+8. RVA-pinned ALONE (any fault address at this
            // instruction): the ONLY operand is [rbx+8], so a fault here can only mean
            // klass->fields is garbage. Checked BEFORE the SetupFields region gate
            // because 0x646xxx sits outside [kSetupFieldsRvaLo, kSetupFieldsRvaHi),
            // like case 5.
            if (rva == kFinalizeFieldTypeReadRva)
                return 16;
            // Downstream null hash-entry deref: `mov edx,[rbx+8]` at 0x667D8B
            // (helper entered 0x667D60). rbx = table[r8] is null/garbage, so the
            // read faults at entry+8 (0x8 for null). RVA-pinned ALONE (any fault
            // address at this instruction), like case 16. Checked BEFORE the
            // SetupFields region gate because 0x667xxx sits outside it.
            if (rva == kHashEntryReadRva)
                return 19;
            // HasParentUnsafe helper/walker cluster (0x646xxx, outside the
            // SetupFields region gate). The exact cmp pins (case 5) are checked
            // above, so 0x646CA1 / 0x6467AA still win; these ranges cover the
            // earlier dereferences of the same stale klass pointers.
            if (rva >= kHasParentHelperBodyLoRva && rva < kHasParentHelperBodyHiRva)
                return 21;
            if (rva >= kHasParentWalkLoopLoRva && rva < kHasParentWalkLoopHiRva)
                return 22;
            if (rva >= kHasParentWalkerBodyLoRva && rva < kHasParentWalkerBodyHiRva)
                return 23;
            if (rva < kSetupFieldsRvaLo || rva >= kSetupFieldsRvaHi) return 0;
            // Case 20: the field-build loop's metadata unpack helper, gated on
            // the caller return RVA saved in the helper frame. Any other caller
            // of 0x5DFF40 has a different frame/rejoin and does not classify.
            if (rva >= kUnpackHelperLoRva && rva < kUnpackHelperHiRva) {
                const uintptr_t rbp = static_cast<uintptr_t>(ctx->Rbp);
                uintptr_t ret = 0;
                if (rbp && safe_read(reinterpret_cast<const void*>(rbp + kUnpackHelperFrameRetOff), &ret)
                    && ret == ga + kUnpackHelperCallerRetRva)
                    return 20;
                return 0;
            }
            if (fault >= kFreedType1840D && fault < kFreedType1840D + kFreedType1840DWindow)
                return 1;
            // The same five-load freed-type header copy, RVA-pinned ALONE: r15
            // is stale/garbage on this family, so the fault address is variable
            // (2026-12-17 pid 27596: r15 = 0xC008DE4F at 0x5FD6B3, which the
            // 1840D-only window missed; that fatal reached the unhandled filter).
            // The continuation skips the whole sequence to 0x5FD6E7 and zeroes rax.
            if (rva >= kSetupFieldsReadSeqFirst && rva < kSetupFieldsReadSeqRejoin)
                return 1;
            // -1 read: pinned to the two genuine generic_class deref sites. The old
            // region-wide match swallowed any -1 fault in [0x5D8000, 0x5FE000) with a
            // 7-byte-skip + clear-ZF continuation written for the 0x5D9121 `test`, which
            // would mis-continue a -1 read at the wrong instruction.
            if (fault == kFreedTypeMinusOne
                && (rva == kSetupFieldsGenericClassDerefA
                    || rva == kSetupFieldsGenericClassDerefB))
                return 2;
            // Backend/JSON null-object field probe: `test byte ptr [rcx+0x4C], 0x10`
            // (F6 41 4C 10, 4 bytes) at 0x5E3D89. rcx is the null object, so the flag
            // read faults at exactly 0x4C. Pinned to both the RVA and the exact fault
            // address so an unrelated 0x4C read in this region is never swallowed.
            if (fault == kBackendNullObjectReadFault && rva == kBackendNullObjectReadRva)
                return 6;
            // Backend/JSON stale-field callee read: `cmp byte ptr [rax+0xa], 1`
            // (80 78 0A 01, 4 bytes) at 0x5E3DF8. rax = [rcx+0x28] is a pointer to a
            // sub-structure; on the 2026-12-06 crash the object is NON-null but field_28
            // holds a small non-canonical value (0xE0000), so [rax+0xA] faults at
            // 0xE000A. RVA-pinned ALONE (any fault address): the ONLY operand is
            // [rax+0xA], so a fault at this instruction can only mean field_28 is garbage.
            if (rva == kBackendStaleFieldCalleeReadRva)
                return 15;
            // The SetupFields parent size_inited probe: `test byte [rax+0x136],1`
            // (F6 80 36 01 00 00 01, 7 bytes) at 0x5D9121, where rax = klass->parent
            // (loaded at 0x5D911D from [rcx+0x58]). The ONLY operand is [rax+0x136], so
            // a fault at this instruction can only mean klass->parent is garbage -- a
            // small stale token (0x1 -> 0x137), the -1 sentinel (parent = -0x137 ->
            // fault -1), or a small non-canonical value (0x2620103 -> 0x2620239 on
            // 2026-12-07). RVA-pinned ALONE (any fault address at the exact load
            // instruction), like cases 8/9/11-17; it subsumes the former case 4
            // (small-fault stale parent).
            if (rva == kSetupFieldsParentTestFault)
                return 7;
            // The klass test at the SetupFields ENTRY point (0x5D90F7,
            // `test byte ptr [rcx+0x136],1`) on klass ITSELF -- the same probe as
            // case 7's parent test but on rcx (klass) rather than rax (klass->parent).
            // RVA-pinned ALONE (any fault address at the exact instruction), like
            // case 7: the ONLY operand is [rcx+0x136], so a fault here can only mean
            // klass is garbage -- the -1 sentinel (fault -1), a small token, or
            // recycled-block bytes (2026-12-14: rcx=0x88606000259, fault
            // 0x8860600038F, which the former fault == -1 gate missed).
            if (rva == kSetupFieldsKlassTestFault)
                return 10;
            // Materializer RAW types[] index reads (Class::FromTypeDefinition): the
            // declaring-type load (0x5FD87D) and the parent load (0x5FD84E). Both are
            // `mov rcx,[rcx+rax*8]`; the typeDef index is guarded only by `cmp ...,-1`,
            // which handles the legitimate -1, so these loads can ONLY fault when the
            // index register holds garbage -- the fault address is then
            // types_base + garbage_index*8, a variable unmapped address, NOT -1.
            // RVA-pinned ALONE (any fault address at the exact load instruction).
            if (rva == kTypeClobberDeclaringIdxReadRva)
                return 8;
            if (rva == kTypeClobberParentIdxReadRva)
                return 9;
            // The materializer's byval_arg load: `mov rax,[rax+rcx*8]` at 0x5FD640
            // (the FIRST raw types[] read, before parent/declaringType). rcx =
            // sign-extended byvalTypeIndex (garbage; the fault address is
            // types_base + garbage_index*8). RVA-pinned ALONE, like cases 8/9.
            if (rva == kTypeClobberByvalTypeIdxReadRva)
                return 14;
            // The materializer's byval_arg DEREF: `movups xmm0,[rax]` at 0x5FD644, the
            // instruction immediately after the case-14 types[] read. rax =
            // types[byvalTypeIndex] (loaded at 0x5FD640) is garbage when the index was
            // corrupted ("Core") but the OOB read happened to be mapped, so [rax] faults.
            // RVA-pinned ALONE (any fault address at the exact deref instruction), like
            // cases 8/9/11-17.
            if (rva == kTypeClobberByvalArgDerefRva)
                return 18;
            // Class::Init parent has_references merge: `movzx ecx,[rax+0x135]` at
            // 0x5D890C, where rax = klass->parent. A garbage parent (a UTF-16 fragment)
            // faults at parent+0x135 (a variable unmapped address). RVA-pinned ALONE
            // (any fault address at the exact load instruction), like cases 8/9.
            if (rva == kClassInitParentFlagReadRva)
                return 11;
            // Class::Init fields[] type read: `mov rax,[rcx+rax+8]` at 0x5D899F, where
            // rax = klass->fields and rcx = i*0x20. A null/garbage fields pointer faults
            // at fields + i*0x20 + 8 (0x8 for i=0). RVA-pinned ALONE, like cases 8/9/11.
            // Second site, same case: the SetupFields field-build loop load
            // `movsxd r12,[rcx+rax]` at 0x5D8FA8 (helper entered 0x5D8EA0), where rcx
            // is a movsxd offset from [r10+0x90] and rax a computed base -- garbage
            // in either faults at rcx+rax (2026-12-15 pid 17908). Third site, same
            // case: the types-index load `mov r8,[rax+rcx*8]` at 0x5D9010, reached
            // when the 0x5D8FA8 garbage read lands in mapped memory (pid 25492).
            // The continuation picks the rejoin per site (see case 12 continuation).
            if (rva == kClassInitFieldsReadRva || rva == kSetupFieldsFieldBuildReadRva ||
                rva == kSetupFieldsFieldBuildTypesReadRva)
                return 12;
            // Loop-range catch (same case): any other READ fault inside the
            // field-build loop body takes the loop-exit rejoin. Exact pins above
            // keep their own rejoins; range edges are 0x5D8F50 (in) / 0x5D9095 (out).
            if (rva >= kFieldBuildLoopLoRva && rva < kSetupFieldsFieldBuildLoopExitRva)
                return 12;
            // Class-init family types[byvalTypeIndex] read: `mov rdi,[rcx+rdx*8]` at
            // 0x5D968A, where rdx = sign-extended byvalTypeIndex and rcx = types base. A
            // garbage index (a sign-extended negative like 0xE5F33F60) faults at
            // types_base + index*8, a variable unmapped address. RVA-pinned ALONE, like
            // cases 8/9/11/12.
            if (rva == kClassInitByvalTypeIdxReadRva)
                return 13;
            // Type-copy source read: `mov eax,[rdx]` (8B 02, 2 bytes) at 0x5DF635, the
            // compressed->full Il2CppType copy helper's first read (function entered at
            // 0x5DF630). rdx = the source Il2CppType* (a freed heap type on the crashing
            // call, so [rdx] faults at a freed/unmapped heap address). RVA-pinned ALONE
            // (any fault address at the exact load instruction), like cases 8/9/11-14: the
            // ONLY operand is [rdx].
            if (rva == kTypeCopySourceReadRva)
                return 17;
            return 0;
        }
        if (op == 8) { // EXECUTE
            if (fault != 0) return 0;
            uintptr_t ret = 0;
            if (!safe_read(reinterpret_cast<const void*>(ctx->Rsp), &ret)) return 0;
            // The pushed return address is the code site of the null `call rax`. It must
            // sit in a KNOWN MODULE (lock-free table scan, not GetModuleHandleExW, which
            // takes the loader lock on the fault path). This widens the old
            // DownloadHandler-only pin: a null dispatch can come from any caller.
            if (!address_in_known_module(ret)) return 0;
            return 3;
        }
        return 0;
    }

    // Correlate a caught HasParentUnsafe fault (case 5) with the class-init ledger
    // and the class-allocation table: look up r8 (the freed klass pointer) by
    // POINTER EQUALITY -- the stale class is never dereferenced -- and report one
    // of three states. The init ring is 1024 entries and can evict a class that was
    // initialized early, which is why "<not in ledger>" alone was ambiguous; the
    // separate 16384-entry allocation table (fed only by Class::FromIl2CppType)
    // resolves that. Its half_built_at_alloc flag (name null/unreadable when the
    // consumer read it) makes "half-built" a direct observation, not an inference
    // from "allocated but not in the init ring".
    inline void emit_hasparent_catch_ledger(const CONTEXT* ctx) {
        const uintptr_t klass = static_cast<uintptr_t>(ctx->R8);
        // Fault-time identity read straight from the freed class's own fields
        // (name @0x10, image @0x00, typeHierarchy @0xB0). This is the ONLY line
        // that says what the class memory now contains, as opposed to what the
        // ledger recorded at init time, so it is printed first.
        emit_klass_fault_identity(klass);
        const Il2CppClass* klassp = reinterpret_cast<const Il2CppClass*>(klass);
        const il2cpp::ClassInitLedgerEntry* e = il2cpp::class_init_ledger_lookup(klassp);
        if (e) {
            // State (a): in the init ring -> recently Class::Init'd. Print the
            // identity captured at init time (name, age, creator), as before. This
            // is the rich identity the fault-time breadcrumb cannot provide, because
            // a freed class's own name/image fields are stale.
            char name[80];
            size_t n = 0;
            for (; n + 1 < sizeof(name) && e->name[n]; ++n) name[n] = e->name[n];
            name[n] = '\0';
            const unsigned long long now = il2cpp::class_init_tick_ms();
            const unsigned long long ago = (now >= e->tick_ms) ? (now - e->tick_ms) : 0;
            const uintptr_t creator = reinterpret_cast<uintptr_t>(e->creator_rip);
            const uintptr_t ga = game_assembly_base();
            char creator_text[64];
            if (ga && creator >= ga)
                std::snprintf(creator_text, sizeof(creator_text), "GameAssembly+0x%llX",
                              static_cast<unsigned long long>(creator - ga));
            else
                std::snprintf(creator_text, sizeof(creator_text), "0x%llX",
                              static_cast<unsigned long long>(creator));
            emit("HasParentUnsafe catch: klass 0x%llX = %s (%s, init %llums ago, creator %s)",
                 static_cast<unsigned long long>(klass), name,
                 e->ours ? "ours" : "not-ours",
                 static_cast<unsigned long long>(ago), creator_text);
            return;
        }
        const il2cpp::ClassAllocLedgerEntry* ae = il2cpp::class_alloc_ledger_lookup(klassp);
        if (ae) {
            // State (b): allocated through our Class::FromIl2CppType hook, but not
            // in the init ring. Whether it is HALF-BUILT is read directly from the
            // flag stamped by the consumer at allocation time (name null/unreadable),
            // not inferred from "allocated but not in the init ring".
            if (ae->half_built_at_alloc) {
                emit("HasParentUnsafe catch: klass 0x%llX = allocated via "
                     "Class::FromIl2CppType but half-built (null name at allocation) "
                     "[generic=%s class_region=%s]",
                     static_cast<unsigned long long>(klass),
                     ae->generic ? "yes" : "no", ae->class_region);
            } else {
                emit("HasParentUnsafe catch: klass 0x%llX = allocated via "
                     "Class::FromIl2CppType but never Class::Init "
                     "[generic=%s class_region=%s]",
                     static_cast<unsigned long long>(klass),
                     ae->generic ? "yes" : "no", ae->class_region);
            }
            return;
        }
        // State (c): in neither table -> never went through our hooked
        // Class::FromIl2CppType path, so some other IL2CPP path allocated it.
        emit("HasParentUnsafe catch: klass 0x%llX = never allocated via our "
             "Class::FromIl2CppType hook (allocated by another path)",
             static_cast<unsigned long long>(klass));
    }

    // Case 5 source decode: name the caller frame and the exact Il2CppType* slot
    // that supplied the stale class (r8 = [rcx] & ~1 in HasParentUnsafe, 0x646C40).
    //
    // At 0x646CA1 the callee has done `mov [rsp+8],rbx; mov [rsp+10],rsi; push rdi;
    // sub rsp,0x20`, so from the faulting rsp: [rsp+0x28] is the return address,
    // [rsp+0x30] the caller's rbx (remaining count) and [rsp+0x38] the caller's
    // rsi (the target Il2CppType*). The two inlined callers in 135148982 iterate:
    //   0x646BE6: [r12+0x20 + i*8]   (an Il2CppType*[] array; max_length @ +0x18)
    //   0x6466E1: [rsi + i*8]        (up to 0x3f tagged interface/class entries)
    // Finding the slot whose [slot] & ~1 == r8 names the exact array/index holding
    // the stale class; the OS unwind then names the managed caller above it.
    // POD-only, fault-safe (readable_range + safe_read), crash/skip path only.
    inline void emit_hasparent_source(const CONTEXT* ctx) {
        if (!ctx) return;
        const uintptr_t stale_klass = static_cast<uintptr_t>(ctx->R8);
        const uintptr_t depth = static_cast<uintptr_t>(ctx->Rcx);
        const uintptr_t parent = static_cast<uintptr_t>(ctx->Rdx);
        const uintptr_t rsp = static_cast<uintptr_t>(ctx->Rsp);
        const uintptr_t ga = game_assembly_base();

        // HasParentUnsafe clobbers rsi (`movzx esi,[rax+0x135]` @0x646C6A), so the
        // caller's rsi (the array base in 0x6466E1 / the target type in 0x646BE6)
        // must be read from its saved home at [rsp+0x38], never from ctx->Rsi.
        uintptr_t ret = 0, caller_rbx = 0, caller_rsi = 0;
        const bool ret_ok = safe_read(reinterpret_cast<const void*>(rsp + 0x28), &ret);
        (void)safe_read(reinterpret_cast<const void*>(rsp + 0x30), &caller_rbx);
        (void)safe_read(reinterpret_cast<const void*>(rsp + 0x38), &caller_rsi);

        char ret_text[64] = {};
        const uintptr_t ret_rva = (ret_ok && ga && ret >= ga) ? (ret - ga) : 0;
        if (ret_rva)
            std::snprintf(ret_text, sizeof(ret_text), "GameAssembly+0x%llX",
                          static_cast<unsigned long long>(ret_rva));
        else
            std::snprintf(ret_text, sizeof(ret_text), "0x%llX",
                          static_cast<unsigned long long>(ret_ok ? ret : 0));

        const char* array_kind = nullptr;
        uintptr_t array_base = 0;
        uintptr_t owner_slot = 0;
        uintptr_t target_type = 0;
        uint32_t array_count = 0;
        if (ret_rva == 0x646BEB) {          // [r12+0x20 + i*8], Il2CppType*[]; rdx = rsi
            array_kind = "Il2CppType*[]";
            array_base = static_cast<uintptr_t>(ctx->R12) + 0x20;
            owner_slot = static_cast<uintptr_t>(ctx->R12);
            target_type = caller_rsi;
            uint32_t max_len = 0;
            if (safe_read32(reinterpret_cast<const void*>(ctx->R12 + 0x18), &max_len))
                array_count = (max_len < 64u) ? max_len : 64u;
        } else if (ret_rva == 0x6466E6) {   // [saved_rsi + i*8], up to 0x3f entries; rdx = rbp
            array_kind = "tagged-entries";
            array_base = caller_rsi;
            owner_slot = caller_rsi;
            target_type = static_cast<uintptr_t>(ctx->Rbp);
            array_count = 0x3fu;
        }

        char owner_name[80] = "<n/a>";
        char owner_ns[80] = "<n/a>";
        if (array_kind && owner_slot) {
            uintptr_t owner_klass = 0;
            if (safe_read(reinterpret_cast<const void*>(owner_slot), &owner_klass)
                && owner_klass)
                read_klass_identity(owner_klass & ~1ull, owner_name, sizeof(owner_name),
                                    owner_ns, sizeof(owner_ns));
        }

        uintptr_t slot = 0, slot_val = 0;
        uint32_t slot_index = 0;
        for (uint32_t i = 0; i < array_count; ++i) {
            const uintptr_t candidate = array_base + static_cast<uintptr_t>(i) * 8;
            uintptr_t v = 0;
            if (!safe_read(reinterpret_cast<const void*>(candidate), &v)) break;
            if (v && ((v & ~1ull) == stale_klass)) {
                slot = candidate;
                slot_val = v;
                slot_index = i;
                break;
            }
        }

        if (slot) {
            emit("HasParentUnsafe source: ret=%s stale=0x%llX depth=%llu parent=0x%llX "
                 "target_type=0x%llX caller_count=%llu slot=0x%llX[%u] (raw=0x%llX) "
                 "in %s (%s.%s)",
                 ret_text, static_cast<unsigned long long>(stale_klass),
                 static_cast<unsigned long long>(depth),
                 static_cast<unsigned long long>(parent),
                 static_cast<unsigned long long>(target_type),
                 static_cast<unsigned long long>(caller_rbx),
                 static_cast<unsigned long long>(slot), slot_index,
                 static_cast<unsigned long long>(slot_val), array_kind,
                 owner_ns, owner_name);
        } else {
            // Unknown caller or the slot already changed: scan 128 stack words for
            // any slot still holding the stale class pointer (tagged or untagged).
            uintptr_t stack_slot = 0, stack_val = 0;
            for (uint32_t i = 0; i < 128u; ++i) {
                const uintptr_t candidate = rsp + static_cast<uintptr_t>(i) * 8;
                uintptr_t v = 0;
                if (!safe_read(reinterpret_cast<const void*>(candidate), &v)) break;
                if (v && ((v & ~1ull) == stale_klass)) {
                    stack_slot = candidate;
                    stack_val = v;
                    break;
                }
            }
            emit("HasParentUnsafe source: ret=%s stale=0x%llX depth=%llu parent=0x%llX "
                 "target_type=0x%llX caller_count=%llu slot=%s%llX (raw=0x%llX)",
                 ret_text, static_cast<unsigned long long>(stale_klass),
                 static_cast<unsigned long long>(depth),
                 static_cast<unsigned long long>(parent),
                 static_cast<unsigned long long>(target_type),
                 static_cast<unsigned long long>(caller_rbx),
                 stack_slot ? "stack@" : "not-found@",
                 static_cast<unsigned long long>(stack_slot),
                 static_cast<unsigned long long>(stack_val));
        }
        emit_real_backtrace("case5", ctx);
    }

    // Emit the boehm-alloc ring match line for a set of victim addresses (the
    // faulting registers, one of which may be a freed Boehm-heap klass). Scans
    // il2cpp::g_boehm_alloc_ring -- recorded on EVERY MetadataCalloc by
    // il2cpp/class_init_observe.h -- for an allocation within 0x1000 of any victim
    // and emits
    //   "boehm-alloc match: victim=0x.. seen-as=alloc#<seq> size=<n> caller=GameAssembly+0x.."
    // or "boehm-alloc match: no match". This is the low-level attribution
    // complement to the create-ring (which records only GenericClass::CreateClass):
    // it records EVERY metadata allocation, so a freed Boehm-heap klass matches its
    // own allocation record with its size, sequence number and allocating caller,
    // regardless of which IL2CPP path allocated it. Runs only on the crash/skip
    // path; the values are compared, never dereferenced, so it is fault-safe
    // (emit, not logger).
    inline void emit_boehm_alloc_match(const uintptr_t* victims, size_t nvictims) {
        char line[192];
        il2cpp::boehm_alloc_ring_format_match(
            victims, nvictims, game_assembly_base(), line, sizeof(line));
        emit("crash probe: %s", line);
    }

    // ---------------------------------------------------------------------------
    // Raw-AV allocator attribution
    // ---------------------------------------------------------------------------
    //
    // The caught sites (emit_caught_fault_line) emit "boehm-alloc match" plus a
    // victim-klass identity, but a raw ACCESS_VIOLATION that reaches report_fatal
    // -- uncaught, or a first-chance fault whose RIP did not match any catch
    // signature -- never did, so a HasParentUnsafe crash on a worker thread died
    // with no answer to "was this freed klass a Boehm metadata allocation, and by
    // whom". report_fatal calls emit_av_boehm_attribution() BEFORE the all-threads
    // dump so the attribution lands next to the register/breadcrumb lines that
    // decode it. Every value is COMPARED (boehm ring) or VirtualQuery-gated then
    // __try-guarded (safe_read / read_plain_string), so it is fault-safe on the
    // report path; emit(), never logger.
    //
    // The class-region classifier is mirrored locally rather than included:
    // types_inflation_guard::classify_klass_region is the same test, but its
    // header drags in too much for this fault-path file to pull in and still
    // compile standalone under tools/harness. A static-metadata Il2CppClass lives
    // inside GameAssembly's mapped extent; an inflated generic's Il2CppClass is
    // Boehm-heap memory outside it. Stable greppable label, never null.
    inline const char* class_region_of(uintptr_t klass) {
        if (!klass) return "boehm-heap";
        const size_t n = g_module_count.load(std::memory_order_acquire);
        for (size_t i = 0; i < n; ++i) {
            const module_rec& r = g_modules[i];
            if (!r.base || !r.size) continue;
            if (!name_is(r.name, "GameAssembly.dll")) continue;
            if (klass >= r.base && klass < r.base + r.size) return "static-metadata";
        }
        return "boehm-heap";
    }

    // Read the fault-time identity of ONE register that may hold a (possibly
    // freed) Il2CppClass* and emit
    //   "boehm-alloc victim klass <reg>=0x.. name=\"..\" image=\"..\" class_region=.."
    // A freed class's fields are stale, so every read is VirtualQuery-gated
    // (readable_range) then __try-guarded (safe_read / read_plain_string), and a
    // failed read degrades to <null>/<unreadable>, never a fault. A register that
    // is not a plausible class pointer (0, a small integer/field offset, or a
    // non-canonical value) emits nothing at all.
    inline void emit_av_victim_klass_identity(const char* label, uintptr_t klass) {
        if (!label || !klass || klass < 0x10000 || klass >= 0x0000800000000000ull)
            return;
        uintptr_t name_ptr = 0;
        const bool name_slot_ok = readable_range(klass + 0x10, sizeof(uintptr_t))
            && safe_read(reinterpret_cast<const void*>(klass + 0x10), &name_ptr);
        char name[128] = {};
        if (!name_slot_ok) std::snprintf(name, sizeof(name), "<unreadable>");
        else if (!name_ptr) std::snprintf(name, sizeof(name), "<null>");
        else if (!read_plain_string(name_ptr, name, sizeof(name)))
            std::snprintf(name, sizeof(name), "<unreadable>");
        char image[128] = {};
        read_klass_image_name(klass, image, sizeof(image));
        emit("crash probe: boehm-alloc victim klass %s=0x%llX name=\"%s\" image=\"%s\" class_region=%s",
             label, static_cast<unsigned long long>(klass), name, image,
             class_region_of(klass));
    }

    // The raw-AV allocator attribution: one "boehm-alloc match" line over the
    // faulting registers, then the victim-klass identity for the registers that
    // can hold the Il2CppClass* on the freed-type family. rcx is `this`/the class
    // per x64 convention (and the SetupFields case-7 class register); r8 is the
    // measured HasParentUnsafe inlined-copy class register; rbx is the class
    // register for the class-init family (cases 17/18); rdi is the
    // class-finalization register (case 16). The match scans ALL twelve integer
    // registers, so it attributes whichever register actually held the freed
    // klass, not just the guessed one. ACCESS_VIOLATION only, on the fatal
    // report path; no hot-path cost.
    inline void emit_av_boehm_attribution(const EXCEPTION_RECORD* rec, const CONTEXT* ctx) {
        if (!rec || !ctx) return;
        if (rec->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return;
        const uintptr_t victims[] = {
            static_cast<uintptr_t>(ctx->Rax), static_cast<uintptr_t>(ctx->Rbx),
            static_cast<uintptr_t>(ctx->Rcx), static_cast<uintptr_t>(ctx->Rdx),
            static_cast<uintptr_t>(ctx->Rsi), static_cast<uintptr_t>(ctx->Rdi),
            static_cast<uintptr_t>(ctx->R8),  static_cast<uintptr_t>(ctx->R9),
            static_cast<uintptr_t>(ctx->R12), static_cast<uintptr_t>(ctx->R13),
            static_cast<uintptr_t>(ctx->R14), static_cast<uintptr_t>(ctx->R15),
        };
        emit_boehm_alloc_match(victims, 12);
        emit_av_victim_klass_identity("rcx", static_cast<uintptr_t>(ctx->Rcx));
        emit_av_victim_klass_identity("rbx", static_cast<uintptr_t>(ctx->Rbx));
        emit_av_victim_klass_identity("r8",  static_cast<uintptr_t>(ctx->R8));
        emit_av_victim_klass_identity("rdi", static_cast<uintptr_t>(ctx->Rdi));
    }

    // One rich line per caught fault: case + fault address + RIP/RVA + the key
    // registers (rcx/rbx/rsi/rdi/r9) + the xmm string fragments. Writes through
    // emit(), the same fault-safe path report_fatal() uses.
    inline void emit_caught_fault_line(int which, const EXCEPTION_RECORD* rec, const CONTEXT* ctx) {
        const uintptr_t fault = (rec->NumberParameters >= 2)
            ? static_cast<uintptr_t>(rec->ExceptionInformation[1]) : 0;
        const uintptr_t rip = static_cast<uintptr_t>(ctx->Rip);
        const uintptr_t ga = game_assembly_base();

        char site[64] = {};
        if (which == 3) {
            uintptr_t ret = 0;
            (void)safe_read(reinterpret_cast<const void*>(ctx->Rsp), &ret);
            char owner[MAX_PATH] = {};
            unsigned rv = 0;
            const bool known = module_owner_lockfree(reinterpret_cast<void*>(ret),
                owner, sizeof(owner), rv);
            if (known)
                std::snprintf(site, sizeof(site), "rip=0x0 ret=%s+0x%X", owner, rv);
            else
                std::snprintf(site, sizeof(site), "rip=0x0 ret=0x%llX",
                              static_cast<unsigned long long>(ret));
        } else if (ga && rip >= ga) {
            std::snprintf(site, sizeof(site), "rip=GameAssembly+0x%llX",
                          static_cast<unsigned long long>(rip - ga));
        } else {
            std::snprintf(site, sizeof(site), "rip=0x%llX",
                          static_cast<unsigned long long>(rip));
        }

        char x0[17] = {}, x1[17] = {}, x2[17] = {}, x3[17] = {}, x4[17] = {}, x5[17] = {};
        xmm_fragment(ctx->Xmm0, x0, sizeof(x0));
        xmm_fragment(ctx->Xmm1, x1, sizeof(x1));
        xmm_fragment(ctx->Xmm2, x2, sizeof(x2));
        xmm_fragment(ctx->Xmm3, x3, sizeof(x3));
        xmm_fragment(ctx->Xmm4, x4, sizeof(x4));
        xmm_fragment(ctx->Xmm5, x5, sizeof(x5));

        emit("crash probe: CATCH freed-type fault case=%d (%s) fault=0x%llX %s "
             "rcx=0x%llX rbx=0x%llX rsi=0x%llX rdi=0x%llX r9=0x%llX "
             "xmm0=\"%s\" xmm1=\"%s\" xmm2=\"%s\" xmm3=\"%s\" xmm4=\"%s\" xmm5=\"%s\"",
             which, caught_fault_label(which),
             static_cast<unsigned long long>(fault), site,
             static_cast<unsigned long long>(ctx->Rcx),
             static_cast<unsigned long long>(ctx->Rbx),
             static_cast<unsigned long long>(ctx->Rsi),
             static_cast<unsigned long long>(ctx->Rdi),
             static_cast<unsigned long long>(ctx->R9),
             x0, x1, x2, x3, x4, x5);

        // Freed-slot match, for the freed-type fault cases (1/3/5/6/7 + the
        // 0x646xxx / 0x5E0xxx additions 20/21/22/23).
        // The faulting registers name the freed object/class slot, so intersect
        // them with the action ring's recorded obj/klass addresses to answer
        // "did we touch the object that got freed, or did the game free it
        // independently?". One line, before the case-specific identity dumps.
        if (which == 1 || which == 3 || which == 5 || which == 6 || which == 7 ||
            which == 20 || which == 21 || which == 22 || which == 23) {
            const uintptr_t victims[] = {
                static_cast<uintptr_t>(ctx->Rax), static_cast<uintptr_t>(ctx->Rbx),
                static_cast<uintptr_t>(ctx->Rcx), static_cast<uintptr_t>(ctx->Rdx),
                static_cast<uintptr_t>(ctx->Rsi), static_cast<uintptr_t>(ctx->Rdi),
                static_cast<uintptr_t>(ctx->R8),  static_cast<uintptr_t>(ctx->R9),
                static_cast<uintptr_t>(ctx->R12), static_cast<uintptr_t>(ctx->R13),
                static_cast<uintptr_t>(ctx->R14), static_cast<uintptr_t>(ctx->R15),
            };
            emit_action_ring_match(victims, 12);
            emit_create_class_ring_match(victims, 12);
            emit_boehm_alloc_match(victims, 12);
        }

        // HasParentUnsafe (case 5) also correlates r8 against the class-init ledger:
        // the fault-time breadcrumb can name nothing (the class is already freed), so
        // this second line is the only one that says WHAT the freed class was, when
        // it was initialized, and by whom.
        if (which == 5) {
            emit_hasparent_catch_ledger(ctx);
            emit_hex_dump("klass", static_cast<uintptr_t>(ctx->R8), 128);
            emit_hasparent_source(ctx);
        }

        // Backend/JSON stale-field callee read (case 15): print the live object
        // (rcx), the corrupted field_28 pointer, and the object's managed class
        // name via [rcx] -> name. rcx is NON-null on this case (unlike case 6),
        // so the class name usually resolves and is what distinguishes a game
        // object from one of ours.
        if (which == 15) {
            emit_object_fault_identity(static_cast<uintptr_t>(ctx->Rcx));
            emit_object_fault_dump(static_cast<uintptr_t>(ctx->Rcx));
        }

        // null-call (case 3): name the object being invoked through null. rcx is
        // `this` (a live UnityEngine.Object -- UnityWebRequest/Encoding on the
        // observed crashes); [rcx] is its Il2CppClass*, whose name names the managed
        // type being called. field_28 in the emit is this object's slot, not a
        // corruption, so it is extra context rather than the case-15 signal.
        if (which == 3) {
            emit_object_fault_identity(static_cast<uintptr_t>(ctx->Rcx));
            emit_object_fault_dump(static_cast<uintptr_t>(ctx->Rcx));
        }

        // SetupFields parent size_inited probe (case 7): print the half-initialized
        // class's fault-time identity straight from rcx. rcx = klass (the class whose
        // parent slot holds the garbage pointer) and it is a live heap pointer, so the
        // name/image/typeHierarchy usually resolve. rax (the garbage parent) is NOT read
        // here -- it is non-canonical, so any dereference of it would fault.
        if (which == 7) {
            emit_klass_fault_identity(static_cast<uintptr_t>(ctx->Rcx));
            emit_hex_dump("klass", static_cast<uintptr_t>(ctx->Rcx), 128);
        }

        // Class-finalization field walk (case 16): print the class's fault-time
        // identity (name/image/typeHierarchy) straight from rdi -- the class whose
        // fields (0x80) pointer is corrupted. rdi is the class register for this case
        // (unlike case 5's r8), and it is non-null, so the identity usually resolves.
        if (which == 16) {
            emit_klass_fault_identity(static_cast<uintptr_t>(ctx->Rdi));
            emit_hex_dump("klass", static_cast<uintptr_t>(ctx->Rdi), 128);
        }

        // Type-copy source read (case 17): print the class's fault-time identity from
        // rbx. In the class-init family (0x5D93F0) rbx = the Il2CppClass being built, and
        // the fault is before the helper clobbers rbx, so rbx is the class register here
        // (unlike case 5's r8 and case 16's rdi). For the non-class callers rbx may not be
        // a class; emit_klass_fault_identity degrades to "<unreadable>"/"<null>" rather
        // than faulting.
        if (which == 17) {
            emit_klass_fault_identity(static_cast<uintptr_t>(ctx->Rbx));
            emit_hex_dump("klass", static_cast<uintptr_t>(ctx->Rbx), 128);
        }

        // SetupFields field-build unpack helper (case 20): the caller's klass
        // is saved in the helper frame at rbp+0x20 (r14 at entry), because the
        // helper itself clobbers r14 while unpacking. Name it when readable.
        if (which == 20) {
            uintptr_t klass = 0;
            const uintptr_t rbp = static_cast<uintptr_t>(ctx->Rbp);
            if (rbp && safe_read(reinterpret_cast<const void*>(rbp + 0x20), &klass) && klass) {
                emit_klass_fault_identity(klass);
                emit_hex_dump("klass", klass, 128);
            }
        }

        // Materializer byval_arg deref (case 18): print the class's fault-time identity
        // from rbx -- the klass being materialized (`mov rbx,rax` @0x5FD594), still live
        // at 0x5FD644. rbx is the class register here, like case 17; if it is not a class
        // pointer, emit_klass_fault_identity degrades to "<unreadable>"/"<null>".
        if (which == 18) {
            emit_klass_fault_identity(static_cast<uintptr_t>(ctx->Rbx));
            emit_hex_dump("klass", static_cast<uintptr_t>(ctx->Rbx), 128);
        }

        // Every caught fault also shows the action ring: the recent WRITES /
        // object collect+use actions are the "was it (indirectly) us" answer, and
        // the CATCH path is where a corrupting writer is caught while the process
        // keeps running -- the ring is the only trace of what ran just before.
        emit_action_ring();
    }

    // Move the faulting context past the fault so execution does not re-fault on the
    // same instruction. Returns true when the context was made safe to continue;
    // false when it could not be (the handler then falls through to the normal path).
    inline bool apply_caught_fault_continue(int which, CONTEXT* ctx) {
        switch (which) {
        case 20: {
            // SetupFields field-build metadata unpack helper (entered 0x5DFF40),
            // called from the loop at 0x5D8F63 (return address 0x5D8F68). The
            // helper's frame is intact at the fault: rbp+0x58 holds the saved
            // return address, rbp+0x60 is the caller's rsp after `ret`, and
            // rbp+0x18..0x50 hold the pushed callee-saved registers (r15, r14,
            // r13, r12, rdi, rsi, rbx, rbp). Unwind the helper and land on the
            // caller's loop-exit restore block (0x5D9095), which reloads the
            // caller's registers from its own frame and returns the calloc base.
            // Zero klass field_count ([r14+0x124]) the same way case 12's
            // loop-exit catch does so downstream field loops skip the trailing
            // calloc-zeroed entries.
            const uintptr_t ga = game_assembly_base();
            if (!ga) return false;
            const uintptr_t rbp = static_cast<uintptr_t>(ctx->Rbp);
            if (!rbp) return false;
            uintptr_t ret = 0;
            if (!safe_read(reinterpret_cast<const void*>(rbp + kUnpackHelperFrameRetOff), &ret)
                || ret != ga + kUnpackHelperCallerRetRva)
                return false;
            uintptr_t saved[8] = {};
            for (int i = 0; i < 8; ++i) {
                if (!safe_read(reinterpret_cast<const void*>(rbp + 0x18 + static_cast<uintptr_t>(i) * 8),
                               &saved[i]))
                    return false;
            }
            ctx->R15 = saved[0];
            ctx->R14 = saved[1];
            ctx->R13 = saved[2];
            ctx->R12 = saved[3];
            ctx->Rdi = saved[4];
            ctx->Rsi = saved[5];
            ctx->Rbx = saved[6];
            ctx->Rbp = saved[7];
            if (ctx->R14) {
                const uintptr_t klass_fc = static_cast<uintptr_t>(ctx->R14) + 0x124;
                if (readable_range(klass_fc, 2))
                    (void)safe_write16(reinterpret_cast<void*>(klass_fc), 0);
            }
            ctx->Rsp = rbp + kUnpackHelperCallerRspOff;
            ctx->Rip = ga + kSetupFieldsFieldBuildLoopExitRva;
            return true;
        }
        case 21: {
            // 0x646C40 helper body: the klass slot is garbage/stale. Return
            // false through the helper's own return-false block (0x646CE1:
            // restores rbx/rsi/rdi from the frame, xor al,al, ret) with rax=0.
            const uintptr_t ga = game_assembly_base();
            if (!ga) return false;
            ctx->Rax = 0;
            ctx->Rip = ga + kHasParentHelperReturnFalseRva;
            return true;
        }
        case 22: {
            // 0x646750 walk-loop read before the inlined HasParent cmp: skip
            // this entry at the loop's own "not a match" join (0x6467BC).
            // r9/r11 (counts), rbx (the scan state) and rsp are untouched by
            // the faulting reads, so the iterator advances to the next entry;
            // the existing callbacks/flush path runs unchanged.
            const uintptr_t ga = game_assembly_base();
            if (!ga) return false;
            ctx->Rip = ga + kHasParentWalkLoopSkipRva;
            return true;
        }
        case 23: {
            // 0x646AA0 body direct class/field read: abort at the function's
            // own epilogue (0x646C1A), which restores rbx/rbp/rsi/rdi and
            // pops r15/r14/r12; both callers ignore the return value.
            const uintptr_t ga = game_assembly_base();
            if (!ga) return false;
            ctx->Rip = ga + kHasParentWalkerBodyExitRva;
            return true;
        }
        case 1: {
            // SetupFieldsLocked copies the stale Il2CppType header from r15 (the
            // known sentinel 0x2001840D, or arbitrary garbage such as 0xC008DE4F on
            // 2026-12-17) with five dword loads and stores (see the section comment): 0x5FD6B3,
            // 0x5FD6C0, 0x5FD6C9, 0x5FD6D3, 0x5FD6DD. Skipping only one load re-faults on
            // the next (0x2001840D+4). Jump past the WHOLE sequence to the rejoin point
            // 0x5FD6E7 and zero rax, so none of the five reads runs again.
            const uintptr_t ga = game_assembly_base();
            if (!ga) return false;
            ctx->Rip = ga + kSetupFieldsReadSeqRejoin;
            ctx->Rax = 0;
            return true;
        }
        case 2: {
            // 0x5D9148 / 0x5D9172: `mov rcx, [rax]` (48 8B 08, 3 bytes). rax =
            // klass->generic_class (offset 0x60) and holds the freed-type marker -1, so
            // the deref faults at 0xFFFFFFFFFFFFFFFF. A -1 generic_class means "freed,
            // no generic instantiation", so treat it as NULL: jump to the generic_class
            // == null rejoin (0x5D923D), the exact destination of the `je 0x5D923D` at
            // 0x5D913C. That skips BOTH the recursive SetupFields call at 0x5D9169 and
            // the second generic-class deref. Safe from either site: the rejoin begins
            // with `mov rcx,rdi` + a helper call, so the faulting -1 in rax/rcx is dead
            // on arrival and no register needs zeroing.
            const uintptr_t ga = game_assembly_base();
            if (!ga) return false;
            ctx->Rip = ga + kSetupFieldsGenericClassNullRejoin;
            return true;
        }
        case 5:
            // 0x646CA1 / 0x6467AA: `cmp qword ptr [rax+rcx*8-8], rdx`
            // (48 39 54 C8 F8, 5 bytes). rax is klass->typeHierarchy (stale on a freed
            // class), rcx is depth, rdx is parent. The cmp has no register destination,
            // only flags. Clear ZF so the following `jne` is TAKEN: copy A (75 39 ->
            // 0x646CE1) makes HasParentUnsafe return false, copy B (75 0B -> 0x6467BC)
            // skips adding the freed class to its result list. Same shape as case 7.
            ctx->Rip += 5;
            ctx->EFlags &= ~0x40u;   // clear ZF (RFLAGS bit 6)
            return true;
        case 6: {
            // 0x5E3D89: `test byte ptr [rcx+0x4C], 0x10` (F6 41 4C 10, 4 bytes). rcx is
            // the null object, so the flag read faults at 0x4C. This is the backend/JSON
            // path's null-object field probe (outer function entered at 0x5E3D60). Jump to
            // the rejoin (0x5E3DBB) -- the outer function's own `xor eax, eax` "return
            // null" block -- which skips BOTH the whole `if (field_4C & 0x10)` block (the
            // follow-on `cmp [rcx+0x20], 0` at 0x5E3D8F would re-fault at 0x20) AND the
            // `call 0x5E3DD0` at 0x5E3DB4, whose first instruction `mov rax,[rcx+0x28]`
            // (0x5E3DDF) is the 2026-12-06 crash that re-faults at 0x28 on the same null
            // rcx. Landing on `xor eax, eax` zeroes the result, so the caller sees a null
            // (no-result) object exactly as its own null-return path produces; rdi/rsi/rbx
            // are restored by the epilogue at 0x5E3DBD.
            const uintptr_t ga = game_assembly_base();
            if (!ga) return false;
            ctx->Rip = ga + kBackendNullObjectReadRejoin;
            return true;
        }
        case 15: {
            // 0x5E3DF8: `cmp byte ptr [rax+0xa], 1` (80 78 0A 01, 4 bytes). rax =
            // [rcx+0x28] (loaded at 0x5E3DDF) is a stale/corrupted pointer (0xE0000 on the
            // 2026-12-06 crash) used as a sub-object base, so [rax+0xA] faults at 0xE000A.
            // The object rcx is NON-null here, so this is a SEPARATE entry from case 6
            // (which only fires when rcx is null and [rcx+0x4C] faults at 0x4C). Zero rax
            // and jump to the callee's epilogue (0x5E3EED) -- the game's own flag==1 fast
            // path ends `xor eax,eax; jmp 0x5e3eed`, so this returns the null (empty)
            // result the callers' null-checks already tolerate. It skips BOTH the [rax+8]
            // count read at 0x5E3E20 AND the return-empty path's re-read of [rdi+0x28] at
            // 0x5E3EB1 / [rax+8] at 0x5E3EB5, so the stale pointer is never dereferenced
            // again; rdi/rsi/rbx are restored by the epilogue from the prologue's slots.
            const uintptr_t ga = game_assembly_base();
            if (!ga) return false;
            ctx->Rax = 0;
            ctx->Rip = ga + kBackendStaleFieldCalleeEmptyRejoin;
            return true;
        }
        case 16: {
            // 0x646F54: `mov rax,[rbx+8]` (48 8B 43 08, 4 bytes), the class-finalization
            // field walk's FieldInfo.type read (function entered at 0x646E70). rbx =
            // klass->fields (offset 0x80, loaded at 0x646F1A from [rdi+0x80]); a
            // corrupted fields pointer faults at fields+8. Jump to 0x64709D -- the
            // function's own "advance to next class" continuation, the exact destination
            // of the field_count==0 `je 0x64709D` at 0x646F14 -- which treats the
            // corrupted class as empty and continues the pass with the next class. No
            // register is zeroed: the loop re-initializes rbx/rbp/rdi per class
            // (xor ebp,ebp at 0x646EFA; mov rdi,[r12] at 0x646ED0), and the function's
            // return value comes from the tail-call 0x646750, not from rax.
            const uintptr_t ga = game_assembly_base();
            if (!ga) return false;
            ctx->Rip = ga + kFinalizeFieldTypeReadRejoin;
            return true;
        }
        case 7:
            // 0x5D9121: `test byte ptr [rax+0x136], 1` (F6 80 36 01 00 00 01, 7 bytes),
            // the SetupFields parent size_inited probe. rax = klass->parent holds garbage
            // (a small token, the -1 sentinel, or a small non-canonical value), so
            // [rax+0x136] faults. The test has no register destination, only flags: skip
            // the 7-byte test and clear ZF so the following `jne` (75 08, at 0x5D9128) is
            // TAKEN, skipping the recursive SetupFields call into the freed parent.
            ctx->Rip += 7;
            ctx->EFlags &= ~0x40u;   // clear ZF (RFLAGS bit 6)
            return true;
        case 10:
            // 0x5D90F7: `test byte ptr [rcx+0x136], 1` (F6 81 36 01 00 00 01, 7 bytes),
            // the SetupFields ENTRY-POINT size_inited probe on klass ITSELF (rcx) -- the
            // same instruction shape as case 7, but on the class rather than its
            // parent. klass holds garbage (the -0x137 sentinel wraps [rcx+0x136] to
            // -1; recycled-block bytes fault at garbage+0x136). Identical
            // continuation to case 7: skip the 7-byte test and clear ZF so the
            // following `jne 0x5D9375` (the "already size_inited -> return early" guard)
            // is TAKEN, skipping the entire SetupFields body.
            ctx->Rip += 7;
            ctx->EFlags &= ~0x40u;   // clear ZF (RFLAGS bit 6)
            return true;
        case 8: {
            // 0x5FD87D: `mov rcx,[rcx+rax*8]` (48 8B 0C C1, 3 bytes), the materializer's
            // types[declaringTypeIndex] read. rax = declaringTypeIndex (garbage; the fault
            // address is types_base + garbage_index*8, a variable unmapped address). Jump to
            // the guard's own `je` rejoin (0x5FD891) -- the exact destination of
            // `je 0x5fd891` at 0x5FD873 -- which treats the declaring type as absent and
            // skips the Class::FromIl2CppType call and the klass->declaringType store.
            // Skipping only the 3-byte load would hand the following call the stale rcx (the
            // types base), which re-faults.
            const uintptr_t ga = game_assembly_base();
            if (!ga) return false;
            ctx->Rip = ga + kTypeClobberDeclaringIdxReadRejoin;
            return true;
        }
        case 9: {
            // 0x5FD84E: `mov rcx,[rcx+rax*8]` (48 8B 0C C1, 3 bytes), the materializer's
            // types[parentIndex] read one block earlier. rax = parentIndex (garbage; the
            // fault address is types_base + garbage_index*8, a variable unmapped address).
            // Jump to its guard's `je` rejoin (0x5FD867) -- the exact destination of
            // `je 0x5fd867` at 0x5FD843 -- treating the parent as absent and skipping the
            // FromIl2CppType call and the klass->parent store.
            const uintptr_t ga = game_assembly_base();
            if (!ga) return false;
            ctx->Rip = ga + kTypeClobberParentIdxReadRejoin;
            return true;
        }
        case 11: {
            // 0x5D890C: `movzx ecx,byte ptr [rax+0x135]` (0F B6 88 35 01 00 00, 7 bytes),
            // the Class::Init parent has_references merge (function entered at 0x5D88D0).
            // rax = klass->parent (offset 0x58, loaded at 0x5D8908), so a garbage parent
            // faults at parent+0x135, a variable unmapped address. Jump to the parent==null
            // `je` rejoin (0x5D8950) -- the exact destination of `je 0x5d8950` at 0x5D88FF
            // -- which skips the has_references merge and the parent size reads and runs
            // the default-alignment path.
            const uintptr_t ga = game_assembly_base();
            if (!ga) return false;
            ctx->Rip = ga + kClassInitParentFlagReadRejoin;
            return true;
        }
        case 12: {
            // Two sites, two rejoins (selected by the faulting RIP below):
            //
            // 0x5D899F: `mov rax,[rcx+rax+8]` (48 8B 44 01 08, 5 bytes), the Class::Init
            // fields[] type read (function entered at 0x5D88D0). rax = klass->fields
            // (offset 0x80, loaded at 0x5D8998), rcx = i*0x20 (field index * sizeof
            // FieldInfo). A null/garbage fields pointer faults at fields + i*0x20 + 8.
            // Jump to the field_count==0 `je` rejoin (0x5D8DC1) -- the exact destination
            // of `je 0x5d8dc1` at 0x5D8969 -- which skips ALL field processing (the first
            // loop AND the later 0x5D8C40/0x5D8CA0/0x5D8D10 loops that also dereference
            // [rbx+0x80]), exactly as if field_count were 0. r15/r12 (the parent size/
            // alignment, set before the loop) and rbx (klass) are intact and are the only
            // registers the rejoin reads, so nothing is zeroed.
            //
            // 0x5D8FA8: `movsxd r12,[rcx+rax]` (4C 63 24 01, 4 bytes), the SetupFields
            // field-build loop load (helper entered at 0x5D8EA0; MetadataCalloc's the
            // per-field array, then fills one 0x20-byte entry per field). rcx =
            // movsxd [r10+0x90], rax = r11 + index*divisor -- a garbage offset in the
            // recycled registration block faults at rcx+rax. Jump to this function's
            // loop-exit restore block (0x5D9095): it reloads every callee-saved
            // register from the stack slots saved at entry (intact at the fault --
            // the loop body leaves rsp balanced) and returns the MetadataCalloc base
            // in rax; entries past the current field stay calloc-zeroed. Case 12's
            // 0x5D8DC1 rejoin must NOT be used here: it is in the other function
            // (0x5D88D0, rbp frame) and pops registers this frame never pushed.
            //
            // 0x5D9010: `mov r8,[rax+rcx*8]` (4C 8B 04 C8, 4 bytes), the same helper's
            // types-index load (rax = [r9+0x38] types base, rcx = movsxd garbage
            // tagged dword). Reproduces the game's index==-1 arm exactly: r8 = 0
            // (`xor r8d,r8d` at 0x5D9004) and continue at 0x5D9014.
            //
            // Any other loop-body RIP in [0x5D8F50, 0x5D9095): same loop-exit
            // rejoin as 0x5D8FA8. At every loop-body fault rsp is the loop frame
            // (calls balanced; a fault inside the 0x5DFF40 callee has RIP outside
            // the range and never reaches here), so the entry stack slots the
            // exit block restores from are intact.
            const uintptr_t ga = game_assembly_base();
            if (!ga) return false;
            const uintptr_t rva = static_cast<uintptr_t>(ctx->Rip) - ga;
            if (rva == kSetupFieldsFieldBuildTypesReadRva) {
                ctx->R8 = 0;
                ctx->Rip = ga + kSetupFieldsFieldBuildTypesReadRejoin;
            } else if (rva == kSetupFieldsFieldBuildReadRva ||
                       (rva >= kFieldBuildLoopLoRva && rva < kSetupFieldsFieldBuildLoopExitRva)) {
                // Zero the klass field_count word ([r14+0x124], r14 = klass saved
                // at helper entry) so downstream field loops see "no fields" and
                // skip the calloc-zeroed trailing entries the loop-exit return
                // leaves behind -- the entries whose null type pointer faulted
                // downstream at case 19's site (2026-12-15 pid 6524). Write is
                // VirtualQuery-gated (readable_range) then __try-isolated
                // (safe_write16); a garbage klass simply keeps its old count.
                const uintptr_t klass_fc = static_cast<uintptr_t>(ctx->R14);
                if (readable_range(klass_fc + 0x124, 2))
                    (void)safe_write16(reinterpret_cast<void*>(klass_fc + 0x124), 0);
                ctx->Rip = ga + kSetupFieldsFieldBuildLoopExitRva;
            } else {
                ctx->Rip = ga + kClassInitFieldsReadRejoin;
            }
            return true;
        }
        case 13: {
            // 0x5D968A: `mov rdi,[rcx+rdx*8]` (48 8B 3C D1, 4 bytes), the class-init
            // family's types[byvalTypeIndex] read (function entered at 0x5D93F0). rdx =
            // sign-extended byvalTypeIndex (garbage; the fault address is
            // types_base + garbage_index*8). Jump to the rejoin (0x5D9693, the first
            // instruction after the MidHook's 9-byte patch of the load + `psrldq xmm1,8`)
            // AND zero rdi: the -1 sentinel does `mov rdi,r14` (r14 == 0) at 0x5D9677
            // before its own jump, so without zeroing rdi the downstream
            // `mov [rbx+8],rdi` (0x5D976A) would store the stale metadata base instead
            // of null byval_arg.
            const uintptr_t ga = game_assembly_base();
            if (!ga) return false;
            ctx->Rdi = 0;
            ctx->Rip = ga + kClassInitByvalTypeIdxReadRejoin;
            return true;
        }
        case 14: {
            // 0x5FD640: `mov rax,[rax+rcx*8]` (48 8B 04 C8, 4 bytes), the materializer's
            // FIRST types[] read -- types[byvalTypeIndex] in Class::FromTypeDefinition
            // (function entered at 0x5FD4D0), BEFORE the parent (0x5FD84E) and
            // declaringType (0x5FD87D) loads. rcx = sign-extended byvalTypeIndex (garbage;
            // the fault address is types_base + garbage_index*8, a variable unmapped
            // address). The loaded result is DEREFERENCED at the rejoin 0x5FD644
            // (`movups xmm0,[rax]`) to copy the 16-byte Il2CppType into klass->byval_arg
            // (0x20)/this_arg (0x30), so -- UNLIKE case 13 -- rax must NOT be zeroed: the
            // faulting load never updated rax, so it still holds the types base from
            // 0x5FD63C, and jumping to 0x5FD644 reads types[0..1] (a committed range)
            // instead of re-faulting at [0].
            const uintptr_t ga = game_assembly_base();
            if (!ga) return false;
            ctx->Rip = ga + kTypeClobberByvalTypeIdxReadRejoin;
            return true;
        }
        case 18: {
            // 0x5FD644: `movups xmm0,[rax]` (0F 10 00, 3 bytes), the materializer's deref
            // of the loaded types[byvalTypeIndex] slot (the instruction immediately after
            // the case-14 load). rax = types[garbage_index] -- read at 0x5FD640 from an
            // OOB-but-mapped address -- so [rax] faults. RE-RUNNING this deref is NOT
            // safe: the previous continuation restored rax (re-read from [rdi+0x38]) and
            // jumped back to 0x5FD644, but when that restored value is itself a
            // non-canonical or unmapped pointer the SAME deref re-faults, is re-classified
            // as case 18, and spins forever at this RIP -- the catch-and-continue never
            // advances and the game locks (2026-12-10: "Core" = 0x65726F43 byvalTypeIndex,
            // fault 0x7FF8DD935880). SKIP the 3-byte deref instead and continue at
            // 0x5FD647 (`mov [rbx+0x68],rbp`): xmm0 keeps its pre-fault (garbage) value
            // and the following stores write that bogus-but-readable 16-byte value into
            // klass->byval_arg (0x20) / this_arg (0x30) -- rbx is the committed klass
            // being materialized -- the same "bogus-but-readable" philosophy as case 14.
            // No register is zeroed: rbx/rbp/rdi are all committed and the function
            // returns klass normally. Unconditional, like the case 5/7/10 skips.
            ctx->Rip += 3;
            return true;
        }
        case 17: {
            // 0x5DF635: `mov eax,[rdx]` (8B 02, 2 bytes), the compressed->full Il2CppType
            // copy helper's first read (function entered at 0x5DF630). rdx = the source
            // Il2CppType* (a freed heap type on the crashing call). Skip the whole copy and
            // return the destination: set rax = rcx (the helper returns rax = r10 = rcx =
            // dst) and jump to the helper's own `ret` (0x5DF7AD). rbx needs no restore --
            // the fault precedes `mov ebx,0xffff` (0x5DF64D), so rbx still holds the
            // caller's value -- and the destination (rcx) is a committed stack/heap slot,
            // so the caller's post-call reads are bogus-but-readable (the case-14
            // philosophy) rather than re-faulting at [0] as a null return would.
            const uintptr_t ga = game_assembly_base();
            if (!ga) return false;
            ctx->Rax = ctx->Rcx;
            ctx->Rip = ga + kTypeCopySourceReadRejoin;
            return true;
        }
        case 19: {
            // 0x667D8B: `mov edx,[rbx+8]` (8B 53 08, 3 bytes), the hash/lookup
            // helper's entry-value read (entered at 0x667D60). rbx = table[r8]
            // is null (a calloc-zeroed trailing field entry from the case-12
            // loop-exit return, pid 6524) or garbage, so [rbx+8] faults.
            // Return null via the helper's own return block (0x667DA2:
            // `mov rax,rbx`; restore; ret) with rbx zeroed -- the same "not
            // found" result the fast path returns for a missing entry, and the
            // SetupFields caller stores it as a null entry instead of dying.
            const uintptr_t ga = game_assembly_base();
            if (!ga) return false;
            ctx->Rbx = 0;
            ctx->Rip = ga + kHashEntryReturnNullRva;
            return true;
        }
        case 3: {
            // EXECUTE at 0x0 from `call rax` (rax == 0). Unwind the call: restore the
            // pushed return address into Rip, pop it off the stack, and zero rax (the
            // null dispatch's return value).
            uintptr_t ret = 0;
            if (!safe_read(reinterpret_cast<const void*>(ctx->Rsp), &ret) || !ret)
                return false;
            ctx->Rip = ret;
            ctx->Rsp += 8;
            ctx->Rax = 0;
            return true;
        }
        default:
            return false;
        }
    }

    // Read once at install: GetEnvironmentVariableA is a syscall, so it must not run
    // on the fault path.
    inline bool compute_catch_freed_type() {
        const std::string v = config_get("TA_CATCH_FREED_TYPE");
        // Always active unless explicitly disabled with TA_CATCH_FREED_TYPE=0.
        return v.empty() || v[0] != '0';
    }

    inline void install() {
        // Populate the module table here. install() runs on the init THREAD (dllmain.cpp
        // `init`), not from DllMain, so EnumProcessModules is safe -- there is no loader
        // lock held under us at this point, which is the whole reason this is not done
        // from the vectored handler.
        refresh_module_table();
        // Same reasoning, same place: the memory counters are resolved HERE rather
        // than at report time, so emit_memory_state() never takes the loader lock.
        resolve_memory_apis();
        if (g_installed.exchange(true)) return;
        g_catch_freed_type.store(compute_catch_freed_type(), std::memory_order_relaxed);
        action_ring::g_enabled_fn = debug_gate;  // opt-in gate TA_ACTION_RING=1
        action_ring::g_log_fn = &logger::debug;  // live log sink for TA_DUMP_ACTIONS=1
        HMODULE self = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&install), &self))
            return;
        g_base = reinterpret_cast<const std::byte*>(self);
        g_size = mapped_extent(g_base);
        if (!g_size) g_size = 0x1000000; // last-resort fallback

        open_log();
        AddVectoredExceptionHandler(1, handler);
        g_prev_uef = SetUnhandledExceptionFilter(on_unhandled);
        g_prev_terminate = std::set_terminate(on_terminate);

        char armed[256];
        std::snprintf(armed, sizeof(armed),
            "crash probe: armed, this module at 0x%llX mapped extent 0x%llX%s%s",
            static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(g_base)),
            static_cast<unsigned long long>(g_size),
            g_size == 0x1000000 ? " (FALLBACK -- extent undetermined)" : "",
            g_log == INVALID_HANDLE_VALUE ? " (NO LOG HANDLE -- reports will be lost)" : "");
        logger::info(armed);
        logger::info("crash probe: captures EVERY exception (lock-free ring, no I/O); "
                      "reports only on non-continuable faults, std::terminate, and the "
                      "unhandled-exception filter. A C++ throw is captured, not reported here.");
        if (g_catch_freed_type.load(std::memory_order_relaxed))
            logger::info("crash probe: freed-type CATCH mode ON (set TA_CATCH_FREED_TYPE=0 "
                         "to disable): swallowing the known freed-type reads (SetupFieldsLocked "
                         "parent probe, the 1840D header copy, and the HasParentUnsafe "
                         "typeHierarchy cmp, and the class-finalization field-walk "
                         "type read) and a null call whose return address is in a known "
                         "module, and continuing.");

        // Build identity, so a crash log can be matched to a PDB later.
        //
        // 2026-09-30. Crash #4 (19:36:19) could NOT be symbolised: the log recorded the
        // base and extent but nothing that ties it to a particular binary, the build that
        // was live at 19:00:20 no longer existed anywhere on disk, and the only PDBs left
        // were from 18:31 and 19:37. Every symbol resolved against either would have been
        // a plausible name for the wrong instruction -- precisely the failure mode the
        // nearest-preceding-public-symbol lookup already has, one level up.
        //
        // 2026-09-30. The 23:24:06 crash repeated it from the other end: the deployed PDB
        // did match the deployed DLL, but out/ had already been rebuilt twice by the time
        // anyone looked, so the .map beside it described a different binary. The stamp is
        // what makes that detectable instead of silently wrong.
        //
        // 1. The PE TimeDateStamp plus SizeOfImage identifies the LINK. Not the file:
        //    two builds in the same second collide, but that is a far smaller risk than
        //    no identity at all.
        // 2. The RSDS CodeView record is the AUTHORITATIVE answer, and it is better
        //    than anything the loader can tell us: it is a per-link GUID plus the PDB
        //    path, embedded in the image itself. Crash #4 (19:36) could not be
        //    symbolised at all because the log named no binary, the build was gone from
        //    disk, and the surviving PDBs were from either side of it. This record
        //    names the exact PDB to reach for.
        // 3. GetModuleFileNameW is NOT reported as identity, and the reason is worth
        //    keeping. It walks the PEB loader lists; this module is not correctly
        //    registered in them (a manual mapper is loading it), so it returned
        //    "C:\Windows\System32\X3DAudio1_7.dll" for our own base. That is also very
        //    likely why FindResourceW could not find our RCDATA, which is the whole
        //    reason util/pe_resource.h walks .rsrc by hand. So the name is printed, but
        //    explicitly as a finding rather than as an identity.
        // 4. The first version of this line was itself TRUNCATED at 199 characters,
        //    mid-word, by a 200-byte snprintf buffer. std::format cannot truncate, so it
        //    is used here; that was my bug, not the logger's.
        {
            const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(g_base);
            const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(
                g_base + dos->e_lfanew);
            logger::info(std::format(
                "crash probe: build stamp=0x{:08X} size_of_image=0x{:X} -- match these "
                "against the PDB's own headers before trusting any symbol",
                static_cast<unsigned>(nt->FileHeader.TimeDateStamp),
                static_cast<unsigned>(nt->OptionalHeader.SizeOfImage)));

            // RSDS: {DataDirectory[DEBUG]} -> IMAGE_DEBUG_DIRECTORY[] -> RSDS header.
            //
            // Measured on this project on 2026-09-30: the CodeView entry IS present and
            // correctly sized (96 bytes = 4 sig + 16 guid + 4 age + 72 name) but every
            // byte of it is ZERO except age=1. That is the linker's placeholder for "a PDB
            // was produced but its path is not recorded in the image", so the obvious
            // implementation of this -- print rsds->PdbFileName -- would have shipped a
            // line reading "pdb=" followed by nothing, on every boot, forever. A
            // diagnostic whose normal output is a placeholder trains the reader to skip it.
            //
            // So the zero-filled case is reported as its own finding, with the instruction
            // to use the stamp above, which is the identity that IS always present.
            std::string pdb_text = "no CodeView/DEBUG directory at all";
            const auto& dbg =
                nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
            if (dbg.VirtualAddress && dbg.Size) {
                pdb_text = "no RSDS record (CodeView entry absent)";
                const auto* dir = reinterpret_cast<const IMAGE_DEBUG_DIRECTORY*>(
                    g_base + dbg.VirtualAddress);
                const DWORD count = dbg.Size / sizeof(IMAGE_DEBUG_DIRECTORY);
                for (DWORD i = 0; i < count; ++i) {
                    if (dir[i].Type != IMAGE_DEBUG_TYPE_CODEVIEW || !dir[i].AddressOfRawData)
                        continue;
                    const auto* rsds = reinterpret_cast<const IMAGE_DEBUG_RSDS_HEADER*>(
                        g_base + dir[i].AddressOfRawData);
                    if (rsds->Signature != IMAGE_DEBUG_RSDS_SIGNATURE) {
                        pdb_text = std::format(
                            "CodeView entry present but ZERO-FILLED (sig=0x{:08X}, "
                            "SizeOfData={}) -- the linker emitted a placeholder rather than "
                            "the PDB path, so there is no in-image pointer to a matching "
                            "PDB. Use the stamp above; the PDB itself is correct.",
                            static_cast<unsigned>(rsds->Signature),
                            static_cast<unsigned>(dir[i].SizeOfData));
                        continue;
                    }
                    // PdbFileName is declared CHAR[1], and std::format captures
                    // its arguments by const reference -- so passing the array
                    // itself asks the formatter to format a char[1], which is a
                    // compile error rather than an implicit decay. Binding it to
                    // a pointer first is what every other call site does by
                    // habit; here it is load-bearing. MSVC accepted the array
                    // under the project's language settings, so this only
                    // surfaced when the header was compiled under /std:c++latest.
                    const char* pdb_name = rsds->PdbFileName;
                    pdb_text = std::format(
                        "path={} guid={:08X}-{:04X}-{:04X}-{:02X}{:02X}-{:02X}{:02X}{:02X}"
                        "{:02X}{:02X}{:02X} age={}",
                        pdb_name,
                        rsds->Guid.Data1, rsds->Guid.Data2, rsds->Guid.Data3,
                        rsds->Guid.Data4[0], rsds->Guid.Data4[1],
                        rsds->Guid.Data4[2], rsds->Guid.Data4[3], rsds->Guid.Data4[4],
                        rsds->Guid.Data4[5], rsds->Guid.Data4[6], rsds->Guid.Data4[7],
                        rsds->Age);
                    break;
                }
            }
            logger::info(std::format("crash probe: pdb -> {}", pdb_text));

            wchar_t path[MAX_PATH] = {};
            if (GetModuleFileNameW(reinterpret_cast<HMODULE>(const_cast<std::byte*>(g_base)),
                    path, MAX_PATH) && path[0]) {
                // std::format has no formatter for wchar_t*, so narrow it here rather than
                // pulling a project-wide conversion helper into a header this standalone.
                // The name is ASCII in practice (a Windows system path); the multi-byte
                // call is only there so a stray non-ASCII character cannot fail the boot log.
                char narrow[MAX_PATH * 3] = {};
                const int n = WideCharToMultiByte(CP_UTF8, 0, path, -1, narrow,
                    static_cast<int>(sizeof(narrow)), nullptr, nullptr);
                if (n > 0) {
                    logger::info(std::format(
                        "crash probe: loader names this base \"{}\" -- UNRELIABLE as identity: "
                        "our image is not correctly registered in the PEB loader lists (manual "
                        "map), so a name that is not TarkovAddons.dll is expected, and is also "
                        "why FindResourceW cannot see our RCDATA. Trust the build stamp above.",
                        narrow));
                }
            }
        }

        // Establish the ownership baseline while we still know it is true, so the
        // warning below can never be a false alarm at boot. From here on the
        // answer is only knowable by asking again -- which is what
        // verify_handlers() is for, and why it is public.
        verify_handlers("install");
    }
} // namespace crash_probe
