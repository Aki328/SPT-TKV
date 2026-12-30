#pragma once
// Recently-initialized-class ledger: the "what was this freed class" half of the
// HasParentUnsafe catch.
//
// WHY THIS EXISTS
// ---------------
// The game crashes in ClassInlines::HasParentUnsafe's inlined
// `cmp [rax+rcx*8-8], rdx` (GameAssembly+0x646CA1 / +0x6467AA) because it
// reflects on a class whose `typeHierarchy` was already freed. By crash time the
// class itself is a stale heap slot: klass->name (0x10) is null/unreadable and
// klass->image (0x00) is gone, so the crash-probe breadcrumb can name nothing.
//
// The name, the namespace, and WHO built the class are all still knowable -- but
// only at Class::Init time, while the class is alive. This ledger records each
// class the moment the game finishes initializing it, keyed on the class pointer
// and carrying a COPY of "namespace::name" plus the creator's return address and
// a wall-clock stamp. When the crash probe later catches a HasParentUnsafe fault,
// it looks up r8 (the freed class pointer) here by POINTER EQUALITY -- it never
// dereferences the stale class -- and prints the copied identity instead of
// nothing.
//
// DELIBERATELY A SEPARATE, LIGHTWEIGHT HEADER.
// class_init_observe.h owns the RECORDING side (it needs safetyhook, the full
// Il2CppClass definition, and game_state). crash_probe.h owns the LOOKUP side,
// and it must stay compilable standalone by tools/harness (test_debugger_gate.cpp
// et al.), which cannot pull safetyhook in. Both include THIS header, which pulls
// in only windows.h + <atomic>, so neither side drags the other's dependencies
// along. The `inline` objects merge to one definition per image at link time, so
// the class-init thread's records are visible to the faulting thread's lookup.
//
// THREAD SAFETY
// -------------
// Class::Init runs on many game threads, so two inits can record at once. The
// ring claims a slot with a single fetch_add on an atomic head (no two writers
// claim one slot), and each entry is written by exactly one writer. `klass` is
// published LAST, after name/tick/creator; on x64's total store order a reader
// that observes the klass store has already observed the earlier writes, so the
// pointer equality check in class_init_ledger_lookup doubles as the publication
// gate. A slot can be recycled by the 1024-entry wrap while a lookup is reading
// it; that is accepted -- the window is a handful of instructions and the only
// cost is a garbled name in a diagnostic line, never a fault (the name buffer is
// fixed-size, in-image, and always NUL-terminated within it).
#include <windows.h>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>

struct Il2CppClass;

namespace il2cpp {

    // One recently-initialized class. `name` is a COPY of "namespace::name"
    // (truncated, NUL-terminated), never a pointer into the class -- the whole
    // point is that it stays readable after the class is freed.
    struct ClassInitLedgerEntry {
        const Il2CppClass* klass = nullptr; // published LAST; see the header note
        char name[80] = {};
        unsigned long long tick_ms = 0;
        void* creator_rip = nullptr;
        // Whether a frame in OUR module sits in the init/alloc return-address
        // chain (i.e. WE triggered this class's creation/init). Computed by
        // class_init_observe.h's robust loader-table walk; stored so the crash
        // probe can answer "was this freed class ours?" without re-walking.
        bool ours = false;
    };

    constexpr size_t kClassInitLedger = 1024;
    inline ClassInitLedgerEntry g_class_init_ledger[kClassInitLedger]{};
    inline std::atomic<size_t> g_class_init_ledger_head{0};

    // Milliseconds-since-boot stamp. GetTickCount64 reads the kernel's shared
    // user page, so it is the natural match for a "how long ago" figure and is
    // safe on both the record path (a normal game thread) and the catch path
    // (which already does WriteFile/flush work per caught fault).
    inline unsigned long long class_init_tick_ms() {
        return static_cast<unsigned long long>(GetTickCount64());
    }

    // Record one class init. `name` may be null/empty; it is copied with a null
    // guard and truncated to sizeof(entry.name)-1. `creator_rip` is the return
    // address of the Class::Init caller (see class_init_observe.h), stored raw.
    inline void class_init_ledger_record(const Il2CppClass* klass, const char* name,
                                         unsigned long long tick_ms, void* creator_rip,
                                         bool ours) {
        if (!klass) return;
        const size_t i = g_class_init_ledger_head.fetch_add(1, std::memory_order_relaxed)
                         % kClassInitLedger;
        ClassInitLedgerEntry& e = g_class_init_ledger[i];
        size_t n = 0;
        if (name)
            for (; n + 1 < sizeof(e.name) && name[n]; ++n)
                e.name[n] = name[n];
        e.name[n] = '\0';
        e.tick_ms = tick_ms;
        e.creator_rip = creator_rip;
        e.ours = ours;
        // Publish last: a reader that sees this klass store has (on x64) already
        // seen name/tick/creator/ours, so the equality test below is the publication
        // gate.
        e.klass = klass;
    }

    // Best matching record for `klass`, or null. "Best" = most recent: the ring
    // is scanned newest-first, so if a pointer was freed and re-initialized into a
    // new class the freshest identity wins. Pointer equality only -- the stale
    // class is never dereferenced here, which is the property that makes this
    // usable from inside the crash probe.
    inline const ClassInitLedgerEntry* class_init_ledger_lookup(const Il2CppClass* klass) {
        if (!klass) return nullptr;
        const size_t head = g_class_init_ledger_head.load(std::memory_order_acquire);
        const size_t n = head < kClassInitLedger ? head : kClassInitLedger;
        for (size_t k = 0; k < n; ++k) {
            const size_t i = (head - 1 - k) % kClassInitLedger;
            if (g_class_init_ledger[i].klass == klass)
                return &g_class_init_ledger[i];
        }
        return nullptr;
    }

    // ------------------------------------------------------- allocation table
    //
    // A SEPARATE, larger membership set for Class::FromIl2CppType allocations.
    // The init ring above answers "was this klass recently Class::Init'd". This
    // table answers "was this klass ever allocated through OUR hooked
    // Class::FromIl2CppType path", AND -- via the half_built_at_alloc flag --
    // whether its name was null/unreadable at allocation time. Together the two
    // answers split the old "<not in ledger>" (not in the 1024-entry init ring)
    // into:
    //
    //   * in the init ring                          -> recently Class::Init'd
    //   * allocated here + half_built_at_alloc      -> half-built (null name at
    //     allocation, so Class::Init never completed normally)
    //   * allocated here but the name was readable  -> allocated, never init'd
    //   * not here                                  -> allocated by some other
    //     IL2CPP path our FromIl2CppType hook never saw
    //
    // SHAPE: fixed open-addressing set, 16384 slots (2^14), linear probing,
    // keyed by the Il2CppClass* pointer. Each entry is the pointer plus a
    // one-byte half-built flag (16384 * 16 = 256 KB of in-image data). The flag
    // is computed only on the consumer thread, off the hot path, from the SAME
    // fault-safe name read the init ring uses.
    //
    // THREAD SAFETY: written by exactly ONE thread (the mailbox consumer), so
    // there is no writer contention. `klass` is published LAST (after the flag
    // and the two tag fields), so a reader that observes a non-null klass has --
    // on x64's total store order, the same argument the init ring's THREAD SAFETY
    // note makes -- already observed the flag/tag writes. The faulting thread
    // reads all of them as plain loads; an aligned pointer load/store is atomic on
    // x64 and an entry is never deleted, so a reader sees either an empty slot
    // (klass == nullptr) or a fully-written entry. The only cost of a race is a
    // stale flag/tag or a false "absent", never a fault -- the pointer is compared,
    // never dereferenced. The set fills only after 16384 DISTINCT classes have
    // been materialized; on saturation the insert overwrites its home slot (a
    // degenerate "most recent wins"), which keeps the empty-slot early-exit in the
    // lookup valid because no slot ever becomes empty again.
    struct ClassAllocLedgerEntry {
        const Il2CppClass* klass = nullptr; // published last; nullptr = empty slot
        bool half_built_at_alloc = false;   // name null/unreadable at allocation time
        // Generic-ness and where the klass lives, tagged on the consumer path (not
        // the hot detour) so the fault-time lookup can tell a freed inflated
        // generic (boehm-heap) apart from a static-metadata class. `generic` is
        // byval_arg.type == IL2CPP_TYPE_GENERICINST (0x15) OR generic_class (offset
        // 0x60) != 0. `class_region` is classify_klass_region()'s "static-metadata"
        // / "boehm-heap" label -- an in-image string literal, never freed, so a raw
        // pointer is safe to store and print from the fault path.
        bool generic = false;
        const char* class_region = "unknown";
    };
    constexpr size_t kClassAllocLedger = 16384; // power of two
    inline ClassAllocLedgerEntry g_class_alloc_ledger[kClassAllocLedger]{};

    // Splitmix64 finalizer over the pointer, then mask. Il2CppClass* values are
    // heap addresses whose low bits are often zeroed by alignment, so the high
    // bits are folded down before the table mask.
    inline size_t class_alloc_slot(const Il2CppClass* klass) {
        uintptr_t k = reinterpret_cast<uintptr_t>(klass);
        k ^= k >> 33;
        k *= 0xff51afd7ed558ccdULL;
        k ^= k >> 33;
        return static_cast<size_t>(k) & (kClassAllocLedger - 1);
    }

    // Record one FromIl2CppType allocation (single writer: the mailbox consumer).
    // `half_built_at_alloc` is the consumer's "was the name null/unreadable" read;
    // `generic` and `class_region` are the consumer's generic-ness / region tags.
    // First record wins: the first time a class is seen IS its allocation, and a
    // later re-record (a memoized FromIl2CppType hit) must not overwrite that
    // first observation.
    inline void class_alloc_ledger_record(const Il2CppClass* klass,
                                          bool half_built_at_alloc,
                                          bool generic,
                                          const char* class_region) {
        if (!klass) return;
        const size_t home = class_alloc_slot(klass);
        for (size_t i = 0; i < kClassAllocLedger; ++i) {
            const size_t slot = (home + i) & (kClassAllocLedger - 1);
            ClassAllocLedgerEntry& e = g_class_alloc_ledger[slot];
            if (e.klass == klass) return; // already present; keep the first record
            if (!e.klass) {
                e.half_built_at_alloc = half_built_at_alloc;
                e.generic = generic;
                e.class_region = class_region;
                e.klass = klass; // publish last
                return;
            }
        }
        g_class_alloc_ledger[home].half_built_at_alloc = half_built_at_alloc;
        g_class_alloc_ledger[home].generic = generic;
        g_class_alloc_ledger[home].class_region = class_region;
        g_class_alloc_ledger[home].klass = klass; // saturated: overwrite home slot
    }

    // Fault-time lookup: return the entry for `klass`, or null. Pointer equality
    // only; the stale class is never dereferenced. An empty slot ends the probe
    // chain, so a null here is definitive while the table is not yet saturated.
    inline const ClassAllocLedgerEntry* class_alloc_ledger_lookup(
            const Il2CppClass* klass) {
        if (!klass) return nullptr;
        const size_t home = class_alloc_slot(klass);
        for (size_t i = 0; i < kClassAllocLedger; ++i) {
            const size_t slot = (home + i) & (kClassAllocLedger - 1);
            const ClassAllocLedgerEntry& e = g_class_alloc_ledger[slot];
            if (e.klass == klass) return &e;
            if (!e.klass) return nullptr; // empty slot ends the chain: definitely absent
        }
        return nullptr; // saturated table, scanned all 16384
    }

    // ---------------------------------------------------------------- mailbox
    //
    // The record path (format_class_name + class_init_ledger_record) used to run
    // ON the class-loader hot path -- 100k+ Class::Init / Class::FromIl2CppType
    // calls during boot -- and that per-call name read + ring write was suspected
    // of perturbing GC timing. So the hot path now only pushes a small tuple into
    // this lock-free mailbox, and a dedicated consumer thread (class_init_observe.h)
    // drains it LATER and does the name formatting + ledger record. Because the
    // consumer reads the name after the hook returned, the class may already be
    // freed; the consumer's name read is therefore fault-safe (VirtualQuery-gated
    // + __try-guarded) and falls back to "<freed>"/"<unreadable>" instead of
    // faulting.
    //
    // The mailbox is a fixed-size, power-of-two ring of small tuples. Producers
    // (the two hooks) claim a slot with ONE fetch_add on the atomic head and write
    // the tuple (klass published last); concurrent producers may overwrite each
    // other's oldest entries when the ring wraps -- that is accepted, the ledger is
    // best-effort. The consumer drains from its own `seen` counter, so producer and
    // consumer never contend on one index except across a full ring wrap, which is
    // why the ring is sized to survive the boot burst without a wrap (8192 entries).
    // What kind of record a mailbox entry carries. The two hooks tag their
    // entries differently so the consumer can route Class::Init records to the
    // init ring and Class::FromIl2CppType records to the (separate, larger)
    // allocation table above. It is a compile-time constant at each call site,
    // so tagging the hot path costs nothing.
    enum class ClassInitRecordKind : uint8_t {
        kInit = 0,      // Class::Init
        kFromType = 1,  // Class::FromIl2CppType
    };

    struct ClassInitMailboxEntry {
        const Il2CppClass* klass = nullptr; // published last; nullptr = not yet written
        void* creator_rip = nullptr;
        unsigned long long tick_ms = 0;
        bool ours = false;
        ClassInitRecordKind kind = ClassInitRecordKind::kInit; // route: init ring vs alloc table
    };

    constexpr size_t kClassInitMailbox = 8192; // power of two
    inline ClassInitMailboxEntry g_class_init_mailbox[kClassInitMailbox]{};
    inline std::atomic<size_t> g_class_init_mailbox_head{0};
    // Auto-reset Win32 event the producer signals after publishing an entry, so the
    // consumer thread can BLOCK when idle instead of spinning at 100% CPU on
    // std::this_thread::yield() (observed as a pegged "metadata listener" thread,
    // 2026-12-17). Created in start_class_init_consumer() before the thread starts;
    // a push before that (early hook burst) just finds it null and the consumer's
    // initial head scan still drains those entries.

    // Stop flag for the consumer thread. Set only by a hypothetical clean teardown
    // (which the manual-mapped deployment never performs); the consumer still
    // checks it every iteration.
    inline std::atomic<bool> g_class_init_consumer_stop{false};
    inline HANDLE g_class_init_mailbox_wake = nullptr;

    // Producer path (the two hooks). Allocation-free and lock-free: one fetch_add
    // to claim a slot, then the tuple write. `kind` is a compile-time constant at
    // each call site, so tagging the hot path costs nothing. `klass` is stored
    // LAST behind a release fence, so a consumer that observes a non-null klass
    // (with an acquire fence) has already observed creator/tick/ours/kind.
    inline void class_init_mailbox_push(const Il2CppClass* klass, void* creator_rip,
                                        unsigned long long tick_ms, bool ours,
                                        ClassInitRecordKind kind) {
        if (!klass) return;
        const size_t i = g_class_init_mailbox_head.fetch_add(1, std::memory_order_relaxed)
                         & (kClassInitMailbox - 1);
        ClassInitMailboxEntry& e = g_class_init_mailbox[i];
        e.creator_rip = creator_rip;
        e.tick_ms = tick_ms;
        e.ours = ours;
        e.kind = kind;
        std::atomic_thread_fence(std::memory_order_release);
        e.klass = klass;
        const HANDLE wake = g_class_init_mailbox_wake;
        if (wake) SetEvent(wake);
    }

    // ------------------------------------------------------- CreateClass ring
    //
    // The last 131072 GenericClass::CreateClass births -- the Boehm MetadataCalloc
    // of an inflated generic class -- keyed by the fresh klass address (offset 0)
    // and its gclass (the Il2CppGenericClass* argument). Written on EVERY
    // CreateClass (not the 1/256 logger sample), so a crash-time freed-type fault
    // can ask "was the freed Boehm-heap victim one of the generic classes we
    // watched being inflated?". NOT rare, whatever the old comment here claimed:
    // measured 2026-12-15 pid 25492 = 65,792 births by 20:46 (the 1/256 sample
    // counter), which evicted the old 256-entry ring many times over -- every
    // live victim read "no match". 131072 entries (8+8+1 B in three arrays,
    // ~2.2 MiB) covers a full boot + raid-load burst; the no-match line prints
    // the birth total so eviction stays measurable if a longer session outgrows it.
    //
    // THREAD SAFETY: the same single-fetch_add claim as the init ring. Each slot
    // is written by exactly one writer, and klass is published LAST. The payload
    // is an aligned pointer store (atomic on x64), so a slot recycled by the
    // 131072-entry wrap while a lookup scans it yields at worst a stale address in a
    // diagnostic line -- the values are COMPARED, never dereferenced, so a stale
    // entry can never fault the crash path.
    constexpr size_t kCreateClassRing = 131072;
    inline std::array<std::uintptr_t, kCreateClassRing> g_create_class_ring{};
    inline std::array<std::uintptr_t, kCreateClassRing> g_create_class_gclass_ring{};
    inline std::array<std::uint8_t, kCreateClassRing> g_create_class_ours_ring{};
    inline std::atomic<size_t> g_create_class_ring_head{0};

    // Record one CreateClass birth. `klass` is the fresh MetadataCalloc'd
    // Il2CppClass* (ctx.rax), `gclass` its Il2CppGenericClass* argument (ctx.rsi),
    // `ours` whether the birth ran inside a mod-initiated managed call
    // (g_our_managed_call_depth > 0 on the recording thread -- the same bit the
    // mailbox pushes carry). Allocation-free and lock-free: one fetch_add to
    // claim the slot, then the payload stores. klass is stored last, so a reader
    // that observes it has (on x64's total store order) already observed the
    // gclass/ours stores.
    inline void create_class_ring_record(uintptr_t klass, uintptr_t gclass, bool ours) {
        if (!klass) return;
        const size_t i = g_create_class_ring_head.fetch_add(1, std::memory_order_relaxed)
                         % kCreateClassRing;
        g_create_class_gclass_ring[i] = gclass;
        g_create_class_ours_ring[i] = ours ? 1 : 0;
        g_create_class_ring[i] = klass; // publish last
    }

    // Same canonical-user-pointer test as action_ring::plausible_ptr: excludes 0,
    // small integers (field offsets), and the non-canonical gap. A victim register
    // holding a small flag can never match a recorded klass address, and a recorded
    // klass is always a real Boehm heap pointer.
    inline bool create_class_ring_plausible_ptr(uintptr_t v) {
        return v >= 0x10000 && v < 0x0000800000000000ull;
    }

    // How close a victim must be to a recorded klass to count as "the same class".
    // 4 KB, the same delta as action_ring::kMatchDelta: a field/offset within the
    // class allocation whose base we recorded.
    constexpr uintptr_t kCreateClassMatchDelta = 0x1000;

    // Scan of the ring for a recorded klass matching any victim. Fills
    // victim/seen/ago/ours and returns true, or false when nothing matched.
    // `ago` is the number of CreateClass births NEWER than the matched entry
    // (0 = the newest). Two passes: exact base equality first (newest first),
    // then the +-kCreateClassMatchDelta fuzzy scan. Exact-first matters: a
    // victim register holding the klass base itself must not be attributed to
    // a newer birth that merely sits within the fuzzy delta. The values are
    // only ever COMPARED, never dereferenced, so the scan is fault-safe on
    // the crash path.
    inline bool create_class_ring_find(const uintptr_t* victims, size_t nvictims,
                                       uintptr_t& victim, uintptr_t& seen, uint32_t& ago,
                                       bool& ours) {
        if (!victims || !nvictims) return false;
        const size_t head = g_create_class_ring_head.load(std::memory_order_acquire);
        if (head == 0) return false;
        const size_t n = head < kCreateClassRing ? head : kCreateClassRing;
        // Pass 1: exact base equality, newest first.
        for (size_t k = 0; k < n; ++k) {
            const size_t i = (head - 1 - k) % kCreateClassRing;
            const uintptr_t klass = g_create_class_ring[i];
            if (!create_class_ring_plausible_ptr(klass)) continue;
            for (size_t v = 0; v < nvictims; ++v) {
                const uintptr_t vv = victims[v];
                if (!create_class_ring_plausible_ptr(vv)) continue;
                if (klass == vv) {
                    victim = vv;
                    seen = klass;
                    ago = static_cast<uint32_t>(k);
                    ours = g_create_class_ours_ring[i] != 0;
                    return true;
                }
            }
        }
        // Pass 2: fuzzy +-delta, newest first (unchanged fallback).
        for (size_t k = 0; k < n; ++k) {
            const size_t i = (head - 1 - k) % kCreateClassRing;
            const uintptr_t klass = g_create_class_ring[i];
            if (!create_class_ring_plausible_ptr(klass)) continue;
            for (size_t v = 0; v < nvictims; ++v) {
                const uintptr_t vv = victims[v];
                if (!create_class_ring_plausible_ptr(vv)) continue;
                const uintptr_t d = klass >= vv ? klass - vv : vv - klass;
                if (d <= kCreateClassMatchDelta) {
                    victim = vv;
                    seen = klass;
                    ago = static_cast<uint32_t>(k);
                    ours = g_create_class_ours_ring[i] != 0;
                    return true;
                }
            }
        }
        return false;
    }

    // Format the one-line answer into `out`:
    //   "create-ring match: victim=0x.. seen-as=0x.. (N creations ago) ours=N"
    // or "create-ring match: no match (births=N)". POD-only, allocation-free; the caller
    // chooses the sink (crash_probe::emit). Runs ONLY on the crash/skip path, never
    // on the hot record path.
    inline void create_class_ring_format_match(const uintptr_t* victims, size_t nvictims,
                                               char* out, size_t cap) {
        if (!out || cap < 2) return;
        uintptr_t victim = 0;
        uintptr_t seen = 0;
        uint32_t ago = 0;
        bool ours = false;
        if (!create_class_ring_find(victims, nvictims, victim, seen, ago, ours)) {
            std::snprintf(out, cap, "create-ring match: no match (births=%llu)",
                          static_cast<unsigned long long>(
                              g_create_class_ring_head.load(std::memory_order_relaxed)));
            return;
        }
        std::snprintf(out, cap,
                      "create-ring match: victim=0x%llX seen-as=0x%llX (%u creations ago) ours=%u",
                      static_cast<unsigned long long>(victim),
                      static_cast<unsigned long long>(seen),
                      static_cast<unsigned int>(ago),
                      ours ? 1u : 0u);
    }

    // ------------------------------------------------------- Boehm metadata-alloc ring
    //
    // The last 262144 MetadataCalloc births -- EVERY IL2CPP metadata allocation,
    // not just GenericClass::CreateClass -- keyed by the fresh allocation
    // address, with the allocation caller (the return address of the
    // MetadataCalloc call site, so it can be symbolized). This ring now answers
    // ONLY "by whom was this freed klass allocated". "when" is no longer read
    // from here: it is derived from the bump region base
    // (boehm_alloc_region_* below), so it stays answerable even after this
    // ring evicts an entry.
    //
    // MEMORY: 262144 entries * 24 B (addr + caller + size + ours) = 6 MiB of
    // in-image zero-init data. The old 512-entry ring was 16 KiB; the 64k ring
    // was still evicted ~27x over by raid load (measured 2026-12-15 pid 6524:
    // 1,758,839 MetadataCallocs recorded, printed on the no-match line), hence
    // 4x. Even 262144 evicts in a long session -- it is a recent-window
    // attribution ring, and the counters keep the eviction measurable. Size
    // came back (it was
    // dropped 2026-12-10 to halve the entry): without it a victim cannot be
    // attributed to the allocation CONTAINING it, and the fuzzy newest-first
    // match misnames the caller in a bump heap where neighbours sit <4K apart.
    // `ours` is the same mod-initiated bit the mailbox pushes carry.
    //
    // THREAD SAFETY: the same single-fetch_add claim as the other rings. Each slot
    // is written by exactly one writer, and addr is published LAST. The payloads
    // are aligned stores (atomic on x64), so a slot recycled by the 262144-entry
    // wrap while a lookup scans it yields at worst a stale address in a diagnostic
    // line -- the values are COMPARED, never dereferenced, so a stale entry can
    // never fault the crash path.
    struct BoehmAllocRingEntry {
        uintptr_t addr = 0;    // fresh allocation (MetadataCalloc return); published last
        uintptr_t caller = 0;  // MetadataCalloc call-site return address (to symbolize)
        uint32_t size = 0;     // allocation byte count (rdi at the hook); 0 = unknown
        uint32_t ours = 0;     // 1 when recorded inside a mod-initiated managed call
    };
    static_assert(sizeof(BoehmAllocRingEntry) == 24,
                  "boehm ring entry layout pin (addr+caller+size+ours)");
    constexpr size_t kBoehmAllocRing = 262144; // power of two; 262144 * 24 B = 6 MiB
    inline BoehmAllocRingEntry g_boehm_alloc_ring[kBoehmAllocRing]{};
    inline std::atomic<size_t> g_boehm_alloc_ring_head{0};

    // Class-sized source filter: GenericClass::CreateClass (and every other
    // Il2CppClass birth) allocates >= sizeof(Il2CppClass) (0x138) + 16*vtable_count.
    // The ~95% of MetadataCalloc calls that allocate 8..96-byte Il2CppType /
    // FieldInfo / MethodInfo records cannot hold an Il2CppClass and are skipped
    // at the hook, so the recency ring below no longer wraps every few minutes.
    inline bool should_record_metadata_calloc(uintptr_t size) {
        return size >= 0x138;
    }

    // Zero-eviction open-addressing index: MetadataCalloc is a bump allocator
    // whose regions are never reused until exit, so each unique base address is
    // recorded ONCE and stays queryable for the whole session even after the
    // 262144-entry recency ring wraps. 2^21 slots * 24 B = 48 MiB (vs 384 MiB for
    // a 16M linear ring), with O(1) exact-base lookup on the crash path.
    struct BoehmAllocHashSlot {
        std::atomic<uintptr_t> addr{0};   // claimed via CAS from 0
        uintptr_t caller = 0;
        uint32_t size_and_ours = 0;       // (size << 1) | ours
        std::atomic<uint32_t> ready{0};   // published last (release)
    };
    static_assert(sizeof(BoehmAllocHashSlot) == 24, "boehm hash slot layout pin");
    constexpr size_t kBoehmAllocHash = 1u << 21; // 2,097,152 slots = 48 MiB
    constexpr uint32_t kBoehmAllocHashMaxProbe = 64;
    inline BoehmAllocHashSlot g_boehm_alloc_hash[kBoehmAllocHash]{};

    inline size_t boehm_alloc_hash_index(uintptr_t addr) {
        const uint64_t x = static_cast<uint64_t>(addr >> 4) * 0x9E3779B97F4A7C15ull;
        return static_cast<size_t>(x >> 43) & (kBoehmAllocHash - 1);
    }

    inline void boehm_alloc_hash_record(uintptr_t addr, uintptr_t caller,
                                        uintptr_t size, bool ours) {
        if (addr < 0x10000 || addr >= 0x0000800000000000ull) return;
        const uint32_t clamped = (size > 0x7FFFFFFFull) ? 0x7FFFFFFFu : static_cast<uint32_t>(size);
        const uint32_t packed = (clamped << 1) | (ours ? 1u : 0u);
        size_t i = boehm_alloc_hash_index(addr);
        for (uint32_t probe = 0; probe < kBoehmAllocHashMaxProbe;
             ++probe, i = (i + 1) & (kBoehmAllocHash - 1)) {
            BoehmAllocHashSlot& slot = g_boehm_alloc_hash[i];
            const uintptr_t existing = slot.addr.load(std::memory_order_acquire);
            if (existing == addr) return; // keep the original birth record
            if (existing != 0) continue;
            uintptr_t expected = 0;
            if (slot.addr.compare_exchange_strong(expected, addr,
                    std::memory_order_acq_rel, std::memory_order_relaxed)) {
                slot.caller = caller;
                slot.size_and_ours = packed;
                slot.ready.store(1, std::memory_order_release);
                return;
            }
            if (expected == addr) return;
        }
        // Table full / probe cap: the recency ring and region history still answer.
    }

    inline bool boehm_alloc_hash_find(uintptr_t victim, uintptr_t* caller,
                                      bool* ours, uint64_t* size) {
        if (victim < 0x10000 || victim >= 0x0000800000000000ull) return false;
        size_t i = boehm_alloc_hash_index(victim);
        for (uint32_t probe = 0; probe < kBoehmAllocHashMaxProbe;
             ++probe, i = (i + 1) & (kBoehmAllocHash - 1)) {
            const BoehmAllocHashSlot& slot = g_boehm_alloc_hash[i];
            const uintptr_t existing = slot.addr.load(std::memory_order_acquire);
            if (existing == 0) return false; // empty slot ends the probe chain
            if (existing != victim) continue;
            if (slot.ready.load(std::memory_order_acquire) != 1) return false;
            const uint32_t packed = slot.size_and_ours;
            if (caller) *caller = slot.caller;
            if (ours) *ours = (packed & 1u) != 0;
            if (size) *size = packed >> 1;
            return true;
        }
        return false;
    }

    // Record one MetadataCalloc birth. `addr` is the fresh allocation (the bump
    // pointer = the value MetadataCalloc returns), `caller` is the return address of
    // the MetadataCalloc call site (read off the caller's stack by the hook),
    // `size` the allocation byte count (rdi at the hook site, clamped to
    // UINT32_MAX), `ours` whether the birth ran inside a mod-initiated managed
    // call. Allocation-free and lock-free: one fetch_add to claim the slot, then
    // the payload stores. addr is stored last, so a reader that observes it has
    // (on x64's total store order) already observed the caller/size/ours writes.
    inline void boehm_alloc_ring_record(uintptr_t addr, uintptr_t caller,
                                        uintptr_t size, bool ours) {
        if (!addr) return;
        boehm_alloc_hash_record(addr, caller, size, ours);
        const size_t i = g_boehm_alloc_ring_head.fetch_add(1, std::memory_order_relaxed)
                         % kBoehmAllocRing;
        BoehmAllocRingEntry& e = g_boehm_alloc_ring[i];
        e.caller = caller;
        e.size = (size > 0xFFFFFFFFull) ? 0xFFFFFFFFu : static_cast<uint32_t>(size);
        e.ours = ours ? 1u : 0u;
        e.addr = addr; // publish last
    }

    // Same canonical-user-pointer test as create_class_ring_plausible_ptr: excludes
    // 0, small integers, and the non-canonical gap.
    inline bool boehm_alloc_ring_plausible_ptr(uintptr_t v) {
        return v >= 0x10000 && v < 0x0000800000000000ull;
    }

    // How close a victim must be to a recorded allocation to count as "the same
    // class" in the fuzzy fallback. 4 KB, the same delta as
    // create_class_ring_match / action_ring.
    constexpr uintptr_t kBoehmAllocMatchDelta = 0x1000;

    // Match quality reported by boehm_alloc_ring_find.
    constexpr uint32_t kBoehmMatchNear = 0;   // fuzzy +-delta fallback only
    constexpr uint32_t kBoehmMatchInside = 1; // victim inside [addr, addr+size)
    constexpr uint32_t kBoehmMatchExact = 2;  // victim == allocation base

    // Scan of the ring for a recorded allocation matching any victim. Fills
    // victim/caller/ours/size/match_kind and returns true, or false when
    // nothing matched. Two passes, newest first within each: pass 1 takes an
    // allocation CONTAINING the victim ([addr, addr+size), size > 0) -- in a
    // bump heap that is the allocation the victim belongs to, and it must win
    // over any newer neighbour within the fuzzy delta; pass 2 is the fuzzy
    // +-kBoehmAllocMatchDelta fallback (size unknown or victim outside every
    // recorded allocation). The values are only ever COMPARED, never
    // dereferenced, so the scan is fault-safe on the crash path.
    inline bool boehm_alloc_ring_find(const uintptr_t* victims, size_t nvictims,
                                      uintptr_t& victim, uintptr_t& caller,
                                      bool& ours, uint32_t& size, uint32_t& match_kind) {
        if (!victims || !nvictims) return false;
        const size_t head = g_boehm_alloc_ring_head.load(std::memory_order_acquire);
        if (head == 0) return false;
        const size_t n = head < kBoehmAllocRing ? head : kBoehmAllocRing;
        // Pass 1: containing allocation (exact base counts, reported exact).
        for (size_t k = 0; k < n; ++k) {
            const size_t i = (head - 1 - k) % kBoehmAllocRing;
            const BoehmAllocRingEntry& e = g_boehm_alloc_ring[i];
            if (!boehm_alloc_ring_plausible_ptr(e.addr) || e.size == 0) continue;
            for (size_t v = 0; v < nvictims; ++v) {
                const uintptr_t vv = victims[v];
                if (!boehm_alloc_ring_plausible_ptr(vv)) continue;
                if (vv >= e.addr && vv - e.addr < e.size) {
                    victim = vv;
                    caller = e.caller;
                    ours = e.ours != 0;
                    size = e.size;
                    match_kind = (vv == e.addr) ? kBoehmMatchExact : kBoehmMatchInside;
                    return true;
                }
            }
        }
        // Pass 2: fuzzy +-delta, newest first (unchanged fallback).
        for (size_t k = 0; k < n; ++k) {
            const size_t i = (head - 1 - k) % kBoehmAllocRing;
            const BoehmAllocRingEntry& e = g_boehm_alloc_ring[i];
            if (!boehm_alloc_ring_plausible_ptr(e.addr)) continue;
            for (size_t v = 0; v < nvictims; ++v) {
                const uintptr_t vv = victims[v];
                if (!boehm_alloc_ring_plausible_ptr(vv)) continue;
                const uintptr_t d = e.addr >= vv ? e.addr - vv : vv - e.addr;
                if (d <= kBoehmAllocMatchDelta) {
                    victim = vv;
                    caller = e.caller;
                    ours = e.ours != 0;
                    size = e.size;
                    match_kind = kBoehmMatchNear;
                    return true;
                }
            }
        }
        // Pass 3: zero-eviction hash index. When the recency ring has wrapped
        // past an older birth, its exact base address still answers in O(1).
        for (size_t v = 0; v < nvictims; ++v) {
            const uintptr_t vv = victims[v];
            uint64_t h_size = 0;
            if (boehm_alloc_hash_find(vv, &caller, &ours, &h_size)) {
                victim = vv;
                size = (h_size > 0xFFFFFFFFull) ? 0xFFFFFFFFu : static_cast<uint32_t>(h_size);
                match_kind = kBoehmMatchExact;
                return true;
            }
        }
        return false;
    }

    // ----------------------------------------------- MetadataCalloc bump region base
    //
    // MetadataCalloc (0x635030) is a bump allocator over a 0x20-byte region header:
    //     [region+0x00] = region BASE (the memory block's start)
    //     [region+0x08] = bump pointer (the current allocation position)
    //     [region+0x10] = region total size
    //     [region+0x18] = remaining bytes
    // The MidHook (class_init_observe.h, body+0x53) runs with rax = the current
    // region header on BOTH the in-region bump and the grow-a-new-region paths, so
    // it reads [rax+0] and [rax+0x10] once per region open and stores them here.
    //
    // `when` for ANY victim is then alloc_offset = victim - region_base,
    // answerable for all 68k+ metadata allocations even after the caller ring
    // evicts them. gen is a monotonic region-open counter, so (gen, offset) is
    // a total, monotonic order over every allocation -- the bump-derived
    // `alloc_seq` proxy the match line prints as `(alloc#~<gen>)`.
    //
    // Region opens are kept in a 16384-entry HISTORY ring, not a single slot.
    // The old single base/size pair was overwritten on every region open, so
    // a victim born in any older region matched nothing and the match line
    // printed "no match" (every live skip in the 2026-12-10 log). Lookup
    // scans newest-first for the region CONTAINING the victim and answers
    // offset + that region's own generation. 16384 (384 KiB) because a raid
    // load opens ~2100 regions in minutes (2026-12-15 pid 17908: gen 2107 at
    // the crash, the 1024-entry ring already evicted the boot regions).
    //
    // THREAD SAFETY: written by the MetadataCalloc hook (any game thread).
    // Each slot is claimed with one fetch_add and base is published LAST, so
    // a reader that observes a non-null base has (on x64's total store order)
    // already observed size/gen. A concurrent region open on another thread
    // can still race the reader; that is accepted -- these values feed a
    // diagnostic line, never a dereference, so the only cost is a slightly
    // stale offset in prose (the old single-slot had the same tolerance).
    struct BoehmRegionEntry {
        uintptr_t base = 0; // published last; 0 = slot never written
        uintptr_t size = 0;
        uint64_t gen = 0;
    };
    constexpr size_t kBoehmRegionHistory = 16384; // 16384 * 24 B = 384 KiB
    inline BoehmRegionEntry g_boehm_region_history[kBoehmRegionHistory]{};
    inline std::atomic<size_t> g_boehm_region_history_head{0};
    inline std::atomic<uint64_t> g_boehm_region_gen{0}; // monotonic open counter (latest gen)

    // Capture a region's base + size once per region open. The base only
    // changes when a region fills and MetadataCalloc opens a new one, so the
    // common case (same base as the newest history entry) costs a couple of
    // relaxed loads and returns.
    inline void boehm_alloc_region_observe(uintptr_t base, uintptr_t size) {
        if (!base) return;
        const size_t head = g_boehm_region_history_head.load(std::memory_order_relaxed);
        if (head) {
            const BoehmRegionEntry& latest =
                g_boehm_region_history[(head - 1) % kBoehmRegionHistory];
            if (latest.base == base)
                return; // same region: already captured at its open
        }
        const uint64_t gen = g_boehm_region_gen.fetch_add(1, std::memory_order_relaxed) + 1;
        const size_t i = g_boehm_region_history_head.fetch_add(1, std::memory_order_relaxed)
                         % kBoehmRegionHistory;
        BoehmRegionEntry& e = g_boehm_region_history[i];
        e.size = size;
        e.gen = gen;
        e.base = base; // publish last
    }

    // Newest remembered region containing `victim`: fills base/gen and returns
    // true. False when no remembered region contains it (or the pointer is
    // implausible). Diagnostic-only reads, compared never dereferenced.
    inline bool boehm_alloc_region_lookup(uintptr_t victim, uintptr_t& base, uint64_t& gen) {
        if (!boehm_alloc_ring_plausible_ptr(victim)) return false;
        const size_t head = g_boehm_region_history_head.load(std::memory_order_acquire);
        const size_t n = head < kBoehmRegionHistory ? head : kBoehmRegionHistory;
        for (size_t k = 0; k < n; ++k) {
            const BoehmRegionEntry& e =
                g_boehm_region_history[(head - 1 - k) % kBoehmRegionHistory];
            if (e.base && e.size && victim >= e.base && victim - e.base < e.size) {
                base = e.base;
                gen = e.gen;
                return true;
            }
        }
        return false;
    }

    // Bump-derived `when`: the byte offset of `victim` into the remembered
    // region containing it, or 0 when no remembered region contains it (not a
    // metadata allocation, or its region fell out of the history ring). 0 is
    // also a genuine offset (the region's first byte), which is acceptable --
    // the match line's `~` marks the whole figure approximate.
    inline uintptr_t boehm_alloc_offset_from_base(uintptr_t victim) {
        uintptr_t base = 0;
        uint64_t gen = 0;
        if (!boehm_alloc_region_lookup(victim, base, gen)) return 0;
        return victim - base;
    }

    // The generation of the region containing `victim`, or the latest
    // generation when no remembered region contains it.
    inline uint64_t boehm_alloc_region_gen_for(uintptr_t victim) {
        uintptr_t base = 0;
        uint64_t gen = 0;
        if (boehm_alloc_region_lookup(victim, base, gen)) return gen;
        return g_boehm_region_gen.load(std::memory_order_acquire);
    }

    // Find the first victim that is a plausible pointer INSIDE any remembered
    // bump region -- the region-based victim identification used when the
    // caller ring has evicted the entry (the victim is still a
    // MetadataCalloc allocation; only its caller is gone). Returns 0 when no
    // victim is in a remembered region.
    inline uintptr_t boehm_alloc_region_find_victim(const uintptr_t* victims, size_t nvictims) {
        if (!victims || !nvictims) return 0;
        for (size_t v = 0; v < nvictims; ++v) {
            uintptr_t base = 0;
            uint64_t gen = 0;
            if (boehm_alloc_region_lookup(victims[v], base, gen)) return victims[v];
        }
        return 0;
    }

    // Format the one-line answer into `out`:
    //   "boehm-alloc match: victim=0x.. offset=0x.. (alloc#~<gen>) caller=GameAssembly+0x.. ours=N size=0x.. match=exact|inside|near"
    //   "boehm-alloc match: victim=0x.. offset=0x.. (alloc#~<gen>) caller=evicted match=region"
    // or "boehm-alloc match: no match (allocs=N regions=M)". `offset` is the bump-derived `when`
    // (victim - containing-region base) and `alloc#~<gen>` that region's
    // monotonic generation proxy; `caller` is the ring's "by whom", printed
    // only when the ring still holds the entry (else "evicted"), with the
    // entry's mod-initiated bit and allocation size. `module_base` (0 =
    // unavailable) makes the caller RVA legible ("GameAssembly+0x.."), else it
    // is printed raw ("0x.."). POD-only, allocation-free; the caller chooses
    // the sink (crash_probe::emit / logger::warn). Runs ONLY on the
    // crash/skip path, never on the hot record path.
    inline void boehm_alloc_ring_format_match(const uintptr_t* victims, size_t nvictims,
                                              uintptr_t module_base, char* out, size_t cap) {
        if (!out || cap < 2) return;
        uintptr_t victim = 0, caller = 0;
        bool ours = false;
        uint32_t alloc_size = 0, match_kind = kBoehmMatchNear;
        // 1. "by whom": the ring is the only store of the caller.
        const bool ring_hit =
            boehm_alloc_ring_find(victims, nvictims, victim, caller, ours, alloc_size, match_kind);
        // 2. If the ring evicted the entry, identify the victim from the bump
        //    region history so its `when` (offset) is still answerable from
        //    the address alone.
        if (!ring_hit) {
            victim = boehm_alloc_region_find_victim(victims, nvictims);
            if (!victim) {
                // Eviction counters: ring head vs ring size separates "evicted"
                // (head >> 262144) from "born before the listener installed"
                // (head small) on the next live no-match.
                std::snprintf(out, cap,
                    "boehm-alloc match: no match (allocs=%llu regions=%llu)",
                    static_cast<unsigned long long>(
                        g_boehm_alloc_ring_head.load(std::memory_order_relaxed)),
                    static_cast<unsigned long long>(
                        g_boehm_region_gen.load(std::memory_order_relaxed)));
                return;
            }
        }
        // 3. Bump-derived `when` (always): offset into the containing region
        //    + that region's monotonic generation as the alloc_seq proxy.
        const uintptr_t offset = boehm_alloc_offset_from_base(victim);
        const uint64_t gen = boehm_alloc_region_gen_for(victim);
        const char* match_label = !ring_hit ? "region"
                                : (match_kind == kBoehmMatchExact) ? "exact"
                                : (match_kind == kBoehmMatchInside) ? "inside" : "near";
        // 4. `by whom` (ring-gated): the symbolized caller, or "evicted".
        if (ring_hit && module_base && caller >= module_base) {
            std::snprintf(out, cap,
                "boehm-alloc match: victim=0x%llX offset=0x%llX (alloc#~%llu) caller=GameAssembly+0x%llX ours=%u size=0x%X match=%s",
                static_cast<unsigned long long>(victim),
                static_cast<unsigned long long>(offset),
                static_cast<unsigned long long>(gen),
                static_cast<unsigned long long>(caller - module_base),
                ours ? 1u : 0u,
                static_cast<unsigned int>(alloc_size),
                match_label);
        } else if (ring_hit) {
            std::snprintf(out, cap,
                "boehm-alloc match: victim=0x%llX offset=0x%llX (alloc#~%llu) caller=0x%llX ours=%u size=0x%X match=%s",
                static_cast<unsigned long long>(victim),
                static_cast<unsigned long long>(offset),
                static_cast<unsigned long long>(gen),
                static_cast<unsigned long long>(caller),
                ours ? 1u : 0u,
                static_cast<unsigned int>(alloc_size),
                match_label);
        } else {
            std::snprintf(out, cap,
                "boehm-alloc match: victim=0x%llX offset=0x%llX (alloc#~%llu) caller=evicted match=%s",
                static_cast<unsigned long long>(victim),
                static_cast<unsigned long long>(offset),
                static_cast<unsigned long long>(gen),
                match_label);
        }
    }

} // namespace il2cpp
