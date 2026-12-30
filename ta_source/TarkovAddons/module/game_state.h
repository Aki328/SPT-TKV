#pragma once

#include <atomic>
#include <chrono>

#include "game_enums.h"
#include "../il2cpp/libil2cpp/il2cpp-api-types.h"
#include "../il2cpp/gchandle.h"

// IMPORTANT: use `inline` (not `static`) so all TUs share one instance.
// `static` in a header gives each .cpp its own copy — hotkeys_register.cpp
// writing esp_manual_refresh_request would not be seen by EspModule.

namespace game_state {
    // ---------------------------------------------------------------------------
    // is_in_raid is ATOMIC, and it is written from more than one thread.
    //
    // Measured 2026-10-03, build 6AC13F71: hk_local_raid_ended logs on tid 1028
    // (the game thread) while cam-choice — i.e. EspModule::draw_overlay, which
    // gates on this flag — logs on tid 31900 (the render thread). Game writes,
    // render reads, same process. A plain bool is a data race there; it happens
    // to work on x86 and it is still UB.
    //
    // Relaxed on purpose. Every existing reader is a single boolean test whose
    // worst outcome is one frame drawn or not drawn, and a seq_cst store would
    // put an mfence on the exfil path for no gain. Nothing here orders the flag
    // against other memory — it gates work, it does not publish it.
    //
    // READ IT DIRECTLY for the plain boolean test; that is a relaxed load and
    // compiles unchanged at all ~70 existing call sites. WRITE IT ONLY THROUGH
    // set_in_raid() below — a bare assignment would skip the edge bookkeeping
    // that clears the region memos, and those are the whole reason the flag and
    // the memos have to change together.
    inline std::atomic<bool> is_in_raid{ false };

    // The GameWorld being ticked RIGHT NOW, published at the top of
    // hk_game_world_do_world_tick BEFORE the game's own DoWorldTick runs. A shot
    // fires inside that tick (hk_initiate_shot -> AimbotModule::live_local_player),
    // so this is the world the shot belongs to -- not a cached world that a
    // raid/transit boundary can leave stale while the epoch already moved on.
    //
    // Game-thread-only, like the aimbot's local-player stores: the writer
    // (hk_game_world_do_world_tick) and the reader (live_local_player) both run
    // on the game thread. A plain pointer is a data race only if the reader moves
    // threads, and neither does. Trivially initialised, so it stays
    // constant-initialised in the manual-mapped image.
    inline Il2CppObject* live_game_world = nullptr;

    // The single writer. Defined in common_hooks.cpp, which is where the two
    // memo-clearing functions it must call are visible; game_state.h is a leaf
    // header (il2cpp types only) and must stay one.
    //
    // BOTH edges are event-driven on purpose:
    //
    //   TRUE  — set on hk_local_game_create (always_on.h), the game's own
    //     TarkovApplication.LocalGameCreate MoveNext: the moment the offline
    //     LocalGame raid is created. NOT hk_local_raid_started -- that hook is the
    //     REQUEST side of a raid start and fires ~3 s before the world exists.
    //
    //   FALSE — cleared on hk_local_raid_ended (LocalRaidEnded), the game's own
    //     "this raid is over" call, before o_local_raid_ended runs and before the
    //     game tears anything down. Measured 22:57:09.841 on the exfil crash — our
    //     own "Local Raid Ended" line is the last thing known to have executed
    //     before the process died, so this hook is as early as the flag can
    //     honestly go.
    //
    // There is NO poll or timer backstop. A raid always ends through LocalRaidEnded,
    // or the process is dying -- where a timer could not help anyway.
    //
    // Returns TRUE if this call actually moved the flag; false means it was already at
    // `value`. The exchange-and-compare is load-bearing regardless of the caller: both
    // writers fire repeatedly (LocalGameCreate re-fires per MoveNext resumption), and the
    // loser of a race must NOT bump the epoch or clear the region memos twice for one
    // boundary.
    bool set_in_raid(bool value) noexcept;

    // ---------------------------------------------------------------------------
    // WORLD-RESET REGISTRY -- ONE uniform mechanism for every per-world cache reset.
    //
    // The "stale after transit" bug class comes from per-world caches with scattered,
    // non-uniform resets: some gated on !is_in_raid, some on game_world_identity(), some
    // reached through clear_runtime_cache. A raid->raid transit keeps is_in_raid true while
    // begin_world_handover() swaps the world, so a reset gated on the flag misses that
    // boundary and keeps the previous world's pointers. The registry gives each reset ONE
    // owner and ONE fire point: fire_world_reset(), called from bump_world_epoch() below so
    // every set_in_raid edge AND every begin_world_handover transit triggers each registered
    // reset exactly once.
    //
    // A fixed-size table of raw function pointers: no heap, no allocation, boot-safe in a
    // manual-mapped image. Registration is idempotent (re-registering the same callback is a
    // no-op) and bounded (a full table drops the newest entry rather than overflowing).
    // fire_world_reset() skips empty slots, so it is safe to fire before any module has
    // registered -- the loop over zero entries is a no-op.
    struct world_reset_entry {
        void (*fn)() = nullptr;
        const char* name = nullptr;
    };
    inline world_reset_entry world_reset_entries[16]{};
    inline int world_reset_count = 0;

    inline void register_world_reset(void (*fn)(), const char* name) noexcept {
        if (!fn) return;
        for (int i = 0; i < world_reset_count; ++i)
            if (world_reset_entries[i].fn == fn) return;   // idempotent
        constexpr int kWorldResetMax =
            static_cast<int>(sizeof(world_reset_entries) / sizeof(world_reset_entries[0]));
        if (world_reset_count >= kWorldResetMax) return;   // bounded: table full
        world_reset_entries[world_reset_count].fn = fn;
        world_reset_entries[world_reset_count].name = name;
        ++world_reset_count;
    }

    inline void fire_world_reset() noexcept {
        for (int i = 0; i < world_reset_count; ++i)
            if (world_reset_entries[i].fn) world_reset_entries[i].fn();
    }

    // ---------------------------------------------------------------------------
    // THE WORLD EPOCH -- what a cached scene-search result is invalidated by.
    //
    // A FindObjectsOfType result is a list of raw pointers into the scene, so a list taken in
    // one world must never be answered from in the next. scene_search caches those lists (one
    // walk per type per interval instead of one per consumer), and it needs an invalidation
    // trigger that no module can forget to call.
    //
    // Bumped on the three boundaries that replace a scene:
    //
    //   * set_in_raid(), when the flag actually moves. Both edges: raid end tears the world
    //     down, and raid start builds a different one.
    //   * begin_world_handover(), i.e. a transit request, BEFORE the game swaps the world under
    //     a live raid. is_in_raid stays true across a transit, which is precisely why that edge
    //     cannot ride on the flag and needs its own bump.
    //   * hk_local_game_create (always_on.h), BEFORE the game's LocalGame.Create builds the
    //     destination raid world, and gated on !live_game_is_raid(): set_in_raid(true) fires
    //     only on the FIRST resumption (the false->true transition), so this second bump is
    //     what lands on the resumption that actually calls LocalGame.Create -- the moment
    //     refresh_live_game_state() must re-walk to the raid's AbstractGame instead of
    //     answering from the hideout's cached type-2 game. The gate keeps a LATE resumption
    //     (after the raid world is already live, type 0/1) from bumping mid-raid.
    //
    // Relaxed, and it is compared only for equality by scene_search's single game-thread
    // writer. A stale read would cost one redundant search, never a wrong answer: the entry is
    // used only when its epoch equals the one read at search time.
    inline std::atomic<unsigned long long> world_epoch{ 0 };
    inline void bump_world_epoch() noexcept {
        world_epoch.fetch_add(1, std::memory_order_relaxed);
        fire_world_reset();
        // The action ring's per-world snapshot: close the current epoch's action
        // range and open a new one, so a crash report can attribute actions to the
        // most recent load boundary. Kept in lockstep with world_epoch because this
        // function is the single fire point for every scene-replacing boundary.
        action_ring::note_world_epoch();
    }

    // ---------------------------------------------------------------------------
    // THE STABLE GAME-WORLD IDENTITY -- the one accessor every "new world / transit
    // / reset" comparison must go through.
    //
    // The raw GameWorld* (and game_state::live_game_world, which
    // hk_game_world_do_world_tick republishes from it every tick) is measured
    // unstable between frames: the game ticks two local worlds alternately around
    // a hideout->raid load, so a raw-pointer comparison fires every DoWorldTick and
    // re-runs a module's reset path once a frame (the EspModule +1019 MB/min leak).
    //
    // world_epoch moves ONLY on the boundaries that actually replace a scene --
    // set_in_raid() on both flag edges, begin_world_handover() on a transit, and
    // hk_local_game_create on the hideout/menu -> raid edge -- so it is the stable
    // identity. refresh_live_game_state (common_hooks.cpp) keys its RANKED
    // AbstractGame cache (raid GameType 0/1 > hideout 2 > narrate 3) on the SAME
    // epoch, which is what keeps it from flipping to the inactive hideout game
    // during a transition: a caller comparing this identity gets "the world changed"
    // exactly once per boundary, never once per frame, and never answers a new epoch
    // from a previous world's still-live hideout object.
    //
    // Relaxed for the same reason world_epoch itself is: the readers below compare
    // the value for equality against a cached copy, so a stale read costs one
    // redundant reset, never a wrong answer.
    inline unsigned long long game_world_identity() noexcept {
        return world_epoch.load(std::memory_order_relaxed);
    }

    // ---------------------------------------------------------------------------
    // CAMERA-RESOLVE EDGE -- the one-shot "the FPS camera is alive" signal.
    //
    // refresh_camera_cache_on_main_thread (eft_camera.h) records the tick of the
    // FIRST successful FPS camera resolve in the current world_epoch, keyed by the
    // epoch so a world/raid boundary -- which bumps world_epoch -- leaves the edge
    // un-armed until the next world's camera resolves. The exfil eligibility
    // snapshot (eft_api.h, refresh_exfil_eligibility) consumes it at +2000 ms to
    // force exactly one re-take of the regular eligible list: the moment the local
    // player is provably alive and in-raid, and the game has had time to populate
    // (choose) the exfils.
    //
    // Keyed on world_epoch rather than a plain bool so the edge is idempotent across
    // raids without a separate reset hook: a reader compares against the live
    // world_epoch, and a mismatch means "not armed for this world". The edge stays
    // armed for the whole raid -- its consumers are non-consuming (camera_resolved_for
    // below; the exfil re-take uses its own latch) -- and the next world's note re-arms
    // it via exchange. camera_resolved_epoch == 0 only before the very first camera
    // resolve (world_epoch starts at 0 and is bumped before the first raid).
    inline std::atomic<unsigned long long> camera_resolved_epoch{ 0 };
    inline std::atomic<long long> camera_resolved_ms{ 0 };

    // NON-consuming check: has the FPS camera resolved for `epoch` yet? Unlike
    // consume_exfil_camera_edge_due (eft_api.h) this does NOT clear the armed epoch, so
    // every consumer of the edge -- the exfil re-take, container discovery, and the first
    // loot scan -- can observe the same resolve without racing to consume it. The edge is
    // left armed for the whole raid; the next world's note_esp_fps_camera_resolved re-arms
    // it (exchange) when the epoch moves.
    inline bool camera_resolved_for(const unsigned long long epoch) noexcept {
        return camera_resolved_epoch.load(std::memory_order_acquire) == epoch;
    }

    // ---------------------------------------------------------------------------
    // THE AUTHORITATIVE BOUND GAME -- captured by hk_local_game_create, consumed by
    // refresh_live_game_state (common_hooks.cpp).
    //
    // The LocalGameCreate MoveNext (always_on.h) is the game's own "a LocalGame raid
    // is being created" signal. Its <>8__1 closure stores the freshly built LocalGame
    // in `localGame`; that object -- NOT a ranked scene walk that can answer from the
    // hideout's still-live AbstractGame -- is what the live-game oracle reads
    // GameType/Status from. Strong-pinned so the Unity 6 GC cannot collect it between
    // its creation and its first world tick, and keyed by the epoch it was bound at so
    // a transit / raid boundary (which bumps the epoch) invalidates it.
    inline il2cpp::gchandle_owner bound_game;
    inline std::atomic<unsigned long long> bound_game_epoch{ 0 };

    // The EVENT half of the false edge. Called from hk_local_raid_ended with nothing but
    // "the game said the raid is over".
    //
    // Declared here, in the leaf header, rather than in common_hooks.h: the hook that
    // needs it lives in ItemModule.h, and including common_hooks.h from there would be
    // circular (common_hooks.h pulls ModuleManager.h, which pulls ItemModule.h). The hook
    // must not have to know about the memo clears -- it reports the event and that is all
    // it knows.
    void on_local_raid_ended_event() noexcept;

    // ---------------------------------------------------------------------------
    // THE LIVE GAME'S OWN TYPE/STATUS -- the world-type oracle.
    //
    // A non-null GameWorld.MainPlayer alone is not proof of a raid: HideoutGame and
    // NarrateGame both build a GameWorld and populate MainPlayer (HideoutGameWorld /
    // NarrateGameWorld both derive from ClientLocalGameWorld, which derives from
    // GameWorld). GameWorld carries no reference back to the game that owns it, so
    // the world tick cannot read the game type from the world it is handed.
    // Instead, common_hooks.cpp finds the live session object by type search
    // (UnityEngine.Object.FindFirstObjectByType(AbstractGame), cached per world_epoch)
    // and reads AbstractGame.<Status>k__BackingField / <GameType>k__BackingField
    // DIRECTLY every frame. AbstractGame is the single base of LocalGame,
    // EftNetworkGame, HideoutGame and NarrateGame, so one cached instance covers
    // every game mode.
    //
    // is_in_raid itself is NOT set from these fields any more (it is event-driven from
    // hk_local_game_create / LocalRaidEnded). This oracle remains for consumers that
    // need the live game's type: the raid-diag log (via live_game_is_hideout() below).
    //
    // A real raid is GameType ∈ {Offline, Online} with Status ∈ {Running, Runned,
    // Started}; the hideout is GameType == Hideout and the cutscene is GameType ==
    // Narrate. Sentinel -1 = "no game has reported yet", which is fail-closed.
    inline std::atomic<int> live_game_type{ -1 };    // EGameType (EFT)
    inline std::atomic<int> live_game_status{ -1 };  // GameStatus (EFT)

    // EGameType / GameStatus values (k_game_type_*, k_game_status_*) live in
    // module/game_enums.h with their dump.cs provenance, so the checks below are
    // greppable rather than magic numbers.

    inline bool live_game_is_raid() noexcept {
        const int type   = live_game_type.load(std::memory_order_relaxed);
        const int status = live_game_status.load(std::memory_order_relaxed);
        const bool raid_type = type == k_game_type_offline || type == k_game_type_online;
        const bool raid_status =
            status == k_game_status_running ||
            status == k_game_status_runned ||
            status == k_game_status_started;
        return raid_type && raid_status;
    }

    // True once the live AbstractGame reports GameType == Hideout. live_game_type
    // only becomes 2 now that refresh_live_game_state caches the hideout's game
    // too (it used to leave the -1 sentinel); a hideout-specific gate reads this
    // instead of treating the hideout's world as a raid.
    inline bool live_game_is_hideout() noexcept {
        return live_game_type.load(std::memory_order_relaxed) == k_game_type_hideout;
    }

    // ---------------------------------------------------------------------------
    // WORLD HANDOVER (TRANSIT) SUSPENSION -- 2026-11-03
    //
    // Measured crash, pid 18600: transit Lighthouse -> Reserve at 22:28:06. The
    // transit hook returned a healthy Task, and ~60 ms later the render thread died
    // inside il2cpp_raise_exception (GameAssembly+0x51FBFB, READ of 0x8). The OS
    // unwind put six of our frames under it, verified against the archived map:
    //
    //   dxPresent11 -> draw_imgui -> menu::draw -> ModuleManager::apply
    //     -> EspModule::draw_overlay -> resolve_esp_camera+0xA1
    //     -> UnityPlayer (Component.get_gameObject) -> ... -> il2cpp_raise_exception
    //
    // resolve_esp_camera+0xA1 is `call unity::component_get_game_object_internal`
    // applied to the LOCAL PLAYER pointer captured in the source raid. During a
    // transit the game tears that world down while is_in_raid still reads true, so
    // every existing gate passes; Unity's native getter raises a managed exception
    // for the destroyed object and the game's raise path faults. Same family as the
    // 2026-10-12 pid-24116 dump (see EspModule::reset_raid_context), and dropping
    // main_player_ there is too late for the handover window.
    //
    // hk_transit raises this flag before it hands control to the game, and
    // resolve_esp_camera refuses to issue ANY managed call while it is set. It is
    // lowered by reset_raid_context(), i.e. by the same evidence that drops the
    // stale player: a new GameWorld/location, or the out-of-raid reset.
    //
    // The deadline is a failsafe, not part of the rule: a transit that is cancelled
    // never resets the raid context, and the overlay must not stay blind forever. It
    // reuses the raid-start guard's 6 minutes because it answers the same question --
    // how long a real transit load can take. Relaxed payload, release/acquire flag:
    // the deadline must be visible before the flag that gives it meaning.
    inline std::atomic<bool> world_handover{ false };
    inline std::atomic<long long> world_handover_deadline_ms{ 0 };
    inline constexpr long long kWorldHandoverCapMs = 360000;

    inline long long world_handover_now_ms() noexcept {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    inline void begin_world_handover() noexcept {
        // The world about to be torn down is the one every cached scene list was taken in.
        bump_world_epoch();
        world_handover_deadline_ms.store(world_handover_now_ms() + kWorldHandoverCapMs,
                                         std::memory_order_relaxed);
        world_handover.store(true, std::memory_order_release);
    }
    inline void end_world_handover() noexcept {
        world_handover.store(false, std::memory_order_release);
    }
    inline bool world_handover_suspended() noexcept {
        if (!world_handover.load(std::memory_order_acquire)) return false;
        if (world_handover_now_ms() < world_handover_deadline_ms.load(std::memory_order_relaxed))
            return true;
        end_world_handover();
        return false;
    }

    inline float current_zoom = 1;
    // ESP world-to-screen zoom for the current overlay frame (1 when projecting via optic camera).
    inline float esp_draw_zoom = 1;
    // Optic ESP projection state (set once per overlay frame in EspModule).
    inline bool esp_optic_proj = false;
    // ACTIVE INVESTIGATION (2026-10-05): does the optic root-position outlier
    // filter apply? true = OFF, i.e. the filter is skipped. Mirrors
    // EspModule::optic_root_corrector ("ON" there means the filter applies), so
    // this reads as the DISABLED state rather than duplicating the enabled one.
    //
    // It lives here, not in a config lookup, because the reader is
    // optics_lens_pipeline.h and the writer is EspModule: game_state is the
    // existing channel between exactly those two, and every other optic flag
    // above travels the same way. A CheckboxValue is a member of EspModule, so
    // the pipeline cannot reach it without including a module it must not.
    //
    // atomic because the menu draws on the same thread but the corrector runs on
    // whichever thread owns the optic frame, and a plain bool would be a data race
    // rather than a stale read.
    inline std::atomic<bool> optic_root_corrector_off{ false };

    // REVEAL THE HANDBOOK ITEMS THE PLAYER HAS NOT FOUND.
    //
    // The game's own handbook hides the items the player has not discovered, and
    // the switch hooks that decision at its source: EFT.HandBook.Handbook
    // .IsDataKnown(HandbookData) is the game's own "do I know this yet" check, and
    // answering YES to it makes the ORIGINAL handbook screen list every item the
    // database knows -- in the game's own interface, with the game's own
    // categories and its own ordering, rather than a mod-side imitation of it.
    //
    // It is an ATOMIC because the hook runs on the game thread and the flag is
    // written from the render thread, and because the handbook screen is opened
    // from the MENU -- where the ESP card is not drawn -- so the value has to
    // survive without the card being on screen.
    // REVEAL THE HANDBOOK ITEMS THE PLAYER HAS NOT FOUND.
    //
    // A QUERY, not a cached bool, and the reason is the TIMING.
    //
    // The game builds the handbook's known-tree ONCE, in Handbook.Init(Profile) --
    // CreateNodesTree(onlyKnown: true) runs there and nowhere else -- so the
    // filter is applied at PROFILE LOAD, not when the handbook screen is opened.
    // A cached value set by the menu would therefore be a race: the profile can
    // load before the menu has ever drawn.
    //
    // A QUERY reads the config VALUE at the moment the game asks, and the config
    // is loaded from the file before any profile exists -- so a switch set in the
    // config file before booting works, and a toggle in the menu works only if the
    // profile has not loaded yet. Which is the whole answer to "when does this
    // need turning on".
    //
    // The ESP module installs the query in its constructor; the hook calls it if
    // it is set, and the default (null) means "reveal nothing", which is the
    // safe direction: a mod that cannot ask leaves the game's behaviour alone.
    inline bool (*handbook_reveal_unknown_query)() = nullptr;

    // THE HANDBOOK PROBE'S DRIVER, and why it is a latch rather than a call.
    //
    // The probe needs a TarkovApplication, and it gets one for free from the
    // PrepareGameJob state machine -- its owner IS the application. But
    // PrepareGameJob's own frames are TOO EARLY: the game builds the handbook
    // from SERVER data in the background, and the object is not there yet.
    //
    // The first version drove the probe from PrepareGameJob and covered the
    // early window with a blind ten-second floor -- and on 2026-10-21 the
    // job's frames ALL landed inside that floor (the job ran 11:38:56 to
    // 11:39:05 and the floor expired at 11:39:06), so the probe never made a
    // single attempt and the MAIN MENU was never covered at all. There is no
    // log line for it, which is what made it look like the probe worked.
    //
    // So: the application is cached here when the job COMPLETES, and the
    // latch opens then. The driver is the application's own update tick,
    // which runs in the menu, in the hideout and in a raid.
    //
    // The latch is what keeps the probe away from the frames that took the
    // process down: it used to be driven from application_update unguarded,
    // and at three seconds into the scene it faulted.
    inline il2cpp::gchandle_owner handbook_app_hint;

    // THE HIDEOUT OPENED.
    //
    // Set by the HideoutController.HideoutAwake hook -- the game's own
    // "the hideout is open" signal, which it calls on every hideout component
    // through IHideoutMonoBehaviour.
    //
    // It is here for two reasons that want the same moment. The HANDBOOK is
    // safe to read once the hideout is open, because the game loads it from
    // SERVER data when the session starts -- long before the hideout scene --
    // so the tree is finished by then, and reading it while it was still being
    // filled is what crashed the game on 2026-10-21. And the HIDEOUT is the
    // moment the teleport amounts are worth filtering, because that is where
    // the hideout's own inventory is.
    inline bool hideout_open = false;

    // The handbook probe is no longer gated on a wall-clock timer. The gate is
    // the handbook's own "finished building" signal -- Handbook.Items non-null,
    // checked inside eft_api::probe_handbook ("IS IT BUILT?" block) -- which is
    // set exactly once by Handbook..ctor. The retry cadence in probe_handbook is
    // a cost throttle (scene search), not a correctness gate.

    // THE REVEAL IS A ONE-SHOT REBUILD, NOT A STANDING RULE.
    //
    // The game's known-items tree is made by CreateNodesTree, and the found-set
    // is read from that tree -- so a STANDING rule (force onlyKnown off on
    // every build) would leave that tree holding every item, and "found" and
    // "exists" would be the same set. The unknown-items feature would then
    // find nothing, with no error to point at.
    //
    // So the flag is a ONE-SHOT: the rebuild sets it, the tree build consumes
    // it, and it is cleared again straight after. Every tree the game builds on
    // its own is the KNOWN tree, and only the one WE ask for is the full one.
    inline bool handbook_reveal_pending = false;
    inline Il2CppObject* esp_optic_cam = nullptr;
    // Last optic camera that setup_esp_optic_frame() actually resolved, kept across
    // frames. NOT a substitute for esp_optic_cam, which is cleared every frame on
    // purpose so consumers can tell "no optic projection this frame" from a stale
    // pointer. This exists only so DIAGNOSTICS that run mid-frame have something to
    // read: optic_lens_ensure_frame() is called from inside setup_esp_optic_frame()
    // while esp_optic_cam is still null (it is assigned at the very end), so the
    // `optic-fov` trace was gated on a pointer that is structurally null at both of
    // its hot call sites and produced ZERO lines for a whole raid on 2026-09-30.
    inline Il2CppObject* esp_optic_cam_cached = nullptr;
    // Scales offset-from-center for optic W2S (probe-calibrated * user slider).
    inline float esp_optic_radial = 1.f;

    // ---------------------------------------------------------------------------
    // WHO WROTE esp_optic_radial, AND WHEN? (2026-09-29 22:30)
    //
    // There are exactly two writers of esp_optic_radial in eft_api.h:
    //     :2746  esp_optic_radial = 1.f;      -- UNCONDITIONAL, top of setup_esp_optic_frame
    //     :2827  esp_optic_radial = k;        -- only reached if (using_optic && cam)
    // and exactly one reader, world_to_screen() at :2491, which passes it straight into
    // world_to_screen_optic. So this global IS the applied radial scale.
    //
    // The 22:18 log contradicts that reading. `optic-proj` prints radK from THIS variable
    // and reported radK=1.000 in 67 of 68 samples, while `optic-state` printed final_k
    // over 0.062..0.849 in the same seconds -- and final_k is assigned from the SAME local
    // `k` five lines earlier (:2822 vs :2827). Two adjacent assignments of one value that
    // disagree at the point of measurement is not a tuning problem; it means one of the two
    // reports does not describe the applied value.
    //
    // The suspicious asymmetry: the reset is UNCONDITIONAL and the calibration is
    // CONDITIONAL. Any second call to setup_esp_optic_frame in a pass where using_optic is
    // false -- a non-ADS pass, the aimbot's own path -- leaves the global at 1.0 for
    // whatever consumer runs next. That is a hypothesis, not a measurement.
    //
    // These two counters are the measurement. `epoch` increments on EVERY write, so
    //     radK_epoch == set_epoch   => last write was the calibration, and radK must equal
    //                                 `radK_set`. If they differ there, the bug is upstream.
    //     radK_epoch != set_epoch   => the last write was the unconditional reset, i.e.
    //                                 setup_esp_optic_frame ran a pass that did not reach
    //                                 the calibration. Calibration never reaches the consumer.
    // Also counts calls, to see whether the function is invoked more than once per overlay
    // frame -- which is what would make the reset win.
    inline unsigned long long esp_optic_radial_epoch = 0;   // bumped by every write
    inline unsigned long long esp_optic_radial_set_epoch = 0;  // epoch of the last :2827 write
    inline float esp_optic_radial_set = 1.f;               // the k written at :2827
    inline unsigned long long esp_optic_frame_calls = 0;   // setup_esp_optic_frame invocations

    // The value AS DRAWN, captured inside world_to_screen() on the first point projected
    // at each new epoch. The dump samples at a 600 ms boundary, which lands after an
    // arbitrary number of setup_esp_optic_frame calls -- and since the reset at :2746 is
    // unconditional, the dump can only ever observe the reset state. That is a property of
    // WHERE THE PROBE IS, not evidence about what the projection used. These two record the
    // value the first point of each epoch was actually projected with, which is the only
    // reading that answers the question.
    inline float esp_optic_radial_drawn = 1.f;
    inline float esp_optic_radial_drawn_set = 1.f;
    inline unsigned long long esp_optic_radial_drawn_epoch = 0;

    // Section 7 two-pass region split (docs/optic_idea.md line 574). When on, a point OUTSIDE
    // the fitted lens mask is drawn through the MAIN camera instead of the optic camera,
    // because the game renders the periphery with the main camera -- a full-screen scope
    // mask is only meaningful if something shows outside it.
    //
    // Measured 2026-09-27: the mask covers 15-20% of the screen and ~85% of projected
    // points fall outside it, so with this off most of the ESP is drawn through a camera
    // magnifying ~5.8x. That was the reported "objects outside the scope get enlarged".
    //
    // Kept as a runtime flag rather than hard-wired because the periphery rendering is
    // the one part of this the disassembly implies rather than states: the architectural
    // argument and the measurement both point this way, but whether a given scope blacks
    // out its surround instead of showing the eye view is a per-optic rendering detail
    // best confirmed by looking. One toggle settles it without a rebuild.
    inline bool esp_optic_s7 = true;

    // What to do with ESP that lands OUTSIDE the fitted lens mask.
    //
    // 2026-09-27. This started as a binary "route the periphery through the main camera",
    // derived from an architectural argument: ScopeMaskRenderer builds a FULL-SCREEN mask
    // texture, and a mask is only meaningful if something shows outside it. The measurement
    // supported the argument and it was implemented -- main_outside ran at 3k-43k per
    // drain, so the routing demonstrably happened.
    //
    // The argument was still wrong, and the user report settled it. A magnified scope is
    // a CAMERA-IN-CAMERA WITH A CUTOUT: the surround is not a second view, it is the scope
    // housing, and objects falling there sit in a DEAD VISIBILITY ZONE. This log is a
    // magnified scope (`m11` ~19.07, i.e. fov ~6 deg, `cover` ~16% of the screen) and the
    // report was that ESP kept drawing outside the glass with no boundary at all. Routing
    // those points to the main camera put ESP over the housing -- the same class of wrong
    // as drawing them magnified, only less obviously so.
    //
    // Default is therefore a hard CULL, which is what the game does. Main-camera routing
    // is kept because it IS correct for a 1x optic, where the game renders the eye view
    // around the glass.
    enum class optic_periphery {
        cull = 0,        // outside the mask is NOT drawn. Magnified scope. DEFAULT.
        main_camera = 1, // outside the mask is drawn at 1x. 1x optic / red dot.
    };
    inline optic_periphery esp_optic_periphery = optic_periphery::cull;

    // Dual ADS ESP mask (EspModule sets per pass; is_visible respects it).
    // 0 = off, 1 = keep only OUTSIDE shape (eye layer), 2 = keep only INSIDE (optic layer).
    inline int esp_ads_mask_mode = 0;
    inline float esp_ads_mask_cx = 0.f;
    inline float esp_ads_mask_cy = 0.f;
    inline float esp_ads_mask_half = 0.f; // radius (circle) or half-side (square), pixels
    inline bool esp_ads_mask_circle = true;
    // Dual ADS active this frame (EspModule); aimbot marker uses it for no-zoom rear plane.
    inline bool esp_dual_ads_active = false;
    inline float esp_optic_user_scale = 1.f;

    // ---- section 7 clipping counters -----------------------------------------
    // The ONE live clip path, finally counted.
    //
    // 2026-10-01. `esp_mask_cull_checks` / `esp_mask_cull_rejected` above were measured
    // over 80 samples to be structurally zero: esp_ads_mask_allows() short-circuits on
    // mode==0, which clear_esp_ads_mask() sets every frame. So the cull accounting that
    // was supposed to answer "is the mask hiding too much, and which model is hiding it"
    // has never once counted anything.
    //
    // Meanwhile the clipping that actually happens runs through
    // eft_api::optic_lens_segment_interval / _segment_s7 against the fitted polygon, and
    // those have NO counters at all. So the entire visible region behaviour -- which
    // pieces survive, how often nothing is clipped at all, how often the caller silently
    // draws unclipped because there was no packet -- was unmeasured.
    //
    // `unclipped_calls` is the one that matters most: it is the count of times a caller
    // asked for a clipped segment and got "no, draw it whole". If that is non-zero while
    // the packet looks healthy, the over-coverage report has a second cause entirely
    // outside the ellipse geometry.
    struct s7_counters {
        unsigned long long interval_calls = 0;   // optic_lens_segment_interval entries
        unsigned long long interval_ok = 0;      // produced an inside interval
        unsigned long long interval_full = 0;    // t0~0 and t1~1: nothing was clipped
        unsigned long long interval_none = 0;    // returned false: caller draws unclipped
        unsigned long long s7_calls = 0;         // optic_lens_segment_s7 entries
        unsigned long long s7_inside = 0;        // had an inside piece
        unsigned long long s7_outside = 0;       // had one or two outside pieces
        unsigned long long s7_none = 0;          // returned false: caller draws unclipped

        // The split that "no outside piece" needed, and did not have.
        //
        // 2026-10-01. The first run of these counters reported bare=716 of 736
        // inside-bearing segments and that number meant nothing, because "no outside piece"
        // is two completely different outcomes:
        //
        //   fully_inside    t0~0 and t1~1: the segment lies ENTIRELY inside the glass, so
        //                   the complement [0,t0] U [t1,1] is empty by construction. The
        //                   two-pass is behaving perfectly and there is nothing to fix.
        //   complement_lost t0>0 or t1<1: the segment CROSSES the glass boundary, so the
        //                   complement should be non-empty and is not. That is a real
        //                   geometry defect: the outside part of the segment is being
        //                   dropped, or resolved from a camera it should not be.
        //
        // 97% bare is more likely fully_inside than complement_lost -- through a magnified
        // optic most ESP geometry is inside the glass -- but "more likely" is the same kind
        // of reasoning that produced the esp_ads_mask_half comment, which named the wrong
        // variable and was never checked. These are separated rather than assumed.
        unsigned long long s7_fully_inside = 0;
        unsigned long long s7_complement_lost = 0;
        // Splits by WHY _s7 declined, since "returned false" has four distinct causes
        // with four different fixes and they used to be indistinguishable.
        unsigned long long s7_decl_proj = 0;     // optic projection off this frame
        unsigned long long s7_decl_s7 = 0;       // esp_optic_s7 toggle off
        unsigned long long s7_decl_nopacket = 0; // no valid packet: draws unclipped
        unsigned long long s7_decl_size = 0;     // menu w/h degenerate

        // The same four causes for optic_lens_segment_interval, which the first version of
        // this struct did not count at all.
        //
        // 2026-10-01. Reporting "interval ok=0" from that omission led to the conclusion
        // that the function was dead code. It is not: it has two live callers, in
        // EspModule.cpp (the box-corner cross and the bone-link clip), and BOTH draw the
        // segment unclipped when it returns false. So 966 declining calls is 966 bone
        // links and box corners spilling over the scope picture -- not zero calls.
        //
        // Worse, the omission made the counter look conclusive. `interval_calls` was
        // incremented and then no outcome counter moved, which reads exactly like "called
        // and never succeeded" when the truth was "called and declined before the only
        // counted path". A counter whose total does not reconcile with its parts should not
        // be trusted to say anything, including that code is unreachable.
        unsigned long long interval_decl_proj = 0;
        unsigned long long interval_decl_nopacket = 0;
        unsigned long long interval_decl_size = 0;
    };
    inline s7_counters esp_s7{};

    // Not reset per frame. The drain lives in eft_api's rate-limited block, alongside the
    // rest of the region reporting, for the same reason as esp_mask_cull_* above: the
    // per-frame clear would zero them before they could accumulate.
    inline void clear_esp_ads_mask() {
        esp_ads_mask_mode = 0;
        // Deliberately does NOT reset the cull counters: this runs once per frame, so
        // resetting here would zero them before they accumulated. They are drained by the
        // rate-limited block in eft_api::optic_lens_ensure_frame instead.
    }

    // Real lens opening from the optics lens pipeline (menu pixels, CCW convex).
    // Populated by eft_api when the pipeline packet is valid; count == 0 falls
    // back to the user-sized circle/square below.
    inline float esp_lens_mask_px[64 * 2] = {};
    inline int esp_lens_mask_count = 0;

    // The lens camera's non-jittered projection matrix (column-major, 16 floats),
    // captured by the RecordLens hook (module/scope_lens_record_hook.h) from the
    // RenderStack ScopeOverlayRenderer's `this._featureContext.<Camera>k__BackingField`.
    // This is the SAME matrix the game sets as the "_ScopeLensNonJitteredProj" shader
    // global, read natively from the camera object (projection @+0x780 non-jittered,
    // +0xE8 active, flag @+0x57C) instead of rebuilding the retired mesh route.
    //
    // Written once per scope-render frame on the render thread (RecordLens), read once
    // per ESP frame on the same thread (optic_lens_circle in eft_camera.h), so the two
    // never overlap in time; `esp_lens_proj_seq` still publishes the write with a
    // release/acquire pair so a reader on any other thread can tell a fresh matrix from
    // a stale one. A seq of 0 means "no capture yet" (hook failed or never ADS).
    inline float esp_lens_proj[16] = {};
    inline std::atomic<unsigned long long> esp_lens_proj_seq{ 0 };
    // Whether the RecordLens capture hook (module/scope_lens_record_hook.h) is installed.
    // Plain bool: set once at boot by scope_lens_record_hook::install(), read once (latched)
    // by the optic_lens_circle no-boundary diagnostic on the render thread. Distinct from
    // esp_lens_proj_seq, which is ALSO 0 when the hook is installed but every matrix read
    // failed (capture_lens_projection returned false each scope-render frame).
    inline bool esp_lens_record_hook_installed = false;

    inline bool esp_lens_mask_contains(const float x, const float y) {
        const int n = esp_lens_mask_count;
        if (n < 3) return false;
        // Convex CCW polygon: inside = every edge cross product >= 0.
        for (int i = 0; i < n; ++i) {
            const int j = (i + 1) % n;
            const float ex = esp_lens_mask_px[j * 2] - esp_lens_mask_px[i * 2];
            const float ey = esp_lens_mask_px[j * 2 + 1] - esp_lens_mask_px[i * 2 + 1];
            const float px = x - esp_lens_mask_px[i * 2];
            const float py = y - esp_lens_mask_px[i * 2 + 1];
            if (ex * py - ey * px < 0.f) return false;
        }
        return true;
    }

    inline bool esp_ads_mask_contains(const float x, const float y) {
        // Pipeline-fitted scope opening wins whenever it is available; the
        // user-sized circle/square remains the fallback (pipeline rejected).
        if (esp_lens_mask_count >= 3)
            return esp_lens_mask_contains(x, y);
        const float dx = x - esp_ads_mask_cx;
        const float dy = y - esp_ads_mask_cy;
        const float h = esp_ads_mask_half;
        if (h <= 0.f) return false;
        if (esp_ads_mask_circle)
            return (dx * dx + dy * dy) <= (h * h);
        return (dx <= h && dx >= -h && dy <= h && dy >= -h);
    }

    // Cull accounting. "Everything is hidden at certain angles" is a report about a
    // COUNT, so it should be measurable rather than inferred. Reset per interval by the
    // drain in eft_api's rate-limited optic-perf block.
    //
    // `fitted_used` separates the two mask sources: the pipeline's fitted polygon
    // (esp_lens_mask_px, an approximation of the opening -- the spec calls it "an
    // approximation, not a reconstruction") versus the user's own circle/square. When
    // the fitted mask is what is hiding objects, the rejection count here is the
    // magnitude of the problem and `fitted_used` says which model caused it.
    inline unsigned long long esp_mask_cull_checks = 0;
    inline unsigned long long esp_mask_cull_rejected = 0;
    inline unsigned long long esp_mask_cull_fitted_used = 0;
    inline int esp_mask_cull_mode_at_count = 0;

    // Zoom-path provenance. Added because "1.5x too much with Dual off" could not be
    // attributed from the log: the only visible number was `radK` AFTER clamping, which
    // hides both the raw calibration and the fact that the clamp engaged.
    //
    // The suspicion these expose: `calibrate_optic_radial_scale_impl` measures how much
    // the optic camera's own narrow FOV magnifies a 1.25 m lateral probe, and
    // `map_optic_pixels_to_menu` then applies that factor AGAIN as a radial scale. The
    // spec is explicit that it should not (line 40): "Magnification already comes from the
    // optic projection, so changing from 1x to 5x does not require another multiplication
    // by five." The [0.15, 1.5] clamp then silently floors the over-count at 1.5.
    inline float esp_zoom_auto_k = 1.f;        // raw calibration, before user scale/clamp
    inline float esp_zoom_user_k = 1.f;
    inline float esp_zoom_final_k = 1.f;       // after clamp
    inline bool esp_zoom_k_clamped = false;
    inline float esp_zoom_scope_zoom = 1.f;    // game_state::current_zoom this frame
    inline bool esp_zoom_using_optic = false;
    inline bool esp_zoom_dual = false;
    inline bool esp_zoom_packet_valid = false;

    inline bool esp_ads_mask_allows(const float x, const float y) {
        if (esp_ads_mask_mode == 0) return true;
        ++esp_mask_cull_checks;
        const bool inside = esp_ads_mask_contains(x, y);
        if (esp_lens_mask_count >= 3) ++esp_mask_cull_fitted_used;
        // mode 1 = outside only (eye), mode 2 = inside only (optic)
        const bool allowed = esp_ads_mask_mode == 1 ? !inside : inside;
        if (!allowed) ++esp_mask_cull_rejected;
        esp_mask_cull_mode_at_count = esp_ads_mask_mode;
        return allowed;
    }

    // ESP data refresh (ConfigModule → EspModule). rate > 1 = more frequent, < 1 = rarer.
    inline float esp_loot_update_rate = 0.25f;
    inline float esp_container_update_rate = 0.25f;
    inline float esp_quest_update_rate = 0.25f;
    inline float esp_player_update_rate = 0.25f;
    inline bool esp_manual_refresh_mode = false;
    // Set by hotkey / button; consumed once by EspModule gameworld_update.
    inline bool esp_manual_refresh_request = false;

    // ---------------------------------------------------------------------------
    // LOOT SPAWN SIGNAL -- the event-driven half of the loot ESP rebuild.
    //
    // Set by the always-on GameWorld.OnLootSpawn hook (eft_api::hk_game_world_on_loot_spawn,
    // installed by install_loot_spawn_hook) whenever the game spawns a loot item. Consumed by
    // EspModule::gameworld_update, which reads it non-destructively to gate the loot-list
    // rebuild and clears it once a fresh scan cycle actually starts. ATOMIC (not a plain bool
    // like esp_manual_refresh_request above) because OnLootSpawn can also fire off the game
    // thread via the online-raid network-sync path. Relaxed for the same reason world_epoch
    // is: the only reader is a boolean gate whose stale read costs one redundant rebuild,
    // never a wrong answer.
    inline std::atomic<bool> loot_spawn_dirty{ false };
    inline void mark_loot_spawn_dirty() noexcept {
        loot_spawn_dirty.store(true, std::memory_order_relaxed);
    }
    inline bool loot_spawn_dirty_pending() noexcept {
        return loot_spawn_dirty.load(std::memory_order_relaxed);
    }
    inline void clear_loot_spawn_dirty() noexcept {
        loot_spawn_dirty.store(false, std::memory_order_relaxed);
    }
    inline il2cpp::gchandle_owner item_factory;
} // namespace game_state
