#pragma once

// klass-clobber -- live hardware write-watchpoints for the wild 8-byte store
// that clobbers a class's `parent` field (Il2CppClass offset 0x58, the base-class
// pointer).
//
// WHY THIS EXISTS
//
// The game crashes when it walks an object whose class's `parent` pointer has been
// corrupted -- "the GC an object whose parent points to nullptr" family. The
// corruption is a wild 8-byte store that zeroes or tokenises `klass->parent`, and
// the crash is deferred: Class::Init / SetupFields / HasParentUnsafe only *read*
// the stale parent later (READ of null+0x136, or 0x137 for a 0x1 token), so there
// is no mod frame on the crash stack and the crash is only where the corruption is
// read. Static audits could not pin the store, so it has to be caught live, at the
// moment it is written.
//
// The watched classes are LIVE VICTIMS published by the observe-only hooks that see
// a NON-CANONICAL / garbage `klass->parent` (see publish_victim below; the publisher
// is types_inflation_guard.h's parent-flag hook at 0x5D890C). Each frame, on the
// Unity main thread, this file arms one x64 debug-register write-watchpoint per class
// on `class + kParentOffset` (DR0..DR3, up to four classes), re-arming only when the
// set changes. When a write lands, the CPU raises EXCEPTION_SINGLE_STEP (0x80000004)
// with RIP pointing at the instruction AFTER the store (data breakpoints are traps);
// the vectored handler below logs that RIP, the class slot, the written value, RE-ARMS
// the watchpoint in place (no gap to the next store), and continues.
//
// That reactive path misses the FIRST write: the 0x5D890C publisher only sees a
// class AFTER its parent is already non-canonical, and on_frame() arms on the NEXT
// frame, so the store that wrote the JSON fragment is gone by the time the watch is
// live. The EAGER path (arm_eager below) closes that gap: it is called from the
// Class::Init parent-flag hook (types_inflation_guard.h, 0x5D890C) on the CANONICAL
// branch -- a class whose parent is a valid, finalized pointer -- where rbx is the
// class and the materializer's OWN parent stores have ALREADY completed. The
// materializer writes klass->parent twice: `mov [rbx+0x58],rax` at 0x5FD863 (the
// parent FromIl2CppType result) and again at 0x5FD8CB (a constant base-class pointer
// from the global [0x75e02c0]; its trap RIP is 0x5FD8CF). Both land before Class::Init
// runs, so arming at 0x5D890C does not trap either legitimate store -- the very next
// write into class+0x58 from that same thread is the wild store, caught with its
// writer RIP. (Arming at the materializer's declaring-load hook 0x5FD87D instead sat
// AFTER the first store but BEFORE the final one, so the final store fired the
// watchpoint on every class -- 800+ identical WATCHPOINT HIT lines, all at RIP-after
// 0x5FD8CF -- which is why the eager arm now uses the Class::Init canonical branch.
// The handler's rip==base+kLegitParentStoreRipAfter value-aware skip stays as a
// belt-and-braces backstop.)
//
// A cheap once-per-second tripwire reads each watched `parent` and reports it when
// it is no longer a readable/writable committed address (0, a stale token, or a
// read-only `.rdata` pointer) -- the cross-thread safety net, because hardware
// breakpoints are per-thread and a store from any other thread is otherwise missed.
//
// (The older klass-slot clobber -- `il2cpp_interface_dispatch` READ of 0x12E via
// CameraManager.get_Instance -- was a different crash on the object's `klass` field
// at offset 0. This file now watches `parent` instead; if that family returns, add
// an object-klass watch beside the parent watch.)
//
// GATE
//
// Opt-in diagnostic (default OFF on a fresh install): set TA_ENABLE_KLASS_CLOBBER=1
// (or legacy TA_CATCH_KLASS_CLOBBER=1 in an existing cfg) to arm the DR0..DR3
// write-watchpoints. When disabled, install() still opens the log long enough to
// record one "DISABLED" line, then returns without installing a VEH; on_frame()
// returns on one atomic load. Normal runs are unaffected.
//
// All log lines carry the prefix `klass-clobber:` so they are greppable:
//     Select-String -Path $log -Pattern 'klass-clobber:'

#include <windows.h>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "../../shared/module_paths.h"
#include "../il2cpp/il2cpp_offsets.h"
#include "debug_gate.h"
#include "klass_watch_policy.h"
#include "thread_local_store.h"

namespace klass_clobber {

    // One hardware write-watchpoint per victim class, on DR0..DR3. x64 exposes
    // exactly four debug address registers, so at most four classes are watched.
    inline constexpr int kMaxWatchSlots = 4;

    // Il2CppClass::parent -- the base-class pointer this build's Class::Init /
    // SetupFields reads (see util/crash_probe.h:3551). A wild store that zeroes or
    // tokenises this field is the "GC an object whose parent points to nullptr"
    // family. Build-specific (Unity 6 / 1.3.5.1.48982); re-derive for a new build
    // exactly like the other per-build offsets.
    inline constexpr uintptr_t kParentOffset = kKlassParentOffset;
    inline constexpr uintptr_t kTypeHierarchyOffset = kKlassTypeHierarchyOffset;

    // The materializer's legitimate FINAL parent store, named by its trap RIP
    // (one instruction past `mov [rbx+0x58],rax` at 0x5FD8CB). A hit at this RIP
    // is skipped ONLY when the written value is also a canonical pointer -- the
    // legitimate store writes the constant base-class pointer from [0x75e02c0];
    // a non-canonical value at this exact RIP is the corruption and is logged.
    inline constexpr uintptr_t kLegitParentStoreRipAfter = 0x5FD8CF;

    // ---------------------------------------------------------------- gate ----

    // True when the hardware watchpoint should be armed. Read once at install
    // (process start) and cached in g_enabled; never re-read on the per-frame
    // path (GetEnvironmentVariableA is a syscall).
    inline bool compute_enabled() {
        return debug_gate_detail::diagnostic_enabled(
            debug_gate("TA_ENABLE_KLASS_CLOBBER"),
            config_get("TA_CATCH_KLASS_CLOBBER"), true);
    }

    // ---------------------------------------------------------------- state ---

    // Cross-thread: install() runs on the mod init thread, on_frame()/arm()/the
    // vectored handler run on the Unity main thread. g_installed and g_enabled are
    // therefore atomics. g_log is a plain HANDLE for the same reason crash_probe's
    // is: install() opens it long before any frame runs.
    inline std::atomic<bool> g_installed{false};
    inline std::atomic<bool> g_enabled{false};
    inline HANDLE g_log = INVALID_HANDLE_VALUE;
    inline std::atomic<bool> g_emitting{false};

    // Per-thread armed state. Hardware debug registers are per-thread, so the
    // watchpoint is armed on -- and fires on -- exactly the thread that called
    // arm(). The REACTIVE path (on_frame) arms on the Unity main thread; the
    // EAGER path (arm_eager, called from Class::Init's parent-flag hook) arms on
    // the Class::Init thread. Each writes only its OWN thread's copy, so the two
    // paths never race on this bookkeeping.
    inline ThreadLocalBox<bool> g_armed;
    // The parent-slot addresses (class + kParentOffset) armed on DR0..DR3; 0 = the
    // slot is empty. Slot 0 is non-zero whenever armed.
    inline ThreadLocalBox<std::array<uintptr_t, kMaxWatchSlots>> g_last_armed;
    inline ThreadLocalBox<std::array<uintptr_t, kMaxWatchSlots>> g_last_armed_field;
    // The reactive set on_frame() last armed. Kept separate from g_last_armed so
    // a Class::Init on the main thread calling arm_eager() does NOT force
    // on_frame() to re-arm via SetThreadContext on the very next frame (the
    // per-frame syscall ping-pong that stalled watchpoint-enabled runs).
    inline ThreadLocalBox<std::array<uintptr_t, kMaxWatchSlots>> g_reactive_armed;
    inline ThreadLocalBox<std::array<uintptr_t, kMaxWatchSlots>> g_reactive_field;
    inline ULONGLONG g_tripwire_next_ms = 0;

    // Eager-arm window (per-thread). arm_eager() runs on the Class::Init thread
    // (the 0x5D890C parent-flag hook's CANONICAL branch) and keeps a sliding,
    // most-recent-first window of the class parent slots it has been asked to
    // watch, bounded to kMaxWatchSlots -- SEPARATE from the reactive
    // g_live_victims set below, which the SAME 0x5D890C hook feeds with
    // ALREADY-corrupted classes on its non-canonical branch. thread_local for the
    // same reason as g_armed / g_last_armed: each Class::Init thread watches the
    // classes IT initializes.
    inline ThreadLocalBox<std::array<uintptr_t, kMaxWatchSlots>> t_eager_parents;
    inline ThreadLocalBox<std::array<uintptr_t, kMaxWatchSlots>> t_eager_fields;
    inline ThreadLocalBox<int> t_eager_count;

    // The last write the watchpoint caught. The tripwire and any later
    // post-mortem read these; they are only written by the vectored handler on
    // the thread that trapped (which can now be a materializer thread, not only
    // the main thread). 64-bit aligned stores are atomic on x64.
    inline uintptr_t g_last_write_rip = 0;
    inline uintptr_t g_last_write_target = 0;
    inline uintptr_t g_last_write_value = 0;
    inline std::atomic<unsigned long long> g_write_count{0};

    // Identity captured while the class is still alive (fault-safe probe below),
    // plus per-slot hit throttling. `ready` is published AFTER the strings are
    // written so a concurrent reader never prints a half-written name.
    struct WatchIdentity {
        char name[64] = {};
        char image[32] = {};
        std::atomic<bool> ready{false};
        std::atomic<uint32_t> hits{0};
    };
    inline WatchIdentity g_victim_info[kMaxWatchSlots];
    inline ThreadLocalBox<std::array<std::array<char, 64>, kMaxWatchSlots>> t_eager_names;

    // ---------------------------------------------------------------- logging --

    // Writes a `klass-clobber:` line into the shared tarkovaddons_log.txt, using
    // its own handle so it never depends on the logger (the same reasoning as
    // crash_probe's emit). Serialised by g_emitting; a single static buffer.
    inline void write_line(const char* fmt, ...) {
        if (g_log == INVALID_HANDLE_VALUE) return;
        if (g_emitting.exchange(true, std::memory_order_acquire)) return;
        static char buf[1024];
        va_list ap;
        va_start(ap, fmt);
        const int n = std::vsnprintf(buf, sizeof(buf) - 2, fmt, ap);
        va_end(ap);
        if (n > 0) {
            DWORD len = static_cast<DWORD>(n < (int)(sizeof(buf) - 2) ? n : (int)(sizeof(buf) - 2));
            buf[len++] = '\r';
            buf[len++] = '\n';
            DWORD written = 0;
            WriteFile(g_log, buf, len, &written, nullptr);
            FlushFileBuffers(g_log);
        }
        g_emitting.store(false, std::memory_order_release);
    }

    inline void open_log() {
        if (king_payload::enabled()) return;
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
        g_log = CreateFileW(wpath.c_str(), FILE_APPEND_DATA,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
            FILE_ATTRIBUTE_NORMAL, nullptr);
    }

    // ---------------------------------------------------------------- memory ---

    // Read an 8-byte word at `addr`, gated only by VirtualQuery (no __try: a
    // fault raised inside a vectored handler is not catchable, per crash_probe's
    // measured note). The watched address was valid when armed and a store just
    // landed there, so this is belt-and-braces, not the primary guard.
    inline bool read_u64(uintptr_t addr, uintptr_t* out) {
        if (!addr || !out) return false;
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) != sizeof(mbi)) return false;
        if (mbi.State != MEM_COMMIT) return false;
        if (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
        const uintptr_t end = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (addr + sizeof(uintptr_t) > end) return false;
        std::memcpy(out, reinterpret_cast<const void*>(addr), sizeof(uintptr_t));
        return true;
    }

    // A valid klass pointer names an Il2CppClass, which IL2CPP keeps in a
    // writable committed region (the image's .data or the GC heap). 0, a pointer
    // into a read-only section (.rdata), and uncommitted addresses are all the
    // fingerprints of the wild store this file exists to catch.
    inline bool is_writable_committed(uintptr_t addr) {
        if (!addr) return false;
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) != sizeof(mbi)) return false;
        if (mbi.State != MEM_COMMIT) return false;
        constexpr DWORD writable =
            PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
        return (mbi.Protect & writable) != 0;
    }

    // True for a CANONICAL x64 pointer: the top 16 bits are all 0 (a user-mode
    // module/heap address below 0x0000_7FFF_FFFF_FFFF) or all 1 (a kernel address).
    // A UTF-16/ASCII fragment -- e.g. 0x7B003A0333036B or 0x74003A00220064 -- has a
    // MIXED top word, and is the fingerprint of the wild store this file exists to
    // catch. The vectored handler's smoke-skip uses this so a corrupted write is
    // never swallowed as the legitimate materializer parent store.
    inline bool is_canonical_address(uintptr_t v) {
        const uintptr_t top = v >> 48;
        return top == 0 || top == 0xFFFF;
    }

    // POD-only, __try-guarded probe of the four fields should_watch_klass_parent
    // checks. Reads directly (no VirtualQuery on the hot path; the caller is a
    // class-init hook or the once-per-second poll) and optionally copies the
    // class's own name (and its image's name) while the class is still alive.
    // No destructible locals, so SEH is legal (C2712).
    inline bool probe_watch_class(uintptr_t klass, char* name_out, size_t name_cap,
                                  char* image_out, size_t image_cap) noexcept {
        if (name_out && name_cap) name_out[0] = '\0';
        if (image_out && image_cap) image_out[0] = '\0';
        if (!is_plausible_user_ptr(klass)) return false;
        uintptr_t self_klass = 0, name_ptr = 0, parent_ptr = 0, image_ptr = 0;
        uint64_t flags = 0;
        __try {
            self_klass = *reinterpret_cast<const uintptr_t*>(klass + 0x78);
            image_ptr = *reinterpret_cast<const uintptr_t*>(klass);
            flags = *reinterpret_cast<const uint64_t*>(klass + 0x135);
            name_ptr = *reinterpret_cast<const uintptr_t*>(klass + 0x10);
            parent_ptr = *reinterpret_cast<const uintptr_t*>(klass + kParentOffset);
            if (!should_watch_klass_parent(klass, self_klass, flags, name_ptr, parent_ptr))
                return false;
            if (name_out && name_cap > 1) {
                const char* src = reinterpret_cast<const char*>(name_ptr);
                size_t i = 0;
                for (; i + 1 < name_cap && src[i]; ++i) name_out[i] = src[i];
                name_out[i] = '\0';
            }
            if (image_out && image_cap > 1) {
                const uintptr_t img_name_ptr = image_ptr
                    ? *reinterpret_cast<const uintptr_t*>(image_ptr) : 0;
                if (is_plausible_user_ptr(img_name_ptr)) {
                    const char* src = reinterpret_cast<const char*>(img_name_ptr);
                    size_t i = 0;
                    for (; i + 1 < image_cap && src[i]; ++i) image_out[i] = src[i];
                    image_out[i] = '\0';
                }
            }
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            if (name_out && name_cap) name_out[0] = '\0';
            if (image_out && image_cap) image_out[0] = '\0';
            return false;
        }
    }

    // Format 16 bytes of an XMM register as a printable ASCII string (non-printable
    // bytes become '.') so a hit from a movups/rep-movs string copy shows its bytes.
    inline void xmm_ascii(const M128A& xmm, char* out, size_t cap) noexcept {
        if (!out || cap < 17) return;
        const uint8_t* b = reinterpret_cast<const uint8_t*>(&xmm);
        for (int i = 0; i < 16; ++i)
            out[i] = (b[i] >= 0x20 && b[i] < 0x7F) ? static_cast<char>(b[i]) : '.';
        out[16] = '\0';
    }

    // Name an address as "module.dll+0xRVA" for the report. Allocation base from
    // VirtualQuery, basename from GetModuleFileNameA. Non-fatal path, so the
    // loader query is safe here.
    inline void format_module(uintptr_t addr, char* out, size_t cap) {
        if (!out || cap < 2) return;
        out[0] = '\0';
        if (!addr) {
            std::snprintf(out, cap, "<null>");
            return;
        }
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) != sizeof(mbi)
            || !mbi.AllocationBase) {
            std::snprintf(out, cap, "0x%llX", (unsigned long long)addr);
            return;
        }
        const uintptr_t base = reinterpret_cast<uintptr_t>(mbi.AllocationBase);
        char name[MAX_PATH] = {};
        const char* base_name = "<unnamed image>";
        if (GetModuleFileNameA(reinterpret_cast<HMODULE>(base), name, MAX_PATH)) {
            base_name = name;
            for (const char* p = name; *p; ++p)
                if (*p == '\\' || *p == '/') base_name = p + 1;
        }
        std::snprintf(out, cap, "%s+0x%llX", base_name, (unsigned long long)(addr - base));
    }

    // ------------------------------------------------------------- DR0 / DR7 ---

    // DR7 for four local, write-only, 8-byte watches: DR0 (L0)..DR3 (L3).
    inline constexpr uintptr_t kDr7WatchAll =
        (1ull << 0)     // L0  -- local enable for DR0
        | (1ull << 1)   // L1  -- local enable for DR1
        | (1ull << 2)   // L2  -- local enable for DR2
        | (1ull << 3)   // L3  -- local enable for DR3
        | (1ull << 16)  // RW0 = 0b01 -- break on data WRITES only
        | (3ull << 18)  // LEN0 = 0b11 -- 8-byte length
        | (1ull << 20)  // RW1 = 0b01 -- break on data WRITES only
        | (3ull << 22)  // LEN1 = 0b11 -- 8-byte length
        | (1ull << 24)  // RW2 = 0b01 -- break on data WRITES only
        | (3ull << 26)  // LEN2 = 0b11 -- 8-byte length
        | (1ull << 28)  // RW3 = 0b01 -- break on data WRITES only
        | (3ull << 30); // LEN3 = 0b11 -- 8-byte length

    // Arm up to four parent-slot watchpoints on the CURRENT thread (the Unity main
    // thread). `parents[i]` is the address of class i's `parent` field
    // (class + kParentOffset); 0 = no class in that slot. An unused slot is armed on
    // parents[0]'s address rather than left at 0, so a stray write to null cannot
    // produce a mis-labelled hit; the handler's B0..B3 priority makes the redundant
    // slot harmless (a write to slot 0 always reports as slot 0).
    inline bool arm_fields(const uintptr_t addrs[kMaxWatchSlots],
                           const uintptr_t fields[kMaxWatchSlots]) {
        if (!addrs || !addrs[0]) return false;
        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
        ctx.Dr0 = addrs[0];
        ctx.Dr1 = addrs[1] ? addrs[1] : addrs[0];
        ctx.Dr2 = addrs[2] ? addrs[2] : addrs[0];
        ctx.Dr3 = addrs[3] ? addrs[3] : addrs[0];
        ctx.Dr7 = kDr7WatchAll;
        ctx.Dr6 = 0; // clear any stale status
        if (!SetThreadContext(GetCurrentThread(), &ctx)) {
            static bool logged = false;
            if (!logged) {
                logged = true;
                write_line("klass-clobber: SetThreadContext failed (GetLastError=%lu); "
                           "watchpoint NOT armed", (unsigned long)GetLastError());
            }
            return false;
        }
        g_armed = true;
        for (int i = 0; i < kMaxWatchSlots; ++i) {
            g_last_armed[i] = addrs[i];
            g_last_armed_field[i] = fields ? fields[i] : kParentOffset;
        }
        return true;
    }

    inline bool arm(const uintptr_t parents[kMaxWatchSlots]) {
        return arm_fields(parents, nullptr);
    }

    // Clear the watchpoints so the next matching access does not loop, and so a
    // stale armed address cannot linger after a watched class disappears.
    inline void disarm() {
        if (!g_armed) return;
        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
        ctx.Dr7 = 0;
        ctx.Dr0 = 0;
        ctx.Dr1 = 0;
        ctx.Dr2 = 0;
        ctx.Dr3 = 0;
        ctx.Dr6 = 0;
        SetThreadContext(GetCurrentThread(), &ctx); // best-effort
        g_armed = false;
    }

    // ------------------------------------------------------------- vectored ----

    // Sibling VEH, installed alongside crash_probe's. It only ever consumes
    // EXCEPTION_SINGLE_STEP when (a) we armed a watchpoint and (b) DR6's B0..B3 bit
    // says one of DR0..DR3 matched. Every other exception returns CONTINUE_SEARCH
    // untouched, so crash_probe's FATAL reports are unchanged.
    inline LONG CALLBACK vectored_handler(EXCEPTION_POINTERS* info) {
        if (!info || !info->ExceptionRecord || !info->ContextRecord)
            return EXCEPTION_CONTINUE_SEARCH;
        const EXCEPTION_RECORD* rec = info->ExceptionRecord;
        CONTEXT* ctx = info->ContextRecord;
        if (rec->ExceptionCode != EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
        if (!g_armed) return EXCEPTION_CONTINUE_SEARCH;
        const bool b0 = (ctx->Dr6 & 0x1ull) != 0; // B0: DR0 matched
        const bool b1 = (ctx->Dr6 & 0x2ull) != 0; // B1: DR1 matched
        const bool b2 = (ctx->Dr6 & 0x4ull) != 0; // B2: DR2 matched
        const bool b3 = (ctx->Dr6 & 0x8ull) != 0; // B3: DR3 matched
        if (!b0 && !b1 && !b2 && !b3) return EXCEPTION_CONTINUE_SEARCH;

        // Data breakpoints are traps: the store has already completed and RIP
        // points at the instruction AFTER it. B0..B3 are priority-ordered: an
        // unused slot is armed on slot 0's address, so the lowest set bit names
        // the real slot. Read the freshly-written value.
        const uintptr_t rip = static_cast<uintptr_t>(ctx->Rip);
        const int index = b0 ? 0 : (b1 ? 1 : (b2 ? 2 : 3));
        const uintptr_t target = g_last_armed[index];
        uintptr_t value = 0;
        (void)read_u64(target, &value);

        // Re-arm the SAME watchpoints in the restored context so there is no gap
        // between this hit and the next store. A data (write) breakpoint is a TRAP:
        // the store already completed and RIP points past it, so re-arming here
        // re-traps only on the NEXT store into a watched parent, never on this one
        // (no loop). g_armed stays true and g_last_armed is unchanged, so
        // on_frame()/arm_eager() still see the armed state, and a change in the
        // eager window still wins: arm() overwrites the registers via
        // SetThreadContext. Clear Dr6 so the CPU does not re-raise this same hit.
        // Hoisted above the smoke-skip so a skipped hit re-arms exactly like a
        // logged one -- the watch must survive a skipped hit with no gap.
        ctx->Dr0 = g_last_armed[0];
        ctx->Dr1 = g_last_armed[1] ? g_last_armed[1] : g_last_armed[0];
        ctx->Dr2 = g_last_armed[2] ? g_last_armed[2] : g_last_armed[0];
        ctx->Dr3 = g_last_armed[3] ? g_last_armed[3] : g_last_armed[0];
        // Retire dead watches WITHOUT logging: if the watched class has been
        // freed/recycled (self-pointer / initialized / name check fails), the
        // write hit the new occupant of the Boehm slot, not our class.
        const uintptr_t field_off = g_last_armed_field[index]
            ? g_last_armed_field[index] : kParentOffset;
        const char* field_name = (field_off == kTypeHierarchyOffset) ? "typeHierarchy" : "parent";
        char hit_name[64] = {};
        const uintptr_t klass = target - field_off;
        if (!probe_watch_class(klass, hit_name, sizeof(hit_name), nullptr, 0)) {
            disarm();
            return EXCEPTION_CONTINUE_EXECUTION;
        }

        ctx->Dr7 = kDr7WatchAll;
        ctx->Dr6 = 0;

        // Smoke skip: the materializer's own legitimate FINAL parent store
        // (`mov [rbx+0x58],rax` at 0x5FD8CB; its trap RIP is one instruction past
        // it, 0x5FD8CF) writes a valid, constant base-class pointer on every class
        // that carries flag bit 0x04. That same store is also where a garbage
        // parent can land, so the skip is value-aware: only skip when the written
        // value is a CANONICAL pointer (top 16 bits all 0 or all 1). A non-canonical
        // value (a UTF-16/ASCII fragment) at this exact RIP is the corruption and
        // falls through to the logged path. Re-arm already happened above, so the
        // skip cannot be starved by smoke and the log stays clean.
        const uintptr_t ga_base = reinterpret_cast<uintptr_t>(il2cpp_offsets::module_base);
        if (ga_base && rip == ga_base + kLegitParentStoreRipAfter
            && is_canonical_address(value)) {
            return EXCEPTION_CONTINUE_EXECUTION;
        }

        g_last_write_rip = rip;
        g_last_write_target = target;
        g_last_write_value = value;
        const unsigned long long count = ++g_write_count;

        // Throttle per class so a hot legitimate writer cannot stall the game
        // with a #DB trap on every store; after 16 logged hits the watch retires.
        auto& slot_hits = g_victim_info[index].hits;
        const uint32_t hit_no = slot_hits.fetch_add(1, std::memory_order_relaxed) + 1;
        if (hit_no > 16) {
            disarm();
            return EXCEPTION_CONTINUE_EXECUTION;
        }

        char where[96] = {};
        char x0[17] = {}, x1[17] = {};
        format_module(rip, where, sizeof(where));
        xmm_ascii(ctx->Xmm0, x0, sizeof(x0));
        xmm_ascii(ctx->Xmm1, x1, sizeof(x1));
        write_line("klass-clobber: WATCHPOINT HIT #%llu (class=%s slot=#%d 0x%llX): "
                   "%s 0x%llX; RIP after store=0x%llX (%s) xmm0=\"%s\" xmm1=\"%s\"",
                   count, hit_name[0] ? hit_name : "?", index,
                   (unsigned long long)target, field_name, (unsigned long long)value,
                   (unsigned long long)rip, where, x0, x1);

        // Short OS stack walk of the writer so the log names the call chain that
        // performed the store, not just the single instruction after it.
        void* frames[12] = {};
        const USHORT nframes = RtlCaptureStackBackTrace(0, 12, frames, nullptr);
        for (USHORT f = 0; f < nframes; ++f) {
            char flabel[96] = {};
            format_module(reinterpret_cast<uintptr_t>(frames[f]), flabel, sizeof(flabel));
            write_line("klass-clobber:   writer #%u %s", (unsigned)f, flabel);
        }
        if (hit_no == 16)
            write_line("klass-clobber: hit cap (16) reached for class=%s; watch retired",
                       hit_name[0] ? hit_name : "?");

        return EXCEPTION_CONTINUE_EXECUTION;
    }

    // ------------------------------------------------------------ live victims --

    // Victim classes published by the observe-only hooks that detect a
    // NON-CANONICAL / garbage `klass->parent` (the types-inflation parent-flag hook
    // at 0x5D890C). The publisher runs on game threads, not necessarily the Unity
    // main thread, so these are atomics; on_frame() (main thread) merges them into
    // the DR0..DR3 watch set. A published class stays for the process lifetime: it
    // is a repeat victim, and the watchpoint exists to catch the NEXT write into
    // its parent (the first write already landed, which is how we saw it).
    inline std::atomic<uintptr_t> g_live_victims[kMaxWatchSlots] = {};

    // Publish `klass` (an Il2CppClass*) as a live watch victim. Observe-only: never
    // dereferences klass, never forces Class::Init, never arms anything -- it only
    // records the pointer for on_frame(). Dedups by exact pointer and fills the
    // first free slot; when all kMaxWatchSlots are full the new victim is dropped
    // (the DR register count is the hard cap). Safe from any thread and from a
    // MidHook context (atomics only, no allocation, no throw).
    inline void publish_victim(uintptr_t klass) {
        if (!klass) return;
        for (int i = 0; i < kMaxWatchSlots; ++i) {
            if (g_live_victims[i].load(std::memory_order_relaxed) == klass)
                return; // already watched
        }
        // Never arm on a class that is already freed/recycled or has no parent
        // (System.Object / interfaces): watching those only produces bogus hits.
        char name[64] = {}, image[32] = {};
        if (!probe_watch_class(klass, name, sizeof(name), image, sizeof(image)))
            return;
        for (int i = 0; i < kMaxWatchSlots; ++i) {
            uintptr_t expected = 0;
            if (g_live_victims[i].compare_exchange_strong(expected, klass,
                    std::memory_order_relaxed, std::memory_order_relaxed)) {
                g_victim_info[i].ready.store(false, std::memory_order_relaxed);
                std::memcpy(g_victim_info[i].name, name, sizeof(name));
                std::memcpy(g_victim_info[i].image, image, sizeof(image));
                g_victim_info[i].hits.store(0, std::memory_order_relaxed);
                g_victim_info[i].ready.store(true, std::memory_order_release);
                return;
            }
        }
        // All slots occupied: drop (kMaxWatchSlots is the hard DR limit).
    }

    // ------------------------------------------------------------ eager arm ---

    // Eager arm: called from Class::Init's parent-flag hook (types_inflation_guard's
    // 0x5D890C, the CANONICAL branch -- a class whose parent is a valid, finalized
    // pointer) the moment a class pointer is known AFTER the materializer finished,
    // so it arms BEFORE the wild store into the parent can land without trapping the
    // materializer's own legitimate parent stores (0x5FD863 / 0x5FD8CB). The reactive
    // path above publishes a victim only AFTER its parent is already non-canonical and
    // arms on the NEXT frame, so the store that wrote the corrupt value is missed; this
    // path arms DR0..DR3 on the CURRENT thread immediately, so a write into class+0x58
    // from this same thread faults and the vectored handler logs the writer RIP now.
    //
    // It keeps a sliding, most-recent-first window of up to kMaxWatchSlots class parent
    // slots, SEPARATE from g_live_victims so it never occupies those slots and starves
    // the reactive fallback. Observe-only and idempotent: it never dereferences klass
    // and never forces Class::Init; a repeat class moves to the front. Re-arms only
    // when the window changed; a hit re-arms in the handler (no syscall), so the
    // next Class::Init is a no-op unless the window itself changed.
    inline void arm_eager(uintptr_t klass) {
        if (!g_enabled.load(std::memory_order_relaxed)) return;
        if (!klass) return;
        char eager_name[64] = {};
        if (!probe_watch_class(klass, eager_name, sizeof(eager_name), nullptr, 0))
            return;
        const uintptr_t slot = klass + kTypeHierarchyOffset;

        // Sliding dedup: an existing class moves to the front, a new class inserts
        // two field slots (typeHierarchy +0xB0, parent +0x58) at the front of the
        // 4-DR window (2 classes x 2 fields).
        int idx = -1;
        for (int i = 0; i < t_eager_count; ++i)
            if (t_eager_parents[i] == slot) { idx = i; break; }
        if (idx >= 0) {
            const uintptr_t v = t_eager_parents[idx];
            const uintptr_t vf = t_eager_fields[idx];
            char saved_name[64] = {};
            std::memcpy(saved_name, t_eager_names[idx].data(), sizeof(saved_name));
            for (int i = idx; i > 0; --i) {
                t_eager_parents[i] = t_eager_parents[i - 1];
                t_eager_fields[i] = t_eager_fields[i - 1];
                std::memcpy(t_eager_names[i].data(), t_eager_names[i - 1].data(), 64);
            }
            t_eager_parents[0] = v;
            t_eager_fields[0] = vf;
            std::memcpy(t_eager_names[0].data(), saved_name, 64);
        } else {
            for (int i = kMaxWatchSlots - 1; i > 0; --i) {
                t_eager_parents[i] = t_eager_parents[i - 1];
                t_eager_fields[i] = t_eager_fields[i - 1];
                std::memcpy(t_eager_names[i].data(), t_eager_names[i - 1].data(), 64);
            }
            t_eager_parents[0] = slot;
            t_eager_fields[0] = kTypeHierarchyOffset;
            std::memcpy(t_eager_names[0].data(), eager_name, 64);
            if (t_eager_count < kMaxWatchSlots) ++t_eager_count;
            for (int i = kMaxWatchSlots - 1; i > 0; --i) {
                t_eager_parents[i] = t_eager_parents[i - 1];
                t_eager_fields[i] = t_eager_fields[i - 1];
                std::memcpy(t_eager_names[i].data(), t_eager_names[i - 1].data(), 64);
            }
            t_eager_parents[0] = klass + kParentOffset;
            t_eager_fields[0] = kParentOffset;
            std::memcpy(t_eager_names[0].data(), eager_name, 64);
            if (t_eager_count < kMaxWatchSlots) ++t_eager_count;
        }

        // Re-arm only when the window changed (a new class entered / an old one was
        // evicted / a prior hit disarmed), NOT on every materialization: SetThreadContext
        // is a syscall and must not run at materializer frequency.
        bool changed = !g_armed;
        for (int i = 0; i < kMaxWatchSlots && !changed; ++i)
            if (g_last_armed[i] != t_eager_parents[i]
                || g_last_armed_field[i] != t_eager_fields[i]) changed = true;
        if (changed)
            arm_fields(t_eager_parents.get().data(), t_eager_fields.get().data());
    }

    // ------------------------------------------------------------- public -----

    // Whether the feature is on. Callers use this to skip even the (cheap) work of
    // resolving the singleton when the watchpoint is disabled.
    inline bool enabled() { return g_enabled.load(std::memory_order_relaxed); }

    // One-time init, called from dllmain.cpp right after crash_probe::install().
    // Opens the log and installs the sibling VEH only when enabled.
    inline void install() {
        if (g_installed.exchange(true)) return;
        g_enabled.store(compute_enabled(), std::memory_order_relaxed);
        open_log();
        if (!g_enabled.load(std::memory_order_relaxed)) {
            write_line("klass-clobber: DISABLED by default (set TA_ENABLE_KLASS_CLOBBER=1 "
                       "to arm the DR0..DR3 watchpoint).");
            return;
        }
        AddVectoredExceptionHandler(1, vectored_handler);
        write_line("klass-clobber: armed (hardware write-watchpoints on up to %d "
                   "victim-class parent/typeHierarchy slots, DR0..DR%d). Disable via "
                   "TA_ENABLE_KLASS_CLOBBER=0 (and TA_CATCH_KLASS_CLOBBER=0).",
                   kMaxWatchSlots, kMaxWatchSlots - 1);
    }

    // Called once per frame from a main-thread hook (hk_game_world_do_world_tick).
    // The victim set is the LIVE VICTIMS published via publish_victim() (0 = empty).
    // Each non-zero class is watched at its `parent` field (class + kParentOffset).
    // Arms only when the watched set changes, and runs the once-per-second tripwire
    // over every watched slot. A clean boot publishes nothing, so this disarms and
    // returns until the first non-canonical parent is observed.
    inline void on_frame() {
        if (!g_enabled.load(std::memory_order_relaxed)) return;

        uintptr_t slots[kMaxWatchSlots] = {};
        uintptr_t fields[kMaxWatchSlots] = {};
        int count = 0;
        for (int i = 0; i < kMaxWatchSlots; ++i) {
            const uintptr_t klass = g_live_victims[i].load(std::memory_order_acquire);
            if (!klass) continue;
            // Retire a watch whose class has been freed/recycled since it was
            // published, logging one retirement line with its captured name.
            if (!probe_watch_class(klass, nullptr, 0, nullptr, 0)) {
                uintptr_t expected = klass;
                if (g_live_victims[i].compare_exchange_strong(
                        expected, 0,
                        std::memory_order_acq_rel, std::memory_order_relaxed)) {
                    write_line("klass-clobber: retired watch #%d for class=%s "
                               "(freed/recycled or parentless)",
                               i, g_victim_info[i].ready.load(std::memory_order_acquire)
                                   && g_victim_info[i].name[0] ? g_victim_info[i].name : "?");
                    disarm();
                }
                continue;
            }
            // Two DR slots per live class: typeHierarchy (+0xB0) and parent (+0x58),
            // so up to 2 classes are watched across DR0..DR3.
            slots[count] = klass + kTypeHierarchyOffset;
            fields[count] = kTypeHierarchyOffset;
            ++count;
            if (count < kMaxWatchSlots) {
                slots[count] = klass + kParentOffset;
                fields[count] = kParentOffset;
                ++count;
            }
            if (count == kMaxWatchSlots) break;
        }
        if (!count) {
            for (int i = 0; i < kMaxWatchSlots; ++i) {
                g_reactive_armed[i] = 0;
                g_reactive_field[i] = 0;
            }
            disarm();
            return;
        }

        // Re-arm only when the REACTIVE set itself changed -- NOT when arm_eager
        // (called on the main thread from Class::Init) last wrote g_last_armed.
        bool changed = !g_armed;
        for (int i = 0; i < kMaxWatchSlots && !changed; ++i)
            if (g_reactive_armed[i] != slots[i] || g_reactive_field[i] != fields[i]) changed = true;
        if (changed) {
            arm_fields(slots, fields);
            for (int i = 0; i < kMaxWatchSlots; ++i) {
                g_reactive_armed[i] = slots[i];
                g_reactive_field[i] = fields[i];
            }
        }

        const ULONGLONG now = GetTickCount64();
        if (now >= g_tripwire_next_ms) {
            g_tripwire_next_ms = now + 1000;
            // Hardware breakpoints are per-thread, so a write from any other thread
            // is missed; this once-per-second read is the cross-thread safety net.
            for (int i = 0; i < count; ++i) {
                uintptr_t value = 0;
                if (read_u64(slots[i], &value) && !is_writable_committed(value)) {
                    const char* fname = (fields[i] == kTypeHierarchyOffset) ? "typeHierarchy" : "parent";
                    write_line("klass-clobber: TRIPWIRE corrupted %s=0x%llX at slot=0x%llX "
                               "(watch #%d)",
                               fname,
                               (unsigned long long)value,
                               (unsigned long long)slots[i],
                               i);
                }
            }
        }
    }

} // namespace klass_clobber
