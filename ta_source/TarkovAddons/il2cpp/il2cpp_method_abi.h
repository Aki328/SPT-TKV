#pragma once

// The IL2CPP methodPointer ABI rule: when does the compiled body read its
// generic context from the hidden trailing argument?
//
// This header exists SEPARATE from il2utils.h so the rule can be compiled and
// pinned against the real Il2CppMethod/Il2CppClass structs in
// tools/tests/test_trailing_rgctx.py, without dragging in Windows.h,
// safetyhook, the logger and the Tracy bridge that il2utils.h pulls.
//
// It includes ONLY the vendored class-internals header, which is self-contained
// (il2cpp-api-types.h / il2cpp-runtime-metadata.h / il2cpp-metadata.h carry no
// il2cpp-config.h dependency; IL2CPP_ZERO_LEN_ARRAY is defaulted).

#include "libil2cpp/il2cpp-class-internals.h"

namespace il2utils {

    // -----------------------------------------------------------------------
    // Does the compiled `methodPointer` body read its generic context (the
    // "rgctx") from the hidden trailing argument?
    //
    // Every IL2CPP-managed methodPointer ends in a hidden trailing
    // `const MethodInfo* method` (see il2utils.h's with_methodinfo). A body that
    // is SHARED across generic instantiations cannot know its type arguments at
    // compile time, so it dereferences that trailing MethodInfo* --
    // method->klass, method->rgctx_data, method->genericMethod -- to recover
    // them. A body that is NOT generic ignores the argument.
    //
    // THE RULE, read straight off Il2CppMethod / Il2CppClass
    // (il2cpp-class-internals.h):
    //
    //   m->is_generic        the method is itself a generic method definition
    //   m->is_inflated       the declaring type is a generic instance, or the
    //                        method is a generic instance (its body is shared or
    //                        fully-shared under Unity 6 full generic sharing)
    //   m->klass->is_generic the method is declared on a generic type definition
    //
    // Any one of those three makes the body a shared-generic body that reads the
    // trailing argument. The crash this answers for (2026-11-28, InitiateShot and
    // Shot.Tick) is a hook whose signature DROPPED the trailing MethodInfo*: the
    // trampoline then resumes the original with that register/stack slot holding
    // leftover garbage, and the first shared-generic body reached down the call
    // chain dereferences it -- e.g. Dictionary<object,object>.Add reading
    // [r8+0x20] from a leftover r8 (the 2026-10-08 AV shape, see il2utils.h).
    //
    // The predicate is deliberately a SOUND OVER-APPROXIMATION. It returns true
    // for every shared body (no false negative) and may also return true for a
    // specialised generic instantiation whose body ignores the argument. Passing
    // the MethodInfo* is always correct, so a false positive is harmless; a false
    // negative would be the crash above. Allocation-free: three bit tests and one
    // pointer test.
    inline bool method_has_trailing_rgctx(const MethodInfo* m) {
        if (!m) return false;
        if (m->is_generic || m->is_inflated)
            return true;
        return m->klass && m->klass->is_generic;
    }

} // namespace il2utils
