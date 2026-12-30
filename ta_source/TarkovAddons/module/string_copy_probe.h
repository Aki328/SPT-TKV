#pragma once

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <string>
#include <windows.h>
#include <intrin.h>   // _ReturnAddress
#include "../il2cpp/il2cpp_offsets.h"
#include "../util/logger.h"
#include "../util/debug_gate.h"
#include "../../shared/module_paths.h"
#include "../util/thread_local_store.h"
#include "../../external/safetyhook/safetyhook.hpp"

// string_copy_probe.h -- observe-only probe on the IL2CPP UTF-16 string copy.
//
// WHY THIS EXISTS
//
// The open corruption is a contiguous UTF-16 string write that lands in
// Il2CppClass fields (0x58 parent, 0x80 fields, 0xB0 typeHierarchy) and adjacent
// Il2CppType slots -- fragments "hand" / "3k6" / "arly" / "ectid" laid down back
// to back across the metadata. The URL probe (http_wire_probe,
// UnityWebRequest.set_url) reports overrun=no and the JSON dump
// (json_traffic_dump) sees SerializeObject but neither is the writer. So the
// writer is the UTF-16 string copy ITSELF: a copy of `len*2` bytes that runs
// past the string's own `chars` buffer into the neighbour.
//
// THE TARGET (re-aimed 2026-12-07: NewUtf16 never fired)
//
// The first cut hooked `il2cpp_string_new_utf16` / `String::NewUtf16` (0x66B9E0),
// whose body is FastAllocateString(len) + memcpy(chars, text, len*2). It never
// fires for the corruption, because the corrupted strings are built by
// String.Concat / StringBuilder (and the JSON SerializeObject path), which do
// NOT go through NewUtf16. Concat computes the total length itself, calls the
// allocator DIRECTLY, then fills the buffer with memcpy / FillStringChecked.
//
// Disassembly of this build (GameDump/135148982) shows the shared chokepoint:
//
//   String::FastAllocateString(int length)   dump.cs RVA 0x4599E50
//       = a 5-byte thunk  jmp 0x65ADE0        (the managed entry)
//   String::NewSize / the REAL allocator body at RVA 0x65ADE0:
//       push rdi; sub rsp,0x20; movsxd rdi,ecx   -- length is the ONLY arg (ecx)
//       lea rcx,[rdi*2+0x1a]                     -- object = length*2 + 0x1a bytes
//       call Object::New                          -- allocate
//       mov dword [rsi+0x10],edi                 -- str.length  @ +0x10
//       mov word  [rsi+rdi*2+0x14],ax            -- str.chars[length] = NUL @ +0x14
//       rax = the new Il2CppString*  (chars @ +0x14, length @ +0x10)
//
//   String::Concat(string,string) 0x45920C0 does `call 0x65ADE0` DIRECTLY with
//   ecx = str0.length + str1.length, then memcpy's each part into chars. It does
//   NOT call the 0x4599E50 thunk and it does NOT call NewUtf16. Concat(string[])
//   0x45926A0 does the same, and StringBuilder.ToString / JsonUtility /
//   SerializeObject funnel through the same allocator. NewUtf16 (0x66B9E0) is
//   just one more caller of 0x65ADE0 (its `call 0x65ade0` is at 0x66B9F7).
//
//   So the PRIMARY hook is 0x65ADE0 (the allocation body): it catches EVERY
//   string allocation -- Concat, StringBuilder, JSON, NewUtf16, NewLen. The
//   NewUtf16 hook is kept as a SECONDARY because it is the only one that can read
//   the UTF-16 SOURCE before the copy.
//
// The COPY that runs past the buffer happens AFTER FastAllocateString returns, in
// the caller (memcpy / FillStringChecked / wstrcpy), so the allocator hook cannot
// see the copied bytes. The probe therefore keeps the DR0 tail-watch: it arms on
// `chars + len*2` (the NUL slot and just past it) and the sibling VEH logs the
// exact writer RIP when a copy runs past the declared length.
//
// GATE
//
// Default OFF (opt-in): only an explicit TA_DUMP_STRING_COPY=1 at process start
// enables this dump (debug_gate: <dll dir>\tarkovaddons_debug.cfg, then the
// environment variable). String creation is far hotter than the HTTP/JSON paths,
// so this stays opt-in and rate-capped.
//
// OUTPUT
//
// Per-allocation/copy lines go to <dll dir>\tarkovaddons_string_copy.log (append,
// UTF-8, rate-capped, wrapped at a secondary global bound):
//
//   string-copy[fastalloc]: len=<N> overrun=<yes|no> caller=GameAssembly+0x<RVA>
//                           src="" dst="..."
//   string-copy[utf16]:     len=<N> overrun=<yes|no> caller=GameAssembly+0x<RVA>
//                           src="..." dst="..."
//
//   * len: the DECLARED length (UTF-16 units). For fastalloc this is ecx, the
//     single argument to FastAllocateString; for utf16 it is edx.
//   * src: a bounded head of the UTF-16 source (utf16 only; fastalloc has none).
//   * dst: a bounded head of the destination string's chars (+0x14). For fastalloc
//     this is the freshly allocated (not yet copied) buffer; for utf16 it is the
//     copied head.
//   * overrun: the length-vs-allocation flag -- yes when the declared UTF-16
//     byte extent ((len+1)*2 from the destination chars pointer) exceeds the
//     committed, unguarded region the string occupies, or the length is
//     sanity-garbage (< 0 or > kMaxStringLen). An overrun line is also emitted
//     loudly to the main log (logger::warn), never deduped away.
//
// TAIL-WATCH (observe-then-watch)
//
// When overrun is flagged, this probe arms a single DR0 hardware write-watchpoint
// (8-byte) on the destination tail `chars + len*2` -- the NUL slot and just past
// it -- so the NEXT UTF-16 write that runs past the declared length traps and the
// sibling vectored handler logs the exact writer RIP (RIP-after-store). This is
// the same observe-then-watch shape as util/klass_clobber.h: it misses the FIRST
// write (the copy already ran inside the trampoline) and catches the NEXT write
// into the same tail. A second opt-in gate TA_DUMP_STRING_COPY_WATCH=1 arms the
// tail on EVERY allocation/copy (aggressive; most-recent string wins) for the
// case where the overrun flag is not yet set when the writer runs.
//
//   NOTE: the tail-watch uses the CPU's DR0 and consumes EXCEPTION_SINGLE_STEP,
//   the same hardware klass_clobber's DR0..DR3 watch owns. Do not run both per
//   thread at once; a string-copy investigation normally runs with
//   TA_CATCH_KLASS_CLOBBER=0.
//
// Observe-only + idempotent: each handler forwards its arguments unchanged and
// returns the trampoline's result; the only side effects are the bounded log
// line, the side-file append, and the optional DR0 tail-watch. The existing
// probes (http_wire, json_traffic_dump, klass_clobber, crash-probe) are untouched.
namespace string_copy_probe {

    // ------------------------------------------------------------- target ----

    // Build 1.3.5.1.48982 (GameDump/135148982). The single allocation chokepoint
    // is String::FastAllocateString's real body: dump.cs labels 0x4599E50
    // FastAllocateString, but that is a 5-byte `jmp 0x65ADE0` thunk, and
    // String.Concat / StringBuilder / JSON call 0x65ADE0 DIRECTLY (Concat at
    // 0x459210A / 0x4592752), bypassing both the thunk and NewUtf16. Resolved via
    // code_body_rva_pre_init (decrypt-gated) exactly like the other guards.
    inline constexpr uintptr_t kFastAllocRva = 0x65ADE0; // String::FastAllocateString/NewSize(int length) -> String*

    // Secondary: the UTF-16 copy (il2cpp_string_new_utf16 = String::NewUtf16).
    // Kept only for its SOURCE read -- Concat does not reach it, but explicit
    // NewUtf16 callers still do. Body: FastAllocateString(0x65ADE0) + memcpy.
    inline constexpr uintptr_t kNewUtf16Rva = 0x66B9E0; // il2cpp_string_new_utf16(const Il2CppChar*, int32_t)

    // ------------------------------------------------------------ bounds ----

    // UTF-16 units of the source/destination head echoed into each log line.
    inline constexpr size_t kHeadUnits = 64;

    // Secondary global bound on the side file (wrapped by truncation).
    inline constexpr uint64_t kSideFileMaxBytes = 8ull * 1024 * 1024;

    // Sanity ceiling on a declared string length (UTF-16 units) before a value is
    // treated as garbage. Real game strings are far below this.
    inline constexpr int32_t kMaxStringLen = 256 * 1024 * 1024;

    // Fast-path floor: allocations at or below this many UTF-16 units skip the
    // heavy tail (extent VirtualQuery + file line + DR0 arming). The corruption
    // strings (URL/JSON payloads) are well above this, so the observation keeps
    // full coverage while the per-call cost stays negligible during load.
    inline constexpr int32_t kFastSkipLen = 4096;

    // Minimum interval between two emitted side-file lines (throttle). String
    // creation is per-frame hot, so this is what keeps the dump from flooding.
    inline constexpr ULONGLONG kLogIntervalMs = 250;

    // ---------------------------------------------------------------- gate ----

    // Default OFF; only an explicit TA_DUMP_STRING_COPY=1 (config file or env) at
    // process start enables this dump. Read once at install(), never on the hot
    // path. debug_gate reads <dll dir>\tarkovaddons_debug.cfg first, then the
    // environment variable.
    inline bool compute_enabled() {
        return debug_gate("TA_DUMP_STRING_COPY");
    }

    // Aggressive tail-watch gate: when set, arm the DR0 tail-watch on EVERY copy
    // (not only when overrun is already flagged).
    inline bool watch_every_copy() {
        return debug_gate("TA_DUMP_STRING_COPY_WATCH");
    }

    // ------------------------------------------------------------ fault-safe ---

    // Is the byte at `addr` readable (committed, not GUARD/NOACCESS)? Used to
    // gate the string-head copies; the __try below is the real backstop.
    inline bool is_readable_byte(uintptr_t addr) {
        if (!addr) return false;
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi)) != sizeof(mbi))
            return false;
        if (mbi.State != MEM_COMMIT) return false;
        if (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
        return true;
    }

    // Fault-safe bounded read of UTF-16 code units at `addr`. Copies min(units,
    // cap_units) units into `buf`; the whole dereference is __try-guarded against
    // crossing into an unmapped page. Returns false and zeroes `copied` on any
    // failure. __try is only legal in a frame that needs no object destruction, so
    // the guarded dereference is isolated in this no-destructor helper (the same
    // shape as crash_probe.h's safe_read / http_wire_probe.h's read_utf16_head).
    inline bool safe_read_u16(uintptr_t addr, size_t cap_units, uint16_t* buf, size_t& copied) {
        copied = 0;
        if (!addr || !buf || cap_units == 0) return false;
        if (!is_readable_byte(addr)) return false;
        __try {
            const uint16_t* p = reinterpret_cast<const uint16_t*>(addr);
            for (size_t i = 0; i < cap_units; ++i) {
                buf[i] = p[i];
                copied = i + 1;
            }
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    // Fault-safe 8-byte read, the same no-destructor __try shape as safe_read_u16.
    // Used by the watchpoint handler to read the first qword of the memory the
    // overrun writes INTO (the next object's klass pointer).
    inline bool safe_read_u64(uintptr_t addr, uintptr_t& out) {
        if (!addr) return false;
        if (!is_readable_byte(addr)) return false;
        __try {
            out = *reinterpret_cast<const uintptr_t*>(addr);
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    // The "length-vs-allocation" overrun check for a destination string: does the
    // declared UTF-16 byte extent ((len+1)*2 from the chars pointer) still fit
    // inside one committed, unguarded region, or is the length sanity-garbage?
    // This is the same VirtualQuery-only safety test http_wire_probe.h uses, so it
    // cannot fault. Returns true when the declared length exceeds the buffer (or
    // is sanity-garbage / unreadable).
    inline bool declared_length_exceeds_buffer(uintptr_t chars, int32_t len) {
        if (len < 0 || len > kMaxStringLen) return true;
        if (!chars || !is_readable_byte(chars)) return true;
        const uint64_t extent = (static_cast<uint64_t>(len) + 1) * 2; // + trailing NUL
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<const void*>(chars), &mbi, sizeof(mbi)) != sizeof(mbi))
            return true;
        if (mbi.State != MEM_COMMIT) return true;
        if (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) return true;
        const uintptr_t region = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        const uintptr_t region_end = region + mbi.RegionSize;
        return chars < region || chars + extent > region_end;
    }

    // Name the calling game frame as "GameAssembly+0x<RVA>", falling back to raw
    // hex when the module base is not yet resolved (the same shape as the other
    // guards). String copies flow only after il2cpp_offsets::init() has set
    // module_base/module_size.
    inline std::string format_return_address(uint64_t ret) {
        const uintptr_t base = reinterpret_cast<uintptr_t>(il2cpp_offsets::module_base);
        const uintptr_t size = static_cast<uintptr_t>(il2cpp_offsets::module_size);
        if (base && size && ret >= base && ret < base + size)
            return std::format("GameAssembly+0x{:X}", ret - base);
        return std::format("0x{:X}", ret);
    }

    // UTF-16 -> UTF-8, bounded. Used for the log head and the side-file line.
    inline void utf16_to_utf8(const uint16_t* src, size_t units, char* dst, size_t dst_cap) {
        if (dst) dst[0] = '\0';
        if (!src || !dst || dst_cap < 2 || units == 0) return;
        if (units > static_cast<size_t>(INT_MAX)) units = static_cast<size_t>(INT_MAX);
        const int n = WideCharToMultiByte(CP_UTF8, 0,
            reinterpret_cast<const wchar_t*>(src), static_cast<int>(units),
            dst, static_cast<int>(dst_cap - 1), nullptr, nullptr);
        if (n <= 0) { dst[0] = '\0'; return; }
        dst[n] = '\0';
    }

    // ---------------------------------------------------------------- state ----

    inline void* (*o_fast_alloc)(int32_t) = nullptr;
    inline SafetyHookInline g_hook_fast_alloc;
    inline void* (*o_new_utf16)(void*, int32_t) = nullptr;
    inline SafetyHookInline g_hook_new_utf16;
    inline bool g_installed = false;
    // Cached at install(); read-only on the hot path so the handler never calls
    // debug_gate (a GetEnvironmentVariableA syscall) per copy.
    inline bool g_watch_every = false;

    // Dedup + throttle state. Atomics: the string path runs on arbitrary game
    // threads.
    inline std::atomic<uint64_t> g_last_sig{0};     // dedup: last logged signature
    inline std::atomic<ULONGLONG> g_last_log_ms{0}; // throttle: last log time
    inline std::atomic<uint64_t> g_suppressed{0};   // throttled since last log

    // Process-wide lock serializing side-file appends.
    inline CRITICAL_SECTION& side_file_cs() {
        static CRITICAL_SECTION cs{};
        static const bool init = [] { InitializeCriticalSection(&cs); return true; }();
        (void)init;
        return cs;
    }

    // 64-bit FNV-1a over a byte span, for the dedup signature.
    inline uint64_t fnv1a(const uint8_t* p, size_t n, uint64_t h = 1469598103934665603ull) {
        for (size_t i = 0; i < n; ++i) {
            h ^= p[i];
            h *= 1099511628211ull;
        }
        return h;
    }

    // The side-file handle (kept open across appends).
    inline HANDLE g_side_file = INVALID_HANDLE_VALUE;

    // Open (or reopen truncated) <dll dir>\tarkovaddons_string_copy.log. Silent on
    // every failure (observe-only). Callers hold side_file_cs().
    inline HANDLE open_side_file(bool truncate) {
        if (king_payload::enabled()) return INVALID_HANDLE_VALUE;
        if (!truncate && g_side_file != INVALID_HANDLE_VALUE)
            return g_side_file;
        if (g_side_file != INVALID_HANDLE_VALUE) {
            CloseHandle(g_side_file);
            g_side_file = INVALID_HANDLE_VALUE;
        }
        const std::string dir = module_paths::dll_directory_utf8();
        if (dir.empty()) return INVALID_HANDLE_VALUE;
        const std::filesystem::path p =
            module_paths::path_from_utf8(dir + "\\tarkovaddons_string_copy.log");
        if (p.empty()) return INVALID_HANDLE_VALUE;
        g_side_file = CreateFileW(p.wstring().c_str(), FILE_APPEND_DATA,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
            truncate ? CREATE_ALWAYS : OPEN_ALWAYS,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        return g_side_file;
    }

    // Shared dedup + rate cap. Returns true when the caller should emit; sets
    // `suppressed` to how many were dropped since the last emit.
    inline bool emit_or_suppress(uint64_t sig, uint64_t& suppressed) {
        const uint64_t last_sig = g_last_sig.load(std::memory_order_relaxed);
        const ULONGLONG last_ms = g_last_log_ms.load(std::memory_order_relaxed);
        const ULONGLONG now = GetTickCount64();
        const bool same = (last_sig == sig);
        const bool too_soon = (last_ms != 0) && (now - last_ms < kLogIntervalMs);
        if (same || too_soon) {
            g_suppressed.fetch_add(1, std::memory_order_relaxed);
            suppressed = 0;
            return false;
        }
        g_last_sig.store(sig, std::memory_order_relaxed);
        g_last_log_ms.store(now, std::memory_order_relaxed);
        suppressed = g_suppressed.exchange(0, std::memory_order_relaxed);
        return true;
    }

    // Append one bounded line to <dll dir>\tarkovaddons_string_copy.log. Runs
    // under side_file_cs(); truncates (wraps) once the secondary global bound is
    // exceeded. Silent on every failure.
    inline void append_line(const char* site, uintptr_t caller, int32_t len, bool overrun,
                            const uint16_t* src, size_t src_units,
                            const uint16_t* dst, size_t dst_units,
                            uint64_t suppressed) {
        EnterCriticalSection(&side_file_cs());

        HANDLE h = g_side_file;
        if (h == INVALID_HANDLE_VALUE) {
            h = open_side_file(/*truncate=*/false);
        } else {
            LARGE_INTEGER sz{};
            if (GetFileSizeEx(h, &sz) && static_cast<uint64_t>(sz.QuadPart) > kSideFileMaxBytes)
                h = open_side_file(/*truncate=*/true); // wrap: truncate and rewrite
        }

        if (h != INVALID_HANDLE_VALUE) {
            char head[1024];
            char src8[kHeadUnits * 3 + 1];
            char dst8[kHeadUnits * 3 + 1];
            utf16_to_utf8(src, src_units, src8, sizeof(src8));
            utf16_to_utf8(dst, dst_units, dst8, sizeof(dst8));
            _snprintf_s(head, sizeof(head), _TRUNCATE,
                "string-copy[%s]: len=%d overrun=%s caller=%s src=\"%s\" dst=\"%s\" suppressed=%llu\r\n",
                site, len, overrun ? "yes" : "no", format_return_address(caller).c_str(),
                src8, dst8, (unsigned long long)suppressed);
            DWORD written = 0;
            WriteFile(h, head, static_cast<DWORD>(std::strlen(head)), &written, nullptr);
            FlushFileBuffers(h);
        }

        LeaveCriticalSection(&side_file_cs());
    }

    // ------------------------------------------------------------- DR0 / DR7 ---

    // DR7 for a single local, write-only, 8-byte watch on DR0: L0 (bit 0),
    // RW0 = 0b01 write (bit 16), LEN0 = 0b11 8-byte (bit 18).
    inline constexpr uintptr_t kDr7Watch0 =
        (1ull << 0) | (1ull << 16) | (3ull << 18);

    // Per-thread armed state (hardware debug registers are per-thread; the same
    // shape as klass_clobber's g_armed). thread_local so the arm and the VEH hit
    // land on the same thread that did the copy.
    inline ThreadLocalBox<bool> g_armed;
    inline ThreadLocalBox<uintptr_t> g_last_tail;

    // Arm a single DR0 write-watchpoint on `tail` for the CURRENT thread. Used for
    // the destination string's `chars + len*2` tail so the next write past the
    // declared length traps. Clears Dr6 (stale status) and records g_last_tail so
    // the VEH can name the exact slot. Best-effort; a failed SetThreadContext is
    // logged once.
    inline bool arm_tail(uintptr_t tail) {
        if (!tail) return false;
        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
        ctx.Dr0 = tail;
        ctx.Dr7 = kDr7Watch0;
        ctx.Dr6 = 0;
        if (!SetThreadContext(GetCurrentThread(), &ctx)) {
            static bool logged = false;
            if (!logged) {
                logged = true;
                logger::warn(std::format(
                    "string-copy: SetThreadContext failed (GetLastError={}); tail-watch NOT armed",
                    (unsigned long)GetLastError()));
            }
            return false;
        }
        g_armed = true;
        g_last_tail = tail;
        return true;
    }

    // Clear the tail-watchpoint so a stale armed address cannot linger after the
    // watched string is collected.
    inline void disarm_tail() {
        if (!g_armed) return;
        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
        ctx.Dr7 = 0;
        ctx.Dr0 = 0;
        ctx.Dr6 = 0;
        SetThreadContext(GetCurrentThread(), &ctx); // best-effort
        g_armed = false;
        g_last_tail = 0;
    }

    // Sibling VEH, installed alongside klass_clobber's. It only consumes
    // EXCEPTION_SINGLE_STEP when (a) WE armed a tail-watch on this thread and (b)
    // DR6's B0 bit says DR0 matched. Every other exception returns CONTINUE_SEARCH
    // untouched. See the NOTE above: do not run this concurrently with
    // klass_clobber's DR0..DR3 watch on the same thread.
    inline LONG CALLBACK vectored_handler(EXCEPTION_POINTERS* info) {
        if (!info || !info->ExceptionRecord || !info->ContextRecord)
            return EXCEPTION_CONTINUE_SEARCH;
        const EXCEPTION_RECORD* rec = info->ExceptionRecord;
        CONTEXT* ctx = info->ContextRecord;
        if (rec->ExceptionCode != EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
        if (!g_armed) return EXCEPTION_CONTINUE_SEARCH;
        if ((ctx->Dr6 & 0x1ull) == 0) return EXCEPTION_CONTINUE_SEARCH; // B0: DR0 matched

        // Data breakpoints are traps: the store has already completed and RIP
        // points at the instruction AFTER it. Re-arm the SAME watchpoint in the
        // restored context so there is no gap between this hit and the next store,
        // and clear Dr6 so the CPU does not re-raise this same hit.
        const uintptr_t rip = static_cast<uintptr_t>(ctx->Rip);
        const uintptr_t tail = g_last_tail;
        ctx->Dr0 = tail;
        ctx->Dr7 = kDr7Watch0;
        ctx->Dr6 = 0;

        char where[96] = {};
        const uintptr_t base = reinterpret_cast<uintptr_t>(il2cpp_offsets::module_base);
        const uintptr_t size = static_cast<uintptr_t>(il2cpp_offsets::module_size);
        if (base && size && rip >= base && rip < base + size) {
            _snprintf_s(where, sizeof(where), _TRUNCATE, "GameAssembly+0x%llX",
                        (unsigned long long)(rip - base));
        } else {
            _snprintf_s(where, sizeof(where), _TRUNCATE, "0x%llX",
                        (unsigned long long)rip);
        }

        // Loud, unconditional, not deduped: this is the exact writer RIP.
        logger::warn(std::format(
            "string-copy: WATCHPOINT HIT: write past declared length into tail 0x{:X} "
            "(chars+len*2); writer RIP after store={} ({}). Re-armed immediately.",
            (unsigned long long)tail, (unsigned long long)rip, where));

        // WHO is the overrun writing INTO? The tail is the byte after the string's
        // NUL, so the first qword there is the next heap object's klass pointer (for
        // an Il2CppObject) or whatever recycled slot begins there. Read it, and if it
        // looks like a class pointer, its name -- so the log names the victim rather
        // than only the writer.
        uintptr_t first = 0;
        char victim[128] = {};
        if (safe_read_u64(tail, first) && first) {
            uintptr_t name_ptr = 0;
            if (safe_read_u64(first + 0x10, name_ptr) && name_ptr) {
                uint16_t name_buf[64] = {};
                size_t name_units = 0;
                if (safe_read_u16(name_ptr + 0x14, 64, name_buf, name_units))
                    utf16_to_utf8(name_buf, name_units, victim, sizeof(victim));
            }
        }
        logger::warn(std::format(
            "string-copy: overrun dest=0x{:X} first_qword=0x{:X} victim=\"{}\"",
            (unsigned long long)tail, (unsigned long long)first, victim));

        return EXCEPTION_CONTINUE_EXECUTION;
    }

    // ---------------------------------------------------------------- handler --

    // The detour for il2cpp_string_new_utf16 (String::NewUtf16, the UTF-16 copy).
    // Observe-only: it reads the SOURCE (rcx) and declared length (edx) BEFORE the
    // trampoline, forwards both arguments unchanged, then reads the RETURNED
    // string's chars (+0x14) / length (+0x10) and logs head + length + caller +
    // the length-vs-allocation overrun flag; on overrun it arms the DR0 tail-watch
    // on chars + len*2 to catch the next writer.
    //
    // __declspec(noinline) is load-bearing: _ReturnAddress() below is hk_new_utf16's
    // OWN return address, i.e. the game's `call il2cpp_string_new_utf16` site.
    // Captured BEFORE o_new_utf16(...) because that call pushes its own return
    // address.
    __declspec(noinline) inline void* hk_new_utf16(void* text, int32_t len) {
        void* creator = _ReturnAddress();
        const uintptr_t rip = reinterpret_cast<uintptr_t>(creator);
        const uintptr_t src = reinterpret_cast<uintptr_t>(text);

        // Bounded head of the SOURCE, read BEFORE the trampoline (the source buffer
        // is the caller's; it is still valid here).
        uint16_t src_buf[kHeadUnits];
        size_t src_units = 0;
        const bool have_src = safe_read_u16(src, kHeadUnits, src_buf, src_units);

        void* result = o_new_utf16 ? o_new_utf16(text, len) : nullptr;
        const uintptr_t str = reinterpret_cast<uintptr_t>(result);

        // Bounded head of the DESTINATION (the copied chars @ +0x14), read AFTER the
        // trampoline. For a healthy copy this equals src for the first len units.
        uint16_t dst_buf[kHeadUnits];
        size_t dst_units = 0;
        const bool have_dst = str
            ? safe_read_u16(str + 0x14, kHeadUnits, dst_buf, dst_units)
            : false;

        // Length-vs-allocation: does the declared length's byte extent fit the
        // destination string's committed buffer (or is the length sanity-garbage)?
        const uintptr_t chars = str ? (str + 0x14) : 0;
        const bool overrun = declared_length_exceeds_buffer(chars, len);

        // Observe-then-watch: arm a DR0 tail-watch on chars + len*2 when the length
        // is already flagged (or when the aggressive watch gate was cached on).
        if (overrun || g_watch_every) {
            const uintptr_t tail = (len >= 0 && static_cast<uint64_t>(len) <= static_cast<uint64_t>(kMaxStringLen))
                ? (chars + (static_cast<uint64_t>(len) * 2))
                : 0;
            if (tail)
                arm_tail(tail);
        }

        // Loud mismatch: the declared length exceeds the destination's committed
        // buffer (or is sanity-garbage). Unconditional, not deduped.
        if (overrun) {
            logger::warn(std::format(
                "string-copy: OVERRUN len={} caller={} -- declared UTF-16 length "
                "exceeds the destination string's committed buffer (length-vs-allocation)",
                len, format_return_address(rip)));
        }

        // Dedup + rate-capped side-file line. The signature folds length, caller,
        // overrun, and the first 32 units of the source, so a repeated value (or a
        // second value inside the window) is suppressed and the next line reports
        // how many were dropped.
        uint8_t sig_buf[1 + 4 + 8 + 32 * 2] = {};
        size_t sig_i = 0;
        sig_buf[sig_i++] = static_cast<uint8_t>(overrun ? 1 : 0);
        for (int b = 0; b < 4; ++b) sig_buf[sig_i++] = static_cast<uint8_t>((static_cast<uint32_t>(len) >> (b * 8)) & 0xFF);
        for (int b = 0; b < 8; ++b) sig_buf[sig_i++] = static_cast<uint8_t>((rip >> (b * 8)) & 0xFF);
        const size_t head_n = (have_src && src_units < 32) ? src_units : 32;
        for (size_t i = 0; i < head_n && sig_i < sizeof(sig_buf); ++i) {
            sig_buf[sig_i++] = static_cast<uint8_t>(src_buf[i] & 0xFF);
            sig_buf[sig_i++] = static_cast<uint8_t>((src_buf[i] >> 8) & 0xFF);
        }

        uint64_t suppressed = 0;
        if (emit_or_suppress(fnv1a(sig_buf, sig_i), suppressed)) {
            append_line("utf16", rip, len, overrun,
                        have_src ? src_buf : nullptr, src_units,
                        have_dst ? dst_buf : nullptr, dst_units,
                        suppressed);
        }

        return result;
    }

    // The detour for String::FastAllocateString / String::NewSize (0x65ADE0), the
    // single allocator every Concat / StringBuilder / JSON / NewUtf16 path funnels
    // through. Observe-only: it records the DECLARED length (ecx, the only arg)
    // and the caller, calls the trampoline, then reads the returned string's
    // chars (+0x14) and flags an overrun when the declared length's byte extent
    // exceeds the committed buffer (or the length is sanity-garbage). It cannot
    // read the copied bytes -- the copy runs in the caller AFTER this returns --
    // so the DR0 tail-watch on chars + len*2 is what catches a writer running past
    // the declared length.
    //
    // __declspec(noinline) is load-bearing, same as hk_new_utf16: _ReturnAddress()
    // is the caller of 0x65ADE0 (e.g. String.Concat's `call 0x65ADE0` site).
    __declspec(noinline) inline void* hk_fast_alloc(int length) {
        void* creator = _ReturnAddress();
        const uintptr_t rip = reinterpret_cast<uintptr_t>(creator);

        // A garbage declared length (negative, or > 256 MiB) is the primary signal
        // AND it usually makes the allocation throw (OutOfMemory) inside the
        // trampoline. Record it BEFORE the trampoline so the unwind cannot lose it:
        // the loud warn and the side-file line are both emitted unconditionally.
        const bool len_sanity_bad = (length < 0 || length > kMaxStringLen);
        if (len_sanity_bad) {
            logger::warn(std::format(
                "string-copy: OVERRUN len={} caller={} -- FastAllocateString declared "
                "length is sanity-garbage",
                length, format_return_address(rip)));
            append_line("fastalloc", rip, length, /*overrun=*/true,
                        nullptr, 0, nullptr, 0, /*suppressed=*/0);
        }

        void* result = o_fast_alloc ? o_fast_alloc(length) : nullptr;

        // FAST PATH. FastAllocateString is the chokepoint for EVERY managed string
        // (Concat, StringBuilder, SerializeObject, NewUtf16...), i.e. millions of
        // calls during load. The heavy tail below (VirtualQuery extent check + the
        // file line + DR0 arming) must not run per-call: the corruption strings are
        // large (URL/JSON payloads, hundreds of KB), so skip everything for sane
        // short allocations and only observe the large ones. The result is returned
        // unchanged in both paths.
        if (length <= kFastSkipLen && !g_watch_every)
            return result;

        const uintptr_t str = reinterpret_cast<uintptr_t>(result);

        // Bounded head of the DESTINATION (the freshly allocated chars @ +0x14).
        // Only the NUL terminator at chars[length] is written yet; the rest is
        // GC-zeroed or recycled memory. Bound by the declared length so a short
        // string never reads past its own chars.
        uint16_t dst_buf[kHeadUnits];
        size_t dst_units = 0;
        const size_t dst_cap = (length > 0 && static_cast<uint64_t>(length) < kHeadUnits)
            ? static_cast<size_t>(length) : kHeadUnits;
        const bool have_dst = str
            ? safe_read_u16(str + 0x14, dst_cap, dst_buf, dst_units)
            : false;

        // Length-vs-allocation (extent only; the sanity-garbage half was handled
        // above and would have thrown). A sane length that still does not fit the
        // destination's committed region is the extent overrun.
        const uintptr_t chars = str ? (str + 0x14) : 0;
        const bool overrun = declared_length_exceeds_buffer(chars, length);

        // Observe-then-watch: arm a DR0 tail-watch on chars + len*2 when the length
        // is already flagged (or when the aggressive watch gate was cached on).
        if (overrun || g_watch_every) {
            const uintptr_t tail = (length >= 0 && static_cast<uint64_t>(length) <= static_cast<uint64_t>(kMaxStringLen))
                ? (chars + (static_cast<uint64_t>(length) * 2))
                : 0;
            if (tail)
                arm_tail(tail);
        }

        if (overrun) {
            logger::warn(std::format(
                "string-copy: OVERRUN len={} caller={} -- FastAllocateString declared "
                "length exceeds the destination string's committed buffer",
                length, format_return_address(rip)));
        }

        // Dedup + rate-capped side-file line. The signature folds length, caller,
        // and overrun (no source exists at the allocation point).
        uint8_t sig_buf[1 + 4 + 8] = {};
        size_t sig_i = 0;
        sig_buf[sig_i++] = static_cast<uint8_t>(overrun ? 1 : 0);
        for (int b = 0; b < 4; ++b) sig_buf[sig_i++] = static_cast<uint8_t>((static_cast<uint32_t>(length) >> (b * 8)) & 0xFF);
        for (int b = 0; b < 8; ++b) sig_buf[sig_i++] = static_cast<uint8_t>((rip >> (b * 8)) & 0xFF);

        uint64_t suppressed = 0;
        if (emit_or_suppress(fnv1a(sig_buf, sig_i), suppressed)) {
            append_line("fastalloc", rip, length, overrun,
                        nullptr, 0,
                        have_dst ? dst_buf : nullptr, dst_units,
                        suppressed);
        }

        return result;
    }

    // ---------------------------------------------------------------- install --

    // Install once, idempotently, at boot. Resolves both hook bodies via
    // code_body_rva_pre_init (decrypt-gated module base + RVA), the same resolver
    // as http_wire_probe / json_traffic_dump. The PRIMARY is
    // FastAllocateString/NewSize (0x65ADE0, the allocation every Concat/StringBuilder/
    // JSON path funnels through); NewUtf16 (0x66B9E0) is a SECONDARY kept only for
    // its UTF-16 SOURCE read and is best-effort (its failure does not take the
    // primary down). StartDisabled so each trampoline is captured before any caller
    // can reach its handler. Fails closed: a 0 primary body or failed primary hook
    // leaves the probe off (the VEH is only installed once the primary landed).
    inline void install() {
        if (g_installed)
            return;

        if (!compute_enabled()) {
            logger::info("string-copy probe DISABLED (TA_DUMP_STRING_COPY != 1); "
                "the IL2CPP string allocation/copy is not observed");
            return;
        }

        g_watch_every = watch_every_copy(); // cached once, read-only on the hot path

        bool primary_ok = false;

        // Primary: String::FastAllocateString / String::NewSize (the allocator).
        {
            const uintptr_t body = il2cpp_offsets::code_body_rva_pre_init(kFastAllocRva);
            if (!body) {
                logger::warn(std::format(
                    "string-copy probe FAILED (no FastAllocateString body at 0x{:X})", kFastAllocRva));
            } else {
                auto created = safetyhook::InlineHook::create(
                    reinterpret_cast<void*>(body),
                    reinterpret_cast<void*>(&hk_fast_alloc),
                    safetyhook::InlineHook::StartDisabled);
                if (!created) {
                    logger::warn("string-copy probe FAILED (FastAllocateString inline hook)");
                } else {
                    o_fast_alloc = created->original<void* (*)(int32_t)>();
                    g_hook_fast_alloc = std::move(*created);
                    if (!g_hook_fast_alloc.enable()) {
                        logger::warn("string-copy probe FAILED (FastAllocateString enable)");
                    } else {
                        primary_ok = true;
                        logger::info(std::format(
                            "string-copy probe installed on String::FastAllocateString/NewSize "
                            "(RVA 0x{:X}, the allocator Concat/StringBuilder/JSON funnel through)",
                            kFastAllocRva));
                    }
                }
            }
        }

        // Secondary (best-effort): NewUtf16, kept only for its UTF-16 SOURCE read.
        {
            const uintptr_t body = il2cpp_offsets::code_body_rva_pre_init(kNewUtf16Rva);
            if (!body) {
                logger::warn(std::format(
                    "string-copy probe: NewUtf16 secondary unavailable at 0x{:X}", kNewUtf16Rva));
            } else {
                auto created = safetyhook::InlineHook::create(
                    reinterpret_cast<void*>(body),
                    reinterpret_cast<void*>(&hk_new_utf16),
                    safetyhook::InlineHook::StartDisabled);
                if (!created) {
                    logger::warn("string-copy probe: NewUtf16 secondary hook failed");
                } else {
                    o_new_utf16 = created->original<void* (*)(void*, int32_t)>();
                    g_hook_new_utf16 = std::move(*created);
                    if (!g_hook_new_utf16.enable()) {
                        logger::warn("string-copy probe: NewUtf16 secondary enable failed");
                    } else {
                        logger::info(std::format(
                            "string-copy probe: NewUtf16 secondary installed (RVA 0x{:X})",
                            kNewUtf16Rva));
                    }
                }
            }
        }

        if (!primary_ok) {
            logger::warn("string-copy probe FAILED (primary FastAllocateString hook did not land); "
                "the string copy is not observed");
            return;
        }

        AddVectoredExceptionHandler(1, vectored_handler);

        g_installed = true;
        logger::info(std::format(
            "string-copy probe active; gate TA_DUMP_STRING_COPY, side file "
            "tarkovaddons_string_copy.log, head cap {} UTF-16 units, DR0 tail-watch {}",
            kHeadUnits, g_watch_every ? "on every copy" : "on overrun"));
    }

} // namespace string_copy_probe
