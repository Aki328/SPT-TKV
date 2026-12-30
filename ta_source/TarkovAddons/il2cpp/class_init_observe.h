#pragma once
// Class::Init observation hook. Drains il2cpp::pending_resolve for the class
// the game just finished initializing.
//
// The game's Class::Init body (unity6_body::class_init, 0x5DB4F0) publishes
// `initialized` (0x135 bit 1) LAST, after a full memory barrier, so a callback
// run after the trampoline returns is guaranteed to see a fully-populated
// method/field/interface/static table. That is exactly the moment boot-time
// deferred hook installs (queued in il2cpp::pending_resolve) are allowed to
// resolve and install -- never before, and never by forcing Class::Init
// ourselves.
#include <intrin.h>   // _ReturnAddress
#include <cstring>
#include <thread>

#include "class_init_ledger.h"
#include "libil2cpp/il2cpp-class-internals.h"
#include "pending_resolve.h"
#include "il2cpp_offsets.h"
#include "types_region_guard.h"
#include "types_slot_watch.h"
#include "../module/types_inflation_guard.h"   // classify_klass_region (region + generic-ness tagging)
#include "../util/crash_probe.h"
#include "../../external/safetyhook/safetyhook.hpp"

namespace il2cpp {

    // ------------------------------------------------------- negative control
    //
    // Default OFF on a fresh install (the observers are a diagnostic, and Tier-A
    // proved they are not the corruption trigger). Opt in with
    // TA_ENABLE_META_OBSERVE=1, or in an existing cfg with TA_DISABLE_META_OBSERVE=0.
    // OFF means: the Class::Init ledger push, the Class::FromIl2CppType
    // allocation-table push, the GenericClass::CreateClass ring, and the
    // MetadataCalloc ring/region are all skipped. The SAFETY GUARDS
    // (class_init_freed_guard, the type-clobber PROTECT, types_inflation_guard)
    // and the FEATURE logic (flush_pending_resolve, drain_deferred_destroy,
    // cctor observation) stay on -- this gate only silences the observe/record side.
    inline bool meta_observe_enabled() {
        static const bool enabled = [] {
            const bool on = debug_gate_detail::diagnostic_enabled(
                debug_gate("TA_ENABLE_META_OBSERVE"),
                config_get("TA_DISABLE_META_OBSERVE"), false);
            logger::info(on
                ? "metadata observers ENABLED (Class::Init/FromIl2CppType ledger, "
                  "CreateClass ring, MetadataCalloc ring)"
                : "metadata observers OFF by default (set TA_ENABLE_META_OBSERVE=1 to enable)");
            return on;
        }();
        return enabled;
    }

    // Resolve a unity6_body RVA in a way that also works BEFORE
    // il2cpp_offsets::init() has published module_base -- the be_stage
    // decrypt-ready moment, where the MetadataCalloc/CreateClass listeners
    // now start (dllmain callback) so boot allocations from the decrypt
    // burst are recorded instead of only those after init()'s late install.
    // unity6_body::addr prefers the profile value once loaded; the fallback
    // chain goes through code_body_rva_pre_init (decrypt-signal wait +
    // GetModuleHandle base), the pre-init resolver types_inflation_guard
    // uses. Neither symbol has a manifest profile entry today, so the
    // compile-time constant is authoritative on both paths.
    inline uintptr_t resolve_metadata_body(const char* symbol_name, uintptr_t fallback_rva) {
        uintptr_t body = il2cpp_offsets::unity6_body::addr(symbol_name, fallback_rva);
        if (!body)
            body = il2cpp_offsets::code_body_rva_pre_init(fallback_rva);
        return body;
    }

    // ---------------------------------------------------------------- fault-safe reads
    //
    // The consumer thread (see class_init_consumer_run below) reads a class's name
    // AFTER its hook has returned, so the class -- and its name/namespaze strings --
    // may already be freed. Every dereference is therefore VirtualQuery-gated first
    // (mailbox_readable) and __try-guarded second (mailbox_safe_read_ptr /
    // mailbox_safe_copy_str), the same two-stage shape as crash_probe.h. __try is
    // only legal in a frame that needs no object destruction, so the guarded
    // dereferences are isolated in these no-destructor helpers (AGENTS.md; the
    // same rule crash_probe.h's safe_read follows).

    // Is [p, p+n) inside one committed, unguarded region?
    inline bool mailbox_readable(const void* p, size_t n) {
        if (!p || !n) return false;
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(p, &mbi, sizeof(mbi)) != sizeof(mbi)) return false;
        if (mbi.State != MEM_COMMIT) return false;
        if (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
        const uintptr_t s = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        const uintptr_t a = reinterpret_cast<uintptr_t>(p);
        if (a < s) return false;
        const uintptr_t e = s + mbi.RegionSize;
        return a + n <= e;
    }

    // __try-isolated pointer read into a raw uintptr_t (no strict-aliasing hazard).
    inline bool mailbox_safe_read_ptr(const void* p, uintptr_t* out) {
        __try {
            *out = *static_cast<const uintptr_t*>(p);
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    // __try-isolated bounded string copy; always NUL-terminates `out` within cap.
    inline bool mailbox_safe_copy_str(const char* p, char* out, size_t cap) {
        __try {
            size_t n = 0;
            for (; n + 1 < cap && p[n]; ++n) out[n] = p[n];
            out[n] = '\0';
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            out[0] = '\0';
            return false;
        }
    }

    // Copy a short literal marker into `out` (always in-image, so never guarded).
    inline void mailbox_copy_literal(const char* lit, char* out, size_t cap) {
        size_t n = 0;
        for (; n + 1 < cap && lit[n]; ++n) out[n] = lit[n];
        out[n] = '\0';
    }

    // True when `s` is one of format_class_name_guarded's failure sentinels.
    // Exact compare, not s[0]=='<': IL2CPP also materializes real classes whose
    // names begin with '<' ("<Module>", "<>c", "<>c__DisplayClass...", ...), and
    // those are fully built -- they must not be read as half-built.
    inline bool mailbox_name_is_sentinel(const char* s) {
        return std::strcmp(s, "<freed>") == 0 || std::strcmp(s, "<unreadable>") == 0;
    }

    // Format klass's identity as "namespace::name" into `out`, FAULT-SAFE. The
    // consumer calls this LATER (after the hook returned), so klass may be freed:
    // a dead klass header yields "<freed>", an unreadable name/namespaze yields
    // "<unreadable>", and a null field degrades to empty -- never a fault.
    inline void format_class_name_guarded(const Il2CppClass* klass, char* out, size_t cap) {
        if (!out || cap < 2) { if (out) out[0] = '\0'; return; }
        out[0] = '\0';
        if (!klass) return;

        // name is offset 0x10, namespaze is offset 0x18 (il2cpp-class-internals.h).
        uintptr_t nm_raw = 0;
        uintptr_t ns_raw = 0;
        const bool header_ok =
            mailbox_readable(&klass->name, sizeof(klass->name)) &&
            mailbox_safe_read_ptr(&klass->name, &nm_raw) &&
            mailbox_readable(&klass->namespaze, sizeof(klass->namespaze)) &&
            mailbox_safe_read_ptr(&klass->namespaze, &ns_raw);
        if (!header_ok) {
            mailbox_copy_literal("<freed>", out, cap);
            return;
        }
        const char* nm = reinterpret_cast<const char*>(nm_raw);
        const char* ns = reinterpret_cast<const char*>(ns_raw);

        size_t n = 0;
        char tmp[80] = {};
        if (ns && mailbox_readable(ns, 1) && mailbox_safe_copy_str(ns, tmp, sizeof(tmp)) && tmp[0]) {
            for (size_t i = 0; tmp[i] && n + 1 < cap; ++i) out[n++] = tmp[i];
            if (n + 2 < cap) { out[n++] = ':'; out[n++] = ':'; }
        }
        if (nm && mailbox_readable(nm, 1) && mailbox_safe_copy_str(nm, tmp, sizeof(tmp))) {
            for (size_t i = 0; tmp[i] && n + 1 < cap; ++i) out[n++] = tmp[i];
        }
        if (n == 0)
            mailbox_copy_literal("<unreadable>", out, cap);
        else
            out[n] = '\0';
    }

    // Is `klass` an inflated generic? True when byval_arg.type is
    // IL2CPP_TYPE_GENERICINST (0x15, the byte at Il2CppClass offset 0x2A) OR the
    // raw generic_class pointer (offset 0x60) is non-null. Fault-safe: the
    // consumer reads the class AFTER the hook returned, so the class may already
    // be freed -- each read is VirtualQuery-gated (mailbox_readable) then
    // __try-guarded (mailbox_safe_read_ptr), and an unreadable field degrades to
    // "not generic", never a fault. A freed class whose header is readable but
    // whose generic fields are stale reads whatever Boehm left there; the ledger
    // tag is still a best-effort observation, like the name read above.
    inline bool classify_klass_generic(const Il2CppClass* klass) {
        if (!klass) return false;
        // byval_arg.type is the single byte at 0x2A. Read the aligned 8-byte word
        // at 0x28 (byval_arg attrs[15:0] | type[23:16] | num_mods/byref/pinned/
        // valuetype) and extract bits [23:16].
        uintptr_t word = 0;
        if (mailbox_readable(reinterpret_cast<const char*>(klass) + 0x28, sizeof(word)) &&
            mailbox_safe_read_ptr(reinterpret_cast<const char*>(klass) + 0x28, &word) &&
            ((word >> 16) & 0xFF) == IL2CPP_TYPE_GENERICINST)
            return true;
        uintptr_t gc = 0;
        if (mailbox_readable(reinterpret_cast<const char*>(klass) + 0x60, sizeof(gc)) &&
            mailbox_safe_read_ptr(reinterpret_cast<const char*>(klass) + 0x60, &gc) &&
            gc != 0)
            return true;
        return false;
    }

    // Trampoline + live hook object. The hook object must stay alive for the
    // process (its destructor resets the hook), so both are namespace-level.
    inline void (*g_o_class_init)(Il2CppClass*) = nullptr;
    inline SafetyHookInline g_hook_class_init;
    inline bool g_class_init_hook_installed = false;

    // ------------------------------------------------------------ freed-class guard
    //
    // The game can re-initialize a class that has already been freed: its
    // klass->image (Il2CppClass offset 0x00) is null, and forwarding it into
    // Class::Init walks Class::SetupFields -> the codegen-module method-pointer
    // body at 0x5D93F0, which loads klass->image into rax and then dereferences
    // image->codeGenModule (Il2CppImage offset 0x38) at 0x5D96E1
    // (`mov rcx,[rax+0x38]` with rax = klass->image = 0) -- a guaranteed
    // access violation. Read the image pointer fault-safely BEFORE forwarding:
    // when it is null, unreadable, or non-canonical, emit the freed class's
    // identity once (rate-limited) and skip the forward. Never call Class::Init
    // on the dead class. The healthy path is unchanged apart from one __try
    // read (mailbox_safe_read_ptr, no VirtualQuery -- cheap, and fault-safe).
    inline std::atomic<uint64_t> g_freed_class_init_skips{0};
    constexpr uint64_t kFreedClassInitReportMax = 8;

    inline bool class_init_freed_guard(Il2CppClass* klass) {
        if (!klass)
            return true; // defensive: a null klass has nothing to init
        uintptr_t image = 0;
        // __try-isolated only. A freed class still has a readable header, so this
        // read succeeds and returns image == 0; a garbage klass pointer faults and
        // is caught here (readable == false). No VirtualQuery on the hot path.
        const bool readable = mailbox_safe_read_ptr(&klass->image, &image);
        // Canonical x64 pointers have bits [63:47] all 0 (user) or all 1 (kernel);
        // anything in between is a corrupted pointer value (same test as the
        // type-clobber tripwire below).
        // A plausible image is a canonical user-space pointer: >= 0x10000 (a
        // freed/recycled slot holds 0 or a small token) and below the user/kernel
        // split. Mirror types_slot_watch::is_plausible_slot_pointer.
        const bool plausible =
            image >= 0x10000 && image < 0x0000800000000000ull;
        if (readable && plausible)
            return false; // healthy: forward to Class::Init unchanged
        const uint64_t n = g_freed_class_init_skips.fetch_add(1, std::memory_order_relaxed);
        if (n < kFreedClassInitReportMax) {
            crash_probe::emit_klass_fault_identity(reinterpret_cast<uintptr_t>(klass));
            crash_probe::emit("crash probe: freed-class Class::Init SKIPPED "
                              "(klass->image null/garbage); did not forward to Class::Init "
                              "(skip #%llu)",
                              static_cast<unsigned long long>(n + 1));
            // Freed-slot match: did the action ring record this freed class's
            // address (as an object we touched, or a klass we passed to the
            // game), or did the game free it independently? One line, fault-safe.
            const uintptr_t victims[1] = { reinterpret_cast<uintptr_t>(klass) };
            char line[192];
            action_ring::format_match(victims, 1, line, sizeof(line));
            crash_probe::emit("crash probe: %s", line);
        }
        return true; // PROTECT: never forward Class::Init on a dead class
    }

    // The detour handler. Runs on game threads from inside Class::Init and may
    // fire re-entrantly (Class::Init recursively initializes klass->parent), so
    // it must be allocation-free and lock-free on the common path. The original
    // runs first -- the game must finish its init before any pending work that
    // resolves against this class can run -- then the pending-work drain, then a
    // small tuple pushed into the mailbox (no name read, no ring write here).
    //
    // __declspec(noinline) is load-bearing: _ReturnAddress() below is
    // hk_class_init's OWN return address, i.e. the game's `call Class::Init`
    // site, which is the "creator" the ledger stores. Without noinline the
    // compiler could fold the body into its caller and _ReturnAddress() would
    // name the wrong frame. Captured BEFORE g_o_class_init(klass) because that
    // call pushes its own return address onto the stack.
    __declspec(noinline) inline void hk_class_init(Il2CppClass* klass) {
        void* creator = _ReturnAddress();
        if (class_init_freed_guard(klass))
            return; // freed/corrupt class: never forward to Class::Init (see guard)
        if (g_o_class_init)
            g_o_class_init(klass);
        if (klass) {
            flush_pending_resolve(klass);
            // Record every Class::Init from boot, silently. A class whose init
            // never runs is invisible here; that is what the class-from-type hook
            // below covers. Only the tuple is pushed; the consumer thread formats
            // the name and writes the ledger off this hot path. The push is the
            // OBSERVE side (gated by TA_DISABLE_META_OBSERVE); flush_pending_resolve
            // above is feature logic and stays on.
            if (meta_observe_enabled()) {
                class_init_mailbox_push(klass, creator, class_init_tick_ms(),
                                        g_our_managed_call_depth > 0,
                                        ClassInitRecordKind::kInit);
            }
        }
    }

    // Install once, idempotently, after il2cpp_offsets::init() has populated
    // module_base (so unity6_body::addr can resolve 0x5DB4F0 and its decrypt
    // gate can see plaintext). The hook is created StartDisabled so the
    // trampoline is captured before any caller can reach the handler, matching
    // cctor_observe.h.
    inline void install_class_init_listener() {
        if (g_class_init_hook_installed)
            return;

        const uintptr_t body = il2cpp_offsets::unity6_body::addr(
            "unity6_body_class_init",
            il2cpp_offsets::unity6_body::class_init);
        if (!body) {
            // Still ciphertext, or the profile has no such symbol. Fail closed:
            // deferred work stays queued and is drained by the register-time /
            // il2cpp_class_initialized observe paths instead of a live listener.
            logger::warn("class-init listener FAILED (no Class::Init body): il2cpp_class_init");
            return;
        }

        auto created = safetyhook::InlineHook::create(
            reinterpret_cast<void*>(body),
            reinterpret_cast<void*>(&hk_class_init),
            safetyhook::InlineHook::StartDisabled);
        if (!created) {
            logger::warn("class-init listener FAILED (inline hook): il2cpp_class_init");
            return;
        }

        g_o_class_init = created->original<void (*)(Il2CppClass*)>();
        g_hook_class_init = std::move(*created);
        if (!g_hook_class_init.enable()) {
            logger::warn("class-init listener FAILED (enable): il2cpp_class_init");
            return;
        }

        g_class_init_hook_installed = true;
        logger::info("class-init listener installed on Class::Init (unity6_body::class_init)");
    }

    // Trampoline + live hook for the class-allocation side of the ledger. A class
    // whose Class::Init never runs is invisible to hk_class_init, so classes are
    // ALSO recorded here -- at Class::FromIl2CppType, the type->class resolution
    // every class passes through when it is first materialized. This hook tags
    // its mailbox entries with ClassInitRecordKind::kFromType so the consumer
    // routes them to the SEPARATE, larger allocation table (not the init ring),
    // which is what lets the crash probe tell "allocated but never init'd
    // (half-built)" apart from "never allocated by our hook".
    inline Il2CppClass* (*g_o_class_from_type)(const Il2CppType*, bool) = nullptr;
    inline SafetyHookInline g_hook_class_from_type;
    inline bool g_class_from_type_hook_installed = false;

    // Parent-slot observation published by the materializer probe
    // (hk_type_clobber_probe, below) when it sees a NON-CANONICAL types[] value,
    // and read by the null-return tripwire in hk_il2cpp_class_from_type below its
    // forward. The probe fires on the same materializer thread right before the
    // parent's Class::FromIl2CppType call, so a non-canonical Il2CppType* reaching
    // the tripwire is normally exactly this slot; "available" is the value matching
    // the tripwire's type pointer. Release/acquire because the materializer can run
    // on more than one game thread.
    inline std::atomic<int32_t>   g_type_clobber_last_index{ -1 };
    inline std::atomic<uintptr_t> g_type_clobber_last_slot{ 0 };
    inline std::atomic<uintptr_t> g_type_clobber_last_value{ 0 };

    // The type-clobber PROTECT (the non-canonical Il2CppType* check below) is
    // always active by default; TA_CATCH_TYPE_CLOBBER=0 disables it so an A/B
    // run forwards the garbage pointer and lets the game fault where it faults.
    inline bool type_clobber_protect_enabled() {
        static const bool enabled = [] {
            const std::string v = config_get("TA_CATCH_TYPE_CLOBBER");
            return v.empty() || v[0] != '0';
        }();
        return enabled;
    }

    // The detour for Class::FromIl2CppType. Runs the original first -- the game
    // must materialize the class before it is recorded -- then pushes the
    // returned class's pointer. Same silent, allocation-free record path as
    // hk_class_init, and the same creator/ours capture (before the original call
    // clobbers the return-address slot). Tagged kFromType so the consumer records
    // POINTER MEMBERSHIP ONLY into the allocation table -- no name read, because
    // a class that never finished Class::Init has a stale name by the time the
    // consumer runs, and the fault lookup needs only "was this ever allocated".
    __declspec(noinline) inline Il2CppClass* hk_il2cpp_class_from_type(
            const Il2CppType* type, bool throwOnError) {
        void* creator = _ReturnAddress();

        // PROTECT tripwire for the type-clobber crash family: a garbage
        // Il2CppType* reaches Class::FromIl2CppType, which faults on its first
        // dereference (`movsx ecx, byte ptr [rcx+0xA]` reads type->type) with a
        // non-canonical rcx. The pointer was read out of
        // s_Il2CppMetadataRegistration->types[TypeIndex] (offset 0x38 = `types`,
        // indexed by the declaring-type index of the class being initialised),
        // which is STATIC IL2CPP metadata -- so the corruption is a wild store
        // that already landed, and the fault only names the READER, never the
        // writer. Log the corrupt value, throwOnError and the reader (creator),
        // then return null INSTEAD of forwarding: forwarding dereferences the
        // garbage pointer and faults. The game's FromTypeDefinition caller stores
        // the null parent/declaring/byval and carries on, so the raid survives
        // this wild read instead of dying on it.
        if (type != nullptr && type_clobber_protect_enabled()) {
            const uintptr_t tp = reinterpret_cast<uintptr_t>(type);
            // Canonical x64 pointers have bits [63:47] all 0 (user) or all 1
            // (kernel); anything in between is a corrupted pointer value.
            if (tp >= 0x0000800000000000ull && tp < 0xFFFF800000000000ull) {
                // Enrich with the materializer probe's parent slot observation,
                // but only when it is THIS slot (the probe read the same value the
                // materializer just loaded into the Il2CppType* argument). The
                // probe runs on the same thread immediately before this call, so a
                // matching value is the parentIdx/slot/value that produced it.
                const int32_t pidx = g_type_clobber_last_index.load(std::memory_order_acquire);
                const uintptr_t pslot = g_type_clobber_last_slot.load(std::memory_order_acquire);
                const uintptr_t pvalue = g_type_clobber_last_value.load(std::memory_order_acquire);
                if (pidx >= 0 && pvalue == tp) {
                    logger::warn(std::format(
                        "type-clobber: NON-CANONICAL Il2CppType* 0x{:X} (throwOnError={}) "
                        "read at 0x{:X}; returning null (skip Class::FromIl2CppType) to survive "
                        "the wild read; probe parentIdx={} slot=0x{:X} value=0x{:X}",
                        tp, throwOnError ? 1 : 0, reinterpret_cast<uintptr_t>(creator),
                        pidx, pslot, pvalue));
                } else {
                    logger::warn(std::format(
                        "type-clobber: NON-CANONICAL Il2CppType* 0x{:X} (throwOnError={}) "
                        "read at 0x{:X}; returning null (skip Class::FromIl2CppType) to survive "
                        "the wild read",
                        tp, throwOnError ? 1 : 0, reinterpret_cast<uintptr_t>(creator)));
                }
                return nullptr; // PROTECT: never forward a garbage Il2CppType*
            }
        }

        Il2CppClass* result = nullptr;
        if (g_o_class_from_type)
            result = g_o_class_from_type(type, throwOnError);
        if (result && meta_observe_enabled()) {
            // OBSERVE side only (the allocation-table membership record); the
            // type-clobber PROTECT above is a guard and stays on.
            class_init_mailbox_push(result, creator, class_init_tick_ms(),
                                    g_our_managed_call_depth > 0,
                                    ClassInitRecordKind::kFromType);
        }
        return result;
    }

    // Install once, idempotently, alongside install_class_init_listener(). Hooks
    // the token-less Class::FromIl2CppType body (the same shape as the Class::Init
    // hook: the export il2cpp_class_from_type is a token-verify wrapper that
    // tail-jmps here, and calling the token-guarded wrapper from a detour would
    // fail the guard). StartDisabled so the trampoline is captured before any
    // caller can reach the handler, matching class_init_observe.h's other hook.
    inline void install_class_from_type_listener() {
        if (g_class_from_type_hook_installed)
            return;

        const uintptr_t body = il2cpp_offsets::unity6_body::addr(
            "unity6_body_class_from_type",
            il2cpp_offsets::unity6_body::class_from_type);
        if (!body) {
            logger::warn("class-from-type listener FAILED (no Class::FromIl2CppType body)");
            return;
        }

        auto created = safetyhook::InlineHook::create(
            reinterpret_cast<void*>(body),
            reinterpret_cast<void*>(&hk_il2cpp_class_from_type),
            safetyhook::InlineHook::StartDisabled);
        if (!created) {
            logger::warn("class-from-type listener FAILED (inline hook)");
            return;
        }

        g_o_class_from_type = created->original<Il2CppClass* (*)(const Il2CppType*, bool)>();
        g_hook_class_from_type = std::move(*created);
        if (!g_hook_class_from_type.enable()) {
            logger::warn("class-from-type listener FAILED (enable)");
            return;
        }

        g_class_from_type_hook_installed = true;
        logger::info("class-from-type listener installed on Class::FromIl2CppType "
                     "(unity6_body::class_from_type)");
    }

    // ------------------------------------------------------------- type-clobber write-probe
    //
    // The `type-clobber` tripwire in hk_il2cpp_class_from_type above catches a
    // NON-CANONICAL Il2CppType* when it reaches Class::FromIl2CppType -- but by then
    // the pointer has already been read out of
    // s_Il2CppMetadataRegistration->types[TypeIndex], so the tripwire names only the
    // READER, never the writer, and never the slot.
    //
    // This probe is the write-read proximity measurement. It is a MidHook on the
    // materializer's PARENT-load site -- Class::FromTypeDefinition's body
    // (unity6_body::type_info_materializer, GlobalMetadata.cpp:1649) at the
    // `mov rcx,[rcx+rax*8]` of types[parentIndex] that immediately precedes its
    // `call Class::FromIl2CppType` -- where BOTH the registration pointer (rdi) and
    // the TypeIndex (rbp = parentIndex) are live. At that point the materializer's
    // own stack already holds the typeDef's first 0x20 bytes at [rsp+0x20] and
    // [rsp+0x30], so the other two TypeIndex fields are readable too:
    //   byvalTypeIndex     = *(int32_t*)(rsp + 0x28)   (typeDef + 0x08)
    //   declaringTypeIndex = *(int32_t*)(rsp + 0x2C)   (typeDef + 0x0C)
    //   parentIndex        = *(int32_t*)(rsp + 0x30)   (typeDef + 0x10)  == rbp
    //
    // It reads the current value of each types[] slot and reports any NON-CANONICAL
    // value BEFORE the materializer's own FromIl2CppType call dereferences it. The
    // reading this answers: if the slot is ALREADY non-canonical here, the wild
    // write landed before the materializer reached this point (a deferred read, so a
    // hardware write-watchpoint armed at the read is too late); if the slot is still
    // canonical here but corrupt when FromIl2CppType runs a few instructions later,
    // the write races the read (a watchpoint armed here would catch it).
    //
    // Observe-only: it never forces Class::Init, never writes the slot, never
    // suppresses the materializer, and never suppresses the fault. Its only side
    // effect besides logging is publishing the parent slot observation for the
    // null-return tripwire above.
    inline constexpr uintptr_t kTypeClobberParentLoadOffset = 0x375; // 0x5FD845 - 0x5FD4D0

    // Live MidHook object + install flag. Namespace-level so the hook object stays
    // alive for the process (its destructor resets the hook).
    inline SafetyHookMid g_hook_type_clobber_probe;
    inline bool g_type_clobber_probe_installed = false;
    // First-batch sample counter and non-canonical-hit counter, for the once-per-run
    // stability sample (first 16) and the (rare) fault report. Atomics: the
    // materializer can run on more than one game thread.
    inline std::atomic<unsigned long> g_type_clobber_probe_samples{0};
    inline std::atomic<unsigned long> g_type_clobber_probe_hits{0};
    // Dedup latch for the OOB-index check below: holds the last-reported
    // (slot-kind << 32 | index) so a repeated garbage TypeIndex logs its full
    // context once, not once per materialization. slot-kind is the slots[] array
    // index (0=parent, 1=declaringType, 2=byvalType); the index is non-negative
    // (the -1 sentinel is excluded) and an OOB index is >= fullCount >= 1, so a
    // zero value cleanly means "nothing reported yet".
    inline std::atomic<uint64_t> g_type_clobber_oob_last{ 0 };

    // Same non-canonical test as the hk_il2cpp_class_from_type tripwire: x64
    // canonical pointers have bits [63:47] all 0 (user) or all 1 (kernel).
    inline bool type_clobber_noncanonical(uintptr_t v) {
        return v >= 0x0000800000000000ull && v < 0xFFFF800000000000ull;
    }

    // Fault-safe 8-byte read. The slot is static metadata (committed) when the index
    // is in-bounds; this gate is belt-and-braces so a wild index from a corrupt
    // typeDef can never turn the probe itself into a new fault source.
    inline bool type_clobber_read_u64(uintptr_t addr, uintptr_t* out) {
        if (!addr || !out) return false;
        if (!mailbox_readable(reinterpret_cast<const void*>(addr), 8)) return false;
        return mailbox_safe_read_ptr(reinterpret_cast<const void*>(addr), out);
    }

    // The MidHook destination for the materializer's parent-load site. Observe-only:
    // reads the three types[] slots the materializer is about to dereference and
    // reports any non-canonical value. Never modifies ctx.
    inline void hk_type_clobber_probe(safetyhook::Context& ctx) {
        // rdi = s_Il2CppMetadataRegistration (loaded by the materializer at
        // 0x5FD5E3 and still live at the parent-load site; the two internal calls
        // between there and here preserve it, and the materializer re-loads it only
        // AFTER the FromIl2CppType call that follows this site).
        const uintptr_t registration = ctx.rdi;
        if (!registration) return;
        uintptr_t types = 0;
        if (!type_clobber_read_u64(registration + 0x38, &types) || !types) return;

        // Publish the registration facts to the types-region guard ONCE. This is
        // the same "metadata registration is non-null and the il2cpp section is
        // already decrypted" signal the probe itself embodies: the materializer
        // cannot run while the code is still ciphertext, and types[] is fully
        // populated before the first class ever materializes. typesCount is the
        // int32 at registration+0x30, genericInstsCount the int32 at +0x10 (the
        // generic-type slots live past typesCount in the same types[] allocation).
        // Gated on is_published() so the registration+0x30/+0x10 reads (two
        // VirtualQueries) are not paid on the hot path after the first publish.
        if (!types_region_guard::is_published()) {
            uintptr_t countWord = 0;
            uintptr_t genericInstsWord = 0;
            if (type_clobber_read_u64(registration + 0x30, &countWord)) {
                const int32_t genericInstsCount =
                    type_clobber_read_u64(registration + 0x10, &genericInstsWord)
                        ? static_cast<int32_t>(static_cast<uint32_t>(genericInstsWord))
                        : 0;
                types_region_guard::publish(
                    types,
                    static_cast<int32_t>(static_cast<uint32_t>(countWord)),
                    genericInstsCount);
            }
        }

        // Arm the one-shot DR0 write-watchpoint on the pinned corrupt slot
        // (types[idx=1048674]) as a PER-THREAD fallback. The primary arm now runs
        // at boot (types_slot_watch::arm_for_types_at_boot, called from dllmain.cpp
        // once the pinned types[] RVA is resolvable), which is EARLIER than this
        // parent-load site -- the corrupting store lands before the materializer's
        // first types[parent] read. Idempotent (g_watch_once latches); DR0 is
        // per-thread, so this materializer-thread arm coexists with the boot-thread
        // arm and still covers the store when it lands on this thread.
        types_slot_watch::arm_for_types(types);

        // parentIndex is live in rbp (`movd ebp, xmm2` at 0x5FD838 zero-extends it;
        // the `cmp ebp,-1` / `je` at 0x5FD840/0x5FD843 fell through, so it is >= 0).
        const int32_t parentIndex = static_cast<int32_t>(static_cast<uint32_t>(ctx.rbp));
        int32_t byvalTypeIndex = -1;
        int32_t declaringTypeIndex = -1;
        {
            // [rsp+0x28] holds typeDef[0x08..0x0F] = byvalTypeIndex(0x08),
            // declaringTypeIndex(0x0C) as one 8-byte word.
            uintptr_t v = 0;
            if (type_clobber_read_u64(ctx.rsp + 0x28, &v)) {
                byvalTypeIndex = static_cast<int32_t>(static_cast<uint32_t>(v));
                declaringTypeIndex = static_cast<int32_t>(static_cast<uint32_t>(v >> 32));
            }
        }

        const uintptr_t module_base = reinterpret_cast<uintptr_t>(il2cpp_offsets::module_base);
        struct Slot { const char* name; int32_t index; };
        const Slot slots[3] = {
            {"parent", parentIndex},
            {"declaringType", declaringTypeIndex},
            {"byvalType", byvalTypeIndex},
        };

        for (const Slot& s : slots) {
            if (s.index < 0) continue; // kTypeIndexInvalid
            const uintptr_t slot = types + static_cast<uintptr_t>(s.index) * 8;
            uintptr_t value = 0;
            if (!type_clobber_read_u64(slot, &value)) continue;
            if (type_clobber_noncanonical(value)) {
                // Publish ONLY the parent slot (slots[0]) observation so the
                // null-return tripwire in hk_il2cpp_class_from_type can report the
                // parentIdx/slot/value that produced the Il2CppType* now on its way
                // into Class::FromIl2CppType. The declaring/byval slots are logged
                // here but not published -- the tripwire matches on the value, and
                // only the parent load immediately precedes it.
                if (&s == &slots[0]) {
                    g_type_clobber_last_index.store(s.index, std::memory_order_release);
                    g_type_clobber_last_slot.store(slot, std::memory_order_release);
                    g_type_clobber_last_value.store(value, std::memory_order_release);
                }
                const unsigned long long n =
                    g_type_clobber_probe_hits.fetch_add(1, std::memory_order_relaxed);
                logger::warn(std::format(
                    "type-clobber-probe: NON-CANONICAL types[{}] value=0x{:X} at slot=0x{:X} "
                    "(types=0x{:X} idx={} rva=0x{:X}); slot was ALREADY corrupt at the "
                    "materializer parent-load site -> deferred read, a write-watchpoint armed "
                    "at the read is too late (hit #{})",
                    s.name, value, slot, types, s.index, slot - module_base, n));
            }
        }

        // ---------------------------------------------------------------- OOB index
        // The materializer indexes types[] RAW at 0x5FD84E (`mov rcx,[rcx+rax*8]`)
        // with only a `cmp ebp,-1` sentinel guard, so a runtime-garbage TypeIndex
        // like 0x100062 passes the guard and reads past the end of the array. This
        // check names that index BEFORE the raw read faults, using the same
        // full-count arithmetic types_region_guard protects (typesCount @0x30 +
        // genericInstsCount @0x10). Observe-only, like the NON-CANONICAL path above:
        // it never suppresses the materializer or the fault. Logged through the
        // slot-watch's VEH-safe raw WriteFile handle (no logger::, no allocation,
        // no throw) -- the MidHook context must stay fault-safe.
        {
            const int32_t typesCount =
                types_region_guard::g_types_count.load(std::memory_order_acquire);
            const int32_t genericInstsCount =
                types_region_guard::g_generic_insts_count.load(std::memory_order_acquire);
            // publish() (called above) stores these only after validating
            // typesCount > 0, so a zero here means "not published yet" and the check
            // is skipped -- never a false positive against an unknown count.
            if (typesCount > 0) {
                const int64_t fullCount =
                    static_cast<int64_t>(typesCount) + static_cast<int64_t>(genericInstsCount);
                for (int si = 0; si < 3; ++si) {
                    const Slot& s = slots[si];
                    if (s.index < 0) continue; // -1 = kTypeIndexInvalid, valid
                    if (static_cast<int64_t>(s.index) < fullCount) continue;
                    const uint64_t key =
                        (static_cast<uint64_t>(si) << 32) | static_cast<uint32_t>(s.index);
                    const uint64_t prev =
                        g_type_clobber_oob_last.exchange(key, std::memory_order_relaxed);
                    if (prev == key) continue; // already logged this occurrence
                    types_slot_watch::write_line(
                        "parentidx-oob: types[%s] idx=%d >= fullCount=%lld "
                        "(typesCount=%d genericInstsCount=%d); raw types[] read at 0x5FD84E "
                        "will index past the end; regs rax=0x%llX rbx=0x%llX rcx=0x%llX "
                        "rdx=0x%llX rbp=0x%llX rdi=0x%llX rsp=0x%llX",
                        s.name, (int)s.index, (long long)fullCount, (int)typesCount,
                        (int)genericInstsCount,
                        (unsigned long long)ctx.rax, (unsigned long long)ctx.rbx,
                        (unsigned long long)ctx.rcx, (unsigned long long)ctx.rdx,
                        (unsigned long long)ctx.rbp, (unsigned long long)ctx.rdi,
                        (unsigned long long)ctx.rsp);
                    void* frames[32] = {};
                    const USHORT n = RtlCaptureStackBackTrace(0, 32, frames, nullptr);
                    types_slot_watch::write_line(
                        "parentidx-oob: stack, %u frame(s) from the OS unwind:",
                        (unsigned)n);
                    for (USHORT i = 0; i < n; ++i) {
                        char label[96] = {};
                        types_slot_watch::format_module(
                            reinterpret_cast<uintptr_t>(frames[i]), label, sizeof(label));
                        types_slot_watch::write_line(
                            "parentidx-oob:   #%u  %p  %s",
                            (unsigned)i, frames[i], label);
                    }
                }
            }
        }

        // A once-per-run stability sample, then silent on the hot path: proves the
        // types base (and thus the TypeIndex -> slot-address RVA) is stable so a
        // prior-run logged slot can be re-armed next run.
        const unsigned long n = g_type_clobber_probe_samples.fetch_add(1, std::memory_order_relaxed);
        if (n < 16) {
            uintptr_t parentVal = 0;
            uintptr_t declaringVal = 0;
            uintptr_t byvalVal = 0;
            if (parentIndex >= 0)
                type_clobber_read_u64(types + static_cast<uintptr_t>(parentIndex) * 8, &parentVal);
            if (declaringTypeIndex >= 0)
                type_clobber_read_u64(types + static_cast<uintptr_t>(declaringTypeIndex) * 8, &declaringVal);
            if (byvalTypeIndex >= 0)
                type_clobber_read_u64(types + static_cast<uintptr_t>(byvalTypeIndex) * 8, &byvalVal);
            logger::info(std::format(
                "type-clobber-probe: sample types=0x{:X} (rva=0x{:X}); parentIdx={} slot=0x{:X} "
                "val=0x{:X}; declaringIdx={} slot=0x{:X} val=0x{:X}; byvalIdx={} slot=0x{:X} val=0x{:X}",
                types, types - module_base,
                parentIndex, types + static_cast<uintptr_t>(parentIndex) * 8, parentVal,
                declaringTypeIndex, types + static_cast<uintptr_t>(declaringTypeIndex) * 8, declaringVal,
                byvalTypeIndex, types + static_cast<uintptr_t>(byvalTypeIndex) * 8, byvalVal));
        }
    }

    // Install once, idempotently, alongside install_class_from_type_listener(). A
    // MidHook (not an InlineHook) because the target is mid-function: it needs the
    // raw register context at the parent-load site, not a call-shaped trampoline.
    inline void install_type_clobber_probe() {
        if (g_type_clobber_probe_installed)
            return;

        const uintptr_t materializer = il2cpp_offsets::unity6_body::addr(
            "unity6_body_type_info_materializer",
            il2cpp_offsets::unity6_body::type_info_materializer);
        if (!materializer) {
            logger::warn("type-clobber probe FAILED (no materializer body)");
            return;
        }
        const uintptr_t target = materializer + kTypeClobberParentLoadOffset;

        auto created = safetyhook::MidHook::create(
            reinterpret_cast<void*>(target),
            &hk_type_clobber_probe,
            safetyhook::MidHook::StartDisabled);
        if (!created) {
            logger::warn("type-clobber probe FAILED (mid hook)");
            return;
        }

        g_hook_type_clobber_probe = std::move(*created);
        if (!g_hook_type_clobber_probe.enable()) {
            logger::warn("type-clobber probe FAILED (enable)");
            return;
        }

        g_type_clobber_probe_installed = true;
        logger::info(std::format(
            "type-clobber probe installed on the materializer parent-load site "
            "(unity6_body::type_info_materializer+0x{:X})",
            kTypeClobberParentLoadOffset));
    }

    // ------------------------------------------------------------ CreateClass hook
    //
    // il2cpp::vm::GenericClass::CreateClass (unity6_body::generic_class_create_class
    // = 0x653C50) is the single Boehm MetadataCalloc birth of an inflated generic
    // class. The dominant path (Class::FromIl2CppType -> inlined GenericClass::GetClass)
    // is already observed by hk_il2cpp_class_from_type above and tagged into the
    // allocation ledger with class_region + generic-ness; the reflection path
    // (MetadataCache::GetGenericInstanceType) reaches CreateClass WITHOUT passing
    // through FromIl2CppType, so those inflations are invisible to the from-type
    // ledger tag. This MidHook sits at body+0x81 -- the instruction right after
    // `call MetadataCalloc` returns, where rax is the fresh klass and rsi is the
    // gclass (Il2CppGenericClass*) argument -- and emits a bounded first-N sample of
    // `inflation: CreateClass ...` so the reflection inflations are also observed.
    // Observe-only: never Class::Init, never modifies ctx.

    // 0x653CD1 (the `mov rbx, rax` right after `call MetadataCalloc` at 0x653CCC)
    // minus the entry RVA 0x653C50.
    inline constexpr uintptr_t kCreateClassAllocReturnOffset = 0x81;

    // Live MidHook object + install flag + first-N sample counter. Namespace-level
    // so the hook object stays alive for the process (its destructor resets the
    // hook). The counter is atomic because CreateClass can run on more than one
    // game thread.
    inline SafetyHookMid g_hook_create_class;
    inline bool g_create_class_hook_installed = false;
    inline std::atomic<unsigned long> g_create_class_samples{0};
    constexpr unsigned long kCreateClassReportStride = 256;  // rotating sample: log every 256th

    inline void hk_create_class(safetyhook::Context& ctx) {
        const uintptr_t klass = ctx.rax;   // fresh klass (MetadataCalloc return)
        const uintptr_t gclass = ctx.rsi;  // gclass argument; stored to klass->generic_class (0x60) a few instructions later
        // Record EVERY CreateClass into the ring (allocation-free), so a crash-time
        // freed-type fault can match a freed Boehm-heap victim against the classes we
        // watched being inflated. The 1/256 logger::info sample below is unchanged.
        create_class_ring_record(klass, gclass, g_our_managed_call_depth > 0);
        const unsigned long n = g_create_class_samples.fetch_add(1, std::memory_order_relaxed) + 1;  // 1-based
        if ((n % kCreateClassReportStride) != 0) return;
        logger::info(std::format(
            "inflation: CreateClass #{} klass=0x{:X} class_region={} generic_class=0x{:X}",
            n, klass, types_inflation_guard::classify_klass_region(klass), gclass));
    }

    // Install once, idempotently, alongside install_class_from_type_listener().
    // A MidHook (not an InlineHook) because the target is mid-function: it needs the
    // raw register context at the MetadataCalloc return (rax = fresh klass), not a
    // call-shaped trampoline. StartDisabled so the trampoline is captured before any
    // caller can reach the handler, matching this file's other hooks.
    inline void install_create_class_listener() {
        if (g_create_class_hook_installed)
            return;
        if (!meta_observe_enabled())
            return; // TA_DISABLE_META_OBSERVE=1: pure observer, skip the hook

        const uintptr_t body = resolve_metadata_body(
            "unity6_body_generic_class_create_class",
            il2cpp_offsets::unity6_body::generic_class_create_class);
        if (!body) {
            logger::warn("CreateClass listener FAILED (no GenericClass::CreateClass body)");
            return;
        }

        auto created = safetyhook::MidHook::create(
            reinterpret_cast<void*>(body + kCreateClassAllocReturnOffset),
            &hk_create_class,
            safetyhook::MidHook::StartDisabled);
        if (!created) {
            logger::warn("CreateClass listener FAILED (mid hook)");
            return;
        }

        g_hook_create_class = std::move(*created);
        if (!g_hook_create_class.enable()) {
            logger::warn("CreateClass listener FAILED (enable)");
            return;
        }

        g_create_class_hook_installed = true;
        logger::info(std::format(
            "CreateClass listener installed on GenericClass::CreateClass "
            "(unity6_body::generic_class_create_class+0x{:X})",
            kCreateClassAllocReturnOffset));
    }

    // ------------------------------------------------------------ MetadataCalloc hook
    //
    // il2cpp::vm::MetadataAllocator's MetadataCalloc (unity6_body::metadata_calloc
    // = 0x635030) is the single bump allocator that births EVERY IL2CPP metadata
    // allocation on the Boehm heap -- not just GenericClass::CreateClass's inflated
    // generic (which calls it at 0x653CCC), but every Il2CppClass / Il2CppGenericClass
    // / field / method / param from every IL2CPP path. The CreateClass MidHook above
    // watches only the CreateClass birth; this hook watches the ALLOCATOR ITSELF, so
    // a crash-time freed Boehm-heap klass can be attributed to its allocating caller
    // regardless of which IL2CPP path allocated it. The hook sits at body+0x53 -- the
    // `mov r8,rdi` right before the memset tail-jmp -- where rcx is the fresh
    // allocation (the bump pointer MetadataCalloc returns), rdi is count*size (the
    // byte count zeroed), and the caller's return address is at [rsp+0x28] (the
    // allocator's 0x28-byte prologue: two spill stores + push rdi + sub rsp,0x20).
    // rax is the current region header there too, so the hook also reads [rax+0] /
    // [rax+0x10] (region base + size) for the bump-derived `when`. Observe-only:
    // records into the boehm-alloc ring + region base, never modifies ctx.

    // 0x635083 (the `mov r8,rdi` before the memset tail-jmp) minus the entry RVA
    // 0x635030.
    inline constexpr uintptr_t kMetadataCallocReturnOffset = 0x53;

    // Live MidHook object + install flag. Namespace-level so the hook object stays
    // alive for the process (its destructor resets the hook). The allocator can run
    // on more than one game thread, so the ring record path (not the handler) owns
    // the atomics.
    inline SafetyHookMid g_hook_metadata_calloc;
    inline bool g_metadata_calloc_hook_installed = false;

    inline void hk_metadata_calloc(safetyhook::Context& ctx) {
        const uintptr_t addr = ctx.rcx;   // fresh allocation (bump pointer = return value)
        // rax = the current region header at this MidHook site (both the in-region
        // bump path and the grow-a-new-region path leave it set). Read the region
        // BASE ([region+0]) and total size ([region+0x10]) once per region open so
        // `when` (alloc_offset = victim - region_base) is answerable for ANY victim
        // even after the caller ring evicts it. The region header is a live,
        // never-freed 0x20-byte heap object, so these reads are safe on the hot path
        // (no VirtualQuery). boehm_alloc_region_observe keeps the lock-free
        // compare-store + aligned-store pattern; the hook stays allocation-free.
        const uintptr_t region_base = *reinterpret_cast<const uintptr_t*>(ctx.rax);
        const uintptr_t region_size = *reinterpret_cast<const uintptr_t*>(ctx.rax + 0x10);
        // The caller's return address sits at [orig_rsp]; ctx.rsp is the allocator's
        // post-prologue rsp (0x28 below orig_rsp), so the caller is [ctx.rsp + 0x28].
        // A plain read: the caller's frame is committed and executing, so the pushed
        // return address is always readable here -- no VirtualQuery on this hot path.
        const uintptr_t caller = *reinterpret_cast<const uintptr_t*>(ctx.rsp + 0x28);
        boehm_alloc_region_observe(region_base, region_size);
        // Only class-sized allocations (>= sizeof(Il2CppClass) = 0x138) can hold
        // an Il2CppClass; skipping the ~95% of tiny Il2CppType/FieldInfo/MethodInfo
        // allocations keeps the recency ring from wrapping mid-session while the
        // 2M-slot hash index keeps exact-base attribution for the whole run.
        if (should_record_metadata_calloc(ctx.rdi))
            boehm_alloc_ring_record(addr, caller, ctx.rdi, g_our_managed_call_depth > 0);
    }

    // Install once, idempotently, alongside install_create_class_listener(). A
    // MidHook (not an InlineHook) because the target is mid-function: it needs the
    // raw register context at the MetadataCalloc return (rcx = fresh allocation),
    // not a call-shaped trampoline. StartDisabled so the trampoline is captured
    // before any caller can reach the handler, matching this file's other hooks.
    inline void install_metadata_calloc_listener() {
        if (g_metadata_calloc_hook_installed)
            return;
        if (!meta_observe_enabled())
            return; // TA_DISABLE_META_OBSERVE=1: pure observer, skip the hook

        const uintptr_t body = resolve_metadata_body(
            "unity6_body_metadata_calloc",
            il2cpp_offsets::unity6_body::metadata_calloc);
        if (!body) {
            logger::warn("metadata-calloc listener FAILED (no MetadataCalloc body)");
            return;
        }

        auto created = safetyhook::MidHook::create(
            reinterpret_cast<void*>(body + kMetadataCallocReturnOffset),
            &hk_metadata_calloc,
            safetyhook::MidHook::StartDisabled);
        if (!created) {
            logger::warn("metadata-calloc listener FAILED (mid hook)");
            return;
        }

        g_hook_metadata_calloc = std::move(*created);
        if (!g_hook_metadata_calloc.enable()) {
            logger::warn("metadata-calloc listener FAILED (enable)");
            return;
        }

        g_metadata_calloc_hook_installed = true;
        logger::info(std::format(
            "metadata-calloc listener installed on MetadataCalloc "
            "(unity6_body::metadata_calloc+0x{:X})",
            kMetadataCallocReturnOffset));
    }

    // ------------------------------------------------- early-birth install thread
    //
    // pid 18536 (2026-12-16) proved the init()-time installs miss the classes that
    // later fault in HasParentUnsafe: all 2,261 MetadataCalloc regions were
    // remembered (no eviction) and the CreateClass ring never wrapped (71,648
    // births), yet the freed victim was in NONE of them -- it was allocated during
    // the boot/decrypt burst before il2cpp_offsets::init() ran.
    //
    // be_stage's decrypt-ready callback fires when only the first 64 KB of .text
    // is plaintext (be_stage.cpp:130), while MetadataCalloc (0x635030) and
    // CreateClass (0x653C50) sit deeper in .text, so installing inside the be_stage
    // callback patched ciphertext (reverted in 8f745444f). This worker runs on its
    // OWN thread -- started AFTER crash_probe::install() -- waits for the decrypt
    // signal, then polls each hook site's own 4 KB window until it reads plaintext
    // before installing. The init()-time installs remain as an idempotent fallback.
    inline bool wait_site_plaintext_pre_init(uintptr_t site, DWORD timeout_ms) {
        const DWORD started = GetTickCount();
        while (il2cpp_offsets::byte_entropy(
                   reinterpret_cast<const uint8_t*>(site), 0x1000) > 7.0) {
            const DWORD elapsed = GetTickCount() - started;
            if (elapsed > timeout_ms)
                return false;
            if (il2cpp_offsets::executable_sections_decrypted().load(
                    std::memory_order_relaxed))
                Sleep(5);
            else
                il2cpp_offsets::wait_for_decrypt_signal(timeout_ms - elapsed);
        }
        return true;
    }

    inline void early_metadata_listener_run() {
        if (!meta_observe_enabled())
            return; // TA_DISABLE_META_OBSERVE=1: never hook the observers at all
        if (!il2cpp_offsets::wait_for_decrypt_signal(30000))
            return;
        const auto ga = reinterpret_cast<uintptr_t>(GetModuleHandleW(L"GameAssembly.dll"));
        if (!ga)
            return;
        const uintptr_t mc_site = ga + il2cpp_offsets::unity6_body::metadata_calloc
            + kMetadataCallocReturnOffset;
        const uintptr_t cc_site = ga + il2cpp_offsets::unity6_body::generic_class_create_class
            + kCreateClassAllocReturnOffset;
        if (!wait_site_plaintext_pre_init(mc_site, 30000)
            || !wait_site_plaintext_pre_init(cc_site, 30000)) {
            logger::warn("early metadata listeners: deep .text stayed ciphertext; "
                         "deferring to the init()-time install");
            return;
        }
        install_metadata_calloc_listener();
        install_create_class_listener();
    }

    inline void start_early_metadata_listener_thread() {
        static bool started = false;
        if (started)
            return;
        started = true;
        std::thread(early_metadata_listener_run).detach();
    }

    // ---------------------------------------------------------------- consumer
    //
    // The dedicated thread that drains the mailbox OFF the class-loader hot path.
    // It formats the class name and records into the ledger LATER (after the hook
    // returned), so the class may be freed: the name read is fault-safe (see
    // format_class_name_guarded). Idle-bounded: it yields when the mailbox is
    // empty. Checks g_class_init_consumer_stop every iteration for a hypothetical
    // clean teardown (never reached in the manual-mapped deployment).

    // Consume one mailbox slot. Reads klass first and gates the rest on it: the
    // producer publishes klass last behind a release fence, and the acquire fence
    // here makes the earlier tuple fields visible. A null klass means the claiming
    // producer is still in flight -- the entry is dropped (best-effort), never
    // blocked on. Routes by kind: Class::Init records go to the init ring (name
    // formatted first); Class::FromIl2CppType records go to the allocation table
    // as pointer membership plus a "name null/unreadable" half-built flag, also
    // read via the fault-safe path.
    inline void class_init_consume_entry(size_t i) {
        const Il2CppClass* klass = g_class_init_mailbox[i].klass;
        if (!klass) return;
        std::atomic_thread_fence(std::memory_order_acquire);
        void* creator = g_class_init_mailbox[i].creator_rip;
        const unsigned long long tick = g_class_init_mailbox[i].tick_ms;
        const bool ours = g_class_init_mailbox[i].ours;
        const ClassInitRecordKind kind = g_class_init_mailbox[i].kind;
        if (kind == ClassInitRecordKind::kFromType) {
            // Allocation record: pointer membership plus the half-built signal.
            // Read the name via the SAME fault-safe path the init record uses,
            // but keep only "was it null/unreadable at allocation time". A real
            // class name -- even a compiler-generated "<Module>"/"<>c" one -- is
            // not a failure; only the exact "<freed>"/"<unreadable>" sentinels are.
            char name[80];
            format_class_name_guarded(klass, name, sizeof(name));
            class_alloc_ledger_record(
                klass, mailbox_name_is_sentinel(name),
                classify_klass_generic(klass),
                types_inflation_guard::classify_klass_region(
                    reinterpret_cast<uintptr_t>(klass)));
            return;
        }
        char name[80];
        format_class_name_guarded(klass, name, sizeof(name));
        class_init_ledger_record(klass, name, tick, creator, ours);
    }

    inline void class_init_consumer_run() {
        size_t seen = 0;
        for (;;) {
            if (g_class_init_consumer_stop.load(std::memory_order_relaxed))
                return;
            // Destroy anything the game thread swapped out (the metadata memos at a
            // raid/transit boundary) before touching the mailbox, so an idle mailbox
            // cannot starve the deferred free. The free is O(n) in the memo nodes and
            // runs HERE, off the game thread.
            drain_deferred_destroy();
            const size_t head = g_class_init_mailbox_head.load(std::memory_order_acquire);
            size_t processed = 0;
            while (seen < head) {
                class_init_consume_entry(seen & (kClassInitMailbox - 1));
                ++seen;
                ++processed;
            }
            if (processed == 0) {
                // Block instead of busy-spinning on yield() (which pinned one core at
                // 100% whenever the mailbox was empty). The event is auto-reset and
                // signalled by every push; the timeout only bounds how long a queued
                // deferred_destroy can wait (drained at the top of the loop).
                const HANDLE wake = g_class_init_mailbox_wake;
                if (wake)
                    WaitForSingleObject(wake, 10);
                else
                    Sleep(1);
            }
        }
    }

    // Start the consumer thread once, idempotently. Called from dllmain.cpp after
    // both class-init hooks are installed and before unity::init()'s class-init
    // burst. The thread is detached: the manual-mapped image is never cleanly
    // unloaded, so there is no join point, and detaching removes the
    // std::terminate-on-unjoinable-destruction hazard at process teardown.
    inline void start_class_init_consumer() {
        static bool started = false;
        if (started)
            return;
        started = true;
        g_class_init_consumer_stop.store(false, std::memory_order_relaxed);
        if (!g_class_init_mailbox_wake)
            g_class_init_mailbox_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        std::thread(class_init_consumer_run).detach();
    }
} // namespace il2cpp
