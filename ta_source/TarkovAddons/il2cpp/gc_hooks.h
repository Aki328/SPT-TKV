#pragma once

// gc_hooks -- the mod's GC instrumentation, contained in ONE place.
//
// WHAT LIVES HERE
//
//   * the obfuscated GC export aliases for build 1.3.5.1.48982 (collect,
//     start_incremental_collection, get_used_size, get_heap_size, disable,
//     enable) and the anchor-table derivation they share with the resolver;
//   * the resolved g_gc_* function pointers / export bodies;
//   * gc_code_still_encrypted() -- the per-cluster decrypt gate, which also
//     publishes il2cpp_offsets::mark_executable_sections_decrypted() the first
//     time the GC export cluster reads plaintext;
//   * resolve_gc_exports() + the collection-count detour install.
//
// This was extracted from util/boot_profiler.h when the TA_BOOT_PROFILE=1
// sampler was removed (the boot stall it diagnosed was the /LTCG link, since
// fixed). The sampler was the only reader of the collection counters, so the
// counters are now written but no longer sampled; the resolution code is kept
// because gc_pause.h shares the same export aliases + anchor table, and
// gc_code_still_encrypted() remains a decrypt-ready producer.
//
// gc_pause.h includes this header for kGcDisableAlias / kGcEnableAlias (and the
// anchor table above); resolve_gc_exports() below resolves the collect /
// get_used_size / get_heap_size side.

#include <windows.h>
#include <atomic>
#include <cstdint>
#include <format>
#include <string>
#include <utility>

#include "il2cpp_offsets.h"
#include "../util/logger.h"
#include "../../external/safetyhook/safetyhook.hpp"

namespace il2cpp {

    // ------------------------------------------------------ export aliases ----

    // Obfuscated export aliases for the GC APIs in build 1.3.5.1.48982, derived
    // from the UnityPlayer IL2CPP resolver anchor table.
    //
    // GameAssembly's gc/gchandle section is shifted one position relative to the
    // stock header (game anchor N = stock header N+1), the same off-by-one the
    // compatibility-profile manifest already documents and corrects for
    // il2cpp_gchandle_*. The first derivation matched the resolver anchor directly
    // to il2cpp-api-functions.h and so landed one export LATE for every gc/gchandle
    // symbol: kGcGetHeapSizeAlias resolved to il2cpp_gc_wbarrier_set_field (a WRITE
    // barrier, `mov [rdx], r8`), which, called as a no-arg getter, wrote through
    // garbage RDX=0x4A. Each alias below is therefore the resolver anchor ONE
    // EARLIER than the header's index for the semantic name, and each resolved RVA
    // is confirmed against the decrypted GameAssembly export table + disassembly:
    //
    //   il2cpp_gc_collect                  header 100 -> anchor 99  (0x66AE80)
    //   il2cpp_gc_start_incremental_collection  header 102 -> anchor 101 (0x66AEB0)
    //   il2cpp_gc_disable                  header 103 -> anchor 102 (0x66AED0)
    //   il2cpp_gc_enable                   header 104 -> anchor 103 (0x66AF20)
    //   il2cpp_gc_is_disabled              header 105 -> anchor 104 (0x66AF70)
    //   il2cpp_gc_get_used_size            header 110 -> anchor 109 (0x66AFC0)
    //   il2cpp_gc_get_heap_size            header 111 -> anchor 110 (0x66AFD0)
    //   il2cpp_gc_wbarrier_set_field       (0x66AFE0, resolved by its exact export
    //                                      alias from the same decrypted export table)
    //
    // Resolved RVAs confirmed against GameDump/135148982/GameAssembly_decrypted.dll:
    // gc_collect (0x66AE80) is `call init; jmp GC_gcollect`, gc_start_incremental
    // (0x66AEB0) is a conditional -> collect, gc_disable (0x66AED0) is
    // `inc [GC_dont_gc]`, gc_enable (0x66AF20) is `dec [GC_dont_gc]`,
    // gc_is_disabled (0x66AF70) is `cmp [GC_dont_gc],0; setne al; ret`, and the two
    // getters (0x66AFC0 / 0x66AFD0) are `mov rax,[A]; sub rax,[B]; ret`.
    // 1.4.0.0.49581 resolver aliases (anchor table unchanged, aliases rotated).
    inline constexpr const char* kGcCollectAlias =
        "tqf365nzvdWne2d4foYRfNL2lLnWSAdxREDPdYJZxaIlH8YMkMxCo11TOmSvRBR4";
    inline constexpr const char* kGcStartIncrementalAlias =
        "SyVBnmTIyYu7X2sZgW9KPbfRWX2WrIBV6wziambPVaScq4KyxhIJaJVYteOzu7rZ";
    inline constexpr const char* kGcGetUsedSizeAlias =
        "s54ycZKyV7BLkNVyAQs72KdhwWGunGDdFlzD28BMesIA04IEkfobxlTV2Wcqsplo";
    inline constexpr const char* kGcGetHeapSizeAlias =
        "zxg8nrGCoP2JcMqBockisBPuCOLf6ltYht6DYJr2IWXRskTpFLbqfc5cSVGJQBFd";
    inline constexpr const char* kGcDisableAlias =
        "sJbACkZ3UuZPtdA2nEzka2UwLLY6IMvYT3PR2k5nsPYQUgEqNWmZIhYEZOZ0v2ui";
    inline constexpr const char* kGcEnableAlias =
        "Za5AxT9cIl1vddMFgHtWAFqMel2oue1zuQRTke33WjrwpCBVcuUXIIRDUtwm1VSD";
    inline constexpr const char* kGcWriteBarrierAlias =
        "sdBSPXMOVrJGO7br5vJujcTex4UccRmhqTvoTaKS8wFYCzyUUpOu1k3tuwuUcJLd";

    // ------------------------------------------------------------- state -----

    // GC export resolution (one-time, idempotent). The exports in this build are
    // obfuscated aliases (see the profile manifest/resolver), so resolution is by
    // the alias name through il2cpp_offsets::resolve_export_body rather than the
    // plain semantic name (which GetProcAddress cannot see).
    inline int64_t (*g_gc_get_used_size)(void) = nullptr;
    inline int64_t (*g_gc_get_heap_size)(void) = nullptr;
    inline bool g_gc_resolved = false;
    inline bool g_gc_resolve_attempted = false;

    // Raw export-body addresses for the collection detours, resolved once
    // alongside the getters but INSTALLED later: the .il2cpp code they point at
    // is ciphertext until the game's IL2CPP init decrypts it, and safetyhook must
    // not read or patch ciphertext (it would copy garbage into the trampoline and
    // the later decrypt would overwrite the jump). g_gc_hooks_installed marks the
    // deferred install as done; the caller retries until then.
    inline PVOID g_gc_collect_body = nullptr;
    inline PVOID g_gc_start_incremental_body = nullptr;
    inline bool g_gc_hooks_installed = false;

    // Collection counters, incremented by the detour handlers with one relaxed
    // atomic add and nothing else (no allocation, no lock, no logging).
    inline std::atomic<uint64_t> g_gc_collect_count{0};
    inline std::atomic<uint64_t> g_gc_incremental_count{0};

    // Write barrier (il2cpp_gc_wbarrier_set_field). Resolved alongside the GC
    // aliases; every first-party reference-field store goes through the wrapper
    // below, which fails closed (returns false) when the pointer is unresolved.
    // The barrier itself writes the slot and then marks it (GenericStore +
    // GC_END_STUBBORN_CHANGE): callers must NOT write the slot a second time.
    using gc_wbarrier_fn = void (*)(void* obj, void** slot, void* value);
    inline gc_wbarrier_fn g_gc_wbarrier_set_field = nullptr;

    inline bool gc_wbarrier_set_field(void* obj, void** slot, void* value) {
        if (!g_gc_wbarrier_set_field) return false;
        g_gc_wbarrier_set_field(obj, slot, value);
        return true;
    }

    // Trampolines + live hook objects. The hook objects must stay alive for the
    // process (their destructor resets the hook), so they are namespace-level.
    inline void (*o_gc_collect)(int) = nullptr;
    inline void (*o_gc_start_incremental_collection)(void) = nullptr;
    inline SafetyHookInline g_hook_gc_collect;
    inline SafetyHookInline g_hook_gc_start_incremental;

    // The collection detour handlers. One relaxed atomic add, then the trampoline
    // call. No allocation, no lock, no logging -- these run on game threads and
    // may run inside the GC itself.
    inline void hk_gc_collect(int maxGenerations) {
        g_gc_collect_count.fetch_add(1, std::memory_order_relaxed);
        if (o_gc_collect) o_gc_collect(maxGenerations);
    }

    inline void hk_gc_start_incremental_collection() {
        g_gc_incremental_count.fetch_add(1, std::memory_order_relaxed);
        if (o_gc_start_incremental_collection) o_gc_start_incremental_collection();
    }

    // True while the resolved GC export bodies are still ciphertext. The four GC
    // exports (collect, start_incremental_collection, get_used_size,
    // get_heap_size) live in one .il2cpp cluster (0x66AE80..0x66AFD0 in this
    // build) and therefore inside a single 4 KB entropy window, so checking any
    // resolved pointer is equivalent. Used to defer the collection-hook installs
    // until the game's IL2CPP init has decrypted the export area. On legacy
    // runtimes the exports are never encrypted, so this is false there; unresolved
    // (null) pointers read nothing because code_still_encrypted bounds-checks
    // addr < base.
    inline bool gc_code_still_encrypted() {
        // True while any resolved GC export body is still ciphertext. When at
        // least one resolved body reads plaintext, the cluster (and therefore the
        // whole encrypted region, which decrypts in one pass) is decrypted:
        // publish the single decrypt-ready signal so other boot waiters wake.
        bool have_resolved = false;
        if (g_gc_get_used_size) {
            have_resolved = true;
            if (il2cpp_offsets::code_still_encrypted(reinterpret_cast<UINT64>(g_gc_get_used_size)))
                return true;
        }
        if (g_gc_get_heap_size) {
            have_resolved = true;
            if (il2cpp_offsets::code_still_encrypted(reinterpret_cast<UINT64>(g_gc_get_heap_size)))
                return true;
        }
        if (g_gc_collect_body) {
            have_resolved = true;
            if (il2cpp_offsets::code_still_encrypted(reinterpret_cast<UINT64>(g_gc_collect_body)))
                return true;
        }
        if (g_gc_start_incremental_body) {
            have_resolved = true;
            if (il2cpp_offsets::code_still_encrypted(reinterpret_cast<UINT64>(g_gc_start_incremental_body)))
                return true;
        }
        if (have_resolved)
            il2cpp_offsets::mark_executable_sections_decrypted();
        return false;
    }

    // Resolve il2cpp_gc_get_used_size / il2cpp_gc_get_heap_size and the two
    // collection detour bodies by their obfuscated aliases, then install the
    // collection hooks once the export area is plaintext. Address resolution is
    // one-time and idempotent (retried on subsequent calls until
    // il2cpp_offsets::init() has set module_base); the hook install is deferred
    // separately until gc_code_still_encrypted() is false, because safetyhook must
    // not read or patch ciphertext.
    inline void resolve_gc_exports() {
        if (!g_gc_resolve_attempted) {
            if (!il2cpp_offsets::module_base) return; // il2cpp_offsets::init() not run yet
            g_gc_resolve_attempted = true;

            g_gc_get_used_size = reinterpret_cast<int64_t (*)(void)>(
                il2cpp_offsets::resolve_export_body(kGcGetUsedSizeAlias));
            g_gc_get_heap_size = reinterpret_cast<int64_t (*)(void)>(
                il2cpp_offsets::resolve_export_body(kGcGetHeapSizeAlias));
            g_gc_resolved = (g_gc_get_used_size || g_gc_get_heap_size);

            g_gc_collect_body = il2cpp_offsets::resolve_export_body(kGcCollectAlias);
            g_gc_start_incremental_body =
                il2cpp_offsets::resolve_export_body(kGcStartIncrementalAlias);

            // Prefer the compatibility-profile symbol (declared in the 48982 and
            // 49322 manifests with its export alias and code decrypt gate); fall
            // back to the build-verified alias only when the loaded profile does
            // not declare it.
            PVOID barrier_body = nullptr;
            const compatibility_profile::Symbol* barrier_symbol = nullptr;
            if (il2cpp_offsets::active_profile_loaded)
                barrier_symbol = il2cpp_offsets::active_profile.find("il2cpp_gc_wbarrier_set_field");
            if (barrier_symbol)
                barrier_body = il2cpp_offsets::resolve_profile_symbol(*barrier_symbol);
            else
                barrier_body = il2cpp_offsets::resolve_export_body(kGcWriteBarrierAlias);
            g_gc_wbarrier_set_field = reinterpret_cast<gc_wbarrier_fn>(barrier_body);
            if (g_gc_wbarrier_set_field) {
                logger::info(std::format(
                    "gc-hooks: il2cpp_gc_wbarrier_set_field resolved at 0x{:X}",
                    reinterpret_cast<uintptr_t>(g_gc_wbarrier_set_field)));
            } else {
                logger::error(
                    "gc-hooks: il2cpp_gc_wbarrier_set_field UNRESOLVED; reference writes will be refused");
            }
        }

        if (g_gc_hooks_installed) return;
        if (gc_code_still_encrypted()) return; // still ciphertext; retry next call

        if (g_gc_collect_body) {
            auto created = safetyhook::InlineHook::create(
                g_gc_collect_body,
                reinterpret_cast<void*>(&hk_gc_collect));
            if (created) {
                o_gc_collect = created->original<void (*)(int)>();
                g_hook_gc_collect = std::move(*created);
            }
        }
        if (g_gc_start_incremental_body) {
            auto created = safetyhook::InlineHook::create(
                g_gc_start_incremental_body,
                reinterpret_cast<void*>(&hk_gc_start_incremental_collection));
            if (created) {
                o_gc_start_incremental_collection = created->original<void (*)()>();
                g_hook_gc_start_incremental = std::move(*created);
            }
        }
        g_gc_hooks_installed = true;
    }

} // namespace il2cpp
