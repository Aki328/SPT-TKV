#pragma once
// Fast validity probe for the proactive HasParentUnsafe guard (0x646C9A).
//
// Split into its own lightweight header so the harness can compile and fault-test
// it without pulling safetyhook/logger into the link (types_inflation_guard.h's
// inline MidHook globals need external/safetyhook/safetyhook.cpp at link time).
//
// WHY THIS EXISTS
// ---------------
// HasParentUnsafe (0x646C40) is called once per interface entry from
// Class::IsAssignableFrom's walker (0x6466D2 / 0x646BE0: up to 62 calls per
// IsAssignableFrom, and IsAssignableFrom runs in a hot loop during boot
// inflation). The first revision of the guard validated with
// safe_read_u64/is_readable_byte -- five VirtualQuery syscalls per call -- which
// pinned the Unity main thread at 100% inside ntdll!NtQueryVirtualMemory
// (2026-12-17 pid 10644). The probe must decide "would [hierarchy + (depth-1)*8]
// fault?" using direct __try-guarded reads only: zero syscalls on the valid
// path, and the exception path only for a stale class.

#include <cstdint>
#include <windows.h>

namespace types_inflation_guard {

    // The hook runs for every interface entry, so the hot path must NOT call
    // VirtualQuery. This reads the exact bytes the displaced instruction
    // (`mov rax,[r8+0xb0]`) and the following `cmp [rax+rcx*8-8], rdx`
    // (0x646CA1) touch, guarded by __try alone (no syscall on the valid path; the
    // exception path runs only on a stale class). Returns true iff
    // rax=[klass+0xb0] is non-null and [rax + (depth-1)*8] is readable (the cmp
    // operand). A false result means the cmp WOULD fault; the caller jumps to the
    // return-false epilogue. No semantic checks (initialized / name) here:
    // rejecting a live-but-uninitialized class would change behavior.
    inline bool hasparent_hierarchy_slot_readable(uintptr_t klass, uint64_t depth,
                                                 uint64_t* hierarchy_out) {
        if (hierarchy_out) *hierarchy_out = 0;
        if (!klass || depth == 0) return false;
        uint64_t hierarchy = 0;
        bool ok = false;
        __try {
            hierarchy = *reinterpret_cast<const uint64_t*>(klass + 0xb0);
            if (hierarchy) {
                const uintptr_t slot = static_cast<uintptr_t>(hierarchy)
                    + (static_cast<uintptr_t>(depth) - 1) * 8;
                volatile const uint64_t probe = *reinterpret_cast<volatile const uint64_t*>(slot);
                (void)probe;
                ok = true;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            ok = false;
        }
        if (ok && hierarchy_out) *hierarchy_out = hierarchy;
        return ok;
    }

} // namespace types_inflation_guard
