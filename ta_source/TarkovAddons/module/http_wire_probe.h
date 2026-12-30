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
#include "../../external/safetyhook/safetyhook.hpp"

// http_wire_probe.h -- observe-only probe on the HTTP request-string build.
//
// The open question: UTF-16 fragments ("gw-pve", "rkov.ru", "repeatalbeQuests",
// "hand", "3k6") land contiguously across Il2CppClass fields 0x58->0xB0, and the
// JSON dump does NOT match that text. This build's client<->server transport is
// HTTP, not Ws: json_traffic_dump (JsonConvert.SerializeObject/DeserializeObject)
// fires while the Ws wire encoder (WsWireProtocol.Encode) never does. So the
// corrupting write is a contiguous UTF-16 string write sourced from the HTTP
// request-string build -- the URL the game assembles per request.
//
// The request string is built by EFT.EftClientBackendSession request methods via
// String.Concat(BackendUrls.Main, "/client/<endpoint>") (dump.cs
// EftClientBackendSession, e.g. <EFT.IQuestSession.GetDailyQuests>b__126_0), and
// the concrete choke point that sees the FULL assembled URL/request string is the
// UnityWebRequest setter the game routes every request through:
//
//   UnityEngine.Networking.UnityWebRequest.set_url(string value)  RVA 0x594DC00
//       public void set_url(string value) { }   // dump.cs TypeDefIndex 31629
//       // RVA: 0x594DC00 Offset: 0x594C600 VA: 0x18594DC00
//       Native signature: void set_url(UnityWebRequest* this, Il2CppString* value)
//           rcx = the UnityWebRequest managed object (m_UploadHandler @ 0x20),
//           rdx = the URL Il2CppString* `value` -- the FULL request string.
//
// The RVA is recorded in the compatibility manifest under the native symbol
// `unitywebrequest_set_url` (compatibility/profiles/1.3.5.1.48982/manifest.json)
// and resolved BY NAME at install (active_profile.find) with a compile-time
// fallback so a no-profile boot never regresses -- the same "name-resolve, don't
// hardcode an RVA without a manifest entry" shape as unity6_body::addr.
//
// GATE
//
// Default OFF (opt-in): only an explicit TA_DUMP_HTTP_WIRE=1 at process start
// enables this dump (debug_gate: <dll dir>\tarkovaddons_debug.cfg, then the
// environment variable). It writes the game's request URLs to disk, so it must be
// asked for, unlike the opt-out json_traffic_dump.
//
// OUTPUT
//
// One main-log line per set_url call (bounded, deduped, rate-capped):
//
//   http-wire: set_url len=<UTF-16 units> overrun=<yes|no> upload=<present|absent|?>
//              caller=GameAssembly+0x<RVA> head="..." body=<file|skipped>
//              suppressed=<N>
//
//   * head: first kHeadUnits=128 UTF-16 units of the URL, UTF-8 encoded.
//   * len: the string's declared length at +0x10 (UTF-16 units, NUL excluded).
//   * overrun: the "length-vs-allocation" flag -- yes when the declared length's
//     byte extent ((length+1)*2 from the chars pointer at +0x14) exceeds the
//     committed, unguarded memory region the string object occupies, or the
//     length is sanity-garbage (> kMaxStringLen). That is the signature of a
//     UTF-16 write that overflowed into/out of the string and clobbered its
//     length field, so an overrun line is also emitted loudly (logger::warn).
//   * upload: whether the UnityWebRequest carries an UploadHandler
//     (thiz->m_UploadHandler @ 0x20 != null) -- a cheap request-body presence
//     hint. The handler's data length is NOT dereferenced (observe-only).
//   * body=file|skipped: whether the full URL was appended to the side file.
//
//   FULL URL -> <dll dir>\tarkovaddons_http_wire.log (append, UTF-8, capped
//   per-URL at kBodyMaxUnits=8 KiB, wrapped by truncation at a secondary 8 MiB
//   global bound). A URL longer than the cap is never dumped; its main line still
//   carries head + length + overrun + caller.
//
// Observe-only + idempotent: the handler forwards its arguments unchanged and
// returns the trampoline's result; the only side effects are the bounded log
// line and the side-file append. json_traffic_dump.h and the other guards are
// untouched.
namespace http_wire_probe {

    // ------------------------------------------------------------- target ----

    // Build 1.3.5.1.48982 (GameDump/135148982). set_url is code in GameAssembly's
    // .text, ciphertext until the whole-image decrypt, so install() resolves it
    // via code_body_rva_pre_init (decrypt-gated) exactly like the other guards.
    inline constexpr uintptr_t kSetUrlRva    = 0x594DC00; // UnityEngine.Networking.UnityWebRequest.set_url(string)
    inline constexpr const char* kSetUrlSymbol = "unitywebrequest_set_url";

    // UnityWebRequest managed field (dump.cs): m_UploadHandler @ 0x20.
    inline constexpr uintptr_t kUploadHandlerOffset = 0x20;

    // ------------------------------------------------------------ bounds ----

    // UTF-16 units of the string head echoed into the main log line.
    inline constexpr size_t kHeadUnits = 128;

    // Per-URL cap on the side-file body dump: a URL longer than this is NOT
    // written to the side file (its main-log line still carries head + length +
    // overrun + caller).
    inline constexpr size_t kBodyMaxUnits = 8 * 1024;

    // Secondary global bound on the side file (wrapped by truncation).
    inline constexpr uint64_t kSideFileMaxBytes = 8ull * 1024 * 1024;

    // Sanity ceiling on a reported string length (UTF-16 units) before a value is
    // treated as garbage. Real URLs are far below this.
    inline constexpr int32_t kMaxStringLen = 256 * 1024 * 1024;

    // Minimum interval between two emitted log lines (throttle). HTTP traffic is
    // bursty, not per-frame.
    inline constexpr ULONGLONG kLogIntervalMs = 250;

    // ---------------------------------------------------------------- gate ----

    // Default OFF; only an explicit TA_DUMP_HTTP_WIRE=1 (config file or env) at
    // process start enables this dump. Read once at install(), never on the hot
    // path. debug_gate reads <dll dir>\tarkovaddons_debug.cfg first, then the
    // environment variable, so the gate fires without env inheritance.
    inline bool compute_enabled() {
        return debug_gate("TA_DUMP_HTTP_WIRE");
    }

    // ------------------------------------------------------------ fault-safe ---

    // Is the byte at `addr` readable (committed, not GUARD/NOACCESS)? Used to
    // gate the string-head / object-field copies; the __try below is the real
    // backstop.
    inline bool is_readable_byte(uintptr_t addr) {
        if (!addr) return false;
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi)) != sizeof(mbi))
            return false;
        if (mbi.State != MEM_COMMIT) return false;
        if (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
        return true;
    }

    // Fault-safe bounded read of an Il2CppString's UTF-16 code units.
    //
    // Il2CppString layout (vendored il2cpp-object-internals.h): Il2CppObject
    // (klass @0, monitor @8, 16 bytes) then `int32_t length` @ 0x10 then
    // `Il2CppChar chars[]` @ 0x14. `length` counts UTF-16 units EXCLUDING the
    // trailing NUL. Copies min(length, cap_units) units into `buf` and stores the
    // real length in `out_len`. `length` may be garbage-huge, so the copy is
    // capped at cap_units (never `length`) and the whole dereference is
    // __try-guarded. On any failure returns false and leaves out_len = 0. __try
    // is only legal in a frame that needs no object destruction, so the guarded
    // dereference is isolated in this no-destructor helper (the same shape as
    // crash_probe.h's safe_read and json_traffic_dump.h's read_utf16).
    inline bool read_utf16_head(uintptr_t str, int32_t& out_len, uint16_t* buf, size_t cap_units) {
        out_len = 0;
        if (!str || !buf || cap_units == 0) return false;
        if (!is_readable_byte(str)) return false;
        __try {
            const int32_t len = *reinterpret_cast<const int32_t*>(str + 0x10);
            if (len < 0 || len > kMaxStringLen) return false;
            out_len = len;
            const uint16_t* chars = reinterpret_cast<const uint16_t*>(str + 0x14);
            const size_t n = (static_cast<size_t>(len) < cap_units)
                                 ? static_cast<size_t>(len) : cap_units;
            for (size_t i = 0; i < n; ++i) buf[i] = chars[i];
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            out_len = 0;
            return false;
        }
    }

    // Fault-safe read of one managed-object pointer slot (used for
    // thiz->m_UploadHandler @ 0x20). __try-guarded, no destructors in frame.
    inline bool read_ptr(uintptr_t addr, uintptr_t& out) {
        out = 0;
        if (!addr || !is_readable_byte(addr)) return false;
        __try {
            out = *reinterpret_cast<const uintptr_t*>(addr);
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            out = 0;
            return false;
        }
    }

    // The "length-vs-allocation" overrun check. An Il2CppString allocates its
    // chars buffer at +0x14 with `length + 1` UTF-16 units (the trailing NUL is
    // included). When the contiguous UTF-16 request-string write overflows it
    // clobbers the string's own `length` field (or a stale length is used), the
    // declared `length` no longer fits the object's committed allocation. This
    // reads the RAW length field (+0x10) itself -- fault-safe, independent of
    // read_utf16_head's sanity filter, which would mask a garbage length as 0 --
    // and asks whether the declared byte extent ((length+1)*2 from the chars
    // pointer at +0x14) still fits inside one committed, unguarded region; that
    // is the same VirtualQuery-only safety test crash_probe.h uses, so it cannot
    // fault. Returns true when the declared length exceeds the buffer (or is
    // sanity-garbage / unreadable).
    inline bool declared_length_exceeds_buffer(uintptr_t str) {
        if (!str || !is_readable_byte(str)) return true;
        int32_t len = 0;
        __try {
            len = *reinterpret_cast<const int32_t*>(str + 0x10);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return true; // header unreadable -> treat as garbage/overrun
        }
        if (len < 0 || len > kMaxStringLen) return true;
        const uintptr_t chars = str + 0x14;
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
    // guards). HTTP traffic only flows after il2cpp_offsets::init() has set
    // module_base/module_size.
    inline std::string format_return_address(uint64_t ret) {
        const uintptr_t base = reinterpret_cast<uintptr_t>(il2cpp_offsets::module_base);
        const uintptr_t size = static_cast<uintptr_t>(il2cpp_offsets::module_size);
        if (base && size && ret >= base && ret < base + size)
            return std::format("GameAssembly+0x{:X}", ret - base);
        return std::format("0x{:X}", ret);
    }

    // UTF-16 -> UTF-8, bounded. Used for the log head and the side-file body.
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

    inline void (*o_set_url)(void*, void*) = nullptr;
    inline SafetyHookInline g_hook_set_url;
    inline bool g_installed = false;

    // Dedup + throttle state. Atomics: the HTTP path runs on arbitrary game
    // threads (network / worker threads).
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

    // Open (or reopen truncated) <dll dir>\tarkovaddons_http_wire.log. Silent on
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
            module_paths::path_from_utf8(dir + "\\tarkovaddons_http_wire.log");
        if (p.empty()) return INVALID_HANDLE_VALUE;
        g_side_file = CreateFileW(p.wstring().c_str(), FILE_APPEND_DATA,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
            truncate ? CREATE_ALWAYS : OPEN_ALWAYS,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        return g_side_file;
    }

    // Shared dedup + rate cap. `sig` folds lengths and caller so a repeated value
    // (or a second value inside the window) is suppressed and the next emitted
    // line reports how many were dropped -- the same shape as json_traffic_dump.
    // Returns true when the caller should emit; sets `suppressed` to how many
    // were dropped since the last emit.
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

    // Append the full URL string to <dll dir>\tarkovaddons_http_wire.log as UTF-8.
    // Runs under side_file_cs(); truncates (wraps) once the secondary global bound
    // is exceeded. Called only when units <= kBodyMaxUnits. Silent on every failure.
    inline void append_url(uintptr_t caller, int32_t len, const uint16_t* buf, size_t units) {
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
            char hdr[160];
            _snprintf_s(hdr, sizeof(hdr), _TRUNCATE,
                "\n===== http-wire url len=%d caller=%s =====\n",
                len, format_return_address(caller).c_str());
            DWORD written = 0;
            WriteFile(h, hdr, static_cast<DWORD>(std::strlen(hdr)), &written, nullptr);

            // Convert to UTF-8 in one bounded pass (<= 3 bytes per unit). Low-rate
            // path, so the ~24 KB stack buffer is fine on game threads.
            char utf8[kBodyMaxUnits * 3 + 1];
            utf16_to_utf8(buf, units, utf8, sizeof(utf8));
            WriteFile(h, utf8, static_cast<DWORD>(std::strlen(utf8)), &written, nullptr);
            WriteFile(h, "\n", 1, &written, nullptr);
        }

        LeaveCriticalSection(&side_file_cs());
    }

    // ---------------------------------------------------------------- handler --

    // The detour for UnityEngine.Networking.UnityWebRequest.set_url(string).
    // Observe-only: it reads the URL string (rdx) BEFORE the trampoline, forwards
    // both arguments unchanged, and never inspects the (void) result. It compares
    // the string's declared length against its committed buffer (length-vs-
    // allocation) and logs the full URL head + length + caller + overrun flag.
    //
    // __declspec(noinline) is load-bearing: _ReturnAddress() below is hk_set_url's
    // OWN return address, i.e. the game's `call set_url` site. Captured BEFORE
    // o_set_url(...) because that call pushes its own return address.
    __declspec(noinline) inline void hk_set_url(void* thiz, void* value) {
        void* creator = _ReturnAddress();
        const uintptr_t rip = reinterpret_cast<uintptr_t>(creator);
        const uintptr_t str = reinterpret_cast<uintptr_t>(value);

        uint16_t buf[kBodyMaxUnits];
        int32_t len = 0;
        const bool have_str = read_utf16_head(str, len, buf, kBodyMaxUnits);

        // length-vs-allocation: does the declared length exceed the committed
        // buffer the string object occupies? (Or is the length sanity-garbage?)
        const bool overrun = declared_length_exceeds_buffer(str);

        // Cheap request-body presence hint: thiz->m_UploadHandler @ 0x20.
        uintptr_t upload = 0;
        const bool have_upload = read_ptr(reinterpret_cast<uintptr_t>(thiz) + kUploadHandlerOffset, upload);

        uint8_t sig_buf[1 + 1 + 4 + 8 + 32 * 2] = {};
        size_t sig_i = 0;
        sig_buf[sig_i++] = 0xEE; // set_url kind
        sig_buf[sig_i++] = static_cast<uint8_t>(overrun ? 1 : 0);
        for (int b = 0; b < 4; ++b) sig_buf[sig_i++] = static_cast<uint8_t>((static_cast<uint32_t>(len) >> (b * 8)) & 0xFF);
        for (int b = 0; b < 8; ++b) sig_buf[sig_i++] = static_cast<uint8_t>((rip >> (b * 8)) & 0xFF);
        const size_t head_n = (static_cast<size_t>(len) < kHeadUnits)
                                  ? static_cast<size_t>(len) : kHeadUnits;
        for (size_t i = 0; i < head_n && sig_i < sizeof(sig_buf); ++i) {
            sig_buf[sig_i++] = static_cast<uint8_t>(buf[i] & 0xFF);
            sig_buf[sig_i++] = static_cast<uint8_t>((buf[i] >> 8) & 0xFF);
        }

        // Loud mismatch: the declared length exceeds the object's committed
        // buffer (or is sanity-garbage). Unconditional, not deduped -- the same
        // shape as json_traffic_dump's per-payload INFO line.
        if (overrun) {
            logger::warn(std::format(
                "http-wire: OVERRUN len={} caller={} -- declared UTF-16 length "
                "exceeds the string's committed buffer (length-vs-allocation)",
                have_str ? len : -1, format_return_address(rip)));
        }

        uint64_t suppressed = 0;
        if (emit_or_suppress(fnv1a(sig_buf, sig_i), suppressed)) {
            char head[kHeadUnits * 3 + 1];
            utf16_to_utf8(have_str ? buf : nullptr,
                          (static_cast<size_t>(len) < kHeadUnits) ? static_cast<size_t>(len) : kHeadUnits,
                          head, sizeof(head));

            const bool body_written = have_str && (static_cast<size_t>(len) <= kBodyMaxUnits);

            logger::info(std::format(
                "http-wire: set_url len={} overrun={} upload={} caller={} "
                "head=\"{}\" body={} suppressed={}",
                have_str ? len : -1,
                overrun ? "yes" : "no",
                have_upload ? (upload ? "present" : "absent") : "?",
                format_return_address(rip),
                have_str ? head : "?",
                body_written ? "file" : "skipped",
                suppressed));

            if (body_written)
                append_url(rip, len, buf, static_cast<size_t>(len));
        }

        if (o_set_url)
            o_set_url(thiz, value);
    }

    // ---------------------------------------------------------------- install --

    // Install once, idempotently, at boot. Resolves the set_url body BY NAME from
    // the compatibility manifest (falling back to the compile-time RVA when the
    // profile is absent), then base+rva via code_body_rva_pre_init (decrypt-gated),
    // the same resolver as json_traffic_dump. StartDisabled so the
    // trampoline is captured before any caller can reach the handler. Fails closed:
    // a 0 body or a failed hook leaves the URL side unlogged.
    inline void install() {
        if (g_installed)
            return;

        if (!compute_enabled()) {
            logger::info("http-wire probe DISABLED (TA_DUMP_HTTP_WIRE != 1); "
                "the HTTP request string is not observed");
            return;
        }

        // Name-resolve the RVA: prefer the manifest's `unitywebrequest_set_url`
        // native-symbol rva, fall back to the compile-time constant (a no-profile
        // or older-profile boot must never regress).
        uintptr_t rva = kSetUrlRva;
        if (il2cpp_offsets::active_profile_loaded) {
            if (const auto* sym = il2cpp_offsets::active_profile.find(kSetUrlSymbol)) {
                if (sym->rva && *sym->rva < il2cpp_offsets::module_size)
                    rva = *sym->rva;
            }
        }

        const uintptr_t body = il2cpp_offsets::code_body_rva_pre_init(rva);
        if (!body) {
            logger::warn(std::format(
                "http-wire probe FAILED (no UnityWebRequest.set_url body at 0x{:X})", rva));
            return;
        }

        auto created = safetyhook::InlineHook::create(
            reinterpret_cast<void*>(body),
            reinterpret_cast<void*>(&hk_set_url),
            safetyhook::InlineHook::StartDisabled);
        if (!created) {
            logger::warn("http-wire probe FAILED (set_url inline hook)");
            return;
        }

        o_set_url = created->original<void (*)(void*, void*)>();
        g_hook_set_url = std::move(*created);
        if (!g_hook_set_url.enable()) {
            logger::warn("http-wire probe FAILED (set_url enable)");
            return;
        }

        g_installed = true;
        logger::info(std::format(
            "http-wire probe installed on UnityEngine.Networking.UnityWebRequest.set_url(string) "
            "(RVA 0x{:X}); gate TA_DUMP_HTTP_WIRE, side file tarkovaddons_http_wire.log, "
            "per-URL cap {} UTF-16 units",
            rva, kBodyMaxUnits));
    }

} // namespace http_wire_probe
