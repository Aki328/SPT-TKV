#pragma once
#include <iostream>
#include <sstream>
#include <unordered_map>
#include <utility>
#include <vector>
#include <mutex>
#include <atomic>
#include <Windows.h>

#include "exports.h"
#include "gc_hooks.h"
#include "meta_key.h"
#include "il2cpp_method_abi.h"  // il2utils::method_has_trailing_rgctx (the ABI rule)
#include "../../external/safetyhook/safetyhook.hpp"
#include "../util/logger.h"
#include "../util/tracy_bridge.h"
#include "../util/utils.h"
#include "../module/action_ring.h"  // action_ring::record -- WRITE breadcrumbs only
#include <cstring>  // std::strstr (is_state_machine_class_name)
#include <type_traits>  // std::is_pointer_v (hook_method's trampoline-slot check)
#include <tuple>

namespace il2utils {
    // ---- could this pointer be a live managed object? -----------------------
    //
    // A pointer that is NOT NULL is not the same as a pointer that is valid, and
    // the difference is a process. A collected object whose memory has been
    // poisoned reads back as 0xFFFFFFFFFFFFFFFF, which is not zero, so every
    // `if (!obj)` test in the tree passes it, and the first dereference of it is a
    // fault at an address nobody chose.
    //
    // The bound is the Windows x64 user/kernel split: user space ends below
    // 0x00007FFFFFFFFFFF and the kernel half is mapped high. Nothing in the IL2CPP
    // heap lives above it, so a value at or above the bound cannot be a managed
    // object and cannot be the address of one.
    //
    // WHY IT LIVES HERE AND NOT IN eft_api.h: it needs no IL2CPP types and no
    // export, it is two comparisons, and every module that walks managed memory
    // needs it -- including the ones that do not otherwise include eft_api.h.
    // eft_api::is_plausible_managed_pointer is a thin alias for it, so there is
    // one implementation and one set of numbers.
    //
    // WHAT IT IS NOT: it does not prove the object is alive or readable. A pointer
    // to freed-but-mapped memory passes it, and that yields a stale object rather
    // than a fault -- which is the failure mode that is survivable. For the
    // stronger question see eft_api::is_il2cpp_object_strict, which probes
    // readability at the cost of three memoised VirtualQuery calls.
    //
    // Measured, 2026-10-18 19:17, TarkovAddons.dll+0x22004A: an ACCESS_VIOLATION
    // reading 0xFFFFFFFFFFFFFFFF, where obj->klass was 0xFFFFFFFFFFFFFFEF. The
    // three null tests on the way there had all passed, because a GC poison fill
    // is not zero.
    inline bool is_plausible_managed_pointer(const void* p) {
        const uintptr_t v = reinterpret_cast<uintptr_t>(p);
        return v != 0 && v < 0x00007FFFFFFFFFFFull;
    }

    // ---- field type classification -------------------------------------------
    //
    // True only for field types whose storage is a VALUE (inlined), the cases
    // where a managed pointer write (Il2CppString*/Il2CppArray*/Il2CppObject*)
    // is always wrong. Everything else — classes, strings, arrays, generic
    // instantiations, byrefs, generic parameters — is treated as "reference"
    // (not a value). That direction is deliberate: it can never falsely reject
    // a pointer write, while still rejecting a value write into a reference
    // field.
    //
    // Lives here (not in Il2CppObjectInstance.h) because the write barrier gate
    // in try_write_field below needs the same classification.
    inline bool field_type_is_value(const Il2CppType* t) {
        if (!t) return false;
        switch (t->type) {
            case IL2CPP_TYPE_BOOLEAN:
            case IL2CPP_TYPE_CHAR:
            case IL2CPP_TYPE_I1:
            case IL2CPP_TYPE_U1:
            case IL2CPP_TYPE_I2:
            case IL2CPP_TYPE_U2:
            case IL2CPP_TYPE_I4:
            case IL2CPP_TYPE_U4:
            case IL2CPP_TYPE_I8:
            case IL2CPP_TYPE_U8:
            case IL2CPP_TYPE_R4:
            case IL2CPP_TYPE_R8:
            case IL2CPP_TYPE_VALUETYPE:
            case IL2CPP_TYPE_TYPEDBYREF:
            case IL2CPP_TYPE_I:
            case IL2CPP_TYPE_U:
            case IL2CPP_TYPE_ENUM:
                return true;
            default:
                return false;
        }
    }

    // One-shot ERROR when the GC write barrier is unresolved and a reference
    // field write is refused. Fail closed: never fall back to a raw store.
    inline void refuse_reference_write_once() {
        static std::atomic<bool> logged{ false };
        if (!logged.exchange(true, std::memory_order_relaxed))
            logger::error("gc-wbarrier: unavailable; refusing reference-field write");
    }

    // ---- hardened raw field store --------------------------------------------
    //
    // ONE shared gate for every raw `obj + field->offset = value` store. The
    // liveness audit found the mod's per-site writers gated only on
    // is_plausible_managed_pointer / offset > 0: a recycled object's klass still
    // passes the pointer check, and a garbage field->offset makes the store land
    // anywhere (including metadata). This helper makes a skipped write leave the
    // field untouched instead of corrupting a neighbouring region.
    //
    // Gates, in order (each is a few loads/branches; nothing allocates):
    //   1. obj, f and obj->klass must be non-null / plausible.
    //   2. LIVENESS: `expected` is captured at entry and the store proceeds only
    //      if obj->klass still equals it AND the klass still carries a name. A
    //      recycled object's klass is poison (0/-1) or reused metadata (name ==
    //      null), so this catches the recycling case the pointer-only check
    //      misses. Same contract as eft_api::is_il2cpp_object_likely_valid,
    //      inlined because this header sits below eft_api.h and cannot call it.
    //      eft_api::is_live_object is deliberately NOT used here, for the same
    //      measured reasons Il2CppObjectInstance.h records: its writable-region
    //      probe cannot tell a recycled object apart, and it is a regression risk
    //      on per-frame paths (module/always_on.h:617-622).
    //   3. BOUNDS: the resolved offset must land inside the object's own
    //      allocation: field->offset >= 0 and offset + sizeof(T) <=
    //      expected->instance_size.
    //   4. FAULT: the store runs under __try so a raced unmap / GC-recycle
    //      degrades to `false` instead of an AV.
    //
    // POD-only: T must be trivially copyable (bool/int/float/double/pointer/
    // unity::color all are). No destructible locals, so SEH is legal (C2712).
    //
    // Returns false (field untouched) on any failed gate; never partial.
    template <typename T>
    bool try_write_field(Il2CppObject* obj, const FieldInfo* f, T value) {
        if (!is_plausible_managed_pointer(obj) || !f)
            return false;
        const Il2CppClass* expected = obj->klass;
        if (!is_plausible_managed_pointer(expected))
            return false;
        // Liveness: klass unchanged since entry, and still a live class (a
        // recycled object's klass is poison or reused metadata with a null name).
        if (obj->klass != expected || !expected->name)
            return false;
        // Bounds: the resolved field must land inside the object's allocation.
        if (f->offset < 0)
            return false;
        const size_t field_end =
            static_cast<size_t>(static_cast<uint32_t>(f->offset)) + sizeof(T);
        if (field_end > static_cast<size_t>(expected->instance_size))
            return false;
        // Record the WRITE before the store, so the action ring shows the exact
        // object + field offset about to be written even if the store faults.
        action_ring::record("try_write_field", reinterpret_cast<uintptr_t>(obj),
                            static_cast<uintptr_t>(static_cast<uint32_t>(f->offset)));
        // GC write barrier: a pointer written into a reference field goes
        // through il2cpp_gc_wbarrier_set_field (it writes the slot itself, so
        // do NOT store a second time). Unresolved barrier = refuse the write.
        if constexpr (std::is_pointer_v<T>) {
            if (!field_type_is_value(f->type)) {
                void** slot = reinterpret_cast<void**>(
                    reinterpret_cast<UINT64>(obj) + f->offset); // NOLINT(performance-no-int-to-ptr)
                if (!il2cpp::gc_wbarrier_set_field(obj, slot,
                        reinterpret_cast<void*>(value))) {
                    refuse_reference_write_once();
                    return false;
                }
                return true;
            }
        }
        __try {
            *reinterpret_cast<T*>(reinterpret_cast<UINT64>(obj) + f->offset) = value; // NOLINT(performance-no-int-to-ptr)
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
        return true;
    }

    // ---- hardened raw field load ----------------------------------------------
    //
    // ONE shared gate for every raw `local = *(obj + field->offset)` read, the
    // read-side twin of try_write_field. The write path was hardened first; this
    // closes the same hole on the READ side, where the crash the liveness audit
    // flagged lived: a freed/recycled object whose klass still passes a
    // pointer-only check, dereferenced through a field->offset that now addresses
    // stale memory. A failed read leaves `out` untouched, so the caller keeps the
    // default it already computed.
    //
    // Gates, in order (each is a few loads/branches; nothing allocates):
    //   1. obj, f and obj->klass must be non-null / plausible.
    //   2. LIVENESS: `expected` is captured at entry and the load proceeds only
    //      if obj->klass still equals it AND the klass still carries a name. A
    //      recycled object's klass is poison (0/-1) or reused metadata (name ==
    //      null), so this catches the recycling case the pointer-only check
    //      misses. Same contract as eft_api::is_il2cpp_object_likely_valid,
    //      inlined because this header sits below eft_api.h and cannot call it.
    //   3. BOUNDS: the resolved offset must land inside the object's own
    //      allocation: field->offset >= 0 and offset + sizeof(T) <=
    //      expected->instance_size.
    //   4. FAULT: the load runs under __try so a raced unmap / GC-recycle
    //      degrades to `false` instead of an AV.
    //
    // POD-only: T must be trivially copyable (bool/int/float/double/pointer/
    // unity::color all are). No destructible locals, so SEH is legal (C2712).
    //
    // Returns false (out untouched) on any failed gate; never partial.
    template <typename T>
    bool try_read_field(Il2CppObject* obj, const FieldInfo* f, T& out) {
        if (!is_plausible_managed_pointer(obj) || !f)
            return false;
        const Il2CppClass* expected = obj->klass;
        if (!is_plausible_managed_pointer(expected))
            return false;
        // Liveness: klass unchanged since entry, and still a live class (a
        // recycled object's klass is poison or reused metadata with a null name).
        if (obj->klass != expected || !expected->name)
            return false;
        // Bounds: the resolved field must land inside the object's allocation.
        if (f->offset < 0)
            return false;
        const size_t field_end =
            static_cast<size_t>(static_cast<uint32_t>(f->offset)) + sizeof(T);
        if (field_end > static_cast<size_t>(expected->instance_size))
            return false;
        __try {
            out = *reinterpret_cast<T*>(reinterpret_cast<UINT64>(obj) + f->offset); // NOLINT(performance-no-int-to-ptr)
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
        return true;
    }

    // ---- metadata memo -------------------------------------------------------
    //
    // IL2CPP metadata is immutable for the life of the process: the assembly list,
    // the type table and every FieldInfo are fixed once the runtime initialises.
    // That makes these lookups safe to memoise -- and they are genuinely hot.
    //
    // optics::lens::acquire_packet runs up to 250x/second (the 4 ms throttle in
    // eft_api::optic_lens_ensure_frame) and calls, per invocation:
    //   resolve_image("Assembly-CSharp.dll")  -> linear scan of every assembly,
    //       constructing a std::string per image name
    //   resolve_class(..., "CameraManager")   -> il2cpp_class_from_name, a linear
    //       scan of the type table (tens of thousands of entries in Assembly-CSharp)
    // Neither had any caching, so the newly-accepted optic route (pipeline=valid,
    // 2026-09-26) put an O(n) string-compare walk onto a per-frame path for the
    // first time. That is the likeliest cause of the observed FPS collapse -- NOT
    // the double-precision work in build_affine_map, which runs once per optic
    // change behind the cached route, as the single "optic-route: accepted" line
    // in the same log confirms.
    //
    // Only SUCCESSES are cached. A failure can be a "not initialised yet" state
    // that would resolve later, and caching that would turn it into a permanent
    // failure -- the same trap already fixed in the localization caches.
    //
    // The lock is uncontended in steady state and costs ~20 ns; it replaces a walk
    // of tens of thousands of strcmps, so it is not what is being optimised here.
    inline std::mutex& metadata_cache_mutex() {
        static std::mutex m;
        return m;
    }

    // A SEPARATE lock for the method memo, and the reason is measured rather than
    // stylistic. resolve_method is called 7.2 MILLION times in the 2026-10-01
    // current+2 capture (il2utils.h zone, mean 201 ns -- that mean IS the lock plus the
    // key construction). resolve_field, resolve_image and resolve_class all take
    // metadata_cache_mutex, and the optic path calls resolve_image + resolve_class
    // ~514,000 times each from the RENDER thread while the game thread hammers
    // resolve_method. One shared non-recursive mutex for four caches means any one of
    // them stalls the other three.
    //
    // The cost when these two shared a lock, same session:
    //
    //   frame::EspModule::draw_overlay   11.94 s -> 27.06 s   (2.27x worse)
    //   optics::lens::range_readable      7.79 s -> 29.38 s   (3.77x worse)
    //   frame::EspModule::gameworld_update 39.37 s -> 16.85 s  (0.43x, the bone fix)
    //
    // The optic-perf line moved 1604 -> 5341 us/call with range vq 4.0 -> 9.7 per call
    // over the same window, which is the signature of a thread losing time to lock
    // contention and then missing its memo more often. Four independent caches, four
    // independent locks: a slow one can only stall itself.
    inline std::mutex& method_cache_mutex() {
        static std::mutex m;
        return m;
    }

    // The two memos, behind accessors so resolve_field and resolve_method can
    // name a cache without each declaring its own `static` local. That matters
    // because a function-local static in an inline function is fine, but two
    // separate maps would mean two lookups to keep in step with each other in
    // review; one accessor each keeps the key type and the map adjacent.
    //
    // Both are keyed on detail::MetaKey, which is a VALUE -- see
    // il2cpp/meta_key.h for why the name is stored by content.
    using FieldCache = std::unordered_map<detail::MetaKey, FieldInfo*, detail::MetaKeyHash>;
    using MethodCache = std::unordered_map<detail::MetaKey, const MethodInfo*, detail::MetaKeyHash>;

    inline FieldCache& field_cache() {
        static FieldCache c;
        return c;
    }

    inline MethodCache& method_cache() {
        static MethodCache c;
        return c;
    }

    // Clears the two raw-class-pointer-keyed memos (field + method). These are the
    // ONLY metadata memos whose KEY is a raw Il2CppClass*, and for an INFLATED
    // generic class that key -- and the FieldInfo* / MethodInfo* it maps to -- is
    // Boehm-GC memory freed when the generic class is collected at a world teardown
    // or transit. A stale hit returns a FieldInfo* whose `type`/`offset` are recycled
    // bytes (the item-DB string slot behind crash case 16, finalize-fields-type-read).
    //
    // Cleared on every world epoch via game_state::register_world_reset (registered in
    // dllmain.cpp init), so fire_world_reset -- fired from bump_world_epoch on all three
    // scene-replacing boundaries (set_in_raid both edges, begin_world_handover transit,
    // hk_local_game_create) -- drops every entry whose class pointer belonged to the
    // previous world. The cost is one re-resolve per (class, name) per raid, the exact
    // pre-memo behaviour; the two caches are ~6000 and ~m entries, so the rebuild is
    // bounded by the type universe, not by per-frame traffic.
    //
    // resolve_class and resolve_image are deliberately NOT cleared here: their keys are
    // image/name strings and their values are NON-generic metadata classes / images,
    // which the runtime never frees, so they cannot hand back a stale pointer.
    inline void clear_metadata_memos() noexcept {
        {
            // O(1) on the game thread: swap the live cache into a local so the live
            // map is empty the instant the swap returns -- resolve_field then misses
            // and re-resolves instead of returning a freed generic class's stale
            // entry (the case-16 fix). The O(n) node destructor runs on the
            // class-init consumer thread via il2cpp::defer_destroy.
            FieldCache retired;
            {
                std::lock_guard<std::mutex> lock(metadata_cache_mutex());
                field_cache().swap(retired);
            }
            il2cpp::defer_destroy(std::move(retired));
        }
        {
            MethodCache retired;
            {
                std::lock_guard<std::mutex> lock(method_cache_mutex());
                method_cache().swap(retired);
            }
            il2cpp::defer_destroy(std::move(retired));
        }
    }

    inline Il2CppImage* resolve_image(const char* name) {
        // The three resolvers below are the ones worth measuring. This header's own
        // FPS-collapse note says the unmemoised forms were "the likeliest cause of
        // the observed FPS collapse", all three were memoised on 2026-10-01, and
        // until now there was no way to check whether that helped -- it was argued
        // from the source. These three zones are how you check it: profile with a
        // client attached, read the aggregate for each, and the memo is confirmed
        // or refuted by number rather than by argument.
        TA_ZONE_N("il2utils::resolve_image");
        static std::unordered_map<std::string, Il2CppImage*> cache;
        {
            std::lock_guard<std::mutex> lock(metadata_cache_mutex());
            if (const auto it = cache.find(name); it != cache.end())
                return it->second;
        }
        {
            // The cold (miss) path is a linear scan of every assembly with a
            // std::string built per image name; the memoised hit above is cheap.
            // Split them so a profile can tell a hit from a miss. The block scope
            // matters: TA_ZONE_N declares `ta_zone`, so a second one in the same
            // scope as the function-level zone above would be a C2374.
            TA_ZONE_N("il2utils::resolve_image::miss");
            // Unity 6 (1.3.5.x) encrypts GameAssembly's executable sections until
            // the game's own IL2CPP init decrypts them, so calling
            // il2cpp_domain_assembly_open before then raises ILLEGAL_INSTRUCTION
            // (0xC000001D) at the thunk. The boot-path first resolve hit this once
            // the be_stage flow moved the mod earlier relative to the game's init
            // (Unity window present in 0 ms, decrypt still in progress). Wait,
            // bounded, for the code to decrypt before the first call. The probe is
            // one entropy read over ~4 KB and the wait only ever engages on the
            // boot thread: no per-frame hook runs before unity::init() completes,
            // and the export stays decrypted for the rest of the process.
            //
            // This domain wait is the specialised legacy form of the general
            // per-symbol decrypt gate: il2cpp_offsets::resolve_profile_symbol now
            // waits for every `code` symbol at boot, and il2cpp::domain_assembly_open_locked
            // is implemented on il2cpp_offsets::code_callable. Keep this wait: it
            // is correct, and it names the domain-open lock for resolve_image.
            constexpr DWORD kDomainUnlockTimeoutMs = 120000;
            const DWORD domain_wait_started = GetTickCount();
            while (il2cpp::domain_assembly_open_locked())
            {
                const DWORD elapsed = GetTickCount() - domain_wait_started;
                if (elapsed > kDomainUnlockTimeoutMs)
                {
                    logger::warn(std::string("resolve_image: il2cpp_domain_assembly_open "
                        "stayed encrypted; returning null for ") + name);
                    return nullptr;
                }
                // The lock IS "still ciphertext" (domain_assembly_open_locked is
                // !code_callable). Subscribe to the single decrypt-ready signal
                // instead of a blind 50 ms sleep; when it fires the thunk is
                // plaintext and the loop re-checks. Bounded, fail-closed.
                if (il2cpp_offsets::wait_for_decrypt_signal(kDomainUnlockTimeoutMs - elapsed))
                    break;
            }
            // The decrypt wait above guarantees the thunk is plaintext, but
            // plaintext is not the same as ready: the game decrypts first and
            // builds the domain/assembly table a moment later on its own thread.
            // On the boot thread we can arrive while that table is still empty,
            // so il2cpp_domain_assembly_open returns null for a real assembly.
            // Retry the lookup for a bounded window (boot only) instead of
            // turning a transient not-ready-yet into a permanent resolve
            // failure. Successes are memoised, so a retry re-runs only the
            // names that actually missed.
            constexpr DWORD kDomainReadyTimeoutMs = 30000;
            const DWORD ready_wait_started = GetTickCount();
            const Il2CppAssembly* assembly = nullptr;
            for (;;)
            {
                assembly = il2cpp::il2cpp_domain_assembly_open(nullptr, name);
                if (assembly && assembly->image)
                    break;
                if (!il2cpp_offsets::boot_resolve()
                    || GetTickCount() - ready_wait_started > kDomainReadyTimeoutMs)
                {
                    logger::warn(std::string("resolve_image FAILED: ") + name);
                    return nullptr;
                }
                // The thunk is plaintext now (the wait above); the retry is for the
                // domain/assembly table to be built, a different observable that lags
                // decrypt. Subscribe before the signal fires, then keep the 50 ms
                // cadence so the ready-poll never busy-spins.
                il2cpp_offsets::wait_decrypt_ready_or_sleep(50);
            }
            {
                std::lock_guard<std::mutex> lock(metadata_cache_mutex());
                cache.emplace(name, assembly->image);
                return assembly->image;
            }
        }
    }

    inline const Il2CppClass* resolve_class_nested(const Il2CppClass* parent, const char* name) {
        if (!parent)
        {
            logger::warn(std::string("resolve_class_nested FAILED (null parent): ") + name);
            return nullptr;
        }
        void* iter = nullptr;
        Il2CppClass* nested = nullptr;
        while ((nested = il2cpp::il2cpp_class_get_nested_types(const_cast<Il2CppClass*>(parent), &iter)) != nullptr)
        {
            if (nested->name && strcmp(nested->name, name) == 0)
            {
                return nested;
            }
        }
        logger::warn(std::string("resolve_class_nested FAILED: ") + (parent->name ? parent->name : "?") + "::" + name);
        return nullptr;
    }

    inline const Il2CppClass* resolve_class(const Il2CppImage* image, const char* namespaze, const char* name) {
        TA_ZONE_N("il2utils::resolve_class");
        if (!image)
        {
            logger::warn(std::string("resolve_class FAILED (null image): ") + namespaze + "." + name);
            return nullptr;
        }
        // See the metadata memo note above. il2cpp_class_from_name is a linear scan
        // of the image's type table, which is the single most expensive resolver in
        // this header.
        static std::unordered_map<detail::ClassKey, const Il2CppClass*, detail::ClassKeyHash> cache;
        detail::ClassKey key;
        const bool memoisable = key.assign(image, namespaze, name);
        if (memoisable)
        {
            std::lock_guard<std::mutex> lock(metadata_cache_mutex());
            if (const auto it = cache.find(key); it != cache.end()) {
                return it->second;
            }
        }
        {
            // The cold (miss) path is il2cpp_class_from_name, a linear scan of the
            // image's type table and the most expensive resolver in this header. The
            // memoised hit above is cheap; split so a profile tells them apart. The
            // block scope matters: TA_ZONE_N declares `ta_zone`, so a second one in
            // the same scope as the function-level zone above would be a C2374.
            TA_ZONE_N("il2utils::resolve_class::miss");
            const Il2CppClass* cls = il2cpp::il2cpp_class_from_name(image, namespaze, name);
            if (cls && memoisable)
            {
                std::lock_guard<std::mutex> lock(metadata_cache_mutex());
                cache.emplace(key, cls);
            }
            return cls;
        }
    }

    // See the metadata memo note above. il2cpp_class_get_field_from_name is a
    // string-compare scan of the class's field table, and resolve_field walks the
    // inheritance chain doing that once per class -- so a field declared on a base
    // type costs a scan of every class from the leaf up to it. That put an
    // unmemoised O(fields x depth) walk on a PER-FRAME path at
    // common_hooks.cpp:96 (hk_tarkov_application_update), and there are 138 call
    // sites for this function.
    //
    // resolve_image and resolve_class were memoised for exactly this reason (see
    // the note above, and the FPS-collapse note in it) and resolve_field was
    // missed. WorldModule.cpp:509-513 was already hand-rolling the same idea with
    // a `memory_field_resolved` bool, which is the precedent for doing it once
    // here instead of 138 times.
    //
    // Only SUCCESSES are cached, for the reason given above: a miss can be a
    // "not initialised yet" state that would resolve later.
    //
    // The key is il2utils::detail::MetaKey, which copies the name's CONTENT and
    // allocates nothing. It replaced a std::string built from two to_string
    // calls plus a concatenation on every one of the 14,022,703 calls measured
    // on 2026-10-09; see il2cpp/meta_key.h for why the name must not be keyed
    // by pointer, and for the live .c_str() call site that proves it.
    inline FieldInfo* resolve_field(const Il2CppClass* clazz, const char* name) {
        TA_ZONE_N("il2utils::resolve_field");
        if (!clazz || !name)
            return nullptr;

        // Key on the class we STARTED from, not the one the field was found on.
        // The answer depends on where the walk began: the same field name can
        // resolve from a leaf to one FieldInfo and from a base to another, or not
        // resolve at all from a sibling.
        detail::MetaKey key;
        const bool memoisable = key.assign(clazz, 0, name);

        if (memoisable) {
            std::lock_guard<std::mutex> lock(metadata_cache_mutex());
            if (const auto it = field_cache().find(key); it != field_cache().end()) {
                return it->second;
            }
        }

        // Walk inheritance: ConditionVisitPlace.target lives on ConditionOneTarget,
        // not the leaf class.
        for (const Il2CppClass* current = clazz; current; current = current->parent)
        {
            // Observe only: il2cpp_class_get_field_from_name primes the class through
            // Class::Init, whose recursive parent init faults (0x5D9121) on a parent
            // freed to GC poison (-1) mid-raid. Gate on `initialized` and stop the
            // walk (retry later) rather than drive it, so the loop never steps onto a
            // possibly-freed parent.
            if (!il2cpp::il2cpp_class_initialized(current))
                return nullptr;

            if (FieldInfo* field = il2cpp::il2cpp_class_get_field_from_name(
                    const_cast<Il2CppClass*>(current), name))
            {
                // Re-reads nothing; the key is a value, so emplacing it is safe
                // even though `field` was found on a base class.
                if (memoisable) {
                    std::lock_guard<std::mutex> lock(metadata_cache_mutex());
                    field_cache().emplace(key, field);
                }
                return field;
            }
        }
        return nullptr;
    }

    // resolve_field for a class the caller has PROVEN is initialized -- the caller
    // holds a live, validated instance of it (see il2cpp::il2cpp_class_get_field_from_name_trusted).
    // Observe-only, never forces Class::Init: the walk stops at the first class whose
    // `initialized` bit is not observed, so it never steps onto a possibly-freed parent
    // (the 0x5D9121 fault path). It is NOT memoised: it exists for the exfil/transit
    // collection's slow (1 s / 2 s) clock, where a walk of a sealed controller's tiny
    // field table is cheaper than the memo table's lock, and where the caller must
    // re-read the field VALUE (not the FieldInfo) every pass anyway.
    inline FieldInfo* resolve_field_trusted(const Il2CppClass* clazz, const char* name) {
        if (!clazz || !name)
            return nullptr;
        for (const Il2CppClass* current = clazz; current; current = current->parent)
        {
            if (!il2cpp::il2cpp_class_initialized_observe(current))
                return nullptr;
            if (FieldInfo* field = il2cpp::il2cpp_class_get_field_from_name_trusted(
                    const_cast<Il2CppClass*>(current), name)) {
                return field;
            }
        }
        return nullptr;
    }

    // Same argument as resolve_field above, applied to methods, and it was the last of
    // the three resolvers left unmemoised. il2cpp_class_get_method_from_name is a
    // string-compare scan of the class's method table, and the ESP skeleton path called
    // it through here on a per-frame basis: esp_bones::get_player_body asks for
    // "get_PlayerBody" and get_bifacial_pos asks for "get_position", both of which are
    // reached roughly 20x per player per tick (once per bone link, and the box-visibility
    // path rebuilds the whole bone map a second time -- see EspModule.cpp:5253-5254 and
    // :5273-5274). A managed MethodInfo's methodPointer is fixed for the process
    // lifetime, exactly as the FieldInfo offsets above are.
    //
    // Keyed on (class, name, arg_count) INCLUDING the arity, which resolve_field does not
    // need. "get_position" and similar names are overloaded across arity in IL2CPP, and
    // a key that omitted arg_count would hand one overload's pointer to a caller that
    // asked for another -- a crash, not a stale value.
    //
    // Only successes are cached, for the reason given above: a miss can be a
    // "not initialised yet" state that would resolve later.
    //
    // Allocation-free key, as in resolve_field. This is the larger of the two by
    // call count: 22,114,149 calls / 4.916 s measured 2026-10-09, all hits.
    inline const MethodInfo* resolve_method(const Il2CppClass* clazz, const char* name, int arg_count) {
        TA_ZONE_N("il2utils::resolve_method");
        if (!clazz || !name)
            return nullptr;

        detail::MetaKey key;
        const bool memoisable = key.assign(clazz, arg_count, name);

        if (memoisable) {
            // method_cache_mutex, NOT metadata_cache_mutex -- see the note on it.
            std::lock_guard<std::mutex> lock(method_cache_mutex());
            if (const auto it = method_cache().find(key); it != method_cache().end()) {
                return it->second;
            }
        }

        const MethodInfo* m = il2cpp::il2cpp_class_get_method_from_name(
            const_cast<Il2CppClass*>(clazz), name, arg_count);
        if (m) {
            if (memoisable)
            {
                std::lock_guard<std::mutex> lock(method_cache_mutex());
                method_cache().emplace(key, m);
            }
        }
        return m;
    }

    // set_static_field() was removed here: it had no callers anywhere in either
    // project. It also had no null check on the FieldInfo that resolve_field()
    // returns, so a renamed field would have been written through a null
    // pointer. get_static_field() below is the same hazard and is now tri-state.

    // The result of a static-field read. Tri-state, and NAMED rather than
    // std::optional, because the failure this guards is a game update renaming a
    // field -- and for T = bool the two non-present states must not collapse into
    // "false".
    //
    // std::optional<bool> was rejected deliberately: `if (opt)` tests has_value,
    // not the contained value, so `if (opt)` meaning "the field is true" is a
    // silent, plausible mistake. This file has already produced three variants of
    // that bug -- `InfoDrawValue`'s shared default id, the -1 sentinel in
    // eft_api.h's packet_consistent, and SelectValue's clamp -- so the reply
    // spells its states out.
    template <typename T>
    struct StaticField {
        enum class State : unsigned char {
            Present,      // resolved, and .value holds the field's value
            FieldMissing, // the field does not exist on this build
            NoClass,      // the caller passed no class, so nothing could be looked up
        };

        State state = State::NoClass;
        T value{};

        bool present() const { return state == State::Present; }
        explicit operator bool() const { return present(); }

        // What a caller should do when the field is not there. Deliberately not a
        // silent default: see the note at the two call sites, where the correct
        // action differs (keep the last known value vs abandon the operation).
        bool usable() const { return present(); }
    };

    // A one-shot warn per (class, field), so a missing field on a per-frame path
    // cannot turn into 60 file writes a second. Without this the null check would
    // be free and the logging would not be -- logger::warn writes and flushes.
    inline void warn_static_field_once(const char* clazz_name, const char* field,
        const char* why) {
        static std::mutex m;
        static std::unordered_map<std::string, bool> already_warned;
        const std::string key = std::string(clazz_name ? clazz_name : "?")
            + "::" + (field ? field : "?") + "::" + why;
        {
            std::lock_guard<std::mutex> lock(m);
            if (already_warned.count(key))
                return;
            already_warned.emplace(key, true);
        }
        logger::warn(std::string("get_static_field: ") + why + " for "
            + (clazz_name ? clazz_name : "?") + "::" + (field ? field : "?")
            + " -- this is a game update renaming it; the mod will keep working,"
            " but whatever read it will not. Reported once.");
    }

    // One-shot WARN for an out-of-bounds field WRITE. Same throttle contract as
    // warn_static_field_once: logger::warn writes and flushes, so a wild write on
    // a per-frame path must be reported once, not 60 times a second. Keyed on
    // (class, field, offset, instance) so a distinct wild offset still surfaces
    // once rather than being swallowed by an earlier, different offset's report.
    //
    // The message is the exact `set-field: out-of-bounds write ...` line the
    // diagnostics grep for, so a stale/hardcoded offset or a field resolved
    // against the wrong object is greppable by hand rather than by guess.
    inline void warn_oob_field_write_once(const char* clazz_name, const char* field,
        int32_t offset, const void* instance) {
        static std::mutex m;
        static std::unordered_map<std::string, bool> already_warned;
        const std::string key = std::string(clazz_name ? clazz_name : "?")
            + "::" + (field ? field : "?")
            + "@off" + std::to_string(offset)
            + (instance ? ("@0x" + std::to_string(reinterpret_cast<uintptr_t>(instance))) : "");
        {
            std::lock_guard<std::mutex> lock(m);
            if (already_warned.count(key))
                return;
            already_warned.emplace(key, true);
        }
        std::ostringstream msg;
        msg << "set-field: out-of-bounds write klass=" << (clazz_name ? clazz_name : "?")
            << " obj=0x" << std::hex << reinterpret_cast<uintptr_t>(instance)
            << " offset=0x" << std::hex << static_cast<uint32_t>(offset);
        logger::warn(msg.str());
    }

    template <typename T>
    StaticField<T> get_static_field(const Il2CppClass* clazz, const char* name) {
        StaticField<T> out;
        if (!clazz) {
            out.state = StaticField<T>::State::NoClass;
            return out;
        }
        FieldInfo* field = resolve_field(clazz, name);
        if (!field) {
            out.state = StaticField<T>::State::FieldMissing;
            warn_static_field_once(clazz->name, name, "field not found");
            return out;
        }
        // Value-initialised before the call. The previous `T value;` was default-
        // INITIALISED, so for T = Il2CppObject* it was an indeterminate pointer,
        // and a failed read handed that straight to a game method.
        T value{};
        il2cpp::il2cpp_field_static_get_value(field, static_cast<PVOID>(&value));
        out.state = StaticField<T>::State::Present;
        out.value = value;
        return out;
    }

    // Every managed method's native signature ends in a hidden trailing
    // MethodInfo* (the `const MethodInfo* method` parameter of the il2cpp-
    // generated C). Game callers always supply it. A caller that omits it
    // leaves that register/stack slot as a leftover, and any callee that is --
    // or tail-reaches, e.g. through BSG's tracked-store barrier -- a
    // shared-generic wrapper dereferences the leftover as its own MethodInfo*.
    // Crash of 2026-10-08: call through a bare methodPointer into
    // BotGroupEnemyInfo::.ctor; the ctor's tracked _botGroup store landed in
    // Dictionary<object,object>::Add's wrapper, which read garbage r9
    // ([r9+0x20]=0x1C) and AV'd reading 0xDC. The checked wrappers in
    // Il2CppObjectInstance.h build the call type through this trait so the
    // resolved MethodInfo* is always the last argument.
    template <typename T> struct with_methodinfo;
    template <typename Ret, typename... A>
    struct with_methodinfo<Ret(*)(A...)> {
        using type = Ret(*)(A..., const MethodInfo*);
    };
    template <typename T>
    using with_methodinfo_t = typename with_methodinfo<T>::type;

    template <typename T>
    struct has_method_info {
        template <typename Ret, typename... A>
        static constexpr auto detect(Ret (*)(A...)) {
            if constexpr (sizeof...(A) == 0)
                return std::false_type{};
            else
                return std::integral_constant<bool, std::is_same_v<
                    std::tuple_element_t<sizeof...(A) - 1, std::tuple<A...>>,
                    const MethodInfo*>>{};
        }
        static constexpr std::false_type detect(...) { return {}; }
        static constexpr bool value = decltype(detect(std::declval<T>()))::value;
    };

    // Number of parameters in a function-pointer type. The hook helpers use it to
    // compare the caller's hook signature against the method's native arity
    // ([this] + parameters_count + the hidden trailing MethodInfo*) and log a
    // clear diagnostic when the two disagree -- the wrong-arity shape that ate
    // every shot (see hook_resolved_method).
    template <typename T>
    struct function_arity : std::integral_constant<std::size_t, 0> {};
    template <typename Ret, typename... A>
    struct function_arity<Ret(*)(A...)> : std::integral_constant<std::size_t, sizeof...(A)> {};
    template <typename T>
    inline constexpr std::size_t function_arity_v = function_arity<T>::value;

    template <typename T>
    class resolved_method {
      public:
        resolved_method() = default;
        template <typename U, std::enable_if_t<
            std::is_same_v<U, T> || std::is_same_v<U, with_methodinfo_t<T>>, int> = 0>
        resolved_method(U pointer, const MethodInfo* method_info) noexcept
            : pointer_(reinterpret_cast<T>(pointer)), method_info_(method_info) {}

        template <typename... Args>
        decltype(auto) operator()(Args&&... args) const {
            if constexpr (has_method_info<T>::value) {
                return pointer_(std::forward<Args>(args)...);
            } else {
                return reinterpret_cast<with_methodinfo_t<T>>(pointer_)(
                    std::forward<Args>(args)..., method_info_);
            }
        }

        // Raw conversion is for API/hook boundaries; it drops automatic MethodInfo* forwarding.
        constexpr operator T() const noexcept { return pointer_; }
        constexpr T get() const noexcept { return pointer_; }

      private:
        T pointer_ = nullptr;
        const MethodInfo* method_info_ = nullptr;
    };

    // Bind an already-resolved (possibly cached) MethodInfo* for direct calls,
    // preserving the hidden trailing MethodInfo* that shared-generic bodies read
    // under Unity 6 full generic sharing. A null MethodInfo or null methodPointer
    // yields an empty adapter; callers keep their existing null checks.
    template <typename T>
    resolved_method<T> bind_method(const MethodInfo* m) noexcept {
        if (!m || !m->methodPointer) return {};
        return resolved_method<T>(
            reinterpret_cast<T>(reinterpret_cast<uintptr_t>(m->methodPointer)), m);
    }

    // log_fail=false for optional/legacy APIs that are expected to miss on some game versions.
    // allow_any_argc: when true (default), fall back to argc=-1. Disable for overloaded names
    // like ConditionProgressChecker.Test (0-arg vs object) — wrong arity crashes Unity.
    // mi_out: when non-null, receives the MethodInfo* for callers that intentionally need
    // the raw pointer. Ordinary auto/get_method calls retain it in resolved_method.
    template <typename T>
    resolved_method<T> get_method(const Il2CppClass* clazz, const char* name, const int args,
        bool log_fail = true, bool allow_any_argc = true, const MethodInfo** mi_out = nullptr) {
        if (!clazz)
        {
            if (log_fail)
                logger::warn(std::string("get_method FAILED (null class): ") + name);
            return {};
        }

        // Exact argc first, then optional -1 (any) — Unity overloads vary by version.
        const MethodInfo* method = resolve_method(clazz, name, args);
        if ((!method || !method->methodPointer) && allow_any_argc && args != -1)
            method = resolve_method(clazz, name, -1);

        if (!method || !method->methodPointer)
        {
            if (log_fail)
            {
                logger::warn(std::string("get_method FAILED: ")
                    + (clazz->name ? clazz->name : "?") + "::" + name
                    + " args=" + std::to_string(args));
            }
            return {};
        }
        // Reject wrong overload when caller asked for exact argc (e.g. Test/0 vs Test/1).
        if (!allow_any_argc && args >= 0 && method->parameters_count != static_cast<uint8_t>(args))
            return {};

        if (mi_out)
            *mi_out = method;
        return resolved_method<T>{static_cast<T>(method->methodPointer), method};
    }

    // Resolve a method by name + arg count, then filter to the overload whose
    // parameter at `param_index` has the exact Il2CppTypeEnum `param_type`.
    //
    // il2cpp_class_get_method_from_name matches name + parameter COUNT only and
    // returns the FIRST match in method-table order; it never inspects parameter
    // TYPES (disassembly of its Unity 6 body, e.g. 135048914 at 0x5D6CA0,
    // confirms the loop compares only [m+0x18] name and [m+0x52] parameters_count).
    // That is fatal for UnityEngine.Object.FindObjectsByType, whose 1-arg overloads
    //   T[]        FindObjectsByType(FindObjectsInactive)   (IL2CPP_TYPE_VALUETYPE)
    //   T[]        FindObjectsByType(FindObjectsSortMode)   (IL2CPP_TYPE_VALUETYPE)
    //   Object[]   FindObjectsByType(Type)                  (IL2CPP_TYPE_CLASS)
    // share the name AND the arity (and FindObjectsOfType is the same shape with
    // T[] FindObjectsOfType(bool) as IL2CPP_TYPE_BOOLEAN). A bare name+count pick
    // can therefore hand back a generic overload that is then called as (Type),
    // leaving a garbage trailing MethodInfo* / argument -- the 0xFFFFFFFFFFFFFFFF
    // read behind the 135048914 ESP scene-search crash. Filtering the FIRST
    // parameter to IL2CPP_TYPE_CLASS selects only the System.Type overload; the
    // enum/bool generic overloads are VALUETYPE/BOOLEAN and can never match.
    template <typename T>
    resolved_method<T> get_method_by_param(const Il2CppClass* clazz, const char* name,
        const int args, const int param_index, const Il2CppTypeEnum param_type,
        bool log_fail = true) {
        if (!clazz) {
            if (log_fail)
                logger::warn(std::string("get_method_by_param FAILED (null class): ") + name);
            return {};
        }

        const MethodInfo** methods = il2cpp::il2cpp_class_methods(clazz);
        if (!methods) {
            if (log_fail)
                logger::warn(std::string("get_method_by_param FAILED (no method table): ")
                    + (clazz->name ? clazz->name : "?") + "::" + name);
            return {};
        }

        for (uint16_t i = 0; i < clazz->method_count; ++i) {
            const MethodInfo* m = methods[i];
            if (!m || !m->methodPointer || !m->name) continue;
            if (std::strcmp(m->name, name) != 0) continue;
            if (m->parameters_count != static_cast<uint8_t>(args)) continue;
            const Il2CppType** params = m->parameters;
            if (!params || param_index < 0 || param_index >= m->parameters_count) continue;
            const Il2CppType* pt = params[param_index];
            if (!pt || pt->type != param_type) continue;
            return resolved_method<T>{static_cast<T>(m->methodPointer), m};
        }

        if (log_fail)
            logger::warn(std::string("get_method_by_param FAILED: ")
                + (clazz->name ? clazz->name : "?") + "::" + name
                + " args=" + std::to_string(args)
                + " param" + std::to_string(param_index)
                + "!=" + std::to_string(static_cast<int>(param_type)));
        return {};
    }

    // Registry of active inline hooks. Replaces the old detours hook_log so that
    // unhook_method can reset the exact InlineHook it created (safetyhook has no
    // global detach-by-target API, so we must keep the hook objects alive).
    //
    // NAMED namespace + C++17 inline variables, NOT an anonymous namespace. The
    // hook_method/unhook_method templates are inline external-linkage functions,
    // so COMDAT/ICF may bind one template instantiation to a copy emitted from a
    // different translation unit. With a TU-local (anonymous-namespace) registry,
    // that copy pushed into its own TU's vector while unhook_method searched
    // another TU's vector: the target stayed patched after unhook, and the next
    // hook trampoline jumped back into the hook (semi_god::hook_kill stack
    // overflow). Inline variables give one program-wide registry.
    namespace hook_state {
        struct ActiveHook
        {
            const void* target = nullptr; // Il2Cpp method being hooked
            void* hook = nullptr;         // hook / destination function
            void* original = nullptr;     // trampoline that resumes the original function
            SafetyHookInline hook_obj;    // owns the inline hook (auto-resets on destruction)
        };

        inline std::vector<ActiveHook> registry;
        inline std::mutex mutex;

        // Locate a live hook matching a target method + destination. Returns registry.end() if not found.
        // inline because this header may be included by several translation units.
        // Returns an iterator (not a pointer) so the caller can erase directly without comparing ActiveHook
        // structs, which have no operator== (the InlineHook member is not comparable).
        inline std::vector<ActiveHook>::iterator find(const void* target, void* hook) {
            std::lock_guard<std::mutex> lock(mutex);
            for (auto it = registry.begin(); it != registry.end(); ++it)
            {
                if (it->target == target && it->hook == hook)
                    return it;
            }
            return registry.end();
        }
    } // namespace hook_state

    // The last parameter is the ADDRESS of the caller's trampoline slot, and the `T2*` plus the
    // static_assert are what make that a compile-time fact instead of a convention to remember.
    //
    // This was a confirmed crash, not a style point. The body ends with
    //
    //     *reinterpret_cast<void**>(original) = trampoline;
    //
    // which dereferences it. Pass `&o_foo` and `original` is the caller's address, so the store
    // lands in the variable — intended. Pass a bare `o_foo` and `original` is the function
    // pointer's VALUE, which is nullptr on first install; the store then becomes a write to
    // address 0. reinterpret_cast<void*> of a function pointer is legal on x64 (same size and
    // alignment), so nothing warned at compile time and it faulted at runtime instead:
    // EXCEPTION_ACCESS_VIOLATION, write, 0x0 — see module/production_panel_probe.h.
    //
    // WHY `T2*` AND NOT `T2`. Deduction is what rejects the bare form, and the shapes differ:
    //
    //   parameter T2*     &o_foo : sig**  ->  T2 = sig*  -> is_pointer  -> ok
    //                      o_foo  : sig*   ->  T2 = sig   -> NOT pointer -> assert fires
    //
    //   parameter T2      &o_foo : sig**  ->  T2 = sig** -> is_pointer  -> ok
    //                      o_foo  : sig*   ->  T2 = sig*  -> is_pointer  -> ok  <-- DOES NOT CATCH IT
    //
    // With the parameter by value both arguments deduce to a pointer, so a static_assert on
    // is_pointer_v<T2> passes for the exact call that crashes. The extra `*` is what forces T2 to
    // be the pointee, and therefore what makes "did the caller write &?" observable to the
    // compiler. Verified by compiling both shapes against bare and & arguments; the by-value pair
    // compiles clean, the T2* pair rejects only the bare one.
    //
    // WHY NOT `T2&`. `&o_foo` is a prvalue, and a non-const lvalue reference cannot bind to it, so
    // taking the parameter by reference fails to compile at all 50 correct call sites in the tree.
    // That was tried and reverted; `T2*` binds the prvalue by value and has the discrimination.
    // Shared install tail for hook_method and hook_method_by_param. The resolver
    // (name+argc, or name+argc+param-type) has already picked the MethodInfo; this
    // only creates the inline hook, records it for unhook, and stores the trampoline.
    template <typename T, typename T2>
    void hook_resolved_method(const char* class_name, const char* name, const MethodInfo* method,
        T hook, T2* original) {
        static_assert(std::is_pointer_v<T2>,
            "hook_method/hook_method_by_param: the trampoline slot must be passed as its ADDRESS, "
            "e.g. &o_foo. A bare function pointer is dereferenced here and writes through nullptr "
            "on first install.");
        if (!method)
        {
            logger::warn(std::string("hook_method FAILED (null method): ") + class_name + "::" + name);
            return;
        }
        if (!method->methodPointer)
        {
            logger::warn(std::string("hook_method FAILED (null methodPointer): ") + class_name + "::" + name);
            return;
        }

        // ARITY VERIFICATION (a verification layer, not an install gate). The native
        // methodPointer ABI is [this] + parameters_count + the hidden trailing
        // MethodInfo*. Whether that trailing argument is LOAD-BEARING depends on the
        // body: a SHARED-GENERIC body recovers its generic context (rgctx) from it, so
        // a hook signature that dropped it hands the body leftover garbage -- the
        // wrong-arity shape that dropped the trailing MethodInfo* from
        // InitiateShot/Shot.Tick and ate every shot (2026-11-28). A plain non-generic
        // body ignores the argument, so its shorter hook signature is already correct
        // and must NOT warn: there, adding the MethodInfo* is harmless, not required.
        //
        // The hook is still installed either way (refusing to install would be a
        // behaviour change). The diagnostic surfaces the latent ABI bug only where it
        // is one -- for the shared-generic body, where omitting the arg is a crash.
        const bool needs_rgctx = method_has_trailing_rgctx(method);
        if (needs_rgctx)
        {
            constexpr uint32_t kMethodAttributeStatic = 0x0010; // ECMA-335 MethodAttributes.Static
            const bool is_static = (method->flags & kMethodAttributeStatic) != 0;
            const std::size_t expected_arity =
                (is_static ? 0 : 1) + method->parameters_count + 1 /* trailing MethodInfo* */;
            const std::size_t declared_arity = function_arity_v<T>;
            if (declared_arity != expected_arity)
            {
                logger::warn(
                    std::string("hook_method arity mismatch: ") + class_name + "::" + name
                    + " expects " + std::to_string(expected_arity)
                    + " args (this=" + (is_static ? "0" : "1")
                    + ", managed=" + std::to_string(static_cast<int>(method->parameters_count))
                    + ", trailing MethodInfo*=1)"
                    + " but the hook signature declares " + std::to_string(declared_arity)
                    + ". A shared-generic body reads its rgctx from the trailing MethodInfo*; "
                    + "omitting it is a crash, not a warning.");
            }
        }

        auto created = safetyhook::InlineHook::create(method->methodPointer, hook);
        if (!created)
        {
            logger::warn(std::string("hook_method FAILED (inline hook): ") + class_name + "::" + name);
            return;
        }
        SafetyHookInline& hook_obj = created.value();

        // Capture the trampoline that resumes the original function before moving the InlineHook away.
        const uintptr_t trampoline = reinterpret_cast<uintptr_t>(hook_obj.original<T>());

        hook_state::ActiveHook entry;
        entry.target = method->methodPointer;
        entry.hook = hook;
        entry.original = reinterpret_cast<void*>(trampoline);
        entry.hook_obj = std::move(hook_obj);
        {
            std::lock_guard<std::mutex> lock(hook_state::mutex);
            hook_state::registry.push_back(std::move(entry));
        }

        // 'original' now points to the trampoline that resumes the original function.
        *reinterpret_cast<void**>(original) = reinterpret_cast<void*>(trampoline);
    }

    template <typename T, typename T2>
    void hook_method(const Il2CppClass* clazz, const char* name, const int args, T hook, T2* original) {
        const char* class_name = (clazz && clazz->name) ? clazz->name : "(null class)";
        if (!clazz)
        {
            logger::warn(std::string("hook_method FAILED (null class): ") + class_name + "::" + name);
            return;
        }
        hook_resolved_method(class_name, name, resolve_method(clazz, name, args), hook, original);
    }

    // hook_method for overloaded names. resolve_method(name, args) matches name +
    // parameter COUNT only and returns the FIRST match in method-table order; it
    // never inspects parameter TYPES, so a name shared by several same-arity
    // overloads can hand back the wrong one (the same hazard get_method_by_param
    // documents above). This resolves by name + arg count and then selects the
    // overload whose parameter at `param_index` has the exact Il2CppTypeEnum.
    template <typename T, typename T2>
    void hook_method_by_param(const Il2CppClass* clazz, const char* name, const int args,
        const int param_index, const Il2CppTypeEnum param_type, T hook, T2* original) {
        const char* class_name = (clazz && clazz->name) ? clazz->name : "(null class)";
        if (!clazz)
        {
            logger::warn(std::string("hook_method_by_param FAILED (null class): ") + class_name + "::" + name);
            return;
        }

        const MethodInfo** methods = il2cpp::il2cpp_class_methods(clazz);
        if (!methods)
        {
            logger::warn(std::string("hook_method_by_param FAILED (no method table): ")
                + class_name + "::" + name);
            return;
        }

        for (uint16_t i = 0; i < clazz->method_count; ++i)
        {
            const MethodInfo* m = methods[i];
            if (!m || !m->methodPointer || !m->name) continue;
            if (std::strcmp(m->name, name) != 0) continue;
            if (m->parameters_count != static_cast<uint8_t>(args)) continue;
            const Il2CppType** params = m->parameters;
            if (!params || param_index < 0 || param_index >= m->parameters_count) continue;
            const Il2CppType* pt = params[param_index];
            if (!pt || pt->type != param_type) continue;
            hook_resolved_method(class_name, name, m, hook, original);
            return;
        }

        logger::warn(std::string("hook_method_by_param FAILED: ")
            + class_name + "::" + name
            + " args=" + std::to_string(args)
            + " param" + std::to_string(param_index)
            + "!=" + std::to_string(static_cast<int>(param_type)));
    }

    // Get vtable method pointer from an actual instance of the class.
    // In IL2CPP, the vtable is stored per-object, not in the class metadata.
    // Each Il2CppObject has a "klass" pointer and the vtable follows immediately after.
    // Layout: [Il2CppObject header (16 bytes: monitor + klass)] [vtable array]
    template <typename T>
    T get_vtable_method_from_instance(Il2CppObject* instance, size_t vtable_offset) {
        if (!instance || !instance->klass)
        {
            logger::warn("get_vtable_method_from_instance FAILED (null instance or klass)");
            return nullptr;
        }
        
        // VirtualInvokeData structure: { Il2CppMethodPointer methodPtr; const MethodInfo* method; }
        // On x64, this is 16 bytes total, with methodPtr at offset 0
        constexpr size_t VIRTUAL_INVOKE_DATA_SIZE = 16;
        size_t slot_index = vtable_offset / VIRTUAL_INVOKE_DATA_SIZE;
        
        // The vtable starts right after the Il2CppObject header
        // Il2CppObject is: { union { Il2CppMonitorData* monitor; void* synchronizer_data; }; Il2CppClass* klass; }
        // On x64: 8 bytes (monitor) + 8 bytes (klass) = 16 bytes header
        constexpr size_t OBJECT_HEADER_SIZE = 16;
        
        auto* vtable_array = reinterpret_cast<VirtualInvokeData*>(
            reinterpret_cast<uintptr_t>(instance) + OBJECT_HEADER_SIZE);
        
        if (!vtable_array)
        {
            logger::warn("get_vtable_method_from_instance FAILED (null vtable)");
            return nullptr;
        }
        
        VirtualInvokeData& slot = vtable_array[slot_index];
        Il2CppMethodPointer target_func = slot.methodPtr;
        
        if (!target_func)
        {
            logger::warn("get_vtable_method_from_instance FAILED (null methodPtr at slot " + 
                std::to_string(slot_index) + ")");
            return nullptr;
        }
        
        return reinterpret_cast<T>(target_func);
    }

    // Hook a virtual method by vtable slot offset using an instance to get the actual function pointer.
    template <typename T, typename T2>
    void hook_vtable_method_from_instance(Il2CppObject* instance, size_t vtable_offset, T hook, T2 original) {
        if (!instance)
        {
            logger::warn("hook_vtable_method_from_instance FAILED (null instance)");
            return;
        }
        
        const char* class_name = (instance->klass && instance->klass->name) ? instance->klass->name : "(unknown class)";
        
        Il2CppMethodPointer target_func = get_vtable_method_from_instance<Il2CppMethodPointer>(instance, vtable_offset);
        
        if (!target_func)
        {
            logger::warn(std::string("hook_vtable_method_from_instance FAILED: ") + class_name);
            return;
        }
        
        auto created = safetyhook::InlineHook::create(reinterpret_cast<void*>(target_func), hook);
        if (!created)
        {
            logger::warn(std::string("hook_vtable_method_from_instance FAILED (inline hook): ") + class_name + 
                " slot=" + std::to_string(vtable_offset));
            return;
        }
        SafetyHookInline& hook_obj = created.value();

        const uintptr_t trampoline = reinterpret_cast<uintptr_t>(hook_obj.original<T>());

        hook_state::ActiveHook entry;
        entry.target = reinterpret_cast<const void*>(target_func);
        entry.hook = hook;
        entry.original = reinterpret_cast<void*>(trampoline);
        entry.hook_obj = std::move(hook_obj);
        {
            std::lock_guard<std::mutex> lock(hook_state::mutex);
            hook_state::registry.push_back(std::move(entry));
        }

        *reinterpret_cast<void**>(original) = reinterpret_cast<void*>(trampoline);
    }


    template <typename T, typename T2>
    void unhook_method(const Il2CppClass* clazz, const char* name, const int args, T hook, T2 original) {
        if (!clazz || !original) return;
        const MethodInfo* method = resolve_method(clazz, name, args);
        if (!method || !method->methodPointer) return;

        auto it = hook_state::find(method->methodPointer, hook);
        if (it == hook_state::registry.end()) return;

        // Restoring the original is handled by the InlineHook destructor (auto-reset), which runs
        // synchronously when the entry is erased from the registry.
        std::lock_guard<std::mutex> lock(hook_state::mutex);
        hook_state::registry.erase(it);
    }

    // Install/remove hook only when desired state changes (safe re-toggle).
    template <typename THook, typename TOrig>
    void set_method_hook(const Il2CppClass* clazz, const char* name, const int args,
        THook hook, TOrig* original, bool* installed, const bool want) {
        if (!installed) return;
        if (want == *installed) return;
        if (want)
        {
            *original = nullptr;
            hook_method(clazz, name, args, hook, original);
            *installed = (*original != nullptr);
        }
        else
        {
            if (*installed && *original)
                unhook_method(clazz, name, args, hook, original);
            *original = nullptr;
            *installed = false;
        }
    }


    // -----------------------------------------------------------------------
    // Compiler-generated state machines
    // -----------------------------------------------------------------------
    //
    // C# `async` methods and iterator methods (`yield return`) are both compiled into a nested
    // class named "<MethodName>d__<number>" whose MoveNext is where the body actually lives.
    // Three helpers here, split so the knowledge is stated once:
    //
    //   is_state_machine_class_name  — is this class a state machine at all
    //   find_state_machine_class     — given the DECLARING class, find its nested state machine
    //   resolve_state_machine_movenext — given a state machine class, get its MoveNext
    //
    // hook_async_method is now just find + resolve + hook. The iterator walker in
    // module/hideout_reflection.h uses is_state_machine_class_name and
    // resolve_state_machine_movenext, because it is handed an already-constructed state machine
    // object and only needs to drive it — it must NOT go through find_state_machine_class, which
    // searches a class's nested types and so cannot help when the class is already in hand.

    // True for a compiler-generated state machine class name ("<>OfTypeIterator>d__97`1",
    // "<>c__DisplayClass3_0"). Cheap string test, no metadata access, so it is safe to call on
    // any class name.
    inline bool is_state_machine_class_name(const char* name) {
        if (!name || name[0] != '<') return false;
        return std::strstr(name, ">d__") != nullptr;
    }

    // The state machine class for `method_name`, declared as a nested type of `owner`, or null.
    // When the declaring method is overloaded, `exact_class_name` binds the specific
    // compiler-generated state machine instead of letting sibling overloads race by name.
    //
    // Unity 6 creates the nested-type cache lazily. `il2cpp_runtime_class_init` does
    // not populate it, so enumerate through the exported iterator instead of
    // indexing `owner->nestedTypes` directly.
    inline const Il2CppClass* find_state_machine_class(const Il2CppClass* owner,
        const char* method_name, const char* exact_class_name = nullptr) {
        if (!owner || !method_name) return nullptr;
        if (const MethodInfo* probe = resolve_method(owner, method_name, -1)) {
            if (!probe->methodPointer) return nullptr;
        } else {
            // The declaring method has to exist: without it there is nothing to be a state
            // machine FOR, and a loose name match could bind to an unrelated sibling.
            return nullptr;
        }

        // The probe above already walked the class's method table, so the class is
        // initialized; the iterator below creates the nested-type cache on demand.
        // Never force Class::Init here (its recursive parent walk faults on a
        // GC-freed -1 parent mid-raid).

        if (exact_class_name)
        {
            void* exact_iter = nullptr;
            Il2CppClass* exact_nested = nullptr;
            while ((exact_nested = il2cpp::il2cpp_class_get_nested_types(
                        const_cast<Il2CppClass*>(owner), &exact_iter)) != nullptr) {
                if (exact_nested->name && std::strcmp(exact_nested->name, exact_class_name) == 0)
                    return exact_nested;
            }
            return nullptr;
        }

        // Pass 1, exact "<MethodName>d__": a loose substring would also match siblings
        // such as <RunCharacterSelectionFlow>d__ when hooking "Run".
        const std::string exact_name = std::string("<") + method_name + ">d__";
        void* iter = nullptr;
        Il2CppClass* nested = nullptr;
        while ((nested = il2cpp::il2cpp_class_get_nested_types(
                    const_cast<Il2CppClass*>(owner), &iter)) != nullptr) {
            if (!nested->name) continue;
            if (std::string(nested->name).find(exact_name) != std::string::npos) return nested;
        }

        // Pass 2, fallback to the loose "<MethodName>...d__" substring.
        iter = nullptr;
        while ((nested = il2cpp::il2cpp_class_get_nested_types(
                    const_cast<Il2CppClass*>(owner), &iter)) != nullptr) {
            if (!nested->name) continue;
            const std::string nested_name(nested->name);
            if (nested_name.find(method_name) != std::string::npos
                && is_state_machine_class_name(nested->name))
                return nested;
        }
        return nullptr;
    }

    // MoveNext for a class that is already known to be a state machine, or null.
    //
    // Observe-only: never force Class::Init. Il2CppClass.methods is populated by
    // SetupMethods during the game's own class init, so a class the runtime has not
    // initialised yet simply misses (resolve_method walks the not-yet-built table) and
    // the caller retries. Forcing init here recurses into the parent walk and faults on
    // a GC-freed -1 parent mid-raid.
    inline const MethodInfo* resolve_state_machine_movenext(const Il2CppClass* state_machine_class) {
        if (!is_state_machine_class_name(state_machine_class ? state_machine_class->name : nullptr))
            return nullptr;
        if (!il2cpp::il2cpp_class_initialized(state_machine_class)) return nullptr;
        return resolve_method(state_machine_class, "MoveNext", 0);
    }

    // Hook async methods by targeting the MoveNext method on the generated state machine class.
    // Async methods in IL2CPP use a state machine pattern where the actual execution happens
    // in the MoveNext method of a nested class named like "<MethodName>d__XX".
    //
    // Usage example:
    //   static void (*orig_movenext)(Il2CppObject* stateMachine);
    //   static void hk_movenext(Il2CppObject* stateMachine) { ... }
    //   il2utils::hook_async_method(async_class, "SomeAsyncMethod", 0, hk_movenext, &orig_movenext);
    // Same trampoline-slot contract as hook_method, and for the same reason: this forwards `original`
    // straight through, so a bare function pointer here reaches the store as nullptr. The assert
    // exists so the diagnostic points at this call site rather than at the forward below.
    template <typename T, typename T2>
    void hook_async_method(const Il2CppClass* async_class, const char* method_name, const int args,
        T hook, T2* original, const char* exact_state_machine_name = nullptr) {
        static_assert(std::is_pointer_v<T2>,
            "hook_async_method: the trampoline slot must be passed as its ADDRESS, e.g. &o_foo.");
        if (!async_class || !method_name) return;
        // Observe-only: never force Class::Init. The method table is built by the
        // game's own class init; a class the game has not initialised yet simply
        // fails to resolve and the hook is retried. Forcing init here recurses into
        // the parent walk and faults on a GC-freed -1 parent mid-raid.
        if (!il2cpp::il2cpp_class_initialized(async_class)) return;
        const MethodInfo* method = resolve_method(async_class, method_name, args);
        if (!method || !method->methodPointer)
        {
            logger::warn(std::string("hook_async_method FAILED: ")
                + (async_class->name ? async_class->name : "?") + "::" + method_name);
            return;
        }

        const Il2CppClass* state_machine_class =
            find_state_machine_class(async_class, method_name, exact_state_machine_name);
        if (!state_machine_class)
        {
            logger::warn(std::string("hook_async_method FAILED (no state machine found): ")
                + (async_class->name ? async_class->name : "?") + "::" + method_name);
            return;
        }

        // Hook the MoveNext method on the state machine class (0 arguments)
        hook_method(state_machine_class, "MoveNext", 0, hook, original);
    }

    // ---- deferred hook install (observe-only, never force Class::Init) -------
    //
    // Boot-time hook installation used to rely on il2cpp_class_initialized
    // FORCING Class::Init while boot_resolve() was true. That force -- on a
    // class whose tables the game's two-stage BE decrypt / MetadataCache::Initialize
    // was still half-building -- is the corruption source. These deferred
    // variants replace it: if the class is already initialized they install
    // immediately (identical to the plain hook_*), otherwise they queue the
    // install in il2cpp::pending_resolve and the Class::Init listener runs it the
    // moment the game finishes initializing the class. Callers that already
    // retry (set_method_hook, and per-frame observe gates) must NOT switch to
    // these -- a retry loop would queue one entry per attempt.

    template <typename T, typename T2>
    void hook_method_deferred(const Il2CppClass* clazz, const char* name, const int args, T hook, T2* original) {
        const char* class_name = (clazz && clazz->name) ? clazz->name : "(null class)";
        if (!clazz) {
            logger::warn(std::string("hook_method_deferred FAILED (null class): ") + class_name + "::" + name);
            return;
        }
        if (il2cpp::il2cpp_class_initialized_observe(clazz)) {
            hook_method(clazz, name, args, hook, original);
            return;
        }
        il2cpp::register_pending_resolve(clazz, [clazz, name, args, hook, original]() {
            hook_method(clazz, name, args, hook, original);
        });
    }

    template <typename T, typename T2>
    void hook_method_by_param_deferred(const Il2CppClass* clazz, const char* name, const int args,
        const int param_index, const Il2CppTypeEnum param_type, T hook, T2* original) {
        const char* class_name = (clazz && clazz->name) ? clazz->name : "(null class)";
        if (!clazz) {
            logger::warn(std::string("hook_method_by_param_deferred FAILED (null class): ") + class_name + "::" + name);
            return;
        }
        if (il2cpp::il2cpp_class_initialized_observe(clazz)) {
            hook_method_by_param(clazz, name, args, param_index, param_type, hook, original);
            return;
        }
        il2cpp::register_pending_resolve(clazz, [clazz, name, args, param_index, param_type, hook, original]() {
            hook_method_by_param(clazz, name, args, param_index, param_type, hook, original);
        });
    }

    template <typename T, typename T2>
    void hook_async_method_deferred(const Il2CppClass* async_class, const char* method_name, const int args,
        T hook, T2* original, const char* exact_state_machine_name = nullptr) {
        static_assert(std::is_pointer_v<T2>,
            "hook_async_method_deferred: the trampoline slot must be passed as its ADDRESS, e.g. &o_foo.");
        if (!async_class || !method_name) return;

        // Two-stage observe-only. Stage 1 runs once the DECLARING class is
        // initialized: resolve the method, find its generated state-machine
        // class. Stage 2 (hooking MoveNext) is itself deferred until the
        // state-machine class initializes, which happens when the async method
        // is first invoked -- possibly after boot -- so it must not be gated on
        // boot_resolve.
        auto install_stage1 = [async_class, method_name, args, hook, original, exact_state_machine_name]() {
            const MethodInfo* method = resolve_method(async_class, method_name, args);
            if (!method || !method->methodPointer) {
                logger::warn(std::string("hook_async_method_deferred FAILED: ")
                    + (async_class->name ? async_class->name : "?") + "::" + method_name);
                return;
            }
            const Il2CppClass* state_machine_class =
                find_state_machine_class(async_class, method_name, exact_state_machine_name);
            if (!state_machine_class) {
                logger::warn(std::string("hook_async_method_deferred FAILED (no state machine found): ")
                    + (async_class->name ? async_class->name : "?") + "::" + method_name);
                return;
            }
            hook_method_deferred(state_machine_class, "MoveNext", 0, hook, original);
        };

        if (il2cpp::il2cpp_class_initialized_observe(async_class)) {
            install_stage1();
            return;
        }
        il2cpp::register_pending_resolve(async_class, std::move(install_stage1));
    }

    // Generic defer for NON-hook resolutions (get_method caches, field-offset
    // caches): run `fn` now if `klass` is already initialized, else queue it on
    // the pending-resolve registry so it runs the moment the class initializes --
    // the same point the deferred hook helpers install at. `fn` is a nullary
    // callable and is captured by value (must be copyable). A null class is a
    // no-op. Callers that already retry per-frame must NOT use this (one entry
    // per attempt), exactly like the deferred hook helpers.
    template <typename F>
    void resolve_when_initialized(const Il2CppClass* klass, F&& fn) {
        if (!klass) return;
        if (il2cpp::il2cpp_class_initialized_observe(klass)) {
            fn();
            return;
        }
        il2cpp::register_pending_resolve(klass, std::forward<F>(fn));
    }

    inline Il2CppObject* get_system_type(const Il2CppImage* image, const char* namespaze, const char* name) {
        const Il2CppClass* klass = resolve_class(image, namespaze, name);
        if (!klass)
            return nullptr;
        const Il2CppType* type = il2cpp::il2cpp_class_get_type(const_cast<Il2CppClass*>(klass));
        if (!type)
            return nullptr;
        return il2cpp::il2cpp_type_get_object(type);
    }

    inline std::wstring conv_wstring(const Il2CppString* string) {
        if (!string || string->length <= 0)
            return {};

        std::wstring out;
        out.reserve(static_cast<size_t>(string->length));
        for (int i = 0; i < string->length; ++i)
            out.push_back(string->chars[i]);
        return out;
    }

    inline std::string wide_to_utf8(const std::wstring& input) {
        if (input.empty())
            return {};

        const int size = WideCharToMultiByte(CP_UTF8, 0, input.data(), static_cast<int>(input.size()),
            nullptr, 0, nullptr, nullptr);
        if (size <= 0)
            return {};

        std::string out(static_cast<size_t>(size), '\0');
        WideCharToMultiByte(CP_UTF8, 0, input.data(), static_cast<int>(input.size()),
            out.data(), size, nullptr, nullptr);
        return out;
    }

    inline std::string conv_string(const Il2CppString* string) {
        return wide_to_utf8(conv_wstring(string));
    }
} // namespace il2utils
