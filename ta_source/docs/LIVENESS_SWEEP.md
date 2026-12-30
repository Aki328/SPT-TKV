# Liveness sweep: weak-link oracles on held managed-object caches

Status: COMPLETE (started and finished 2026-12-07). Every dereferenced, held,
single-threaded `Il2CppObject*` cache has been migrated to `il2cpp::weak_object_handle`
or documented as deliberately left raw. Each migrated site is committed with a
negative-control test.

BUILD-VERIFIED (2026-12-07): the whole `TarkovAddons` DLL **compiles and links**
under MSVC `cl`/`link` 19.52 (the v145 toolset the project pins) via the Wine
msvc-wine toolchain — 98 translation units (`/O2 /std:c++23`, Unicode), linked
into a valid x64 PE `TarkovAddons.dll`. The one deviation from the exact
`Prod|x64` configuration is that `/Zi` debug info cannot be generated on this
host (the Wine mspdbsrv/winbind path is unavailable), so the verification link
uses `/DEBUG:NONE`; `/Zi` is still owed on a real Windows box for the `.pdb`
line tables. The build caught a real defect — the missing `operator->` on
`weak_object_handle` — that the g++ standalone check had missed.

## Why the klass heuristics cannot catch this

`is_live_object` / `is_il2cpp_object_likely_valid` / the klass-compare gates in
`Il2CppObjectInstance` and `il2utils::try_write_field` all inspect an object's
CURRENT contents. A collected object whose address has been recycled into a
different live object has perfectly valid contents — a live klass, a name, a
klass in a writable region — so every one of those checks passes and the access
proceeds through garbage.

The only authoritative "is THIS specific object still collected?" answer is the
GC's own disappearing link: `il2cpp_gchandle_new_weakref` + `il2cpp_gchandle_get_target`
returns null once the tracked object dies, independent of address recycling. That
is `il2cpp::weak_link`, and `il2cpp::weak_object_handle` bundles it with the strong
pin (`gchandle_owner`) needed to make a check-then-write safe (a weak link proves
"alive now" but does not keep the object alive — see `il2cpp/gchandle.h`).

## The migration rule

A cache is migrated iff BOTH hold:

1. the raw `Il2CppObject*` is stored in the mod's `.data/.bss`/a member (NOT a
   stack local), so it can outlive the game's own reference; AND
2. it is later DEREFERENCED (field read / method call / field write).

A cache is LEFT RAW iff any of these hold:

- it is only identity-COMPARED (`self == cached`), never dereferenced — a stale
  value is a correctness miss, not a crash, and the fast path must stay a bare
  pointer compare (a weak link's `get_target` lock on a per-frame compare is a
  regression);
- it is a `System.Type` object (`*_type`, `collider_type`, `container_type`,
  `wio_type`, `abstract_game_type`, `*_ballistic_type`, `lootable_container_type`)
  — image metadata / game-rooted statics, process-lifetime;
- it is a `std::atomic<Il2CppObject*>` or otherwise cross-thread and not
  expressible as a single-threaded `weak_object_handle`;
- it is a per-tick / per-frame PUBLICATION (cleared and re-published every tick/
  frame, e.g. `live_game_world`, `esp_optic_cam`) — the game itself roots it for
  the duration of that tick/frame, and a weak link would alloc/free every frame;
- it is a diagnostic/logging pointer (`last_logged`, `s_null_logged`, `s_prev_game`)
  that is only compared or cast, never dereferenced.

## Migrated (weak_object_handle)

| Site | File | Dereference |
|---|---|---|
| `g_main_player` | `module/impl/PlayerActionsModule.h` | get_HandsController / PlayerAnimator fallback walks |
| `g_main_player_` | `module/impl/DoorsModule.h` | get_RaidId on the L2b unlock path |
| `probed_zone()` | `module/final_ending_map.h` | `zone_pairs` finalCutscenesVariants read |
| `g_world` / `g_bank` / `g_zone` | `module/spt_final_mission_director.h` | cutscene / evacuation drives |
| `fly_main_player` | `module/impl/PlayerModule.h` | `noclip_tick` every frame |
| `completion_profile()` | `module/quest_esp.h` | `Profile.GetTaskConditionCounter` counter probe |
| `playable_director_` / `cutscene_root_` / `scenario_rally_zone_` / `scenario_rally_collider_` / `last_server_` | `module/impl/IcebreakerScenarioModule.h` | cutscene / rally-zone drives |
| `cached_game` | `module/eft_api.h` | `try_get_field_object` GameTimer read in the exfil raid clock |
| `asset_bundle_load_object` | `module/common_hooks.h` | `asset_bundles::check_progress` on the async chams load request |

The canonical full oracle+pin example predates this sweep and stays as-is:
`AimbotModule::live_local_player()` (weak link + pin), `game_state::bound_game`
(pinned), and `eft_api::weak_object_cache` (weak link + re-resolve).

## Left raw, with reason

| Site | Reason |
|---|---|
| `PlayerActionsModule` `g_local_animator` / `g_local_body_animator` | identity-compare only |
| `PlayerModule` `local_health_controller` | identity-compare only |
| `grenade_throw_probe` `g_local_player` | identity-compare only |
| `production_panel_probe` `g_latched_station_producer` | compare-only re-walk gate |
| `production_panel_probe` `g_live_hideout` / `g_live_producer` / `g_live_controller` | `std::atomic<Il2CppObject*>` (cross-thread) |
| `EspModule` `main_player_` | cross-thread; already gated by `is_live_object` + the main-thread camera cache |
| `EspModule.cpp` `s_breaker_player` / `s_link_cam` / `s_empty_controller` / `s_dbg_controller` / `s_clock_warn_controller` / `s_clock_info_controller` | identity-compare log-once gates |
| `IcebreakerScenarioModule` `playable_director_client_` / `cutscene_director_client_` / `last_client_` / `logged_bank_` | identity-compare log-once / idempotence gates |
| `game_state` `live_game_world` | per-tick publication of the game's own `this` (game-rooted during the tick) |
| `game_state` `esp_optic_cam` / `esp_optic_cam_cached` | per-frame publication (cleared and re-published every frame) |
| `eft_api` `memo_instance` | identity-compare only |
| `drop_collision_probe` `collider_type()` cache | `System.Type` (rooted by the type system) |
| `common_hooks.cpp` `s_prev_game` / `s_last_handover_world` | diagnostic pointer, compared/logged only |
| `*_type` / `collider_type` / `container_type` / `wio_type` / `abstract_game_type` / `*_ballistic_type` / `lootable_container_type` | `System.Type` / game-rooted |

## Verification

- `il2cpp/gchandle.h` compiles standalone under `g++ -std=c++23 -Wall -Wextra -Werror`.
- `tools/tests/test_weak_object_handle.py` — 6 checks incl. 2 negative controls.
- `tools/tests/test_liveness_sweep.py` — 23 checks incl. negative controls.
- `tools/tests/test_world_cache_pointer_reset.py` — 17 passed (the drop-on-edge audit still holds; migrated members correctly drop out of the raw-pointer scan).
- `tools/tests/test_quest_poi_completed_sweep.py` — updated to the weak-handle shape, passes.
- Full `python -m pytest tools/tests` — 1437 passed, 145 skipped, 2 failed, where the 2 failures are pre-existing `test_analysis_tree.py` environment issues (this clang rejects a `void*→function-pointer` `static_cast` idiom in the shadow rewrite; unrelated to this sweep).
- `sh tools/harness/run.sh` — portable C++23 harness passes.
- **MSVC build + link (Wine)** — 98 TUs compile clean under `cl` 19.52 `/O2 /std:c++23` (Prod|x64 flags, Unicode), and `link` produces a valid x64 PE `TarkovAddons.dll`. `/Zi`/`.pdb` is the only thing not reproducible on this host (Wine debug-info limitation); the compile/link itself is clean.
