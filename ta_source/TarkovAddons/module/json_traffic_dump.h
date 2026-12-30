#pragma once

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <format>
#include <string>
#include <windows.h>
#include <intrin.h>   // _ReturnAddress
#include "../il2cpp/il2cpp_offsets.h"
#include "../util/logger.h"
#include "../util/debug_gate.h"
#include "../../shared/module_paths.h"
#include "../../external/safetyhook/safetyhook.hpp"

// json_traffic_dump.h -- observe-only hooks on the client<->server JSON path.
//
// The open question: UTF-16 JSON fragments ("d\":t", "itm", "early", "sc",
// "rkov.ru/") land inside Il2CppClass / Il2CppTypeDefinition fields. The lead
// traced the WRITE side to the client<->server JSON serializer
// (WsRequest.SerializeWireDataAsync -> JsonExtensions.ToJson<T> -> a UTF-16
// Il2CppString) and wants to SEE the JSON on both sides of that exchange.
//
// Two hooks, both decrypt-gated RVA resolves (the same shape as
// types_inflation_guard / sc_position_guard):
//
//   SERIALIZE (outbound, us->server):
//     JsonConvert.SerializeObject(object, JsonConverter[]) -- the NON-generic
//     producer -- RVA 0x487B200 (build 1.3.5.1.48982 / GameDump/135148982).
//     Native signature (verified against GameAssembly_decrypted.dll):
//
//         Il2CppString* SerializeObject(void* obj, Il2CppArray* converters)
//           rcx = obj (the value; the WsRequestJson / DTO case), rdx = the
//                 JsonConverter[] array ([rdx+0x18] is its max_length),
//           rax = the serialized JSON string.
//
//     This is the SHARED choke point every JsonExtensions.ToJson<T>
//     instantiation reaches: the generic ToJson body extracts T's converters,
//     then tail-jmps here (`jmp 0x487B200`), so one hook on this non-generic
//     entry captures every ToJson<T> regardless of T. The old hook sat on a
//     single ToJson<T> generic instantiation (ToJson<FilterRule> @ 0x2BB89F0)
//     and therefore missed the WsRequestJson telemetry -- a DIFFERENT
//     instantiation. SerializeObject itself tail-jmps into the worker
//     (0x487B6A0) that builds the string, so reading rax after the trampoline
//     call captures the exact JSON. The caller frame is still the game's
//     `call ToJson` site (WsRequest.<SerializeWireDataAsync>d__49 etc.)
//     because ToJson reaches this entry via a tail-jmp, which pushes no extra
//     return address.
//
//   DESERIALIZE (inbound, server->us):
//     JsonConvert.DeserializeObject(string value, Type type,
//                                   JsonConverter[] converters), RVA 0x487BAD0.
//     Native signature (verified):
//
//         void* DeserializeObject(Il2CppString* value, void* type,
//                                 Il2CppArray* converters)
//           rcx = the JSON string (read at entry, no return to wait for),
//           rdx = System.Type, r8 = converters.
//
//     This is the non-generic Newtonsoft choke point the game's
//     JsonExtensions.ParseJsonTo<T> calls (verified from the ISIL dump:
//     `call 0x7FF92859BAD0` with rcx=json, rdx=Type, r8=converters), so it
//     captures every deserialize the game routes through ParseJsonTo as well
//     as direct JsonConvert.DeserializeObject callers. rcx is the string, so
//     the handler reads it BEFORE the trampoline.
//
// GATE
//
// Opt-in diagnostic (default OFF on a fresh install; TA_DUMP_JSON_TRAFFIC=1
// enables): it logs the payload head + length + origin/endpoint to the main
// log and, when the body is small, appends the FULL body to a side file -- see below.
//
// OUTPUT
//
// One main-log line per payload (bounded, deduped, rate-capped):
//
//   json-traffic: us->server,<endpoint> len=<N> caller=GameAssembly+0x<RVA>
//                 head="..." body=file|skipped suppressed=<N>
//   json-traffic: server,<endpoint>->us len=<N> caller=GameAssembly+0x<RVA>
//                 head="..." body=file|skipped suppressed=<N>
//
//   * head: first 256 UTF-16 units, UTF-8-encoded, __try-guarded.
//   * endpoint: the server address / request endpoint extracted best-effort
//     FROM THE JSON TEXT itself (a "scheme://host/path" URL, else the
//     "method" / "Method" key's value, else a bare "rkov.ru" /
//     "escapefromtarkov.ru" host fragment). Extracting it from the payload
//     string is the only fault-safe source -- reading the serialized object's
//     Method/params fields or EFTBackendSettings.BackendUrl would require
//     dereferencing arbitrary managed objects, which an observe-only hook
//     must not do. No endpoint found -> the ",<endpoint>" part is empty.
//   * body=file|skipped: whether the full body was written to the side file.
//
//   FULL body -> <dll dir>\tarkovaddons_json_traffic.log (append). Bodies are
//   capped PER-PAYLOAD (skip bodies longer than kBodyMaxUnits = 16K UTF-16
//   units), not by a global 8 MB that a single 32 MB items.json would fill
//   instantly. A modest 8 MB global wrap is kept only as a secondary bound
//   for the many-small-payloads case. Big bodies are never dumped; the main
//   log still carries head+length+origin+endpoint for them.
//
// Observe-only + idempotent: every handler forwards its arguments unchanged
// and returns the trampoline's result; the only side effects are the bounded
// log line and the side-file append. The existing guards (types_inflation,
// klass_clobber, crash-probe cases) are untouched.
namespace json_traffic_dump {

    // ------------------------------------------------------------- RVAs -----

    // Build 1.3.5.1.48982 (GameDump/135148982). Both are code in GameAssembly's
    // .text, ciphertext until the whole-image decrypt, so install() resolves them
    // via code_body_rva_pre_init (decrypt-gated) exactly like the other guards.
    inline constexpr uintptr_t kSerializeRva   = 0x487B200; // JsonConvert.SerializeObject(object, JsonConverter[])
    inline constexpr uintptr_t kDeserializeRva = 0x487BAD0; // JsonConvert.DeserializeObject(string,Type,JsonConverter[])

    // ------------------------------------------------------------ bounds ----

    // UTF-16 units of the string head echoed into the main log line.
    inline constexpr size_t kHeadUnits = 256;

    // Read window (UTF-16 units) for the endpoint scan AND the per-payload body
    // cap: a body longer than this is NOT written to the side file (its main-log
    // line still carries head+length+origin+endpoint).
    inline constexpr size_t kBodyMaxUnits = 16 * 1024;

    // Secondary global bound on the side file (wrapped by truncation). With the
    // per-payload cap above this cannot fill instantly; it only bounds the
    // many-small-payloads case.
    inline constexpr uint64_t kSideFileMaxBytes = 8ull * 1024 * 1024;

    // Sanity ceiling on a reported string length (UTF-16 units) before a value is
    // treated as garbage and skipped. Real JSON payloads are far below this.
    inline constexpr int32_t kMaxStringLen = 256 * 1024 * 1024;

    // Max UTF-8 bytes of the extracted endpoint/origin token.
    inline constexpr size_t kEndpointChars = 192;

    // Minimum interval between two emitted log lines (throttle), per the other
    // guards. JSON traffic is bursty, not per-frame, so a short cap is enough.
    inline constexpr ULONGLONG kLogIntervalMs = 250;

    // ---------------------------------------------------------------- gate ----

    // Default OFF; only an explicit TA_DUMP_JSON_TRAFFIC=1/"true" at process start
    // enables it. Read once at install(), never on the hot path.
    inline bool compute_enabled() {
        return debug_gate("TA_DUMP_JSON_TRAFFIC");
    }

    // ------------------------------------------------------------ fault-safe ---

    // Is the byte at `addr` readable (committed, not GUARD/NOACCESS)? Used to
    // gate the string-head copy; the __try below is the real backstop.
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
    // trailing NUL. The chars pointer is read straight off the struct (the same
    // direct-read idiom the codebase uses for Il2CppClass / Il2CppArray) instead
    // of the token-guarded il2cpp_string_chars/il2cpp_string_length exports,
    // which this build wraps with a caller-token check.
    //
    // Copies min(length, cap_units) units into `buf` and stores the real length
    // in `out_len`. `length` may be garbage-huge, so the copy is capped at
    // cap_units (never `length`), the count is sanity-bounded, and the whole
    // dereference is __try-guarded against crossing into an unmapped page. On
    // any failure it returns false and leaves out_len = 0. __try is only legal
    // in a frame that needs no object destruction, so the guarded dereference is
    // isolated in this no-destructor helper (the same shape as
    // crash_probe.h's safe_read).
    inline bool read_utf16(uintptr_t str, int32_t& out_len, uint16_t* buf, size_t cap_units) {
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

    // Name the calling game frame as "GameAssembly+0x<RVA>", falling back to raw
    // hex when the module base is not yet resolved (the same shape as the other
    // guards). By the time JSON traffic flows, il2cpp_offsets::init() has set
    // module_base/module_size.
    inline std::string format_return_address(uint64_t ret) {
        const uintptr_t base = reinterpret_cast<uintptr_t>(il2cpp_offsets::module_base);
        const uintptr_t size = static_cast<uintptr_t>(il2cpp_offsets::module_size);
        if (base && size && ret >= base && ret < base + size)
            return std::format("GameAssembly+0x{:X}", ret - base);
        return std::format("0x{:X}", ret);
    }

    // Case-sensitive exact match of an ASCII needle inside a UTF-16 buffer
    // (each ASCII char is one 16-bit unit 0x00XX).
    inline bool u16_eq_ascii(const uint16_t* p, const char* ascii) {
        while (*ascii) {
            if (*p != static_cast<uint16_t>(static_cast<unsigned char>(*ascii)))
                return false;
            ++p;
            ++ascii;
        }
        return true;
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

    // Best-effort extraction of the server address / request endpoint FROM the
    // JSON text. Order of preference:
    //   1. a "scheme://host/path" URL (backtrack to the scheme start, copy to a
    //      closing quote / backslash / non-printable),
    //   2. the value of the "method" / "Method" key,
    //   3. a bare "rkov.ru" / "escapefromtarkov.ru" / "gw-pve" / "gw-pvp" host
    //      fragment (with 32 units of leading context).
    // All scanning happens on the already-copied bounded buffer, so it cannot
    // fault. No endpoint found leaves `out` empty.
    inline void describe_origin(const uint16_t* buf, size_t units, char* out, size_t cap) {
        if (out) out[0] = '\0';
        if (!buf || !out || cap < 2) return;

        // 1. scheme://...
        for (size_t i = 0; i + 2 < units; ++i) {
            if (buf[i] != ':' || buf[i + 1] != '/' || buf[i + 2] != '/') continue;
            size_t s = i;
            while (s > 0) {
                const uint16_t c = buf[s - 1];
                const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
                             || (c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.';
                if (!ok) break;
                --s;
            }
            size_t k = 0;
            for (size_t j = s; j < units && k + 1 < cap; ++j) {
                const uint16_t c = buf[j];
                if (c == '"' || c == '\\' || c < 0x20 || c > 0x7E) break;
                out[k++] = static_cast<char>(c);
            }
            out[k] = '\0';
            return;
        }

        // 2. "method" / "Method" key value.
        {
            const char* keys[2] = { "\"method\"", "\"Method\"" };
            for (const char* key : keys) {
                const size_t kl = std::strlen(key);
                for (size_t i = 0; i + kl <= units; ++i) {
                    if (!u16_eq_ascii(buf + i, key)) continue;
                    size_t j = i + kl;
                    while (j < units && buf[j] != ':' && buf[j] != '"' && buf[j] != '}') ++j;
                    if (j >= units || buf[j] != ':') continue;
                    ++j;
                    while (j < units && (buf[j] == ' ' || buf[j] == '\t')) ++j;
                    if (j >= units || buf[j] != '"') continue;
                    ++j;
                    size_t k = 0;
                    while (j < units && buf[j] != '"' && k + 1 < cap) {
                        const uint16_t c = buf[j];
                        if (c == '\\') { ++j; continue; } // skip one escaped unit (approx)
                        if (c < 0x20 || c > 0x7E) break;
                        out[k++] = static_cast<char>(c);
                        ++j;
                    }
                    out[k] = '\0';
                    return;
                }
            }
        }

        // 3. bare host fragment.
        {
            const char* hosts[4] = { "rkov.ru", "escapefromtarkov.ru", "gw-pve", "gw-pvp" };
            for (const char* h : hosts) {
                const size_t hl = std::strlen(h);
                for (size_t i = 0; i + hl <= units; ++i) {
                    if (!u16_eq_ascii(buf + i, h)) continue;
                    const size_t s = (i >= 32) ? (i - 32) : 0;
                    size_t k = 0;
                    for (size_t j = s; j < units && k + 1 < cap; ++j) {
                        const uint16_t c = buf[j];
                        if (c < 0x20 || c > 0x7E) break;
                        out[k++] = static_cast<char>(c);
                    }
                    out[k] = '\0';
                    return;
                }
            }
        }
    }

    // ---------------------------------------------------------------- state ----

    inline void* (*o_tojson)(void*, void*) = nullptr;
    inline SafetyHookInline g_hook_serialize;

    inline void* (*o_deserialize)(void*, void*, void*) = nullptr;
    inline SafetyHookInline g_hook_deserialize;

    inline bool g_installed = false;

    // Dedup + throttle state. Atomics: the JSON path runs on arbitrary game
    // threads (network / worker threads).
    inline std::atomic<uint64_t> g_last_sig{0};     // dedup: last logged signature
    inline std::atomic<ULONGLONG> g_last_log_ms{0}; // throttle: last log time
    inline std::atomic<uint64_t> g_suppressed{0};   // throttled since last log

    // Process-wide lock serializing side-file appends (the two hooks + any other
    // thread can append concurrently). Function-local statics in an inline
    // function are merged across TUs (the same single-instance shape as
    // il2cpp_offsets::executable_sections_decrypted()).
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

    // The side-file handle (kept open across appends) and the fixed UTF-8 buffer
    // it writes. Namespace-level inline so the handle survives for the process.
    inline HANDLE g_side_file = INVALID_HANDLE_VALUE;

    // Open (or reopen truncated) <dll dir>\tarkovaddons_json_traffic.log using the
    // Win32 API (CreateFileW + WriteFile), the same approach as logger.h /
    // klass_clobber.h -- never the deprecated CRT fopen/fwrite. Callers hold
    // side_file_cs(). Silent on every failure (observe-only).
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
            module_paths::path_from_utf8(dir + "\\tarkovaddons_json_traffic.log");
        if (p.empty()) return INVALID_HANDLE_VALUE;
        g_side_file = CreateFileW(p.wstring().c_str(), FILE_APPEND_DATA,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
            truncate ? CREATE_ALWAYS : OPEN_ALWAYS,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        return g_side_file;
    }

    // Append one bounded full body to <dll dir>\tarkovaddons_json_traffic.log.
    // Runs under side_file_cs(); truncates (wraps) once the secondary global
    // bound is exceeded. Called only when the body is <= kBodyMaxUnits. Every
    // failure path is silent (observe-only; a full disk or a missing directory
    // must never affect the game).
    inline void append_side_file(bool outbound, int32_t len, uintptr_t caller,
                                 const uint16_t* buf, size_t units) {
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
            const char* dirname = outbound ? "us->server" : "server->us";
            char hdr[160];
            _snprintf_s(hdr, sizeof(hdr), _TRUNCATE,
                "\n===== %s len=%d caller=%s =====\n",
                dirname, len, format_return_address(caller).c_str());
            DWORD written = 0;
            WriteFile(h, hdr, static_cast<DWORD>(std::strlen(hdr)), &written, nullptr);

            // Convert the body to UTF-8 in one bounded pass (<= 3 bytes per
            // unit) and write it once. Low-rate path, so the ~48 KB stack
            // buffer is fine on game threads.
            char utf8[kBodyMaxUnits * 3 + 1];
            utf16_to_utf8(buf, units, utf8, sizeof(utf8));
            WriteFile(h, utf8, static_cast<DWORD>(std::strlen(utf8)), &written, nullptr);
            WriteFile(h, "\n", 1, &written, nullptr);
        }

        LeaveCriticalSection(&side_file_cs());
    }

    // ---------------------------------------------------------------- dump ----

    // One payload -> one bounded main-log line (+ optional side-file body).
    // `str` is the Il2CppString* (the JSON), `caller` the game call-site return
    // address, `outbound` true = serialize (us->server), false = deserialize
    // (server->us).
    inline void dump_payload(bool outbound, uintptr_t str, uintptr_t caller) {
        if (!str) return;

        uint16_t buf[kBodyMaxUnits];
        int32_t len = 0;
        if (!read_utf16(str, len, buf, kBodyMaxUnits)) return; // unreadable/garbage

        // Once-per-distinct-value dedup + rate cap. The signature folds direction,
        // length, caller, and the first 32 units of the payload, so a repeated
        // value (or a second value inside the window) is suppressed and the next
        // emitted line reports how many were dropped.
        const size_t head_n = (static_cast<size_t>(len) < kHeadUnits)
                                  ? static_cast<size_t>(len) : kHeadUnits;
        uint8_t sig_buf[1 + 4 + 8 + 32 * 2] = {};
        size_t sig_i = 0;
        sig_buf[sig_i++] = outbound ? 1 : 0;
        for (int b = 0; b < 4; ++b) sig_buf[sig_i++] = static_cast<uint8_t>((static_cast<uint32_t>(len) >> (b * 8)) & 0xFF);
        for (int b = 0; b < 8; ++b) sig_buf[sig_i++] = static_cast<uint8_t>((caller >> (b * 8)) & 0xFF);
        for (size_t i = 0; i < head_n && sig_i < sizeof(sig_buf); ++i) {
            sig_buf[sig_i++] = static_cast<uint8_t>(buf[i] & 0xFF);
            sig_buf[sig_i++] = static_cast<uint8_t>((buf[i] >> 8) & 0xFF);
        }
        const uint64_t sig = fnv1a(sig_buf, sig_i);

        const uint64_t last_sig = g_last_sig.load(std::memory_order_relaxed);
        const ULONGLONG last_ms = g_last_log_ms.load(std::memory_order_relaxed);
        const ULONGLONG now = GetTickCount64();
        const bool same = (last_sig == sig);
        const bool too_soon = (last_ms != 0) && (now - last_ms < kLogIntervalMs);
        if (same || too_soon) {
            g_suppressed.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        g_last_sig.store(sig, std::memory_order_relaxed);
        g_last_log_ms.store(now, std::memory_order_relaxed);
        const uint64_t suppressed = g_suppressed.exchange(0, std::memory_order_relaxed);

        char head[kHeadUnits * 3 + 1];
        utf16_to_utf8(buf, head_n, head, sizeof(head));

        char endpoint[kEndpointChars];
        describe_origin(buf, static_cast<size_t>(len) < kBodyMaxUnits
                                 ? static_cast<size_t>(len) : kBodyMaxUnits,
                        endpoint, sizeof(endpoint));

        const char* dirname = outbound ? "us->server" : "server->us";
        const bool body_written = (static_cast<size_t>(len) <= kBodyMaxUnits);

        logger::info(std::format(
            "json-traffic: {}{}{} len={} caller={} head=\"{}\" body={} suppressed={}",
            dirname,
            endpoint[0] ? "," : "",
            endpoint,
            len,
            format_return_address(caller),
            head,
            body_written ? "file" : "skipped",
            suppressed));

        if (body_written)
            append_side_file(outbound, len, caller, buf, static_cast<size_t>(len));
    }

    // ---------------------------------------------------------------- handlers --

    // The detour for JsonConvert.SerializeObject(object, JsonConverter[])
    // (serialize, outbound). Observe-only: it captures its caller BEFORE the
    // trampoline call (the game's `call ToJson` site, i.e.
    // WsRequest.<SerializeWireDataAsync>d__49 etc., since ToJson reaches this
    // shared entry via a tail-jmp), forwards the two arguments unchanged, then
    // reads the RETURNED string (rax) and logs it.
    //
    // __declspec(noinline) is load-bearing: _ReturnAddress() below is hk_tojson's
    // OWN return address, i.e. the game's `call ToJson` site. Captured BEFORE
    // o_tojson(...) because that call pushes its own return address.
    __declspec(noinline) inline void* hk_tojson(void* obj, void* converters) {
        void* creator = _ReturnAddress();
        void* result = o_tojson ? o_tojson(obj, converters) : nullptr;
        dump_payload(/*outbound=*/true, reinterpret_cast<uintptr_t>(result),
                     reinterpret_cast<uintptr_t>(creator));
        return result;
    }

    // The detour for JsonConvert.DeserializeObject(string, Type, JsonConverter[])
    // (deserialize, inbound). The JSON string is the FIRST argument (rcx), so it
    // is read at entry before the trampoline; the return value is not inspected.
    __declspec(noinline) inline void* hk_deserialize(void* value, void* type, void* converters) {
        void* creator = _ReturnAddress();
        dump_payload(/*outbound=*/false, reinterpret_cast<uintptr_t>(value),
                     reinterpret_cast<uintptr_t>(creator));
        return o_deserialize ? o_deserialize(value, type, converters) : nullptr;
    }

    // ---------------------------------------------------------------- install --

    // Install once, idempotently, at boot. Resolves both bodies via
    // code_body_rva_pre_init (decrypt-gated module base + RVA), the same resolver
    // as types_inflation_guard. StartDisabled so the
    // trampoline is captured before any caller can reach the handler. Each hook
    // fails closed independently; a 0 body or a failed hook leaves that side
    // unlogged (and the other side still installs).
    inline void install() {
        if (g_installed)
            return;

        if (!compute_enabled()) {
            logger::info("json-traffic dump DISABLED (default; set TA_DUMP_JSON_TRAFFIC=1 "
                "to enable); client<->server JSON payloads are not logged");
            return;
        }

        const uintptr_t ser_body = il2cpp_offsets::code_body_rva_pre_init(kSerializeRva);
        if (ser_body) {
            auto created = safetyhook::InlineHook::create(
                reinterpret_cast<void*>(ser_body),
                reinterpret_cast<void*>(&hk_tojson),
                safetyhook::InlineHook::StartDisabled);
            if (created) {
                o_tojson = created->original<void* (*)(void*, void*)>();
                g_hook_serialize = std::move(*created);
                if (!g_hook_serialize.enable())
                    logger::warn("json-traffic dump FAILED (serialize enable)");
            } else {
                logger::warn("json-traffic dump FAILED (serialize inline hook)");
            }
        } else {
            logger::warn(std::format(
                "json-traffic dump: no JsonConvert.SerializeObject body (0x{:X}); "
                "serialize side unlogged", kSerializeRva));
        }

        const uintptr_t deser_body = il2cpp_offsets::code_body_rva_pre_init(kDeserializeRva);
        if (deser_body) {
            auto created = safetyhook::InlineHook::create(
                reinterpret_cast<void*>(deser_body),
                reinterpret_cast<void*>(&hk_deserialize),
                safetyhook::InlineHook::StartDisabled);
            if (created) {
                o_deserialize = created->original<void* (*)(void*, void*, void*)>();
                g_hook_deserialize = std::move(*created);
                if (!g_hook_deserialize.enable())
                    logger::warn("json-traffic dump FAILED (deserialize enable)");
            } else {
                logger::warn("json-traffic dump FAILED (deserialize inline hook)");
            }
        } else {
            logger::warn(std::format(
                "json-traffic dump: no JsonConvert.DeserializeObject body (0x{:X}); "
                "deserialize side unlogged", kDeserializeRva));
        }

        g_installed = true;
        logger::info(std::format(
            "json-traffic dump installed (serialize JsonConvert.SerializeObject(object,JsonConverter[]) @ 0x{:X}, "
            "deserialize JsonConvert.DeserializeObject(string,Type,JsonConverter[]) @ 0x{:X}); "
            "gate TA_DUMP_JSON_TRAFFIC, side file tarkovaddons_json_traffic.log, "
            "per-payload body cap {} UTF-16 units",
            kSerializeRva, kDeserializeRva, kBodyMaxUnits));
    }

} // namespace json_traffic_dump
