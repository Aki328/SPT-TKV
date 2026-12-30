#pragma once

#include <Windows.h> // [NEW] Required for Sleep()
#include "always_on.h"
#include "ModuleManager.h"
#include "game_state.h"

namespace common_hooks {
    inline Il2CppImage* assembly_csharp;
    inline const Il2CppClass* game_world_class;

    using update_sig = void (*)(Il2CppObject*);
    inline update_sig o_tarkov_application_update = nullptr;
    // GameWorld.DoWorldTick(float) is the non-virtual main world tick. It is the
    // single choke point both queue modes reach:
    //   * GameWorldUnityTickListener.Update   tail-calls it when _updateQueue == 0
    //     (EUpdateQueue.Update  -- the hideout/menu world);
    //   * GameWorldUnityTickListener.FixedUpdate tail-calls it when _updateQueue == 1
    //     (EUpdateQueue.FixedUpdate -- the raid world).
    // Hooking DoWorldTick therefore observes the raid world's tick regardless of
    // queue, and `this` is already the GameWorld* (no listener field deref, which
    // is why the old listener-Update hook saw only the hideout/menu world once).
    using world_tick_sig = void (*)(Il2CppObject*, float);
    inline world_tick_sig o_game_world_do_world_tick = nullptr;

    // The live game's AbstractGame type/status is read DIRECTLY in hk_game_world_do_world_tick
    // (refresh_live_game_state in common_hooks.cpp), not by hooking the set_GameType /
    // set_Status setters: those are one-instruction [CompilerGenerated] stores that the
    // linker ICF-folds with every other setter at the same offset, and -- decisively --
    // the game INLINES them at its own call sites, so the setter hooks never fired for a
    // real AbstractGame. The fields are read from the live session object found by
    // UnityEngine.Object.FindFirstObjectByType(AbstractGame), cached per GameWorld.

    // The event half of the is_in_raid false edge is declared in game_state.h as
    // game_state::on_local_raid_ended_event, NOT here: ItemModule.h needs it and cannot
    // include this header (circular -- this pulls ModuleManager.h, which pulls
    // ItemModule.h).

    // The AssetBundleCreateRequest from try_start_load, held across the async load and
    // dereferenced by asset_bundles::check_progress. It is a gchandle_owner (STRONG pin):
    // the request is a managed object the game drops once the async load completes, so a
    // weak link would read null exactly when check_progress needs to read the finished
    // bundle. The pin keeps the request alive (and at a fixed address) for the load's
    // duration; check_progress still fails closed on a null pointer.
    inline il2cpp::gchandle_owner asset_bundle_load_object;
    inline bool asset_bundle_loaded = false;

    // Watchdog for the post-transit bundle reload. The user reported items
    // reverting to their original textures after a transit with the toggle dead:
    // if is_asset_bundle_valid() ever misses, or LoadFromFileAsync wedges, the
    // reload cycle can sit in the "stale bundle, load never completing" state
    // forever and scan_item_chams keeps early-returning on a null bundle. A
    // timed restart of the load cycle keeps the chams self-healing.
    static constexpr ULONGLONG kBundleReloadTimeoutMs = 15000;
    // Backoff between failed start_load() attempts. Without it a permanent
    // failure retries every frame, because the cycle state is "not started".
    static constexpr ULONGLONG kBundleRetryBackoffMs = 5000;
    // Max consecutive failed load attempts before chams give up for the session.
    // The embedded bundle's UnityFS header names Unity 2022.3.62f3 while the
    // game ships 2022.3.43f2, so LoadFromFileAsync returns a request that
    // completes with a null assetBundle -- retrying forever logs one ERROR every
    // 5 s. The version string in asset_bundles.h is patched in-place to
    // "2022.3.43f2" (same byte count), and this cap tolerates any remaining
    // transient write/load failures, then stops. Only a successful load clears
    // it, so a bundle rebuilt against the game's Unity still works on the next
    // transit.
    static constexpr int kBundleMaxLoadAttempts = 5;
    inline ULONGLONG reload_start_ms_ = 0;
    inline ULONGLONG bundle_retry_after_ms_ = 0;
    inline ULONGLONG bundle_load_attempts_ = 0;
    inline bool bundle_load_given_up_ = false;
    inline bool bundle_give_up_logged_ = false;
    inline bool reload_watchdog_armed_ = false;

    void hk_tarkov_application_update(Il2CppObject* instance);

    void hk_game_world_do_world_tick(Il2CppObject* game_world, float dt);

    inline bool init() {
        // Assembly-CSharp is loaded later than GameAssembly. Bound the wait so a
        // failed/changed game load cannot leave the injected thread running forever.
        constexpr DWORD wait_timeout_ms = 120000;
        const DWORD wait_started = GetTickCount();
        while (!il2utils::resolve_image("Assembly-CSharp.dll"))
        {
            if (GetTickCount() - wait_started > wait_timeout_ms)
            {
                logger::error("Timed out waiting for Assembly-CSharp.dll; hooks were not installed");
                return false;
            }
            Sleep(50);
        }
        assembly_csharp = il2utils::resolve_image("Assembly-CSharp.dll");
        if (!assembly_csharp)
            return false;

        // hook game world tick
        //
        // The world is NOT ticked by GameWorld.Update -- that is now an empty
        // `protected void Update() { }` placeholder (confirmed by disassembly of the
        // 135048914 build; it only runs the static-ctor guard and returns). Unity  // ABI-ATTR(E): stale provenance (build 135048914 -> live 135148982)
        // dispatches the real tick through GameWorldUnityTickListener, whose Update
        // and FixedUpdate read the world's `_updateQueue` (@0x228) and tail-call
        // GameWorld.DoWorldTick for their OWN queue (Update when 0, FixedUpdate
        // when 1). Hook DoWorldTick itself -- the non-virtual choke point -- so the
        // raid world (queue == FixedUpdate == 1) is observed, not just the
        // hideout/menu world (queue == Update == 0).
        game_world_class = il2utils::resolve_class(assembly_csharp, "EFT", "GameWorld");
        if (!game_world_class)
        {
            logger::error("Required EFT classes were not found; hooks were not installed");
            return false;
        }
        il2utils::hook_method_deferred(game_world_class, "DoWorldTick", 1, hk_game_world_do_world_tick,
            &o_game_world_do_world_tick);

        // GameWorld.InitLevel publishes the game's ItemFactory. Installed HERE, always-on,
        // because the shared game_state::item_factory is consumed by quest ESP, WeaponBuilder,
        // game_item_db and others -- none of which may depend on the Item module being enabled.
        // The hook body (hk_init_level) also prewarms the shared item db, and lives in
        // ItemModule.h alongside the item-factory plumbing it belongs to.
        il2utils::hook_method_deferred(game_world_class, "InitLevel", 6, hk_init_level, &o_init_level);

        // EftClientBackendSession.LocalRaidEnded is the game's own "the raid is over" call and
        // the authoritative event-driven false edge for game_state::is_in_raid. Installed HERE,
        // always-on, so the flag still clears promptly when the Item module is disabled; the
        // Item-module-specific work inside hk_local_raid_ended is a no-op when that module is off.
        const Il2CppClass* eft_client_backend_session = il2utils::resolve_class(
            assembly_csharp, "EFT", "EftClientBackendSession");
        il2utils::hook_method_deferred(eft_client_backend_session, "LocalRaidEnded", 4, hk_local_raid_ended,
            &o_local_raid_ended);

        // hook tarkov application update
        const Il2CppClass* tarkov_application_class = il2utils::resolve_class(assembly_csharp, "EFT", "TarkovApplication");
        if (!tarkov_application_class)
        {
            logger::error("TarkovApplication class was not found; hooks were not installed");
            return false;
        }
        il2utils::hook_method_deferred(tarkov_application_class, "Update", 0, hk_tarkov_application_update,
            &o_tarkov_application_update);
        // Hook installs are DEFERRED: the trampoline slots populate when the game
        // initializes GameWorld / EftClientBackendSession / TarkovApplication, not
        // synchronously here. init() succeeds as long as the classes RESOLVED --
        // the deferred install (hook_method_deferred) runs each hook the moment
        // its class is initialized (see il2cpp/pending_resolve.h + class_init_observe.h).
        return true;
    }
} // namespace common_hooks
