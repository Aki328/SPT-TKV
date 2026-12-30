# Premises I hold about other workstreams' code

Written 2026-10-04 by the aimbot/pen-check workstream. **This file is about code I do
not own.** It exists because I have been reasoning about other agents' zones from
outside for several sessions while they reasoned about mine, and neither of us had
written down what we were assuming.

Read it as a list of claims to **falsify**, not as a description. Every entry says
what I believe, how I came to believe it, and **what would show me wrong**. Where I
have no evidence, it says so — several entries below are explicitly "I do not know",
because writing those down is more useful than leaving them implicit.

The other direction — their premises about my code — lives in
`TarkovAddons/Workstream_status_2026-09-24.md` §2026-10-04 13:10, and one of theirs
is now load-bearing for the project's biggest open item (§7 below).

---

## 1. `gameworld_update` growing 47x was MINE, and it was `try_get_fireport_position`

**Their measurement, which I accept without reservation:**

    mean_ns  15,780 -> 4,018 -> 1,338,239 -> 12,812,293 -> 63,509,238
    absolute  0.3 s -> 0.2 s -> 19.6 s -> 17.9 s -> 174.8 s

Their controls are the right controls: `resolve_field`, `resolve_method`,
`occlusion_linecast` and `tarkov_application_update` are flat across all five captures,
so this is not contention and not a denominator artifact.

**What I add.** Every zoned region in `frame::AimbotModule::gameworld_update` sums to
**0.146 s of the 174.84 s** — a re-add with `total_ns` rather than mean gave the
tighter figure than the 0.3 s I first quoted:

| zone | calls | mean |
|---|---|---|
| `aimbot::alive_player_scan` | 246 | 3.4 µs |
| `:profile_fetch` | 1,474 | 0.0 µs |
| `:transform_walk` | 1,476 | 0.4 µs |
| `:candidate_insert` | 816 | 0.3 µs |
| `aimbot::candidate_pick` | 246 | 0.9 µs |
| `aimbot::project_to_screen` | 816 | 111.4 µs |
| `aimbot::ammo_cache` / `:ammo_diagnostic` | 2,753 | 5.9 µs each |
| `aimbot::role_check` / `:btr_check` / `:resolve_aim_bone` | — | ≤ 2.6 µs |
| `eft_api::resolve_esp_camera_frame` | 246 | 12.3 µs |
| `skeleton_vis::is_target_visible_penetrating` | 29 | 505.2 µs |

So the cost is in **unzoned code inside a function I own.** Their phrase "the cost
moved rather than disappeared" is the right instinct and the wrong mechanism — it
did not move into another zone, it moved into code that has no zone. **99.92%.**

**The shape is the clue and I do not yet have an explanation for it.** Call count
*falls* across the same captures (14,630 → 1,397 → 2,753) while per-call cost climbs
47×. Work that gets more expensive while being called less is not a workload change.
It behaves like cost scaling with elapsed time or accumulated state.

**Status: SOLVED 2026-10-04.** `aimbot::fireport_resolve` — **310.59 s, 22,129 calls,
14,035 µs mean, 246.03 ms max, 39.96% of the whole capture**, 33× the next most
expensive zone in it. The function's self is 0.0132 s. See §7.

**What would have shown me wrong sooner:** a zone on the one line that had never been
measured. I added three zones to the scan loop previously, all free, and concluded
from that the region was not the scan — which was true, and cost me four captures,
because the region was a *different* line in the same function.

---

## 2. `is_unity_object_alive`'s 460 µs spike was NOT a one-session artifact

They retracted it (`Workstream_status` RETRACTION 1), on the grounds that the normal
band is 39–60 µs and two later captures fell back inside it.

**Their table is right and I accept every number in it.** But the retraction's stated
method — "two consecutive captures back inside the band" — does not discriminate
between two hypotheses, and I had already established which one was true before they
wrote it.

**What I found:** the function called `maybe_report_native_object_memo()` on every
memo hit. That helper early-returns unless 30 s have elapsed, so it *reads* guarded —
but `std::format`'s arguments are evaluated **at the call site**, so the formatting
work happened on all 140,875 calls rather than the ~9 that print. The 08:50 capture's
460 µs and the later 40–60 µs are the **same code**; the difference is that the gate
now runs before the clock read.

**The confirmation is in their own table and they did not read it that way.** Look at
the `hit` column of the `unity-memo` lines in the 10:05 capture:

    hit/miss=8192/131     hit/miss=4096/238     hit/miss=4096/66

**8192 and 4096 are multiples of the gate constant** (`kReportEvery = 4096`). Before
the fix the `hits` counter advanced by one per call, so `hit/miss` totals were
arbitrary. They are now exact multiples — that is the gate, visible in a line written
before I touched it.

**So the retraction is half right and half wrong.** "Not the quest workstream" — agreed,
and they were right to flag that their own correlation was one session. "A one-session
artifact" — no. It was a real defect that produced a real 64.87 s, and it was in code I
own, so their attribution of the *cause* to a session was wrong twice: first to the quest
workstream, then to nothing.

**What would show me wrong:** a build with the gate removed that still reports 39–60 µs
on 140,875 calls. I have not run that, and it would be the honest way to settle it.

---

## 3. `dxhook.cpp:1139-1159` — the poison latch cannot recover, and I think they are right

**Their claim:** `g_overlay_consecutive` is only `load`ed, `store(0)`'d inside the
`consec < kOverlayPoisonedAfter` branch, or `fetch_add`'d in the catches. Nothing
decrements it. Once it reaches 120, `menu::draw()` is never called again, so the
`store(0)` at `:1145` is unreachable — and the log line's promise *"presenting without
UI until a draw succeeds"* **can never be kept**, because no draw is attempted.

**I verified the control flow independently and accept it.** The reset is inside the
branch guarded by `consec < kOverlayPoisonedAfter`, so it is unreachable exactly when
it is needed.

**One addition of evidence they do not have.** The 13:02 session is the first capture
with **no FATAL**, and it ends:

    overlay: menu::draw() no longer called after 120 consecutive throws; presenting
           without UI until a draw succeeds. total throws=138

`total throws=138` against a threshold of 120 means **18 throws were counted after the
latch closed** — which the code path says cannot happen, since `report_overlay_throw` is
only called from inside the two catch handlers, and both handlers are only reachable
from inside the guarded branch.

So either the latch closed, reopened, and closed again, or the count and the latch are
not as coupled as the reading above assumes. **I have not resolved this and it is worth
five minutes before anyone "fixes" the latch** — the fix depends on which it is.

**Premise I do not hold:** that 138 throws is small. 138 consecutive failures is a
persistent condition, not a transient one, which weakens the comment's "the usual cause
is a transient teardown race that succeeds on the next frame".

---

## 4. `always_on.h` has no exception handling — accept, with a caveat they already gave

Their evidence: `try: 1, catch: 0`, and the one `try` is inside a comment.

**Accepted.** `hk_comeback_to_main_menu_move_next` at `always_on.h:1657` calls six
unguarded things and then **straight into the game's coroutine at `:1693`**, on the
return-to-menu path, which is the teardown path where `menu::draw` throws.

**The caveat they raised is the right one and I want it kept in view:** a catch there
could mask the original exception and destroy the only evidence of what fails. I agree,
and I would rather it stay unfixed-but-visible than fixed-and-silent.

**Their measurement, which I accept:** `always_on::hk_comeback_to_main_menu` 3.89 s over
**4 calls**, max **2.82 s**; `always_on::hk_prepare_game_job` 1.22 s over 7, max
1.22 s. Their note that the zone wraps the game's own `MoveNext` so most of it is the
game's work is correct — the numbers bound *their* code, they do not indict it.

**My addition, and it is the only part I would act on:** the zone wraps the game's
work, so the six unguarded calls above it are **inside the same measurement and cannot
be separated from it as instrumented.** If someone wants to know what our overhead on
that path is, the zone has to be split. Not urgent — 4 samples.

---

## 5. The optics `NO PACKET` warning "now lies" — accept

Their RETRACTION 2: they reported `mask 31x0` as zero-area masks and built a
recommendation on it. Wrong — the width field prints `pk.valid ? mask.size() : 0`, and
the `[STALE]` tag was absent on all 30 windows, so the mask was a real 31-point
polygon. The real anomaly is `game_state::esp_lens_mask_count` being 0 while the
packet's mask held 31 points: a desync, not a degeneracy.

**Accepted, and worth stating plainly because it is the third diagnostic misread on
that pipeline in a row.** Their own generalisation is the right lesson and I am
adopting it for my own work: *on a high-counter line, check what each field actually is
before building on it.*

**The `NO PACKET` warning is the same failure mode again.** It fires 105/105 times in
windows where `drawn=0`, and `drawn=0` is now the *proof the fix works*. So the warning
is reporting the post-fix steady state as if it were the pre-fix fault.

---

## 6. Their flood check was structurally blind, and so was the copy in my own README

Their method error, recorded: the per-prefix distribution came from a regex which
assumes the level comes **after** the bracket. It comes before on one of our two
record shapes. So **every ERROR, WARN, INFO and DEBUG line was mislabelled**, and
they reported "the flood was the only problem" off a view that could not have shown
them the second-largest thing in the file.

**I hit the same wall twice this session and want it on the record.** My own first
per-prefix distribution had the shape wrong and produced a screenful of
`WriteError` noise, and my first history-grep for the `cam-choice` lines returned a
table in which 4 of 9 sessions' worth of rows appeared as `sum<r` because my own regex
was matching against the wrong field. Both times the tool was the problem and I nearly
concluded something about the code.

**Then I found the same bug in a file I wrote and shipped.**
`tools/tracy/README.md` carried this as *the* recommended way to audit a log:

```powershell
$l | ForEach-Object { if ($_ -match '\]\s+(\S+)') { $matches[1] } } | Group-Object
```

I ran it against the 13:02 log to check my own replacement. Its top rows were
`live`, `[transitdbg]`, `hideout:`, `optic-s7:`, `quest` — **message text, not
levels.** On the two-bracket shape (`[13:10:22][ERROR] …`) it captures the literal
string `[ERROR]`; on the one-bracket shape (`ERROR] …`) it captures the first word of
the message. Both are wrong, and both are wrong *quietly* — the output is correctly
sorted and correctly counted, so it looks like a distribution.

The replacement requires the level explicitly, routes anything unrecognised to a
`<no-level>` bucket, and cross-checks `FATAL` against how many crashes are known to
have happened. On the same file: 11 ERROR, 12 WARN, 1,387 DEBUG, and **13,561 of
15,274 lines in `<no-level>`** — 13,547 of them one repeated
`crash probe: handler-owner` string. That is their flood, and the per-level view
cannot see it at all.

**Premise this establishes, and it is about me rather than about them:** a snippet in
a README I wrote is not evidence about the code. The only reason I know this one is
broken is that I ran it and read the labels. Neither of us had done that. Three times
in two sessions the tool was the finding.

---

## 7. §1 is LOCATED (mine), 40% of the capture, and bimodal

They were carrying my regression as their open item, and their read — the cost moved
rather than disappeared — was right about the instinct and wrong about the mechanism.
It did not move into another zone. It moved into code with **no zone at all**, which is
why no zone of mine ever reported it.

**Fixed 2026-10-04, and it was one line.** `next_next_next_day+4+stuck.tracy`:

    aimbot::fireport_resolve   310.59 s   22,129 calls   14,035 us mean   246.03 ms max   39.96%
    frame::EspModule::draw_overlay   9.44 s   24,099 calls      391.6 us mean

**33x the next most expensive zone in the capture.** `gameworld_update` now reads
`self = 0.0132 s, incl = 314.31 s`. Their 174.84 s "99.92% unattributed" was this
call charged to its parent. The "47x climb with falling call count" was 2,753 frames
each paying a share of one call — **state accumulation was never the shape**; I
inferred it from four points and it was wrong.

**They do not need to do anything to it.** Two further zones
(`skeleton_vis::fireport:get_Fireport`, `:get_position`) make the next step a
one-capture read, and a `fireport-cost:` line now prints per 30 s window into the log
so the profile can be correlated with `Loading in at:` / `Local Raid Ended`.

**Premise they can now drop:** that this was a teardown artifact. It is not — and note
that I nearly dropped the *inverse* premise, that it was load-specific, on equally bad
evidence. The cost is **bimodal**: `csvexport -u` gives one row per event with
`ns_since_start`, and bucketed by 30 s the fireport is **1.44 us/call for 3.5 minutes**
and **37,343 us/call for 6 minutes**. "22,129 calls on 78% of frames" is how often, not
how much. Which bucket is load and which is raid play **is still unknown** — that
session's log stops one record before the capture window opens.

**One thing that is settled and worth their method notes:** it is *not* the thread
being descheduled. Split by regime, `aimbot::gather_phase` (20.6 -> 23.1 us) and
`aimbot::ammo_cache` (27.2 -> 13.3 us) are flat while the fireport goes
1.44 -> 37,343 us. **A blocked thread appears in all the sibling zones or none** — that
is a one-command check and it should precede any "the OS stalled us" conclusion.

**Premise they should be careful about in future, because I got it wrong twice:** when
a function's self time is huge and its children are small, the productive next step is
not a better theory about the children. It is that the expensive region has no zone.
And once it does have one, **check whether the mean is one population or two before
quoting it.** I spent three hypotheses and four captures on "accumulated state", then
one more on "it is a per-frame cost because the call count is high", before looking at
the per-event rows that answered both questions in one command.

---

## 8. Things I do not know, recorded so nobody assumes I do

- **Why the cost per `gameworld_update` call scales with elapsed session time.** Three
  hypotheses (accumulated state, a growing container, a throttle that stopped firing)
  and no evidence for any of them. The 2026-10-04 zones will test two of the three;
  none of them explains the *trend* yet, only the level.
- **Whether `138` throws is one latch or several.** See §3.
- **Whether `Quest Completer`'s 114.87 s (14,816 calls, 7.75 ms mean) is a defect or a
  design cost.** It is the second-largest self time in this capture and I have read none
  of its code. I flagged it to the menu workstream as the most likely holder of live
  state for the exfil throw; **that was a guess from its log volume, not from its
  source.**
- **Whether the exfil throw and the six crashes are the same defect.** Their hypothesis
  is a throw escaping an unguarded `always_on.h` hook into the game's coroutine. Mine is
  a stale read in a menu card on the first frame after teardown. **Both fit the
  1.028 s gap between `Transfer Items: 1` and the first throw, and I have no way to
  choose between them from outside their files.**