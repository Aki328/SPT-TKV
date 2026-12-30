# Hand-off: Item-spawn / loot-teleporter physics (2026-11-11)

## Status summary

Two changes, both about "where an item ends up" in the world:

1. **Item Spawner — "In front of me" no longer falls through geometry.**
   - `world_drop_position` now flattens the player transform's forward to XZ
     (pitch no longer injects up to ±2.5 m into the spawn Y) and, when physics
     is on, snaps the 2.5 m point onto the navmesh with
     `WorldModule::resolve_ground_destination` (the same probe TP One/TP All
     use). No standable ground → falls back to the player's feet.
   - A new **"Apply physics"** checkbox (`apply_physics_cb`, default **on**):
     - **On** — the thrown item runs physics (falls, settles; "in front" lands
       on snapped floor).
     - **Off** — after `GameWorld.ThrowItem` returns, the LootItem's rigidbody
       is set kinematic + gravity-less, so it hangs exactly where placed.

2. **Loot Teleporter — teleported items are frozen on the ring.**
   - The ring is the teleporter's contract: items land in a circle around the
     player at the `loot_height_offset` ±height, NOT on whatever floor is under
     them.
   - Loose and quest items (moved by `move_to_ring` → `transform_set_pos`) are
     now explicitly frozen; container items (thrown by `throw_item_guarded` →
     `GameWorld.ThrowItem`, which builds a dynamic rigidbody + gravity) are
     frozen right after the throw. So a fresh container item no longer drops to
     the ground below the ring.

The freeze is one shared helper, `loot_physics::freeze` in
`TarkovAddons/module/loot_physics.h`, used by both the spawner and the
teleporter so the two cannot drift.

## Verified vs NOT verified

- **Verified here (Linux, no game):** `audit_config_pointers.py` (452 pointers),
  `tools/tests` full suite (1259 passed, 132 skipped, 0 failed),
  `test_doc_counts.py`, `test_i18n_key_coverage.py`.
- **NOT verified:** the Windows/MSVC `Prod|x64` build+link, and any in-raid run.
  Every test below is for the machine with the game. The changes are uncommitted
  in the working tree at the time of writing.

**Concurrent work (same shared branch, same day).** While these changes were
being made, a separate refactor landed on the branch and is ALSO not
build-verified: `bebb78350` (public module inheritance, typed ModuleManager
registry, config cleanup) and `7c7aa4d98` (the four per-frame hooks defaulted to
no-ops instead of pure-virtual). The `WorldModule.cpp` edits below were reverted
by that activity once and re-applied on top of the new HEAD — worth a `git diff`
before building to confirm both sets are present. The build on the game machine
must be treated as verifying BOTH this change and that refactor together.

## Key files changed

- `TarkovAddons/module/impl/ItemModule.cpp` — `world_drop_position` (flatten +
  navmesh snap + feet fallback), apply-physics capture, freeze at both throw
  sites and in the pending-drop arms.
- `TarkovAddons/module/impl/ItemModule.h` — `apply_physics` checkbox,
  `queue_apply_physics`, `pending_world_drop::apply_physics`.
- `TarkovAddons/module/loot_physics.h` — NEW: `loot_physics::freeze(loot)`.
- `TarkovAddons/module/impl/WorldModule.cpp` — freeze in `move_to_ring` (loose
  + quest items) and in `teleport_container_loot` (container items).
- `TarkovAddons/lang/*.json` — `apply_physics_cb` label, all 19 locales.
- `docs/WORKFLOW.md` — config-pointer count 451 → 452.

## In-raid test plan

Turn on **Debug Log** before each test; the drop-probe (`drop_collision_probe`)
and the spawn/teleporter lines are the evidence. Copy `tarkovaddons_log.txt`
aside between runs (it is truncated on relaunch).

### Item Spawner

1. **Physics ON, flat ground, "In front of me"** — item appears ~2.5 m ahead on
   the floor and is pick-up-able.
   *Falsifies:* it falls through the floor, or is found far below/elsewhere.

2. **Physics ON, over a ledge/railing/roof edge** — item lands on the nearest
   walkable floor, or at the player's feet; it does NOT fall into the void.
   *Falsifies:* the item vanishes (fell through) or appears a storey below with
   no navmesh-snap line near it in the log.

3. **Physics ON, uphill/downhill slope** — item lands on the slope surface
   (the probe sweeps ±6 m vertically; a flat "at player's height" result would
   read as `no_ground`).
   *Falsifies:* item spawns floating high or embedded in the slope.

4. **Physics OFF, "In front of me"** — item hangs exactly at the aimed point
   (flat forward ×2.5 m, +0.10 m), and does NOT fall or settle.
   *Falsifies:* it drops to the floor anyway (the freeze did not hold).

5. **Physics OFF, "At my feet"** — item hangs at the feet point, does not fall.
   *Falsifies:* it settles or falls.

6. **Pending-drop retry honours the switch** — on a map where a template's
   bundle is not pre-loaded, spawn once with physics ON and once with OFF; after
   the "loading its prefab bundle" wait, the placed item behaves per the switch.
   *Falsifies:* the retry ignores the choice (log shows the retry placed it, but
   the physics differs from the click).

7. **Regression: "Into gear" (drop mode 0)** — unchanged: item still goes into
   the chosen equipment slot; the apply-physics checkbox has no effect there.

### Loot Teleporter

8. **Loose (already-on-map) items** — teleported items form a ring at the chosen
   ±height and stay there (no regression; this path used to hang already).
   *Falsifies:* items now fall or are missing.

9. **Container (fresh) items** — the main behavioural change: a crate/dead-scav
   item appears IN the ring at the chosen ±height, not on the floor below it.
   *Falsifies:* a container item still drops to the ground.

10. **Stackable container items (currency/ammo)** — a crate of roubles still
    folds into one pile; no empty/ghost piles remain (the freeze must not break
    `merge_item_into` / `fold_thrown_piles`).
    *Falsifies:* stacks stop merging, or merged-away shells stay visible.

11. **Quest items (filter 1 / QuestItemsList)** — quest items moved by
    `move_to_ring` stay at the ring height.
    *Falsifies:* quest items fall or disappear.

12. **Pick-up + re-drop** — a frozen (kinematic) item is still pick-up-able, and
    when the player drops it again the game applies physics normally.
    *Falsifies:* a frozen item cannot be picked up, or re-drops as a body that
    never settles.

## Known risk to watch first

`freeze` is applied immediately after `ThrowItem` returns. The rigidbody is
populated by then (the drop-probe reads `_rigidBody` at the same point), so the
kinematic flag should stick — **but if the game re-syncs the loot body on a
later frame, an "apply physics off" item will fall anyway.** If test 4 or 5
shows that, the fix is to defer the freeze one frame (the pending-drop
machinery already provides that pattern); note the exact symptom and the
drop-probe line in the log.

## 2026-11-12 — the log cannot answer the test plan, and the Windows suite is red

- The build behind the 2026-11-12 session, `0x6AF4BD13` (2026-11-11 22:08; the
  installed artefact has since moved to `6AF55F4A`), **does** include
  `18b5f6551`, and that session used the spawner 48 times. But
  `drop-probe:` printed 128 rigidbody reads, **all `kinematic=0 gravity=0`** —
  the probe reads `_rigidBody` at throw time, before any `freeze`;
  `loot_physics::freeze` logs nothing; and `item spawn: dropped …` does not
  record the apply-physics switch. Physics-on vs physics-off is therefore
  **indistinguishable from the log**, and the 12 cases stay owed: either run
  them by hand in a raid, or add one log line recording the switch and the
  post-freeze kinematic flag.
- **The owed Windows verification is red, not merely absent.** On 2026-11-12,
  `python -m pytest tools/tests` produced **25 errors** in
  `test_loot_stack_merge`: its compile probe extracts `WorldModule.cpp` at test
  time, the extracted merge block now calls `loot_physics::freeze`, and the
  probe's PRELUDE has no `loot_physics` — so the suite that *skips* on Linux
  (no MSVC) fails on the machine that owns this change. **FIXED 2026-11-12:**
  the probe now carries a `loot_physics::freeze` boundary stub; the 25 errors
  are gone and the full Windows suite is green (1,385 passed / 10 skipped). The
  behavioural cases below are still owed.

### 2026-11-12 (later) — build and Windows-test half are now done

The change is in the installed `6AF570B2` build (built 10:54 from HEAD
`4d11ae104`, which contains `18b5f6551`), and the Windows suite is green after
the `loot_physics::freeze` boundary stub landed in `test_loot_stack_merge`:
**1,386 passed / 10 skipped / 0 failed / 0 errors** at HEAD `8dd45f72b`
(2026-11-12). What is still owed is the **behavioural** half: the 2026-11-12
10:55–13:41 session (`pid=312`) used the spawner **0 times** (`item spawn:`
absent from the log), so the 12 cases in "In-raid test plan" are untested. One
raid with Debug Log on, spawning with physics on and off, closes this.
