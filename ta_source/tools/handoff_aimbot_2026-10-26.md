# Hand-off: Aimbot feature status (2026-10-26)

## Scope
Aimbot module (`TarkovAddons/module/impl/AimbotModule.cpp/.h`) plus the
ballistics solver (`TarkovAddons/module/ballistics.h`, `ballistics_game.h`)
and the shot hook in `AimbotModule.h`. Everything below is about the
aimbot's targeting/trajectory path, not the grenade knobs (separate workstream).

## Current state (latest commit `9135d57d8`)
Build: `Prod|x64` (CMake/Ninja) succeeds, 0 errors, 0 warnings. DLL deployed
to `C:\Battlestate Games\BsgLauncher\TarkovAddons.dll` (timestamp 2026-10-25
20:26). Native harness green. pytest 1032 passed / 6 skipped / 4 failed (the
4 are pre-existing: `hwid_check` slot, aim-state stamp, and two
`test_test_scope` artifacts — none introduced by this work).

## What the aimbot does now
- Picks the nearest surviving target from `target_registry_` (by 3D distance).
- Resolves the aim bone position (head / selected bone) via
  `aimbot_bones::resolve_aim_bone`.
- Runs the G1 drag-table ballistic solve (`ballistics::solve`) from the
  cached frame fireport to the target; the solve gives flight time and the
  point on the bullet's path at the target's horizontal range.
- Applies lead as `target_velocity (rig, raw) * tof`, **horizontal only**
  (`{vx*tof, 0, vz*tof}`) to avoid vertical overshoot on animations.
- Wall check (penetration) traces from a fresh muzzle (max age 0, gated on a
  healthy rig).
- The shot hook re-solves at shot time from the game's own
  `fireport_position` (no cache, no hitch) and publishes a per-shot log line
  (`origin/target/dir/range/v/tof/resolved`).
- Magic-bullet mode teleports the bullet to the target; no drop compensation.

## Trajectory of fixes this session
| Commit | Change | Outcome |
|---|---|---|
| `c3f3c7770` | First attempt: EMA-smooth the bone position per target (spin/slope sweep) | Reduced sweep but added lag; reported "made it worse" |
| `1a08f90a8` | Rig + smoothed head offset (rig fresh, offset smoothed) | Overshoot on small vertical steps (pallets): rig moves, offset lags |
| `d44412607` | Revert smoothing entirely; aim at raw bone pos, drop via travel time | Pallet overshoot gone; spin sweep returns (accepted) |
| `9135d57d8` | Lead horizontal-only (no vertical component) | Fixed "jumped upward in place" on lean |

## Open / unresolved
1. **Spin sweep still present.** With smoothing removed, a spinning NPC's head
   still traces a circle and the marker/shot jitter with it. The user accepted
   this trade-off over the overshoot, but a better stabilization (one that does
   not lag or overshoot) is still wanted. Candidate: aim at rig + a *fixed*
   head height (no smoothing, no lag, no sweep) — loses crouch/prone accuracy
   but eliminates the sweep. Not yet tried.
2. **Slope running.** Same root cause as spin (bone height bobs with terrain).
   Horizontal-only lead helps but does not stabilise the height input to the
   solver. Consider a fixed height offset or a much slower height-only filter.
3. **Lead vertical component dropped entirely.** Vertical prediction for
   jumping/falling targets is now ignored. If a target is genuinely moving
   vertically (jump), the shot will be short/long. Acceptable for now; revisit
   if reported.
4. **No automated test for the aim point.** The pytest suite covers
   `test_aimbot_shot_origin.py` (shot origin) but not the aim-point stability.
   A negative-control test was drafted then dropped because the scope map
   (`tools/tests/scope.json`) was not re-derived. Re-add if desired, and run
   `python tools/test_scope.py derive` first.

## Key files
- `TarkovAddons/module/impl/AimbotModule.cpp` — pick phase, lead, wall check.
- `TarkovAddons/module/impl/AimbotModule.h` — shot hook re-solve, aim_state.
- `TarkovAddons/module/ballistics.h` — solver (Newton+secant, time-resolved
  crossing, quadratic height).
- `TarkovAddons/module/ballistics_game.h` — G1 table + gravity from game.
- `TarkovAddons/module/skeleton_visibility.h` — `try_get_fireport_position`
  (max-age param), `try_get_visibility_origin`.

## Diagnostic hooks
- Per-frame log line: `aimbot: picked target pos=... muzzle=... dy=... range=...
  hrange=... depress=... bone=... barrel=... aim=... ballistic=...`
- Per-shot log line (throttled): `shot: origin=... target=... dir=...
  range=... v=... tof=... resolved=...`
- Both are gated on `logger::debug_enabled()`.

## How to verify a change here
1. Edit → commit → build (`python tools/deploy.py build`).
2. Close game → `python tools/deploy.py install --yes` → relaunch via
   `BsgLauncher.exe`.
3. Read `C:\Battlestate Games\BsgLauncher\tarkovaddons_log.txt` (group by
   `pid=` first; the file is flushed per line, console copy dies with process).
4. Native harness: `tools\harness\run_windows.bat` (exit 0).
5. pytest: `python -m pytest tools\tests` (baseline 1032 passed / 4 failed).

## Notes for the next session
- Do not re-introduce position smoothing without a plan for the pallet
  overshoot (rig moves immediately, smoothed offset lags).
- The lead is intentionally horizontal-only; do not "fix" it back to 3-D
  without evidence that vertical prediction helps more than it hurts.
- `smoothed_target_pos_` member was removed; do not reference it.
- Shared tree: other workstreams own quest/ESP/sidequest files. Commit
  narrowly (never `git add -A`).

---

# MERGED: ballistics solver handoff (was handoff_ballistics_solver.md)

# Handoff: the ballistics solver cannot aim downward, and its drag lookup is not the game's

> **STATUS: OPEN, nothing attempted.** Filed 2026-10-19 by a consistency-check
> session that audited the aimbot work landed on 2026-10-17..19
> (`cf6ea4c77`, `e1eaa370c`, `6200784d5`, `9b854824a`, `01d501665`).
>
> **Three defects, all in `TarkovAddons/module/ballistics.h` plus one harness
> file.** The first two change where shots land. The third is a test that
> passes at the range it happens to test and fails at three others.
>
> **Everything below is measured, not argued.** Two things were measured
> against the game binary (`GameAssembly.dll`, build `125048146`) and six
> against numeric probes. The probes are in `build/ballistics_probe/` (the
> tree is gitignored there); the two scripts that matter are
> `g1_emit.py` (extracts the real G1 table out of the binary) and
> `g1_measure.py` (compares the two lookups). **They are not in `tools/` yet
> — promoting them is part of the work, not a prerequisite for it.**
>
> **No file in this area was modified by the filing session.** The tree was
> clean when this was written.

## The thing being handed over

Three separate things, in one file, because they are one file's worth of
work. Take them in the order given: ① is the one that costs shots.

### ① The solver cannot aim downward (`ballistics.h:320-321`)

    float theta = vacuum_elevation(range_m, dy, speed, gravity);
    if (theta < 0.f) return out;   // out of range

`dy` is `target.y - muzzle.y`. For a target **below** the muzzle the
low-arc solution's tangent goes negative, so this returns
`valid = false` and the aimbot falls back to the flat aim point
(`AimbotModule.h:411-412` → `target_store`). The bullet then takes the
**full** drop — exactly the miss this whole change exists to fix.

The comment says "out of range". **It is not out of range.** The threshold
is where the low-arc root crosses zero, and it is small:

| range | target must be below the muzzle by more than |
|---|---|
| 50 m | 1.6 cm |
| 100 m | 6.3 cm |
| 200 m | 25.3 cm |
| 300 m | 57.0 cm |
| 400 m | 1.01 m |

(derived: `g·R²/(2u²)`, and confirmed by probe4's measured table.)

**A solution exists in every one of those cases.** probe4 re-runs the
shipped correction loop with only the bail removed and allowing a negative
launch angle. Residuals:

| R | dy | shipped | with the bail removed | residual |
|---|---|---|---|---|
| 50 | -0.024 m | INVALID | valid | +0.00087 m |
| 50 | -0.063 m | INVALID | valid | +0.00231 m |
| 100 | -0.253 m | INVALID | valid | -0.00000 m |
| 300 | -0.855 m | INVALID | valid | -0.00001 m |
| 400 | -4.054 m | INVALID | valid | +0.00004 m |

So the fix is to **allow a downward launch angle** rather than to treat it
as unreachable. Two things must change together, or the correction loop
cannot reach a downward solution:

- `ballistics.h:321` — the bail. `ballistics.h:339` (`if (theta < 0.f)
  theta = 0.f;`) also forbids the correction from ever aiming down, and
  would undo the fix.
- `ballistics.h:339`'s clamp exists for a reason worth keeping in mind:
  it was presumably guarding the *no-drag* case. The correction loop
  converges, so a clamp at the low end is a safety net, not the fix.

**Reachability: high, and it is not an exotic geometry.** The aimbot
solves from `fireport_pos` (the muzzle) to a **bone** position
(`aim_bone`, defaulting to head). A prone target, a crouching target, and
any target downhill are all below the muzzle. `AimbotModule.cpp:900`
subtracts a further 3 cm from the head bone. **The cheapest way to
confirm the rate is to log `target.y - fireport_pos.y` for the picked
candidate for one raid** — one line, and it converts "medium-high" into a
number.

### ② The drag lookup is a step; the game's is a lerp (`ballistics.h:144-151`)

    float coefficient(const float velocity) const {
        if (empty()) return 0.f;
        const float mach = velocity / kSpeedOfSound;
        int index = static_cast<int>(mach / kMachStep);
        if (index < 0) index = 0;
        if (static_cast<size_t>(index) >= count_) index = static_cast<int>(count_) - 1;
        return rows_[index].cd;
    }

The comment at `:138` says "The game's lookup, exactly". **It is not.**

The game's own rule, read out of
`TarkovAddons/ISIL-references/125048146/IsilDump/Assembly-CSharp/EFT/Ballistics/Shot.txt`,
method `CalculateG1DragCoefficient` (ISIL lines 31-33 and 161-253):

    i = floor((v/343)/0.05)                    ; ISIL 31,32,33 + cvttss2si
    if (i <= 0)        -> G1.Last().ballist     ; ISIL 47
    if (i-1 >= Count)  -> G1.Last().ballist     ; ISIL 131
    if (i   >= Count)  -> G1.Last().ballist     ; ISIL 173
    mach_lo = G1[i].mach   * 343               ; ISIL 161
    mach_hi = G1[i+1].mach * 343               ; ISIL 245
    t  = (v - mach_lo) / (mach_hi - mach_lo)   ; ISIL 246, 248, 251
    Cd = G1[i].ballist + (G1[i+1].ballist - G1[i].ballist) * t   ; ISIL 250, 252, 253

**It interpolates between rows `i` and `i+1`.** The addon steps to row `i`
and stops. `TrajectoryCalculator.NextForPlayer` calls exactly this method
(`TrajectoryCalculator.txt` ISIL 919), and `Next()` dispatches player shots
to `NextForPlayer` (ISIL 655) — so this is the player's bullet path.

**The size of the error, measured against the real table.** The G1 table
has **79 rows** (79 `List.Add` calls in `Shot..cctor`), mach 0.0 → 5.0.
It was extracted from the binary by `build/ballistics_probe/g1_emit.py`
(not retyped — an earlier hand-typed version was wrong at row 0.40, which
is the whole point of the rule this repo keeps restating).

The table has a **steep transonic rise**: Cd 0.210 at mach 0.40, 0.244 at
mach 0.77, **0.445 at mach 0.98, 0.662 at mach 1.40**. That is exactly
where a step function is worst, and it is exactly where a bullet spends
its flight.

End-to-end effect (probe6: the aimbot SOLVES with the addon's rule, the
game FLIES with its own — so the bullet lands where the solver did not
predict). 5.56 at 880 m/s:

| range | miss |
|---|---|
| 100 m | +0.1 cm |
| 200 m | +1.5 cm |
| 300 m | +0.9 cm |
| **400 m** | **-14.6 cm** |
| **500 m** | **-54.7 cm** |

and 7.62 (BC 0.18, 840 m/s): +1.3 cm at 200 m, +1.8 cm at 300 m,
**-9.3 cm at 400 m**.

**-54.7 cm at 500 m is a body-height miss.** And the flight time drifts
with it (probe6: +0.089 s at 500 m), which is what the aimbot's lead
uses.

**Also divergent, in the same function, both smaller:** the game returns
`Last()` for `i <= 0` (reachable when a bullet decays below 17.15 m/s)
where the addon returns row 0; and at `i == Count-1` the game reads
`arr[Count]` (a zeroed slot) where the addon returns the last row.

**Do not "fix" this by interpolating the addon's own table at the wrong
indices.** The game interpolates row `i` → row `i+1` using the **row's
own mach values**, and the addon's table carries them (`drag_row::mach`).
The fix is to use that field, which the code currently reads and never
uses.

### ③ The harness's tolerance only holds at the range it tests

`tools/harness/test_ballistics.cpp:106`:

    check(std::fabs(got_angle - want_angle) < 1e-5,
          "no-drag launch angle matches the closed form", got_angle, want_angle, 1e-5);

The solver's stopping rule is an **absolute height tolerance** — 5 mm at
`ballistics.h:336` — so the angle error it leaves behind scales as
`5mm / R`. The test asserts `1e-5 rad` **at 250 m, with `dy = 0` only**.

Swept (probe4, no-drag, dy = 0):

| R | angle error | vs the harness's 1e-5 |
|---|---|---|
| 30 m | 2.235e-05 | **FAILS** |
| 50 m | 6.557e-05 | **FAILS** |
| 100 m | 3.711e-06 | passes |
| 150 m | 1.567e-05 | **FAILS** |
| 200 m | 7.421e-06 | passes |
| 250 m | 3.468e-06 | passes (the tested case) |
| 300 m | 1.011e-05 | **FAILS** |
| 400 m | 1.099e-06 | passes |

**Negative control, run:** changing only the range 250 → 50 in the
harness's own file makes it go **red** (exit 1,
`got 0.000382263, want 0.000316697`). The test is real; it is pointed at
one range. Reproduce with `build/ballistics_probe/test_ballistics_R50.cpp`.

**The fix is not to loosen the tolerance.** A tolerance that is
range-dependent is not a tolerance. Either make the solver's stopping
rule angular (or relative), or make the harness assert a
range-dependent bound — and the second is only honest if the bound is
derived from the solver's own rule, not fitted to pass.

**Note the shape of ②'s harness case as well:**
`test_ballistics.cpp:133-147` ("the lookup is the game's own rule")
asserts the **addon's** step rule and calls it the game's. It will need
rewriting, not just widening.

## What is measured about it today

| Fact | Value | Source |
|---|---|---|
| G1 table size | 79 rows, mach 0.0 → 5.0 step 0.05 | extracted from `GameAssembly.dll` `Shot..cctor` |
| Cd range in the table | 0.2020 … 0.6625 | same |
| The game interpolates | ISIL 161, 245, 246, 248, 250-253 | `Shot.txt` `CalculateG1DragCoefficient` |
| The game uses `Last()` for `i<=0` | ISIL 47 | same |
| Worst relative Cd error, addon vs game | **43.5%** (at v=400 m/s) | `g1_measure.py`, real table |
| End-to-end shot error at 400 m | **-14.6 cm** | probe6 |
| End-to-end shot error at 500 m | **-54.7 cm** | probe6 |
| Threshold for ①, at 50 m | 1.6 cm below the muzzle | probe4, algebra + measurement |
| Threshold for ①, at 300 m | 57.0 cm below the muzzle | same |
| Residuals with ①'s bail removed | ≤ 0.0023 m | probe4 |
| The harness's 1e-5 holds at | 100, 200, 250, 400 m — **fails at 30, 50, 150, 300 m** | probe4 |
| Negative control (range 250→50) | exit 1, one check fails | run, this session |
| `NextForPlayer` calls the game's lookup | ISIL 919 | `TrajectoryCalculator.txt` |
| `Next()` dispatches player shots to `NextForPlayer` | ISIL 655 | same |

## The cheap falsifier — no build, no raid

**For ①:** add a harness case that solves a target **below** the muzzle
and asserts the solver returns a valid direction. It fails today. That is
the whole test.

**For ②:** the two lookups can be compared without the game at all, if
the table is known. The table is in the binary; `g1_emit.py` extracts it.
A harness case that asserts "the addon's lookup equals the game's lookup
on this table" fails today at every velocity above ~50 m/s.

**For ③:** the negative control above *is* the falsifier — change the
range and the shipped test goes red. That has been run.

## Two related things in the same area, cheaper

- **Two managed getters per frame that nothing reads.**
  `eft_api.h:8920-8933` reads `get_BulletMassGram` and
  `get_BulletDiameterMilimeters` on **every** ammo source (chamber,
  magazine, template — up to 3× per frame) into
  `weapon_ammo_state::bullet_mass_kg` / `bullet_diameter_m`.
  `ballistics::bullet::mass_kg` / `diameter_m` are then **read nowhere**:
  the game's drag law cancels mass and diameter against each other
  (`ballistics.h:46-50` says so, correctly). Live on the aimbot's hottest
  path, producing nothing. The header's justification ("the game needs
  them to build the same law") is about the *game's* copy, not ours.

- **Dead code from the same commits:** `ballistics_game::read_bullet()`
  (`ballistics_game.h:110-130`, never called), `kAirDensity`
  (`ballistics.h:102`, never used), `drag_table::rows()` / `count()`
  (never used).

## And one thing that is a state-machine candidate, not a bug

**The aim state is six loose globals carrying one contract.**
`target_store`, `target_valid`, `shot_aim_point`, `shot_aim_valid`,
`local_player_store`, `fireport_pos` together mean: *"if
`shot_aim_valid`, then `shot_aim_point` is the ballistic point for the
current `target_store`, in the current frame."* It is maintained in
**five** separate places (`AimbotModule.cpp:263-269`, `:605`, `:1139`,
`:1209-1210`, `:145-155`), and the `aim_type == 0` branch (`:1292-1299`)
clears `target_store` and `target_valid` but **not** `shot_aim_valid` —
it survives only because the hook's `if (target_valid)` gate happens to
cover it. That is an implicit second invariant.

The loot teleport's `loot_batch_phase` works because one enum owns the
whole batch. The same shape here would be **one per-frame struct with a
frame stamp**: the contract becomes a value rather than a convention, and
"this aim point belongs to this frame" becomes checkable. The hook runs
on a different tick from the solver (`AimbotModule.h:388`: "computed in
gameworld_update (a different tick)"), so a stamp is what makes staleness
visible rather than assumed.

Related, and worth folding in: the lead/drop fixed point is spelled out
by hand (`AimbotModule.cpp:1179-1201`) as "solve with the flat lead,
**undo** the flat lead, re-solve". The undo uses the wrong reference
time — `bone_pos` has already been lead-corrected, so `flat_tof` is the
flight time to the *led* position — and the second solve's return value
is **discarded** while `shot_point_valid` is set to `true` anyway. If
that second solve fails, the hook aims at the ballistic point of a target
the mouse is no longer on. An explicit `lead_and_solve()` that iterates
to a fixed point with a stated convergence criterion removes the undo
hack and the lying valid flag together.

## Do not

- **Do not fix ① by clamping `theta` to zero** and calling it "out of
  range". That is what the code does today and it is why a solvable
  target is reported unsolvable. The fix is to let the launch angle go
  negative.
- **Do not fix ② by interpolating the addon's table with the wrong
  indices.** The game interpolates row `i` → row `i+1` using each row's
  own `mach`. The `mach` field is already read from the binary and
  already carried in `drag_row` — use it.
- **Do not loosen the harness's 1e-5 to make ③ pass.** The tolerance is
  range-dependent because the solver's stopping rule is; fix one or the
  other deliberately, and derive the bound.
- **Do not re-derive the G1 table by hand.** It was hand-typed once in
  this session and was wrong at row 0.40 (0.2102 typed, **0.2104**
  actual). Use `g1_emit.py`; it reads the binary.
- **Do not treat the `fps`-style "the harness passes" as the oracle.**
  The harness's own lookup case asserts the *wrong* rule and calls it
  the game's.

## Verification this will need

- A harness case for each of ①, ②, ③ — all three currently fail, so all
  three are negative controls by construction.
- `tools/harness/run.sh` and `run_windows.bat` need the new cases
  registered, and `tools/tests/test_doc_counts.py` then fails until the
  native/portable counts are re-derived into the five documents that quote
  them (`docs/WORKFLOW.md`, `tools/harness/README.md`, `tools/verify/README.md`,
  `docs/AGENTS_TODO.md`, `AGENTS.md`). **This is a five-document prose edit with
  a PowerShell encoding trap in it** — budget for it, or the new cases
  cannot land.
- A `Prod|x64` build and link, exit 0, 0 errors, 0 warnings.
- **A raid**, for the one thing no harness can settle: whether ①'s
  threshold is hit often enough to matter in play. One log line
  (`target.y - fireport_pos.y` for the picked candidate) answers it.

## 2026-11-03 — the raid question is answered; pinned entry closed

Shipped log `tarkovaddons_log.txt`, 14,221 lines, four sessions 2026-11-02
21:25 → 2026-11-03 00:00, build stamp `0x6AE8D57C`, from `aimbot: picked
target` lines (`dy` = `target.y - fireport_pos.y`, cm):

| measure | value |
|---|---|
| picked-target lines | **817** |
| `ballistic=on` | **817** (0 off — the flat-aim/full-drop fallback never fired) |
| dy min / p50 / max | −1128 cm / −2 cm / +875 cm |
| ≥1 m below muzzle (dy ≤ −100) | **129 (16%)** |
| ≥5 m below (dy ≤ −500) | **8** |
| depression ≥5° | **46** |
| depression ≥10° | **38** |
| worst case | dy −1128 cm at 103.9 m range (depression 6.24°) |

Verdict: the downward path matters — roughly one pick in six sits at least a
metre below the muzzle — and the trajectory solve covered every occurrence in
this data. The play-data half of ① is therefore answered; ② and ③ remain the
harness-covered solver issues this file already records.

## One-line summary for the aimbot owner

Three things in `ballistics.h`: the solver refuses to aim **downward** so
every target below the muzzle takes the full drop (a solution exists —
probe4 gets 2 mm); the drag lookup **steps** where the game **lerps**, and
the real 79-row table extracted from the binary puts the error at
**-14.6 cm at 400 m and -54.7 cm at 500 m**; and the harness's 1e-5 rad
tolerance only holds at the 250 m it happens to test (negative control
run: 250 → 50 goes red).
