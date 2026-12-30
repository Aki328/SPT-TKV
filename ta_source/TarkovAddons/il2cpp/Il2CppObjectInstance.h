#pragma once
#include <type_traits>
#include <string>
#include <unordered_map>
#include <mutex>
#include "libil2cpp/il2cpp-class-internals.h"
#include "il2utils.h"

// ---- field-access hardening helpers ------------------------------------------
//
// The SetupFieldsLocked crash (build 1.3.5.1.48982) was a UTF-16 string
// ("valid") overwriting an Il2CppClass::parent pointer: a set_field through a
// stale Il2CppObjectInstance whose `instance_` had been GC-collected and
// recycled, so `instance_ + field->offset` no longer addressed the field the
// caller named. Two independent gates make that impossible or loud:
//
//   1. a LIVENESS gate (set_field/get_field): the object's CURRENT klass must
//      still equal the klass captured at construction. A recycled object's
//      klass is the recycled class (or the GC poison fill), so it differs.
//   2. a TYPE gate (set_field): a pointer-sized value may only be written into
//      a reference-typed field, and a value only into a value-typed field.
//
// Both gates are a handful of loads/branches and allocate nothing on the live
// path; the std::string key below is built only when an access is rejected.
// eft_api::is_live_object is deliberately NOT used here: its writable-region
// probe cannot tell a recycled object apart (the recycled object is itself a
// live object), and it is a measured regression risk on this per-frame path
// (module/always_on.h:617-622). The klass comparison catches the recycling
// case the probe misses, at the cost of one load + compare.

namespace {
    // One-shot WARN per (class, field, reason, instance). logger::warn writes
    // and flushes the log, so a per-frame rejection must not log per frame —
    // the same throttle il2utils::warn_static_field_once exists for. `clazz_name`
    // is a SAFE string the caller already obtained (never a dereference of a
    // possibly-poison klass).
    inline void warn_field_access_once(const char* clazz_name, const char* field,
        const char* why, const void* instance) {
        static std::mutex m;
        static std::unordered_map<std::string, bool> seen;
        const std::string key = std::string(clazz_name ? clazz_name : "?")
            + "::" + (field ? field : "?") + "::" + why
            + (instance ? ("@0x" + std::to_string(reinterpret_cast<uintptr_t>(instance))) : "");
        {
            std::lock_guard<std::mutex> lock(m);
            if (seen.count(key)) return;
            seen.emplace(key, true);
        }
        logger::warn(std::string("Il2CppObjectInstance field access rejected: ") + why
            + " for " + (clazz_name ? clazz_name : "?") + "::" + (field ? field : "?")
            + (instance ? (" (instance=0x" + std::to_string(reinterpret_cast<uintptr_t>(instance)) + ")") : ""));
    }

    // Fault-safe read of obj->klass. The object handed to the game is a RAW
    // (un-pinned) pointer: it may already have been collected and its slot
    // recycled, so `obj->klass` must be read under __try rather than trusted. A
    // recycled slot's klass is the NEW occupant's (e.g. a game Il2CppString),
    // which is exactly the re-typing the action ring records. No destructible
    // locals, so SEH is legal (C2712).
    inline uintptr_t read_klass_faultsafe(Il2CppObject* obj) {
        if (!il2utils::is_plausible_managed_pointer(obj)) return 0;
        uintptr_t klass = 0;
        __try {
            klass = reinterpret_cast<uintptr_t>(obj->klass);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            klass = 0;
        }
        return klass;
    }
} // namespace

/**
 * Represents an instance of an il2cpp object and provides interfaces for it
 */
class Il2CppObjectInstance
{
  public:
    /**
     * Should be used in most cases, automatically sets the class
     * @param instance object instance
     */
    explicit Il2CppObjectInstance(Il2CppObject* instance);

    /**
     * Explicitly declare the class
     * @param clazz il2cpp class
     * @param instance object instance
     */
    Il2CppObjectInstance(const Il2CppClass* clazz, Il2CppObject* instance);

    /**
     * Resolve the class
     * @param image il2cpp image
     * @param namespaze namespce
     * @param name class name
     * @param instance object instance
     */
    Il2CppObjectInstance(const Il2CppImage* image, const char* namespaze, const char* name,
        Il2CppObject* instance);

    template <typename T>
    void set_field(const char* name, T value) {
        if (!instance_ || !clazz_) return;
        if (!instance_is_current(name)) return;
        const FieldInfo* field = il2utils::resolve_field(this->clazz_, name);
        if (!field) return;

        // TYPE GATE: a pointer-sized value (Il2CppString*/Il2CppArray*/
        // Il2CppObject*, or any other reference) may only be written into a
        // reference-typed field, and a value only into a value-typed field.
        // `value_is_pointer == field_is_value` is exactly the two mismatches:
        // pointer→value and value→reference. Cheap: one compile-time trait plus
        // one byte load, no class-name resolution.
        const bool value_is_pointer = std::is_pointer_v<T>;
        const bool field_is_value = il2utils::field_type_is_value(field->type);
        if (value_is_pointer == field_is_value) {
            warn_field_access_once(clazz_->name, name,
                value_is_pointer ? "pointer written to a value-typed field"
                                 : "value written to a reference-typed field",
                instance_);
            return;
        }
        // BOUNDS GATE: the resolved field must land inside the object's own
        // allocation. `klass->instance_size` is the byte size the GC allocated
        // for this object (valid once the class is initialized, which
        // resolve_field gated on above); a stale/hardcoded offset, or a field
        // resolved against the wrong object, yields an offset past the end and
        // the store would land in a neighboring region. Cheap on the success
        // path: one instance_size load + compare, no allocation, no lock (the
        // std::string key is built only when the write is rejected).
        if (field->offset < 0 || static_cast<uint32_t>(field->offset) >= clazz_->instance_size) {
            il2utils::warn_oob_field_write_once(clazz_->name, name, field->offset, instance_);
            return;
        }
        // Record the WRITE before the store (same contract as
        // il2utils::try_write_field): the ring shows the object + field offset
        // about to be written, even if the store itself faults. The field name is
        // in scope here, so it rides along -- that name is what makes the record
        // attributable to a specific field rather than a generic "set_field".
        action_ring::record_named("set_field", name, reinterpret_cast<uintptr_t>(instance_),
                                  static_cast<uintptr_t>(static_cast<uint32_t>(field->offset)));
        // GC write barrier: the type gate above proved a pointer value only
        // reaches a reference-typed field. The barrier writes the slot itself
        // (do NOT store a second time); unresolved = refuse the write.
        if constexpr (std::is_pointer_v<T>) {
            void** slot = reinterpret_cast<void**>(
                reinterpret_cast<UINT64>(instance_) + field->offset); // NOLINT(performance-no-int-to-ptr)
            if (!il2cpp::gc_wbarrier_set_field(instance_, slot,
                    reinterpret_cast<void*>(value))) {
                il2utils::refuse_reference_write_once();
                return;
            }
            return;
        }
        *reinterpret_cast<T*>(reinterpret_cast<UINT64>(instance_) + field->offset) = value; // NOLINT(performance-no-int-to-ptr)
    }

    template <typename T>
    T get_field(const char* name) {
        if (!instance_ || !clazz_) return T{};
        if (!instance_is_current(name)) return T{};
        const FieldInfo* field = il2utils::resolve_field(this->clazz_, name);
        if (!field) return T{};
        T out{};
        il2utils::try_read_field<T>(instance_, field, out);
        return out;
    }

    template <typename T>
    il2utils::resolved_method<T> get_method(const char* name, const int args,
        bool log_fail = true, bool allow_any_argc = true) {
        return clazz_
            ? il2utils::get_method<T>(clazz_, name, args, log_fail, allow_any_argc)
            : il2utils::resolved_method<T>{};
    }

    // Name+arity can be ambiguous (e.g. Material.SetColor(string,Color) vs
    // SetColor(int,Color)); filter the parameter at `param_index` by its
    // Il2CppTypeEnum instead so the correct overload is resolved.
    template <typename T>
    il2utils::resolved_method<T> get_method_by_param(const char* name, const int args,
        const int param_index, const Il2CppTypeEnum param_type, bool log_fail = true) {
        return clazz_
            ? il2utils::get_method_by_param<T>(clazz_, name, args, param_index, param_type, log_fail)
            : il2utils::resolved_method<T>{};
    }

    // ---- Checked access -----------------------------------------------------
    //
    // get_method used to return a bare T, so this compiled and called address 0
    // when resolution missed:
    //
    //     inst.get_method<Il2CppObject* (*)(Il2CppObject*)>("get_ContainedItem", 0)
    //         (inst.get_instance());
    //
    // It now returns a resolved_method that appends the hidden MethodInfo* on
    // direct calls. These wrappers additionally require an explicit fail value,
    // because a generic zero is not safe for every return type.
    //
    // `on_miss` has NO default, deliberately. The fail-closed value is not
    // deducible from the return type: a float that means "scope zoom" wants 1.0
    // (= not magnified), while a float that means "alpha" wants 0.0. A deduced
    // T{} would be silently wrong for one of them, and silently wrong is how a
    // crash becomes a feature that quietly does nothing. Forcing the value at
    // every call site makes the decision visible and reviewable.
    //
    // For a void-returning method there is no value to fail to, but the call
    // must still not happen -- use checked_void_call.
    // `on_miss` is typed as the method's RETURN type, not as R. `decltype(R(nullptr))`
    // would be the function-pointer type itself, which then deduces `auto` to the
    // pointer and fails to compile at the `return`.
    //
    // FP appends the hidden trailing MethodInfo* (see il2utils::with_methodinfo).
    // Game code always passes it; a bare methodPointer call that omits it leaves
    // the slot as a leftover and any shared-generic wrapper down the call chain
    // dereferences the garbage -- the 2026-10-08 AV inside
    // Dictionary<object,object>::Add via BotGroupEnemyInfo::.ctor's tracked-store
    // barrier (see il2utils.h).
    template <typename R, typename... Args>
    auto call_or(const char* name, const int args, R on_miss, Args... call_args) {
        using FP = R(*)(Il2CppObject*, Args..., const MethodInfo*);
        const MethodInfo* mi = nullptr;
        const FP fn = clazz_
            ? il2utils::get_method<FP>(clazz_, name, args, true, true, &mi)
            : nullptr;
        if (!fn || !mi) return on_miss;
        // Record the object PASS before the call: obj = the raw `this` handed to
        // the game, klass = its live (possibly recycled) type. This is the
        // hand-off the READ-side corruption theory implicates.
        action_ring::record_call(name, reinterpret_cast<uintptr_t>(get_instance()),
                                 read_klass_faultsafe(get_instance()));
        return fn(get_instance(), call_args..., mi);
    }

    // `void (*)(Il2CppObject*, Args..., const MethodInfo*)` -- resolves, and does
    // nothing on a miss. R is the call-site's declared function-pointer type; the
    // trailing MethodInfo* is appended here, so existing call sites are unchanged.
    template <typename R, typename... Args>
    void call_or_void(const char* name, const int args, Args... call_args) {
        using FP = il2utils::with_methodinfo_t<R>;
        const MethodInfo* mi = nullptr;
        const FP fn = clazz_
            ? il2utils::get_method<FP>(clazz_, name, args, true, true, &mi)
            : nullptr;
        if (!fn || !mi) return;
        // Same object-pass breadcrumb as call_or: the game is about to read the
        // object we hand it, so record which object and what it now is.
        action_ring::record_call(name, reinterpret_cast<uintptr_t>(get_instance()),
                                 read_klass_faultsafe(get_instance()));
        fn(get_instance(), call_args..., mi);
    }

    Il2CppObject* get_instance() const;

  private:
    // Liveness gate shared by set_field/get_field. Returns false (and logs) when
    // `instance_` is not a plausible managed pointer, or its CURRENT klass no
    // longer matches the klass captured at construction — i.e. the object was
    // collected and its memory recycled, so `instance_ + field->offset` no longer
    // addresses the field the caller named. Cheap: two plausibility comparisons
    // plus one klass load + compare; no probe, no allocation.
    //
    // ASSUMES clazz_ was captured from instance_->klass (the single-argument
    // constructor), which is how every call site constructs this. The
    // explicit-clazz and image constructors are unused; if one ever pairs a base
    // class with a derived instance, this compare would reject it — but that
    // pairing is already a field-offset bug, so failing closed is correct.
    bool instance_is_current(const char* field_name) const {
        if (!il2utils::is_plausible_managed_pointer(instance_)) {
            warn_field_access_once(nullptr, field_name, "dead instance", instance_);
            return false;
        }
        if (!il2utils::is_plausible_managed_pointer(clazz_)) {
            warn_field_access_once(nullptr, field_name, "dead klass", clazz_);
            return false;
        }
        const Il2CppClass* current = instance_->klass;
        if (current != clazz_) {
            warn_field_access_once(clazz_->name, field_name,
                "stale instance (klass changed)", instance_);
            return false;
        }
        return true;
    }

    const Il2CppClass* clazz_;
    Il2CppObject* instance_;
};
