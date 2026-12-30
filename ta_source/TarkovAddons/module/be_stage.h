#pragma once

// BattlEye-neutralization stage -- the early bootstrap work the separate
// TarkovAddons/diag trampoline used to do, folded into the main mod.
//
// It runs at process start, before the mod's own init(): it waits for
// GameAssembly.dll to load, confirms its PE identity, waits for IL2CPP to
// decrypt the executable sections, then patches the three known BattlEye
// functions in-process (each site first validated against the manifest
// symbol's pattern when one is declared). On a matching build the decrypted
// GameAssembly.dll dump is opt-in (TA_DUMP=1) and writes the pre-patch bytes
// at the patch sites, so captures stay clean reference images.
//
// On an identity mismatch (a game update with no usable manifest yet) the
// stage takes the first-run path: it waits for the sections to be fully
// plaintext, auto-searches the three targets by scored near-match against
// the compiled-in patterns (patching only a unique, high-confidence,
// .pdata-aligned hit), saves the decrypted dump, and only then releases the
// boot waiters and signals abort -- the addon stops loading at that choke
// point instead of resolving stale offsets, leaving the dump and the search
// log (ta_diag_log.txt) as the starting point for deriving a fresh profile
// (compatibility/REFRESH_RUNBOOK.md).
//
// It is deliberately self-contained (single TU, no mod project dependencies,
// C stdio log to ta_diag_log.txt) so a broken mod build cannot cost the
// BattlEye neutralization -- the same isolation the old trampoline provided,
// now inside one DLL.
namespace be_stage {

    // Decrypt-ready observer. run() invokes this exactly once, from the be_stage
    // thread, the moment its whole-image decrypt scan first observes the
    // executable sections plaintext. Registered by the boot wiring (dllmain.cpp)
    // so this stage stays self-contained: it does not include il2cpp_offsets.h,
    // it just invokes whatever observer was registered before it ran.
    using decrypt_ready_callback_t = void (*)();
    void set_decrypt_ready_callback(decrypt_ready_callback_t callback);

    // Boot-abort observer. run() invokes this exactly once, on the
    // identity-mismatch path after the decrypted dump has been saved: the
    // registrant (dllmain.cpp) publishes it through il2cpp_offsets' boot-abort
    // flag, which init() checks at its choke point and stops the addon load.
    // Never invoked on a matching build.
    using abort_callback_t = void (*)();
    void set_abort_callback(abort_callback_t callback);

    // Run the stage to completion and return. Never throws; every failure is
    // logged and non-fatal (a missed patch is a degraded launch, not a hang).
    void run();

} // namespace be_stage
