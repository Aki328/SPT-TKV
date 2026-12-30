#include "common.h"
#include "common_hooks.h"
#include "../util/tracy_bridge.h"
#include "../util/crash_probe.h"
#include "../util/klass_clobber.h"
#include "../il2cpp/gc_pause.h"
#include "../il2cpp/gc_stats.h"
#include "../il2cpp/gc_stress.h"
#include "footprint.h"
#include "material_catalogue.h"
#include "final_ending_map.h"
#include "grenade_throw_probe.h"
#include "eft_camera.h"
#include "main_thread_dispatch.h"

// The EVENT half of the false edge is defined OUTSIDE namespace common_hooks, as
// game_state::on_local_raid_ended_event, because ItemModule.h cannot include
// common_hooks.h (circular -- it pulls ModuleManager.h, which pulls ItemModule.h).

// The EVENT half of the false edge.
//
// Called at the very top of hk_local_raid_ended, before o_local_raid_ended runs and
// before any of our own logging, because the whole value of an event-driven edge is that
// it is earlier than any poll or timer could be. Measured 2026-10-03 22:57:09.841: our own
// "Local Raid Ended" line is the last thing known to have executed before the process
// died, so this is as early as the flag can honestly be cleared.
//
// is_in_raid is now PURELY event-driven: SET true on hk_local_game_create (always_on.h,
// the game's own LocalGameCreate), CLEARED here on LocalRaidEnded. There is no poll or
// timer backstop -- a raid always ends through this event (or the process is dying, where
// a timer could not help anyway).
void game_state::on_local_raid_ended_event() noexcept {
    // Self-describing false edge: names the trigger so a flap is attributable in the
    // log rather than surfacing as an unexplained type/status toggle downstream.
    logger::debug("game-switch: LocalRaidEnded (is_in_raid true -> false, epoch {}) trigger=LocalRaidEnded",
        game_state::world_epoch.load(std::memory_order_relaxed));
    game_state::set_in_raid(false);
}

// The one writer for game_state::is_in_raid. See the declaration for the edge design.
//
// It owns the region-memo clears BECAUSE the flag and the memos must change together,
// and because the flag is written from the game thread (hk_local_game_create in
// always_on.h and hk_local_raid_ended in ItemModule.h) while it is read from the
// render thread. Leaving the clears on a function-local `was_in_raid` in one of those
// writers would mean an event-driven edge missed them entirely.
bool game_state::set_in_raid(bool value) noexcept {
    // exchange, not a load-then-store: two writers racing on the same edge must
    // produce exactly one transition, not two, or the memos are cleared twice for one
    // boundary. The loser of the race sees its own value back and does nothing.
    if (is_in_raid.exchange(value, std::memory_order_relaxed) == value)
        return false;

    // A real transition: the scene this flag reports on is being replaced in one direction or
    // the other. This is the raid half of the world epoch (the transit half is
    // begin_world_handover), and scene_search keys its cached FindObjectsOfType lists on it --
    // a list taken in the raid that just ended must not answer for the one starting.
    game_state::bump_world_epoch();

    // GC Phase 0 baseline: one sample per real raid edge (raid_start / raid_end),
    // after the epoch bump so the sample carries the new epoch.
    il2cpp::gc_stats::log_stats(
        value ? "raid_start" : "raid_end",
        game_state::world_epoch.load(std::memory_order_relaxed),
        value);

    // Bound the region memos' lifetime to a transit.
    //
    // Both are VirtualQuery region caches over memory the game reuses. The IL2CPP GC
    // heap is committed for the process and never unmapped, but that argument does not
    // hold for a stack or a freed VirtualAlloc block -- a stale entry would trade a
    // syscall for a window in which a freed page reads as valid.
    //
    // eft_api: string-path lookups. optics::lens: the same trade on the same boundary,
    // for camera objects, component arrays and Transform chains -- all rebuilt by the
    // game on every transit, so un-cleared it answers "readable" from regions verified
    // against objects the PREVIOUS raid owned. That is not a fault; it is a silent read
    // of the wrong object, which is worse to diagnose than a crash.
    //
    // Correct in the worst case: clearing costs one VirtualQuery pair per probe until
    // the tables refill, which is exactly the pre-memo behaviour.
    eft_api::clear_probe_region_memo();
    optics::lens::clear_range_readable_table();

    // The final-ending probe is once per RAID, and this is the only free edge at
    // which a raid is known to be over. Its own world-pointer test cannot do the
    // job: the next raid's GameWorld may land on the address this one freed.
    if (!value) {
        final_ending_map::reset();
        // The grenade knobs' cumulative tallies, once per raid instead of on the
        // 5 s clock that used to fill the log with the same three lines. Same free
        // raid-end edge, which is now the single event-driven end (LocalRaidEnded).
        // The activity gate and the debug gate live in the reports.
#ifdef INCLUDE_AIMBOT
        grenade_probe::report_knobs();
#endif
    }
    return true;
}

namespace common_hooks {
    // Start one load attempt, enforcing the session attempt cap.
    //
    // Returns null once the cap is reached; callers treat null exactly as a
    // start_load() failure (back off and retry later) -- except there is no
    // later: bundle_load_given_up_ stays true, so every subsequent call returns
    // null immediately and nothing is logged again. A successful load clears the
    // cap, so a bundle rebuilt against the game's Unity still works on the next
    // transit.
    inline Il2CppObject* try_start_load() noexcept {
        if (bundle_load_given_up_)
            return nullptr;
        if (++bundle_load_attempts_ > kBundleMaxLoadAttempts) {
            bundle_load_given_up_ = true;
            if (!bundle_give_up_logged_) {
                bundle_give_up_logged_ = true;
                logger::error(std::format(
                    "chams: asset bundle load failed {} time(s); giving up for this session. "
                    "The embedded bundle's UnityFS version was patched to match the game's "
                    "2022.3.43f2; if loading still fails, chams stay off this session.",
                    bundle_load_attempts_));
            }
            return nullptr;
        }
        return asset_bundles::start_load();
    }

    // Reads the live session object's AbstractGame.<Status>k__BackingField and
    // AbstractGame.<GameType>k__BackingField and stores them into
    // game_state::live_game_status / live_game_type. The raid-diag log consumes
    // those (via live_game_is_hideout()); is_in_raid itself is no longer
    // set from them -- it is event-driven from hk_local_game_create / LocalRaidEnded.
    //
    // WHY THIS REPLACES THE set_GameType / set_Status HOOKS. Those setters are
    // one-instruction [CompilerGenerated] stores (`mov [rcx+0x48], edx; ret` /
    // `mov [rcx+0x3C], edx; ret`) that the linker ICF-folds with every other setter at the
    // same offset, and -- decisively -- the game INLINES them at its own call sites (0 direct
    // `call` instructions to either setter address). The inline hooks therefore never
    // observed the game's real writes. GameWorld also carries no reference back to the game
    // that owns it, so the only general route to the running game is a type search:
    // AbstractGame is a MonoBehaviour and there is exactly one (LocalGame, EftNetworkGame,
    // HideoutGame and NarrateGame all derive from it), so
    // UnityEngine.Object.FindFirstObjectByType(AbstractGame) finds it.
    //
    // That search is MAIN-THREAD ONLY and too expensive to run per frame, so it is CACHED:
    // re-run only when the GameWorld instance changes (a new world == a new game session),
    // and the backing fields are then read directly every frame from the cached pointer. The
    // fields are instance fields on AbstractGame at offsets 0x3C (Status) and 0x48
    // (GameType), resolved here by name so a future game build that moves them still works.
    static void refresh_live_game_state() {
        // Runs every DoWorldTick (50 Hz). Zoned so the memoised per-tick field
        // reads are distinguishable from the cold path: the first tick of a new
        // world epoch re-runs find_objects_of_type (a scene-wide allocation), and
        // that is the expensive half this zone exists to make visible.
        TA_ZONE_N("frame::refresh_live_game_state");
        static Il2CppObject* abstract_game_type = nullptr;

        if (!abstract_game_type) {
            if (const Il2CppImage* image = il2utils::resolve_image("Assembly-CSharp.dll"))
                abstract_game_type = il2utils::get_system_type(image, "EFT", "AbstractGame");
        }

        // Fail closed until a game can be found and its fields read.
        if (!abstract_game_type) {
            { static bool logged = false; if (!logged) { logged = true; logger::info("raid-diag: get_system_type(AbstractGame) FAILED"); } }
            game_state::live_game_type.store(-1, std::memory_order_relaxed);
            game_state::live_game_status.store(-1, std::memory_order_relaxed);
            return;
        }

        // The live AbstractGame is resolved from the AUTHORITATIVE bound object first,
        // and the ranked walk is now only the fallback.
        //
        // hk_local_game_create (always_on.h) captures the LocalGameCreate MoveNext's
        // freshly built LocalGame and binds it -- strong-pinned, keyed by world_epoch --
        // into game_state::bound_game. That object IS the game's own raid game, so
        // reading GameType/Status from it cannot flip to the hideout's still-live
        // AbstractGame the way a per-tick ranked walk can during a hideout->raid
        // transition.
        //
        // Re-running FindObjectsOfType every DoWorldTick allocates an Object[] each
        // tick (50 Hz); those allocations are what drive the Unity 6 GC to free
        // raid-scoped objects out from under the game (the -1 klass crash in the
        // networking coroutine). So the walk runs ONLY when the bound object is dead
        // or belongs to a different epoch (raid not created yet, hideout-only world,
        // or a teardown that never produced a new game).
        const unsigned long long epoch =
            game_state::world_epoch.load(std::memory_order_relaxed);

        // Self-describing switch state: every transition the raid gate reads (object,
        // type, status, epoch) is logged with its trigger and reason below.
        static Il2CppObject* s_prev_game = nullptr;
        static int s_prev_type = -1;
        static int s_prev_status = -1;
        static unsigned long long s_prev_epoch = 0;

        // Cache the "no game" outcome per world_epoch. The hideout-skip (02aee2a45)
        // made the ranked walk skip the hideout's type-2 AbstractGame, so a
        // hideout-only world reports "no game" (-1) every tick; without this cache the
        // walk -- a scene-wide FindObjectsOfType that allocates an Object[] each call --
        // re-runs every hideout frame. The epoch moves on every real world change
        // (set_in_raid / begin_world_handover / hk_local_game_create), which is exactly
        // when "no game" must be re-evaluated, so keying the cache on the epoch is safe:
        // a game that appears later in the same epoch is bound by bind_authoritative_game
        // and answered from the bound-object path, never from this cache.
        static bool s_no_game_cached = false;
        static unsigned long long s_no_game_epoch = 0;

        Il2CppObject* raid_game = nullptr;
        const char* switch_trigger = "none";
        const char* switch_reason = "";

        {
            Il2CppObject* bound = game_state::bound_game.get();
            const unsigned long long bound_epoch =
                game_state::bound_game_epoch.load(std::memory_order_relaxed);
            if (bound && eft_api::is_live_object(bound)) {
                TA_ZONE_N("frame::refresh_live_game_state:bound");
                // A live bound object answers regardless of the epoch it was bound at.
                // begin_world_handover (a transit) and set_in_raid(false) (raid end) bump
                // world_epoch WITHOUT replacing the AbstractGame session object, so keying
                // the pin on bound_epoch == epoch invalidates the SAME object and re-runs
                // the ranked FindObjectsOfType walk for nothing (the per-walk GC pause and
                // the -1 klass crash risk). Re-key the pin to the current epoch so a later
                // bind / comparison sees it as current, and keep answering from the
                // authoritative object. A genuinely new raid still re-binds through
                // bind_authoritative_game (hk_local_game_create) on the NEW object, so
                // eligibility is re-taken there; this branch only stops the false
                // invalidation, it never keeps a stale object past a real replacement.
                if (bound_epoch != epoch)
                    game_state::bound_game_epoch.store(epoch, std::memory_order_relaxed);
                raid_game = bound;
                switch_trigger = "bound";
            } else {
                // The bound object is dead or absent. Release the dead pin (if any) so a
                // teardown that never produces a new game does not keep it rooted, then
                // fall back to the ranked walk. The walk therefore runs only here -- on a
                // dead/absent bound -- and never per frame.
                if (bound) {
                    game_state::bound_game = nullptr;
                    game_state::bound_game_epoch.store(0, std::memory_order_relaxed);
                    switch_trigger = "bound-dead";
                } else {
                    switch_trigger = "no-bound";
                }

                // Fallback: walk all AbstractGame instances and pick the BEST one,
                // preferring raid (0/1) > narrate (3), never the hideout (2). The
                // singular FindAnyObjectByType flips between the hideout and raid game,
                // so rank to make the choice deterministic. The hideout's still-live
                // AbstractGame is what flips the oracle back to "hideout" during a
                // hideout->raid transition, so it is skipped entirely: a hideout-only
                // world now reports -1 (no game), never type 2. Skip dead elements and
                // re-run once if the first pass yielded only dead ones.
                Il2CppObject* found = nullptr;
                const bool no_game_cached = s_no_game_cached && epoch == s_no_game_epoch;
                int found_rank = 4;   // lower is better; 4 = "nothing found yet"
                // A cached "no game" starts the walk past its bound so the body (and its
                // FindObjectsOfType allocation) is skipped entirely.
                for (int attempt = (no_game_cached ? 2 : 0); attempt < 2 && !found; ++attempt) {
                    size_t count = 0;
                    Il2CppObject** games = nullptr;
                    {
                        TA_ZONE_N("frame::refresh_live_game_state:walk");
                        // FindObjectsOfType allocates an Object[] each call;
                        // pause automatic GC around it so this walk cannot be the
                        // allocation that frees a still-referenced loading object.
                        il2cpp::gc_pause_guard gc_hold("refresh game state walk");
                        games = unity::find_objects_of_type(abstract_game_type, &count);
                    }
                    if (!games || !count) break;
                    {
                        TA_ZONE_N("frame::refresh_live_game_state:scan");
                        for (size_t i = 0; i < count; ++i) {
                            Il2CppObject* g = games[i];
                            if (!g) continue;
                            if (!eft_api::is_live_object(g)) {
                                static bool logged_dead = false;
                                if (!logged_dead) {
                                    logged_dead = true;
                                    logger::info("liveness: refresh_live_game_state reacquiring AbstractGame "
                                                 "(dead element skipped)");
                                }
                                continue;
                            }
                            const int gt = Il2CppObjectInstance(g).get_field<int>("<GameType>k__BackingField");
                            if (gt < 0) continue;   // not initialised yet
                            // Hideout (type 2) is never a switchable-to game. Its
                            // still-live AbstractGame during a hideout->raid transition
                            // is what flips the oracle back to "hideout" mid-load (the
                            // hideout<->world flip), so skip it: the walk reports only a
                            // raid (0/1) or narrate (3) game, or nothing (-1) if neither
                            // is live yet.
                            if (gt == game_state::k_game_type_hideout) continue;
                            const int rank =
                                (gt == 0 || gt == 1) ? 0 :   // Offline/Online -- a real raid
                                (gt == 3) ? 1 : 2;           // Narrate / anything else
                            if (rank < found_rank) {
                                found_rank = rank;
                                found = g;
                                if (rank == 0) break;   // cannot do better than a raid game
                            }
                        }
                    }
                }
                // Re-bind the walk's result so the next tick reads it instead of walking
                // again. Publish only on a successful find; a failed walk caches "no game"
                // for this epoch so the next tick re-answers -1 instead of re-walking.
                if (found) {
                    game_state::bound_game = found;
                    game_state::bound_game_epoch.store(epoch, std::memory_order_relaxed);
                    switch_reason = "ranked-walk";
                    s_no_game_cached = false;   // a live game now exists this epoch
                } else if (!no_game_cached) {
                    s_no_game_cached = true;
                    s_no_game_epoch = epoch;
                }
                raid_game = found;
            }
        }

        if (!raid_game) {
            { static bool logged = false; if (!logged) { logged = true; logger::info("raid-diag: no live AbstractGame found"); } }
            game_state::live_game_type.store(-1, std::memory_order_relaxed);
            game_state::live_game_status.store(-1, std::memory_order_relaxed);
            return;
        }

        Il2CppObjectInstance game(raid_game);
        int status = 0;
        int type = 0;
        {
            TA_ZONE_N("frame::refresh_live_game_state:fields");
            status = game.get_field<int>("<Status>k__BackingField");
            type = game.get_field<int>("<GameType>k__BackingField");
        }
        { static Il2CppObject* last_logged = nullptr; if (last_logged != raid_game) { last_logged = raid_game; logger::info(std::format("raid-diag: AbstractGame found @0x{:x}; type={} status={}", reinterpret_cast<uintptr_t>(raid_game), type, status)); } }
        // DEBUG self-describing switch log: fires on every change of the object / type /
        // status / epoch the raid gate reads, naming old -> new values and the trigger +
        // reason that decided the change. This is what turns the (previously silent)
        // flapping into a readable cause in the log.
        if (s_prev_game != raid_game || s_prev_type != type || s_prev_status != status || s_prev_epoch != epoch) {
            logger::debug(
                "game-switch: 0x{:x} -> 0x{:x} type {} -> {} status {} -> {} epoch {} -> {} trigger={} reason={}",
                reinterpret_cast<uintptr_t>(s_prev_game),
                reinterpret_cast<uintptr_t>(raid_game),
                s_prev_type, type, s_prev_status, status, s_prev_epoch, epoch,
                switch_trigger, switch_reason);
            s_prev_game = raid_game;
            s_prev_type = type;
            s_prev_status = status;
            s_prev_epoch = epoch;
        }
        {
            TA_ZONE_N("frame::refresh_live_game_state:store");
            game_state::live_game_status.store(status, std::memory_order_relaxed);
            game_state::live_game_type.store(type, std::memory_order_relaxed);
        }
    }

    void hk_tarkov_application_update(Il2CppObject* instance) {
        // The frame boundary. With a Tracy client attached this is the outermost
        // zone in the mod, so the flame graph reads as one subtree per frame.
        //
        // Unlike the breadcrumb triple that used to live here, this is free when
        // no client is attached: tracy::profiler::Zone returns on !running()
        // before doing anything, and start() only happens from the "Start
        // Profiler" button. The breadcrumb was not free because logger::debug's
        // ARGUMENT was built by the caller -- three std::strings per frame
        // regardless of the toggle. A zone has no such argument.
        TA_ZONE_N("frame::hk_tarkov_application_update");

        // Drain main-thread-marshaled walks (item-db localization slices, etc.).
        // Runs on the Unity main thread in both menu and raid.
        main_thread::drain();

        // GC Phase 0 menu baseline: the first live update frame only, never per frame.
        static bool logged_menu = false;
        if (!logged_menu)
        {
            logged_menu = true;
            il2cpp::gc_stats::log_stats("menu",
                game_state::world_epoch.load(std::memory_order_relaxed),
                game_state::is_in_raid.load(std::memory_order_relaxed));
        }

        // A per-frame "breadcrumb N begin / dispatching / done" triple used to
        // live here, to bisect which half of this function was faulting. It is
        // gone because it was not free: logger::debug() is a no-op unless
        // "Enable Debug Log" is on, but the argument is built by the CALLER, so
        // every frame allocated and concatenated three std::strings regardless
        // of the toggle -- 3 heap allocations x 60-240 fps, discarded.
        //
        // The per-LOAD-CYCLE traces in asset_bundles.h replace it and are kept:
        // those fire once per bundle load, not once per frame, and they are what
        // proved the chams path was innocent.

        // load asset bundle from game thread
        //
        // start_load() returns null on every failure path (no writable directory,
        // unresolved method, refused file). The cycle state is "not started", so
        // without a backoff the next frame would retry immediately -- a per-frame
        // error log and a per-frame 18 KB file write for as long as the failure
        // lasts. The two cases are written out rather than sharing a label so the
        // else-if chain below still reads as the original three-state machine.
        const bool bundle_not_started = !asset_bundle_load_object;
        const bool retry_allowed = !bundle_retry_after_ms_
            || GetTickCount64() >= bundle_retry_after_ms_;
        // The chams bundle is only needed in a raid and is re-requested on the raid
        // gate anyway, so the INITIAL load is deferred to the first in-raid frame
        // instead of firing at boot. This also means each raid starts from a fresh
        // request rather than a bundle loaded before the first world existed.
        const bool in_raid = game_state::is_in_raid.load(std::memory_order_relaxed);

        if (!bundle_load_given_up_ && bundle_not_started && retry_allowed && in_raid)
        {
            if (bundle_retry_after_ms_)
            {
                logger::info("chams: retrying the asset bundle load");
                bundle_retry_after_ms_ = 0;
            }

            logger::info("Loading Asset Bundle");
            asset_bundle_load_object = try_start_load();
            if (!asset_bundle_load_object)
                bundle_retry_after_ms_ = GetTickCount64() + kBundleRetryBackoffMs;
        }
        else if (bundle_not_started)
        {
            // Waiting out the backoff. Nothing to do this frame.
        }
        else if (!asset_bundle_loaded)
        {
            // Tri-state, and the Failed arm is the point of the change. check_progress()
            // used to answer bool, so "still loading" and "finished with no bundle" were
            // indistinguishable and a failed request was polled every frame for as long as
            // it lived -- 11,903 ERROR lines over 258 s at 46/s on 2026-10-01, 85% of that
            // session's log, and never recovering because the underlying cause was a leaked
            // AssetBundle registry entry (asset_bundles::reset_bundle never called Unload).
            //
            // Failed is terminal FOR THIS REQUEST, so the request is dropped and the
            // existing backoff takes over: bundle_not_started becomes true, and the retry
            // is gated on bundle_retry_after_ms_ instead of running every frame. That reuses
            // the machinery already here for start_load failures rather than adding a
            // second timer.
            const auto state = asset_bundles::check_progress(asset_bundle_load_object);
            if (state == asset_bundles::BundleLoadState::Loaded) {
                asset_bundle_loaded = true;
                bundle_load_attempts_ = 0;
                bundle_load_given_up_ = false;
                reload_watchdog_armed_ = false; // reload completed
            }
            else if (state == asset_bundles::BundleLoadState::Failed) {
                asset_bundle_load_object = nullptr;
                bundle_retry_after_ms_ = GetTickCount64() + kBundleRetryBackoffMs;
                // The watchdog is disarmed: it exists to restart a load that is WEDGED, and
                // this load finished. Left armed it would fire once more against the null
                // request and log a second misleading "load stalled" line.
                reload_watchdog_armed_ = false;
            }
            else if (reload_watchdog_armed_ && GetTickCount64() - reload_start_ms_ > kBundleReloadTimeoutMs)
            {
                // LoadFromFileAsync never completed (wedged after a transit):
                // force-restart the cycle instead of parking on a dead bundle.
                logger::warn("Reloading chams Asset Bundle: load stalled, restarting");
                asset_bundle_load_object = try_start_load();
                reload_start_ms_ = GetTickCount64();
                if (!asset_bundle_load_object)
                {
                    // A restart that also fails must not leave the watchdog armed
                    // against a bundle that will never exist, or the next
                    // completion check restarts again immediately.
                    reload_watchdog_armed_ = false;
                    bundle_retry_after_ms_ = GetTickCount64() + kBundleRetryBackoffMs;
                }
            }
        }
        else
        {
            // After a transit the old scene unloads and Unity can destroy the
            // native AssetBundle behind our managed wrapper (chams shaders then
            // go magenta/opaque). Any module hitting a dead shader raises a
            // reload request; also self-heal if we spot the dead wrapper here.
            const bool stale_bundle =
                asset_bundles::asset_bundle && !asset_bundles::is_asset_bundle_valid();
            if (stale_bundle) asset_bundles::request_reload();

            if (asset_bundles::consume_reload_request())
            {
                logger::info("Reloading chams Asset Bundle (stale after transit)");
                asset_bundles::reset_bundle();
                asset_bundle_load_object = try_start_load();
                asset_bundle_loaded = false;
                reload_start_ms_ = GetTickCount64();
                reload_watchdog_armed_ = true;
                if (!asset_bundle_load_object)
                {
                    reload_watchdog_armed_ = false;
                    bundle_retry_after_ms_ = GetTickCount64() + kBundleRetryBackoffMs;
                }
            }
        }

        // is_in_raid is now purely event-driven (set in hk_local_game_create, cleared in
        // hk_local_raid_ended), so there is no per-frame raid-boundary work here. The old
        // world-tick-timeout backstop was removed on purpose: a raid always ends through
        // LocalRaidEnded, or the process is dying and no timer could help anyway.

        ModuleManager::get_instance()->apply([instance](Module* m) {
            m->application_update(instance);
        });

        if (o_tarkov_application_update)
        {
            // The game's own Update, not ours, and it was the largest unexplained
            // number in the 2026-10-01 profile: 1.03 ms of self time per call,
            // 43.2 s over the session, sitting inside the outer zone as cost that
            // belonged to neither this mod nor ModuleManager::apply. Zoned so the
            // outer zone's remaining self time is the mod's actual per-frame cost
            // instead of a blend of the two.
            //
            // hk_game_world_do_world_tick below gets no equivalent zone on purpose:
            // its original measured 3.1 us per call, so a zone there would be a
            // rounding error with a flame-graph entry to maintain.
            TA_ZONE_N("game::tarkov_application_update");
            o_tarkov_application_update(instance);
        }
    }
    // The hideout world (HideoutGameWorld) is a GameWorld subclass, and during a
    // hideout->raid load the game still ticks the hideout world and the destination raid
    // world ALTERNATELY (two local worlds around one boundary). A raid-live gate alone
    // (is_in_raid && live_game_is_raid()) therefore lets BOTH feed the ESP:
    // gameworld_update then alternates current_location_id / main_player_ between the
    // hideout and the raid, which is the "to and fro the hideout map" flicker. Recognise
    // the hideout world by class NAME along the klass chain (its exact class is
    // HideoutGameWorld in the dump), so its ticks can be skipped while a raid is live.
    static bool is_hideout_world(Il2CppObject* game_world) {
        for (const Il2CppClass* klass = game_world ? game_world->klass : nullptr;
             klass; klass = klass->parent) {
            if (klass->name && strcmp(klass->name, "HideoutGameWorld") == 0)
                return true;
        }
        return false;
    }

    // klass-clobber victim resolution (util/klass_clobber.h) no longer uses a
    // hardcoded class name. The watch set is now fed LIVE by the types-inflation
    // parent-flag hook (module/types_inflation_guard.h, the 0x5D890C
    // `movzx ecx,byte [rax+0x135]` read): when it observes a NON-CANONICAL /
    // garbage `klass->parent` (Il2CppClass offset 0x58, the UTF-16 JSON-fragment
    // clobber), it publishes that Il2CppClass* into klass_clobber as a live watch
    // slot via klass_clobber::publish_victim(). on_frame() then arms DR0..DR3 on
    // those classes' parent fields, so the NEXT write into an already-corrupted
    // parent is caught at the store. The old placeholder victim
    // (EFT.CameraControl.CameraManager) watched a stale class and proved nothing --
    // see docs/DECOMMISSIONED.md "klass_clobber".

    void hk_game_world_do_world_tick(Il2CppObject* game_world, float dt) {
        // Crash-probe main-thread capture (util/crash_probe.h). One relaxed atomic
        // load; records the Unity main thread's id on the first tick so a
        // worker-thread fault can also report what the main thread was doing.
        crash_probe::capture_main_thread();
        // The in-raid half of the frame. Everything under here only runs during a
        // raid, so this zone is how a profile distinguishes menu time from raid
        // time -- which the outer zone above cannot, because it also covers both.
        TA_ZONE_N("frame::hk_game_world_do_world_tick");
        // Memory sampling, here rather than in the probe's own handler because
        // this is the frame path and the probe has no per-frame entry point.
        // Ungated on is_in_raid on purpose: a leak that builds up in the menu or
        // the hideout is the same leak, and gating it here would hide exactly the
        // part of the curve that has not started falling yet. Cost when the
        // interval has not elapsed is one atomic load.
        crash_probe::tick_memory();
        // GC stress: opt-in periodic forced full GC (TA_GC_STRESS=1, default off).
        // Runs here -- the Unity main/update thread's world tick, a non-VEH site --
        // so the collection is synchronous with the game's own frame work, on the
        // kDefaultIntervalMs cadence. One atomic load when disabled. See
        // il2cpp/gc_stress.h.
        il2cpp::gc_stress::on_frame();
        // Publish the world this tick belongs to BEFORE the game's own tick runs,
        // so a shot that fires inside it (hk_initiate_shot -> live_local_player)
        // reads MainPlayer from the world the shot is firing in, never a cached
        // world left stale across a raid/transit boundary. This is the live world:
        // hk_game_world_do_world_tick is the game's own world tick, and the world
        // argument IS the world being ticked.
        // During a hideout->raid load the game ticks the hideout's GameWorld and the
        // destination raid's GameWorld alternately; once a raid is live, the hideout
        // world's tick is the old world being torn down and must not be published as the
        // live raid world (the aimbot's shot path reads this). Keep the last raid world.
        if (!game_state::is_in_raid.load(std::memory_order_relaxed) || !is_hideout_world(game_world))
            game_state::live_game_world = game_world;
        if (o_game_world_do_world_tick)
            o_game_world_do_world_tick(game_world, dt);
        if (!game_world) return;

        // Lower the transit handover once the DESTINATION world is actually live.
        // always_on raises it (hk_transit -> begin_world_handover); the lower edge must
        // be always-on too, or disabling the ESP module leaves the aimbot/optics camera
        // resolution suspended for the whole failsafe window after a transit.
        //
        // This one comparison deliberately stays on the raw GameWorld pointer and does
        // NOT use game_state::game_world_identity(): begin_world_handover bumps the
        // epoch at the transit REQUEST, before the destination world exists, so the
        // epoch is already "new" while the source world is still being torn down.
        // Lowering on the epoch would therefore end the suspension immediately, which
        // is exactly the window it exists to cover. The raw pointer only moves when the
        // destination world's DoWorldTick runs, and end_world_handover() is idempotent,
        // so this is safe even on a world that never raised it.
        {
            static Il2CppObject* s_last_handover_world = nullptr;
            if (s_last_handover_world != game_world)
            {
                s_last_handover_world = game_world;
                game_state::end_world_handover();
            }
        }

        // The hideout/menu -> raid world replacement is bumped in always_on.h
        // (hk_local_game_create, before the game's LocalGame.Create), not here: the
        // _updateQueue value this tick used to key on is the SAME for both worlds
        // (ClientApplication`1.get_PlayerUpdateQueue returns EUpdateQueue.Update == 0 for
        // the hideout and the raid alike), so the value never changes across the boundary.

        // `game_world` is the GameWorld directly. DoWorldTick(float) is the
        // non-virtual main world tick that GameWorldUnityTickListener.Update
        // (when _updateQueue == 0, EUpdateQueue.Update) and .FixedUpdate (when
        // _updateQueue == 1, EUpdateQueue.FixedUpdate) both tail-call. Hooking
        // DoWorldTick itself -- the one choke point both queue modes reach -- is why
        // a single hook observes the raid, hideout and menu worlds alike. `dt` is the
        // tick delta; this handler only needs the world pointer.
        { static Il2CppObject* seen[3] = {}; static int n = 0; bool nw = true;
          for (int i = 0; i < n; ++i) if (seen[i] == game_world) { nw = false; break; }
          if (nw && n < 3) { seen[n++] = game_world; logger::info(std::format("raid-diag: game_world @0x{:x}", reinterpret_cast<uintptr_t>(game_world))); } }

        // Keep live_game_type / live_game_status current from the live AbstractGame before
        // the MainPlayer diagnostic below reads them (live_game_is_raid() is reported there).
        { static bool b = false; if (!b) { b = true; logger::info(std::format("raid-diag: before refresh (world=0x{:x})", reinterpret_cast<uintptr_t>(game_world))); } }
        refresh_live_game_state();
        { static bool b = false; if (!b) { b = true; logger::info(std::format("raid-diag: after refresh; type={} status={}", game_state::live_game_type.load(std::memory_order_relaxed), game_state::live_game_status.load(std::memory_order_relaxed))); } }

        Il2CppObjectInstance game_world_instance(game_world);
        const auto main_player_object = game_world_instance.get_field<Il2CppObject*>("MainPlayer");
        if (main_player_object != nullptr) {
            static bool logged = false;
            if (!logged) {
                logged = true;
                logger::info(std::format(
                    "raid-diag: MainPlayer non-null; type={} status={} is_raid={}",
                    game_state::live_game_type.load(std::memory_order_relaxed),
                    game_state::live_game_status.load(std::memory_order_relaxed),
                    game_state::live_game_is_raid() ? 1 : 0));
            }
        } else {
            static bool logged = false;
            if (!logged) {
                logged = true;
                logger::info(std::format(
                    "raid-diag: MainPlayer null; world=0x{:x} type={} status={}",
                    reinterpret_cast<uintptr_t>(game_world),
                    game_state::live_game_type.load(std::memory_order_relaxed),
                    game_state::live_game_status.load(std::memory_order_relaxed)));
            }
        }

        // is_in_raid is set true in always_on.h (hk_local_game_create, the game's own
        // LocalGameCreate) and cleared in hk_local_raid_ended (LocalRaidEnded). It is NOT
        // set here: live_game_is_raid() only becomes true once the raid AbstractGame is
        // live, and refresh_live_game_state caches that read per world_epoch -- gating the
        // true edge on it is the chicken-and-egg that left the hideout's type-2 game cached
        // across the load and kept the flag false for a whole raid (factory4_day from the
        // hideout, 2026-11-28). This function refreshes the live-game oracle (which
        // live_game_is_hideout() consumes) and then gates the modules below on the flag.

        // no modules outside of raid, and not until the live world actually IS a
        // raid. is_in_raid is now set TRUE early (always_on.h::hk_local_game_create,
        // before the destination world exists), so it alone would let every
        // is_in_raid-gated module run its game-object walk against a world that is
        // not built yet -- the exact null-call crash class the old MainPlayer /
        // live_game_is_raid() TRUE edge existed to prevent. live_game_is_raid() is
        // the world-type oracle refreshed above by refresh_live_game_state(); it is
        // fail-closed (sentinel -1) until the raid AbstractGame is actually found.
        if (!game_state::is_in_raid || !game_state::live_game_is_raid()
            || is_hideout_world(game_world)) return;

        // A live GameWorld being updated = the destination raid has finished loading.
        // Close the raid-start guard's load window so the (now benign) post-load
        // matching/create flow is restored; without this the window only closed on a
        // time cap that could expire mid-load on slow transits (Streets 2026-09-24:
        // >70 s load vs old 40 s cap -> duplicate matching let through -> native crash).
        always_on::raid_start_guard_load_complete();

        // The local player may legitimately be null here: it has not spawned yet, or the
        // Player module is disabled. Construct the (possibly null) wrapper up front and
        // dispatch modules with it regardless -- world-object modules (doors, items,
        // exfil/transit, quest ESP) resolve from the GameWorld and must keep running, only
        // the player-anchored per-frame work below is gated on the player.
        Il2CppObjectInstance main_player(main_player_object);

        if (main_player_object != nullptr)
        {
            game_state::current_zoom = eft_api::get_scope_zoom(main_player);

            // WHICH TERMINAL ENDING EACH QUEST CHAIN EARNS. The pair list comes from
            // GlobalConfiguration.FinalMissionSettings.FinalCutscenesByQuest, served by
            // the backend and never written to disk -- the Terminal scene carries only
            // the placeholder `testQ1 -> ""`. So it can only be read out of a live raid,
            // and this is that read; the quest controller hangs off the local player.
            // Terminal only; every other map stops at one location-id compare. See
            // module/final_ending_map.h.
            final_ending_map::probe(game_world_class, game_world_instance, main_player.get_instance());
        }

        // Run the managed Material catalogue probe exactly once per process,
        // independent of ChamsModule's is_active() gating (an off-by-default
        // module gets skipped by ModuleManager::apply and the probe never fires).
        // Results are logged under pid= as "material-catalog:" lines.
        {
            static bool s_mc_probed = false;
            if (!s_mc_probed) {
                const Il2CppImage* ui = il2utils::resolve_image("UnityEngine.CoreModule.dll");
                if (ui) {
                    s_mc_probed = true;
                    material_catalogue::probe_once(ui);
                }
            }
        }

        // klass-clobber: arm the hardware write-watchpoints on the parent field
        // (Il2CppClass offset 0x58) of the LIVE victim classes published by the
        // types-inflation parent-flag hook (see util/klass_clobber.h). The watch
        // set is empty until a non-canonical parent is first observed, so this is a
        // no-op on a clean boot and arms only after the clobber has been seen once
        // -- catching the NEXT write into that class's parent. No-op unless enabled
        // (util/klass_clobber.h).
        if (klass_clobber::enabled()) {
            klass_clobber::on_frame();
        }

        // cm-snapshot: per-frame identity of the CameraManager singleton, logged
        // ONLY when it changes, so the exact world tick where the object dies
        // (klass -> 0 / GC-poison) or the slot is replaced is visible. Change-
        // detected, so a stable raid logs at most a couple of lines.
        {
            static uintptr_t s_last_inst = 0xDEADBEEF;
            static uintptr_t s_last_klass = 0xDEADBEEF;
            static bool s_last_live = true;
            Il2CppObject* inst = optics::lens::camera_manager_instance();
            const uintptr_t inst_p = reinterpret_cast<uintptr_t>(inst);
            const bool live = inst && eft_api::is_live_object(inst);
            uintptr_t klass_p = 0;
            if (live) klass_p = reinterpret_cast<uintptr_t>(inst->klass);
            if (inst_p != s_last_inst || klass_p != s_last_klass || live != s_last_live) {
                s_last_inst = inst_p;
                s_last_klass = klass_p;
                s_last_live = live;
                logger::debug("cm-snapshot: instance=0x{:X} klass=0x{:X} live={}",
                    inst_p, klass_p, live);
            }
        }

        ModuleManager::get_instance()->apply([game_world_instance, main_player](Module* m) {
            m->gameworld_update(game_world_class, game_world_instance, main_player);
        });
    }
} // namespace common_hooks
