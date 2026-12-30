#pragma once

#include <Windows.h>

#include <cstdint>
#include <cstdio>
#include <string>

namespace compat_profile {
    // Cache the launcher DLL directory. Call once from the worker init thread,
    // before anything else; the profile root is <dll dir>/compatibility/profiles.
    void init(HMODULE module);

    // Absolute path of the bypass log file
    // (<dll dir>/tarkovaddons_launcher_log.txt), or a bare filename when the
    // directory cannot be resolved.
    std::string log_path();

    // A module as the manifest identifies it: SizeOfImage and the PE
    // TimeDateStamp. Both are immutable in the mapped image, so a live module
    // can be measured against the manifest at any point after it loads.
    struct ModuleIdentity {
        unsigned long size = 0;
        unsigned long pe_timestamp = 0;
    };

    struct IdentityVerdict {
        bool mismatch = false;
        std::string detail;
    };

    inline std::string hex32(const unsigned long value) {
        char buffer[16] = {};
        std::snprintf(buffer, sizeof(buffer), "0x%08lX", value);
        return buffer;
    }

    // The decision half of the build gate: no I/O, so a test can hold it.
    //
    // A mismatch is the loud case this gate exists for. It names the profile,
    // the build the profile targets, both halves of both identities, and what
    // was skipped -- because the failure it replaces was a per-symbol warning
    // that never said "the game has updated".
    inline IdentityVerdict compare_identity(
        const std::string& profile_id,
        const std::string& game_version,
        const char* module,
        const ModuleIdentity& expected,
        const ModuleIdentity& live,
        const char* consequence) {
        IdentityVerdict verdict;
        if (expected.size == live.size && expected.pe_timestamp == live.pe_timestamp) return verdict;

        verdict.mismatch = true;
        verdict.detail =
            "GAME BUILD MISMATCH: compatibility profile " + profile_id
            + " targets " + game_version + ", but the running " + module
            + " is SizeOfImage " + std::to_string(live.size) + " / timestamp " + hex32(live.pe_timestamp)
            + " and the profile declares " + std::to_string(expected.size) + " / timestamp "
            + hex32(expected.pe_timestamp)
            + " -- the game has probably updated. Refresh compatibility/profiles "
              "(compatibility/REFRESH_RUNBOOK.md). Skipping: " + consequence + ".";
        return verdict;
    }

    // Load the best compatibility manifest under the profile root. Selection is
    // by profile status, not by game version: deploy.py ships one profile, and
    // the identity gate below is what decides whether that profile belongs to
    // the binary that is actually running. Returns true and fills `detail` with
    // the profile id, its declared game version and the symbol/patchable counts
    // on success; fills `detail` with the reason on failure.
    bool load_manifest(std::string& detail);

    // True once a manifest has been loaded.
    bool available();
    std::string profile_id();

    // The profile's declared game version ("unknown" when it declares none).
    std::string game_version();

    // The manifest's identity for `module`, or false when it declares none.
    bool expected_identity(const char* module, ModuleIdentity& identity_out);

    // Measure a live module in `process`: SizeOfImage and PE timestamp, both
    // read from the mapped image's own headers. Returns false plus `detail`
    // when they cannot be read.
    bool read_live_identity(HANDLE process, uintptr_t base, ModuleIdentity& identity_out,
                            std::string& detail);

    enum class GateResult {
        Match,      // the profile targets this binary
        Mismatch,   // it does not: `detail` says so, loudly
        Unreadable, // the live identity could not be measured: `detail` says why
    };

    // The gate every manifest-driven patch passes through. On Match the patch
    // may proceed. On Mismatch the caller must log `detail` at error level and
    // skip its patches: the offsets belong to a different binary. On Unreadable
    // the build could not be verified at all -- the caller warns and proceeds,
    // because the per-symbol byte check still guards every write and refusing
    // to patch a game that is merely hard to read would leave BattlEye intact.
    //
    // `module` is the manifest's own key ("UnityPlayer.dll", "GameAssembly.dll")
    // and `consequence` names what the caller is about to skip, so the mismatch
    // message says what was lost and not merely that something was.
    GateResult gate_live_module(HANDLE process, uintptr_t base, const char* module,
                                const char* consequence, std::string& detail);

    // The manifest is the ONLY offset source for this DLL: the legacy
    // offsets.cfg/patterns.cfg fallback and the per-build constants that used
    // to be compiled in are both gone. One lookup hands back everything a
    // patch needs — the declared RVA and the validation pattern that must match
    // the live target at that RVA.
    //
    // Returns false when the symbol is absent. `rva_out` is 0 when the symbol
    // is present but unresolved (rva: null), and `pattern_out` is empty when
    // the symbol declares no pattern; a patch needs both to be safe.
    bool symbol(const char* name, UINT64& rva_out, std::string& pattern_out);
} // namespace compat_profile
