#include <windows.h>
#include <string.h>

#include "feature/disabler.h"
#include "feature/injector.h"
#include "feature/spoofer.h"
#include "util/compat_profile.h"
#include "util/globals.h"
#include "util/logger.h"

static void stage_trace(const char* text) {
    wchar_t path[1024] = {};
    const DWORD n = GetEnvironmentVariableW(L"KING_STAGE1_TRACE", path, 1024);
    if (n == 0 || n >= 1024) return;
    HANDLE file = CreateFileW(path, FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(file, text, static_cast<DWORD>(strlen(text)), &written, nullptr);
    CloseHandle(file);
}

DWORD WINAPI init(LPVOID parameter) {
    // Everything deferrable runs here, on the worker thread — nothing in the
    // attach path touches std::filesystem, JSON, or the loader lock.
    const HMODULE hModule = static_cast<HMODULE>(parameter);
    stage_trace("stage1 init enter\n");
    compat_profile::init(hModule);
    stage_trace("stage1 profile init done\n");
    logger::set_file_log(compat_profile::log_path());
    stage_trace("stage1 file log configured\n");
    logger::info("TarkovLauncherBypass.dll attached");
    logger::info("Worker thread init starting...");
    stage_trace("stage1 logger first lines done\n");

    // The compatibility manifest is the ONLY source of patch addresses and
    // signatures for this DLL. It is still not load-bearing for attach: a
    // missing or stale manifest only means fewer/skipped patches, never a dead
    // launcher — every patch is byte-validated against the live target.
    std::string detail;
    if (compat_profile::load_manifest(detail))
    {
        stage_trace("stage1 manifest loaded\n");
        logger::info("Compatibility manifest loaded: " + detail);
    }
    else
    {
        logger::warn("Compatibility manifest not loaded (" + detail + ") - no patches will be applied");
        // A missing/stale manifest is the normal first-run state after a game
        // update: the mod still launches (the game reaches be_stage) and dumps the
        // freshly-decrypted GameAssembly.dll + global-metadata.dat next to the game
        // executable so a new manifest can be derived. No BE patch is attempted
        // here without a manifest -- the RVAs are unknown.
        logger::info("First-run: a decrypted GameAssembly.dll / global-metadata.dat dump "
                     "is expected under the game directory (compatibility/REFRESH_RUNBOOK.md)");
    }

    // spoof hwid
    logger::info("Initializing spoofer...");
    spoofer::init();
    stage_trace("stage1 spoofer done\n");

    // inject on start
    logger::info("Initializing injector...");
    injector::init();
    stage_trace("stage1 injector init done\n");

    // disable anticheat (blocks until the game launch hook has run)
    logger::info("Initializing disabler (this will block until game launches)...");
    stage_trace("stage1 before disabler\n");
    DWORD eft_pid = disabler::disable();
    stage_trace("stage1 after disabler\n");

    if (eft_pid != 0)
    {
        logger::info("Game launched with PID: " + std::to_string(eft_pid) + ", proceeding to stage2 injection");
        Sleep(250);
        // inject dlls
        if (injector::should_inject_res())
        {
            logger::info("Injector enabled, injecting stage2 DLLs...");
            for (auto dll : injector::dlls_res())
            {
                logger::info("Injecting stage2: " + dll);
                injector::inject(eft_pid, dll);
                stage_trace("stage1 stage2 inject returned\n");
            }
            logger::info("Stage2 injection complete");
        }
        else
        {
            logger::warn("Injector disabled, skipping stage2 injection");
        }
        // do spoofing for game
        spoofer::game(eft_pid);

        logger::info("Exiting");
        Sleep(500);
        exit(0); // NOLINT(concurrency-mt-unsafe)
    }
    logger::info("No game launched this run — launcher stays open");
    return 0;
}

void detatch() {
    disabler::exit();
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved) {
    switch (ul_reason_for_call)
    {
    case DLL_PROCESS_ATTACH:
        stage_trace("stage1 DllMain enter\n");
        DisableThreadLibraryCalls(hModule);
        // Defer everything (profile init, file log, manifest load) onto the
        // worker thread — nothing here runs under the loader lock.
        // Stay on the reflective-loader thread: no module TLS is registered for
        // a manually mapped image, so a new worker thread would lose TLS.
        init(hModule);
        break;
    case DLL_THREAD_ATTACH:
    case DLL_THREAD_DETACH:
        // Nothing to do. These used to fall through to detatch(), which removed
        // the process-creation hooks on every thread the launcher created —
        // tearing them down moments after installing them, and doing it under
        // the loader lock on a thread that is on its way out.
        break;
    case DLL_PROCESS_DETACH:
        if (lpReserved != nullptr)
        {
            break;
        }
        detatch();
        break;
    default:;
    }

    return TRUE;
}
