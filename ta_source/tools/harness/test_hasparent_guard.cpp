// The proactive HasParentUnsafe guard's fast validity probe (types_inflation_guard.h).
//
// WHY THIS EXISTS
// ---------------
// HasParentUnsafe (0x646C40) is called once per interface entry from
// Class::IsAssignableFrom's walker (up to 62 calls per IsAssignableFrom, and
// IsAssignableFrom runs in a hot loop during boot inflation). The first revision
// of the guard validated with safe_read_u64/is_readable_byte -- five VirtualQuery
// syscalls per call -- which pinned the Unity main thread at 100% inside
// ntdll!NtQueryVirtualMemory (2026-12-17 pid 10644). The probe must decide
// "would [hierarchy + (depth-1)*8] fault?" using direct guarded reads only:
// zero syscalls on the valid path, and the exception path only for a stale
// class.
//
// What is pinned:
//   1. A valid fake class (hierarchy pointer, depth 2) is accepted and the
//      hierarchy pointer is reported back for the skip log.
//   2. depth == 1 reads hierarchy[0] (boundary) and is accepted.
//   3. Minimum depth 0 is rejected (the cmp would read hierarchy - 8).
//   4. A null klass, a null hierarchy, and an unreadable hierarchy pointer are
//      rejected WITHOUT faulting the process (the __try probe catches the AV).
//
// Negative control (measured 2026-12-17): making
// hasparent_hierarchy_slot_readable unconditionally return true flips checks
// 3 and 4 red by name in this case. Keeping the old VirtualQuery-based check
// in hk_hasparent_load instead is caught by test_hasparent_guard_source.py's
// source pin (no VirtualQuery/safe_read_u64/is_readable_byte on the hook's
// hot path).

#include <cstdint>
#include <cstdio>

#include "../../TarkovAddons/module/hasparent_probe.h"

namespace {

int g_failures = 0;

#define CHECK(cond, msg)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg);          \
            ++g_failures;                                                      \
        }                                                                      \
    } while (0)

struct FakeKlass {
    uint8_t pad[0xb0];
    uint64_t hierarchy;
};

} // namespace

int main() {
    using namespace types_inflation_guard;

    uint64_t entries[2] = {0x1111, 0x2222};
    FakeKlass klass{};
    klass.hierarchy = reinterpret_cast<uint64_t>(entries);
    const uintptr_t k = reinterpret_cast<uintptr_t>(&klass);

    uint64_t out = 0;
    CHECK(hasparent_hierarchy_slot_readable(k, 2, &out),
          "valid hierarchy slot at depth 2 is accepted");
    CHECK(out == reinterpret_cast<uint64_t>(entries),
          "accepted probe reports the hierarchy pointer");
    CHECK(hasparent_hierarchy_slot_readable(k, 1, &out),
          "valid hierarchy slot at depth 1 (boundary) is accepted");

    out = 0xDEADBEEF;
    CHECK(!hasparent_hierarchy_slot_readable(k, 0, &out),
          "depth 0 is rejected (cmp would read hierarchy - 8)");
    CHECK(out == 0, "rejected depth 0 clears the reported hierarchy");

    CHECK(!hasparent_hierarchy_slot_readable(0, 2, &out),
          "null klass is rejected");

    klass.hierarchy = 0;
    CHECK(!hasparent_hierarchy_slot_readable(k, 2, &out),
          "null hierarchy is rejected");

    // 0x10 is unmapped in every process; the direct load inside the probe must
    // raise and be swallowed by __try, never kill this test.
    klass.hierarchy = 0x10;
    CHECK(!hasparent_hierarchy_slot_readable(k, 1, &out),
          "unreadable hierarchy pointer is rejected without faulting");

    if (g_failures) {
        std::printf("hasparent_guard: %d FAILURE(S)\n", g_failures);
        return 1;
    }
    std::printf("hasparent_guard: all checks pass\n");
    return 0;
}
