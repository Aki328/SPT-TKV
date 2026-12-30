# TarkovAddons Reloaded — v3.5

Covers everything after the `3.0` branch tip `a3307eaf`, through `v3.5`.

This is a *changelog*: what changed, and what it means. The dead-code
investigation behind it — including seven claims of mine that turned out to be
wrong when re-checked, and why — is kept separately in
[`CLEANUP_AUDIT.md`](docs/CLEANUP_AUDIT.md).

**§0 is the current release's work and is dated separately.** Everything from §1
down is the `v3.2` retrospective and reads as it was written; §0 is the delta that
`v3.5` ships. The running status of the project is in `docs/AGENTS_TODO.md`; this
file's §0 is only the delta.

**The version itself is written once, in code.** `globals::k_version`
(`TarkovAddons/util/globals.h`) is the only place the number appears;
`prod_name`, the log header, the console and window title, the menu sidebar and
the watermark are all built from it. The sidebar used to carry its own literal,
which is how the number on screen and the number in the log came to be two
different releases at once.

---


> **Trimmed 2026-11-03.** This file now carries only entries dated from
> 2026-10-04 onward (plus §0.20, which tools/tracy still cites). Everything
> older — the pre-v3.3 retrospective — was cut; it is not lost: the full
> 6,651-line history survives in git, e.g. `git show f47900667:CHANGELOG.md`,
> and every retained entry below is verbatim from that history.

## 0. The `v3.5` delta, after `v3.2`

**`v3.5`, 2026-11-13.** The number moved in one line — `globals::k_version` in
`TarkovAddons/util/globals.h` — and everything that prints a version reads it.
The previous bump, `v3.4` (2026-10-17, `e6e127fd5`), was that same one line and
nothing else: no entry was written for it, so the entries below carry the
un-recorded delta from 2026-11-09 onward. §0.88 and everything under it stand as
they were written.

Two things about this delta are worth saying before the entries. Most of it was
committed from hosts without MSVC, so a number of those commits say "not
build-verified" and owe a `Prod|x64` build; one release build over the whole tree
is what pays that debt, and it is recorded at the head of this section. And
several entries are a *sequence* of probes or fixes where the first attempt was
wrong. They are written as the sequence, because the wrong turn is the part that
tells you what the check is actually measuring.

**Verified at `v3.5` (2026-11-13, Windows).** Full `Prod|x64` from a clean tree
(CMake/Ninja, slot `v35`, 113 steps): build and link exit 0, 0 errors, all three
DLLs produced — `TarkovAddons.dll`, `TarkovLauncherBypass.dll`,
`vk_swiftshader.dll`. 135 warning lines and none from `TarkovAddons/`: 132 C4005
macro redefinitions from the Windows SDK and vendored `Zydis.h`, one C4244 in the
MSVC STL, and the two documented Bypass ones (`injector.cpp` C4312, `spoofer.cpp`
C4200). `tools/tests` 1393 passed, 10 skipped, 82 subtests, 0 failed.
`tools/harness/run_windows.bat` exit 0 over its 44 native cases — owed because a
release that touches a header under `util/` is invisible to pytest.

What this does NOT verify: the artefact was built and linked, not played. The
entries below name their own open questions — a live honeypot, a real keycard
door, the perk readout in a raid — and a green build answers none of them.

### 0.115 Unity 6 / EFT 1.3.5.0.48914 compatibility groundwork (2026-11-25)

The new game build uses Unity `6000.5.7f1`. A staged compatibility profile now
separates Unity 2022 and Unity 6000 IL2CPP layouts/signatures, and remains
fail-closed and unverified in a live raid. The obfuscated IL2CPP export map was
recovered from UnityPlayer's ordered resolver records and checked against both
GameAssembly's export directory and the pinned PDB's public names/RVAs; the
verifier also binds every oracle by SHA-256. The PE and PDB CodeView GUIDs differ,
so the exact PDB hash plus all seventeen required public-name/RVA matches is the
identity gate, not a GUID claim.

The first managed ABI breaks are fixed: moved `Il2CppClass` tables use
generation-aware accessors that prime Unity 6's independently lazy fields,
methods, interfaces, static fields and nested types; dictionary identity walks
`parent` links instead of the lazy type-hierarchy array. Managed raycast calls
carry their hidden `MethodInfo*`, `RaycastHit` has room for Unity 6's 64-bit
collider EntityId, and `Shot.TryGetBallisticCollider` is selected by the method's
actual static/instance flag rather than a null-`this` assumption.
`UnityEngine.Collider` now resolves from `UnityEngine.PhysicsModule.dll` on both
generations rather than from CoreModule. `get_method` now retains the resolved
`MethodInfo*` in a callable adapter, appending it for declared signatures that
omit the hidden argument and forwarding already-expanded signatures unchanged.
The native ABI case covers register/stack boundaries, struct returns, void calls,
and unresolved proxies. Offline disassembly of the decrypted GameAssembly confirms
`Collider.get_bounds` uses a hidden result buffer; the Icebreaker rally-zone call
now supplies that buffer explicitly. Native optics RVAs, D3D11/DX12
presentation, 64-bit object identity, and the Unity 2022 chams AssetBundle still
require migration or live verification before this profile can be enabled as
supported.

### 0.114 A finished cutscene left its rig standing, because the bank's rig search never ran (2026-11-22)

Reported from the next Terminal run, on the build that restored the HUD and put
the Attack scene back: the second entry now starts, the screen is **still black
after the first and never fades in**, and the actors around the zone stay in
**T-pose while some of them animate**.

**The T-pose is a list nobody filled.** `MapTimelinesBank.SearchObjectsCoroutine`
walks each entry's `timelineObjectsName` inside that entry's own scene, stores
what it finds in `timelineObjects`, and switches it off on the way. It polls for
`GameStatus.Runned` first, and a local raid passes through `Runned` inside one
frame, so offline the coroutine never reaches its body. SPT patches that same
coroutine for that same reason (`SPTushonka TimelineBankPatches` in
`D:\spt-modules`, read as the oracle; `TimelineRigPatches` then holds and
reveals the rig around the timeline). Every consumer of a cutscene rig is this
list: `StartShowTimeline` activates the entry's objects from it, and the
`StopCutscene` at a natural end deactivates them again — its `SetActive(false)`
loop reads only this list. With the list empty the rig is never hidden: it is
whatever the scene was saved with, **active**. `PlayableDirector.Stop` followed
by `playableAsset = null` then puts every animated property back, so a finished
cutscene leaves its actors in bind pose, standing over the raid.

**What replaced it.** `fill_timeline_objects` (CutsceneTheaterModule.cpp)
reproduces the coroutine once per bank: one forced shared `Transform` walk kept
to the entry's own scene — the names repeat between the intro/attack scenes and
the nested ending scenes, which is why the name alone is not enough — then the
same `SetActive(false)` the coroutine does. The `List<GameObject>` element type
comes from a live scene action's `objects` list, so nothing about the type is
hard-coded. The pass is idempotent (an entry whose list already has an element
is skipped) and is retried a few times, because the scene that owns the objects
can still be loading when the bank first appears.

**The array ratchet held the new code to the shared accessor.** Three new
`&arr->data` element walks would have taken the tree's count from 22 to 26; the
gate only lets it go down, so the reads go through
`eft_api::il2cpp_array_range` and `timeline_at_mut` is now the `const_cast` of
the accessor that already existed. The rig search itself lives beside its only
consumer rather than in `cutscene_api.h`.

**What it does not explain: the black.** Measured on the previous build, four
and a half seconds after the first entry ended, `PreloaderUI._overlapBlackImage`
read **alpha 0** while the screen was black — so the overlay is not what holds
it. The module now dumps the client's whole `_actions` map once per entry while
it plays (id, class, object list and each object's active state), samples the
state six seconds into playback when the reading is not a product of the game's
own fade, adds each camera's `depth` to the camera line, and prints the played
entry's rig list with live per-object state at every end edge. A leftover
cutscene camera would show as an `(enabled)(active)` extra camera with the
highest depth; a HUD that stayed off shows as `hudHidden>0`.

**Verification.** `Prod|x64` (CMake/Ninja, slot `cutscene_tl`): build and link
exit 0, 0 errors, 0 warnings. `tools/tests`: 1442 passed, 10 skipped, 85
subtests, 0 failed. The linker-fold figures in `docs/WORKFLOW.md` were
re-derived from the new map (129 groups / 418 symbols / 289 copies; stamp
`6B034886`). In-game verification of the T-pose and the black screen is **open**;
the next raid's log is the measurement, and `python tools\symbolize.py --file`
with the archived map is how its state lines are read.

### 0.113 A cutscene's end restored neither the HUD nor the effects pause, because `TimelineShowed` never ran (2026-11-22)

Reported from Terminal on the build that added the automatic intro: the first
entry ends naturally and the screen **stays black and never fades in**; the
second entry — the Attack scene — **never starts**; and actors around the
cutscene zone are left in **T-pose**.

**The missing restore is one call deep.** Every end of a playback the module
starts goes through `StopCutscene(director, skip)` with a **null** director:
the module's own skip path passes null deliberately (that is what the game's
skip callback does), and a natural end arrives through `TryCloseScreen` →
`PrepareEnvironment`, which the game log shows completing at 21:54:37.301. The
method's per-director loop is where `TimelineShowed(id, skip)` is called
(ISIL offsets 543 and 839), and its tail is the only place an end unpauses
`ClientPlayerEffectsPauseController` and calls `TrySetGameUICanvasState(true)`
(ISIL 539/549). With a null director both are skipped — so `_cutsceneId` was
cleared, the overlay measured **0.000000**, and the HUD was still off.

Both end paths now call `TimelineShowed` explicitly after the stop. The call is
safe *because of* the stop: `StopCutscene` writes `_cutsceneProcessId` as a bool
— 0 or 1 — at ISIL 1486, so the version lookup at the front of `TimelineShowed`
misses and only the restore half runs. The method is private and resolved by
name, so it is gated on its shape `(string, bool)` before the pointer is kept
(`takes_string_bool`, the same idea as `takes_one_list`).

**The Attack scene was mine to start.** `df23e41a7` narrowed the automatic
intro to the bank's first entry after the earlier run chained into an ending;
that reading was wrong — the run *is* Intro → Attack, with the evac endings
excluded by `build_queue`. The full leading run is back.

**What it did not explain.** The state line cannot yet name the T-pose, and the
next raid is what answers that: every entry's start/end action ids are logged at
`Cutscene theater start:`, and each finish edge logs one `Cutscene theater
state:` line with the cutscene id, process id, screen controller, overlay alpha,
the HUD-hidden count, and every camera's `enabled`/`activeInHierarchy` flags.
A state line whose `FPS Camera` is `(disabled)` or `(inactive)` makes the black a
dead camera; one with `hudHidden>0` makes it the canvas. The camera walk is
`include_inactive=true` and goes through `scene_search::find_objects`, not a
second raw `FindObjectsOfType` — `Camera.allCameras` lists enabled cameras only,
which is exactly the case the line exists to catch.

**Verification.** `Prod|x64` (CMake/Ninja, slot `cutscene_tl`): build and link
exit 0, 0 errors, 0 warnings from the touched tree. `tools/tests`: 1441 passed,
10 skipped, 85 subtests, 1 failed — `test_pen_layer_budget`'s log case, which
parses the *installed* log and found no penetrable `pen-check: ... hit target`
record because the recent raids are cutscene runs. It fails at HEAD for the same
reason and is not touched by this entry. In-game verification of the HUD
restore, the Attack scene and the T-pose is **open**.

### 0.112 The intro sequence chained into an ending and cancelled its own fade-in (2026-11-22)

Reported from a Terminal offline raid on a plain (non-`TA_SPT`) build: **Play
Intro Sequence** played all three entries — the last one being an evac ending —
the screen never came back after the first entry (black for the rest of the
sequence), and the raid did not end after the ending had played; the player was
placed back into the game.

Two independent bugs, both visible in the same log.

**The ending was queued, then the loop stopped.** `build_queue` pushed each
entry and *then* tested `ends_raid` to break, so the leading run was
`Final_trkv_1 -> Final_trkv_2 -> Final_trkv_evac_1` — the ending included, as
its third act. §0.107 says an ending "is never chained into"; that was the
intent written in a comment, not what the code did. The test now runs before
the push. The bank log names the boundary (`stopping before the raid-ending
'Final_trkv_evac_1'`), and the sequence button's count is the run before it.

**The next entry started inside the previous entry's fade.** `advance_due_ms_`
was 1 s after an entry ended, while the end fade runs ~3.3 s — and it starts
after its own schedule, not at the end event. Measured in the log: alpha
0.170559 four seconds after `Final_trkv_2` ended, i.e. mid-fade, with the next
entry already running. Starting a timeline in that window cancels the fade the
previous entry started, so the overlay stayed painted. The module's own reset
then ran *during* the next entry, and because the fade coroutine can re-paint
what `SetBlackBlackScreen` just cleared, one reset was not proof of anything.

The queue now advances only after the scheduled overlay check has run
(`unblack_due_ms_ == 0`) and re-arms on that clear plus a 1 s settle. The check
itself measures the alpha after the reset and retries up to 3 times at 1.2 s;
if it still reads above 0.02 it says so — that would mean something other than
`PreloaderUI` is holding the screen black. Entry start now logs the overlay
alpha as well (`-1` = unmeasurable), so the next run shows whether an entry
blacks itself or only inherits the previous entry's paint.

The raid did not end after the chained ending because `StartCutscene` is the
cutscene controller, not the raid's end-of-raid flow; its `exit_survived` END
action did not transfer the player out offline. Not chaining into endings is
the fix, not making one end the raid: the ending that is correct is the one the
player's quests select, and that table
(`GlobalConfiguration.FinalMissionSettings.FinalCutscenesByQuest`) comes from
the backend at login. In the same raid's log the card's probe published the
scene's placeholder and nothing else — `final ending map: quest=testQ1 ->
cutscene=(none)` at 20:34:20 — so the card drew exactly one row and could not
say which ending a plain offline raid earns. The claim that the card's rows
answer that question was written from the probe's design, not from its
output.

What this does NOT verify: a raid. The evidence is one field log; the next
Terminal run should show `Intro sequence: Final_trkv_1, then Final_trkv_2`, two
`is running (black overlay alpha=...)` lines, two
`black overlay reset after playback (alpha ... -> 0.000000)` lines, and a
visible raid between them.

Verified: full `Prod|x64` from a clean tree (CMake/Ninja, `--rebuild`, slot
`cutfix2`, 113 steps), build and link exit 0, 0 errors, 135 warning lines and
none from `TarkovAddons/` (132 C4005 from the SDK and vendored `Zydis.h`, one
C4244 in the MSVC STL, the two documented Bypass ones — `injector.cpp` C4312,
`spoofer.cpp` C4200). All three DLLs staged. `tools/tests` **1442 passed, 10
skipped, 85 subtests, 0 failed** (`-n 16 --dist worksteal`, 156 s).

### 0.111 Both cutscene features are settings boxes, off in the SPT variant (2026-11-22)

Cutscene Theater and the Icebreaker scenario now each carry a checkbox —
**Enable Cutscene Theater** (`cutscene_theater_enabled_cb`) and
**Enable Icebreaker scenario cutscene** (`icebreaker_scenario_enabled_cb`).
The initial value is one constant, `cutscene_api::enabled_by_default`: `true`
unless the tree is configured with `TA_SPT` (the BepInEx-loaded variant that
sits beside the SPT server), where it is `false`. So the plain builds behave
exactly as before out of the box, and the SPT build gets the features only when
asked for them.

The box gates the hook paths through `is_active()`, not the card: the menu
draws every card through `apply_all()`, so the checkbox that turns a module on
stays reachable while the module is off. `is_active()` deliberately stays true
while a playback is draining — the theater's unblack deadline and end-of-entry
handover live in `gameworld_update`, so stopping there on a mid-sequence
disable would leave the screen black with nobody to reset it. Switching the
theater off drops its queue (the intro sequence does not continue entry by
entry) but lets the running entry finish; the Icebreaker module keeps
`poll_cutscene_phase`/`poll_native_skip`/`run_queued_skip` alive for a cutscene
it already started, and its skip button stays usable in that window.

Verified: full `Prod|x64` from a clean tree (CMake/Ninja, `--rebuild`, slot
`questfinale`), build and link exit 0, 0 errors, 135 warning lines and none from
`TarkovAddons/` (the same documented set: 132 C4005, one C4244, `injector.cpp`
C4312, `spoofer.cpp` C4200). `tools/tests` **1442 passed, 10 skipped, 85
subtests, 0 failed** (`-n 16 --dist worksteal`, 172 s) — the earlier foreign
failure is gone because that session's test file is now in the shipped scope
map. `audit_config_pointers.py` 458/38 (prose updated to match the tool);
`test_i18n_key_coverage.py` green over all 19 locales.

What this does NOT verify: the `TA_SPT` half at runtime. That configuration was
compiled (`TA_SPT=ON`, Prod, Ninja, slot `questfinale-spt`, exit 0), so the
off-by-default branch is real code and not a missing symbol, but nobody has
launched it to watch the boxes start unchecked.

### 0.110 A config option rewinds the Terminal finales to pre-transit, on entry (2026-11-22)

§0.109 found the asymmetry: SPT rolls back items and health at a Terminal raid
end but adopts the client's quest book, and `terminal/base.json`'s
`saveQuestList` names exactly the four finale quests (`67c08f02`, `67c862bd`,
`67bdf8c0`, `67c9877a` → `Final_trkv_evac_1..4`), so their progress survives.
Reset chapter is a manual button that also rewinds unrelated chapter tasks; this
is the automatic counterpart for those four, and it is a separate opt-in because
it changes quest state without being asked. **Reset finale quests on Terminal
entry** (`quest_terminal_reset_cb`, off by default) is the toggle.

The four ids are not guessable from the scene: the exit zone's
`finalCutscenesVariants` holds a placeholder until the ending phase starts. They
arrive at login on the `GlobalConfiguration`, and there is an instance-field
route from the controller the module already holds —
`QuestController.<Session>k__BackingField` (0xA0) →
`ClientBackendSession.<BackEndConfig>k__BackingField` (0x158) →
`GlobalConfigurationResponse.Config` (0x10) → `GlobalConfiguration.FinalMissionSettings`
(0x238) → `CutscenesGlobalConfig.FinalCutscenesByQuest` (0x28) — taken instead of
the `Singleton<GlobalConfiguration>::get_Instance` static the game uses, because
a fully-shared-generic static's address is the uncertain part. Each hop is
probed with `is_readable_address_cached` before it is dereferenced; the first
hop that fails is named in the warning, and an unreadable walk leaves the request
armed rather than silently dropping it.

The reset is the §0.109 unit again: 2/3 → Started with counters zeroed and
`CompletedConditions` cleared, 4/5 and 0/1 left alone. It fires once per raid:
the location id is unreadable on the first frames, so it retries on a 2 s
cadence until `read_location_id` answers, then latches, and `draw_overlay`'s
raid-boundary branch clears the latch. The execution sits inside the quest-list
walk, not ahead of its early return, so a broken walk that a prior raid left in
place cannot starve it. In-memory only, riding the raid-end book upload the same
way single-quest Revert does — no backend call, so the Started status is adopted
by SPT after it rolls items back.

Verified: full `Prod|x64` from a clean tree (CMake/Ninja, `--rebuild`, slot
`questfinale`, 113 steps), build and link exit 0, 0 errors, 135 warning lines and
none from `TarkovAddons/`: 132 C4005 (Windows SDK and vendored `Zydis.h`), one
C4244 in the MSVC STL, and the two documented Bypass ones (`injector.cpp`
C4312, `spoofer.cpp` C4200). `tools/tests` **1441 passed, 10 skipped, 85
subtests, 1 failed** (`-n 16 --dist worksteal`, 184 s); the failure is again the
other session's untracked `tools/tests/test_quest_item_spawn_route.py`, missing
from the shipped scope map — not this change. `audit_config_pointers.py` 456/38
(prose updated to match the tool); `test_i18n_key_coverage.py` green over all 19
locales.

One build of this slot failed first, on `cutscene_api.h`'s layout asserts, and
the same header compiled clean moments later: another session was mid-edit on
that file. Worth writing down because the failure named a file this change does
not touch.

What this does NOT verify: a real Terminal raid with the box ticked. The log
should show `Terminal finale re-arm: armed for this raid (location=…)` once and
then `N of 4 finale task(s) reverted to Started, M counter(s) zeroed`, or a
`could not be read at <hop>` warning naming where the configuration walk stopped.

### 0.107 Cutscene Theater plays the map's intro in bank order, and gives the screen back (2026-11-22)

Reported from a Terminal offline raid: after the first cutscene the screen
went black and never came back, and the second cutscene played against a black
screen — the raid was unplayable. Neither `StopCutscene` nor `EndCutscene`
touches `PreloaderUI`. The only thing that un-blacks the screen is the entry's
own END actions: `fade_out_1` runs `CutsceneActionOutBlackScreen`, which paints
`PreloaderUI._overlapBlackImage` opaque and then fades it out at step -0.3
(~3.3 s). A lone entry skips the handover its successor normally performs, and
a fade that does not complete leaves the overlay at alpha 1.

The order is not a guess — it is the map's own bank, which is authored in raid
order: `Final_trkv_1` (intro, ~62 s), `Final_trkv_2` (~45 s), then the
mutually exclusive `Final_trkv_evac_*` endings. The raid-start intro carries no
id anywhere in the scene (only `StartCutsceneByTimer` names `Final_trkv_2`), so
"read the natural order" resolves to the bank order, with the leading run
before the first raid-ending entry. An ending is recognised by its END actions
(`exit_survived` / `start_ending_subtitles`) and is never chained into.

The screen has its own control: **Play Intro Sequence** (`d984088d7`), separate
from Play — the single-entry button remains a single entry. The queue advances
on the controller's idle edge; the END actions of entry N restore the camera
and hand the map to N+1. When a non-ending entry finishes, the module waits
4.5 s (past the intended fade) and then, if `PreloaderUI` still holds the
overlay, resets it through `SetBlackBlackScreen(false, 0, false)`, logging the
alpha before and after.

The first pass timed those waits in frames and was wrong for this cadence: the
raid's own updates gap for tens of seconds around a cutscene, so a 240-frame
wait stretched to minutes and the start grace could expire late. `857b3a57a`
moves all three deadlines to `steady_clock` milliseconds.

Verified: full `Prod|x64` CMake/Ninja build and link (113 steps, slot
`cutscene`), exit 0, 0 errors; later rebuilds of the changed TU and its header
dependents (13 steps each), exit 0, 0 errors, 0 warnings. `tools/tests` **1439
passed, 10 skipped, 0 failed** (`-n 16 --dist worksteal`, 195 s). The first
full run caught two ratchet gates this change had tripped — a raw `&arr->data`
in the action walk (now `eft_api::il2cpp_array_range`) and the audited
config-pointer count, 453 -> 454 in `docs/WORKFLOW.md`.

What this does NOT verify: an actual Terminal raid. The log should show
`start` and `finished` per entry and `black overlay reset after playback
(alpha … -> …)`, and the screen should be restored.

### 0.109 The Quest card can reset a story chapter's open tasks (2026-11-22)

The "state returned to before Terminal transit" is SPT's policy, not the
client's, and it is narrower than it looks. `locations/terminal/base.json`'s
`ProfileProgressOptions` turns off `saveItems` / `saveHealth` / `saveSkill` /
`saveStatistics`, so `LocationLifecycleService.HandlePostRaidPmc` keeps the
server's pre-raid copy of those; the mod neither needs nor can reproduce that,
because the profile after a raid ends is the server's to write. What the policy
does NOT cover is the quest book. It is uploaded and adopted
(`ProcessPostRaidQuests`, which drops only `Locked`, plus the unconditional
`CompleteQuestsFinishedInRaid`, `ApplyStartRewardsOfQuestsStartedInRaid` and
variables copy), and `saveQuestList` names the four Terminal finale quests — so
those kept their progress while items and health did not.

That asymmetry is why the chapter stayed "in progress" after the black screen.
The Ticket (`68da33fe00868edcb6025ac4`) is 88 tasks, and its last one waits for
the evacuation quest `67bdf8c0…` at Success; the hand-in the aborted run never
reached. A story chapter has no status of its own — it is an aggregate — so
there is no "un-start": it clears forward, by finishing.

So "reset" can only mean rewinding the tasks that are still open, and that is
now a button. **Reset chapter** sits beside Complete chapter, enabled only on a
`QuestChapter` row. It walks the chapter's `SubQuests`, leaves 4/5 alone (done
stays done) and leaves 0/1 alone (`SetStatus(2)` on an available task would
START it), and for each 2/3 zeroes the condition counters, clears
`CompletedConditions` and sets Started — the same three-step unit as the
single-quest Revert, now one helper both callers share, for the reason
`force_complete_quest_object` is one helper. One list refresh for the set. The
client on build 130248779 has no restart endpoint, so the reset is in-memory and
persists through the raid-end book upload, exactly like the single-quest Revert.

Verified: full `Prod|x64` from a clean tree (CMake/Ninja, `--rebuild`, slot
`questreset`, 113 steps), build and link exit 0, 0 errors, 135 warning lines and
none from `TarkovAddons/`: 132 C4005 (Windows SDK and vendored `Zydis.h`), one
C4244 in the MSVC STL, and the two documented Bypass ones (`injector.cpp`
C4312, `spoofer.cpp` C4200). `tools/tests` **1441 passed, 10 skipped, 85
subtests, 1 failed** (`-n 16 --dist worksteal`, 173 s); the failure is another
session's untracked `tools/tests/test_quest_item_spawn_route.py`, missing from
the shipped scope map — not this change, and not fixed here.

What this does NOT verify: a raid. The log should show
`Chapter '<name>' reset: N open task(s) reverted to Started` with the counter
and skip counts, and either the backend line or `no backend reset method
found`. A chapter whose open tasks were all at 1 reports them as not open; that
is the design, not a miss.

### 0.108 The game's skip prompt is reachable offline, and its hold still hands over (2026-11-22)

Terminal (Cutscene Theater) and Icebreaker played their cutscenes with the
game's own hold-to-skip prompt unreachable. `CanShowCutsceneSkipUI` refuses
while `_offlineMode` is set, and refuses again when the entry's `canSkip` is
false; `ShowCutsceneSkipUI` is now called with those two gates relaxed for the
length of that one call, both restored before it returns. The prompt is
re-pulled every frame while an entry plays: the start event arrives a frame or
more after `StartCutscene`, and the game nulls `_cutsceneSkipUI` when it hides
the prompt.

The prompt is the doorway, not the actuator. Its local path ends in
`SendSkipIntention`, which refuses under the same offline gate and has no local
consumer, so a completed hold (`_skipCompleted`) is handed to
`CutscenesServerController.EndCutscenes([processId])` — the game's own skip.
`EndCutscene(skip=true)` runs the entry's END actions, restores DamageCoeff on
every participant, posts `CutSceneEndEvent`, then posts the skip event whose
client side fades the screen back in and calls `StopCutscene(null, true)`:
per-action deinit, `_cutsceneId` / `_cutsceneProcessId` reset, prompt hidden.
It acts only on processes still in its map, so a same-frame natural end makes
the call a no-op. The client-only `StopCutscene` the Icebreaker F-hold used
before touched none of that hand-over; the F-hold now takes the server path
too.

Two ABI facts are gated rather than assumed. `EndCutscenes(List<int>)` reaches
the same `InitActions` -> `Dictionary<string, CutsceneBaseAction>` body as
`StartCutscene`, so it carries the hidden trailing `MethodInfo*` like that
call; and its single parameter is checked on the resolved signature (not
byref; class or generic instantiation), because a same-named overload with a
by-value struct parameter takes `this` in RDX — the 2026-11-07 crash's shape.

Icebreaker completes its `reset_environment` signal (timeline 29.15 s,
non-retroactive) before either skip path stops the timeline early, so a skip
cannot leave the environment inside the ship. The Theater's skip latches live
one entry long, reset in `start_entry`, so every queued intro entry gets its
own prompt.

Verified: full `Prod|x64` from a clean tree (CMake/Ninja, `--rebuild`, slot
`cutsceneskip`, 113 steps), build and link exit 0, 0 errors; 135 warning lines
and none from first-party code — 132 C4005 (Windows SDK and vendored
`Zydis.h`), one C4244 in the MSVC STL, and the two documented Bypass ones
(`injector.cpp` C4312, `spoofer.cpp` C4200). `tools/tests` **1439 passed, 10
skipped, 85 subtests, 0 failed** (`-n 16 --dist worksteal`, 174 s).

What this does NOT verify: a raid. The log should show the prompt coming up
(`the game's hold-to-skip prompt is up`), then on a completed hold
`skip completed for '<id>'` (Theater) or `the prompt's hold completed`
(Icebreaker), then the next entry's start or `deactivate` of the cinematic
objects. If the prompt never appears, `not attachable yet` names the entry; the
cause is then the process id or the GameUI prefab, never the offline gate.

### 0.106 The Seasonal Perks card says, in the debug log, what it applied (2026-11-18)

The install was live-verified the same day (§0.105), but "did the checked
perk actually reach the entry" was still answerable only from the card's
status readout, in the menu, mid-raid. `debug_readout()` now logs the checked
set by name and every delta row's ACTUAL value with `[applied]` /
`[NOT applied]` — the snapshot's verdict, computed from the entry against the
checked set's target, not the intent. It fires on exactly two edges, the
local-state acquisition and the checked-set change, never per frame, and
builds nothing unless the Debug Log toggle is on (the string is constructed
after an explicit `debug_enabled()` check, because the logger's plain
overload takes an already-built message).

The contract suite gained an eighth rule — guard before any string building,
the verdict is `row.applied`, and `gameworld_update` reaches the readout
exactly twice — with its negative control deleting the guard.

Verified: full `Prod|x64` CMake/Ninja build and link, slot `perks`, **exit 0,
0 errors, 0 warnings**; `tools/tests` **1439 passed, 10 skipped, 85 subtests,
0 failed** (`-n 16 --dist worksteal`, 159 s); `audit_debug_format.py` exit 0,
0 findings. Installed and hash-verified; the readout's format string is in
the shipped binary.

What this does NOT verify: the in-raid effect itself. The readout is the
instrument for that check — a raid with a perk checked should log its rows
`[applied]`, and the player should feel the difference.

### 0.105 The Seasonal Perks gate's second never-true conjunct: `actualSize` is a marker, not a width (2026-11-18)

§0.103 replaced one never-true gate with another, and only a live log could
show it. The sequence is the entry, because each step falsified the previous
hypothesis:

1. **The diagnostic** (`7e209440f`) made the refusal name every conjunct's
   runtime value instead of saying "the perk type set did not resolve".
2. **The retry** (`cd954679a`) added a second install attempt on the
   hideout-open edge, driven from `application_update` — `gameworld_update`
   never runs outside a raid, so the retry could not live there. The user
   launched and opened the hideout; **both attempts refused identically**,
   with `size_inited=1` on the retry. That killed the timing hypothesis: the
   class was fully initialised and the gate still said no.
3. **The log named the conjunct:** `actualSize=17`. Not 1, not 4 — 17, on a
   byte-backed enum, at startup and after init alike.
4. **The disassembly explained it.** GameAssembly.dll's size-init routine at
   RVA `0x5D4110`: `cmp dword ptr [klass+28h],0` (byval_arg's attrs/type
   word; bit 31 = valuetype) / `jge skip` / `mov edi,11h` /
   `mov [klass+100h],edi`. Every valuetype gets stamped `0x11` — a marker,
   not a width. `actualSize == 1` could never hold on this build, exactly as
   `parameters[0]->type == U1` could never hold on the last one.

The fix (`f9d5133b5`) reads the byte width off the one field whose type IS
the underlying type: the enum's own `value__`, resolved with
`il2utils::resolve_field` and gated on `IL2CPP_TYPE_U1`. The gate also keeps
`VALUETYPE` + `enumtype`, and the class is force-inited first because
`value__` only exists once fields are set up. The refusal diagnostic now
prints `value__=0x…` beside `actualSize`, so the next drift names itself.
`docs/IL2CPP_NAME_RESOLUTION.md` gained §7 for the general lesson — a
field's name is not its semantics — plus two corollaries: a reconstructed
PDB's struct layout is an assumption (the GameDump PDB's `Il2CppClass`
disagrees with the binary; the binary's own `test byte ptr [klass+136h],4`
wins), and build-verified is not install-verified.

The contract test's width rule now demands the `value__` oracle and forbids
`actualSize` in the helper, and a new **compiled probe** builds both arms —
a byte-backed enum accepted, an int-backed enum refused — with the `0x11`
sentinel stamped on *both* classes, so the old gate's failure mode is the
negative control. Five tests, all green.

Verified: full `Prod|x64` CMake/Ninja build and link, slot `perks`, 14 steps,
**exit 0, 0 errors, 0 warnings**; all three DLLs linked. `tools/tests`
**1439 passed, 10 skipped, 85 subtests, 0 failed** (`-n 16 --dist worksteal`,
161 s). Installed and hash-verified against the build output; the new
diagnostic strings are present in the shipped binary.

What this does NOT verify: that the install succeeds in a live session, or
that forcing the perks changes drain/stamina/run-speed in a raid. Every other
conjunct was measured passing (`fields_missing=[]`, `p0` VALUETYPE, `ret`
CLASS, `build=ok`), so the startup attempt should now hook both getters — but
the log line proving it, and the in-raid effect, are the user's open checks.

### 0.104 The rigged Labs LEDX is refused by name, and a negative control had been passing on unmutated source (2026-11-14)

The census recorded in `tools/handoff_honeypot_loot_oob.md` proved from authored
server data that one loose-loot spawn is bait: a LEDX at
`(-164.019, -27.768002, -342.966)`, 24 m below the Labs floor, repeated **15
times in a 20-entry uniform-weight group** — P(void) = 75%, corroborated by the
collapsed item weight 345/447 = 77.2%. Over 36,454 points in 19 locations it is
the only coordinate the intent signal fires on.

The geometric probe cannot be the mechanism for it, and that is the whole reason
this entry exists. `playable_bounds.h`'s inside-geometry half needs a collider
**at** the point; a trap in empty space overlaps nothing, so `OverlapSphere`
returns nothing and the probe answers "reachable". Its bounds half needs
`GlobalColliderBoundsZone` to resolve. And the probe is **debug-only** at the ESP
call site, because it costs a managed call per item. A coordinate we already know
needs none of that, so `module/honeypot_spawns.h` is pure arithmetic over
`<string>` and runs in the **default build**. The radius is **0.5 m**, half the
measured empty margin: all 273 authored positions within 1.0 m of the void
coordinate are exactly it, on a LEDX spawn point, in a Labs variant — so no map
key is needed either.

It is marked the way `dev_items.h` marks dev loot: an evidence table, a pure
predicate, and a refusal asked **before** the filter at every site that acts on
the answer. The loot ESP skips it right after the position read and before the
distance gate, logged once per raid. The teleporter refuses it in
`loot_item_matches` **before the `filter == 0` short-circuit** — the placement is
the lesson already recorded at the dev gate in that same function, where a gate
below the short-circuit protected every filter *except* "All loot", the one most
likely to be pressed. Both preview loops refuse it too, so the card cannot
promise what the button leaves on the ground. Refusals are counted and named
`rigged-spawn-refused`, because a gate that answers before the predicate runs is
otherwise indistinguishable from "did not match".

`is_candidate(template_id)` is a **cost pre-filter, not the verdict**. The trap
*is* a LEDX and LEDX is real loot, so promoting the template test to the refusal
would hide every genuine LEDX on Labs. Only `at()` decides, and the harness case
pins the five real shelf coordinates from the same authored group against it,
plus the void's XZ at floor height — the assertion that fails if depth is ever
dropped from the comparison. The container path passes no `loot_obj` and is
inert: an item in a crate has no world position of its own.

**The part worth remembering is a checker that could not fail.** Adding a gate
between the ghost gate and the filter-0 return invalidated
`test_loot_teleport_ghost_gate.py`'s negative control, which spelled a literal
anchor — "ghost gate immediately followed by `filter == 0`". The anchor matched
nothing, `str.replace` returned the source unchanged, and the control asserted
`False` against a *clean* tree. It went red only because the assertion happened
to be `assertFalse`; had the mutation been the positive direction it would have
stayed green forever. The control now cuts the gate block out of the
brace-matched body, re-inserts it after the short-circuit, and asserts twice that
it changed something. This is the project's own rule catching the project's own
test.

Verified: full `Prod|x64` CMake/Ninja build and link, slot `opencode`, 21 steps,
**exit 0, 0 errors, 0 warnings**; all three DLLs linked
(`TarkovAddons.dll`, `TarkovLauncherBypass.dll`, `vk_swiftshader.dll`). No
first-party source postdates the DLL, and both new log strings are present in the
shipped binary. `tools/tests` **1410 passed, 12 skipped, 85 subtests, 0 failed**
(`-n 16 --dist worksteal`, 152 s). `tools/harness/run_windows.bat` **exit 0, 45
cases, 0 `[FAIL]`**, the new `test_honeypot_spawns` case 25 assertions / 0 failed
— owed because the case compiles the shipped header standalone. Scope map
re-derived: 1422 tests, 462 files, 0 first-party sources unnamed, `check` clean.
The first-party scale moved to 257 / 242 files, 570,055 / 569,544 tokens, fully
attributable (+186 the header, +295 across the four files that ask it).

What this does NOT verify: a live raid. The table is proved against authored
data, not against the game. A Labs run should show `loot ESP: skipped a known
rigged spawn at (-164.019, -27.768, -342.966)` once, no LEDX row at that position,
and a teleport press that leaves it on the ground. Until that log exists this is
build- and suite-verified, not raid-verified.

### 0.103 The Seasonal Perks card never installed: the gate demanded a type an enum never has (2026-11-13)

The card had been dead since the byte-ABI fix landed. `valid_getter` refused to
hook `PerkRuntimeState.GetNumericValue` / `GetBoolValue` unless
`parameters[0]->type == IL2CPP_TYPE_U1`, but the parameter is the
`EPerkRuntimeStatId` **enum**, and an enum's metadata signature type is
`IL2CPP_TYPE_VALUETYPE`, never `U1` — the `uint8_t` is the codegen lowering (the
ABI), not the signature type. So the gate was false on every read, the card
logged "the perk type set did not resolve" and did nothing, while the contract
test stayed green because it asserted the `U1` spelling was present. Eight WARN
lines in one day's log were the card refusing to install in every session.

The gate now accepts `VALUETYPE` and reads the one-byte guarantee off the enum
**class** (`enumtype && actualSize == 1`), resolved and force-size-inited in
`init()`. This is the same shape `playable_bounds.h` already uses for its
`Vector3` parameter. The contract rule and its negative control were corrected
to demand `VALUETYPE` + the class-width check and to reject a helper that still
spells `U1`; the control reverts exactly that defect and only that rule fires.
`test_seasonal_perks_contract.py` passes (3 source rules + the compiled ABI
probe).

Verified: full `Prod|x64` CMake build and link, exit 0, 0 errors and 0 warnings
in the rebuilt translation units (including `SeasonalPerksModule.cpp`); all
three DLLs linked. `tools/tests` 1393 passed, 10 skipped, 82 subtests, 0 failed;
`tools/harness/run_windows.bat` 44 cases, exit 0.

What this does NOT verify: the live perk readout in a raid. The 16 season-one
personal modifiers are client statistics and can be forced locally; the
server-authoritative half (Lucky/Unlucky, XP, craft, insurance, flea, trader
prices, skill levels, container grants) still cannot, by design.

### 0.89 Quest items can be discarded, and the game still asks first (2026-11-13)

`BaseItemContextInteractions.CanDiscard` refuses any item whose
`Template.IsUnremovable` is set, so a duplicate or unwanted quest item could not
be removed at all.

The new **Allow Quest Item Discard** toggle (default off) hooks `CanDiscard`:
non-container items skip the flag block, and the game's own `ThrowItem` still asks
"Are you sure you want to destroy {0}?" before destroying anything. The gate is a
UI-layer hook, not an `InventoryLogic` change, so the confirmation is the game's
and this path cannot skip it. Containers keep the original contents check, so a
backpack holding quest items stays protected.

Both i18n keys are present in all 19 locales. The toggle is off by default: this
removes a protection, so it is opt-in rather than a behaviour everyone gets.

### 0.90 "Out of bounds" is the game's border volume now, and the probes before it were dead (2026-11-12)

The honeypot investigation (`tools/handoff_honeypot_loot_oob.md`) established that
pick-up validation is POSITIONAL: there is no per-item honeypot flag, so the only
client signal is where the item is. Several probes were shipped against that in
two days. The ground probe and the line-of-sight probe were both the wrong shape,
and both were dead anyway.

* `NavMesh.SamplePosition` at the item flagged loot on high shelves and
  containers: the walkable floor is tens of metres below, outside the sample's
  vertical reach. Its `inside_geometry` half was no better — loot positions sit at
  the surface, where `Collider.ClosestPoint` returns distance ~0 for "resting on"
  exactly as for "buried in", so it flagged essentially every loose item and was
  dropped.
* The replacement downward `Physics.Raycast` used
  `GameWorld._lootMaskObstruction`, which is HighPolyCollider +
  TransparentCollider — the loot LINE-OF-SIGHT mask, and it deliberately omits
  terrain. It hit no floor, so the 2026-11-12 raid flagged corpses, shelf stock
  and container contents alike. Moved to
  `LayersMaskController.HighPolyWithTerrainMaskAI`, the mask the AI's own 2 m
  ground ray uses. `QueryTriggerInteraction.Ignore` is 1, not 0; with UseGlobal the
  cast would honour `Physics.queriesHitTriggers` and could report a trigger zone
  beneath an item as a supporting surface.
* A second probe added `Physics.Linecast` from the player to the item against that
  same loot mask — the cast the server's `ItemOwnerCandidateWallHackError`
  enforces — to catch an item sealed behind a wall, which "ground below" cannot
  see.

Then the measurement that ended both: build `6AF5EC5E` scanned **399,432 items
over three raids and cast zero rays**. `HighPolyWithTerrainMaskAI` resolves to
`0x84001800`, whose bit 31 makes it negative as `int32`, so the `mask < 0`
"unresolved" sentinel rejected a correctly resolved mask and returned "has ground"
for every item. `g_los_mask` carried the identical defect. The success latch never
engaged either, so every item re-resolved the symbols.

And even working, both were the wrong question. A loose item is a rigidbody: one
over a void falls, so "ground below" is true of ordinary shelf loot and of
out-of-bounds loot alike. A line-of-sight cast from the player's current position
is a fact about the player, not the item — it flips as they walk. It is what the
server gates a pick-up on at pick-up time, which is a different question.

`module/playable_bounds.h` replaces both with the game's own border volume:
`BorderZone.IsInTriggerZone(Vector3) -> bool` over `GameWorld.BorderZones`,
collected once per raid. That is the trigger the game shoots a player for
entering, so "out of bounds" keeps one definition — the game's. Static, per-raid,
player-independent, and no `LayerMask` is resolved, so the sentinel defect cannot
recur. The signature was measured from `global-metadata.dat` v31 of build
1.3.0.1.48558 with the new offline reader `tools/il2cpp_metadata.py` — one
parameter whose typeIndex equals `Physics.Raycast`'s `origin`, returning the
typeIndex of `IPhysicsTrigger.get_enabled` — not assumed from a name. The
walkable-hull and minimap-bounds routes are not available on this build:
`NavMesh.CalculateTriangulation` and `Shader.GetGlobalVector` are both stripped
from the metadata.

The scan is debug-gated and once per item per raid, and it now logs that it ran:
`loot-oob: scan armed (zones=N, ready=1)` on the first item, a per-raid count at the
raid transition, and probe/hit counters that increment BEFORE the managed call. A
clean raid is "ran and found nothing", not "never armed" — the ambiguity that hid
the dead raycast for three raids.

Not yet confirmed against a live honeypot. The probe is a positional label, and
the raid that would falsify it is one where a flagged item turns out to be
pickable.

### 0.91 The hideout probe memo was keyed by pointer, so one region paid 30 VirtualQuerys (2026-11-12)

One refresh pass measured **30.4 ms p50 across 211 passes** in the 2026-11-12 log,
97% of it addressability probes: 30 probes for 27 `AreaInfo` objects, 31 for the
productions, 78 for the live sweep, at ~130-280 µs each. The memo behind those
reads was keyed by the exact pointer it had been asked about, so every object in
one region paid its own `VirtualQuery` even though that region's end answers all
of them.

The memo now keys by the containing region (`hideout_probe::region_index`). The
lookup policy lives in a new dependency-free header, `module/hideout_probe_index.h`,
so `tools/harness/test_hideout_probe_index.cpp` compiles the shipped code and
drives it with a fake memory map: 28 assertions over the region boundary, a failed
probe that must cover only its own address, the cap, and a malformed oracle answer.
Negative control run: with the containment test replaced by an exact-pointer
comparison the case reports "FAIL three pointers in one region cost ONE oracle
call" and exits 1.

The resets and the walk lifetime are unchanged; the oracle is the same
`VirtualQuery` and still feeds the probe counters. The summary line's
areas/prod/sweep counts are the acceptance test on the next hideout log — baseline
30/31/78. One new portable harness case.

### 0.92 Look-to-unlock reaches card readers, which are triggers on Interactive (2026-11-12)

A `CardReader` unlock is a `TriggersEmitter.Emit(triggerId, raidId)` fan-out, not a
`DoorState` write, so the existing Locked→Shut path never touched what a card
reader reveals. With `bypass_interaction_check` on and the crosshair resting on a
reader, each grant trigger from `_keyMap` is now emitted once per raid through the
local/server emitter; client-authoritative emitters are skipped.

Getting the crosshair onto the reader took two more steps. The L2b raycast reused
the ESP's AI-vision mask plus `QueryTriggerInteraction.Ignore`, and a reader's
interaction collider sits on `LayersMaskController.InteractiveLayer` and IS a
trigger — so it was never hit. The cast now ORs the Interactive mask into the
occlusion mask and uses `QueryTriggerInteraction.Collide`, so interactables are
reached while walls still occlude.

The emit is deduped before resolution rather than after, so a client-authoritative
emitter is reported once instead of on every 150 ms throttle tick, and both the
skip and the emit count are INFO — visible without the Debug Log toggle. Each hit
also names the concrete WIO class, because a keycard object may be a `KeycardDoor`
(a `Door` subclass) rather than a `CardReader`, and the previous session's log
showed zero reader activity without saying which.

Whether a real keycard door opens in a raid is still the open question; the
logging exists to answer it.

### 0.93 The loot teleporter's merge kept its carrier after the carrier filled (2026-11-09 → 2026-11-12)

Three separate ways the fold left items in separate stacks, all found from raid
logs rather than from reading:

* **The loose carrier was fixed at the group's first stack.** The game's `Merge`
  is all-or-nothing, so once that stack reached `StackMaxSize` every remaining
  stack was refused — the "rest of the items go into separate stacks" report. The
  container pass already rotated and `fold_thrown_piles` already tried every
  candidate; the loose path was the odd one out. A refused stack now becomes the
  next carrier, and `loot_batch_carrier_cursor_` carries it across the ~3 ms/frame
  budget stops so a mid-group resume does not fold back into the full head.
* **The container fold only targeted piles already on the ground.** The
  2026-11-09 raid threw 71 rouble piles of 5k-13k into a 996989/1000000 pile and
  left them as 71 separate stacks until a second press merged 69. A pile no
  candidate will take now becomes the next carrier for its template,
  newest-with-room first, and the fold no longer requires loose loot to exist.
  `fold-refused` now means "stayed as its own pile" and names the pile that
  actually refused. The place-phase skip counters also reset per press: they were
  raid-scoped, so later reports printed "skipped 70/merged 0" on presses that
  skipped nothing.
* **Every non-stackable template was offered to `Merge` anyway.** A pile of 1 can
  never enter a pile of 1/1, so each one bought a refused merge and an INFO line.
  The 2026-11-12 log is **1891 of those lines and nothing else** from that pass.
  `fold_thrown_piles` now reads the thrown item's `StackMaxSize` and skips the pile
  before the candidate walk — and before it can become a carrier, since a pile
  that cannot grow cannot receive either. The skip is silent because the container
  pass already reports the same piles as "nonstackable-individually", so the count
  is not lost.

Teleported items also stopped falling. Container items thrown through
`GameWorld.ThrowItem` get a dynamic rigidbody with gravity, so they dropped to the
floor below the ring; loose/quest items moved by `transform_set_pos` were left to
whatever body state they happened to be in. Both paths now call the shared
`loot_physics::freeze`, so an item stays at the ring's chosen ±height — the
teleporter's contract.

Each has a case in `tools/tests/test_loot_stack_merge.py` that is red on the old
code: `test_loose_full_carrier_rotates_to_fold_the_tail` and
`test_loose_carrier_rotation_survives_budget_resumption` for the loose path,
`test_fold_rotation_uses_a_refused_pile_as_the_next_carrier` and
`test_fold_rotation_prefers_the_newest_carrier_with_room` for the container path,
and `test_fold_skips_a_template_that_does_not_stack`, which puts an ammo stack
(max 60) beside a rifle pile (max 1) in one call and requires the ammo to fold
while the rifle is never offered.

### 0.94 A harness case had been red for eight days, and the suite was hiding a real defect (2026-11-10 → 2026-11-12)

`test_print_capture_policy` had been red since 2026-11-02: `d5f645534` made the
frame walk fatal-only and did not touch the case, which still asserted
`walked == true` and `nframes > 0` for a ROUTINE `0xE06D7363` — the one thing that
change exists to stop. Two green halves hid it: the commit's verification was
scoped pytest, and pytest does not run the harness. The case now asserts the
policy that ships in both directions (a routine throw is not walked and collects
no frames; the same throw marked FATAL is, on the same stack), because the fatal
half alone would pass under either rule. Negative control run: restoring
`want_frames = true` turns exactly four assertions red, and `crash_probe.h` is
byte-identical to HEAD afterwards.

The `eft_api.h` split cost two more cases their `linalg::mat4` stubs: the umbrella
stopped re-exporting `eft_camera.h`, which was the only path pulling
`optics_lens_pipeline.h → linalg.h` into the wild-spawn cases, so the stubs
referenced an undeclared type (C2653). Nothing in the remaining include chain
constructs a `mat4`, so the stubs are gone.

The Windows suite then went green for a reason worth recording: four families were
red because later code moved under them, not because the checks were wrong — the
camera/memory readers asserted symbols the umbrella no longer re-exports, the
loot-merge probe needed a boundary stub for `loot_physics::freeze`, and the
linker-fold figures moved with the new build. The fourth was a real defect the
world-cache checker caught: **`DoorsModule` cached the main player as a raw managed
pointer with no world-edge drop.** `application_update` now nulls it on
`!is_in_raid`.

### 0.95 Exfil and transit teleports land inside the zone, on solid ground (2026-11-11)

Both the Map Selector's "Teleport to Extract/Transit" and the big-map click
teleported to the trigger's transform origin — the centre of the exfil/transit
zone, which can sit outside the playable bounds, in the air or underground.

The trigger collider's world footprint is now captured at scan time and the
landing point is a random navmesh-snapped point inside it, falling back to the
legacy placement when no point snaps. The pure half (`teleport_area.h`) is
harness-tested; the game half (`teleport_area_game.h`) reads `Collider.get_bounds`
through the correct value-type-return ABI — hidden result buffer in RCX, `this` in
RDX, the `docs/IL2CPP_NAME_RESOLUTION.md` §1 trap — and snaps candidates through
the existing `WorldModule::resolve_ground_destination` probe.

Two MSVC breaks from this change were fixed in a follow-up: `ground_probe` is a
global-scope enum declared in `WorldModule.h`, not a member of `WorldModule`
(C3083/C2039/C2065), and the transits draw loop still structured-bound only
`[name, pos3d]` after `transit` gained a third member (C3448).

`setup_target_location`, which has no call site — the post-call step in
`hk_transit` was abandoned as too late — dereferenced `controller->klass` and
`transit_point->klass` unguarded. It is guarded rather than deleted because the
body documents what that step used to do. A latent fault, not a live one. The same
commit fixed `eft_memory.h`'s memo report, which still told an operator "256 slots
too small" after the table moved to 4096; it now prints `kProbeRegionSlots`.

### 0.96 Fly Hack is Noclip, and it moves where the camera looks (2026-11-11)

Fly mode extended the jump state to float up and down. It now moves the player
coordinate directly with WASD relative to the camera's forward/right, in full 3D,
plus the existing Space/Ctrl vertical. The character is held standing in place
(`FreefallTime` 0, `IsGrounded` true) even out of bounds, so geometry is ignored
and there is no falling pose.

The label followed the behaviour: **Noclip** in `en.json` and in all 18
non-English locales — kept as a loanword in Latin scripts (the same convention as
Aimbot), transliterated for jp/kr/ru/sr and translated for zh, with the
Speed/Up/Down qualifiers reused from each locale's existing wording. The config
keys are unchanged (`fly_hack_cb`, `fly_speed_itm`, `fly_up_act`, `fly_down_act`,
`hk_fly_hack_act`), so existing settings and keybinds survive the rename.

### 0.97 A world drop spawned through geometry, and the pool said "ready" before it had built anything (2026-11-10 → 2026-11-11)

**The drop position.** `world_drop_position` flattens forward to XZ and snaps the
"in front of me" point onto the navmesh, reusing
`WorldModule::resolve_ground_destination`; with no standable ground it falls back
to the player's feet. A new **Apply physics** checkbox (default on) decides what
happens next: off freezes the thrown `LootItem` through the shared
`loot_physics::freeze` so it hangs exactly where placed instead of falling.

**An entry in `PoolsDictionary` is not a pool.** `AddToken` creates the
`AssetPoolData` — and its `TaskCompletionSource` — before `InitAndFillPools` has
made a single object, so `pool_ready()` said "ready" while the build was still
running and a throw was allowed against an unbuilt pool. Readiness is now
`AssetPoolData.Source.Task.Status == RanToCompletion` (`module/asset_pool_state.h`),
including the parent-chain walk `Task<T>` needs for `get_Status`; a resolver miss
reads Unknown and fails closed.

**The create-into-gear branch prepared nothing**, so the game's own later discard
of that item took `InstantiateWithoutPool` — whose object never gets a bound
collider (`LootItem._boundCollider` is assigned only in `OnCreatePoolRoleModel`,
and `CreateLootWithRigidbody` skips `SetupBoundingCollider` on an empty collider
list) — and the entity fell through the floor. It now asks for the root bundle,
the pool and every slotted mod's bundle, without waiting, because the item already
exists by then.

**Two cache defects in the same pass.** `pool_loader`'s once-per-template dedup
never worked: `already_asked` and `mark_asked` each owned a SEPARATE function-local
set, so every click asked again. Shared now, and the ask is recorded at `AddToken`
rather than on entry, so a failure above that line is still retriable instead of
becoming a 20-second wait. And the set is keyed by `ResourceKey` OBJECT, so a
path-only key answered template B with template A's ask — B's pool was never
requested and its caller waited the full 20 s for a build that had never started.
The key is now bundle path AND resource key: over-distinguishing only costs a
repeat ask, which is the pre-existing behaviour, while conflating loses the drop.

`module/drop_collision_probe.h` hooks `GameWorld.ThrowItem` — the one funnel for
our drops and the inventory's own discard — and logs the entity's colliders,
`_boundCollider`, rigidbody flags and pool task status: WARN when there is no solid
collider, DEBUG otherwise, both capped, silent unless the Debug Log module is on.
`tools/harness/test_asset_pool_state.cpp` pins the `TaskStatus` values and the
ready/failed mapping, with a negative control for the "entry exists" rule.

### 0.98 Skeleton occlusion now uses the mask the AI actually casts with (2026-11-11)

`try_get_occlusion_layer_mask` resolves and prefers
`LayersMaskController.HighPolyWithTerrainMaskAI` — the mask the NPC AI's
`LookSensor`/`EnemyPartVision` casts with — over the hand-union'd 13-field mask,
which mixed audio-occlusion masks (`SoundOcclusionUtils`) and generic collision
layers (interactive/loot/player-static) into a sight check. The old union remains
as a fallback, and the vis-breakdown line reports `ai=<mask>/resolved=1`.

The identity was then confirmed rather than inferred, from IsilDump of build
1.3.0.1.48558: `LookSensor.Init` does not assign `Mask`, `SetLookThroughGrass`
does — `HighPolyWithTerrainMaskAI` when not looking through grass,
`HighPolyWithTerrainMask` when it is — and `LayersMaskController..cctor` builds it
from `NameToLayer`, not a hardcoded immediate. `DoCastAndCacheObstacles` makes ONE
forward `UnityEngine.Physics.Linecast`, which is the primitive the mod already
uses, so the deferred swap to `LinecastInBothSides` is cancelled. Two-way LOS was
falsified: `EnemyPartVision` has only `BotToTargetHit`, and the two-hit
`PartLineOfSightCheckResult` is a separate result class.

### 0.99 Every module wrote four empty overrides because the base class made them (2026-11-11)

`draw_overlay`, `application_update()`, `gameworld_update()` and `init()` were pure
virtual, so every module had to write all four even when it used none —
`map_icf.py` measured ~99 empty overrides. They are now defaulted no-ops, and
`tools/remove_empty_overrides.py` (byte-preserving, dry-run plus an exclude set)
removed **87** of them, declarations included. Three modules were excluded while
other sessions held their files and were cleared once that work landed;
`WorldModule::init` was the last.

The same pass took four of six findings from `docs/CODE_QUALITY_2026-11-11.md`:
`ModuleManager`'s registry is `std::vector<Module*>` rather than
`std::vector<PVOID>` (six `static_cast` sites gone, `init()` no longer const-casts
`this`); 12 modules changed `class X : Module` to `class X : public Module`,
because `class` defaults to private inheritance and the old `void*` registry was
silently papering over it — `module<T>()` now `static_assert`s the public base;
and the dead `SelectValue::get_options()` and the `to_string(int/float)` wrappers
that only forwarded to `std::to_string` are gone. The two structural findings are
deferred, with reasons, in that document.

That last removal took a live signature with it: `SelectValue::from_string` became
`std::string` in the .cpp while the header still declared `int`, and both the body
(`return -1` / `return parsed`) and the caller (`value_` is int) want int.
Restored.

### 0.100 Seasonal perks read the stat id from bits the caller never wrote (2026-11-10)

`EPerkRuntimeStatId` is byte-backed, so `GetNumericValue`/`GetBoolValue` take a
`uint8_t` and the game's callers set only DL. The detours were declared with an
`int` parameter, so the id was read from bits the caller never wrote, `id >= 22`
fired, and every checked perk was skipped — while the card went on printing the
values it intended to write. Both detours now take `std::uint8_t`, and the install
gate refuses a stat-id parameter that is not one byte wide.

Writing the entries alone was not enough. `Physical.OnPerksChanged` copies stats
7/21 into `Stamina.ConsumptionMultiplier`, dirties the capacity `Compute<float>`
objects and re-caches the run-speed curve, all during the notification. So a check
change now runs the game's `BuildAggregateState` with the hooks suppressed, writes
the checked statistics, then raises `PerkManager.OnChanged` through the delegate
the way `PerkManager.Refresh` does. The readout prints each entry's actual `Value`
and marks a row "applied locally" only when that value is the checked set's
target.

Live-raid behaviour is still unconfirmed.

### 0.101 `eft_api.h` was three concerns in 10,150 lines (2026-11-10 → 2026-11-11)

The cost showed up as review friction rather than compile time: a change to camera
projection and a change to the `VirtualQuery` probe landed in the same file and the
same diff. The build time was measured (105.9 s partial rebuild) and is not the
claim.

`module/eft_camera.h` (1737 code lines) takes the camera/projection helpers and
`module/eft_memory.h` (162) the addressability probe, its region memo and the probe
accounting. Both keep `namespace eft_api`, and `eft_api.h` stays the umbrella: it
includes the two at FILE scope and reopens the namespace, so no `eft_api::` caller
changed and no call site gained an include. The follow-up removed the umbrella's
re-export of `eft_camera.h` altogether — a comment-stripped scan showed `eft_api.h`
uses no symbol from it — and gave the four files that do use the camera helpers a
direct include. `eft_memory.h` stays in the umbrella: it calls
`is_readable_address_cached` at ~25 sites and `maybe_report_probe_memo`.

One signature moved with a change: `is_readable_address_cached`'s `size = 8`
default was on a forward declaration in the umbrella, so the extracted header
could not be called with one argument, and a TU that included it BEFORE the
umbrella met a second default argument (C2572). The default now lives on the
definition in `eft_memory.h` and the declaration is gone.

Proved rather than asserted: a line-level comparison against `HEAD:eft_api.h` with
comments stripped shows all 1737 camera lines and 162 memory lines verbatim, the
only differences being the self-includes and that one signature;
`tools/tests/test_memory_helpers_extract.py` compiles the REAL header in three
translation units (header-only, umbrella-only, memory-first) and calls it with one
argument from the header-only one, with negative controls for re-declaring the
default (C2572) and for dropping it (C2660 in all three TUs).

### 0.102 Three ESP layers rebuilt every frame, and the big map's two switches were one value (2026-11-09)

`gameworld_update` runs once per `GameWorld.Update` and rebuilt extracts, switches
and transits on every call. Their SET is fixed for the raid and only their STATE
moves, on a scale of seconds:

* **extracts** — the scan resolves the points, then re-ran
  `refresh_exfil_eligibility` and a label-parts rebuild per point, plus a
  `FindObjectOfType` for the raid clock. Now a 1 s tick.
* **switches** — the scene scan is once per location, but the rebuild read
  `unity::get_name` and the transform per switch per frame. The set (object, name,
  position) is cached with the scan; only `is_on` is read, on a 1 s tick.
* **transits** — the list does not move at all (the +60 s rule enables, it does not
  spawn), so a 2 s tick replaces the per-frame dictionary walk and name lookup.

A skipped layer now HOLDS its last snapshot instead of publishing an empty vector:
the unconditional publish blanked and reallocated every disabled layer, every
frame. Same for players/grenades/tripwires/skeletons, whose consumers already gate
on their own switches. `tools/tests/test_layer_refresh_cadence.py` pins the clocks,
the name-read split and every guarded publish, with negative controls; its
`code_only()` is a state machine, because the alternation used elsewhere treats an
apostrophe in prose as a char literal and swallows hundreds of lines of real code.

The big map's "Extracts & Transits" checkbox, both legend rows and both draw loops
were one value (`show_exfils`), so the switch could not tell the two layers apart
and `need_transits` was chained to `need_exfils`. There are now two checkboxes
(`big_map_extracts_cb` / `big_map_transits_cb`) in all 19 locales, two legend rows
and two draw layers with their own counts. Three more fixes rode along:
`EspModule::is_active()` includes the radar and big-map masters, because they draw
this module's snapshots and turning every ESP toggle off left both maps empty; the
view cone is no longer applied to the published player store (the radar and big map
are not the camera) and stays on the skeleton gate and the two ESP draw loops; and
seguisym is merged into the UI and HUD faces, because Inter has no U+25C8/U+25C9
and both markers rendered as '?'. The transit scan also skips an invalid point, a
null GameObject or a null transform instead of dereferencing them.

fix(aimbot): the wall check traced its ray from a HALF-SECOND-OLD muzzle

The aim marker needed nothing -- it is drawn at `aim.target`, the target's own
position, and never touches the fireport. The wall check did need it.

`try_get_visibility_origin` with `fireport_first` takes the shooter's muzzle as
the origin, and the muzzle came from a cache with a 500 ms TTL. The wall check
traces a ray from that origin to the target's bone and reads CLEAR or BLOCKED
off it -- so with a shooter moving, the ray started metres from where the
bullet would actually leave, and the verdict was read off a ray from the wrong
place. The 2026-10-21 log measured the shooter's own muzzle moving 4-5 m per
250 ms (a speed hack, so not what an ordinary raid looks like, but the stale
origin is speed x TTL, and even unhacked that is three metres at a sprint).

`try_get_fireport_position` now takes how old a cached muzzle is still allowed
to be, which is the parameter change this file's own note called "strictly
better and is the real fix". The aimbot's wall check asks for zero -- as old as
zero, i.e. a fresh read -- and the shot hook's fallback asks for the same,
once per shot.

THE FRESH READ IS GATED ON A HEALTHY RIG, and that is the safety argument.
The read is bimodal: ~1 us with a populated rig and ~40 ms with an unpopulated
one, which is the loading screen. So the request is honoured only while
`has_rig`, and the cached value stands when the rig is broken -- which is what
the cache was for. The 2026-10-21 log measured the read at ~1 us with zero slow
calls over a ten-minute raid, so the fresh read is ~60 us a second.

The ESP's call keeps the cached muzzle: it is on the render thread, the cache
is thread-local, and the render thread's read rate does not change.

Verified: four new checks in tools/tests/test_aimbot_shot_origin.py, three of
them negative controls -- a cached wall-check origin, an ungated fresh read,
and an ESP that starts asking for fresh ones are each caught.
Build-verified: full Prod|x64, exit 0, 0 errors, 0 warnings.


### 0.88 The shot was solved from the muzzle, and the bullet starts at the camera (2026-11-08)

`InitiateShot` carries two positions 0.3-0.5 m apart: `shot_position`, which
`Shot.Init` uses as the bullet's start, and `fireport_position`, the muzzle the
tracer and the shot report use. The hook re-solved the trajectory from the
fireport, so every shot was aimed along a line parallel to the right one and
offset by the perpendicular part of that difference -- 0.1-0.25 m. At head
height that is the width of a head.

The 2026-11-07 log is what named it. Of 794 traced shots, 117 landed more than
a metre from the aim point; 113 of those had the target within 0.25 m of the
aim ray, and 41 of the 46 that stopped on geometry had gone 2-30 m PAST the
target. A ray that passes beside a head and hits the wall behind is not a
ballistics error -- `model_dy` was 0.01 m and `impact_model_dy` 0.001 m, so the
solver and the game agreed to a centimetre.

Which argument is the origin was settled from the same log: the game's own time
of flight equals the model integrated from `shot_position` to 0.000 ms over 461
shots at 5-15 m. A fireport start would make the model 0.4/v = 0.4-0.6 ms long,
4-6x the printed resolution.

The shot hook now solves and aims from `shot_position`, and the per-shot line
keeps printing both points so the offset stays measurable. The fresh fireport
read the direction used to need is gone with it -- one managed call less per
shot.

Verified: two checks in tools/tests/test_aimbot_shot_origin.py, each with a
negative control that puts the fireport back (the solve muzzle and the fallback
direction).
Build-verified: full Prod|x64 (CMake/Ninja, slot `aimbot_origin`), exit 0, 0
errors; the warnings are the pre-existing vendored/Bypass ones, none from this
change.


### 0.87 The menu window could still be dragged, and its resize grip still sat in a margin (2026-11-08)

The menu is a fixed, full-screen surface now, and the last step of that move
left both user handles behind.

**The header still moved.** `Begin` carried `NoCollapse | NoScrollbar` and
nothing else; the window was held in place by an on-screen clamp that rewrote
its position at the end of the frame. So a title-bar drag moved the window
during the frame and the clamp pulled it back on the next one -- the "it moves
and then returns" report. `ImGuiWindowFlags_NoMove` is the flag that takes the
drag away; the clamp was doing the pinning and is gone.

**The grip and the right margin were three separate things.**

* `menu.cpp` drew its own three diagonal strokes at the window's bottom-right
  corner. That is the visible handle.
* `menu.h` zeroed `ImGuiCol_ResizeGrip{,Hovered,Active}` in both style blocks,
  so ImGui's own wedge would be invisible *under* those strokes. The hack only
  made sense while the custom handle existed; it is removed, so a future
  resizable window gets ImGui's normal grip instead of an invisible one.
* `SetNextWindowSizeConstraints` capped the window at `1920x1080 * sf`, not at
  the display. On a display that is not exactly 16:9 (or at a menu zoom below
  1) the maximised window stopped short and left the uncovered strip on the
  right -- and the maximised size was only applied when `sf` changed, with the
  size otherwise restored from the `MENU:` records under `ImGuiCond_Once`.

The window is now positioned at (0,0) and sized to `io.DisplaySize` with
`ImGuiCond_Always` on every frame, and `Begin` carries `NoMove | NoResize`.
`Always` rather than `Once` matters: the display size changes with the game's
resolution, and a stale size is the same strip by another route.

**The saved-size store is gone with the resize.** `menu_window_state.h`, its
harness case (`test_menu_window.cpp`) and its pytest file
(`test_menu_window_state.py`) are deleted, and `ConfigModule` no longer writes
or reads the `MENU:width` / `MENU:height` records: a fixed full-screen window
has no size to remember, and a config knob nothing reads is worse than no knob.
Existing configs that still carry the keys load unchanged -- the reader ignores
keys it has no value for.

Verified: `tools/tests/test_menu_fullscreen.py` pins all five properties (NoMove,
NoResize, the per-frame display pin, no constraints, no grip or grip-colour
hack) and carries six negative controls, each planting the old behaviour in
the real source and asserting the same check goes red and names it.
Full suite: 1352 passed, 10 skipped, 74 subtests, 0 failed (Windows,
2026-11-08, `pytest -n 16 --dist worksteal`). Harness:
`tools\harness\run_windows.bat` built and ran all 41 cases, 40 of them pass;
`print_capture_policy` fails the two assertions that a C++ throw's stack is
walked -- it compiles `util/crash_probe.h` and its own test file, neither of
which this change touches, so it is a pre-existing environment failure, not a
regression here. Build-verified: full Prod|x64 build **and link**, exit 0,
0 errors, 0 first-party warnings (the 135 emitted are SDK and vendored-header
noise plus the two documented `TarkovLauncherBypass` ones).


"Grenade Hider" turned `Renderer.enabled` off on live grenades, and its own
comment said that was enough because "the AI's reaction to a grenade is a
visibility check". It is not, and the report -- an invisible grenade the bots
still ran from -- was the proof.

`EFT.Grenade.GetVisibilityCheckerForObserved` has one caller in the dump,
`ObservedGrenade.GetVisibilityChecker` (the networked copy of another player's
grenade), and its job is network culling. No bot code reads a renderer. The AI
is TOLD about a throw instead:

    GlobalEventDispatcher.ThrowGrenade -> BotsController.OnGrenadeThrow
      -> AIGrenadeHelper.ResultTarget / CheckThreePoints (predicted impact)
      -> BotBewareGrenade.AddGrenadeDanger(danger, grenade), per bot in range
      -> RUN_AWAY / ADD_GRENADE_AS_DANGER (65 m) -> GrenadeDangerPoint

so the mesh is not one of the four things the bot is handed (grenade,
position, force, mass), and hiding it changed nothing about the reaction.

**THE FIX IS THE LAST LINK, NOT THE MESH.** The hider now also hooks
`BotBewareGrenade.AddGrenadeDanger` and drops the call for the player's own
grenades while the toggle is on. The hook's ABI was measured rather than
assumed: the raw disassembly at `BotsController.txt:12665` passes the 12-byte
`Vector3` BY REFERENCE (`lea rdx,[rsp+70h]`), the grenade in `r8`, and a null
`MethodInfo*` in `r9` -- and the callee's prologue reads exactly those three.
The ISIL annotation for the same call says "grenade @ rdx" and is wrong.

The scope is the raid-id comparison the other grenade knobs already use; an
unidentifiable grenade is relayed unchanged. The renderer walk is unchanged and
still world-scoped -- it is now the visual half of a two-part knob.

Verified: four new checks in `tools/tests/test_grenade_knobs.py` -- the hook is
installed, it mutes only the player's grenades, it mutes BEFORE the relay, it
forwards the caller's arguments unchanged, and the toggle is published -- with
five negative controls. Build-verified: full Prod|x64, exit 0, 0 errors, 0
warnings.

### 0.85 The menu background PNG was 1.9 MB nobody read (2026-10-29)

`bb234565b` made the menu opaque panels. That commit deleted
`ensure_menu_background_texture()` -- the only code that ever read the
`TarkovAddons Reloaded Background.png` fallback chain or `RCDATA 101` -- and left
the image itself in the tree, the resource script, the post-build copy, the CMake
copy script and the deploy inventory. This removes it from all five.

What it cost while it sat there: **three tracked copies** of the same 1.9 MB file
(`Images/`, `TarkovAddons/`, `TarkovAddons/assets/`), 1.9 MB of `.rsrc` in every
configuration, and a copy pushed into `ta\` on every install and build. The
resource section is now **46 entries** -- 24 map files, 19 locales and 3 font
faces -- down from 47.

**The one thing that had to stay is the migration entry.** `install` runs
`tools/migrate_legacy.py` over `ta\`, and its step 5 treats every regular file in
`ta\` root that is *not* on `KNOWN_TA_ROOT_DATA` as a user config stranded by the
3.2 layout. An install made before today still has the PNG there, so dropping the
name would have filed a dead 1.9 MB image under `ta\configs\` as if it were the
user's settings. The name stays, with a comment saying it is a deployed leftover
rather than shipped data. The deployed file is otherwise left alone: inert, and
not worth a delete on a user's machine.

The `.rc` explains its own shape now, and `menu.cpp` keeps only the two
"no background texture upload is needed" comments that mark where the loader
used to be.

**The check is the negative control.** `test_a_leftover_background_png_is_still_recognised`
and `test_a_stale_background_png_is_not_adopted_as_a_config` were run against the
list with the name removed: the first fails on membership, and the second reports
`ta-root-config: TarkovAddons Reloaded Background.png -> ta\configs\` -- the
regression this entry exists to prevent, reproduced on demand.

### 0.83 The integrator resolved the crossing in the SQUARED range (2026-10-21)

The 2026-10-21 raid log's per-shot lines measure the shot's direction against
the line of sight, and they show the solver exact at long range and wild at
short range:

| range | the aim against the line of sight | |
|---|---|---|
| 101.7 m | +0.093 deg | the drop: correct |
| 44.0 m | +0.040 deg | the drop: correct |
| 4.6 m | **-1.231 deg** | steeper: wrong |
| 2.2 m | **+6.395 deg** | higher: wrong |
| 1.5 m | **-33.200 deg** | steeper: wrong |

**THE CAUSE, REPRODUCED BEFORE IT WAS FIXED.**

The integrator resolved the step crossing from `d2` -- the SQUARED horizontal
distance -- and then interpolated the height linearly between the step's
endpoints. Both are wrong, and both are wrong in a way that only shows when
the flight ends inside one step.

The horizontal distance is LINEAR in time, so the fraction of the step that
reaches the target is `(range - dist0) / (dist1 - dist0)` and NOT
`(range^2 - dist0^2) / (dist1^2 - dist0^2)`, which is the SQUARE of it. At
100 m the flight is many steps and the fraction inside the crossing step is
near 1, so the two agree closely enough to hide it. At 1.5 m and 598 m/s the
whole flight is 2.5 ms and the step is 10 ms, so the true fraction is 0.25
and the squared one is 0.0625 -- a factor of four.

And the height cannot be interpolated between the endpoints either: it is
`v0*t + 0.5*a*t^2`, and for a nearly flat shot the linear part dominates, so
interpolating the endpoints weights the GRAVITY term by `f` instead of `f^2`
and over-counts it by `1/f` -- twelve centimetres at `f = 0.25`.

So the integration reported the bullet 0.094 m below when the target was
0.360 m below. The solver believed it was 0.27 m HIGH, corrected downwards by
nine and a half degrees, and diverged from there.

**THE FIX.** The crossing is resolved in TIME, and the height is EVALUATED at
that time rather than interpolated: `h = y0 + v0*t + 0.5*a*t^2`, with the
step's own acceleration. The step is still the game's own 0.01 s and the cost
is unchanged.

Measured on the same geometries, after the fix:

| range | before | after |
|---|---|---|
| 101.7 m | +0.093 deg | +0.087 deg (unchanged) |
| 44.0 m | +0.040 deg | +0.036 deg (unchanged) |
| 4.6 m | -1.231 deg | **+0.007 deg** |
| 2.2 m | +6.395 deg | **-0.006 deg** |
| 1.5 m | -33.200 deg | **+0.033 deg** |

The long-range answers are untouched, because the flight only ends inside a
single step when it is short.

**THE CHECK.** The harness's ballistics case grew a close-shot case: eight
geometries from 0.8 m to 12 m, above and below, checking that the impact lands
on the target and that the direction is the line of sight raised by the drop
and never by degrees. Its negative control is the old interpolation: nine of
its checks fail on that -- including a shot aimed **49.7 degrees** off at
0.8 m -- while every long-range case still passes on it.



### 0.82 The shot was solved from a fireport that was half a second old (2026-10-21)

"I think it still shot somewhere else" was right, and the log says why. The
2026-10-21 raid log carries 131 `aimbot: picked target` lines, and they show the
shooter's own muzzle moving **4-5 m every 250 ms** while the target moved 0.7 m.

**That movement was the SPEED HACK, not a sprint** (reported by the user after
the first reading of the log) -- so the 4-5 m is not what an ordinary raid
looks like. The mechanism is unchanged, and the speed hack makes it WORSE: the
stale origin is `speed x TTL`, so a hacked 15 m/s is 7.5 m of error and an
unhacked 6 m/s is still 3 m.

**THE ORIGIN WAS STALE, AND THE TRAJECTORY WAS ANCHORED TO IT.**

The aimbot's aim point is the point on the bullet's PATH at the target's own
range, and that path was solved from the fireport the frame path read. The read
is **cached, with a 500 ms TTL**, and the cache's own comment says "a muzzle does
not move 24x/second" -- true of a standing shooter, false of a moving one.

So the solve could be anchored to an origin five metres from where the bullet
actually left. The bullet leaves the game's own shot position, so a trajectory
solved from a stale origin lands metres from the target. That is the whole
mechanism: the shooter moves, the muzzle read goes stale, the geometry is
computed from the wrong place, and the shot goes there.

**THE FIX: SOLVE AGAIN, AT THE MOMENT OF THE SHOT, FROM THE ORIGIN THE GAME
HANDS THE HOOK.**

`FirearmController.InitiateShot` takes the fireport position as an argument --
the origin it is firing from -- so the trajectory can be solved from exactly
that point, at exactly the moment of the shot. No managed read, no cache, no
hitch, and the frame path's solve is not thrown away: it is still the
reachability check and the lead's time of flight.

The re-solve aims at the LED target (`aim.target` is already the target's
future position), so the lead and the drop are taken together instead of one
after the other -- which is what the frame path's aim point approximated.

**AND THE LOG CAN NOW SHOW A MISS.** The frame path's line prints the
*intended* direction, from the frame's fireport; the bullet leaves along a
different one. A log that only prints the intention cannot show a miss, and
that is how a five-metre error in the ORIGIN stayed invisible. There is now one
line per shot -- origin, target, the direction the bullet leaves with, the
range, the round's speed and the time of flight -- and the re-solve's own
counters.

**THE COUNTERS THAT "GREW".** The grenade counters that grew in that raid were
the per-frame ones: `calls=` counts the walk's calls, not grenades, and the
raid's own numbers are `grenades=0`, `hook=0`, `applied=0` -- nobody threw a
grenade, not even the AI. The counter has been renamed `frames=` so it cannot
be read as grenades again.



### 0.81 The grenade knobs were scoped to the WORLD, not to the player (2026-10-21)

The report was three words long: "I didn't use nades, yet counters grew". They
grew because the world grew. Every grenade knob was reaching every grenade in
the raid, and the counters were counting the world's grenades.

What that cost, in gameplay:

- **"Explode On Landing" detonated the AI's nades when THEY landed.** The
  contact walk writes the game's own contact-explode latch, so this was not a
  cosmetic thing: the AI's grenades were blowing up on the floor.
- **"Fuse Multiplier" scaled the AI's fuses too.** The hook is on
  `EFT.Grenade.StartTimer`, and the AI's grenades are that class.
- **"Throw At Enemy" aimed the AI's grenades at the aimbot's target**, which is
  the PLAYER's enemy -- so the AI was throwing its grenades at the player.

The hider is left world-scoped on purpose. The knob is "Grenade Hider", it
hides grenades, and a grenade nobody can see is one the AI does not react to
AND one the player cannot be shot by. Its counters now say how many of the
grenades it hid were the player's.

**THE SCOPE IS A COMPARISON, NOT A GUESS.** Every grenade in the raid carries
the raid id of whoever threw it -- `EFT.Grenade.get_PlayerRaidId`, a field read
at offset `0x90` -- and so does the local player (`EFT.Player.get_RaidId`,
offset `0x998`). Both ids come from the same server-assigned space, so "is
this mine" is `owner == mine`.

Two things the first cut of this got wrong, and both are in the code now:

- **The live list holds THROWABLES, not grenades.** Another human's grenades
  arrive as `ObservedGrenade`, a different class with its own layout, so
  reading `EFT.Grenade`'s offsets on one of those reads whatever happens to be
  at `0x90` in a different object. The offsets are resolved for the class at
  hand, and a class that does not carry the field is simply not identified.
- **The fallback is one-sided.** The bridge's `get_iPlayer` is compared with
  the local player, which is exact in both directions. The AI flag may only
  EXCLUDE, because a thrower that is not an AI is not necessarily the player in
  a raid with other humans. A grenade that cannot be identified is UNKNOWN,
  and an unknown grenade is not touched.

The counters now report the split -- ours, foreign, unknown, and the local raid
id -- so a scope that cannot identify anything says so instead of looking like
a knob that does nothing.



### 0.80 The grenade that exploded in mid-air, and the aim that was wrong when you looked up (2026-10-20)

Two defects, both measured before they were touched and both with a negative
control. They are the two halves of one report: the grenade knob made nades
explode immediately, and the aimbot was wrong when looking up or down.

**THE GRENADE CONTACT KNOB EXPLODED THE GRENADE IN THE AIR.**

`EFT.Grenade._needExplodeByContact` is a byte at offset `0xB0`, and the game's
own disassembly (build 125048146) touches it in three places: a WRITE at the
end of `ProcessContactExplodeCollision`, a READ in `LateUpdate`, and a field
copy. There is no other write.

So the flag is the game's LAST step, not its first. The game's sequence is:
`OnCollisionEnter` compares the collision's impulse against a threshold and
calls `ProcessContactExplodeCollision`; that routine compares the settings'
`MinTimeToContactExplode` with the grenade's own `_contactExplodeTimer`,
STOPS the fuse coroutine when the contact counts, and only THEN sets the
flag; `LateUpdate` reads the flag and detonates the grenade.

The knob wrote that byte on every live grenade every frame. That is not "arm
the feature" -- it is "the contact already counted", and the grenade was gone
on the next `LateUpdate`, in mid-air, with no contact at all. That is the
report of "the nade explodes immediately", and it is also why the fuse could
never be tested: the two knobs fight over the same grenade.

The flag is now written ONCE, at the moment the grenade actually touches
something, and the contact is detected from the grenade's own rigidbody: a
grenade that has LANDED had its downward motion arrested. That is a physical
question, and on its own it tells a landing from a wall (which stops the
horizontal) and from a ceiling (which stops the rise). The fuse is stopped
first, the way the game's own path does it, so the timer does not also blow
it up.

The detection does not hook the game's contact handler on purpose.
`OnCollisionEnter` takes a `UnityEngine.Collision` BY VALUE, and a hook with
the wrong argument ABI is an access violation inside the game's own physics
callback.

**THE KNOB COUNTERS REACHED NOTHING.** `report_fuse`, `report_steer` and
`report_hider` all existed and were all never called, so every counter in
that file stayed at zero and the log said nothing about any of the grenade
knobs -- and a knob that does nothing and says nothing is indistinguishable
from a knob that works. They are printed on a clock now, and only while a
grenade knob is in use.

**THE AIM WAS WRONG WHEN YOU LOOKED UP OR DOWN.**

The solver corrected its launch angle by `-error / range_m`, which assumes
that raising the angle by `d` lifts the impact by `d*range`. That is the
FLAT shot's value. The real sensitivity is `R*sec^2(theta)`, so the step was
1.03x too large at 10 degrees, 1.33x at 30, 2x at 45 and 4x at 60 -- and a
step four times too large does not converge, it overshoots and oscillates.
Worse, the loop's last act was a correction, so the DIRECTION it returned had
never been integrated, and the flight time it returned belonged to the
PREVIOUS direction; the lead is computed from that time.

Measured on the shipped solver: the impact missed by **5.6 m** at 30 m of
range and 60 m below the muzzle, and by 2.3 m at 50 m and 100 m below. Every
flat shot was exact to the last bit, which is why this only ever showed up
as "the aim is wrong when looking up or down".

The correction is a Newton step with the vacuum's own analytic sensitivity
now, then a secant step on the real function, which measures the sensitivity
instead of assuming it. The answer is the flight that was INTEGRATED, so the
direction and the flight time are the same shot. The number of integrations is
unchanged.

The aim point was built at the target's HORIZONTAL range with a unit
direction, so it was not the point on the path, and the lead was applied with
the wrong lever arm: the impact moved by `lead/cos(theta)` instead of `lead`
-- a third too far at 45 degrees, twice too far at 60. The aim point is the
point ON THE PATH at the target's horizontal range now, which is the distance
the lead needs, and the shot's direction is unchanged.

**THE CHECKS.** `tools/harness/test_ballistics.cpp` grew a steep-shot case:
eight geometries, up and down, from 10 m at 45 degrees to 50 m at 63. It
checks that the impact LANDS on the target and that the flight time belongs
to the direction the solver handed back. On the shipped solver it misses by
0.5 m to 1.1 m and fails eight times; on this one it passes. The grenade knobs
grew twelve checks in `tools/tests/test_grenade_knobs.py`, seven of them
negative controls: the old every-frame write, a second write of the flag, an
ungated detonation, a landing test that ignores the fall, one that ignores
the change, a grenade detonated every frame, and counters that never reach
the log are each caught.

Build-verified: full `Prod|x64`, exit 0, 0 errors, 0 warnings. Harness 30 native
cases: the ballistics case passes with the new steep-shot case, and the one
failure in the run is `loot_categories`' "an out-of-range filter falls through
to allow" -- the item-spawn workstream's lane, whose filter split moved the
boundary under that case, and not this change. pytest 829 passed, 6 skipped, 52
subtests, 2 failed: `hwid_check` and the aim-state stamp, both the pre-existing
ones.



### 0.84 The search matches the short names — measured, in the game (2026-10-21)

`606be615a` + `5b1bf0063` + this commit. `Prod|x64`, exit 0, 0 errors, **0
warnings**.

**THE MEASUREMENT, FROM A REAL RAID** (Russian client, 2026-10-21 22:26):

```
game item db: 5999/6006 templates carry a short name,
               5999/5999 of them are FOUND by it in the search index,
               5999/5999 have it in the short field,
               3214 are reached by a short name the full name does not contain
```

Read the second number, because it is the one that was never measured: **every
template that carries a short name is found by it through the search index.**
Not "the names resolved" — *found*. The db resolving 5565 short names said
nothing about whether a keystroke reached them, and the two are different
claims. The first version of this check read the short name back out of the
haystack it then searched, so it could only ever find it; its negative control
came back GREEN, which is how it was caught. The source names now come in from
outside the row, and the control fails it by name.

**WHAT THE LAST NUMBER MEANS, AND WHY IT IS THE BIG ONE**

`3214` of `5999` — **more than half the database** — is reachable ONLY by the
short name. That is the size of the feature on this client, and it is not a
constant:

| client | full name | short name | reachable only by the short name |
|---|---|---|---|
| English | `AK-74N 5.56x45 assault rifle` | `AK-74N` | few — the short name is usually inside the full one |
| Russian | `Батарейка тип D` | `D бат.` | 3214 of 5999 — the full name is translated and the model name is not |

The samples the measurement printed, before the noise was turned down:

```
5672cb304bdc2dc2088b456a | "Батарейка тип D"        | "D бат."
5d03794386f77420415576f5 | "Военный аккумулятор 6-СТЭН-140-М" | "АКБ танковый"
5733279d245977289b77ec24 | "Автомобильный аккумулятор"        | "Авто аккум."
```

**5565 of the 5999 resolve to the game's locale and 434 keep the template's
raw English `ShortName` field** (5999 = 5565 + 434). The raw field is the
fallback, so an item with no localized short name is still searchable — by the
English name the server ships.

**THE MEASUREMENT LIVES AT RAID START, NOT BEHIND A MENU**

It first ran when the card that owns a search box was drawn: one tab and one
expanded card away, which is evidence that needs three UI actions to produce
and therefore does not arrive. It runs in the db's publish path now, at every
raid start, with no menu.

**AND THE OUTPUT IS ONE LINE**

The measurement printed a line and four sample rows per raid, and the old
DEBUG line repeated the resolved counts the INFO line already had. It is one
INFO line per raid now, carrying every number that matters, and one DEBUG line
carrying the transition counts and nothing else.

### 0.79 The loot teleporter's preview counted nothing, and the array refactor took three features with it (2026-10-20)

`Prod|x64`, exit 0, 0 errors, **0 warnings**.

**WHAT THE USER SAW**: the Loot Teleporter card's preview counters read 0 —
"All loot: 0", "By-name loot: 0", "Category loot: 0", "Wishlist loot: 0" — for a
raid full of loot.

**WHAT IT WAS**: the array-accessor migration (`e9ed9122a`, `b0dcf6673`,
2026-10-20 07:51 and 08:13) replaced every
`reinterpret_cast<Il2CppObject**>(&arr->data)[i]` with the new
`elems[i]` accessor, and at four sites it kept the READ and dropped the USE:

```cpp
for (int i = 0; i < static_cast<int>(loot_array->max_length); ++i)
    loot_array_elems_elems[i];          // was: count_match(loot_array_elems_elems[i]);
```

An expression statement whose value is thrown away. It compiles clean at /W1
and /W3, and it is silent.

**IT WAS NOT ONE FEATURE**

| site | what the read was for | what the user saw |
|---|---|---|
| `WorldModule.cpp:670` | `count_match(...)` — the preview counters | every preview counter at 0 |
| `RaidDashboardModule.cpp:80` | `if (elems[i]) ++loose_loot_count_;` | the dashboard's loose-loot count at 0 |
| `ChamsModule.cpp:370` | `save_out->push_back(elems[m]);` | the shared materials were never saved |
| `ChamsModule.cpp:600` | `elems[slot] = original;` — a WRITE | the original material was never written back |

The chams one is the worst of the four, because it is a **write** that was
dropped: the restore path read the saved materials, checked their liveness, and
then stored nothing, so the item kept our chams material and the saved list was
empty to begin with.

**THE FIX, AND WHY IT IS NOT FOUR EDITS**

`il2cpp_array_range::operator[]` is now `[[nodiscard]]`. A discarded element
read is **C4834**, which is on at /W1 — and this project builds with zero
warnings, so it is a build failure in practice.

**Negative-controlled against the real file**: the defect was put back at
`WorldModule.cpp:670` and that one translation unit compiled —
`WorldModule.cpp(670): warning C4834: discarding return value of function with
[[nodiscard]]` — naming the line. With the fix in place the same unit compiles
clean. The three other sites are the same shape, so the compiler now carries the
check for all of them and for every site that does not exist yet.

`ARRAY_ACCESS.md` §6 records the guard and what it does not catch: a discarded
read through the **base pointer** (`il2cpp_array_elements<T>`) is still
undiagnosable, which is one more reason the range is the default.

**THE CHAMS WRITE GOES THROUGH THE BASE POINTER NOW**

A write is not a read, and the range hands back a view for reading. The restore
takes `il2cpp_array_elements<Il2CppObject*>(target, target->max_length)` and
checks it, so an array that is not usable is not written through — the old code
wrote into it without asking.

### 0.78 The search box knew one name and the screen showed the other (2026-10-20)

`ae48d1270` — **the code landed inside another session's commit**: the index is
shared, and `git commit` takes whatever the index holds, so the files staged
here were taken with it. This section is here because a change of this size
needs a history of its own, and because the commit that carries it describes
something else. `Prod|x64`, exit 0, 0 errors, **0 warnings**. DLL postdates
every source.

**THE GAME GIVES EVERY ITEM TWO NAMES, AND THE MOD CARRIED ONE**

- the **full** name — the game's `"<id> Name"` key: *"AK-74N 5.56x45 assault
  rifle"*;
- the **short** name — the game's `"<id> ShortName"` key: *"AK-74N"*.

The ESP **draws the short one**: `EspModule::resolve_localized_item_name`
resolves an item's short name for every label it writes
(`try_get_item_short_name_for_template_id`, the `"<id> ShortName"` key). The
search box searched the **full** name only. So the string on screen was
frequently not a string the box accepted, and the box accepted a string the
player had never seen: read *"AK-74N"* off a label, type it into the loot
filter, and nothing matched — unless the full name happened to contain those
same letters.

In English the two usually coincide (the short name is often a prefix of the
full one), which is exactly what hides the defect. They diverge where it
hurts: a translated full name that does not contain the transliterated model
name, and every short name that is not a prefix of anything.

**THE DB NOW CARRIES BOTH**

`game_items::entry` gained `short_name`, resolved by the same background pass
that resolves the full name, from the game's own `"<id> ShortName"` key. The
template's raw `ShortName` field — the untranslated name the server ships — is
read at build time and kept as the fallback, so a failed lookup degrades to
*"AK-74N"* in English rather than to nothing.

**AND THE SECOND NAME IS FREE**

`try_localize_game_key` is a fallback **chain**: `"<key>/Name"`, then
`"<key>"`, then a parse, then `"<key>/Description"`. For a key that already
ends in `" Name"` its first step is `"<id> Name/Name"` — a key no build has, a
guaranteed miss, and it costs a managed call and a managed string allocation
each. The db resolves ~6000 templates per raid, so that probe was ~6000
wasted calls.

`try_localize_exact_game_key` asks for the exact key and nothing else. **Two
exact lookups per template cost what one chained lookup cost**, so the search
gained a whole name without spending anything — which is the only reason this
was worth doing at all.

**THE SEARCH RANKS BEFORE IT CUTS**

The scan used to stop at 40 matches and rank only those 40, so the ranking
could never surface a row that sat late in the db — and the db's order is the
ItemFactory's dictionary order, which is not an order a player would call one.
It now scans every entry, ranks, and *then* cuts. A short-name **prefix**
counts as a prefix: a player who typed *"AK-74N"* typed the short name, and
that row must not sit below forty rows that merely contain the same letters
somewhere else.

**THE INDEX IS A HEADER, SO A TEST CAN READ IT**

The search lived in an ImGui class that nothing can link. The index moved to
`TarkovAddons/util/item_search_index.h` — header-only, no IL2CPP, no ImGui, no
Win32 — and `tools/harness/test_item_search_index.cpp` compiles the **real**
one rather than a transcription of it: 35 assertions, and five negative
controls in `tools/harness/negctl.py` that each fail it by name (the short name
out of the haystack; the short name unfolded; the short-name prefix dropped;
the terms ORed; runs of spaces producing empty terms).

`tools/tests/test_item_search_names.py` pins the wiring the harness case
cannot see — the db carries the name, the pass resolves it, the caller injects
it, the box puts it in the haystack, both names ask for the exact key — with
six negative controls of its own. One of them caught a checker of mine that
returned `[]` unconditionally: the control was green and the check was
vacuous, which is the failure this repository has already paid for three times.

**NOT VERIFIED IN-GAME**

The build is green and both suites pass; nobody has run a raid with this in
it. What would falsify it: a search for an item's short name returning
nothing, or the db's own log line reporting `0/N` short names — which would
mean the `"<id> ShortName"` key form is wrong.

### 0.77 The Locked Doors card read two hard-coded ids, and the game owns those ids (2026-10-20)

`2938c48aa` + `e24e3d921` + `e74ad8641` + `94f0be530`. `Prod|x64`, exit 0,
0 errors, **0 first-party warnings** (the `ntstatus.h` / `Zydis.h` C4005s and
the two documented `TarkovLauncherBypass` C4312/C4200 are the only warnings in
the build; the per-config `MSB8012` is the documented benign one). DLL
postdates every source.

The card was "Marked Rooms", and it carried its own answer to *which doors on
this map are locked behind which key*:

```cpp
const std::string key_id = eft_api::try_read_string_field(door, "KeyId");
if (key_id == "5780cf7f2459777de4559322")
    label = "Dorms 314 Marked Room";
else if (key_id == "5d80c62a86f7744036212b3f")
    label = "RB-VO Marked Room";
```

Two hard-coded MongoIDs and two hard-coded English room names. **The game
renumbers its ids between builds**, so that list went stale on its own: the
card kept offering two rooms that no longer existed, while the ESP's keypad
overlay — reading the same doors LIVE — kept working. Nothing in the tree
compared the two, so nothing said so.

**THE CARD IS NOW "LOCKED DOORS"**

It lists every door the game says is locked behind a key, and it names each
one by **the key's own name** — the game's own localization for that template
id, and the live item database. The marked rooms are in the list because
their key is literally named *… marked key*; they are not special-cased, and
there is nothing in the tree that knows they exist.

Two details that are decisions rather than accidents:

- **Both door types are scanned, and the result is de-duplicated.**
  `KeycardDoor` derives from `Door`, and Unity's `FindObjectsOfType` returns
  the **derived** types as well as the type itself, so a card door comes back
  from the `Door` query AND from the `KeycardDoor` one. The ESP's keypad
  scan keeps a set of the object pointers it has already listed for exactly
  that reason, and says so in a comment; the first version of this card did
  not, and every card door was in the list twice.
- **The list is longer than three entries.** That is the accepted cost: a
  keyed door on a map is a locked room, and the card now says which one and
  what opens it. Where two doors want the same key the labels are identical
  and the list cannot be picked from, so the door's own name is appended to
  break the tie — the key stays the label, the door only disambiguates.
- **The card readers and the passcode terminals are NOT in the list.** They
  are not doors — a reader is a panel on a wall and a terminal is a keypad —
  and they are on the ESP's keypad overlay instead, which reads the same core
  and labels them with the same names.

**AND THEN THE LIST SHOWED THE SAME DOOR TWICE**

The report was: *some of the doors have duplicated.* Every `KeycardDoor` was
in the list twice, with the same label and the same position, and the cause
was the scan above: `FindObjectsOfType` returns derived types, so the card
doors came back from **both** type queries. The ESP's keypad overlay has
de-duplicated by object pointer for a long time — the comment above its scan
says so — and the card did not.

Two fixes, and the second is a different cause:

1. the core keeps a set of the object pointers it has already listed, so a
   door is in the list once;
2. the card's labels are made **unique**: the key's own name is the label,
   the door's own name breaks a tie between two doors that want the same
   key, and a number breaks the tie between two doors that want the same key
   AND are called the same thing — which the game's door names do repeat.

`tools/tests/test_locked_doors.py` now asserts both: that the scan
de-duplicates by object pointer, and that the card numbers its names. Each
assertion has a negative control that feeds it a doctored copy of the core,
so neither can pass by doing nothing.

**ONE CORE, TWO SURFACES**

`TarkovAddons/module/locked_doors.h` holds the scan, the id collection and
the name resolution, and the ESP's keypad overlay reads it too. The ESP had
**four** private copies of that walk — `KeyId`, `_additionalKeys`, `_keyMap`,
and the name chain — and the card had a fifth, hard-coded one. There are none
left. The overlay and the card cannot disagree about which key a door wants,
because there is only one answer left to give.

**AND ONE POSITION READER, NOT TWO**

The core wanted "a component's own world position", and the ESP already had
one: `EspModule::try_component_world_pos`. `dup_scan` found the pair on its
first run over the tree — a thirteen-line clone, `EspModule.cpp` against
`locked_doors.h`. It is now **one** function, in `unity.h`, next to the three
reads it is made of (`component_get_game_object`, `gameobject_get_transform`,
`transform_get_pos`). The ESP's private copy is gone.

`unity.h` rather than the core, because the ESP's copy is also used by the
**passcode** path, and a passcode terminal is not a locked door: calling
`locked_doors::world_position` for one would say something false about what
the name means. The clone count is back to 66, which is what it was before
this change introduced the 67th.

**THE NAME CHAIN LOST A DEAD BRANCH**

The ESP resolved a key's name as: the item factory's display name, then the
item database, then the game's `"<id> Name"` localization. The third step was
**dead**: the second step never returned empty, because the ESP's own
`lookup_item_db_name` returned the id instead of an empty string, so the
fallback could not run. It also spelled the key `"<id>/Name"` with a slash,
which is not the game's separator — `eft_api.h` says so in the function that
does it correctly.

The chain is now factory → `"<id> Name"` → database → the id, and the live
localization runs **before** the database, because the database fills its
names in a background pass and holds the template's internal slug until it
finishes. The key names also have their own cache, separate from the ESP's
`template_name_cache_`: that one holds the **loot item's short name** under
the same template ids, so a key lying in a container would hand a door a
short name where it wanted the key's own.

**THE RESCAN TRIGGER IS THE MAP, NOT THE WORLD POINTER**

The old card rescanned when the `GameWorld` pointer changed identity. That
pointer is not stable between frames — the ESP found that out the hard way,
when an unstable pointer made it re-run `FindObjectsOfType` every frame and
killed the framerate. The card now watches the **location id**, which is what
decides the door list, and clears itself when the raid ends, so a second raid
on the same map rescans too. An empty scan is retried — at most five times,
at most once a second — for a scene that has not spawned its doors yet.

**RENAMED, EVERYWHERE**

`Marked Rooms` → `Locked Doors`, `MarkedRoomsModule` → `LockedDoorsModule`,
and the i18n key `marked_rooms_mod` → `locked_doors_mod`, translated in all
19 locales. The old key is **gone from all 19** rather than left as a hole.
The card's fold state is keyed on its name, so a user who had it folded gets
it unfolded once.

**THE TEST THAT HOLDS IT**

`tools/tests/test_locked_doors.py` asserts that no MongoID sits in a string
literal in the card or the core; that every literal in the core is an include
path, a game identifier the code **looks up**, or the label separator — so an
invented name like `"RB-VO Marked Room"` cannot come back; that the ESP and
the card both read the core and that the ESP's private copies are gone; that
the world-position reader is defined **once**, in `unity.h`; and that the new
key is in all 19 locales and the old one in none. Each check has a negative
control that feeds it doctored text, and the controls are text-only: no test
here edits a source file, because a control that does races every other
session reading it.

The one thing it does NOT check is the id's *meaning* — that `5780cf7f…` was
Dorms 314 — because that is the kind of fact that changes and the kind of
assertion that should not be written down. The card reads the id off the door
and asks the game what it is called.

**THE FIGURES MOVED, AND WERE RE-DERIVED**

From the build that carried this card: `110 fold groups / 437 first-party
symbols / 327 copies already saved` (`map_icf`); the largest surviving
first-party group is 103 symbols, 90 of them empty per-module virtual
overrides — `draw_overlay` 28, `application_update` 21, `init` 21,
`gameworld_update` 17, and one each of `clear_runtime_cache`, `draw_menu_extra`
and `prepare_menu_draw`. The config-pointer count is unchanged at 375 across 34
module headers, and the zone gap is unchanged at 4 bodies over ten lines.

(That fold figure is a reading of one `.map` and it moves with every function
added to the tree; the next build's number is in `AGENTS.md` and
`WORKFLOW.md`, re-derived from the `.map` on disk.)

`pytest tools\tests`: **745 passed, 6 skipped, 33 subtests, 1 failed** — the
known `hwid_check` baseline. The native harness: **28 cases, exit 0** (the
28th is another workstream's item-search case, not this one's).

### 0.76 The big map's picker named no map, so the map had nothing to show (2026-10-19)

`721d76b31`. `Prod|x64`, exit 0, 0 errors, **0 first-party warnings** (the
`ntstatus.h` / `Zydis.h` C4005s and the two documented `TarkovLauncherBypass`
C4312/C4200 are the only warnings in the build). DLL postdates every source.

The report was: *the big map works, but the picker is disabled outside a raid,
and it shows neither quest markers nor the DynamicMaps markers.* Quest markers
out of raid are expected — `poi_entry.pos` is world-space against the current
location. **The other two were not.**

**The picker's "current" entry named no map.** The option list is
`["current", map1, map2, ...]`, so "current" is index **0**. The reader
(`MapModule::location_for_index`) treated index 0 as *invalid* and index **-1**
as "current", because the widget had been constructed with a -1 sentinel.

**A `SelectValue` cannot hold a negative value.** `clamp_value()` forces
`value_ >= 0`, and it runs from the constructor, from `set()`, from
`set_value()`, from `set_options()` — **and from `draw()`, every frame**. So
the sentinel was clamped to 0 the moment the widget existed, and the one entry
that should have named the map you are in resolved to an empty string. Out of
raid, `shown_location_` was empty and `draw_overlay` returned before the
window opened: **the big map had no location to show at all.**

This is the shape the project keeps paying for — two lists that must agree
(the option list and the index mapping) with no test between them, and the
disagreement is an empty string rather than an error. `kCurrentLocationIndex`
is now 0, the same number the option list uses, and the two cannot drift.

**There was no out-of-raid fallback, and the plan had asked for a decision
that was never taken.** `current_location_id_` is written only in
`gameworld_update`, which only runs in a raid, and it is never cleared when
the raid ends — so before the first raid it was empty and there was nothing to
fall back on. Plan §6.3 asked for this decision and it was never taken; it is
taken now: **out of raid the map you were last in, and if there has never been
one, the first map in the list.** Deliberately **not** applied in a raid — a
wrong map under a live raid is worse than no map.

**The big map asked for the location differently from the radar.**
`get_LocationId` *property* fallback lived only in `EspModule::read_location_id`
— whose own comment explains that it exists for a build where the id is
exposed only as a property — so on such a build the radar got an id and the
big map got `""`, and the big map's window never opened. Both now go through
`eft_api::read_location_id`, which has both readers, so the two views cannot
disagree about which map they are on.

**The note that explains the raid lock now appears only in a raid.** It used to
render unconditionally, so out of raid it sat next to a *working* picker and
claimed a rule that was not in force. The dead `location_picker_floor_`
member is gone.

## What was NOT the problem, and why that matters

The marker data was never wrong, and saying otherwise would have sent the next
reader into the wrong file:

- the deployed `ta\maps\bigmap.json` carries **37 markers / 24 labels**;
- the 2026-10-19 log reads `marker-door: map=bigmap markers=34 doors=220
  within_2m=33 worst=39.9m` — 33 of 34 Customs locked doors are hit;
- **0 of 261** markers and labels across the twelve maps fall outside their
  map rect, so the u/v cull cannot be hiding any of them;
- the big map's marker path **is** the radar's path — `to_point` is
  `resolve_minimap_marker_point(use_map=true)`;
- `request_active_map` and `draw_big_map_markers` resolve the config with the
  **same** `find_config(location_id)`.

**⇒ A visibly-open big map with no static markers was not producible by this
code.** Either the window never opened, or it opened on a config with no
markers (`terminal` has none).

## The diagnostic that ends the guessing

```
big-map: loc='bigmap' config='bigmap' markers=37 labels=24 drawn=37 drawn_labels=24
```

**Once per map, not once per frame** — DEBUG being off does not stop the
caller from building the argument, so a per-frame trace would be a per-frame
cost for a line nobody reads. The available and drawn counts side by side are
what tell "the config it resolved has none" from "the draw path culled them".

## Checks, and their negative controls

Six new cases in `tools/tests/test_bigmap_controls.py`. Each control was
**run and observed to go red**:

| the control | the case it turns red |
|---|---|
| the -1 sentinel restored | the picker relies on a negative sentinel |
| the old `index < 1` guard restored | the "current" entry names no location |
| the out-of-raid fallback removed | there is nothing to fall back on |
| the note made unconditional | the raid note appears out of raid |
| the `eft_api` property fallback removed | the two views can disagree about the location |
| the one-shot guard removed | the diagnostic builds a string every frame |

`pytest tools/tests`: **667 passed, 6 skipped, 33 subtests, 1 failed** — the
single failure is the `hwid_check` slot, owned by another workstream. The +6
over the 661 in `AGENTS.md` is exactly these six cases.

**Still owed a raid:** that anyone has *seen* the static markers drawn. The
radar's static markers are behind a default-off checkbox, so a raid that
leaves it off proves nothing about the draw path — and Streets' 42 markers
plus 46 labels being too dense to read is still unmeasured.

### 0.75 The fireport cache had never once hit, and four more optics defects (2026-10-19)

Works `tools/handoff_optics_fireport_cache.md` -- 7 items, and every one of them
was real or worth saying. Build-verified: Prod|x64, exit 0, 0 errors, 0 warnings.

**The expensive one: the fireport TTL cache has never once hit.** The store sat
after `return true;`, so `s_cached_for` stayed null, `s_cached_at_ms` stayed -1,
and the read side's `s_cached_for == player_obj` was never true. Every call still
did the full managed `get_Fireport` + `get_position` round trip -- the 21.5 s of
a 30 s window the cache was added to remove (`fireport-cost: calls=553
total_ms=21500 mean_us=38880`) was still being spent.

**MSVC could not have said so.** The project builds at **WarningLevel 3** and
C4702 (unreachable code) is **level 4**, so "exit 0, 0 errors, 0 warnings" was
consistent with this bug and was never evidence against it. The next bug of this
shape will be invisible for the same reason.

**The cache is now `thread_local`, and that is a decision, not an accident.** The
four call sites are not all on one thread -- three are game-thread and one is the
**render** thread (`esp/view_cone_origin`) -- so a plain static was a shared
(pointer, position, timestamp) triple written by two threads, and a torn read
there is a wrong ray origin, which is the exact failure the aimbot's
fireport-first ordering exists to avoid. Per-thread is also the *cheap* answer: a
mutex on a ~39 ms managed read would serialise the two threads for no benefit,
when each thread wants its own snapshot anyway and the point of the cache is to
stop paying that read at 24 Hz.

Four more in the optics path:

- **The FOV scale correction was silently skipped.** The spec's *rejection*
  condition (`require 0.1 <= intendedScale <= 3`) was being used as an *enable*
  flag, so when `RibcageScaleCurrent` did not resolve the correction was off for
  every FOV node in the chain, and the lens was composed with the game's
  temporary render-time FOV scale -- the state the spec says must be normalised.
  The counter that was supposed to make that observable could not see it,
  because it counted "node found" and not "node corrected". Four counters now
  separate them, and `fov_unavailable` is the one to read: it is the reason the
  correction is off, and it cannot hide behind a node that happens not to be in
  the chain.
- **`parent_depth` held the node index, not the hop count.** It changed when the
  hierarchy array was reallocated and did *not* change when a node was
  re-parented -- the opposite of what the summary's `depth_changed` verdict uses
  it for. The capture site records the walk's hop count now. The test that
  pinned the wrong semantics *by name* changed with it, and now also asserts the
  old expression is gone, so a change to the meaning cannot pass through it.
- **A 64-node chain was rejected as "depth guard exhausted".** `&&`
  short-circuits, so `guard` stayed at exactly 64 when the chain completed, and
  `guard >= 64` refused it. The post-loop test is `guard > 64` now; the limit
  itself is unchanged. A lens with exactly 64 ancestors was being refused every
  frame, with a false reason in the log.
- **The root corrector's history was shared between two threads.** The mutex
  serialises the *calls*; it does not partition the *state*. The corrector's
  "previous trusted sample" could be a sample the other thread took at a
  different camera pose, so `dt` measured a cross-thread gap -- over 50 ms and
  the correction is silently skipped, which is a visible pop, the symptom this
  whole instrument exists to chase. The history is `thread_local` now, like the
  lens-size gate beside it.

And two more outside the projection path: the Defect A comment said "one
48-point clip" when it does 2 ellipse builds + 4 clip calls (roughly 2x the
mask cost, not "inside the noise"), and `field_in_hierarchy` heap-allocated its
cache key on every lookup -- `std::to_string(uintptr_t)` is up to 20 digits,
past MSVC's 15-char SSO limit, so the key was one allocation and the
concatenation a second, about 8 per packet for four offsets that never change.
Its key is now `il2utils::detail::MetaKey`, which already existed for exactly
this and is what `resolve_field` uses.

**What still needs a raid** (none of it is code): the `fireport-cost: calls=`
number should collapse now, and that line is both the falsifier and the
negative control; the new `fov_*` counters on `optic-s7:`; a `lens chain walk:
depth guard (64) exhausted` line on a healthy raid, which would be the signal
that a 64-ancestor lens is being refused; and the corrector's pop.

### 0.74 The scope projection works again: three blockers in a row, and one of them is still open (2026-10-19)

The scoped optic projection sat at **0%** for every session from 2026-10-16 to
2026-10-19 15:32 — `optic-pipeline proj ok=0` in every window, the ESP entirely
on the radial fallback. **It was not one bug. It was three, in series**, and each
was invisible until the previous one was cleared:

1. **`lens transform hierarchy`, 100% of frames.** The route's cached
   `lens_transform_native` was stale — the Transform had been destroyed between
   route build and packet acquire. Probed (`760d6aaa2`): the hierarchy fields
   themselves read fine (`+0x70`/`+0x78 readable=yes`), so the *pointer* was the
   problem, not the offsets.
2. **`lens chain walk: FOV node not found in chain`, 100% of frames.**
   `resolve_fov_nodes` resolved HandsHierarchy.Self to a node **outside** the
   lens's ancestor chain — `0x23C410` against a chain in the `0x23Fxxx` range —
   and the walk hard-rejected the packet. The spec only says the FOV scale
   correction applies to nodes *actually present in* the chain
   (`optic_idea.md` §6), so the hard requirement was ours, not the spec's. Fixed
   in `61e030224`: lenient now, and the only thing lost is the root filter's
   world-position sample when that node is absent.
3. **`lens mask polygon empty after clip`, up to 100% of frames. Still open.**
   The probe (`8257a00f9`) shows *healthy* masks on every frame it samples
   (`clipToQuad=48`, `clipToScreen=48`, area 0.907) — and the same binary that
   produced the 100% rejections on 2026-10-18 produced 0% on 2026-10-19. So it
   is state-dependent and its cause is **unattributed**. Not claimed as fixed.

Also in this delta, four divergences from `optic_idea.md` were closed. Each is
build-verified (`Prod|x64`, exit 0, 0 errors, 0 warnings):

| spec | change |
|---|---|
| §4 | a material swap now rebuilds the route, so `_Scales`/`_Shifts`/`_ShiftDirection` are re-resolved instead of reused (`97473c8f7`) |
| §6 | the camera-pose consistency check retries on a 6 ms budget instead of exactly once (`6a6f0f7e4`) |
| §7 | a complement segment straddling the main camera's near plane is clipped at the crossing instead of dropped whole (`7e3662a68`) |
| §7 | the player box picks its camera per endpoint (head vs feet) rather than once per player, so a straddling box is drawn outside the glass instead of culled (`6a6f0f7e4`, build fix `035122887`) |

And three smaller code items, all found by reading that capture (`7fe0678d7`):

- **The mask probe could not observe the failure it was built for.** It logged
  the first 12 *calls*, which in a healthy session are 12 healthy frames, so the
  whole budget was spent before the failure could happen — and the capture where
  the mask gate rejected 100% of frames produced no data about it. It now fires
  on the failure, and says `FAIL`.
- **`saw_fov_self` was write-only dead code** once the chain-walk rejection was
  removed. It is now a published counter, `fov_self_in_chain`, on the `optic-s7:`
  line: how many frames had HandsHierarchy.Self in the lens ancestor chain. A
  measurement, not a gate — the spec only applies the FOV scale to nodes
  *actually present in* the chain — so 0 means the root filter is inert, not
  broken.
- **The `NO PACKET` warning was a standing false alarm, and is now DEBUG.** It
  claimed the affected geometry "was drawn UNCLIPPED, so it crosses the lens
  glass boundary uncorrected". That was true on 2026-10-01 and stopped being
  true on 2026-10-04, when the fallback sites were made fail-closed: both
  `world_to_screen_optic_scoped` and `world_to_screen_optic` return the `-1`
  sentinel without a packet, and the skeleton path reaches the same function
  through `world_to_screen_scoped_only`, so `is_visible` rejects it there too.
  The claim had been measured false in 27 of 27 cases since 2026-10-04 17:15, and
  it was still WARN-level, in a log people read under time pressure. It now says
  what is true: the decline is real, the geometry was *refused*.

Measured 2026-10-19 16:10–16:18, build `0x6AD615DD`, session pid 20584, 64
windows, one optic at 4.89x and 1.2x, game build `1.2.5.0.48146`:

| | value |
|---|---|
| `scoped` | 137,256 / 394,286 = **34.8%** |
| `proj ok` | **444,185** (`behind_optic=263,764`) |
| `ensure_failed` | 5,064 = 1.3% |
| fallback **drawn** | **31 of 257,029 = 0.012%** |
| `max_outside` | **0 px** in every window |
| `nearplane_drop` / `complement_lost` | **0** / **0** |
| corner agreement | ≤ 2.46e-07 ndc |

**A negative control on the probe design, because I got it wrong once.** The
mask probe was written to log "the first 12 *failures*" and in fact logs the
first 12 *calls* — so its healthy output is not evidence that the mask gate is
fine, it is evidence that the probe samples something other than what its
comment claims. It is still in the tree sampling every call, so a failing
capture will be visible in it. The other three probes (`optic-hier`,
`optic-chain`, `optic-fov: ok=`) are one-shot and each fired once, which is
their whole budget.

The cheap falsifier `tools/handoff_optics_instance_table_rva.md` prescribes was
run against this log and came back clean — zero hits for all three
route-failure strings, `optic-route: accepted` ×2, `mesh id=<nonzero>` ×2, no
rejections. **The negative control for that is still missing:** those strings
only appear when a route build *fails*, and this session had none, so the
literal `0x1A237F8` stays guarded-and-unverified.

The standing page for all of this is `tools/optics_status.md`, whose 2026-10-19
section now carries the measurements; the lens-size-gate analysis that is now
closed and archived is
`.opencode/handoff-archive/OPTIC_ANALYSIS_2026-10-06.md`.

### 0.73 The big map draws markers, pans, zooms and switches floors (2026-10-15)

Steps 6 and 7 of `tools/plan_bigmap_and_minimap.md`, and the live defect that
was sitting under them the whole time.

**`MapModule::player_pos_` was read every frame and written nowhere.** The big
map's player dot rendered at the world origin, and the floor pick chose the level
under (0,0,0). `gameworld_update` took `main_player` as `[[maybe_unused]]`, so
there was no path to it. What made it look like a position rather than missing
data is that **(0,0,0) is inside Customs' playable area** — hence `has_player_pos_`
rides alongside the vector rather than the zero test being used as the sentinel.

The rest of plan 4.3: wheel zoom (multiplies the slider, which stays the per-raid
baseline), drag pan, and **level switching** (`,` / `.` to cycle, `\` to return
to "follow the player"). The floor override lives in `minimap.h` beside the state
it overrides and is consumed by `update_active_layers`, which otherwise re-derives
the level from the player position on every single frame and would undo the pick.

**The markers are EspModule's.** `EspModule::draw_big_map_markers` sits beside
`draw_radar_overlay` and draws from the same snapshots through the same helpers,
glyphs and fonts, because a second renderer would be a second set of colours,
sizes and label anchors that could drift from the radar's with nothing noticing.
`MapModule` takes an injected `EspModule*` for that one call and owns the view.
Four new checkboxes gate the layers independently of the radar's; there is no
distance cull, because a whole-map view exists to show what a 75 m radar cannot.

**Step 7's drop-down is deliberately inert in a raid.** `minimap::active_map()`
is one global loaded map and `EspModule::draw_radar_overlay()` re-requests the
player's own location every frame. A second map cannot be loaded alongside it, so
honouring a mid-raid pick would draw Woods' terrain with Customs' extracts on it —
confidently wrong. The picker is therefore **disabled** in a raid, with an info row
saying why, and works out of raid. Giving `active_map()` per-view state is the
largest remaining item on the plan and is not attempted here.

### 0.72 The pen walk's two layer gates now print ONE set of strings (2026-10-14)

The ancestor ballistic gate and the sibling sweep used to render four different
forensic strings for the same conditions — the sibling's dead stop carried a
`(sibling; …)` tag, its `stop_reason` a `sibling:` prefix, and its ricochet
verdict lacked the ancestor's `; round likely skips off`. That asymmetry was
deliberate for four years of logs: a `stop_reason` starting `sibling:` named
*which sweep* stopped the round.

**The user's call on 2026-10-14: unify.** The sibling gate now renders the
ancestor's four strings exactly. The cost is stated rather than hidden:

- **historical logs keep matching only through the old wording.** A grep for
  `sibling:` finds nothing in new logs;
- a new `blocked at layer N (reason)` verdict no longer says which sweep
  stopped the round. The *counted* `pen_stop` buckets still split the two
  unreadable cases (`sibling_unreadable` vs `unreadable`), so the tally keeps
  the distinction the strings lost — but the verdict text does not.

Recorded here because the last session that changed a diagnostic string sent an
investigation at the wrong subsystem (`handoff_visibility_inside_hit.md` — the
precedent this entry is named after). `tools/tests/test_pen_diagnostic_strings.py`
pins the unified state in both directions: the shared strings exist, the retired
spellings are gone, and the suffix is in *both* deflection verdicts (exactly
two, where it was exactly one).

The structural difference between the two gates is untouched: they still assign
different variables (`layer_is_ballistic` vs `layer_ballistic`) with different
downstream readers, and the sibling path still advances-and-continues where the
ancestor falls through to `step_past`. Merging *those* was never part of this
decision — it needs the before/after trace-dump diff `handoff_skeleton_vis_clone_merge.md`
§5 calls for, and no raid has been captured to provide one.

Ten captures (`current.tracy` … `nextday.tracy`, 51 MB → 421 MB) and the
`tools/harness` / `tools/tests` suites. Four themes, in the order they matter.

### 0.42 SOLVED: the 174.8 s was one uncounted line, and it was 40% of the capture

`next_next_next_day+4+stuck.tracy`, 2026-10-04 14:36. Self time (`-e`):

    aimbot::fireport_resolve            310.59 s  22,129 calls  14,035 us mean  246.03 ms max   39.96%
    frame::EspModule::draw_overlay        9.44 s   24,099 calls     391.6 us mean
    hideout::Card::refresh_hideout_state  7.31 s   28,366 calls     257.7 us mean

**33x the next most expensive zone in the capture.** And the enclosing function now reads what
it always actually cost:

    frame::AimbotModule::gameworld_update   self = 0.0132 s   incl = 314.31 s

0.0132 s self. The 174.84 s / 99.92%-unattributed figure from §0.41 was this one call being
charged to its parent because it had no zone of its own. **It was never a mystery; it was an
unmeasured line**, and the "47x climb with falling call count" was 2,753 frames each paying a
share of one call.

### The hypothesis written into that zone was wrong, and the capture said so in one click

The comment above `aimbot::fireport_resolve` blamed the **two uncached name->method walks**,
quoting `skeleton_visibility.h`'s own note. Tracy's zone-info window on a single instance:

    Self time: 130.12 ms (100.00%)
    Child zones (2):  il2utils::resolve_method  1 us (0.00%)
                       il2utils::resolve_method  570 ns (0.00%)

**1.57 us out of 130.12 ms — 0.001%.** 99.999% is the two *managed calls* those resolves
produce pointers for: `Player.get_Fireport()` and `Bifacial.get_position()`. Both are now zoned
separately inside `try_get_fireport_position` as `skeleton_vis::fireport:get_Fireport` and
`:get_position`, so one more capture says which one. **Still not known which**, and guessing
between a property getter and a transform-matrix multiply at this magnitude would be picking a
plausible story rather than taking a measurement.

Named under `skeleton_vis::` rather than `aimbot::` because the function has four callers —
`AimbotModule.cpp`, `AimbotModule.h`, `EspModule.cpp`, and the memo in
`try_get_visibility_origin` — and a zone named after one of them would misattribute the others.

### The cost is BIMODAL, and my "not a load artifact" claim was wrong

The screenshot that prompted this was taken at 14:32:38, four minutes into
`Loading in at: bigmap`. I wrote that the load screen was "when the sample was taken, not what
made it expensive", on the strength of call counts. **That was wrong, and it was the same
denominator mistake this file records three separate times.**

`csvexport -u` reports **one row per event** with `ns_since_start` — a time axis the aggregate
table does not have. Bucketing the 22,129 fireport events by 30 s:

| window | calls | total | mean | max |
|---|---|---|---|---|
| 14:32:13 | 261 | 18.7 s | **71.8 ms** | 93 ms |
| 14:32:43 | 468 | 14.5 s | **30.9 ms** | 136 ms |
| 14:33:13 - 14:36:43 | 13,812 | 0.017 s | **1.4 us** | 0.08 ms |
| 14:37:43 - 14:43:35 | 4,349 | 294 s | **63 ms** | 246 ms |

**Bimodal by a factor of 25,873.** 3.5 minutes essentially free, 6 minutes catastrophically
expensive. "14,035 us mean over 22,129 calls" is two populations averaged and I quoted it as if
it described every call. The 78%-of-frames argument has the same defect: a call rate says how
often, not how much.

**What the same technique settles: it is NOT the thread being descheduled.** Every zone split
by the two regimes:

| zone | free regime | costly regime | ratio |
|---|---|---|---|
| `aimbot::fireport_resolve` | 1.44 us | **37,343 us** | 25,873x |
| `aimbot::local_player_transform` | 1.05 us | 44.05 us | 42x |
| `aimbot::ammo_cache` | 27.22 us | 13.34 us | **unchanged** |
| `aimbot::visibility_origin_resolve` | 1.09 us | 1.10 us | **unchanged** |
| `aimbot::gather_phase` | 20.62 us | 23.11 us | **unchanged** |
| `frame::EspModule::gameworld_update` | 478 us | 1,041 us | 2x |

`gather_phase` and `ammo_cache` run on the same frames and cost the same in both. A blocked
thread would have appeared in all of them. **It is the call.**

`visibility_origin_resolve` being flat is NOT evidence that the fireport is cheap on the second
path — it only touches the fireport when the player's rig is absent
(`skeleton_visibility.h:1587-1588`), so normally it never reaches it. Recorded because for a
moment it read as the same function running 34,000x faster in the same frame.

**What this capture still cannot say: which regime is load and which is raid play.** The log's
last line is 14:30:37, one record before the capture window opens, so the timeline that would
label the two regimes does not exist for this session. The shape is established; the cause is
not.

### The instrument that closes it: a windowed reporter in the log, not a zone

`csvexport -u` carries `ns_since_start`, so the shape was recoverable *from the capture*. What
is not recoverable is the correlation with `Loading in at:` / `Local Raid Ended`, because the
log is the artefact with the timeline and it had nothing for this session.

So `try_get_fireport_position` accumulates into plain counters and
`report_fireport_window()` prints every 30 s, into the **log**:

    fireport-cost: calls=N total_ms=X mean_us=Y max_ms=Z rate_hz=R

Deliberately **not** a Tracy zone: this is a correctness question, not a profiling one, and it
must survive a session with no profiler attached. The window gate is a clock comparison
evaluated **before** any string is built — the `unity.h` lesson from earlier today, where a
`std::format` argument list evaluated at the call site cost 64.87 s behind a guard that read as
working.

Plain counters, not atomics: the four call sites are all inside `gameworld_update` or behind
their own `is_in_raid` check, so there is one writer on the game thread. If that ever changes
they must become relaxed atomics, because a torn 64-bit add would silently under-report the one
number this exists to produce.

### Verified separately: it cannot run outside `is_in_raid`

Asked, so checked rather than asserted. `gameworld_update` has exactly **one** dispatch site —
`common_hooks.cpp:381`, inside `ModuleManager::apply` — and `hk_game_world_update` returns at
`:361` on `!game_state::is_in_raid` before reaching it. The aimbot's other two entry points
gate themselves: `AimbotModule.cpp:51` (`draw_overlay`) and `:98` (`application_update`).

All four call sites of `try_get_fireport_position` — `AimbotModule.cpp:315`,
`skeleton_visibility.h:1567`, `EspModule.cpp:5460`, `EspModule.cpp:5615` — sit inside one of
those, so there is no path to it from outside the gate.

**Which does not answer the loading-screen question**, and the distinction is the whole point:
`is_in_raid` is set TRUE from inside `hk_game_world_update` the moment `MainPlayer` is
non-null (`game_state.h:50-57`), which is *before* the map streams. The gate is real. It is not
a load gate.

---

### 1. `hk_initiate_shot` had NO zone at all, and it is the shot path

```
aimbot::initiate_shot                     whole hook
aimbot::initiate_shot:player_field        get_field("_player")
aimbot::initiate_shot:fireport            try_get_fireport_position, re-derived at fire time
aimbot::initiate_shot:direction           to_target + the finite/length guards + normalize
aimbot::initiate_shot:stale_direction     the FALLBACK branch, when the fireport read failed
aimbot::initiate_shot:tp_bullet           should_tp_bullet
aimbot::initiate_shot:game_call           o_initiate_shot, the game's own work
```

This is the only aimbot code that runs on the game's shot rather than on our
frame, and it was invisible in every capture taken so far. A capture showing the
aimbot costing nothing and the game hitching could not distinguish *"the aimbot
did not cause it"* from *"the aimbot caused it here"*.

Two of the seven are not just about cost. `:stale_direction` is a **different
answer**, not a slower version of the same one -- reaching it means the fireport
read *failed*, which during a load it may do for tens of seconds, so a capture
with that zone hot is showing a fallback carrying the traffic. And `:fireport` is
**not covered by the `hands_not_firearm` gate** added in 0.46: that gate is local
to `gameworld_update`. Deliberate for now, because a shot during a load is not
something a player does -- and zoned rather than changed, so a capture can say how
often it is actually reached before anyone decides whether it needs one.

### 2. `local_player_transform` split into its three hops

```
aimbot::lpt:game_object   component_get_game_object
aimbot::lpt:transform     gameobject_get_transform
aimbot::lpt:pos           transform_get_pos
```

The whole read measured **118.75 µs mean / 51.24 ms max** in `+7` and ~1 µs in
`+5`. One number cannot say which hop degrades when the player object is being
torn down, and they will not degrade together: the first two are pointer walks,
and only `:pos` can force Unity to bring a transform hierarchy up to date. That
is the same class of read as `Bifacial.get_position`, which is the 180 s finding.

### 3. The pen walk's two per-layer MANAGED reads, split from the ray

```
skeleton_vis::pen:resolve_ballistic    the game's Shot.TryGetBallisticCollider
skeleton_vis::pen:read_penetration     PenetrationLevel / PenetrationChance
```

This is the one that answers the question the whole thread started from. Until
now the walk's cost could only be attributed to **raycasts** --
`occlusion_linecast` was measured and the two managed reads that follow it were
not -- so "is the pen check expensive because of the rays or because of reading
the collider" was not measurable, only arguable.

`resolve_ballistic` is the honest suspect for *"costs more with more layers"*:
it is Unity's `GetComponentInParent` running on the managed side, once per layer,
on the game thread, and **every `+7` log line says `(game-resolved)`**, so it is
taken on every layer of every walk and the fallback hierarchy walk beside it is
effectively dead. `classify_blocker()` -- the part that was in question -- is pure
arithmetic, `min(1, a+c)` plus three gates.

### Also: `aimbot::application_update` was unzoned

It is the only place the aimbot's state is *cleared*, and only when
`!is_in_raid`. If the flag lags teardown, this is the code that has to keep
running past the point where the objects it holds are being destroyed -- which is
the question the overlay workstream is on, from the other end.

**Zone census: 116 `TA_ZONE_N` sites, 113 literal names, 16 files** (was 101/98).
`aimbot::*` is now 36. The parallel session added `TA_ZONE_SITE` to
`tracy_bridge.h` in the same window -- a per-caller site dimension on
`skeleton_vis::fireport:get_position`, which replaces the bare zone on that line
and keeps its name. Complementary, and the count above does not include it.

**A collision worth recording.** Their edit landed in `skeleton_visibility.h` at
17:07 while I was editing the same file, and the build failed twice with
`C2065: detail_stage_ undeclared` at lines 310 and 313 -- **lines that are prose
inside a comment**. The tell was that the error pointed at a comment: the file on
disk was not the file the compiler read. All 15 of my zones survived their write.
What I did about it is worth copying: the wait loop now requires **both** no
build processes for 50 s **and** no writes to the four shared files for 90 s.
Process-quiet alone is not file-quiet when two agents edit the same header, and
the symptom looks like a syntax error rather than a race.

`Prod|x64` clean, 0 errors, 0 warnings. `tools/tests` **210 passed**.

---

### 0.49 The fireport was still 202 s after gating it, because there were two call sites and I gated the cheap one

`next_next_next_day+8+transit+crash.tracy`, 2026-10-04 18:39. First capture with
the `hands_not_firearm` gate (0.46) and the first with `TA_ZONE_SITE`.

    aimbot::fireport_resolve            incl  0.00 s   2,108 calls      1.9 us mean
    aimbot::visibility_origin_resolve   incl 202.14 s   9,355 calls  21,608 us mean  80.86 ms max
    frame::AimbotModule::gameworld_update incl 202.67 s  9,354 calls

**The gate worked. It just was not on the path that cost anything.**
`aimbot::fireport_resolve` went from 310.59 s to 0.00 s. Everything that remained
was the fireport read inside `try_get_visibility_origin`'s own memo -- the fourth
caller, which 0.46 did not touch -- at **99.7% of the function**.

0.46's own note named it and then under-weighted it: *"called from here
unconditionally, and AGAIN inside `try_get_visibility_origin()` via its own memo
... on these numbers it is worth at most half of 310 s."* After the gate it was
**100% of what was left**. The memo is reached only when `has_rig` is false --
an unpopulated rig IS the loading screen -- so the one condition that triggers it
is the one that makes `Bifacial.get_position()` cost 40-72 ms.

### Three fixes

**1. `try_get_visibility_origin` takes `allow_fireport_read`, default true.**
ESP's two call sites and any future one are unchanged; the aimbot's
`gameworld_update` passes `!hands_not_firearm`. What it costs: with no reference
point `has_ref` stays false and the camera trust test cannot run, which is the
documented house rule for that case already ("cannot rank it, do not guess",
camera stands). Not a new degradation -- the existing one, reached deliberately
instead of after a managed call that was going to be discarded.

**2. `TA_ZONE_SITE` was accepting its `name` argument and discarding it.** It
expanded to `(site), (site) ? strlen(site) : 0` and never mentioned `name`, so
every span produced a row named by `site` alone. That is why `+8` contains a row
called **`unknown` (20.69 s, 400 calls, 51.72 us mean -- the worst calls in the
capture)** and a row called `aimbot/gameworld_update` (181.42 s), with nothing in
the export saying either was the fireport. Now composed as `name@site`, cached
thread-locally on the last (name, site) pair, so the steady state is two pointer
compares and no allocation -- the per-call `std::format` this macro's own comment
forbids.

**3. `g_fireport_site` leaked.** Set on entry, never restored, so a caller that
set no label inherited the previous one:

    aimbot/gameworld_update    11,063 calls   <- the LABEL
    aimbot::fireport_resolve    2,108 calls   <- the zone, on the SAME two lines

A 5x over-count **pointing the fix at the wrong function**: the memo that carried
the 202 s was reported as the aimbot's, and the aimbot's real calls were
undercounted. Now `FIREPORT_SITE("...")`, an RAII guard that restores on scope
exit, at all three call sites.

### The crash: one frame is real, two are not

    frame 3  0x1BA5F8  AimbotModule::gameworld_update +0x10B8
    frame 4  0x1960D1  ModuleManager::apply +0xE1
    frame 5  0x2AA732  reported as hk_game_world_update +0x352
    frame 6  0x2AA883  reported as the lambda inside hk_game_world_update +0x33

`AimbotModule::gameworld_update` is at RVA 0x1B9540, so `+0x10B8` is 0x1BA5F8, and
the byte there is:

    0x1BA5F6   call rax
    0x1BA5F8   nop                    <-- the reported frame

A `nop` immediately after a `call` is a **return address**, which is the check
`tools/pe_disasm.py`'s docstring says to apply before believing a frame. So frame 3
is genuine: an indirect call through a cached function pointer, preceded by three
null checks, so not a null call.

**Frames 5 and 6 are not `hk_game_world_update`.** The map puts it at RVA
**0x2AB170**; those two are 0xA3E and 0x8ED *below* it and resolve to
`asset_bundles::start_load +0xDD2` and `asset_bundles::check_progress +0x43`. The
outer context is the game's **asset bundle loader**, and a chain running from there
into our module hook cannot be a real call chain -- our hook is called by the
game's world update, not by its bundle loader.

**What cannot be said.** The probe's own line says it: *"scan of stack words, not
an unwound stack"*, and the fault was `ACCESS_VIOLATION WRITE of 0x6` at
`faulting rva=<outside this module>` on tid 29848, after ~8,850 `0xE06D7363`
exceptions on that same thread. **The fault was not proven to be in our code**, and
I am not going to name a culprit from a stack-word scan.

**The lead worth taking.** `xref_global.py` on the callee's global (0x441248)
finds exactly **one** writer, at 0x59D0D inside
`?init@?A0x10f3e34b@@YAKPEAX@Z +0xBED` -- a function-local static's dynamic
initialiser. **I did not identify which static.** And global A (0x5D64B8) is
**zeroed at `AimbotModule::application_update +0xA6`**, which is the `!is_in_raid`
state-clear branch: two paths on different ticks, one zeroing a cached pointer and
one calling through cached pointers, gated by a flag the log already shows lagging
teardown (`cam-choice` still reporting 9 s after `Local Raid Ended`).
## 1. The deployment layout is now one folder

**This is the headline change.** Everything the mod reads or writes lives under
`ta\`, next to the three DLLs:

```
<deploy>\
    TarkovAddons.dll
    TarkovLauncherBypass.dll
    vk_swiftshader.dll
    ta\
        compatibility\profiles\     per-build IL2CPP manifest
        launcher.cfg                shared config
        offsets.cfg                 legacy IL2CPP fallback
        patterns.cfg                signature overrides
        lang\*.json                 fallback translations
        maps\*.json, *.svg          fallback minimap assets
        configs\<config>            your settings
        chams\tarkovutils\          chams asset bundle
        tarkov_prices.json          item price cache
```

Uninstall is now "delete the deployment folder", and the config is a file anyone
can find.

`configs\` and `chams\` were added after the first cut. `ta\` mixes shipped
read-only data with data rewritten at runtime, and the user's settings are the
one file here someone may want to find, copy, diff or restore — burying it among
the shipped files makes it easy to mistake for something the mod owns and
replaces on update. `configs\` separates "yours" from "ours" the same way `ta\`
separates data from the DLLs, and makes "back up your settings" one folder. The
migration also moves a config already sitting directly in `ta\` into
`ta\configs\`, so a 3.2 install that has run once does not silently reset to
defaults when this lands.

**Why a subfolder rather than the DLL folder itself:** a re-deploy or a repair
that replaces the DLL then has no need to guess which other files are the user's
and must be preserved.

**Logs stay next to the DLL**, not in `ta\`. They are diagnostic output, and
"send me the log next to `TarkovAddons.dll`" is a request anyone can act on. The
Debug Log menu panel reads that same path.

### Your existing settings are imported automatically

On first start the mod creates `ta\` and *moves* the pre-3.2 files into it, from
both old locations:

| From | What |
| --- | --- |
| `%APPDATA%\TarkovAddons\` | configs, `tarkov_prices.json`, unpacked maps, `tile_cache\` |
| the deployment folder | `launcher.cfg`, `offsets.cfg`, `patterns.cfg`, `lang\`, `maps\` |

Properties, all deliberate:

- **Never overwrites** anything already in `ta\`. If a file exists in both
  places, the `ta\` copy wins and the stale one is left alone rather than deleted.
- **Never deletes a legacy directory** — only the individual files it moved.
- **Falls back to reading the old locations** if `ta\` cannot be created, so a
  read-only install loads its settings instead of silently resetting to defaults.
- Logs every file it touches, and the count of what it imported.
- If `ta\` is not usable it does nothing at all, rather than half-migrating.

You do not need to reinstall. Existing installs converge on next launch.

### Path probing collapsed

Because there is one data folder, the search lists went away:

| | Before | After |
| --- | --- | --- |
| Price cache read | 8 paths, 6 of them CWD-relative | 3 |
| Minimap asset search | 9 directories, 3 CWD-relative | 2 |
| Translations | ~10 candidate directories | RCDATA, then `ta\lang` |

The CWD-relative probes (`tarkov_prices.json`, `../BsgLauncher/...`,
`maps`) meant the folder that got used depended on where the process happened to
be launched from. They are gone.

`launcher.cfg` overrides still win where they always did: `marketJson=`,
`mapsDir=`, `langDir=`.

---

## 2. Bugs fixed

### The committed tree did not compile

`module/hideout_reflection.h` included two paths that do not exist:

```cpp
#include "../eft_api.h"         // the file is module/eft_api.h
#include "../../il2cpp/unity.h"  // the file is TarkovAddons/il2cpp/unity.h
```

Corrected to `"eft_api.h"` and `"../il2cpp/unity.h"`. This is not a regression
introduced by 3.1/3.2 work — the tree at `a3307eaf` could not be built at all.

### Memory safety

- **`wide_to_utf8` wrote one byte past its buffer** (`util/module_paths.h`).
  `WideCharToMultiByte` was called with `-1`, which reports the byte count
  *including* the terminating NUL and then writes that many bytes — into a
  buffer declared one byte smaller. Now passes an explicit character count.
- **`always_on.h` wrote one element past the end of an array**: the loop
  condition was `i <= m_i_count` rather than `i < m_i_count`.
- **`unity::dict` indexed without bounds checks.** Added an `index_in_range`
  guard; an out-of-range index now returns null instead of reading past the
  bucket array.
- **`AimbotModule::show_cone` was never constructed** (`module/impl/AimbotModule.cpp`).
  `0xC0000005`, READ of `0x50`, at `draw_overlay+0xCA` on the render thread, on the
  first frame in a raid. The member was declared, documented and dereferenced, and
  its i18n key was already in all 19 `lang/*.json` — everything except the one line
  that creates it, so it held **indeterminate** memory, not null. Fixed by adding
  it to the constructor's init list, and the trap is disarmed for the next
  omission: all 11 raw config pointers now carry `= nullptr`, so a future miss is
  a deterministic null dereference at a known line rather than a wild read.
  `tools/audit_config_pointers.py` checks every config pointer in every module
  header; the count is re-derived from the tool by
  `tools/tests/test_doc_counts.py` rather than quoted here, so this entry cannot
  go stale. Same shape as the `hook_method` null write above, and the same lesson:
  fix the call site *and* make the mistake impossible to express.

### Correctness

- **`QuestModule` dereferenced `_questsData` without a null check.**
- **`WeaponBuilderModule` validated at build time but not at consume time**, so
  a stale index could read out of bounds. Bounds are re-checked on use.
- **`i18n::tr()` lost its mutex** at some point, leaving a `std::string`
  translation map read concurrently from the render and network threads. Restored.
- **`hook_change_health` computed a clamped damage value and then discarded it.**
  It walked `_bodyState` by reflection on every damage event, clamped vital parts
  to 1 HP, and then forwarded the *unmodified* `delta` — so the entire walk was
  wasted work that changed nothing. It is now an explicit passthrough, with the
  old clamp preserved as commented-out code and a note on why it should not be
  switched on blindly (it is a second damage path on top of `hook_kill`, which
  already blocks death outright).
- **Debug logging was on by default.** The `DEBUG` switch defaulted to `true`, so
  every release build wrote a full diagnostic log. Now off; the Debug Log panel
  toggle still turns it on.
- **Dead `any_null` branch** in the item-lookup path removed.

### A trap worth knowing about

`windows.h` defines `min` and `max` as function-like macros, which poisons
`std::min(a, b)` — it fails to compile with *"expected unqualified-id before «(»"*.
The fix is the explicit-template form `std::min<T>(a, b)`. Four sites used a bare
`min`/`max`; all now use `std::min<T>` / `std::max<T>`.

My first attempt at this fix was itself wrong (I used bare `std::min(a, b)` and
only caught it by compiling against simulated MSVC macros).

### Build and logging

- The per-config post-build steps were collapsed to one unconditional step, with
  a guard so the Debug/Release configs — where `OutDir == IntDir` — do not copy
  the DLL onto itself (which returns errorlevel 1 and would abort the rest).
- A locked DLL now prints a useful warning instead of failing the build silently.
- The Debug Log panel read a hardcoded `C:\tarkovaddons_log.txt` while the logger
  wrote elsewhere. Both now resolve to the same file next to the DLL.

---

## 3. New subsystems

### Compatibility profiles

Per-game-build manifests replace hardcoded offsets as the primary resolution
source.

- `compatibility/profiles/<version>/manifest.json` — symbols per game build
- `tools/manifest_tool.py`, `tools/manifest.schema.json`, and a test suite
  (`tools/tests/test_manifest_tool.py`) to author and validate them
- `tools/parse_pdb.py`, `tools/parse_dump_cs.cs`, `tools/ida_extract_patterns.py`
  for extraction
- `il2cpp/compatibility_profile.h` — the in-mod loader

The launcher's disabler is now manifest-only: it no longer carries its own
hardcoded target offsets. `offsets.cfg` / `patterns.cfg` are demoted to a legacy
seed for builds with no manifest.

The bypass reads its manifests from `ta\compatibility\profiles\`, matching the
in-game DLL.

### Hideout automation

`module/hideout_reflection.h` (reflection layer) and
`module/impl/HideoutAutomationModule.h` (the automation itself).
`HideoutModule.h` grew substantially and is now actually compiled.

### Icebreaker scenario

`module/impl/IcebreakerScenarioModule.h`.

### Optics lens pipeline — **not audited**

`module/optics_lens_pipeline.h` (~2200 lines) plus a large `EspModule` rework.

**This code was deliberately left untouched.** An optics rework is in progress
elsewhere, so the cleanup pass skipped it rather than colliding. It is *not*
covered by any of the fixes or dead-code removals above. See the open-items list
in §6 for the specific defects that are known and still present in it.

### Other

- `module/game_item_db.h` replaces `assets/item_database.h`
- `util/tracy_bridge.*` plus vendored Tracy — opt-in profiling
- `util/linalg.h`, `config/FloatSliderEditableValue.h`
- `build.ps1` and the `tools/` Python toolchain

---

## 4. Dead code removed

`ISIL-references/` and `external/` are excluded; everything below is first-party.

### Files

| Removed | Lines | Why |
| --- | --- | --- |
| `il2cpp/generated_bindings.h` | 9699 | Unreachable, no generator, 126 methods share one offset |
| `assets/embedded_assets.h` | 22461 | No generator, duplicated data already in RCDATA |
| `assets/menu_background_bytes.inc` | ~11.4 MB | A 1.9 MB PNG stored a third time, as one-byte-per-line hex — and *tried first*, ahead of RCDATA |
| `assets/Black division background.jpg` | 200 KB | Zero references, not in the `.rc`, not in the project |
| `util/hash.h` | — | Unused |
| `lib/detours.lib` | 844 KB | Unlinked once SafetyHook landed |
| `lib/d3dx11.lib` | 14 KB | Linked, but no D3DX11 API is called anywhere in the tree |

`TarkovAddons/lib/` is now empty and removed from the build.

Also removed: `external/detours/`, `hooks/`, `gui_dev/`, `assets/item_database.h`,
and the nested duplicate `TarkovLauncherBypass/TarkovLauncherBypass/` project
directory (the bypass was flattened one level).

### Functions

- `QuestModule::complete_all_impl` and its `queue_unlock_all` flag — no call site,
  no UI button. The other three quest actions are unaffected.
- `il2utils::hook_vtable_method` — a `[[deprecated]]` shim with zero call sites.
- `TA_FRAME` — defined twice (once per `#ifdef` branch), called zero times.

### Archived rather than deleted

`module/always_on_deprecated.h` (224 lines) holds the dead
`hk_transit_point_move_next` hook body and three unused signatures. It is not
compiled and not included; it is kept because the investigation into it took
real time and the reasoning is worth preserving. `always_on.h` went 1885 → 1763
lines with all 24 installed hooks still live.

### Deliberately kept

`config/FavoritesValue.h` (132 lines) has no references, but it is a complete,
plausible feature rather than a stub. Kept.

---

## 5. One embedded-asset mechanism

The background image, all 19 locales, and all 22 minimap assets are compiled
into the DLL as `RCDATA` (see `assets/menu_background.rc` — id 101 for the
background, 1200–1221 for maps, 1300–1318 for locales). Verified id by id
against the on-disk set: 12 map `.json` + 10 map `.svg` = 22. `laboratory` and
`labyrinth` have no SVG, by design.

RCDATA is now the single mechanism. Previously three different code paths walked
the resource section, each with its own bounds handling. They are collapsed into
`util/pe_resource.h`, which validates every step.

On-disk copies under `ta\lang` and `ta\maps` are still deployed, as the fallback
and so the files remain readable and editable. Translations resolve RCDATA first,
then `ta\lang` — so they work even if the resource section is unavailable.

### The RCDATA path never actually worked, and a harness did not catch it

Worth stating plainly, because it is a lesson about the verification in §6.

`pe_resource::rcdata()` was being called with `self_module = nullptr` by both
`util/i18n.cpp` and `module/minimap.h`. With a null module its Win32 fallback
called `FindResourceW(nullptr, ...)`, which searches the **game executable**, not
the mod — so the resource lookup returned nothing and RCDATA silently never
loaded. The deployed on-disk copies in `ta\lang`, `ta\maps` and the background
PNG hid the failure completely: every feature worked, via the fallback, so
nothing looked wrong.

`rcdata()` now resolves the module from the call's own code address
(`GetModuleHandleExW(FROM_ADDRESS)`, validated against the PE headers, with a
`VirtualQuery`/`AllocationBase` fallback for a fully manual-mapped image with the
LDR entry unlinked) — which is what `menu.cpp` was already doing for the same
reason. The fix is confirmed with 15/15 assertions against the real built DLL,
mapped the way a manual mapper would.

**My RCDATA harness tested the walker in isolation and passed.** It proved the
bounds validation and the enumeration logic. It did not exercise the *call
sites*, so it was blind to a `nullptr` that made the whole mechanism a no-op.
A test that passes while the feature it guards has never run is worse than no
test, because it manufactures confidence. The call site is the thing that needed
testing.

### The image-base lookup had one gate, and both of its answers went through it

The `self_module = nullptr` bug above was fixed and then the minimap still
reported **22/22 RCDATA payloads missing** — every embedded map, at DEBUG level,
followed by one ERROR saying the reader could not find a PE image base.

The packages were never at fault. Both the previously deployed DLL and the new
build contain all 42 `RT_RCDATA` entries (`101`, `1200`–`1221`, `1300`–`1318`)
with sane sizes, and `util/i18n.cpp` reads nineteen of them through the *same*
`pe_resource::rcdata()` in the same process, minutes earlier, successfully. So
neither the packaging nor the walk's arithmetic could be it, which left
`image_base_from()` — upstream of every payload.

That function had two sources, and the real problem is that they were not
independent:

```
GetModuleHandleExW(FROM_ADDRESS) ─┐
                                  ├─> looks_like_pe_image() ─> is_readable() ─> VirtualQuery()
VirtualQuery().AllocationBase  ──┘
```

Both answers had to clear `is_readable()`, and `is_readable()` began with a
`VirtualQuery` and returned `false` when it returned nothing. One call that comes
back empty therefore rejects a perfectly valid `HMODULE` *and* the
`AllocationBase`, and there is no third source left to try — which is why the
failure was total rather than partial, and why 22 identical messages said
nothing about which of the two things had gone wrong.

Three changes, in `util/pe_resource.h`:

- **`is_readable()` no longer depends on `VirtualQuery` alone.** `VirtualQuery`
  stays the fast path; when it fails, says the region is not committed, or
  reports a range spanning past the region, readability is answered with
  `ReadProcessMemory` against our own process, which reports a fault as a return
  value instead of raising. A blinded or intercepted `VirtualQuery` can no longer
  take the reader down.
- **A third source: `scan_back_for_image_base()`.** Walk backwards one page at a
  time from the code address for the PE header of an image that *contains* it —
  the canonical manual-mapper recovery. It needs no loader list and no
  meaningful `AllocationBase`, so it still answers when the other two are
  blinded. The containment test (`base <= address < base + SizeOfImage`) is what
  makes it safe: a naive scan settles for a *neighbouring* image's headers and
  then walks the wrong `.rsrc`, which is a silent wrong answer and worse than the
  failure being fixed.
- **`last_failure()` is `thread_local` and names each source.** It was one shared
  `const char*`, written by the failing lookup and read once after — from a
  render thread that runs it 22 times while `i18n.cpp` and `menu.cpp` call it
  from others, so another thread could overwrite the reason in between. The old
  comment called that a benign race on a diagnostic string; it is not benign while
  the diagnostic is the only evidence of a total failure. The reason is now
  formatted into a thread-local buffer and reports what each source actually
  said, which is the difference between "the loader lists do not contain us" and
  "both sources answered and their answers were rejected as non-headers" — opposite
  fixes.

Also fixed while in there: `child_directory()` validated only that a resource
directory's *offset* fell inside `.rsrc`, not that its 16-byte header did, so a
directory at `section_size - 1` was returned and the caller immediately read
`NumberOfNamedEntries` out of bounds — the exact class of bug this function was
extracted to eliminate.

### It did not work. The diagnostic is what proved it.

The first fix was not enough, and the log from the next run is why this section
appears twice.

The diagnostic printed all three sources failing at once, for an address
`base + 0x1057A0` — squarely inside `.text`:

```
GetModuleHandleExW(FROM_ADDRESS) -> a handle that is NOT a PE image header
VirtualQuery().AllocationBase    -> an AllocationBase that is NOT a PE image header
Backward page scan (64 MiB)      -> no PE header whose SizeOfImage contains it
```

and the surrounding log settles what that means:

- `crash probe: armed, this module at 0x7FFA37B70000 mapped extent 0x96F000`
  — 19:30:31, from the same `GetModuleHandleExW(FROM_ADDRESS)` call.
- `i18n: available languages: en, ru, … sk` — 19:30:32. The same reader had just
  read **19 payloads** out of this image.
- the minimap's 22 payloads, gone — 19:34:00, on another thread.

All three sources validate through `looks_like_pe_image()`, so all three dying
together says one thing and one thing only: `image_extent_at(base)` had started
returning 0 for our own, still-mapped, still-executing image. The backward scan
passed the base page on its way down — it is only 1 MB below the code address —
and did not accept it either. And `probe_readable()` could not rescue it, so it
was never a `VirtualQuery` problem at all: the header read itself stopped
answering. No amount of reading it better from 19:34 onwards was going to help.

**The fix is to stop asking.** The image base is a constant for the lifetime of
the module, and the loader *hands it to us*: `DllMain`'s `hModule` **is** the
base, at the one moment its headers are guaranteed readable.

`pe_resource::remember_image_base(hModule)` now runs first thing in
`DLL_PROCESS_ATTACH`, validates the headers while it still can, and stores
`{base, SizeOfImage}`. `image_base_from()` consults that before any query, and
the containment test — `base <= address < base + SizeOfImage` — is done on
integers. **Serving the captured base reads no headers at all**, so nothing that
happens later can invalidate it. A failed capture stores nothing and the query
sources answer as before, which is the old behaviour and strictly better than
caching something unvalidated.

This is the same pattern `module_paths::init()` already uses for the DLL's
on-disk path, for the same hazard, already written down there: loaders hide the
module from the module lists "right after LoadLibrary returns". This one is
simply reached later in time.

Two smaller things came out of the same round:

- **The diagnostic now reports facts, not conclusions.** "not a PE image header"
  was an *inference* from a failed validation, and it hid the only interesting
  part: an unreadable page, a wrong magic, a bad `SizeOfImage` and a hijacked
  answer all read identically. It now prints the raw `VirtualQuery` fields
  (`Type` / `State` / `Protect` / `RegionBase` / `RegionSize`) for both the code
  address and the allocation base, the magic at each candidate, the loader's own
  handle and extent, and whether the init-time capture is populated. One run of
  *that* would have named the cause on 19:30 instead of on 19:34.
- **The failure buffer grew to 1024 bytes.** The one line that explains a total
  failure is the only evidence there is; truncating it to fit defeats it.

### Coverage for the reader

`tools/harness/pe_resource_test.cpp` + `run_windows.bat`: **55 assertions**, all
passing, compiling the real header against real `RCDATA` compiled in by
`rc.exe`. It exists because this failure was so hard to diagnose from logs
alone, and `run.sh` could not cover a Win32-only file — the excuse that it "had
no coverage" was wrong: it needs a Windows *host*, which is what this is.

Its decisive block captures a base, then makes the header page `PAGE_NOACCESS`
and blanks the body, so all three query sources fail exactly as they did in the
game — and asserts the captured base still answers. Seven guards are validated
by negative control, i.e. by reverting the behaviour and confirming the harness
fails:

| Reverted | Result |
| --- | --- |
| captured base dropped from `image_base_from()` | 54/55, exit 1 |
| cached base served without a containment test | 53/55, exit 1 |
| capture stores an unvalidated base | 51/55, exit 1 |
| containment guard removed | 41/43\*, exit 1 |
| third source (`scan_back_for_image_base`) removed | 42/43\*, exit 1 |
| `is_readable()` back to `VirtualQuery`-only | 41/43\*, exit 1 |
| `last_failure()` shared, not `thread_local` | 42/43\*, exit 1 |

\* counted against the 43-assertion file as it stood before the captured-base
block was added.

Two of those controls caught tests that were passing for the wrong reason, and
the test file records both where they happened: the thread test read its reason
before the worker had been scheduled, and the "spans two regions" assertion used
two pages with identical protections, which `VirtualQuery` merges into a single
region. Both now have forcing conditions. A test that cannot fail is worse than
no test.

**What is still not covered:** an intercepted `VirtualQuery`. It is an imported
function, so interposing on it would mean redefining a `dllimport`. The specific
claim "a blinded `VirtualQuery` cannot take the reader down" is argued from the
source rather than asserted — and, per the run above, it was the wrong theory
anyway.

---

## 6. Known open items

Listed honestly rather than buried. Nothing here is fixed in v3.2.

Each item below was re-verified against the code while writing this section, and
items that did not survive that check have been left out — see the note at the
end.

### 1. A confirmed null-pointer write — fix this first

`module/production_panel_probe.h`, `production_panel_install()`. Crash confirmed
from a minidump: `0xC0000005`, WRITE violation at address `0x0`, faulting at
`TarkovAddons.dll + 0xEBA90`. It went misread as a chams asset-bundle failure for
several sessions because both run in the same `ModuleManager` dispatch.

The cause is a trap in `il2utils::hook_method`, whose last parameter is taken
**by value** and is meant to be the *address* of the caller's orig-pointer. Every
other call site passes `&o_...`, so `T2` deduces to pointer-to-pointer and the
store lands in the caller's variable. Four calls in `production_panel_probe.h`
omit the `&`, so `T2` deduces to the *function-pointer type* — `original` holds
the **value** of `orig_show_contents` (null on first install), and the store
becomes `*(void**)nullptr`. `reinterpret_cast<void**>` on a function pointer is
legal on x64, so it compiles silently.

Adding the four `&` fixes the crash. **The fix worth taking is to make the
contract unfailable** — take `T2& original`, or an explicit `void**` — so a bare
function pointer stops compiling. Adding the `&` leaves the same trap armed for
the next caller.

> **Superseded:** this section originally said `util/crash_probe.h` "should come
> out once the crash is verified fixed". That is no longer the decision — the
> probe is **retained as a standing diagnostic**. The justification has changed
> twice since, and the version quoted here was itself wrong:
>
> *This said* "WER is disabled machine-wide", which stopped being true on
> 2026-10-03 when WER was re-enabled. The conclusion survives anyway, for a
> sharper reason: **WER reports the faulting module, the fault offset and the
> thread, but not `ExceptionRecord.ExceptionInformation[1]`** — the address that
> was actually unreadable or unwritable. That one field is the whole difference
> between "somewhere in here" and a diagnosis, and it is the field the probe
> prints first. It is what located the 2026-10-03 12:38 crash.
>
> What is left of the original reasoning still holds: this project builds no
> standalone executable, and a fault inside the game process is a one-shot event
> with no attached debugger. `tools/probe_test` is now a partial exception — a
> standalone harness that exercises the probe against a real process.
>
> The probe's header and arming comment no longer carry the TEMPORARY banner. See
> `AGENTS_TODO.md` §0, and §5.16 for the one class of crash it provably cannot
> see.

Full analysis in `AGENTS_TODO.md` §0.

### Launcher bypass

- **The HWID check is never patched, and the warning says why it isn't.**
  `globals::PATCH_WINDOW` is 32 — the number of bytes `remote_bytes_match` reads
  from the live module — but the manifest's `hwid_check` pattern is **33 bytes**
  (the longest of all 19 symbols; the next longest is 29). `pattern_matches`
  bounds-checks correctly and returns `false` at byte 32, so the check can never
  succeed. `spoofer.cpp` then logs *"rejected by byte check against the live
  module - check left alone"*, which reads like the live bytes didn't match. They
  did. The window is one byte too small. Either raise `PATCH_WINDOW` to 64 or
  split the validation. **This fails safe** — the check is left in place — so the
  consequence is a feature that silently does nothing, not a crash.
- **The LDR module walk reads the wrong structure.** `injector.cpp:68-80` takes
  `InLoadOrderModuleList.Flink` as the address of an `LDR_DATA_TABLE_ENTRY`.
  `Flink` points at the *next entry's* `InLoadOrderLinks` field, which is not the
  start of the entry. Every field read from there is offset wrong. The correct
  address is `Flink - offsetof(LDR_DATA_TABLE_ENTRY, InLoadOrderLinks)`.
- **`CloseHandle` is called on a remote module base address.** At
  `injector.cpp:277`, `found_module` is `me32.modBaseAddr` from a toolhelp
  snapshot of the *game* process. That is a pointer in another process, not a
  handle in this one. `CloseHandle` on it either fails or, by coincidence, closes
  an unrelated handle in the launcher. Line 272 (`CloseHandle(snapshot)`) is
  correct; 277 is not.
- **`find_module` iterates past its own array.** `disabler.cpp:47` declares
  `HMODULE hMods[1024]` but bounds the loop with `cbNeeded / sizeof(HMODULE)`,
  and `cbNeeded` is the size needed for *all* modules in the target. A process
  with more than 1024 modules would read off the end of the stack array. Real
  game processes are far below that, so this is latent rather than live, but the
  bound should be `min(cbNeeded, sizeof(hMods))`.
- **x86 calling-convention mismatch in the HWID spoofer.** In `spoofer.cpp`,
  `oGetFn` (`:273`) and `oGetSystemFirmwareTable` (`:159`) are function pointers
  declared with no calling convention, so they are `__cdecl`, while their hooks
  `hkGetFn` (`:275`) and `hkGetSystemFirmwareTable` (`:161`) are `__stdcall`. The
  SafetyHook trampolines are retyped to the cdecl pointer, so on a stack the real
  `__stdcall` callee pops the arguments *and* the cdecl caller pops them again.
  **Moot as of the x64-only cleanup** — see below. Recorded because the mismatch
  is still in the source and would return the moment an x86 configuration is
  added back.

### Optics / ESP

Untouched on purpose — see §3. Known and still present:

- `dual_active` has dead branches in three sites, and those dead branches are the
  only optic-aware path in each, so enabling the feature as written would not work.
- `main_player_` is declared at `EspModule.h:678` with no initializer and is read
  at `:5071` and `:5122` inside the lens pipeline, while the first assignment is
  at `:5669`. If the lens pipeline runs first on a given frame, that read is of an
  indeterminate pointer. Order-dependent, so not proven to fire every run.
- A packet-pool race in `optic_lens_pipeline` (identified during the earlier
  audit, not re-verified in this pass).

### Verification

**Status: the x64 build now passes.** All x64 configurations of all three
projects (`TarkovAddons`, `TarkovLauncherBypass`, `vk_swiftshader`) compile and
link with zero errors, via the solution and per-project.

The first pass here was `-fsyntax-only` plus harnesses, and that was not enough —
see §5. Building is what surfaced the two defects reasoning had missed:

- `menu.cpp` carried a leftover `static const unsigned char menu_background_png[];`
  from this changelog's own background cleanup: a definition of incomplete array
  type with no initializer, which is ill-formed C++. Nothing referenced it, and no
  syntax check objected, because the error only appears once the declaration is
  actually reached in a compiling TU with the include removed.
- All four `Win32` configurations of the bypass failed with C2039 on
  `CONTEXT::Rip`, which only exists in the x64 `CONTEXT` layout. They were dead
  and are now deleted rather than repaired. Nothing had caught it because nothing
  had ever built them.

| Harness | Covers | Result |
| --- | --- | --- |
| migration | 9 scenarios driving the real `module_paths.h` / `data_migration.h` against real directories, including a 3.2 config being found when the move never happens | 32/32 |
| RCDATA | walker, then the call sites, against the real built DLL mapped as a manual mapper would, byte-identical payloads | 15/15 |
| deploy script | the `ta/` half of the post-build, under `wine cmd` — result tree and file counts | pass |
| i18n order | RCDATA-before-disk resolution | pass |
| `wide_to_utf8` | the overflow fix, at the boundary size | pass |
| config parser | the `key;value;favKey;fav` token walk against real save output | pass |

**A successful build establishes no runtime behaviour.** Everything below still
needs one launch: the bypass hook install path, the `"Built-in minimap assets
unpacked: … (22/22 files)"` line (whose *first* appearance is the proof RCDATA
works), chams, and the `ta\configs\` result against a real install.

Details in `CLEANUP_AUDIT.md` and `AGENTS_TODO.md`.


### Claims that were dropped

Kept here so the same ground is not re-covered: three items from the earlier
audit turned out to be wrong when re-checked and are **not** defects.

- `HideoutAutomationModule` "calls `GetProductionRecipes` unthrottled every
  frame" — no. `refresh_schemes` guards on `schemes_task_`, issues a new request
  only when nothing is in flight, and returns while the task is pending.
- `eft_ready` "is not atomic" — no. All three uses (`:187`, `:300`, `:568`) are
  inside the same function, `launch_game`. There is no cross-thread race.
- `g_active_quest_item_ids` "is unguarded" — no. `is_active_quest_item_id`
  fails open when the cache has never been refreshed, and degrades to the older
  template-flag-only filter rather than to hiding everything.


---

## 7. Version

`v3.1` → **`v3.2`**, called stable.

The config serialization format is unchanged, so this is a minor bump. The
deployment layout is reorganised but migrated automatically, so it is not a
breaking change for existing installs. `get_display_title()` in `util/globals.h`
is the single source of truth for the console title, menu title, watermark and
log header.

### 0.59 The liveness memo cost 460 µs per call on a 98% hit rate, and the camera reporter was lying

> **Renumbered 2026-10-06 from 0.22.** This and the next entry were written by a
> second session that started its own series at 0.21, colliding with the 0.20-0.22
> run that follows. Both numbers were ambiguous for as long as that stood. The pair
> moved to the two free numbers at the end of the run; nothing else was renumbered,
> so no other citation changed meaning. The 0.20-0.22 entries below kept their
> numbers because 0.23+ continues from them.

`next_next_next_day+1+crash.tracy` (61.6 MB, 2026-10-04 08:37) plus its log. Three fixes, two of which
were found by arithmetic rather than by the profiler, and one self-correction.

**A RETRACTION FIRST, because it would have been acted on.** The previous entry's
`resolve_esp_camera_frame` figure was read as a regression — 41 µs → 2,501 µs, "the hoist made it 6×
worse". **That compared this session's _inclusive_ total against the previous session's _self_**, which
is the trap `tools/tracy/README.md` names as the one that costs the most time. Measured properly:

| zone | self | inclusive |
|---|---|---|
| `eft_api::resolve_esp_camera_frame` | **0.19 s** / 14,198 calls / **13.5 µs** | 35.51 s |
| `aimbot::candidate_pick` | 0.01 s | 37.15 s |

The zone's self time went **41 µs → 13.5 µs** and calls **154,544 → 14,198**. The hoist did what it was
built to do, and the 35.51 s belongs to `candidate_pick`'s children, which the inclusive column is
counting on the way past. **Not reverted** — reverting on that comparison would have made the frame
worse while looking principled. The lesson is the README's own: one table at a time, and `-e` is not
`-u`.

**1. `unity::is_unity_object_alive`: 64.87 s, 460 µs mean, against a 98% memo hit rate.**
Two numbers that cannot both be right — a memo hit is a compare and a return. The function called
`maybe_report_native_object_memo()` on **every hit**, and that helper early-returns unless 30 s have
passed, so it reads as guarded. It is not: **`std::format`'s arguments are evaluated at the call site**,
so the formatting work happened on all 140,875 calls rather than the ~9 that print. This is
`WORKFLOW.md`'s "per-frame logging costs real time" note, in a function called per-frame from several
sites, and the zone's own comment still claimed the profile number "justified memoising this".

Fixed by gating on the cheap counter **first** — `(st.hits % kReportEvery) == 0` — so the clock read,
the `std::format` and the logging only happen every 4,096 calls. Deliberately **not** gated on
`TA_ZONE_IS_ACTIVE`: that would tie a correctness fix to whether a profiler is attached, and the cost
is real whether or not anyone is listening. Both the hit path and the post-syscall store are gated.

**2. `cam-choice` `[MISMATCH]` was a torn read in the reporter, not a missing count.** 4 lines of 9
mismatched, in **both** directions (`sum < resolves` three times, `sum > resolves` once). A sum larger
than the denominator is impossible from the closed set alone, which is what made it look like a
double-count. It was not: the reporter read all three buckets with `.load()`, computed `sum` from
those reads, and cleared them with `store(0)` at the **end** of the function — while the aimbot
resolves cameras from the game thread and the reporter runs on the render thread. Every intermediate
value is a snapshot of a different instant.

Fixed by `exchange()`-ing each bucket into a local, which takes the value and clears it in one
indivisible step, so the buckets, `resolves` and the distance accumulators all describe the same
instant. The trailing `store(0)` is **removed**, not moved: re-zeroing after the snapshot would
discard resolves that landed in between and make `sum > resolves` for real.

A `[MISMATCH]` that fires on 4 of 9 lines is worse than no check — it trains the reader to assume the
invariant is broken and go hunting a bug that isn't there.

`retract_cam_source()` added as a named counterpart to `bump_cam_source()`, so the refuse path's
`fetch_sub` is one retraction by construction rather than a raw decrement at a call site. A test
asserts **every** `fetch_sub` in `eft_api.h` lives inside that helper.

**3. The last unowned region in the aimbot is now zoned.** `frame::AimbotModule::gameworld_update` had
19.58 s of self time (1,338 µs mean over 14,630 calls) with every child attributed. Both of my earlier
hypothesis zones came back **wrong**: `main_player_method_resolve` 0.01 s and `velocity_prediction`
0.00 s over 775 calls. The cost is in the live-player scan's loop body, now split three ways:

| zone | what it isolates |
|---|---|
| `alive_player_scan:profile_fetch` | the one `get_Profile` managed call per candidate |
| `alive_player_scan:transform_walk` | component → GameObject → Transform → position |
| `alive_player_scan:candidate_insert` | the `std::map` insert, i.e. a malloc/free pair per surviving player per frame against a map cleared and rebuilt every frame |

All three needed explicit braces: `TA_ZONE_N` expands to a variable literally named `ta_zone`, and
`alive_player_scan`'s zone is still open around the loop, so a bare zone is a redefinition (C2374).
That is the third time this build has hit it, so it is now stated at each site rather than rediscovered.

**Tests.** `tools/tests/test_unity_liveness_throttle.py`, 5 cases, two negative controls that
re-introduce each shipped defect (unguarded report; `.load()` + trailing clear) and must fail — both
verified to fail for the right reason rather than passing vacuously. `tools/tests` **190 passed**.

Both flavours build clean, 0 errors and 0 warnings.

### 0.60 The aimbot resolved the camera once per candidate bone, and the pen walk could discard a real layer

> **Renumbered 2026-10-06 from 0.21** — see the note on 0.59 above. This entry
> previously sat *before* its own 0.22 in file order as well as sharing the number,
> so the pair read 0.22 then 0.21. It now reads in order.

Both found from `next_next_next_day+crash.tracy` (63.8 MB, 2026-10-04) plus its log. The
log's own pen-check lines are what made the second one visible; neither was reachable from
the previous capture.

**1. Camera resolution was 92% of the target pick, 6.9x over-called.**

| zone | calls | self | mean | max |
|---|---|---|---|---|
| `eft_api::w2s_prefer_optic:resolve_camera` | **154,544** | **6.33 s** | 41.0 µs | 15.71 ms |
| `aimbot::project_to_screen` | 153,725 | — | — | **55.72 ms** |
| `aimbot::candidate_pick` | 22,431 | — | — | 90.32 ms |

The two identical **55.72 ms** maxima place that frame's entire stall inside one resolve
call, by the exact-`max_ns` technique in `tools/tracy/README.md`. And 154,544 resolutions
for 22,431 picks is **6.9x redundancy**: the loop projects ~7 candidate bones and each
iteration re-resolved the camera from scratch.

It is not a cheap redundant read. `pick_esp_fps_camera` reaches `unity::find_camera_if_best`,
which is backed by Unity's `Camera.all` — **a fresh managed array allocation per call plus a
`GetName` per camera in the scene**. So this was an allocation per projected bone.

And it was not adaptive, so there was nothing to amortise. The `cam-choice` diagnostic says
`resolves=25696 named=25696 fallback=0 none=0 | named_multi=0 far=0 far_refused=0` — every
call succeeded by name. The 41 µs *is* the successful name walk, paid 6.9 times per pick.

Fixed by resolving once per pass: `eft_api::esp_camera_frame` + `resolve_esp_camera_frame` +
`world_to_screen_with_frame` in `eft_api.h`, and the pick loop now projects through the
hoisted value. **Once per pass, deliberately not a cross-frame cache** — the camera
legitimately changes between frames, and a stale camera is the exact failure the by-name
lookup exists to prevent.

Two details that are silent behaviour changes if got wrong, so both are asserted in
`tools/tests/test_camera_resolve_once.py`:

- the struct carries `scope_zoom` **as passed in**, not `resolve_esp_camera`'s mutated
  `out_zoom`. The optic branch calibrates against the former and the FPS branch projects
  with the latter, and they differ — `out_zoom` becomes `1.f` when the optic camera wins.
  Collapsing them would break the FPS path, and the symptom would be "ESP is offset when
  not ADS" and nothing else.
- `fps` is nulled when it equals `cam`, so the calibrator is never handed the optic camera
  as its own FPS reference.

The old wrapper is **kept**: `world_to_screen_aim_marker` and the ESP still call it. This is
a call-site change, not an API removal.

The new zone is `eft_api::resolve_esp_camera_frame`, deliberately **not** the wrapper's
`w2s_prefer_optic:resolve_camera` — sharing a name would merge "once per pass" with "once
per point" and produce exactly the meaningless average the split existed to prevent.

**2. The exit-face rule could discard a genuinely separate layer — a pen-success with no
trace.** The rule skipped a re-hit when it merely **shared an ancestor** with the previous
layer (an eight-level climb) **and** sat within `kExitFaceMaxDist` (0.4 m). A metal cage
with a cylinder inside it is one prefab, and the cylinder sits within 0.4 m of the cage's
inner face — so the cylinder was discarded as an "exit face" and **never graded**. If the
cage wall was penetrable, the walk reported `clear` straight through solid metal.

The precise test already existed and ran **second**: `layer_ballistic == prev_ballistic`. For
the cylinder that is a *different* `BallisticCollider`, so it would have counted it
correctly. The loose hierarchy test was pre-empting the exact identity test.

Fixed on both axes:

- **Normal test added**, which is what actually distinguishes the cases. A surface the ray
  is *entering* presents a normal pointing back along the ray; one it is *leaving* points
  the same way. `m_normal` is not guaranteed unit length (the occlusion path treats
  `length(m_normal) < 0.1f` as an invalid-normal test), so it is normalised, with a dead
  band at ±0.1. Degenerate/NaN returns **false** — "cannot tell" must resolve towards
  counting the layer, never towards discarding it, because the failure modes are not
  symmetric.
- **`same_object` tightened to depth 1.** The rule was written for a `_BALLISTIC_`/
  `_COLLIDER` pair on one GameObject, or under one shared immediate parent — neither needs
  an eight-level climb. Deeper than that is an assembly, not an object. The distance bound is
  still required: an earlier version with relatedness alone produced false passes in the
  *other* direction.

**Honest status: this did not reproduce.** 23 hierarchy skips in the 2026-10-04 session and
**all 23 were on the same GameObject** as the previous layer — zero cases of a different
object being skipped. The 55 `related but too far` cases were correctly counted as new
layers, so the distance safety valve is working. The diagnosis stands on reading the code,
not on evidence, and there was **no way to tell** — which is finding 3.

**3. Skipped layers were invisible in the tally, so none of the above was measurable.**
Both skip paths wrote only into the `diag` string, built solely under `log_dump`. Measured:
**23 hierarchy skips and 40 same-ballistic skips in one session, and not one appeared in any
`pen: total=` line.** A walk that dropped a real layer and one that graded it correctly are
*indistinguishable*, so the bug could not be bounded and a fix could not be verified.

Fixed with two counters, reported on the pen line:

```
| skippedLayers=63 (hierarchy=23, sameBallistic=40)
```

**Separate counters, not new `pen_stop` buckets.** `pen_stop` has a load-bearing invariant —
exactly one slot per walk, so the slots sum to the call count by construction. A skip is not
a verdict; the walk continues past it. Putting skips in `pen_stop` would break the invariant
and make every tally ambiguous. Two counters rather than one because the two paths are
different tests and a single number would hide which is over-firing.

The `diag` text now also says **which** condition failed, because `"counted as a new layer"`
on its own is the line that hid this:

```
[related and near but the NORMAL faces the ray — a new surface inside a related object, counted as a new layer]
```

**3b. Identity is not "the same surface" — a re-entry into a compound collider was free.**
The `layer_ballistic == prev_ballistic` test was the *entire* basis for "the bullet is exiting
a collider it already paid for". But pointer equality cannot distinguish two cases, because
**both return the same component**:

| | geometry | should it count? |
|---|---|---|
| **exit** | the far side of a shell | **no** — one `PenetrationLevel` describes the whole component, so charging again bills for material already crossed |
| **re-entry** | a compound shell (nested walls, a barrel, a double-skinned panel) the ray has come back around into | **yes** — the single level does not describe it; the component has more surfaces than the one number |

Identity-only assumed the benign case. Same shape of error as the hierarchy skip one level
up: **a test that names a thing rather than the property being asked about.**

Fixed with the same discriminator — the normal — asking about the *surface* rather than naming
the *object*. `if (same_collider && exiting)` skips; `else if (same_collider)` falls through
to be graded again, counting `reEntry=`. Ambiguity resolves toward grading, because the
failure modes are not symmetric: over-counting makes the wall check refuse a shot it should
allow, under-counting lets the round through material the game would stop it on.

Reported as a **third** number, because without it `sameBallistic=N` reads as "N layers
correctly skipped" when some were re-entries that should have been graded:

```
| skippedLayers=0 (hierarchy=0, sameBallistic=139) | reEntry=0
```

**4. `frame::AimbotModule::gameworld_update` had 16.75 s of unowned self time** — 729.8 µs
mean over 22,952 calls, third-largest self time in the session, with every pick-loop child
separately zoned and separately small. The cost had to be outside the loop. Two candidate
zones added: `aimbot::main_player_method_resolve` (two **uncached** name→method walks per
frame — `resolve_method` has no cache, unlike `resolve_field`) and
`aimbot::velocity_prediction` (gated on the config value, so with prediction off the zone is
absent — which is the proof the gate works). If the next capture shows the first near zero,
the cost is the scan loop's own body, which is the question the number answers.

**Tests.** `tools/tests/test_pen_exit_face.py`, 26 cases. The predicates are **executed** —
ported 1:1 and run against hand-built geometry, 15 cases including the cylinder, thin
shells, non-unit normals and the dead-band edges; expectations are derived from which way the
surface faces, not from what the old code did. The wiring is asserted on source with comments
and literals blanked, plus a **negative control** that reverts all three requirements and must
fail. `tools/tests/test_camera_resolve_once.py`, 4 cases, two negative controls (hoisting the
resolve back into the loop; reverting to the wrapper). A third pen control collapses
`same_collider && exiting` back to bare identity and removes the re-entry branch — the shape
that actually shipped — and must fail.

**5. First deployment evidence, from `pid=3560` (2026-10-04 07:46).** The counters were
worth their keep immediately, and contradicted the diagnosis:

```
pen: total=1410 ... | skippedLayers=0 (hierarchy=0, sameBallistic=139) | reEntry=0
```

**`hierarchy=0` across the entire session.** The depth-1 tightening alone took the skip count
from 23/session to **zero** — every one of those 23 was an eight-ancestor false positive, and
the normal test was not what fixed it. The normal fired 34 times, but in **31 of 34 the
rejected layer was a different GameObject**, which the tightened `same_object` already
refuses. The 20× concrete-wall case was the same GameObject re-deriving itself, resolved by
`same ballistic` immediately after — so the normal test was over-firing on multi-panel walls
at the cost of an extra raycast and a muddier log. Its value there turned out to be
**diagnostic**: it named the case, which is how the identity/re-entry distinction above was
found.

`[closed]` held on all four tallies, so the `pen_stop` invariant survived. The crash in this
session was the same `0xE06D7363` at `KERNELBASE.dll+0xC41CA`, **with no Tracy running** —
so it is not Tracy-dependent, which weakens the Tracy hypothesis from the previous session.
Separately, `ERROR quest objectives: publish_objectives threw … 'badge pass'` appeared
**462 times** (0 in the two prior sessions, 187/minute at peak); that is the Quest
Completer, not this subsystem, but at 463 of 32,159 lines it puts the pen data under a 1.4%
flood.

One assertion in the pen test matches **raw** source rather than blanked, because
`skippedLayers=` is emitted inside a string literal and the stripper blanks those by design —
making that assertion unsatisfiable would be worse than not having it.

**179 tests pass** (was 155). Both flavours build clean, 0 errors and 0 warnings. All six
zone names verified present in the shipped binary.

### 0.20 How to operate a Tracy capture, written down — and three claims in that file were wrong

`tools/tracy/README.md` is the operating manual for the profiler. It existed and was
substantial, and reading it against the artefacts produced **three wrong instructions**,
two of which had been wrong long enough to mislead. It is now corrected, and the missing
procedure is written down.

**1. "Build Debug or Release — the `Prod` configs contain no profiler at all."** Wrong.
`TarkovAddons.vcxproj` carries a deliberate `TRACY_ENABLE` override on **both** `Prod`
configurations:

> `TRACY_ENABLE` IS defined here on purpose, temporarily: we want profiles of the
> **SHIPPING** build, not of Release. […] PLANNED REVERT: once the findings are in, drop
> these four defines to exclude the profiler from `Prod` again.

Verified against the built DLLs, both of which contain the `Start Profiler` string. This
matters beyond tidiness: **a Debug or Release profile is not comparable to a Prod
profile** — different optimisation, inlining and `_ITERATOR_DEBUG_LEVEL` — so a claim
that crosses that boundary is not an A/B result.

**2. The `.vcxproj`'s own comment claimed `Prod no aimbot|x64` "still has `TRACY_ENABLE`
absent."** Also wrong; that config omits `INCLUDE_AIMBOT`, not `TRACY_ENABLE`. The file
now says so and points at the artefact check, because a comment asserting which
configuration has a flag is exactly as stale as a document asserting it.

**3. "Two zones can deliberately share a name to aggregate into one bucket."** This was
**actively harmful advice**, and both instances of it are now split. Tracy aggregates
custom-named zones *by name*; `TA_ZONE_TEXT` attaches a string to a single call's payload
and never reaches the zone statistics. So a shared name plus the module name as text is
not a cheap way to get per-module detail — it is a way to **lose** it.

`frame::module` was `TA_ZONE_N("frame::module")` + `TA_ZONE_TEXT(m->name)`, added
specifically to answer *"which module is expensive"*. It carried **2,577,013 calls and
70.03 s**, and the CSV export showed one indivisible row. Now `TA_ZONE_N(m->name.data())`
— `m->name` is a `std::string`, so `.data()` is NUL-terminated and the macro's `strlen` is
safe — and one call site emits ~30 rows. The question survived three capture cycles
because the zone that existed to answer it could not answer it in the only form these
traces get read.

`skeleton_vis::is_target_visible` was the same mistake with a measurable cost. It covered
both the ESP raycast and the aimbot penetration walk, which measure **10.9 µs and
130.6 µs per call** — 12× apart, same helper. As one row the export reported a single
meaningless 10.9 µs mean and a summed call count. Split into
`is_target_visible` / `is_target_visible_penetrating`.

**Five zones touched, one renamed**, all aimed at regions the flat export could not
resolve:

| Zone | What it answers |
|---|---|
| `frame::module` → module name | the 70.03 s split per module at last |
| `skeleton_vis::is_target_visible_penetrating` | the 130.6 µs walk, no longer averaged with a 10.9 µs raycast |
| `EspModule::collect_skeleton:vis_memo_hit` / `:vis_rays` | the memo hit rate — the only lever on 25.78 s of raycasts |
| `EspModule::collect_skeleton:limb_health` | the last ~1.7 s unattributed in the module's largest function |
| `eft_api::w2s_prefer_optic:resolve_camera` | camera resolution vs projection behind the 54 ms frame |

**What the capture shows, from `next_next_day+6` (183 MB).** `ModuleManager::apply` self
time is **0.28 s of 70.31 s**, so the dispatch loop is free and everything is in modules.
`collect_skeleton` (34.97 s) is fully accounted: bones 5.57 s + visibility 27.68 s + ~1.7 s
self. And **`occlusion_linecast` is 93% of visibility time** — 2.53 M managed
`PhysicsExtensions.Linecast` calls at 10.2 µs. Irreducible per call; the only lever is
fewer calls, which is what the memo zones measure.

**A memo claim in this very section was wrong, and its own zones overturned it.** The first
draft of the paragraph above reasoned that the ESP visibility memo "cannot fire", because
`collect_skeleton` keeps a per-player memo gated on `vis_frame_serial_` (incremented once
per **presented frame**) while the memo is consulted once per **game-world update** per
player, and `+6` had **33,267 draws against 19,294 updates** — updates rarer than frames.
The arithmetic offered as confirmation was **2,533,776 rays / 143,808 calls = 17.6 rays
per call**, read as "every call raycasts".

That inference was wrong, and wrong in a way worth recording: 17.6 is an **average over
all calls, diluted by the hits**. `+7` measured it —

| branch | calls | share | inclusive mean |
|---|---|---|---|
| `collect_skeleton:vis_memo_hit` | 18,231 | **12.6%** | 0.1 µs |
| `collect_skeleton:vis_rays` | 127,014 | 87.4% | 217.9 µs |

— and `2,667,294 rays / 127,014 ray-calling calls = 21.0`, i.e. each *ray-calling* pass does
its whole link list, consistent with `skeleton_links().size()`. So the memo fires
**12.6%** of the time: `+7` had 53,638 draws against 53,637 world updates, so a hit means
the game ran two updates inside one presented frame.

The conclusion that survives is narrower and more interesting: **the memo is a frame-rate
artefact, not a throttle.** It saves ~3.5 s here and reduces nothing systematically — on a
machine where updates outran frames the rate would invert. It is not dead code; it is
unprincipled.

Still not changed. Whether it *should* become a real throttle is a behaviour question with
a flicker risk, and it now has a measurement instead of an argument. The lesson recorded
in `tools/tracy/README.md`: an average across a bimodal branch tells you nothing about
either branch — which is the whole reason those two zones exist.

**Two more findings the flat export could not show.** Sorting by `total_ns` hides a
**~58 M call** sub-microsecond tail: `managed_string_equals_leaf` 18.5 M, `bone_key`
15.0 M, `resolve_method` 13.3 M, `resolve_field` 11.1 M. Individually invisible, together
several seconds — a per-call cost under ~1 µs is a multiplier, not a leaf, and it only
appears if you sort by `counts`. And `always_on::hk_prepare_game_job` fires 8 times a
session at **3,258 ms on its worst call**, which nobody has ever looked at.

**Two operational gotchas now documented, both hit in this session.** The export encoding is
**not fixed**, and it is not the CLI's choice — `tracy-csvexport.exe` writes **plain UTF-8,
no BOM** (two runs, no encoding flag among `-f -s -c -e -u -g -m -p -t`), while the CSVs
beside the `.tracy` in `tracy_traces/` are **UTF-16LE with a BOM**. Something other than the
CLI wrote those; the GUI's own statistics export is the likely candidate and that is **not
proven**. `Import-Csv` sniffs both, Python's `csv` sniffs neither, and both failure modes
read as corruption: `KeyError: 'name'` on a header of `'\x00n\x00a\x00m\x00e'`, or
`UnicodeDecodeError: truncated data` at byte 0 with an **odd** file length, which is the
tell. Sniff the BOM. Second, the export is a **flat list of per-zone aggregates with no
call tree**, so containment has to be inferred; exact `max_ns` equality proves it.
`aimbot::project_to_screen`, `aimbot::candidate_pick` and `frame::AimbotModule::draw_overlay`
share a **54.12 ms** maximum, which places the whole 54 ms inside the projection and shows
one event rather than three coincidences — the answer you want, from a file that cannot
express parentage.

Zone inventory corrected: **79 distinct static names across 16 files, 82 sites**, plus one
dynamically-named site. The file's previous "65 zones / 66 sites, counted 2026-10-01" was
already wrong when written — it sat unmaintained while `skeleton_visibility.h` grew by
~950 lines. Recount rather than trust either number.

Both flavours build clean, **0 errors and 0 warnings**, `tools/tests` **155 passed**.

### 0.34 Handler attribution now resolves at the CRASH, not only at the raid boundary

**The gap:** the 2026-10-04 `REPAIRED` lines arrived in the same breath as the `FATAL` -- the slots
were taken **at teardown**, i.e. after the raid boundary. A process that dies there never reaches
another boundary, so the boundary-only probe would have printed `intact=yes` and **never named the
taker**. An address, and nothing more.

**Two paths, because they fail differently:**

- **At the boundary** (`common_hooks.cpp:311`) -- refreshes the table, reports `intact=` plus both
  owners. Covers a take-over before the flag drops, and gives the baseline.
- **At the crash** -- both `REPAIRED` emits now carry `taken by <module>+0x<rva>`. Same instant as
  the `FATAL`, which is the case that matters.

**Why a static table rather than `GetModuleHandleExW` on the crash path:** `verify_handlers` is
reachable from the vectored handler, `GetModuleHandleExW` takes the **loader lock**, and this
crash happens at **teardown** -- exactly when that lock may be held. So names are resolved once
from a safe context into up to 256 `{base,size,name}` records (`K32EnumProcessModules`, resolved
by `GetProcAddress` so no import library is needed; count published `release` after the records
are written) and the VEH-side lookup is a **linear scan**: no API call, no lock, no allocation.

Our own `g_base` is checked first so a displacement *by us* cannot be misattributed -- this module
is manual-mapped and may be absent from the loader lists. An unmatched address prints
`(not in the table; region base 0x... and may be stale)`: **unknown is reported as unknown.**

The staleness trade is deliberate -- a stale answer that cannot deadlock beats a fresh one that
can -- and the boundary call refreshes every menu frame. Also **deleted** the `GetModuleHandleExW`
resolver so there is one resolver, not two with different failure modes.

Two self-inflicted surgery errors, same mistake twice: deleting a function by "first line whose
`strip()` is `}`" matched an **inner** brace and left an orphaned tail (`C2059: syntax error: if`,
170 lines from the cause); and two `find()` calls for the same anchor both took the **first**
match, so the second overwrote the first and the UEF emit passed the terminate handler's
variables. Fix: match closers on exact indentation, and `assert len(matches) == 1`.

Clean -- 0 errors, 0 warnings -- four TUs in `Prod|x64` and `Prod no aimbot|x64`.
`tools/tests` 190 passed.

Reading the result: `UnityPlayer.dll+0x...` confirms the standing guess; `(not in the table)`
means a manual-mapped injector; `intact=yes` everywhere plus a named taker at crash time means the
take-over happens strictly between boundary and crash, which is itself the finding.

### 0.39 LOST - another workstream's uncommitted section, destroyed 2026-10-04

**This section is a placeholder, not content.** §0.39 ("Eleven zones added to
`gameworld_update`, because 99.92% of it had none -- still undiagnosed") was written by a
different workstream and was **uncommitted**, and it was destroyed by a bad shell pipeline on
2026-10-04 while this entry was being appended. `git checkout -- CHANGELOG.md` restored
everything that was committed; the uncommitted §0.39 was not in git and is not recoverable from
any editor history or cache on this machine.

**It has not been reconstructed, deliberately.** A plausible-looking reconstruction would be
worse than an obvious gap: it would differ from what was actually written in ways nobody could
detect, and it would be attributed to a workstream that did not write it.

Its substance survives elsewhere -- `tools/premises_about_other_workstreams.md:229` ("Fixed as of
2026-10-04. Eleven zones added to...") and `AGENTS_TODO.md`. Whoever wrote §0.39 should restore
it from their own session history. **§0.40 below is unaffected and is mine.**

### 0.45 Two runs: the catch contained the throw, the gate did not prevent it, and the freeze is not ours

Runs of 2026-10-04 16:18 (`pid 30432`, stuck) and 16:34 (`pid 26280`, exfil success), both on
the build carrying the `draw_overlay` catch. Measured, not inferred.

**1. THE CATCH WORKS. `menu::draw` throws by session:**

| session | `threw at stage 'menu::draw'` |
|---|---|
| 21872 (pre) | 14 |
| 23892 (pre) | 8 |
| 25432 (pre) | 16 |
| **30432 (post)** | **0** |
| **26280 (post)** | **0** |

The exception no longer escapes to the overlay boundary, so the poison pill never counts
consecutive failures. This is the change's whole value and it is confirmed twice.

**2. THE GATE DOES NOT DETECT THE WINDOW -- a negative result about my own predicate.** The
throw line carries the state at the moment of the throw:

```
esp: camera resolution threw (managed) -- ... scene_objects_live=true is_in_raid=true
```

Both the player **and** its health controller still resolve, and `is_in_raid` is still true,
and `Camera.all` throws anyway. So `try_get_health_controller(main_player_)` cannot see this
teardown -- **the same class of error as 5.7r, one level out**: there the camera guard tested
a managed *wrapper* rather than the object behind it, and here the scene gate tests a managed
player rather than whether calling into Unity is safe. `scene_objects_live` fails open, which
is the correct default, and the catch is what actually does the work. **The gate is not
harmful but it is not earning its place.**

The throw still happens, **641 ms after `Local Raid Ended`** (16:29:48.101 -> 16:29:48.742),
now caught locally.

**3. NO COST FROM THE CHANGE.** `eft_api::resolve_esp_camera_frame`: mean **10.5 us** on the
stuck run vs **11.7 us** on the exfil run (**-10%**), max **0.3 ms**. The gate and the
`catch` are free. (Cross-capture means are weak evidence -- the captures differ 6x in length
-- but a 10x regression could not hide under that.)

**4. THE FREEZE IS A 7.5 s GAME-THREAD BLOCK, AND IT IS NOT OURS.**

| zone | stuck | exfil (control) |
|---|---|---|
| `always_on::hk_on_game_end` | **7479 ms, 1 call** | 29.6 ms, 2 calls |
| `always_on::hk_comeback_to_main_menu` | **7460 ms, 4 calls** | 2655 ms, 3 calls |
| `always_on::hk_prepare_game_job` | 1214 ms, 7 calls | 1197 ms, 6 calls |

`hk_on_game_end` blocked the game thread for **7.48 s in a single call**. That is the "stuck",
and it is an order of magnitude above anything of ours. Three things make this a game-side
reading rather than an accusation:

- **No child zone accounts for it.** Nothing in the capture nests inside those 7.46 s, so the
  time is unattributed -- the game's own `OnGameEnd` / `ComebackToMainMenu` / `PrepareGameJob`
  work, or something it waits on. Our hook bodies there are four to six `[transitdbg]` lines.
- **The *successful* run freezes too**: `hk_comeback_to_main_menu` takes 2.66 s in the exfil
  run that worked. The zone is inherently multi-second and merely variable.
- `hk_prepare_game_job` is ~1.2 s in **both**, so it is normal game-save work and not the
  differentiator.

Our worst during the same window is an order of magnitude smaller: `EspModule::gameworld_update`
max **853 ms**, `draw_overlay` max **240 ms**. The 1434 ms `hk_game_world_update` frame is that
same 853 ms call nested inside one anomalous frame.

**5. A SECOND MANAGED-THROW SITE, already contained.**
`quest objectives: a condition of SideQuest threw a non-std exception while being read` --
7 per session, `quest_objectives.h:728` and `:735`, logged at WARN from inside an existing
`catch`. Benign, but it is a second place a managed call is made on a dying object.

**6. MY OWN REPORTER WAS THE MEASUREMENT DEFECT.** Both diagnostics capped at `n < 5`, so each
run logged exactly five lines and **the log cannot distinguish 5 throws from 500**. Capping the
flood is right; capping the *rate* suppresses the only number worth having -- the same mistake
as the `probe-memo` line that cried wolf. Now: first 3, then every 256th, always printing the
**running total**, for both the throw counter and the scene-gone counter.

Prod|x64 full build + link: exit 0, 0 errors, 0 warnings. `tools/tests` 210 passed.

### 0.53 The wall check reported 76 clear lines it never verified, and the pen walk's exit order is why

From the `+13_good` capture and the 23:14 Factory log. Two independent defects, both
required fixing, and the second only became visible once the first was measured.

**WHAT THE LOG SAID.** 82 `pen-check:` records reached the walk's degenerate-origin
exit -- "hit within 0.05 m or degenerate normal" -- and **76 of them returned
PENETRABLE**. A pass the walk never verified, on a live aim path.

**A. THE MEANINGLESS QUESTION.** `AimbotModule.cpp` gated the walk on
`vis_origin_ok`, which stays TRUE with a grenade in hand: the camera resolves fine
once the fireport is suppressed. So the walk ran with no round chambered, reading
`penPower=44` off the last firearm. The `pen-origin` tally proves the shape of it:

    23:14:34   camera=3151 fireport=227    <- grenade out, fireport correctly suppressed
    23:15:34   camera=128  fireport=3657   <- rifle back

Traced from the camera the ray is short and starts inside the shooter's own mesh or
the wall they are stood against, so it hit the degenerate exit almost every time:
**70 of the 82, all 70 PENETRABLE, all in one minute.** Penetration grading answers
"can a round reach it"; with a grenade there is no round. Gate is now
`&& !hands_not_firearm`, matching the two fireport gates above it.

**B. THE UNANSWERABLE ONE REPORTED AS A PASS.** The other 12 had a firearm out. The
`L0` prefix shows these walks had already graded a layer and passed it:

    | L0 go='Corner_table_01_BALLISTIC_woodthick' dist=2.82 -> pass (clear)
      | DECISION: PENETRABLE - origin effectively inside a mesh
    | L0 go='Base HumanHead' dist=6.88 owner='Eyes' -> pass (clear)
      | DECISION: PENETRABLE - origin effectively inside a mesh

So this is not the walk's starting origin. `step_past()` advances the ray by
`hit.m_distance + kLayerEps`, and the check runs on the advanced origin -- one epsilon
past the surface just crossed. In the second example L0 was the TARGET's own head.

**The exit order is the defect, and it is deliberate.** The loop tests:

    1. raycast          2. distance < 0.05 -> DEGENERATE EXIT
    3. classify_hit_transform -> hit_owner::shooter -> skip, no budget spent
    4. exit-face rules  5. grade the layer

Step 3 is the rule that recognises "this is our own body" and steps past it for free.
It sits BELOW step 2, so an origin that came to rest inside the shooter's own mesh
got a free pass instead of the skip-and-continue already implemented three lines down.

The exit was `finish(stop_layer < 0, ...)`. The reasoning was sound and the verdict
was still wrong: `stop_layer < 0` asks whether a **layer** blocked, and for a walk that
graded one layer and passed, the honest answer was no -- while the thing that actually
stopped it, this origin, was recorded nowhere. It now records
`pen_stop::origin_in_mesh` first, so the tally and the verdict agree, and
`finish(false, ...)` rather than a value that depends on the reader tracing that
effect. `record_stop` is a no-op once `stop_layer` is set, so an earlier stop wins.

**A SECOND INSTANCE, FOUND BY THE TEST, NOT YET FIXED.** `is_target_visible` --
the occlusion walk, ESP's path -- has the byte-identical test and does
`++g_vis_exit_counts()[vis_exit::inside_hit]; return true;`. Same false pass,
different workstream. The new test's locator had to be anchored on the note string
rather than on `if (hit.m_distance < 0.05f` for exactly this reason: that
expression appears twice in the header, and anchoring on it matched the wrong copy
first. Reported, not touched.

> **Expanded into a handoff 2026-10-05: `tools/handoff_visibility_inside_hit.md`.**
> Two things were established that change how this should be read, both by checking
> rather than assuming:
>
> **The fix does not transfer, and the reason is not cosmetic.** The pen walk calls
> `step_past()` and advances its origin by `hit.m_distance + kLayerEps` between
> layers; `is_target_visible`'s body (`:2224`-`:2300`) contains no `step_past` and no
> `kLayerEps` at all, verified mechanically. So its `inside_hit` fires on a
> *different physical situation* -- per §0.9, "our own collider, the camera is
> inside it" -- not on the crossed-surface epsilon this section diagnosed.
>
> **The conservative direction is inverted.** `finish(false, ...)` means "do not
> claim penetration". `return true` means **"visible"**, and it is not discarded:
> `EspModule.cpp:1150` assigns it to `entry.link_visible[i]`, the per-link draw
> state, cached per bone per frame at `:1144`-`:1152`. So flipping it would hide
> skeletons the mod draws today -- a product decision on a live draw path.
>
> **And the priority is lower than "same false pass" implies:** `inside_hit` has
> measured **0 across 5,172,909 rays** in every recorded `vis-breakdown` window, and
> that counter is already printed every 30 s. This is a latent defect on an exit
> that has never fired, not the 76-in-82 the pen walk had. It stays reported and
> untouched, in the frozen optics surface, and the deciding number is one existing
> log line.

`tools/tests/test_pen_degenerate_origin.py` is new: 4 tests on the source, with
comments blanked so the explanatory block above the exit cannot satisfy the assertions
made about it. One asserts the `record_stop` precedes `finish`, since `finish` reads the
stop to build both verdict and tally. One asserts `finish(false, ...)`, and one asserts
the exit never goes back to `stop_layer`. The last generalises: every `pen_stop` member
must have a case in `pen_stop_name`, because `kPenStopCount` is derived from `COUNT`
and an unnamed bucket would be counted and printed as `?`.

Mutation-checked, partially: reverting `finish(false, ...)` to `stop_layer < 0` makes
`test_exit_cannot_return_penetrable` fail as intended. The `record_stop` assertion was
not mutation-checked by reverting the call -- a line-ending mismatch defeated the
substitution -- but it was demonstrated live by failing on its first run, when the
region locator pointed at `is_target_visible`.

Prod|x64 build + link: exit 0, `out/prod/with_aimbot/TarkovAddons.dll` 8407.50 KB at
00:04:42. `origin_in_mesh` confirmed present in the shipped binary. `tools/tests`
220 passed.

---

### 0.63 The `ailimit` AI controls, on the Bot Spawner page

`Prod|x64` exit 0, 0 errors, 0 warnings (MSB8012 only, which is benign).
`tools/harness/run_windows.bat` exit 0, all 15 cases. `tools/tests` 452 passed;
the one failure left,
`test_manifest_tool.py::test_shipped_patterns_cfg_exposes_hwid_check_slot`, is
pre-existing at HEAD (`patterns.cfg` ships a `hwid_check` pattern from commit
d03f86a0e and that test still asserts the slot is empty) and is untouched here.
`tools/harness/run.sh` cannot run on this box at all: no `g++`, `clang++` or
`clang` on PATH, which is a box limitation, not a code one.

**WHERE IT LANDED.** Two commits, because two of us were editing this tree at
once: the code (`WorldModule.h`, `WorldModule.cpp`, `LootTeleportModule.cpp`)
and the English strings went in with the chams workstream's `e4593f6a2` and
`7eac821df`, which swept the working tree as it stood. That is §0.50 again —
"I committed a line that was not mine" — seen from the other side. Nothing was
rewritten and no history was touched.

**WHAT THIS IS.** The `ailimit/` submodule (SPT-AILimit 1.9.2) caps how much
bot AI a raid runs: sort every bot by how far the nearest human is, and let only
the first N within D metres keep thinking. The rest are parked. Newly spawned
bots get a grace period, and the scan re-runs on a frame interval.

It is its own card on the Bot Spawner tab, `AiLimitModule`, in the LEFT column:

| control | meaning | range / default |
|---|---|---|
| Enable AI Limit | master toggle; turning it off WAKES what it parked | off |
| Auto-tune per map | fills the two sliders from the raid's map preset on raid start | on |
| Bots Kept Awake | ailimit's "Bot Limit (At Distance)" | 0..20, 6 |
| Bot Disable Distance | ailimit's "Map Related" distance | 50..400, 150 |
| Spawn Grace | ailimit's "Time After Spawn" | 0..60 s, 10 |
| Scan Interval | ailimit's "Frames To Check" | 30..600 frames, 300 |

**EVERY MEMBER NAME IS READ OUT OF THE GAME, NOT GUESSED.** All three IsilDump
trees (115147510, 120047888, 120047965) were checked before a line was written,
which is why each link has two shapes: 115147510 keeps
`BotOwner.Settings` / `.Memory` as plain public fields, the two newer builds
moved them behind `<Name>k__BackingField` behind a getter. The park itself is
`BotStandBy.DoStay()` (which reads `Settings.FileSettings.Mind.CAN_STAND_BY`
and returns without touching anything if it is false), `_nextCheckTime` pushed
1000 s out so the game's own `Update()` stops re-evaluating, `GoalEnemy` cleared
and `BotState = NonActive`. The wake is the exact mirror: `Activate()`,
`_nextCheckTime = now + 10`, `BotState = Active`.

**THE ONE DIVERGENCE, ON PURPOSE.** ailimit ends its park with
`player.gameObject.SetActive(false)`. It is a server-side SPT plugin, so that
removes the bot from the authoritative simulation; this DLL is a client guest in
a live raid, where a local `SetActive(false)` cannot be exercised here and cannot
be recovered cleanly if the server re-activates it. So the park stops at
`DoStay()`. The cost is stated rather than hidden: a parked bot still renders, it
just stops thinking.

**CONFIG SHAPE.** ailimit stores 20 numbers (one pair per map). This keeps one
live pair and refills it from a preset table on raid start when Auto-tune is on,
which is the same behaviour with 18 fewer config keys and 18 fewer translation
strings per locale. The 13 new i18n keys are in all 19 `lang/*.json`. A map with
no preset row (Labyrinth) keeps whatever the sliders hold instead of silently
overwriting it with 6/200.

**ITS OWN CARD, NOT A SECTION IN SOMEONE ELSE'S.** It was first written inside
`WorldModule` and drawn by the `BotControlModule` card, which put eight new
sliders in a card that already held the bot-teleport pair — the "squished with the
Bot Teleport card" complaint. It now lives in its own
`module/impl/AiLimitModule.{h,cpp}`, registered between `WorldModule` and
`BotControlModule` so the draw order puts it in the LEFT column of the tab, marked
`Column::Left` in `column_layout.h`. The tab reads as three cards with one job
each:

    Bot Spawner  |  force-spawn, loot teleport
    AI Limit     |  this card -- how many bots keep thinking
    Bot Controls |  kill / teleport the bots that are there

That order is load-bearing twice over. `column_layout.h` pins the boundary after
the LAST `Left` card, so `AI Limit` being declared `Left` is what sends `Bot
Controls` right; and the draw order comes from `ModuleManager.h`'s declaration
order, so `AiLimitModule` must stay registered before `BotControlModule`.
`tools/harness/test_column_layout.cpp` asserts both, from the real sources.

**AND THE INVISIBLE-TO-AI CONTROLS MOVED IN, WHICH FOUND THE LAG.** The two
"invisible to AI" toggles were in the Player card's misc section; they are
AI-perception behaviour, so they were MOVED into `AiLimitModule` wholesale --
values, enum, chain walk, reporter, cadence, hotkeys and all -- and
`hotkeys::register_player` now takes an `AiLimitModule*` to bind them. The config
keys change from `##Player` to `##AI Limit`, which means a saved value under the
old key is not found and falls back to its default. No migration was written,
deliberately.

Moving it put the code in front of someone reading it for a different reason, and
that is when the lag became obvious:

**The ally path threw a managed exception, 4 times a second, per bot group.**
There is no game API for "make this player an ally" -- verified in the dump
(BotGroupHostility has no AddAlly, the surviving AddAlly on EFT/Player is an
empty `ret 0`, the real method is private and takes a struct), so the code writes
`BotGroupHostility.Allies` directly, and because that dictionary is typed it must
supply a `BotGroupEnemyInfo` as the value -- one allocation and a ctor per bot
per call. Then:

    Dictionary<IPlayer, BotGroupEnemyInfo>.Add(local_player, info)

and `Add` throws on a key that is already there. From the game's own binary:
`Dictionary`2.Add` opens with `mov r9b,2` (`InsertionBehavior.ThrowOnExisting`)
before calling `TryInsert`. So the first call inserted the player and every later
call -- 4 Hz, per bot group, forever -- threw `ArgumentException`, complete with
an object allocation and a 24-frame stack capture, unwinding out through our
native hook frames and into the game's managed frame, which catches it. Which is
why it never crashed and only lagged.

The 2026-10-11 log corroborates it without being able to prove it: the crash
probe's 24-entry ring held **18 consecutive `0xE06D7363` events** -- a C++/IL2CPP
exception thrown -- as the dominant recent activity, at the moment the feature
was applying. The reported frames are a stack-word scan through GameAssembly and
UnityPlayer with none in this module, which is what a managed throw out of a
`methodPointer` call looks like from outside. So: mechanism proven from code and
binary, log consistent, exact attribution not provable from the capture.

**THE FIX** is one `ContainsKey` before the write. It is a single managed call
that cannot throw, so a bot group the player is already an ally of now costs one
lookup instead of an allocation, a constructor and a thrown exception; `Add` is
reached only when the key is absent and cannot throw. The 250 ms cadence was not
the cause -- it only set the rate of the throwing, which is worth recording
because "raise the interval" is the obvious wrong fix and would have looked like
it helped.

`tools/tests/test_invisible_bots_chain.py` grew two cases for it (13 now): one
asserting `ContainsKey` is resolved before `Add`, one asserting the
already-present branch returns true so the caller does not re-report the bot
every tick. Both were written against the defect present and confirmed red
first.

**AND A SECOND DEFECT, WHICH THE NEXT LOG CAUGHT.** The follow-up session ran a
raid with `invisible_to_bots_ally_cb` set to **true** and the feature did
nothing, silently, for the whole raid: `init: AI Limit` logged, no
`invisible_to_bots:` line at all. The cause was structural rather than a bad
name -- the ally chain had been appended *inside* `gameworld_update`, after its
`if (!ai_limit_enabled) return;` gate, and `ai_limit_enabled` was `false`. Two
independent features sharing one per-frame entry point means any gate that
RETURNS disables the other half. The log showed nothing precisely because the
feature that would have reported it had not run -- the same invisible-failure
shape as a checker that cannot fail.

The chain is now its own `update_invisible_to_bots()` method, called first and
unconditionally, before any limit gate can return. One new case asserts it
structurally rather than by member name: the chain must not appear in
`gameworld_update`'s body, the call must precede the enable check, and there
must be no `return` between them. Negative-controlled by moving the call back
behind the gate and confirming it goes red.

**AND TWO MORE, FROM THE CARD'S OWN APPEARANCE.** A screenshot of the Bot Spawner
tab produced the next two findings, and neither is the ally chain at all.

*The card rendered the two toggles twice.* `menu.cpp`'s `apply()` draws every
`conf()`-registered value, and `draw_menu_extra()` drew `section_invisible_` and
both checkboxes **again**. So the card showed the pair on top, then the pair
again at the bottom in swapped order -- two widgets sharing one ImGui ID each.
This is the trap `HideoutAutomationModule`, `LootTeleportModule` and
`BotControlModule` all guard against with `set_hidden_in_owner_menu(true)`, and
this card did not, with no test to say so.

*They were on top by accident.* `conf()` pushes into `config_values` in
**declaration order**, not in the order the constructor's initializer list names
them. The two toggles are `public` (the hotkeys bind them) and everything else is
`private`, so the `public:` block happened to come first and they registered
first. That is the layout the user asked for, arrived at by a coin-flip on where
someone typed `public:` -- move one member across that boundary and the card
silently reshuffles. The position is now explicit:
`draw_menu_extra_before_values()` returns true, and the three values are hidden
from the automatic list.

*And turning ally off never unlocked neutral.* `sync_invis_state()` ran only in
`application_update()`, which `ModuleManager::apply()` gates on `is_active()` --
and `is_active()` is exactly "one of these three toggles is on". Switching the
last toggle off removed the module from the very loop that has to react to that
switch, so the peer stayed greyed out until the game was restarted.

The instructive part is commit `601a79179` ("Properly reenable checkboxes"),
which added the missing `else` branch to `sync_invis_state()` and changed
nothing observable. The logic was right and the **path** was wrong, so a correct
fix read as a failed one -- and it was written off as "the checkbox is stuck"
rather than "this branch is unreachable". It is the same structural class as the
bug above it: a feature whose only liveness check is one of the values it is
meant to police cannot observe that value going false. The sync now also runs in
`prepare_menu_draw()`, which comes from `apply_all()` -- `is_active()`-independent,
and the only place `disabled_` is observable at all.

Four new cases (18 in the file), each negative-controlled separately: drop the
hidden flags, flip `draw_menu_extra_before_values()`, remove the sync from
`prepare_menu_draw()`, remove the `else` branch -- one failure each, then restored.

Stripping the rows out of `BotControls` also exposed a pre-existing bug worth
naming: `make_bots_ally` and `make_brain_dead` were hidden in the owner menu but
never drawn by the card that owns them, so neither was reachable at all. They are
drawn now.

**WHAT WAS VERIFIED, AND HOW.** Build and link, exit 0, 0 errors, 0 warnings.
`audit_config_pointers.py` reports 358 pointers across 29 headers (347 before the
new module header landed; the header count moved, the pointer count did not).
`map_icf.py` was
re-measured three times over, and that is the useful part of this entry: the
first-party figures went **101/375/274 -> 112/396/284** when the new
translation unit landed, then to **106/388/282** when a concurrent session's
uncommitted code reached the DLL the `.map` was taken from. Raw:
**2,050 groups / 18,992 -> 2,196 / 19,474 -> 2,120 / 19,497 symbols**. So one of
those two jumps is this change and one is not, and nothing in the numbers says
which. WORKFLOW.md, AGENTS.md and the tool's docstring were updated to the last
measurement together, and `test_map_icf.py` re-derives every one of them.

`test_dup_scan.py`'s documented scale moved with the new file: 178 → 180
first-party files, comparable 168 → 170. That test is the reason a new module
cannot be added here without noticing.

Why `map_icf`'s raw figures move with nobody touching them: it reads the `.map`
in `out/prod/with_aimbot/`, and `build.ps1` deliberately does NOT override
`OutDir`, so that file is written by whichever agent built last. I measured
18,982; a concurrent session rebuilt mid-verification and the same measurement
came back 18,984. The raw figure is a property of the tree AND of whoever built
it last, so a raw figure that moves by a handful of symbols is a rebuild.

And the sharper version of that, which the figure treadmill produced on its own:
**the two build systems do not produce the same fold count.** On the same source
tree, `build.ps1` (MSBuild) gave 106 groups / 388 symbols / 282 copies saved and
`build_cmake.ps1` (Ninja) gave 112 / 396 / 284 — six groups' difference on
identical source, because the two toolchains do not emit byte-identical code for
every function, so identical COMDAT folding finds more pairs under one compiler
than the other. The documented figure is therefore three-coordinate — tree, AND
whoever built last, AND which toolchain they used — and the third coordinate is
not stated in any of the docstrings that quote it. Nothing here is wrong; it is
under-specified, and a future reader who re-measures under the other backend will
find a "regression" that is a backend.

**NOT VERIFIED, AND IT IS THE IMPORTANT ONE: no raid was launched.** Every
member name is dump-verified and every resolution failure reports itself once
per raid instead of once per scan (`test_invisible_bots_chain.py` is the reason
that discipline exists), but "the names are right" is not "the bots park
correctly". The next thing to do is launch a Factory raid with it on and read
the card's info line and the log.

### 0.66 Inter and JetBrains Mono, the overlay face unfrozen, and the search fields that were squished

The typeface review arrived with two recommendations — embed Inter + JetBrains
Mono rather than read Segoe UI off the system — and the strongest part of it
was not visual at all. Segoe UI is a Microsoft **system** font: legal to load
from `C:\Windows\Fonts`, not legal to redistribute inside a DLL. Both
replacements are SIL OFL 1.1, whose licences now ship in `assets/fonts/` beside
the faces.

**THE COVERAGE WAS MEASURED, AND IT CHANGED THE LOADER.**
`tools/check_font_coverage.py` reads each face's cmap against the exact ranges
`build_unicode_glyph_ranges()` asks for:

| | Inter | JetBrains Mono |
|---|---|---|
| Latin / Latin-1 / Ext-A / Ext-B | complete | complete / 98.4% |
| Cyrillic | 100% | 95.8% |
| Greek | 96% | 96% |
| Vietnamese | 100% | 98.8% |
| **Thai** | **1.1%** | 0% |
| CJK | 0% | 0% |

Inter has essentially **no Thai**, and the menu ships a Thai locale. A naive
font swap would have rendered `tu` as boxes — a regression bought by a font
change, and invisible until a Thai user opened the menu. So the existing CJK
fallbacks stay and a Thai one was added (Leelawadee UI, then Arial Unicode).
The mono face deliberately carries neither CJK nor Thai: it is only ever asked
for digits, key names and template ids, and 20k CJK glyphs in a mono atlas is
cost for glyphs nothing draws.

**Embedded as RCDATA 1400-1402**, the pattern already used for the 1.9 MB
background image and all 19 locales. It survives a manual map that hides the
Win32 resource API, and it needs no compressor — this vendored ImGui tree has
no `misc/fonts/`, so the compressed-array route would have meant vendoring a
tool to save 700 KB. `tools/check_dll_resources.py` walks the shipped DLL's
resource directory and compares each payload byte-for-byte against the file in
`assets/fonts/`, because a `.rc` entry that silently fails to compile is
invisible from the menu: the loader falls back to a system face and everything
looks normal. All three read IDENTICAL.

**The overlay came with it.** The ESP/optics *typeface* freeze was lifted by the
user on 2026-10-13, so `get_hud_font()` — nine EspModule sites, the ammo HUD,
the watermark — is Inter now, and the ammo block's pure numbers ("12 / 60", a
weapon code) go to JetBrains Mono at HUD size. The optics **logic**
`[CLEANUP-PENDING:OPTICS]` markers were still in place when this was written;
**the logic freeze was lifted the same day and the markers were removed** (see
`AGENTS.md` "Do not touch" for the current state, and `AGENTS_TODO.md`'s
top-of-file 2026-10-13 note for what the lift unblocks). `AGENTS.md` records the
unfreeze with its date so that nobody "restores" Segoe UI later as a regression
fix. Mixed labels (a name and its distance) stay in Inter on purpose: two faces
inside one string reads worse than either face alone.

**Search fields stopped being squished.** `theme()`'s `FramePadding` is (4, 3),
tuned when the menu was dense enough that vertical space cost a row — and it
leaves typed text against the frame's left and top edge, which reads as
squished rather than compact in a field whose whole job is showing text. It
cannot move globally: `menu.h` records that the widget widths in
`imgui_addons.h` are tuned to those metrics. So `push_search_padding()` scopes
a roomier frame to the fields that need it, and **both** search boxes in the
tree (the item picker and the quick-jump palette) go through that one helper,
which is what stops a third one from being different again.

**And `%.3f` is gone from the readouts.** The review's sharpest observation was
that `100.000` and `30.000` look like debug output, and it was right — every
float readout in the menu defaulted to three decimals.
`number_format_for_range()` derives the format from the range (>=10 → `%.0f`,
>=1 → `%.2f`, else `%.3f`), so pixels read as pixels and an opacity reads
`0.45`, with no call site to touch.

**What the review also proposed, and why it was not done here.** One-row
sliders (label | track | value on a single line) are a real density win, but
every slider path in this project passes widths tuned to the current metrics
and the note in `menu.h` says so; it is a layout change, not a style change, and
it wants its own pass. FreeType hinting is the other one: it is the difference
between a 2015 and a 2025 screenshot at 14-16px, and it needs freetype vendored
into **both** build systems — which is not a change to make while another
workstream is inside them. Settings-as-data, for what it is worth, is already
the architecture: `ConfigValue` is the record, the registry is the array, and
the search, favorites, saves and per-row reset all fell out of it rather than
being added alongside it.

**NOT CLAIMED. No in-game run.** No raid has shown this menu, this overlay or
this ammo block. Measured: the build is clean, the three faces are in the
artefact byte-for-byte, the coverage numbers above were read out of the fonts,
and pytest reads 505 passed / 1 failed (`hwid_check`, pre-existing and owned
elsewhere).
### 0.70 Drop in the world, and the crash question answered honestly

**"Could the created-and-never-placed items have caused the crash?"** The
evidence, in full, because the answer is *not proven* and saying so matters
more than a tidy theory:

- The deployed log shows **three `Created Item`** calls (21:38:51, 21:39:01 ×2)
  with **no `Placed Item`** — orphans, exactly as diagnosed in §0.69.
- The FATAL is `0xC0000005 ACCESS_VIOLATION WRITE of 0x10` — a **null `this`
  dereference inside a managed method**, i.e. an instance call on a null
  receiver. Our code makes such calls; the game makes millions.
- It fired on `tid=5732`, the **same thread** as the spawn, **4½ minutes after
  the last one**.
- The crash probe captured **no frame of ours** in 2048 words of stack, and
  says so itself ("our code is either genuinely absent, or sits deeper than
  the scan reached and this report cannot tell which").
- The session also threw **1590 C++ exceptions**, so this process was throwing
  constantly with or without us.

**What the old code did contain** is one call of exactly that shape:
`GetSlot` was dereferenced without a null check before `get_ContainedItem` was
invoked on its result — a managed call on a null `this`, the same WRITE of
0x10. That is now guarded (and it cannot have been *this* crash, because a null
slot would have crashed on the first press, not on the fourth and not four
minutes later).

**What is now closed regardless:** no orphan is silent any more, the world-drop
gives a placement that cannot run out of room, and the one remaining failure
path logs the item id.

**The feature.** A `Drop mode` selector on the Item Spawner card — *Into gear*
(the unchanged default), *At my feet*, *In front of me* — going through the
game's own `GameWorld.ThrowItem(Item, IPlayer, Vector3 position, Quaternion
rotation, Vector3 velocity, Vector3 angularVelocity, syncable,
performPickUpValidation, makeVisibleAfterDelay)`, so the loot entity, its view
and its pickup validation are the game's rather than an entity we compose.

**Two deliberate choices, both recorded in the code.** The position comes from
the player's own transform rather than the camera: the camera resolver is
render-thread-cached (the note in `eft_api::resolve_esp_camera` explains why
that cache exists) and this runs on the game thread, so reading it here would
race with the ESP. And the throw goes through `call_or()`, the fail-closed
wrapper, because a bare `get_method("ThrowItem", 9)` that fails to resolve is a
call through address zero — the shape that killed this process on 2026-10-04.

**NOT CLAIMED. No in-game run.** That `ThrowItem` accepts these arguments and
that a 2.5 m drop lands somewhere sane is what the next raid has to show; the
build proves it compiles and links, which is all a compile can prove.
