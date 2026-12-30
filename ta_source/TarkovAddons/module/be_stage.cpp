#include "common.h"

#include <cstdint>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <cmath>

#include "be_stage.h"
#include "../../shared/king_payload.h"

// The per-build BE patch RVAs belong in the compatibility manifest like the
// rest of the offsets; this stage loads it best-effort and prefers its values,
// keeping the hardcoded 48914 identity/RVAs below only as the no-manifest
// fallback so a first-run dump on an unknown build still works.
#include "../il2cpp/compatibility_profile.h"
#include "../util/debug_gate.h"

// BattlEye-neutralization stage, folded out of the former TarkovAddons/diag
// trampoline (diag_main.cpp). Same three jobs, minus the mod hand-off (this
// *is* the mod now) and minus its own DllMain (dllmain.cpp spawns run()).
//
// Win32 only. The RVAs below are 1.3.5.0.48914-specific, derived from
// GameAssembly.pdb by tools/parse_pdb.py and confirmed against the captured
// decrypted image. They are the no-manifest fallback: run() loads the
// compatibility profile best-effort and prefers the profile's be_client_init /
// be_client_start / run_validation_movenext RVAs when the profile's
// GameAssembly.dll identity matches the live module, so a fresh build's BE
// targets are re-derived once into the manifest rather than in this source.
//
// First-run dump: when the running GameAssembly's PE identity (SizeOfImage /
// TimeDateStamp) does not match the build those RVAs were derived from -- i.e.
// a game update with no usable compatibility manifest yet -- the BE patch is
// skipped (the hardcoded RVAs are wild on the new build) but the stage still
// waits for IL2CPP to decrypt the executable sections and then dumps the
// decrypted GameAssembly.dll next to the game executable, without requiring
// TA_DUMP. That lets a fresh manifest be derived from the captured image. On a
// matching build, dumping stays opt-in (TA_DUMP=1).

namespace {

    FILE* g_log = nullptr;

    // The decrypt-ready observer, registered by the boot wiring (dllmain.cpp)
    // before run() can observe the decrypt. Null until registered; run() invokes
    // it exactly once the moment the whole-image decrypt scan first sees plaintext.
    be_stage::decrypt_ready_callback_t g_decrypt_ready_callback = nullptr;

    // Boot-abort observer, same registration shape. Invoked once on the
    // identity-mismatch path after the decrypted dump is saved (see run()).
    be_stage::abort_callback_t g_abort_callback = nullptr;

    void logf(const char* fmt, ...) {
        if (!g_log) return;
        va_list args;
        va_start(args, fmt);
        vfprintf(g_log, fmt, args);
        va_end(args);
        fputc('\n', g_log);
        fflush(g_log);
    }

    // 1.3.5.0.48914 GameAssembly RVAs (tools/parse_pdb.py, PDB-verified by name,
    // confirmed coherent in the decrypted dump).
    constexpr uintptr_t RVA_BE_CLIENT_INIT = 0x6FBA30;          // BEClient::Init
    constexpr uintptr_t RVA_BE_CLIENT_START = 0x6F8B20;         // BEClient::Start
    constexpr uintptr_t RVA_RUN_VALIDATION_MOVENEXT = 0xA16D70; // <RunValidation>d__10::MoveNext

    // Identity of the build those RVAs were derived from. The hardcoded RVAs above
    // are wild addresses on any other build, so a PE header that disagrees means a
    // game update: skip the patch rather than write neutral bytes into whatever
    // now lives at those offsets, and instead capture a first-run dump of the new
    // build so a fresh compatibility manifest can be derived.
    constexpr uint32_t EXPECTED_IMAGE_SIZE = 0x7E8F000;
    constexpr uint32_t EXPECTED_TIMESTAMP = 0x6B033115;

    // Neutral bytes, identical to TarkovLauncherBypass/feature/disabler.cpp.
    constexpr uint8_t PATCH_RETURN_FALSE[] = { 0x31, 0xC0, 0xC3 }; // xor eax,eax; ret
    constexpr uint8_t PATCH_RET[] = { 0xC3 };                      // ret

    // Original bytes overwritten by patch_code(), recorded before each write
    // so dump_decrypted() can restore them in the capture. Without this the
    // dump bakes our own neutralization into the reference image (the 49322
    // GameDump capture did exactly that: BEClient.Start/Init and MoveNext
    // read as ret-stubbed shipped code in its IsilDump).
    struct AppliedPatch {
        uintptr_t rva = 0;
        uint8_t original[3] = {};
        size_t length = 0;
    };
    AppliedPatch g_applied[3] = {};
    size_t g_applied_count = 0;

    // Decrypt threshold for the executable-decrypt poll in run(): an executable
    // section sample whose Shannon entropy per byte exceeds this many bits is
    // still ciphertext, not plaintext.
    constexpr double kDecryptThreshold = 7.8;

    double entropy(const uint8_t* data, size_t n); // forward decl; defined below

    // Whole-executable decrypt gate for run(): true when every executable
    // section's decryption sample is plaintext. This is the authoritative "the
    // code is decrypted" signal -- once it is true the code is safe to patch and
    // the decrypted dump captures plaintext, not ciphertext.
    bool executable_sections_decrypted(const uint8_t* base, IMAGE_NT_HEADERS64* nt) {
        constexpr size_t kSample = 0x10000;
        auto* sec = IMAGE_FIRST_SECTION(nt);
        for (uint16_t s = 0; s < nt->FileHeader.NumberOfSections; ++s) {
            if (!sec[s].SizeOfRawData || !(sec[s].Characteristics & IMAGE_SCN_MEM_EXECUTE))
                continue;
            size_t amount = (kSample < sec[s].SizeOfRawData) ? kSample : sec[s].SizeOfRawData;
            if (entropy(base + sec[s].VirtualAddress, amount) > kDecryptThreshold)
                return false;
        }
        return true;
    }

    double entropy(const uint8_t* data, size_t n) {
        if (!n) return 0.0;
        size_t counts[256] = {};
        for (size_t i = 0; i < n; ++i) ++counts[data[i]];
        double h = 0.0;
        for (size_t c : counts) {
            if (!c) continue;
            double p = static_cast<double>(c) / static_cast<double>(n);
            h -= p * std::log2(p);
        }
        return h;
    }

    // Full-section plaintext check for the DUMP path only: 64KB windows at
    // the start, middle and end of every executable section must all read
    // plaintext. The patch gate above samples only each section head and
    // fires during the first decrypt stage; on 1.3.5.1.49322 the rest of
    // .text (past RVA 0x261000) was still ciphertext when it fired, so the
    // TA_DUMP capture came away partly cipher. Never gate patching or the
    // decrypt-ready callback on this: the boot path depends on those firing
    // as soon as the head is plaintext.
    bool sections_fully_decrypted(const uint8_t* base, IMAGE_NT_HEADERS64* nt,
                                  double* worst_out = nullptr) {
        constexpr size_t kSample = 0x10000;
        double worst = 0.0;
        bool ok = true;
        auto* sec = IMAGE_FIRST_SECTION(nt);
        for (uint16_t s = 0; s < nt->FileHeader.NumberOfSections; ++s) {
            if (!sec[s].SizeOfRawData || !(sec[s].Characteristics & IMAGE_SCN_MEM_EXECUTE))
                continue;
            const size_t size = sec[s].SizeOfRawData;
            const size_t offsets[] = {0, size / 2, size > kSample ? size - kSample : 0};
            for (size_t off : offsets) {
                const size_t amount = (kSample < size - off) ? kSample : size - off;
                const double h = entropy(base + sec[s].VirtualAddress + off, amount);
                if (h > worst) worst = h;
                if (h > kDecryptThreshold) ok = false;
            }
        }
        if (worst_out) *worst_out = worst;
        return ok;
    }

    bool patch_code(uint8_t* base, uintptr_t rva, const uint8_t* bytes,
                    size_t n, const char* name) {
        void* addr = base + rva;
        DWORD old = 0;
        if (!VirtualProtect(addr, n, PAGE_EXECUTE_READWRITE, &old)) {
            logf("patch %s: VirtualProtect failed (err %lu)", name, GetLastError());
            return false;
        }
        if (g_applied_count < 3 && n <= sizeof(g_applied[0].original)) {
            AppliedPatch& rec = g_applied[g_applied_count++];
            rec.rva = rva;
            rec.length = n;
            std::memcpy(rec.original, addr, n);
        }
        std::memcpy(addr, bytes, n);
        VirtualProtect(addr, n, old, &old);
        FlushInstructionCache(GetCurrentProcess(), addr, n);
        logf("patch %s: rva=0x%llX bytes=%u applied", name,
             static_cast<unsigned long long>(rva), static_cast<unsigned>(n));
        return true;
    }

    // Directory of the running game executable, so logs and dumps land next to it.
    bool exe_dir(wchar_t* out, size_t cch) {
        wchar_t exe[MAX_PATH] = {};
        DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
        if (!n || n >= MAX_PATH) return false;
        wchar_t* slash = wcsrchr(exe, L'\\');
        if (!slash) return false;
        *slash = L'\0';
        if (wcslen(exe) + 1 > cch) return false;
        wcscpy_s(out, cch, exe);
        return true;
    }

    // TA_DUMP=1 enables the decrypted-image dump (config file or env, via
    // config_get). Read as narrow text: the name is pure ASCII, and the value
    // is matched on its first character exactly as the old wide env_flag did.
    bool ta_dump_requested() {
        const std::string v = config_get("TA_DUMP");
        return !v.empty() && v[0] == '1';
    }

    bool file_exists(const wchar_t* path) {
        return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
    }

    // Compile a manifest pattern ("XX XX ? XX"; '?' or '??' is one wildcard
    // byte) into per-byte tokens: the byte value, or -1 for a wildcard.
    // False on any malformed token; out is left empty then.
    bool compile_tokens(const std::string& pattern, std::vector<int>& out) {
        out.clear();
        const auto hexval = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        size_t i = 0;
        while (i < pattern.size()) {
            if (pattern[i] == ' ') { ++i; continue; }
            if (pattern[i] == '?') {
                out.push_back(-1);
                ++i;
                if (i < pattern.size() && pattern[i] == '?') ++i;
                continue;
            }
            if (i + 1 >= pattern.size()) { out.clear(); return false; }
            const int hi = hexval(pattern[i]);
            const int lo = hexval(pattern[i + 1]);
            if (hi < 0 || lo < 0) { out.clear(); return false; }
            out.push_back((hi << 4) | lo);
            i += 2;
        }
        return !out.empty();
    }

    // Match a manifest validation pattern against live decrypted bytes.
    // Malformed or empty patterns never match; the caller decides what an
    // absent pattern means (no check -- the PE identity gate already ran).
    bool pattern_matches(const uint8_t* addr, const std::string& pattern) {
        std::vector<int> tokens;
        if (!compile_tokens(pattern, tokens)) return false;
        for (size_t i = 0; i < tokens.size(); ++i) {
            if (tokens[i] >= 0 && addr[i] != static_cast<uint8_t>(tokens[i])) return false;
        }
        return true;
    }

    // Write one section of the capture, substituting the pre-patch bytes
    // recorded by patch_code() at any patch site inside it. Everything else
    // streams straight from the live image.
    bool write_section(FILE* f, const uint8_t* src, uint32_t section_va, uint32_t size) {
        uint32_t done = 0;
        while (done < size) {
            size_t next_patch = g_applied_count;
            uint32_t next_off = size;
            for (size_t pi = 0; pi < g_applied_count; ++pi) {
                if (g_applied[pi].rva < section_va) continue;
                const uint32_t off = static_cast<uint32_t>(g_applied[pi].rva - section_va);
                if (off < done || off >= size) continue;
                if (off < next_off) {
                    next_off = off;
                    next_patch = pi;
                }
            }
            if (next_off > done) {
                if (std::fwrite(src + done, 1, next_off - done, f) != next_off - done) return false;
                done = next_off;
            }
            if (next_patch < g_applied_count) {
                const AppliedPatch& rec = g_applied[next_patch];
                const size_t n = (std::min)(rec.length, static_cast<size_t>(size - done));
                if (std::fwrite(rec.original, 1, n, f) != n) return false;
                done += static_cast<uint32_t>(n);
            }
        }
        return true;
    }

    // ---- auto-search (identity-mismatch path only) -------------------------
    //
    // Compiled-in copies of the manifest validation patterns for the three
    // GameAssembly targets (compatibility/profiles/1.3.5.1.48982 and
    // ...49322 declare byte-identical prologues). They are the search
    // templates when no profile matches the live build; keep them in sync
    // with the manifests when a pattern is ever re-derived.
    constexpr const char* kSearchPatternInit =
        "40 53 55 56 41 56 48 83 EC 38 80 3D ? ? ? ? 00 41 0F B7 F1 41 8B E8 4C 8B F2 48 8B D9 0F 85 ? ? ? ? 48 8D 0D ? ? ? ? E8 ? ? ? ?";
    constexpr const char* kSearchPatternStart =
        "48 89 5C 24 10 48 89 74 24 18 48 89 7C 24 20 48 89 4C 24 08 41 54 41 56 41 57 48 83 EC 70 41 0F B7 F1 45 8B F0 4C 8B FA 48 8B D9 80 3D ? ? ?";
    constexpr const char* kSearchPatternRunValidation =
        "48 89 5C 24 10 48 89 4C 24 08 56 57 41 56 48 81 EC 90 00 00 00 48 8B D9 48 89 8C 24 C8 00 00 00 80 3D ? ? ? ? 00 0F 85 ? ? ? ? 48 8D 0D";

    struct SearchTarget {
        const char* name;
        const char* pattern;
        const uint8_t* patch;
        size_t patch_len;
    };

    // Score the tokens at a .pdata function begin and track the best and
    // runner-up. Candidates are function begins only: a prologue-shaped
    // near-match mid-function is a look-alike, not a patch target (the
    // refresh runbook's decoy list is full of exactly those). ~355k begins
    // x <=48 byte compares is far cheaper than a raw scan, and the .pdata
    // check comes free with the candidate set.
    void find_best_match(const uint8_t* base, const IMAGE_NT_HEADERS64* nt, const std::vector<int>& tokens,
                         uintptr_t& best_rva, int& best_score, int& second_score) {
        best_rva = 0;
        best_score = -1;
        second_score = -1;
        const IMAGE_DATA_DIRECTORY& dir =
            nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
        if (dir.VirtualAddress == 0 || dir.Size < sizeof(RUNTIME_FUNCTION)) return;
        const auto* funcs = reinterpret_cast<const RUNTIME_FUNCTION*>(base + dir.VirtualAddress);
        const size_t count = dir.Size / sizeof(RUNTIME_FUNCTION);
        const uintptr_t image_size = nt->OptionalHeader.SizeOfImage;
        for (size_t i = 0; i < count; ++i) {
            const uintptr_t begin = funcs[i].BeginAddress;
            if (begin == 0 || begin > image_size || image_size - begin < tokens.size()) continue;
            const uint8_t* addr = base + begin;
            if (tokens[0] >= 0 && addr[0] != static_cast<uint8_t>(tokens[0])) continue;
            // Full count, no early exit: the runner-up score feeds the
            // acceptance margin, and a pruned partial count would understate
            // it and inflate that margin. 278k begins x 48 compares is cheap.
            int score = tokens[0] >= 0 ? 1 : 0; // token 0 verified above when fixed
            for (size_t t = 1; t < tokens.size(); ++t) {
                if (tokens[t] >= 0 && addr[t] == static_cast<uint8_t>(tokens[t])) ++score;
            }
            if (score > best_score) {
                second_score = best_score;
                best_score = score;
                best_rva = begin;
            } else if (score > second_score) {
                second_score = score;
            }
        }
    }

    // Identity-mismatch path: find each BE target by scored near-match and
    // patch only confident hits. Acceptance is deliberately strict -- >=85%
    // of the pattern's fixed bytes matching, a margin of >=3 fixed bytes
    // over the runner-up function begin, and no RVA claimed by an earlier
    // target. Anything less is logged with its scores and left unpatched:
    // the dump still lands, and the log line is the starting point for the
    // offline derivation (REFRESH_RUNBOOK SS2c).
    void auto_search_and_patch(uint8_t* base, IMAGE_NT_HEADERS64* nt) {
        const SearchTarget targets[] = {
            {"be_client_init", kSearchPatternInit, PATCH_RETURN_FALSE, sizeof(PATCH_RETURN_FALSE)},
            {"be_client_start", kSearchPatternStart, PATCH_RET, sizeof(PATCH_RET)},
            {"run_validation_movenext", kSearchPatternRunValidation, PATCH_RET, sizeof(PATCH_RET)},
        };
        uintptr_t claimed[3] = {};
        size_t claimed_count = 0;
        for (const SearchTarget& target : targets) {
            std::vector<int> tokens;
            if (!compile_tokens(target.pattern, tokens)) {
                logf("auto-search %s: compiled-in pattern failed to compile -- skipped", target.name);
                continue;
            }
            int fixed_total = 0;
            for (const int tok : tokens) {
                if (tok >= 0) ++fixed_total;
            }
            uintptr_t best_rva = 0;
            int best_score = -1;
            int second_score = -1;
            find_best_match(base, nt, tokens, best_rva, best_score, second_score);
            bool already_claimed = false;
            for (size_t ci = 0; ci < claimed_count; ++ci) {
                if (claimed[ci] == best_rva && best_rva != 0) already_claimed = true;
            }
            const bool confident = best_rva != 0 && !already_claimed &&
                                   best_score * 20 >= fixed_total * 17 &&
                                   best_score - second_score >= 3;
            if (confident) {
                logf("auto-search %s: confident match rva=0x%llX score %d/%d (second %d) -- patching",
                     target.name, static_cast<unsigned long long>(best_rva), best_score, fixed_total,
                     second_score);
                patch_code(base, best_rva, target.patch, target.patch_len, target.name);
                claimed[claimed_count++] = best_rva;
            } else {
                logf("auto-search %s: no confident match (best rva=0x%llX score %d/%d second %d%s) -- skipped",
                     target.name, static_cast<unsigned long long>(best_rva), best_score, fixed_total,
                     second_score, already_claimed ? ", already claimed by an earlier target" : "");
            }
        }
    }

    // Reconstruct a loadable on-disk PE from the live, decrypted image.
    void dump_decrypted(const uint8_t* base, IMAGE_NT_HEADERS64* nt) {
        if (king_payload::enabled()) {
            logf("memory-only mode: skipping decrypted image dump");
            return;
        }
        wchar_t dir[MAX_PATH] = {};
        if (!exe_dir(dir, MAX_PATH)) { logf("cannot resolve game dir for dump"); return; }
        wchar_t dump_path[MAX_PATH] = {};
        _snwprintf_s(dump_path, MAX_PATH, _TRUNCATE, L"%s\\GameAssembly_decrypted.dll", dir);
        // The one-shot guard must not keep a STALE dump from an older build. The
        // dump is only called on identity mismatch (or TA_DUMP), so an existing file
        // here is from a previous build and must be overwritten rather than skipped.
        if (file_exists(dump_path)) {
            logf("dump overwrite: %ls exists but is a stale build -- replacing", dump_path);
            DeleteFileW(dump_path);
        }

        const uint32_t header_size = nt->OptionalHeader.SizeOfHeaders;
        const uint16_t nsec = nt->FileHeader.NumberOfSections;
        auto* sec = IMAGE_FIRST_SECTION(nt);

        uint32_t file_size = header_size;
        for (uint16_t s = 0; s < nsec; ++s) {
            if (sec[s].SizeOfRawData) {
                uint32_t end = sec[s].PointerToRawData + sec[s].SizeOfRawData;
                if (end > file_size) file_size = end;
            }
        }

        FILE* f = nullptr;
        if (_wfopen_s(&f, dump_path, L"wb") != 0 || !f) {
            logf("cannot open dump file (err %lu)", GetLastError());
            return;
        }
        bool ok = std::fwrite(base, 1, header_size, f) == header_size;
        for (uint16_t s = 0; s < nsec && ok; ++s) {
            if (!sec[s].SizeOfRawData) continue;
            if (std::fseek(f, static_cast<long>(sec[s].PointerToRawData), SEEK_SET) != 0) { ok = false; break; }
            const uint8_t* src = base + sec[s].VirtualAddress;
            ok = write_section(f, src, sec[s].VirtualAddress, sec[s].SizeOfRawData);
            char name[9] = {};
            std::memcpy(name, sec[s].Name, 8);
            logf("dump section %-8s va=0x%X raw=0x%X size=0x%X %s",
                 name, sec[s].VirtualAddress, sec[s].PointerToRawData,
                 sec[s].SizeOfRawData, ok ? "ok" : "FAILED");
        }
        std::fclose(f);
        if (!ok) {
            // A truncated/zero-length image must not survive as "already exists":
            // the file_exists skip would otherwise make the partial dump permanent
            // and a later run would never retry. Remove it so the next run can.
            DeleteFileW(dump_path);
        }
        logf("dump %s: %s (%u bytes) -> %ls",
             ok ? "COMPLETE" : "INCOMPLETE", ok ? "ok" : "error", file_size, dump_path);
    }

} // namespace

namespace be_stage {

    void set_decrypt_ready_callback(decrypt_ready_callback_t callback) {
        g_decrypt_ready_callback = callback;
    }

    void set_abort_callback(abort_callback_t callback) {
        g_abort_callback = callback;
    }

    void run() {
        wchar_t dir[MAX_PATH] = {};
        wchar_t log_path[MAX_PATH] = {};
        if ((!king_payload::enabled() || king_payload::debug_log_enabled()) && exe_dir(dir, MAX_PATH)) {
            _snwprintf_s(log_path, MAX_PATH, _TRUNCATE, L"%s\\ta_diag_log.txt", dir);
            if (_wfopen_s(&g_log, log_path, L"wb") != 0) g_log = nullptr;
        }
        if (!g_log && (!king_payload::enabled() || king_payload::debug_log_enabled())) g_log = stderr;

        logf("==== TA BE STAGE pid=%lu ====", GetCurrentProcessId());

        // Wait for GameAssembly to load. It loads early (IL2CPP runtime), well
        // before the Unity window the mod's init() waits on.
        HMODULE ga = nullptr;
        for (int i = 0; i < 6000 && !ga; ++i) { // up to ~60 s
            ga = GetModuleHandleW(L"GameAssembly.dll");
            if (!ga) Sleep(10);
        }
        if (!ga) {
            logf("GameAssembly.dll never appeared in the loader list; aborting.");
            return;
        }
        auto* base = reinterpret_cast<uint8_t*>(ga);
        logf("GameAssembly base=0x%llX", reinterpret_cast<unsigned long long>(ga));

        auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) { logf("bad DOS signature"); return; }
        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) { logf("bad NT signature"); return; }
        const uint32_t image_size = nt->OptionalHeader.SizeOfImage;
        const uint32_t timestamp = nt->FileHeader.TimeDateStamp;
        const uint16_t nsec = nt->FileHeader.NumberOfSections;
        logf("PE SizeOfImage=0x%X (%u) TimeDateStamp=0x%X sections=%u",
             image_size, image_size, timestamp, nsec);

        const bool identity_match =
            image_size == EXPECTED_IMAGE_SIZE && timestamp == EXPECTED_TIMESTAMP;

        // Prefer the compatibility manifest when it is available. load_for_module
        // matches the live module against the manifest's declared GameAssembly
        // identity, so Loaded means "the profile targets this exact build" and its
        // be_client_init / be_client_start / run_validation_movenext RVAs are the
        // ones to patch. Best-effort: on any failure the hardcoded 48914 identity
        // and RVAs above stay the fallback, so a first-run dump still works.
        uintptr_t rva_be_client_init = RVA_BE_CLIENT_INIT;
        uintptr_t rva_be_client_start = RVA_BE_CLIENT_START;
        uintptr_t rva_run_validation = RVA_RUN_VALIDATION_MOVENEXT;
        // Manifest symbols behind the RVAs above, kept so the patch below can
        // byte-validate each site against the symbol's pattern when the
        // profile declares one. Null on the hardcoded-fallback path, which
        // patches on PE identity alone, as before.
        const compatibility_profile::Symbol* be_init_sym = nullptr;
        const compatibility_profile::Symbol* be_start_sym = nullptr;
        const compatibility_profile::Symbol* be_run_sym = nullptr;
        bool manifest_patch = false;

        compatibility_profile::Profile profile;
        std::string profile_detail;
        const auto profile_result =
            compatibility_profile::Profile::load_for_module(ga, profile, profile_detail);
        if (profile_result == compatibility_profile::LoadResult::Loaded) {
            const auto* init_sym = profile.find("be_client_init");
            const auto* start_sym = profile.find("be_client_start");
            const auto* run_sym = profile.find("run_validation_movenext");
            if (init_sym && init_sym->rva && start_sym && start_sym->rva && run_sym && run_sym->rva) {
                rva_be_client_init = *init_sym->rva;
                rva_be_client_start = *start_sym->rva;
                rva_run_validation = *run_sym->rva;
                be_init_sym = init_sym;
                be_start_sym = start_sym;
                be_run_sym = run_sym;
                manifest_patch = true;
                logf("BE patch RVAs from manifest %s", profile_detail.c_str());
            } else {
                logf("manifest %s loaded but lacks BE target RVAs; using hardcoded fallback",
                     profile_detail.c_str());
            }
        }

        const bool patch_requested = manifest_patch || identity_match;
        if (!patch_requested) {
            logf("GAME BUILD MISMATCH: GameAssembly identity 0x%X/0x%X matches neither "
                 "a compatibility manifest nor the hardcoded 1.3.5.0.48914 identity "
                 "0x%X/0x%X -- after the sections are fully plaintext: auto-searching "
                 "the BE targets by near-match, dumping the decrypted GameAssembly, "
                 "then stopping the addon load for offline investigation "
                 "(compatibility/REFRESH_RUNBOOK.md).",
                 image_size, timestamp, EXPECTED_IMAGE_SIZE, EXPECTED_TIMESTAMP);
        }

        // On a recognized build the decrypted GameAssembly dump stays opt-in
        // (TA_DUMP=1); on an unrecognized build the first-run dump is the whole
        // point, so it runs by default.
        const bool dump_requested = !patch_requested || ta_dump_requested();

        // Wait for IL2CPP to decrypt the executable sections. Patching before this
        // would write into encrypted bytes that decryption then overwrites, and the
        // first-run dump must capture plaintext, not ciphertext.
        bool decrypted = false;
        bool callback_fired = false;
        for (int i = 0; i < 12000; ++i) { // up to ~120 s
            if (executable_sections_decrypted(base, nt)) {
                decrypted = true;
                // Publish the single decrypt-ready signal the moment the whole-image
                // scan first observes plaintext, so the boot-path waiters wake now
                // instead of blind-sleeping. Exactly once; the loop breaks below.
                // On the mismatch path the signal is deferred until after the dump
                // below: releasing init() early would let it resolve against this
                // build's missing profile and stop (or worse, proceed) before the
                // capture this launch exists to produce has even been written.
                if (patch_requested && g_decrypt_ready_callback) {
                    g_decrypt_ready_callback();
                    callback_fired = true;
                }
                break;
            }
            Sleep(10);
        }

        if (patch_requested) {
            logf("executable sections %s; patching BattlEye (%s)", decrypted
                 ? "decrypted"
                 : "still encrypted after timeout; patching may write into ciphertext",
                 manifest_patch ? "manifest RVAs" : "hardcoded 1.3.5.0.48914 RVAs");

            // Neutralize BattlEye now that the code is plaintext and before the
            // game's validation runs. Best effort: a failed patch is logged, not fatal.
            // A manifest pattern, when declared, is a second gate on top of the
            // PE identity match: the live decrypted bytes at the site must
            // match it, so a stale RVA in a future profile costs one patch,
            // not a wild write. Fallback-path symbols are null and unchecked.
            const auto guarded_patch = [&](uintptr_t rva, const uint8_t* bytes, size_t n, const char* name,
                                           const compatibility_profile::Symbol* sym) {
                if (sym != nullptr && !sym->patterns.empty() &&
                    !pattern_matches(base + rva, sym->patterns.front())) {
                    logf("patch %s: live bytes disagree with the manifest pattern at rva=0x%llX -- skipped",
                         name, static_cast<unsigned long long>(rva));
                    return;
                }
                patch_code(base, rva, bytes, n, name);
            };
            guarded_patch(rva_be_client_init, PATCH_RETURN_FALSE, sizeof(PATCH_RETURN_FALSE), "be_client_init", be_init_sym);
            guarded_patch(rva_be_client_start, PATCH_RET, sizeof(PATCH_RET), "be_client_start", be_start_sym);
            guarded_patch(rva_run_validation, PATCH_RET, sizeof(PATCH_RET), "run_validation_movenext", be_run_sym);
        } else {
            logf("executable sections %s; dumping (build unrecognized)", decrypted
                 ? "decrypted"
                 : "still encrypted after timeout");
        }

        // The decrypted GameAssembly dump overwrites a stale file rather than skip,
        // so a new build is always re-captured.
        if (dump_requested) {
            // Wait out the later decrypt stage(s) before capturing: the patch
            // gate fired on section heads alone. Poll the full-section check
            // and log the worst window entropy periodically, so the diag log
            // shows when (or if) the later stage lands. On timeout dump
            // anyway: a partial capture plus that log beats no capture.
            bool fully = false;
            for (int i = 0; i < 2400; ++i) { // up to ~10 min at 250 ms
                double worst = 0.0;
                if (sections_fully_decrypted(base, nt, &worst)) { fully = true; break; }
                if (i % 120 == 119)
                    logf("dump wait: sections not fully plaintext yet (worst sample entropy %.2f)", worst);
                Sleep(250);
            }
            logf("dump wait: sections %s",
                 fully ? "fully plaintext" : "still partly cipher after timeout; dumping anyway");
            if (!patch_requested) {
                // First-run path: auto-search needs every executable section
                // plaintext (a head-decrypted sample says nothing about the
                // il2cpp section's tail), so it runs only on a full decrypt.
                // Hits patch through patch_code(), which records the original
                // bytes -- dump_decrypted() below therefore still writes the
                // clean pre-patch image the offline derivation expects.
                if (fully) {
                    auto_search_and_patch(base, nt);
                } else {
                    logf("auto-search skipped: sections not fully plaintext");
                }
            }
            dump_decrypted(base, nt);
            // Hash-convention note for whoever validates the dump offline:
            // profile text_sha256 is over this decrypted image's .text (the
            // GameDump plain-name convention), not the encrypted on-disk file.
            logf("dump: capture is the decrypted image; profile text_sha256 convention = decrypted .text");
            // In-game metadata capture was removed: the loader detour at
            // GameAssembly+0x5FA709 is what anti-tamper retaliates against. The
            // loadable global-metadata.dat is now decrypted out-of-process by
            // glitter-n-shine, which recovers the stripped header bytes through the
            // launcher's authenticated /client/metadata session. It is an
            // interactive external injector, not a spawn-from-inside-the-game step,
            // so it lives in the deploy/dump tooling (tools/glitter_dump.py) and is
            // run on the host after this dump; see compatibility/REFRESH_RUNBOOK.md.
            logf("metadata: in-game capture removed (anti-tamper retaliates); decrypt "
                 "externally via glitter-n-shine -> global-metadata.dat "
                 "(tools/glitter_dump.py)");
        }

        if (!patch_requested) {
            // Release the boot waiters deferred above and stop the addon load:
            // the dump is saved and every auto-search outcome is in this log.
            // If init() won the race to its choke point it stops there via the
            // profile gate instead -- same outcome, different log line.
            if (!callback_fired && g_decrypt_ready_callback)
                g_decrypt_ready_callback();
            if (g_abort_callback)
                g_abort_callback();
            logf("first-run dump complete; addon load stopped for offline investigation");
        }

        logf("==== TA BE STAGE DONE%s ====", patch_requested ? "" : " (first-run dump)");
    }

} // namespace be_stage
