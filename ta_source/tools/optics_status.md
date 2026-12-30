# Optics / projection — current implementation status

**As of 2026-11-01 12:18, game build 1.3.0.0.48484 — see the section immediately
below.** The header measurement that follows is the previous one and is kept
because it is the last record of the pipeline *working*: 2026-10-19 16:18, build
`0x6AD615DD`, session pid 20584 (16:10:16 → 16:18), game build `1.2.5.0.48146`,
64 windows, one optic (mesh `4293150382`) at 4.89x and 1.2x.

**The current state is the 2026-11-01 section immediately below, and it is NOT
healthy.** The 2026-10-19 section that follows it was the last *working*
measurement, on game build 1.2.5.0.48146; the game has since moved to
1.3.0.0.48484 and the pipeline rejects 100% of frames in long stretches there.
The log now also names the mechanism: **once two sight instances are measured
interchangeable, the route is pinned to one of them and never refreshed again**,
so the cached lens's transform and material go stale and every later packet is
rejected. Worse, the verdict is not tied to the pair it was measured on: a
*third* sight object inherits it, which is what turns a bad minute into the rest
of the session. See "The cause the log now names" and "Why it comes back after a
raid" below. **While the packet is invalid the ESP draws nothing through the
lens, by design** — that is the user-visible symptom, not a separate bug.
**Three invalidation fixes landed on 2026-11-01** (pair-scoped verdict,
stage-driven invalidation, local-player reset). Every figure in this section is
the *before* state; the first capture with the fixes in — a six-raid session —
is under "Landed" below.
**Sections 1–9 are the 2026-10-06 session** (build `6AC53108`, pid 8960, 103
windows) and are kept verbatim as the last record of a *working* pipeline on a
*different game build* (1.2.5.0.48146 came later). They are not a baseline for
either later measurement.

This is the standing page for "is the optic pipeline healthy right now". History,
retractions and dead ends live in `TarkovAddons/Workstream_status_2026-09-24.md`;
the 21:24:50 crash is written up in `.opencode/handoff-archive/handoff_call_through_null_crash.md`;
the lens-size-gate analysis that is now archived is
`.opencode/handoff-archive/OPTIC_ANALYSIS_2026-10-06.md`.

**Every rate in the 2026-10-06 and 2026-10-19 sections is summed over all windows
of one session; the 2026-11-01 section sums three sessions and gives the split.**
Single windows in this pipeline swing between 1 µs and 42 ms, and I have twice read
one window as the whole thing. Do not quote a window.

**Counts taken from a live file drift as you read it.** The shipped log is
appended to while the game runs, so re-running the same command minutes later
gives a different total. Today the reject-window count went 2,662 → 2,802 → 2,822
across three measurements of "the same" file. The 2026-11-01 figures below are
anchored to `build/optic_log_snapshot_2026-11-01_1218.txt` (19,910,042 bytes,
lines through 12:18:39); re-derive against that file, or against a fresh
snapshot and a fresh date.

---

## 2026-11-01 — on 1.3.0.0.48484 the route gets pinned to one sight, then rejects every frame

**Read this before §0.** §0 is the 2026-10-19 state on 1.2.5.0.48146 and is kept
verbatim as the last record of a working pipeline; it is not the current answer.

Measured from a snapshot of the shipped log
(`build/optic_log_snapshot_2026-11-01_1218.txt`, copied from
`C:\Battlestate Games\BsgLauncher\tarkovaddons_log.txt`), six sessions,
2026-10-31 19:22:34 → 2026-11-01 12:18:39, game build **1.3.0.0.48484** (the
profile gate logs `eft-1.3.0.0.48484` six times):

| pid | build stamp | session | optic lines | reject windows |
|---|---|---|---|---|
| 19504 | `0x6AE60E66` | 19:22:34 → 19:38:31 | 4 | 0 |
| 10848 | `0x6AE619DD` | 19:40:19 → 20:27:43 | 5 | 0 |
| 2360 | `0x6AE6491B` | 23:03:36 → 23:58:15 | 110 | 4 |
| 5244 | `0x6AE6491B` | 07:14:35 → 09:15:12 | 31,593 | 1,919 |
| 20460 | `0x6AE6D97D` | 09:22:01 → 10:37:27 | 6 | 0 |
| 24056 | `0x6AE6F250` | 11:04:08 → 12:18:39 | 14,965 | 899 |

**2,822 `optic-rejectcycle` windows: 31 with `failed=0`, 2,791 naming a failing
stage.** Windows / occurrences (a window can name two stages):

| stage | windows | occurrences |
|---|---|---|
| `lens transform hierarchy` | 2,152 | 63,140 |
| `live material vectors` | 577 | 17,980 |
| `lens mask polygon empty after clip` | 47 | 926 |
| `lens image size out of family with baseline` | 22 | 244 |
| `optic sight object changed (route rebuild pending)` | 8 | 9 |
| `lens image basis (HC.w-\|HU.w\|-\|HV.w\| > 0.001)` | 1 | 8 |
| `ellipse: no usable source (AABB rejected and no mesh)` | 1 | 3 |

Per session:

- **pid 5244 (1,919 windows, 16 healthy).** One stage dominates: `lens transform
  hierarchy` 1,871 windows / 55,300 occurrences, plus `lens mask polygon` 24,
  `lens image size` 10, `optic sight object changed` 3. Failures begin at 07:28:00
  (image size) and interleave with healthy windows until 08:29:18; **everything
  after 08:29:23 fails**, to the end of the session at 09:11:27.
- **pid 24056 (899 windows, 14 healthy).** `live material vectors` 577 / 17,980 is
  as large as its hierarchy count (281 / 7,840); `lens mask polygon` 23,
  `lens image size` 9, `optic sight object changed` 3, `lens image basis` 1,
  `ellipse: no usable source` 1. Failures begin at 11:47:03 and interleave with
  healthy windows until 11:47:32; **everything after that fails**, to the end of
  the snapshot at 12:18:39 — the game was still running when it was taken.
- **pid 2360 (4 windows, 1 healthy).** `lens image size` 3, `optic sight object
  changed` 2, all between 23:38:57 and 23:39:00. It is a three-second fragment;
  the process lived until 23:58 with no further optics traffic.

### The shape: healthy, then a stage that never clears

`built=0` (100% fail) in **2,742 of the 2,791** windows that name a failing
stage. The 49 exceptions are **all** in a transition minute — 23:38–23:39,
07:28, 08:28–08:29 and 11:47 — i.e. the windows sampled while the pipeline was
still partly building, so they do not soften the rule: once a stage trips it
stays tripped, and every sustained stretch is `built=0`. (Re-derive: 2,822
windows total, 31 with `failed=0`.) The failures are progressive and in stage
order, not one gate:

- pid 5244: image size (07:28:00–08:29:18) → mask polygon (08:29:06–08:37:32) →
  hierarchy (08:37:32–09:11:27, the end of the session).
- pid 24056: image size + image basis (11:47:03–11:47:16) → mask polygon
  (11:47:11–11:54:00) → live material vectors (11:54:00–12:07:33, 13 minutes) →
  hierarchy (12:13:46–12:18:39, the end of the snapshot).

Each stage that trips is *later* in `acquire_packet` than the one before it, so
this is not four bugs arriving at once: something degrades once and successive
gates start failing as they read the degraded state.

### The cause the log now names: the equivalence verdict pins the route

- **`optic-route: accepted` is printed 11 times in the whole log, and the last one
  in each long session is the last one, period:** 08:28:59 for pid 5244
  (`lens_transform_native=U+0xFC2C72E0`) and 11:47:09 for pid 24056
  (`U+0xA20AD1B0`). Nothing is accepted after that in either session.
- **`optic-equivalence: … now INTERCHANGEABLE - rebuild flap suppressed` is printed
  exactly twice, at those two accepts** — 08:28:59 (`0xF07E9800/0xF07E9880`,
  dCentre 0.0036) and 11:47:09 (`0x36DA4D80/0x36DA4E00`, dCentre 0.0102). Those
  are the same two pointer pairs the `optic-flap` counter reports, both 128 bytes
  apart: `4034828288/4034828416` and `920276352/920276480`.
- **From the verdict onward `optic-flap` reads `rebuilds=0` on every line** (the
  ten lines before it carry `rebuilds=1`/`2` — the rebuilds that produced the
  measurements), and `suppressed` only grows, because `acquire_packet`
  ([optics_lens_pipeline.h:3369-3396](file:///D:/TarkovAddonsReloaded/TarkovAddons/module/optics_lens_pipeline.h#L3369))
  continues on the cached route when the live `<CurrentOpticSight>` differs and
  the pair is interchangeable. That branch does **not** set `route_stale`, which is
  the only thing that makes `optic_lens_ensure_frame` rebuild.
- **Everything after that branch reads the frozen route.** `live material vectors`
  ([…:3595](file:///D:/TarkovAddonsReloaded/TarkovAddons/module/optics_lens_pipeline.h#L3595))
  reads the cached `scales_addr`/`shifts_addr`/`shift_dir_addr`; `lens transform
  hierarchy`
  ([…:3601-3626](file:///D:/TarkovAddonsReloaded/TarkovAddons/module/optics_lens_pipeline.h#L3601))
  reads the cached `lens_transform_native`. When the cached twin is the one the
  game is not currently maintaining, those fail — and with nothing setting
  `route_stale`, they fail for the rest of the session. `built=0`, 13–35 minutes
  at a time, `optic-state … packet=FALLBACK`.
- **The comment at :3386 predicted this and accepted the trade:** "if it ever did
  not [stay alive], the all_finite and HC.w gates below reject the packet rather
  than drawing garbage." On 1.3 it does not stay alive, and the gates are exactly
  what fires. Failing safe is not failing well.
- **The fix, implemented 2026-11-01 but NOT yet measured in a raid** — see
  "Landed" below. Two things were wrong, not one: the verdict was handed over as
  a bare bool (so a third sight inherited it), and a failed cached-pointer read
  did not invalidate the route. Both are now closed, plus a reset keyed on the
  local player for the raid boundary.
- **A diagnostic that reads as a contradiction:** `optic-equivalence` prints
  `dCentre` as the 3-D distance between centres while `routes_interchangeable`
  tests each axis against 0.01
  ([…:1082-1089](file:///D:/TarkovAddonsReloaded/TarkovAddons/module/optics_lens_pipeline.h#L1082)).
  So the 11:47:09 line says `dCentre 0.0102 units, tol 0.01` *and* INTERCHANGEABLE.
  Both are right — each axis was under 0.01 — but the printed figure should be the
  max per-axis delta, or the next reader will spend an hour on it, as this one did.

### Why nothing is drawn through the scope

- **The symptom is a consequence, not a second bug.** With no published packet,
  `world_to_screen_optic_scoped` still counts the attempt, counts
  `fell_back_ensure_culled`, and **returns `{0,0,-1}`**
  ([eft_api.h:3370-3396](file:///D:/TarkovAddonsReloaded/TarkovAddons/module/eft_api.h#L3370)),
  which `is_visible()` rejects on `z` before anything else reads it. The comment
  there says it plainly: "NO PACKET, SO DRAW NOTHING." And with
  `esp_ads_mask_mode == 0` the mask gate is ALWAYS-TRUE, so the section-7 split
  is the only live clip — there is no second path that would keep the geometry
  on screen.
- **Measured, in the one failing stretch that also has a live player list**
  (pid 5244, 08:49:02–08:49:04): `attempts=1882 scoped=0 … drawn=0
  ensure_failed=1881`, then `3663`, `2772`, `3167` — **11,484 projections, 0
  through the packet, 0 drawn**, `mask 0x0 of 1920x1080`, with
  `optic-rejectcycle: built=0 failed=<n> (100% fail) stages=1 :: lens transform
  hierarchy=<n> (100%)` on the same ticks. That is the blackout, counted.
- **`esp-path` agrees from the other end:** pid 5244's last line is
  `usingOptic=true pipeline=fallback maskN=0` at 08:49:02, and it never changes
  again before the session ends at 09:11:27.
- **Do not read the zero-metric minutes as blackout evidence.** pid 24056 shows
  `attempts=0` on every `optic-proj` line for its last 24 minutes (11:54–12:18),
  but the same drips show
  `vis-dist-cap: playersIn=0`, and `esp-path`/`optic-state` stop printing at
  11:47:09 — nothing was entering the draw loop at all. That stretch is valid
  evidence for the reject counters and *not* for a blackout. The 08:49 window
  above is the one to quote.

### Why it comes back after a raid: nothing resets the verdict, and the verdict is not scoped to its pair

- **Gap A — a stale cached pointer does not invalidate the route.**
  `acquire_packet` reports `route_stale` for a sight mismatch
  ([optics_lens_pipeline.h:3388-3396](file:///D:/TarkovAddonsReloaded/TarkovAddons/module/optics_lens_pipeline.h#L3388))
  and for a material identity change, and for nothing else. A failure at the
  later cached-pointer stages — `live material vectors`
  ([:3593-3598](file:///D:/TarkovAddonsReloaded/TarkovAddons/module/optics_lens_pipeline.h#L3593))
  and `lens transform hierarchy`
  ([:3601-3626](file:///D:/TarkovAddonsReloaded/TarkovAddons/module/optics_lens_pipeline.h#L3601))
  — merely returns false, `g_route_valid` stays true, and
  `optic_lens_ensure_frame` never calls `build_route` again. Evidence: only
  **8 of 2,822** reject windows name `optic sight object changed`, while **2,152**
  name `lens transform hierarchy`, and **917 of the 919** `optic-packet: invalid`
  lines read "route accepted, ESP on radial fallback" — the two that name both
  sights instead are 08:49:03 and 11:47:08, and the first of those is Gap B.
  In pid 5244 the hierarchy stage fails from 08:37:32 to 09:11:27 with the sight
  *unchanged* (so the `route sight=/live sight=` variant never prints) — the
  route cannot heal because nothing asks it to. **This is §0's blocker 1
  recurring** — "the cached `lens_transform_native` was stale; the Transform had
  been destroyed between route build and packet acquire", with the same
  `readable=yes` probes — and it was cleared then only by probing the read, not
  by removing the staleness. On 1.3 it is back, and the route that made it
  survivable is no longer being rebuilt.
- **Gap B — the verdict is applied to any sight, not the pair it was measured
  on.** `const bool sights_interchangeable = g_optic_lens.equiv_measured &&
  g_optic_lens.equiv_same;`
  ([eft_api.h:2126-2127](file:///D:/TarkovAddonsReloaded/TarkovAddons/module/eft_api.h#L2126))
  never consults `equiv_sight_a`/`equiv_sight_b`
  ([eft_api.h:1862-1863](file:///D:/TarkovAddonsReloaded/TarkovAddons/module/eft_api.h#L1862)).
  So once one pair is measured interchangeable, **every** later mismatch is
  suppressed, including a sight object that was never in the comparison.
  Observed at 08:49:03.795 in pid 5244: `route sight=0xF07E9880 live
  sight=0x5C48F980` — a third object — while the verdict pair stays
  `0xF07E9800/0xF07E9880` and `optic-flap` still reads `verdict=interchangeable
  (a=4034828288 b=4034828416)` on the session's last line at 09:11:27, with
  `rebuilds=0` throughout. That is the same mistake the cross-sight guard at
  [eft_api.h:2040-2054](file:///D:/TarkovAddonsReloaded/TarkovAddons/module/eft_api.h#L2040)
  was written to prevent — a verdict about a pair that was never compared — one
  level up.
- **Nothing clears it at a raid boundary.** `g_optic_lens`
  ([eft_api.h:1843-1866](file:///D:/TarkovAddonsReloaded/TarkovAddons/module/eft_api.h#L1843))
  holds `route`, `prev_accepted`, `equiv_measured`, `equiv_same` and the two
  sight pointers; `g_route_valid`
  ([eft_api.h:1837](file:///D:/TarkovAddonsReloaded/TarkovAddons/module/eft_api.h#L1837))
  is cleared only at
  [eft_api.h:2175](file:///D:/TarkovAddonsReloaded/TarkovAddons/module/eft_api.h#L2175),
  on a real sight change. `optic_lens_note_local_player`
  ([eft_api.h:1878-1880](file:///D:/TarkovAddonsReloaded/TarkovAddons/module/eft_api.h#L1878))
  stores the local player and nothing else. **No raid transition, death, or
  local-player change resets any of it**, so a verdict measured in raid 1
  licenses suppression in every later raid of the same process, against objects
  from a scene that no longer exists.
- **This matches the report and the log's shape.** A fresh process starts with
  `optic-flap: verdict=unmeasured (a=0 b=0)` (×4 in the log) and works; after the
  first cross-sight measurement the process is **one sight change away from a
  permanent blackout**, whichever raid that arrives in. Both long sessions lose
  the pipeline after their `optic-equivalence` line and never get it back: the
  last `optic-route: accepted` is 08:28:59 / 11:47:09, and the terminal stage
  then holds for 34 min (pid 5244) and 5 min (pid 24056, after 13 min of
  `live material vectors`). The log carries no raid-boundary marker, so the
  cross-*raid* form of this rests on the code above plus the field report — the
  **within**-session form is measured.

### What this settles

- **The hierarchy stage is back.** The in-tree `optic-hier:` probe fired 10 times,
  on every distinct `lens_transform_native`, and reports
  `+0x70_readable=yes +0x78_readable=yes` every time. So the reject is **not**
  readability of the two cached fields; with those readable, the failing lines are
  the next four: a null `hierarchy`, a null `parents`/`nodes`, or `index >= 65536`
  ([…:3621-3626](file:///D:/TarkovAddonsReloaded/TarkovAddons/module/optics_lens_pipeline.h#L3621)).
  **Note when the probe went silent:** it prints only when the transform pointer
  *changes*, at most 8 times per process, and its last print in each session is
  the last accepted route. It stops because the pointer is frozen — which is the
  pin described above, not a short probe. Adding `hierarchy`/`index`/`parents`/
  `nodes` to it is still the cheapest next measurement, and it now has two
  candidate answers rather than one: the other twin's transform (Gap B), or this
  sight's own hierarchy torn down under a pinned route (Gap A). pid 5244's
  08:37:32–09:11:27 stretch is the second — the sight matched the route
  throughout — so do not assume the twin until the probe says so.
- **Blocker 3 reproduced, in two shapes.** The mask probe is capped at 12 per
  process, so "12 lines" is the cap and not the count. Shape A (pid 5244):
  `clipToQuad=0 clipToScreen=0 area=0.000000`, with the fitted ellipse at centre
  ~(1.40,−1.07) r~0.15 while the image quad spans x 0.27..0.87, y −0.27..0.41 —
  the ellipse is entirely outside the quad, so the two disagree about where the
  lens is. That is not numeric noise. Shape B (pid 24056): `clipToQuad=10..20`,
  `clipToScreen=0`, while the quad drifts out to NDC −9.9; the mask survives the
  quad clip and is emptied by the screen clip. Shape B is what an off-screen or
  badly-posed main camera produces, and whether that should reject the packet at
  all is a design question — the ESP falls back to radial while the player is
  still scoped.
- **A stage §0 never recorded: `live material vectors`** (577 windows / 17,980
  occurrences, 11:54:00–12:07:33). It is the read of `scales_addr` /
  `shifts_addr` / `shift_dir_addr` plus an all-finite check
  ([…:3593-3598](file:///D:/TarkovAddonsReloaded/TarkovAddons/module/optics_lens_pipeline.h#L3593)).
  It fires *after* a route was accepted (11:47:09) and never rebuilt, on the same
  route — so the suspect is those three cached addresses, exactly as the pin
  predicts, and not the route build.
- **The instance-ID route works on 1.3.0.0.48484.** `optic-route: accepted` ×11
  across three sessions with nonzero `mesh id` every time (pid 2360 ×2, pid 5244
  ×5, pid 24056 ×4). With the byte-identical `UnityPlayer.dll` note in the
  1.3.0.0.48484 profile manifest (`compatibility/profiles/1.3.0.0.48484/manifest.json`),
  this is a second clean observation for `0x1A237F8` — the negative control is
  still missing, so it stays *guarded, unverified*.
- **The cull path is inert in a live log, not just in source:** 56 lines of
  `optic-maskgate: mode=0 ... -> esp_ads_mask_allows=ALWAYS-TRUE`. See the
  correction to item 6 below.
- **The flap counter is measuring the twin alternation, not a lens-size flap:**
  2,804 `optic-flap` lines — 2,796 `verdict=interchangeable` (`a=4034828288
  b=4034828416` 1,909; `a=920276352 b=920276480` 887), 4 `distinct`, 4
  `a=0 b=0 unmeasured`. Both interchangeable pairs are 128 bytes apart and are
  the same pairs `optic-equivalence` named, i.e. they are **sight-object
  pointers**, not sizes. The 22 `lens image size out of family` windows are the
  size gate objecting to whichever twin just became current
  (`optic-lenssize: baseline=0.6793x1.2076 … rebaselines=1`,
  `lenssize-frame: … rejected=37 (lo:16 hi:21)`) — the same alternation seen from
  the other end. That is a lead, not a finding: the gate is doing its job.

### Landed 2026-11-01: three invalidation fixes (first measured 2026-11-01 19:25)

All three are in the tree as of this entry, and the numbers above are the
*before* state. The measurement that follows is the first with them in.

- **The verdict now carries its pair.** `optics::lens::interchangeable_pair`
  holds `{measured, same, a, b}` and `covers(route_sight, live_sight)` is true
  only when both pointers are the measured pair, in either order
  ([optics_lens_pipeline.h:3253-3266](file:///D:/TarkovAddonsReloaded/TarkovAddons/module/optics_lens_pipeline.h#L3253)).
  `acquire_packet` takes that struct instead of a `bool*`, so a third sight can
  no longer inherit a verdict (the 08:49:03 case).
- **A failed cached-pointer read invalidates the route.** `live material
  vectors` and `lens transform hierarchy` now set `route_stale` before returning
  false, so `optic_lens_ensure_frame` rebuilds from the live sight at the
  existing 1 s non-sight-change interval. Cost when the failure is genuine: one
  `build_route` (1.5–4.6 ms) per second, and it still fails and falls back.
- **A local-player change resets the state.** Inside `optic_lens_ensure_frame`,
  under `g_optic_refresh_mutex`, a different `local_player` clears `route`,
  `prev_accepted`, both equivalence fields and `g_route_valid`
  ([eft_api.h:2004-2013](file:///D:/TarkovAddonsReloaded/TarkovAddons/module/eft_api.h#L2004)).
  `optic_lens_note_local_player` still only stores the pointer — the route is
  mutex-guarded and the setter runs on the render thread.

**First measurement with the fixes in: pid 19336, 2026-11-01 18:02:42–19:25:40**
(game build 1.3.0.0.48484, DLL built 16:22; snapshot
`build/optic_log_snapshot_2026-11-01_1925.txt`, 14,287 lines — the log was
truncated at this session's begin, so that snapshot holds only this session).

- **Six raids in one process**: starts at 18:10:54, 18:31:07, 18:46:14,
  18:55:23, 19:12:54 and 19:21:53, each followed by `Local Raid Ended`. Scoping
  episodes land in raids 2, 5 and 6 — two of them *after* a second raid, which is
  the arrangement that used to degrade.
- 9 `optic-route: accepted`, 124 `optic-rejectcycle` windows, **109 of them at
  `0% fail`**.
- `ensure_failed` totals **12,213 of 806,026 attempts (1.5%)**, with
  `scoped=350,625` (43.5%) and `fell_back=455,401`.
- Every one of the **595 `optic-state` samples reads `packet=valid`**. That
  line is emitted once per second, so an intra-second reject cannot appear in
  it — the counters above are the figure to trust, not this one.
- **`optic-flap` is 9 lines, all `rebuilds=1 suppressed=0`**: verdict
  `unmeasured` on the first seven, `distinct (a=1077348992 b=1077348864)` on the
  last two. The old build's characteristic reading — a verdict followed by
  `rebuilds=0` for the rest of the session — does not occur anywhere.
- The 15 windows that do fail are all **ADS entry**: `lens image size out of
  family with baseline`, 13–22 rejects each. `optic-lenssize` says why —
  `baseline=0.8334x1.4815 … last_bad=0.2784x0.4952`, a quad at a third of its
  final size while the scope animates in. 61 rejects across the whole session,
  `rebase=0`, and every one clears by the following window. Pre-existing gate
  behaviour, not the pin.
- Section 7 was live and splitting correctly: 17,917 points scoped inside the
  glass, 348,193 drawn outside with the main camera, 5,226 left scoped (1.5%),
  0 culled.

**What that measurement does not prove.** The pair-scoped verdict (#1) was
never exercised: the pair measured `distinct` every time, so the suppression
path never ran and a third-sight inheritance never had a chance to occur. The
local-player reset (#3) is inferred from the six raid boundaries, not observed —
nothing logs it — and no raid produced a stall of the old kind.

**What this does not fix.** The underlying lens teardown still happens; these
changes only guarantee the route follows it instead of pinning to a dead one.
If `build_route` itself starts failing at a sight change, the pipeline stays on
the radial fallback by design, and the new `optic-route: rejected (<why>)` lines
are the place to look. The mask-empty shapes (item 3 below) and the violent
shake are untouched.

### Still open, in the order I would take them (2026-11-01)

1. ~~**Re-measure a raid with the invalidation fixes in.**~~ — **done,
   2026-11-01 19:25**, six raids: `rebuilds=1` on every flap, `optic-route:
   accepted` recurs after each sight change, and no stage is held for more than
   one window. The remaining failure mode is the ADS-entry size gate described
   under "Landed", which is a different mechanism.
2. **`hierarchy`/`index`/`parents`/`nodes` in the `optic-hier` probe**, printed on
   the first failure of a stretch rather than on pointer change. Cheap, and it
   now discriminates between Gap A's two candidates (own hierarchy torn down vs
   the other twin's transform) instead of confirming one — see the note under
   "What this settles".
3. **The mask-empty shapes** — A (ellipse vs quad disagreement, `clipToQuad=0`)
   and B (off-screen clip, `clipToQuad=10..20 clipToScreen=0`) look like different
   bugs; do not fix one and claim the other. Both appear only in the minutes
   between a route accept and the pin taking hold, so re-measure after item 1.
4. **The violent shake (§7)** — still unattributed, and this log adds no new
   evidence either way; the pipeline rejected too many frames to judge.
5. ~~**A capture with `optic-cull mode != 0`**~~ — **withdrawn.** Nothing on the
   tree writes `esp_ads_mask_mode` except `clear_esp_ads_mask()`'s `= 0`
   (`game_state.h:314,403`), so that capture cannot be produced without a code
   change. The cull path, the four `dual_active` guards and the knob are all
   unreachable; that is a delete-or-wire decision, not an observation.

---

## 0. 2026-10-19 — the scoped pipeline works again, after three blockers in a row

> **2026-11-01 — this section is history.** The pipeline does not hold this state
> on 1.3.0.0.48484; see the section above. Its item 1 (the hierarchy stage) is
> back, and its item 5 (a `mode != 0` cull capture) is withdrawn as unobtainable.

**Measured 2026-10-19 16:10:16 → 16:18, build `0x6AD615DD`, session pid 20584,
64 windows, one session.** One weapon/optic pair, one game build. Quote these
with that caveat, per the "do not quote a window" rule above.

### The three blockers, and what each one actually was

The pipeline sat at **scoped = 0%** in every session from 2026-10-16 to
2026-10-19 15:32: `optic-pipeline proj ok=0` in every window, ESP entirely on the
radial fallback. **It was not one bug but three, in series**, and each was only
visible after the previous one was cleared:

| # | Rejecting stage | Real cause | Status |
|---|---|---|---|
| 1 | `lens transform hierarchy` — 100% of frames | the cached `lens_transform_native` was stale; the Transform had been destroyed between route build and packet acquire. The hierarchy fields themselves read fine (`+0x70`/`+0x78 readable=yes`) | **cleared** — the read is probed, and the pipeline moved past it |
| 2 | `lens chain walk: FOV node not found in chain` — 100% of frames | `resolve_fov_nodes` resolved HandsHierarchy.Self to a node **outside** the lens's ancestor chain (`0x23C410` against a chain in the `0x23Fxxx` range), and the walk hard-rejected the packet | **cleared** — `61e030224`, FOV scale correction is now lenient; only nodes actually in the chain get the Z-scale |
| 3 | `lens mask polygon empty after clip` — up to 100% of frames | **not reproduced.** The probe shows *healthy* masks on every frame it sampled (`clipToQuad=48`, `clipToScreen=48`, area 0.907) | **open, and state-dependent** — the same binary rejected 100% of frames on 2026-10-18 and 0% on 2026-10-19 |

Blocker 3 is the one that is not closed, and it is worth saying plainly: **the
cause is unattributed.** It is not "fixed by the lenient FOV change" — the lenient
change was already in the binary that produced the 100% rejections. The probe
(`8257a00f9`) is still in the tree and still fires; it was extended to sample
every call rather than only failures, which is why it shows healthy masks.

### The state now

| | value | note |
|---|---|---|
| `rejectcycle` | **built 4,234 / failed 16** (99.6% build) | the 16 failures are "lens image size out of family with baseline" ×2 and "optic sight object changed" ×1, summed over 64 windows |
| `scoped` | **137,256 / 394,286 attempts = 34.8%** | the rest is the legitimate outside-the-lens refusal |
| `ensure_failed` | **5,064 / 394,286 = 1.3%** | nonzero — see §5 below |
| fallback **drawn** | **31 of 257,029 = 0.012%** | §4's old complaint was 0.1033% |
| `proj ok` | **444,185** | `behind_optic=263,764`, `behind_main=0` |
| `max_outside` | **0 px** in every window | nothing escapes the mask |
| `nearplane_drop` | **0** | the near-plane clip (`7e3662a68`) holds |
| `complement_lost` | **0** | the complement is never lost |
| corner agreement | **≤ 2.46e-07 ndc** | spec line 578 tolerance |
| `box_culled` | 49 over 64 windows | the per-endpoint box split (`6a6f0f7e4`) is live and culling almost nothing |
| `root` | applied 55 of 61, max **17.55 mm** | inside the 20 mm budget; 5 windows "no trusted sample within 50 ms" |

**§7's split is doing the work it was written for:** `scoped_inside=48,271`,
`main_outside=124,341`, `segs inside=73,223`, `outside_pieces=64,552`. Boxes
outside the glass are drawn through the main camera; straddling ones split.
`root-frame:` and `lenssize-frame:` both report again (61 lines each) — the
per-frame rings that the 2026-10-06 session lacked.

### What the 2026-10-19 captures do and do not settle

- **§4 (fallback drawn rate) — materially better, and the comparison is now
  meaningful** because scoped projection works at all: 31 drawn out of 257,029
  fallbacks, against 516 out of 499,730 on 2026-10-06. **This is a cross-session
  comparison on different game builds, not an A/B.** Treat it as "the drawn
  population is small", not as a ratio.
- **§5 (`NO PACKET` false alarm) — still standing.** `ensure_failed=5,064` is
  nonzero and the warning still asserts a defect it has not proven.
- **§6 (cull path inert) — still inert.** `optic-cull: mode=0 checks=0` in every
  window. Nothing can be concluded about culling from these captures.
- **§7 (violent shake) — still unattributed, and measurable again.** The
  lens-size gate is thread-local (`d3aa22fd`), so the cross-thread contamination
  is gone, and the per-frame rings report. But no capture yet attributes the
  shake. **Do not read the working pipeline as a fixed shake.**
- **The instance-table literal — still unverified.** The cheap falsifier its own
  handoff prescribes was run against the 2026-10-19 log: **zero hits** for all
  three route-failure strings, `optic-route: accepted` ×2, `mesh id=<nonzero>` ×2,
  `optic-route: rejected` ×0. That is one data point on one build, and the doc's
  own negative control (a log where optics *was* visibly broken) is still
  missing. See `.opencode/handoff-archive/handoff_optics_instance_table_rva.md`.

### Still open, in the order I would take them

1. **Blocker 3 — the mask-empty stage.** Unattributed, and it took out 100% of
   frames for three days. The probe is in the tree and **now fires on the
   failure** (`7fe0678d7`) — the previous version logged the first 12 *calls*,
   which in a healthy session are 12 healthy frames, so it could not observe
   the failure it was built for. A failing capture will now print
   `optic-mask-probe: FAIL` with the imageQuad, the ellipse and the clip sizes.
2. **The violent-shake cause** (§7).
3. ~~**The `NO PACKET` false alarm** (§5) — delete or demote to DEBUG.~~ **Done**
   (`7fe0678d7`): the warning was measured false in 27 of 27 cases, the code
   confirms every path is fail-closed, and the line is DEBUG now with the claim
   corrected. See §5.
4. **A capture with `optic-cull mode != 0`** (§6), before anyone asks about
   culling.
5. **`instance_from_id()`'s `0x1A237F8` literal** — guarded, unverified, with
   its falsifier now run once and clean.

### The 2026-10-19 fireport handoff, and the five items that touch this path

`tools/handoff_optics_fireport_cache.md` filed 7 items against the optics work
landed 2026-10-18..19. All 7 are worked (`ed6361d6d`, build-verified). Five of
them are in this path and are recorded here; ① (the fireport TTL cache, which
had **never once hit** because its store sat after the `return true;`) and ⑥
(a comment that understated the Defect A cost by 2×) are in
`skeleton_visibility.h` and the diagnostic block respectively, and their
records live in the handoff.

- **② The FOV scale correction was silently skipped.** The spec's *rejection*
  condition (`require 0.1 <= intendedScale <= 3`) was being used as an *enable*
  flag, so when `RibcageScaleCurrent` did not resolve the correction was off
  for every FOV node in the chain — the lens was composed with the game's
  temporary render-time FOV scale, which is exactly the state the spec says
  must be normalised. The counter added to make the leniency observable could
  not see it, because it counted "node found" and not "node corrected". There
  are now four on the `optic-s7:` line: `fov_self` (found), `fov_corrected`
  (found **and** corrected), `fov_skipped` (a node found whose scale was not
  corrected) and `fov_unavailable` (the intended scale was out of family at
  all, counted per acquire). **`fov_unavailable` is the number to read**: it is
  the reason the correction is off, and it cannot hide behind a node that
  happens not to be in the chain.
- **③ `parent_depth` held the node index, not the hop count.** It came out of
  the parent-index array, so it changed when the hierarchy array was
  reallocated and did *not* change when a node was re-parented — the opposite
  of what the summary's `depth_changed` verdict uses it for. The capture site
  records the walk's hop count now. The test that pinned the wrong semantics
  **by name** changed with it, and also asserts the old expression is gone.
- **④ A 64-node chain was rejected as "depth guard exhausted".** `&&`
  short-circuits: when the last node's parent is `0xFFFFFFFF` the increment
  never runs, so `guard` stays at exactly 64, which `guard >= 64` then
  rejected. The post-loop test is `guard > 64` now; the limit is unchanged.
  A lens with exactly 64 ancestors was being refused every frame.
- **⑤ The root corrector's history was shared between two threads.** The mutex
  serialises the *calls*; it does not partition the *state*. The corrector's
  "previous trusted sample" could be a sample the other thread took at a
  different camera pose, so `dt` measured a cross-thread gap — over 50 ms and
  the correction is silently skipped, which is a visible pop, the symptom this
  instrument exists to chase. The history is `thread_local` now, like the
  lens-size gate next to it.
- **⑦ `field_in_hierarchy` heap-allocated its cache key on every lookup.**
  `std::to_string(uintptr_t)` is up to 20 digits, past MSVC's 15-char SSO
  limit, so the key was one allocation and the concatenation a second — ~8 per
  packet, for four offsets that never change. The key is now
  `il2utils::detail::MetaKey`, which already existed for exactly this.

**One thing that is worth carrying forward.** ① was invisible because the
project builds at **WarningLevel 3** and C4702 (unreachable code) is **level
4**. "0 errors, 0 warnings" was consistent with that bug and was never
evidence against it. The next bug of this shape will be invisible for the same
reason.

---

## 1. Verdict (2026-10-06 session — kept verbatim)

**Functionally healthy, materially improved, with one number that got worse and one
instrument that is inert.**

| | prior | now | |
|---|---|---|---|
| `ensure_failed` | 62.4% | **5.7%** | 28,456 / 499,730 attempts |
| `fail_closed` | = `ensure_failed` | **= `ensure_failed`, exactly** | invariant holds |
| `scoped` | 28.6% | **47.6%** | 238,060 / 499,730 |
| `nonfinite` | 0 | **0** | 617,340 projections |
| `bad_packet` | 0 | **0** | |
| fallback geometry DRAWN | 0.0118% | **0.1033%** | **worse — see §4** |

One thing outside the projection path: the **violent-shake report (§7) is still open**,
and the current suspect is cross-thread contamination of the lens-size gate's rebaseline
timer. Fixed in commit `d3aa22fd` by making the gate state thread-local.

## 2. Cost

```
optic-perf, 103 windows, 5,223 route calls
  weighted mean      43 us/call     <- total_ns / total_calls
  median of windows  40 us/call
  range              32 .. 11,793 us/call   (max is the cold-start window)
  breakdown          meta 4-6 · matrix 1 · pose 2-3 · chain 4-6 · mask 20-28
```

**Do not use the unweighted mean of the per-window figures.** It gives 166 µs/call,
3.9x too high, because one window carries 11,793 µs/call and the rest sit at 32-44.
That is the same mean-versus-distribution trap as `is_unity_object_alive` earlier;
I walked into it here first and corrected it before publishing.

Range readability is essentially free now: `hit=689,923 miss=123` (**0.018%** miss),
`vq=246` visibility queries, 223 mask clears.

## 3. Why almost half of all projections are refused — and why that is correct

```
proj ok            617,340
  behind_optic     240,035  (38.9%)   outside the lens; refused, as specified
  behind_main        389    (0.06%)
nonfinite                0
bad_packet               0
```

`behind_optic` at 38.9% is the documented outside-the-lens refusal, not a failure
path. Attempts split `scoped 47.6% / fell_back 52.4%`, and **89% of the fallbacks
are `pointwise`** (233,106 of 261,670) — the legitimate per-point radial path, not a
failure. `no_packet 14,160` and `proj_failed 14,404` are 2.8% / 2.9% of attempts.

Conformance still holds: `optic-corner: agreement=1.33e-07 ndc` — the four optic-NDC
corners match `imageQuad` to 1.3e-7. No leakage: `optic-region: outside=0
max_outside=0px`. `optic-rejectcycle: 0% fail`.

## 4. OPEN: fallback geometry DRAWN went up ~9x

```
earlier   29 drawn / 245,381 attempts / 120 windows  =  0.0118%
now      516 drawn / 499,730 attempts / 103 windows  =  0.1033%
```

Absolute count is up because attempts doubled, but the **rate** is ~8.7x worse.

**I am not claiming this is a regression.** Two reasons not to:

1. It may be the same false counter as the `NO PACKET` warning below, which I proved
   false in 27 of 27 cases — the geometry it reports as drawn unclipped was in fact
   clipped. `drawn` and `NO PACKET` both come from the section-7 path.
2. The two figures may not be the same metric on the same basis. That has to be
   checked before either number means anything.

## 5. RESOLVED: the `NO PACKET` warning was a false alarm, and is now DEBUG

Five occurrences in the 2026-10-06 session:

```
23:15:51  4662/4662 calls (100%)   optic-s7
23:16:03   693/2898 calls ( 24%)
23:24:41    42/168  calls ( 25%)
23:24:43   420/1680 calls ( 25%)
23:24:43   252/1176 calls ( 21%)
```

The warning said the section-7 split did not run and the geometry "was drawn
UNCLIPPED, so it crosses the lens glass boundary uncorrected." Established 2026-10-04
17:15: **false in 27 of 27 cases** — the geometry was clipped. So this line had been
asserting a defect that does not exist, every session, and it was still ungated.

**Why it was false, read out of the code (2026-10-19).** The claim was TRUE on
2026-10-01 and stopped being true on 2026-10-04, when the fallback sites were made
fail-closed:

- `world_to_screen_optic_scoped` and `world_to_screen_optic` return the `-1`
  sentinel when there is no packet, so the ESP point/box fallbacks draw nothing.
- The **skeleton** path was the one that looked like an exception, because it does
  not go through those two functions: `to_screen` uses `world_to_screen_scoped_only`,
  which routes to `world_to_screen_optic_scoped` — the same fail-closed one — so
  `is_visible` rejects the `-1` and the link is skipped. The single-pass fallback
  that follows the declined split then never runs.
- The mask clip in that single-pass fallback (`optic_lens_segment_interval`) also
  needs a packet, so on a no-packet frame it would not have clipped either — which
  is why the 2026-10-01 measurement found unclipped geometry and the 2026-10-04
  measurement did not.

**Fixed 2026-10-19 (`7fe0678d7`):** the warning is **DEBUG** now, and its text says
what is actually true — the decline is real, the geometry was *refused*, and the old
"drawn UNCLIPPED" claim was measured false. The comment block above it carries the
2026-10-01 → 2026-10-04 → 2026-10-04 17:15 history. The decline counter still
prints, because a 10% window says the packet was not ready, which is worth knowing.

**It still fired twice in the 2026-10-19 session** (75% and 24% of s7 calls) — the
condition is real, the defect it claimed was not.

## 6. INERT: the cull path did not run at all this session

```
optic-cull:     mode=0 checks=0 rejected=0 (0%)  fitted_mask_used=0
optic-maskgate: mode=0 -> esp_ads_mask_allows=ALWAYS-TRUE (never culls)
```

In `mode=0` the mask gate short-circuits, so **`esp_ads_mask_allows` did nothing in
this capture** — the fitted polygon is the only live clip. That is why
`max_outside=0px` despite the gate being inert: the other mechanism is doing the work.

**Consequence: nothing can be concluded about culling from this capture.** If culling
is a question, the session needs `mode != 0`. I would rather say that than report a
healthy `rejected=0%` as if it were evidence.

## 7. ACTIVE INVESTIGATION: violent shake when the optic centre is off screen centre

**Status: both named candidates measured and cleared. Cause still unattributed.** Reported
2026-10-05. Nothing has been changed about behaviour except one opt-out switch.

**Numbering warning, before anything below is cited.** This section's retractions are numbered
7, 8, 9, but **retractions 1–6 do not exist in any revision of this file** — checked with
`git rev-list --all -- tools/optics_status.md`. They were referenced in prose here and in
`optics_lens_pipeline.h` as though they were on record, and they are not. That is the same
decay AGENTS.md warns about: a plausible number in prose outliving the record behind it. Cite
7/8/9 and no lower number; if you need the earlier ones, they have to be written first.

**Where this stands as of 2026-10-06 (f635d7f5):** the root corrector is exonerated — the
shake persisted with it switched off. The root *node* is now also effectively cleared as the
cause. What is left is not a matter of tuning either of them; something not yet instrumented
is moving the picture. Read the rest of this section before proposing a fix.

### The two candidates from the original report

**Root corrector** (`optic-root:`, `optic_lens_pipeline.h:3342`). Spec section 6/line 476
assumes the `HandsHierarchy.Self` node is rigidly attached to the camera, so its camera-local
position is near-constant and a filter is only needed when it jumps. It also **drops to zero**
on 9 of 102 frames (`no trusted sample within 50 ms`) — a hard discontinuity, not a smooth
handover.

**Lens-mask refit** (`optic-maskgate:`, `optic-region:`). The fitted mask is rebuilt every
frame: `fitted_pts` took **34 distinct values from 4 to 48** across 93 samples, and was
**0 on 3 frames** (no fitted mask at all). Its area breathes between **17.4% and 33.1%**
of the lens radius, median frame-to-frame change 1.20 pp, worst 11.00 pp, and hits
`cover=0.0%` on 3 frames. A polygon whose vertex count and area both move every frame is
not a stable aperture.

**Two of those numbers are wrong and one inference does not survive — see RETRACTION 10 below.**
The vertex-count swing is arithmetic, not instability. The *drop-outs* are real and are now
the strongest remaining candidate, but the mechanism is not the mask geometry: it is the
**lens-size gate that refuses the packet before the mask is ever published**, which is
section "the lens-size gate's escape hatch never fires" below. The `fitted_pts == 0` events
and that gate are the same event seen from two sides.

**Not the cause:** `optic-mat` produced exactly **one** distinct `(scales, shifts)` tuple
for the entire session — `scales=(40.00,0.94,100.00,100.00) shifts=(-0.150,0.039,0,0)`. The
affine correction never moves. Note the constant `shifts.x = -0.150`: the lens genuinely
is off-centre, which is the reported precondition.

### The A/B result: the corrector is EXONERATED

Checkbox flipped at **23:41:15**. Measured over the 114 windows in the capture:

| | corrector=on | corrector=DISABLED |
|---|---|---|
| windows | 19 | 95 |
| windows with `applied=0` | 0 | 93 |
| median of per-window frame medians | 3.86 mm | 0.065 mm |
| median of per-window maxima | 115.3 mm | 155.4 mm |

The shake was visible and unchanged throughout the 95 disabled windows, 93 of which applied
nothing at all. **A filter that is switched off and writes nothing cannot be what you saw.**
That conclusion rests on the visible artefact, not on any statistic above it.

Reproduce: `python tools\measure_move_vs_dt.py` (exits 2 if the log format has moved out
from under it).

### RETRACTION 7: my "frame-to-frame" figures were 600 ms apart

`optic-root:` is printed on `kOpticDumpMs = 600`, and consecutive lines measured a median
**611 ms** apart. So "frame-to-frame |delta| mean 4.25 mm, median 2.93, max 19.39" is the
drift over **600 ms windows**, not per frame. **The per-frame series has never been
observed** from that line, and the diagnostic is structurally incapable of showing it.

### RETRACTION 8: "local move med=0.19 mm — near-constant, premise holds"

The median did say that, and it was right about the median. It was wrong to read it as
settling the question, because the same capture held a frame at **56,557 mm**. I then
reported that as proof the premise was "catastrophically violated, not merely strained".

**It was a 45-second gap.** `move` is a delta between consecutive samples; `dt` is the
interval between those same samples; I quoted the first without the second.

```
2026-10-05 23:42:54.024  move_max=56556.8 mm  dt_max=45360 ms
```

The optic path only runs while the scope is up, so that is the last sample before
un-scoping and the first one after scoping again 45 seconds later. Not corruption, not a
violated premise.

Stated carefully, because the coefficient flatters it: Pearson r between window `move_max`
and window `dt_max` is **0.955**, but Spearman is **0.275** — one point out of 114 windows
owns nearly all the linear figure. So do not cite the correlation. The defensible claim is
categorical: **all eight** of the largest `move_max` readings came from windows containing a
gap of at least 312 ms (56,557 mm at 45,360 ms; 1,087.6 mm at 718 ms; 333.2 mm at 360 ms;
313.9 mm at 312 ms; 289.6 mm at 422 ms).

Restricted to the **94 windows with no gap over 250 ms**, which are the only ones where
`move` means anything per-frame:

| | value |
|---|---|
| largest `move` in any valid window | 245.6 mm |
| p50 of per-window maxima | 68.8 mm |
| p90 of per-window maxima | 204.1 mm |
| median of per-window frame medians | 0.33 mm |

So: per-frame the node moves 0.33 mm typically and never more than 245.6 mm. **The premise
is strained — 245 mm in a 16 ms frame is a lot for a rigidly attached node, and that part
remains unexplained — but it is not violated, and I claimed it was.** A 0.33 mm median does
not shake a screen, so the root node is not the cause of the shake either.

### RETRACTION 9: `dt` is NOT a steady 16 ms

I previously recorded `dt` as a constant 16 ms and used that to rule out irregular sampling.
**The median is 16 ms in every one of the 114 windows. The maximum is not.** 35% of windows
contain a gap over 100 ms, 18% over 250 ms, 5% over a second, and two windows contain gaps of
13.6 s and 45.4 s. Same error as retractions 7 and 8: the median standing in for the
distribution.

### What is now instrumented

**A per-frame ring** (`root_frame_sample`, `kRootRing = 96`) records, every frame on every
exit path: the camera-local root position in mm, the correction actually written, the sample
interval `dt`, whether anything was applied, plus `node_ptr` / `parent_depth` (identity of
the node the position came from) and `raw_len` / `finite`. `root_frame_summary()` collapses
it at the existing 600 ms cadence into one `root-frame:` line, appending a **gated** report
on the single worst frame of the window:

```
root-frame: 96 frames, applied=0 | local move mm med=0.26 max=56556.84 (>1mm:24 >5mm:6 of
  95, sign-reversals:2) | corr mm med=-1.00 max=0.00 | dt ms med=16 max=45360 |
  applied->dropped:0 | corrector=DISABLED
  | worst: move=56556.0mm local=(...) |pos|=...mm dt=45360ms node=.../2 prev=.../2
           node_changed=0 depth_changed=0 finite=1
```

`dt` is in the report because of retraction 8: `move` alone cannot tell a step from a hole in
the sampling, and that is the exact ambiguity that cost this investigation a day. The section
is gated so a permanently-present field does not train the reader to skip it.
`kSuspiciousMoveMm = 1000` mm fires on 0 of the 94 valid windows and 3 of 114 overall — see
the comment at that constant, which records that its original justification ("weapon sway
peaked at 216 mm/frame") was false: 6 of the 19 `corrector=on` windows exceeded 216 mm.

A ring rather than per-frame lines because ~60 lines/s is the mistake `tracy_bridge.h`
documents; four stores per frame, one summary line per 600 ms.

**An opt-out switch: `TA_OPTIC_ROOT_CORRECTOR_OFF=1`**, now also an `esp_optic_sec` checkbox
(`game_state::optic_root_corrector_off`, inverted per frame in `EspModule.cpp`; the env var
still wins if set). Needed to attribute a *visible* artefact between candidates.

### What each column decides

| observation | conclusion |
|---|---|
| `move` smooth and oscillating, `corr` tracking it | the game's weapon sway, faithfully passed through. Compensating it is intended — **smooth it, don't remove it** |
| `move` jagged, `sign-reversals` high | noise in how we *sample* it — ours |
| `dt max` far above `dt med` | **this is the null case, not a rare event.** `move` on such a frame is a delta across the gap and means nothing. Measured, not assumed |
| `node_changed=1` | the node was re-resolved, destroyed or recreated — the stale-read candidate, and a different bug from a bad read of the same node |
| `node_changed=0` and `dt` large | not a read fault at all: a hole in the sampling |
| `applied->dropped` > 0 on visible pops | the snap-to-zero discontinuity is a cause |

Genuine sway at 60 Hz reverses every half cycle (~30 frames), so `sign-reversals` is the
cheap discriminator: a flip every few frames is noise, not sway. Measured `sign-reversals`
was 0–22 per window, so both populations are present and this column does not separate them.

### FIXED: cross-thread contamination of the rebaseline timer (d3aa22fd)

**As of the 2026-10-05 capture this looked like starvation.** The gate reported 56
rejections and 0 re-baselines, in bursts of +14 in 603 ms, +14 in 604 ms, +9 in 603 ms.
The accept path sets `reject_since = 0`, so the 500 ms timer measures *continuous*
rejection, and a measurement that oscillates across the band edge resets it before it can
expire. `rebase=0` after 56 rejects was proof that accepts were interleaved.

**The 2026-10-06 capture shows the same gate doing the opposite.** Thread 17796 (main)
measures 0.3863x0.6862 and rejects 53 frames with rebase=0. Thread 11220 (render) measures
0.8521x1.5149 and rejects 55 frames with rebase=1. The two measurements differ by 2.2x.
They are different threads on different game frames, and the rebaseline adopted whichever
thread held the mutex when the timer expired.

**Root cause:** `g_lens_size` is global state, but two threads evaluate it on different
frames. The mutex serialises the call; the state mixes the timelines. When the timer
expires the winner writes its own measurement as the new baseline, which is exactly the
frame the other thread was rejecting.

**Fix:** `g_lens_size`, the ring buffer, and all run-length counters are now `thread_local`.
Each thread maintains its own baseline and timer. The mutex still serialises the refresh
work, but the state no longer crosses timelines. A scope swap affects both threads, so both
will rebaseline independently within 500 ms.

**What this means for the previous capture's diagnosis.** The 56-reject/0-rebaseline
finding was real, but its cause was cross-thread contamination, not necessarily timer
starvation from interleaved accepts. The two mechanisms look identical from the outside
(same rebase=0 outcome) and only the per-frame ring can separate them. The current code
records that ring; whether starvation ever actually occurred is now a question for a
single-thread capture.

### RETRACTION 10: `fitted_pts` 4→48 is structural, not a defect

I listed the fitted-mask vertex swing as evidence of an unstable aperture. It is arithmetic.
The subject polygon is a **fixed 48-gon** (`:3935`), `clip_polygon` is Sutherland-Hodgman where
each boundary edge adds **at most one** vertex (`util/linalg.h:151-169`), and the boundaries
are the image quad (4 edges) then the screen (4 edges). So `mask.size() ∈ [0, 48+4+4] = [0, 56]`.
All 84 readings are inside it and **48 is an ordinary value, not a suspicious maximum**. What
varies is how much of the ellipse survives both clips, which is expected to change as the
optic moves.

Also worth knowing before anyone counts those lines: `optic-maskgate:` prints **only when
`fitted_pts` changed** (`eft_api.h:2155`), so its 84 lines are **change-events, not samples**.
The distribution it reports is the distribution *at changes*. Absence of lines is not evidence
of stability.

### Still not instrumented — the next thing to add

Nothing in the mask *geometry* is left uninstrumented; the vertex count is settled above. The
lens-size gate cross-thread contamination is fixed (commit `d3aa22fd`). What is still missing
is the **input side of the lens-size gate**: how many candidate points the bbox offers before
the band test runs, and the shape of the quad that produces the near-edge ratios.
`near-edge(+-1%)` in `lenssize-frame:` is the first cut at that — it will say whether the
measurement hugs its own threshold, which is the signature of a value oscillating rather than
a value that is simply too small.

Also unexplained: the 245.6 mm per-frame maximum in an otherwise 0.33 mm-median series, and
whether the `applied->dropped` discontinuities land on the visible pops.


## 8. The 21:24:50 crash was in this path

`unity::camera_fov`, called through a null method pointer — `0xC0000005`,
**operation 8 EXECUTE, faulting address 0x0**, thread 26620, unwinding
`draw_imgui → menu::draw → EspModule::draw_overlay → setup_esp_optic_frame →
resolve_esp_camera → optic_lens_ensure_frame → unity::camera_fov`.

Fixed upstream in `6c8435ff`. `6AC2B1F3` additionally carries **nine more** of the
same shape in `eft_api.h`, five of them in `get_scope_zoom` — the optic scope-zoom
path, same file, same feature, same thread. See `.opencode/handoff-archive/handoff_call_through_null_crash.md`.

**Those guards are shipped but unexercised.** This session had zero `get_method FAILED`
lines, so no resolve missed and no null was ever tested. The crash is fixed in the
sense that the code can no longer call through a null; it is *not* verified in anger.

## 9. Open items, in the order I would take them

0. **The violent-shake investigation (§7)** is active, and the lead has moved twice. The root
   corrector is exonerated (A/B: 95 windows disabled, `applied=0` in 93, shake unchanged) and
   the root node is effectively cleared (0.33 mm median per frame). **The lens-size gate
   cross-thread contamination is fixed** (commit `d3aa22fd`): the rebaseline timer was shared
   across two threads evaluating different frames, so it could adopt the wrong thread's
   measurement. Made thread-local; each thread now maintains its own baseline. **Until a
   capture with the fix in place proves otherwise, assume the shake cause is still unknown.**
   `lenssize-frame:` now reports the per-frame decisions, so the next capture answers whether
   the remaining rejections alternate (39% duty) or arrive in solid runs.

A capture makes this decisive. Look for, on each `lenssize-frame:` line:

| reading | conclusion |
|---|---|
| `reject max=1` with `rejected` about half of `evals` | **alternating.** The measurement is oscillating across its own threshold, the timer is starved, and the fix belongs in the gate's escape condition |
| `reject max` equal to most of `evals` | **solid runs.** Then `kRebaselineMs` *should* have expired and `rebase` should be nonzero — so if it still reads 0 with solid runs, the bug is in the timer, not in interleaving |
| `near-edge(+-1%)` close to `evals` | the measurement is hugging the threshold, which is the signature of an oscillation rather than a value that is merely too small |

The second row is the one that would overturn the starvation diagnosis, and it is why this is
instrumented rather than fixed.
1. ~~**`NO PACKET` false alarm** (§5) — delete or demote to DEBUG. Cheapest, and it stops
   costing every future reader time.~~ **Done 2026-10-19** (`7fe0678d7`): the claim was
   measured false in 27 of 27 cases, the code confirms every path is fail-closed, and the
   line is DEBUG now with the claim corrected. See §5.
2. **`drawn` rate** (§4) — establish whether `drawn` and `NO PACKET` share a false-counter
   bug. Same investigation, same files.
3. ~~**Mask fit input counters** (§7) — `fitted_pts` swings 4→48 with nothing explaining it.~~
   **Done and the premise withdrawn:** the swing is structural, not a defect (RETRACTION 10),
   and the mask drop-outs that do matter trace to the lens-size gate, not the fit. Superseded
   by item 0.
4. **Exercise the guards** (§8) — the call-through-null fixes need one session where a
   resolve actually misses before they are worth anything beyond code review.
5. **A capture with `optic-cull mode != 0`** (§6) before anyone asks about culling.
6. **`is_unity_object_alive` per-caller attribution** — committed in `a4239619`, needs a
   capture with the new rows. Unrelated to projection but it is the next-largest owned
   cost: 40.1 s with a 110 ns median, i.e. a tail, and the tail is unattributed.s_unity_object_alive` per-caller attribution** — committed in `a4239619`, needs a
   capture with the new rows. Unrelated to projection but it is the next-largest owned
   cost: 40.1 s with a 110 ns median, i.e. a tail, and the tail is unattributed.on but it is the next-largest owned
   cost: 40.1 s with a 110 ns median, i.e. a tail, and the tail is unattributed.