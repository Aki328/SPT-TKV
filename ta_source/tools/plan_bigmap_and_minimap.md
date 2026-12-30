# Plan: keybound full-screen map + minimap show/hide

Status: **steps 1–7 implemented, and the out-of-raid path repaired 2026-10-19.**
What step 6/7 still do NOT do is listed under "Known limits" below, and the
biggest of them is structural, not a missing feature. Submodule `dynamicmaps`
at `4944764` (tag `1.2.1`), checked out and read. Attribution resolved by the
user: open-source, credit where due. Working tree clean.

Supersedes `tools/plan_bigmap_and_minimap.md` (which superseded `tools/plan_dynamicmaps_minimap.md`).

> **2026-10-30 — click to teleport, a radar zoom that actually zooms, and
> the default key moved off a key the game owns.**
>
> **Click a marker, go there.** A left press and release with no drag between
> them hit-tests the markers the DRAW PASS put on screen this frame
> (`EspModule::big_map_pickables`, filled by `draw_big_map_markers`), and
> teleports to the nearest one within 12 scaled pixels. Two things make it
> a click rather than a guess: the release is what counts, and the press has
> to have STARTED on the map — `io.MouseClickedPos[0]`, not `hovered`, which
> describes the release position and is true for a drag that began on a menu
> button. The pickable list is cleared BEFORE the `!ctx.draw_list` guard, so
> a frame that draws no window leaves nothing clickable. Teleport reuses the
> TeleportModule shape (`component_get_game_object` → `gameobject_get_transform`
> → `+0.25 m` → `transform_set_pos`) and refuses outside a raid or with a
> stale player pointer BEFORE it dereferences one; the pointer is published
> per frame in `gameworld_update` and cleared in `application_update` at the
> raid edge. Toggle: `big_map_click_teleport_cb`, default on.
>
> **The radar's Range slider was a control that lied.** `radar_range` stored
> and displayed 400 m while `draw_radar_overlay()` rendered a hardcoded
> `constexpr float range = 75.f`. The wheel wrote it and nothing changed.
> The renderer now reads `MinimapModule::render_range_meters()` = 75 / zoom,
> and that ONE function is what the picture, the drag maths and the corpse
> cull all read. The new control is `radar_zoom_itm` (0.25–4, default 1), a
> MULTIPLIER on purpose: the user's question is "how much closer", and the
> one place a ratio becomes a distance is `render_range_meters()`. The old
> `radar_range` is DELETED, not hidden — the first version hid it, and
> `test_no_orphan_values.py` went red on exactly that: a value hidden from
> its card and drawn nowhere is a setting nothing can change. `range_itm` in
> an existing config is simply ignored. The big-map wheel was already
> multiplicative; that is unchanged.
>
> **The default key is `,` — measured, not assumed.** The game's own
> `Control.ini` binds `M` (recorder) and `N` (ToggleGoggles), and `INSERT` is
> this mod's menu key, so all three were out. `,` was bound by nothing. The
> big map's floor shortcuts used to be `,` and `.` and moved to `[` / `]`
> (`\` still clears the override), which the win32 backend reaches through
> its scancode fallback. A stored `HK:map.big_map;0;` from before the default
> would otherwise cancel it on every existing install, so `hotkeys::load()`
> now keeps a compiled default when a config says 0 — scoped to bindings
> that have one and do NOT own their key storage, so fly_up/fly_down still
> persist a cleared key. Reset Defaults reads the same `default_key` field
> instead of its own hardcoded list.
>
> Twelve new cases in `tools/tests/test_bigmap_controls.py`, each observed to go
> red under a mutation of the code it guards. The `range_itm` key is left in
> the locales: nothing reads it, and deleting it from nineteen files is a
> separate sweep.

> **2026-10-19 — the big map worked, and it worked on nothing.**
>
> **The picker's "current" entry named no map.** The option list is
> `["current", map1, map2, ...]` — "current" is index **0**. The reader
> (`location_for_index`) treated index 0 as *invalid* and index **-1** as
> "current", because the widget had been constructed with a -1 sentinel.
> **`SelectValue` cannot hold a negative value**: `clamp_value()` forces
> `value_ >= 0`, and it runs from the constructor and from `draw()` **every
> frame**. So the sentinel was clamped to 0 the moment the widget existed,
> and the one entry that should have named the map you are in resolved to an
> empty string. Out of raid, `shown_location_` was therefore empty and
> `draw_overlay` returned before the window opened.
>
> **There was no out-of-raid fallback.** `current_location_id_` is written
> only in `gameworld_update`, which only runs in a raid, and it is never
> cleared when the raid ends — so before the first raid it was empty and
> there was nothing to fall back on. **§6.3 asked for this decision and it
> was never taken; it is taken now:** out of raid, the map you were last in,
> and if there has never been one, the first map in the list. **Not applied
> in a raid** — a wrong map under a live raid is worse than no map.
>
> **The big map asked for the location differently from the radar.** The
> `get_LocationId` *property* fallback lived only in
> `EspModule::read_location_id`, so on a build where the location id is
> exposed only as a property, the radar got an id and the big map got `""`
> — and the big map's window never opened. Both now go through
> `eft_api::read_location_id`, which has both readers.
>
> **The note that explains the raid lock now only appears in a raid.**
> It used to render unconditionally, so out of raid it sat next to a
> working picker and claimed a rule that was not in force.
>
> **And a number, because "no static markers" had two answers.** The one-shot
> `big-map:` line reports the config it resolved and the available vs drawn
> counts, once per map rather than once per frame. The data was never the
> problem — 33 of 34 Customs locked doors were within 2 m of a door glyph
> (`marker-door: map=bigmap markers=34 doors=220 within_2m=33 worst=39.9m`,
> 2026-10-19) and 0 of 261 markers across the twelve maps fall outside their
> map rect — but the big map had no way to show a map at all.
>
> `721d76b31`, `Prod|x64` build exit 0, 0 first-party warnings. Six new
> cases in `tools/tests/test_bigmap_controls.py`, each with a negative
> control that was run and observed to go red.

> **2026-10-15 — steps 6 and 7 landed, and one live bug went with them.**
>
> **The bug first, because it was there all along:** `MapModule::player_pos_` was
> declared, read in three places (floor pick, player dot, and the view centre) and
> **written nowhere**. `gameworld_update` took `main_player` as
> `[[maybe_unused]]`. So the dot rendered at world origin — and (0,0,0) is inside
> Customs' playable area, so it looked like a position rather than like no data.
> It is now read from the player's transform, and a bool `has_player_pos_` rides
> alongside so "at the origin" and "not known yet" are distinguishable.
> `tools/tests/test_bigmap_controls.py` pins the assignment, and its control
> (the `[[maybe_unused]]` restored) goes red.
>
> **4.3, all four items:** wheel zoom (multiplies the slider, so the slider stays
> the per-raid baseline), drag pan (left-drag over the map; the window is
> `NoMove` so a drag cannot be confused with moving the window), and **level
> switching** — `,`/`.` to cycle `active_overlay_index`, `\` to go back to
> "follow the player", plus three buttons. The override lives in `minimap.h`
> beside the state it overrides and is consumed by `update_active_layers`, so it
> survives the per-frame re-derivation that would otherwise undo it.
> `notify_location_changed` clears it: a stored index is into ONE map's
> `overlay_layers`.
>
> **The markers are EspModule's, not MapModule's.** `draw_big_map_markers` sits
> next to `draw_radar_overlay` and reuses the same snapshots, helpers, glyphs and
> fonts. A second renderer in `MapModule` would be a second set of colours, sizes
> and label anchors that could drift from the radar's with nothing noticing.
> `MapModule` holds an injected `EspModule*` for exactly that one call.
> Four layer checkboxes (`big_map_quest_cb` / `_exfils_cb` / `_players_cb` /
> `_static_cb`) gate the layers independently of the radar's.
> No distance cull on the big map: a whole-map view exists to show what the
> 75 m radar cannot.
>
> **Step 7's drop-down exists and is inert in a raid, on purpose.**
> `minimap::active_map()` is ONE global loaded map and
> `EspModule::draw_radar_overlay()` re-requests the player's own location every
> frame. A second map cannot be loaded alongside it, so honouring a mid-raid pick
> would draw Woods' terrain with Customs' extracts on it — confidently wrong.
> So the picker is **disabled** in a raid (with an info row saying why) and
> works out of raid, which is where "browse a map you are not in" is the whole
> point. Loading a second map means giving `active_map()` per-view state plus the
> SVG/tile caches and the reload handshake. That is its own piece of work and is
> listed as the first known limit.

### Known limits (not missing features — measured decisions)

1. **One loaded map at a time.** See above. Fixing it is the largest remaining
   item on this plan.
2. **Quest POIs only appear on the current location's map**, because
   `poi_entry.pos` is world-space. Out of raid the map is terrain, layers and
   static markers only.
3. **Wheel zoom is not a zoom *level*.** It is a continuous multiplier clamped to
   the slider's 1–8. There is no integer zoom step, so no tile-level LOD change
   beyond what `build_map_view` already does.
4. **`get_active_floor` re-derives from `player_pos_` every frame** even with a
   manual override set; the override wins inside `update_active_layers`, so the
   result is right, but the derivation still costs what it cost before.

> **2026-10-13 — step 5 landed.** `static_markers[]` and `labels[]` now parse in
> `minimap.h` and draw on the radar behind two MinimapModule checkboxes
> (`radar_minimap_static_markers`, `radar_minimap_labels`, both default off,
> i18n keys in all 19 locales). 242 markers + 270 labels across the eleven maps
> that have DynamicMaps data (terminal is the arena and carries none). Extract
> and Transit markers were deliberately **not** merged — this project reads
> those live. Provenance and the coordinate mapping are in
> `TarkovAddons/assets/maps/static-markers-LICENSE.md`, and
> `tools/tests/test_map_asset_integrity.py` gained five cases, one of which
> exists because the obvious bounds check could NOT catch the mapping error it
> was written for. Full record in `tools/handoff_bigmap_progress.md`.

## 0. The goal

1. **A keybind (M) that opens a full-screen, opaque map** with markers from the
   DynamicMaps project. Entirely internal to our process — **no hooking of or
   interaction with the game's own map screen.**
2. **The map shows current quest objectives**, following the existing quest/ESP
   behaviour. Map chosen from a drop-down list.
3. **The minimap hides when it should** — currently only out of raid; it stays
   visible over the player's own inventory.

Build order: **1 → 3 → 2** (minimap fix → asset harvest → big map), escalating
change surface.

## 1. Quest integration — the key dependency (investigated)

This was the unknown. It turns out to be a short path, because **the minimap
already does exactly this.**

`quest_esp::poi_entry` (`quest_esp.h:44-52`):

| field | type | render-thread safe? | use |
|---|---|---|---|
| `pos` | `unity::vector3` | yes | world metres — the projection input |
| `quest_name` | `std::string` | yes | marker label |
| `description` | `std::string` | yes | marker tooltip |
| `type` | `poi_type` (`visit`/`find`/`place`) | yes | colour via `quest_poi_color()` |
| `distance` | `float` | yes | label |
| `condition` | `Il2CppObject*` | **no** | not needed |

Cross-thread path (verified):
- `quest_poi_snapshot` = `std::shared_ptr<const std::vector<poi_entry>>`
  (`EspModule.h:1664`) — immutable snapshot, safe to read any frame.
- Published on the **game thread** in `gameworld_update` (`EspModule.cpp:7669`,
  under `data_mutex`).
- Copied to `local_quest_poi` on the **render thread** at the top of
  `draw_overlay` (`EspModule.cpp:4937`, same lock).
- The minimap already iterates it at `EspModule.cpp:2264` and projects each
  `poi.pos` through `minimap::world_to_uv`.

**So the big map does not need a new data source.** It reads the same
`quest_poi_store` snapshot, projects `poi.pos` the same way, and draws with
`quest_poi_color(poi.type)`. The only genuinely new work is the larger view,
the level switching, and the drop-down.

### 1.1 The two scopes the user offered

- **Minimum (in-raid point objectives):** read `quest_poi_store`, project
  `poi.pos`. This works today, in raid, with no new acquisition.
- **Ideal (drop-down map + quest objectives on any selected map):** the drop-down
  implies viewing a map you are not currently in. But `poi_entry.pos` is a
  *world* coordinate in the *current* location's space — it is meaningless on a
  different map. So quest objectives can only ever show on the **current**
  location's map. The drop-down is still useful (pick any known map to view), but
  quest markers will only appear on the map matching the current `LocationId`.

  **Recommendation:** build the minimum now; add the drop-down knowing that
  quest markers are current-location-only. This is an honest limitation to
  surface to the user, not a hidden one.

## 2. Part 1 — Minimap show/hide (build first)

### 2.1 The bug

`eft_api::query_external_loot_inventory_open()` (`eft_api.h:6427-6472`) returns
true only for `TransferItemsInRaid` (**43**), or `Inventory` (**16**) **with** `LootItem`
set / `ShowAsGridContent` true (looting a container). Opening your own backpack is
type 16 with no `LootItem` → **false** → the minimap stays full-size over the
inventory. It is only ever used to *shrink* to 120 px (`EspModule.cpp:1982`),
never to hide.

> **The numbers in this section were wrong when it was written.** It said 15 and
> 42, from the first two values anyone had. **Every dump on disk (seven builds)
> says 16 and 43**, and 15 is `HideoutCircleOfCultists` — so the minimap never
> hid over the inventory at all, for the two days the first implementation was
> live. `tools/tests/test_screen_type_constants.py` re-derives them from a dump
> when one is present and pins both call sites; its control (15/42 restored)
> fails 2 of 4.

### 2.2 The fix

Add `eft_api::is_ui_blocking_screen_open_cached()` — same atomic-cache pattern,
wired into the existing per-frame update at `EspModule.cpp:5916`. Return true
for `Inventory` (16) and `TransferItemsInRaid` (43) regardless of `LootItem`/
grid. Then in `EspModule::draw_overlay`, after the existing `is_in_raid` gate
(`EspModule.cpp:4881`):

```
if (eft_api::is_ui_blocking_screen_open_cached()) return;
```

Keeps out-of-raid behaviour identical; adds the inventory case.

### 2.3 Unknown (hand-off)

We know only two `EEftScreenType` values (16, 43). We do not know the
"no screen / gameplay" value, so "any blocking screen" is not yet expressible.
See §6.1.

## 3. Part 3 — Asset harvest (build second)

With attribution resolved and order 1→3→2, the harvest lands before the big map
so the map has content to show.

1. **Labs + Labyrinth SVGs** — the only two maps with no abstract art today
   (`laboratory.json`/`labyrinth.json` have `svg: null`). Drop into
   `TarkovAddons/assets/maps/`, add RCDATA ids in `menu_background.rc`.
2. **Static markers (384) + labels (270)** — new `map_config` fields + a draw
   path. `LockedDoor` first: `DoorsModule` already scans `Door`/`KeycardDoor`
   (`EspModule.cpp:3859-3861`), so it is presentation-only. Skip static
   Extract/Transit markers — they duplicate live reads and desync from
   eligibility.
3. **Fix the five broken overlays** (see §5) — the fix data is DynamicMaps'.
4. **Marker icons (17 PNGs)** — atlas-pack; 17 loose descriptors against the
   63-slot SRV heap (`dxhook.cpp:219`) is affordable but not free.

Attribution files go alongside the assets, credited to Shebuka / acidphantasm /
TarkovTracker / TarkovDev / game-icons.net as marked in
`dynamicmaps/Plugin/Resources/**`.

## 4. Part 2 — The full-screen map (build last)

### 4.1 Open mechanism

**Our own M keybind, no game hooking.** Register `hotkeys::add_toggle` against a
`CheckboxValue` on the new module; `hotkeys::tick()` already polls
`GetAsyncKeyState` on the game thread (`hotkeys.h:158-200`). M is safe precisely
because we are *not* suppressing BSG's map — ours is an independent ImGui window.

This is the one place we deliberately diverge from DynamicMaps (which hijacks
`MapScreen.Show`). The user was explicit: no hooking the original game's
behaviour.

### 4.2 Module

New `MapModule` (`module/impl/MapModule.h/.cpp`), registered in `ModuleManager.h`
beside `MinimapModule`. Its `draw_overlay` must **not** be gated on `is_in_raid`
(the map should work in the stash/menu too), so it cannot live in `EspModule`
whose `draw_overlay` early-returns on `!is_in_raid` (`EspModule.cpp:4881`).
`MapEditorModule` sets the precedent: a map-adjacent module with an empty
`draw_overlay` sharing the `minimap::` singleton.

The overlay dispatch (`menu.cpp:1440-1444`) runs every frame, is **not**
raid-gated, and uses `ImGui::GetBackgroundDrawList()` — a new module's
`draw_overlay` is called every frame and may open a window.

### 4.3 The view

A centred, opaque ImGui window sized to ~90 % of the smaller screen dimension
(`ImGuiCond_Once`), reusing existing machinery:

- `minimap::request_active_map(current_location_id)` + `get_active_floor(...)`
  — as `draw_radar_overlay` does (`EspModule.cpp:5163-5180`).
- `minimap::build_map_view(...)` for projection, then `svg_raster_map::draw_layer`
  / `tile_raster_map::draw_layer` for base + overlay layers.
- **Quest objectives:** iterate `quest_poi_store`, project each `poi.pos` via
  `minimap::world_to_uv`, draw with `quest_poi_color(poi.type)` — the same call
  the minimap makes at `EspModule.cpp:2264`.
- Existing marker vectors (`local_players`, `local_exfils`, `local_transits`,
  `local_bot_corpses`) + `resolve_minimap_marker_point`.

New versus the radar: **zoom** (wheel), **pan** (drag), **level switching**
(`.`/`,` + Shift+wheel, cycling `active.active_overlay_index` — the feature the
radar cannot do at all), and the **map drop-down**.

### 4.4 The drop-down, and its honest limit

**Default behaviour (decided):** the map opens showing the map list. Until the
drop-down is ready, the view is **active in-raid only** (where a current
location and quest data exist). Game does **not** pause on map open — live
player position is available.

A `##maps` combo listing every config in `minimap::config_set`. Selecting one
calls `request_active_map(id)` and the view shows it. Per §1.1: quest markers
appear **only** when the selected map is the current location, because
`poi_entry.pos` is in the current location's world space. Static markers and
labels from DynamicMaps are per-map and will show for any selected map.

### 4.5 Input routing

Keybind flips a `bool` on the game thread (the `waiting_for_key` atomic join,
`hotkeys.h:56-60`); `draw_overlay` reads it. Drag/scroll/`.`,` are
render-thread `ImGui` reads in the same frame — no cross-thread state.

## 5. Latent bugs in current assets (independent of the harvest)

Measured across all 12 shipped `.json`. Failure mode confirmed: an unmatched
`svg_layer` makes `rasterize_visible_layer` return false (`svg_raster_map.cpp:204-209`)
and `draw_active_map` skip it (`minimap.h:2471`) — a **silent blank**, no log.

| map | overlay | problem |
|---|---|---|
| `bigmap` | 4th Floor | `svg_layer: "Third_Floor"` — duplicate; draws 3rd-floor art on the 4th |
| `reserve` | 4th Floor | `svg_layer: "Third_Floor"` — no such id in `reserve.svg`; blank |
| `reserve` | 1st Floor | `svg_layer: "Bunkers"` — duplicate of the Bunkers layer |
| `reserve` | 2nd/3rd/5th | `svg_layer: null` — satellite-only |
| `laboratory` | both | `svg_layer: null` — satellite-only |

`reserve.svg` contains exactly one layer id (`Ground_Level`); five of six
overlays cannot draw in abstract mode.

**No test would catch this.** Add `tools/tests/test_map_asset_integrity.py`
asserting every non-null `svg_layer` resolves to an `id` in its `.svg` and no
two overlays in one map share a layer. It fails today, on 5 overlays across 2
maps. That is the point.

## 6. Hand-off notes — unreachable on this machine

No gamedump, no ISIL references, no live process. These are **unknown**, not
missing. Each needs a Windows box with the game and a dump.

### 6.1 `EEftScreenType` — full enum values
Known: `Inventory = 16`, `TransferItemsInRaid = 43` (`eft_api.h:6454-6455`).
**The 15/42 in the first draft of this file were wrong** — every dump on disk
says 16 and 43, and 15 is `HideoutCircleOfCultists`.
Needed: the **"no screen"/gameplay** value (to express "any blocking screen is
open"), the **MapScreen** value, and whether traders/stash/hideout have their
own. Get it by dumping `EFT.UI.Screens.EEftScreenType` from `Assembly-CSharp.dll`.

### 6.2 Does the game pause while BSG's map is open?
If it keeps simulating, our overlay draws over a live game; if it pauses,
`gameworld_update` may stop and the per-frame cache updates (`EspModule.cpp:5916`)
stall. Affects whether the full-screen map can rely on live player position.
**Measure on a live client**, not from source.

### 6.3 `current_location_id` out of raid — DECIDED 2026-10-19
`scan_configs()` runs out of raid, but `current_location_id` is cleared by
`reset_raid_context()` (`EspModule.cpp:5877-5884`). The full-screen map in the
menu may have configs but no active location. Decide: show the last location's
map, or default to the drop-down's first entry.

**DECIDED: both, in that order.** Out of raid the big map shows **the map you
were last in**; if there has never been one, **the first map in the list**.
`MapModule::first_config_id()` is the fallback, and it is deliberately **not**
applied in a raid — a wrong map under a live raid is worse than no map.
`721d76b31`.

**This question had a second half nobody wrote down:** the picker's "current"
entry was index 0 in the option list and index -1 in the reader, and the -1
could not survive `SelectValue::clamp_value()`. So "the map you were last in"
resolved to nothing, and the out-of-raid big map had no location at all —
which is the symptom this section was written to explain, arriving by a
different road. Fixed in the same commit.

## 7. Build order

| # | step | blocked on |
|---|---|---|
| 1 | `test_map_asset_integrity.py` (fails today) | — |
| 2 | Fix the 5 broken overlays | — |
| 3 | `is_ui_blocking_screen_open_cached()` + hide minimap | — |
| 4 | Labs + Labyrinth SVGs + attribution | — |
| 5 | Static markers + labels (LockedDoor first) | — |
| 6 | `MapModule` + M keybind + full-screen view + quest objectives | 1–5 |
| 7 | Map drop-down (current-location quest limitation documented) | 6 |

**All seven landed.** Steps 1–5 in `c357c3dc4` (step 5 under `8be6028a7`);
step 6's first increment in `8d7d62929`; steps 6 and 7 complete in
`0aac691fb`, with the picker rebuild in `a8a579a74`. The table is kept
because it is the order the work was done in, not a backlog.
