# Event-driven store migration — working memory

Started 2026-12-14. This is the record of an ongoing rework, not a completed one.
Update the status table as each item lands; do not transcribe figures from prose
without re-running the relevant tool.

## What the change is

A per-frame/per-tick "hard call" to a game object (walk a managed list, re-fetch a
getter chain, re-apply a field) is replaced by a **mod-owned store** that the
GAME'S OWN signals maintain. Two distinct shapes have landed on this branch:

1. **Membership/discovery store** — the `alive_players` model
   (`2cc22266c`, `87f8dff63`). A hook on the game's add/remove method writes a
   slot keyed by object address; the slot holds an `il2cpp::weak_link` (the GC's
   disappearing link, the only authoritative "is THIS object alive?" answer).
   Consumers call `maybe_heal(game_world, now)` then `for_each_live(...)`.
   Membership is reconciled from the authoritative game list on a slow cadence
   (heal) and cleared on `game_state::world_epoch` change. Cross-module stores
   are installed in `always_on::init`.

2. **Edge/event writes** — the God Mode model (`cfb964d12`, `851613006`). The
   per-tick writes move to `apply_mode_state`-style transitions on
   `(mode, controller)`, and the protection itself moves into the game's damage
   event hook (`ChangeHealth`). The per-tick call that remains is cheap and
   early-outs when settled.

Both share one rule: **expensive work on edges/events, cheap bookkeeping per tick.**

## What is already migrated (do not re-flag)

| Store / edge | Where | Signal |
|---|---|---|
| `eft_api::alive_players` | `eft_api.h:2370-2590` | `GameWorld.RegisterPlayer` / `UnregisterPlayer` (`always_on.h:3081`); 5 s heal; epoch clear |
| 11 list-walk consumers | Esp/Aimbot/Chams/World/AiLimit | all now `maybe_heal` + `for_each_live` (`87f8dff63`) |
| God Mode / Buddha / semi | `PlayerModule.h` `semi_god`, `survival_clamp.h` | `ChangeHealth` event + `(mode, controller)` edges |
| `is_in_raid` | `game_state.h` | TRUE on `LocalGameCreate` (`always_on.h`), FALSE on `LocalRaidEnded`; **no tick-timeout backstop** (`test_scene_search_consolidation.py:187`) |
| Loose-loot ESP scan | `EspModule.cpp:9943-10061` | `OnLootSpawn` → `game_state::loot_spawn_dirty`; 5 s revalidation; 8 ms/tick budget |
| Exfil eligibility cache | `eft_api.h` | `ExfiltrationPoint.set_Status` (`always_on.h:3066`) → `note_exfil_status_changed()` |
| Camera/lens state | `game_state::esp_lens_proj` | `ScopeOverlayRenderer.RecordLens` InlineHook |
| Game-log ring | `game_log_mirror_hooks.h` | `Debug.LogError` / `LogException` hooks |
| Loot / switch / exfil / weapon stores | `eft_api.h` (`loot_items`, `switch_state`, `exfil_status_store`, `weapon_state`) | `OnLootSpawn` dirty edge; `set_DoorState` / `set_Status` hooks; `InitiateShot` dirty -- see §1-4 |
| Shared hands accessor | `eft_api.h` (`hands_state`) | lazy identity cache: `_handsController` field validation, getter only on change (PlayerActions tick + fallback); `Prod` build succeeded 2026-12-14 (direct build -- heavy-helper path stale after app update) |

## The remaining candidates (ranked as of 2026-12-14)

### 1. Shared loot store — IN PROGRESS
`loot_spawn_dirty` is published by the already-installed `OnLootSpawn` hook but
consumed in **exactly one place** (`EspModule.cpp:9955`). Four independent
walkers still re-read `GameWorld.LootItems._iteration` on their own timers:

| Walker | Site | Cadence |
|---|---|---|
| Chams loot scan | `ChamsModule.cpp:847` (in `scan_item_chams`, called from `gameworld_update:2348`) | 250 ms, 64 items/tick |
| ESP corpse registry | `EspModule.cpp:5637` (`scan_corpse_registry`) | 150 ms tick / 500 ms rescan |
| ESP radar bot-corpse scan | `EspModule.cpp:3132` | 1500 ms |
| Loot-teleport preview counter | `WorldModule.cpp:631` | 500 ms, menu-gated |

Plan: a mod-owned `eft_api::loot_items` store shaped like `alive_players`
(weak-link slots keyed by LootItem address). The hook does **not** need to map
the hook's `Item*`/`GameObject*` to a `LootItem` — it marks the store's own
dirty flag and the heal re-reads the authoritative `LootItems._iteration` list,
which also picks up spawns. The store owns its flag instead of sharing
`game_state::loot_spawn_dirty` with ESP, so there is no tick-order dependency
(ESP runs before Chams and used to clear the one shared flag first). Despawn is
still unsignalled (`OnLootItemDestroyed` is an `Action<IKillable>` whose native
delegate subscription was judged high-risk, `EspModule.cpp:9947`), so the slow
revalidation stays. The dirty heal is rate-limited to 250 ms: raid entry spawns
hundreds of items and the heal is an unchunked full list read, so an unbounded
dirty edge would put that read on every frame. First consumer wired is the
Chams loot scan (both its scan loop and its OFF-edge restore sweep); the
remaining three walkers followed once the store shape was pinned, so all four
now read the store.

**Constraint:** the ESP scan's cost is in the per-item work (transform resolve,
position read), not just the list read. The shared store must not force a new
unbudgeted full-list pass every frame — heal on dirty/cadence only, and keep
each consumer's own per-item work.

### 2. Switch ON/OFF state — DONE 2026-12-14 (static oracle, live-fire unconfirmed)
Oracle hunt resolved statically (dump + ISIL, build 135148982): `Switch` does
NOT override `set_DoorState`, and the only direct `_doorState` write in the
Interactive ISIL files is inside the base setter — so hooking
`WorldInteractiveObject.set_DoorState` observes every Switch write (doors
override it; TeleportModule's 1 Hz compare stays right for them). The store
(`eft_api::switch_state`) records the written byte after the original runs,
bumps a version counter, and `try_get_switch_is_on` is store-first with the
field read as fallback+seed, so a hook that never fires degrades to the old
read. The Esp state tick goes due on the version edge as well as its 1 s
clock. Live firing still needs one in-game toggle to confirm.

### 3. Exfil status store — DONE 2026-12-14 (hybrid, as planned)
`eft_api::exfil_status_store` keeps the written status byte per point
(weak-link slots, epoch-bound, versioned). The set_Status hook records
after the original and drops its pre-read dereference (store prev; unknown
prev sets the changed flag conservatively); `get_exfil_status` is
store-first with the old getter/field chain as fallback+seed, so Esp,
Teleport and `exfil_eligibility_of` all read the store with no call-site
changes. The Esp exfil tick goes due on the version edge. NOT migrated,
deliberately: controller/array re-fetch (membership + labels are
discovery, still clocked) and eligibility re-takes. Named `_store`
because `eft_api::exfil_status` is already the status enum.

### 4. Weapon / ammo state — DONE (read side) 2026-12-14
Recon corrected the doc's premises: `try_read_weapon_ammo`'s traits/name
halves were already memoised, WeaponModule's walk is gated on
`no_jam||infinite_ammo`, and the magazine-load hooks only install when a
speed multiplier is on. What remained was the per-tick walk under the
Aimbot (every tick, aim or not) and AmmoHud. `eft_api::weapon_state` now
keeps the last successful snapshot keyed by the (hands, weapon) weak-link
pair, 250 ms TTL, dirtied by the local-shot path of the existing
InitiateShot hook; mismatch/dirty/TTL falls through to the untouched full
walk, which re-seeds. Failure paths before identity resolution are
verbatim. WeaponModule's no-jam/infinite writes are NOT edge-ified:
nothing proves the game keeps them between events, so the per-tick
assertion stays until an oracle says otherwise.

### 5. Per-tick config re-apply — DONE (two shapes) 2026-12-14
No config-change notification exists (values change from widgets, hotkeys,
loader, reset), so both shapes poll. BotBehavior: ISIL shows no per-frame
writer to the 37 core fields, so a snapshot latch (Core ptr + epoch + all
37 config values) applies on change only. Weather: the oracle says the
game DOES reset (CopyParams overwrites cloud/fog/rain/wind, controllers
clear isEnabled on weather events), so pure edge-apply would lose the
override -- Weather read-back-compares live-vs-desired per field and
writes only mismatches (failed read writes anyway, as before).

### 6. Needs an oracle first — hunted 2026-12-14, no clean signal anywhere
- **Quest condition state** — premise stale: the completion sweep
  (`drop_completed_pois`, quest_esp.h) is already an O(markers) lookup over
  the owners table recorded during collect, on the refresh cadence.
  Per-condition completion has no single funnel (`Quest.SetStatus` is
  quest-level; conditions complete inside scattered per-type logic), so
  there is nothing clean to hook. No change.
- **Bot spawn** — already covered: bots are Players, `RegisterPlayer`
  feeds `alive_players`. No change.
- **Container/corpse scene discovery** — already measurement-tuned
  (85.8 ms avg search → 3.5 s ramp over 30 s, then steady cadence;
  EspModule.cpp container ramp block). Scene streaming exposes no
  per-object signal in-tree, and the search is one atomic IL2CPP call
  that cannot be chunked. No change until a game-side source appears.
- **Door look-to-unlock raycast** — already throttled to 150 ms and
  camera-bound by construction; there is no event to subscribe to. No change.
- **Transit controller re-fetch** — measured cadences, not per-tick: every
  site is ≤2 s, epoch-rebuild or one-shot exec, and the field resolve is
  memoised. A cache would save ~nothing and add invalidation risk. No change.

## Wiring contract for every new store

1. Install cross-module hooks in `always_on::init`, deferred (`hook_method_deferred`)
   so they land on class init without forcing `Class::Init`.
2. Bind to `game_state::world_epoch`; clear via `clear_runtime_cache()` /
   `fire_world_reset()` at the raid edge.
3. Any stored `Il2CppObject*` that is later DEREFERENCED gets a weak link.
   `docs/LIVENESS_SWEEP.md:36-57` is the migrate-vs-leave-raw rule: per-frame
   PUBLICATIONS (`live_game_world`, `esp_optic_cam`), identity-only compares,
   `System.Type` objects and cross-thread atomics are left raw deliberately.
4. Keep a slow heal (the authoritative read) and a cadence that is four times
   rarer than the consumer's old scan. Game-thread writes only; render-thread
   consumers copy a published snapshot under `data_mutex`.
5. Every change gets a **negative-control** test: revert the edit, confirm the
   check goes red and names the right thing. A check that passes on a comment
   is not a check.
6. Per the standing workflow: edit → verify what needs no compiler → commit →
   build. "Verified" means full `Prod|x64` build **and** link, 0 errors, 0
   warnings. This host is Linux; the Wine msvc-wine link is a stand-in, not the
   shipping build.

## Hook reliability caveats

- `hook_method_deferred` lands only when the game initializes the target class;
  a class never touched in a session is never hooked.
- One-shot installers (`static bool installed`) mark "attempted" before
  resolving — a class-resolution miss is permanent for that session.
- `set_method_hook` sites are config-gated and land only when the class resolves
  and the toggle is on; the beacon timer's compiler-generated closure target
  can silently never land on a renamed build.
- The offline/SPT transit hooks (`always_on.h:2820`) are skipped under SPT's
  loader, so they are not guaranteed there.

## Status

| # | Item | State |
|---|---|---|
| 1 | Shared loot store + Chams consumer (scan + restore) | committed `b81ca2d81`; shape tests green; full `Prod` CMake/Ninja build+link with MSVC 19.52 clean (0 errors, 0 warnings) on 2026-12-14 via the Wine toolchain |
| 1b | Remaining three loot walkers (ESP corpse, radar corpse, World preview) | committed `79920f249`; shape tests green including negative controls; scope map spliced from a measured trace of the test file; full `Prod` CMake/Ninja build+link clean on 2026-12-14 |
| 2 | Switch state (oracle first) | static oracle confirmed + store/hook/tick-edge landed 2026-12-14 (`265307322`); shape tests green incl. negative controls; full `Prod` CMake/Ninja build+link clean 2026-12-14; live hook-fire unconfirmed (game paused) |
| 3 | Exfil status store | committed `574c40346`; status reads store-fed (membership/countdown stay clocked); shape tests green incl. negative controls; full `Prod` CMake/Ninja build+link succeeded 2026-12-14 |
| 4 | Weapon/ammo state | committed `b3d86353a`; read-side store, shape tests green incl. negative controls; full `Prod` build succeeded 2026-12-14; WeaponModule writes deliberately still per-tick (no persistence oracle) |
| 5 | Weather / bot-core edge writes | committed `d6f330c26`; Bot snapshot latch + Weather read-back compare; shape tests green incl. negative controls; full `Prod` build succeeded 2026-12-14 |
| 6 | Quest / bot spawn / container oracles | oracle hunt done 2026-12-14: no clean signal for any sub-item (evidence in §6); no code change justified |
