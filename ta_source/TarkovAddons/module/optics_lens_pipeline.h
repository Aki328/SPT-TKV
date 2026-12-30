#pragma once
// Optic lens pipeline — full reproduction of the game's scope-image placement,
// per docs/optic_idea.md (all native offsets are for the current UnityPlayer build).
//
//   World point -> optic VP -> optic NDC -> mesh UV (NDC*0.05+0.5)
//     -> validated affine map -> lens-local point
//     -> material _Scales.x/_Shifts.x adjust -> shader-adjusted lens matrix
//     -> main VP -> screen
//
// Static route (mesh decode, affine map, material-vector addresses, FOV nodes)
// is cached per optic change; moving inputs (cameras, TRS nodes, material
// vectors, bounds) are re-acquired per frame and validated before use. If any
// validation fails the packet is invalid and callers fall back to the legacy
// radial-fit path.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "../il2cpp/unity.h"
#include "../util/linalg.h"
#include "../il2cpp/il2utils.h"
#include "../il2cpp/meta_key.h"
#include "../il2cpp/Il2CppObjectInstance.h"
#include "../il2cpp/il2cpp_offsets.h"
#include "game_structs.h"  // Player::player_body direct read in resolve_fov_nodes
#include "../util/logger.h"
#include "../util/thread_local_store.h"
#include "../util/tracy_bridge.h"
#include "../util/debug_gate.h"
// game_state.h, for game_state::optic_root_corrector_off -- the published value of
// EspModule::optic_root_corrector, which is the live A/B switch for the
// root-position outlier filter (see root_corrector_disabled).
//
// ADDED 2026-10-05 and it was a build break on the first attempt: the reference
// was added to root_corrector_disabled() without the include, so every TU that
// pulled this header in failed with
//     error C2653: game_state is not a class or namespace name
//     error C2065: optic_root_corrector_off: undeclared identifier
// Two green test suites had not caught it, which AGENTS.md predicts outright: the
// harness and pytest compile headers standalone or read text, and neither builds
// the artefact that ships. Included here rather than via the PCH because every
// other module/ header that uses game_state includes it explicitly -- common_hooks.h,
// eft_api.h, game_item_db.h, quest_esp.h -- and relying on a transitive PCH include
// is how this sort of thing goes missing on the next PCH edit.
#include "game_state.h"
// eft_memory.h provides eft_api::is_live_object / is_readonly_address_cached: the
// optics route caches managed System.Type objects (system_type_for) and re-reads a
// raid-scoped CameraManager singleton (optic_camera_from_manager), both of which
// must be re-acquired when the cached object is no longer live on Unity 6.
#include "eft_memory.h"

namespace optics::lens {

    // Math types + algebra come from util/linalg.h (unity::vector2/3/4 as v2/v3/v4,
    // column-major mat4, TRS, polygon/segment clipping) — the shared math header.
    using namespace linalg;

    // ------------------------------------------------------------- per-section timing
    //
    // Uses QueryPerformanceCounter, NOT GetTickCount64. The first attempt at
    // measuring acquire_packet used GetTickCount64, which on this machine ticks at
    // the system timer interval (~15.6 ms) -- COARSER than the entire function under
    // investigation. It reported a suspiciously stable "47 ms", which is simply
    // 3 timer ticks; the raw readings were only ever {31, 47, 94} ms, all exact
    // multiples of 15.625. That quantisation is what exposed the flaw, and it is why
    // this uses QPC.
    //
    // Accumulated across calls; the caller drains and logs it (see the rate-limited
    // block in eft_api::optic_lens_ensure_frame) so there is no logging cost here.
    enum perf_section {
        perf_metadata = 0, // resolve_* + managed field reads + native_of
        perf_matrices,     // read_camera_matrices x2
        perf_pose,         // camera_transform_pose + camera_consistent, x2 each
        perf_lens_chain,   // hierarchy walk + FOV normalisation
        perf_mask,         // shader adjust, mask polygon, clip_polygon
        perf_section_count
    };

    struct perf_accum
    {
        double micros[perf_section_count] = {0};
        double total_micros = 0.0;
        unsigned long long calls = 0;
    };

    inline perf_accum& perf_sections() {
        static perf_accum a{};
        return a;
    }

    // Counters for the memory-validity probe.
    //
    // Tracked because "the range memo makes reads free" is a claim, and the last two
    // attempts at that claim were both wrong while looking plausible in the timings.
    // The syscall count is unambiguous: if the region memo works, this goes to
    // roughly one probe per distinct region per interval instead of two per read.
    struct perf_counter_set
    {
        std::atomic<unsigned long long> virtual_queries{0};
        std::atomic<unsigned long long> range_hits{0};
        std::atomic<unsigned long long> range_misses{0};
    };
    inline perf_counter_set& perf_counters() {
        static perf_counter_set c{};
        return c;
    }

    inline double qpc_us() {
        static LARGE_INTEGER freq = [] {
            LARGE_INTEGER f{};
            QueryPerformanceFrequency(&f);
            return f;
        }();
        LARGE_INTEGER c{};
        QueryPerformanceCounter(&c);
        return static_cast<double>(c.QuadPart) * 1e6 / static_cast<double>(freq.QuadPart);
    }

    // Times a whole acquire_packet call INCLUDING the early-return paths.
    //
    // This exists because the first version only counted on the SUCCESS path
    // (`++perf.calls` sat next to `out.valid = true`). Once the packet began failing
    // every frame -- which is exactly the condition most worth measuring -- `calls`
    // stayed 0, so the entire optic-perf line silently stopped appearing and took the
    // lag measurement with it. Observed 2026-09-26: the failing build produced no perf
    // line at all, and the 1x-only stutter had to be diagnosed without it.
    struct scoped_call_timer
    {
        scoped_call_timer();
        ~scoped_call_timer();
        scoped_call_timer(const scoped_call_timer&) = delete;
        scoped_call_timer& operator=(const scoped_call_timer&) = delete;
        double start;
    };

    // ------------------------------------------------------------- safe reads
    // In-process reads of game memory. A page-range check via VirtualQuery keeps
    // stale-pointer samples from crashing; a failed check aborts the sample.
    //
    // The verified-range memo is DIRECT-MAPPED over 64 slots keyed by page number,
    // and each slot holds an entire verified VirtualQuery REGION -- not just the
    // byte range of the read that populated it.
    //
    // That distinction is the whole ballgame, and getting it wrong was a real
    // measured regression here. Attempt 1 replaced a single-entry cache with 64
    // page-keyed slots but still stored only the individual read's byte range: a
    // 4-byte probe at cam+0xA8 cached 4 bytes, so the next read at cam+0xE8 missed,
    // and the next, and the next. It moved the thrash around without removing it --
    // measured 2026-09-26 at 46 ms per acquire_packet with every section still slow.
    //
    // Storing the region means every subsequent read anywhere inside it is free.
    // That matters because this path reads a whole camera object (0xA8..0x780) and
    // walks component arrays of up to 256 entries 16 bytes apart, all inside one
    // region.
    //
    // 4096 slots, page-keyed with Fibonacci hashing on the high bits. Direct mapping
    // means no probing or eviction policy. Not thread-safe, exactly as the original
    // single static was; a torn slot can only cause a spurious re-probe, never a false
    // "readable", because a region is only stored after VirtualQuery validated it and
    // the write order below publishes size before base.
    //
    // WHY 4096 AND NOT 256 (2026-10-01). This table was the single most expensive thing
    // in a Tracy capture: 29.385 s, 6.13% of wall clock, 790,199 calls, 37.2 us per call.
    // The log says why --
    //
    //     optic-perf: ... range hit/miss=7242/324 vq=648      (per 600 ms window)
    //
    // 324 misses per 600 ms window, each miss being 2 VirtualQuery calls at ~37 us. The
    // working set is larger than 256 slots, so every miss evicts a different region and
    // the region that just lost its slot misses again on its next probe. That is steady
    // state, not a cold cache, and no amount of waiting would have fixed it.
    //
    // The same defect was already found and fixed in the sibling table,
    // eft_api::is_readable_address_cached, which went from evict/miss=100.0% to a 100%
    // hit rate. This was the same design at the old size.
    struct range_slot
    {
        uintptr_t base = 0;
        size_t size = 0;
    };

    // 256 -> 4096 slots, 2026-10-01. See the comment block above for why the old size
    // was a steady-state thrash rather than a cold cache.
    inline constexpr size_t kRangeSlots = 4096;

    // Fibonacci hashing on the high bits, masked to the table.
    //
    // The OLD expression was `((page * 2654435761) >> 20) & 255`, and the obvious "widen
    // the shift to match a bigger mask" edit to `>> 52 & 4095` is a CATASTROPHE, not a
    // tuning change. Measured over 4096 consecutive pages:
    //
    //     >> 20 & 255   (256 slots)     256 distinct  -- saturates its own table
    //     >> 20 & 4095  (4096 slots)   3689 distinct  -- would also have worked
    //     >> 52 & 4095  (DO NOT DO)       1 distinct  -- COLLAPSED to a single slot
    //
    // The reason is that `page * K` advances by a CONSTANT per page, so a run of
    // consecutive pages walks a fixed arithmetic progression and the top bits never
    // move: (1087*K)>>52 and (1088*K)>>52 are both 0. Bits 20..27 moved every page, and
    // that is the only reason the original expression worked at all. `>> 20` was
    // load-bearing, not stale, and the number 20 was doing real work.
    //
    // Taking the high bits of a 64-bit Fibonacci product scatters the low-entropy input
    // across the whole index space instead, so the shift no longer has to be tuned to the
    // stride. Measured: 2831 distinct slots from 4096 consecutive pages, 69.1%.
    //
    // THE MASK IS NOT OPTIONAL. `>> 32` alone yields 32 bits, so the index runs to
    // 4,294,967,295 against a 4096-entry array. Measured on this same page range the
    // unmasked value reaches 13,524,350,245,588 -- an out-of-bounds write three billion
    // elements past the end. The static_assert below catches a non-power-of-two table,
    // and the mask is what makes the width correct.
    inline size_t range_slot_index(uintptr_t page) {
        static_assert((kRangeSlots & (kRangeSlots - 1)) == 0,
            "kRangeSlots must be a power of two for the mask to be a valid index bound");
        return static_cast<size_t>((page * 11400714819323198485ull) >> 32) & (kRangeSlots - 1);
    }

    inline range_slot& range_readable_slot(uintptr_t addr) {
        static range_slot slots[kRangeSlots];
        return slots[range_slot_index(addr >> 12)];
    }

    // Drop every cached region. Called on the raid-boundary transition, for the same
    // reason eft_api::clear_probe_region_memo() exists.
    //
    // 2026-10-01. A cached entry is a VERIFIED REGION -- base and size as VirtualQuery
    // reported them -- and its size goes stale when the object behind it is freed and the
    // region is reused or unmapped. The string-path memo is cleared on every raid
    // boundary; this table was not, and it is the same class of cache over the same kind
    // of data.
    //
    // The optics path makes it worse than "same risk". It reads camera objects, component
    // arrays of up to 256 entries, and Transform parent chains, all of which the game
    // REBUILDS on every transit. So across an extraction the addresses this table has
    // verified can start belonging to a different object entirely, and a stale-but-still-
    // committed region would answer "readable" for a pointer that no longer means what it
    // did. Not a fault -- the read is of a mapped page either way -- but a silent read of
    // the wrong object, which is worse to diagnose than a crash.
    //
    // Resizing to 4096 slots did not create this, but it extended every entry's lifetime
    // by making the table hold more of them, so the deferral stopped being free.
    //
    // Zeroing is safe in the worst case: a cleared table costs one VirtualQuery pair per
    // probe until it refills, which is the pre-memo behaviour and strictly correct. There
    // is no ordering hazard in clearing, only in publishing (see range_readable's write
    // order: size before base).
    // How many times the table has been dropped since process start.
    //
    // Added 2026-10-04 to answer ONE question, because the capture showed two hypotheses
    // that need different fixes and the log could not tell them apart:
    //
    //   hit/miss went 8008/0 -> 5868/240 and range_readable's mean_ns went 135 -> 29,165
    //   (216x worse per call at the same order of workload; total_perc 0.017% -> 4.38%).
    //
    //   (a) The table is being CLEARED mid-raid. game_state::set_in_raid owns the clear
    //       and now has two writers on two threads, so a spurious transition would drop
    //       4,096 slots and force a full VirtualQuery refill.
    //   (b) The working set genuinely outgrew 4,096 slots, so it is colliding on its own.
    //
    // (a) is a bug in code written hours ago and (b) is a tuning problem, and resizing the
    // table would make (a) WORSE rather than better -- more slots to refill. So the
    // clear count is printed beside the miss count in the same optic-perf line: clears
    // non-zero during steady state means (a) and the size is the wrong lever.
    //
    // Not atomic on purpose. The clear runs on the raid-boundary path (game thread) and
    // the read of this counter runs inside the same perf dump on that thread, so a
    // relaxed race here would at worst report a stale count -- the same class of
    // imprecision as the hit/miss figures beside it.
    inline unsigned long long g_range_clears = 0;

    inline void clear_range_readable_table() {
        static range_slot* const slots = &range_readable_slot(0);
        for (size_t i = 0; i < kRangeSlots; ++i) {
            slots[i].size = 0;
            slots[i].base = 0;
        }
        ++g_range_clears;
    }

    inline bool range_readable(uintptr_t addr, size_t bytes) {
        TA_ZONE_N("optics::lens::range_readable");
        if (addr == 0 || bytes == 0) return false;
        const uintptr_t first = addr;
        const uintptr_t last = addr + bytes - 1; // inclusive last byte
        range_slot& slot = range_readable_slot(first);
        if (slot.size != 0 && first >= slot.base && last < slot.base + slot.size)
        {
            perf_counters().range_hits.fetch_add(1, std::memory_order_relaxed);
            return true;
        }
        perf_counters().range_misses.fetch_add(1, std::memory_order_relaxed);
        constexpr DWORD ok = PAGE_READWRITE | PAGE_READONLY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_WRITECOPY;
        MEMORY_BASIC_INFORMATION mbi_first{};
        bool have_first = false;
        // Probe the FIRST and LAST byte pages — a start-page-only check misses
        // ranges whose tail crosses into an uncommitted page (buffer reads).
        for (const uintptr_t probe : {first, last})
        {
            MEMORY_BASIC_INFORMATION mbi{};
            perf_counters().virtual_queries.fetch_add(1, std::memory_order_relaxed);
            if (!VirtualQuery(reinterpret_cast<LPCVOID>(probe), &mbi, sizeof(mbi))) return false;
            if (mbi.State != MEM_COMMIT) return false;
            if (!(mbi.Protect & ok)) return false;
            const uintptr_t region_end =
                reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
            if (last >= region_end) return false;
            if (!have_first)
            {
                mbi_first = mbi;
                have_first = true;
            }
        }
        // Cache the whole region, not this read's bytes. The loop above has just
        // proven `last` lies inside BOTH probed regions, so the first probe's region
        // safely covers [first, last].
        //
        // Write order: size FIRST, then base. A concurrent reader that observes the new
        // base with the OLD size can be handed a false positive -- the new region might
        // start low and the stale size might be large, so `first >= base && last < base
        // + size` can pass for a range no syscall in this function ever approved.
        // Zeroing size before publishing the new base means any interleaving a reader can
        // observe fails the `slot.size != 0` guard and re-probes, which is always safe.
        //
        // The handoff memo for this task described this as an existing property to leave
        // alone. It was not present: the code was `base = ...; size = ...;` with no
        // zeroing at all. Fixed here rather than deferred, because resizing the table
        // makes slots live 16x longer and a false positive is a wild read.
        slot.size = 0;
        slot.base = reinterpret_cast<uintptr_t>(mbi_first.BaseAddress);
        slot.size = mbi_first.RegionSize;
        return true;
    }

    template <typename T>
    inline bool read_pod(uintptr_t addr, T& out) {
        if (!range_readable(addr, sizeof(T))) return false;
        std::memcpy(&out, reinterpret_cast<const void*>(addr), sizeof(T));
        return true;
    }
    inline bool read_u8(uintptr_t a, uint8_t& v) { return read_pod(a, v); }
    inline bool read_u16(uintptr_t a, uint16_t& v) { return read_pod(a, v); }
    inline bool read_u32(uintptr_t a, uint32_t& v) { return read_pod(a, v); }
    inline bool read_i32(uintptr_t a, int32_t& v) { return read_pod(a, v); }
    inline bool read_u64(uintptr_t a, uint64_t& v) { return read_pod(a, v); }
    inline bool read_f32(uintptr_t a, float& v) { return read_pod(a, v); }
    inline bool read_ptr(uintptr_t a, uintptr_t& v) { return read_pod(a, v); }
    inline bool read_v3(uintptr_t a, v3& v) { return read_pod(a, v); }
    inline bool read_v4(uintptr_t a, v4& v) { return read_pod(a, v); }

    inline uintptr_t unity_player_base() {
        static uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(L"UnityPlayer.dll"));
        return base;
    }

    // Resolve a UnityEngine class by NAME and return its Il2CppClass*.
    //
    // The route used to gate on hardcoded UnityPlayer class-ID constants
    // (u + 0x17B0FC8 etc.). Those are build-specific: every BSG/Unity update that
    // reshuffles the type table moves them, and the route then rejected with
    // "not MeshRenderer" / "no Transform" on a perfectly valid scope. Names are
    // stable across builds, and UnityEngine.CoreModule.dll is already resolved by
    // name elsewhere in this codebase (unity.h, skeleton_visibility.h, ChamsModule).
    //
    // The caller still accepts the legacy constant as a fallback via
    // `matches_class_native`, so an unusual build that hides these classes from the
    // managed image still works the old way.
    inline uintptr_t unity_engine_class(const char* namespaze, const char* name) {
        static std::unordered_map<std::string, uintptr_t> cache;
        const std::string key = std::string(namespaze ? namespaze : "") + "|" + (name ? name : "");
        const auto cached = cache.find(key);
        if (cached != cache.end()) return cached->second;

        uintptr_t result = 0;
        if (const Il2CppImage* image = il2utils::resolve_image("UnityEngine.CoreModule.dll"))
        {
            if (const Il2CppClass* klass = il2utils::resolve_class(image, namespaze, name))
                result = reinterpret_cast<uintptr_t>(klass);
        }
        cache.emplace(key, result);
        return result;
    }

    // Read a native object's class NAME out of its Il2CppClass.
    //
    // Makes every class-identity rejection self-describing: "not MeshRenderer
    // (class='X', name_lookup=ok/miss)" distinguishes a build that MOVED the class
    // (lookup miss -> the legacy fallback is stale) from an object that simply is
    // not what the route assumed.
    // Read a MANAGED class's name out of its Il2CppClass.
    //
    // IMPORTANT: this is only valid for a *managed* Il2CppClass pointer (i.e. an
    // Il2CppObject's ->klass). A Unity NATIVE engine object's first word is Unity's
    // own internal class pointer, whose layout is NOT the managed Il2CppClass — reading
    // ->name at +0x10 from one yields x86 code bytes, which is what produced
    // `class='@WH   H   "S'`. That garbage was the diagnostic lying about its own
    // input, and it survived a fix that changed an unrelated pointer.
    //
    // Non-printable bytes abort the read: a type name is always printable ASCII, so
    // anything else means we were handed the wrong kind of pointer and must say so
    // rather than emit mojibake that reads like real data.
    inline std::string class_name_of(uintptr_t klass_managed) {
        if (!klass_managed) return {};
        const auto* klass = reinterpret_cast<const Il2CppClass*>(klass_managed);
        if (!range_readable(reinterpret_cast<uintptr_t>(klass), sizeof(const char*))) return "<unreadable>";
        const char* name = klass->name;
        if (!name || !range_readable(reinterpret_cast<uintptr_t>(name), 1)) return "<unreadable>";
        std::string out;
        for (int i = 0; i < 128; ++i)
        {
            if (!range_readable(reinterpret_cast<uintptr_t>(name + i), 1)) return "<unreadable>";
            const unsigned char c = static_cast<unsigned char>(name[i]);
            if (c == '\0') return out;
            if (c < 0x20 || c > 0x7E) return "<non-ascii: not a managed class>";
            out.push_back(static_cast<char>(c));
        }
        return out;
    }

    // MANAGED-domain identity check: `managed_klass` must be a managed Il2CppClass*
    // (e.g. some Il2CppObject's ->klass). Walks ->parent so a subclass satisfies a
    // base-class test.
    //
    // Do NOT call this with a class pointer read out of a NATIVE engine object: native
    // class pointers are not Il2CppClass, so ->parent reads an unrelated field. Native
    // identity is a plain compare against the native type-descriptor address.
    inline bool class_is_a(uintptr_t managed_klass, uintptr_t target) {
        if (!target || !managed_klass) return false;
        const Il2CppClass* klass = reinterpret_cast<const Il2CppClass*>(managed_klass);
        for (int depth = 0; klass && depth < 32; ++depth)
        {
            if (reinterpret_cast<uintptr_t>(klass) == target) return true;
            if (!range_readable(reinterpret_cast<uintptr_t>(klass), sizeof(void*))) return false;
            klass = klass->parent;
        }
        return false;
    }

    // MANAGED-domain helper: matches a managed class against a name-resolved target.
    inline bool matches_managed_class(uintptr_t managed_klass, uintptr_t target_klass) {
        if (!target_klass) return false;
        return class_is_a(managed_klass, target_klass);
    }

    // NATIVE-domain identity check: `native` is a class pointer read out of a native
    // engine object, so the only valid comparison is against the native type-descriptor
    // address. There is no name-based or subclass-walking equivalent in this domain.
    inline bool matches_native_class(uintptr_t native, uintptr_t legacy_id) {
        const uintptr_t u = unity_player_base();
        return u != 0 && native == u + legacy_id;
    }

    // Component lookup for a NATIVE GameObject. Declared here, defined after
    // find_component (which takes native pointers).
    inline bool find_component_named(uintptr_t game_object, const char* name, uintptr_t legacy_id,
        uintptr_t& out_native, int limit = 128);

    // -------------------------------------------------- managed-object helpers
    // Offset of UnityEngine.Object.m_CachedPtr, resolved DYNAMICALLY.
    //
    // The route previously hardcoded +0x10. unity.h resolves this field by name
    // (is_unity_object_alive) precisely because the offset is not guaranteed to be
    // stable across builds — a wrong offset yields a pointer into unrelated memory,
    // whose first word is then read as an Il2CppClass*. That is what produced the
    // garbage reject `not MeshRenderer (class='@WH   H   "S')`: the "class name"
    // was x86 bytes of code, not a string.
    //
    // Cached after the first successful resolve: the field is a fixed instance offset
    // for the process lifetime.
    inline int32_t cached_ptr_offset(Il2CppObject* probe) {
        static int32_t offset = -1;
        if (offset != -1) return offset;
        // A null/classless probe cannot resolve anything. Return WITHOUT latching:
        // latching 0 here would permanently poison the cache for every later caller,
        // so asking for the value purely to log it must be side-effect free.
        if (!probe || !probe->klass) return 0;
        offset = 0;
        if (const FieldInfo* f = il2utils::resolve_field(probe->klass, "m_CachedPtr"))
        {
            if (f->offset > 0) offset = f->offset;
        }
        // docs/optic_idea.md section 1 states the native pointer is read at object + 0x10
        // and that this applies to both cameras and LensRenderer. Resolving by name is
        // the more robust form, but it is a DEVIATION from the spec, so report what it
        // actually resolved to instead of silently assuming it agrees.
        if (offset > 0 && offset != 0x10)
        {
            logger::warn(std::format(
                "unity m_CachedPtr resolves to +0x{:X} but docs/optic_idea.md specifies +0x10 -- "
                "every managed->native read in the optic route uses the resolved value",
                offset));
        }
        return offset;
    }

    inline uintptr_t native_of(Il2CppObject* obj) {
        if (!obj) return 0;
        const int32_t offset = cached_ptr_offset(obj);
        // No offset resolved (class not walked yet / field absent): fall back to the
        // historical 0x10 rather than returning 0, but the route's own readability
        // guards downstream will reject a wrong pointer instead of trusting it.
        const uintptr_t field = reinterpret_cast<uintptr_t>(obj) + (offset > 0 ? offset : 0x10);
        uintptr_t p = 0;
        if (!read_ptr(field, p)) return 0;
        return p;
    }

    // Field resolver that walks the class hierarchy (il2utils::resolve_field may
    // only search the given class).
    //
    // Memoised on (class, name). FieldInfo records are fixed once IL2CPP has
    // initialised, and this sits on the per-frame path via read_managed_ref_field:
    // the unwound walk is a strcmp against every field of every class in the
    // hierarchy, repeated up to 250x/second. Only successes are cached, so a
    // not-yet-resolvable name still retries.
    inline const FieldInfo* field_in_hierarchy(const Il2CppClass* cls, const char* name) {
        // The key is `MetaKey`, not a `std::string` built per call. The old key was
        // `std::to_string(reinterpret_cast<uintptr_t>(cls)) + "." + name`, and the
        // pointer's decimal form is up to 20 digits -- past MSVC's 15-char SSO
        // buffer -- so the `to_string` was one heap allocation and the `+ "." +`
        // was a second, on EVERY lookup. This is on the per-frame path:
        // `read_managed_ref_field` calls it once or twice, and `acquire_packet`
        // calls `read_managed_ref_field` four times, so ~8 allocations per packet
        // for four offsets that never change, at up to 250 Hz.
        //
        // The file already recognised this exact cost class one call deeper --
        // `read_managed_ref_field` builds its backing-field name in a stack buffer
        // precisely because "this is per-frame and the concatenation was a heap
        // allocation on every call" -- and the same fix was not applied here.
        // `il2utils::detail::MetaKey` (il2cpp/meta_key.h) already exists for
        // exactly this and is used by `resolve_field`.
        //
        // The key copies the name's CONTENT, not its pointer, and a name that
        // does not fit the inline buffer is not memoised at all rather than
        // truncated -- see meta_key.h for why truncating would be a correctness
        // bug (two different long names colliding onto one entry).
        static std::unordered_map<il2utils::detail::MetaKey, const FieldInfo*,
            il2utils::detail::MetaKeyHash> cache;
        static std::mutex mutex;

        il2utils::detail::MetaKey key;
        if (!key.assign(cls, 0, name))
        {
            // Overlong name: resolve without memoising, rather than risk a key
            // that would collide with a different one.
            for (const Il2CppClass* c = cls; c; c = c->parent)
                if (const FieldInfo* f = il2utils::resolve_field(c, name))
                    return f;
            return nullptr;
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (const auto it = cache.find(key); it != cache.end())
                return it->second;
        }
        for (const Il2CppClass* c = cls; c; c = c->parent)
        {
            if (const FieldInfo* f = il2utils::resolve_field(c, name))
            {
                std::lock_guard<std::mutex> lock(mutex);
                cache.emplace(key, f);
                return f;
            }
        }
        return nullptr;
    }

    inline uintptr_t read_managed_ref_field(Il2CppObject* obj, const char* name) {
        if (!obj || !obj->klass) return 0;
        // Auto-properties store their value in '<Name>k__BackingField' — try the
        // backing field FIRST (the project-wide convention; plain names virtually
        // never exist for these — dump 2026-09-25:
        // CameraManager.<OpticCameraManager>k__BackingField, not 'OpticCameraManager').
        // Rs (2026-11-26): the manager field is now the PLAIN private
        // CameraManagerRs._opticCameraManager, while the optic manager's CurrentOpticSight
        // and Camera are still <X>k__BackingField -- so the backing-then-bare fallback
        // below covers both generations.
        // Built in a stack buffer, not a std::string: this is per-frame and the
        // concatenation was a heap allocation on every call.
        char backing[128];
        const int n = std::snprintf(backing, sizeof(backing), "<%s>k__BackingField", name);
        const FieldInfo* f = (n > 0 && static_cast<size_t>(n) < sizeof(backing))
            ? field_in_hierarchy(obj->klass, backing)
            : nullptr;
        if (!f)
            f = field_in_hierarchy(obj->klass, name);
        if (!f || f->offset == 0) return 0;
        uintptr_t v = 0;
        if (!read_ptr(reinterpret_cast<uintptr_t>(obj) + f->offset, v)) return 0;
        return v;
    }

    // --------------------------------------------- Unity instance-ID lookup
    inline uint32_t instance_hash(uint32_t id) {
        uint32_t x = id * 0x1001u + 0x7ED55D16u;
        x = x ^ (x >> 19) ^ 0xC761C23Cu;
        x = x * 0x21u + 0x165667B1u;
        x = (x + 0xD3A2646Cu) ^ (x << 9);
        x = x * 9u + 0xFD7046C5u;
        return x ^ (x >> 16) ^ 0xB55A4F09u;
    }

    inline bool instance_from_id(uint32_t id, uintptr_t& out) {
        if (id == 0) return false;
        const uintptr_t u = unity_player_base();
        uintptr_t root = 0;
        if (!read_ptr(u + 0x1A237F8, root) || !root) return false;
        uintptr_t table = 0;
        if (!read_ptr(root, table) || !table) return false;
        uint32_t mask = 0;
        if (!read_u32(root + 8, mask)) return false;
        if (mask < 8 || mask > (1u << 27) || (mask & 7) != 0) return false;
        const uint32_t m8 = mask / 8;
        if ((m8 & (m8 + 1)) != 0) return false;

        const uint32_t hash = instance_hash(id);
        uint32_t index = hash & mask;
        for (uint32_t step = 8; step <= 512; step += 8)
        {
            const uintptr_t entry = table + static_cast<uintptr_t>(index) * 3;
            uint32_t stored = 0;
            if (!read_u32(entry, stored)) return false;
            if (stored == (hash & 0xFFFFFFFCu))
            {
                uint32_t stored_id = 0;
                if (!read_u32(entry + 8, stored_id)) return false;
                if (stored_id == id) return read_ptr(entry + 16, out) && out != 0;
            }
            if (stored == 0xFFFFFFFFu) break;
            index = (index + step) & mask;
        }
        return false;
    }

    // Find a native component of the type described by `descriptor` inside a
    // GameObject's component array.
    inline bool find_component(uintptr_t game_object, uintptr_t descriptor, uintptr_t& out,
        uint32_t limit = 64) {
        uintptr_t entries = 0;
        uint64_t count = 0;
        if (!read_ptr(game_object + 0x58, entries) || !entries) return false;
        if (!read_u64(game_object + 0x68, count) || count == 0 || count > limit) return false;
        uint32_t first_type = 0, type_count = 0;
        if (!read_u32(descriptor + 0x30, first_type)) return false;
        if (!read_u32(descriptor + 0x34, type_count) || type_count == 0 || type_count > 1024)
            return false;
        for (uint64_t i = 0; i < count; ++i)
        {
            const uintptr_t entry = entries + i * 16;
            uint32_t type_id = 0;
            if (!read_u32(entry, type_id)) return false;
            if (static_cast<uint32_t>(type_id - first_type) < type_count)
            {
                uintptr_t p = 0;
                if (!read_ptr(entry + 8, p) || !p) return false;
                out = p;
                return true;
            }
        }
        return false;
    }

    // System.Type for a UnityEngine class, cached. Built the way the ballistic walk
    // builds g_ballistic_type: resolve class -> class type -> Type object.
    // MANAGED only — the returned Type is for unity::gameobject_get_component, which
    // requires a MANAGED GameObject.
    inline Il2CppObject* system_type_for(const char* namespaze, const char* name) {
        static std::unordered_map<std::string, Il2CppObject*> cache;
        const std::string key = std::string(namespaze ? namespaze : "") + "|" + (name ? name : "");
        const auto cached = cache.find(key);
        if (cached != cache.end()) {
            // A cached System.Type is normally process-lifetime (rooted by the runtime's
            // type cache), but on Unity 6 a stale entry must not be handed back as if it
            // were live. Re-acquire on a dead pointer rather than returning it.
            if (eft_api::is_live_object(cached->second))
                return cached->second;
            static bool logged = false;
            if (!logged) {
                logged = true;
                logger::info("liveness: optics_lens_pipeline system_type_for reacquired a dead System.Type");
            }
            cache.erase(cached);
        }
        Il2CppObject* type = nullptr;
        if (const Il2CppImage* image = il2utils::resolve_image("UnityEngine.CoreModule.dll"))
            type = il2utils::get_system_type(image, namespaze, name);
        cache.emplace(key, type);
        return type;
    }


    // Component lookup for a NATIVE GameObject.
    //
    // `game_object` here is a native engine pointer (e.g. `read_ptr(lens_native + 0x58)`),
    // so this MUST stay in the native domain. find_component() walks the GameObject's
    // native component array and matches each entry's type id against a range read from
    // a *Unity native type descriptor* (first_type @+0x30, type_count @+0x34) — the
    // legacy constant is exactly that address.
    //
    // DO NOT "improve" this to unity::gameobject_get_component(name): that is a MANAGED
    // call expecting a managed GameObject*, and passing a native pointer makes the
    // managed method dereference it as an Il2CppObject and walk into unrelated memory.
    // That was tried on 2026-09-26 and crashed the game. The route now gets Transform /
    // MeshFilter through the managed chain instead, so this is only used for
    // native-only lookups.
    inline bool find_component_named(uintptr_t game_object, const char* name, uintptr_t legacy_id,
        uintptr_t& out_native, int limit) {
        (void)name;
        const uintptr_t u = unity_player_base();
        return u != 0 && find_component(game_object, u + legacy_id, out_native, limit);
    }

    struct route
    {
        bool valid = false;
        std::string reason;
        uintptr_t lens_native = 0;
        uintptr_t lens_transform_native = 0;
        uintptr_t optic_sight_managed = 0;
        uintptr_t material_native = 0;
        // Managed objects for the Unity 6 route. The native pointers above are
        // retained for legacy builds and the accepted-route provenance log, but
        // the Unity 6 path reads material/transform/bounds through these managed
        // objects (material.GetVector, transform.get_localPosition/get_parent,
        // Renderer.get_bounds) instead of hand-derived native offsets, so the
        // layout does not need to be re-derived per build. The lens mesh is never
        // read (the scoped projection is retired; zoom is the radial fit).
        Il2CppObject* lens_renderer_managed = nullptr;
        Il2CppObject* lens_transform_managed = nullptr;
        Il2CppObject* material_managed = nullptr;
        uintptr_t scales_addr = 0, shifts_addr = 0, shift_dir_addr = 0;
        uintptr_t fov_nodes[3] = {0, 0, 0}; // HandsHierarchy.Self, Ribcage.Original, Weapon_Root_Third
        float lens_bounds_center[3] = {0, 0, 0};
        float lens_bounds_extents[3] = {0, 0, 0};

        // Provenance, logged once when the route is accepted. Every value here took
        // a name-based or spec-constant lookup to obtain, so a single accepted-route
        // line is enough to re-derive the whole thing on a future build without
        // re-instrumenting. Cheap to carry (the route is cached), and it is the
        // difference between diagnosing a regression in one run and a week of it.
        int32_t cached_ptr_offset = 0; // resolved m_CachedPtr; docs/optic_idea.md says 0x10
        // Which route produced the accepted shader name: 0 = spec's native path,
        // 1 = managed-API fallback. Printed on the accepted line so a fallback that never
        // fires is distinguishable from one that was never wired up.
        int32_t shader_name_source = 0;
        uint32_t mask_points = 0;     // filled per frame by the caller
    };

    // A compact identity signature for a route, for comparing two OpticSight objects that
    // the game appears to swap between.
    //
    // 2026-09-27: the route alternated on every rebuild (throttled to 1 Hz) between two
    // OpticSight objects 128 bytes apart, with DIFFERENT lens natives, DIFFERENT mesh
    // instance ids, and the SAME world bounds to within 0.0004 units. The staleness
    // predicate is pointer inequality, so each alternation dropped a good route and cost
    // a frame of fallback. Serialising the refresh removed the torn-packet half of the
    // race but cannot fix a predicate that is itself wrong.
    //
    // Whether the twins are genuinely interchangeable is not guessable from pointers --
    // every pointer-derived field differs. What IS comparable is the one thing both
    // instances agree on: the lens's world-space position. So this signature mixes both:
    // the identity fields expected to differ, and the bounds expected to match. One run
    // then shows which hypothesis holds.
    inline std::string route_signature(const route& r) {
        if (!r.valid) return "<invalid route>";
        return std::format(
            "lens=0x{:X} xform=0x{:X} mat=0x{:X} bounds=({:.5f},{:.5f},{:.5f})",
            r.lens_native, r.lens_transform_native, r.material_native,
            static_cast<double>(r.lens_bounds_center[0]),
            static_cast<double>(r.lens_bounds_center[1]),
            static_cast<double>(r.lens_bounds_center[2]));
    }

    // Are two routes INTERCHANGEABLE for everything a route is actually consumed for?
    //
    // 2026-09-27, the fix for "ESP zoom takes a few ticks to switch, but it is still
    // visible". Measured cause, from the live log rather than inference:
    //
    //   The game alternates `CurrentOpticSight` between two adjacent instances roughly
    //   twice a second. `auto_k` -- which is 1/magnification -- flips between 0.166 and
    //   0.761 in lockstep, i.e. the two instances are DIFFERENT OPTICS (1.3x vs 6.0x), not
    //   two views of one optic. Each alternation trips the pointer-inequality staleness
    //   check, drops the route, and costs up to one second of radial fallback at the 1 Hz
    //   rebuild throttle. The ESP zoom is therefore stepping once or twice a second, and
    //   the user can see it switch.
    //
    //   Crucially the FOV difference is NOT part of the route: `combined` is rebuilt from
    //   the LIVE optic camera matrices every acquire (the route contributes only the
    //   affine map and the lens bounds). So a route built from either instance produces
    //   the same mask, and the magnification follows the camera regardless. Keeping the
    //   older route is therefore not a staleness compromise -- it is the correct answer,
    //   and it removes the fallback windows where the zoom is driven by a differently
    //   calibrated `auto_k`.
    //
    // The test is on the quantities the route CONSUMES, never on pointers, and the mesh
    // instance id is deliberately excluded: both instances instantiate the same asset
    // (`verts=66 indices=216 tris=72`, `affine pieces=24`, `coverage=0.01`) at
    // effectively the same place, so a different instance id is not a difference in the
    // mask. Tolerances are tight enough that a genuinely different scope -- different
    // geometry, or moved -- fails and the old pointer-inequality behaviour returns.
    inline bool routes_interchangeable(const route& a, const route& b) {
        if (!a.valid || !b.valid) return false;
        constexpr float kPosTol = 0.01f; // 1 cm; observed twin delta was 0.0004
        for (int i = 0; i < 3; ++i)
        {
            if (std::fabs(a.lens_bounds_center[i] - b.lens_bounds_center[i]) > kPosTol)
                return false;
            if (std::fabs(a.lens_bounds_extents[i] - b.lens_bounds_extents[i]) > kPosTol)
                return false;
        }
        return true;
    }


    // Property-name registry lookup (section 4 of the doc).
    inline bool property_name(uint32_t id, std::string& out) {
        const uintptr_t u = unity_player_base();
        const uint32_t tag = id >> 30;
        const uint32_t index = id & 0x3FFFFFFFu;
        uintptr_t slot = 0;
        if (tag == 0)
        {
            uintptr_t root = 0;
            if (!read_ptr(u + 0x1A8E910, root) || !root) return false;
            uint32_t count = 0;
            if (!read_u32(root + 0x10, count) || index >= count || index > (1u << 20)) return false;
            uintptr_t slots = 0;
            if (!read_ptr(root, slots) || !slots) return false;
            slot = slots + static_cast<uintptr_t>(index) * 8;
        }
        else
        {
            uintptr_t table = 0;
            uint32_t last = 0;
            if (tag == 1)
            {
                table = u + 0x19FE2C0;
                last = 122;
            }
            else if (tag == 2)
            {
                table = u + 0x19FE6A0;
                last = 20;
            }
            else if (tag == 3)
            {
                table = u + 0x19FE750;
                last = 25;
            }
            else
                return false;
            if (index > last) return false;
            slot = table + static_cast<uintptr_t>(index) * 8;
        }
        uintptr_t name_ptr = 0;
        if (!read_ptr(slot, name_ptr) || !name_ptr) return false;
        char buf[129]{};
        if (!range_readable(name_ptr, 128)) return false;
        size_t n = 0;
        const char* s = reinterpret_cast<const char*>(name_ptr);
        while (n < 128 && s[n] != '\0') ++n;
        if (n == 0 || n >= 128) return false;
        std::memcpy(buf, s, n);
        out.assign(buf, n);
        return true;
    }

    inline bool resolve_material_vectors(uintptr_t material, route& r) {
        uintptr_t sheet_base = 0;
        if (!read_ptr(material + 0x108, sheet_base) || !sheet_base) return false;
        const uintptr_t sheet = sheet_base + 0x60;
        uintptr_t ids = 0, descriptors = 0, values = 0;
        uint64_t begin = 0, end = 0;
        int32_t bias = 0;
        if (!read_ptr(sheet + 0x10, ids) || !ids) return false;
        if (!read_ptr(sheet + 0x30, descriptors) || !descriptors) return false;
        if (!read_ptr(sheet + 0x50, values) || !values) return false;
        if (!read_u64(sheet + 0x80, begin) || !read_u64(sheet + 0x88, end)) return false;
        if (!read_i32(sheet + 0xC0, bias)) return false;
        if (begin > end || end > 256) return false;

        int found = 0;
        for (uint64_t i = begin; i < end; ++i)
        {
            uint32_t id = 0;
            if (!read_u32(ids + i * 4, id)) return false;
            std::string name;
            if (!property_name(id, name)) continue;
            if (name != "_Scales" && name != "_Shifts" && name != "_ShiftDirection") continue;
            uint64_t descriptor = 0;
            if (!read_u64(descriptors + i * 8, descriptor)) return false;
            if (descriptor & (1ull << 40)) return false; // color conversion
            const uint32_t off = static_cast<uint32_t>(descriptor & 0xFFFFFull);
            const uintptr_t addr = values + static_cast<uintptr_t>(bias + static_cast<int32_t>(off));
            if (name == "_Scales")
            {
                r.scales_addr = addr;
                ++found;
            }
            else if (name == "_Shifts")
            {
                r.shifts_addr = addr;
                ++found;
            }
            else
            {
                r.shift_dir_addr = addr;
                ++found;
            }
        }
        return found == 3;
    }

    // The one shader whose image-placement math section 5 of docs/optic_idea.md reproduces.
    // Section 3 is emphatic that this must be checked by name, not inferred from the
    // presence of familiar properties: "a different shader may place or distort the image
    // differently." Section 4's `require len(addresses) == 3` is a decent secondary
    // signal but is not a substitute.
    inline constexpr const char* kOpticSightShaderName = "CW FX/OpticSight";

    inline bool shader_name(uintptr_t shader, std::string& out) {
        auto native_string = [](uintptr_t addr, std::string& s) {
            uint8_t inline_flag = 0;
            if (!read_u8(addr + 0x20, inline_flag)) return false;
            if (inline_flag == 1)
            {
                int8_t len_byte = 0;
                if (!read_pod(addr + 0x18, len_byte)) return false;
                const int length = 24 - static_cast<int>(len_byte);
                if (length < 0 || length > 24) return false;
                if (length == 0)
                {
                    s.clear();
                    return true;
                }
                if (!range_readable(addr, static_cast<size_t>(length))) return false;
                s.assign(reinterpret_cast<const char*>(addr), static_cast<size_t>(length));
                return true;
            }
            uint64_t length = 0;
            if (!read_u64(addr + 0x10, length) || length > 128) return false;
            if (length == 0)
            {
                s.clear();
                return true;
            }
            uintptr_t data = 0;
            if (!read_ptr(addr, data) || !data) return false;
            if (!range_readable(data, static_cast<size_t>(length))) return false;
            s.assign(reinterpret_cast<const char*>(data), static_cast<size_t>(length));
            return true;
        };

        const uintptr_t u = unity_player_base();
        uintptr_t klass = 0;
        // Native object -> native class pointer: compare against the native
        // type-descriptor address. A name lookup is not possible here (and a managed
        // class check would read ->parent off the wrong layout).
        if (!read_ptr(shader, klass) || !matches_native_class(klass, 0x1743CD0))
            return false;
        uintptr_t parsed = 0;
        if (read_ptr(shader + 0x3D0, parsed) && parsed)
        {
            if (native_string(parsed + 0x80, out)) return true;
        }
        return native_string(shader + 0x78, out);
    }

    // The shader name through Unity's own managed API, as a FALLBACK for the native
    // read above.
    //
    // 2026-09-28. The spec (section 3) specifies the native route and this file
    // implements it faithfully: material+0x60 -> instance-table hash -> shader+0x3D0
    // -> native byte string at +0x80, falling back to +0x78. That is four
    // build-fragile offsets plus a hand-rolled hash walk. This is the same question
    // asked through the managed ABI, which cannot drift when an offset moves:
    //
    //     Renderer.get_sharedMaterial() -> Material
    //     Material.get_shader()         -> Shader
    //     Shader.get_name()             -> System.String*  (managed UTF-16)
    //     il2utils::conv_string()       -> std::string     (already in il2utils.h)
    //
    // It is deliberately a FALLBACK and not a replacement. The native path is what the
    // spec asks for and it is verified working; churning a verified check for a
    // robustness argument is how Defect B happened. What this buys is that a game update
    // which invalidates +0x60/+0x3D0/+0x80/+0x78 degrades to "slower, noisier" instead of
    // "silently accepts a different shader" -- and the route's own diagnostic already
    // admits (+0x170/+0x180/+0xE8/+0x122/+0x25C are unverified on this build), so that
    // day is not hypothetical.
    //
    // NOTE this resolves the name only. resolve_material_vectors() still needs the
    // native material pointer for the property sheet, and that continues to come from
    // the instance table; see the call site for how the two paths are reconciled.
    inline std::string shader_name_via_managed(Il2CppObject* lens_renderer_managed) {
        if (!lens_renderer_managed || !lens_renderer_managed->klass) return {};
        // A dead managed wrapper keeps a valid klass after the native side is gone
        // (scene unload), which is exactly how a stale route looks. Do not call into it.
        if (!unity::is_unity_object_alive(lens_renderer_managed, "optics/lens_renderer")) return {};

        Il2CppObjectInstance lens_inst(lens_renderer_managed);
        // sharedMaterial, never material: `material` INSTANTIATES a copy, which is a
        // side effect on a renderer we do not own and can return null in edit mode.
        const auto get_shared_material =
            lens_inst.get_method<Il2CppObject* (*)(Il2CppObject*)>("get_sharedMaterial", 0, false);
        if (!get_shared_material) return {};
        Il2CppObject* material = get_shared_material(lens_renderer_managed);
        if (!material || !unity::is_unity_object_alive(material, "optics/material")) return {};

        Il2CppObjectInstance mat_inst(material);
        const auto get_shader =
            mat_inst.get_method<Il2CppObject* (*)(Il2CppObject*)>("get_shader", 0, false);
        if (!get_shader) return {};
        Il2CppObject* shader = get_shader(material);
        if (!shader || !unity::is_unity_object_alive(shader, "optics/shader")) return {};

        Il2CppObjectInstance shader_inst(shader);
        const auto get_name =
            shader_inst.get_method<Il2CppString* (*)(Il2CppObject*)>("get_name", 0, false);
        if (!get_name) return {};
        return il2utils::conv_string(get_name(shader));
    }

    // FOV-node Transforms from the local player (managed reads only).
    //
    // These are stored as managed Transform pointers (reinterpreted into the
    // route's uintptr_t fov_nodes array). The Unity 6 lens-chain walk matches the
    // managed transform it is currently composing against these pointers, so no
    // native hierarchy/node index is derived -- the managed get_parent /
    // get_localPosition / get_localRotation / get_localScale chain carries the pose.
    inline bool resolve_fov_nodes(Il2CppObject* local_player, route& r) {
        if (!local_player || !local_player->klass) return false;

        Il2CppObjectInstance player(local_player);
        const auto get_hands = player.get_method<Il2CppObject* (*)(Il2CppObject*)>(
            "get_HandsController", 0, false);
        Il2CppObject* hands = get_hands ? get_hands(local_player) : nullptr;
        Il2CppObject* hands_self = nullptr;
        if (hands)
        {
            const uintptr_t hierarchy_managed =
                read_managed_ref_field(hands, "_handsHierarchy");
            if (hierarchy_managed)
                hands_self = reinterpret_cast<Il2CppObject*>(
                    read_managed_ref_field(reinterpret_cast<Il2CppObject*>(hierarchy_managed), "Self"));
        }

        // get_PlayerBody is a pure field return (`mov rax,[rcx+1A0h]; ret`):
        // read Player._playerBody directly. local_player was checked above.
        Il2CppObject* player_body = *reinterpret_cast<Il2CppObject**>(
            reinterpret_cast<uintptr_t>(local_player)
            + game_structs::Player::player_body);
        Il2CppObject* player_bones = player_body
            ? reinterpret_cast<Il2CppObject*>(read_managed_ref_field(player_body, "PlayerBones"))
            : nullptr;
        Il2CppObject* ribcage_orig = nullptr;
        Il2CppObject* weapon_root = nullptr;
        if (player_bones)
        {
            Il2CppObject* ribcage = reinterpret_cast<Il2CppObject*>(
                read_managed_ref_field(player_bones, "Ribcage"));
            if (ribcage)
                ribcage_orig = reinterpret_cast<Il2CppObject*>(
                    read_managed_ref_field(ribcage, "Original"));
            weapon_root = reinterpret_cast<Il2CppObject*>(
                read_managed_ref_field(player_bones, "Weapon_Root_Third"));
        }

        // `component` is a Transform (or a component whose GameObject carries the
        // Transform). `Self`, `Ribcage.Original` and `Weapon_Root_Third` are already
        // Transforms; the round-trip below only normalises a component to its own
        // Transform, exactly as the ISIL access path (Component.get_transform) does.
        const auto transform_of = [](Il2CppObject* component) -> Il2CppObject* {
            if (!component) return nullptr;
            if (!unity::is_unity_object_alive(component, "optics/fov_component")) return nullptr;
            Il2CppObject* go = unity::component_get_game_object(component);
            return go ? unity::gameobject_get_transform(go) : nullptr;
        };

        Il2CppObject* t0 = transform_of(hands_self);
        Il2CppObject* t1 = ribcage_orig;
        Il2CppObject* t2 = weapon_root;
        if (!t0 || !t1 || !t2) return false;

        r.fov_nodes[0] = reinterpret_cast<uintptr_t>(t0);
        r.fov_nodes[1] = reinterpret_cast<uintptr_t>(t1);
        r.fov_nodes[2] = reinterpret_cast<uintptr_t>(t2);
        return true;
    }

    // -------------------------------------------------- Unity 6 managed readers
    // The optic-lens route below was originally written against the Unity 2022
    // native Renderer/Mesh/Material/Shader/Transform offsets. On Unity 6 those
    // layouts differ, so every deep read is re-derived here through the managed
    // engine API instead (mesh.vertices / material.GetVector /
    // camera.worldToCameraMatrix / transform.get_localPosition/get_parent), which
    // the game exposes and which therefore cannot drift when a native offset moves.

    // Intern a literal as a pinned managed Il2CppString, once per distinct
    // literal. This header cannot include eft_api.h (whose cached_string does the
    // same) because eft_api.h -> eft_camera.h -> optics_lens_pipeline.h is a
    // cycle. One il2cpp_string_new + one gchandle pin per literal, process-wide.
    template <size_t N>
    inline Il2CppString* interned_string(const char (&literal)[N]) {
        static il2cpp::gchandle_owner cached;
        if (!cached)
            cached = reinterpret_cast<Il2CppObject*>(il2cpp::il2cpp_string_new(literal));
        return reinterpret_cast<Il2CppString*>(cached.get());
    }


    // Local TRS of a managed Transform, via get_localPosition / get_localRotation /
    // get_localScale (all struct returns through IL2CPP's hidden sret buffer).
    inline bool transform_local_pose(Il2CppObject* t, v3& p, v4& q, v3& s) {
        if (!t || !t->klass) return false;
        if (!unity::is_unity_object_alive(t, "optics/transform")) return false;
        Il2CppObjectInstance tr(t);
        const auto get_lp = tr.get_method<void (*)(v3*, Il2CppObject*)>("get_localPosition", 0, false);
        const auto get_lr = tr.get_method<void (*)(v4*, Il2CppObject*)>("get_localRotation", 0, false);
        const auto get_ls = tr.get_method<void (*)(v3*, Il2CppObject*)>("get_localScale", 0, false);
        if (!get_lp || !get_lr || !get_ls) return false;
        get_lp(&p, t);
        get_lr(&q, t);
        get_ls(&s, t);
        return true;
    }


    // Managed material vector: Material.GetVector(string name). The string overload
    // is selected by parameter type (GetVector(int) shares the name and arity).
    inline bool read_material_vector_managed(Il2CppObject* material, Il2CppString* prop, v4& out) {
        if (!material || !material->klass || !prop) return false;
        // A dead material keeps a valid klass after the native side is gone (scene
        // unload / scope swap), so the null+klass check above is not enough: calling
        // Material.GetVector on it faults inside GameAssembly on the null m_CachedPtr.
        if (!unity::is_unity_object_alive(material, "optics/material")) return false;
        Il2CppObjectInstance m(material);
        const auto get_vector = m.get_method_by_param<void (*)(v4*, Il2CppObject*, Il2CppString*)>(
            "GetVector", 1, /*param_index=*/0, IL2CPP_TYPE_STRING, /*log_fail=*/false);
        if (!get_vector) return false;
        get_vector(&out, material, prop);
        return all_finite4(out);
    }

    inline bool read_material_vectors_managed(Il2CppObject* material,
        v4& scales, v4& shifts, v4& shift_dir) {
        return read_material_vector_managed(material, interned_string("_Scales"), scales)
            && read_material_vector_managed(material, interned_string("_Shifts"), shifts)
            && read_material_vector_managed(material, interned_string("_ShiftDirection"), shift_dir);
    }

    // Managed camera matrices: worldToCameraMatrix + nonJitteredProjectionMatrix
    // (falling back to projectionMatrix when the non-jittered matrix is degenerate).
    // All three are Matrix4x4 struct returns through the hidden sret buffer; Unity's
    // Matrix4x4 is column-major, which is exactly linalg::mat4's m[col*4+row].
    inline bool read_camera_matrices_managed(Il2CppObject* cam, mat4& view, mat4& vp) {
        if (!cam || !cam->klass) return false;
        // Same dead-wrapper hazard as the material reader: a freed camera keeps its
        // klass, so get_worldToCameraMatrix would fault on the null native pointer.
        if (!unity::is_unity_object_alive(cam, "optics/camera")) return false;
        Il2CppObjectInstance c(cam);
        const auto get_view = c.get_method<void (*)(float*, Il2CppObject*)>("get_worldToCameraMatrix", 0, false);
        const auto get_proj = c.get_method<void (*)(float*, Il2CppObject*)>("get_projectionMatrix", 0, false);
        const auto get_nonjit = c.get_method<void (*)(float*, Il2CppObject*)>("get_nonJitteredProjectionMatrix", 0, false);
        if (!get_view || !get_proj) return false;

        float view_buf[16], proj_buf[16], nj_buf[16];
        get_view(view_buf, cam);
        get_proj(proj_buf, cam);

        mat4 proj{};
        if (get_nonjit)
        {
            get_nonjit(nj_buf, cam);
            std::memcpy(proj.m, nj_buf, sizeof(proj.m));
        }
        else
        {
            std::memcpy(proj.m, proj_buf, sizeof(proj.m));
        }
        // Non-degenerate projection: m11 (fov coefficient) cannot be ~0 for any
        // usable FOV, and an unset non-jittered matrix is identity (m11 == 1). Use
        // the active projection when the non-jittered slot did not produce a real one.
        if (std::fabs(proj.at(1, 1)) < 1e-6f)
        {
            std::memcpy(proj.m, proj_buf, sizeof(proj.m));
            if (std::fabs(proj.at(1, 1)) < 1e-6f) return false;
        }

        std::memcpy(view.m, view_buf, sizeof(view.m));
        vp = mat_mul(proj, view);
        for (float f : vp.m)
            if (!std::isfinite(f)) return false;
        return true;
    }

    // Managed camera pose: camera.get_transform(), then the parent chain via
    // get_localPosition / get_localRotation / get_parent. Mirrors the legacy native
    // hierarchy walk (same TRS / quaternion composition order).
    inline bool camera_transform_pose_managed(Il2CppObject* cam, v3& pos, float quat[4]) {
        if (!cam || !cam->klass) return false;
        if (!unity::is_unity_object_alive(cam, "optics/camera")) return false;
        Il2CppObjectInstance c(cam);
        const auto get_transform = c.get_method<Il2CppObject* (*)(Il2CppObject*)>("get_transform", 0, false);
        if (!get_transform) return false;
        Il2CppObject* cur = get_transform(cam);
        if (!cur || !unity::is_unity_object_alive(cur, "optics/camera_transform")) return false;

        pos = {0, 0, 0};
        float q[4] = {0, 0, 0, 1};
        int guard = 0;
        while (cur && guard++ < 64)
        {
            v3 p;
            v4 qq;
            v3 s;
            if (!transform_local_pose(cur, p, qq, s)) return false;
            if (!all_finite3(p) || !all_finite4(qq) || !all_finite3(s)) return false;
            const float lensq = qq.x * qq.x + qq.y * qq.y + qq.z * qq.z + qq.w * qq.w;
            if (lensq < 0.5f || lensq > 1.5f) return false;
            const mat4 child = trs(p, qq, s);
            const v4 acc = mat_mul_v(child, v4{pos.x, pos.y, pos.z, 1.f});
            pos = {acc.x, acc.y, acc.z};
            const float ax = qq.x, ay = qq.y, az = qq.z, aw = qq.w;
            const float bx = q[0], by = q[1], bz = q[2], bw = q[3];
            q[0] = aw * bx + ax * bw + ay * bz - az * by;
            q[1] = aw * by - ax * bz + ay * bw + az * bx;
            q[2] = aw * bz + ax * by - ay * bx + az * bw;
            q[3] = aw * bw - ax * bx - ay * by - az * bz;
            cur = unity::transform_get_parent(cur);
        }
        if (guard > 64) return false;
        std::memcpy(quat, q, sizeof(float) * 4);
        return true;
    }

    // Managed renderer bounds: Renderer.get_bounds() -> Bounds { center, extents }.
    inline bool renderer_bounds_managed(Il2CppObject* renderer, float center[3], float extents[3]) {
        if (!renderer || !renderer->klass) return false;
        if (!unity::is_unity_object_alive(renderer, "optics/renderer")) return false;
        Il2CppObjectInstance r(renderer);
        const auto get_bounds = r.get_method<void (*)(float*, Il2CppObject*)>("get_bounds", 0, false);
        if (!get_bounds) return false;
        float buf[6];
        get_bounds(buf, renderer);
        std::memcpy(center, buf, sizeof(float) * 3);
        std::memcpy(extents, buf + 3, sizeof(float) * 3);
        return true;
    }

    // Build/refresh the static route from the active optic sight.
    //
    // The Unity 6 route reads geometry/material/camera/transform through the managed
    // engine API (mesh.vertices / material.GetVector / camera.worldToCameraMatrix /
    // transform.get_localPosition/get_parent), so the deep native Renderer/Mesh/
    // Material/Shader/Transform offsets are not hand-derived. If any required object
    // or field is missing the route rejects and the caller falls back to the radial
    // path.
    inline bool build_route(Il2CppObject* local_player, route& r, std::string& why) {
        r.valid = false;
        if (!local_player)
        {
            why = "no local player";
            return false;
        }

        // CameraManager (static) -> _instance (ICameraManager, actually CameraManagerRs or
        // CameraManagerMono) -> _opticCameraManager (OpticCameraManagerRs) -> CurrentOpticSight.
        Il2CppImage* img = il2utils::resolve_image("Assembly-CSharp.dll");
        if (!img)
        {
            why = "no Assembly-CSharp";
            return false;
        }
        const Il2CppClass* cm_class = il2utils::resolve_class(img, "EFT.CameraControl", "CameraManager");
        if (!cm_class)
        {
            why = "no CameraManager class";
            return false;
        }
        uintptr_t cm_managed = 0;
        if (const void* static_fields = il2cpp::il2cpp_class_static_fields(cm_class))
            std::memcpy(&cm_managed, static_fields, sizeof(void*));
        if (!cm_managed)
        {
            why = "CameraManager singleton null";
            return false;
        }
        // The CameraManager _instance is raid-scoped; on Unity 6 it can be freed and
        // its static slot left holding a dead pointer. Mirror optic_camera_from_manager:
        // re-acquire next frame instead of walking fields off a dead/half-initialised
        // object -- reading CurrentOpticSight/LensRenderer off it while the game is
        // still building the scope's calibration data is what forced the interface
        // dispatch slow path to fault on a half-initialised klass (klass->name == 0).
        if (!eft_api::is_live_object(reinterpret_cast<Il2CppObject*>(cm_managed)))
        {
            why = "CameraManager singleton not live";
            return false;
        }

        uintptr_t optic_cam_manager_managed =
            read_managed_ref_field(reinterpret_cast<Il2CppObject*>(cm_managed), "_opticCameraManager");
        if (!optic_cam_manager_managed)
        {
            why = "no OpticCameraManager";
            return false;
        }
        if (!eft_api::is_live_object(reinterpret_cast<Il2CppObject*>(optic_cam_manager_managed)))
        {
            why = "OpticCameraManager not live";
            return false;
        }
        uintptr_t sight_managed =
            read_managed_ref_field(reinterpret_cast<Il2CppObject*>(optic_cam_manager_managed),
                "CurrentOpticSight");
        if (!sight_managed)
        {
            why = "no CurrentOpticSight";
            return false;
        }
        if (!eft_api::is_live_object(reinterpret_cast<Il2CppObject*>(sight_managed)))
        {
            why = "CurrentOpticSight not live";
            return false;
        }

        uintptr_t lens_renderer_managed =
            read_managed_ref_field(reinterpret_cast<Il2CppObject*>(sight_managed), "LensRenderer");
        if (!lens_renderer_managed)
        {
            why = "no LensRenderer";
            return false;
        }
        if (!eft_api::is_live_object(reinterpret_cast<Il2CppObject*>(lens_renderer_managed)))
        {
            why = "LensRenderer not live";
            return false;
        }
        Il2CppObject* const lens_renderer_obj = reinterpret_cast<Il2CppObject*>(lens_renderer_managed);
        const uintptr_t lens_native = native_of(lens_renderer_obj);
        if (!lens_native)
        {
            why = "LensRenderer native null";
            return false;
        }

        // Class sanity (doc section 2). Identity is checked on the MANAGED object
        // (->klass), never on the native one. A native engine object's leading word is
        // Unity's internal class pointer, not a managed Il2CppClass, so reading ->name
        // from it returns code bytes. unity_engine_class() returns a real managed
        // Il2CppClass*, so the comparison (and the ->parent walk for subclasses) is
        // layout-safe on both sides.
        //
        // The declared type is UnityEngine.Renderer, NOT MeshRenderer: the ISIL shows
        // OpticSight using `this.LensRenderer (UnityEngine.Renderer)` in every access
        // (Renderer.GetSharedMaterial, Component.get_transform). matches_managed_class
        // is subclass-accepting, so the base class accepts MeshRenderer and friends.
        const uintptr_t managed_klass = reinterpret_cast<uintptr_t>(lens_renderer_obj->klass);
        const uintptr_t renderer_klass = unity_engine_class("UnityEngine", "Renderer");
        if (!matches_managed_class(managed_klass, renderer_klass))
        {
            why = "not a Renderer (managed class='" + class_name_of(managed_klass)
                + "', name_lookup=" + (renderer_klass ? "ok" : "MISS") + ")";
            return false;
        }

        // ---- MANAGED chain (name-resolved, build-stable) ----------------------
        // Everything reachable from a managed Il2CppObject* is fetched through the
        // managed API rather than by walking native component arrays. OpticSight's own
        // code does exactly this (ISIL: `Component.get_transform, this.LensRenderer
        // (UnityEngine.Renderer)`), so following the same chain is the verified path.
        // `is_live_object` above only proves the managed wrapper's klass is in a
        // writable region; it does NOT prove the native side is still alive. A
        // wrapper whose m_CachedPtr is 0 (destroyed renderer mid scope teardown)
        // passes is_live_object and then faults inside Component.get_gameObject.
        if (!unity::is_unity_object_alive(lens_renderer_obj, "optics/lens_renderer"))
        {
            why = "lens renderer not alive";
            return false;
        }

        Il2CppObject* lens_go_managed = unity::component_get_game_object(lens_renderer_obj);
        if (!lens_go_managed)
        {
            why = "no lens GameObject (managed)";
            return false;
        }
        if (!unity::is_unity_object_alive(lens_go_managed, "optics/lens_gameobject"))
        {
            why = "lens GameObject not alive";
            return false;
        }

        Il2CppObject* transform_managed = unity::gameobject_get_transform(lens_go_managed);
        if (!transform_managed)
        {
            why = "no Transform (managed get_transform)";
            return false;
        }
        const uintptr_t transform_native = native_of(transform_managed);
        if (!transform_native)
        {
            why = "Transform native null";
            return false;
        }

        // Material through Renderer.get_sharedMaterial() (never `.material`, which
        // instantiates a copy we do not own).
        Il2CppObject* material_managed = nullptr;
        {
            Il2CppObjectInstance lens_inst(lens_renderer_obj);
            const auto get_shared_material =
                lens_inst.get_method<Il2CppObject* (*)(Il2CppObject*)>("get_sharedMaterial", 0, false);
            material_managed = get_shared_material ? get_shared_material(lens_renderer_obj) : nullptr;
        }
        if (!material_managed || !unity::is_unity_object_alive(material_managed, "optics/material"))
        {
            why = "no shared material (managed)";
            return false;
        }
        const uintptr_t material_native = native_of(material_managed);

        // Shader must be CW FX/OpticSight (docs/optic_idea.md section 3). Resolved
        // through the managed API (Renderer.get_sharedMaterial -> Material.get_shader ->
        // Shader.get_name), so the native shader-instance table is not walked.
        const std::string managed_shader = shader_name_via_managed(lens_renderer_obj);
        if (managed_shader != kOpticSightShaderName)
        {
            why = "shader is not CW FX/OpticSight (managed='" + managed_shader + "')";
            return false;
        }
        r.shader_name_source = 1; // managed

        // Live material vectors must exist (Material.GetVector), validated once here;
        // their CONTENTS are re-read per frame in acquire_packet.
        v4 _scales, _shifts, _shift_dir;
        if (!read_material_vectors_managed(material_managed, _scales, _shifts, _shift_dir))
        {
            why = "material vectors missing (managed GetVector)";
            return false;
        }

        // MESH (GPU-memory) PATH PERMANENTLY RETIRED (2026-12-01). The scoped affine
        // map was derived from the lens mesh (read_mesh_managed -> build_affine_map);
        // that decode read Mesh.get_vertices/get_uv/get_triangles and is removed, so
        // this route carries no affine map and acquire_packet fails closed. The optic
        // zoom is the CPU-side radial fit (transform / FOV nodes / material vectors /
        // renderer bounds) -- the mesh is never read.

        if (!resolve_fov_nodes(local_player, r))
        {
            why = "fov nodes missing";
            return false;
        }

        // Renderer world bounds via Renderer.get_bounds() (managed), re-read per frame
        // in acquire_packet; the route copy is the accepted baseline.
        if (!renderer_bounds_managed(lens_renderer_obj, r.lens_bounds_center, r.lens_bounds_extents))
        {
            why = "no bounds (managed)";
            return false;
        }

        r.lens_native = lens_native;
        r.lens_transform_native = transform_native;
        r.optic_sight_managed = sight_managed;
        r.material_native = material_native;
        r.lens_renderer_managed = lens_renderer_obj;
        r.lens_transform_managed = transform_managed;
        r.material_managed = material_managed;
        r.cached_ptr_offset = cached_ptr_offset(nullptr);
        r.valid = true;
        r.reason = "ok";

        // Accepted-route provenance. Fires once per accepted route (the caller caches
        // on r.valid), so this is an on-change diagnostic, not a per-frame log.
        //
        // Rationale: every input below was obtained by a name-based managed lookup or a
        // hand-derived spec constant, so a single accepted line re-derives the whole
        // route on a future build without re-instrumenting. Native pointers are printed
        // as offsets from their module base so they stay comparable across runs and ASLR.
        {
            const uintptr_t ub = unity_player_base();
            const auto off = [ub](uintptr_t p) -> const char* {
                static ThreadLocalBox<std::array<std::array<char, 32>, 4>> buf;
                static ThreadLocalBox<int> slot;
                char* b = buf[slot = (slot + 1) & 3].data();
                if (p > ub)
                    std::snprintf(b, 32, "U+0x%X", static_cast<unsigned>(p - ub));
                else
                    std::snprintf(b, 32, "0x%llX", static_cast<unsigned long long>(p));
                return b;
            };
            logger::info(std::format(
                "optic-route: m_CachedPtr=+0x{:X} (spec 0x10)\n"
                "optic-route:   lens={} transform={} material={} sight=0x{:X}\n"
                "optic-route:   bounds c=({:.5f},{:.5f},{:.5f}) e=({:.5f},{:.5f},{:.5f})\n"
                "optic-route:   fov transforms=0x{:X}/0x{:X}/0x{:X} material-vectors=managed\n"
                "optic-route:   shader='{}' name_via=managed",
                static_cast<unsigned>(r.cached_ptr_offset),
                off(r.lens_native), off(r.lens_transform_native), off(r.material_native),
                static_cast<unsigned>(r.optic_sight_managed),
                r.lens_bounds_center[0], r.lens_bounds_center[1], r.lens_bounds_center[2],
                r.lens_bounds_extents[0], r.lens_bounds_extents[1], r.lens_bounds_extents[2],
                static_cast<unsigned>(r.fov_nodes[0]), static_cast<unsigned>(r.fov_nodes[1]),
                static_cast<unsigned>(r.fov_nodes[2]),
                kOpticSightShaderName));
        }
        return true;
    }

    // The CameraManager singleton object ITSELF (the `_instance` value), for
    // diagnostics that need to watch the object's own memory rather than a camera
    // derived from it. The object's `klass` field is at offset 0, so this pointer
    // is also the address of the klass slot. Resolved the same way as
    // optic_camera_from_manager(); kept separate so the existing function and the
    // test that pins its body (tools/tests/test_unity6_profile.py) are untouched.
    inline Il2CppObject* camera_manager_instance() {
        Il2CppImage* img = il2utils::resolve_image("Assembly-CSharp.dll");
        if (!img) return nullptr;
        const Il2CppClass* cm_class = il2utils::resolve_class(img, "EFT.CameraControl", "CameraManager");
        if (!cm_class) return nullptr;
        uintptr_t cm_managed = 0;
        // Read the static _instance DIRECTLY (first static slot, offset 0) instead of
        // il2cpp_runtime_class_init + il2cpp_field_static_get_value: those run
        // Class::Init / SetupFields, which re-triggers the lazy singleton and is what
        // frees the raid-scoped _instance on Unity 6 (klass -> -1). The game already
        // initialises this class; here we only observe the static slot, never initialise.
        const void* cm_static_fields = il2cpp::il2cpp_class_static_fields(cm_class);
        {
            // Diagnostic: prove (or clear) this gate. Log only on state change.
            static uintptr_t s_last = 0xDEADBEEF;
            const uintptr_t now = reinterpret_cast<uintptr_t>(cm_static_fields);
            if (now != s_last) {
                s_last = now;
                logger::debug("cm-instance: initialized={} static_fields=0x{:X}",
                    il2cpp::il2cpp_class_initialized_observe(cm_class), now);
            }
        }
        if (!cm_static_fields) return nullptr;
        std::memcpy(&cm_managed, cm_static_fields, sizeof(void*));
        return reinterpret_cast<Il2CppObject*>(cm_managed);
    }

    // The address of the CameraManager static _instance slot (static_fields + 0).
    // A static field is a GC root, so the singleton cannot be collected while this
    // slot still holds it -- watching this slot for a write is how we catch the
    // clear/replace that must precede any premature collection.
    inline uintptr_t camera_manager_instance_slot() {
        Il2CppImage* img = il2utils::resolve_image("Assembly-CSharp.dll");
        if (!img) return 0;
        const Il2CppClass* cm_class = il2utils::resolve_class(img, "EFT.CameraControl", "CameraManager");
        if (!cm_class) return 0;
        const void* cm_static_fields = il2cpp::il2cpp_class_static_fields(cm_class);
        return reinterpret_cast<uintptr_t>(cm_static_fields);
    }

    // Managed optic Camera straight from the CameraManager singleton — immune to
    // Unity object naming differences across scopes/builds.
    inline Il2CppObject* optic_camera_from_manager() {
        Il2CppImage* img = il2utils::resolve_image("Assembly-CSharp.dll");
        if (!img) return nullptr;
        const Il2CppClass* cm_class = il2utils::resolve_class(img, "EFT.CameraControl", "CameraManager");
        if (!cm_class) return nullptr;
        uintptr_t cm_managed = 0;
        // Read _instance directly (see camera_manager_instance): the Class::Init /
        // SetupFields machinery in il2cpp_runtime_class_init / il2cpp_field_static_get_value
        // re-triggers the lazy singleton and frees the raid-scoped _instance on Unity 6.
        const void* cm_static_fields = il2cpp::il2cpp_class_static_fields(cm_class);
        {
            // Diagnostic: prove (or clear) this gate. Log only on state change.
            static uintptr_t s_last = 0xDEADBEEF;
            const uintptr_t now = reinterpret_cast<uintptr_t>(cm_static_fields);
            if (now != s_last) {
                s_last = now;
                logger::debug("optic-from-manager: initialized={} static_fields=0x{:X}",
                    il2cpp::il2cpp_class_initialized_observe(cm_class), now);
            }
        }
        if (!cm_static_fields) return nullptr;
        std::memcpy(&cm_managed, cm_static_fields, sizeof(void*));
        if (!cm_managed) return nullptr;
        // The CameraManager _instance is raid-scoped; on Unity 6 it can be freed and
        // its static field left holding a dead pointer. Re-acquire next frame rather
        // than walking fields off it.
        if (!eft_api::is_live_object(reinterpret_cast<Il2CppObject*>(cm_managed))) {
            static bool logged = false;
            if (!logged) {
                logged = true;
                logger::info("liveness: optics_lens_pipeline optic_camera_from_manager "
                             "reacquiring CameraManager (instance not live)");
            }
            return nullptr;
        }
        const uintptr_t optic_mgr = read_managed_ref_field(
            reinterpret_cast<Il2CppObject*>(cm_managed), "_opticCameraManager");
        if (!optic_mgr) return nullptr;
        if (!eft_api::is_live_object(reinterpret_cast<Il2CppObject*>(optic_mgr))) {
            static bool logged = false;
            if (!logged) {
                logged = true;
                logger::info("liveness: optics_lens_pipeline optic_camera_from_manager "
                             "reacquiring optic manager (instance not live)");
            }
            return nullptr;
        }
        const uintptr_t cam = read_managed_ref_field(
            reinterpret_cast<Il2CppObject*>(optic_mgr), "Camera");
        return reinterpret_cast<Il2CppObject*>(cam);
    }

    // -------------------------------------------------------- per-frame sample
    struct packet
    {
        bool valid = false;
        mat4 combined{};      // optic NDC -> main screen mapping (rows 0,1,3)
        mat4 optic_vp{};      // paired optic view-projection (point entry)
        v2 image_quad[4]{};   // main-screen NDC corners of the optic image
        std::vector<v2> mask; // visible region polygon in main-screen NDC

        // Descriptive scoped-mapping values, recomputed every frame because the material
        // vectors they depend on are live and animated.
        //
        // CORRECTION (2026-09-26): these were previously published as
        // `centre_error_ndc` / `corner_error_ndc` and treated as a pass/fail self-check
        // derived from docs/optic_idea.md line 578 ("optic NDC (0,0) must land at the
        // shader-adjusted mesh-UV center, and the four NDC corners must agree with
        // imageQuad"). That was wrong, and the large values it reported were
        // meaningless.
        //
        // The spec's own construction (lines 510-529) is:
        //     combined.row(r) = (HU[r]*opticVP.row(0) + HV[r]*opticVP.row(1)
        //                        + HC[r]*opticVP.row(3)) / HC.w
        //     imageQuad[i]    = (HC + HU*cx + HV*cy).xy / corner.w
        //                        with corner.w = HC.w + HU.w*cx + HV.w*cy
        // `combined` divides by the CONSTANT HC.w; `imageQuad` divides by the
        // PER-CORNER corner.w. So combined*(+/-1,+/-1,0,1) is not an identity for
        // imageQuad[i] even when the implementation is a faithful port -- and a large
        // "corner error" is the expected consequence of the spec's formulas, not
        // evidence of a broken mapping. Reporting it as a verdict sent this whole
        // investigation down a false path.
        //
        // What is kept is descriptive only: where optic NDC (0,0) actually lands, and
        // the extent of the projected lens image. Those are unambiguous and useful for
        // eyeballing whether the scope picture is plausibly sized and centred.
        v2 centre_landing{}; // combined * (0,0,0,1), normalised
        v2 quad_lo{};        // image_quad bounding box, NDC
        v2 quad_hi{};

        // Live material vectors, captured per accepted packet. The route-acceptance log
        // prints their ADDRESSES but never their values, yet the whole section 7
        // placement is driven by them -- and since the affine map's centre is exactly
        // (0,0,0) on this build, the on-screen position of the scope picture is decided
        // entirely by `shift_dir * shifts.x`. Without the values there is no way to tell
        // a correct offset from a wrong one.
        v4 scales{}, shifts{}, shift_dir{};
        v4 lens_basis_hc{}; // HC, the projected mesh-UV centre
        v4 lens_basis_hu{}, lens_basis_hv{};
        // Section 7 conditioning. `combined` divides by row 3, whose value is
        // (HU.w*vp.m3 + HV.w*vp7 + HC.w*vp.m15) / HC.w, while the numerator is the
        // analogous row 0. When the two are nearly equal the ratio is catastrophically
        // cancelling, and because the camera matrices are live the result swings wildly
        // frame to frame. Observed 2026-09-26: the scope picture's landing point ranged
        // over +/-32000 px between samples with CONSTANT material vectors, which is this.
        float w_gate_margin = 0.f; // HC.w - |HU.w| - |HV.w|; the spec's own gate
        float combined_w = 0.f;    // combined.at(3,3) -- the divisor

        // Elements of the two view-projection matrices that decide section 7.
        //
        // Working hypothesis for the observed sign flip (combined.w = +45 vs -3.465):
        // since HC[3] == HC.w, the third term of the spec's row-3 formula collapses to
        // exactly vp.at(3,3), while vp.at(0,3) and vp.at(1,3) are ~0 for a perspective
        // projection and HU.w/HV.w are ~1e-5. So
        //     combined.at(3,3) ~= optic_vp.at(3,3)
        // and for VP = P*V, row 3 of VP is -row 2 of V, so at(3,3) is (minus) the
        // camera's view-space Z translation -- i.e. its distance from the WORLD ORIGIN,
        // which passes through zero as the player moves. That would make the divisor
        // scene-origin dependent, which is a hole in the spec rather than in the port.
        //
        // These five numbers confirm or kill that in one run. m11 is included as a
        // sanity check: for a real projection matrix it is -1 (GL-style) or +1/far
        // (reversed-Z), so a value that is neither means the read at +0xE8 is not a
        // projection matrix at all and everything downstream is suspect.
        float optic_vp_m15 = 0.f; // at(3,3) -- dominant term of the row-3 divisor
        float optic_vp_m03 = 0.f; // at(0,3)
        float optic_vp_m13 = 0.f; // at(1,3)
        float optic_vp_m11 = 0.f; // at(1,1) -- projection signature
        float main_vp_m15 = 0.f;

        // Section 7's PRIMARY mapping chain, carried in the packet so projection does
        // not need the route.
        //
        // The spec offers TWO constructions and they are NOT equivalent:
        //   primary  (lines 492-493):  meshUV = opticNDC * 0.05 + 0.5
        //                               local  = localFromUV(meshUV)
        //   shortcut (lines 516-523):  combined.row(r) = (...)/HC.w
        //
        // `localFromUV(u,v) = center + Uaxis*(u-0.5) + Vaxis*(v-0.5)`, so the primary
        // chain for an arbitrary optic NDC `n` is a lens-local point
        //     A + B*n.x + C*n.y,   A = center*sx + shift*shifts,  B = Uaxis*sx*0.05,
        //                                C = Vaxis*sx*0.05
        // projected through `lens_view` with w = 1. At the four corners that is exactly
        // `HC +/- HU +/- HV`, i.e. `imageQuad` -- which is precisely the agreement the
        // spec's own line-578 test demands ("the four NDC corners must agree with
        // imageQuad") and precisely what the `combined` shortcut does NOT deliver.
        //
        // MEASURED (2026-09-27): with `combined`, the scope picture landed at ndc x
        // -1.55 to -1.97 (px -528 to -929) while `image_quad` stayed centred on the
        // origin. So the shortcut projected ESP to off-screen coordinates, which is the
        // reported "1x hides everything". The shortcut's row-3 divisor is also
        // scene-origin dependent (it collapses to optic_vp.m15, the camera's distance
        // from the world origin), which is why it drifts and flips sign.
        v3 map_center{}, map_u{}, map_v{};
        mat4 lens_view{}; // main_vp * lens_m

        // Residual of the line-578 corner test under the PRIMARY chain. Should be ~0
        // (float rounding only); a large value means the chain does not reproduce
        // imageQuad and projection would again disagree with the fitted mask.
        float corner_agreement_ndc = 0.f;
    };


    inline bool read_camera_matrices(uintptr_t native_cam, mat4& view, mat4& vp) {
        auto read_mat = [](uintptr_t a, mat4& m) {
            if (!range_readable(a, 64)) return false;
            std::memcpy(m.m, reinterpret_cast<const void*>(a), 64);
            return true;
        };
        mat4 active{};
        mat4 nonjittered{};
        uint8_t flag = 0;
        if (!read_mat(native_cam + 0xA8, view)) return false;
        if (!read_mat(native_cam + 0xE8, active)) return false;
        if (!read_u8(native_cam + 0x57C, flag)) return false;
        if (flag)
        {
            if (!read_mat(native_cam + 0x780, nonjittered)) return false;
            vp = mat_mul(nonjittered, view);
        }
        else
        {
            vp = mat_mul(active, view);
        }
        for (float f : vp.m)
            if (!std::isfinite(f)) return false;
        // Non-degenerate check. isfinite alone accepts an ALL-ZERO matrix, which was
        // observed on 2026-09-26: every element read back 0.0, the finite check passed,
        // and an all-zero packet propagated until the section 7 guard caught it.
        //
        // CORRECTION, same day: the first version of this tested `vp.at(1,1)`, reasoning
        // about the PROJECTION's m11 = 1/tan(fovY/2) (measured +4.164, fovY ~ 27 deg).
        // That was wrong — `vp` here is projection * VIEW, and (PV).at(1,1) is
        // P11 * V11, i.e. the fov coefficient times cos(pitch). It is legitimately ZERO
        // whenever the camera looks straight up or down, so the check rejected valid
        // packets at extreme pitch. The test now applies to the projection matrix itself,
        // where m11 is the fov coefficient and cannot be zero for any usable FOV.
        const mat4& proj = flag ? nonjittered : active;
        if (std::fabs(proj.at(1, 1)) < 1e-6f) return false;
        return true;
    }

    inline bool camera_transform_pose(uintptr_t native_cam, v3& pos, float quat[4]) {
        uintptr_t go = 0;
        if (!read_ptr(native_cam + 0x58, go) || !go) return false;
        uintptr_t tr = 0;
        if (!find_component_named(go, "Transform", 0x19CEBC0, tr, 256)) return false;
        uintptr_t hierarchy = 0;
        uint32_t index = 0;
        if (!read_ptr(tr + 0x70, hierarchy) || !hierarchy) return false;
        if (!read_u32(tr + 0x78, index) || index >= 65536) return false;
        uintptr_t parents = 0, nodes = 0;
        if (!read_ptr(hierarchy + 0x40, parents) || !read_ptr(hierarchy + 0x68, nodes)) return false;

        pos = {0, 0, 0};
        float q[4] = {0, 0, 0, 1};
        uint32_t chain_index = index;
        int guard = 0;
        while (chain_index != 0xFFFFFFFFu && guard++ < 64)
        {
            if (chain_index >= 65536) return false;
            const uintptr_t node = nodes + static_cast<uintptr_t>(chain_index) * 48;
            v3 p;
            v4 qq;
            v3 s;
            if (!read_v3(node, p) || !read_v4(node + 16, qq) || !read_v3(node + 32, s))
                return false;
            if (!all_finite3(p) || !all_finite4(qq) || !all_finite3(s)) return false;
            const float lensq = qq.x * qq.x + qq.y * qq.y + qq.z * qq.z + qq.w * qq.w;
            if (lensq < 0.5f || lensq > 1.5f) return false;
            // compose: parentRotation * childRotation; accumulate position via child TRS
            const mat4 child = trs(p, qq, s);
            const v4 acc = mat_mul_v(child, v4{pos.x, pos.y, pos.z, 1.f});
            pos = {acc.x, acc.y, acc.z};
            // quaternion compose (qa * qb)
            const float ax = qq.x, ay = qq.y, az = qq.z, aw = qq.w;
            const float bx = q[0], by = q[1], bz = q[2], bw = q[3];
            q[0] = aw * bx + ax * bw + ay * bz - az * by;
            q[1] = aw * by - ax * bz + ay * bw + az * bx;
            q[2] = aw * bz + ax * by - ay * bx + az * bw;
            q[3] = aw * bw - ax * bx - ay * by - az * bz;
            if (!read_u32(parents + static_cast<uintptr_t>(chain_index) * 4, chain_index))
                return false;
        }
        std::memcpy(quat, q, sizeof(float) * 4);
        return true;
    }

    // Out-params report the worst axis disagreement in DEGREES and the origin error, so
    // a rejection can say HOW FAR off it was rather than only that it exceeded the
    // bound. 0.05 degrees is the spec's gate and is extremely tight for a live,
    // animated game camera — this is the stage that failed first on 2026-09-26.
    //
    // Declared ahead of the gate so the gate and its diagnostic can share one source
    // of truth for the tolerances; a mismatch between the number enforced and the
    // number printed would make the log actively misleading.
    inline constexpr float kPoseAxisTolDeg = 0.05f;
    inline constexpr float kPoseOriginTol = 0.001f;

    // Why the pose gate rejected, for the caller's diagnostic line.
    //
    // 2026-09-28 CORRECTION. This comment previously read: "an axis disagreement is a
    // read-timing skew ... an origin error is a genuinely wrong Transform and wants a
    // different field." That attribution is wrong for the data we actually have, and it
    // was steering the diagnosis.
    //
    // Observed on every run: main_deg = 0.0000 (EXACTLY zero) with main_org = 0.05674 m.
    // Zero rotation disagreement with 5.7 cm of position disagreement is the signature
    // of TRANSLATION-ONLY skew: the player is moving without turning, so the two reads
    // of the same camera straddle some real travel. A genuinely wrong Transform would
    // displace the node in all three axes and would not leave the rotation bit-exact.
    //
    // 5.7 cm at Tarkov sprint speed (~5.5-6.5 m/s) is ~9-10 ms, which is about one frame
    // at 100 Hz. So the likeliest cause is read ORDER/TIMING between the view matrix
    // (+0xA8) and the Transform node walk, not a wrong field.
    //
    // What would settle it, and is not yet measured: the tick delta between those two
    // reads, correlated against main_org. If org ~= speed * skew the hypothesis holds.
    // Until that is logged, treat the cause as unconfirmed and do not go looking for a
    // different field to read.
    //
    // 2026-09-29, SECOND CORRECTION -- the translation-skew reading above does not cover
    // the whole log, and pretending otherwise would be worse than the original error.
    // That same day produced a THIRD magnitude:
    //
    //     main(deg=0.0000 org=59.47223) optic(deg=0.0000 org=0.00000)
    //     main(deg=0.0000 org=0.00000)  optic(deg=0.0000 org=59.34403)
    //
    // 59.4 m is not travel -- at 6 m/s it would be ten seconds of sprint. And note the
    // structure: one camera reads PERFECTLY while the other is 59 m out, and it
    // ALTERNATES which one is bad. A read-timing skew displaces both readings of a
    // shared view matrix together; it cannot make exactly one camera wrong. So the
    // origin error is at least two distinct failures, and only the 5.7 cm one is
    // characterised.
    //
    // The decisive fact, and the reason this is instrumentation rather than another
    // hypothesis: `pos` and `quat` are read from the SAME Transform, in the same call.
    // The rotation agreeing bit-exactly therefore PROVES that read was self-consistent,
    // which means the disagreement lives in the view matrix's own translation column.
    // Two candidates remain and they are not distinguished by the magnitude:
    //   (a) the view matrix's translation is stale or belongs to another camera
    //   (b) the position is fine and the view matrix is from a different camera entirely
    // Logging both sides settles it: if `pos` is near the player and `view.m[12..14]` is
    // 59 m away, it is (a). If `pos` itself is 59 m out, the Transform read is the liar.
    struct pose_axis_detail
    {
        v3 world_pos{};   // pos as read from the Transform
        v3 view_origin{}; // view.m[12..14], the camera origin the view matrix implies
        v3 local{};       // view * (world_pos, 1) .xyz -- the error, per axis
    };
    struct pose_reject_detail
    {
        float main_deg = 0.f, main_org = 0.f;
        float optic_deg = 0.f, optic_org = 0.f;
        bool valid = false;
        // Per-axis, for whichever camera failed, so the log can say WHICH axis is 59 m
        // out instead of leaving it to be inferred from a magnitude.
        pose_axis_detail main_axis{}, optic_axis{};
        // The camera POSITIONS the check used, 2026-09-30.
        //
        // Without these, the failing-camera position had to be reconstructed
        // arithmetically from the error magnitude. On 2026-09-30 that reconstruction
        // showed |view translation| = 46.31768 against a reported org of 46.31783 --
        // i.e. the error was exactly the magnitude of the view matrix's own
        // translation column, which for err = R_view.pos + view_org with orthonormal R
        // happens ONLY when pos == (0,0,0). So the diagnosis was "the Transform walk
        // returned a zero position", and the matrix was innocent.
        //
        // That is arithmetic on a printed magnitude, i.e. an inference, and it also
        // OVERTURNED the previous theory (an identity worldToCameraMatrix on the main
        // camera), because the same run showed zero=0/0/0 -- a non-zero translation.
        // Printing pos directly settles it on the next occurrence instead of
        // reconstructing it.
        float main_pos[3]{};
        float optic_pos[3]{};
        // Same for the view translation each camera was read with, so the "is |org| just
        // |view_org| again" question is answerable from the log rather than re-derived.
        float main_vorg[3]{};
        float optic_vorg[3]{};
    };
    inline pose_reject_detail g_pose_reject{};

    // The single re-read that follows a pose-consistency failure.
    //
    // docs/optic_idea.md line 474 asks for a 6 ms retry bound. I previously declined that, on
    // the grounds that GetTickCount64 updates only every ~15.6 ms here so the bound could
    // not be honoured. That was aimed at the wrong mechanism: the bound exists to stop an
    // unbounded spin, and a SINGLE retry cannot spin. So the bound is kept as a REPORTED
    // quantity rather than a control one -- the retry's elapsed time is measured and the
    // worst value printed, which settles empirically whether one retry fits inside 6 ms
    // instead of arguing about timer granularity.
    //
    // Why a retry is the right shape for THIS failure, established by measurement on
    // 2026-09-29: the view matrix's translation column reads as exactly (0,0,0) on the
    // failing frames while its rotation is bit-exact, and the reported origin error is then
    // exactly |camera position| (31.91912 and 16.65188, matching to five decimals). That
    // is a torn read of a matrix the game is midway through writing -- not a wrong field
    // and not a wrong camera. A later read of the same bytes sees the finished matrix.
    struct pose_retry_note
    {
        unsigned long long attempts = 0;
        unsigned long long recovered = 0;  // retry produced a consistent packet
        double last_us = 0.0;
        double max_us = 0.0;
    };
    inline pose_retry_note g_pose_retry{};

    // The spec's own bound, reported but not enforced. See above.
    inline constexpr double kPoseRetryBoundUs = 6000.0;

    // -----------------------------------------------------------------------
    // Which matrix are we actually holding?
    //
    // 2026-09-29, after the retry failed to explain the observed data. The measured
    // fact: on failing frames the view matrix's translation column reads exactly
    // (0,0,0) while its rotation is bit-exact, and the reported origin error is then
    // exactly |camera position| (matched to five decimals on three separate days). The
    // zero state PERSISTS for ~25 s while the player stands still, so it is not a torn
    // read -- the bytes really are zero.
    //
    // A projection matrix has m[12..14] exactly zero, always. And the camera struct's
    // +0xE8 slot is a projection matrix -- read_camera_matrices multiplies it by the view
    // to form `vp`. So "the view's translation is zero" and "we are holding a projection
    // where the view should be" are the SAME observation, and I had been explaining away
    // the second in terms of the first.
    //
    // The two are distinguishable in one read, with no assumption: the view matrix's
    // upper 3x3 is a rotation and therefore has unit row length, while a projection's
    // rows carry 1/fov and the aspect term and are NOT unit length. `r0` below is the
    // length of row 0. r0 == 1 => a view matrix. r0 != 1 => whatever this is, it is not.
    //
    // This is the measurement I should have made before writing a retry for it.
    struct camera_matrix_probe
    {
        bool ok = false;
        uint8_t flag = 0;          // +0x57C, selects the non-jittered projection
        float view_t[3]{};         // +0xA8 translation column
        float view_r0 = 0.f;       // +0xA8 row-0 length
        float act_t[3]{};          // +0xE8
        float act_r0 = 0.f;
        float nj_t[3]{};           // +0x780
        float nj_r0 = 0.f;
    };
    inline camera_matrix_probe probe_camera_matrices(uintptr_t native_cam) {
        camera_matrix_probe p{};
        auto grab = [](uintptr_t base, float (&t)[3], float& r0) {
            float row[16] = {};
            if (!range_readable(base, 64)) return false;
            std::memcpy(row, reinterpret_cast<const void*>(base), 64);
            t[0] = row[12]; t[1] = row[13]; t[2] = row[14];
            r0 = std::sqrt(row[0] * row[0] + row[1] * row[1] + row[2] * row[2]);
            return true;
        };
        if (!read_u8(native_cam + 0x57C, p.flag)) return p;
        if (!grab(native_cam + 0xA8, p.view_t, p.view_r0)) return p;
        if (!grab(native_cam + 0xE8, p.act_t, p.act_r0)) return p;
        // +0x780 is only meaningful when the flag selects it, and reading it when the
        // flag is clear would report whatever unrelated field sits at that offset.
        if (p.flag && !grab(native_cam + 0x780, p.nj_t, p.nj_r0)) return p;
        p.ok = true;
        return p;
    }
    // A short signature so the line is emitted once per distinct observation rather than
    // on every rejected frame. Quantised: these are "is it 1.0 or not" questions, not
    // "what is the exact FOV" questions.
    inline std::string camera_matrix_signature(const camera_matrix_probe& p) {
        if (!p.ok) return "unreadable";
        const auto q = [](float v) { return static_cast<int>(v * 100.0f + 0.5f); };
        return std::format("flag={} r0={}/{}/{} zero={}/{}/{}",
            static_cast<int>(p.flag), q(p.view_r0), q(p.act_r0), q(p.nj_r0),
            (p.view_t[0] == 0.f && p.view_t[1] == 0.f && p.view_t[2] == 0.f) ? 1 : 0,
            (p.act_t[0] == 0.f && p.act_t[1] == 0.f && p.act_t[2] == 0.f) ? 1 : 0,
            (p.nj_t[0] == 0.f && p.nj_t[1] == 0.f && p.nj_t[2] == 0.f) ? 1 : 0);
    }

    // Why the section-6 root-position outlier filter did or did not engage.
    //
    // This exists because the filter is EXPECTED TO BE A NO-OP on this build: the
    // consistency gate rejects the packet first (org ~0.057 m against a 0.001 m
    // tolerance), and the spec forbids a root filter from repairing an inconsistent
    // packet. A filter that silently never runs is indistinguishable from one that was
    // never wired up, so its outcome is recorded and reported rather than inferred from
    // the absence of symptoms.
    struct root_filter_note
    {
        bool applied = false;
        // The magnitude the filter CONSIDERED, in mm, or -1 when no candidate was
        // computed at all (no hands-self sample, or the sample was untrusted).
        //
        // This was previously a single `applied_mm` field, assigned only on the accept
        // path. On the refusal path it therefore kept its initialiser and the log read
        //     applied=0 corr=0.00mm ... -- correction over 20 mm budget (not suppressed)
        // i.e. a candidate that was refused for exceeding 20 mm was reported as 0.00 mm,
        // which reads as "no correction was needed". The number and the sentence were
        // describing different quantities, and the number was the one that contradicted
        // the finding. Same defect class as the `why_not` lie fixed at 20:40 -- a
        // diagnostic that is routinely false is worse than no diagnostic.
        //
        // `applied_mm` is retained as the value actually written into the matrix, which
        // is 0 exactly when `applied` is false, and is therefore never a useful thing to
        // print on its own.
        float cand_mm = -1.f;
        float applied_mm = 0.f;
        const char* why_not = "not evaluated";
        bool packet_consistent = false;
        bool have_hands_self = false;
    };
    inline root_filter_note g_root_filter_note{};

    // ---- root-corrector frame ring (ACTIVE INVESTIGATION) -------------------
    //
    // DECLARED HERE, NOT AT ITS FIRST USE. `root_frame_summary()` below reads
    // `g_root_ring*`, and the ring was originally declared ~780 lines further
    // down, inside the corrector. That does not compile: `root_frame_summary` is
    // an ordinary namespace-scope function, not a template, so name lookup in its
    // body happens at the point of definition rather than at instantiation.
    // Reading a namespace-scope variable declared later in the same namespace is
    // C2065 "undeclared identifier" -- 24 errors, and `Prod|x64` does not build.
    //
    // Two mistakes are visible here and both are worth naming, because either one
    // alone would have looked like the other's:
    //
    //   1. The lambda `record_root_frame` below is declared with an EMPTY capture
    //      list, `[](const v3* local, ...)`. That is correct for a namespace-scope
    //      variable -- no capture is needed -- but only once the variable is
    //      visible at the lambda's own definition point. Reported as C2326
    //      ("a function cannot access g_root_ring") and C2888 ("a symbol cannot be
    //      defined in namespace lens"), neither of which names declaration order
    //      as the cause. Adding a capture list does not fix it and is the wrong
    //      fix; MSVC reports these on the lambda's operator(), which is what makes
    //      the capture theory so plausible.
    //
    //   2. `record_root_frame` is a `static`-storage local lambda holding the ring
    //      index, and the errors point at both the lambda AND at
    //      `root_corrector_disabled`. The getenv there is a second, unrelated
    //      defect: C4996, and `pch.h` does not define `_CRT_SECURE_NO_WARNINGS`.
    //      Left alone deliberately -- it is a warning on a diagnostic kill switch,
    //      not a build break, and this project holds itself to 0 warnings, so it is
    //      noted here rather than silently fixed by whoever is already in this
    //      file.
    //
    // WHY A RING AND NOT PER-FRAME LINES. ~60 lines/s is the mistake
    // tracy_bridge.h documents. This costs four stores per frame and prints a
    // summary on the cadence the dump already uses.
    // ---------------------------------------------------------------------
    struct root_frame_sample {
        float local_x, local_y, local_z; // camera-local mm
        float corr_mm;                   // magnitude actually written, mm
        unsigned long long dt;           // ms since the prior sample
        unsigned char applied;
        unsigned char had_local;         // 0 when `local` could not be formed
        // ---- WHY A FRAME IS SUSPICIOUS (2026-10-05, corrected 2026-10-06) ---
        // The A/B run answered the first question: with the corrector switched OFF
        // for 95 consecutive windows the shake persisted, so the corrector is not
        // the cause.
        //
        // It also produced `move` readings that looked damning -- 56,557 mm while
        // OFF, 1,087 mm while ON -- and I wrote here that the READING must be bad
        // because a node the spec calls "rigidly attached to the camera" cannot
        // move 56 m between two frames.
        //
        // THAT WAS WRONG, and it is the same shape as RETRACTION 8 in
        // tools/optics_status.md: a statistic quoted without the axis it was
        // computed over. There the median stood in for a tail; here the delta
        // stood alone without the interval it was taken over. Three of these
        // now, all mine, all the same omission.
        //
        // The fact, since it is the whole correction: the 56,557 mm reading sits
        // in a window whose longest gap is 45,360 ms. It is not a 56 m step, it is
        // the difference between the last sample before the optic stopped running
        // and the first one after. The path only runs while the scope is up, so
        // gaps are inherent to the sampling. See tools/optics_status.md sec 7 for
        // the re-derivation and tools/measure_move_vs_dt.py to recompute it.
        //
        // These four fields are what make that distinguishable NEXT time, instead
        // of by re-reading the summary and finding the same ambiguity in it:
        //   - dt on the worst frame, so the reader can see the interval the delta
        //     was taken over without reconstructing it;
        //   - node identity, so "the node was replaced" is separable from "the
        //     same node moved".
        // Captured on every frame, because the interesting one is gone by the time a
        // summary runs.
        //
        //   node_ptr     the managed object the position came from. Changing across
        //                frames means the node was re-resolved, destroyed or
        //                recreated -- the stale-read candidate.
        //   parent_depth hops walked to reach it. A jump means re-parenting.
        //   raw_len      length of the camera-local vector as read, BEFORE it is
        //                differenced. A node intact but 56 m out is a different
        //                failure from a corrupt read of a nearby one.
        //   finite       0 if any component was NaN/Inf, sampled rather than
        //                assumed, so a NaN is reported instead of silently
        //                poisoning the differencing.
        unsigned long long node_ptr;
        unsigned int parent_depth;
        float raw_len;
        unsigned char finite;
    };
    inline constexpr int kRootRing = 96;
    // What counts as a SUSPICIOUS single-frame move, in mm.
    //
    // The justification for this number changed on 2026-10-06, and the first
    // justification was wrong. It said "weapon sway peaked at 216 mm/frame, so
    // 1000 is above every physical reading seen". Measured across the 114 windows
    // of the 2026-10-05 capture, 6 of the 19 corrector=on windows exceeded
    // 216 mm, so that was false as stated.
    //
    // What the measurement actually supports: `move` is a delta between
    // consecutive samples and `dt` is the interval between those same samples,
    // and the two track hard. Restricted to the 94 windows with no gap longer
    // than 250 ms, the largest `move` in any of them is 245.6 mm (p50 of window
    // maxima 68.8 mm). All eight largest moves in the whole capture came from
    // windows containing a gap of at least 312 ms, the largest being 56,556.84 mm
    // in a window whose longest gap was 45,360 ms.
    //
    // So 1000 mm is chosen because it NEVER fires on a per-frame-valid window in
    // this capture (0 of 94) and fires on 3 of 114 windows overall, all of which
    // contain a gap. That is the behaviour wanted: report the frame, and print
    // its dt so the reader can see it is a hole in the sampling rather than
    // motion. The optic path only runs while the scope is up, so gaps are
    // inherent -- un-scoping for 45 s and scoping again is not a defect.
    //
    // NOT chosen as "above every physical reading": 245.6 mm of per-frame motion
    // is already more than a node the spec calls rigidly attached to the camera
    // ought to show, and that remains unexplained. Deliberately not the spec's
    // 20 mm either -- that budget is on the CORRECTION, and reusing it here flags
    // 58 of the 94 valid windows, i.e. everything.
    inline constexpr float kSuspiciousMoveMm = 1000.f;


    inline void mark_pose_reject(float main_deg, float main_org,
        float optic_deg, float optic_org) {
        g_pose_reject = {main_deg, main_org, optic_deg, optic_org, true};
    }

    // ---- section 7 region accounting -----------------------------------------
    //
    // docs/optic_idea.md line 574 asks for TWO passes: scoped projection inside the lens
    // mask, main-camera projection outside it, drawing DISJOINT geometry at the SAME
    // magnification. We run one pass through the optic camera for everything, so ESP
    // can be drawn over the scope housing where the game shows the mask.
    //
    // Whether the main-camera pass is needed is EMPIRICAL, and the architecture says
    // yes: ScopeMaskRenderer builds a FULL-SCREEN mask texture
    // (CreateMaskTexture(width, height) -> DrawOptic / DrawCollimators through a
    // CommandBuffer on `currentCamera`). A mask is only meaningful if the region
    // outside it shows something else -- if the whole screen were the optic picture
    // there would be nothing to mask. The periphery is therefore rendered, by the main
    // camera (OpticComponentUpdater exposes get_MainCamera() and does
    // CopyComponentFromOptic -- a component transfer, not a second render target).
    //
    // These counters measure how much ESP actually lands outside the fitted mask, and
    // how far outside, so the decision is made on data rather than on that argument.
    // inside==0 for a whole run means the main-camera pass has nothing to do.
    struct region_counters
    {
        unsigned long long inside = 0;  // point fell within the fitted mask
        unsigned long long outside = 0; // point fell outside it
        unsigned long long no_mask = 0; // packet valid but mask empty
        float max_outside_px = 0.f;     // worst distance outside, pixels
        float mask_cover_frac = 0.f;    // mask area / screen area, 0..1

        // ---- packet rejection duty cycle, per STAGE STRING --------------------
        //
        // 2026-10-01, second version. The first version classified the stage into an
        // enum, and the enum was built from the four strings that happened to appear in
        // one log. The pipeline has 22 distinct mark_stage strings, so 18 of them fell
        // into a catch-all `other` -- and `other` turned out to be 90% of all packet
        // rejections (1,129 of 1,254), so the one number that would explain a 28% packet
        // failure rate sat in a bucket labelled "everything else".
        //
        // That is the third time this session a classifier built from observed cases
        // rather than from the source of truth has hidden the answer -- after bare=716
        // and the two-caller fell_back. So this version removes the classification. The
        // stage is ALREADY a string where the failure happens, so it is counted as one.
        // No mapping to keep in sync with the code, and no bucket to hide in: a stage
        // that appears gets a row automatically, including one added next year.
        //
        // Cost is a strcmp across a short table, on the rejection path only. Rejections
        // run at order 1e3 per session against 1e5 acquires, so this is not a hot path.
        // Not thread-safe, consistent with the rest of this region state.
        struct reject_table
        {
            // 22 pipeline stages, plus the nine sub-stages the lens chain walk was split
            // into on 2026-10-02. 48 gives headroom for the next split rather than landing
            // on the overflow path and reporting it as a finding about something else.
            // Overflow is counted and REPORTED rather than dropped, because an overflow
            // would itself be the finding.
            static constexpr int kSlots = 48;
            static constexpr int kNameLen = 56;
            char name[kSlots][kNameLen] = {};
            unsigned long long count[kSlots] = {};
            int used = 0;
            unsigned long long overflow = 0;
            unsigned long long packets_built = 0;

            void record(const char* stage) {
                for (int i = 0; i < used; ++i) {
                    if (std::strcmp(name[i], stage) == 0) { ++count[i]; return; }
                }
                if (used < kSlots) {
                    std::snprintf(name[used], kNameLen, "%s", stage);
                    count[used] = 1;
                    ++used;
                } else {
                    ++overflow;
                }
            }
            unsigned long long total() const {
                unsigned long long t = 0;
                for (int i = 0; i < used; ++i) t += count[i];
                return t;
            }
            void reset() {
                for (int i = 0; i < used; ++i) { name[i][0] = '\0'; count[i] = 0; }
                used = 0;
                overflow = 0;
                packets_built = 0;
            }
        };
        reject_table rejects{};
    };
    // Declared up here rather than beside the mask helpers because acquire_packet
    // writes mask_cover_frac and it appears before those helpers in the file.
    inline region_counters g_region{};

    // -----------------------------------------------------------------------
    // Lens-image size tracker, and the gate that uses it.
    //
    // 2026-09-29. Measured on that run: FOUR times in 73 dumps (5.5%) the packet was
    // accepted with a lens image of 347-394 px where the median is 808 px, `cover`
    // collapsed from 26.8% to 0.8-1.7%, and the centre landing wandered to (1107,576),
    // (1091,589) and (843,539) instead of sitting at (960,540). Every one of the four
    // landed 4-38 ms after a completed route rebuild -- never during the invalid window
    // the route rebuild already guards.
    //
    // So: the route rebuild is announced and then the FIRST packet published after it
    // carries a half-composed lens matrix.
    //
    // Why the existing guards cannot see it, and why no amount of tightening them
    // would help: `centre_landing` and `corner_agreement_ndc` are BOTH derived from the
    // same HC/HU/HV quadruple that produces `image_quad`. A matrix that is uniformly
    // half-sized is perfectly self-consistent, so it passes a landing bound and passes
    // a corner-agreement bound simultaneously. This is the same common-mode blindness
    // that made the magenta reference ring useless as a check on 2026-09-28: comparing
    // a quantity against itself-derived quantities cannot detect a shared error.
    //
    // The gate therefore uses an INDEPENDENT invariant: the projected size of the lens
    // image is a physical property of the lens object, not of the mapping. Scoping
    // magnifies the picture's CONTENTS; it does not resize the lens. So across a
    // zoom sweep, a stance change, or a route rebuild of the SAME optic, the projected
    // image size should hold. Measured spread over a normal run is 808-861 px, i.e. 6%.
    // A drop to 0.49x of the baseline is not a zoom change.
    //
    // The baseline is deliberately NOT reset on route rebuild. All four rebuilds in the
    // measured run were the same mesh id (4292436884) -- the same lens, re-resolved. A
    // baseline that reset on rebuild would let the very first post-rebuild packet
    // define the expected size, which is precisely the collapsed packet. Carrying the
    // baseline across the rebuild is what makes this a check rather than a tautology.
    //
    // Escape hatch, because a gate that can only ever reject is a deadlock: if packets
    // keep failing this gate for longer than kRebaselineMs, the size IS the new normal
    // (a genuinely different optic) and the baseline is re-taken from it. That cannot
    // latch on a transient, because a transient does not last 500 ms.
    struct lens_image_size_gate
    {
        bool have = false;
        float ref_w = 0.f, ref_h = 0.f;   // baseline, NDC half-extent
        float seen_w = 0.f, seen_h = 0.f; // the value that just failed
        ULONGLONG reject_since = 0;       // 0 = not currently rejecting
        unsigned long long rejects = 0;
        unsigned long long rebaselines = 0;
        // Subset of `rejects` with a degenerate (zero/near-zero) bbox. Kept separate
        // because it is a categorically different fault -- no baseline, no re-baseline
        // -- and a run that only ever accumulates these has a broken UPSTREAM diagnostic
        // rather than a collapse, which is what happened at 19:55.
        unsigned long long degenerate = 0;
    };
    // Thread-local because two threads (main + render) evaluate the gate on
    // different frames. The mutex serializes the CALL but the STATE must not
    // mix timelines: a rebaseline must adopt the measurement from the SAME
    // frame that started the rejection streak, not whichever thread happens
    // to hold the mutex when the timer expires. 2026-10-06 capture proved
    // this: thread 17796 measured 0.3863x0.6862 (53 rejections, rebase=0),
    // thread 11220 measured 0.8521x1.5149 (55 rejections, rebase=1) -- the
    // rebaseline adopted the second thread's 2.2x larger measurement.
    inline ThreadLocalBox<lens_image_size_gate> g_lens_size;

    // Baseline is a NDC half-extent; accept anything inside this ratio of it. Derived
    // from the measured 6% normal spread, rounded well out so ordinary breathing has
    // headroom, while staying far inside the 0.49x collapse.
    inline constexpr float kLensSizeMinRatio = 0.70f;
    inline constexpr float kLensSizeMaxRatio = 1.45f;
    // How long a size disagreement may persist before it is declared the new normal.
    inline constexpr ULONGLONG kRebaselineMs = 500;

    // ---- LENS-SIZE GATE, PER FRAME (2026-10-06) ---------------------------
    // Same shape of instrument as the root ring above, and for the same reason: the
    // gate reports cumulative counters on a 600 ms cadence, and a cumulative counter
    // cannot answer a question about ALTERNATION.
    //
    // What is already known (tools/optics_status.md:844-847, from the 2026-10-05
    // capture): 56 rejections and ZERO re-baselines. The escape hatch at the
    // `kRebaselineMs` branch requires 500 ms of CONTINUOUS rejection, and the accept
    // path sets `reject_since = 0`, so interleaved accepts reset the timer before it
    // can expire. Three bursts of 14, 14 and 9 rejections arrived inside 603-604 ms
    // windows -- bursts that span the 500 ms threshold and still never re-baselined.
    //
    // What is NOT known, and is what these fields exist for: the per-frame decision.
    // Whether 14 rejections inside 603 ms means 14 rejects among ~36 frames (39% duty,
    // alternating, timer starved) or 14 out of 14 (the path is not running at 60 Hz)
    // changes the diagnosis completely, and 603 ms is a gap between two printed
    // lines -- it bounds WHERE the rejections fell, not how they were spaced.
    //
    // So: run lengths of consecutive rejects and accepts, which settle it directly
    // without needing the invocation rate; and the ratio to the band edge per frame,
    // which shows whether the measurement is hugging the threshold.
    struct lenssize_frame_sample {
        float ratio;         // size / baseline, i.e. measured extent vs what is expected
        float delta_ratio;   // |ratio - previous frame's ratio|
        float lo_edge;       // kLensSizeMinRatio, the accept threshold being straddled
        float size;          // measured max quad extent, NDC
        float baseline;      // max(ref_w, ref_h) at this frame
        unsigned long long dt;   // ms since the prior evaluation
        unsigned char rejected;  // 1 = this evaluation rejected the packet
        unsigned char lo_side;   // 1 = rejected on the LOW edge (size < lo)
        unsigned char hi_side;   // 1 = rejected on the HIGH edge (size > hi)
        unsigned char degenerate;// 1 = bbox was degenerate, a separate counter
    };
    inline constexpr int kLensSizeRing = 256;
    // Thread-local: same reasoning as g_lens_size above. Two threads evaluate on
    // different frames; the ring must not mix their samples.
    inline ThreadLocalBox<std::array<lenssize_frame_sample, kLensSizeRing>> g_lens_ring;
    inline ThreadLocalBox<int> g_lens_ring_head;
    inline ThreadLocalBox<int> g_lens_ring_filled;

    // Consecutive-run bookkeeping, live rather than derived from the ring. The ring
    // is a window and a run can be longer than the window, so these are the honest
    // numbers for "how long did it stay rejected", which is the quantity the
    // `kRebaselineMs` timer actually competes with.
    // Thread-local: each thread tracks its own run lengths.
    inline ThreadLocalBox<int> g_lens_reject_run;
    inline ThreadLocalBox<int> g_lens_accept_run;
    inline ThreadLocalBox<int> g_lens_reject_run_max;
    inline ThreadLocalBox<int> g_lens_accept_run_max;

    // Clock per ring slot, so `dt` is the gap to the previous EVALUATION rather than
    // to whatever happens to sit one slot behind after a wrap. Declared before the
    // recorder that reads it, which is not negotiable at namespace scope.
    // Thread-local: each thread has its own clock.
    inline ThreadLocalBox<std::array<unsigned long long, kLensSizeRing>> g_lens_tick;

    inline void record_lens_size_frame(float size, float baseline,
                                       bool rejected, bool lo_side, bool hi_side,
                                       bool degenerate) {
        lenssize_frame_sample& s = g_lens_ring[g_lens_ring_head];
        const unsigned long long now = GetTickCount64();
        const float r = (baseline > 1e-6f) ? (size / baseline) : 0.f;
        // delta against the PREVIOUS frame, which may be a different ring slot after
        // wrap, so it is read from the slot before this one rather than a local.
        if (g_lens_ring_filled > 0) {
            const int prev = (g_lens_ring_head + kLensSizeRing - 1) % kLensSizeRing;
            s.dt = now - g_lens_tick[prev];
            s.delta_ratio = std::fabs(r - g_lens_ring[prev].ratio);
        } else {
            s.dt = 0;
            s.delta_ratio = 0.f;
        }
        g_lens_tick[g_lens_ring_head] = now;
        s.ratio = r;
        s.lo_edge = kLensSizeMinRatio;
        s.size = size;
        s.baseline = baseline;
        s.rejected = rejected ? 1 : 0;
        s.lo_side = lo_side ? 1 : 0;
        s.hi_side = hi_side ? 1 : 0;
        s.degenerate = degenerate ? 1 : 0;

        if (rejected) {
            ++g_lens_reject_run;
            g_lens_accept_run = 0;
            if (g_lens_reject_run > g_lens_reject_run_max)
                g_lens_reject_run_max = g_lens_reject_run;
        } else {
            ++g_lens_accept_run;
            g_lens_reject_run = 0;
            if (g_lens_accept_run > g_lens_accept_run_max)
                g_lens_accept_run_max = g_lens_accept_run;
        }

        g_lens_ring_head = (g_lens_ring_head + 1) % kLensSizeRing;
        if (g_lens_ring_filled < kLensSizeRing) ++g_lens_ring_filled;
    }

    inline root_frame_sample g_root_ring[kRootRing]{};
    inline int g_root_ring_head = 0;
    inline int g_root_ring_filled = 0;

    // Kill switch, and the SECOND instance of the same declaration-order defect,
    // so it is moved here for the same reason. `root_frame_summary()` below calls
    // it; it was declared inside `camera_consistent()`'s body, several hundred
    // lines further down, which MSVC reports as C3861 ("identifier not found") at
    // the call and C2601 ("invalid local function definitions") at the
    // definition. Same root cause as the ring above, and the same shape: a
    // namespace-scope function reaching into a function body.
    //
    // An environment variable rather than a settings field, so it needs no UI
    // and no shared-struct change: set TA_OPTIC_ROOT_CORRECTOR_OFF=1 and start
    // the game. The value is read through config_get (config file + env), the
    // same reader every other TA_* gate now uses; config_get itself uses
    // GetEnvironmentVariableA rather than `std::getenv`, because the latter is
    // C4996 in this project (`_CRT_SECURE_NO_WARNINGS` is not defined) and this
    // project holds itself to zero warnings.
    inline bool root_corrector_disabled() {
        // THE CHECKBOX IS THE LIVE SWITCH. EspModule publishes
        // EspModule::optic_root_corrector into game_state each frame, so this can
        // be thrown MID-RAID. That is the whole reason this is not env-var-only:
        // setting up an off-centre magnified optic takes minutes, so a switch that
        // can only be set before launching makes the one A/B that decides this
        // investigation cost two relaunches instead of two clicks.
        //
        // Checked before the cached read so the checkbox wins when set, while the
        // env var still overrides when it disagrees (a launch script capturing a
        // state explicitly).
        if (game_state::optic_root_corrector_off.load(std::memory_order_relaxed))
            return true;

        // CACHED, and it must stay that way. The first version of this read the
        // environment on every call, which is wrong for where it is called:
        // `acquire_packet`'s corrector consults it once per accepted sample, i.e.
        // every frame, and `GetEnvironmentVariableA` walks the process environment
        // block each time. `static const` does the read exactly once (config_get
        // reads the config file once and then the environment, all cached).
        //
        // A kill switch that can change mid-session would be less useful, and the
        // comment above says "set it and start the game", so once-per-process is
        // the intended semantics rather than a compromise.
        static const bool off = [] {
            const std::string v = config_get("TA_OPTIC_ROOT_CORRECTOR_OFF");
            // Empty means unset, OR the variable exists and is empty. Both mean
            // "not disabled". Any other value except "0" means SET (including a
            // value that would not have fit in the old 8-byte env read, which was
            // treated as SET rather than silently running the corrector the
            // operator asked to turn off).
            if (v.empty()) return false;
            return v != "0";
        }();
        return off;
    }

    // ---- root-corrector per-frame summary (ACTIVE INVESTIGATION) -------------
    //
    // Turns the frame ring into the numbers that actually discriminate between the
    // candidate causes of the reported shake, and returns them as printable text.
    //
    // The central number is `move`: the per-frame change in the camera-local root
    // position, in mm. The spec says this should be near-constant, i.e. `move`
    // near zero. Everything else is read against that:
    //
    //   move smooth and oscillating, corr tracking it  -> the game's weapon sway,
    //     faithfully passed through. Compensating it is intended; smooth it.
    //   move jagged, sign reversing frame to frame      -> our sampling is noisy.
    //   corr spikes on stale-sample frames              -> the zero-to-nothing
    //     discontinuity, which the 9-in-102 stale frames show happening.
    //
    // `reversals` is the cheap discriminator for the second case: genuine sway at
    // 60 Hz reverses every half cycle (~30 frames), so a sign flip roughly every
    // few frames means noise rather than sway. `dt_spread` catches the other
    // candidate -- a zero-order hold evaluated at irregular intervals injects
    // jitter on its own, and dt has never been logged.
    //
    // Uses insertion sort rather than std::sort because n <= 96 and this runs on
    // the 600 ms dump cadence; no allocation, no recursion.
    inline int root_frame_summary(char* out, int out_size) {
        const int n = g_root_ring_filled;
        if (n < 2) {
            return std::snprintf(out, out_size,
                "root-frame: only %d frame(s) recorded; nothing to summarise", n);
        }
        int start = (g_root_ring_head - n + kRootRing) % kRootRing;

        float move[kRootRing], corr[kRootRing], dts[kRootRing];
        int nm = 0, nc = 0, nd = 0;
        int applied_n = 0, reversals = 0, stale_drops = 0;
        int move_over_1mm = 0, move_over_5mm = 0;
        float last_sign = 0.f;
        float prev_x = 0.f, prev_y = 0.f, prev_z = 0.f;
        bool have_prev = false;
        int prev_applied = 0;
        // Suspicious-frame tracking. `worst_*` describes the WORST single frame of the
        // window; the `prev_*` pair is the frame immediately before it, because
        // "the node changed between these two" is the comparison that matters.
        float worst_move_mm = 0.f;
        int worst_idx = -1;
        unsigned long long worst_prev_ptr = 0, prev_node_ptr = 0;
        unsigned int worst_prev_depth = 0, prev_depth = 0;
        bool have_prev_node = false, worst_have_prev = false;
        int nonfinite_frames = 0;

        for (int i = 0; i < n; ++i) {
            const root_frame_sample& s = g_root_ring[(start + i) % kRootRing];
            applied_n += s.applied;
            if (s.applied) corr[nc++] = s.corr_mm;
            if (s.had_local && s.dt) dts[nd++] = (float)s.dt;

            if (s.had_local) {
                float dx = s.local_x - prev_x;
                float dy = s.local_y - prev_y;
                float dz = s.local_z - prev_z;
                if (have_prev) {
                    const float m = std::sqrt(dx * dx + dy * dy + dz * dz);
                    move[nm++] = m;
                    if (m > 1.f) ++move_over_1mm;
                    if (m > 5.f) ++move_over_5mm;
                    const float sign = (dx != 0.f) ? (dx > 0.f ? 1.f : -1.f) : 0.f;
                    if (sign != 0.f) {
                        if (last_sign != 0.f && sign != last_sign) ++reversals;
                        last_sign = sign;
                    }
                    // ---- SUSPICIOUS FRAME (2026-10-05, corrected 2026-10-06) ----
                    // Keep the single worst frame of the window, verbatim, with the
                    // identity of the node behind it. A summary of the distribution
                    // cannot answer "which frame, and over what interval" -- the
                    // 56,557 mm reading survived every median and every percentile
                    // because it is one frame among ninety-six, AND it meant nothing
                    // until someone paired it with dt and found a 45 s gap.
                    //
                    // dt is the reason this records a frame rather than just a
                    // magnitude. `move` alone cannot distinguish a step from a hole
                    // in the sampling; the pair can. See kSuspiciousMoveMm above for
                    // why that threshold was chosen from measurement rather than from
                    // the (wrong) 216 mm figure.
                    if (m > kSuspiciousMoveMm && m > worst_move_mm) {
                        worst_move_mm = m;
                        worst_idx = (start + i) % kRootRing;
                        worst_prev_ptr = have_prev_node ? prev_node_ptr : 0;
                        worst_prev_depth = have_prev_node ? prev_depth : 0;
                        worst_have_prev = have_prev;
                    }
                }
                prev_x = s.local_x; prev_y = s.local_y; prev_z = s.local_z;
                have_prev = true;
                prev_node_ptr = s.node_ptr;
                prev_depth = s.parent_depth;
                have_prev_node = true;
            }
            if (!s.finite) ++nonfinite_frames;
            // A frame that applied nothing immediately after one that did is the
            // snap-to-zero discontinuity. Counted separately from `stale` because
            // it is the only one of the two that is visible as a jump.
            if (prev_applied && !s.applied) ++stale_drops;
            prev_applied = s.applied;
        }

        auto median = [](float* v, int c) -> float {
            if (c <= 0) return -1.f;
            for (int i = 1; i < c; ++i) {
                const float key = v[i];
                int j = i - 1;
                while (j >= 0 && v[j] > key) { v[j + 1] = v[j]; --j; }
                v[j + 1] = key;
            }
            return v[c / 2];
        };

        float move_med = median(move, nm);
        float move_max = 0.f;
        for (int i = 0; i < nm; ++i) if (move[i] > move_max) move_max = move[i];
        float corr_med = median(corr, nc);
        float corr_max = 0.f;
        for (int i = 0; i < nc; ++i) if (corr[i] > corr_max) corr_max = corr[i];
        float dt_med = median(dts, nd);
        float dt_max = 0.f;
        for (int i = 0; i < nd; ++i) if (dts[i] > dt_max) dt_max = dts[i];

        // snprintf returns the length it WOULD have written, so a truncated first write
        // can exceed out_size. Clamping before using it as an offset is the whole
        // reason this is not one expression -- an unclamped return value here would
        // push `out + written_len` past the end on a long window.
        int written_len = std::snprintf(out, out_size,
            "root-frame: %d frames, applied=%d | local move mm med=%.2f max=%.2f "
            "(>1mm:%d >5mm:%d of %d, sign-reversals:%d) | corr mm med=%.2f max=%.2f | "
            "dt ms med=%.0f max=%.0f | applied->dropped:%d | corrector=%s",
            n, applied_n, move_med, move_max, move_over_1mm, move_over_5mm, nm,
            reversals, corr_med, corr_max, dt_med, dt_max, stale_drops,
            root_corrector_disabled() ? "DISABLED" : "on");
        if (written_len < 0) written_len = 0;
        if (written_len >= out_size) written_len = out_size - 1;

        // The suspicious-frame report. APPENDED, not folded into the line above,
        // and printed only when there is one: a permanent "worst=none" on every
        // window is noise that trains the reader to skip the field, which is the
        // failure mode half the comments in this file are about.
        //
        // 512 bytes was the caller's buffer and is not enough for both halves on a
        // long window, so the caller was widened too (see eft_api.h).
        if (worst_idx >= 0) {
            const root_frame_sample& w = g_root_ring[worst_idx];
            const bool node_changed = worst_have_prev
                && have_prev_node && w.node_ptr != worst_prev_ptr;
            const bool depth_changed = worst_have_prev
                && have_prev_node && w.parent_depth != worst_prev_depth;
            int wrote = std::snprintf(out + written_len, out_size - written_len,
                " | worst: move=%.1fmm local=(%.1f,%.1f,%.1f) |pos|=%.1fmm dt=%llums "
                "node=%llx/%u prev=%llx/%u node_changed=%d depth_changed=%d finite=%u",
                worst_move_mm, w.local_x, w.local_y, w.local_z, w.raw_len,
                w.dt, w.node_ptr, w.parent_depth, worst_prev_ptr, worst_prev_depth,
                node_changed ? 1 : 0, depth_changed ? 1 : 0, w.finite);
            if (wrote > 0) written_len += (written_len + wrote < out_size) ? wrote : (out_size - 1 - written_len);
        }
        if (nonfinite_frames) {
            int wrote = std::snprintf(out + written_len, out_size - written_len,
                " | NONFINITE local in %d of %d frames", nonfinite_frames, n);
            if (wrote > 0) written_len += (written_len + wrote < out_size) ? wrote : (out_size - 1 - written_len);
        }
        return written_len;
    }

    // ------------------------------------------------------------ lens size gate
    // Reports the PER-FRAME decisions, which is the part the cumulative
    // `optic-lenssize:` counters cannot express. Read `reject_run_max` against
    // `kRebaselineMs`: that pair is the finding. A long reject run and a zero
    // re-baseline count cannot both be true unless accepts are interleaved, because
    // the accept path zeroes `reject_since`.
    inline int lens_size_frame_summary(char* out, int out_size) {
        const int n = g_lens_ring_filled;
        if (n < 2) {
            return std::snprintf(out, out_size,
                "lenssize-frame: only %d evaluation(s) recorded", n);
        }
        const int start = (g_lens_ring_head - n + kLensSizeRing) % kLensSizeRing;

        int rejected = 0, lo_side = 0, hi_side = 0, degenerate = 0;
        float worst_dr = 0.f;
        int worst_idx = -1;
        float worst_prev = 0.f;
        unsigned long long worst_dt = 0;
        // How many frames sat within 1% of the accept edge. The three marginal
        // rejections in the 2026-10-05 capture were 0.41-0.86% under it, which is
        // the signature of a measurement straddling its own threshold rather than a
        // measurement that is simply too small.
        int near_edge = 0;
        float rmin = 1e30f, rmax = -1e30f;

        for (int i = 0; i < n; ++i) {
            const lenssize_frame_sample& s = g_lens_ring[(start + i) % kLensSizeRing];
            rejected += s.rejected;
            lo_side += s.lo_side;
            hi_side += s.hi_side;
            degenerate += s.degenerate;
            if (s.ratio < rmin) rmin = s.ratio;
            if (s.ratio > rmax) rmax = s.ratio;
            if (std::fabs(s.ratio - s.lo_edge) <= 0.01f * s.lo_edge) ++near_edge;
            if (i > 0 && s.delta_ratio > worst_dr) {
                worst_dr = s.delta_ratio;
                worst_idx = (start + i) % kLensSizeRing;
                worst_prev = g_lens_ring[(start + i - 1 + kLensSizeRing)
                    % kLensSizeRing].ratio;
                worst_dt = s.dt;
            }
        }

        int len = std::snprintf(out, out_size,
            "lenssize-frame: %d evals, rejected=%d (lo:%d hi:%d degen:%d) "
            "| ratio %.3f..%.3f, near-edge(+-1%%):%d | "
            "runs: reject max=%d accept max=%d | kRebaselineMs=%d rebaselines=%llu",
            n, rejected, lo_side, hi_side, degenerate,
            rmin, rmax, near_edge,
            g_lens_reject_run_max.get(), g_lens_accept_run_max.get(),
            static_cast<int>(kRebaselineMs),
                                       static_cast<unsigned long long>(g_lens_size->rebaselines));
        if (len < 0) len = 0;
        if (len >= out_size) len = out_size - 1;

        // The verdict the other line cannot make. Reported as a sentence rather than
        // a field because it is an inference, and a reader should see that it is one.
        if (len + 1 < out_size) {
            const bool starved = rejected > 0
                                       && g_lens_size->rebaselines == 0
                && g_lens_accept_run_max > 0;
            const int w = std::snprintf(out + len, out_size - len,
                " | %s",
                starved ? "TIMER STARVED: rejected>0, rebaselines=0, and accepts "
                          "occurred, so reject_since was reset before kRebaselineMs"
                        : (rejected == 0 ? "clean" : "see runs above"));
            if (w > 0) len += (len + w < out_size) ? w : (out_size - 1 - len);
        }
        if (worst_idx >= 0 && len + 1 < out_size) {
            const lenssize_frame_sample& s = g_lens_ring[worst_idx];
            const int w = std::snprintf(out + len, out_size - len,
                " | worst d_ratio=%.4f (%.4f->%.4f) dt=%llums size=%.4f",
                worst_dr, worst_prev, s.ratio, worst_dt,
                static_cast<double>(s.size));
            if (w > 0) len += (len + w < out_size) ? w : (out_size - 1 - len);
        }
        return len;
    }

    // Section 7 dispatch accounting, so it is visible whether the main-camera pass is
    // actually doing the work the spec asks for. `outside_left_scoped` climbing while
    // `outside_drawn_main` stays at zero would mean the main camera was never published
    // and the periphery silently stayed magnified.
    // Sight-flap counters (2026-09-27). The game alternates CurrentOpticSight between
    // two adjacent instances about twice a second; each alternation used to drop the
    // route and cost up to a second of radial fallback, which showed up as the ESP zoom
    // visibly switching (auto_k 1/magnification flipping 0.166 <-> 0.761).
    struct flap_counters
    {
        unsigned long long suppressed = 0; // mismatch seen, routes proven interchangeable
        unsigned long long rebuilds = 0;   // route rebuilds actually performed
    };

    struct s7_counters
    {
        unsigned long long inside_drawn_scoped = 0;
        unsigned long long outside_drawn_main = 0;
        unsigned long long outside_culled = 0;      // outside the glass, not drawn
        unsigned long long outside_left_scoped = 0; // no main camera -> stayed magnified
        unsigned long long seg_inside = 0;          // segments clipped to the mask
        unsigned long long seg_outside_pieces = 0;  // 0..2 pieces per segment
        unsigned long long seg_dropped_nearplane = 0;
        unsigned long long box_culled = 0;  // box centre outside the glass
        unsigned long long head_culled = 0; // head circle outside the glass
        // Frames whose lens ancestor chain CONTAINED HandsHierarchy.Self. It is
        // not required to be there (docs/optic_idea.md section 6 only applies the FOV
        // scale to nodes actually present in the chain), so this is a measurement
        // rather than a gate: it says how often the root filter gets its
        // world-position sample, and 0 means the root filter is inert, not broken.
        unsigned long long fov_self_in_chain = 0;
        // ...and how many of those had the FOV scale correction actually APPLIED.
        // The two must be separable: the chain walk used to treat the spec's
        // REJECTION condition (`require 0.1 <= intendedScale <= 3`) as an ENABLE
        // flag, so a node could be found and the correction silently skipped, and
        // a counter that only counted "found" could not tell those apart.
        unsigned long long fov_self_corrected = 0;
        // FOV nodes found in the chain whose Z-scale was NOT corrected, because
        // the intended scale was out of family. Non-zero means the lens is being
        // composed with the game's temporary render-time FOV scale, which is
        // precisely the state the spec says must be normalised.
        unsigned long long fov_scale_skipped = 0;
        // Acquire calls where the intended scale was out of family AT ALL --
        // `RibcageScaleCurrent` did not resolve, or resolved to a value outside
        // [0.1, 3]. This is the reason the correction is off, counted per call so
        // it cannot be hidden behind a node that happens not to be in the chain.
        unsigned long long fov_scale_unavailable = 0;
    };
    inline s7_counters g_s7{};
    inline flap_counters g_flap{};

    // The interchangeability verdict is about ONE PAIR of sight pointers. Handing it
    // to acquire_packet as a bare bool made any later mismatch inherit it, including a
    // sight object that was never in the comparison -- the same mistake the cross_sight
    // guard in eft_api.h exists to prevent (a verdict about a pair that was never
    // compared), one level up. Measured 2026-11-01 08:49:03: route 0xF07E9880 against
    // live 0x5C48F980 while the verdict pair was 0xF07E9800/0xF07E9880, and the route
    // stayed pinned for the last 22 minutes of that session.
    struct interchangeable_pair
    {
        bool measured = false;
        bool same = false;
        uintptr_t a = 0;
        uintptr_t b = 0;
        // True only when BOTH pointers are the measured pair, either way round.
        bool covers(uintptr_t route_sight, uintptr_t live_sight) const
        {
            if (!measured || !same) return false;
            return (route_sight == a && live_sight == b)
                || (route_sight == b && live_sight == a);
        }
    };

    inline bool camera_consistent(const mat4& view, const v3& pos, const float quat[4],
        float* worst_deg = nullptr, float* origin_err_out = nullptr,
        pose_axis_detail* axis_out = nullptr) {
        if (worst_deg) *worst_deg = 0.f;
        const v4 local = mat_mul_v(view, v4{pos.x, pos.y, pos.z, 1.f});
        const float origin_err = std::sqrt(local.x * local.x + local.y * local.y + local.z * local.z);
        if (origin_err_out) *origin_err_out = origin_err;
        // Capture both sides of the disagreement whenever asked, BEFORE the early return,
        // so a rejection is as informative as an acceptance. Recording only the
        // magnitude is what left the 59.4 m case uncharacterised on 2026-09-29.
        if (axis_out) {
            axis_out->world_pos = pos;
            axis_out->view_origin = v3{view.m[12], view.m[13], view.m[14]};
            axis_out->local = v3{local.x, local.y, local.z};
        }
        if (origin_err > kPoseOriginTol) return false;

        // View rows -> world axes (row2 negated per Unity view convention).
        const v3 view_axes[3] = {
            {view.m[0], view.m[4], view.m[8]},
            {view.m[1], view.m[5], view.m[9]},
            {-view.m[2], -view.m[6], -view.m[10]},
        };
        const float x = quat[0], y = quat[1], z = quat[2], w = quat[3];
        const v3 t_axes[3] = {
            {1.f - 2.f * (y * y + z * z), 2.f * (x * y + w * z), 2.f * (x * z - w * y)},
            {2.f * (x * y - w * z), 1.f - 2.f * (x * x + z * z), 2.f * (y * z + w * x)},
            {2.f * (x * z + w * y), 2.f * (y * z - w * x), 1.f - 2.f * (x * x + y * y)},
        };
        for (int i = 0; i < 3; ++i)
        {
            const v3 cr = cross3(t_axes[i], view_axes[i]);
            const float cross_len = std::sqrt(len2_3(cr));
            const float ang = std::atan2(cross_len, dot3(t_axes[i], view_axes[i]));
            const float deg = ang * 57.29577951308232f;
            if (worst_deg && deg > *worst_deg) *worst_deg = deg;
            if (deg > kPoseAxisTolDeg) return false;
        }
        return true;
    }

    // Acquire one paired sample and build the packet. Returns false when any
    // validation fails (callers fall back to the legacy path).
    //
    // `stage` receives the name of the last checkpoint reached, which for a linear
    // function like this one identifies the failing step exactly. This exists
    // because acquire_packet failed SILENTLY for a whole session: build_route has
    // always reported *why* it rejected (which is how the route bugs were found at
    // all), but every one of ~20 `return false` sites here was anonymous. The symptom
    // was only ever "pipeline=fallback" plus objects at the wrong size, with the
    // accepted-route log sitting right next to it looking like success.
    inline bool acquire_packet(const route& r, Il2CppObject* local_player, packet& out,
        const char** stage = nullptr, uintptr_t* sight_seen = nullptr,
        bool* route_stale = nullptr,
        const interchangeable_pair* sight_verdict = nullptr) {
        // SCOPED PROJECTION RETIRED (2026-12-01). The exact scoped mapping
        // (combined matrix, image quad, fitted mask) was derived from the lens MESH
        // (read_mesh_managed -> build_affine_map -> the route's affine map). That
        // decode read GPU memory (Mesh.get_vertices/get_uv/get_triangles) and is the
        // optics instability being force-closed: the ABI, the data layout and the
        // method/field resolution all audit clean, which leaves the mesh as the one
        // remaining GPU-memory read. With the mesh and its affine map removed there is
        // no combined/imageQuad/mask packet to build, so this always fails closed and
        // the caller degrades to the CPU-side radial fit (transform / FOV nodes /
        // material vectors / renderer bounds) -- now the ONLY optic projection.
        (void)r;
        (void)local_player;
        (void)sight_verdict;
        if (stage) *stage = "scoped projection retired (mesh removed)";
        if (sight_seen) *sight_seen = 0;
        if (route_stale) *route_stale = false;
        out.valid = false;
        return false;
    }

    // ------------------------------------------------------------- public API
    // Project a world point to screen pixels of a width x height target
    // (optics NDC -> pixels). Returns false when the point is invalid/behind.
    // Counters for project_point's rejection paths. Step 1 (behind the OPTIC camera)
    // and step 4 (behind the MAIN camera) are different failures with different
    // causes, and until now step 4 accepted NEGATIVE w, so a lens-local point behind
    // the main camera divided through and produced a mirrored, plausible-looking but
    // wrong position. The spec forbids exactly this (line 574): "Never connect a
    // behind-camera endpoint to a projected endpoint."
    struct project_counters
    {
        unsigned long long ok = 0;
        unsigned long long bad_packet = 0;
        unsigned long long behind_optic = 0; // step 1: clip.w <= 0.001
        unsigned long long behind_main = 0;  // step 4: s.w <= 0.001  (was: fabs)
        unsigned long long nonfinite = 0;
    };
    inline project_counters g_project{};

    inline bool project_point(const packet& p, const v3& world,
        float width, float height, v2& out_px) {
        if (!p.valid)
        {
            ++g_project.bad_packet;
            return false;
        }
        // 1. world -> optic NDC
        const v4 clip = mat_mul_v(p.optic_vp, v4{world.x, world.y, world.z, 1.f});
        if (!all_finite4(clip))
        {
            ++g_project.nonfinite;
            return false;
        }
        // Strictly positive, matching step 4. A negative w means the point is behind
        // the optic camera; dividing by it would mirror the NDC.
        if (clip.w <= 0.001f)
        {
            ++g_project.behind_optic;
            return false;
        }
        const v2 ndc{clip.x / clip.w, clip.y / clip.w};

        // 2+3. optic NDC -> meshUV -> lens-local via the validated section 5 affine map
        //      (spec 492-493: meshUV = opticNDC*0.05 + 0.5; local = localFromUV(meshUV)).
        //      localFromUV(u,v) = center + Uaxis*(u-0.5) + Vaxis*(v-0.5), and
        //      meshUV - 0.5 == ndc * 0.05, so the UV step folds into the axes below.
        //
        //      This replaces the `combined` shortcut, which measured a landing at
        //      ndc x -1.55..-1.97 (px -528..-929) while image_quad sat centred on the
        //      origin — i.e. it projected ESP off-screen. See the packet field comments.
        const float sx = p.scales.x;
        const v3 anchor = p.map_center * sx
            + v3{p.shift_dir.x, p.shift_dir.y, p.shift_dir.z} * p.shifts.x;
        const v3 lp = anchor + p.map_u * (sx * 0.05f * ndc.x)
            + p.map_v * (sx * 0.05f * ndc.y);

        // 4. lens-local -> main screen (p.lens_view is main_vp * lens_m)
        const v4 s = mat_mul_v(p.lens_view, v4{lp.x, lp.y, lp.z, 1.f});
        if (!all_finite4(s))
        {
            ++g_project.nonfinite;
            return false;
        }
        // NOT fabs(). A negative w is a point behind the MAIN camera; dividing by it
        // mirrors the NDC and yields a wrong position rather than a failure, which is
        // how a bad frame looks merely "slightly off" instead of obviously broken.
        // 2026-09-27: was `std::fabs(s.w) < 1e-9f`.
        if (s.w <= 0.001f)
        {
            ++g_project.behind_main;
            return false;
        }
        const v2 sndc{s.x / s.w, s.y / s.w};
        out_px = {(sndc.x + 1.f) * width * 0.5f, (1.f - sndc.y) * height * 0.5f};
        ++g_project.ok;
        return true;
    }

    // Is this main-screen NDC point inside the fitted lens mask? Uses the same
    // polygon the draw path clips against, so the region split and the clipping can
    // never disagree.
    inline bool point_in_mask(const packet& p, const v2& ndc) {
        const size_t n = p.mask.size();
        if (n < 3) return false;
        bool inside = false;
        for (size_t i = 0, j = n - 1; i < n; j = i++)
        {
            const v2 a = p.mask[i], b = p.mask[j];
            if ((a.y > ndc.y) != (b.y > ndc.y))
            {
                const float t = (ndc.y - a.y) / (b.y - a.y);
                if (ndc.x < a.x + t * (b.x - a.x)) inside = !inside;
            }
        }
        return inside;
    }

    // Signed-ish distance outside the mask: 0 when inside, else the shortest distance
    // to any mask edge in NDC. Only used for the diagnostic magnitude.
    inline float distance_outside_mask(const packet& p, const v2& ndc) {
        const size_t n = p.mask.size();
        if (n < 2) return 0.f;
        float best = 1e9f;
        for (size_t i = 0; i < n; ++i)
        {
            const v2 a = p.mask[i], b = p.mask[(i + 1) % n];
            const v2 ab = b - a, ap = ndc - a;
            const float len2 = ab.x * ab.x + ab.y * ab.y;
            float t = len2 > 1e-12f ? (ap.x * ab.x + ap.y * ab.y) / len2 : 0.f;
            t = std::clamp(t, 0.f, 1.f);
            const v2 q{a.x + ab.x * t, a.y + ab.y * t};
            const float dx = ndc.x - q.x, dy = ndc.y - q.y;
            best = std::min<float>(best, std::sqrt(dx * dx + dy * dy));
        }
        return best;
    }

    // Clip a screen-space segment against the visible mask (NDC space).
    // Returns the visible [t0, t1] within [0, 1]; false when fully hidden.
    inline bool clip_segment(const packet& p, const v2& a_ndc, const v2& b_ndc,
        float& t0, float& t1) {
        if (!p.valid) return false;
        float low = 0.f, high = 1.f;
        const size_t n = p.mask.size();
        for (size_t i = 0; i < n; ++i)
        {
            const v2 a = p.mask[i];
            const v2 b = p.mask[(i + 1) % n];
            const v2 edge = b - a;
            const float start = cross2(edge, a_ndc - a);
            const float slope = cross2(edge, b_ndc - a_ndc);
            if (std::fabs(slope) < 1e-12f)
            {
                if (start < 0.f) return false;
                continue;
            }
            const float t = -start / slope;
            if (slope > 0.f)
                low = (std::max<float>)(low, t);
            else
                high = (std::min<float>)(high, t);
            if (low > high) return false;
        }
        t0 = low;
        t1 = high;
        return true;
    }
} // namespace optics::lens
