// Pins which classes the klass-clobber DR0..DR3 watchpoint may arm on, and when
// a watch must be retired without logging.
//
// WHY THIS CASE EXISTS. In pid 3212 (2026-12-17), g_live_victims kept freed
// classes watched forever and also armed parentless classes (System.Object /
// interfaces). The once-per-second tripwire then printed 1,782 bogus
// "corrupted parent=0x0 / 0x2" lines on recycled Boehm slots, and the main
// thread paid a #DB trap + SetThreadContext re-arm on every hit.
//
// A slot is only watchable while it is a LIVE initialized Il2CppClass whose
// self-pointer (+0x00) still equals the class address, whose name (+0x10) is
// canonical, and which actually HAS a parent (+0x58). A recycled class fails
// the self-pointer / name / initialized check and must be retired silently.
//
// Negative control: dropping the self-pointer or parentless check in
// should_watch_klass_parent flips the recycled-class / parentless arms red.

#include <cstdio>
#include "../../TarkovAddons/util/klass_watch_policy.h"

namespace {
int g_pass = 0, g_fail = 0;
void check(bool ok, const char* what) {
    if (ok) { ++g_pass; std::printf("  ok    %s\n", what); }
    else { ++g_fail; std::printf("  FAIL  %s\n", what); }
}
}

int main()
{
    const uintptr_t klass = 0x1D104A94D80ull;
    const uintptr_t parent = 0x1D0B1AC7B00ull;
    const uintptr_t name = 0x7FF861900120ull;

    check(klass_clobber::should_watch_klass_parent(klass, klass, 0x02, name, parent),
          "a live initialized class with a valid parent is watchable");

    check(!klass_clobber::should_watch_klass_parent(klass, klass + 0x138, 0x02, name, parent),
          "recycled Boehm slot (self-pointer overwritten) is NOT watchable");

    check(!klass_clobber::should_watch_klass_parent(klass, klass, 0x00, name, parent),
          "uninitialized class (initialized bit 0x02 clear) is NOT watchable");

    check(!klass_clobber::should_watch_klass_parent(klass, klass, 0x02, 0, parent),
          "recycled slot with null name (+0x10) is NOT watchable");

    check(!klass_clobber::should_watch_klass_parent(klass, klass, 0x02, name, 0),
          "parentless class (System.Object / interface, parent=0) is NOT watchable");

    check(!klass_clobber::should_watch_klass_parent(klass, klass, 0x02, name, 2),
          "small-integer garbage parent (0x2) is NOT watchable");

    check(klass_clobber::should_watch_klass_parent(klass, klass, 0x02, name, 0x65726F43ull),
          "in-range garbage parent (\"Core\" = 0x65726F43) IS watchable (the wild store)");

    check(!klass_clobber::should_watch_klass_parent(klass, klass, 0x02, name, 0x74003A00220064ull),
          "above-48-bit non-canonical fragment parent is rejected before arming");

    check(!klass_clobber::should_watch_klass_parent(0x1024508278290ull, 0x1024508278290ull, 0x02, name, parent),
          "non-canonical class address is NOT watchable");

    static_assert(klass_clobber::kKlassParentOffset == 0x58, "parent offset pinned");
    static_assert(klass_clobber::kKlassTypeHierarchyOffset == 0xB0, "typeHierarchy offset pinned");
    check(klass_clobber::should_watch_klass_parent(klass, klass, 0x02, name, 0x1D0D00E3690ull),
          "live class with a plausible typeHierarchy pointer (+0xB0) is watchable");

    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
