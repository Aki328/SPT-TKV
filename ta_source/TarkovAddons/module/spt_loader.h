#pragma once
#include <filesystem>
#include <system_error>
#include "../../shared/module_paths.h"
#include "../util/debug_gate.h"

// spt_loader.h -- detect whether the game process was started under SPT's own
// loader (BepInEx / Doorstop / SptLoader) rather than by this mod's manual map.
//
// When SPT is present it already applies the offline-forcing and cutscene
// patches this mod ports from it (the spt_* headers plus always_on.h's
// offline-forcing hooks), so those must not install -- installing them would
// double-apply the same patches on top of SPT's own.
//
// The PRIMARY signal is the TA_SPT_LOADED environment variable, set by the
// TarkovAddons.SptLoader managed plugin immediately before it
// NativeLibrary.Load's this DLL. A fault-safe filesystem probe of the game
// directory (resolved once at DLL_PROCESS_ATTACH by module_paths::init and
// cached) remains as the FALLBACK for an older loader that predates the env
// var. Both are cheap, idempotent, and touch neither the network (no
// SPT-server port probe) nor the loaded-module list.

namespace spt_loader {
    // Set once, at init, before any hook install. always_on::init() is the only
    // writer and reader, and it runs on one init thread, so a plain bool
    // suffices (no cross-thread access, no atomics).
    inline bool g_spt_loader_present = false;

    inline bool path_exists(const std::filesystem::path& p) {
        std::error_code ec;
        return std::filesystem::exists(p, ec); // error_code overload: never throws
    }

    // The probe. Returns true when the managed SPT loader plugin signalled us
    // via TA_SPT_LOADED, or, failing that, when an SPT loader marker exists in
    // the game directory. `winhttp.dll` here is Doorstop's injection proxy (the
    // real winhttp.dll lives in System32), never the game's own DLL.
    inline bool spt_detected() {
        // Primary signal: the managed plugin sets TA_SPT_LOADED immediately
        // before NativeLibrary.Load, so it is visible during DllMain. Any
        // non-empty value counts (config_get returns the raw string, so a
        // non-empty string means set).
        if (!config_get("TA_SPT_LOADED").empty())
            return true;

        const std::filesystem::path dir = module_paths::dll_directory_wide();
        if (dir.empty()) return false;

        // Fallback loader markers (older SPT loaders that predate the env var
        // leave only these on disk), most specific first.
        if (path_exists(dir / L"BepInEx"))             return true;
        if (path_exists(dir / L"doorstop_config.ini")) return true;
        if (path_exists(dir / L"winhttp.dll"))         return true;

        // SPT-specific markers: SptLoader is a directory or DLL depending on the
        // SPT release; spt-server is the local server binary/directory.
        const std::filesystem::path sp_marks[] = {
            dir / L"SptLoader.dll",
            dir / L"SptLoader",
            dir / L"spt-server",
            dir / L"spt-server.exe",
        };
        for (const std::filesystem::path& p : sp_marks) {
            if (path_exists(p)) return true;
        }
        return false;
    }

    // Run once at init: set the flag fault-safely. The probe is deliberately not
    // self-memoising -- always_on::init() runs once per process, so a single call
    // here IS the "run once" guard.
    inline void detect_once() {
        g_spt_loader_present = spt_detected();
    }
} // namespace spt_loader
