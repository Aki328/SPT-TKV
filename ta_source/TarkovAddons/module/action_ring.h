#pragma once
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstddef>

// Rolling record of the last ~128 actions the DLL actually PERFORMED, dumped into
// the crash report so a crash can be checked against "was it (indirectly) us".
//
// WHY IT RECORDS ACTIONS, NOT TIMESTAMPS. The corruption under investigation is
// a WRITE of UTF-16 string bytes into an Il2CppClass field. A timestamp says
// nothing about that; the ring therefore records the mod's WRITES and its
// object collect/use actions (gchandle acquire/release, weak attach/pin) -- the
// set of things that could be the writer or the holder of a now-stale object.
// It deliberately does NOT record the per-read/per-memo-hit hot paths
// (get_field / try_read_field / resolve_class / resolve_field / resolve_method),
// because those run millions of times per frame and a contended atomic there
// tanks FPS without adding corruption signal. "Was it us" is then answered by
// reading the last lines before the fault, not by correlating a clock.
//
// FAULT-SAFE BY DESIGN. A fixed array of preallocated slots, a monotonic
// sequence number, and an atomic head index. record() formats into a slot's
// fixed buffer -- no allocation, no mutex, no I/O -- so it can run on any
// thread, including one that is about to fault. dump()/for_each_newest() are
// read-only: the caller decides the sink, and the crash path uses its own
// fault-safe `emit` (never logger, whose iostreams already faulted once -- see
// util/crash_probe.h) while the standalone dump() uses logger::warn.
//
// The per-slot `gen` word is a seqlock, the same publication protocol as the
// crash probe's ring: odd means a writer holds the slot, even means settled. A
// reader rejects any slot whose gen moved during the copy. (Two writers kSlots
// actions apart can still collide on one slot; the worst case is one garbled
// breadcrumb line, never a torn multi-field record, because the payload is a
// single fixed string.)
//
// `inline` on the globals is load-bearing, exactly as in util/crash_probe.h:
// this header is included from several TUs (il2cpp/il2utils.h,
// il2cpp/gchandle.h, il2cpp/Il2CppObjectInstance.h, util/crash_probe.h) and a
// plain namespace-scope object would emit a definition per TU and fail the link.

namespace logger {
    void warn(const char* msg);
    void debug(const char* msg);
}  // forward decls; keeps this a leaf

namespace action_ring {
    constexpr int kSlots = 128;  // a raid-load burst must survive until the crash report reads it
    constexpr int kText = 160;   // "<seq> e<epoch> <what> <name> obj=0x.. extra=0x.." with room to spare
    constexpr int kMaxEpochs = 16; // per-world-epoch snapshots, a ring over the recent boundaries

    struct Slot {
        // Seqlock generation: odd while a writer holds the slot, even when
        // settled. The reader rejects a snapshot when gen moved during the copy.
        std::atomic<uint32_t> gen{ 0 };
        // Monotonic action sequence; 0 = empty. Written under `gen`, so it is a
        // plain field (guarded by gen) rather than an atomic of its own.
        uint32_t seq = 0;
        // The world epoch this action was recorded in (the ring's own view,
        // bumped by note_world_epoch on each load boundary). Written under `gen`.
        uint32_t epoch = 0;
        // Raw action, formatted only at DUMP time (not record time) so the hot
        // record path is a few guarded stores, never an snprintf. `what`/`method`
        // are string literals (process-lifetime), so the raw pointer is stable.
        const char* what = nullptr;
        // Optional second literal (the field name via record_named), appended to
        // `what` at dump time so a set_field record names the field it wrote.
        const char* name = nullptr;
        uintptr_t a = 0;       // obj
        uintptr_t b = 0;       // extra (record) or klass (record_call)
        bool is_call = false;
    };

    // Per-world-epoch snapshot: the action-sequence range that belonged to one
    // load boundary. `epoch` is the ring's own monotonically-bumped epoch (kept
    // in lockstep with game_state::world_epoch because note_world_epoch() is
    // called from bump_world_epoch()); start_seq is the first action of that
    // epoch and end_seq the last (0 while the epoch is still open).
    // dump()/for_each_newest() use it to say which actions belong to the most
    // recent load boundary.
    struct EpochSnapshot {
        uint32_t epoch = 0;
        uint32_t start_seq = 0;
        uint32_t end_seq = 0;
    };

    inline std::atomic<uint32_t> g_seq{ 0 };
    inline Slot g_slots[kSlots]{};

    // The ring's own view of the world epoch, bumped once per load boundary by
    // note_world_epoch(). Starts at 0, with the first snapshot open from seq 1.
    inline std::atomic<uint32_t> g_epoch{ 0 };
    inline EpochSnapshot g_epochs[kMaxEpochs] = { EpochSnapshot{0, 1, 0} };

    // Config gate, wired once by the runtime (util/crash_probe.h install) to
    // ::debug_gate; null means OFF. A function pointer keeps this header a leaf
    // (no filesystem/fstream), so the ring is opt-in via TA_ACTION_RING=1.
    inline bool (*g_enabled_fn)(const char*) = nullptr;
    // Wired by crash_probe::install to logger::debug(const char*); null means no
    // live log sink. A function pointer (not a direct logger call) keeps this
    // header a leaf so the standalone-harness stubs do not need the new overload.
    inline void (*g_log_fn)(const char*) = nullptr;

    // Called once per world boundary (game_state::bump_world_epoch). Closes the
    // current epoch's action range at the current sequence number and opens a
    // new one. Best-effort like record(): racing a concurrent record() may
    // re-assign one breadcrumb line to the neighbouring epoch, never tear a slot.
    inline void note_world_epoch() {
        const uint32_t boundary = g_seq.load(std::memory_order_acquire);
        const uint32_t prev = g_epoch.load(std::memory_order_relaxed);
        EpochSnapshot& p = g_epochs[prev % static_cast<uint32_t>(kMaxEpochs)];
        if (p.epoch == prev) p.end_seq = boundary;
        const uint32_t next = prev + 1u;
        EpochSnapshot& n = g_epochs[next % static_cast<uint32_t>(kMaxEpochs)];
        n = EpochSnapshot{ next, boundary + 1u, 0u };
        g_epoch.store(next, std::memory_order_release);
    }

    inline bool enabled() {
        static const bool on = g_enabled_fn != nullptr && g_enabled_fn("TA_ACTION_RING");
        return on;
    }

    // Continuous per-operation DEBUG log, INDEPENDENT of enabled() so the
    // crash-time ring (TA_ACTION_RING=1) and the live per-frame log
    // (TA_DUMP_ACTIONS=1) are toggled separately. Uses the same wired function
    // pointer as enabled() so this header stays a leaf; null means OFF, and the
    // result is cached exactly like enabled(). Default off.
    inline bool log_enabled() {
        static const bool on = g_enabled_fn != nullptr && g_enabled_fn("TA_DUMP_ACTIONS");
        return on;
    }

    // Emit one operation as a DEBUG line, mirroring snapshot()'s text (minus the
    // seq/epoch the ring adds at dump time) so a live log line and a crash-dump
    // line read the same. log_enabled() is checked first, so the snprintf and the
    // logger call are absent on the disabled hot path; the bounded stack buffer
    // means no allocation even when enabled. `what`/`name` are process-lifetime
    // literals, exactly as in record_impl().
    inline void log_op(const char* what, const char* name, uintptr_t obj, uintptr_t extra, bool is_call) {
        if (!log_enabled()) return;
        char buf[192];
        std::snprintf(buf, sizeof(buf), "action-ring %s%s%s%s obj=0x%llX %s=0x%llX",
                      is_call ? "call " : "",
                      what ? what : "?",
                      name ? " " : "",
                      name ? name : "",
                      static_cast<unsigned long long>(obj),
                      is_call ? "klass" : "extra",
                      static_cast<unsigned long long>(extra));
        if (g_log_fn) g_log_fn(buf);
    }

    // One seqlock claim+settle shared by record()/record_call()/record_named().
    // `what`/`name` must be string literals (process-lifetime): the slot stores
    // the raw pointer and formats the text at dump time, never at record time.
    inline void record_impl(const char* what, const char* name, uintptr_t obj, uintptr_t extra, bool is_call) {
        const uint32_t seq = g_seq.fetch_add(1, std::memory_order_relaxed) + 1;
        Slot& s = g_slots[seq % static_cast<uint32_t>(kSlots)];
        s.gen.fetch_add(1, std::memory_order_relaxed);   // -> odd: claim the slot
        s.seq = seq;
        s.epoch = g_epoch.load(std::memory_order_relaxed);
        s.what = what;
        s.name = name;
        s.a = obj;
        s.b = extra;
        s.is_call = is_call;
        s.gen.fetch_add(1, std::memory_order_release);   // -> even: settle
    }

    // Record "<what> obj=0x.. extra=0x.." as raw fields; the text is formatted at
    // dump time. No allocation, no mutex, no snprintf on the hot path: one atomic
    // head fetch, a handful of guarded stores, and the seqlock settles the slot.
    inline void record(const char* what, uintptr_t obj, uintptr_t extra) {
        log_op(what, nullptr, obj, extra, false);
        if (!enabled()) return;
        record_impl(what, nullptr, obj, extra, false);
    }

    // Record "<what> <name> obj=0x.. extra=0x.." -- the attributed form used by
    // set_field, where the field name is already in scope and is what makes a
    // record attributable. Same claim+seqlock tail as record().
    inline void record_named(const char* what, const char* name, uintptr_t obj, uintptr_t extra) {
        log_op(what, name, obj, extra, false);
        if (!enabled()) return;
        record_impl(what, name, obj, extra, false);
    }

    // An object PASS to managed code: the caller is about to hand a raw
    // (un-pinned) Il2CppObject* to the game (call_or / call_or_void / invoke).
    // The lead's corruption theory is the READ side -- a recycled object slot
    // now holds a game URL/JSON Il2CppString, our liveness check false-positives,
    // and we pass it to the game, which reads the recycled slot. This records the
    // exact hand-off with the object AND its (fault-safely read) live klass, so a
    // crash report can see that the object we passed had already been re-typed.
    // Same claim+seqlock tail as record(); the format labels the second pointer
    // `klass` rather than `extra` because that is the question the report asks.
    inline void record_call(const char* method, uintptr_t obj, uintptr_t klass) {
        log_op(method, nullptr, obj, klass, true);
        if (!enabled()) return;
        record_impl(method, nullptr, obj, klass, true);
    }

    // The newest sequence number written so far, or 0 when nothing has.
    inline uint32_t newest() {
        return g_seq.load(std::memory_order_acquire);
    }

    // A consistent formatted copy of one slot, or false. The seqlock read is the
    // four steps (read gen, reject odd; check seq; copy the raw fields; re-read
    // gen and seq); the snprintf runs AFTER the copy so it is off the hot path.
    inline bool snapshot(uint32_t seq, char* out, size_t cap) {
        Slot& s = g_slots[seq % static_cast<uint32_t>(kSlots)];
        const uint32_t g0 = s.gen.load(std::memory_order_acquire);
        if (g0 & 1u) return false;
        if (s.seq != seq) return false;
        const char* what = s.what;
        const char* name = s.name;
        const uintptr_t a = s.a;
        const uintptr_t b = s.b;
        const bool is_call = s.is_call;
        const uint32_t epoch = s.epoch;
        if (s.gen.load(std::memory_order_acquire) != g0) return false;
        if (s.seq != seq) return false;
        std::snprintf(out, cap, "%u e%u %s%s%s%s obj=0x%llX %s=0x%llX",
                      static_cast<unsigned int>(seq),
                      static_cast<unsigned int>(epoch),
                      is_call ? "call " : "",
                      what ? what : "?",
                      name ? " " : "",
                      name ? name : "",
                      static_cast<unsigned long long>(a),
                      is_call ? "klass" : "extra",
                      static_cast<unsigned long long>(b));
        return true;
    }

    // Call `sink(seq, text)` for each live slot, newest first. Read-only: the
    // caller supplies the sink (logger::warn for a standalone dump, or the crash
    // probe's fault-safe `emit` on the report path). A world-boundary header is
    // emitted first so the actions that follow can be attributed to the load
    // they ran in.
    template <typename Fn>
    inline void for_each_newest(Fn&& sink) {
        char buf[kText];
        const uint32_t newest = g_seq.load(std::memory_order_acquire);
        if (newest == 0) return;
        // Name the most recent world boundary first: the open snapshot maps the
        // current epoch to its [start_seq, newest] action range.
        {
            const uint32_t epoch = g_epoch.load(std::memory_order_acquire);
            const EpochSnapshot& snap = g_epochs[epoch % static_cast<uint32_t>(kMaxEpochs)];
            if (snap.epoch == epoch) {
                const uint32_t end = snap.end_seq ? snap.end_seq : newest;
                std::snprintf(buf, sizeof(buf), "world-epoch %u: actions %u..%u",
                              static_cast<unsigned int>(epoch),
                              static_cast<unsigned int>(snap.start_seq),
                              static_cast<unsigned int>(end));
                sink(0, buf);
            }
        }
        const uint32_t oldest = (newest > static_cast<uint32_t>(kSlots))
            ? (newest - static_cast<uint32_t>(kSlots) + 1u) : 1u;
        for (uint32_t seq = newest; seq != 0; --seq) {
            if (snapshot(seq, buf, sizeof(buf)))
                sink(seq, buf);
            if (seq <= oldest) break;
        }
    }

    // Standalone dump via logger::warn. The crash report path does NOT use this
    // (it iterates for_each_newest with its own `emit`); this exists for a
    // manual/debug invocation and for tests.
    inline void dump() {
        for_each_newest([](uint32_t, const char* text) {
            logger::warn(text);
        });
    }

    // -----------------------------------------------------------------------
    // Crash-time freed-slot match
    // -----------------------------------------------------------------------
    //
    // The ring records the mod's WRITES / object collect+use actions, but until
    // now nobody compared them against the crash victims: a freed-type fault
    // names the freed object/class slot in a register, and this scan answers
    // "did we touch the object that got freed, or did the game free it
    // independently?". It runs ONLY on the crash/skip path -- never on the hot
    // record path -- and is allocation-free, lock-free, and seqlock-guarded
    // exactly like snapshot(). Bounded to kScanRecords (== kSlots, the whole
    // ring) so it is O(1) in the ring, regardless of how many actions the
    // session recorded.
    constexpr uintptr_t kMatchDelta = 0x1000;   // 4 KB: a field read/write of an object whose base we recorded
    constexpr int kScanRecords = 128;           // the whole ring (kSlots); the O(1) bound

    struct Match {
        uintptr_t victim = 0;      // the victim address this match is against
        uintptr_t seen = 0;        // the recorded obj/extra value that matched
        uint32_t seq = 0;
        uint32_t ago = 0;          // records NEWER than this one (0 = the newest record)
        const char* what = nullptr;  // the action tag (process-lifetime literal)
        const char* name = nullptr;  // optional field name (record_named), else null
        bool is_call = false;
    };

    // A canonical user-space pointer: excludes 0, small integers (a field OFFSET
    // recorded as `extra` by set_field/try_write_field), and the non-canonical
    // gap. Both the victim and the recorded value must pass this before they are
    // compared, so a small fault address (e.g. case 6's 0x4C) can never match a
    // recorded field offset (also a small integer) -- the match is only ever
    // between two real pointers. Same bound as first_caller's pre-filter and the
    // type-clobber tripwire's canonical test.
    inline bool plausible_ptr(uintptr_t v) {
        return v >= 0x10000 && v < 0x0000800000000000ull;
    }

    // Newest-first scan for a recorded obj (a) / extra-or-klass (b) within
    // kMatchDelta of any victim. Fills `out` with the FIRST (newest) match and
    // returns true, or returns false when nothing matched. Seqlock-guarded like
    // snapshot(): a slot mid-write is skipped, never torn. A recorded value is
    // only considered when it is a plausible pointer, so `extra` field offsets
    // are never matched against a victim.
    inline bool find_match(const uintptr_t* victims, size_t nvictims, Match& out) {
        if (!victims || !nvictims) return false;
        const uint32_t newest = g_seq.load(std::memory_order_acquire);
        if (newest == 0) return false;
        uint32_t ago = 0;
        for (uint32_t seq = newest; seq != 0; --seq, ++ago) {
            if (ago >= static_cast<uint32_t>(kScanRecords)) break;
            Slot& s = g_slots[seq % static_cast<uint32_t>(kSlots)];
            const uint32_t g0 = s.gen.load(std::memory_order_acquire);
            if (g0 & 1u) continue;          // writer in flight
            if (s.seq != seq) continue;      // already recycled
            const uintptr_t a = s.a;
            const uintptr_t b = s.b;
            const bool call = s.is_call;
            const char* what = s.what;
            const char* name = s.name;
            if (s.gen.load(std::memory_order_acquire) != g0) continue; // tore mid-copy
            if (s.seq != seq) continue;
            for (size_t i = 0; i < nvictims; ++i) {
                const uintptr_t v = victims[i];
                if (!plausible_ptr(v)) continue;
                if (plausible_ptr(a) && (a >= v ? a - v : v - a) <= kMatchDelta) {
                    out.victim = v; out.seen = a; out.seq = seq; out.ago = ago;
                    out.what = what; out.name = name; out.is_call = call;
                    return true;
                }
                if (plausible_ptr(b) && (b >= v ? b - v : v - b) <= kMatchDelta) {
                    out.victim = v; out.seen = b; out.seq = seq; out.ago = ago;
                    out.what = what; out.name = name; out.is_call = call;
                    return true;
                }
            }
        }
        return false;
    }

    // Format the one-line answer into `out`:
    //   "action-ring match: match=exact victim=0x.. seen-as=0x.. delta=0 tag=<what> (N records ago)"
    //   "action-ring match: match=proximity victim=0x.. seen-as=0x.. delta=+0xC0 tag=<what> (N records ago)"
    // or "action-ring match: no match". POD-only, allocation-free; the caller
    // chooses the sink (crash_probe::emit, or logger::warn). The tag is the
    // same "<what>[ <name>]" spelling snapshot() uses (with the "call " prefix
    // for record_call), capped so "(N records ago)" is never truncated away.
    inline void format_match(const uintptr_t* victims, size_t nvictims, char* out, size_t cap) {
        if (!out || cap < 2) return;
        Match m{};
        if (!find_match(victims, nvictims, m)) {
            std::snprintf(out, cap, "action-ring match: no match");
            return;
        }
        char tag[96];
        std::snprintf(tag, sizeof(tag), "%s%s%s%s",
                      m.is_call ? "call " : "",
                      m.what ? m.what : "?",
                      m.name ? " " : "",
                      m.name ? m.name : "");
        // A proximity hit (like a +0xC0 neighbour gch.release) must never read as
        // if the mod released the victim class itself (2026-12-16 pid 18500).
        const bool exact = (m.seen == m.victim);
        const long long delta = exact ? 0LL
            : (m.seen > m.victim ? static_cast<long long>(m.seen - m.victim)
                                 : -static_cast<long long>(m.victim - m.seen));
        std::snprintf(out, cap,
                      "action-ring match: %s victim=0x%llX seen-as=0x%llX delta=%+lld tag=%.*s (%u records ago)",
                      exact ? "match=exact" : "match=proximity",
                      static_cast<unsigned long long>(m.victim),
                      static_cast<unsigned long long>(m.seen),
                      delta,
                      80, tag,
                      static_cast<unsigned int>(m.ago));
    }
} // namespace action_ring
