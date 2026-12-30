# Performance backlog (measured, not yet addressed)

Companion to the three items tackled in this change (aimbot target registry,
ESP bone-point reuse, guarded `logger::debug`). Everything below is recorded
with the evidence that would let a future session decide whether it is worth
doing, and what would falsify the claim. Nothing here is a commitment.

Measured on 2026-10-23 unless noted. Sources: `tools/zone_gap.py`,
`tools/dup_scan.py`, `C:\Battlestate Games\BsgLauncher\tarkovaddons_log.txt`
(three sessions: pid 3884, 20204, 9908; 12,866 lines; DEBUG on).

## Raid-entry hitches (biggest user-visible cost)

- `lootScan=95,265-150,949 us` on the first four `esp-slow-frame` reports of
  pid 3884 (raid start, players=0..1). A 100-150 ms hitch at raid entry.
  - Addressed 2026-10-23: loot scan now budgets ~8 ms per frame (time-based
    instead of a fixed 256-item chunk); force-refresh keeps the one-shot
    whole-list contract. `loot_scan_cursor_` carries progress across frames.
  - Evidence: `tarkovaddons_log.txt` 2026-10-22 20:18:48..20:19:12.
  - Falsify: a capture where `lootScan` stays < 5 ms on the first frame.
- `poiScan=295,937-461,593 us` (quest POI scan) in the hideout/menu
  (players=0). Up to 462 ms.
  - Partially addressed 2026-10-23: the quest collect's loot-scanning phase
    now drains in ~8 ms steps instead of a fixed 64 items; the condition walk
    in `start_collect_cycle` (once per raid) is still synchronous and remains
    the dominant cost.
  - Evidence: same log, first slow-frame report.
- `material-catalog ... elapsed_ms=2922` once per session (INFO).
  - Addressed 2026-10-23: `material_catalogue::probe_once` now returns early when
    `logger::debug_enabled()` is false (default), so the 2-3 s
    `FindObjectsOfTypeAll` no longer runs in normal play. The probe still runs
    when the Debug Log toggle is on.
  - Evidence: log grep `material-catalog`.

## VirtualQuery bypasses of the memo

`is_readable_address` was memoised (91.6 s -> 0.09 s). The same uncached
pattern remains:

- `eft_memory.h` (the probe and its memo moved here out of `eft_api.h` on
  2026-11-10): 10 (1 actual `VirtualQuery` call; the rest are comment mentions)
- `optics_lens_pipeline.h`: 8 (1 actual call)
- `hideout_reflection.h`: 7 (1 actual call; already per-walk memoised)
- `skeleton_visibility.h`: 4 (1 actual call)

  - Note 2026-10-23: the counts above are grep hits and include comments. Only
    six actual `VirtualQuery` calls exist in first-party core code
    (`eft_memory.h`, `optics_lens_pipeline.h`, `hideout_reflection.h`,
    `skeleton_visibility.h`, `unity.h`, `game_item_db.h`); `game_item_db.h` is
    deliberately independent of `eft_api`. Re-derive with
    `Select-String 'VirtualQuery\('` before acting on this item.
  - Falsify: a capture showing these paths are not on the hot path (they may
    be init-only).

## Unzoned hot bodies (zone_gap.py, exit 1)

0 of 36 registered modules have an unzoned per-frame body over 10 lines
(addressed 2026-10-23: the four bodies below were zoned).

Previously unzoned (now zoned):

- `MapModule::draw_overlay` 181 lines
- `WeaponModule::gameworld_update` 66
- `MapModule::gameworld_update` 39
- `WeaponModule::application_update` 10

  - Evidence: `python tools/zone_gap.py` (exit 0, 0 gaps).
  - Falsify: zone_gap reports 0 gaps.

## Clone debt (dup_scan.py, exit 1, 72 clones)

Largest hand-written clone: `EspModule.cpp:701-758` == `LootTeleportModule.cpp:207-233`.
Note: MSVC folds identical COMDATs, so these cost maintainability, not bytes
(check `map_icf.py` before spending a build on any merge).

## Per-frame std::string getters

`EspModule.cpp:617`, `:5164` and `LootTeleportModule.cpp:288`, `:335` build a
std::string per frame via `get_selected_id()`.

Addressed 2026-10-23: `ItemSearchValue::get_selected_id()` and
`HandbookCategorySelectValue::get_selected_id()` now return `const std::string&`,
and the EspModule/LootTeleportModule call sites bind to a reference instead of
copying. `SidequestSelectValue::get_selected_id()` still returns by value
because it computes its answer from shared quest state; leave it.

## Module fan-out

`std::function` + virtual `is_active()` over 36 modules x 3 hooks =
110,105 calls/session. Candidate for a flat array of function pointers or a
single dispatch table; needs a measurement of the call overhead first.

CLOSED 2026-11-02, as not-a-cost. The 2026-10-01 capture's 318 us/call
self-time on `ModuleManager::apply` was unzoned per-frame bodies attributed
to the caller, not dispatch — the per-module named zones added since
(`TA_ZONE_N(module->name.data())`, ModuleManager.cpp) decompose it. What remains
is ~110 k indirect calls/session, each ns-scale. Reopen only if a fresh
capture shows the dispatch itself hot. See
tools/handoff_code_quality_perf_2026-11-02.md §2.5.

## Debug I/O

DEBUG is on in the sampled session: 8,705 DEBUG lines, 2,316 of them
`aimbot: picked` (format builds a long string per pick). `logger::debug` is
flushed per line, so volume itself costs time. The guarded variadic overload
added in `util/logger.h` removes the format cost when DEBUG is off; ~247
`logger::debug` call sites exist in total, many still build their arguments
unconditionally (including string-concatenation sites). Convert the per-frame
ones first.

Addressed 2026-10-23: `material_catalogue::probe_once` is now gated behind
`logger::debug_enabled()`, removing its 2-3 s `FindObjectsOfTypeAll` from
normal (debug-off) play.

## Build cost

PCH 249 MB over 82 TUs. Irreducible per the 2026-10-09 leave-one-out
measurement; only PCH *content* that few TUs need is worth trimming.

## Not this backlog's to fix (owned elsewhere)

- `hwid_check` slot test (`test_manifest_tool.py`) -- stale since 1.2.0 refresh.
- `test_state_machine_candidates.py::TestAimStateIsOneValue` -- anchors on a
  comment that comment-stripping removes; fix belongs to the aim-state owner.
- `crash_probe_updated.h` -- evaluated and rejected; do not adopt.
