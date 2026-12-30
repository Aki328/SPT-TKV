#pragma once
// types-region guard -- page-protect s_Il2CppMetadataRegistration->types[]
// READONLY after MetadataCache::Initialize, so the FIRST post-init wild store
// into a types[] slot faults and the crash probe's VEH prints the writer's RIP
// and the real OS-unwind stack.
//
// WHY THIS EXISTS
// ---------------
// The type-clobber crash family is a deterministic wild write that corrupts
// `s_Il2CppMetadataRegistration->types[TypeIndex]` -- a 32-bit store into the
// HIGH dword of one slot, producing a non-canonical `Il2CppType*` like
// 0x278002A1075DDD98 (garbage high 0x278002A1, valid low 0x075DDD98). The
// array is populated exactly once at MetadataCache::Initialize and is never
// legitimately written again. Every existing observer (the
// hk_il2cpp_class_from_type tripwire and the type-clobber materializer probe)
// names only the READER: by the time a non-canonical pointer is dereferenced,
// the store already landed and the reader is what faults.
//
// This guard turns the store itself into the fault. Once the registration is
// known and the executable sections are decrypted (the same signal the
// type-clobber probe uses -- the materializer has run, which is impossible
// while the code is still ciphertext), the FULL types[] allocation
//
//     [types, types + (typesCount + genericInstsCount) * sizeof(void*))
//
// is rounded to page boundaries and VirtualProtect'ed PAGE_READONLY. The
// generic-type (GENERICINST) slots live PAST `typesCount` in the SAME array, so
// the original `typesCount * 8` range missed the deterministic wild writer's
// corrupt slot (idx=1048674, the last generic slot). A post-init write into the
// protected region then raises an ordinary ACCESS_VIOLATION (op == WRITE), which
// the crash probe already reports first-chance ("ACCESS_VIOLATION WRITE of
// <addr>", faulting RIP = the writer, plus emit_registers / emit_real_backtrace)
// and does NOT swallow -- classify_freed_type_fault only matches READ (op 0) and
// EXECUTE (op 8), never WRITE. The write therefore reaches the unhandled filter
// and dies with the writer's full stack on the record.
//
// GATE
// ----
// Dormant unless enabled. Default ON; set TA_GUARD_TYPES_REGION=0 at process
// start to disable without a rebuild. Read once at prepare() on the init thread
// (GetEnvironmentVariableA is a syscall; it must not run on the hot path).
//
// All log lines carry the prefix `types-region guard:` so they are greppable:
//     Select-String -Path $log -Pattern 'types-region guard:'

#include <windows.h>
#include <atomic>
#include <cstdint>
#include <format>

#include "../util/logger.h"
#include "../util/debug_gate.h"

namespace il2cpp::types_region_guard {

    // Field offsets inside the vendored `Il2CppMetadataRegistration`
    // (il2cpp/libil2cpp/il2cpp-class-internals.h). Recompute below for a new
    // build exactly like the other per-build offsets; the existing
    // type-clobber probe already pins `types` at 0x38.
    //
    //   int32_t genericClassesCount;          // 0x00
    //   Il2CppGenericClass* const* genericClasses; // 0x08
    //   int32_t genericInstsCount;            // 0x10
    //   const Il2CppGenericInst* const* genericInsts; // 0x18
    //   ...
    //   int32_t typesCount;                   // 0x30
    //   const Il2CppType* const* types;       // 0x38
    inline constexpr uintptr_t kTypesCountOffset       = 0x30;
    inline constexpr uintptr_t kTypesOffset            = 0x38;
    inline constexpr uintptr_t kGenericInstsCountOffset = 0x10;

    // The deterministic wild writer's corrupt slot, pinned by its log
    // (`type-clobber-probe: NON-CANONICAL ... idx=1048674 rva=0x6FA1300`). The
    // generic-type slots live PAST `typesCount` in the same `types[]` allocation:
    // the array holds `typesCount + genericInstsCount` entries and idx=1048674 is
    // the last one. Used to guarantee the protected range covers the known corrupt
    // slot even if `genericInstsCount` reads back 0 from a corrupt registration.
    inline constexpr int64_t kCorruptTypeIndex = 1048674;

    // Hard cap on the protected region. The full array is ~1,048,675 slots
    // (~8.4 MB) for this build; 64 MiB is far above any real registration and
    // bounds the damage if a corrupt count is ever read back.
    inline constexpr uintptr_t kMaxRegionBytes = 64ull * 1024ull * 1024ull;

    // Cached registration facts. Published once by the materializer probe
    // (class_init_observe.h) when it first observes a live registration; read
    // once by install_region(). Cross-thread: the materializer can run on more
    // than one game thread, so the publication is an exchange + release stores.
    inline std::atomic<uintptr_t> g_types_base{ 0 };
    inline std::atomic<int32_t>    g_types_count{ 0 };
    inline std::atomic<int32_t>    g_generic_insts_count{ 0 };
    inline std::atomic<bool>       g_published{ false };
    inline std::atomic<bool>       g_enabled{ true };
    inline std::atomic<bool>       g_installed{ false };
    inline std::atomic<bool>       g_failed_reported{ false };

    // Cheap hot-path read for the materializer probe: true once the base/count
    // have been published, so the probe stops re-reading registration+0x30.
    inline bool is_published() {
        return g_published.load(std::memory_order_relaxed);
    }

    // Read the gate once at boot (the init thread, before any materialization).
    // Default ON: only an explicit TA_GUARD_TYPES_REGION=0 disables it.
    inline void prepare() {
        const std::string v = config_get("TA_GUARD_TYPES_REGION");
        const bool enabled = v.empty() || v[0] != '0';
        g_enabled.store(enabled, std::memory_order_relaxed);
        if (!enabled)
            logger::warn("types-region guard: DISABLED (TA_GUARD_TYPES_REGION=0)");
    }

    // Is `p` a plausible types[] base? The array is static (or relocated
    // decrypted) metadata: a canonical x64 user-space pointer, 8-byte aligned,
    // whose first slot sits in committed, readable memory. This is the "plausible
    // managed pointer" gate the job asks for -- it rejects null, poison
    // (0xFFFF...), kernel-half and non-canonical values, and a non-committed or
    // NOACCESS/GUARD page, but it deliberately does NOT prove every slot is
    // valid (the count cap below bounds that risk).
    inline bool plausible_types_base(uintptr_t p) {
        if (!p) return false;
        if (p >= 0x00007FFFFFFFFFFFull) return false; // kernel/poison half
        if (p & 7ull) return false;                   // 8-byte aligned
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<const void*>(p), &mbi, sizeof(mbi)) != sizeof(mbi))
            return false;
        if (mbi.State != MEM_COMMIT) return false;
        if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
        return true;
    }

    // The actual protect (defined below; publish() calls it).
    inline void install_region();

    // Publish the registration facts once, then install the guard. Called by the
    // materializer probe on its first live observation; every later call
    // short-circuits on g_published. Rejects an implausible base/count rather than
    // caching it, so a corrupt registration can never turn into a bad protect.
    inline void publish(uintptr_t types, int32_t typesCount, int32_t genericInstsCount) {
        if (g_published.exchange(true, std::memory_order_acq_rel))
            return; // already published (and install already attempted)
        if (!plausible_types_base(types) || typesCount <= 0) {
            logger::warn(std::format(
                "types-region guard: refusing invalid registration (types=0x{:X} count={}); "
                "guard left uninstalled",
                types, typesCount));
            return;
        }
        g_types_base.store(types, std::memory_order_release);
        g_types_count.store(typesCount, std::memory_order_release);
        g_generic_insts_count.store(genericInstsCount, std::memory_order_release);
        install_region();
    }

    // The actual protect. Idempotent (the success latch), gated on g_enabled, and
    // deferred: it reads the cached facts, so it no-ops cleanly until publish() has
    // supplied them. On failure it reports once and leaves the latch clear, so a
    // retry is possible (though publish() itself only drives it once).
    inline void install_region() {
        if (g_installed.load(std::memory_order_acquire))
            return;
        if (!g_enabled.load(std::memory_order_relaxed))
            return;

        const uintptr_t types = g_types_base.load(std::memory_order_acquire);
        const int32_t  count = g_types_count.load(std::memory_order_acquire);
        const int32_t  genericInstsCount = g_generic_insts_count.load(std::memory_order_acquire);
        if (!types || count <= 0)
            return; // not yet published

        // The `types[]` allocation holds `typesCount` regular type pointers
        // followed by `genericInstsCount` generic-inst (GENERICINST) type pointers;
        // the generic slots live past `typesCount` in the SAME array, which is
        // exactly why the region guard's original `typesCount * 8` missed the
        // deterministic wild writer (its corrupt slot is idx=1048674 > typesCount).
        // Clamp the count up to cover that pinned corrupt slot, so a corrupt
        // registration that reads genericInstsCount as 0 still protects it.
        const int64_t fullCount = static_cast<int64_t>(count) + static_cast<int64_t>(genericInstsCount);
        const int64_t coverCount = (fullCount > kCorruptTypeIndex) ? fullCount : (kCorruptTypeIndex + 1);
        const uintptr_t byte_len = static_cast<uintptr_t>(coverCount) * sizeof(void*);
        if (byte_len == 0 || byte_len > kMaxRegionBytes) {
            if (!g_failed_reported.exchange(true))
                logger::warn(std::format(
                    "types-region guard: refusing to protect {} bytes (cap 0x{:X}); "
                    "typesCount={} genericInstsCount={} looks corrupt",
                    byte_len, kMaxRegionBytes, count, genericInstsCount));
            return;
        }

        SYSTEM_INFO si{};
        GetSystemInfo(&si);
        const uintptr_t page = si.dwPageSize ? si.dwPageSize : 0x1000u;
        const uintptr_t start = types & ~(page - 1);
        const uintptr_t end   = (types + byte_len + page - 1) & ~(page - 1);
        const size_t region_size = static_cast<size_t>(end - start);

        DWORD old = 0;
        if (!VirtualProtect(reinterpret_cast<void*>(start), region_size, PAGE_READONLY, &old)) {
            const DWORD err = GetLastError();
            if (!g_failed_reported.exchange(true))
                logger::warn(std::format(
                    "types-region guard: VirtualProtect(0x{:X}, 0x{:X}, PAGE_READONLY) FAILED "
                    "(err {}); guard NOT installed",
                    start, region_size, static_cast<unsigned long>(err)));
            return;
        }

        g_installed.store(true, std::memory_order_release);
        logger::info(std::format(
            "types-region guard: types[0..{}) at 0x{:X}..0x{:X} ({} bytes, {} page(s); "
            "typesCount={} genericInstsCount={} fullCount={}) now PAGE_READONLY; the next "
            "post-init write will fault with the writer's RIP",
            coverCount, types, types + byte_len, byte_len, region_size / page,
            count, genericInstsCount, coverCount));
    }

} // namespace il2cpp::types_region_guard
