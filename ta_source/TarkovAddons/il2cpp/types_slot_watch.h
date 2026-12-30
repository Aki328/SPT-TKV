#pragma once
// types-slot watch -- a DR0 hardware write-watchpoint on the ONE corrupt
// generic-type slot of s_Il2CppMetadataRegistration->types[].
//
// WHY THIS EXISTS
// ---------------
// The deterministic type-clobber wild writer corrupts
// `s_Il2CppMetadataRegistration->types[1048674]` -- a generic-type slot that
// lives PAST the static `typesCount` (105156), in the same `types[]` allocation
// (the array holds `typesCount + genericInstsCount` entries; idx=1048674 is the
// last one). The `types_region_guard` page-protects only `types[0..typesCount)`,
// so this slot was never inside the protected range and the wild store landed
// undetected; the materializer's later READ of the corrupt `Il2CppType*` is what
// faults. The region guard's broad-catch extension (types_region_guard.h) now
// covers the full array with PAGE_READONLY -- but the DR0 watchpoint here is the
// GUARANTEED one-slot catch: it traps the WRITE itself, before the value is ever
// read, and records the writer's RIP + a real OS-unwind stack.
//
// HOW
// ---
// A hardware data breakpoint (DR0, 8-byte, write-only) is armed on
// `types + kCorruptTypeIndex * 8` the moment the `types` base is first observed
// live (the decrypt-gated materializer signal, the same one the region guard
// publishes on). Each write traps as EXCEPTION_SINGLE_STEP with RIP pointing at
// the instruction AFTER the store (data breakpoints are traps). The handler
// reads the freshly-written 8-byte value and splits: a plausible canonical
// pointer (the ~273k/raid legitimate generic-instantiation writes) is re-armed
// and swallowed with no probe and no logging; only a non-canonical/garbage value
// (the one corrupting store) takes the expensive path -- writer RIP named by RVA,
// a real OS-unwind stack, and the `slot-write:` log -- then disarms.
//
// GATE
// ----
// Opt-in (default OFF): only an explicit TA_CATCH_TYPES_SLOT=1 (or =true) at
// process start enables it without a rebuild. Read once at install() on the init
// thread (GetEnvironmentVariableA is a syscall; it must not run on the hot path).
// DR0 is SHARED with klass_clobber (util/klass_clobber.h arms DR0..DR3), so
// install() refuses to arm while klass_clobber is enabled: the reproduction that
// needs this watch runs TA_CATCH_KLASS_CLOBBER=0, leaving DR0..DR3 free.
//
// All log lines carry the prefix `slot-write:` so they are greppable:
//     Select-String -Path $log -Pattern 'slot-write:'

#include <windows.h>
#include <Psapi.h>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "../../shared/module_paths.h"
#include "../util/debug_gate.h"

namespace il2cpp::types_slot_watch {

    // The corrupt slot, pinned by the deterministic wild writer's log:
    //   type-clobber-probe: NON-CANONICAL types[parent] ... idx=1048674 rva=0x6FA1300
    // types[] is `const Il2CppType* const*`; each slot is one 8-byte pointer, so
    // the slot's image RVA is types_base_rva(0x67A0FF0) + 1048674*8 = 0x6FA1300.
    inline constexpr int64_t  kCorruptTypeIndex = 1048674;
    inline constexpr uintptr_t kCorruptSlotRva  = 0x6FA1300;

    // The `types[]` base's pinned image RVA. The array is GameAssembly's generated
    // `Il2CppMetadataRegistration::types` (const Il2CppType* const*) in writable
    // .data; its base RVA is build-stable (the type-clobber probe's boot sample
    // proved "types base is stable (rva=0x67A0FF0)", docs/DECOMMISSIONED.md).
    // kCorruptSlotRva above is this base + kCorruptTypeIndex*8, so the slot
    // address is module_base + 0x6FA1300 -- resolvable without a live registration
    // pointer, which is what lets the watch arm at boot.
    inline constexpr uintptr_t kTypesBaseRva = 0x67A0FF0;

    // ---------------------------------------------------------------- gate ----

    // True when the hardware watchpoint should be armed. Read once at install
    // (process start) and cached in g_enabled; never re-read on the hot path.
    inline bool compute_enabled() {
        // Opt-in (default OFF): only an explicit TA_CATCH_TYPES_SLOT=1/"true"
        // enables the DR0 write-watchpoint. It was retired
        // (docs/DECOMMISSIONED.md) after disproving the post-init-write
        // hypothesis, but the wild types[parent] store is intermittent and this
        // is the guaranteed one-slot catch, so it stays as an opt-in instrument
        // for reproduction runs (which also set TA_CATCH_KLASS_CLOBBER=0 to free
        // DR0).
        return config_get_bool("TA_CATCH_TYPES_SLOT", false);
    }

    // ---------------------------------------------------------------- state ---

    // Cross-thread: install() runs on the mod init thread, arm_for_types() runs
    // on the materializer thread(s), and the vectored handler runs on the thread
    // that trapped (the same thread that armed, because debug registers are
    // per-thread). g_installed / g_enabled / g_watch_once are atomics.
    inline std::atomic<bool> g_installed{ false };
    inline std::atomic<bool> g_enabled{ false };
    inline HANDLE g_log = INVALID_HANDLE_VALUE;
    inline std::atomic<bool> g_emitting{ false };

    // Main-thread (materializer-thread) state. g_armed and g_slot are written by
    // arm() and cleared by the vectored handler on the same thread that armed
    // (data breakpoints fire on the armed thread). g_watch_once latches the
    // one-shot arm attempt so arm_for_types() never re-arms after a hit.
    inline std::atomic<bool> g_watch_once{ false };
    // Boot-thread arm latch, separate from g_watch_once so the boot arm (init
    // thread) and the materializer arm (game thread) each arm once on their own
    // thread. DR0 is per-thread, so the two arms coexist on the same pinned slot.
    inline std::atomic<bool> g_boot_arm_once{ false };
    inline bool g_armed = false;
    inline uintptr_t g_slot = 0;
    inline unsigned long long g_write_count = 0;

    // ---------------------------------------------------------------- logging --

    // Writes a `slot-write:` line into the shared tarkovaddons_log.txt, using its
    // own handle so it never depends on the logger (the same reasoning as
    // klass_clobber::write_line / crash_probe's emit). Serialised by g_emitting.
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

    // Read the freshly-written 8-byte slot value with a direct, __try-isolated
    // dereference -- NO VirtualQuery. The watched slot (`types + idx*8`) is a
    // committed, process-lifetime array entry (the same stable allocation the
    // region guard page-protects), so it cannot be unmapped between arm and hit;
    // the __except is pure belt-and-braces, and isolating the raw read in a
    // no-destructor helper is crash_probe's safe_read discipline (__try is illegal
    // in a frame with destructible objects). This is the CHEAP half of the handler:
    // the slot value decides re-arm-vs-report, and a VirtualQuery here would be
    // exactly the 273k/raid syscall cost the cheap/expensive split removes.
    inline bool safe_read_u64(uintptr_t addr, uintptr_t* out) {
        if (!addr || !out) return false;
        __try {
            *out = *reinterpret_cast<const uintptr_t*>(addr);
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    // True for a plausible CANONICAL x64 user-mode pointer -- the shape every
    // legitimate generic-instantiation write stores (an Il2CppType*, i.e. a
    // GameAssembly .data / GC-heap address below 0x0000_8000_0000_0000 and never
    // below 64 KB). The corrupting wild store instead writes a UTF-16/ASCII
    // fragment whose top 16 bits are MIXED (e.g. 0x278002A1075DDD98) -- or a small
    // token such as 0x1 -- and falls outside the range. Pure arithmetic, no
    // syscall: this is the gate that keeps the hot path cheap.
    inline bool is_plausible_slot_pointer(uintptr_t v) {
        return v >= 0x10000 && v < 0x0000800000000000ull;
    }

    // Name an address as "module.dll+0xRVA" for the report (allocation base from
    // VirtualQuery, basename from GetModuleFileNameA). Non-fatal path.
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

    // DR7 for ONE local, write-only, 8-byte watch on DR0:
    //   L0 (bit 0) = 1, RW0 (bits 16-17) = 0b01 (write), LEN0 (bits 18-19) = 0b11 (8 bytes).
    inline constexpr uintptr_t kDr7WatchDr0 =
        (1ull << 0)     // L0  -- local enable for DR0
        | (1ull << 16)  // RW0 = 0b01 -- break on data WRITES only
        | (3ull << 18); // LEN0 = 0b11 -- 8-byte length

    // Arm the DR0 write-watchpoint on the CURRENT thread (the materializer thread
    // that first observed a live types base). The slot is one 8-byte
    // `const Il2CppType*` pointer.
    inline bool arm(uintptr_t slot) {
        if (!slot) return false;
        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
        ctx.Dr0 = slot;
        ctx.Dr7 = kDr7WatchDr0;
        ctx.Dr6 = 0; // clear any stale status
        if (!SetThreadContext(GetCurrentThread(), &ctx)) {
            static bool logged = false;
            if (!logged) {
                logged = true;
                write_line("slot-write: SetThreadContext failed (GetLastError=%lu); "
                           "DR0 watchpoint NOT armed", (unsigned long)GetLastError());
            }
            return false;
        }
        g_armed = true;
        g_slot = slot;
        return true;
    }

    // Clear the watchpoint so the next matching access does not loop.
    inline void disarm() {
        if (!g_armed) return;
        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
        ctx.Dr7 = 0;
        ctx.Dr0 = 0;
        ctx.Dr6 = 0;
        SetThreadContext(GetCurrentThread(), &ctx); // best-effort
        g_armed = false;
    }

    // ------------------------------------------------------------- vectored ----

    // Sibling VEH, installed alongside crash_probe's and klass_clobber's. It only
    // ever consumes EXCEPTION_SINGLE_STEP when (a) we armed the watchpoint and
    // (b) DR6's B0 bit says DR0 matched. Every other exception returns
    // CONTINUE_SEARCH untouched.
    inline LONG CALLBACK vectored_handler(EXCEPTION_POINTERS* info) {
        if (!info || !info->ExceptionRecord || !info->ContextRecord)
            return EXCEPTION_CONTINUE_SEARCH;
        const EXCEPTION_RECORD* rec = info->ExceptionRecord;
        CONTEXT* ctx = info->ContextRecord;
        if (rec->ExceptionCode != EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
        if (!g_armed) return EXCEPTION_CONTINUE_SEARCH;
        const bool b0 = (ctx->Dr6 & 0x1ull) != 0; // B0: DR0 matched
        if (!b0) return EXCEPTION_CONTINUE_SEARCH;

        // Data breakpoints are traps: the store has already completed and RIP
        // points at the instruction AFTER it. Read the freshly-written value with
        // a direct __try read -- NO VirtualQuery -- so the ~273k legitimate
        // generic-instantiation hits stay cheap.
        const uintptr_t rip = static_cast<uintptr_t>(ctx->Rip);
        uintptr_t value = 0;
        const bool have_value = safe_read_u64(g_slot, &value);

        // CHEAP PATH: a plausible canonical pointer is one of the legitimate
        // generic-instantiation writes (~273k/raid). Re-arm DR0 in the restored
        // context and continue -- no is_readable_address_cached, no logging, no
        // stack walk. The watch must survive these hits with no gap (exactly
        // klass_clobber's re-arm), so the eventual corrupting store is still
        // caught. `g_armed` stays true: the debug registers are re-armed here,
        // not via arm_for_types (which g_watch_once already latched off).
        if (have_value && is_plausible_slot_pointer(value)) {
            ctx->Dr0 = g_slot;
            ctx->Dr7 = kDr7WatchDr0;
            ctx->Dr6 = 0; // clear B0 so the CPU does not re-raise this same hit
            return EXCEPTION_CONTINUE_EXECUTION;
        }

        // EXPENSIVE PATH (the one corrupting store, or an unreadable slot reported
        // on the side of caution): the written value is non-canonical/garbage.
        // Name the writer RIP by RVA (format_module -> "module.dll+0xRVA"), log
        // the value, then dump a real OS-unwind stack of the writer thread.
        ++g_write_count;
        char where[96] = {};
        format_module(rip, where, sizeof(where));
        write_line("slot-write: types[idx=%lld] write at rip=%s (single-step trap); "
                   "RIP after store=0x%llX; new value=0x%llX (hit #%llu)",
                   (long long)kCorruptTypeIndex,
                   where,
                   (unsigned long long)rip,
                   (unsigned long long)value,
                   g_write_count);

        // A real OS-unwind stack of the WRITER thread (this thread -- the trap
        // fired on the thread that performed the store). Our own VEH frames are
        // left in deliberately: if the writer is GameAssembly code, its frames
        // unwind normally below the exception dispatch.
        void* frames[64] = {};
        const USHORT n = RtlCaptureStackBackTrace(0, 64, frames, nullptr);
        write_line("slot-write: writer call stack, %u frame(s) from the OS unwind:",
                   (unsigned)n);
        for (USHORT i = 0; i < n; ++i) {
            char label[96] = {};
            format_module(reinterpret_cast<uintptr_t>(frames[i]), label, sizeof(label));
            write_line("slot-write:   #%u  %p  %s",
                       (unsigned)i, frames[i], label);
        }

        // Disarm in the restored context and clear the status bits, then continue
        // past the (already completed) store. This is the guaranteed one-slot
        // catch: the corrupting store landed once, and the watchpoint retires.
        g_armed = false;
        ctx->Dr7 = 0;
        ctx->Dr0 = 0;
        ctx->Dr6 = 0;
        return EXCEPTION_CONTINUE_EXECUTION;
    }

    // ------------------------------------------------------------- public -----

    inline bool enabled() { return g_enabled.load(std::memory_order_relaxed); }

    // One-time init, called from dllmain.cpp right after klass_clobber::install().
    // Opens the log and installs the sibling VEH only when enabled. The watchpoint
    // itself is armed later (arm_for_types) once the decrypt-gated types base is
    // known.
    //
    // `dr0_shared` is true when klass_clobber is enabled. klass_clobber arms
    // DR0..DR3 (its arm() writes all four debug address registers), and this watch
    // needs DR0, which is shared. It therefore refuses to arm while klass_clobber
    // is active, so the two never fight over DR0 -- the reproduction that needs
    // the slot watch runs TA_CATCH_KLASS_CLOBBER=0, leaving DR0..DR3 free.
    inline void install(bool dr0_shared) {
        if (g_installed.exchange(true)) return;
        g_enabled.store(compute_enabled(), std::memory_order_relaxed);
        if (!g_enabled.load(std::memory_order_relaxed)) return;
        open_log();
        if (dr0_shared) {
            g_enabled.store(false, std::memory_order_relaxed);
            write_line("slot-write: NOT ARMED -- DR0 is shared with klass_clobber "
                       "(enabled; owns DR0..DR3). Run TA_CATCH_KLASS_CLOBBER=0 to free "
                       "DR0..DR3, then TA_CATCH_TYPES_SLOT=1 to enable this watch.");
            return;
        }
        AddVectoredExceptionHandler(1, vectored_handler);
        write_line("slot-write: armed (DR0 write-watchpoint on types[idx=%lld], "
                   "slot RVA 0x%llX, 8-byte). Opt-in via TA_CATCH_TYPES_SLOT=1; off by default.",
                   (long long)kCorruptTypeIndex, (unsigned long long)kCorruptSlotRva);
    }

    // Arm the one-shot DR0 watchpoint on the current thread, once a live `types`
    // base is known. Called from the materializer probe (class_init_observe.h) on
    // its first live registration observation -- the same decrypt-gated signal the
    // region guard publishes on. Idempotent: g_watch_once latches the single arm
    // attempt, so a hit (which disarms) is never re-armed.
    inline void arm_for_types(uintptr_t types) {
        if (!g_enabled.load(std::memory_order_relaxed)) return;
        if (g_watch_once.load(std::memory_order_relaxed)) return;
        if (!types) return;
        const uintptr_t slot = types + static_cast<uintptr_t>(kCorruptTypeIndex) * 8;
        if (!slot) return;
        g_watch_once.store(true, std::memory_order_relaxed);
        if (arm(slot)) {
            write_line("slot-write: DR0 armed at 0x%llX (types[idx=%lld], "
                       "RVA 0x%llX, 8-byte write-watchpoint).",
                       (unsigned long long)slot,
                       (long long)kCorruptTypeIndex,
                       (unsigned long long)kCorruptSlotRva);
        }
    }

    // Arm the DR0 watchpoint at boot, from the pinned types[] image RVA, on the
    // boot/init thread. Called from dllmain.cpp at the earliest safe site -- right
    // after types_inflation_guard::install() has resolved the materializer body
    // pre-init (so GameAssembly is mapped and .text is plaintext), which is BEFORE
    // any materializer read. This is the EARLIER arm the materializer fallback in
    // class_init_observe.h cannot provide: the corrupting store lands BEFORE the
    // materializer's first types[parent] read, so arming at that read is too late.
    //
    // Idempotent and independent of the materializer arm: g_boot_arm_once latches
    // THIS boot arm, while arm_for_types()'s g_watch_once latches the materializer
    // arm. The slot is the same pinned types[1048674] on both threads, and DR0 is
    // per-thread, so both arms coexist without a conflict.
    inline void arm_for_types_at_boot() {
        if (!g_enabled.load(std::memory_order_relaxed)) return;
        if (g_boot_arm_once.load(std::memory_order_relaxed)) return;
        const HMODULE ga = GetModuleHandleW(L"GameAssembly.dll");
        if (!ga) return;
        MODULEINFO info{};
        if (!GetModuleInformation(GetCurrentProcess(), ga, &info, sizeof(info))
            || !info.SizeOfImage)
            return;
        if (kTypesBaseRva >= info.SizeOfImage)
            return;
        const uintptr_t types = reinterpret_cast<uintptr_t>(info.lpBaseOfDll) + kTypesBaseRva;
        const uintptr_t slot = types + static_cast<uintptr_t>(kCorruptTypeIndex) * 8;
        g_boot_arm_once.store(true, std::memory_order_relaxed);
        if (arm(slot)) {
            write_line("slot-write: DR0 armed at boot at 0x%llX (types[idx=%lld], "
                       "RVA 0x%llX, 8-byte write-watchpoint; boot/init thread).",
                       (unsigned long long)slot,
                       (long long)kCorruptTypeIndex,
                       (unsigned long long)kCorruptSlotRva);
        }
    }

} // namespace il2cpp::types_slot_watch
