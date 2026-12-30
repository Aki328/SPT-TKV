# Known issues (cross-raid state)

Functional bugs observed during play, not yet fixed. Listed so they are not lost.

## 1. Quest POI persists after completion (partially addressed 2026-10-23)
Quest POI markers showed in a raid for quests already completed in a previous
raid. Raid reset now clears `quest_poi_store` and resets `quest_esp` incremental
state (commit 2c23b1b70), and the existing 5 s `drop_completed_pois` sweep
re-checks completion. If POIs still appear, the collect-time completion filter
in quest_esp needs investigation (does the collect read live quest state?).

## 2. Sidequest "ghost" items (addressed 2026-10-23)
Sidequest item labels appeared (and the loot teleporter picked them up) for items
whose quest was not active this raid. Fixed by clearing the sidequest selection
on raid reset (commit 2c23b1b70). Mid-raid completion still relies on the
player re-picking; a live re-validation would be a follow-up.

## 3. Wishlist / sidequest item lists stale across raids (addressed 2026-10-23)
Not confirmed that the wishlist/sidequest item lists are refreshed between raids
or on raid entry; teleports/marks items for already-completed objectives.
Needs verification: does `gameworld_update` / raid entry re-read quest state and
rebuild the item sets, or carry them from the previous raid?

## 4. Optics stale camera pointer (addressed 2026-10-23; no recurrence observed)
Optic camera pointer (`g_esp_fps_cam`, `esp_optic_cam`) was not cleared when
scene objects went away, so the next raid's first frames used a dead camera and
labels drew nothing. Fixed in commit 8dbb2a1ca. **Checked 2026-11-01** against the
shipped log (six sessions, game build 1.3.0.0.48484): the symptom does not
reappear — `esp-path` reports `usingOptic=true pipeline=valid` on 137 state
changes with `BaseOpticCamera(Clone)` named. The optic path is broken for a
different reason; see §6.

## 5. Overlay non-std exception in ESP::draw_overlay (diagnosed)
Backtrace capture + per-subsystem guards added (commits 41d734331, 2bed72960,
417a045f5). Run and symbolize to identify the exact throwing site.

## 6. Optics packet build rejects 100% of frames on 1.3.0.0.48484 (open, measured 2026-11-01)
While scoped, the optic pipeline sits at `built=0 failed=N (100% fail)` for long
stretches, so the ESP draws through the radial fallback instead of the lens. Measured
from the shipped log (2026-10-31 19:22 → 2026-11-01 12:14, 2,662 reject windows):
`lens transform hierarchy` 1,911, `live material vectors` 577 (a stage not seen
before), `lens mask polygon empty after clip` 47, `lens image size out of family`
22. The route itself is accepted, so this is packet assembly, not the instance-ID
route. `optic-hier` proves the cached transform's `+0x70`/`+0x78` are readable, so
the hierarchy reject is downstream of them — the probe does not yet print `index`.
Full evidence and the ordered next steps are in `tools/optics_status.md`
(2026-11-01 section).
