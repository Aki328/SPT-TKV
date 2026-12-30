#pragma once
#include <atomic>
#include <intrin.h>   // _ReturnAddress
#include <mutex>
#include <unordered_set>

#include "il2cpp_offsets.h"
#include "libil2cpp/il2cpp-class-internals.h"
#include "libil2cpp/il2cpp-object-internals.h"
#include "libil2cpp/il2cpp-api-types.h"

#include "abi_static_asserts.h"
#include "pending_resolve.h"
#include "../util/thread_local_store.h"

namespace il2cpp {
    // Forward decl: defined below with the klass plausibility gate. Logs each forced
    // class once (ptr + name + image + call site) so a later crash can be correlated
    // with which resolve drove Class::Init on a bad class.
    inline void log_class_init_force_once(const Il2CppClass* klass, uintptr_t call_site);

    // Force Class::Init (0x5DB4F0). RETAINED ESCAPE HATCH, no longer auto-called:
    // il2cpp_class_initialized is observe-only now (it never forces), so nothing on
    // the normal resolve path reaches this. SAFE ONLY during boot: InitLocked
    // recursively initializes klass->parent, and a parent freed to GC poison (-1)
    // mid-raid faults that recursion (0x5D9121 ACCESS_VIOLATION). Any future caller
    // must gate on the plausibility check below before invoking this.
    //
    // noinline so _ReturnAddress() below is the caller's own return address -- the
    // pre-clobber breadcrumb (log_class_init_force_once) names the exact mod
    // callsite that forced the init, not this wrapper. Class::Init is boot-only and
    // explicit one-shot forces, never a per-frame hot path, so the noinline call
    // costs nothing measurable.
    __declspec(noinline) inline void il2cpp_class_init(Il2CppClass* klass) {
        if (!klass) return;
        const uintptr_t call_site = reinterpret_cast<uintptr_t>(_ReturnAddress());
        using Fn = void (*)(Il2CppClass*);
        const auto body = il2cpp_offsets::unity6_body::addr(
            "unity6_body_class_init",
            il2cpp_offsets::unity6_body::class_init);
        if (!body) return; // still ciphertext; fail closed (no-op)
        // Pre-clobber breadcrumb: name this class + image + call site BEFORE
        // Class::Init writes methods/fields, so a subsequent 0xD000000X klass-slot
        // clobber can be correlated with the forced pointer that preceded it.
        log_class_init_force_once(klass, call_site);
        reinterpret_cast<Fn>(body)(klass);
    }

    // ---- klass plausibility gate ----------------------------------------------
    //
    // Could `klass` be a real Il2CppClass? Not a liveness proof -- a freed-but-mapped
    // class still passes -- but strong enough to refuse forcing Class::Init on a value
    // that is clearly not a class (null, GC poison, or a recycled heap slot whose
    // `name` field now holds object bytes rather than a string pointer).
    //
    // WHY THIS EXISTS, and the exact store it stops: Class::Init (0x5DB4F0) ->
    // InitLocked (0x5DAE10) -> SetupMethods builds klass->methods. SetupMethods'
    // array-fill loop writes each method's methodPointer (an EncodedMethodIndex like
    // 0xD0000002 for lazy/shared-generic methods) into the methods array, and the
    // methods builder then stores that array base into klass->methods (offset 0x88,
    // `mov [klass+0x88], rax` in 0x5E5420). If `klass` is stale -- a second
    // Il2CppClass for the same type, or a freed class the GC recycled during the
    // two-stage BE decrypt -- that store lands on an address that is no longer this
    // class and clobbers whatever now lives there (the CultureInfo.InvariantCulture
    // klass-slot crash, where an object's klass slot reads 0xD0000002).
    //
    // STRENGTHENED (2026-11-30): the 0xD0000001<->0xD0000002 toggle between runs is
    // the fingerprint of a race (two writers, last one wins), and the crashing build's
    // log had NO "implausible" WARN -- so a recycled klass whose `name` field
    // coincidentally pointed at a printable string passed the old printable-name-only
    // gate. The gate now checks four invariants that hold for every real Il2CppClass
    // but are effectively impossible to satisfy by coincidence in a recycled slot:
    //
    //   (1) `name` (0x10) points at a NUL-terminated printable-ASCII string.
    //   (2) the MonoVTable self-pointer: `klass->klass` (0x78) == klass. Set in the
    //       Il2CppClass ctor for every class and part of the "always valid" prefix,
    //       so a recycled slot would have to contain its own address at +0x78.
    //   (3) `image` (0x00) is user-space and `image->name` (image+0x00) is a
    //       printable string (an assembly name like "mscorlib.dll").
    //   (4) `parent` (0x58) is null (System.Object / interfaces) or itself a class
    //       with a matching self-pointer.
    //
    // Every pointer field is read through class_raw_ptr_read (isolated __try/__except)
    // and every printable scan is __try-guarded, so a truly bad address returns a
    // rejection rather than faulting. This runs ONLY on the boot-time force path (see
    // il2cpp_class_initialized), never on a per-frame observe-only read.
    //
    // Raw pointer-sized read at an absolute address, isolated in __try/__except so a
    // garbage address returns 0 instead of faulting. No destructible objects here,
    // which is what makes __try legal in this function (AGENTS.md: __try is illegal in
    // any function with destructible objects).
    inline uintptr_t class_raw_ptr_read(uintptr_t addr) {
        __try {
            return *reinterpret_cast<const uintptr_t*>(addr);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return 0;
        }
    }

    // Is the string at `addr` a NUL-terminated printable-ASCII string? Bounded at 64
    // bytes and __try-guarded, so a name that runs off the end of its region returns
    // false rather than faulting. No destructible objects, so __try is legal here.
    inline bool name_ptr_is_printable(uintptr_t addr) {
        if (addr == 0 || addr >= 0x00007FFFFFFFFFFFull)
            return false;
        const char* name = reinterpret_cast<const char*>(addr);
        __try {
            for (int i = 0; i < 64; ++i) {
                const unsigned char c = static_cast<unsigned char>(name[i]);
                if (c == 0)
                    return true; // NUL-terminated, all printable so far
                if (c < 0x20 || c > 0x7E)
                    return false;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
        return false; // no NUL within 64 bytes: not a class name
    }

    // Copy up to `max_chars` bytes of the (possibly bad) string at `addr` into `out`,
    // replacing non-printable bytes with '.', stopping at NUL or a fault. Returns the
    // number of bytes copied. __try/__except-isolated with only a plain char buffer
    // and an int (no destructible locals), so __try is legal; the caller owns `out`.
    inline int safe_ascii_prefix(uintptr_t addr, char* out, int max_chars) {
        int n = 0;
        if (addr && addr < 0x00007FFFFFFFFFFFull) {
            const char* p = reinterpret_cast<const char*>(addr);
            __try {
                for (int i = 0; i < max_chars; ++i) {
                    const unsigned char c = static_cast<unsigned char>(p[i]);
                    if (c == 0) break;
                    out[i] = (c >= 0x20 && c <= 0x7E) ? static_cast<char>(c) : '.';
                    n = i + 1;
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                // n keeps whatever was copied before the fault
            }
        }
        return n;
    }

    // Which invariant failed, so the one-shot WARN can name the field that rejected
    // the class rather than dumping one "implausible" for four different causes.
    enum class ClassPlausibility : uint8_t {
        Plausible = 0,
        NotUserSpace,        // klass pointer outside user space
        NameNotPrintable,    // name (0x10) not a printable string
        SelfPointerMismatch, // klass->klass (0x78) != klass
        ImageNotPlausible,   // image (0x00) bad, or image->name not printable
        ParentNotPlausible,  // parent (0x58) not null and not a self-consistent class
    };

    inline const char* class_plausibility_name(ClassPlausibility p) {
        switch (p) {
        case ClassPlausibility::Plausible:           return "plausible";
        case ClassPlausibility::NotUserSpace:        return "not-user-space";
        case ClassPlausibility::NameNotPrintable:    return "name-not-printable";
        case ClassPlausibility::SelfPointerMismatch: return "self-pointer-mismatch";
        case ClassPlausibility::ImageNotPlausible:   return "image-not-plausible";
        case ClassPlausibility::ParentNotPlausible:  return "parent-not-plausible";
        default:                                     return "?";
        }
    }

    inline ClassPlausibility il2cpp_class_is_plausible(const Il2CppClass* klass) {
        const auto base = reinterpret_cast<uintptr_t>(klass);
        // The user/kernel-split bound is the same one il2utils::is_plausible_managed_pointer
        // uses (il2utils.h); restated here because exports.h cannot include il2utils.h.
        if (base == 0 || base >= 0x00007FFFFFFFFFFFull)
            return ClassPlausibility::NotUserSpace;

        // (1) name (0x10): NUL-terminated printable ASCII.
        const uintptr_t name_addr = class_raw_ptr_read(base + 0x10);
        if (!name_ptr_is_printable(name_addr))
            return ClassPlausibility::NameNotPrintable;

        // (2) self-pointer (0x78): klass->klass == klass. Read FIRST among the
        // pointer-field checks so a successful read proves base+0x78 is mapped, which
        // makes the image (0x00) and parent (0x58) reads below safe.
        if (class_raw_ptr_read(base + 0x78) != base)
            return ClassPlausibility::SelfPointerMismatch;

        // (3) image (0x00): user-space, and image->name (image+0x00) is printable.
        const uintptr_t image = class_raw_ptr_read(base + 0x00);
        if (image == 0 || image >= 0x00007FFFFFFFFFFFull)
            return ClassPlausibility::ImageNotPlausible;
        if (!name_ptr_is_printable(class_raw_ptr_read(image + 0x00)))
            return ClassPlausibility::ImageNotPlausible;

        // (4) parent (0x58): null (System.Object / interfaces) or a self-consistent
        // class. The self-pointer check above already proved base+0x58 is mapped.
        const uintptr_t parent = class_raw_ptr_read(base + 0x58);
        if (parent != 0) {
            if (parent >= 0x00007FFFFFFFFFFFull)
                return ClassPlausibility::ParentNotPlausible;
            if (class_raw_ptr_read(parent + 0x78) != parent)
                return ClassPlausibility::ParentNotPlausible;
        }

        return ClassPlausibility::Plausible;
    }

    // One-shot WARN when the boot-time force path is about to drive Class::Init on an
    // implausible class. This is the exact stale-klass signal the plausibility gate
    // exists to catch, so it must survive a default (DEBUG-off) run -- hence WARN, not
    // debug. Keyed by the raw klass pointer so each bad pointer is named once, not once
    // per resolve call. `why` names the field that rejected it, so the log distinguishes
    // "recycled slot with a lucky name" (self/image/parent) from "name not printable".
    inline void log_implausible_class_once(const Il2CppClass* klass, ClassPlausibility why) {
        const auto base = reinterpret_cast<uintptr_t>(klass);
        static std::mutex m;
        static std::unordered_set<uintptr_t> seen;
        {
            std::lock_guard<std::mutex> lock(m);
            if (!seen.insert(base).second)
                return;
        }
        const uintptr_t name_raw = class_raw_ptr_read(base + 0x10);
        char name_buf[40];
        const int name_len = safe_ascii_prefix(name_raw, name_buf, sizeof(name_buf) - 1);
        name_buf[name_len] = '\0';
        logger::warn(std::string("resolve: refusing Class::Init on implausible class ptr=0x")
            + il2cpp_offsets::hex_u64(base) + " [" + class_plausibility_name(why)
            + "] name_ptr=0x" + il2cpp_offsets::hex_u64(name_raw)
            + " name=\"" + name_buf + "\""
            + " -- skipping resolve to avoid a stale-klass methods/fields store");
    }

    // One-shot INFO naming every class the boot-time force path drives Class::Init on,
    // with the class pointer, its name, and its image (assembly) name. This is the
    // pre-clobber breadcrumb: if a later crash's klass slot reads 0xD000000X, the log
    // just above the crash shows which resolve forced that class pointer. Keyed by the
    // raw klass pointer (each class is forced at most once -- the initialized bit flips
    // -- so this is a bounded boot-path log, never a per-frame hot path).
    inline void log_class_init_force_once(const Il2CppClass* klass, uintptr_t call_site) {
        const auto base = reinterpret_cast<uintptr_t>(klass);
        static std::mutex m;
        static std::unordered_set<uintptr_t> seen;
        {
            std::lock_guard<std::mutex> lock(m);
            if (!seen.insert(base).second)
                return;
        }
        const uintptr_t name_raw = class_raw_ptr_read(base + 0x10);
        const uintptr_t image = class_raw_ptr_read(base + 0x00);
        const uintptr_t image_name_raw = image ? class_raw_ptr_read(image + 0x00) : 0;
        char name_buf[40];
        char image_buf[40];
        const int name_len = safe_ascii_prefix(name_raw, name_buf, sizeof(name_buf) - 1);
        name_buf[name_len] = '\0';
        const int image_len = safe_ascii_prefix(image_name_raw, image_buf, sizeof(image_buf) - 1);
        image_buf[image_len] = '\0';
        std::string site;
        // Resolve our module base once per logged class (this runs at most once per
        // class pointer, boot-only) so the call site can be rendered as an RVA the
        // same way the removed ptr-registry used to. GetModuleHandleExW(FROM_ADDRESS)
        // is the only identity that works for a manual-mapped image.
        HMODULE self = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&log_class_init_force_once), &self);
        const uintptr_t our_base = reinterpret_cast<uintptr_t>(self);
        if (our_base && call_site >= our_base)
            site = std::string("TarkovAddons.dll+0x") + il2cpp_offsets::hex_u64(call_site - our_base);
        else
            site = std::string("0x") + il2cpp_offsets::hex_u64(call_site);
        logger::info(std::string("boot: forcing Class::Init on klass ptr=0x")
            + il2cpp_offsets::hex_u64(base) + " name=\"" + name_buf + "\""
            + " image=\"" + image_buf + "\" via " + site);
    }

    // True once Class::Init has fully finished. `initialized` (0x135, bit 1) is
    // set LAST by the InitLocked publish sequence after a full memory barrier
    // (`lock or [rsp],0`), so a true read guarantees static_fields, the interface
    // tables, the vtable and the method/field tables are all populated.
    //
    // OBSERVE ONLY -- this never forces Class::Init. Forcing it during boot,
    // while the game's own two-stage BE decrypt / MetadataCache::Initialize is
    // still building the class tables, is the corruption source (the 0xD000000X
    // klass-slot clobber). A false read now means "the tables are not ready":
    // the caller defers (register_pending_resolve) or returns null and retries.
    // The deferred work this class was waiting for is drained here as a boot-only
    // safety net (the Class::Init listener in class_init_observe.h is the primary
    // drain), gated on boot_resolve() so the per-frame path pays one static read.
    //
    // This gates the METADATA TABLES (methods/fields/interfaces/static_fields
    // slots), which resolution needs. It must NOT gate a static-field READ: a
    // Class::Init allocates static_fields (0xA0) but does not run the static
    // constructor, so reading a cctor-initialised field right after it yields a
    // zero/uninitialised value. Static reads use il2cpp_class_cctor_done() below
    // instead.
    // One-shot DEBUG log of every class observed UNFINISHED (initialized bit 0)
    // after boot -- the exact "a method walked a half-built class" shape the
    // HasParentUnsafe / SetupFields fault reads. The pointer matches the crash
    // breadcrumb. Gated on !boot_resolve() so the boot-time not-yet-built flood
    // is skipped entirely, and once-per-class so any repeat stays one line.
    inline std::mutex g_unfinished_log_mutex;
    inline std::unordered_set<const Il2CppClass*> g_unfinished_logged;
    inline void log_unfinished_class_once(const Il2CppClass* klass) {
        if (!klass) return;
        {
            std::lock_guard<std::mutex> lock(g_unfinished_log_mutex);
            if (!g_unfinished_logged.insert(klass).second) return;
        }
        logger::debug("unfinished-class walked: {}::{} ptr=0x{:x}",
            klass->namespaze ? klass->namespaze : "",
            klass->name ? klass->name : "<null>",
            reinterpret_cast<uintptr_t>(klass));
    }

    inline bool il2cpp_class_initialized(const Il2CppClass* klass) {
        if (!klass) return false;
        const auto base = reinterpret_cast<uintptr_t>(klass);
        if ((*reinterpret_cast<const uint8_t*>(base + 0x135) & 0x02) == 0) {
            if (!il2cpp_offsets::boot_resolve())
                log_unfinished_class_once(klass);
            return false;
        }
        if (il2cpp_offsets::boot_resolve())
            flush_pending_resolve(klass);
        return true;
    }

    // Observe-only read of `initialized` (0x135 bit 1). Never forces Class::Init
    // (il2cpp_class_initialized no longer does either -- the two now agree; the
    // former additionally drains the deferred-resolve registry on a true read,
    // boot-only). Boot-time callers that must NOT drive the
    // game's Class::Init while the game's own MetadataCache::Initialize is still
    // building the field/type table on Unity's main thread use this to WAIT
    // instead: il2cpp_class_from_name returns a class whose tables are not yet
    // built, and forcing Class::Init then hashes a null field type in SetupFields
    // (GameAssembly+0x6850A6, the null+0x2A read).
    inline bool il2cpp_class_initialized_observe(const Il2CppClass* klass) {
        if (!klass) return false;
        if ((*reinterpret_cast<const uint8_t*>(reinterpret_cast<uintptr_t>(klass) + 0x135) & 0x02) != 0)
            return true;
        if (!il2cpp_offsets::boot_resolve())
            log_unfinished_class_once(klass);
        return false;
    }

    // ---- cctor-observation record --------------------------------------------
    //
    // Class::Init (0x5DB4F0) populates the metadata tables and allocates
    // static_fields (0xA0) but does NOT run the static constructor. For a class
    // WITH a cctor, the static state is only valid after the cctor runs inside
    // il2cpp_runtime_class_init (unity6_body::runtime_class_init, 0x5E48E0).
    //
    // The cctor-observation hook (il2cpp/cctor_observe.h) records every
    // Il2CppClass* whose cctor it sees start, in the lock-free open-addressed
    // set below, keyed by the class pointer. il2cpp_class_cctor_done() used to
    // read this record; it now reads cctor_finished_or_no_cctor (0xE4) directly
    // -- the game's own authoritative flag -- so cctor_done_contains() below is
    // no longer called by the gate. The hook and table are retained (the hook is
    // still installed in dllmain.cpp) as a harmless, ready-made record.
    constexpr size_t cctor_done_capacity = 16384; // power of two; 128 KiB fixed
    inline std::atomic<uintptr_t> cctor_done_table[cctor_done_capacity]{};

    inline size_t cctor_done_hash(uintptr_t key) {
        // Il2CppClass* is at least 8-aligned; drop the low zero bits for spread.
        return (key >> 3) & (cctor_done_capacity - 1);
    }

    // Lock-free insert. No allocation, no lock, no logging: it runs on game
    // threads from the cctor hook and may run inside the cctor itself. Returns
    // false only when the table is full (a dropped observation degrades to "not
    // done yet", so the static reader retries next frame rather than reading a
    // half-initialised field).
    inline bool cctor_done_insert(const Il2CppClass* klass) {
        if (!klass) return false;
        const uintptr_t key = reinterpret_cast<uintptr_t>(klass);
        size_t idx = cctor_done_hash(key);
        for (size_t i = 0; i < cctor_done_capacity; ++i) {
            uintptr_t expected = 0;
            if (cctor_done_table[idx].compare_exchange_strong(
                    expected, key, std::memory_order_relaxed))
                return true; // claimed an empty slot
            if (expected == key)
                return true; // already recorded
            idx = (idx + 1) & (cctor_done_capacity - 1);
        }
        return false;
    }

    inline bool cctor_done_contains(const Il2CppClass* klass) {
        if (!klass) return false;
        const uintptr_t key = reinterpret_cast<uintptr_t>(klass);
        size_t idx = cctor_done_hash(key);
        for (size_t i = 0; i < cctor_done_capacity; ++i) {
            const uintptr_t slot = cctor_done_table[idx].load(std::memory_order_relaxed);
            if (slot == 0)
                return false; // empty slot reached: absent (this table never deletes)
            if (slot == key)
                return true;
            idx = (idx + 1) & (cctor_done_capacity - 1);
        }
        return false;
    }

    // True once the class's static state is ready to read, observe-only (never
    // forces Class::Init, unlike il2cpp_class_initialized during boot).
    //
    // Unity 6: read cctor_finished_or_no_cctor (uint32 at 0xE4) directly. That
    // is the game's OWN authoritative "static ready" flag -- runtime_class_init
    // (0x5E48E0) itself checks `cmp [rcx+0xE4],esi` -- set when the .cctor
    // finishes, or when the class has no cctor (Class::Init sets it). It cannot
    // falsely report done the way the previous has_cctor(0x136 bit 2) ->
    // initialized(0x135 bit 1) chain did: `initialized` is set by Class::Init
    // BEFORE the cctor runs, so a class whose has_cctor read 0 reported "done"
    // while its cctor-built statics were still zeroed (the empty
    // HighPolyWithTerrainMaskAI / BallisticsCalculatorConstants.HitMask that let
    // bots see through walls and bullets disappear).
    inline bool il2cpp_class_cctor_done(const Il2CppClass* klass) {
        if (!klass) return false;
        const auto base = reinterpret_cast<uintptr_t>(klass);
        return *reinterpret_cast<const uint32_t*>(base + 0xE4) != 0;
    }

    inline Il2CppClass* il2cpp_class_from_name(
        const Il2CppImage* image, const char* namespaze, const char* name) {
        // Unity 6 export is a 4-arg token-guarded wrapper; call the token-less
        // Class::FromName body (image, namespaze, name) it tail-calls instead.
        using Fn = Il2CppClass* (*)(const Il2CppImage*, const char*, const char*);
        const auto body = il2cpp_offsets::unity6_body::addr(
            "unity6_body_class_from_name",
            il2cpp_offsets::unity6_body::class_from_name);
        if (!body) return nullptr;
        return reinterpret_cast<Fn>(body)(image, namespaze, name);
    }

    inline FieldInfo* il2cpp_class_get_fields(Il2CppClass* klass, void** iter) {
        if (!klass || !iter || !il2cpp_offsets::il2cpp_class_get_fields)
            return nullptr;
        // Unity 6 export is a 3-arg token-guarded wrapper whose body primes
        // klass->fields through Class::Init. Never do that here: Class::Init
        // recursively initializes klass->parent, and a parent freed to GC
        // poison (-1) mid-raid faults that recursion (0x5D9121 ACCESS_VIOLATION).
        // Observe only: gate on `initialized`, then read the already-populated
        // fields (0x80) over field_count (0x124). Not initialized => fail closed
        // and return null; the caller retries next frame.
        if (!il2cpp_class_initialized(klass))
            return nullptr;
        const auto base = reinterpret_cast<uintptr_t>(klass);
        if (*reinterpret_cast<const uint16_t*>(base + 0x124) == 0)
            return nullptr;
        FieldInfo* fields = *reinterpret_cast<FieldInfo**>(base + 0x80);
        *iter = fields;
        return fields;
    }

    inline Il2CppClass* il2cpp_class_get_interfaces(Il2CppClass* klass, void** iter) {
        if (!klass || !iter || !il2cpp_offsets::il2cpp_class_get_interfaces)
            return nullptr;
        // Observe only: implementedInterfaces (0x90) is populated by Class::Init,
        // and the Unity 6 export's lazy SetupInterfacesLocked path does that
        // init-time work on a class the game may not have initialized yet. Gate on
        // `initialized` so the iterator reads an already-populated table and never
        // drives interface setup on a possibly-freed class. Not initialized => fail
        // closed (null); the caller retries next frame.
        if (!il2cpp_class_initialized(klass))
            return nullptr;
        return reinterpret_cast<Il2CppClass* (*)(Il2CppClass*, void**)>(
            il2cpp_offsets::il2cpp_class_get_interfaces)(klass, iter);
    }

    inline const MethodInfo* il2cpp_class_get_methods(Il2CppClass* klass, void** iter) {
        if (!klass || !iter || !il2cpp_offsets::il2cpp_class_get_methods)
            return nullptr;
        // Unity 6 export is a 3-arg token-guarded wrapper whose body primes
        // klass->methods through the lazy methods builder, which forces
        // Class::Init. Never do that here: Class::Init recursively initializes
        // klass->parent, and a parent freed to GC poison (-1) mid-raid faults
        // that recursion. Observe only: gate on `initialized`, then read the
        // already-populated methods (0x88) over method_count (0x120). Not
        // initialized => fail closed and return null; the caller retries.
        if (!il2cpp_class_initialized(klass))
            return nullptr;
        const auto base = reinterpret_cast<uintptr_t>(klass);
        if (*reinterpret_cast<const uint16_t*>(base + 0x120) == 0)
            return nullptr;
        const MethodInfo** methods = *reinterpret_cast<const MethodInfo***>(base + 0x88);
        *iter = const_cast<MethodInfo**>(methods);
        return *methods;
    }

    inline Il2CppClass* il2cpp_class_get_nested_types(
        Il2CppClass* klass, void** iter) {
        // Unity 6 export is a 3-arg token-guarded wrapper; call the token-less
        // body (klass, iter) it tail-calls instead.
        using Fn = Il2CppClass* (*)(Il2CppClass*, void**);
        const auto body = il2cpp_offsets::unity6_body::addr(
            "unity6_body_class_get_nested_types",
            il2cpp_offsets::unity6_body::class_get_nested_types);
        if (!body) return nullptr;
        return reinterpret_cast<Fn>(body)(klass, iter);
    }

    inline FieldInfo* il2cpp_class_get_field_from_name(
        Il2CppClass* klass, const char* name) {
        // Observe only: the token-less body (0x5D7890) is Class::GetFieldFromName,
        // which primes klass->fields by calling Class::Init (0x5DB4F0 ->
        // InitLocked 0x5DAE10 -> SetupFields 0x5D9380 -> SetupFieldsLocked
        // 0x5D90F0). SetupFieldsLocked recursively walks klass->parent (offset
        // 0x58), and a parent freed to GC poison (-1) mid-raid faults that
        // recursion (0x5D9121 ACCESS_VIOLATION). Never drive that here: gate on
        // `initialized`, then
        // call the body -- an initialized class makes Class::Init return
        // immediately and the body reads the already-populated fields (0x80) over
        // field_count (0x124). Not initialized => fail closed and return null; the
        // caller retries next frame.
        if (!il2cpp_class_initialized(klass))
            return nullptr;
        using Fn = FieldInfo* (*)(Il2CppClass*, const char*);
        const auto body = il2cpp_offsets::unity6_body::addr(
            "unity6_body_class_get_field_from_name",
            il2cpp_offsets::unity6_body::class_get_field_from_name);
        if (!body) return nullptr;
        return reinterpret_cast<Fn>(body)(klass, name);
    }

    // Field lookup for a class the caller has PROVEN is initialized -- the caller
    // holds a live, validated instance of it. The SAME observe-only `initialized`
    // gate as il2cpp_class_get_field_from_name above is applied here, so Class::Init
    // is still never forced: the token-less body (0x5D7890) primes klass->fields
    // through Class::Init, whose recursive parent init faults (0x5D9121) on a parent
    // freed to GC poison (-1) mid-raid. A not-yet-initialized (or stale/freed) class
    // fails closed instead of driving that recursion. The difference from the gated
    // variant is only that callers of this one have already liveness-validated the
    // object, so the observe gate is defence-in-depth rather than the primary stop.
    // Do NOT use this for a pointer cached across frames without a liveness check.
    inline FieldInfo* il2cpp_class_get_field_from_name_trusted(
        Il2CppClass* klass, const char* name) {
        // Observe only, never force: a not-yet-initialized or stale/freed class
        // fails closed rather than driving Class::Init on a possibly-freed parent.
        if (!il2cpp_class_initialized_observe(klass))
            return nullptr;
        using Fn = FieldInfo* (*)(Il2CppClass*, const char*);
        const auto body = il2cpp_offsets::unity6_body::addr(
            "unity6_body_class_get_field_from_name",
            il2cpp_offsets::unity6_body::class_get_field_from_name);
        if (!body) return nullptr;
        return reinterpret_cast<Fn>(body)(klass, name);
    }

    inline const MethodInfo* il2cpp_class_get_method_from_name(Il2CppClass* klass, const char* name, int argsCount) {
        if (!klass || !il2cpp_offsets::il2cpp_class_get_method_from_name)
            return nullptr;
        // Observe only: the token-less Class::GetMethodFromNameFlags body opens
        // with Class::Init(klass) (0x5DB4F0 -> InitLocked 0x5DAE10), and Class::Init
        // recursively initializes klass->parent (offset 0x58), which faults on a
        // GC-freed -1 parent mid-raid. Gate on `initialized` before driving it: an
        // already-initialized class has its method table populated, so the body only
        // scans it and never forces init. Not initialized => fail closed (null);
        // the caller retries next frame.
        if (!il2cpp_class_initialized(klass))
            return nullptr;
        // Unity 6 export is a 4-arg token-guarded wrapper; call the token-less
        // body (klass, name, argsCount, flags=0) it tail-calls instead. The 4th
        // arg is a flag mask, not a token: 0 matches methods of any flags.
        using Fn = const MethodInfo* (*)(Il2CppClass*, const char*, int, int);
        const auto body = il2cpp_offsets::unity6_body::addr(
            "unity6_body_class_get_method_from_name",
            il2cpp_offsets::unity6_body::class_get_method_from_name);
        if (!body) return nullptr;
        return reinterpret_cast<Fn>(body)(klass, name, argsCount, 0);
    }

    inline const Il2CppType* il2cpp_class_get_type(Il2CppClass* klass) {
        if (!klass)
            return nullptr;
        // The first four pointer fields end at 0x20 in the non-debug Unity 6
        // layout. Keep this release-only branch explicit until a debug build is
        // measured; IL2CPP_DEBUG inserts debug_name before byval_arg.
        return reinterpret_cast<Il2CppType*>(reinterpret_cast<UINT64>(klass) + 0x20); // NOLINT(performance-no-int-to-ptr)
    }

    inline FieldInfo* il2cpp_class_fields(const Il2CppClass* klass) {
        if (!klass) return nullptr;
        void* iter = nullptr;
        if (!il2cpp_class_get_fields(const_cast<Il2CppClass*>(klass), &iter))
            return nullptr;
        return *reinterpret_cast<FieldInfo**>(reinterpret_cast<uintptr_t>(klass) + 0x80);
    }

    inline const MethodInfo** il2cpp_class_methods(const Il2CppClass* klass) {
        if (!klass) return nullptr;
        void* iter = nullptr;
        if (!il2cpp_class_get_methods(const_cast<Il2CppClass*>(klass), &iter))
            return nullptr;
        return *reinterpret_cast<const MethodInfo***>(reinterpret_cast<uintptr_t>(klass) + 0x88);
    }

    inline Il2CppClass** il2cpp_class_nested_types(const Il2CppClass* klass) {
        if (!klass) return nullptr;
        if (!il2cpp_offsets::il2cpp_class_get_nested_types)
            return nullptr;
        void* iter = nullptr;
        il2cpp_class_get_nested_types(const_cast<Il2CppClass*>(klass), &iter);
        return *reinterpret_cast<Il2CppClass***>(reinterpret_cast<uintptr_t>(klass) + 0xC8);
    }

    inline Il2CppClass** il2cpp_class_implemented_interfaces(const Il2CppClass* klass) {
        if (!klass) return nullptr;
        void* iter = nullptr;
        if (!il2cpp_class_get_interfaces(const_cast<Il2CppClass*>(klass), &iter))
            return nullptr;
        return *reinterpret_cast<Il2CppClass***>(reinterpret_cast<uintptr_t>(klass) + 0x90);
    }

    inline void* il2cpp_class_static_fields(const Il2CppClass* klass) {
        if (!klass) return nullptr;
        // Observe-only: never force Class::Init. Calling il2cpp_class_get_fields
        // here primes the class through Class::Init while the game may be doing
        // the same -- the inflation race that faults the interface dispatch slow
        // path with klass->name == 0 (see ballistics_game.h g1_table). static_fields
        // (0xA0) is populated by Class::Init, so gate on `initialized` and return
        // null while the class is not ready yet; the caller must retry, not force.
        if (!il2cpp_class_initialized(klass))
            return nullptr;
        return *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(klass) + 0xA0);
    }

    inline const Il2CppAssembly* il2cpp_domain_assembly_open(
        Il2CppDomain* domain, const char* name) {
        return reinterpret_cast<const Il2CppAssembly* (*)(Il2CppDomain*, const char*)>(
            il2cpp_offsets::il2cpp_domain_assembly_open)(domain, name);
    }

    // Unity 6 (1.3.5.x) encrypts GameAssembly's executable sections in-memory
    // until the game's own IL2CPP init decrypts them; the resolved export thunk
    // is ciphertext until then, and calling it raises ILLEGAL_INSTRUCTION
    // (0xC000001D) at the thunk. The probe is entropy (il2cpp_offsets::code_callable),
    // not any specific byte pattern: the earlier 0F 0B UD2 probe was wrong -- the
    // on-disk thunk's first bytes are 1F 71, not 0F 0B -- so it never saw the
    // lock and resolve_image called straight into encrypted code. Legacy runtimes
    // never encrypt the export, so the probe is false there, and on Unity 6 the
    // cached decrypt flag makes the probe one relaxed atomic load after boot.
    inline bool domain_assembly_open_locked() {
        if (!il2cpp_offsets::il2cpp_domain_assembly_open)
            return false;
        // The per-symbol decrypt gate (il2cpp_offsets::code_callable) is the
        // general mechanism; this is its domain-open specialisation, kept so
        // resolve_image's bounded boot wait has a name for the lock.
        // il2cpp_domain_assembly_open is a `code` export: its thunk lives in the
        // encrypted section and must not be called until it is plaintext.
        return !il2cpp_offsets::code_callable(
            il2cpp_offsets::il2cpp_domain_assembly_open, /*decrypt_gate=*/true);
    }

    inline const Il2CppAssembly** il2cpp_domain_get_assemblies(
        const Il2CppDomain* domain, size_t* size) {
        return reinterpret_cast<const Il2CppAssembly** (*)(const Il2CppDomain*, size_t*)>(
            il2cpp_offsets::il2cpp_domain_get_assemblies)(domain, size);
    }

    inline void il2cpp_field_static_get_value(
        FieldInfo* field, void* value) {
        if (!field || !il2cpp_offsets::il2cpp_field_static_get_value)
            return;
        // Observe only: gate on the cctor having run, not on Class::SetupFields.
        // The Unity 6 get body opens with the FIELD_ATTRIBUTE_LITERAL test then
        // Class::SetupFields(field->parent), which allocates the static_fields
        // slot but does NOT run the cctor -- so a read right after a boot-time
        // force of SetupFields would return a zeroed field. Wait for
        // il2cpp_class_cctor_done instead (the game has actually run the cctor,
        // or the class has none); otherwise skip and leave *value untouched so
        // the caller retries next frame. Also keeps SetupFields from recursing a
        // GC-freed -1 parent mid-raid (0x5D9121).
        if (!field->parent || !il2cpp_class_cctor_done(field->parent))
            return;
        // Unity 6 (1.3.5.1.48982): the export the resolver maps for this name
        // (0x66AE00) is a tail-jmp to the SET body (0x6455F0), so every "read"
        // through it writes the caller's buffer INTO the field and returns 0.
        // Call the token-less 2-arg Field::StaticGetValue body directly -- the
        // one that tests FIELD_ATTRIBUTE_LITERAL, calls Class::SetupFields, and
        // memcpys the field storage INTO *value (the opposite direction of the
        // set body).
        using Fn = void (*)(FieldInfo*, void*);
        const auto body = il2cpp_offsets::unity6_body::addr(
            "unity6_body_field_static_get_value",
            il2cpp_offsets::unity6_body::field_static_get_value);
        if (!body)
            return; // still ciphertext; fail closed (no-op)
        return reinterpret_cast<Fn>(body)(field, value);
    }

    inline void il2cpp_field_static_set_value(FieldInfo* field, void* value) {
        if (!field || !il2cpp_offsets::il2cpp_field_static_set_value)
            return;
        // Unity 6 (1.3.5.1.48982): the export the resolver maps for this name
        // (0x66AE10) is NOT the public 2-arg il2cpp_field_static_set_value
        // (FieldInfo*, void*). It is the generated-code thread-static store
        // helper (static_base=rcx, FieldInfo*=rdx, value=r8): `movsxd
        // r9,[rdx+0x18]; add r9,rcx; mov [r9],r8`. Called 2-arg, `field` lands
        // in rcx (read as static_base), `value` in rdx (read as FieldInfo*), and
        // r8 is leftover garbage -- an 8-byte wild store (the
        // CultureInfo.InvariantCulture clobber). Call the token-less 2-arg
        // Field::StaticSetValue body directly, the same shape
        // il2cpp_field_static_get_value uses for its 2-arg body.
        //
        // Gate on cctor_done exactly as the get path does: StaticSetValue opens
        // with Class::Init(field->parent), which must not be forced on a
        // possibly-freed parent mid-raid (0x5D9121), and a write before the
        // .cctor runs would be overwritten by it.
        if (!field->parent || !il2cpp_class_cctor_done(field->parent))
            return;
        using Fn = void (*)(FieldInfo*, void*);
        const auto body = il2cpp_offsets::unity6_body::addr(
            "unity6_body_field_static_set_value",
            il2cpp_offsets::unity6_body::field_static_set_value);
        if (!body)
            return; // still ciphertext; fail closed (no-op)
        return reinterpret_cast<Fn>(body)(field, value);
    }

    // Counts the mod's own managed-object creation calls on the current thread.
    // The Class::Init / Class::FromIl2CppType listeners read it to answer "did WE
    // trigger this init / allocation?" reliably and cheaply (one thread_local add),
    // unlike a stack walk: our manual map has no registered unwind info, so an
    // unwind-based walk drops our frames, and GetModuleHandleExW takes the loader
    // lock. Incremented by the wrappers below around each call into the runtime,
    // so the depth is >0 for the whole synchronous runtime call -- including any
    // Class::Init the runtime runs inside it.
    inline ThreadLocalBox<int> g_our_managed_call_depth;
    struct managed_call_guard {
        managed_call_guard() noexcept { ++g_our_managed_call_depth; }
        ~managed_call_guard() { --g_our_managed_call_depth; }
        managed_call_guard(const managed_call_guard&) = delete;
        managed_call_guard& operator=(const managed_call_guard&) = delete;
    };

    // Unity 6 export lands on il2cpp_string_chars (lea rax,[rcx+0x14]); call
    // the 1-arg String::New body (strlen + String::NewLen) directly instead.
    inline Il2CppString* il2cpp_string_new(const char* str) {
        using Fn = Il2CppString* (*)(const char*);
        const auto body = il2cpp_offsets::unity6_body::addr(
            "unity6_body_string_new",
            il2cpp_offsets::unity6_body::string_new);
        if (!body) return nullptr;
        managed_call_guard _g;
        return reinterpret_cast<Fn>(body)(str);
    }

    inline Il2CppObject* il2cpp_type_get_object(const Il2CppType* type) {
        // Unity 6 export lands on a store-to-global stub; call the
        // Reflection::GetTypeObject body (type -> boxed System.Type) directly.
        using Fn = Il2CppObject* (*)(const Il2CppType*);
        const auto body = il2cpp_offsets::unity6_body::addr(
            "unity6_body_type_get_object",
            il2cpp_offsets::unity6_body::type_get_object);
        if (!body) return nullptr;
        managed_call_guard _g;
        return reinterpret_cast<Fn>(body)(type);
    }

    inline Il2CppObject* il2cpp_field_get_value_object(FieldInfo* field, Il2CppObject* obj) {
        if (!field || !il2cpp_offsets::il2cpp_field_get_value_object)
            return nullptr;
        // Observe only: the Unity 6 body runs Runtime::ClassInit(field->parent)
        // for static fields and boxes value-type fields through Class::SetupFields,
        // both of which recurse klass->parent (offset 0x58) and fault on a
        // GC-freed -1 parent mid-raid. For a static field, gate on the cctor
        // having run (il2cpp_class_cctor_done) rather than on Class::Init, so a
        // boot-time Class::Init force cannot hand us a zeroed, pre-cctor value.
        // Otherwise fail closed (null) and let the caller retry next frame.
        if (!field->parent || !il2cpp_class_cctor_done(field->parent))
            return nullptr;
        // Unity 6000.5.7 il2cpp-api.cpp defines this as (field, obj).
        managed_call_guard _g;
        return reinterpret_cast<Il2CppObject* (*)(FieldInfo*, Il2CppObject*)>(
            il2cpp_offsets::il2cpp_field_get_value_object)(field, obj);
    }

    inline Il2CppArray* il2cpp_array_new(Il2CppClass* element_class, size_t length) {
        if (!element_class || !il2cpp_offsets::il2cpp_array_new)
            return nullptr;
        managed_call_guard _g;
        return reinterpret_cast<Il2CppArray* (*)(Il2CppClass*, size_t)>(
            il2cpp_offsets::il2cpp_array_new)(element_class, length);
    }

    inline Il2CppObject* il2cpp_object_new(const Il2CppClass* klass) {
        if (!klass || !il2cpp_offsets::il2cpp_object_new)
            return nullptr;
        // Unity 6 export lands on a 3-arg object_get_virtual_method-style body;
        // call the 1-arg Object::New body directly.
        using Fn = Il2CppObject* (*)(const Il2CppClass*);
        const auto body = il2cpp_offsets::unity6_body::addr(
            "unity6_body_object_new",
            il2cpp_offsets::unity6_body::object_new);
        if (!body) return nullptr;
        managed_call_guard _g;
        return reinterpret_cast<Fn>(body)(klass);
    }

    inline void il2cpp_runtime_class_init(Il2CppClass* klass) {
        if (!klass || !il2cpp_offsets::il2cpp_runtime_class_init)
            return;
        // Unity 6 export is a pure thunk (jmp 0x5E3530) to a 4-arg generic-init
        // helper, NOT the 1-arg Runtime::ClassInit. The 1-arg call leaves
        // rdx/r8/r9d garbage, so the helper's chkstk(count*8) overflows the stack
        // (0xC00000FD). Call the real 1-arg Runtime::ClassInit body directly.
        using Fn = void (*)(Il2CppClass*);
        const auto body = il2cpp_offsets::unity6_body::addr(
            "unity6_body_runtime_class_init",
            il2cpp_offsets::unity6_body::runtime_class_init);
        if (!body) return; // still ciphertext; fail closed (no-op)
        reinterpret_cast<Fn>(body)(klass);
    }
} // namespace il2cpp
