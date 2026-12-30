# Donated offsets (1.3.5.1.49322) and getter → offset migration status

Date: 2026-12-15. Companion to `docs/donated_offsets.c` (the raw donation) and
`compatibility/REFRESH_RUNBOOK.md` §6.1 (the donation gates).

## 1. Status of the donation — validated, merged, then stripped (2026-12-15)

`docs/donated_offsets.c` is a donor's "New Offsets 14/12/2026" for game build
1.3.5.49322. It was staged as `TarkovAddons/module/game_offsets_49322.h`,
merged into `game_structs.h` under `game_structs::donated_49322`, and then
**stripped again the same day** (2026-12-15) as unused: no live read ever
referenced it beyond the static pins. The separate header is deleted; the
constants remain in git history (`36459ed0d`, merge `9b2bf6e00`) and in
`docs/donated_offsets.c`, and every value is re-derivable from the provided
GameDump dumps when a consumer actually needs one.

- **Validated against GameDump/135149322** (DiffableCs field offsets + PDB):
  361 of 408 flat constants exact (345 full-type, 16 simple-name), 7/7 method
  RVAs PDB-exact, containment chains (ObservedCtrl, Shot) arithmetic-exact.
  The remainder are generic-type definitions (DiffableCs lists `0x0`
  placeholders; donated values are the canonical instantiated layouts), the
  canonical IL2CPP class/string/list layouts, and the Unity-native tail
  (`Native*` constants, closing layout struct, GOM/TypeManager RVAs), which
  no managed oracle covers and which stays donor-claimed.
- **No live read ever used it.** While merged, the only references were six
  `static_assert` pins in `game_structs.h` (the sixth,
  `Player_ProceduralWeaponAnimation`, was found during validation), pinning
  fields shared with the verified 48982 build. Pins and namespace are now
  removed with the strip.
- **Struct values are still 48982-derived.** Every offset-backed read and
  ISIL "pure field return" proof in this tree targets 1.3.5.1.48982; the
  overlapping layouts were verified unchanged in 49322, the rest of the
  structs were not re-derived. The 49322 manifest is `status: staged`
  (runtime behaviour not yet verified in-game).
- **Verdict:** validated candidate inventory, stripped as unused. Live
  reads still use the 48982 structs; overlapping layouts are verified
  unchanged in 49322, so the structs stand for both builds where they
  overlap.

## 2. Getter survey (measured 2026-12-15)

- **221** distinct managed getter names (`"get_X"` literals) in active first-party
  code; **415** call sites (396 under `module/`, 12 in `il2cpp/unity.h`, 3 in
  `assets/asset_bundles.h`; none in `gui/`/`util/`/`config/`).
- Almost all are init/rare. Genuine per-frame clusters:
  `eft_api::refresh_active_quest_item_ids`, `eft_camera::get_scope_zoom`, the
  `unity.h` camera helpers, `optics_lens_pipeline::renderer_bounds_managed`,
  `WorldModule::refresh_game_spawn_queue`, `EspModule::update_registry_position`,
  `PlayerModule::noclip_tick`, `DoorsModule::apply_interaction_unlock`,
  `WeaponBuilderModule::refresh_weapons`.
- There is **no `get_MainPlayer`**: `MainPlayer` is already read as a field
  (`common_hooks.cpp:619`, `AimbotModule.h:913`, ...). The donated
  `GameWorld_MainPlayer = 0x230` appears only inside the static_assert block.

## 3. Migration policy

A getter may become a direct offset read only when **both** hold:

1. it is a pure field return — proven by `[CompilerGenerated]` on the getter in
   `DiffableCs` (`<X>k__BackingField`), or by ISIL showing `mov rax,[rcx+off]; ret`;
   and
2. the field offset is verified from the 48982 `dump.cs` `// Fields:` list.

Rejected: virtual/override getters (dispatch changes the target), computed
getters, allocating getters, and Unity-engine getters (`[FreeFunction]` /
`[NativeMethod]` — no managed field). The December sweep (`bb46f82b5`) applied
exactly this rule to 12 getters.

**Caveat on evidence:** this host has no ISIL-references tree and no decrypted
`GameAssembly.dll`, so purity for the new candidates rests on the
`[CompilerGenerated]` marker, not on a disassembly of each body. Cases without
that marker are explicitly left un-migrated.

## 4. Verified shortlist (48982 oracle)

All offsets below come from `TarkovAddons/GameDump/1.3.5.1.48982/dump.cs`, not
from the donation.

### Tier 1 — auto-property + verified offset (migrating now)

| Getter | Owner | Offset | dump.cs line | Hot call site |
|---|---|---|---|---|
| `get_Quests` | `EFT.Quests.QuestController` | 0x68 | 638062 (`<Quests>k__BackingField`) | `eft_api.h:6002` |
| `get_Id` (on `_template`) | `EFT.Quests.QuestTemplate` | 0x10 | 639129 (`<Id>k__BackingField`) | `eft_api.h:6124` |
| `get_ProceduralWeaponAnimation` | `EFT.Player` | 0x3C0 | 267022 | `eft_camera.h:3706` |
| `get_DelaysModels` | `EFT.SpawnDelaysService` | 0x28 | 247747 (`<DelaysModels>k__BackingField`; 247746 is its `[CompilerGenerated]` line) | `WorldModule.cpp:3542` |
| `get_Inventory` | `EFT.InventoryLogic.InventoryController` | 0x100 | 456803 | `WeaponBuilderModule.cpp:272` |

The donation agrees only on `Player_ProceduralWeaponAnimation = 0x3C0`; it has
no same-named constant for the other four. None of these conversions depends on
the donation.

### Tier 2 — pure but no usable offset yet

`Conditional<T>.get_ProgressCheckers` (`eft_api.h:6406`, `quest_esp.h:343`) and
`SpawnDelayModel<T>.get_Count` / `get_CreatedTime` (`WorldModule.cpp:3589/3596`)
are `[CompilerGenerated]`, but dump.cs exposes only the generic type definitions
(`Conditional<T>` at 629574, `SpawnDelayModel<T>` at 247545) with a field offset
of `0x0`. No closed instantiation with a real offset exists in dump.cs. Needs an
ISIL/PDB disassembly oracle before a direct read.

### Tier 3 — plausible, needs ISIL

`Player.get_QuestController` (`eft_api.h:5996`, plausible `_questController` at
0xB38 / dump.cs:267366, no marker) and `SightComponent.get_AdjustableOpticData`
(`eft_camera.h:3723`, likely `return (IAdjustableOpticData)_template`, `_template`
at 0x20, no marker).

### Rejected

Unity native getters (`get_pixelWidth/Height`, `get_fieldOfView`, `get_childCount`,
`get_position`, `get_parent`, `get_gameObject`, `get_name`, `get_eulerAngles`,
`get_forward/right/up`, `get_bounds`); virtual/override getters
(`get_HandsController` — offset 0xB30 is verified but dispatch is virtual —
`get_DoorState`, `get_IsAiming`, `Quest.get_Conditions`); computed getters
(`get_CurrentAimingMod`, `get_BotsDelayed`, `get_WaitCount`, `Item.get_Name`).
`ConditionProgressChecker::IsCompleted()` is a computed method, not a getter —
the surveyed `get_IsCompleted` name was a dead fallback.

## 5. Implementation status

- [x] `QuestController::quests` → `eft_api.h::refresh_active_quest_item_ids`
- [x] `QuestTemplate::id` → `eft_api.h::refresh_active_quest_item_ids`
- [x] `Player::procedural_weapon_animation` → `eft_camera.h::get_scope_zoom`
- [x] `SpawnDelaysService::delays_models` → `WorldModule.cpp::refresh_game_spawn_queue`
- [x] `InventoryController::inventory` → `WeaponBuilderModule.cpp::refresh_weapons`
- [x] `Player::quest_controller` (0xB38) → `eft_api.h::refresh_active_quest_item_ids`,
  `quest_esp.h::foreach_outstanding_condition`, `final_ending_map.h::probe`,
  `QuestModule.cpp::gameworld_update` (2026-12-15 wave 2; ISIL+PDB+DiffableCs)
- [x] `SightComponent::adjustable_optic_data` (0x20) → `eft_camera.h::get_scope_zoom`
- [x] `Conditional::progress_checkers` (0x40) → `quest_objectives.h::progress_checkers`
  (detection resolve kept; value read direct), `quest_esp.h::find_progress_checker`,
  `eft_api.h::refresh_active_quest_item_ids`
- [x] `SpawnDelayModel::count` (0x20) / `created_time` (0x34) →
  `WorldModule.cpp::refresh_game_spawn_queue` (PDB capstone pure field returns)

Wave 2 closed Tier 2 (`ProgressCheckers`, `SpawnDelayModel` getters: the
generic-definition `0x0` placeholder is bypassed by PDB/ISIL body proof) and
Tier 3 (`get_QuestController`, `get_AdjustableOpticData`: ISIL pure field
returns). Checker extended to all wave-2 sites; red-first run named all of
them (17 failures) before any conversion.

Wave 3 (2026-12-15, hot paths): `Player::profile` (0xAB0) →
`EspModule::matches_loot_teleport_filter`, `LootTeleportModule::matches_filter`,
`SeasonalPerksModule::gameworld_update`, `ItemModule::gameworld_update`,
`AimbotModule::gameworld_update`, `WorldModule::gameworld_update`,
`QuestModule::gameworld_update` (4 sites); `Player::movement_context` (0x60) →
`WorldModule::try_set_movement_transform_pos`; `Player::player_body` (0x1A0) →
`optics_lens_pipeline.h::resolve_fov_nodes`, `ChamsModule::collect_player_renderers`.
All three getters proven pure field returns on 49322 (PDB capstone
`mov rax,[rcx+off]; ret` + DiffableCs backing fields). Receivers at every
converted site are main/local-player or validated Player instances.
Deliberately skipped: the `eft_api.h` `get_Profile` fallbacks in
`classify_player_kind` / `try_get_player_profile` (cold fallbacks behind an
already field-first primary read; a constant read there would need a klass
guard costing what it saves) and `spt_final_mission_director.h::on_quest`
(no callers in tree).

Checker: `tools/tests/test_tier1_getter_offsets.py`. It strips comments before
matching (a comment naming a getter must not satisfy it) and extracts each
function body by brace matching, so the other `get_Id`/`get_Inventory` sites
elsewhere in those files are out of scope.

**Negative control (2026-12-15):** run *before* the edits, the checker reported
13 failures / 3 passes, naming each of the five functions, the missing offset
constants and the missing provenance comments. After the edits it reports
3 passed / 14 subtests passed. A comment naming a replaced getter cannot
satisfy the check: comments are blanked first, and each function body is
extracted by brace matching so the un-migrated `get_Id`/`get_Inventory` sites
elsewhere in those files stay out of scope.

## 5a. Verification (Linux host, 2026-12-15)

- **Pure-header syntax check:** a standalone C++20 TU including
  `game_structs.h` and static-asserting all five values compiled with
  `g++ -std=c++20 -fsyntax-only -Wall -Wextra -Werror`. This checks the header
  only — not the call sites, which need Windows/MSVC headers.
- **Full pytest suite (serial; xdist is not installed here):** 1515 passed,
  123 skipped, 95 subtests passed, **6 failed** in 431.83 s.
- **Baseline comparison:** the same six tests were run on a detached worktree at
  `HEAD` (`36459ed0d`, i.e. with this change absent). Five fail identically
  there, so they are pre-existing on the shared branch, not caused by this work:
  `test_dup_scan` (first-party file count is 299, the assertion pins 298 — the
  donated-header commit added a first-party file), `test_test_scope::TestSelection`,
  two `test_analysis_tree` cases (no usable clang parse on this host; the shadow
  rewrite parses no better), and `test_world_cache_pointer_reset`
  (`BotBehaviorModule.h|applied_snapshot|core`).
- The sixth failure **was** caused by this change:
  `test_test_scope::TestTheShippedMap::test_the_shipped_map_knows_every_test_file`
  — the new checker was absent from `tools/tests/scope.json`. A full
  `test_scope.py derive` re-measured 1,644 tests but also rewrote 3,647 lines of
  stale scopes belonging to other workstreams, so that generated result was
  discarded and only the 3 nodes / 5 source paths for this checker were added
  to the map (69 lines). `python tools/test_scope.py check` is clean and the
  shipped-map test passes. A scoped run afterwards (`tools/test_scope.py run`)
  reports 1514 passed, 125 skipped, **5 failed** — the same five pre-existing
  failures, with none from this change.

**Build verification:** not possible on this Linux host — this is a
Windows/MSVC-only DLL. A full `Prod|x64` build and link (0 errors, 0 warnings)
still has to be run on Windows. This status file does not claim build
verification it does not have.

## 6. Follow-ups (not in this change)

- The non-hot `get_Inventory` at `WeaponBuilderModule.cpp:252` (in
  `find_backpack_item`, reached from `inspect_slots`) is the same auto-property;
  convert it if the hot-site pattern holds up.
- Remaining `get_Profile` sites are the two deliberately-skipped `eft_api.h`
  fallbacks (see wave 3 note in §5) — revisit only with a klass-chain guard
  worth its cost.
- Remaining `get_Quests` resolves (`quest_esp.h::foreach_outstanding_condition`,
  `QuestModule.cpp::gameworld_update`) converted to `QuestController::quests`
  direct reads (2026-12-15 wave 4, same checker extension). `AimbotModule`
  `get_Velocity` resolve memoised per main-player klass the same round:
  the getter is a two-hop read behind a static-init guard (not a pure field
  return), so it stays a managed call but is no longer re-resolved per frame.
- A future 49322 refresh must follow `compatibility/REFRESH_RUNBOOK.md` end to
  end; do not promote the staged constants from the donation.
