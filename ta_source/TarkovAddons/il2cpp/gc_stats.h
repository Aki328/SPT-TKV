#pragma once

// gc_stats -- GC lifecycle measurements (GC plan Phase 0).
//
// One line per lifecycle boundary (startup, menu, raid_start, raid_end, transit,
// menu return): heap/used/free from the resolved GC getters, the collection
// counters installed by gc_hooks.h, and the process working set / private bytes.
// Never called per frame or per loot event.
//
// The header deliberately does not include module/game_state.h: the caller
// passes the epoch and in-raid values, so il2cpp/ stays below module/ and there
// is no include cycle.
//
// Resolution: log_stats retries resolve_gc_exports() until module_base is set
// and the GC export cluster is plaintext; if the cluster is still ciphertext it
// returns without calling resolved code (gc_code_still_encrypted()). This also
// retries the deferred collection-detour install on a later boundary when boot
// landed before the decrypt.

#include <windows.h>
#include <Psapi.h>
#include <atomic>
#include <cstdint>
#include <format>
#include <string>

#include "gc_hooks.h"
#include "../util/logger.h"

namespace il2cpp::gc_stats {

    namespace detail {
        // K32GetProcessMemoryInfo (kernel32) or GetProcessMemoryInfo (psapi),
        // resolved dynamically so no psapi.lib link dependency is added.
        using process_memory_info_fn = BOOL (WINAPI*)(HANDLE, PROCESS_MEMORY_COUNTERS*, DWORD);

        inline process_memory_info_fn resolve_process_memory_info() noexcept {
            static const process_memory_info_fn fn = []() noexcept -> process_memory_info_fn {
                if (HMODULE k32 = GetModuleHandleW(L"kernel32.dll")) {
                    if (auto p = reinterpret_cast<process_memory_info_fn>(reinterpret_cast<void*>(
                            GetProcAddress(k32, "K32GetProcessMemoryInfo"))))
                        return p;
                }
                HMODULE psapi = GetModuleHandleW(L"psapi.dll");
                if (!psapi) psapi = LoadLibraryW(L"psapi.dll");
                if (psapi) {
                    if (auto p = reinterpret_cast<process_memory_info_fn>(reinterpret_cast<void*>(
                            GetProcAddress(psapi, "GetProcessMemoryInfo"))))
                        return p;
                }
                return nullptr;
            }();
            return fn;
        }
    } // namespace detail

    inline void log_stats(const char* tag, unsigned long long epoch, bool in_raid) noexcept {
        // Re-attempt resolution/install at boundaries: a boot call before
        // module_base is set (or before the GC cluster decrypts) must not leave
        // the stats or the collection detours permanently unresolved.
        if (!g_gc_resolve_attempted || !g_gc_hooks_installed)
            resolve_gc_exports();
        if (!g_gc_resolve_attempted) return;   // il2cpp_offsets::init() not run yet
        if (gc_code_still_encrypted()) return; // ciphertext: never call resolved GC code

        int64_t used = -1;
        int64_t heap = -1;
        if (g_gc_get_used_size) used = g_gc_get_used_size();
        if (g_gc_get_heap_size) heap = g_gc_get_heap_size();
        int64_t free_bytes = -1;
        if (heap >= 0 && used >= 0) free_bytes = heap - used;

        const uint64_t collects = g_gc_collect_count.load(std::memory_order_relaxed);
        const uint64_t incremental = g_gc_incremental_count.load(std::memory_order_relaxed);

        int64_t ws_mb = -1;
        int64_t private_mb = -1;
        if (const auto fn = detail::resolve_process_memory_info()) {
            PROCESS_MEMORY_COUNTERS_EX pmc{};
            pmc.cb = static_cast<DWORD>(sizeof(pmc));
            if (fn(GetCurrentProcess(),
                   reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc),
                   static_cast<DWORD>(sizeof(pmc)))) {
                constexpr int64_t kBytesPerMiB = 1024 * 1024;
                ws_mb = static_cast<int64_t>(pmc.WorkingSetSize / kBytesPerMiB);
                private_mb = static_cast<int64_t>(pmc.PrivateUsage / kBytesPerMiB);
            }
        }

        logger::info(std::format(
            "gc-stats: tag={} epoch={} in_raid={} heap={} used={} free={} "
            "collects={} incremental={} ws_mb={} private_mb={}",
            tag ? tag : "?", epoch, in_raid ? 1 : 0, heap, used, free_bytes,
            collects, incremental, ws_mb, private_mb));
    }

} // namespace il2cpp::gc_stats
