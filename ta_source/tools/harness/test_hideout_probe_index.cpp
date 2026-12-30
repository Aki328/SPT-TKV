// Coverage for TarkovAddons/module/hideout_probe_index.h -- the lookup policy behind the
// hideout walk's addressability memo.
//
// WHAT THE BUG WOULD BE
// ---------------------
// The index answers "which committed region contains this pointer, and where does it end".
// Two ways to get that wrong, and both are cheap to write:
//
//   * answer only the EXACT pointer that was asked about. That is what the memo did before
//     2026-11-12, and it makes every object in one region cost its own VirtualQuery: the
//     hideout log measured 30 probes for 27 AreaInfo objects and 31 for the productions, at
//     ~130-280 us each, ~97% of a 30.4 ms refresh pass. Adjacent GC objects share a region;
//     one region's end answers all of them.
//   * answer a FAILED probe with its neighbour's answer. "Not in a committed region" is a
//     fact about one address. Extending it one byte makes a missed probe read as valid,
//     which is the wild read this whole mechanism exists to prevent.
//
// WHY THIS IS COMPILED AND NOT READ AS TEXT. The header is dependency-free precisely so this
// case can compile the SHIPPED lookup and drive it with a fake memory map. A text check could
// pass against the comment above the code it was meant to test.
//
// NEGATIVE CONTROL. Case 1 is the one that fails against the old pointer-keyed lookup: three
// pointers in one region must cost ONE oracle call. With the containment test replaced by an
// exact-pointer comparison it reports 3 calls and case 1 fails -- run that way on 2026-11-12
// before this file was committed.

#include "TarkovAddons/module/hideout_probe_index.h"

#include <cstdint>
#include <iostream>
#include <vector>

namespace {

int g_pass = 0;
int g_fail = 0;

void check(const bool ok, const char* what) {
    if (ok) {
        ++g_pass;
    } else {
        ++g_fail;
        std::cout << "FAIL " << what << "\n";
    }
}

struct span {
    std::uintptr_t base;
    std::uintptr_t end;
};

struct fake_memory {
    std::vector<span> regions;
    int calls = 0;
};

// The stand-in for VirtualQuery: one committed region per entry, everything else unmapped.
bool oracle(const void* p, std::uintptr_t* base, std::uintptr_t* end, void* ctx) {
    auto* memory = static_cast<fake_memory*>(ctx);
    ++memory->calls;
    const auto addr = reinterpret_cast<std::uintptr_t>(p);
    for (const span& region : memory->regions) {
        if (addr >= region.base && addr < region.end) {
            *base = region.base;
            *end = region.end;
            return true;
        }
    }
    return false;
}

const void* at(const std::uintptr_t addr) { return reinterpret_cast<const void*>(addr); }

} // namespace

int main() {
    // ---- 1. one region, three pointers: ONE probe ------------------------------
    // This is the negative control. Before the region key, each of the three
    // pointers below was a separate oracle call because the memo only ever
    // answered the exact address it had been asked about.
    {
        fake_memory memory{{{0x10000, 0x20000}}};
        hideout_probe::region_index index(&oracle, &memory);
        check(index.end_for(at(0x10000)) == 0x20000, "the region base reports the region end");
        check(index.end_for(at(0x12340)) == 0x20000, "an interior object reports the same end");
        check(index.end_for(at(0x1FFF0)) == 0x20000, "a second interior object, same end");
        check(memory.calls == 1, "three pointers in one region cost ONE oracle call");
        check(index.spans() == 1, "the region was recorded once");
    }

    // ---- 2. the region boundary ------------------------------------------------
    // "Inside" is [base, end). The last byte is inside; `end` itself is not, and
    // neither is the byte before the base. Those two must reach the oracle rather
    // than inherit the region's answer.
    {
        fake_memory memory{{{0x10000, 0x20000}}};
        hideout_probe::region_index index(&oracle, &memory);
        check(index.end_for(at(0x1FFFF)) == 0x20000, "the last byte inside the region is inside");
        check(memory.calls == 1, "and cost the one probe that learned the region");
        check(index.end_for(at(0x20000)) == 0, "the first byte after the region is not inside");
        check(memory.calls == 2, "so that one was asked about");
        check(index.end_for(at(0x0FFFF)) == 0, "the byte before the base is not inside either");
        check(memory.calls == 3, "and was asked about too");
    }

    // ---- 3. a failed probe covers exactly one address --------------------------
    {
        fake_memory memory{{{0x10000, 0x20000}}};
        hideout_probe::region_index index(&oracle, &memory);
        check(index.end_for(at(0x30000)) == 0, "an unmapped address reports 0");
        check(memory.calls == 1, "the miss cost one oracle call");
        check(index.end_for(at(0x30000)) == 0, "the same address is remembered as a miss");
        check(memory.calls == 1, "and is not asked about twice");
        check(index.end_for(at(0x30010)) == 0, "a NEIGHBOUR of the miss is asked afresh");
        check(memory.calls == 2, "the failed record did not shadow its neighbour");
    }

    // ---- 4. two regions do not shadow each other -------------------------------
    {
        fake_memory memory{{{0x10000, 0x20000}, {0x20000, 0x30000}}};
        hideout_probe::region_index index(&oracle, &memory);
        check(index.end_for(at(0x10000)) == 0x20000, "the first region reports its own end");
        check(index.end_for(at(0x20000)) == 0x30000,
              "the second region's base is NOT the first region's end-exclusive miss");
        check(memory.calls == 2, "two regions, two probes");
    }

    // ---- 5. the cap is a slowdown, never a wrong answer ------------------------
    {
        fake_memory memory;
        constexpr std::uintptr_t kBase = 0x1000000;
        constexpr std::uintptr_t kStride = 0x1000;
        constexpr std::size_t kRegions = hideout_probe::region_index::kCap + 16;
        for (std::size_t i = 0; i < kRegions; ++i) {
            const auto start = kBase + i * kStride;
            memory.regions.push_back({start, start + 0x800});
        }
        hideout_probe::region_index index(&oracle, &memory);
        for (std::size_t i = 0; i < kRegions; ++i) {
            (void)index.end_for(at(kBase + i * kStride));
        }
        check(index.spans() == hideout_probe::region_index::kCap,
              "the index stops recording at its cap");
        check(memory.calls == static_cast<int>(kRegions),
              "every distinct region cost exactly one probe on the way in");

        const auto last = kBase + (kRegions - 1) * kStride;
        const int before = memory.calls;
        check(index.end_for(at(last)) == last + 0x800,
              "a region past the cap still answers correctly");
        check(memory.calls == before + 1, "by asking again rather than guessing");
    }

    // ---- 6. null is not a probe -----------------------------------------------
    {
        fake_memory memory{{{0x10000, 0x20000}}};
        hideout_probe::region_index index(&oracle, &memory);
        check(index.end_for(nullptr) == 0, "null is not in a region");
        check(memory.calls == 0, "and is not sent to the oracle");
    }

    // ---- 7. a malformed oracle answer is a miss -------------------------------
    // The real oracle cannot return end <= base, but the index must not turn a
    // broken answer into an end that makes every read look valid.
    {
        fake_memory memory;
        const auto broken = [](const void*, std::uintptr_t* base, std::uintptr_t* end,
                                void*) {
            *base = 0x50000;
            *end = 0x50000;
            return true;
        };
        hideout_probe::region_index index(broken, &memory);
        check(index.end_for(at(0x50000)) == 0, "a zero-length region is refused");
        check(index.spans() == 1, "and is recorded as a miss, not as a region");
    }

    std::cout << (g_fail ? "FAILED " : "ok ") << (g_pass + g_fail)
              << " assertions, " << g_fail << " failed\n";
    return g_fail ? 1 : 0;
}
