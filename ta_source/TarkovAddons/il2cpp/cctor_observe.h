#pragma once
// cctor-observation hook. Records, in il2cpp::cctor_done_table, every
// Il2CppClass* whose static constructor (cctor) starts, by hooking the game's
// il2cpp_runtime_class_init body (unity6_body::runtime_class_init, 0x5E48E0).
//
// Why a hook instead of reading the class's own `initialized` bit: Class::Init
// (0x5DB4F0) publishes `initialized` (0x135 bit 1) but does NOT run the cctor.
// The cctor runs later, inside il2cpp_runtime_class_init, which is exactly what
// this observes. Observing it (rather than priming it ourselves) is the "be
// lazy like the game" rule: il2cpp_class_cctor_done() then tells the static
// field readers when the game has actually run the cctor.
#include "exports.h"
#include "../../external/safetyhook/safetyhook.hpp"

namespace il2cpp {
    // Trampoline + live hook object. The hook object must stay alive for the
    // process (its destructor resets the hook), so both are namespace-level.
    inline void (*g_o_runtime_class_init)(Il2CppClass*) = nullptr;
    inline SafetyHookInline g_hook_runtime_class_init;
    inline bool g_cctor_hook_installed = false;

    // The detour handler. Allocation-free, lock-free, no logging: it runs on
    // game threads and may run inside the cctor itself. One lock-free insert,
    // then the trampoline resumes the real body.
    inline void hk_runtime_class_init(Il2CppClass* klass) {
        cctor_done_insert(klass);
        if (g_o_runtime_class_init)
            g_o_runtime_class_init(klass);
    }

    // Install once, idempotently, after il2cpp_offsets::init() has populated
    // module_base. The hook is created StartDisabled so the trampoline is
    // captured before any caller can reach the handler -- the game runs cctors
    // concurrently during boot, and a null trampoline in that window would drop
    // the real cctor.
    inline void install_cctor_observation_hook() {
        if (g_cctor_hook_installed)
            return;

        const uintptr_t body = il2cpp_offsets::unity6_body::addr(
            "unity6_body_runtime_class_init",
            il2cpp_offsets::unity6_body::runtime_class_init);

        auto created = safetyhook::InlineHook::create(
            reinterpret_cast<void*>(body),
            reinterpret_cast<void*>(&hk_runtime_class_init),
            safetyhook::InlineHook::StartDisabled);
        if (!created) {
            logger::warn("cctor-observation hook FAILED (inline hook): il2cpp_runtime_class_init");
            return;
        }

        g_o_runtime_class_init = created->original<void (*)(Il2CppClass*)>();
        g_hook_runtime_class_init = std::move(*created);
        if (!g_hook_runtime_class_init.enable()) {
            logger::warn("cctor-observation hook FAILED (enable): il2cpp_runtime_class_init");
            return;
        }

        g_cctor_hook_installed = true;
        logger::info("cctor-observation hook installed on il2cpp_runtime_class_init");
    }
} // namespace il2cpp
