#pragma once
#include <string>
#include <string_view>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <locale>
#include <format>
#include <source_location>
#include "../il2cpp/Il2CppObjectInstance.h"
#include "../il2cpp/il2utils.h"
#include "../il2cpp/exports.h"
#include "../util/logger.h"
#include "../il2cpp/unity.h"
#include "../il2cpp/gc_stats.h"
#include "eft_api.h"
#include "movement_speed_guard.h"
#include "motion_nan_guard.h"
#include "sc_position_guard.h"
#include "transform_position_guard.h"
#include "transform_local_position_guard.h"
#include "types_inflation_guard.h"
#include "spt_bugfixes.h"
#include "spt_cutscene_matchmaker_patches.h"
#include "spt_timeline_patches.h"
#include "spt_cutscene_action_patches.h"
#include "spt_final_mission_director.h"
#include "spt_tripwire_patches.h"
#include "spt_cutscene_skip_patches.h"
#include "spt_loot_container_patch.h"
#include "spt_electrical_cabinet_patch.h"
#include "spt_loader.h"
#include "game_enums.h"
#include "constants.h"
#include "eft_camera.h"   // refresh_camera_cache_on_main_thread (camera cache, always-on)
#include "../util/globals.h"
#include "../util/tracy_bridge.h"
#include "hotkeys.h"

namespace always_on {
    inline Il2CppImage* assembly_csharp;

    using display_location_sig = bool (*)(Il2CppObject*, Il2CppObject*);
    inline display_location_sig o_display_location = nullptr;

    using try_get_location_sig = bool (*)(Il2CppObject*, Il2CppString*, Il2CppObject**);
    inline try_get_location_sig o_try_get_location = nullptr;

    using try_get_location_by_id_sig = bool (*)(Il2CppObject*, Il2CppString*, Il2CppObject**);
    inline try_get_location_by_id_sig o_try_get_location_by_id = nullptr;

    using transit_sig = Il2CppObject* (*)(Il2CppObject*, Il2CppObject*, int, Il2CppString*, Il2CppObject*,
        Il2CppObject*);
    inline transit_sig o_transit = nullptr;

    using local_raid_started_sig = Il2CppObject* (*)(Il2CppObject*, Il2CppObject*);
    inline local_raid_started_sig o_local_raid_started = nullptr;

    using async_state_machine_move_next_sig = void* (*)(void* state_machine);
    inline async_state_machine_move_next_sig o_on_ready_to_start_matching_async = nullptr;
    inline async_state_machine_move_next_sig o_local_game_create = nullptr;
    inline async_state_machine_move_next_sig o_local_game_matching = nullptr;
    inline async_state_machine_move_next_sig o_start_online_transit_matching = nullptr;
    inline async_state_machine_move_next_sig o_await_game_over_save_status_move_next = nullptr;
    inline async_state_machine_move_next_sig o_show_transit_save_wait_screen_move_next = nullptr;
    inline async_state_machine_move_next_sig o_on_game_end_move_next = nullptr;
    inline async_state_machine_move_next_sig o_comeback_to_main_menu_move_next = nullptr;
    inline async_state_machine_move_next_sig o_prepare_game_job_move_next = nullptr;
    inline async_state_machine_move_next_sig o_run_move_next = nullptr;

    // get_bots_controller_sig / on_ep_interaction_sig and the
    // hk_transit_point_move_next hook body were moved to
    // module/always_on_deprecated.h (archive, not compiled, not included).
    // They were never hooked or called. Read the comments there before
    // re-attempting any of it -- the reasoning behind abandoning them is
    // worth more than the code.

    using bool_from_object_sig = bool (*)(Il2CppObject*);
    inline bool_from_object_sig o_ta_is_local_transit_hop = nullptr;
    inline bool_from_object_sig o_rs_need_to_go_online_in_pve = nullptr;
    inline bool_from_object_sig o_rs_need_to_go_offline_in_pve = nullptr;

    using apply_game_over_save_status_sig = void (*)(Il2CppObject*, Il2CppObject*);
    inline apply_game_over_save_status_sig o_apply_game_over_save_status = nullptr;

    using fail_game_over_save_status_sig = void (*)(Il2CppObject*, Il2CppString*);
    inline fail_game_over_save_status_sig o_fail_game_over_save_status = nullptr;

    using set_game_type_sig = void (*)(Il2CppObject*, int);
    inline set_game_type_sig o_set_game_type = nullptr;

    using handle_pve_server_mode_block_sig = void (*)(Il2CppObject*, int);
    inline handle_pve_server_mode_block_sig o_handle_pve_server_mode_block = nullptr;

    // ---- transit save-status diagnostics helpers (used by the hooks below) ----
    inline il2cpp::gchandle_owner g_last_ta;

    // resolve_sm_class: finds TarkovApplication's nested async state-machine class
    // (e.g. "<AwaitGameOverSaveStatusAsync>d__169") by name substring. An exact
    // class name disambiguates overloaded methods such as OnGameEnd.
    inline const Il2CppClass* resolve_sm_class(const char* method_name,
        const char* exact_class_name = nullptr) {
        const Il2CppClass* ta_class = il2utils::resolve_class(assembly_csharp, "EFT", "TarkovApplication");
        if (!ta_class) return nullptr;
        // Observe-only: never force Class::Init (its recursive parent walk faults
        // on a GC-freed -1 parent mid-raid). nestedTypes is built lazily by the
        // iterator, which is safe to walk without initialising.
        if (!il2cpp::il2cpp_class_initialized(ta_class)) return nullptr;
        // Unity 6 creates nestedTypes lazily; only the exported iterator is
        // allowed to materialize and walk that cache.
        if (exact_class_name)
        {
            void* exact_iter = nullptr;
            Il2CppClass* exact_nested = nullptr;
            while ((exact_nested = il2cpp::il2cpp_class_get_nested_types(
                        const_cast<Il2CppClass*>(ta_class), &exact_iter)) != nullptr) {
                if (exact_nested->name && std::strcmp(exact_nested->name, exact_class_name) == 0)
                    return exact_nested;
            }
            return nullptr;
        }
        // Exact "<Method>d__" first: a loose substring would match siblings such as
        // <RunCharacterSelectionFlow>d__142 when resolving "Run".
        const std::string exact_name = std::string("<") + method_name + ">d__";
        void* iter = nullptr;
        Il2CppClass* nested = nullptr;
        while ((nested = il2cpp::il2cpp_class_get_nested_types(
                    const_cast<Il2CppClass*>(ta_class), &iter)) != nullptr) {
            if (!nested || !nested->name) continue;
            if (std::string(nested->name).find(exact_name) != std::string::npos)
                return nested;
        }
        iter = nullptr;
        while ((nested = il2cpp::il2cpp_class_get_nested_types(
                    const_cast<Il2CppClass*>(ta_class), &iter)) != nullptr) {
            if (!nested || !nested->name) continue;
            std::string nested_name(nested->name);
            if (nested_name.find(method_name) != std::string::npos && nested_name.find("d__") != std::string::npos)
                return nested;
        }
        return nullptr;
    }

    // Guarded field read from a possibly-unmapped address (offset may be negative).
    //
    // The zone is on the TEMPLATE, not on a call site, so all 35 of its call
    // sites share one bucket. That is the point: the 2026-10-01 profile measured
    // eft_api::is_readable_address at 78.0 s over 680,325 calls -- 14.35% of the
    // session, and pure self time, so it was genuinely 114 us per VirtualQuery
    // rather than a preemption artifact. What the profile could not say is which
    // readers drove those 680,325 calls. This splits them into guarded field
    // reads versus the string path versus everything else, at the cost of one
    // zone, without a zone per call site.
    template <typename T>
    inline bool read_guarded(const void* base, const intptr_t offset, T& out) {
        TA_ZONE_N("always_on::read_guarded");
        if (base == nullptr) return false;
        const auto* address = static_cast<const uint8_t*>(base) + offset;
        if (!eft_api::is_readable_address(address, sizeof(T))) return false;
        out = *reinterpret_cast<const T*>(address);
        return true;
    }

    inline std::string safe_string(const Il2CppString* string) {
        if (string == nullptr || !eft_api::is_readable_address(string, sizeof(Il2CppString))) return {};
        const int length = string->length;
        if (length <= 0 || length > 512) return {};
        if (!eft_api::is_readable_address(string->chars, static_cast<size_t>(length) * sizeof(wchar_t)))
            return {};
        return il2utils::conv_string(string);
    }

    // Class name of a live object, without dereferencing anything unverified.
    inline std::string safe_class_name(const Il2CppObject* object) {
        if (object == nullptr || !eft_api::is_readable_address(object, sizeof(Il2CppObject))) return {};
        const Il2CppClass* klass = object->klass;
        if (klass == nullptr || !eft_api::is_readable_address(klass, sizeof(Il2CppClass))) return {};
        if (klass->name == nullptr || !eft_api::is_readable_address(klass->name, 8)) return {};
        std::string name = klass->namespaze != nullptr && eft_api::is_readable_address(klass->namespaze, 8)
            ? std::string(klass->namespaze) + "."
            : std::string();
        name += klass->name;
        return name;
    }

    inline const Il2CppClass* ta_klass() {
        static const Il2CppClass* cached = nullptr;
        if (cached == nullptr)
            cached = il2utils::resolve_class(assembly_csharp, "EFT", "TarkovApplication");
        return cached;
    }

    // ta_is_valid: TarkovApplication-instance check that never dereferences an
    // untrusted klass pointer (the old `ta->klass` guard AV'd on a bogus ta).
    inline bool ta_is_valid(Il2CppObject* ta) {
        const Il2CppClass* klass = ta_klass();
        if (klass == nullptr) return false;
        if (ta == nullptr || !eft_api::is_readable_address(ta, sizeof(Il2CppObject))) return false;
        return ta->klass == klass;
    }

    // Reacquire the cached TarkovApplication (g_last_ta) when it is no longer valid.
    //
    // g_last_ta is written by the MoveNext hooks and the transit/local-raid-started
    // hooks as each new state machine validates its <>4__this. The pointer is now
    // PINNED (il2cpp::gchandle_owner), so the Unity 6 GC cannot collect the cached
    // application out from under us -- the is_live_object re-acquire that used to
    // sit here is no longer reachable, and what remains is a defensive identity
    // check (ta_is_valid) plus a drop of a pointer that no longer names a
    // TarkovApplication. One-shot log: a recovery, not a per-frame event.
    inline Il2CppObject* live_last_ta() {
        if (!g_last_ta) return nullptr;
        if (ta_is_valid(g_last_ta)) return g_last_ta;
        static bool logged = false;
        if (!logged) {
            logged = true;
            logger::info("liveness: always_on dropping cached TarkovApplication "
                         "(g_last_ta not a valid TarkovApplication)");
        }
        g_last_ta = nullptr;
        return nullptr;
    }

    // MoveNext receives a pointer to the raw state-machine struct (verified in the
    // d__239 disassembly: <>1__state @0x0, <>4__this @0x20), so the struct has no
    // object header and Il2CppObjectInstance's klass auto-detect cannot be used here.
    // The OnGameEnd crash showed the field reads landing one object header (0x10) off,
    // so the base is detected per call instead of trusted: probe a small window of
    // candidate bases and keep the one whose <>4__this reads a live `owner_klass`
    // instance. Field offsets are then used as returned by resolve_field.
    struct sm_view
    {
        void* base = nullptr;          // raw struct base whose field offsets line up
        Il2CppObject* owner = nullptr; // validated <>4__this
        bool ok() const;
    };

    inline void* resolve_sm_base(const Il2CppClass* sm_klass, void* sm, const Il2CppClass* owner_klass) {
        if (sm_klass == nullptr || sm == nullptr || owner_klass == nullptr) return nullptr;
        FieldInfo* this_field = il2utils::resolve_field(sm_klass, "<>4__this");
        if (this_field == nullptr) return nullptr;

        static constexpr intptr_t kDeltas[] = {0, -0x10, 0x10, -0x8, 0x8, -0x20, 0x20};
        for (const intptr_t delta : kDeltas)
        {
            Il2CppObject* candidate_owner = nullptr;
            if (!read_guarded(sm, delta + this_field->offset, candidate_owner)) continue;
            if (candidate_owner == nullptr || !eft_api::is_readable_address(candidate_owner, sizeof(Il2CppObject))) continue;
            if (candidate_owner->klass == owner_klass) return static_cast<uint8_t*>(sm) + delta;
        }
        return nullptr;
    }

    inline sm_view make_sm_view(const Il2CppClass* sm_klass, void* sm, const Il2CppClass* owner_klass) {
    // Zoned separately from the hook entry because THIS is the per-iteration work:
    // resolve_sm_base() probes a window of candidate bases looking for the one whose
    // <>4__this reads a live owner, then two guarded field reads follow. It is the
    // AV-sensitive part of the transit path -- the one the OnGameEnd crash investigation
    // was about -- and it was completely invisible. A zone on the hook entry alone would
    // show the boundary cost and not this.
        TA_ZONE_N("always_on::make_sm_view");        sm_view view;
        view.base = resolve_sm_base(sm_klass, sm, owner_klass);
        if (view.base == nullptr) return view;
        FieldInfo* this_field = il2utils::resolve_field(sm_klass, "<>4__this");
        if (this_field != nullptr)
            read_guarded(view.base, this_field->offset, view.owner);
        return view;
    }

    // One-shot layout dump: reports the chosen base/offsets and the raw qwords around
    // the received pointer, so a future log alone can confirm which shift the runtime used.
    inline void log_sm_shape(const char* tag, const Il2CppClass* sm_klass, const void* sm, const sm_view& view) {
        FieldInfo* state_field = sm_klass ? il2utils::resolve_field(sm_klass, "<>1__state") : nullptr;
        FieldInfo* this_field = sm_klass ? il2utils::resolve_field(sm_klass, "<>4__this") : nullptr;
        const intptr_t delta = view.ok()
            ? static_cast<intptr_t>(reinterpret_cast<uintptr_t>(view.base) - reinterpret_cast<uintptr_t>(sm))
            : 0;
        logger::debug(
            "[transitdbg] {} shape: sm=0x{:x} base=0x{:x} delta={:+} off_state=0x{:x} off_this=0x{:x} owner=0x{:x}",
            tag, reinterpret_cast<uintptr_t>(sm), reinterpret_cast<uintptr_t>(view.base), delta,
            state_field ? state_field->offset : -1, this_field ? this_field->offset : -1,
            reinterpret_cast<uintptr_t>(view.owner));
        for (intptr_t offset = -0x20; offset <= 0x78; offset += 8)
        {
            uint64_t qword = 0;
            if (read_guarded(sm, offset, qword)) { }
        }
    }

    // Field accessors take the RESOLVED base from make_sm_view, never the raw sm.
    inline int sm_state(const Il2CppClass* sm_klass, const void* sm_base) {
        if (sm_klass == nullptr || sm_base == nullptr) return -9999;
        FieldInfo* state_field = il2utils::resolve_field(sm_klass, "<>1__state");
        if (state_field == nullptr) return -9999;
        int state = -9999;
        read_guarded(sm_base, state_field->offset, state);
        return state;
    }

    // Shared prologue for the six MoveNext hooks. All six opened with the same
    // five steps -- resolve the state machine class once, dump its layout once,
    // warn if the base did not resolve, read the enter state, publish the owner
    // to g_last_ta -- and a fix to any of them (a new guard, a different warn
    // wording) had to be made six times, or silently applied to five.
    //
    // The per-hook `static sm_klass` / `logged_shape` state stays with the
    // CALLER: those statics are per-hook by design (each machine logs its own
    // shape exactly once), so they are passed in rather than made static here.
    //
    // WHY THESE HOOKS ARE ZONED, stated once. Each of the six MoveNext hooks is a
    // per-ITERATION boundary, not a per-frame one: the TarkovApplication state
    // machine yields and resumes many times inside a single frame, and during a
    // transit it can spin. Nothing in the profile could say how often any of these
    // six fire or what they cost, which is why the 1,688-lines-per-minute
    // transitdbg flood had to be diagnosed by reading the log by hand.
    //
    // And why they are CHEAP in normal play, bounded in a transit: every per-call
    // read goes through always_on::read_guarded, which sm_state() calls once per
    // iteration, and that measured 21 calls/min in the 20-minute capture -- so the
    // hooks themselves were near-idle outside a transit.
    struct sm_hook_ctx {
        const Il2CppClass* sm_klass = nullptr;
        bool logged_shape = false;
    };

    // Per-hook transition-dedupe state. Kept separate from sm_hook_ctx because
    // three of the six hooks track transitions (Run, StartOnlineTransitMatching,
    // PrepareGameJob) and three do not, so making it unconditional would give
    // every hook three unused statics. -9999 is the same sentinel sm_state()
    // returns when it cannot read, so a first call always logs.
    struct sm_transition_state {
        int last_enter = -9999;
        int last_exit = -9999;
        uint32_t repeat = 0;
    };

    inline sm_view begin_move_next(const char* tag, sm_hook_ctx& ctx, void* sm, int& state,
        const char* exact_state_machine_name = nullptr) {
        if (ctx.sm_klass == nullptr) ctx.sm_klass = resolve_sm_class(tag, exact_state_machine_name);
        const sm_view view = make_sm_view(ctx.sm_klass, sm, ta_klass());
        if (!ctx.logged_shape)
        {
            ctx.logged_shape = true;
            log_sm_shape(tag, ctx.sm_klass, sm, view);
        }
        if (!view.ok())
        {
            // Rate-latch per tag, same 1s GetTickCount64 hash-slot pattern as
            // dump_ta_state: logger::warn writes and flushes per line, and a
            // state-machine base that will not resolve can spin at MoveNext
            // frequency, so the std::format below must build its string at most
            // once per tag per second rather than once per failed iteration.
            // The format content is byte-identical to the previously unguarded
            // line; `tag` is a string literal at every call site, so a small
            // hash is enough and the benign race a second thread can cause is
            // at most one extra warn.
            static ULONGLONG s_last_warn[8]{};
            const size_t slot = (reinterpret_cast<uintptr_t>(tag) >> 4) & 7u;
            const ULONGLONG now_ms = GetTickCount64();
            if (s_last_warn[slot] == 0 || now_ms - s_last_warn[slot] >= 1000)
            {
                s_last_warn[slot] = now_ms;
                logger::warn(std::format("[transitdbg] {}: state machine base not resolved (sm=0x{:x})",
                    tag, reinterpret_cast<uintptr_t>(sm)));
            }
        }

        state = sm_state(ctx.sm_klass, view.base);
        if (view.owner != nullptr) g_last_ta = view.owner;
        return view;
    }

    // Shared epilogue: identical consecutive transitions repeat while the machine
    // spins, so the debug line is emitted on change, for the first three, and every
    // 200th. `state` is the value read before o_*_move_next; `exit_state` after.
    //
    // Returns whether the line was emitted, so a caller that wants to do MORE on
    // the same condition (hk_run_move_next dumps every awaiter field with it)
    // can gate that off the same decision rather than re-deriving it from
    // counters that have already been overwritten.
    inline bool log_move_next_transition(const char* tag, int state, int exit_state,
        int& last_enter, int& last_exit, uint32_t& repeat) {
        const bool same_as_last = state == last_enter && exit_state == last_exit;
        repeat = same_as_last ? repeat + 1 : 1;
        last_enter = state;
        last_exit = exit_state;
        const bool emit = !same_as_last || repeat <= 3 || repeat % 200 == 0;
        if (emit) logger::debug(
            "[transitdbg] {}.MoveNext enter state={} exit state={} (same transition x{})",
            tag, state, exit_state, repeat);
        return emit;
    }

    // The suspended awaiter fields use the compiled layout: <>u__1 TaskAwaiter, <>u__2
    // YieldAwaiter, <>u__3 TaskAwaiter<bool>. TaskAwaiter<T> is a single Task reference,
    // so the field payload read as a pointer is the awaited Task. m_stateFlags shows
    // whether that task ever completed: a completed task with no resumption points at the
    // continuation scheduler, a pending one at the awaited operation itself.
    inline void dump_pending_awaiter(const char* tag, const Il2CppClass* sm_klass, const void* sm_base,
        const std::initializer_list<const char*>& field_names = {"<>u__1", "<>u__3"}) {
        if (sm_klass == nullptr || sm_base == nullptr) return;
        for (const char* name : field_names)
        {
            FieldInfo* field = il2utils::resolve_field(sm_klass, name);
            if (field == nullptr) continue;
            Il2CppObject* task = nullptr;
            if (!read_guarded(sm_base, field->offset, task) || task == nullptr) continue;
            if (!eft_api::is_readable_address(task, sizeof(Il2CppObject))) continue;
            int state_flags = -1;
            FieldInfo* flags_field = il2utils::resolve_field(task->klass, "m_stateFlags");
            if (flags_field != nullptr) read_guarded(task, flags_field->offset, state_flags);
        }
    }

    // Generic variant for machines whose awaiter fields are unknown at compile time
    // (e.g. Run d__201, whose ISIL shows raw-offset stores): scans every <>u__ field and
    // prints the ones whose payload looks like a Task (has m_stateFlags). YieldAwaiter
    // fields are empty structs, so their garbage payload fails the m_stateFlags probe and
    // is skipped instead of being printed as a bogus task.
    inline void dump_all_awaiter_fields(const char* tag, const Il2CppClass* sm_klass, const void* sm_base) {
        if (sm_klass == nullptr || sm_base == nullptr) return;
        FieldInfo* fields = il2cpp::il2cpp_class_fields(sm_klass);
        if (fields == nullptr) return;
        for (uint16_t i = 0; i < sm_klass->field_count; i++)
        {
            const FieldInfo& field = fields[i];
            if (field.name == nullptr || !std::string_view(field.name).starts_with("<>u__")) continue;
            Il2CppObject* task = nullptr;
            if (!read_guarded(sm_base, field.offset, task) || task == nullptr) continue;
            if (!eft_api::is_readable_address(task, sizeof(Il2CppObject))) continue;
            FieldInfo* flags_field = task->klass != nullptr
                ? il2utils::resolve_field(task->klass, "m_stateFlags")
                : nullptr;
            if (flags_field == nullptr) continue;
            int state_flags = -1;
            read_guarded(task, flags_field->offset, state_flags);
        }
    }

    inline bool ta_save_status_received(Il2CppObject* ta) {
        if (!ta_is_valid(ta)) return false;
        FieldInfo* received_field =
            il2utils::resolve_field(ta->klass, "<GameOverSaveStatusReceived>k__BackingField");
        if (received_field == nullptr) return false;
        bool received = false;
        read_guarded(ta, received_field->offset, received);
        return received;
    }

    // dump_ta_state: prints the transit-critical TarkovApplication fields.
    // Offsets from dump.cs TarkovApplication: <CurrentTotalRaidNum>k__BackingField 0x1FC,
    // _transitionStatus 0x210 -- NOT "<TransitionStatus>k__BackingField", because
    // TransitionStatus is a hand-written property over that field and so has no
    // compiler-generated backing field at all (struct: InTransition@0, Location@0x8,
    // Training@0x10, Side@0x14, Mode@0x18, Time@0x1C), _raidSettings 0xD8
    // (RaidSettings.isInTransition@0x3C), <GameOverSaveStatusReceived>k__BackingField 0x248.
    inline void dump_ta_state(Il2CppObject* ta, const char* tag) {
        // RATE LIMIT, per tag, with the suppressed count reported rather than dropped.
        //
        // WHY. The only caller with a state-change gate is Run:resume, and the gate does not
        // hold: TarkovApplication's state machine oscillates between two states, so
        // `state != last_enter` is true on every iteration and the dump fires every frame.
        // Measured 2026-10-01: 1,688 log lines in one minute, every one of them
        // [transitdbg], which is the failure this repo has already had once. A log that is
        // 99% one repeated diagnostic cannot be used to hear anything else -- and the people
        // who most need it (a stuck transit, or the chams investigation) are the ones who
        // cannot read it.
        //
        // The suppressed count is reported on the next dump that IS emitted. A diagnostic that
        // silently under-reports is worse than none, because "the log was quiet" then reads as
        // "nothing was happening" when in fact it was happening 60 times a second.
        //
        // 1 s per tag: an oscillation still shows once a second, with a count of how many
        // times it actually flipped, which is MORE diagnostic than the raw flood.
        {
            struct entry { ULONGLONG last = 0; unsigned long long suppressed = 0; };
            static entry s_tags[8]{};
            // tag is a string literal at every call site, so a small hash is enough and it
            // avoids a std::string and a map on a per-frame path.
            const size_t slot = (reinterpret_cast<uintptr_t>(tag) >> 4) & 7u;
            entry& e = s_tags[slot];
            const ULONGLONG now_ms = GetTickCount64();
            constexpr ULONGLONG kDumpMinIntervalMs = 1000;
            if (e.last != 0 && now_ms - e.last < kDumpMinIntervalMs)
            {
                ++e.suppressed;
                return;
            }
            if (e.suppressed != 0 && logger::debug_enabled())
                logger::debug(
                    "[transitdbg] {}: {} dump(s) suppressed in the last {}ms",
                    tag, e.suppressed, now_ms - e.last);
            e.suppressed = 0;
            e.last = now_ms;
        }

        if (!ta_is_valid(ta))
        {
            return;
        }

        FieldInfo* ts_field = il2utils::resolve_field(ta->klass, "_transitionStatus");
        FieldInfo* raid_num_field = il2utils::resolve_field(ta->klass, "<CurrentTotalRaidNum>k__BackingField");
        FieldInfo* raid_settings_field = il2utils::resolve_field(ta->klass, "_raidSettings");

        int raid_num = -1;
        if (raid_num_field != nullptr) read_guarded(ta, raid_num_field->offset, raid_num);

        if (ts_field != nullptr)
        {
            const intptr_t ts_offset = ts_field->offset;
            bool in_transition = false;
            Il2CppString* location = nullptr;
            bool training = false;
            int side = 0;
            int mode = 0;
            int time = 0;
            read_guarded(ta, ts_offset, in_transition);
            read_guarded(ta, ts_offset + 0x8, location);
            read_guarded(ta, ts_offset + 0x10, training);
            read_guarded(ta, ts_offset + 0x14, side);
            read_guarded(ta, ts_offset + 0x18, mode);
            read_guarded(ta, ts_offset + 0x1C, time);
            logger::debug(
                "[transitdbg] {}: InTransition={} location='{}' training={} side={} mode={} time={} raidNum={} saveStatusReceived={}",
                tag, in_transition, safe_string(location), training, side, mode, time, raid_num,
                ta_save_status_received(ta));
        }

        if (raid_settings_field != nullptr)
        {
            Il2CppObject* raid_settings = nullptr;
            read_guarded(ta, raid_settings_field->offset, raid_settings);
            if (raid_settings != nullptr && eft_api::is_readable_address(raid_settings, sizeof(Il2CppObject)) && raid_settings->klass != nullptr)
            {
                FieldInfo* in_transit_field = il2utils::resolve_field(raid_settings->klass, "isInTransition");
                Il2CppObjectInstance raid_settings_instance(raid_settings);
                int raid_mode = 0;
                auto m_get_raid_mode = raid_settings_instance.get_method<int (*)(Il2CppObject*)>("get_RaidMode", 0);
                if (m_get_raid_mode != nullptr) raid_mode = m_get_raid_mode(raid_settings);
                bool is_in_transition = false;
                if (in_transit_field != nullptr)
                    read_guarded(raid_settings, in_transit_field->offset, is_in_transition);
            }
        }
    }

    inline bool keep_original_transition_hash = true;

    inline void assign_keep_transition_hash(bool value) {
        keep_original_transition_hash = value;
        return;
    }

    inline bool keep_original_server_id = true;

    inline void assign_keep_server_id(bool value) {
        keep_original_server_id = value;
        return;
    }

    // 2026-10-04: kill switch for the whole post-RPC settings write.
    //
    // Named `write_` rather than `apply_` on purpose. `apply_local_raid_settings_after_rpc`
    // is already a FUNCTION in this namespace; a flag of the same name would shadow it
    // for every unqualified call after this point, which is exactly the kind of
    // declaration that compiles and then silently calls the wrong thing.
    //
    // WHY IT EXISTS, from the 15:24-15:30 session log (both raids observed):
    //
    //   15:24:42.830  Loading in at: bigmap
    //   15:24:42.830  [transitdbg] LoadingIn: selectedLocation=null get_Local=true
    //   15:24:45.114  apply_local_raid_settings_after_rpc call #3: APPLIED
    //
    //   15:30:09.788  Loading in at: factory4_day
    //   15:30:09.788  [transitdbg] LoadingIn: selectedLocation=null get_Local=true
    //   15:30:10.709  apply_local_raid_settings_after_rpc call #6: APPLIED
    //
    // So the function's own comment -- "re-assert the mode and configure the selected
    // location immediately", before a load -- is not what happens on this build. The
    // `selectedLocation != null` gate is "after the RPC result has been unpacked",
    // which lands 0.9-2.3 s AFTER hk_local_raid_started and after "Loading in at".
    // configure_pve_location() is then mutating a location object the game has
    // already committed to, and the reported symptom is a load that stalls.
    //
    // This is a BISECT, not a fix. It answers one question -- is the post-RPC write
    // implicated -- and the answer decides whether the fix belongs here at all.
    inline bool write_local_raid_settings_after_rpc = true;

    inline void assign_write_local_raid_settings(bool value) {
        write_local_raid_settings_after_rpc = value;
        return;
    }

    inline bool force_offline_raid_states = false;

    inline void print_instance_info(Il2CppObject* instance, std::source_location loc) {
        auto instance_name = instance && instance->klass && instance->klass->name
            ? instance->klass->name
            : "Not available";
        logger::debug("{} entered. instance is {} and is at 0x{:x}", std::string(loc.function_name()), instance_name, reinterpret_cast<uintptr_t>(instance));
    }

    // dump_inheritance_chain: Debug helper that walks the full inheritance chain of an
    // Il2CppObject, from the object's own class up through each parent class to nullptr.
    // Il2CppObject has no parent pointer of its own; the parent relationship lives in the
    // class hierarchy, so we walk instance->klass->parent. Each level prints the class
    // name and the pointer address, and reports which class is the parent of which.
    inline void dump_inheritance_chain(Il2CppObject* instance, std::source_location loc = std::source_location::current()) {
        if (!instance)
        {
            logger::debug("dump_inheritance_chain (from {}: {}): instance is nullptr", std::string(loc.function_name()), reinterpret_cast<uintptr_t>(instance));
            return;
        }

        logger::debug("dump_inheritance_chain (from {}: instance @ 0x{:x})", std::string(loc.function_name()), reinterpret_cast<uintptr_t>(instance));

        // Walk the chain from the object's own class upward to nullptr.
        Il2CppClass* klass = instance->klass;
        int depth = 0;
        while (klass != nullptr)
        {
            auto name = klass->name ? klass->name : "<unnamed>";
            logger::debug("  [{}] {} @ 0x{:x}", depth, name, reinterpret_cast<uintptr_t>(klass));

            // If this class has a parent, that parent is the parent OF this class.
            if (klass->parent)
            {
                logger::debug("    parent of {} is {} @ 0x{:x}", name, klass->parent->name ? klass->parent->name : "<unnamed>", reinterpret_cast<uintptr_t>(klass->parent));
            }
            else
            {
                logger::debug("    parent of {} is nullptr (base of hierarchy)", name);
            }

            ++depth;
            klass = klass->parent;
        }
    }

    // configure_pve_location: Sets location flags to force PVE offline mode.
    // These flags must be set on both the menu location and the runtime
    // transit destination. Transit destinations do not pass through the
    // matchmaker menu's DisplayLocation method.
    inline void configure_pve_location(Il2CppObject* location) {
        // The null check was the ONLY guard until 2026-10-05, and that is sufficient for
        // every case actually observed -- the object is always live by the time we are
        // called. So this is a guard, not a fix. Raised by another session
        // (tools/handoff_hideout_premises.md:62), who also recorded that it did not cause
        // the crash they were chasing and retracted that attribution themselves.
        //
        // WHAT IS ACTUALLY MISSING, precisely, because "no klass check" undersells it:
        // Il2CppObjectInstance::set_field checks instance_, clazz_ and field for null, so
        // those are covered. What nothing checks is that `instance_ + field->offset` is
        // MAPPED. A stale-but-mapped object therefore passes every existing check and is
        // still written to, and an unmapped one faults inside set_field with no guard at
        // this level to stop it.
        //
        // HERE, not inside set_field. That is the generic accessor on the write path for
        // the whole codebase, and the readable probe is memoised for a measured reason:
        // eft_api.h:4297 records it at 64.3% of all probes and 64.87 s of wall clock.
        // This function runs ~4x per transit, so the probe is free here and would be a
        // measured-regression risk in the accessor. Note the file's local convention is
        // the UNCACHED variant (10+ sites above), which this follows deliberately rather
        // than the stricter reading of that note.
        if (location == nullptr) return;
        if (!eft_api::is_readable_address(location, sizeof(Il2CppObject))) return;

        // Hold the write target through a weak oracle, mirroring
        // apply_local_raid_settings_after_rpc: `location` is a raw pointer whose slot the GC
        // can recycle before the five bool writes below, and the klass-compare gate in
        // set_field cannot tell a recycled slot from a live object. Attach at obtain time
        // (while alive), pin for the writes' duration. Untracked (older-profile) degrade ->
        // pin() returns the raw pointer and the is_readable_address + set_field gates stay
        // the liveness check (no behavior change).
        il2cpp::weak_object_handle location_held;
        location_held.attach(location);
        Il2CppObject* held = location_held.pin();
        if (held == nullptr) return;   // collected since obtain -- skip

        Il2CppObjectInstance location_instance(held); // LocationSettings.cs
        //logger::info(std::format("configure_pve_location: Setting up location: ID: {}, Name: {}",
        //    il2utils::conv_string(location_instance.get_field<Il2CppString*>("Id")),
        //    il2utils::conv_string(location_instance.get_field<Il2CppString*>("Name"))));
        // These flags must be set on both the menu location and the runtime
        // transit destination. Transit destinations do not pass through the
        // matchmaker menu's DisplayLocation method.
        location_instance.set_field("HiddenWhenLockedByQuest", false);
        location_instance.set_field("ForceOnlineRaidInPVE", false);
        location_instance.set_field("ForceOfflineRaidInPVE", true);
        location_instance.set_field("SavageForceOnlineRaidInPVE", false);
        location_instance.set_field("SavageForceOfflineRaidInPVE", true);
        return;
    }

    // setup_target_location: Extracts and configures target location from transit data.
    // Called when resolving a transit destination, including for locations like Icebreaker
    // that bypass the normal matchmaker flow.
    //
    // UNCALLED, since the call moved into the pre-`o_transit` block in hk_transit (see the
    // note on the commented-out `setup_target_location(instance, transit_point);` there):
    // the game's Transit reads ForceOnlineRaidInPVE before any post-call configuration
    // could land, so the flags are set before the call instead. Kept rather than deleted
    // because it documents what that post-call step used to do.
    //
    // GUARDED 2026-11-12. The body dereferenced `controller->klass` and
    // `transit_point->klass` with no null check at all, which the hideout workstream
    // named as a real latent fault (tools/handoff_hideout_premises.md §0, "what survives
    // from my analysis"). Nothing calls it today, which is why that fault has never
    // fired; a guard is cheaper than remembering it if anyone re-enables the call.
    inline void setup_target_location(Il2CppObject* controller, Il2CppObject* transit_point) {
        if (!controller || !transit_point) return;
        FieldInfo* settings_field = il2utils::resolve_field(controller->klass, "_localRaidSettings");
        if (settings_field)
        {
            auto* settings = *reinterpret_cast<Il2CppObject**>(reinterpret_cast<uintptr_t>(controller) + settings_field->offset);
            if (settings != nullptr && settings->klass != nullptr)
            {
                Il2CppObjectInstance raid_settings(settings);
                {
                    FieldInfo* parameters_field = il2utils::resolve_field(transit_point->klass, "parameters");
                    if (!parameters_field || parameters_field->offset <= 0) return;
                    auto* parameters = *reinterpret_cast<Il2CppObject**>(
                        reinterpret_cast<uintptr_t>(transit_point) + parameters_field->offset);
                    if (parameters == nullptr || parameters->klass == nullptr) return;
                    FieldInfo* target_field = il2utils::resolve_field(parameters->klass, "target");
                    auto* target = target_field ? *reinterpret_cast<Il2CppString**>(reinterpret_cast<uintptr_t>(parameters) + target_field->offset)
                                                : nullptr;
                    if (target != nullptr)
                    {
                        auto* selected_location = raid_settings.get_field<Il2CppObject**>("selectedLocation");

                        if (o_try_get_location && o_try_get_location(controller, target, selected_location)
                            && selected_location != nullptr)
                        {
                            configure_pve_location(*selected_location);
                        }
                    }
                }
            }
        }
    }

    // ELocalMode, EFT. Named because every site that used to carry a bare 1 here
    // was writing PVE_OFFLINE over whatever the game had chosen -- including
    // TRAINING, which is 0. From GameDump/115147510/dump.cs:257034.
    //
    //   TRAINING = 0, PVE_OFFLINE = 1, NARRATE = 2, TUTORIAL = 3
    //
    // Named because every site that used to carry a bare 1 here was writing
    // PVE_OFFLINE over whatever the game had chosen. The value actually clobbered
    // in the report that prompted this was 3 (TUTORIAL) -- loading a tutorial came
    // out as an offline local raid. From GameDump/115147510/dump.cs:257034.
    //
    // Both writers are now inert: dump_local_raid_settings() reads instead of
    // writing, and setup_local_player_object() is commented out. So this enum and
    // local_mode_name() exist to make the value LEGIBLE in the log, which is the
    // only reason anything could tell a tutorial from an offline raid before --
    // the dump used to overwrite the field immediately before printing it.
    //
    // 0 being both TRAINING and an uninitialised int is worth keeping in mind if
    // anyone ever writes this field again: a "default to 0" would read as TRAINING.
    // local_mode (EFT.ELocalMode) lives in module/game_enums.h with its dump.cs
    // provenance; local_mode_name() below keeps the value legible in the log.

    inline const char* local_mode_name(int m) {
        switch (static_cast<local_mode>(m)) {
            case local_mode::training:   return "TRAINING";
            case local_mode::pve_offline: return "PVE_OFFLINE";
            case local_mode::narrate:    return "NARRATE";
            case local_mode::tutorial:   return "TUTORIAL";
            default:                     return "<unknown>";
        }
    }

    // The mode the GAME chose, read out of LocalTransitController._localRaidSettings.
    //
    // Returns false rather than a default when the settings or the field are not
    // readable, so the caller can decline to write instead of guessing. Guessing
    // is what produced this bug.
    inline bool try_read_local_mode(Il2CppObject* controller, int& out_mode) {
        out_mode = -1;
        if (controller == nullptr || controller->klass == nullptr) return false;
        FieldInfo* settings_field = il2utils::resolve_field(controller->klass, "_localRaidSettings");
        if (!settings_field || settings_field->offset <= 0) return false;
        auto* settings = *reinterpret_cast<Il2CppObject**>(
            reinterpret_cast<uintptr_t>(controller) + settings_field->offset);
        if (settings == nullptr || settings->klass == nullptr) return false;
        const int mode = Il2CppObjectInstance(settings).get_field<int>("mode");
        if (mode < 0) return false;
        out_mode = mode;
        return true;
    }

    // setup_local_player_object: the ELocalMode replacement, COMMENTED OUT.
    //
    // Original body, which is now inert:
    //
    //     Il2CppObjectInstance local_player(player);
    //     local_player.set_field<int>("_playerInMode", 1); // ELocalMode.PVE_OFFLINE
    //
    // WHY IT IS OFF, 2026-10-07.
    //
    // 1. IT WAS WRONG. 1 is PVE_OFFLINE and the mode it overwrote was 3
    //    (TUTORIAL). Loading a tutorial came out as an offline local raid.
    // 2. IT WAS NEVER NEEDED. LocalPlayer.Create(...) takes an `ELocalMode
    //    localMode` parameter and assigns the field itself --
    //    `Move v2406._playerInMode, this.localMode`
    //    (IsilDump/.../LocalPlayer_NestedType__Create_d__0.txt:1666). The game
    //    owns this value and sets it from a parameter we do not control.
    // 3. AND IT DID NOT EVEN DO THE ONE THING IT LOOKED LIKE IT DID. Whether the
    //    online or offline path is taken is decided by ForceOnlineRaidInPVE /
    //    ForceOfflineRaidInPVE on LocationSettings -- configure_pve_location()
    //    above -- and by ERaidMode, not by ELocalMode. So this write bought
    //    nothing on the path it appeared to be steering, and cost correctness on
    //    the one field the game actually reads.
    // 4. IT IS NOT COSMETIC. LocalPlayer.IsNonTrainingPlayer() is, in raw
    //    disassembly, `cmp dword ptr [rcx+0CB0h],0 ; seta al` -- i.e.
    //    `_playerInMode > 0`. Writing 1 makes the game take its non-training
    //    branch for a player the player was not created as.
    //
    // Kept as a comment rather than deleted so the value that was there, and why
    // it went, are both in the file. Deleting the function outright is the only
    // further change this would need -- nothing calls it that needs it to do
    // anything.
    inline void setup_local_player_object(Il2CppObject* player) {
        // Il2CppObjectInstance local_player(player);
        // local_player.set_field<int>("_playerInMode", 1); // ELocalMode.PVE_OFFLINE
        // (void)player;
    }

    // dump_transit_settings: Dumps the transit settings data (TransitSettings struct).
    // TransitSettings contains the server ID chain for transit operations.
    inline void dump_transit_settings(Il2CppObject* settings) {
        if (!logger::debug_enabled()) return;
        Il2CppObjectInstance raid_settings(settings);
        Il2CppObject* transition = raid_settings.get_field<Il2CppObject*>("transition");
        if (transition == nullptr) return;
        auto visited_locations = eft_api::try_get_array_field(transition, "visitedLocations");
        if (visited_locations == nullptr)
            return;
        else
        {
            const auto location_elems = eft_api::il2cpp_array_range<Il2CppObject*>(visited_locations);
            for (int i = 0; i < location_elems.size(); i++)
            {
                Il2CppObject* location = location_elems[i];
                logger::debug("Visited: {}", il2utils::conv_string(reinterpret_cast<Il2CppString*>(location)));
            }
        }
    }

    // dump_local_raid_settings: Debug helper to inspect raid settings via ToString().
    // Called when detailed diagnostics are needed (e.g., during transit setup).
    //
    // THIS USED TO WRITE. It opened with
    //
    //     local_raid_settings.set_field("mode", 1); // ELocalMode.PVE_OFFLINE
    //
    // in a function whose entire job is to print the state, immediately before
    // printing it. Two consequences, and the second is why it was not merely
    // untidy:
    //
    //   * a TUTORIAL raid (mode 3) was rewritten to PVE_OFFLINE on every transit,
    //     because LocalRaidSettings.mode is ELocalMode and 1 is PVE_OFFLINE;
    //   * the dump could never show the real mode. It read "mode-PVE_OFFLINE" for
    //     every raid in every session, so the log line that would have revealed
    //     the overwrite was itself produced by the overwrite, and a tutorial load
    //     was indistinguishable from an offline one.
    //
    // A diagnostic that reports from a field it has just written is the same
    // defect as the `item-chams` "shader=ok" line, recorded in this repo already.
    //
    // The mode is now read and logged, not written, so ToString() shows the game's
    // own value and the line below is a second, independent copy of it.
    inline void dump_local_raid_settings(Il2CppObject* settings) {
        if (!logger::debug_enabled()) return;
        if (settings == nullptr || settings->klass == nullptr) return;
        Il2CppObjectInstance local_raid_settings(settings);
        const int mode = local_raid_settings.get_field<int>("mode");
        logger::debug("local_raid_settings: mode={} ({}) -- read, not written",
            mode, local_mode_name(mode));
        Il2CppString* local_raid_settings_dump = nullptr;
        const MethodInfo* dump_local_raid_settings_m =
            il2utils::resolve_method(settings->klass, "ToString", 0);
        if (dump_local_raid_settings_m && dump_local_raid_settings_m->methodPointer)
        {
            local_raid_settings_dump = il2utils::bind_method<Il2CppString* (*)(Il2CppObject*)>(dump_local_raid_settings_m)(settings);
        }
        if (local_raid_settings_dump != nullptr)
        {
            logger::debug("local_raid_settings_dump: {}", il2utils::conv_string(local_raid_settings_dump));
        }
        dump_transit_settings(settings);
    }

    // Force ERaidMode Local and IsPveOffline=true.
    // Ported from SPTushonka ForceRaidModeToLocalPatch (NCSA License, Copyright (c)
    // 2026 SPTushonka). See spt-modules/LICENSE.md. SPT's ForceLocal writes
    //     raidSettings.RaidMode = ERaidMode.Local;
    //     raidSettings.IsPveOffline = true;
    // as a prefix on TarkovApplication.LocalGameMatching and GamePrepare. This mod
    // applies the same two writes at the two points its call sites already reach
    // (modify_raid_settings and hk_on_ready_to_start_matching_async).
    //
    // Both fields are written straight through Il2CppObjectInstance::set_field
    // instead of the old get_RaidMode/set_RaidMode round-trip:
    //   * RaidMode is an auto-property whose <RaidMode>k__BackingField (offset 0x48)
    //     is an ERaidMode enum (int-sized), and set_RaidMode is a bare
    //     `mov [rcx+48h],edx; ret` with no side effects, so a backing-field store
    //     is equivalent and skips two method resolutions plus two
    //     MethodInfo*-appended calls.
    //   * IsPveOffline is a plain public bool field (offset 0xA0), not a property,
    //     so it has no get_/set_ accessors to call at all.
    // The writes are constants, so the function is idempotent, and set_field fails
    // closed (null / liveness / type / bounds gates) on a stale or renamed member.
    inline void force_local_raid_mode(Il2CppObject* settings) {
        if (settings == nullptr) return;
        // Weak oracle + pin, mirroring apply_local_raid_settings_after_rpc: `settings` is a
        // raw RaidSettings pointer whose slot the GC can recycle before the two field writes
        // below. Attach at obtain time (while alive), pin for the writes. Untracked degrade ->
        // pin() returns the raw pointer and the set_field klass gate stays the liveness check.
        il2cpp::weak_object_handle settings_held;
        settings_held.attach(settings);
        Il2CppObject* held = settings_held.pin();
        if (held == nullptr) return;   // collected since obtain -- skip

        Il2CppObjectInstance raid_settings(held);
        // ERaidMode: 0 == Online, 1 == Local.
        raid_settings.set_field<int>("<RaidMode>k__BackingField", constants::offline_force::raid_mode_local);
        // true = instantiate the raid as a local (offline) world.
        raid_settings.set_field<bool>("IsPveOffline", constants::offline_force::is_pve_offline);
    }

    // Disable the BSG-servers checkbox on the location info panel.
    // Ported from SPTushonka DisableUseBSGServersCheckbox (NCSA License, Copyright
    // (c) 2026 SPTushonka). See spt-modules/LICENSE.md. SPT postfixes
    // LocationInfoPanel.HandlePveServerModeBlock and writes
    //     _onlineModeToggle.isOn = false;
    //     _onlineModeToggle.transform.parent.gameObject.SetActive(false);
    // The checkbox only feeds _onlinePveRaidStates / a PrefsUtils bool, which this
    // mod already neutralises (modify_raid_settings re-zeroes the dict,
    // NeedToGoOnlineInPve is forced false, configure_pve_location forces the
    // location flags offline); forcing the toggle off and hiding it removes the
    // no-op "use BSG servers" option the player would otherwise still see and flip.
    inline void hk_handle_pve_server_mode_block(Il2CppObject* instance, int player_side) {
        logger::debug("hk_handle_pve_server_mode_block");
        o_handle_pve_server_mode_block(instance, player_side);

        Il2CppObjectInstance panel(instance);
        Il2CppObject* toggle = panel.get_field<Il2CppObject*>("_onlineModeToggle");
        if (toggle == nullptr || toggle->klass == nullptr) return;

        // _onlineModeToggle off: write Toggle.m_IsOn (offset 0x120) directly rather
        // than calling set_isOn, which would fire the onValueChanged callback into
        // HandleOnlineModeToggle and re-write the dict this mod already re-zeroes.
        // set_field walks parents, so the inherited m_IsOn resolves from UpdatableToggle.
        Il2CppObjectInstance toggle_inst(toggle);
        toggle_inst.set_field<bool>("m_IsOn", false);

        // Hide the toggle's parent row:
        // _onlineModeToggle.transform.parent.gameObject.SetActive(false).
        Il2CppObject* toggle_go = unity::component_get_game_object(toggle);
        if (toggle_go == nullptr) return;
        Il2CppObject* transform = unity::gameobject_get_transform(toggle_go);
        if (transform == nullptr) return;
        Il2CppObject* parent = unity::transform_get_parent(transform);
        if (parent == nullptr) return;
        Il2CppObject* parent_go = unity::component_get_game_object(parent);
        if (parent_go == nullptr || parent_go->klass == nullptr) return;
        Il2CppObjectInstance parent_go_inst(parent_go);
        parent_go_inst.call_or_void<void (*)(Il2CppObject*, bool)>("SetActive", 1, false);
    }

    // dump_raid_settings: Debug helper to inspect raid settings via ToString().
    // Called when detailed diagnostics are needed (e.g., during transit setup).
    inline void modify_raid_settings(Il2CppObject* settings) {
        // Weak oracle + pin for the RaidSettings write target, mirroring
        // apply_local_raid_settings_after_rpc. Attach at obtain time (while alive), pin for
        // the writes below. Untracked degrade -> pin() returns the raw pointer and the
        // set_field / class-init gates stay the liveness check (no behavior change).
        il2cpp::weak_object_handle settings_held;
        settings_held.attach(settings);
        Il2CppObject* held_settings = settings_held.pin();
        if (held_settings == nullptr) return;   // collected since obtain -- skip

        Il2CppObjectInstance raid_settings(held_settings);
        logger::debug("modify_raid_settings");

        auto pve_raid_states = raid_settings.get_field<unity::dict<Il2CppString*, bool>*>("_onlinePveRaidStates");
        // Guard against a null/empty dict - the previous code dereferenced it directly, which is a
        // clean ACCESS_VIOLATION if the field is absent or null at this point.
        if (pve_raid_states != nullptr && pve_raid_states->m_i_count > 0)
        {
            // The dict is a SEPARATE managed object from the RaidSettings that holds it, so
            // pin it independently: a recycled dict slot would pass set_value_by_index's own
            // bounds checks and corrupt a live dictionary. Skip the dict writes only when the
            // pin is null (collected since obtain) -- the RaidSettings itself stays held.
            il2cpp::weak_object_handle dict_held;
            dict_held.attach(pve_raid_states);
            Il2CppObject* held_dict_obj = dict_held.pin();
            if (held_dict_obj != nullptr)
            {
                auto* held_dict = static_cast<unity::dict<Il2CppString*, bool>*>(held_dict_obj);
                // `m_i_count` is the number of LIVE entries; the index one past it is
                // either a free-list slot (corrupting the free list) or past the end
                // of m_p_entries entirely when the dictionary is full. Iterate the
                // live range only -- unity::dict's index accessors now bounds-check.
                for (int i = 0; i < held_dict->m_i_count; ++i)
                {
                    auto location_online = held_dict->get_value_by_index(i);
                    if (location_online)
                    {
                        auto location = held_dict->get_key_by_index(i);
                        //logger::info("modify_raid_settings: pve_raid_states: Location: " + il2utils::conv_string(location) + " was: " + std::format("{}", location_online));
                    }
                    held_dict->set_value_by_index(i, false);
                }
                raid_settings.set_field("_onlinePveRaidStates", held_dict);
                if (held_dict->m_i_count > 0)
                {
                    force_offline_raid_states = true;
                }
            }
        }

        bool is_online_pve_raid = false;
        auto m_get_online_pve_raid = raid_settings.get_method<bool (*)(Il2CppObject*)>("get_OnlinePveRaid", 0);
        if (m_get_online_pve_raid != nullptr)
        {
            is_online_pve_raid = m_get_online_pve_raid(held_settings);
        }
        if (is_online_pve_raid)
        {
            // set_OnlinePveRaid takes one bool parameter; the arity argument must
            // match the function-pointer's one `bool`, or get_method's
            // allow_any_argc fallback papers over the mismatch by handing back the
            // first "set_OnlinePveRaid" overload (currently the only one, so this
            // is latent, but declaring 0 for a 1-arg method is the wrong-arity
            // shape that bites when a 0-arg overload appears or the fallback changes).
            auto m_set_online_pve_raid = raid_settings.get_method<void (*)(Il2CppObject*, bool)>("set_OnlinePveRaid", 1);
            if (m_set_online_pve_raid != nullptr)
            {
                m_set_online_pve_raid(held_settings, false);
            }
        }

        force_local_raid_mode(held_settings);

        dump_transit_settings(held_settings);
        return;
    }

    inline void get_local_raid_settings(Il2CppObject* instance) {
        FieldInfo* settings_field = il2utils::resolve_field(instance->klass, "_localRaidSettings");
        if (!settings_field || settings_field->offset <= 0) return;
        auto* settings = *reinterpret_cast<Il2CppObject**>(
            reinterpret_cast<uintptr_t>(instance) + settings_field->offset);
        //print_instance_info(settings, std::source_location::current());
        if (settings == nullptr || settings->klass == nullptr) return;
        dump_local_raid_settings(settings);
    }

    inline void get_raid_settings(Il2CppObject* instance) {
        FieldInfo* settings_field = il2utils::resolve_field(instance->klass, "_raidSettings");
        if (!settings_field || settings_field->offset <= 0) return;
        auto* settings = *reinterpret_cast<Il2CppObject**>(
            reinterpret_cast<uintptr_t>(instance) + settings_field->offset);
        if (settings == nullptr || settings->klass == nullptr) return;
        // Gate the write on the RaidSettings class being FINALIZED (initialized), so we
        // never force-construct it or mutate a half-built object during the transit
        // teardown. A not-yet-initialized (in-progress) settings object is skipped.
        if (!il2cpp::il2cpp_class_initialized_observe(settings->klass)) return;
        modify_raid_settings(settings);
    }

    // hk_display_location: Hook for MatchMakerSelectionLocationScreen.DisplayLocation.
    // Called when selecting a location in the matchmaker menu. Used to configure
    // PVE flags and add locations like Labyrinth/Icebreaker.
    inline bool hk_display_location(Il2CppObject* instance, Il2CppObject* location) {
        //print_instance_info(instance, std::source_location::current());
        const bool res = o_display_location(instance, location);
        if (location != nullptr)
        {
            Il2CppObjectInstance location_instance(location);
            configure_pve_location(location);
            //location_instance.set_field("AccessKeys", nullptr);

            // No Terminal
            if (il2utils::conv_string(location_instance.get_field<Il2CppString*>("Name")).contains("Terminal")) return false;
            // Add Labyrinth
            if (il2utils::conv_string(location_instance.get_field<Il2CppString*>("Name")).contains("Labyrinth")) return true;
            // Add Icebreaker
            if (il2utils::conv_string(location_instance.get_field<Il2CppString*>("Name")).contains("Icebreaker")) return true;
        }

        return res;
    }

    // hk_try_get_location: Hook for ClientTransitController.TryGetLocation.
    // Called when resolving a transit destination, including for locations like Icebreaker
    // that bypass the normal matchmaker flow. May be called during active transit.
    inline bool hk_try_get_location(Il2CppObject* instance, Il2CppString* location_id, Il2CppObject** location) {
        action_ring::record("forward o_try_get_location", reinterpret_cast<uintptr_t>(instance), 0);
        const bool found = o_try_get_location(instance, location_id, location);
        logger::debug("hk_try_get_location");
        //print_instance_info(instance, std::source_location::current());
        //dump_inheritance_chain(instance);
        if (found && location != nullptr)
        {
            get_local_raid_settings(instance);
            get_raid_settings(instance);
            configure_pve_location(*location);
        }
        return found;
    }

    // hk_try_get_location_by_id: Hook for TarkovApplication.TryGetLocationById.
    // Called during in-menu location resolution (not in-raid). Captures the selected
    // location and configures PVE flags before transit begins.
    inline bool hk_try_get_location_by_id(Il2CppObject* instance, Il2CppString* location_id, Il2CppObject** location) {
        // DO NOT CALL IN-RAID, ONLY IN-MENU
        action_ring::record("forward o_try_get_location_by_id", reinterpret_cast<uintptr_t>(instance), 0);
        const bool found = o_try_get_location_by_id(instance, location_id, location);
        g_last_ta = instance;
        //print_instance_info(instance, std::source_location::current());
        //dump_inheritance_chain(instance);
        if (found && location != nullptr)
        {
            get_local_raid_settings(instance);
            get_raid_settings(instance);
            configure_pve_location(*location);
            dump_ta_state(instance, "TryGetLocationById");
        }
        return found; // called inside TarkovApplication
    }

    inline void raid_start_guard_disarm(const char* reason);

    // Caller identification for the transit hooks.
    //
    // 2026-10-04: transit comebacks have never loaded (9 menu raids loaded, 4 transit
    // comebacks did not) and nothing in the log says WHO drives the transit. This is the
    // cheapest way to get an answer: the immediate return address plus a few frames.
    //
    // RtlCaptureStackBackTrace is resolved from ntdll by name rather than declared, because
    // it is NOT in this DLL's import table (Workstream_status 2026-09-24 :7586 checked) and
    // adding the import would change the loader-facing surface for a diagnostic. Resolved
    // once, cached; a null result degrades to logging the return address alone.
    using rtl_capture_stack_backtrace_fn = USHORT(WINAPI*)(ULONG, PVOID*, ULONG, PULONG);

    inline rtl_capture_stack_backtrace_fn resolve_stack_capture() {
        static rtl_capture_stack_backtrace_fn fn = [] {
            const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
            return ntdll ? reinterpret_cast<rtl_capture_stack_backtrace_fn>(
                GetProcAddress(ntdll, "RtlCaptureStackBackTrace")) : nullptr;
        }();
        return fn;
    }

    inline void log_transit_callers(const char* label) {
        if (!logger::debug_enabled()) return;
        void* frames[6] = {};
        // ULONG, not USHORT: RtlCaptureStackBackTrace's 4th parameter is a PULONG, and
        // passing USHORT* here is a C2664, not a silent truncation.
        ULONG got = 0;
        if (const auto fn = resolve_stack_capture()) {
            // Skip this helper and its caller so frame 0 is the hook, frame 1 the game's
            // call site -- the thing we actually want to name.
            if (fn(6, frames, 6, &got) == 0 && got > 2) {
                std::string text = std::string(label) + " callers:";
                for (ULONG i = 2; i < got && i < 6; ++i) {
                    char buf[32];
                    _snprintf_s(buf, sizeof(buf), _TRUNCATE, " 0x%llX",
                        static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(frames[i])));
                    text += buf;
                }
                logger::debug("{}   (GameAssembly RVAs: subtract its base)", text);
            }
        } else {
            logger::debug("{} callers: <RtlCaptureStackBackTrace unavailable>", label);
        }
    }

    // One-line identity for a managed object: class, pointer, and instance id when it can
    // be read. Used for the transit parameters, which were previously only dumped as raw
    // pointers -- so "which point, which player" was unanswerable from the log.
    inline std::string describe_managed(const char* label, Il2CppObject* obj) {
        if (obj == nullptr) return std::string(label) + "=null";
        if (!eft_api::is_readable_address(obj, sizeof(Il2CppObject)) || obj->klass == nullptr) {
            char buf[64];
            _snprintf_s(buf, sizeof(buf), _TRUNCATE, "%s=0x%llX(unreadable)", label,
                static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(obj)));
            return buf;
        }
        std::string out = std::string(label) + "=";
        out += obj->klass->name ? obj->klass->name : "?";
        char buf[48];
        _snprintf_s(buf, sizeof(buf), _TRUNCATE, "@0x%llX", static_cast<unsigned long long>(
            reinterpret_cast<uintptr_t>(obj)));
        out += buf;
        return out;
    }

    // hk_transit: Hook for LocalTransitController.Transit.
    //
    // Load-bearing minimum (2026-12-01). This hook used to run a large diagnostic /
    // reflection burst (print_instance_info, a "<Controller>k__BackingField" field walk,
    // a Task m_completed read, an ELocalMode read via try_read_local_mode, the
    // describe_managed/conv_string parameter dump, caller backtraces, and post-o_transit
    // Task-state introspection). That burst touched game objects and forced Class::Init /
    // SetupTypeHierarchy right as the game tears the source world down -- the crash
    // source. It is gone. The hook now only raises the world-handover suspension, forces
    // RaidMode=Local on the game-lifetime TarkovApplication singleton (observe-only), and
    // forwards to o_transit.
    inline Il2CppObject* hk_transit(Il2CppObject* instance, Il2CppObject* transit_point, int player_count, Il2CppString* hash,
        Il2CppObject* keys, Il2CppObject* player) {
        // From this point the source raid's world is leaving. This is the earliest
        // notice the game gives us, and it has to land before o_transit: the render
        // thread may keep using the old MainPlayer right up to the moment the
        // destination world is live, and that is the 2026-11-03 crash (see
        // game_state.h). Cleared by EspModule::reset_raid_context once the world
        // actually changes.
        game_state::begin_world_handover();

        // GC Phase 0 baseline: pre-handover transit edge; the destination world
        // arrival is covered by raid_start / epoch events.
        il2cpp::gc_stats::log_stats("transit",
            game_state::world_epoch.load(std::memory_order_relaxed),
            game_state::is_in_raid.load(std::memory_order_relaxed));

        // Force RaidMode=Local on the owning TarkovApplication so IsLocalTransitHop()
        // and the Run d__201 guard agree with the local path about to be taken. The
        // application is a game-lifetime singleton, already pinned as g_last_ta
        // (gchandle_owner) and re-read through live_last_ta(); there is no "not
        // available" state to defer for and no fresh resolve_class. Observe-only: read
        // the initialized bit ([klass+0x135] & 2) and skip if the class is not yet
        // initialized -- it will be. get_raid_settings only resolves against an already
        // initialized class (resolve_field gates on il2cpp_class_initialized), so this
        // never forces Class::Init.
        if (Il2CppObject* ta = live_last_ta())
        {
            if (il2cpp::il2cpp_class_initialized_observe(ta->klass))
            {
                get_raid_settings(ta);
            }
        }

        action_ring::record("forward o_transit", reinterpret_cast<uintptr_t>(instance), 0);
        Il2CppObject* res = nullptr;
        if (keep_original_transition_hash)
        {
            res = o_transit(instance, transit_point, player_count, hash, keys, player);
        }
        else
        {
            res = o_transit(instance, transit_point, player_count, eft_api::cached_string(""), keys, player);
        }
        return res;
    }

    // EGameType write hook: force AbstractGame.GameType to Offline unless the game is
    // entering the Hideout.
    //
    // EGameType (csdump/EFT/EGameType.cs): Offline=0, Online=1, Hideout=2, Narrate=3.
    // Rule: rewrite every EGameType write to Offline(0), EXCEPT Hideout(2), which passes
    // through unchanged (a hideout must not be rewritten into an offline raid).
    //
    // TARGET: AbstractGame.set_GameType(EGameType), the [CompilerGenerated] backing-field
    // setter for <GameType>k__BackingField (0x48). LIMIT (already recorded in
    // common_hooks.cpp:124-139): it is a one-instruction store (`mov [rcx+48h], edx; ret`),
    // ICF-folded with every other setter at the same offset and INLINED at the game's own
    // call sites (0 direct call instructions), so the game's real writes are not observed
    // through this hook. It is still the only EGameType write surface that exists as a
    // method; the game's real write is the inline `mov [rbx+48h], edx` inside
    // AbstractGame.Create.
    inline void hk_set_game_type(Il2CppObject* instance, int value) {
        const int rewritten = (value == 2 /* Hideout */) ? 2 : 0 /* Offline */;
        o_set_game_type(instance, rewritten);
    }

    // ---- raid-start in-flight guard (post-transit load crash fix) ----
    // Model (user-confirmed): hk_local_raid_started (EftClientBackendSession.
    // LocalRaidStarted) is the definitive "raid is launching" point, and the crash is
    // game re-running startMatching while already in-raid/loading: 14:55 factory4_day
    // logged matching/create again ~24 s after raid_started and died natively inside
    // IL2CPP metadata lookups; the healthy 12:38 run repeated the pipeline only AFTER
    // load finished (benign). Guard is armed ONLY for sessions that entered a raid
    // through the transit patch (profile-status Free(0) write records transit_patched):
    // menu-initiated starts that never transited stay 100% vanilla. Arming itself is
    // deferred to hk_local_raid_started (2026-09-23 finding: arming mid-transit made
    // Transit -> Exfil -> Infil impossible to test) — the guard is "set in stone" once
    // the raid actually started. Arming clears when a new menu flow begins
    // (hk_rs_need_to_go_online_in_pve = fresh PLAY press); the load WINDOW closes when
    // the destination actually loads (GameWorld live — raid_start_guard_load_complete)
    // or the raid ends (hk_local_raid_ended), with a 6-min failsafe cap; a re-armed
    // guard at a later raid_started renews it.
    //
    // Suppression rule (2026-09-24 11:23 finding — guard starved the destination raid):
    // In every healthy pipeline (transit: Run d__201; menu: OnReadyToStartMatchingAsync)
    // LocalGameMatching completes BEFORE LocalRaidStarted opens the window, and the
    // raid's own LocalGameCreate fires ~3 s after raid_started (right after the
    // match/local/start response). So:
    //   - in-window "matching" = a re-entry round (always safe to suppress);
    //   - in-window "create" is suppressed ONLY if an in-window matching was suppressed
    //     first — the 14:55 crash was matching-then-create run a second time. The first
    //     create in a window (no in-window matching before it) is the destination raid's
    //     own and MUST run, or the destination raid never loads (game parks on the load
    //     screen — exactly the 11:22:58 -> 11:23:01 Streets park).
    struct raid_start_guard_t
    {
        std::atomic<bool> armed{false};           // guard active (only after a raid actually started)
        std::atomic<bool> in_flight{false};       // raid_started seen, load window open
        std::atomic<bool> transit_patched{false}; // this session entered a raid via the transit patch
        std::atomic<long long> started_ms{0};
        std::atomic<int> suppressed_matching{0};
        std::atomic<int> suppressed_create{0};
        std::atomic<bool> suppression_logged{false};
        std::atomic<bool> create_passthrough_logged{false};
    };
    inline raid_start_guard_t g_raid_start_guard;
    // Failsafe only: the window normally closes on load-complete (GameWorld live) or
    // raid end. A 6-min guard is long enough for any transit load (Streets took >70 s
    // yet the old 40 s cap expired mid-load, letting the duplicate matching round
    // through -> the 2026-09-24 12:44 crash) while still freeing matching if the
    // destination never loads (no GameWorld ever appears) or raid-end never fires.
    static constexpr long long kRaidStartGuardCapMs = 360000;

    inline long long raid_guard_now_ms() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }

    inline void raid_start_guard_arm() {
        if (!g_raid_start_guard.armed.exchange(true, std::memory_order_acq_rel)) { }
    }

    inline void raid_start_guard_disarm(const char* reason) {
        if (g_raid_start_guard.armed.exchange(false, std::memory_order_acq_rel))
        // A fresh menu flow must never run inside a stale load window.
        g_raid_start_guard.in_flight.store(false, std::memory_order_release);
    }

    // raid_start_guard_load_complete: called from hk_game_world_update when the
    // destination raid's GameWorld is live = the load finished. Only the duplicate
    // matching/create round the game re-runs WHILE loading is lethal (native crash);
    // once the world is up the post-load pipeline is the healthy 12:38 flow and must
    // be allowed. Closing the window on this event instead of a time cap is what keeps
    // slow transit loads (Streets: 12:43:12 -> 12:44:22 on 2026-09-24, load still
    // running when the old 40 s cap expired and let the duplicate round through) safe.
    inline void raid_start_guard_load_complete() {
        if (g_raid_start_guard.in_flight.exchange(false, std::memory_order_release)) { }
    }

    inline void raid_start_guard_begin() {
        if (!g_raid_start_guard.armed.load(std::memory_order_acquire)) return;
        g_raid_start_guard.in_flight.store(true, std::memory_order_release);
        g_raid_start_guard.started_ms.store(raid_guard_now_ms(), std::memory_order_relaxed);
        g_raid_start_guard.suppressed_matching.store(0, std::memory_order_relaxed);
        g_raid_start_guard.suppressed_create.store(0, std::memory_order_relaxed);
        g_raid_start_guard.suppression_logged.store(false, std::memory_order_relaxed);
        g_raid_start_guard.create_passthrough_logged.store(false, std::memory_order_relaxed);
    }

    inline bool raid_start_guard_should_suppress(const char* what) {
        if (!g_raid_start_guard.in_flight.load(std::memory_order_acquire)) return false;
        if (raid_guard_now_ms() - g_raid_start_guard.started_ms.load(std::memory_order_relaxed) > kRaidStartGuardCapMs)
        {
            g_raid_start_guard.in_flight.store(false, std::memory_order_release);
            logger::warn("[transitdbg] raid-start guard: failsafe cap expired (6 min), matching/create flow restored (no load-complete in time)");
            return false;
        }
        // The raid's own create: its matching ran before raid_started opened this
        // window, so no in-window matching precedes it. Only a create that follows a
        // suppressed in-window matching is a re-entry round (14:55 crash signature).
        if (what[0] == 'c' && g_raid_start_guard.suppressed_matching.load(std::memory_order_acquire) == 0)
        {
            bool expected = false;
            if (g_raid_start_guard.create_passthrough_logged.compare_exchange_strong(expected, true))
                logger::info("[transitdbg] raid-start guard: create passthrough (destination raid's own create — no in-window matching before it)");
            return false;
        }
        (what[0] == 'm' ? g_raid_start_guard.suppressed_matching
                        : g_raid_start_guard.suppressed_create)
            .fetch_add(1, std::memory_order_relaxed);
        bool expected = false;
        if (g_raid_start_guard.suppression_logged.compare_exchange_strong(expected, true))
            logger::info(std::format(
                "[transitdbg] raid-start guard: suppressing duplicate {} pipeline while the raid loads (post-transit sessions crash here natively)", what));
        return true;
    }

    // What <InternalStartGame>d__104 needs before a load can proceed, observed from outside.
    //
    // ADDED 2026-10-04 after the transit-exfil comeback investigation, and the reason is a
    // gap rather than a theory: that session's whole comeback completed correctly --
    // ComebackToMainMenu to -2, PrepareGameJob to -2 in 6 s, Run to -2 -- and then
    // "Loading in at: bigmap" printed and no GameWorld ever appeared. Nothing in the transit
    // fixtures looks at the load's own inputs, so a parked load is indistinguishable from a
    // slow one in the log. These are the three operations that decide it.
    //
    // ISIL (TarkovApplication_NestedType__InternalStartGame_d__104.txt):
    //   179  RaidSettings.set_SelectedLocation(_raidSettings, v922)
    //   411  RaidSettings.get_Local(_raidSettings)   -> bool
    //   450/495  Task.GetAwaiter ... AwaitUnsafeOnCompleted
    // It writes SelectedLocation, reads get_Local, then awaits.
    //
    // get_Local is the one worth watching, and the reason is that <Run>d__201's NotImplemented
    // path is gated on the same idea -- the native shape recorded at :1129 is
    // `_raidSettings.get_Local() -> true -> JNE 0x182B8EE17` -- so "the game still believes
    // this is an ONLINE raid" is the hypothesis that would explain a comeback that never
    // reaches GameWorld. That is a hypothesis, not a finding, and this is the only place it
    // can be observed without a new hook. It is worth one line per raid start to find out.
    //
    // Reads _raidSettings off g_last_ta, the validated TarkovApplication, for the same reason
    // apply_local_raid_settings_after_rpc does (:1055-1057): the field lives on the owner, not
    // on the state-machine struct, so resolving it against a sm class returns null.
    inline void log_load_gate_inputs(const char* tag) {
        Il2CppObject* ta = live_last_ta();
        if (ta == nullptr || ta->klass == nullptr) {
            return;
        }

        FieldInfo* rs_field = il2utils::resolve_field(ta->klass, "_raidSettings");
        Il2CppObject* raid_settings = nullptr;
        if (rs_field != nullptr) read_guarded(ta, rs_field->offset, raid_settings);
        if (raid_settings == nullptr || raid_settings->klass == nullptr) {
            return;
        }

        Il2CppObjectInstance rs(raid_settings);
        Il2CppObject* selected = rs.get_field<Il2CppObject*>("selectedLocation");
        std::string selected_desc = "null";
        if (selected != nullptr && selected->klass != nullptr
            && eft_api::is_readable_address(selected, sizeof(Il2CppObject)))
            selected_desc = "set";
        else if (selected != nullptr)
            selected_desc = "non-null but unreadable";

        std::string local = "unresolved";
        if (const auto m_get_local = rs.get_method<bool (*)(Il2CppObject*)>("get_Local", 0))
            local = m_get_local(raid_settings) ? "true" : "false";

    }

    // hk_local_raid_started: Hook for EftClientBackendSession.LocalRaidStarted.
    // The request side of a local raid start, not the response: ISIL <LocalGameCreate>d__229 calls
    // it at 913/919 and only unpacks the RPC result into the settings at 991-1036, after an await
    // that usually suspends. So nothing about the destination is knowable here.
    //
    // What this hook is actually FOR is the raid-start guard below, and that part works: it is pure
    // mod state with no dependency on the settings having been populated. The two settings writes
    // that used to be here were silently dead (configure_pve_location got a null selectedLocation;
    // the keep_original_server_id "" was overwritten by v187.serverId 91 ISIL later) and now live in
    // apply_local_raid_settings_after_rpc, gated on selectedLocation being populated. See that
    // function for the full ISIL ordering.
    inline Il2CppObject* hk_local_raid_started(Il2CppObject* instance, Il2CppObject* settings) {
        print_instance_info(instance, std::source_location::current());
        Il2CppObjectInstance local_raid_settings(settings);
        dump_local_raid_settings(settings);

        // location/mode are already set at this point (ISIL 799/816), so this line is honest.
        logger::info("Loading in at: " + il2utils::conv_string(local_raid_settings.get_field<Il2CppString*>("location")));
        // The other two things <InternalStartGame>d__104 reads. See log_load_gate_inputs for
        // why: "Loading in at" alone cannot distinguish a load that is about to complete from
        // one that has parked, because both print exactly this line.
        log_load_gate_inputs("LoadingIn");
        // "Set in stone after raid started": only arm the guard here, when
        // LocalRaidStarted actually fires. Arming during transit made the
        // Transit -> Exfil -> Infil flow untestable; a transit-patched session
        // now arms once per raid start (transit_patched stays true for the app
        // session, so post-transit menu starts are covered by the 40 s cap).
        if (g_raid_start_guard.transit_patched.load(std::memory_order_acquire))
            raid_start_guard_arm();
        raid_start_guard_begin();
        // Exfil eligibility: two passes per raid, the second one 30 s after THIS call.
        // Placed here because this is the user's definition of "raid start", and because a
        // reference that only becomes available once we can already resolve an
        // ExfiltrationController cannot bound the frames before that.
        //
        // Deliberately NOT raid_start_guard_begin(): that returns early unless the guard is
        // ARMED, and arming happens only on the transit-patched path above -- so on an ordinary
        // menu start it does nothing and the exfil timer would have no reference at all.
        // refresh_exfil_eligibility falls back to its own snapshot stamp in that case, but
        // anchoring on the game's event is what makes the count exactly two.
        eft_api::note_local_raid_started();
        action_ring::record("forward o_local_raid_started", reinterpret_cast<uintptr_t>(instance), 0);
        return o_local_raid_started(instance, settings);
    }

    inline void hk_on_ready_to_start_matching_async(void* sm) {
        logger::debug("hk_on_ready_to_start_matching_async");
        static const Il2CppClass* sm_klass = nullptr;
        if (sm_klass == nullptr) sm_klass = resolve_sm_class("OnReadyToStartMatchingAsync");
        static bool logged_shape = false;

        const sm_view view = make_sm_view(sm_klass, sm, ta_klass());
        if (!logged_shape)
        {
            logged_shape = true;
            log_sm_shape("OnReadyToStartMatchingAsync", sm_klass, sm, view);
        }

        Il2CppObject* instance = view.owner;
        if (instance == nullptr)
        {
            Il2CppObject* raw = nullptr;
            if (read_guarded(sm, 0x20, raw) && ta_is_valid(raw)) instance = raw;
        }
        if (instance != nullptr)
        {
            Il2CppObjectInstance instanced(instance);
            auto settings = instanced.get_field<Il2CppObject*>("_raidSettings");
            force_local_raid_mode(settings);
        }
        action_ring::record("forward o_on_ready_to_start_matching_async", reinterpret_cast<uintptr_t>(sm), 0);
        o_on_ready_to_start_matching_async(sm);
    }

    inline void hk_local_game_matching(void* sm) {
        logger::debug("hk_local_game_matching");
        if (raid_start_guard_should_suppress("matching")) return;
        action_ring::record("forward o_local_game_matching", reinterpret_cast<uintptr_t>(sm), 0);
        o_local_game_matching(sm);
    }

    // apply_local_raid_settings_after_rpc: the two LocalRaidSettings mutations that used to live in
    // hk_local_raid_started, moved to the only point where the fields they touch actually exist.
    //
    // WHY NOT IN hk_local_raid_started (ISIL <LocalGameCreate>d__229, the sole caller of
    // LocalRaidStarted -- it is reached through IEftSession slot 62 at ISIL 913/919):
    //
    //   770/774  new LocalRaidSettings()          -> location, timeVariant, mode, playerSide,
    //   799-844                                    transitionType are filled from _raidSettings
    //   845       _localRaidSettings = the new object
    //   913/919   LocalRaidStarted(_localRaidSettings)          <-- the old hook ran HERE
    //   933/948   GetAwaiter + get_IsCompleted; ConditionalJump SUSPENDS if not already complete
    //   951       GetResult() -> v187 (JsonType.LocalSettings), the RPC response
    //  1004       _localRaidSettings.serverId         = v187.serverId
    //  1020       _localRaidSettings.selectedLocation = v187.locationLoot
    //  1036       _localRaidSettings.transition       = v187.transitionSettings
    //
    // (Each of those three is a Nop-padded operand annotation of the Move that precedes it at 991,
    // 1007 and 1023 respectively; 991-1036 is the span.)
    //
    // Scope, so it is not overclaimed: LocalTransitController._localRaidSettings is the SAME object,
    // not a copy. Raw disassembly of LocalGameCreate d__229 loads it as LocalGame.Create's 18th
    // parameter (`mov rax,[r14+118h]` / `mov [rsp+88h],rax`, rsp = entry-0x1F8), and BaseLocalGame`1
    // +<Run>d__61 hands the game instance's 0xE8 field back as the controller ctor's 4th
    // (`mov rax,[rbx+0E8h]` / `mov [rsp+20h],rax`, then `call 0x182378490`). dump.cs prints
    // BaseLocalGame._raidSettings as 0x0 only because BaseLocalGame<T> is an open generic and its
    // field offsets are not emitted; the instantiated layout is 0xE8. That identity does NOT widen
    // this fix: Transit reads only _localRaidSettings.mode and .timeVariant, neither of which the
    // RPC populates nor this function writes. See docs/CLEANUP_AUDIT.md 19.6c.
    //
    // LocalRaidStarted is the request, not the response: both fields were still null when the hook
    // body ran. configure_pve_location() therefore early-returned on a null location, and the
    // keep_original_server_id write of "" was overwritten 91 ISIL later by v187.serverId. Both were
    // silent no-ops -- the "re-assert the mode and configure the selected location immediately"
    // comment on the old hook described an effect it never had.
    //
    // Note the await at 948: the first MoveNext that reaches here usually SUSPENDS, so simply
    // running this once after o_local_game_create(sm) returns would still be too early. MoveNext is
    // re-entered on every resumption and the one that runs GetResult is the one that leaves
    // selectedLocation populated, so gating on that field is what makes this fire at the right
    // moment. Both operations are idempotent -- configure_pve_location writes seven fixed bools and
    // the serverId write is one fixed string -- so re-running on any later MoveNext is harmless.
    inline void apply_local_raid_settings_after_rpc(void* sm) {
        // EVERY EXIT IS LOGGED, which is the whole point of this being here in 2026-10-04.
        //
        // The investigation asked "why did the load-gate diagnostics never appear", and the
        // honest answer turned out to be that this function had no logging on any path -- so
        // "never called" and "called and bailed at guard #3" produced the identical absence in
        // the log. A function whose job is to mutate settings before a load, reachable only
        // through one caller with a suppression early-return above it, cannot be allowed to
        // be mute.
        //
        // The call counter is here because this re-runs on every LocalGameCreate resumption.
        // Seeing the count is what tells you whether a raid had one attempt or many, which is
        // the difference between "settings applied once" and "settings applied on the fourth
        // resumption after three silent bails".
        static unsigned call_count = 0;
        const unsigned nth = ++call_count;
        auto bail = [&](const char* why) {
        };

        static const Il2CppClass* sm_klass = nullptr;
        if (sm_klass == nullptr) sm_klass = resolve_sm_class("LocalGameCreate");
        if (sm_klass == nullptr) { bail("LocalGameCreate sm class unresolved"); return; }

        const sm_view view = make_sm_view(sm_klass, sm, ta_klass());
        if (!view.ok() || view.owner == nullptr) { bail("sm view unresolved"); return; }

        // _localRaidSettings is a field of TarkovApplication itself (dump.cs:311891, 0x118), so it
        // lives on the validated <>4__this owner, NOT on the state-machine struct. Resolving it
        // against sm_klass returns null and this would silently never run.
        FieldInfo* settings_field = il2utils::resolve_field(view.owner->klass, "_localRaidSettings");
        if (settings_field == nullptr) { bail("_localRaidSettings field not found on owner"); return; }
        Il2CppObject* local_raid_settings = nullptr;
        if (!read_guarded(view.owner, settings_field->offset, local_raid_settings)) {
            bail("_localRaidSettings unreadable");
            return;
        }
        if (!eft_api::is_readable_address(local_raid_settings, sizeof(Il2CppObject))
            || local_raid_settings->klass == nullptr) { bail("_localRaidSettings null or no klass"); return; }

        // Hold the write target through a weak oracle: `local_raid_settings` is a
        // raw field read whose slot the GC can recycle before the serverId write
        // below, and the klass-compare gate in set_field cannot tell a recycled
        // slot from a live object. Attach at obtain time (while alive), pin for
        // the write's duration. Untracked (older-profile) degrade -> pin() returns
        // the raw pointer and the klass-compare gate in set_field stays the
        // liveness check (no behavior change).
        il2cpp::weak_object_handle lrs_held;
        lrs_held.attach(local_raid_settings);

        Il2CppObjectInstance settings(local_raid_settings);
        // Non-null only after ISIL 1007/1020, i.e. only once the RPC result has been unpacked.
        //
        // THIS IS THE ONLY SILENT EXIT THAT MATTERS, and it is silent because it is SUPPOSED to
        // be: this function re-runs on every LocalGameCreate resumption and only the one that
        // leaves selectedLocation populated should apply. So "it logged nothing" was never
        // evidence it did not run -- it has no logging at all. That is a hole in the record,
        // not a finding, and the one-line note closes it without turning a per-resumption
        // function into a flood.
        Il2CppObject* selected_location = settings.get_field<Il2CppObject*>("selectedLocation");
        if (selected_location == nullptr) {
            // The expected bail, not a fault: this re-runs on every resumption and only the
            // one that leaves selectedLocation populated should act. It is logged because
            // "expected" and "never ran" look identical otherwise.
            bail("selectedLocation still null (RPC result not unpacked yet?)");
            return;
        }

        configure_pve_location(selected_location);
        if (!keep_original_server_id) {
            // Authoritative liveness for the write: null means the settings
            // object was collected since obtain; a non-null result is pinned for
            // the write's duration (the same address `settings` captured).
            Il2CppObject* held = lrs_held.pin();
            if (held) settings.set_field("serverId", eft_api::cached_string(""));
        }
    }

    // bind_authoritative_game: capture the LocalGameCreate MoveNext's freshly built
    // LocalGame and bind it as the authoritative live-game object. The LocalGameCreate
    // state machine's <>8__1 closure (a <>c__DisplayClass265_0) stores the created
    // LocalGame in `localGame` (dump.cs: d__265.<>8__1 @0x30, DisplayClass265_0.localGame
    // @0x30); that object is the game's own raid AbstractGame, so it cannot be confused
    // with the hideout's still-live AbstractGame the way a ranked FindObjectsOfType walk
    // can during a hideout->raid transition. Runs on every LocalGameCreate resumption
    // (three guarded field reads, one per resumption -- not per frame) and only acts once
    // `localGame` is populated and live. Strong-pinned and keyed by the current epoch.
    inline void bind_authoritative_game(void* sm) {
        static const Il2CppClass* sm_klass = nullptr;
        if (sm_klass == nullptr) sm_klass = resolve_sm_class("LocalGameCreate");
        if (sm_klass == nullptr) return;

        const sm_view view = make_sm_view(sm_klass, sm, ta_klass());
        if (!view.ok() || view.base == nullptr) return;

        FieldInfo* closure_field = il2utils::resolve_field(sm_klass, "<>8__1");
        Il2CppObject* closure = nullptr;
        if (closure_field == nullptr
            || !read_guarded(view.base, closure_field->offset, closure)
            || closure == nullptr
            || !eft_api::is_readable_address(closure, sizeof(Il2CppObject))
            || closure->klass == nullptr) {
            return;
        }

        FieldInfo* game_field = il2utils::resolve_field(closure->klass, "localGame");
        Il2CppObject* local_game = nullptr;
        if (game_field == nullptr
            || !read_guarded(closure, game_field->offset, local_game)
            || local_game == nullptr
            || !eft_api::is_live_object(local_game)) {
            return;
        }

        const unsigned long long now =
            game_state::world_epoch.load(std::memory_order_relaxed);
        const Il2CppObject* prev = game_state::bound_game.get();
        const unsigned long long prev_epoch =
            game_state::bound_game_epoch.load(std::memory_order_relaxed);
        if (prev == local_game && prev_epoch == now) return;   // already bound, no churn

        logger::debug(
            "game-switch: bound game 0x{:x} -> 0x{:x} (epoch {} -> {}) trigger=hk_local_game_create",
            reinterpret_cast<uintptr_t>(prev),
            reinterpret_cast<uintptr_t>(local_game),
            prev_epoch, now);

        game_state::bound_game = local_game;
        game_state::bound_game_epoch.store(now, std::memory_order_relaxed);
    }

    inline void hk_local_game_create(void* sm) {
        logger::debug("hk_local_game_create");
        // The suppression early-return skips BOTH the game's own create and
        // apply_local_raid_settings_after_rpc, so a suppressed create is a create whose
        // selectedLocation/serverId were never written. Until 2026-10-04 that was silent,
        // and it was silent for a structural reason rather than an accident: the guard had
        // never armed, so should_suppress could not return true and this line was
        // unreachable. Arming the guard from hk_ta_is_local_transit_hop makes it reachable
        // for the first time, so the branch now says which way it went. Without this, a
        // transit comeback whose create gets suppressed looks exactly like one where the
        // settings writer simply never ran.
        if (raid_start_guard_should_suppress("create")) {
            return;
        }

        // THE RAID-FLAG TRUE EDGE and the HIDEOUT/MENU -> RAID WORLD-REPLACEMENT EDGE.
        // LocalGame.Create is the moment the destination raid's world is built, and it is
        // the one world-change edge neither begin_world_handover nor a per-tick read
        // covers: a per-tick true edge keyed on live_game_is_raid() is cached by
        // refresh_live_game_state ON world_epoch -- a chicken-and-egg that leaves the
        // hideout's type-2 game cached across the load and keeps the flag false for the
        // whole raid (factory4_day loaded from the hideout, 2026-11-28).
        //
        // The _updateQueue latch that used to sit in hk_game_world_do_world_tick could not
        // see this edge either: both the hideout and the raid world are created with
        // ClientApplication`1.get_PlayerUpdateQueue(), which returns EUpdateQueue.Update (0)
        // for BOTH (xor eax,eax; ret), so the queue VALUE never changes across the boundary.
        //
        // is_in_raid is now PURELY event-driven: SET here (the game's own "a LocalGame raid
        // is being created"), CLEARED on LocalRaidEnded. set_in_raid(true) is idempotent, so
        // the per-resumption re-fires are a no-op after the first transition.
        //
        // Key the epoch bump on the WORLD IDENTITY CHANGING, not on
        // live_game_is_raid(). The oracle reads "not a raid" across the whole
        // hideout->raid load: it reports -1 while the hideout is live (the hideout-skip
        // leaves no switchable game), and the destination's status has not moved to
        // Running/Runned/Started yet on the late resumptions. So the old
        // !live_game_is_raid() gate fired on LATE MoveNext resumptions, after the raid
        // world was already live, moving world_epoch mid-raid and resetting the transit
        // store / ESP labels / minimap (the flicker).
        //
        // set_in_raid(true) returns true exactly once: on the false->true transition that
        // IS the hideout/menu -> raid world change. On a same-world MoveNext re-entry the
        // flag is already true and set_in_raid returns false, so no bump fires. Keying the
        // bump on that return value therefore bumps exactly once per real world change and
        // never on a re-entry, while still landing strictly before the raid world's first
        // DoWorldTick (this runs before o_local_game_create builds the world).
        if (game_state::set_in_raid(true)) {
            game_state::bump_world_epoch();
            // A new LocalGameCreate is starting. Drop the previous raid's pinned
            // AbstractGame before o_local_game_create runs: it stays "live" forever
            // because bound_game is a strong gchandle, so refresh_live_game_state
            // would otherwise keep answering from the old raid's LocalGame when the
            // game does not rebind (observed on a menu -> second-raid transition:
            // live_game_is_raid stayed false, the camera cache stayed epoch-closed
            // and all screen-space ESP disappeared).  bind_authoritative_game below
            // binds the new LocalGame; if its closure is not populated yet, the
            // ranked walk in refresh_live_game_state now sees no bound game and
            // finds the new one on the next tick.
            if (game_state::bound_game) {
                logger::info("raid-diag: dropping previous AbstractGame binding for new raid");
                game_state::bound_game = nullptr;
                game_state::bound_game_epoch.store(0, std::memory_order_relaxed);
            }
            // A fresh raid: drop any stale trigger->cutscene entries left over from
            // the previous raid (spt_cutscene_action_patches.h). Idempotent; the map
            // is repopulated by HandlerStartCutscene.Start during this raid.
            spt_cutscene_actions::reset_trigger_map();
        }

        action_ring::record("forward o_local_game_create", reinterpret_cast<uintptr_t>(sm), 0);
        o_local_game_create(sm);

        // Capture the LocalGame this MoveNext just built and bind it as the
        // authoritative live-game object. Must run AFTER o_local_game_create: the
        // closure's `localGame` field is populated by the MoveNext body itself.
        bind_authoritative_game(sm);

        // The config gate, AFTER o_local_game_create and not before it.
        //
        // After, because o_local_game_create is the game's own call and must never be
        // gated by one of our toggles -- the suppression above already owns the cases
        // where we deliberately do not create a raid.
        //
        // At the CALL SITE rather than inside the function because the question is
        // whether to call it at all, and there is exactly ONE caller today (this
        // file, verified). If a second caller ever appears it MUST gate here too, or
        // the checkbox will read as "off" while that caller still writes -- which is
        // the false-negative this whole switch exists to rule out.
        //
        // Logged at DEBUG on every call, like every bail inside the function, so a run
        // with it off is distinguishable from a run where the function was never
        // reached. That distinction is the entire result this switch is being added
        // for, and "no APPLIED line" alone would not tell them apart.
        if (!write_local_raid_settings_after_rpc)
        {
            return;
        }

        apply_local_raid_settings_after_rpc(sm);
    }

    // hk_start_online_transit_matching: d__238, the transit-block entry that Run d__201
    // awaits. Two await points: state 0 = StartTransitMatchingPrepareAsync (TaskAwaiter<bool>
    // <>u__1, returns false -> "Transit matching aborted"), state 1 = NetworkGameMatching
    // (TaskAwaiter <>u__2). A park here with a pending awaiter names the exact stuck call.
    inline void hk_start_online_transit_matching(void* sm) {
        static sm_hook_ctx ctx;
        static sm_transition_state trans;

        int state = -9999;
        const sm_view view = begin_move_next("StartOnlineTransitMatching", ctx, sm, state);

        // Do NOT call the original StartOnlineTransitMatching: its first await is
        // StartTransitMatchingPrepareAsync (TaskAwaiter<bool> <>u__1), which never
        // completes offline and is the exact hang point (Run d__201 instr 2204, transcript
        // 2026-09-24). IsLocalTransitHop now returns true so this branch should not be
        // reached at all; if it still fires, swallow it instead of parking the client.
        logger::warn(std::format("[transitdbg] StartOnlineTransitMatching: suppressing original call (offline-hang guard), sm=0x{:x} state={}",
            reinterpret_cast<uintptr_t>(sm), state));

        const int exit_state = sm_state(ctx.sm_klass, view.base);
        dump_pending_awaiter("StartOnlineTransitMatching", ctx.sm_klass, view.base, {"<>u__1", "<>u__2"});
        log_move_next_transition("StartOnlineTransitMatching", state, exit_state,
            trans.last_enter, trans.last_exit, trans.repeat);
    }

    // The <Run>d__201 guard (native, ISIL TarkovApplication_NestedType__Run_d__201):
    //   prologue (state -1 ONLY): object_new(<>c__DisplayClass201_0) -> sm.<>8__1 = rsi;
    //     closure.profileStatus [0x10] = [raw sm+0x20]; closure.<>4__this [0x18] = [raw sm+0x28]
    //   guard: closure.profileStatus.status [obj+0x20] == Free(0) -> normal local path
    //     0x182B8E278; else _raidSettings.get_Local() -> true -> JNE 0x182B8EE17 ->
    //     NotImplementedException("Invalid profile status:" + status), builder.SetException,
    //     state=-2, closure nulled -> task dies, client parks in the menu.
    // KEY FACT (2026-09-23 retest): the closure is CREATED inside MoveNext's state -1
    // prologue, so pre-call <>8__1 is ALWAYS null ("state=4" log line) and patching
    // through the closure can never fire before the guard on first entry - which is the
    // only entry that reaches the guard. The closure's profileStatus is a reference copy
    // of the Run() PARAMETER object stored at raw sm+0x20 (dump.cs offset 0x20, boxed
    // +0x10 -> resolver offset 0x30; the earlier "different, unused copy" note was wrong:
    // the prologue literally copies [sm+0x20] into the closure). Patching THAT object
    // pre-call pre-empts the prologue's copy and the guard sees Free(0).
    // Layout cross-check (dump.cs + runtime logs): <Run>d__201 raw fields state@0x0,
    // builder@0x8, profileStatus param@0x20, <>4__this@0x28, <>8__1@0x40; boxed base =
    // raw+0x10, so resolver offsets are 0x10/0x18/0x30/0x38/0x50 (off_this=0x38 observed).
    // The throw landing's epilogue nulls closure@0x40 but NOT the parameter slots, so a
    // post-fault retry (state 0) can still patch; the game's own re-entry paths
    // (OnReadyToStartMatchingAsync d__212 etc.) re-call Run and give the patch a live
    // second chance without any forced restart.
    inline void run_keep_profile_status_free(const sm_view& view) {
        constexpr intptr_t kProfileStatusSlotOffset = 0x30; // raw sm+0x20 + boxed header 0x10
        constexpr int kStageComplete = 1;
        constexpr int kStageBaseMissing = 2;
        constexpr int kStageParamSlotNull = 4;
        constexpr int kStageProfileStatusInvalid = 6;
        constexpr int kStageNoStatusField = 7;
        constexpr int kStageStatusAlreadyFree = 8;
        constexpr int kStageNoRaidSettingsField = 9;
        constexpr int kStageRaidSettingsNull = 10;
        constexpr int kStageNotLocal = 11;
        constexpr int kStageGetLocalMissing = 12;
        constexpr int kStageLayoutMismatch = 13;

        auto report_once = [](const int stage, const bool in_transition, std::string_view detail = {}) {
            static std::atomic<int> last_stage{-1};
            const int previous = last_stage.exchange(stage);
            // In-transition entries are one-shot per transit: never dedupe them away,
            // or the single line that matters during the park would be lost because a
            // menu-phase call landed on the same stage earlier in the process.
            if (previous != stage || in_transition)
            {
                const std::string extra = detail.empty() ? std::string() : std::string(" [") + std::string(detail) + "]";
                logger::debug(
                    "[transitdbg] run_keep_profile_status_free: state={} ({}), continuing Run normally{}",
                    stage,
                    stage == kStageComplete                   ? "status patched to Free(0)"
                        : stage == kStageBaseMissing          ? "sm base/owner unresolved"
                        : stage == kStageParamSlotNull        ? "profileStatus param slot [raw sm+0x20] null"
                        : stage == kStageProfileStatusInvalid ? "profileStatus object invalid"
                        : stage == kStageNoStatusField        ? "ProfileStatus.status field missing"
                        : stage == kStageStatusAlreadyFree    ? "status already Free(0)"
                        : stage == kStageNoRaidSettingsField  ? "_raidSettings field missing on TarkovApplication"
                        : stage == kStageRaidSettingsNull     ? "_raidSettings null"
                        : stage == kStageNotLocal             ? "raid settings NOT Local - online path left alone (gating working)"
                        : stage == kStageLayoutMismatch       ? "layout mismatch"
                                                              : "get_Local unresolvable - gating is off, patch SKIPPED for safety",
                    extra);
            }
        };

        if (view.base == nullptr || view.owner == nullptr)
        {
            report_once(kStageBaseMissing, false);
            return;
        }

        bool in_transition = false;
        if (FieldInfo* ts_field = il2utils::resolve_field(view.owner->klass, "_transitionStatus"))
            read_guarded(view.owner, ts_field->offset, in_transition);

        static const Il2CppClass* sm_klass = nullptr;
        static FieldInfo* state_field = nullptr;
        static FieldInfo* this_field = nullptr;
        static FieldInfo* status_value_field = nullptr;
        static FieldInfo* raid_settings_field = nullptr;

        if (sm_klass == nullptr)
        {
            sm_klass = resolve_sm_class("Run");
            if (sm_klass != nullptr)
            {
                state_field = il2utils::resolve_field(sm_klass, "<>1__state");
                this_field = il2utils::resolve_field(sm_klass, "<>4__this");
            }
        }

        // The Run() profileStatus PARAMETER slot - populated by the async stub BEFORE
        // the first MoveNext (unlike <>8__1, which the prologue creates too late).
        // Prefer the resolver field (<Run>d__201.profileStatus, boxed 0x30 = raw 0x20);
        // fall back to the raw slot constant in case the field is renamed upstream.
        Il2CppObject* profile_status = nullptr;
        if (sm_klass != nullptr)
        {
            if (FieldInfo* param_field = il2utils::resolve_field(sm_klass, "profileStatus"))
                read_guarded(view.base, param_field->offset, profile_status);
        }
        if (profile_status == nullptr)
            read_guarded(view.base, kProfileStatusSlotOffset, profile_status);

        if (profile_status == nullptr)
        {
            report_once(kStageParamSlotNull, in_transition);
            return;
        }
        if (!eft_api::is_readable_address(profile_status, sizeof(Il2CppObject)) || profile_status->klass == nullptr)
        {
            report_once(kStageProfileStatusInvalid, in_transition);
            return;
        }

        if (status_value_field == nullptr)
            status_value_field = il2utils::resolve_field(profile_status->klass, "status");
        if (status_value_field == nullptr)
        {
            report_once(kStageNoStatusField, in_transition);
            return;
        }

        // Layout tripwires: if these fire, the resolver offsets are not the boxed
        // dump.cs offsets and the patch below would write to the wrong slot.
        if (this_field != nullptr && this_field->offset != 0x38)
            report_once(kStageLayoutMismatch, in_transition,
                std::format("<>4__this@0x{:x}, expected 0x38", this_field->offset));
        if (state_field != nullptr && state_field->offset != 0x10)
            report_once(kStageLayoutMismatch, in_transition,
                std::format("<>1__state@0x{:x}, expected 0x10", state_field->offset));

        int status = 0;
        if (!read_guarded(profile_status, status_value_field->offset, status) || status == 0)
        {
            report_once(kStageStatusAlreadyFree, in_transition);
            return;
        }

        // Only the local path reaches the throwing landing; online settings take the
        // game's own reconciliation branch and must be left alone.
        if (raid_settings_field == nullptr)
            raid_settings_field = il2utils::resolve_field(view.owner->klass, "_raidSettings");
        if (raid_settings_field == nullptr)
        {
            report_once(kStageNoRaidSettingsField, in_transition);
            return;
        }

        Il2CppObject* raid_settings = nullptr;
        if (!read_guarded(view.owner, raid_settings_field->offset, raid_settings) || raid_settings == nullptr)
        {
            report_once(kStageRaidSettingsNull, in_transition);
            return;
        }
        if (!eft_api::is_readable_address(raid_settings, sizeof(Il2CppObject)) || raid_settings->klass == nullptr)
        {
            report_once(kStageRaidSettingsNull, in_transition);
            return;
        }

        Il2CppObjectInstance raid_settings_instance(raid_settings);
        auto m_get_local = raid_settings_instance.get_method<bool (*)(Il2CppObject*)>("get_Local", 0);
        if (m_get_local == nullptr)
        {
            report_once(kStageGetLocalMissing, in_transition);
            return;
        }
        if (!m_get_local(raid_settings))
        {
            report_once(kStageNotLocal, in_transition);
            return;
        }

        il2utils::try_write_field(profile_status, status_value_field, 0);  // ABI-ATTR(D): resolve_field()->offset write — hardened via try_write_field
        report_once(kStageComplete, in_transition);
        // This session entered its raid through the transit patch: record it so the
        // raid-start guard can arm once the destination raid ACTUALLY started
        // (hk_local_raid_started). Arming here (mid-transit) is what made the
        // Transit -> Exfil -> Infil flow hard to test — the guard should only be
        // "set in stone" when the raid has genuinely started.
        g_raid_start_guard.transit_patched.store(true, std::memory_order_release);

        std::string location;
        if (FieldInfo* location_field = il2utils::resolve_field(profile_status->klass, "location"))
        {
            Il2CppString* raw = nullptr;
            if (read_guarded(profile_status, location_field->offset, raw))
                location = safe_string(raw);
        }
        std::string sid;
        if (FieldInfo* sid_field = il2utils::resolve_field(profile_status->klass, "sid"))
        {
            Il2CppString* raw = nullptr;
            if (read_guarded(profile_status, sid_field->offset, raw))
                sid = safe_string(raw);
        }
        logger::warn(std::format(
            "[transitdbg] run_keep_profile_status_free: captured ProfileStatus.status {} -> Free(0) (location='{}' sid='{}') so <Run>d__201 cannot reach the 0x182B8EE17 NotImplementedException landing",
            status, location, sid));
    }

    // hk_handle_exceptions: TasksExtensions.HandleExceptions(Task[, object]) is the
    // swallow point for the transit-path task - Run d__201 is launched through it and
    // the 2026-09-22 evidence chain ends there. Hooking it names an actual fault with
    // its real exception type and message, which beats probing undocumented builder
    // struct internals. Healthy tasks log nothing.
    using handle_exceptions_sig = void (*)(Il2CppObject*, Il2CppObject*);

    inline void log_seh_trip(const char* tag) {
        logger::warn(std::format("[transitdbg] {}: SEH caught a fault while dumping the task", tag));
    }

    inline void log_faulted_task_body(const char* tag, Il2CppObject* task) {
        if (task == nullptr || !eft_api::is_readable_address(task, sizeof(Il2CppObject)) || task->klass == nullptr)
            return;
        Il2CppObject* exception = nullptr;
        if (auto get_exception = Il2CppObjectInstance(task).get_method<Il2CppObject* (*)(Il2CppObject*)>("get_Exception", 0))
            exception = get_exception(task);
        if (exception == nullptr || !eft_api::is_readable_address(exception, sizeof(Il2CppObject)) || exception->klass == nullptr)
            return; // not faulted - normal completion path, stay silent

        Il2CppObject* base_exception = exception;
        if (auto get_base = Il2CppObjectInstance(exception).get_method<Il2CppObject* (*)(Il2CppObject*)>("GetBaseException", 0))
        {
            Il2CppObject* inner = get_base(exception);
            if (inner != nullptr && eft_api::is_readable_address(inner, sizeof(Il2CppObject)) && inner->klass != nullptr)
                base_exception = inner;
        }
        std::string message;
        if (auto get_message = Il2CppObjectInstance(base_exception).get_method<Il2CppString* (*)(Il2CppObject*)>("get_Message", 0))
        {
            Il2CppString* raw = get_message(base_exception);
            if (raw != nullptr && eft_api::is_readable_address(raw, sizeof(Il2CppString)))
                message = safe_string(raw);
        }
        logger::warn(std::format("[transitdbg] {} FAULT: task=0x{:x} exception {}('{}')",
            tag, reinterpret_cast<uintptr_t>(task), safe_class_name(base_exception), message));
    }

    // SEH-safe wrapper (no C++ objects in this frame; see quest_esp.h convention).
    inline void log_faulted_task(const char* tag, Il2CppObject* task) {
        __try
        {
            log_faulted_task_body(tag, task);
        } __except (EXCEPTION_EXECUTE_HANDLER)
        {
            log_seh_trip(tag);
        }
    }

    inline handle_exceptions_sig o_handle_exceptions = nullptr;
    inline handle_exceptions_sig o_handle_exceptions_with_message = nullptr;
    using handle_finished_task_sig = void (*)(Il2CppObject*);
    using handle_finished_task_msg_sig = void (*)(Il2CppObject*, Il2CppObject*);
    inline handle_finished_task_sig o_handle_finished_task = nullptr;
    inline handle_finished_task_msg_sig o_handle_finished_task_with_message = nullptr;

    // HandleExceptions is the LAUNCH-time path: the same handleFinishedTask callback is
    // registered as a task continuation, and the 13:37 retest showed zero FAULT lines
    // even though Run d__201 provably faulted (exit -2 via SetException) - at launch the
    // task is never faulted yet. HandleFinishedTask(Task[, object]) is that continuation
    // itself: it runs AFTER completion, so a real fault is visible here.
    inline void hk_handle_finished_task(Il2CppObject* task) {
        log_faulted_task("HandleFinishedTask", task);
        o_handle_finished_task(task);
    }

    inline void hk_handle_finished_task_with_message(Il2CppObject* task, Il2CppObject* error_message) {
        log_faulted_task("HandleFinishedTask(msg)", task);
        o_handle_finished_task_with_message(task, error_message);
    }

    static inline void hk_handle_exceptions(Il2CppObject* task, Il2CppObject* error_message) {
        log_faulted_task("HandleExceptions", task);
        o_handle_exceptions(task, error_message);
    }

    static inline void hk_handle_exceptions_with_message(Il2CppObject* task, Il2CppObject* error_message) {
        log_faulted_task("HandleExceptions(msg)", task);
        o_handle_exceptions_with_message(task, error_message);
    }

    // hk_run_move_next: d__201, TarkovApplication's main dispatch loop. Its transit
    // block (ISIL ops 2060-2236) is the in-session transit restart path: gate on
    // TransitionStatus.InTransition [TA+0x210] -> TryGetLocationById -> MarkAsTransit ->
    // IsLocalTransitHop -> StartOnlineTransitMatching (awaited). The stuck sessions show
    // this machine never re-entering after ComebackToMainMenu completes, so per-resume
    // TransitionStatus dumps + the pending awaiter scan name what the loop is parked on.
    // Enter-state gating keeps the dumps off YieldAwaiter spin iterations.
    inline void hk_run_move_next(void* sm) {
    // Zoned and profiled as a per-ITERATION hook, not a per-frame one -- see the
    // shared comment on begin_move_next() below for the reasoning and the numbers.
        TA_ZONE_N("always_on::hk_run_move_next");        static sm_hook_ctx ctx;
        static sm_transition_state trans;

        int state = -9999;
        const sm_view view = begin_move_next("Run", ctx, sm, state);
        if (view.owner != nullptr && state != trans.last_enter)
            dump_ta_state(view.owner, "Run:resume");

        run_keep_profile_status_free(view);

        action_ring::record("forward o_run_move_next", reinterpret_cast<uintptr_t>(sm), 0);
        o_run_move_next(sm);

        const int exit_state = sm_state(ctx.sm_klass, view.base);
        // A first entry (state -1) that exits -2 is ambiguous (completion vs the
        // NotImplementedException landing); builder-internal layouts are undocumented,
        // so the HandleExceptions hook names a real fault instead. When InTransition is
        // set and the machine exits -2, say so once so the log states the suspicion.
        if (state == -1 && exit_state == -2 && ta_is_valid(view.owner))        {
            FieldInfo* ts_field = il2utils::resolve_field(view.owner->klass, "_transitionStatus");
            bool in_transition = false;
            if (ts_field != nullptr)
                read_guarded(view.owner, ts_field->offset, in_transition);
            if (in_transition)
            {
                static bool logged_once = false;
                if (!logged_once)
                {
                    logged_once = true;
                    logger::warn("[transitdbg] Run.MoveNext: first entry exited -2 while InTransition=true (fault suspected; see HandleExceptions FAULT line and run_keep_profile_status_free state)");
                }
            }
        }

                // hk_run_move_next's extra dump rides on the SAME decision the shared
        // helper made, so it cannot drift from the transition line it accompanies.
        if (log_move_next_transition("Run", state, exit_state,
                trans.last_enter, trans.last_exit, trans.repeat))
        {
            dump_all_awaiter_fields("Run", ctx.sm_klass, view.base);
        }
    }

    // ------------------------------------------------------------------------
    // MOVED OUT (dead-code cleanup): hk_transit_point_move_next and its
    // o_transit_point_move_next pointer now live in
    // module/always_on_deprecated.h. That hook was defined here but never
    // registered in init(), so it never ran. It also dereferenced the
    // state-machine struct at hardcoded offsets with no readability guard,
    // and its own comments record a segfault while walking the Dictionary
    // field. A large amount of time went into the transit screen-hang
    // investigation that produced it; the reasoning is preserved in that
    // file rather than discarded with the code. Do not re-add it blind.
    // ------------------------------------------------------------------------

    // THE HANDBOOK "DO I KNOW THIS YET" HOOK.
    //
    // EFT.HandBook.Handbook.IsDataKnown(HandbookData data) is the game's own check
    // for whether the player has discovered an item, and CreateNodeTree(onlyKnown)
    // builds the known and the full views from it. Hooking it to answer YES makes
    // the game's OWN handbook screen list every item the database knows, in the
    // game's own categories and the game's own ordering -- rather than a
    // mod-side imitation of the handbook that would have to be built and kept in
    // step with the game forever.
    //
    // It is the game's decision, not ours, and the switch only decides whether
    // we let it make it. Off means the vanilla behaviour, which is what a player
    // who has not asked for this wants.
    inline bool (*o_is_data_known)(Il2CppObject*, Il2CppObject*) = nullptr;

    inline bool hk_is_data_known(Il2CppObject* instance, Il2CppObject* data) {
        // THE QUERY, read at the moment the game asks -- see the note on
        // game_state::handbook_reveal_unknown_query for why a cached value
        // would be a race with the profile loading.
        //
        // AND WHY IT IS SAFE TO ANSWER "YES" FOR EVERYTHING.
        //
        // The worry is that this predicate is what the game PERSISTS, so
        // answering "yes" for the whole database would mark every item found on
        // the player's account. It is not: the ISIL has all four call sites,
        // and every one of them is inside Handbook.cs --
        //
        //   ValidateWishlistNodes()      x1
        //   CreateNodeTree(...)          x3
        //
        // -- and none of them writes the profile. The profile's own found-list
        // is the Encyclopedia, and the game WRITES that from the raid side, not
        // from here. So the answer changes what the handbook DISPLAYS and
        // nothing else.
        if (game_state::handbook_reveal_pending) return true;
        return o_is_data_known ? o_is_data_known(instance, data) : true;
    }

    // THE FILTER-PARAMETER HOOK, and it is the one that matters.
    //
    // Handbook.CreateNodesTree(bool onlyKnown = False, bool setChildCount = True)
    // is the game's own "build the known-items tree" entry point, and the onlyKnown
    // flag is what says "just the ones the player has found". Forcing that flag
    // off is the reveal, exactly and at the source.
    //
    // It is BETTER than hooking IsDataKnown, which was the first attempt: the
    // parameter IS the decision, so there is no question of whether some other
    // call site applies the same rule. And it covers every path that builds a
    // tree -- Init, UpdateProfile, and the per-view trees -- rather than one
    // method.
    // THE RETURN TYPE IS NOT OPTIONAL, and getting it wrong is invisible until
    // the reveal is switched on.
    //
    // The ISIL says:
    //
    //   Method: System.Collections.Generic.Dictionary`2<System.String,
    //            EFT.HandBook.HandbookNode> CreateNodesTree(
    //            System.Boolean onlyKnown = False, System.Boolean setChildCount = True)
    //
    // and Handbook.UpdateProfile stores that dictionary:
    //
    //   152 Call Handbook.CreateNodesTree, v160 @ rax_v6 (Dictionary<...>)
    //   161 Move this.<StructuredKnownItems>k__BackingField (HandbookNodes), v167
    //
    // A hook declared void SWALLOWS the return value. It appears to work --
    // the original leaves the pointer in RAX and a void hook does not touch it
    // on the way out -- but that is an accident of the calling convention, not
    // a promise: RAX is caller-saved and the compiler is free to reuse it.
    // And when the compiler does, the game is handed a NULL dictionary and
    // its own known-items tree is empty -- which looks exactly like "the
    // handbook did not bind".
    //
    // So the signature is the real one, and the value is returned.
    // THE HIDEOUT OPENED, and it is the moment the handbook becomes safe to read.
    //
    // EFT.Hideout.HideoutController.HideoutAwake() is the game's own "the hideout
    // is open" signal: IHideoutMonoBehaviour declares it and the game calls it on
    // every hideout component when the hideout opens.
    //
    // It matters for the handbook because the game loads the handbook from SERVER
    // data when the SESSION starts -- long before the hideout scene exists -- so
    // by the time the hideout opens, the tree is finished. Reading it earlier is
    // a race with the game's own construction of it, and that race is what
    // killed the 2026-10-21 11:55 session: PrepareGameJob completed at
    // 11:55:42.9, the probe read the handbook at 11:55:43.8, and the faulting
    // address (TarkovAddons+0x2BD290, which the map resolves to probe_handbook)
    // is inside that read.
    //
    // And the hideout is wanted for its own sake: the teleport amounts are worth
    // filtering exactly HERE, where the hideout's own inventory is.
    // THE "ITEM NOT EXAMINED" STATE, and it is the profile's OWN check.
    //
    // EFT.Encyclopedia.Examined(ItemTemplate) is the game's answer to "has the
    // player examined this", and the handbook's item PREVIEW asks it -- the ISIL:
    //
    //   Call Encyclopedia.Examined, returnVal3, v46.Encyclopedia, v192 (ItemTemplate)
    //
    // The preview shows "ITEM NOT EXAMINED" and every attribute as "?" because
    // that call says no, and it shows the title as "Unknown item" because the
    // item it is previewing is an EFT.InventoryLogic.UnknownItem -- the
    // placeholder the profile's serializer substitutes for an unexamined item,
    // and whose template is a static "Unknown item" one.
    //
    // So ONE hook covers the whole panel: answering "yes" makes the preview treat
    // the item as known, and it then shows the REAL name and the REAL attributes,
    // because the values come from the template and the title from the item.
    //
    // It is SAFE to answer yes, and that is worth saying because a predicate
    // that the game PERSISTS would be the dangerous kind. This one is a READ:
    // the profile's found-list is written by Profile.LearnInEncyclopedia, which
    // is a different method on a different class, and nothing here writes it.
    inline bool (*o_encyclopedia_examined)(Il2CppObject*, Il2CppObject*) = nullptr;

    inline bool hk_encyclopedia_examined(Il2CppObject* instance, Il2CppObject* item_template) {
        if (game_state::handbook_reveal_unknown_query
            && game_state::handbook_reveal_unknown_query())
            return true;
        return o_encyclopedia_examined ? o_encyclopedia_examined(instance, item_template) : false;
    }

    inline void (*o_hideout_awake)(Il2CppObject*) = nullptr;

    inline void hk_hideout_awake(Il2CppObject* instance) {
        if (o_hideout_awake) o_hideout_awake(instance);
        game_state::hideout_open = true;
        logger::info("hideout: opened -- the handbook is safe to read now");
    }

    inline Il2CppObject* (*o_create_nodes_tree)(Il2CppObject*, bool, bool) = nullptr;

    inline Il2CppObject* hk_create_nodes_tree(Il2CppObject* instance,
        const bool onlyKnown, const bool setChildCount) {
        if (o_create_nodes_tree) {
            // THE ONE-SHOT FLAG, and not the switch.
            //
            // The switch says whether the player WANTS the reveal; the flag says
            // whether THIS tree build IS the reveal. They are different questions,
            // and the difference is what keeps the game's own known-items tree
            // intact -- the tree the found-set is read from. A standing rule would
            // make that tree the FULL tree, and then "found" and "exists" become
            // the same set, and the unknown-items feature finds nothing with no
            // error to point at.
            const bool reveal = game_state::handbook_reveal_pending;
            Il2CppObject* result = o_create_nodes_tree(instance, reveal ? false : onlyKnown,
                setChildCount);
            return result;
        }
        return nullptr;
    }

    // ---- SkillManager.Terminate() prefix skip ---------------------------------
    //
    // Ported from SPTushonka ProfileSkillsTerminatePatch (NCSA License, Copyright (c) 2026 SPTushonka). See spt-modules/LICENSE.md.
    //
    // Port of SPT ProfileSkillsTerminatePatch: keep the profile's SkillManager alive
    // across the hideout -> raid handover. The hideout player and the next raid player
    // share ONE Profile, and therefore ONE SkillManager (EFT.Profile.Skills). When the
    // hideout closes the game calls SkillManager.Terminate() on that shared instance,
    // which detaches every skill -- after which nothing gains progress in the raid.
    //
    // The C# prefix returns `skills == null || skills.Pointer != __instance.Pointer`,
    // i.e. it skips only when `skills != null && skills.Pointer == __instance.Pointer`.
    // So the Terminate is dropped exactly when the instance being terminated IS the
    // live profile's SkillManager; every other Terminate (a discarded bot/player) runs.
    //
    // FIELD CHAIN (SPT: PatchConstants.BackEndSession?.Profile?.Skills):
    //   TarkovApplication.get_Session()   -> IEftSession (EftClientBackendSession)
    //   ClientBackendSession._profile     -> EFT.Profile        (dump.cs:317119)
    //   EFT.Profile.Skills                -> SkillManager       (field 0x80, dump.cs:289913)
    //
    // TARGET: EFT.SkillManager.Terminate() -- public void, RVA 0x924620 / VA 0x180924620
    // (dump.cs:294744). Full-function hook with a trampoline; the skip is the ONLY path
    // that does not call the original, so a failed resolve falls through to the original.
    inline void (*o_skill_manager_terminate)(Il2CppObject*) = nullptr;

    // Always-on guard. true = keep the shared SkillManager alive (SPT behaviour);
    // set false to restore the vanilla Terminate unconditionally.
    inline bool skill_manager_terminate_skip = true;

    // Resolve the live profile's SkillManager, fault-safely. Every hop is guarded:
    // a null or unreadable hop returns null and the caller then calls the original.
    inline Il2CppObject* live_profile_skills() {
        Il2CppObject* app = live_last_ta();
        if (!app) return nullptr;

        const MethodInfo* get_session = eft_api::resolve_method_up(app->klass, "get_Session", 0);
        if (!get_session || !get_session->methodPointer) return nullptr;
        Il2CppObject* session = eft_api::guarded_call_0(app, get_session);
        if (!session || !eft_api::is_readable_address(session, sizeof(Il2CppObject))) return nullptr;

        FieldInfo* profile_field = il2utils::resolve_field(session->klass, "_profile");
        if (!profile_field) return nullptr;
        Il2CppObject* profile = nullptr;
        if (!read_guarded(session, profile_field->offset, profile)) return nullptr;
        if (!profile || !eft_api::is_readable_address(profile, sizeof(Il2CppObject))) return nullptr;

        FieldInfo* skills_field = il2utils::resolve_field(profile->klass, "Skills");
        if (!skills_field) return nullptr;
        Il2CppObject* skills = nullptr;
        if (!read_guarded(profile, skills_field->offset, skills)) return nullptr;
        return skills;
    }

    inline void hk_skill_manager_terminate(Il2CppObject* instance) {
        if (skill_manager_terminate_skip) {
            Il2CppObject* skills = live_profile_skills();
            if (skills != nullptr && skills == instance)
                return; // the profile's shared SkillManager: skip Terminate.
        }
        if (o_skill_manager_terminate)
            o_skill_manager_terminate(instance);
    }

    inline bool hk_ta_is_local_transit_hop(Il2CppObject* instance) {
        // WHY THE OVERRIDE EXISTS, from ISIL rather than inference.
        // TarkovApplication_NestedType__Run_d__201.txt ISIL 2161-2187 is the ONLY call site of
        // this method in the entire game, and it reads:
        //
        //     2161  Call TarkovApplication.IsLocalTransitHop -> bool
        //     2173  ConditionalJump @b320, <that bool>     // true  -> skip the block
        //     2174  Move v5235, [_raidSettings]
        //     2183  CheckEqual v2770, [_raidSettings], 0
        //     2186  ConditionalJump @b459, v2770           // null  -> skip
        //     2187  NotImplemented "psrldq xmm1,8"        // the landing
        //
        // i.e. `if (!IsLocalTransitHop()) { if (_raidSettings != null) throw NotImplemented; }`.
        // Returning true is the only thing keeping <Run>d__201 off that landing, so the
        // override is load-bearing and stays. It was NOT a suspect in the 2026-10-04
        // transit-load investigation and the earlier guess that it was is recorded as wrong.
        //
        // The real body is not a constant, for the record: `mov rax,[rcx+228h]; cmp eax,1` then
        // either returns that field or tails into `_raidSettings.<method>(false)`. So we
        // permanently skip the _raidSettings call. It has always been so and the game has run,
        // which is why it is recorded rather than changed. (The ISIL's own type annotation for
        // field 0x228 is garbage -- d__239 reads it as `ShiftRight ... JsonType.EDateTime` --
        // so treat the native form as the truth and the ISIL type as noise.)
        //
        // ---------------------------------------------------------------------------------
        // AND IT IS THE ONLY REACHABLE "THIS IS A TRANSIT" SIGNAL IN THE GAME, which is what
        // the raid-start guard was missing. MEASURED 2026-10-04 over two sessions and four
        // <Run>d__201 invocations: this fired twice, 13:05:59 and 14:27:27, and both were
        // transit comebacks (`Run:resume InTransition=true location='bigmap'`). The two
        // menu-initiated starts, 13:00:19 and 14:20:56, both `InTransition=false`, never called
        // it. So arming HERE keeps the documented "menu-initiated starts stay 100% vanilla"
        // property, which arming on a weaker signal would have thrown away.
        //
        // WHY transit_patched WAS DEAD, since this is the second attempt at the same flag and
        // the first one is why nobody noticed. It was set at exactly one place, as a side effect
        // of run_keep_profile_status_free's ProfileStatus -> Free(0) patch: the store is at :1304
        // and the `status == 0` early return is at :1258, i.e. BELOW the return that skips it.
        // A transit EXFIL is precisely the case where the status is already Free(0), so the
        // store was unreachable on the only flow the guard exists for. That shape is unchanged
        // since the flag was introduced in f0ec04a7 (09-23 22:04, "broken again"), where the
        // return is at :1069-1072 and the store at :1117. It has therefore never armed, which
        // is why no log has ever contained "raid-start guard armed".
        //
        // WHY THAT WAS NEVER CAUGHT: docs/SOLVED.md records the guard as SOLVED at lines 13, 99 and
        // 163, and line 99 claims "12:41-12:44 Streets trace confirms passthrough works
        // end-to-end". The passthrough rule only runs inside should_suppress, which needs the
        // window open, which needs armed -- but "no duplicate matching happened" is equally
        // consistent with a guard that never armed at all. The two states are indistinguishable
        // from a trace, so an inert mechanism passes the same test as a working one.
        //
        // ---------------------------------------------------------------------------------
        // DIAGNOSTIC 2026-10-04: the REAL answer, next to ours. See the note above on the real
        // body (`mov rax,[rcx+228h]; cmp eax,1`, then either return that field or TAIL INTO
        // `_raidSettings.<method>(false)`). Our unconditional `return true` therefore does
        // not merely assert a value the game might already hold -- it SKIPS that
        // `_raidSettings` call entirely, which the note above already records twice.
        //
        // Why it matters now: 9 menu-initiated raids loaded and 4 transit comebacks did not
        // (2026-10-04, measured from "Loading in at" to the first playable frame). On a menu
        // start the game's own answer is false and skipping the throw is exactly what we
        // want. On a transit comeback it may be TRUE -- and then we are discarding the
        // game's decision rather than agreeing with it, and the distinction has never been
        // in the log. This line is the only thing that settles it.
        //
        // SAFETY. Calling the original was checked before doing it: `_raidSettings` and
        // `get_RaidMode` are only ever READ here (:350-390), and the hooked `get_raidSettings`
        // is a TarkovApplication PROPERTY, not a RaidSettings method -- so the tail cannot
        // re-enter `modify_raid_settings` or any other hook of ours, and cannot mutate the
        // state this comparison is reading. It is still an unknown managed call on the game's
        // own thread, so it is wrapped: an exception escaping into <Run>d__201 would be a
        // behaviour change caused by a diagnostic, which is the failure mode this repo keeps
        // paying for.
        //
        // The RETURN VALUE IS UNCHANGED -- this observes, it does not experiment. We still
        // force true, because letting a real `false` reach the NotImplemented landing is a
        // different and much less safe test than reading what the game would have said.
        bool real_answer = false;
        bool real_answered = false;
        if (o_ta_is_local_transit_hop != nullptr) {
            try {
                real_answer = o_ta_is_local_transit_hop(instance);
                real_answered = true;
            } catch (...) {
                real_answered = false;
            }
        }

        const bool first = !g_raid_start_guard.transit_patched.exchange(true, std::memory_order_acq_rel);
        logger::debug("hk_ta_is_local_transit_hop; ret true{}",
            first ? " (transit_patched armed)" : " (transit_patched already set)");

        // Once per DISTINCT answer, not once per call. <Run>d__201 spins during a transit --
        // that is why hk_run_move_next is zoned as a per-ITERATION boundary -- and a per-call
        // line here is how the 1,688-lines-per-minute transitdbg flood happened. Keying on the
        // pair also guarantees the interesting case is logged even if it is the common one:
        // if the real answer is constant, this prints once; if it flips mid-session, the flip
        // is exactly what needs recording.
        static int last_reported = -1;
        const int key = (real_answered ? 2 : 0) + (real_answer ? 1 : 0);
        if (key != last_reported) {
            last_reported = key;
            std::string verdict;
            if (!real_answered) {
                verdict = "could not read the original (hook pointer null, or it threw) -- "
                          "the comparison is unavailable, not evidence of agreement";
            } else if (real_answer) {
                verdict = "AGREE: the game would have returned true as well, so forcing true is "
                          "harmless here -- but our override still skips the _raidSettings "
                          "call its real body makes";
            } else {
                verdict = "DISAGREE: the game returned false and we override it. That override is "
                          "the only thing keeping <Run>d__201 off the NotImplemented landing, so "
                          "this cannot be relaxed without a different test.";
            }
            logger::debug("hk_ta_is_local_transit_hop: REAL={} FORCED=true : {}",
                (!real_answered ? "<unavailable>" : (real_answer ? "true" : "false")), verdict);
        }
        return true;
    }

    inline bool hk_rs_need_to_go_online_in_pve(Il2CppObject* instance) {
        logger::debug("hk_rs_need_to_go_online_in_pve; ret false");
        // Fresh PLAY flow starting: close any stale load window so this new session's
        // matching/create run untouched.
        raid_start_guard_disarm("fresh PLAY flow (need_to_go_online)");
        return false;
        //return o_rs_need_to_go_online_in_pve(instance);
    }

    inline bool hk_rs_need_to_go_offline_in_pve(Il2CppObject* instance) {
        logger::debug("hk_rs_need_to_go_offline_in_pve; ret true");
        return true;
        //return o_rs_need_to_go_offline_in_pve(instance);
    }

    // ===================== transit save-status diagnostics =====================
    // Post-raid flow seen during transit hangs:
    //   ShowTransitSaveWaitScreen (d__239) -> fade to black ->
    //   AwaitGameOverSaveStatusAsync (d__169, while(!received) await Task.Yield(), no
    //   timeout) -> ComebackToMainMenu (d__236). OnGameEnd (d__232) zeroes TransitionStatus
    //   and calls RaidSettings.ClearTransit whenever result != ExitStatus.Transit, which
    //   is what silently disables the transit branch in Run d__201.
    // If the server game-over-save RPC never arrives, the app parks behind the black
    // screen at d__169 with no way out. These hooks log where it parks; the two hotkey
    // actions dump state / force-unblock the wait.

    // hk_await_game_over_save_status_move_next: d__169. Re-entry with state==0 while
    // saveStatusReceived==false means the server RPC never arrived and the app is parked
    // here forever (the loop has no timeout).
    inline void hk_await_game_over_save_status_move_next(void* sm) {
    // Zoned because this hook is a per-ITERATION boundary, not a per-frame one: the
    // TarkovApplication state machine yields and resumes many times inside a single frame,
    // and during a transit it can spin. Nothing in the profile could say how often any of
    // these six fire or what they cost, which is why the 1,688-lines-per-minute transitdbg
    // flood had to be diagnosed by reading the log by hand.
    //
    // Cheap in normal play and bounded in a transit: always_on::read_guarded, which
    // sm_state() calls once per iteration, measured 21 calls/min in the 20-minute capture,
    // so the hook itself was near-idle outside a transit.
        TA_ZONE_N("always_on::hk_await_game_over_save_status");        static const Il2CppClass* sm_klass = nullptr;
        if (sm_klass == nullptr) sm_klass = resolve_sm_class("AwaitGameOverSaveStatusAsync");
        static bool logged_shape = false;
        static int poll_count = 0;

        const sm_view view = make_sm_view(sm_klass, sm, ta_klass());
        if (!logged_shape)
        {
            logged_shape = true;
            log_sm_shape("AwaitGameOverSaveStatus", sm_klass, sm, view);
        }

        const int state = sm_state(sm_klass, view.base);
        if (view.owner != nullptr) g_last_ta = view.owner;
        const bool received = ta_save_status_received(view.owner);
        ++poll_count;

        if (received || state != 0 || poll_count <= 3 || poll_count % 120 == 0)
        {
            dump_ta_state(view.owner, "AwaitGameOverSaveStatus");
        }

        action_ring::record("forward o_await_game_over_save_status_move_next", reinterpret_cast<uintptr_t>(sm), 0);
        o_await_game_over_save_status_move_next(sm);
    }

    // hk_show_transit_save_wait_screen_move_next: d__239. Fades to black, then awaits
    // AwaitGameOverSaveStatusAsync.
    inline void hk_show_transit_save_wait_screen_move_next(void* sm) {
    // Zoned because this hook is a per-ITERATION boundary, not a per-frame one: the
    // TarkovApplication state machine yields and resumes many times inside a single frame,
    // and during a transit it can spin. Nothing in the profile could say how often any of
    // these six fire or what they cost, which is why the 1,688-lines-per-minute transitdbg
    // flood had to be diagnosed by reading the log by hand.
    //
    // Cheap in normal play and bounded in a transit: always_on::read_guarded, which
    // sm_state() calls once per iteration, measured 21 calls/min in the 20-minute capture,
    // so the hook itself was near-idle outside a transit.
        TA_ZONE_N("always_on::hk_show_transit_save_wait_screen");        static sm_hook_ctx ctx;
        int state = -9999;
        const sm_view view = begin_move_next("ShowTransitSaveWaitScreen", ctx, sm, state);
        dump_ta_state(view.owner, "ShowTransitSaveWaitScreen:enter");

        action_ring::record("forward o_show_transit_save_wait_screen_move_next", reinterpret_cast<uintptr_t>(sm), 0);
        o_show_transit_save_wait_screen_move_next(sm);

    }

    // hk_on_game_end_move_next: d__232. result[0] == 5 (ExitStatus.Transit) keeps the
    // TransitionStatus; anything else zeroes it and calls RaidSettings.ClearTransit
    // (ISIL 669/672: ConditionalJump skips the clear block when result == 5).
    inline void hk_on_game_end_move_next(void* sm) {
    // Zoned because this hook is a per-ITERATION boundary, not a per-frame one: the
    // TarkovApplication state machine yields and resumes many times inside a single frame,
    // and during a transit it can spin. Nothing in the profile could say how often any of
    // these six fire or what they cost, which is why the 1,688-lines-per-minute transitdbg
    // flood had to be diagnosed by reading the log by hand.
    //
    // Cheap in normal play and bounded in a transit: always_on::read_guarded, which
    // sm_state() calls once per iteration, measured 21 calls/min in the 20-minute capture,
    // so the hook itself was near-idle outside a transit.
        TA_ZONE_N("always_on::hk_on_game_end");        static sm_hook_ctx ctx;
        int state = -9999;
        const sm_view view = begin_move_next("OnGameEnd", ctx, sm, state, "<OnGameEnd>d__269");

        int result_raw = -1;
        FieldInfo* result_field = ctx.sm_klass ? il2utils::resolve_field(ctx.sm_klass, "result") : nullptr;
        if (result_field != nullptr) read_guarded(view.base, result_field->offset, result_raw);
        Il2CppString* profile_id = nullptr;
        FieldInfo* profile_field = ctx.sm_klass ? il2utils::resolve_field(ctx.sm_klass, "profileId") : nullptr;
        if (profile_field != nullptr) read_guarded(view.base, profile_field->offset, profile_id);

        logger::debug(
            "[transitdbg] OnGameEnd.MoveNext enter state={} result[0]={} (5==Transit) profileId='{}'",
            state, result_raw, safe_string(profile_id));
        dump_ta_state(view.owner, "OnGameEnd:enter");

        // Attribution for the 2026-10-04 capture: this hook measured 7479 ms in ONE
        // call on the stuck run, and nothing inside it was accounted for. This zone
        // separates the game's own MoveNext from our per-iteration resolve_field and
        // transitdbg logging -- the two candidates are unrelated bugs, and which one it
        // is decides who fixes it. TA_ZONE_N, so it costs nothing when Tracy is detached.
        action_ring::record("forward o_on_game_end_move_next", reinterpret_cast<uintptr_t>(sm), 0);
        { TA_ZONE_N("always_on::hk_on_game_end::orig"); o_on_game_end_move_next(sm); }

        dump_ta_state(view.owner, "OnGameEnd:exit");
    }

    // hk_comeback_to_main_menu_move_next: d__236. Return-to-menu path; waitForGameOverSaveStatus
    // tells whether it will wait for the save status again.
    inline void hk_comeback_to_main_menu_move_next(void* sm) {
    // Zoned because this hook is a per-ITERATION boundary, not a per-frame one: the
    // TarkovApplication state machine yields and resumes many times inside a single frame,
    // and during a transit it can spin. Nothing in the profile could say how often any of
    // these six fire or what they cost, which is why the 1,688-lines-per-minute transitdbg
    // flood had to be diagnosed by reading the log by hand.
    //
    // Cheap in normal play and bounded in a transit: always_on::read_guarded, which
    // sm_state() calls once per iteration, measured 21 calls/min in the 20-minute capture,
    // so the hook itself was near-idle outside a transit.
        TA_ZONE_N("always_on::hk_comeback_to_main_menu");        static sm_hook_ctx ctx;
        int state = -9999;
        const sm_view view = begin_move_next("ComebackToMainMenu", ctx, sm, state);

        bool wait_for_save = false;
        FieldInfo* wait_field = ctx.sm_klass ? il2utils::resolve_field(ctx.sm_klass, "waitForGameOverSaveStatus") : nullptr;
        if (wait_field != nullptr) read_guarded(view.base, wait_field->offset, wait_for_save);

        logger::debug(
            "[transitdbg] ComebackToMainMenu.MoveNext enter state={} waitForGameOverSaveStatus={}",
            state, wait_for_save);
        dump_ta_state(view.owner, "ComebackToMainMenu:enter");

        // Defensive raid-end edge for the comeback path: LocalRaidEnded is the primary
        // clearer of is_in_raid, but the comeback can run while it is still true
        // (LocalRaidEnded missed). set_in_raid(false) is idempotent and owns the epoch
        // bump + world-reset, so this is a no-op when the event already ran.
        game_state::set_in_raid(false);

        // GC Phase 0 return-to-menu baseline: this hook resumes many times per
        // call, so latch on the world epoch and emit one sample per new epoch.
        {
            static unsigned long long logged_menu_epoch = ~0ull;
            const unsigned long long epoch =
                game_state::world_epoch.load(std::memory_order_relaxed);
            if (epoch != logged_menu_epoch) {
                logged_menu_epoch = epoch;
                il2cpp::gc_stats::log_stats("menu", epoch,
                    game_state::is_in_raid.load(std::memory_order_relaxed));
            }
        }

        // Attribution for the 2026-10-04 capture: this hook measured 7479 ms in ONE
        // call on the stuck run, and nothing inside it was accounted for. This zone
        // separates the game's own MoveNext from our per-iteration resolve_field and
        // transitdbg logging -- the two candidates are unrelated bugs, and which one it
        // is decides who fixes it. TA_ZONE_N, so it costs nothing when Tracy is detached.
        action_ring::record("forward o_comeback_to_main_menu_move_next", reinterpret_cast<uintptr_t>(sm), 0);
        { TA_ZONE_N("always_on::hk_comeback_to_main_menu::orig"); o_comeback_to_main_menu_move_next(sm); }

    }

    // hk_prepare_game_job_move_next: d__183. The transit-comeback park resolves here:
    // d__236 state 5 awaits PrepareGame (d__151), which awaits PrepareGameJob; nothing
    // upstream resumes until this machine completes, so its last suspended state names
    // the operation the comeback is stuck behind. Identical consecutive transitions are
    // suppressed because the YieldAwaiter states repeat while the machine spins.
    inline void hk_prepare_game_job_move_next(void* sm) {
    // See hk_run_move_next for why this hook is zoned; same reasoning, same numbers.
        TA_ZONE_N("always_on::hk_prepare_game_job");        static sm_hook_ctx ctx;
        static sm_transition_state trans;

        int state = -9999;
        const sm_view view = begin_move_next("PrepareGameJob", ctx, sm, state);

        // Attribution for the 2026-10-04 capture: this hook measured 7479 ms in ONE
        // call on the stuck run, and nothing inside it was accounted for. This zone
        // separates the game's own MoveNext from our per-iteration resolve_field and
        // transitdbg logging -- the two candidates are unrelated bugs, and which one it
        // is decides who fixes it. TA_ZONE_N, so it costs nothing when Tracy is detached.
        action_ring::record("forward o_prepare_game_job_move_next", reinterpret_cast<uintptr_t>(sm), 0);
        { TA_ZONE_N("always_on::hk_prepare_game_job::orig"); o_prepare_game_job_move_next(sm); }

        // THE HANDBOOK PROBE, kicked off HERE, and the player chose this moment.
        //
        // PrepareGameJob is the game's own transition INTO a raid: the scene is
        // fully built, the session exists, and the handbook -- which is SERVER data,
        // loaded when the session starts -- is definitely alive. The probe's other
        // home, application_update, is every frame of the whole session including
        // the ones where the game is still building the scene, and that is where it
        // crashed: at 3 s it took the process down, at 10 s it did not, and what it
        // was waiting for was the scene to finish.
        //
        // view.owner is the validated <>4__this of PrepareGameJob's state machine,
        // which is the TarkovApplication itself -- so the probe gets the application
        // for FREE and skips the scene-wide FindObjectsOfType entirely, which is both
        // the expensive call and the crash-prone one.
        //
        // It runs AFTER the game's own MoveNext, so the raid preparation has
        // already happened and the session is in the state the probe wants.
        //
        // The application is cached here -- view.owner is the validated
        // <>4__this of PrepareGameJob's state machine, which IS the
        // TarkovApplication -- so the probe gets it for free and never does the
        // scene-wide FindObjectsOfType, which the repo measured at 8.4 ms average
        // and 135 ms PEAK. The peak is the hitch a player feels.
        //
        // The probe is NOT called from here: the handbook is still being fetched
        // from the server at this instant, and the probe's own gate -- Handbook.Items
        // non-null, the "IS IT BUILT?" check in eft_api::probe_handbook -- is what
        // waits for it. No wall-clock timer.
        const int exit_state = sm_state(ctx.sm_klass, view.base);

        if (view.owner && !game_state::handbook_app_hint) {
            game_state::handbook_app_hint = view.owner;
        }
        dump_pending_awaiter("PrepareGameJob", ctx.sm_klass, view.base);
        log_move_next_transition("PrepareGameJob", state, exit_state,
            trans.last_enter, trans.last_exit, trans.repeat);
    }

    // hk_apply_game_over_save_status: arrival of the server save-status RPC. ErrorCode != 0
    // takes the destructive branch: TransitionStatus = default + RaidSettings.ClearTransit
    // (TarkovApplication.txt ISIL 58-82).
    inline void hk_apply_game_over_save_status(Il2CppObject* instance, Il2CppObject* message) {
        g_last_ta = instance;

        int error_code = -1;
        bool has_aggressor = false;
        int experience = 0;
        if (message != nullptr && eft_api::is_readable_address(message, sizeof(Il2CppObject)) && message->klass != nullptr)
        {
            FieldInfo* error_field = il2utils::resolve_field(message->klass, "<ErrorCode>k__BackingField");
            if (error_field) read_guarded(message, error_field->offset, error_code);
            FieldInfo* aggressor_field = il2utils::resolve_field(message->klass, "<HasAggressor>k__BackingField");
            if (aggressor_field) read_guarded(message, aggressor_field->offset, has_aggressor);
            FieldInfo* exp_field = il2utils::resolve_field(message->klass, "<Experience>k__BackingField");
            if (exp_field) read_guarded(message, exp_field->offset, experience);
        }

        logger::warn(std::format(
            "[transitdbg] ApplyGameOverSaveStatus ErrorCode={} hasAggressor={} experience={} (ErrorCode!=0 zeroes TransitionStatus + ClearTransit)",
            error_code, has_aggressor, experience));

        action_ring::record("forward o_apply_game_over_save_status", reinterpret_cast<uintptr_t>(instance), 0);
        o_apply_game_over_save_status(instance, message);

        dump_ta_state(instance, "ApplyGameOverSaveStatus:after");
    }

    // hk_fail_game_over_save_status: local failure path (e.g. disconnect) also releases
    // the d__169 wait, but the save is lost.
    inline void hk_fail_game_over_save_status(Il2CppObject* instance, Il2CppString* reason) {
        g_last_ta = instance;
        logger::warn(std::format("[transitdbg] FailGameOverSaveStatus reason='{}'",
            safe_string(reason)));
        action_ring::record("forward o_fail_game_over_save_status", reinterpret_cast<uintptr_t>(instance), 0);
        o_fail_game_over_save_status(instance, reason);
        dump_ta_state(instance, "FailGameOverSaveStatus:after");
    }

    // Manual probe: force-release the GameOverSaveStatus wait to see whether the flow
    // resumes (diagnostic hammer, bound from the hotkeys panel).
    inline void probe_force_save_status_received() {
        Il2CppObject* ta = live_last_ta();
        if (!ta_is_valid(ta))
        {
            logger::warn(std::format("[transitdbg] force_save_status: no valid TarkovApplication captured (ta=0x{:x})",
                reinterpret_cast<uintptr_t>(ta)));
            return;
        }

        FieldInfo* received_field =
            il2utils::resolve_field(ta->klass, "<GameOverSaveStatusReceived>k__BackingField");
        if (received_field == nullptr)
        {
            logger::warn("[transitdbg] force_save_status: <GameOverSaveStatusReceived> not found");
            return;
        }

        const auto address = reinterpret_cast<uintptr_t>(ta) + received_field->offset;
        if (!eft_api::is_readable_address(reinterpret_cast<const void*>(address), sizeof(bool)))
        {
            logger::warn(std::format("[transitdbg] force_save_status: field address 0x{:x} not readable", address));
            return;
        }
        *reinterpret_cast<bool*>(address) = true;
        logger::warn("[transitdbg] force_save_status: GameOverSaveStatusReceived forced to true");
        dump_ta_state(ta, "force_save_status");
    }

    // ---- PLAYER CAMERA FIXED-UPDATE HOOK (always-on) ---------------------------
    //
    // PlayerCameraController.FixedUpdate is the main-thread choke point the ESP/optics
    // camera cache (eft_api::g_cached_fps_camera / g_cached_optic_camera) is refreshed
    // from. It must be installed HERE rather than in PlayerModule, because the camera
    // cache is shared infrastructure that the ESP and the optics pipeline consume even
    // when TA_DISABLE_MODULES=Player is set. The Player module's speed feature registers
    // a step below; the camera refresh itself is unconditional.
    using fixed_update_sig = void (*)(Il2CppObject*, const MethodInfo*);
    inline fixed_update_sig o_player_camera_controller_fixed_update = nullptr;

    // The optional Player-module speed step, null when that module is disabled or has
    // not run init(). Called after the camera refresh so the two concerns stay in one
    // hook and the method is never double-hooked.
    using player_speed_step_sig = void (*)(Il2CppObject*);
    inline player_speed_step_sig g_player_speed_step = nullptr;
    inline void register_player_speed_step(player_speed_step_sig step) {
        g_player_speed_step = step;
    }

    inline void hk_player_camera_controller_fixed_update(Il2CppObject* instance, const MethodInfo* method_info) {
        o_player_camera_controller_fixed_update(instance, method_info);

        // The game callback must establish CameraManager before the cache reads it.
        if (instance)
        {
            eft_api::refresh_camera_cache_on_main_thread(instance);
        }

        if (g_player_speed_step)
            g_player_speed_step(instance);
    }

    // ---------------------------------------------------------------------
    // install_offline_and_spt() -- the offline-forcing + SPT-ported hook set.
    //
    // Called from init() only when spt_loader::g_spt_loader_present is false.
    // SPT's own loader already applies these patches (ForceRaidModeToLocal,
    // DisableUseBSGServersCheckbox, ProfileSkillsTerminate, the cutscene and
    // final-mission patches, and its own offline forcing), so installing the
    // ported copies would double-apply them. The mod's own non-SPT hooks
    // (camera cache, handbook, hideout, transit diagnostics, raid-state
    // tracking) live directly in init() and are never gated.
    // ---------------------------------------------------------------------
    inline void install_offline_and_spt() {
        // The card's saved values are loaded by ConfigModule in
        // ModuleManager::init(), which runs before this function. A null gate
        // answers ON, so a build without the card keeps the original behaviour.
        const spt_bugfixes::toggles& gates = spt_bugfixes::g_toggles;

        // ---- offline forcing + ForceRaidModeToLocalPatch -----------------------
        if (spt_bugfixes::toggles::on(gates.offline_raid)) {
            const Il2CppClass* tarkov_application = il2utils::resolve_class(
                assembly_csharp, "EFT", "TarkovApplication");

            // always offline raid and location unlock
            const Il2CppClass* match_maker_selection_location_screen = il2utils::resolve_class(
                assembly_csharp, "EFT.UI.Matchmaker", "MatchMakerSelectionLocationScreen");
            il2utils::hook_method_deferred(match_maker_selection_location_screen, "DisplayLocation", 1,
                hk_display_location,
                &o_display_location);

            // Transit resolves its target directly, bypassing the selection screen.
            // Apply the same PvE-local flags here so destinations such as Icebreaker
            // cannot fall back to the online matchmaking route.
            const Il2CppClass* client_transit_controller = il2utils::resolve_class(
                assembly_csharp, "EFT", "ClientTransitController");
            il2utils::hook_method_deferred(client_transit_controller, "TryGetLocation", 2,
                hk_try_get_location,
                &o_try_get_location);

            // ForceLocal (SPT ForceRaidModeToLocalPatch) call site.
            il2utils::hook_async_method_deferred(tarkov_application, "OnReadyToStartMatchingAsync", 0,
                hk_on_ready_to_start_matching_async,
                &o_on_ready_to_start_matching_async);

            il2utils::hook_method_deferred(tarkov_application, "TryGetLocationById", 2,
                hk_try_get_location_by_id,
                &o_try_get_location_by_id);

            il2utils::hook_method_deferred(tarkov_application, "IsLocalTransitHop", 0,
                hk_ta_is_local_transit_hop,
                &o_ta_is_local_transit_hop);

            // offline transits
            const Il2CppClass* transit_controller = il2utils::resolve_class(
                assembly_csharp, "EFT", "LocalTransitController");
            il2utils::hook_method_deferred(transit_controller, "Transit", 5,
                hk_transit,
                &o_transit);

            // EGameType write hook: rewrite AbstractGame.GameType writes to Offline
            // except Hideout. Deferred like every other hook; see hk_set_game_type for
            // the inlining caveat (the game writes this field inline in
            // AbstractGame.Create, so this hook covers only non-inlined callers).
            const Il2CppClass* abstract_game = il2utils::resolve_class(
                assembly_csharp, "EFT", "AbstractGame");
            il2utils::hook_method_deferred(abstract_game, "set_GameType", 1,
                hk_set_game_type, &o_set_game_type);

            const Il2CppClass* raid_settings = il2utils::resolve_class(
                assembly_csharp, "EFT", "RaidSettings");
            il2utils::hook_method_deferred(raid_settings, "NeedToGoOnlineInPve", 1,
                hk_rs_need_to_go_online_in_pve,
                &o_rs_need_to_go_online_in_pve);
            il2utils::hook_method_deferred(raid_settings, "NeedToGoOfflineInPve", 1,
                hk_rs_need_to_go_offline_in_pve,
                &o_rs_need_to_go_offline_in_pve);
        }

        // ---- DisableUseBSGServersCheckbox -------------------------------------
        if (spt_bugfixes::toggles::on(gates.bsg_servers_checkbox)) {
            const Il2CppClass* location_info_panel = il2utils::resolve_class(
                assembly_csharp, "EFT.UI", "LocationInfoPanel");
            il2utils::hook_method_deferred(location_info_panel, "HandlePveServerModeBlock", 1,
                hk_handle_pve_server_mode_block,
                &o_handle_pve_server_mode_block);
        }

        // ---- ProfileSkillsTerminatePatch --------------------------------------
        if (spt_bugfixes::toggles::on(gates.skill_manager)) {
            const Il2CppClass* skill_manager = il2utils::resolve_class(
                assembly_csharp, "EFT", "SkillManager");
            il2utils::hook_method_deferred(skill_manager, "Terminate", 0,
                hk_skill_manager_terminate, &o_skill_manager_terminate);
        }

        // ---- CutsceneUpdateGuard / BlackScreenShow / matchmaker buttons -------
        // All four live in one header but each hook group has its own toggle.
        spt_cutscene_matchmaker::install(gates);

        // ---- TimelineBankPatches + TimelineRigPatches -------------------------
        if (spt_bugfixes::toggles::on(gates.timeline)) {
            spt_timeline::install();
        }

        // ---- TriggerCutscenePatches + ServerActionPatches ---------------------
        if (spt_bugfixes::toggles::on(gates.cutscene_actions)) {
            spt_cutscene_actions::install();
        }

        // ---- Terminal final-mission director ----------------------------------
        // NOTE: the upstream "Strip the Terminal profile before spawn" patch is
        // deliberately NOT ported (the inventory strip here stays observe-only).
        if (spt_bugfixes::toggles::on(gates.final_mission)) {
            spt_final_mission::install();
        }

        // ---- TripwireManagerPatch (local raid tripwire manager) ---------------
        if (spt_bugfixes::toggles::on(gates.tripwire_manager)) {
            spt_tripwire::install();
        }

        // ---- CutsceneSkipPatches (solo skip) ----------------------------------
        if (spt_bugfixes::toggles::on(gates.cutscene_skip)) {
            spt_cutscene_skip::install();
        }

        // ---- LootContainerDestroyListPatch ------------------------------------
        if (spt_bugfixes::toggles::on(gates.loot_container)) {
            spt_loot_container::install();
        }

        // ---- ElectricalCabinetSelectorPatch (no event subscription) -----------
        if (spt_bugfixes::toggles::on(gates.electrical_cabinet)) {
            spt_electrical_cabinet::install();
        }
    }

    inline void init() {
        // Detect SPT's loader first, before any hook install, so the SPT-ported
        // and offline-forcing patches can be skipped when SPT already applies
        // them (avoid double-applying the same patches).
        spt_loader::detect_once();
        if (spt_loader::g_spt_loader_present) {
            logger::info("spt-loader: detected, SPT-ported patches disabled");
        }

        // set assembly csharp image
        while (!il2utils::resolve_image("Assembly-CSharp.dll"))
        {
            Sleep(100);
        }
        assembly_csharp = il2utils::resolve_image("Assembly-CSharp.dll");

        // The PlayerCameraController.FixedUpdate hook (camera cache refresh + the Player
        // module's registered speed step). Installed here, always-on, because the camera
        // cache must keep refreshing even when the Player module is disabled.
        const Il2CppClass* player_camera_controller = il2utils::resolve_class(
            assembly_csharp, "EFT.CameraControl", "PlayerCameraController");
        il2utils::hook_method_deferred(player_camera_controller, "FixedUpdate", 0,
            hk_player_camera_controller_fixed_update,
            &o_player_camera_controller_fixed_update);

        // TarkovApplication async state-machine hooks (raid-state tracking and
        // transit diagnostics -- the mod's own machinery, never SPT-ported).
        const Il2CppClass* tarkov_application = il2utils::resolve_class(
            assembly_csharp, "EFT", "TarkovApplication");
        il2utils::hook_async_method_deferred(tarkov_application, "LocalGameCreate", 5,
            hk_local_game_create,
            &o_local_game_create);
        // Unity 6: 3 args (timeAndWeather, inTransition, preparationCancellation).
        il2utils::hook_async_method_deferred(tarkov_application, "LocalGameMatching", 3,
            hk_local_game_matching,
            &o_local_game_matching);
        il2utils::hook_async_method_deferred(tarkov_application, "StartOnlineTransitMatching", 0,
            hk_start_online_transit_matching,
            &o_start_online_transit_matching);
        il2utils::hook_async_method_deferred(tarkov_application, "Run", 4,
            hk_run_move_next,
            &o_run_move_next);
        // THE HANDBOOK REVEAL HOOK, and it is installed ONCE at startup rather
        // than per raid: the method is on the Handbook class, which lives for the
        // whole session.
        //
        // A game build that renames the method costs us this ONE hook and nothing
        // else -- the switch then simply does nothing, which is the safe direction.
        if (const Il2CppClass* handbook_class =
                il2utils::resolve_class(assembly_csharp, "EFT.HandBook", "Handbook"))
        {
            il2utils::hook_method_deferred(handbook_class, "IsDataKnown", 1,
                hk_is_data_known, &o_is_data_known);
            il2utils::hook_method_deferred(handbook_class, "CreateNodesTree", 2,
                hk_create_nodes_tree, &o_create_nodes_tree);
        }

        // THE HIDEOUT-OPEN HOOK, and it is the moment the handbook becomes safe to
        // read: the game loads the handbook from SERVER data when the SESSION
        // starts, so by the time the hideout opens, the tree is finished.
        //
        // It is wanted for its own sake too -- the teleport amounts are worth
        // filtering exactly here, where the hideout's own inventory is -- so
        // this is one hook for two features rather than two hooks for one.
        if (const Il2CppClass* hideout_controller =
                il2utils::resolve_class(assembly_csharp, "EFT.Hideout", "HideoutController"))
        {
            il2utils::hook_method_deferred(hideout_controller, "HideoutAwake", 0,
                hk_hideout_awake, &o_hideout_awake);
        }

        // THE EXAMINED CHECK, and it is what makes the handbook's item PREVIEW
        // show the item instead of "Unknown item" / "not examined" / "?" for
        // every attribute. The same switch, the same query.
        if (const Il2CppClass* encyclopedia =
                il2utils::resolve_class(assembly_csharp, "EFT", "Encyclopedia"))
        {
            il2utils::hook_method_deferred(encyclopedia, "Examined", 1,
                hk_encyclopedia_examined, &o_encyclopedia_examined);
        }

        // Transit save-status diagnostics: the game parks behind the black screen when the
        // server game-over-save RPC never completes. These hooks expose where it parks.
        il2utils::hook_async_method_deferred(tarkov_application, "AwaitGameOverSaveStatusAsync", 0,
            hk_await_game_over_save_status_move_next,
            &o_await_game_over_save_status_move_next);
        il2utils::hook_async_method_deferred(tarkov_application, "ShowTransitSaveWaitScreen", 0,
            hk_show_transit_save_wait_screen_move_next,
            &o_show_transit_save_wait_screen_move_next);
        // Unity 6: 5 args (profileId, savageProfile, location, result, left); the
        // handler reads `result` and `profileId`, which only exist on this overload.
        il2utils::hook_async_method_deferred(tarkov_application, "OnGameEnd", 5,
            hk_on_game_end_move_next,
            &o_on_game_end_move_next, "<OnGameEnd>d__269");
        il2utils::hook_async_method_deferred(tarkov_application, "ComebackToMainMenu", 2,
            hk_comeback_to_main_menu_move_next,
            &o_comeback_to_main_menu_move_next);
        il2utils::hook_async_method_deferred(tarkov_application, "PrepareGameJob", 0,
            hk_prepare_game_job_move_next,
            &o_prepare_game_job_move_next);
        il2utils::hook_method_deferred(tarkov_application, "ApplyGameOverSaveStatus", 1,
            hk_apply_game_over_save_status,
            &o_apply_game_over_save_status);
        il2utils::hook_method_deferred(tarkov_application, "FailGameOverSaveStatus", 1,
            hk_fail_game_over_save_status,
            &o_fail_game_over_save_status);

        // Swallow-point visibility: any faulted task the game "handles" (Run d__201's
        // transit restart included) logs its exception type+message here.
        // HandleExceptions* fire at LAUNCH (task never faulted yet); HandleFinishedTask*
        // is the registered continuation that runs at COMPLETION, where a real fault is
        // observable - the 13:37 retest proved the completion-side hook is required.
        if (const Il2CppClass* tasks_extensions = il2utils::resolve_class(assembly_csharp, "", "TasksExtensions"))
        {
            il2utils::hook_method_deferred(tasks_extensions, "HandleExceptions", 1,
                hk_handle_exceptions, &o_handle_exceptions);
            il2utils::hook_method_deferred(tasks_extensions, "HandleExceptions", 2,
                hk_handle_exceptions_with_message, &o_handle_exceptions_with_message);
            il2utils::hook_method_deferred(tasks_extensions, "HandleFinishedTask", 1,
                hk_handle_finished_task, &o_handle_finished_task);
            il2utils::hook_method_deferred(tasks_extensions, "HandleFinishedTask", 2,
                hk_handle_finished_task_with_message, &o_handle_finished_task_with_message);
        }

        // Temporary diagnostic binds (unbound by default, set them in the hotkeys panel):
        // dump the captured TarkovApplication state / force-release the save-status wait.
        hotkeys::add_action("debug.dump_ta_state", "Dump TarkovApplication state",
            hotkeys::section::exploits,
            []() { dump_ta_state(g_last_ta, "hotkey"); });
        hotkeys::add_action("debug.force_save_status", "Force GameOverSaveStatus received",
            hotkeys::section::exploits,
            []() { probe_force_save_status_received(); });

        // The transition's session can clone/rewrite LocalRaidSettings after
        // LocalTransitController.Transit has returned. Hook the final local
        // launch entry point as well so Icebreaker cannot revert to online.
        const Il2CppClass* backend_session = il2utils::resolve_class(
            assembly_csharp, "EFT", "EftClientBackendSession");
        il2utils::hook_method_deferred(backend_session, "LocalRaidStarted", 1,
            hk_local_raid_started,
            &o_local_raid_started);

        // ExfiltrationPoint.set_Status hook: the event that replaces the exfil-eligibility
        // blind +30 s/+300 s retries with "re-take when the status actually changes". Installed
        // always-on because exfil eligibility is shared by the ESP and the teleport card, and
        // because a status change is the game's own signal that SetInitialStatus/SetStatusLogged
        // have finished building the exits.
        eft_api::install_exfil_status_hook();

        // WorldInteractiveObject.set_DoorState hook: maintains the switch-state
        // store on the game's own writes (Switch does not override the setter,
        // so the base implementation is where every Switch write lands).
        // Always-on like the exfil hook; a store miss still reads the field.
        eft_api::install_switch_set_door_state_hook();

        // GameWorld.OnLootSpawn hook: the event that replaces the loot ESP's fixed 250 ms
        // re-scan with "rebuild when loot actually spawns" (plus world/location change). Always-on
        // because the dirty flag it sets is a plain cross-module signal in game_state, and because
        // a spawn is the game's own "the loot list changed" notification -- the flag costs nothing
        // when the ESP module is disabled, and is already true for the first scan if it is enabled.
        eft_api::install_loot_spawn_hook();

        // LocalizationManager.UpdateLocales hook: bumps the locale-load
        // generation after the game inserts/merges a locale table, so the
        // item-db localization thread wakes on the load itself instead of
        // polling readiness (and a timed-out wait re-arms instead of burning
        // the one-shot pass). Always-on like the hooks above; with no waiter
        // the bump is one atomic increment.
        eft_api::install_localization_load_hook();

        // GameWorld.RegisterPlayer / UnregisterPlayer hooks: the spawn and death/removal
        // events that maintain the mod-owned alive-players store (eft_api::alive_players).
        // Observe-only: each hook forwards to the original and only notes the membership
        // change, so the store replaces the per-frame AllAlivePlayersList walk once the
        // consumers adopt it. Always-on because the store is a cross-module signal and the
        // note costs nothing when no consumer reads it yet.
        eft_api::alive_players::install_alive_players_hooks();

        // Far-teleport guard: a MidHook on the WRITER of
        // MovementContext.<SprintingSpeedPerkMultiplier>k__BackingField (0x38C), inside
        // UpdateStrengthCurveCache. Observe-only: it rejects a non-finite/absurd
        // RunSpeedMultiplier perk value at the source (skipping the store so 0x38C keeps its
        // previous value), instead of the old getter hooks that IL2CPP inlined into silence.
        // See movement_speed_guard.h.
        movement_speed_guard::install();

        // Per-frame motion READER guard: a MidHook on MovementContext.DirectApplyMotion's first
        // motion read, which rejects a non-finite motion vector (the NaN that turns into the
        // -nan(ind) transform position) at the point it would become velocity and position, and
        // clamps a near-zero/non-finite deltaTime to a finite floor before the motion/dt division
        // so the speed-hack's InputMotion read never sees a huge/Inf/NaN velocity.
        // Observe-only: it skips the apply on a non-finite vector so the NaN never reaches the
        // CharacterController Move / transform, and steers only the division's dt in xmm7.
        // See motion_nan_guard.h.
        motion_nan_guard::install();

        // _currentPosition WRITER guard: a MidHook on SimpleCharacterController.SingleMove's final
        // _currentPosition store (0xC0), the game's own write that ResolvePenetration's NaN resolved
        // point lands in. Observe-only: it rejects a non-finite position at the source, rewriting the
        // store to the cached last-finite position so _currentPosition is always written finite
        // (skipping alone left the stale NaN in the field and let the controller keep deriving from
        // it), instead of the reader-side guards above, which never see the game's own write.
        // Unconditional (no config gate). See sc_position_guard.h.
        sc_position_guard::install();

        // Transform.set_position / set_localPosition WRITER guards. The two
        // UnityEngine.Transform wrappers moved between 1.3.5.1.49322 and
        // 1.4.0.0.49581 and their old RVAs now point into unrelated code, so
        // install only when the active profile carries verified replacements.
        // Keeping the stale fallback installed here would corrupt the host
        // function and crash the render path (observed 2026-12-28).
        if (il2cpp_offsets::active_profile.find("unity6_body_unityengine_transform_set_position")
            && il2cpp_offsets::active_profile.find("unity6_body_unityengine_transform_set_local_position")) {
            transform_position_guard::install();
            transform_local_position_guard::install();
        } else {
            logger::warn("transform position guards skipped: no verified set_position/set_localPosition RVAs for this build");
        }

        // Offline-forcing + SPT-ported patches. Skipped under SPT's loader so the
        // ported patches are not double-applied on top of SPT's own (see
        // install_offline_and_spt for the full set). The mod's own non-SPT hooks
        // above are never gated.
        if (!spt_loader::g_spt_loader_present) {
            install_offline_and_spt();
        }

        // =======================================================

        logger::info("Always-Offline module loaded.");
    }
} // namespace always_on
