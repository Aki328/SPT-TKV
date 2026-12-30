// The boehm-alloc / create-class attribution rings in class_init_ledger.h.
//
// WHAT THIS ASSERTS, and why it is a test rather than an argument.
//
// The crash-time question is "who allocated this freed klass". The old ring
// answered by NEWEST fuzzy match (+-0x1000): in a bump allocator, allocations
// sit <4K apart, so a victim inside allocation N matched allocation N+1
// (recorded later, within delta) and named the wrong caller. The ring now
// stores size + an `ours` bit (mod-initiated managed call, thread_local depth
// > 0 at record time) and prefers exact/containing matches; fuzzy is only
// the fallback. The single-slot bump-region base also went away: a victim
// from an older region matched nothing ("no match" on every live skip in
// the 2026-12-10 log), so region opens are kept in a history ring and the
// victim's own region supplies offset + generation.
//
// Properties checked through the same record/find/format calls the crash
// path makes:
//   1. A victim INSIDE allocation 1 resolves to allocation 1's caller even
//      when a newer allocation sits within the fuzzy delta -- and carries
//      allocation 1's size/ours, not the neighbour's.
//   2. An exact-base victim reports match=exact with its own ours/size.
//   3. A victim merely near an allocation still fuzzy-matches (fallback kept).
//   4. offset/gen answer from ANY remembered region, not only the latest;
//      re-observing the current region does not mint a new generation.
//   5. A region victim with no ring entry formats as caller=evicted with
//      match=region; a victim in no region and no ring entry is "no match".
//   6. The create-class ring prefers an exact klass-base hit over a newer
//      fuzzy neighbour and reports that birth's ours bit.
//
// Negative control: disabling the containing/exact pass (fuzzy-only) flips
// properties 1 and 6 red -- the newer neighbour's caller/ours win.

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "../../TarkovAddons/il2cpp/class_init_ledger.h"

namespace {

int g_failures = 0;

#define CHECK(cond, msg)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg);          \
            ++g_failures;                                                      \
        }                                                                      \
    } while (0)

bool contains(const char* haystack, const char* needle) {
    return std::strstr(haystack, needle) != nullptr;
}

using namespace il2cpp;

constexpr uintptr_t kModuleBase = 0x00007FF600000000ull;
constexpr uintptr_t kA1 = 0x000001F000100000ull; // size 0x800, game-only
constexpr uintptr_t kA2 = 0x000001F000100800ull; // size 0x100, ours
constexpr uintptr_t kCaller1 = kModuleBase + 0x1111;
constexpr uintptr_t kCaller2 = kModuleBase + 0x2222;

constexpr uintptr_t kR1 = 0x000001F000200000ull;
constexpr uintptr_t kR2 = 0x000001F000300000ull;
constexpr uintptr_t kR3 = 0x000001F000400000ull;
constexpr uintptr_t kRegionSize = 0x10000;

constexpr uintptr_t kK1 = 0x000001F000500000ull; // older CreateClass birth, ours
constexpr uintptr_t kK2 = 0x000001F000500400ull; // newer neighbour, game-only

} // namespace

int main() {
    // --- ring records: A1 first, then the newer neighbour A2 ---------------
    boehm_alloc_ring_record(kA1, kCaller1, 0x800, false);
    boehm_alloc_ring_record(kA2, kCaller2, 0x100, true);

    uintptr_t victim = 0, caller = 0;
    uint32_t size = 0, kind = 0;
    bool ours = true;

    const uintptr_t v_inside = kA1 + 0x400; // in A1; 0x400 from A2's base
    CHECK(boehm_alloc_ring_find(&v_inside, 1, victim, caller, ours, size, kind),
          "inside victim finds a ring entry");
    CHECK(caller == kCaller1, "inside victim attributes to A1, not newer fuzzy A2");
    CHECK(kind == kBoehmMatchInside, "inside victim reports contained match");
    CHECK(size == 0x800, "inside victim reports A1 size");
    CHECK(!ours, "inside victim reports A1 ours=0");

    const uintptr_t v_exact = kA2;
    CHECK(boehm_alloc_ring_find(&v_exact, 1, victim, caller, ours, size, kind),
          "exact victim finds a ring entry");
    CHECK(caller == kCaller2 && kind == kBoehmMatchExact, "exact base reports exact match");
    CHECK(size == 0x100 && ours, "exact victim reports A2 size/ours=1");

    const uintptr_t v_near = kA2 + 0x900; // outside A2's size, within fuzzy delta
    CHECK(boehm_alloc_ring_find(&v_near, 1, victim, caller, ours, size, kind),
          "near victim still fuzzy-matches");
    CHECK(caller == kCaller2 && kind == kBoehmMatchNear, "near victim reports fuzzy match");

    // --- bump-region history: older regions stay answerable ----------------
    boehm_alloc_region_observe(kR1, kRegionSize);
    boehm_alloc_region_observe(kR2, kRegionSize);
    boehm_alloc_region_observe(kR3, kRegionSize);

    CHECK(boehm_alloc_offset_from_base(kR1 + 0x123) == 0x123,
          "offset answers from oldest remembered region");
    CHECK(boehm_alloc_offset_from_base(kR2 + 0x77) == 0x77,
          "offset answers from middle remembered region");
    CHECK(boehm_alloc_offset_from_base(0x000001F000900000ull) == 0,
          "offset is 0 outside every remembered region");

    const uint64_t g1 = boehm_alloc_region_gen_for(kR1 + 0x10);
    const uint64_t g3 = boehm_alloc_region_gen_for(kR3 + 0x10);
    CHECK(g1 < g3, "each region keeps its own monotonic generation");
    boehm_alloc_region_observe(kR3, kRegionSize); // same region again: no-op
    CHECK(boehm_alloc_region_gen_for(kR3 + 0x10) == g3,
          "re-observing current region mints no new generation");

    const uintptr_t mixed[] = {0x42, kR2 + 0x10};
    CHECK(boehm_alloc_region_find_victim(mixed, 2) == kR2 + 0x10,
          "region victim search skips implausible pointers");

    // --- format lines -------------------------------------------------------
    char line[512]{};

    boehm_alloc_ring_format_match(&v_inside, 1, kModuleBase, line, sizeof(line));
    CHECK(contains(line, "caller=GameAssembly+0x1111"), "format names A1 caller RVA");
    CHECK(contains(line, "ours=0"), "format carries ours=0");
    CHECK(contains(line, "size=0x800"), "format carries allocation size");
    CHECK(contains(line, "match=inside"), "format carries contained-match kind");

    boehm_alloc_ring_format_match(&v_exact, 1, kModuleBase, line, sizeof(line));
    CHECK(contains(line, "match=exact") && contains(line, "ours=1") &&
              contains(line, "size=0x100"),
          "format carries exact/ours=1/size for A2");

    const uintptr_t v_region = kR1 + 0x456; // in a remembered region, no ring entry
    boehm_alloc_ring_format_match(&v_region, 1, kModuleBase, line, sizeof(line));
    CHECK(contains(line, "caller=evicted"), "region-only victim formats as evicted");
    CHECK(contains(line, "match=region"), "region-only victim formats match=region");
    CHECK(contains(line, "offset=0x456"), "region-only victim keeps bump offset");

    const uintptr_t v_none = 0x000001F000900000ull;
    boehm_alloc_ring_format_match(&v_none, 1, kModuleBase, line, sizeof(line));
    CHECK(std::strncmp(line, "boehm-alloc match: no match", 27) == 0 &&
              contains(line, "allocs=") && contains(line, "regions="),
          "victim in no region and no ring entry is no-match with eviction counters");

    // --- create-class ring: exact base beats newer fuzzy neighbour ---------
    create_class_ring_record(kK1, kK1 + 0x800, true);
    create_class_ring_record(kK2, kK2 + 0x800, false);

    uintptr_t cvictim = 0, seen = 0;
    uint32_t ago = 0;
    bool cours = false;
    const uintptr_t v_klass = kK1;
    CHECK(create_class_ring_find(&v_klass, 1, cvictim, seen, ago, cours),
          "klass victim finds a create-ring entry");
    CHECK(seen == kK1 && cours, "exact klass base wins over newer fuzzy neighbour");
    CHECK(ago == 1, "exact hit reports creations-ago of the older birth");

    char cline[256]{};
    create_class_ring_format_match(&v_klass, 1, cline, sizeof(cline));
    CHECK(contains(cline, "ours=1"), "create-ring format carries ours=1");

    // --- class-sized source filter + zero-eviction hash index ---------------
    // Every Il2CppClass birth is MetadataCalloc(1, 0x138 + 16*vtable_count);
    // tiny Il2CppType*/FieldInfo/MethodInfo allocations (< 0x138) are skipped.
    CHECK(should_record_metadata_calloc(0x138), "filter keeps sizeof(Il2CppClass) birth");
    CHECK(should_record_metadata_calloc(0x400), "filter keeps larger class/vtable birth");
    CHECK(!should_record_metadata_calloc(0x137), "filter skips just-under-class-size alloc");
    CHECK(!should_record_metadata_calloc(0x60), "filter skips MethodInfo-sized alloc");
    CHECK(!should_record_metadata_calloc(0x10), "filter skips Il2CppType-sized alloc");

    // The hash index keeps exact-base attribution after the recency ring wraps.
    const uintptr_t hash_victim_addr = 0x000001F000700000ull;
    boehm_alloc_hash_record(hash_victim_addr, kCaller1, 0x200, true);
    for (size_t i = 0; i < 1024; ++i)
        boehm_alloc_hash_record(hash_victim_addr + 0x1000 + i * 0x200, kCaller2, 0x200, false);
    // Duplicate insert must not clobber the original birth record.
    boehm_alloc_hash_record(hash_victim_addr, kCaller2, 0x400, false);

    uintptr_t hv_caller = 0, hv_size = 0;
    bool hv_ours = false;
    CHECK(boehm_alloc_hash_find(hash_victim_addr, &hv_caller, &hv_ours, &hv_size)
        && hv_caller == kCaller1 && hv_ours && hv_size == 0x200,
        "hash index resolves exact victim to original caller/size/ours");
    CHECK(!boehm_alloc_hash_find(0x000001F0009F0000ull, &hv_caller, &hv_ours, &hv_size),
        "hash index returns false for an unrecorded address");

    // Push hash_victim_addr completely out of the 262144-entry recency ring and
    // confirm boehm_alloc_ring_find still resolves it via the hash-index pass.
    for (size_t i = 0; i < kBoehmAllocRing + 8; ++i)
        boehm_alloc_ring_record(0x000001F010000000ull + i * 0x200, kCaller2, 0x200, false);
    victim = caller = 0; size = kind = 0; ours = false;
    CHECK(boehm_alloc_ring_find(&hash_victim_addr, 1, victim, caller, ours, size, kind)
        && caller == kCaller1 && kind == kBoehmMatchExact && size == 0x200 && ours,
        "recency-ring wrap falls back to the zero-eviction hash index");

    if (g_failures) {
        std::printf("class_init_ledger: %d FAILURE(S)\n", g_failures);
        return 1;
    }
    std::printf("class_init_ledger: all checks pass\n");
    return 0;
}
