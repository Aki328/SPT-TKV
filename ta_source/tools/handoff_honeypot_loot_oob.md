# Hand-off: Honeypot loot investigation + out-of-bounds diagnostic (2026-11-11)

## Status summary

Two deliverables, one investigation and one diagnostic:

1. **The investigation answered "are some items honeypot-type?"** — read from
   `TarkovAddons/GameDump/1.3.0.1.48558` (dump.cs + GameAssembly.pdb) and the
   `ISIL_115147510` branch's `IsilDump` disassembly:

   - **Yes, the mechanism exists** — a pickup-validation anti-cheat. The client
     declares it, the server enforces it, and the honeypot designation is
     **positional**, not a per-item flag.
   - `LootItem.PerformPickUpValidation` (bool, offset **0xA0**; `get_` RVA
     `0xCD0870`, `set_` RVA `0x7CDC40`) defaults `true` on every spawn path
     (`CreateLoot`, `CreateLootWithRigidbody`, `CreateStaticLoot`, `Init`,
     `ThrowItem`). It is NOT in `JsonLootItem`/`JsonLootItemDescriptor`, NOT in
     `LootSyncPacket`, and no `honeypot`/`HoneyPot` string exists anywhere in the
     metadata — so it is a uniform-true master switch, not a discriminator.
   - The failure taxonomy (nested in `GameWorld`): `ItemTooFarError`,
     `ItemOwnerCandidateTooFarError`, `ItemOwnerCandidateWallHackError`
     (carries `ColliderName`), `ItemOwnerCandidateCantFindLootError`,
     `ItemOwnerNotFoundError`, `ItemOwnerNullError`. `GameWorld.ItemOwnerWorldData`
     has a per-owner `DoNotPerformPickUpValidation` (offset **0x8**).
   - `GameWorld._lootMaskObstruction` = `LayerMask.GetMask("HighPolyCollider",
     "TransparentCollider")` — the exact mask the game's loot line-of-sight
     `Physics.Linecast` casts against.
   - **In the 1.1.5.47510 ISIL, `get_PerformPickUpValidation` has zero call
     sites and the four "too far / wall-hack / can't-find-loot" error types are
     declared but never `newobj`'d** — so the distance + line-of-sight check
     runs server-side; the client only carries the shared type declarations.
     *Caveat: that is the 1.1.5.47510 dump only; the current 1.3.0.1.48558 shows
     the same declarations but has no regenerated ISIL to confirm the same.*

2. **The diagnostic** — `WorldModule::check_loot_out_of_bounds(pos)` returns a
   `loot_oob_flag` bitmask of two client-side checks, and the loose-loot ESP
   scan logs a debug line when either fires:

   - **`no_ground`** — `NavMesh.SamplePosition` (reuses
     `WorldModule::resolve_ground_destination`, 2 m radius + ±6 m vertical sweep)
     finds no standable floor within reach → void / under-map / outside playable.
   - **`inside_geometry`** — `Physics.OverlapSphere(pos, 0.5 m, _lootMaskObstruction)`
     then `Collider.ClosestPoint` per returned collider; distance ≤ 1 cm² means
     the point is *inside* geometry (wall/rock/floor), not resting *on* it.
     `ClosestPoint` is what stops a bare `OverlapSphere`/`CheckSphere` from
     flagging every item sitting on a floor or shelf.

   The log line is
   `loot-oob: <name> (<template>) at (x,y,z) no_ground|inside_geometry|no_ground+inside_geometry`,
   gated on `logger::debug_enabled()` so the default build pays nothing.

Committed as **`ad73967e1`** (`diag(esp): honeypot out-of-bounds loot probe
(navmesh + geometry)`).

## Verified vs NOT verified

- **Verified here (Linux, no game):** `tools/tests/test_loot_oob.py` (6/6),
  the source-analysis tests that cover the edited files (446 passed, 0 failed),
  `audit_debug_format.py` (0 findings), and `tools/test_scope.py derive`
  re-derived `tools/tests/scope.json` so `test_test_scope.py` passes.
  Full suite at the time: 1262 passed, 132 skipped, 3 failed — the 3 were
  `test_dup_scan.py` (first-party file count drift from *other* workstreams'
  `teleport_area.h`/`teleport_area_game.h`), a transient
  `test_invisible_bots_chain.py`, and `test_test_scope.py` (fixed by the
  re-derive). None were caused by this change.
- **NOT verified:** the Windows/MSVC `Prod|x64` build+link, and any in-raid
  run. Everything below is for the machine with the game.

**Concurrent work (same shared branch, same day).** `EspModule.cpp` carried
another workstream's `teleport_area` changes interleaved with this one. The
commit staged only the two honeypot hunks (the `#include "WorldModule.h"` line
and the debug block); the `teleport_area::capture_trigger_area` / `.zone` edits
and the `#include "../teleport_area_game.h"` line were left unstaged. `WorldModule`
still has an unrelated in-flight removal of `void init()` (both `WorldModule.cpp`
and `WorldModule.h`), also left unstaged. A `git diff` before building should be
treated as confirming this change AND that refactor together.

## Key files changed

- `TarkovAddons/module/impl/WorldModule.cpp` — `check_loot_out_of_bounds` +
  `position_overlaps_loot_obstruction` (anonymous-namespace physics probe).
- `TarkovAddons/module/impl/WorldModule.h` — `loot_oob_flag`, the pure
  `loot_oob_checks_suffix`, and the `check_loot_out_of_bounds` declaration.
- `TarkovAddons/module/impl/EspModule.cpp` — `#include "WorldModule.h"` and the
  debug-gated `loot-oob:` log in the loose-loot scan.
- `tools/tests/test_loot_oob.py` — NEW: 6 negative-controlled source-analysis checks.
- `tools/tests/scope.json` — re-derived to include the new test file.

## In-raid test plan

Turn on **Debug Log**; grep `tarkovaddons_log.txt` for `loot-oob:`. Copy the log
aside between runs (it is truncated on relaunch).

1. **No false positives on ordinary loot.** Stand in a loot-dense interior and
   scan shelves/tables/floors. Expect **zero** `loot-oob:` lines for items
   resting on surfaces.
   *Falsifies:* `inside_geometry` fires for items on a shelf/table/floor — the
   `ClosestPoint` discrimination or the `_lootMaskObstruction` read is wrong.

2. **Ground/void honeypot flagged as `no_ground`.** If a known out-of-bounds or
   floating item is within loot distance, expect `loot-oob: … no_ground`.
   *Falsifies:* the line never appears, or it appears but with the wrong check name.

3. **In-wall honeypot flagged as `inside_geometry`.** An item placed inside a
   wall/rock (within loot distance) should read `inside_geometry`.
   *Falsifies:* it reads `no_ground` instead (the navmesh sample found adjacent
   floor first) or nothing.

4. **Default build pays nothing.** With Debug Log **off**, confirm the ESP frame
   cost is unchanged (the probes are behind `logger::debug_enabled()`).
   *Falsifies:* a per-frame cost appears in Tracy with debug off.

5. **The line repeats per scan cycle.** With Debug Log on and a flagged item in
   range, the same `loot-oob:` line repeats roughly every 250 ms. This is
   intentional (persistence), not a bug — but see the open question below.

## Known limits and open questions

- **Distance-gated only.** The check runs *after* the loot distance gate, so a
  honeypot placed far out of bounds (beyond `loot_distance`) is never checked.
  This matches the ESP/teleporter's operational scope (they can't reach it
  either), but if far-void honeypots matter, the check must move before the gate.
- **No dedup.** The debug line fires once per ~250 ms scan cycle per flagged
  item while Debug Log is on. If that floods, add a `honeypot_logged` flag to
  `EspModule::LootNodeCacheEntry` to log once per item per raid.
- **Navmesh is a strong "out of bounds" detector, a weak "in bounds" confirmer.**
  `no_ground` intentionally does NOT fire for items on non-navmesh surfaces
  (shelves/tables); that is the correct behaviour, not a miss.
- **The `get_PerformPickUpValidation`-is-never-read conclusion is 1.1.5.47510
  only.** To confirm it still holds on 1.3.0.1.48558, regenerate the ISIL dump
  for that build (AGENTS.md: `ISIL-references/` is gitignored, regenerate
  locally) and re-grep for the flag getter and the four error types' `newobj`.

## Still owed

- **Windows `Prod|x64` build + link** (`python tools\deploy.py build`), 0 errors,
  0 warnings — the only thing the project counts as "verified". The commit was
  made before the build; its message does not claim otherwise.
- **In-raid run** of the plan above, on the machine with the game.

## 2026-11-12 — what the shipped log answers, and why this file is stale

The build behind `C:\Battlestate Games\BsgLauncher\tarkovaddons_log.txt` is
crash-probe stamp **`0x6AF4BD13`** (installed 2026-11-11 22:08) — i.e.
`e0c8e455e`, **not** the later fixes `0238fad3c` / `6546fafe6` (2026-11-12). So
the log tests the diagnostic as filed, not as rewritten. Read from the four
sessions (196,721 parseable lines, 2026-11-11 19:50 → 2026-11-12 09:38):

- **The "zero on ordinary loot" expectation is not met on that build.** The
  2026-11-12 raid session (pid 12140, 07:21–09:28, `is_in_raid=true`) logged
  **44,309** `loot-oob:` lines, all `no_ground`, across **86 distinct ordinary
  loot templates** — АМГ-10 2,798×, Memento 2,605×, Трещ. 2,602×, Данные
  2,344×, Зеленый 2,171×, RatCola 1,677×, MRE 1,579×, Сгущенка 1,157×. The log
  cannot say whether each item was resting on a surface, but this volume is
  incompatible with the plan's test 1 and is either the false-positive class it
  targets or a genuinely noisy check.
- **Test 5 is confirmed:** the per-item repeat (thousands per raid) is the
  no-dedup limitation this file already lists — and it is what `0238fad3c`
  ("logged once per raid") responds to.
- The 2026-11-11 21:18 session (build `0x6AF4B0D3`) additionally logged
  **118,992** `inside_geometry` hits over 243 templates in ~20 minutes; that
  flood is what `e0c8e455e` ("log only `no_ground`") and later `0238fad3c`
  (downward raycast) respond to. The current build logs `no_ground` only.
- **Not answerable from the log:** whether the 2026-11-12 rewrite is *correct*
  (see the state change below), and test 4 (debug-off cost — Tracy, not the log).
- **State change, 2026-11-12 09:48:** the HEAD `Prod|x64` build was installed as
  stamp `6AF55F4A` (built and deployed DLLs byte-identical, SHA-256
  `43D80785…`). The rewrite is therefore in the game tree but has not run yet —
  the log still ends on the previous session (`0x6AF4BD13`). On the next launch
  the log becomes the instrument: `loot-oob:` now fires **once per item per
  raid** (guarded by `ItemCacheData::honeypot_logged`) and the check is a
  downward ground raycast, so the falsifiers are the line count (should collapse
  from the 44,309 above) and the item list (ordinary loot should not appear).

## 2026-11-12 (late) — both probes were dead, and both were the wrong shape

**Read the stamp before reading the log.** The paragraph above says `6AF55F4A`
was installed; the log that actually ran is stamp **`0x6AF5EC5E`** (3 sessions;
a later `0x6AF59B7D` also appears). `symbols/6AF5EC5E` was built 19:42, which
pins it to **`d55857de6`** (18:38, "log honeypot scan arming + per-raid item
count") — **not** `fd12408ca` (20:22, the wall-hack linecast), which was never
built. Any reasoning about "what HEAD did" against this log is wrong by one
commit. `git show d55857de6:…/WorldModule.cpp` is the source that produced it.

### What that build measured

| | |
|---|---|
| `loot-oob: scan armed` | 3 × `(mask=0x84001800)` |
| `loot-oob: raid scan done` | 66,421 + 97,077 + 235,934 = **399,432 items** |
| `loot-oob:` verdict lines | **0** (all 6 `loot-oob:` lines are the armed/done pair) |

### Why zero: a signed LayerMask sentinel

```cpp
static int g_ground_mask = -1;                       // "-1 = unresolved; a LayerMask is never negative"
if (g_raycast_mi && g_ground_mask >= 0) return;      // success latch
if (!g_raycast_mi || !g_raycast_mi->methodPointer || g_ground_mask < 0)
    return true;                                     // "unresolved: treat as supported"
```

The comment's premise is false. `HighPolyWithTerrainMaskAI` resolved to
**`0x84001800`** — bit 31 set, so as `int32` it is **negative**. Therefore:

- `g_ground_mask < 0` is true for the *correctly resolved* mask → the probe
  returned `true` ("has ground") for every item. **Not one raycast was cast.**
- The success latch `g_ground_mask >= 0` never engaged → every item re-ran
  `resolve_image` / `resolve_class` / `get_method` / `get_static_field`.
- `g_los_mask` carried the identical defect, so the wall-hack half was equally
  dead in the commit that added it.

The zero-verdict log was therefore **not** evidence of "no honeypots". It was
evidence of a probe that never ran. This is the failure mode the arming log was
added to expose, and it worked — the mask it printed is the whole diagnosis.

### Why the fix is subtraction, not a wider type

Both checks are the wrong shape for the question, independent of the sentinel:

- **"Is there ground below?"** A loose item is a rigidbody. One placed over a
  void *falls*; one still there is resting on something. The raycast answers
  "is there geometry under this point", which is equally true of ordinary shelf
  loot and of a honeypot sitting on out-of-bounds terrain.
- **"Can the player see it?"** A line-of-sight cast from the player's *current*
  position is a fact about the player, not the item. It flips as they walk, so
  it cannot label an item. It is what the server gates a *pick-up* on at pick-up
  time — a different question.

The property that actually distinguishes a honeypot is the one the user named:
**the position is outside the map's playable bounds** — beyond the real edge,
where a noclip teleport blocks or bounces the player. Static, per-raid,
player-independent.

### The replacement: the game's own border volume

`TarkovAddons/module/playable_bounds.h` calls

```
bool EFT.Interactive.BorderZone.IsInTriggerZone(UnityEngine.Vector3 global)
```

over `GameWorld.BorderZones`, collected once per raid. `BorderZone` is the
game's own map-border trigger — `OnTriggerEnter` puts a player in
`TargetedPlayers` and `FireCoroutine` shoots them — so this reuses the game's
definition of "you have left the map" rather than inventing one.

Measured offline from `global-metadata.dat` **v31** of 1.3.0.1.48558 with the
new **`tools/il2cpp_metadata.py`** (durable reader; `<metadata> <TypeName>…` or
`--search <substr>`):

- `IsInTriggerZone` has **1 parameter**, whose typeIndex **66903** equals
  `Physics.Raycast`'s `origin` → `UnityEngine.Vector3`.
- Its return typeIndex **38982** equals `IPhysicsTrigger.get_enabled` → `bool`.
- `BorderZones` is a **field** (there is no `get_BorderZones`).

**Ruled out by measurement, not assumption:** `NavMesh.CalculateTriangulation`
and `Shader.GetGlobalVector` are both stripped from this build's metadata
(killing the walkable-hull and minimap-bounds routes), and
`NavMesh.SamplePosition` at the item is the probe that produced the 44,309
false positives above.

**Not decodable offline:** `BorderZones`' own typeIndex (33537). The
`Il2CppType` table lives in `GameAssembly.dll`'s
`Il2CppMetadataRegistration`, not in the metadata — so `build()` reads the
collection's shape from the object's own class at runtime (`rank > 0` → array,
`name == "List`1"` → `unity::list` with `live_count()`, anything else reported
rather than reinterpreted).

### What the new probe guarantees

- **Signature gate before the cast** — BOOLEAN return, exactly one VALUETYPE
  parameter, non-null `methodPointer` (`docs/IL2CPP_NAME_RESOLUTION.md`).
- **Identity gate per element** — `derives_from(zone->klass, BorderZone)`; a
  foreign element is dropped and counted, never called through.
- **Elements via `eft_api::il2cpp_array_range`**, live count not capacity
  (`docs/ARRAY_ACCESS.md`).
- **No LayerMask is resolved at all**, so the signed-sentinel defect cannot
  recur. `test_loot_oob.py` asserts this.
- **Probe-execution accounting** — `probe_calls()` increments *before* the
  managed call, `probe_hits()` on a hit. The raid-end line reads
  `raid scan done: N item(s) checked, P zone probe(s), H hit(s)`, so "never
  invoked" is distinguishable from "invoked and found nothing" — the exact
  ambiguity that hid the dead raycast across 399,432 items.
- **Arming line reports the zone count** (`scan armed (zones=Z, ready=R)`), so
  "this map has no border volume" is distinguishable from "no honeypots".
- **Visible degradation** — every unresolved path emits one
  `playable-bounds: unavailable -- <why>` warning. That latch is deliberately
  *not* reset per raid: `reset()` runs from `clear_runtime_cache()`, which
  `reset_raid_context()` calls on every GameWorld-pointer change, and that
  pointer has been measured unstable between frames.

### Files changed (this revision)

- `TarkovAddons/module/playable_bounds.h` — NEW, the replacement probe.
- `TarkovAddons/module/impl/WorldModule.cpp` — **−158 lines**: the whole
  anonymous-namespace probe block plus `loot_oob_ground_mask` and
  `check_loot_out_of_bounds`. `resolve_ground_destination` / `ground_probe`
  are **kept** (the teleporter and spawner use them).
- `TarkovAddons/module/impl/WorldModule.h` — `loot_oob_flag`, `loot_oob_suffix`
  and both declarations removed.
- `TarkovAddons/module/impl/EspModule.{h,cpp}` — scan rewired;
  `ItemCacheData::honeypot_logged` → **`honeypot_checked`**, set whether or not
  the item flagged, so an unflagged item is not re-probed every ~250 ms for a
  static answer.
- `tools/il2cpp_metadata.py` — NEW, the offline v31 metadata reader.
- `tools/tests/test_loot_oob.py` — rewritten: **11 checks, 8 subtests**, every
  one negative-controlled, including one that asserts the deleted probes stay
  deleted.
- `tools/tests/test_dup_scan.py` — scale re-measured from the tool:
  **256 / 241 files, 568,613 / 568,102 tokens**, fully attributed in the note.

### Still owed

- **Windows `Prod|x64` build + link**, 0 errors 0 warnings.
- **In-raid run with Debug Log on.** The open question is semantic, not
  mechanical: *do honeypot items actually lie inside `BorderZone` volumes?*
  Nothing in the client IL proves they do. Read the arming line first — if
  `zones=0`, the map has no border volume and this oracle cannot answer here;
  if `zones>0` and `P>0` with `H=0` on a raid containing a known out-of-bounds
  item, the zone volume is not where those items are, and the fallback is the
  zone colliders' own bounds AABB.

## 2026-11-13 — the BorderZone oracle never armed; replaced, and a second signal added

**The in-raid run answered the open question above: `zones=0`.** Measured from
`tarkovaddons_log.txt` (stamps `0x6AF6D3A3` / `0x6AF7281E` / `0x6AF745F5`, all
containing the probe):

| | |
|---|---|
| `playable-bounds: unavailable -- GameWorld.BorderZones is null or unreadable` | 7 |
| `loot-oob: scan armed (zones=0, ready=false)` | 14 |
| `loot-oob: raid scan done: … 0 zone probe(s), 0 hit(s)` | 12 raids |

So the zero-verdict result was **again** "never ran", not "no honeypots" — but
this time the visible degradation and the arming line said so immediately,
which is what they were added for.

**The field name was right.** `tools/il2cpp_metadata.py` confirms `BorderZones`
on `EFT.GameWorld` (typeIndex 33537) and `RegisterBorderZones()` as an
**instance** method, so the instance read was correct — the value is genuinely
absent. The same typeIndex occurs in exactly two places:
`LocationScene.BorderZones` and `GameWorld.BorderZones`.

**Diagnosis: wrong oracle for the map.** `BorderZone` is the "walked off the
outdoor map edge" trigger (`OnTriggerEnter` → `TargetedPlayers` →
`FireCoroutine` shoots the player). The reporting raid was **Labs**, a sealed
indoor/underground map with no edge to walk off.

### Signal 1 — the map's bounds box

`GlobalColliderBoundsZone` (global namespace, typedef 668) has exactly one
field, `BoxCollider`. That is the box bounding the map's colliders, and it
exists per scene regardless of indoor/outdoor. Chain, all confirmed by
typeIndex identity:

- `BoxCollider` = **39815** (shared with `BoxColliderGizmoDrawer.Collider`,
  `BotCoverBounds.Collider`)
- `Collider.get_bounds()` → **39793** = `UnityEngine.Bounds`
- `unity::bounds` already exists in `il2cpp/unity.h` as `{center, extents}`

so the containment test is plain C++ AABB math — `Bounds.Contains` is never
called, which avoids the struct-`this` ABI entirely. `get_bounds` uses the
**explicit hidden-result-buffer** signature already measured in
`module/teleport_area_game.h:28`; the instance comes from
`scene_search::find_objects`, keyed by world epoch. A **zero-extents box is
rejected**, not accepted as a map of zero size (which would flag every item).

### Signal 2 — inside solid geometry

The user's ground truth for the reported item: the LEDX is **inside geometry**,
unreachable, likely placed to catch a reach cheat. **The bounds box cannot flag
that** — an item buried in a wall is still well inside the map. So a second,
independent signal:

`Physics.OverlapSphere(pos, 0.05 m, _lootMaskObstruction)` → per collider,
`Collider.ClosestPoint(pos)`.

**The test is bit-exact equality, not an epsilon.** Unity returns the *input
point itself* when that point is inside the collider, and a computed surface
point otherwise. The first revision (`ad73967e1`) used a 1 cm distance
threshold, which cannot separate "resting on a surface" from "buried in it" —
that is the 118,992-hit flood over 243 ordinary templates recorded above.

Each hit **names the collider class** in the log line, so a raid can distinguish
a credible `BoxCollider` hit from one unsupported collider type flooding (Unity
does not support `ClosestPoint` on every collider type, and unsupported ones may
return the input point — which would read as "inside"). The once-per-item dedup
bounds any such flood to ~one line per item per raid, not per scan cycle.

**The mask is latched with a separate `bool`**, never a sign test — the exact
defect that killed the previous probes.

### Log format now

```
loot-oob: scan armed (bounds=<bool>, ready=<bool>)
loot-oob: <name> (<template>) at (x,y,z) [outside map bounds]
loot-oob: <name> (<template>) at (x,y,z) [inside geometry (<ColliderClass>)]
loot-oob: raid scan done: N item(s) checked, P closest-point probe(s),
          A outside-bounds hit(s), B inside-geometry hit(s)
```

### Verified

- `Prod|x64` build + link, exit 0, **0 errors 0 warnings**; DLL postdates source.
- Full suite **1393 passed, 10 skipped, 82 subtests, 0 failed**;
  `test_loot_oob.py` 11 checks / 8 subtests, every one negative-controlled,
  including dedicated regression guards for the sign-test sentinel and the
  epsilon.
- Scale re-measured from the tool: 256 / 241 files, 569,574 / 569,063 tokens,
  delta fully attributed in `test_dup_scan.py`.
- Committed `fba1a5564` (before the build; the message does not claim otherwise).

### Still owed

- **In-raid run on Labs with Debug Log on.** Read `scan armed` first:
  `bounds=false` means no `GlobalColliderBoundsZone` in the scene either, and
  the fallback is the scene's own collider extent. `bounds=true` with the LEDX
  still unflagged means it is inside the box *and* `ClosestPoint` did not return
  the input point — then check which collider classes the hits name, and whether
  the LEDX's pivot is genuinely inside a collider or merely adjacent to one.

## 2026-11-14 — the Labs LEDX is a rigged spawn, proved from authored server data

The in-raid question above now has an offline answer for *this* item. SPT ships a
dump of BSG's own server loot tables; the snapshot read here is

```
D:\server-csharp\Libraries\SPTushonka.Server.Assets\SPT_Data\database\locations\laboratory
```

Nothing below is a client measurement. It is what the server **authors**, which
is a different claim from what the live anti-cheat **does** — see Limits.

### The decisive evidence is the weighting, not the position

All six `loot_LEDx_5vs25` entries in `looseLoot.json` share **one group of 20
positions, every `Weight` = 1**:

| Group points | Coordinate | What it is |
|---|---|---|
| `[0]`–`[4]` | x −174.7…−169.6, z −374…−369, y 0.01–1.35 | 5 real spots in one ~5×5 m room |
| `[5]`–`[19]` | **(-164.019, -27.768002, -342.966)** ×15 | one void coordinate, pasted 15 times |

**P(LEDX lands in the void) = 15/20 = 75%.** Duplicating one coordinate fifteen
times in a uniform-weight group is probability weighting by hand. It is not a
level-design accident, and it is the signal that separates intent from geography.

The dumper's collapsed weights confirm it independently: the void entry carries
`relativeProbability = 345` against `22, 24, 21, 21, 13` for the five real ones —
**345/447 = 77.2%**, matching 15/20 within the per-point weight noise. Measured:
every one of the six satisfies `probability == relativeProbability / 447` exactly,
while the six listed weights sum to **446**, so 1/447 (0.22%) is unassigned.
(Per-`Id` normalization is the pattern — the 11 `keywhite` entries sum to exactly
1.0. What the missing 1/447 means is not established here; it does not affect the
15:5 ratio, which comes from the group itself.)

### The position is a discontinuity, not a tail

Across all **1429** laboratory spawn points:

- y = −27.768 is the **global minimum**, and the *only* point below y = −5. Next
  lowest is −4.47 → a **23.3 m gap**. The whole map's loot lives in a 10.9 m band.
- **−11.2 σ** from the mean height (2.755 ± 2.725).
- 3D nearest neighbour **25.88 m — the largest of all 1429** (median 0.66, p99 6.89).
- Its **horizontal** nearest neighbour is **0.74 m** (rank 526/1429, ordinary): it
  sits *directly underneath* `loot_intel_docs1`, **32.7 m below it**.
- `useGravity: false` → it never falls. `IsAlwaysSpawn: true`.
- LEDX is **970,000 ₽**, the **99.55th percentile** of all 6028 item prices.
- The container route is negligible: 1 of 17 static pools can yield LEDX, at
  **0.020%** relative probability. Essentially every Labs LEDX comes from the
  rigged group.

### Census: no other rigged spawn exists in this snapshot

`tools/loot_outliers.py` re-derives all of the above and asks the same question of
every location. Three signals, each measured against the map's **own** population
— a fixed threshold would flag Shoreline's and Reserve's genuine underground
levels and miss Labs' single buried item:

```powershell
python -m pip install numpy scipy
python tools\loot_outliers.py "<SPT_Data/database>"        # report; exit 1 on findings
python tools\loot_outliers.py "<SPT_Data/database>" --json
```

Measured 2026-11-14 on this snapshot: **36,454 spawn points, 19 locations, 102
findings** — 42 height-gap, 48 isolated, **18 group-repeat**.

**The group-repeat signal fires only on the LEDX group**, in `laboratory`,
`laboratory_dark` and `laboratory_event` (6 entries × 3 variants = 18), and resolves
to **exactly one distinct coordinate**: (-164.019, -27.768002, -342.966).

Every other finding is ordinary geography, and the items say so:

- **Lighthouse** top, y ≈ 54–55, 19 points — food, meds, ammo. It is a lighthouse.
- **Woods** elevated, y ≈ 68–77, 12 points — radiator helix, light bulbs, ammo.
- **Interchange** *below*, y ≈ −4…−13, 7 points — the underground parking garage.
  A real lower level, which is why the minority-share test does not flag it.
- **Reserve** 1 point above, "Disk with release version" — an easter egg.
- The rest are remote outdoor spawns (Shoreline, Sandbox, Streets).
- Value discriminator: non-Labs findings **median 50,000 ₽, max 390,839 ₽** (a
  collectible poster at Lighthouse); the Labs LEDX is **970,000 ₽**.
- `laboratory_dark` / `_event` carry 7 extra isolated points at **positive x,
  y ≈ 22–28** against the base map's x −280…−82, y −4.5…6.4 — a second coordinate
  frame in the variant data, ordinary items, not traps.

### What this means for the probe

The void point is at x −164, z −343 — **well inside** the map's horizontal
footprint (loot spans x −280…−82, z −446…−249). **Signal 1 alone would never flag
it.** It is 24 m below the floor, buried in the map's underside geometry, which is
exactly the case `inside_geometry` exists for. This is the first server-authored
confirmation that the two-signal split is necessary rather than defensive.

### The fixture

`tools/tests/test_loot_honeypot_fixture.py` names the coordinate as
`LABS_LEDX_VOID = (-164.019, -27.768002, -342.966)` and pins three things:

- the 15-of-20 uniform weighting still holds in the SPT snapshot,
- the point is still Laboratory's unique deep outlier,
- this hand-off still spells the coordinate verbatim (ASCII, so it can be pasted
  into code or matched against a raid log).

The first two **skip** when the external database is absent (`SPT_DATABASE`
overrides the path); the third never skips. Every negative control mutates an
in-memory copy — the SPT files are never written.

The same file tests the census itself: the three detectors on synthetic clouds
(including the control that a *populated* lower level must not flag), and the CLI
exit-code contract as a child process — **0** on a clean synthetic map, **1** on a
rigged one, **2** on no data. The child spawn is not incidental: the scope tracer
cannot see an in-process import and its static `declared` scan only covers C++
suffixes, so without a spawned child a change to `loot_outliers.py` would select
no test at all.

This is a fixture for the **in-raid comparison**, not a unit test of the C++
probe: `playable_bounds.h` reads the live game and cannot be exercised offline.
A raid log that flags this coordinate is working; one that does not is not.

### Limits — do not overclaim this

- It proves the placement is **deliberately unreachable** and is the **dominant**
  LEDX spawn. It does **not** prove the live server bans on pickup; no offline
  table exposes that behaviour.
- The identification is by **placement, not by coordinate match** to the observed
  item — the screenshot gave only `[38m]`. With 75% of Labs LEDX spawns going to
  that one void point it is near-certain, but it is not coordinate-verified.
- SPT is a third-party dump. The 15 duplicates are sequential Unity child objects
  (`groupPoint[5]`…`[19]`) and all three Labs variants share them, which is strong
  evidence of BSG authoring rather than an SPT edit — but it is still a dump.
- The census covers **loose loot only**. `staticContainers.json` positions are all
  (0,0,0) — resolved client-side from the scene — so container placement cannot be
  audited offline at all.

## 2026-11-14 — the trap is now refused by name, in the default build

The census above answered "is it rigged" and "is it the only one". This section
records what was shipped on that answer: a **known-coordinate table**, in the
same shape as `module/dev_items.h`, consulted by the loot ESP and the Loot
Teleporter.

### Why a table and not the geometric probe

`playable_bounds.h` stays as it is — it is still the thing that finds a trap we
have *not* seen. But it cannot be the mechanism for this one:

- the inside-geometry half needs a collider **at** the point. A trap in empty
  space below the map overlaps nothing, so `OverlapSphere` returns nothing and
  the probe answers "reachable";
- the bounds half needs `GlobalColliderBoundsZone` to resolve and its
  `BoxCollider` to be readable;
- and the whole probe is **debug-only** at the ESP call site, because it costs a
  managed call per item.

A coordinate we already know needs none of that. `honeypot_spawns::at()` is
three float compares: no managed call, no allocation, no per-raid state. So it
runs in the **default build**, before any probe has armed.

### The tolerance is measured, not tuned

Every authored position within **1.0 m** of the void coordinate — all **273** of
them, across all 19 locations — is *exactly* that coordinate, on a LEDX spawn
point, in a Labs variant. Nothing legitimate is anywhere near it. The table uses
**0.5 m**: generous against float drift, half the measured empty margin. No map
key is needed, for the same measurement.

### The three gates

| Surface | Where | Behaviour |
|---|---|---|
| Loot ESP | `EspModule.cpp`, right after the position read and **before** the distance gate | `continue` — the row is never built. Logged once per raid. |
| Teleport press | `WorldModule::loot_item_matches`, **before** the `filter == 0` return | refused for every filter, counted as `rigged-spawn-refused` |
| Teleport preview | both count loops (all-loot and quest) | not counted, so the card cannot promise what the button leaves on the ground |

The placement of the press gate is deliberate and is the lesson already recorded
at the dev gate in that same function: a gate below the filter-0 short-circuit
protects every filter *except* "All loot", which is the one most likely to be
pressed.

`is_candidate(template_id)` is a **pre-filter, not the verdict**. The teleport
preview walks every loot object on every world update; asking the template first
means only the bait pays the transform read. Promoting it to the refusal would
hide every genuine LEDX on Labs — the trap *is* a LEDX, and LEDX is real loot.

### What is covered, and what is not

- There is exactly **one** `transform_set_pos` in `WorldModule.cpp`, and every
  path to it goes through `loot_item_matches`. No mover bypasses the gate.
- The **container** path passes no `loot_obj`, so the gate is inert there. An
  item inside a crate has no world position of its own; the crate's position is
  not the item's, and testing it would be a category error.
- The ESP's other loot source is `container_marker_snapshot_`, which is crate
  contents — same reasoning.

### Verification

- `tools\harness\run_windows.bat` — **exit 0**, 0 `[FAIL]` markers. The new
  `test_honeypot_spawns` case reports **25 assertions, 0 failed**, and compiles
  the shipped header standalone (it needs only `<string>`).
- `tools/tests/test_honeypot_gate.py` — 10 checks, each with a negative control
  that puts the source back into the broken shape: gate deleted, gate moved
  below the distance gate, gate moved below filter-0, the position half dropped
  so the pre-filter becomes the verdict, either preview gate removed, the
  transform guards removed, the report dropped.
- The harness case's own negatives are the five **real** LEDX shelf coordinates
  from the same authored group, plus the void's XZ at floor height — the
  assertion that fails if depth is ever dropped from the comparison.
- Full `tools/tests` under the scope tracer: **1404 passed, 15 skipped, 3 failed**,
  and all three failures were this change's own collateral, fixed here:
  - `test_dup_scan.py` — the first-party scale moved to **257 / 242 files,
    570,055 / 569,544 tokens**, fully attributable (+186 the new header, +295
    across the four files that ask it). Bands hold; assertions and the
    measurement log updated from the tool.
  - `test_loot_teleport_ghost_gate.py` — its negative control spelled a literal
    anchor, "ghost gate immediately followed by `filter == 0`". The new gate sits
    between them, so the anchor matched nothing and **the control passed on
    unmutated source**. It now cuts the gate block out of the brace-matched body
    and re-inserts it after the short-circuit, with two `assertNotEqual` premises
    so a stale anchor can never pass silently again. This is the same defect the
    project's negative-control rule exists to catch, found by the rule.
  - `test_pointer_members_initialised.py` — `trap::template_id` had no
    initialiser. Defaulted all four members; the type stays an aggregate, so
    `k_traps[]`'s brace initialisation is unchanged.
- The scope map was re-derived (1422 tests, 462 files, 0 first-party sources no
  test names) and `test_scope.py check` is clean; `honeypot_spawns.h` selects the
  new gate tests.
- After those three fixes: `tools/tests` **1410 passed, 12 skipped, 85 subtests,
  0 failed** (`-n 16 --dist worksteal`, 152 s), and `run_windows.bat` re-run over
  the edited header — **exit 0, 45 cases, 0 `[FAIL]`**, `honeypot_spawns` still
  25/0.
- Full `Prod|x64` CMake/Ninja build and link, slot `opencode`, 21 steps:
  **exit 0, 0 errors, 0 warnings**, all three DLLs linked. No first-party source
  postdates `TarkovAddons.dll`, and both new log strings (`skipped a known rigged
  spawn`, `rigged-spawn-refused`) are present in the shipped binary — the change
  is in the artefact, not only in the tree.

### Still open

The in-raid check. The table is proved against authored data, not against a live
raid: a Labs run should now show `loot ESP: skipped a known rigged spawn at
(-164.019, -27.768, -342.966)` once, no LEDX row at that position, and a teleport
press that leaves it on the ground. Until that log exists, this is
**build- and suite-verified, not raid-verified**.
