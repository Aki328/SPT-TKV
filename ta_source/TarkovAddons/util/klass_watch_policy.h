#pragma once

// Pure watch/retire policy for the klass-clobber hardware write-watchpoint.
//
// A class slot may only be watched while it is a LIVE initialized Il2CppClass
// whose `klass` self-pointer (+0x00) still equals the class address, whose
// `name` (+0x10) is a plausible pointer, and which actually has a `parent`
// (+0x58). Once the GC frees the class and its Boehm slot is reused, the
// self-pointer / initialized / name check fails and the watch must be retired
// silently instead of trapping on the new occupant. Parentless classes
// (System.Object, interfaces) have no parent field to corrupt and are never
// armed.
//
// Leaf header (<cstdint> only) so tools/harness/test_klass_watch_policy.cpp
// can compile and fault-test the decision without il2cpp_offsets.h or Win32.

#include <cstdint>

namespace klass_clobber {

    inline constexpr uintptr_t kKlassParentOffset = 0x58;
    inline constexpr uintptr_t kKlassTypeHierarchyOffset = 0xB0;

    inline bool is_plausible_user_ptr(uintptr_t p) {
        return p >= 0x10000ull && p < 0x0000800000000000ull;
    }

    inline bool should_watch_klass_parent(uintptr_t klass, uintptr_t self_klass,
                                          uint64_t flags_135, uintptr_t name_ptr,
                                          uintptr_t parent_ptr) {
        if (!is_plausible_user_ptr(klass) || self_klass != klass)
            return false;
        if ((flags_135 & 0x02ull) == 0)
            return false;
        if (!is_plausible_user_ptr(name_ptr))
            return false;
        if (!is_plausible_user_ptr(parent_ptr))
            return false;
        return true;
    }

} // namespace klass_clobber
