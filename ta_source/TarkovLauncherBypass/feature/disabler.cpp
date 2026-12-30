//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
/// Disabler is a cleaned up version of PVE BattlEye Bypass by x3e
/// https://www.unknowncheats.me/forum/escape-from-tarkov/728902-pve-battleyent-alternative.html
/// Credit goes to all original contributors.
///
/// Manifest-first edition: every patch target comes from the shared
/// compatibility manifest (compatibility/profiles/<build>/manifest.json),
/// which is the single source of addresses and signatures for this DLL — the
/// offsets.cfg/patterns.cfg fallback and the per-build constants that used to
/// be compiled in here are both gone. Before a module is patched, the live
/// image's SizeOfImage and PE timestamp are compared against the identity the
/// manifest declares for it: a game update that moves the module fails loudly
/// here, naming the profile, the build it targets and both identities, instead
/// of degrading into per-symbol warnings that never mention the update. A
/// module whose identity cannot be read at all is warned about and patched
/// anyway, because each declared RVA is also byte-validated against a small
/// live window before anything is written, and refusing to patch a game that is
/// merely hard to read would leave BattlEye intact.
///
/// One deliberate exception: be_service_check (the UnityPlayer BEService query
/// gate) is the single patch the game cannot start without — without it the
/// process closes before IL2CPP decrypts GameAssembly/metadata, so a first run
/// could never produce a dump. When the manifest has no usable entry for it, a
/// built-in wildcard-aware pattern scan of UnityPlayer.dll (the stable
/// BEService-query prologue) is the fallback. The manifest stays primary; the
/// GameAssembly BE targets remain manifest-only and are skipped when their build
/// identity mismatches.

#include "disabler.h"

#include <cstdint>
#include <fstream>
#include <psapi.h>
#include <shlwapi.h>
#include <string>
#include <vector>

#include "../libs/ntdll.h"

#include "../util/compat_profile.h"
#include "../util/globals.h"
#include "../util/hooking.h"
#include "../util/logger.h"
#include "../../shared/module_paths.h"
#include "../../shared/king_payload.h"

#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "ntdll.lib")

static bool eft_ready = false;
static DWORD eft_pid = 0;
static volatile LONG g_game_detected = 0;
static volatile LONG g_game_patched = 0;
static HANDLE g_pending_process = nullptr;
static HANDLE g_pending_thread = nullptr;

void patch_bytes(const HANDLE hProcess, void* address, const std::vector<std::uint8_t>& data) {
    const size_t size = data.size();
    DWORD dwOldProtect = 0;
    VirtualProtectEx(hProcess, address, size, PAGE_EXECUTE_READWRITE, &dwOldProtect);
    WriteProcessMemory(hProcess, address, data.data(), size, nullptr);
    FlushInstructionCache(hProcess, address, size);
    VirtualProtectEx(hProcess, address, size, dwOldProtect, &dwOldProtect);
}

static HMODULE find_module(const HANDLE hProcess, const char* name) {
    HMODULE hMods[1024];
    DWORD cbNeeded;
    char szModName[MAX_PATH];

    if (!EnumProcessModules(hProcess, hMods, sizeof(hMods), &cbNeeded))
    {
        return nullptr;
    }

    for (unsigned int i = 0; i < cbNeeded / sizeof(HMODULE); i++)
    {
        if (GetModuleFileNameExA(hProcess, hMods[i], szModName, sizeof(szModName) / sizeof(char)))
        {
            if (StrStrIA(szModName, name))
            {
                return hMods[i];
            }
        }
    }

    return nullptr;
}

// One patch target: the manifest symbol it comes from, and the shape of the
// write. The RVA and the validation pattern both come from the manifest — there
// is no cfg fallback and no per-build constant compiled in here.
struct PatchTarget {
    const char* name;  // manifest symbol name
    bool return_false; // true when the patch must report failure, false for a bare ret
};

static const PatchTarget kUnityPlayerTarget = {
    "be_service_check", false};

static const PatchTarget kGameAssemblyTargets[] = {
    {"load_be_client", false},
    {"be_client_start", false},
    {"be_client_init", true},
};

// Resolve a symbol to a byte-validated RVA in the target process, or 0 when the
// manifest has nothing usable for it or the live bytes disagree. A rejected
// symbol is skipped with a warning — a stale profile costs one patch, never the
// launch.
static UINT64 resolve_remote(HANDLE hProcess, uintptr_t module_base, const PatchTarget& target) {
    UINT64 rva = 0;
    std::string pattern;
    if (!compat_profile::symbol(target.name, rva, pattern))
    {
        logger::warn(std::string(target.name) + ": not in the compatibility manifest — patch skipped");
        return 0;
    }
    if (rva == 0 || pattern.empty())
    {
        logger::warn(std::string(target.name) + ": manifest declares no RVA/pattern pair — patch skipped");
        return 0;
    }

    char buf[160];
    if (!globals::remote_bytes_match(hProcess, module_base + rva, pattern))
    {
        sprintf_s(buf, "%s @ 0x%llX rejected by byte check against the live module",
            target.name, static_cast<unsigned long long>(rva));
        logger::warn(buf);
        return 0;
    }

    sprintf_s(buf, "%s @ 0x%llX (validated)", target.name,
        static_cast<unsigned long long>(rva));
    logger::info(buf);
    return rva;
}

// Redirect the BattlEye build to the plain game executable.
static std::wstring redirect_to_plain_build(LPCWSTR lpCommandLine) {
    std::wstring commandLine(lpCommandLine);
    const std::wstring from = L"EscapeFromTarkov_BE";
    const std::wstring to = L"EscapeFromTarkov";
    size_t pos = 0;
    while ((pos = commandLine.find(from, pos)) != std::wstring::npos)
    {
        commandLine.replace(pos, from.length(), to);
        pos += to.length();
    }
    return commandLine;
}

// The process-creation hooks run on arbitrary BsgLauncher/CEF threads. Only
// the thread that entered through the reflective loader has this module's
// static-CRT TLS block, so the hooks must not touch std::string, logger or any
// other CRT helper before forwarding. These three raw helpers deliberately use
// no CRT: they only scan/copy wide strings allocated with VirtualAlloc.
static size_t raw_wlen(const wchar_t* text) {
    if (!text) return 0;
    size_t length = 0;
    while (text[length]) ++length;
    return length;
}

static bool raw_contains_token(const wchar_t* text, const wchar_t* token) {
    if (!text || !token) return false;
    const size_t text_len = raw_wlen(text);
    const size_t token_len = raw_wlen(token);
    if (token_len == 0 || text_len < token_len) return false;
    for (size_t i = 0; i + token_len <= text_len; ++i) {
        size_t j = 0;
        while (j < token_len && text[i + j] == token[j]) ++j;
        if (j == token_len) return true;
    }
    return false;
}

static wchar_t* raw_redirect_command(const wchar_t* source) {
    static const wchar_t from[] = L"EscapeFromTarkov_BE";
    static const wchar_t to[] = L"EscapeFromTarkov";
    const size_t source_len = raw_wlen(source);
    wchar_t* destination = static_cast<wchar_t*>(VirtualAlloc(
        nullptr, (source_len + 1) * sizeof(wchar_t),
        MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!destination) return nullptr;

    const size_t from_len = raw_wlen(from);
    const size_t to_len = raw_wlen(to);
    size_t i = 0;
    size_t j = 0;
    while (i < source_len) {
        bool match = i + from_len <= source_len;
        if (match) {
            size_t k = 0;
            while (k < from_len && source[i + k] == from[k]) ++k;
            if (k != from_len) match = false;
        }
        if (match) {
            for (size_t k = 0; k < to_len; ++k) destination[j++] = to[k];
            i += from_len;
        } else {
            destination[j++] = source[i++];
        }
    }
    destination[j] = 0;
    return destination;
}

static void remember_pending_game(const PROCESS_INFORMATION& pi) {
    HANDLE process = nullptr;
    HANDLE thread = nullptr;
    if (DuplicateHandle(GetCurrentProcess(), pi.hProcess, GetCurrentProcess(),
            &process, PROCESS_ALL_ACCESS, FALSE, 0)
        && DuplicateHandle(GetCurrentProcess(), pi.hThread, GetCurrentProcess(),
            &thread, THREAD_ALL_ACCESS, FALSE, 0)) {
        g_pending_process = process;
        g_pending_thread = thread;
        eft_pid = GetProcessId(pi.hProcess);
        InterlockedExchange(&g_game_detected, 1);
    } else {
        if (process) CloseHandle(process);
        if (thread) CloseHandle(thread);
        InterlockedExchange(&g_game_patched, 1);
    }
}

// Resolve the entry point of a freshly created, still suspended process from its
// PEB. Returns 0 when the remote headers cannot be read.
static uintptr_t remote_entry_point(const HANDLE hProcess) {
    PROCESS_BASIC_INFORMATION pbi;
    if (!NT_SUCCESS(NtQueryInformationProcess(
            hProcess, ProcessBasicInformation, &pbi, sizeof(pbi), nullptr)))
    {
        logger::error("Failed to get pbi");
        return 0;
    }

    PEB peb = {};
    if (!ReadProcessMemory(hProcess, pbi.PebBaseAddress, &peb, sizeof(peb), nullptr))
    {
        logger::error("Failed to read the game PEB");
        return 0;
    }

    IMAGE_DOS_HEADER idh = {};
    if (!ReadProcessMemory(hProcess, peb.ImageBaseAddress, &idh, sizeof(idh), nullptr))
    {
        logger::error("Failed to read the game DOS header");
        return 0;
    }

    IMAGE_NT_HEADERS inh = {};
    if (!ReadProcessMemory(
            hProcess,
            reinterpret_cast<LPVOID>( // NOLINT(performance-no-int-to-ptr)
                reinterpret_cast<ULONG_PTR>(peb.ImageBaseAddress) + idh.e_lfanew),
            &inh,
            sizeof(inh),
            nullptr))
    {
        logger::error("Failed to read the game NT headers");
        return 0;
    }

    return inh.OptionalHeader.AddressOfEntryPoint + inh.OptionalHeader.ImageBase;
}

// A pre-parsed "XX XX ? XX" byte pattern: fixed bytes plus a per-byte wildcard
// mask. Parsed once, scanned many times, so a full-module scan does not pay
// string parsing on every candidate offset.
struct BytePattern {
    std::vector<uint8_t> bytes;
    std::vector<bool> wildcard;
    size_t length() const { return bytes.size(); }
};

static bool parse_pattern(const std::string& text, BytePattern& out) {
    out.bytes.clear();
    out.wildcard.clear();
    const auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };

    size_t i = 0;
    while (i < text.length())
    {
        while (i < text.length() && text[i] == ' ') ++i;
        if (i >= text.length()) break;
        if (text[i] == '?')
        {
            out.bytes.push_back(0);
            out.wildcard.push_back(true);
            ++i;
            if (i < text.length() && text[i] == '?') ++i; // "??" is one wildcard byte
            continue;
        }
        if (i + 1 >= text.length()) return false;
        const int hi = hex(text[i]);
        const int lo = hex(text[i + 1]);
        if (hi < 0 || lo < 0) return false;
        out.bytes.push_back(static_cast<uint8_t>((hi << 4) | lo));
        out.wildcard.push_back(false);
        i += 2;
    }
    return !out.bytes.empty();
}

static size_t find_pattern(const uint8_t* buf, size_t len, const BytePattern& pattern) {
    if (buf == nullptr || len < pattern.length()) return SIZE_MAX;
    for (size_t i = 0; i + pattern.length() <= len; ++i)
    {
        size_t j = 0;
        for (; j < pattern.length(); ++j)
        {
            if (pattern.wildcard[j]) continue;
            if (buf[i + j] != pattern.bytes[j]) break;
        }
        if (j == pattern.length()) return i;
    }
    return SIZE_MAX;
}

// Missing-manifest fallback for the one patch the game cannot start without:
// be_service_check. The manifest is the primary source (resolve_remote above);
// when it has no usable entry -- no manifest, no symbol, or a byte-checked RVA
// that no longer matches -- scan UnityPlayer.dll's executable sections for the
// stable BEService-query prologue and return its RVA. Returns 0 when not found.
//
// This deliberately reads the mapped image's own section table rather than
// trusting any compiled-in size: the whole point is to survive a game update
// that moved UnityPlayer.dll.
static UINT64 scan_unityplayer_be_service_check(const HANDLE hProcess, const uintptr_t base) {
    static const char* kBeServiceCheckPattern =
        "48 89 5C 24 20 56 48 83 EC 60 48 8B D9 E8 ? ? ? ? "
        "F2 0F 11 43 08 33 D2 33 C9 41 B8 01 00 00 00 90 FF 15";

    BytePattern pattern;
    if (!parse_pattern(kBeServiceCheckPattern, pattern)) return 0;

    IMAGE_DOS_HEADER dos = {};
    if (!ReadProcessMemory(hProcess, reinterpret_cast<LPCVOID>(base), &dos, sizeof(dos), nullptr)
        || dos.e_magic != IMAGE_DOS_SIGNATURE)
    {
        logger::warn("be_service_check fallback: UnityPlayer DOS header unreadable");
        return 0;
    }

    IMAGE_NT_HEADERS64 nt = {};
    if (!ReadProcessMemory(hProcess, reinterpret_cast<LPCVOID>(base + dos.e_lfanew), &nt, sizeof(nt), nullptr)
        || nt.Signature != IMAGE_NT_SIGNATURE)
    {
        logger::warn("be_service_check fallback: UnityPlayer NT headers unreadable");
        return 0;
    }

    const DWORD count = nt.FileHeader.NumberOfSections;
    if (count == 0 || count > 128)
    {
        logger::warn("be_service_check fallback: implausible section count");
        return 0;
    }

    const uintptr_t section_table = base + dos.e_lfanew + sizeof(DWORD)
        + sizeof(IMAGE_FILE_HEADER) + nt.FileHeader.SizeOfOptionalHeader;
    std::vector<IMAGE_SECTION_HEADER> sections(count);
    if (!ReadProcessMemory(hProcess, reinterpret_cast<LPCVOID>(section_table),
            sections.data(), sizeof(IMAGE_SECTION_HEADER) * count, nullptr))
    {
        logger::warn("be_service_check fallback: UnityPlayer section table unreadable");
        return 0;
    }

    for (const auto& section : sections)
    {
        if (!(section.Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        if (section.SizeOfRawData == 0) continue;

        std::vector<uint8_t> bytes(section.SizeOfRawData);
        if (!ReadProcessMemory(hProcess,
                reinterpret_cast<LPCVOID>(base + section.VirtualAddress),
                bytes.data(), section.SizeOfRawData, nullptr))
        {
            continue; // a partial section read skips this section, not the scan
        }

        const size_t offset = find_pattern(bytes.data(), bytes.size(), pattern);
        if (offset != SIZE_MAX)
        {
            logger::info(std::string("be_service_check fallback: pattern found at RVA 0x")
                + compat_profile::hex32(static_cast<unsigned long>(section.VirtualAddress + offset)));
            return static_cast<UINT64>(section.VirtualAddress + offset);
        }
    }

    logger::warn("be_service_check fallback: pattern not found in UnityPlayer.dll");
    return 0;
}

// The single post-create path shared by both process-creation hooks: park the
// game on its entry point, apply the BattlEye patches, then let it run. One
// implementation is what keeps the CreateProcessW fallback from creating a
// suspended process that nobody ever resumes (a game frozen at its first
// instruction, with no BattlEye patch applied).
static void launch_game(const HANDLE hProcess, const HANDLE hThread) {
    const uintptr_t entry = remote_entry_point(hProcess);
    if (entry == 0)
    {
        logger::error("Could not resolve the game entry point — no patches applied");
        // Release the launcher regardless: disable() blocks until this flag.
        eft_ready = true;
        return;
    }

    // Trampoline: EB FE is an infinite jump, so the process parks on its first
    // instruction and cannot reach the BattlEye init while we patch.
    std::vector<uint8_t> original(2, 0);
    ReadProcessMemory(hProcess, reinterpret_cast<LPVOID>(entry), original.data(), original.size(), nullptr); // NOLINT(performance-no-int-to-ptr)
    patch_bytes(hProcess, reinterpret_cast<LPVOID>(entry), {0xEB, 0xFE});                                   // NOLINT(performance-no-int-to-ptr)
    ResumeThread(hThread);

    // Wait until the thread is parked on the trap, then hold it there. For a
    // thread that has not suspended itself, GetThreadContext reports its initial
    // context — whose Rip is the entry point — so this normally succeeds on the
    // first poll. This project is x64-only (the Win32 configurations were removed
    // as dead), which is why reading Rip directly is correct here.
    CONTEXT context = {};
    context.ContextFlags = CONTEXT_CONTROL;
    bool frozen = false;
    for (int attempt = 0; attempt < 50; ++attempt)
    {
        if (GetThreadContext(hThread, &context) && context.Rip == entry)
        {
            frozen = true;
            break;
        }
        Sleep(100);
    }

    // Both the manifest and the patch bytes are resolved once, here: the
    // offsets.cfg/patterns.cfg pair this DLL used to read alongside the manifest
    // is gone, so a missing or stale profile is the only way a patch is lost.
    if (!frozen)
    {
        // The park never confirmed. Put the real entry point back and carry on
        // without the UnityPlayer patch: the GameAssembly patches below are what
        // keep BattlEye out, and a missed service check is not worth a launch that
        // hangs with the process spinning on its own trampoline.
        logger::error("Entrypoint timed out - restoring the entry point, skipping be_service_check");
        patch_bytes(hProcess, reinterpret_cast<LPVOID>(entry), original); // NOLINT(performance-no-int-to-ptr)
    }
    else
    {
        SuspendThread(hThread);

        // UnityPlayer-side patch while the game is held at its entry point.
        // be_service_check is the one patch the game cannot start without: its
        // BEService query gate closes the process before IL2CPP decrypts, so a
        // missing module or a missing manifest must not silently leave it intact.
        HMODULE hUnityPlayer = find_module(hProcess, "UnityPlayer");
        if (!hUnityPlayer)
        {
            logger::warn("UnityPlayer not loaded at entry - be_service_check skipped");
        }
        else
        {
            const auto unity_player = reinterpret_cast<uintptr_t>(hUnityPlayer);
            std::string gate_detail;
            const auto gate = compat_profile::gate_live_module(
                hProcess, unity_player, "UnityPlayer.dll", "be_service_check", gate_detail);
            if (gate == compat_profile::GateResult::Mismatch)
            {
                logger::error(gate_detail);
            }
            else if (gate == compat_profile::GateResult::Unreadable)
            {
                logger::warn(gate_detail);
            }

            // Manifest first; the built-in scan is the fallback for a missing or
            // stale manifest (the gate Mismatch above, or an entry whose RVA the
            // byte check rejects, both leave rva at 0).
            UINT64 rva = 0;
            if (gate != compat_profile::GateResult::Mismatch)
            {
                rva = resolve_remote(hProcess, unity_player, kUnityPlayerTarget);
            }
            if (rva == 0)
            {
                rva = scan_unityplayer_be_service_check(hProcess, unity_player);
            }

            if (rva != 0)
            {
                // B0 01 mov al, 1 / C3 ret — report "service OK"
                patch_bytes(hProcess,
                    reinterpret_cast<void*>(unity_player + rva), // NOLINT(performance-no-int-to-ptr)
                    {0xB0, 0x01, 0xC3});
                logger::info("Patched be_service_check (return true)");
            }
            else
            {
                logger::warn("be_service_check: no manifest entry and built-in pattern not found - patch skipped");
            }
        }

        patch_bytes(hProcess, reinterpret_cast<LPVOID>(entry), original); // NOLINT(performance-no-int-to-ptr)
        ResumeThread(hThread);
    }

    HMODULE hGameAssembly;
    while (!((hGameAssembly = find_module(hProcess, "GameAssembly"))))
    {
        Sleep(10);
    }

    // Let the loader finish mapping sections before we read/patch.
    Sleep(500);

    // The build gate: every GameAssembly RVA below belongs to the binary the
    // manifest was derived from, so a live module whose SizeOfImage or PE
    // timestamp disagrees is a game update, and the whole set is skipped with
    // one message that says so. The old failure mode was three byte-check
    // warnings, none of which mentioned that the game had changed.
    std::string assembly_gate_detail;
    const auto assembly_gate = compat_profile::gate_live_module(
        hProcess,
        reinterpret_cast<uintptr_t>(hGameAssembly),
        "GameAssembly.dll",
        "the BattlEye patches (load_be_client, be_client_start, be_client_init)",
        assembly_gate_detail);
    const bool build_mismatch = assembly_gate == compat_profile::GateResult::Mismatch;
    if (build_mismatch)
    {
        logger::error(assembly_gate_detail);
    }
    else if (assembly_gate == compat_profile::GateResult::Unreadable)
    {
        logger::warn(assembly_gate_detail);
    }

    int patches = 0;
    if (!build_mismatch)
    {
        for (const PatchTarget& target : kGameAssemblyTargets)
        {
            const UINT64 rva =
                resolve_remote(hProcess, reinterpret_cast<uintptr_t>(hGameAssembly), target);
            if (rva == 0)
            {
                continue;
            }
            auto* address = reinterpret_cast<void*>( // NOLINT(performance-no-int-to-ptr)
                reinterpret_cast<uintptr_t>(hGameAssembly) + rva);
            if (target.return_false)
            {
                // xor eax, eax; ret — Init fails cleanly instead of loading BEClient DLL
                patch_bytes(hProcess, address, {0x31, 0xC0, 0xC3});
                logger::info("Patched BattlEye.BEClient.Init -> return 0");
            }
            else
            {
                // ret — never call the BattlEye entry
                patch_bytes(hProcess, address, {0xC3});
                logger::info(std::string("Patched ") + target.name + " -> ret");
            }
            ++patches;
        }
    }

    if (patches == 0 && !build_mismatch)
    {
        logger::error(
            "No GameAssembly BE targets patched — game runs with BattlEye intact "
            "(the manifest must declare an RVA and a validation pattern for each of "
            "load_be_client, be_client_start and be_client_init)");
    }

    logger::info("Disabler patches applied, total patches: " + std::to_string(patches));
    eft_ready = true;
}

using CreateProcessInternalW_t = BOOL(WINAPI*)(
    HANDLE hUserToken,
    LPCWSTR lpApplicationName,
    LPWSTR lpCommandLine,
    LPSECURITY_ATTRIBUTES lpProcessAttributes,
    LPSECURITY_ATTRIBUTES lpThreadAttributes,
    BOOL bInheritHandles,
    DWORD dwCreationFlags,
    LPVOID lpEnvironment,
    LPCWSTR lpCurrentDirectory,
    LPSTARTUPINFOW lpStartupInfo,
    LPPROCESS_INFORMATION lpProcessInformation,
    PHANDLE hRestrictedUserToken);

using CreateProcessW_t = BOOL(WINAPI*)(
    LPCWSTR lpApplicationName,
    LPWSTR lpCommandLine,
    LPSECURITY_ATTRIBUTES lpProcessAttributes,
    LPSECURITY_ATTRIBUTES lpThreadAttributes,
    BOOL bInheritHandles,
    DWORD dwCreationFlags,
    LPVOID lpEnvironment,
    LPCWSTR lpCurrentDirectory,
    LPSTARTUPINFOW lpStartupInfo,
    LPPROCESS_INFORMATION lpProcessInformation);

// The hook objects own the patched bytes and the trampoline, so they have to
// outlive every call into the trampolines below - they are file-scope and are
// only released in disabler::exit(). SafetyHook has no transaction object: the
// equivalent of Detours' DetourAttach(&original, &detour) is create(), and the
// trampoline is read back with original<T>().
static SafetyHookInline create_process_internal_w_hook;
static SafetyHookInline create_process_w_hook;

static CreateProcessInternalW_t oCreateProcessInternalW = nullptr;
static CreateProcessW_t oCreateProcessW = nullptr;

BOOL WINAPI hkCreateProcessW(
    LPCWSTR lpApplicationName,
    LPWSTR lpCommandLine,
    LPSECURITY_ATTRIBUTES lpProcessAttributes,
    LPSECURITY_ATTRIBUTES lpThreadAttributes,
    BOOL bInheritHandles,
    DWORD dwCreationFlags,
    LPVOID lpEnvironment,
    LPCWSTR lpCurrentDirectory,
    LPSTARTUPINFOW lpStartupInfo,
    LPPROCESS_INFORMATION lpProcessInformation) {
    // No CRT/STL/logging here: this runs on arbitrary BsgLauncher threads,
    // which have no static-CRT TLS block for this manually mapped module.
    if (lpCommandLine && raw_contains_token(lpCommandLine, L"EscapeFromTarkov_BE")
        && InterlockedCompareExchange(&g_game_detected, 0, 0) == 0) {
        wchar_t* redirected = raw_redirect_command(lpCommandLine);
        if (redirected) {
            STARTUPINFOW si{};
            si.cb = sizeof(si);
            PROCESS_INFORMATION pi{};
            const BOOL ret = oCreateProcessW(
                nullptr, redirected, nullptr, nullptr, FALSE, CREATE_SUSPENDED,
                nullptr, lpCurrentDirectory, &si, &pi);
            VirtualFree(redirected, 0, MEM_RELEASE);
            if (!ret) return ret;

            // Only park the game here. The reflective-loader thread has this
            // module's TLS block and owns the CRT-heavy patch/inject work.
            remember_pending_game(pi);
            // Do not let BsgLauncher resume the game before the loader thread
            // has patched UnityPlayer's BattlEye gate and GameAssembly.
            for (int wait = 0; wait < 3000; ++wait) {
                if (InterlockedCompareExchange(&g_game_patched, 0, 0) != 0) break;
                Sleep(10);
            }
            if (lpProcessInformation) *lpProcessInformation = pi;
            else {
                CloseHandle(pi.hProcess);
                CloseHandle(pi.hThread);
            }
            return ret;
        }
    }

    return oCreateProcessW(
        lpApplicationName,
        lpCommandLine,
        lpProcessAttributes,
        lpThreadAttributes,
        bInheritHandles,
        dwCreationFlags,
        lpEnvironment,
        lpCurrentDirectory,
        lpStartupInfo,
        lpProcessInformation);
}

BOOL WINAPI hkCreateProcessInternalW(
    HANDLE hUserToken,
    LPCWSTR lpApplicationName,
    LPWSTR lpCommandLine,
    LPSECURITY_ATTRIBUTES lpProcessAttributes,
    LPSECURITY_ATTRIBUTES lpThreadAttributes,
    BOOL bInheritHandles,
    DWORD dwCreationFlags,
    LPVOID lpEnvironment,
    LPCWSTR lpCurrentDirectory,
    LPSTARTUPINFOW lpStartupInfo,
    LPPROCESS_INFORMATION lpProcessInformation,
    PHANDLE hRestrictedUserToken) {
    if (lpCommandLine && raw_contains_token(lpCommandLine, L"EscapeFromTarkov_BE")
        && InterlockedCompareExchange(&g_game_detected, 0, 0) == 0) {
        wchar_t* redirected = raw_redirect_command(lpCommandLine);
        if (redirected) {
            STARTUPINFOW si{};
            si.cb = sizeof(si);
            PROCESS_INFORMATION pi{};
            const BOOL ret = oCreateProcessInternalW(
                hUserToken, nullptr, redirected, nullptr, nullptr, FALSE,
                CREATE_SUSPENDED, nullptr, lpCurrentDirectory, &si, &pi,
                hRestrictedUserToken);
            VirtualFree(redirected, 0, MEM_RELEASE);
            if (!ret) return ret;

            remember_pending_game(pi);
            for (int wait = 0; wait < 3000; ++wait) {
                if (InterlockedCompareExchange(&g_game_patched, 0, 0) != 0) break;
                Sleep(10);
            }
            if (lpProcessInformation) *lpProcessInformation = pi;
            else {
                CloseHandle(pi.hProcess);
                CloseHandle(pi.hThread);
            }
            return ret;
        }
    }

    return oCreateProcessInternalW(
        hUserToken,
        lpApplicationName,
        lpCommandLine,
        lpProcessAttributes,
        lpThreadAttributes,
        bInheritHandles,
        dwCreationFlags,
        lpEnvironment,
        lpCurrentDirectory,
        lpStartupInfo,
        lpProcessInformation,
        hRestrictedUserToken);
}

namespace disabler {
    DWORD disable() {
        if (king_payload::enabled()) {
            logger::info("Disabler Enabled (memory payload)");
        } else {
        std::ifstream config_file(module_paths::launcher_config_path());
        if (config_file)
        {
            std::string enabled_string;
            for (int i = 0; i < 4; ++i)
            {
                std::getline(config_file, enabled_string);
            }
            enabled_string = enabled_string.substr(9);
            if (enabled_string != "true") return 0;
        }
        else
        {
            return 0;
        }
        logger::info("Disabler Enabled");
        config_file.close();
        }

        logger::info("Setting up CreateProcessInternalW hook...");

        // Detours needed DetourRestoreAfterWith() here to clear payloads left by
        // a previous Detours-based injection into the same launcher process.
        // SafetyHook keeps no such on-disk payload, so there is nothing to
        // restore: the two hooks below are the only patched code this DLL owns.
        auto* const create_process_internal_w =
            hooking::resolve_export("KernelBase.dll", "CreateProcessInternalW");
        if (create_process_internal_w == nullptr)
        {
            logger::error("CreateProcessInternalW not found in KernelBase.dll");
            return 0;
        }
        logger::info(
            "Found CreateProcessInternalW at: " + std::to_string(reinterpret_cast<uintptr_t>(create_process_internal_w)));

        auto created_internal =
            SafetyHookInline::create(create_process_internal_w, hkCreateProcessInternalW);
        if (!created_internal)
        {
            logger::error("Failed to hook CreateProcessInternalW: " + hooking::error_string(created_internal.error()));
            return 0;
        }

        create_process_internal_w_hook = std::move(created_internal.value());
        oCreateProcessInternalW = create_process_internal_w_hook.original<CreateProcessInternalW_t>();
        logger::info("CreateProcessInternalW hook installed, waiting for game launch...");

        // Also hook CreateProcessW as a fallback
        auto* const create_process_w = hooking::resolve_export("KernelBase.dll", "CreateProcessW");
        if (create_process_w == nullptr)
        {
            logger::warn("CreateProcessW not found in KernelBase.dll");
        }
        else if (auto created_w = SafetyHookInline::create(create_process_w, hkCreateProcessW); !created_w)
        {
            logger::warn("Failed to hook CreateProcessW: " + hooking::error_string(created_w.error()));
        }
        else
        {
            create_process_w_hook = std::move(created_w.value());
            oCreateProcessW = create_process_w_hook.original<CreateProcessW_t>();
            logger::info("CreateProcessW hook also installed");
        }

        // Wait for game launch with timeout (5 minutes)
        int timeout_ms = 300000;
        int elapsed = 0;
        while (InterlockedCompareExchange(&g_game_detected, 0, 0) == 0
            && elapsed < timeout_ms)
        {
            Sleep(100);
            elapsed += 100;
        }

        if (InterlockedCompareExchange(&g_game_detected, 0, 0) == 0)
        {
            logger::error("Timeout waiting for game launch after " + std::to_string(timeout_ms / 1000) + " seconds");
            return 0;
        }

        HANDLE pending_process = g_pending_process;
        HANDLE pending_thread = g_pending_thread;
        if (!pending_process || !pending_thread)
        {
            logger::error("Game launch was detected, but the suspended process handles are missing");
            InterlockedExchange(&g_game_patched, 1);
            return 0;
        }

        // The hook only parked the game. Patching and stage2 injection run here,
        // on the reflective-loader thread, where this module's CRT TLS is valid.
        logger::info("Game process parked suspended, PID: " + std::to_string(eft_pid));
        launch_game(pending_process, pending_thread);
        InterlockedExchange(&g_game_patched, 1);
        CloseHandle(pending_process);
        CloseHandle(pending_thread);
        g_pending_process = nullptr;
        g_pending_thread = nullptr;
        return eft_pid;
    }

    void exit() {
        // Detours' DetourDetach only ever removed the CreateProcessInternalW
        // hook, which left the CreateProcessW fallback still patched in a
        // process that could go on calling it. Both are released here; a hook
        // that was never installed is simply empty.
        create_process_w_hook.reset();
        create_process_internal_w_hook.reset();
        oCreateProcessW = nullptr;
        oCreateProcessInternalW = nullptr;
    }
} // namespace disabler
