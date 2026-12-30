#pragma once
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <Windows.h>
#include <intrin.h>

#include "../il2cpp/libil2cpp/il2cpp-object-internals.h"
#include "../util/debug_gate.h"
#include "../util/logger.h"
#include "../util/tracy_bridge.h"

namespace eft_api {
    // ---- addressability probe accounting ----------------------------------------
    //
    // VirtualQuery is a kernel transition, and this function sits on the hideout's per-field
    // read path: the 1 Hz areas walk alone makes about 400 of them (three per field read, five
    // fields per area) and the productions walk roughly 200 more. That is ~600 kernel
    // transitions a second, spent re-proving addresses that were proved a second ago and whose
    // FieldInfo offsets were already memoised by hideout_cached_field.
    //
    // Whether that is actually expensive is not a thing to guess at, because the two possible
    // answers call for OPPOSITE responses:
    //   * If a probe costs its normal sub-microsecond, 600 of them is ~0.5 ms, they are
    //     ruled out as the cause, and the stall is somewhere else entirely.
    //   * If a probe really costs ~200 us - which is what dividing a measured 130 ms stall by
    //     ~600 probes implies - then something in this process is intercepting queries, and the
    //     fix is to stop making them (validate once per element, not once per field), because
    //     no amount of making an intercepted call cheaper helps.
    // So the number decides which of those it is, and these counters are what produce it.
    //
    // QueryPerformanceCounter, not GetTickCount64: the latter only advances every ~15.6 ms on
    // this machine (see the note by g_pkt_published), which is far too coarse to time a call
    // that may only cost a microsecond. QPC is ~25 ns - noise against either figure above.
    inline std::atomic<unsigned long long> g_probe_calls{0};
    inline std::atomic<unsigned long long> g_probe_ticks{0};

    // Milliseconds for a QPC tick count. The frequency is a constant, so it is read once.
    inline double probe_ticks_to_ms(const unsigned long long ticks) {
        static const double per_ms = [] {
            LARGE_INTEGER freq{};
            QueryPerformanceFrequency(&freq);
            return freq.QuadPart ? 1000.0 / static_cast<double>(freq.QuadPart) : 0.0;
        }();
        return static_cast<double>(ticks) * per_ms;
    }

    // Probes made and time spent in them SINCE the last drain, so a caller can scope the
    // measurement to one region (the areas walk, then the productions walk) instead of
    // reporting a process-wide total that any other thread could contaminate.
    struct probe_stats {
        unsigned long long calls = 0;
        double ms = 0.0;
    };

    inline probe_stats drain_probe_stats() {
        probe_stats out;
        out.calls = g_probe_calls.exchange(0, std::memory_order_relaxed);
        out.ms = probe_ticks_to_ms(g_probe_ticks.exchange(0, std::memory_order_relaxed));
        return out;
    }

    // Accumulates one addressability query into the counters above. Shared by every caller so the
    // hideout summary's "Np Xms" counts ALL of them, memoised or not.
    //
    // That "memoised or not" is the part worth reading. The first run of this measurement showed
    // the areas walk dropping to "0p 0.0ms" after the probe memo landed, which reads like the
    // probing had been removed. It had not: the memo calls VirtualQuery directly rather than
    // through is_readable_address, so those queries were simply happening outside the counters.
    // A diagnostic that under-reports the thing it exists to measure is worse than none.
    struct probe_scoped {
        LARGE_INTEGER begin{};
        LARGE_INTEGER end{};

        void start() { QueryPerformanceCounter(&begin); }
        void stop() {
            QueryPerformanceCounter(&end);
            g_probe_calls.fetch_add(1, std::memory_order_relaxed);
            g_probe_ticks.fetch_add(
                static_cast<unsigned long long>(end.QuadPart - begin.QuadPart),
                std::memory_order_relaxed);
        }
    };

    // The single VirtualQuery behind is_readable_address, optionally reporting the REGION that
    // answered it so a caller can memoise the region rather than re-asking.
    //
    // Kept as one function rather than a second implementation so the probe_scoped accounting
    // above stays on every kernel transition this mod makes. A memo that queries VirtualQuery
    // directly is exactly the under-counting the note on probe_scoped is about.
    inline bool probe_readable(const void* ptr, const size_t size,
        uintptr_t* out_region_base, uintptr_t* out_region_end) {
        if (out_region_base) *out_region_base = 0;
        if (out_region_end) *out_region_end = 0;
        // A null pointer is a null check, not a probe, so it is deliberately not counted: the
        // callers that pass null are being defensive, not paying for a kernel transition.
        if (!ptr) return false;

        probe_scoped probe;
        probe.start();

        MEMORY_BASIC_INFORMATION mbi{};
        bool readable = false;
        uintptr_t region_base = 0;
        uintptr_t region_end = 0;
        if (VirtualQuery(ptr, &mbi, sizeof(mbi)))
        {
            readable = mbi.State == MEM_COMMIT
                && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD));
            if (readable)
            {
                region_base = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
                region_end = region_base + mbi.RegionSize;
                const auto addr = reinterpret_cast<uintptr_t>(ptr);
                readable = addr + size <= region_end;
            }
        }

        probe.stop();
        // Only a verified region is reported. A caller storing this cannot cache a range that
        // was never proven.
        if (readable)
        {
            if (out_region_base) *out_region_base = region_base;
            if (out_region_end) *out_region_end = region_end;
        }
        return readable;
    }

    inline bool is_readable_address(const void* ptr, const size_t size = 8) {
        TA_ZONE_N("eft_api::is_readable_address");
        return probe_readable(ptr, size, nullptr, nullptr);
    }

    // ---------------------------------------------------------------- region memo
    //
    // WHO CALLS is_readable_address_cached NOW, and why that list is the whole point.
    // `rg 'is_readable_address\(' ` outside this function should return only its definition.
    // The two paths that matter:
    //
    //   - the string path (try_read_il2cpp_string), which was 64.3% of all probes
    //   - the item and container introspection helpers -- try_read_string_field,
    //     try_get_array_field, append_list_items, try_get_item_stack_count,
    //     try_get_item_stack_max, try_get_item_is_quest, try_get_template_string_id
    //     -- plus is_il2cpp_object_strict.
    //
    // The second group was measured at 2,493,902 uncached calls costing 91.6 s (7.64% of
    // wall clock) in the 20-minute capture, on one thread at ~34 probes per frame, running
    // only while a raid was live. Every one of them is a FIELD SLOT read -- an address at
    // `object + field->offset`, which is inside the object's own region -- so the hit rate
    // is near-total by construction rather than by luck. They are the last uncached callers
    // in this header; the transit guards in always_on.h and the hideout walk in
    // hideout_reflection.h still use the raw probe, and both are cold (21 calls/min and
    // 1 Hz respectively).
    //
    // WHY, IN NUMBERS. The 2026-10-01 25-minute capture (tracy_traces/bigger_raid.tracy) put
    // this probe at 253.7 s over 5,436,179 calls -- 16.83% of wall clock, mean 46.7 us per
    // VirtualQuery, max 5.55 ms, std/mean 3.41. A VirtualQuery is supposed to cost well under a
    // microsecond, and this process makes every one of them extraordinary expensive; the
    // codebase had already recorded ~207 us and ~186 us per call for its own probes. The fix
    // is not a cheaper check, it is fewer checks.
    //
    // try_read_il2cpp_string accounted for 3,493,674 of those 5,436,179 probes (64.3%) on its
    // own -- two per call, the header and then the chars buffer. So this memo starts there.
    //
    // STORE THE REGION, NOT THE READ'S BYTES. This is the whole ballgame and getting it wrong
    // was a real measured regression in optics_lens_pipeline.h: a page-keyed table that cached
    // each individual read's byte range re-probed on the very next read, moving the thrash
    // around without removing it. Caching the region makes every later read anywhere inside it
    // free, which is the point -- an Il2CppString's header and its chars are usually in the
    // SAME region, so the second probe of a single call often disappears too.
    //
    // DIRECT-MAPPED AND UNLOCKED, like the optics table: no probing, no eviction policy. The
    // multiplicative spread keeps regularly-strided regions from systematically sharing a slot
    // and evicting each other every call.
    //
    // SIZE: 256 WAS TOO SMALL, MEASURED NOT GUESSED. The first build of this memo used 256,
    // on the argument that the optics table holds its working set there. It does -- at 99.44%
    // over the same 25 minutes -- but the optics path reads ONE camera object, and this one
    // reads strings scattered across the IL2CPP heap. The counters settled it in one session:
    //
    //   probe-memo: hit/miss=124191/14247 (90%) fills=14247 evictions=14247 evict/miss=100.0%
    //
    // 100.0% in 13 of 15 windows, and fills == evictions exactly. That is the signature of a
    // working set larger than the table: every miss takes a slot from a different region, and
    // the region that just lost its slot misses again on its next probe. The optics table
    // cannot show this because it never gets there.
    //
    // 4096 slots is 64 KB of statics and a 16x increase. The justification for stopping there
    // rather than going larger is the measurement in the same report line: at 100% eviction
    // the miss rate IS the working-set touch rate, ~14,000 distinct pages per 30 s window. A
    // table big enough to hold that outright would be tens of megabytes, which is absurd for
    // a readability cache, so the honest target is "large enough that the hot set fits" and
    // the honest check is that evict/miss falls well below 100%. If it stays pinned at 100%
    // after this, the working set really is larger than 4096 and the answer is a different
    // structure -- a second-level filter or a per-callsite region hint -- not a bigger array.
    //
    // THE WRITE ORDER IS LOAD-BEARING. `size` is zeroed BEFORE `base` is written and only set
    // last, so `size != 0` implies `base` was already written. A concurrent reader therefore
    // either sees an empty slot and re-probes, or sees a complete pair. Writing base first
    // would let a reader pair a new base with an old size and accept a range that was never
    // verified -- a false "readable", which is the one failure this whole mechanism must not
    // have.
    //
    // LIFETIME. The IL2CPP GC heap is committed for the process and its objects are freed to
    // free lists rather than unmapped, so a cached region stays valid; reading reused space
    // yields garbage, not a fault. That argument holds for the heap and NOT for a stack or a
    // freed VirtualAlloc block, which is why clear_probe_region_memo() is called on every
    // transit boundary rather than left to run for the session. Same reasoning as the per-walk
    // memo in hideout_reflection.h, at coarser granularity.
    // The table size, declared before the hash because the hash masks against it.
    // This ordering is not cosmetic: kProbeRegionSlots was originally declared
    // below probe_region_slot_index(), which is a C2065 build failure, and the
    // same mistake was made once already with clear_probe_region_memo().
    inline constexpr size_t kProbeRegionSlots = 4096;

    // Fibonacci hashing on the HIGH bits. This replaced `(page * 2654435761) >> 20 & 255`,
    // and the replacement was necessary rather than cosmetic.
    //
    // THE OLD EXPRESSION WAS NOT A STALE SHIFT, IT WAS A DIFFERENT SHIFT, AND >> 20 WAS
    // DOING REAL WORK THAT >> 52 THROWS AWAY. Measured, on consecutive pages:
    //
    //     mult >> 20 & 255   (256 slots)   256/4096 distinct  -- fine at its own size
    //     mult >> 52 & 4095  (as I wrote)    1/4096 distinct  -- COLLAPSED
    //     fibonacci high bits (now)      3656/4096 distinct  -- 89.3%
    //
    // The product page * K advances by a CONSTANT K (~2^31.3) per page, so a run of
    // consecutive pages walks the product through a fixed arithmetic progression. Taking
    // the top 12 bits of that lands in one slot: (1087*K)>>52 and (1088*K)>>52 are both 0,
    // and the delta is 0. Taking bits 20..27 instead moves the index every page, which is
    // why the 256-slot version worked at all.
    //
    // So the resize to 4096 slots as first written would have been a REGRESSION that the
    // next capture would have shown as evict/miss back at 100% -- one slot, thrashing
    // against itself. The harness caught it before it shipped, and catching it is the only
    // reason this comment can be confident rather than hopeful.
    //
    // Fibonacci hashing is the textbook answer to exactly this: multiply by 2^64/phi and
    // take the HIGH bits, so sequential keys scatter. The ideal random hash into 4096 slots
    // occupies ~36.8% of them, and this reaches 89.3% on consecutive pages and 71.9% on
    // 64 KiB-strided ones, so it is comfortably past what randomness would give.
    inline size_t probe_region_slot_index(uintptr_t page) {
        // Fibonacci hashing: multiply by 2^64/phi, then keep the HIGH bits, because that is
        // what scatters sequential keys. The final mask is REQUIRED and not decorative.
        //
        // Writing this as `>> 32` with no mask is an out-of-BOUNDS WRITE, and it is what the
        // first version of this line did: >> 32 yields 32 bits, so the "index" ran to
        // 4,294,967,295 against a 4096-entry array. The harness caught it as a
        // 0xC0000005 with no output; in the DLL it would have been silent corruption of
        // whatever followed the table in .bss. >> 52 (12 bits for 4096 slots) was the value
        // measured in the diagnostic; the mask makes the correct width follow kProbeRegionSlots
        // instead of being remembered, and the static_assert keeps it a power of two.
        static_assert((kProbeRegionSlots & (kProbeRegionSlots - 1)) == 0,
            "the slot mask below is only valid for a power-of-two table");
        return static_cast<size_t>((page * 11400714819323198485ull) >> 32) & (kProbeRegionSlots - 1);
    }
    struct probe_region_slot {
        uintptr_t base = 0;
        size_t size = 0;
    };
    // 4096, not 256 -- see the sizing note above. A named constant rather than a bare 256 in
    // three places, because the number is now load-bearing and the next reader should be able
    // to change it in one edit and see every use follow.
    inline probe_region_slot (&probe_region_slots())[kProbeRegionSlots] {
        static probe_region_slot slots[kProbeRegionSlots];
        return slots;
    }
    // Hit/miss accounting for the memo below, so its effectiveness is a measurement rather
    // than an argument. The optics memo has always reported `range hit/miss=` in the log and
    // that is what settled its sizing; this is the same instrument, for the same reason.
    //
    // `evictions` is the one that matters and is NOT in the optics line. A direct-mapped
    // table's failure mode is not "the table is full", it is two hot regions sharing a slot
    // and evicting each other, so the miss count climbs while the slot count looks fine.
    // Counting an eviction separately is what distinguishes that from a genuinely large
    // working set. They call for opposite responses -- resize the table versus question why
    // the mod is touching so many distinct regions -- so they are counted apart.
    // Plain unsigned long long, NOT std::atomic, and that is deliberate -- the optics
    // counter set in the same file does use atomics.
    //
    // A std::atomic is neither copyable nor formattable, so drain_probe_memo_stats()
    // could not return one and std::format could not take one. Both of those were
    // compile errors on the first build of this change, which is a cheaper argument
    // for the design than the reason below.
    //
    // The counters are touched from more than one thread, so this is a race in the
    // strict sense: a lost increment costs one count in a diagnostic, never a wrong
    // answer and never a fault. relaxed atomics would be the pedantic form and would
    // buy nothing measurable here -- the quantity is a hit RATE, and one increment in
    // a million is not a finding. What the plain counters buy: they copy, they format,
    // and a torn 64-bit increment on x64 cannot produce a plausible wrong rate.
    struct probe_memo_counters {
        unsigned long long hits = 0;
        unsigned long long misses = 0;
        unsigned long long fills = 0;
        unsigned long long evictions = 0;
        unsigned long long clears = 0;
    };
    inline probe_memo_counters& probe_memo_stats() {
        static probe_memo_counters c{};
        return c;
    }
    // Drains the counters, so a caller can report a window rather than a process total.
    //
    // Read-then-zero rather than an atomic exchange, because the counters are plain integers
    // (see the note on the struct). A probe racing the drain is either counted in this window
    // or the next, which is the right behaviour for a per-window rate and costs nothing.
    inline probe_memo_counters drain_probe_memo_stats() {
        auto& c = probe_memo_stats();
        probe_memo_counters out;
        out.hits = c.hits;         c.hits = 0;
        out.misses = c.misses;     c.misses = 0;
        out.fills = c.fills;       c.fills = 0;
        out.evictions = c.evictions; c.evictions = 0;
        out.clears = c.clears;     c.clears = 0;
        return out;
    }

    // Declared here rather than next to probe_region_slots() because it counts a clear, and
    // probe_memo_stats() is what owns the counters. Order in a header is a real constraint:
    // calling it from clear_probe_region_memo() above the definition is a compile error, and
    // that is exactly what the first build of this change reported.
    inline void clear_probe_region_memo() {
        auto* p = probe_region_slots();
        // memset, not a loop over the elements. At 256 slots this was 4 KB and a loop
        // was fine; at 4096 it is 64 KB per transit boundary, and memset is what the
        // compiler emits for the loop anyway. This runs on the raid transition, which is
        // a frame the player already sees a hitch on, so a byte-fill is the right way to
        // spend it.
        std::memset(p, 0, sizeof(probe_region_slot) * kProbeRegionSlots);
        probe_memo_stats().clears += 1;
    }

    // ------------------------------------------------------ caller attribution
    //
    // The memo's hit/miss line answers "how often do we miss?" and the evict/miss split
    // turns that into "resize the table" vs "the working set grew". Neither names WHICH
    // caller produces the misses, and on the hideout path every miss funnels through one
    // probe from several different callers (is_live_object, try_read_il2cpp_string, the
    // field readers, safe_read). The miss path is the slow path -- a VirtualQuery plus a
    // memo insert -- so the caller that drives it is the caller to fix, and this histogram
    // is what names it.
    //
    // HOW. On the miss path it records _ReturnAddress() -- the instruction the caller
    // resumes at -- keyed by RVA: GameAssembly+0xRVA when that address lands inside
    // GameAssembly, else the raw address. The two key sets are disjoint (an RVA is a few
    // MB; a raw return address is a 48-bit user-space value), so one array keys both
    // without a discriminator field.
    //
    // OPT-IN AND CHEAP. Gated by TA_DUMP_PROBE_CALLERS (debug_gate, read once), off by
    // default so the steady-state hideout path pays nothing. When on, the miss path has
    // just paid for a VirtualQuery, so one linear scan over a small fixed array is
    // invisible against it.
    inline bool probe_callers_enabled() {
        static const bool enabled = debug_gate("TA_DUMP_PROBE_CALLERS");
        return enabled;
    }

    // GameAssembly's base and extent, read once. This header stays self-contained
    // (test_memory_helpers_extract.py compiles it with nothing else), so it cannot pull
    // il2cpp_offsets.h for module_base/module_size; GetModuleHandleW answers the same
    // question here, and SizeOfImage is read straight out of the mapped PE header rather
    // than through Psapi. GameAssembly is a normal loaded module at runtime
    // (il2cpp_offsets::init() reads its base the same way).
    struct game_assembly_extent {
        uintptr_t base = 0;
        uintptr_t end = 0;
    };
    inline const game_assembly_extent& game_assembly_extent_cached() {
        static const game_assembly_extent ext = [] {
            game_assembly_extent e;
            const HMODULE ga = GetModuleHandleW(L"GameAssembly.dll");
            if (!ga) return e;
            e.base = reinterpret_cast<uintptr_t>(ga);
            const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(e.base);
            if (dos->e_magic != IMAGE_DOS_SIGNATURE) return e;
            const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(e.base + dos->e_lfanew);
            if (nt->Signature != IMAGE_NT_SIGNATURE) return e;
            e.end = e.base + nt->OptionalHeader.SizeOfImage;
            return e;
        }();
        return ext;
    }

    struct probe_caller_slot {
        uintptr_t rva = 0;
        std::atomic<unsigned long long> count{0};
    };
    // Small on purpose: the miss path is per-CALLSITE, not per-region, so the hot caller
    // set is a handful of functions, not thousands of regions. 64 slots is 1 KB of statics
    // and a 64-step worst-case linear scan on the already-slow path.
    inline constexpr size_t kProbeCallerSlots = 64;
    inline probe_caller_slot (&probe_caller_slots())[kProbeCallerSlots] {
        static probe_caller_slot slots[kProbeCallerSlots];
        return slots;
    }

    // Normalize a return address to its histogram key: GameAssembly+0xRVA when it lands
    // inside GameAssembly, else the raw address.
    inline uintptr_t probe_caller_key(const uintptr_t ret) {
        const game_assembly_extent& ext = game_assembly_extent_cached();
        if (ext.base && ret >= ext.base && ret < ext.end)
            return ret - ext.base;
        return ret;
    }

    // Miss-path attribution. Fixed array + linear search, no allocation and no mutex: the
    // counts are atomics, and the rva write is a benign race (two threads claiming the same
    // empty slot both land their count; a wrong key on one count in a diagnostic is
    // acceptable and a torn x64 write cannot fault). `rva == 0` marks an empty slot, and
    // neither a return address nor an RVA is ever 0.
    inline void record_probe_caller(const uintptr_t ret) {
        if (!probe_callers_enabled()) return;
        const uintptr_t key = probe_caller_key(ret);
        auto& slots = probe_caller_slots();
        probe_caller_slot* empty = nullptr;
        for (size_t i = 0; i < kProbeCallerSlots; ++i) {
            probe_caller_slot& s = slots[i];
            if (s.rva == key) {
                s.count.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            if (!empty && s.rva == 0) empty = &s;
        }
        if (empty) {
            empty->rva = key;
            empty->count.store(1, std::memory_order_relaxed);
        }
        // Table full: the miss is dropped from attribution rather than folded into the
        // wrong caller's count.
    }

    // Logs the top callers by miss count, highest first, then resets the counts. Fired from
    // maybe_report_probe_memo (below) so it shares that 120 s window and its "nothing
    // happened, stay quiet" behaviour. It uses warn, not debug, so the opt-in histogram
    // stays visible regardless of the Debug Log toggle.
    inline void probe_callers_report() {
        if (!probe_callers_enabled()) return;
        auto& slots = probe_caller_slots();

        // Top-8 selection into a fixed array kept sorted descending by count, so no
        // allocation and no sort call on a path that runs once per window.
        constexpr size_t kTop = 8;
        struct top_entry { uintptr_t key; unsigned long long count; };
        top_entry top[kTop]{};
        size_t n = 0;
        for (size_t i = 0; i < kProbeCallerSlots; ++i) {
            probe_caller_slot& s = slots[i];
            const unsigned long long c = s.count.load(std::memory_order_relaxed);
            if (c == 0) continue;
            s.count.store(0, std::memory_order_relaxed);

            size_t j = 0;
            while (j < n && top[j].count >= c) ++j;
            if (j >= kTop) continue;              // below the current cutoff
            const size_t last = n < kTop ? n : kTop - 1;
            for (size_t k = last; k > j; --k) top[k] = top[k - 1];
            top[j] = { s.rva, c };
            if (n < kTop) ++n;
        }

        const game_assembly_extent& ext = game_assembly_extent_cached();
        const uintptr_t ga_size = ext.end - ext.base;   // 0 when unresolved
        for (size_t i = 0; i < n; ++i) {
            const unsigned long long key = static_cast<unsigned long long>(top[i].key);
            if (ga_size != 0 && top[i].key < ga_size)
                logger::warn(std::format("probe-callers: GameAssembly+0x{:X} count={}", key, top[i].count));
            else
                logger::warn(std::format("probe-callers: 0x{:X} count={}", key, top[i].count));
        }
    }

    // THE DEFAULT ARGUMENT LIVES HERE, on the only declaration, so a translation unit that
    // includes just this header can call it with one argument. Keeping it on a forward
    // declaration in eft_api.h instead made the header unusable on its own -- which is the
    // whole point of the extraction -- and a TU that included this header BEFORE the umbrella
    // then met a second default argument, which is a redefinition error rather than a
    // harmless repeat. `test_memory_helpers_extract.py` compiles both orders and calls it
    // with one argument from a TU that has nothing else.
    inline bool is_readable_address_cached(const void* ptr, const size_t size = 8) {
        if (!ptr) return false;
        auto& st = probe_memo_stats();
        const auto addr = reinterpret_cast<uintptr_t>(ptr);
        const uintptr_t page = addr >> 12;
        probe_region_slot& slot = probe_region_slots()[probe_region_slot_index(page)];
        // Same arithmetic the oracle uses (addr + size <= region_end), so a hit means exactly
        // what a syscall would have said -- only without the syscall.
        if (slot.size != 0 && addr >= slot.base && addr + size <= slot.base + slot.size) {
            st.hits += 1;
            return true;
        }

        st.misses += 1;
        // The miss is the slow path (the VirtualQuery + insert below), so this is the place
        // to ask WHO is missing. Gated inside; free when the gate is off.
        record_probe_caller(reinterpret_cast<uintptr_t>(_ReturnAddress()));
        uintptr_t base = 0;
        uintptr_t end = 0;
        if (!probe_readable(ptr, size, &base, &end)) return false;
        // A slot already holding a DIFFERENT region is being taken away from something. The
        // base comparison matters: refilling the same slot with the same region is not an
        // eviction, and counting it as one would report thrash where there is none.
        if (slot.size != 0 && slot.base != base)
            st.evictions += 1;
        slot.size = 0;              // invalidate first -- see the write-order note above
        slot.base = base;
        slot.size = static_cast<size_t>(end - base);
        st.fills += 1;
        return true;
    }

    // Reports the memo's hit rate on a throttle, and says which of the two failure modes is
    // happening. Called from the string path, which is where the volume is.
    //
    // The two lines answer different questions and both are needed:
    //   evictions climbing with a small miss count  -> the TABLE is too small, resize it
    //   misses climbing with evictions flat         -> the mod touches more distinct regions
    //                                                  than expected; resizing hides that
    //                                                  rather than fixing it
    inline void maybe_report_probe_memo() {
        static auto s_last = std::chrono::steady_clock::now();
        constexpr long long kProbeMemoDumpMs = 120000;  // windowed; longer = less log volume
        const auto now = std::chrono::steady_clock::now();
        if (now - s_last < std::chrono::milliseconds(kProbeMemoDumpMs)) return;
        s_last = now;

        const probe_memo_counters c = drain_probe_memo_stats();
        const unsigned long long hits = c.hits;
        const unsigned long long misses = c.misses;
        const unsigned long long fills = c.fills;
        const unsigned long long evictions = c.evictions;
        const unsigned long long clears = c.clears;
        const auto total = hits + misses;
        // Nothing to say during a menu or a loading screen, and a line every 120 s of zeros
        // would be exactly the log flood this repo already has a problem with.
        if (total < 1000) return;

        // The caller histogram rides the same 120 s window and the same "there was probe
        // volume" gate, but logs at warn so it is visible whenever the opt-in
        // TA_DUMP_PROBE_CALLERS gate is on (Debug Log toggle or not).
        probe_callers_report();

        const double rate = 100.0 * static_cast<double>(hits) / static_cast<double>(total);
        const double evict_pct = misses
            ? 100.0 * static_cast<double>(evictions) / static_cast<double>(misses) : 0.0;
        logger::debug(
            "probe-memo: hit/miss={}/{} ({:.2}%) fills={} evictions={} clears={} evict/miss={:.1f}%"
            " -- evict rising => the {} slots are too small;"
            " miss rising with evict flat => working set grew",
            hits, misses, rate, fills, evictions, clears, evict_pct, kProbeRegionSlots);
    }

    // ------------------------------------------------------------------ liveness
    //
    // is_live_object / is_live_array answer "is this managed object STILL ALIVE?",
    // which the two older predicates cannot. is_plausible_managed_pointer only
    // checks user-space, and is_il2cpp_object_strict only checks that the object
    // and its klass are committed/readable -- both of which a FREED object passes,
    // because the IL2CPP GC heap stays committed for the process lifetime and its
    // objects are recycled to free lists rather than unmapped.
    //
    // A LIVE object's `klass` points at an Il2CppClass struct, which the IL2CPP
    // runtime MUTATES (Class::Init writes size_init_pending/size_inited at
    // +0x135/+0x136, static_fields, the vtable, cctor flags), so the class struct
    // lives in a WRITABLE region (.data/.bss or the heap) -- never read-only .rdata.
    // A collected object's `klass` is a GC poison fill (0xFFFFFFFFFFFFFFFF), 0, or
    // a reused .rdata metadata value (a MethodInfo*/FieldInfo*/Il2CppType*). So
    // "live" is decided by requiring `klass` to be a COMMITTED WRITABLE address:
    // writable = live class, read-only .rdata = reused metadata (dead), and the
    // poison/null cases are rejected up front.
    //
    // The probe is the memoised writable sibling of probe_readable below; the two
    // memos are SEPARATE tables because a region cached as "readable" (a writable
    // heap page) must never answer "writable" and vice-versa. The writable regions
    // it caches are the class structs + heap, which are stable for the process
    // lifetime, so the table is never cleared on a raid boundary.
    inline bool probe_writable(const void* ptr, const size_t size,
        uintptr_t* out_region_base, uintptr_t* out_region_end) {
        if (out_region_base) *out_region_base = 0;
        if (out_region_end) *out_region_end = 0;
        if (!ptr) return false;

        probe_scoped probe;
        probe.start();

        MEMORY_BASIC_INFORMATION mbi{};
        bool writable = false;
        uintptr_t region_base = 0;
        uintptr_t region_end = 0;
        if (VirtualQuery(ptr, &mbi, sizeof(mbi)))
        {
            // The base protection lives in the low bits; PAGE_GUARD (0x100) and the
            // cache modifiers (0x200/0x400) sit above it. Require a writable base
            // protection and never accept a NOACCESS or GUARD region.
            constexpr DWORD kWritableProtect =
                PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
            writable = mbi.State == MEM_COMMIT
                && (mbi.Protect & kWritableProtect) != 0
                && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD));
            if (writable)
            {
                region_base = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
                region_end = region_base + mbi.RegionSize;
                const auto addr = reinterpret_cast<uintptr_t>(ptr);
                writable = addr + size <= region_end;
            }
        }

        probe.stop();
        if (writable)
        {
            if (out_region_base) *out_region_base = region_base;
            if (out_region_end) *out_region_end = region_end;
        }
        return writable;
    }

    // Direct-mapped writable region memo. The working set is IL2CPP class structs
    // and heap regions, which are fixed for the process lifetime and few in number,
    // so a small table is enough and never needs clearing.
    inline constexpr size_t kWritableRegionSlots = 256;

    inline size_t writable_region_slot_index(uintptr_t page) {
        static_assert((kWritableRegionSlots & (kWritableRegionSlots - 1)) == 0,
            "the slot mask below is only valid for a power-of-two table");
        return static_cast<size_t>((page * 11400714819323198485ull) >> 32) & (kWritableRegionSlots - 1);
    }

    inline probe_region_slot (&writable_region_slots())[kWritableRegionSlots] {
        static probe_region_slot slots[kWritableRegionSlots];
        return slots;
    }

    // Memoised writable-address check; the same shape as is_readable_address_cached
    // but requiring the region to be writable. The default argument lives here,
    // on the only declaration, for the same reason as is_readable_address_cached's.
    inline bool is_writable_address_cached(const void* ptr, const size_t size = 8) {
        if (!ptr) return false;
        const auto addr = reinterpret_cast<uintptr_t>(ptr);
        const uintptr_t page = addr >> 12;
        probe_region_slot& slot = writable_region_slots()[writable_region_slot_index(page)];
        if (slot.size != 0 && addr >= slot.base && addr + size <= slot.base + slot.size)
            return true;

        uintptr_t base = 0;
        uintptr_t end = 0;
        if (!probe_writable(ptr, size, &base, &end)) return false;
        slot.size = 0;              // invalidate first -- same write order as the readable memo
        slot.base = base;
        slot.size = static_cast<size_t>(end - base);
        return true;
    }

    // `obj` is LIVE iff its klass points into a committed, WRITABLE region -- a
    // plausible Il2CppClass struct (.data/.bss/heap). `obj` is probed readable
    // first so reading its klass cannot fault, and the klass==0 / klass==-1 cases
    // are rejected explicitly before the protection probe.
    inline bool is_live_object(const Il2CppObject* obj) {
        if (!obj) return false;                                   // null object
        if (!is_readable_address_cached(obj, sizeof(Il2CppObject))) return false;
        const Il2CppClass* klass = obj->klass;
        const uintptr_t k = reinterpret_cast<uintptr_t>(klass);
        // A collected object's klass reads back 0 or the poison fill 0xFFFFFFFFFFFFFFFF.
        // The user-space bound is the same one il2utils::is_plausible_managed_pointer
        // uses; it is re-checked here so this header stays self-contained.
        if (k == 0 || k >= 0x00007FFFFFFFFFFFull) return false;
        return is_writable_address_cached(klass, sizeof(void*));
    }

    // Arrays are objects (Il2CppArray : Il2CppObject), so the same klass check
    // applies unchanged.
    inline bool is_live_array(const Il2CppArray* arr) {
        return is_live_object(arr);
    }
}
