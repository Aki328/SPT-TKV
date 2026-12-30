#pragma once
#include <windows.h>
#include <Psapi.h>
#include <atomic>
#include <cmath>
#include <cstdint>
#include "../util/scan.h"
#include "../util/logger.h"
#include "../util/Config.h"
#include "../util/globals.h"
#include "../../shared/module_paths.h"
// For pe_resource::image_extent_at(), which reads SizeOfImage out of an
// already-mapped module's own PE headers with no loader involvement. That is
// what makes it useful here: it still answers when the module is mapped but no
// longer listed, which is the state that makes GetProcAddress fail.
#include "../util/pe_resource.h"
#include "compatibility_profile.h"
#include "gchandle.h"

// `get_export_addr` stays here rather than moving to a .cpp, because
// PATTERN/PATTERN_CALL/EXPORT_OF below expand to unqualified calls to it at
// sites inside `namespace il2cpp_offsets`, so it has to be visible by
// unqualified name in every TU that includes this header.
//
// `inline` is the correct spelling for that requirement: it is what makes a
// definition in a header legal, and it obliges every TU that sees the
// declaration to carry the body -- which is precisely what is wanted here.
inline uintptr_t get_export_addr(HMODULE module, const char* name) {
    return reinterpret_cast<uintptr_t>(GetProcAddress(module, name));
}

namespace il2cpp_offsets {

    inline HMODULE module_base;
    inline DWORD module_size;
    inline compatibility_profile::Profile active_profile;
    inline bool active_profile_loaded = false;

    inline bool unity6000_runtime() {
        return active_profile_loaded
            && active_profile.il2cpp_runtime() == compatibility_profile::Il2CppRuntime::Unity6000;
    }

    // Shannon entropy (bits/byte) of [data, data + n). This is the cheap,
    // build-agnostic way to tell ciphertext from plaintext: GameAssembly's
    // executable sections are encrypted in-memory until the game's IL2CPP init
    // decrypts them, and ciphertext sits near 8.0 bits/byte while real x86 code
    // sits near 6.0-6.5. be_stage::executable_sections_decrypted() uses the same
    // signal for its whole-.text decrypt gate; this is the per-address form for
    // the resolve_image wait.
    inline double byte_entropy(const uint8_t* data, size_t n) {
        if (!n) return 0.0;
        size_t counts[256] = {};
        for (size_t i = 0; i < n; ++i) ++counts[data[i]];
        double h = 0.0;
        for (size_t c : counts) {
            if (!c) continue;
            const double p = static_cast<double>(c) / static_cast<double>(n);
            h -= p * std::log2(p);
        }
        return h;
    }

    // True while the code at `addr` is still ciphertext. Samples a fixed window
    // at `addr` and compares its entropy against a threshold that sits well below
    // the ~8.0 ciphertext figure and well above the ~6.0 plaintext figure. The
    // ~4 KB read per sample is boot-path-only: code_callable() caches the first
    // plaintext observation so the per-frame gate never pays it, and
    // wait_for_decrypt() polls it at 50 ms on the boot thread. Bounds-checked
    // against [module_base, module_base+module_size).
    inline bool code_still_encrypted(UINT64 addr) {
        constexpr size_t kSample = 0x1000;
        constexpr double kThreshold = 7.0;
        const UINT64 base = reinterpret_cast<UINT64>(module_base);
        if (!base || !module_size || addr < base)
            return false;
        const UINT64 off = addr - base;
        if (off >= module_size || static_cast<size_t>(module_size - off) < kSample)
            return false;
        return byte_entropy(reinterpret_cast<const uint8_t*>(addr), kSample) > kThreshold;
    }

    // --------------------------------------------------- decrypt-ready signal ----
    //
    // ONE signal for "GameAssembly's executable sections are decrypted / the code
    // is readable". Set once and never reset (decrypt is one-way for the life of
    // the process). The atomic flag is the hot-path read; the manual-reset event
    // is the waitable form so boot-path waiters subscribe and wake the moment the
    // signal fires instead of blind-sleeping.
    //
    // Producers:
    //   * be_stage::run() -- the authoritative whole-image entropy scan, wired
    //     through the decrypt-ready callback registered in dllmain.cpp (be_stage
    //     itself stays self-contained and never includes this header).
    //   * code_callable() / wait_for_decrypt() -- the per-address gate, the first
    //     time it observes a plaintext symbol.
    //   * il2cpp::gc_code_still_encrypted() -- the first time the GC
    //     export cluster reads plaintext.
    //
    // The flag is false until the game's IL2CPP init has decrypted GameAssembly's
    // executable sections. Read on the hot path as one relaxed atomic load, so the
    // per-symbol gate costs ~1 ns there instead of a 4 KB entropy scan per call.
    // The whole encrypted region decrypts in one pass (be_stage's whole-image scan
    // checks exactly that signal), so one observation of plaintext is evidence for
    // every symbol.
    inline std::atomic<bool>& executable_sections_decrypted() {
        static std::atomic<bool> decrypted{false};
        return decrypted;
    }

    // Waitable form of the same flag. Manual-reset and process-lifetime: once the
    // code is decrypted it stays decrypted, so the event is never reset and never
    // closed (the mod lives for the whole process). The magic static guarantees a
    // single instance across every TU, exactly like the flag above.
    inline HANDLE& decrypt_ready_event() {
        static HANDLE evt = CreateEventW(nullptr, /*manual_reset=*/TRUE,
                                         /*initial_state=*/FALSE, nullptr);
        return evt;
    }

    // Publish the signal exactly once: set the flag, then pulse the event so any
    // waiter wakes. Idempotent and cheap on the hot path -- the relaxed exchange
    // short-circuits every call after the first, so the SetEvent runs once.
    inline void mark_executable_sections_decrypted() {
        if (executable_sections_decrypted().exchange(true, std::memory_order_relaxed))
            return; // already published
        if (const HANDLE evt = decrypt_ready_event())
            SetEvent(evt);
    }

    // Wait up to `timeout_ms` for the decrypt-ready signal. True when the signal
    // has fired (code is decrypted), false when it timed out or the event could
    // not be created. A false return does NOT itself mean "still encrypted" --
    // callers re-check their own observable after this, so a timeout is the same
    // bounded, fail-closed shape as the old blind Sleep.
    // --------------------------------------------------- boot-abort signal ----
    //
    // Published by be_stage on its identity-mismatch path, after the decrypted
    // dump has been saved: "stop loading the addon here". One consumer only --
    // dllmain's init() checks it at the choke point before il2cpp_offsets::init()
    // resolves anything against a profile for a different build -- so it is a
    // plain atomic flag with no event to wait on. Set-once, never reset, same
    // lifetime shape as the decrypt signal above.
    inline std::atomic<bool>& boot_aborted() {
        static std::atomic<bool> aborted{false};
        return aborted;
    }

    inline void signal_boot_abort() {
        boot_aborted().exchange(true, std::memory_order_relaxed);
    }

    inline bool boot_abort_signalled() {
        return boot_aborted().load(std::memory_order_relaxed);
    }

    inline bool wait_for_decrypt_signal(DWORD timeout_ms) {
        if (executable_sections_decrypted().load(std::memory_order_relaxed))
            return true;
        const HANDLE evt = decrypt_ready_event();
        if (!evt)
            return false;
        return WaitForSingleObject(evt, timeout_ms) == WAIT_OBJECT_0;
    }

    // Poll-cadence replacement for a boot retry loop whose condition is NOT the
    // decrypt flag itself (e.g. domain table built, class initialized). Before the
    // signal fires it subscribes (wakes the moment decrypt completes); after it
    // fires it sleeps the interval, so a condition that lags decrypt -- the game
    // building the domain/assembly table a moment later -- is still polled on the
    // original cadence rather than busy-spun.
    inline void wait_decrypt_ready_or_sleep(DWORD interval_ms) {
        if (!executable_sections_decrypted().load(std::memory_order_relaxed))
            wait_for_decrypt_signal(interval_ms);
        else
            Sleep(interval_ms);
    }

    // The uniform per-symbol decrypt gate. A `plaintext` symbol is always
    // callable; a `code` symbol's resolved body/thunk must be plaintext before
    // it is resolved or called. Allocation-free and O(1) after the first decrypt
    // observation: the only hot-path cost is one relaxed atomic load plus the
    // decrypt_gate bool and the unity6000 runtime check. Returns false only
    // while a `code` symbol is still ciphertext on a Unity 6 runtime.
    inline bool code_callable(const void* ptr, bool decrypt_gate) {
        if (!decrypt_gate || !unity6000_runtime())
            return true;
        if (executable_sections_decrypted().load(std::memory_order_relaxed))
            return true;
        if (!code_still_encrypted(reinterpret_cast<UINT64>(ptr))) {
            mark_executable_sections_decrypted();
            return true;
        }
        return false;
    }

    // Bounded boot-path wait for a `code` symbol's body to decrypt. Only
    // resolve_profile_symbol calls this, on the boot thread, before any
    // per-frame hook runs -- the same shape as resolve_image's domain wait. The
    // per-frame call wrappers never wait: they fail closed through
    // code_callable() and retry next frame.
    inline bool wait_for_decrypt(const void* ptr) {
        // The region was already proven decrypted (an earlier symbol observed
        // plaintext and flipped the flag): do not re-scan this symbol's window,
        // which may legitimately stay high-entropy even after the region
        // decrypted. Failing closed here would reject a callable symbol.
        if (executable_sections_decrypted().load(std::memory_order_relaxed))
            return true;
        constexpr DWORD kUnlockTimeoutMs = 120000;
        const DWORD started = GetTickCount();
        while (code_still_encrypted(reinterpret_cast<UINT64>(ptr))) {
            const DWORD elapsed = GetTickCount() - started;
            if (elapsed > kUnlockTimeoutMs)
                return false;
            // Subscribe to the single decrypt-ready signal instead of a blind
            // 50 ms sleep. When it fires the whole region is decrypted and the
            // symbol is callable even if its own 4 KB window still scans
            // high-entropy (same reasoning as the early return above); on timeout
            // the loop re-checks the actual condition -- bounded, fail-closed,
            // nothing blocks.
            if (wait_for_decrypt_signal(kUnlockTimeoutMs - elapsed))
                break;
        }
        mark_executable_sections_decrypted();
        return true;
    }

    // Resolve a GameAssembly code RVA BEFORE init() has run. init() does the
    // field-offset resolution that needs the post-fill metadata (the
    // il2cpp_class_* export cluster), but a guard that only needs a BODY ADDRESS
    // (module base + RVA) must not wait for it: the metadata registration
    // s_Il2CppMetadataRegistration->types[] finishes filling while
    // wait_for_domain_assemblies() polls Assembly::s_Assemblies, and a guard whose
    // job is to cover the materializer's reads of that very array must be in
    // place before that fill completes.
    //
    // Resolves the base straight off the already-mapped GameAssembly module
    // (GetModuleHandleW works for the manual-mapped image exactly as it does for
    // init() and wait_for_domain_assemblies()), then gates on the single
    // decrypt-ready signal: the body is code in .text, ciphertext until the
    // whole-image decrypt, and be_stage::run() publishes that signal the moment
    // its whole-image entropy scan observes the executable sections plaintext.
    // Waiting FIRST means the module handle below is already valid (be_stage
    // obtained it via GetModuleHandleW before it could observe the decrypt) and
    // the bytes at `rva` are patchable. Returns 0 when the module is absent, the
    // RVA is out of range, or decrypt has not been observed within `timeout_ms`.
    inline uintptr_t code_body_rva_pre_init(uintptr_t rva, DWORD timeout_ms = 120000) {
        if (!wait_for_decrypt_signal(timeout_ms))
            return 0;
        const HMODULE ga = GetModuleHandleW(L"GameAssembly.dll");
        if (!ga)
            return 0;
        MODULEINFO info{};
        if (!GetModuleInformation(GetCurrentProcess(), ga, &info, sizeof(info))
            || !info.SizeOfImage)
            return 0;
        if (rva >= info.SizeOfImage)
            return 0;
        return reinterpret_cast<uintptr_t>(info.lpBaseOfDll) + rva;
    }

    // True during the mod's one-time boot init (the init() worker thread: module
    // init, default-feature init, hook install). While it is true,
    // il2cpp_class_initialized may force Class::Init once to populate a class's
    // tables -- safe, because no raid has run and no parent has been freed to GC
    // poison (-1). Cleared once boot finishes, so every later per-frame resolve
    // is observe-only and never forces Class::Init on a possibly-freed parent
    // (the 0x5D9121 ACCESS_VIOLATION). Same single-instance accessor shape as
    // export_fallback_count() below.
    inline bool& boot_resolve() {
        static bool active = true;
        return active;
    }

#define PATTERN(pattern) reinterpret_cast<PVOID>(scan::find_pattern(pattern, reinterpret_cast<char*>(module_base), module_size))
#define PATTERN_CALL(pattern) reinterpret_cast<PVOID>(scan::find_pattern_xref(pattern, reinterpret_cast<char*>(module_base), module_size, 1, 5))
#define EXPORT_OF(name) reinterpret_cast<PVOID>(get_export_addr(module_base, name))

    inline PVOID il2cpp_class_from_name;
    inline PVOID il2cpp_class_get_fields;
    inline PVOID il2cpp_class_get_interfaces;
    inline PVOID il2cpp_class_get_methods;
    inline PVOID il2cpp_class_get_nested_types;
    inline PVOID il2cpp_class_get_field_from_name;
    inline PVOID il2cpp_class_get_method_from_name;
    inline PVOID il2cpp_domain_assembly_open;
    inline PVOID il2cpp_domain_get_assemblies;
    inline PVOID il2cpp_field_static_get_value;
    inline PVOID il2cpp_field_static_set_value;
    inline PVOID il2cpp_field_get_value_object;
    inline PVOID il2cpp_string_new;
    inline PVOID il2cpp_type_get_object;
    inline PVOID il2cpp_array_new;
    inline PVOID il2cpp_object_new;
    inline PVOID il2cpp_runtime_class_init;

    // Unity 6 token-less BODY RVAs (profile 1.3.5.1.48982, GameDump/135148982).
    //
    // In this build the il2cpp_class_* exports are token-guarded wrappers: the
    // public N-arg API is an (N+1)-arg wrapper whose last register holds a caller
    // token, and a guard memcmp's it against a TLS-derived 32-byte value (or a
    // fixed 32-byte constant for get_nested_types/get_methods) before tail-calling
    // the real body. A forged non-null token cannot pass that comparison, so the
    // mod calls the token-less BODIES directly instead of the wrapped exports.
    //
    // These are the unguarded bodies the wrappers tail-call (class_from_name,
    // field_from_name, method_from_name, nested_types) plus the prime helpers for
    // the two accessors whose bodies are inlined in the wrapper (get_fields ->
    // Class::Init, get_methods -> the lazy methods builder). They are relative to
    // GameAssembly's image base and are resolved as module_base + rva at call time,
    // only when unity6000_runtime() is true.
    namespace unity6_body {
        // 1.4.0.1.49629: the IL2CPP runtime block moved by +0x1F0 from
        // 1.4.0.0.49581.  The compatibility profile carries the same values;
        // these fallbacks keep the compile-time default aligned with it.
        inline constexpr uintptr_t class_from_name          = 0x66F680; // (image, ns, name) -> Il2CppClass*
        inline constexpr uintptr_t class_get_field_from_name = 0x5F2850; // (klass, name) -> FieldInfo*
        inline constexpr uintptr_t class_get_method_from_name = 0x5F2910; // (klass, name, argsCount, flags=0) -> MethodInfo*
        inline constexpr uintptr_t class_get_nested_types    = 0x5F2A10; // (klass, iter) -> Il2CppClass*
        inline constexpr uintptr_t class_init                = 0x5F64B0; // (klass) -> Class::Init (full init)
        inline constexpr uintptr_t class_from_type           = 0x5F1E40; // (type, throwOnError) -> Class::FromIl2CppType (token-less body behind il2cpp_class_from_type)
        inline constexpr uintptr_t generic_class_create_class = 0x66EC10; // (gclass, throwOnError) -> il2cpp::vm::GenericClass::CreateClass -- the single Boehm MetadataCalloc birth of an inflated generic class (reached via the inlined GetClass from Class::FromIl2CppType, AND via MetadataCache::GetGenericInstanceType on the reflection path that bypasses FromIl2CppType). MidHooked by class_init_observe.h at body+0x81 (after `call MetadataCalloc`; rax = fresh klass).
        // (allocator_ctx, count, size) -> void* MetadataCalloc -- the single bump
        // allocator that backs EVERY IL2CPP metadata allocation on the Boehm heap
        // (il2cpp::vm::MetadataAllocator). GenericClass::CreateClass calls it at
        // 0x653CCC with count=1 and size=0x138+fields*16, but it also births every
        // other Il2CppClass / Il2CppGenericClass / field / method / param, so hooking
        // it attributes each freed Boehm-heap klass to its allocating caller, not
        // just the CreateClass path. MidHooked by class_init_observe.h at body+0x53
        // (the `mov r8,rdi` right before the memset tail-jmp; rcx = fresh allocation,
        // rdi = count*size, caller return address at [rsp+0x28]).
        inline constexpr uintptr_t metadata_calloc = 0x64FFF0;
        inline constexpr uintptr_t class_get_methods_builder = 0x6003E0; // (&klass->methods, name, klass) -> MethodInfo**
        inline constexpr uintptr_t get_methods_name          = 0x75E0760; // "GetMethods" string literal (builder's lea target)
        // The object/runtime/string/type exports are also drifted in this build:
        // the resolver's order-based mapping lands on the wrong (adjacent) body.
        // These are the 1-arg bodies the stock il2cpp_api functions forward to,
        // called directly so the wrapper keeps its public arity.
        inline constexpr uintptr_t object_new                = 0x62FC40; // (klass) -> Object::New
        inline constexpr uintptr_t runtime_class_init        = 0x5FF8A0; // (klass) -> Runtime::ClassInit (runs cctor)
        inline constexpr uintptr_t string_new                = 0x686970; // (str) -> String::New (strlen + NewLen)
        inline constexpr uintptr_t type_get_object           = 0x664790; // (type) -> Reflection::GetTypeObject
        inline constexpr uintptr_t field_static_get_value    = 0x660310; // (field, value) -> Field::StaticGetValue (2-arg; LITERAL test + Class::SetupFields)
        inline constexpr uintptr_t field_static_set_value    = 0x6605B0; // (field, value) -> Field::StaticSetValue (2-arg)
        // Class::FromTypeDefinition body (GlobalMetadata.cpp:1649): takes a
        // TypeDefinitionIndex in ecx, builds the full Il2CppClass, and resolves
        // klass->parent / ->declaringType / ->byval_arg by reading
        // s_Il2CppMetadataRegistration->types[parentIndex | declaringTypeIndex |
        // byvalTypeIndex] and forwarding those to Class::FromIl2CppType (0x5D6E80).
        // This is the "materializer" whose `mov rcx,[rcx+rax*8]` load of
        // types[TypeIndex] is the read side of the type-clobber crash.
        inline constexpr uintptr_t type_info_materializer   = 0x618490;
        // EFT.MovementContext.UpdateStrengthCurveCache -- the managed body whose
        // final `movss [rbx+38Ch],xmm6` store is the WRITER of the far-teleport:
        // RunSpeedMultiplier (PerkRuntimeState.GetNumericValue(_, 12)) lands in
        // <SprintingSpeedPerkMultiplier>k__BackingField (0x38C), and a NaN there
        // propagates into motion. module/movement_speed_guard.h MidHooks that store
        // (body + 0x1B7) and rejects an absurd value. Entry RVA measured from
        // ISIL-references/135148982 (UpdateStrengthCurveCache disassembly) and
        // cross-checked against GameAssembly_decrypted.dll's `il2cpp` section
        // (plaintext, instruction-for-instruction match).
        inline constexpr uintptr_t movement_context_update_strength_curve_cache = 0x9A5530;
        // EFT.MovementContext.DirectApplyMotion -- the per-frame motion APPLIER, where a
        // (possibly NaN) motion Vector3 is divided by deltaTime into InputMotion (0x338/0x340,
        // the per-frame velocity) and then applied to the CharacterController via the vtable
        // `Move` (the transform-position write). It is the single non-overridden chokepoint
        // every ApplyMotion path converges on (both the base and ClientPlayerMovementContext
        // overrides only schedule `_scheduledMotion`; this is where it turns into velocity and
        // position). module/motion_nan_guard.h MidHooks the first motion read (body + 0x85,
        // `movsd xmm0,[rsi]`, F2 0F 10 06) and, when the motion is non-finite, jumps to the
        // epilogue (body + 0x459, `movaps xmm8,[rsp+0x50]`) so the NaN never reaches velocity
        // or position. Entry RVA measured from ISIL-references/135148982 (DirectApplyMotion
        // disassembly) and cross-checked against GameAssembly_decrypted.dll's `il2cpp` section
        // (plaintext, instruction-for-instruction match; entry bytes 48 89 74 24 20 57 48 81
        // EC 80 00 00 00).
        inline constexpr uintptr_t movement_context_direct_apply_motion = 0x9A6C90;
        // EFT.SimpleCharacterController.SingleMove -- the depenetration body whose final
        // `movsd [rbx+0xc0],xmm6` store is the WRITER of the -nan(ind) transform/muzzle
        // position: ResolvePenetration computes a resolvedPoint (which can be NaN when
        // walking through debris), and SingleMove stores it into _currentPosition (0xC0).
        // module/sc_position_guard.h MidHooks the first store (body + 0x304, the x/y half,
        // F2 0F 11 B3 C0 00 00 00) and, when the value is non-finite, rewrites xmm6's low 64 bits
        // and esi (the z half, `mov dword ptr [rbx+0xc8],esi`, 89 B3 C8 00 00 00) to the cached
        // last-finite position and lets both stores run, so _currentPosition is always written
        // finite instead of keeping a stale NaN. Entry RVA measured from ISIL-references/135148982
        // (SingleMove disassembly) and cross-checked against GameAssembly_decrypted.dll's
        // `il2cpp` section (plaintext, instruction-for-instruction match; entry bytes
        // 48 8B C4 48 89 58 10 48 89 68 18 48 89 70 20).
        inline constexpr uintptr_t simple_character_controller_single_move = 0x1F6CB80;
        // UnityEngine.Transform.set_position (Vector3 by pointer) -- the managed IL2CPP wrapper
        // whose final `call rax` commits the position through the native injected
        // Transform_set_position_Injected(m_CachedPtr, &value). A NaN here is the third write
        // path that bypasses both the SingleMove _currentPosition store (sc_position_guard) and
        // the DirectApplyMotion motion read (motion_nan_guard): any game code that sets
        // `transform.position = ...` directly commits through this body. The 12-byte Vector3
        // `value` is passed BY REFERENCE -- rdx at entry holds &value, `mov rsi,rdx` (entry+0x11)
        // keeps that pointer through the body, and the native commit reads x at [rsi], y at
        // [rsi+4], z at [rsi+8]. module/transform_position_guard.h MidHooks the `mov rdx,rsi`
        // immediately before the `call rax` (body + 0x68, 48 8B D6) and, when the Vector3 at
        // [rsi] is non-finite, jumps to the epilogue (body + 0x70, `mov rdi,[rsp+0x30]`,
        // 48 8B 7C 24 30) so the position keeps its last valid value. Entry RVA from dump.cs
        // (UnityEngine.Transform, TypeDefIndex 23731) and cross-checked against
        // GameAssembly_decrypted.dll's `il2cpp` section (entry bytes 48 89 5C 24 10 56 48 83
        // EC 20 80 3D).
        inline constexpr uintptr_t unityengine_transform_set_position = 0x551AED0;
        // UnityEngine.Transform.set_localPosition (Vector3 by pointer) -- the sibling managed IL2CPP
        // wrapper to set_position whose final `call rax` commits the LOCAL position through the native
        // injected Transform_set_localPosition_Injected(m_CachedPtr, &value). A NaN here is the fourth
        // write path candidate that bypasses set_position (transform_position_guard), the SingleMove
        // _currentPosition store (sc_position_guard) and the DirectApplyMotion motion read
        // (motion_nan_guard): any game code that sets `transform.localPosition = ...` directly commits
        // through this body. The 12-byte Vector3 `value` is passed BY REFERENCE -- rdx at entry holds
        // &value, `mov rsi,rdx` (entry+0x11) keeps that pointer through the body, and the native commit
        // reads x at [rsi], y at [rsi+4], z at [rsi+8]. module/transform_local_position_guard.h
        // MidHooks the `mov rdx,rsi` immediately before the `call rax` (body + 0x68, 48 8B D6) and,
        // when the Vector3 at [rsi] is non-finite, jumps to the epilogue (body + 0x70,
        // `mov rdi,[rsp+0x30]`, 48 8B 7C 24 30) so the local position keeps its last valid value.
        // Entry RVA from dump.cs (UnityEngine.Transform, TypeDefIndex 23731) and cross-checked against
        // GameAssembly_decrypted.dll's `il2cpp` section (entry bytes 48 89 5C 24 10 56 48 83 EC 20 80 3D,
        // identical to set_position's prologue).
        inline constexpr uintptr_t unityengine_transform_set_local_position = 0x551B040;
        // RenderStackStructure.ScopeMaskRenderingStructure.ScopeOverlayRenderer.RecordLens
        // (TypeDefIndex 19380, dump.cs RVA 0x4AF7F90 / Offset 0x4AF6990 / VA 0x184AF7F90).
        // The modern RenderStack scope path's per-frame record: it reads
        // this._featureContext.<Camera>k__BackingField and calls
        // Camera.get_nonJitteredProjectionMatrix, then CommandBuffer.SetGlobalMatrix(
        // Shader.PropertyToID("_ScopeLensNonJitteredProj"), ...) and SetGlobalVector(
        // Shader.PropertyToID("_ScopeLensCoverage"), ...). module/scope_lens_record_hook.h
        // InlineHooks this entry to capture the lens camera's projection so the ESP
        // section-7 cull can reconstruct the scope-glass circle without the retired
        // mesh pipeline. Entry RVA measured from ISIL-references/135148982
        // (ScopeOverlayRenderer.txt RecordLens disassembly) and dump.cs; cross-checked
        // against GameAssembly_decrypted.dll's `il2cpp` section.
        inline constexpr uintptr_t scope_overlay_renderer_record_lens = 0x4AF7F80;

        // Resolve a unity6_body RVA at call time. Prefer the value recorded for
        // `symbol_name` in the loaded compatibility profile, and fall back to the
        // compile-time `fallback_rva` constant when the profile is absent or has
        // no entry for it -- a no-profile/older-profile boot must never regress.
        // The profile's native symbol carries the same module-relative RVA form
        // as the constants above, so both paths are module_base + rva.
        inline uintptr_t addr(const char* symbol_name, uintptr_t fallback_rva) {
            // No base, no resolution. Pre-init callers must use
            // code_body_rva_pre_init (GetModuleHandle base). Returning
            // module_base+fallback with module_base==0 hands back the bare
            // RVA as an absolute pointer -- and once the decrypt flag is set
            // the gate below passes it, so a MidHook::create on it faults in
            // the disassembler (2026-12-15 pid 16776: be_stage decrypt-ready
            // listener install, READ 0x635083 in ZydisCollectOptionalPrefixes).
            if (!module_base)
                return 0;
            uintptr_t resolved = reinterpret_cast<uintptr_t>(module_base) + fallback_rva;
            if (active_profile_loaded) {
                if (const auto* symbol = active_profile.find(symbol_name)) {
                    // An explicit profile entry with a null RVA means "not
                    // relocated for this build". Do not fall back to a stale
                    // compile-time RVA from another game build: fail closed so
                    // the optional guard skips instead of hooking random code.
                    if (!symbol->rva || *symbol->rva >= module_size)
                        return 0;
                    resolved = reinterpret_cast<uintptr_t>(module_base) + *symbol->rva;
                }
            }
            // Uniform decrypt gate: every unity6_body symbol is code in
            // GameAssembly's encrypted executable sections. Fail closed (0)
            // while still ciphertext; the per-frame call wrappers already treat
            // a null target as "retry next frame". The 4 KB entropy scan only
            // runs until the first decrypt observation flips
            // executable_sections_decrypted(), so the hot path is one relaxed
            // atomic load.
            if (!code_callable(reinterpret_cast<const void*>(resolved), /*decrypt_gate=*/true))
                return 0;
            return resolved;
        }
    }

    inline PVOID resolve_pattern(const std::string& pattern) {
        if (pattern.empty())
            return nullptr;
        if (pattern.starts_with("E8") || pattern.starts_with("E9"))
            return PATTERN_CALL(pattern);
        return PATTERN(pattern);
    }

    inline PVOID resolve_pattern_with_retry(const std::string& pattern, int retries = 3, int retry_delay_ms = 150) {
        for (int i = 0; i < retries; i++)
        {
            PVOID result = resolve_pattern(pattern);
            if (result)
                return result;

            logger::warn(
                "Pattern resolve failed, retry " + std::to_string(i + 1) + "/" + std::to_string(retries));
            // A pattern that misses on the boot path usually misses because the
            // bytes are still ciphertext. Wait on the decrypt-ready signal (up to
            // the old retry_delay_ms) instead of a blind Sleep: a decrypt that
            // finishes early retries immediately, and one that does not keeps the
            // same bounded cadence. The retry count is unchanged, so a genuinely
            // wrong pattern still fails closed after `retries`.
            wait_for_decrypt_signal(static_cast<DWORD>(retry_delay_ms));
        }
        return nullptr;
    }

    // Uppercase hex, for the diagnostics. std::format is available but pulling
    // it in for three call sites in a header every TU includes is not worth
    // the compile time, and _snprintf_s needs no <format>.
    inline std::string hex_u64(UINT64 v) {
        char b[24];
        _snprintf_s(b, sizeof(b), _TRUNCATE, "%llX", static_cast<unsigned long long>(v));
        return b;
    }

    // ---- deterministic "GameAssembly IL2CPP init finished" gate --------------
    //
    // Polls a real observable (il2cpp::vm::Assembly::s_Assemblies) instead of the
    // blind 500 ms settle commit 34494e9ef used, then adds a fixed post-signal
    // settle. The observable is the std::vector<const Il2CppAssembly*> that
    // il2cpp::vm::MetadataCache::Initialize() fills via Assembly::Register during
    // Runtime::Init (libil2cpp-archive-6000.5.7/vm/MetadataCache.cpp:217). The
    // vector object's three std::vector pointers (_Myfirst, _Mylast, _Myend) sit
    // in the zero-fill (bss-style) tail of GameAssembly's plaintext .data section
    // at RVA 0x75E05B0 for 1.3.5.1.48982; before init all three are null, and
    // after the first assembly registers _Myfirst < _Mylast.
    //
    // That begin != end transition is EARLY, not "domain fully ready":
    // MetadataCache::Initialize() is called at the TOP of Runtime::Init(), so
    // s_Assemblies goes non-empty while the rest of il2cpp_init is still running
    // (GC finalizer init, Domain::GetCurrent, class-defaults, and
    // g_il2cpp_is_fully_initialized all happen later). The transition still
    // implies the executable sections are decrypted (MetadataCache::Initialize
    // cannot run while they are ciphertext), so it removes the decrypt half of the
    // race; the +500 ms settle that follows covers the still-in-progress init half
    // so the mod's export resolution / cctor-hook install / boot_resolve
    // force-inits do not collide with it.
    //
    // Observed by reading the two pointers straight out of .data, so it needs no
    // resolved export and no code execution: it is safe BEFORE init() has
    // resolved anything (init() is where wait_for_decrypt() used to spin on
    // ciphertext). Bounded; the existing wait_for_decrypt() / resolve_image()
    // domain wait stay as the fail-closed net for a genuinely slow init.
    //
    // The RVA is build-specific and is only trusted when a Unity 6 compatibility
    // profile identifies this exact build (SizeOfImage + timestamp match).
    // Legacy Unity 2022 builds neither encrypt nor race, so "not Unity 6" is a
    // pass, not a failure. Re-derive the RVA from the decrypted GameAssembly.dll
    // exactly like unity6_body: disassemble il2cpp_domain_get_assemblies
    // (0x66a8e0) or Assembly::Load (0x5d6bc0) -- their [rip+...] loads both
    // resolve to 0x75E05B0 (_Myfirst) and 0x75E05B8 (_Mylast). The earlier
    // 0x76005B0 was an off-by-0x20000 slip: RIP-relative displacement is taken
    // from the NEXT instruction, so 0x66A8E7 + 0x6F75CD1 = 0x75E05B8.
    inline void wait_for_domain_assemblies() {
        const HMODULE ga = GetModuleHandleW(L"GameAssembly.dll");
        if (!ga)
            return; // init() reports "GameAssembly.dll not loaded" right after

        compatibility_profile::Profile profile;
        std::string detail;
        if (compatibility_profile::Profile::load_for_module(ga, profile, detail)
                != compatibility_profile::LoadResult::Loaded
            || profile.il2cpp_runtime() != compatibility_profile::Il2CppRuntime::Unity6000)
            return; // legacy or unmatched build: no Unity 6 decrypt/domain race

        constexpr uintptr_t kAssembliesVectorRva = 0x78AA650; // &Assembly::s_Assemblies (_Myfirst), 1.4.0.1.49629
        MODULEINFO info{};
        if (!GetModuleInformation(GetCurrentProcess(), ga, &info, sizeof(info))
            || !info.SizeOfImage
            || kAssembliesVectorRva + 2 * sizeof(uintptr_t) > info.SizeOfImage) {
            logger::warn("boot: s_Assemblies RVA 0x" + hex_u64(kAssembliesVectorRva) +
                " is outside GameAssembly; skipping the domain-assembly wait");
            return;
        }

        const auto base = reinterpret_cast<uintptr_t>(info.lpBaseOfDll);
        const uintptr_t addr_first = base + kAssembliesVectorRva;
        const uintptr_t addr_last = addr_first + sizeof(uintptr_t);
        // Diagnostics for the 2026-11-28 timeout: the raw pointer pair tells us
        // whether the vector ever goes non-zero (wrong signal), stays
        // high-entropy/encrypted-looking (wrong section), or the read address is
        // simply the wrong RVA. One line up front, then every ~10 s and once on
        // timeout, so a 120 s stall leaves a readable timeline instead of one
        // final "not built" line.
        logger::info("boot: polling Assembly::s_Assemblies at first=0x" + hex_u64(addr_first) +
            " last=0x" + hex_u64(addr_last) + " (RVA 0x" + hex_u64(kAssembliesVectorRva) +
            "), module base=0x" + hex_u64(base) + " size=0x" + hex_u64(info.SizeOfImage));

        constexpr DWORD kTimeoutMs = 120000;
        constexpr DWORD kDiagIntervalMs = 10000;
        constexpr DWORD kSettleMs = 500;
        const DWORD started = GetTickCount();
        DWORD next_diag = started + kDiagIntervalMs;
        UINT64 polls = 0;

        // The domain/assembly table can only go non-empty after the executable
        // sections decrypt (MetadataCache::Initialize runs decrypted code).
        // Subscribe to the single decrypt-ready signal first instead of
        // blind-polling s_Assemblies through the decrypt phase. The remaining
        // budget is shared with the poll below, so a slow decrypt + slow init
        // still has one 120 s ceiling.
        {
            const DWORD elapsed = GetTickCount() - started;
            if (elapsed < kTimeoutMs && !wait_for_decrypt_signal(kTimeoutMs - elapsed))
                logger::warn("boot: decrypt-ready signal not observed; polling "
                    "Assembly::s_Assemblies anyway (legacy runtime or slow decrypt)");
        }

        for (;;) {
            const uintptr_t first = *reinterpret_cast<const uintptr_t*>(addr_first);
            const uintptr_t last = *reinterpret_cast<const uintptr_t*>(addr_last);
            if (first != 0 && last != 0 && first < last) {
                // s_Assemblies goes non-empty as soon as MetadataCache::Initialize
                // registers the assemblies -- BEFORE il2cpp_init has finished the
                // rest of Runtime::Init (GC finalizer, Domain::GetCurrent, class
                // defaults, g_il2cpp_is_fully_initialized). The signal is therefore
                // early, not "fully ready": add a fixed settle so the mod's export
                // resolution / cctor-hook install / boot_resolve force-inits do not
                // race the game's still-in-progress il2cpp_init. The settle is
                // post-signal (not the blind pre-signal delay commit 34494e9ef used)
                // and is not part of the poll's timeout budget.
                logger::info("boot: domain/assembly table built after " +
                    std::to_string(GetTickCount() - started) + " ms, " +
                    std::to_string(polls) + " poll(s); first=0x" + hex_u64(first) +
                    " last=0x" + hex_u64(last) +
                    "; settling " + std::to_string(kSettleMs) + " ms");
                // Fixed post-signal settle, kept deliberately: s_Assemblies goes
                // non-empty at the TOP of Runtime::Init, before the rest of
                // il2cpp_init finishes, and there is no in-process observable for
                // "init finished" to wait on. This is a ready-settle, not a
                // decrypt-settle, so it is not driven by the decrypt-ready signal.
                Sleep(kSettleMs);
                logger::info("boot: post-signal settle done after " +
                    std::to_string(GetTickCount() - started) + " ms total");
                return;
            }
            ++polls;
            const DWORD now = GetTickCount();
            if (now >= next_diag) {
                logger::info("boot: s_Assemblies not yet built at " +
                    std::to_string(now - started) + " ms (" +
                    std::to_string(polls) + " polls); first=0x" + hex_u64(first) +
                    " last=0x" + hex_u64(last));
                next_diag = now + kDiagIntervalMs;
            }
            if (now - started > kTimeoutMs) {
                logger::warn("boot: domain/assembly table not built within " +
                    std::to_string(kTimeoutMs) + " ms (last first=0x" + hex_u64(first) +
                    " last=0x" + hex_u64(last) + "); proceeding to init(), whose "
                    "bounded decrypt/domain waits remain the fail-closed net");
                return;
            }
            // Poll cadence for a DIFFERENT observable (s_Assemblies), which goes
            // non-empty only after the decrypt signal has already fired. Before the
            // signal it subscribes (wakes the moment decrypt completes); after it,
            // the 50 ms cadence is preserved so the poll never busy-spins.
            wait_decrypt_ready_or_sleep(50);
        }
    }

    // Everything needed to tell "the export is missing" from "GetProcAddress is
    // lying", for one symbol. Called only on the failure path, so it costs
    // nothing when resolution works.
    //
    // Defined below. Declared here because report_export_failure() calls it, and
    // this header is included from translation units in several orders.
    inline void report_getprocaddress_state(const char* export_name, DWORD last_error, HMODULE target);

    // The last_error is sampled by the CALLER immediately after the
    // GetProcAddress and passed in, because this function's first act is to
    // format a string and that alone is enough to clobber the last error.
    inline void report_export_failure(const char* export_name, DWORD last_error) {
        logger::error("export: GetProcAddress(GameAssembly=" +
            hex_u64(reinterpret_cast<UINT64>(module_base)) + ", \"" +
            (export_name ? export_name : "?") + "\") returned NULL, GetLastError=" +
            std::to_string(static_cast<unsigned long>(last_error)) + " (0x" +
            hex_u64(static_cast<UINT64>(last_error)) + ")");

        // Which GameAssembly, because a manifest that matches one build and a
        // loader that hands you another is the cheapest explanation for
        // anything the export table says otherwise.
        wchar_t path[MAX_PATH]{};
        if (module_base && GetModuleFileNameW(module_base, path, MAX_PATH))
            logger::error("export: module path is "
                + module_paths::wide_to_utf8(std::wstring(path)));
        else
            logger::error("export: GetModuleFileNameW on the module returned 0");

        const scan::PeImageView view{
            reinterpret_cast<UINT64>(module_base),
            static_cast<UINT64>(module_size)
        };
        const scan::ExportLookup found = scan::find_export_by_hand(view, export_name);
        const std::string described = scan::describe_export_lookup(found, export_name);

        if (found.parsed && found.found) {
            // The table has it and the API did not. One sentence, not an
            // inference the reader has to make from two log lines.
            logger::error("export: VERDICT -- the export IS in the module's export table, so "
                "GetProcAddress is the failing party, not the manifest. " + described);
        }
        else if (found.parsed) {
            logger::error("export: VERDICT -- the name is genuinely NOT exported; the manifest is "
                "wrong for this build, or the resolver should use a pattern. " + described);
        }
        else {
            logger::error("export: VERDICT -- the hand lookup could not read the export table at "
                "all, so this is NOT evidence either way. " + described);
        }

        report_getprocaddress_state(export_name, last_error, module_base);
    }

    // Is our GetProcAddress itself replaced?
    //
    // Split out of report_export_failure() on 2026-10-02, and the split is the
    // point. It used to live there, which meant it only ran when the *direct
    // export read also failed* -- and the direct read never fails, because it
    // does not ask the loader anything. So the one measurement that would
    // confirm interception never ran in the case interception was suspected.
    // A diagnostic on the dead-end path is worse than none: it looks like
    // coverage.
    //
    // Why it matters now: the 2026-10-02 evidence is that GameAssembly.dll is
    // present in EnumProcessModulesEx(LIST_MODULES_ALL) -- so the loader does
    // list it and it was never unlinked -- while GetProcAddress and
    // GetModuleFileNameW both refuse it. That combination is a filter on those
    // two APIs for one module, not a missing list entry. This is the test that
    // distinguishes "our IAT entry was replaced" from "kernel32's GetProcAddress
    // is doing something policy-shaped", and it needs to run on the fallback
    // path rather than the failure path.
    inline void report_getprocaddress_state(const char* export_name, DWORD last_error, HMODULE target) {
        MODULEINFO kinfo{};
        const HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
        if (!kernel32 || !GetModuleInformation(GetCurrentProcess(), kernel32, &kinfo, sizeof(kinfo))
            || !kinfo.SizeOfImage)
        {
            logger::error("export: could not resolve a reference GetProcAddress for comparison "
                "(kernel32 handle, size, or export lookup failed).");
            return;
        }

        const scan::PeImageView k32{ reinterpret_cast<UINT64>(kernel32),
                                      static_cast<UINT64>(kinfo.SizeOfImage) };
        const auto real_gpa = scan::find_export_by_hand(k32, "GetProcAddress");
        if (!real_gpa.parsed || !real_gpa.found || real_gpa.forwarded)
        {
            logger::error("export: could not resolve a reference GetProcAddress for comparison.");
            return;
        }

        using GetProcAddressFn = FARPROC(WINAPI*)(HMODULE, LPCSTR);
        const auto fn = reinterpret_cast<GetProcAddressFn>(real_gpa.address);
        SetLastError(0);
        const auto via_hand = fn(target, export_name);
        const DWORD hand_err = GetLastError();
        SetLastError(0);
        const auto via_iat = GetProcAddress(target, export_name);

        char head[160];
        _snprintf_s(head, sizeof(head), _TRUNCATE,
            "export: reference GetProcAddress (from kernel32's own export table, bypassing our "
            "IAT) at 0x%s; our IAT GetProcAddress; target GetLastError=%lu",
            hex_u64(real_gpa.address).c_str(),
            static_cast<unsigned long>(last_error));

        if (via_hand && !via_iat)
        {
            logger::error(std::string(head) + " -- VERDICT: reference returned 0x" +
                hex_u64(reinterpret_cast<UINT64>(via_hand)) +
                " (GetLastError=" + std::to_string(static_cast<unsigned long>(hand_err)) +
                ") while ours returned NULL. Our IAT entry is REPLACED: a hook is filtering this "
                "module out of GetProcAddress. Nothing about the module changes over time, so no "
                "wait can help -- and this is not the mod's doing.");
        }
        else if (via_hand)
        {
            logger::warn(std::string(head) + " -- reference returned 0x" +
                hex_u64(reinterpret_cast<UINT64>(via_hand)) +
                " and so did ours on this call, so our IAT is NOT replaced: the denial is inside "
                "GetProcAddress itself, i.e. a policy applied to this module rather than a hook on "
                "the entry point.");
        }
        else
        {
            logger::error(std::string(head) +
                " -- both returned NULL, so the reference GetProcAddress denies it too. The "
                "denial is not specific to our import.");
        }
    }

    // Is the module still in the loader's module list?
    //
    // Read-only, and it exists because "the module is mapped but the loader does
    // not know it" is a strong claim that one line of evidence should settle
    // rather than leaving to be inferred. GetProcAddress and GetModuleFileNameW
    // both resolve a handle through that list, which is exactly the observed
    // pair of failures -- both null, with ERROR_MOD_NOT_FOUND, on a handle whose
    // bytes are demonstrably readable.
    //
    // Implemented with EnumProcessModulesEx rather than by walking the PEB's
    // InMemoryOrderModuleList by hand. The hand version was written first and
    // then removed: it needs PEB, PEB_LDR_DATA and LDR_DATA_TABLE_ENTRY, which
    // <windows.h> does not declare under WIN32_LEAN_AND_MEAN (which this project
    // sets), so it would have meant redeclaring loader structures and depending
    // on their field offsets on a path whose whole purpose is to diagnose
    // something subtle. A documented read-only API is the better instrument even
    // when the unchecked one is shorter. It also cannot write to loader memory,
    // which a hand walk does if you get the base-of-entry arithmetic wrong --
    // the exact bug the launcher has, per docs/AGENTS_TODO.md 3.1.
    // Pure query: does the loader still list this module?
    //
    // No logging, on purpose. This is now called from three places -- the boot
    // gate, after init(), and once on the fallback path -- and a diagnostic that
    // both answers a question and writes to the log cannot be called from a
    // place that only wants the answer. Logging lives in log_module_state().
    inline bool loader_lists_module(HMODULE module) {
        if (!module)
            return false;

        HMODULE found[1024];
        DWORD needed = 0;
        // LIST_MODULES_ALL means "every module", which is what we want: the
        // question is whether the loader still lists this one at all, and the
        // filtered variants could hide it for reasons of their own.
        if (!EnumProcessModulesEx(GetCurrentProcess(), found, sizeof(found),
                &needed, LIST_MODULES_ALL))
            return false;

        const DWORD count = needed / sizeof(HMODULE);
        const DWORD limit = (count > 1024) ? 1024 : count;
        const auto base = reinterpret_cast<UINT64>(module);
        for (DWORD i = 0; i < limit; ++i) {
            if (reinterpret_cast<UINT64>(found[i]) == base)
                return true;
        }
        return false;
    }

    inline DWORD loader_module_count() {
        HMODULE found[1024];
        DWORD needed = 0;
        if (!EnumProcessModulesEx(GetCurrentProcess(), found, sizeof(found),
                &needed, LIST_MODULES_ALL))
            return 0;
        const DWORD count = needed / sizeof(HMODULE);
        return (count > 1024) ? 1024 : count;
    }

    // Everything known about GameAssembly.dll at one instant, in one line.
    //
    // The reason this exists in the shape it does: the boot gate used to log
    // path="<not loaded>", which conflates two completely different states --
    // the module is absent, or the loader will not name a module that is
    // present. Those need opposite responses, and the ambiguous string is what
    // left the first diagnosis guessing. So: the handle, whether the loader
    // lists it, whether it will name it, the image extent we can read straight
    // off the PE headers, and how many modules are listed in total.
    //
    // `when` is free text so each call site names its own moment, which turns a
    // single ambiguous reading into a two-point timeline. If the membership
    // flips between the gate and the end of init, the unlink is racing startup
    // and a retry would have been worth something after all; if it is already
    // unlisted at the gate, the unlink happened before we were ever called and
    // the direct read is the only thing that could ever have worked.
    inline void log_module_state(const char* when) {
        const HMODULE ga = GetModuleHandleW(L"GameAssembly.dll");
        if (!ga) {
            logger::error(std::string("boot[") + when + "]: GameAssembly.dll is NOT loaded. "
                "GetModuleHandleW returned null, so there is nothing to resolve against.");
            return;
        }

        const auto base = reinterpret_cast<UINT64>(ga);
        const bool listed = loader_lists_module(ga);
        const DWORD module_count = loader_module_count();

        wchar_t path[MAX_PATH]{};
        const DWORD path_len = GetModuleFileNameW(ga, path, MAX_PATH);

        // The extent is read from the module's own PE header, with no loader
        // involved, which is the whole point: it works whether or not the module
        // is listed. Compared against the manifest's identity in prose by the
        // reader; printed here because it is the fact that proves "mapped and
        // readable" without appealing to anything but this process.
        const size_t extent = pe_resource::image_extent_at(
            reinterpret_cast<const std::byte*>(ga));

        std::string text = std::string("boot[") + when + "]: GameAssembly=";
        text += hex_u64(base);
        text += listed ? " LISTED" : " NOT-LISTED";
        text += std::to_string(module_count) + " module(s) enumerated; ";
        text += path_len ? ("named \"" + module_paths::wide_to_utf8(std::wstring(path)) + "\"")
                         : std::string("GetModuleFileNameW FAILED");
        char tail[96];
        _snprintf_s(tail, sizeof(tail), _TRUNCATE,
            "; SizeOfImage=0x%zX read from its own headers",
            static_cast<size_t>(extent));
        text += tail;

        if (!listed && path_len == 0) {
            text += ". Mapped and readable but unlisted: GetProcAddress and "
                    "GetModuleFileNameW will both fail on this handle. The export "
                    "table must be read directly.";
        }
        logger::info(text);
    }

    // How many required symbols the direct read had to answer, as opposed to
    // GetProcAddress. Zero means the fallback never fired and this launch tells
    // us nothing new; anything above zero means it did, and startup still
    // succeeded -- which is the positive confirmation the fallback needs, since
    // a launch that never hits the problem looks identical to one that fixed it.
    inline int& export_fallback_count() {
        static int count = 0;
        return count;
    }

    // Follow export E9/FF25 stubs (safe for domain_get / string_new style exports).
    //
    // 2026-10-02, and this is the fix the diagnostics pointed at. GetProcAddress
    // is tried first because it is the loader's canonical answer and the only
    // thing here that resolves a forwarder. It fails on some launches -- with
    // ERROR_MOD_NOT_FOUND, 126, and GetModuleFileNameW failing on the same
    // handle -- because GameAssembly.dll is mapped but not in the loader's
    // module list. Reading the export directory directly does not care, because
    // it never asks the loader anything.
    //
    // Both orders were tried in a live process before being written down here:
    // the hand reader returned the correct ordinal and RVA for all six symbols,
    // and an independent parse of the on-disk GameAssembly.dll agreed with it on
    // 6/6 (ord 31/103/111/186/207/232). So the fallback is not a guess that
    // happens to be tried second; it is the path that is known to work, and
    // GetProcAddress is now the optimistic one.
    inline PVOID resolve_export_body(const char* export_name) {
        UINT64 exp = get_export_addr(module_base, export_name);
        if (!exp) {
            // Sample GetLastError FIRST. Every line between the two would
            // clobber it, which is the whole reason the reporting is a
            // separate function taking the value as an argument.
            const DWORD last_error = GetLastError();

            const scan::PeImageView view{
                reinterpret_cast<UINT64>(module_base),
                static_cast<UINT64>(module_size)
            };
            const scan::ExportLookup by_hand = scan::find_export_by_hand(view, export_name);
            if (by_hand.parsed && by_hand.found && !by_hand.forwarded) {
                // ABSOLUTE address, not the RVA. follow_export_thunk() is handed
                // an address by the GetProcAddress path above, and it bounds
                // checks against [module_base, module_base + module_size) --
                // feed it a bare RVA and every hop is out of range, it returns
                // its input unchanged, and we call the head of the image.
                // by_hand.address is base + rva; by_hand.rva is the rva.
                const UINT64 absolute = by_hand.address;
                const UINT64 image_end = reinterpret_cast<UINT64>(module_base) + module_size;
                if (absolute < reinterpret_cast<UINT64>(module_base) || absolute >= image_end) {
                    // Should be impossible: find_export_by_hand bounds-checks
                    // every access and this is the same arithmetic. Asserting it
                    // anyway, because the consequence of being wrong is a call
                    // through a wild pointer into the game, and a failed assert
                    // is a far better outcome than that.
                    logger::error("export: hand-read RVA 0x" + hex_u64(by_hand.rva) +
                        " for \"" + std::string(export_name ? export_name : "?") +
                        "\" lands outside the image; refusing to call it.");
                    report_export_failure(export_name, last_error);
                    return nullptr;
                }
                logger::warn("export: GetProcAddress failed for \"" +
                    std::string(export_name ? export_name : "?") + "\" (GetLastError=" +
                    std::to_string(static_cast<unsigned long>(last_error)) +
                    ", " + (last_error == ERROR_MOD_NOT_FOUND
                        ? "ERROR_MOD_NOT_FOUND - the loader does not list this module"
                        : "see above") +
                    ") but the export is in the image; using the direct read at RVA 0x" +
                    hex_u64(by_hand.rva) + ". Waiting would not have helped.");
                ++export_fallback_count();
                // The "why" line, and it says the same thing for all six symbols,
                // so it fires once. A per-symbol repetition would be six identical
                // ERROR lines -- which is precisely the flood shape this project
                // keeps having to clean up afterwards. The WARN above already
                // names each symbol, so nothing is lost.
                static bool loader_list_reported = false;
                if (!loader_list_reported) {
                    loader_list_reported = true;
                    log_module_state("first export fallback");
                    // The one measurement that separates "our IAT entry is
                    // replaced" from "GetProcAddress applies a policy to this
                    // module". It used to live on the failure path, where the
                    // direct read always succeeds and so it never ran -- a
                    // diagnostic on the dead-end path is worse than none,
                    // because it looks like coverage.
                    report_getprocaddress_state(export_name, last_error, module_base);
                }
                exp = absolute;
            } else {
                report_export_failure(export_name, last_error);
                return nullptr;
            }
        }
        const UINT64 body = scan::follow_export_thunk(
            exp,
            reinterpret_cast<UINT64>(module_base),
            module_size);
        if (!scan::is_executable_image_address(
                body, reinterpret_cast<UINT64>(module_base), module_size)) {
            logger::error("export: resolved \"" + std::string(export_name ? export_name : "?") +
                "\" to non-executable or out-of-image memory; refusing to call it.");
            return nullptr;
        }
        return reinterpret_cast<PVOID>(body);
    }

    inline PVOID resolve_profile_symbol(const compatibility_profile::Symbol& symbol) {
        if (symbol.module != "GameAssembly.dll") return nullptr;

        std::vector<std::string> order = symbol.resolution_order;
        if (order.empty())
        {
            if (symbol.resolver == "export") order.push_back("export");
            else if (symbol.resolver == "pattern") order = {"pattern", "export"};
            else order.push_back("native");
        }

        PVOID result = nullptr;
        for (const auto& step : order)
        {
            if (step == "pattern")
            {
                for (const auto& pattern : symbol.patterns)
                {
                    if ((result = resolve_pattern_with_retry(pattern)) != nullptr)
                        break;
                }
            }
            else if (step == "export")
            {
                const std::string export_name = symbol.export_name.empty() ? symbol.name : symbol.export_name;
                result = resolve_export_body(export_name.c_str());
            }
            else if (step == "rva" || step == "native")
            {
                if (symbol.rva && *symbol.rva < module_size)
                    result = reinterpret_cast<PVOID>(reinterpret_cast<uintptr_t>(module_base) + *symbol.rva);
            }
            if (result) break;
        }

        if (!result) return nullptr;

        // Uniform decrypt gate: a `code` symbol's resolved body/thunk is
        // ciphertext until the game's IL2CPP init decrypts it. On the boot
        // resolve path it is safe to wait (bounded); the per-frame call
        // wrappers fail closed through code_callable() instead.
        if (symbol.decrypt_gate == compatibility_profile::DecryptGate::Code
            && unity6000_runtime()
            && !wait_for_decrypt(result)) {
            // One symbol's 4 KB entropy window stayed high past the decrypt
            // bound. The whole region decrypts in one pass, so if any earlier
            // symbol already proved plaintext this is a false positive and the
            // pointer is callable; if nothing decrypted yet the pointer may be
            // ciphertext, but failing the whole boot resolve over one window is
            // worse than keeping the pointer and letting the per-frame call
            // wrappers fail closed through code_callable(). Keep it either way.
            logger::warn(std::string("export: \"") + symbol.name +
                "\" stayed encrypted past the decrypt wait; keeping the resolved "
                "pointer and failing closed at call time instead");
        }
        return result;
    }

    inline bool init() {
        logger::info("Loading Il2CPP API");

        module_base = GetModuleHandleA("GameAssembly.dll");
        if (!module_base)
        {
            logger::error("GameAssembly.dll not loaded");
            return false;
        }

        MODULEINFO info = {};
        GetModuleInformation(GetCurrentProcess(), module_base, &info, sizeof(MODULEINFO));
        module_size = info.SizeOfImage;
        if (!module_size)
        {
            logger::error("GameAssembly.dll image size could not be read");
            return false;
        }

        std::string profile_detail;
        const auto profile_result = compatibility_profile::Profile::load_for_module(
            module_base, active_profile, profile_detail);
        if (profile_result != compatibility_profile::LoadResult::Loaded)
        {
            logger::error("IL2CPP compatibility profile rejected: " + profile_detail);
            return false;
        }
        active_profile_loaded = true;
        logger::info("IL2CPP compatibility profile loaded: " + profile_detail);

        struct ProfileEntry
        {
            const char* name;
            PVOID* target;
        };
        std::vector<ProfileEntry> profile_entries = {
            {"il2cpp_class_from_name", &il2cpp_class_from_name},
            {"il2cpp_class_get_nested_types", &il2cpp_class_get_nested_types},
            {"il2cpp_class_get_field_from_name", &il2cpp_class_get_field_from_name},
            {"il2cpp_class_get_method_from_name", &il2cpp_class_get_method_from_name},
            {"il2cpp_domain_assembly_open", &il2cpp_domain_assembly_open},
            {"il2cpp_domain_get_assemblies", &il2cpp_domain_get_assemblies},
            {"il2cpp_field_static_get_value", &il2cpp_field_static_get_value},
            {"il2cpp_field_static_set_value", &il2cpp_field_static_set_value},
            {"il2cpp_field_get_value_object", &il2cpp_field_get_value_object},
            {"il2cpp_string_new", &il2cpp_string_new},
            {"il2cpp_type_get_object", &il2cpp_type_get_object},
            {"il2cpp_array_new", &il2cpp_array_new},
            {"il2cpp_object_new", &il2cpp_object_new},
            {"il2cpp_runtime_class_init", &il2cpp_runtime_class_init},
            {"il2cpp_class_get_fields", &il2cpp_class_get_fields},
            {"il2cpp_class_get_interfaces", &il2cpp_class_get_interfaces},
            {"il2cpp_class_get_methods", &il2cpp_class_get_methods},
        };

        bool complete = true;
        for (const auto& entry : profile_entries)
        {
            const auto* symbol = active_profile.find(entry.name);
            if (!symbol)
            {
                logger::error(std::string("Compatibility profile is missing required symbol: ") + entry.name);
                complete = false;
                continue;
            }
            *entry.target = resolve_profile_symbol(*symbol);
            if (!*entry.target)
            {
                logger::error(std::string("Compatibility profile could not resolve required symbol: ") + entry.name);
                complete = false;
            }
            else
            {
                logger::debug("Profile resolved {}", entry.name);
            }
        }

        if (!complete)
        {
            logger::error("IL2CPP compatibility profile is incomplete; startup will stop safely");
            return false;
        }

        // Optional GC-handle APIs (il2cpp::gchandle_owner). Profiles
        // 1.3.5.1.48982+ carry these exports; older profiles do not, and
        // gchandle_owner then degrades to a raw pointer (no pin), leaving the
        // existing is_live_object re-acquire path to govern lifetime. A failed
        // resolve is warned rather than fatal: pinning is an optimisation of
        // lifetime ownership, not a boot prerequisite.
        if (const auto* symbol = active_profile.find("il2cpp_gchandle_new")) {
            if (PVOID resolved = resolve_profile_symbol(*symbol))
                il2cpp::gchandle_new_fn() = reinterpret_cast<il2cpp::gchandle_new_t>(resolved);
            else
                logger::warn("Compatibility profile could not resolve optional symbol: il2cpp_gchandle_new");
        }
        if (const auto* symbol = active_profile.find("il2cpp_gchandle_get_target")) {
            if (PVOID resolved = resolve_profile_symbol(*symbol))
                il2cpp::gchandle_get_target_fn() = reinterpret_cast<il2cpp::gchandle_get_target_t>(resolved);
            else
                logger::warn("Compatibility profile could not resolve optional symbol: il2cpp_gchandle_get_target");
        }
        if (const auto* symbol = active_profile.find("il2cpp_gchandle_free")) {
            if (PVOID resolved = resolve_profile_symbol(*symbol))
                il2cpp::gchandle_free_fn() = reinterpret_cast<il2cpp::gchandle_free_t>(resolved);
            else
                logger::warn("Compatibility profile could not resolve optional symbol: il2cpp_gchandle_free");
        }
        // Optional weak-link API (il2cpp::weak_link). This is the weak sibling of
        // il2cpp_gchandle_new: it registers a NON-owning disappearing link so get()
        // reads the GC's own "collected?" answer. Same degrade contract as the
        // pinned handles -- absent on older profiles, weak_link then returns the raw
        // pointer and the caller keeps its is_live_object re-acquire.
        if (const auto* symbol = active_profile.find("il2cpp_gchandle_new_weakref")) {
            if (PVOID resolved = resolve_profile_symbol(*symbol))
                il2cpp::weak_link_new_fn() = reinterpret_cast<il2cpp::weak_link_new_t>(resolved);
            else
                logger::warn("Compatibility profile could not resolve optional symbol: il2cpp_gchandle_new_weakref");
        }

        logger::info("IL2CPP API Loaded via compatibility profile");
        // Positive confirmation of the fallback, because a launch that never
        // hits the problem and a launch the fallback saved produce identical
        // logs otherwise. "0 by direct read" is a real result and worth
        // having: it says the loader listed the module for every symbol.
        {
            const int via_direct = export_fallback_count();
            logger::info(std::string("boot[il2cpp]: ") + std::to_string(via_direct) +
                " of " + std::to_string(profile_entries.size()) +
                " required symbol(s) needed a direct read of the export table because "
                "GetProcAddress could not. " + (via_direct == 0
                    ? "The loader listed the module for all of them this launch."
                    : "The loader did not list the module for those; startup succeeded anyway."));
        }
        return true;
    }
} // namespace il2cpp_offsets
