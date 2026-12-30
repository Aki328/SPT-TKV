#pragma once
// The region index behind the hideout walk's addressability memo.
//
// WHAT IT ANSWERS. "Which committed, non-guarded region contains this pointer, and where
// does that region end?" -- the question VirtualQuery answers, asked once per REGION
// instead of once per POINTER.
//
// WHY THAT MATTERS, MEASURED. The 2026-11-12 hideout log (211 passes, build 0x6AF55F4A)
// puts one refresh pass at 30.4 ms p50, 97% of it inside addressability probes: 30 probes
// for the 27 areas, 31 for the productions, 78 for the live sweep, at ~130-280 us each.
// Those 27 area probes are not 27 different questions: each AreaInfo object paid its own
// probe because the old memo was keyed by the exact pointer it had been asked about, even
// though adjacent GC objects share one region and that region's end answers all of them.
// Keying by region collapses the 27 to however many regions they actually occupy.
//
// WHY A HEADER FOR THIS, WHEN THE ORACLE IS A SYSCALL. The oracle cannot be driven off a
// live process from a test, and the policy -- containment, the region boundary, a failed
// probe, the cap -- is exactly the part that can be wrong. This file has no dependencies at
// all (no IL2CPP, no Windows headers, no project headers), so tools/harness compiles the
// SHIPPED code and asks it with a fake memory map. The oracle itself stays in
// hideout_reflection.h, next to the probe accounting it must keep feeding.
//
// THE FAILED PROBE IS EXACT-ADDRESS ONLY. "Not in a committed region" is a fact about one
// address, never about the bytes beside it. It is remembered so a repeated probe of that
// same address is not repeated, but it must never shadow a neighbour that was never asked
// about -- that would turn a missed probe into a wild read, which is the one failure this
// mechanism exists to prevent.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace hideout_probe {

class region_index {
public:
    // Fill base/end with the committed, non-guarded region containing p; false when p is
    // in none. `ctx` is the oracle's own state (the real one does not need any).
    using oracle_fn = bool (*)(const void* p, std::uintptr_t* base, std::uintptr_t* end,
        void* ctx);

    // Bounded so a walk over something enormous cannot turn the lookup into a long linear
    // scan. Past the cap the oracle is simply asked again: slower, never wrong.
    static constexpr std::size_t kCap = 1024;

    region_index(oracle_fn oracle, void* ctx) : oracle_(oracle), ctx_(ctx) {}

    void clear() { spans_.clear(); }

    // End of the region containing p, or 0 when p is in none.
    std::uintptr_t end_for(const void* p) {
        if (!p) return 0;
        const auto addr = reinterpret_cast<std::uintptr_t>(p);
        for (const span& s : spans_) {
            // A recorded failure covers exactly the address it was measured at.
            if (s.end == 0) {
                if (s.base == addr) return 0;
                continue;
            }
            if (addr >= s.base && addr < s.end) return s.end;
        }

        std::uintptr_t base = 0;
        std::uintptr_t end = 0;
        if (!oracle_ || !oracle_(p, &base, &end, ctx_) || base == 0 || end <= base) {
            remember(addr, 0);
            return 0;
        }
        remember(base, end);
        return end;
    }

    // Regions currently known. For the diagnostic and the harness; the lookup above is the
    // mechanism.
    std::size_t spans() const { return spans_.size(); }

private:
    struct span {
        std::uintptr_t base;
        std::uintptr_t end; // 0 means "this exact address was measured as not readable"
    };

    void remember(const std::uintptr_t base, const std::uintptr_t end) {
        if (spans_.size() < kCap) spans_.push_back(span{base, end});
    }

    oracle_fn oracle_;
    void* ctx_;
    std::vector<span> spans_;
};

} // namespace hideout_probe
