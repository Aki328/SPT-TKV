# docs/ABI_ATTRIBUTION.md

Attribution ledger for every known **misused-API site** in the tree. It is the
written form of the exhaustive ABI walk: each site below is *known and
attributed*, not *fixed*. The in-code marker is a `// ABI-ATTR(<letter>):`
comment on (or immediately trailing) the offending line, so a future sweep can
tell "known/attributed" from "new" with one grep:

```
grep -rn "ABI-ATTR" TarkovAddons
```

Every site is documented, not repaired. The category letter tells you *why* it
was flagged; the "Benign / risky" column tells you whether it is a latent bug
or a benign-but-fragile deviation from the IL2CPP calling convention.

## The two rules this ledger is written against

**1. The `+0x1600` rule is method-RVA-only.**

`dump.cs` prints two columns for a method: an `RVA:` (virtual address in the
image) and an `Offset:` (file offset). They differ by a fixed `+0x1600` in this
build. That correction applies **to the METHOD `Offset:` column only**. It never
shifts a **field** offset: `game_structs.h` records object-relative *field*
offsets straight from the `// Fields:` list, and nothing in this ledger (or in
a `resolve_field()->offset` write) is affected by `+0x1600`. Do not carry the
correction across to field offsets — that is the specific error the rule exists
to prevent.

**2. The trailing `const MethodInfo*` is benign for non-generic callees.**

An IL2CPP method pointer carries a hidden trailing `const MethodInfo*` argument
— for an instance method the signature is `Ret (*)(this, args..., const
MethodInfo*)`, for a static method `Ret (*)(args..., const MethodInfo*)`. A cast
that drops that trailing parameter is only *potentially* wrong, and only in one
case: a **shared-generic** callee tail-reaches through the `MethodInfo*` to read
its generic context, and a missing/ garbage value there faults. A **non-generic**
callee never reads it, so the missing parameter is benign — the value simply sits
in an argument register the callee ignores. Every `(B)` site below is a
non-generic callee unless the note says otherwise, which is why it is attributed
rather than fixed.

---

## Category A — `Vector3` passed by value in a native signature

| file:line | method / field | issue | severity | benign / risky |
|---|---|---|---|---|
| `WorldModule.cpp:747` | `sample_position_fn` (`NavMesh.SamplePosition`) | `unity::vector3` declared by value in the function-pointer signature | fragile | **MSVC-equivalent today.** MSVC's x64 ABI passes the 12-byte struct through a hidden pointer, which matches IL2CPP's `Vector3` by-reference convention; verified against `CastFromPos` `0x3D140FF..0x3D141BA`. It breaks the moment the signature is read by a compiler/ABI that passes the struct in registers, or when the method is reclassified. |

---

## Category B — casts missing the trailing `const MethodInfo*` (RESOLVED 2026-12-17)

> **Resolved 2026-12-17.** All 70 tagged sites (plus 37 untagged direct/local
> `methodPointer` calls) now bind through `il2utils::bind_method<FP>(mi)`, which
> always forwards the hidden trailing `MethodInfo*` when the callee is
> shared-generic and is ABI-harmless on non-generic callees. `quest_objectives.h`'s
> generic `Conditional<T>` calls were the model. The remaining 32 raw
> `methodPointer` casts in `module/` are cached global function pointers or
> explicit-`MethodInfo*` calls (33 sites), ratcheted by
> `tools/tests/test_no_bare_methodpointer_calls.py`. The historical list of the
> original 70 sites is kept below for reference.

### `WorldModule.cpp`

| line | method |
|---|---|
| 900 | `get_Mover` |
| 911 | `Stop` |
| 919 | `MovementPause(float, bool)` |
| 926 | `MovementPause(float)` |
| 955 | `get_MovementContext` |
| 1044 | `get_ActiveHealthController` |
| 1052 | `Kill` |

### `AiLimitModule.cpp`

| line | method |
|---|---|
| 1363 | `get_AIData` |
| 1373 | `get_BotOwner` |
| 1383 | `get_BotsGroup` |
| 1425 | `get_Memory` |
| 1443 | `LoseVisionCurrentEnemy` |
| 1470 | `Clear` |
| 1478 | `set_GoalEnemy` |
| 1506 | `IsAlly` |
| 1521 | `RemoveInfo` |

### `PlayerModule.cpp`

| line | method |
|---|---|
| 512 | `get_Profile` |
| 538 | `get_ActiveHealthController` |
| 633 | `get_Skills` |
| 874 | `TryGetTraderInfo` (static_cast; *not in the walk's master list — attributed here*) |

### `QuestModule.cpp`

| line | method |
|---|---|
| 125 | `get_Conditions` |
| 209 | `get_Conditions` |
| 257 | `Clear` |
| 441 | `get_Conditions` |
| 2003 | `get_Conditions` |
| 2116 | `get_Conditions` |

### `HideoutModule.cpp`

| line | method |
|---|---|
| 1978 | `OpenHideoutAtMainPointSync` |

### `hideout_reflection.h`

| line | method |
|---|---|
| 924 | `get_Hideout*` (profile accessor) |
| 994 | `LocalizeAreaName` (static) |
| 1026 | `get_Template` |
| 1095 | `get_Name` |
| 1187 | `GetProductionRecipes` |
| 1285 | `MoveNext` |
| 1337 | `GetEnumerator` |
| 1355 | `MoveNext` |
| 1356 | `get_Current` |
| 1521 | `get_HideoutController` |
| 1537 | `get_AreaDatas` |
| 1552 | `get_Producers` |
| 1570 | bool getter (`call_flag`) |
| 1576 | double getter (`call_double`) |
| 1582 | int getter (`call_int`) |
| 1602 | `get_Consumer` |
| 1618 | `get_Using` |
| 1636 | `get_Timer` |
| 1965 | `get_Name` |
| 1974 | `get_TemplateId` |
| 2065 | collection getter (`src.getter`) |
| 2299 | `get_HideoutController` |
| 2308 | `IsLoaded` |
| 2395 | `get_Inventory` |
| 2403 | `get_Grid` |
| 2412 | `get_Width` |
| 2413 | `get_Height` |
| 2434 | `get_ContainedItem` |
| 2444 | `get_Width` / `get_Height` (item) |
| 2513 | `get_IsCompleted` |
| 2526 | `get_IsFaulted` |
| 2535 | `get_Result` |
| 2552 | `get_Succeed` |
| 2561 | `get_Error` |

### `skeleton_visibility.h` (static methods)

| line | method |
|---|---|
| 655 | `get_Instance` (static) |
| 722 | `get_HighPolyOcclusionMask` (static) |
| 727 | `get_LowPolyOcclusionMask` (static) |

### `eft_api.h`

| line | method |
|---|---|
| 2550 | `get_Item` |
| 3993 | `update` (guarded call) |
| 4369 | `guarded_call_0` |

### `always_on.h`

| line | method |
|---|---|
| 840 | `ToString` |

### `quest_esp.h`

| line | method |
|---|---|
| 421 | `Contains` |
| 1188 | `get_Conditions` |

### `ItemModule.h`

| line | method |
|---|---|
| 334 | `get_QuestItem` |

### `PlayerModule.h`

| line | method |
|---|---|
| 143 | `set_IsGrounded` |
| 240 | `get_MovementContext` |

---

## Category D — unguarded `resolve_field()->offset` writes (RESOLVED 2026-12-17)

> **Resolved 2026-12-17.** Every former Category-D write now goes through
> `il2utils::try_write_field` (klass-compare liveness + `instance_size` bounds +
> `__try` + the Boehm write barrier for reference fields), and the two remaining
> raw cached-offset accesses in `PlayerModule.h` (`FreefallTime` /
> `_isGrounded`) and `WeaponModule.h` (`_isBot` read) now cache the `FieldInfo*`
> and use `try_write_field` / `try_read_field`. Offsets are resolved by name via
> the memoised `il2utils::resolve_field` (never hardcoded per build); compile-time
> managed field constants live centrally in `module/game_structs.h` with
> `dump.cs` provenance. The historical list of the original sites is kept below
> for reference.

| file:line | field / helper | gate present |
|---|---|---|
| `PlayerModule.cpp:133` | `ThermalVision._on` | `offset > 0` only |
| `PlayerModule.cpp:140` | `set_bool` lambda (`IsFpsStuck` etc.) | `offset > 0` only |
| `PlayerModule.cpp:157` | `Size` | `offset > 0` only |
| `PlayerModule.cpp:160` | `Stretch` | `offset > 0` only |
| `PlayerModule.cpp:209` | `NightVision._on` | `offset > 0` only |
| `PlayerModule.cpp:219` | `Intensity` | `offset > 0` only |
| `PlayerModule.cpp:372` | `set_f` lambda (`LOOT_RAYCAST_DISTANCE` etc.) | `offset > 0` only |
| `PlayerModule.cpp:885` | `<Standing>k__BackingField` (*not in walk's master list*) | none |
| `ItemModule.cpp:113` | `<SpawnedInSession>k__BackingField` | `offset > 0` only |
| `InventoryEditorModule.cpp:350` | `set_signed_int_field` | none |
| `InventoryEditorModule.cpp:358` | `set_float_field` | none |
| `InventoryEditorModule.cpp:417` | `Rarity` | none |
| `InventoryEditorModule.cpp:430` | `set_object_field` | none |
| `eft_api.h:4191` | `Name` (handbook placeholder rewrite) | `offset <= 0` only |
| `always_on.h:1827` | `status_value` field | none |
| `AiLimitModule.cpp:1490` | `_goalEnemy` | `offset > 0` only |
| `grenade_throw_probe.h:1193` | `set_grenade_field_bool` | none |
| `SeasonalPerksModule.cpp:219` | `write_field` | `offset <= 0` only |
| `WorldModule.cpp:3286` | `Id_spawn` | `offset > 0` only |
| `WorldModule.cpp:3304` | `<TriggerType>k__BackingField` | `offset > 0` only |

**Excluded (false positive in the walk):** `IcebreakerScenarioModule.h:150`
already gates on `klass->instance_size` (`field->offset < 0 || offset >=
instance_size`) — that is the *guarded* reference pattern, not a `(D)` site.

---

## Category E — stale-provenance comments (live build is `135148982`)

> Documentation only: these comments name an older build as the source of a
> signature/offset. The offsets are **not** changed — the tag only marks the
> provenance as stale so a future refresh notices it.

| file:line | names build |
|---|---|
| `quest_esp.h:1357` | `130148558` |
| `eft_api.h:2241` | `130148558` |
| `SeasonalPerksModule.h:12` | `130148558` |
| `PlayerActionsModule.h:16` | `130148558` |
| `hideout_reflection.h:302` | `130148558` |
| `QuestModule.cpp:393` | `130148558` |
| `common_hooks.h:95` | `135048914` |

---

## Master-list reconciliation

The exhaustive walk's master list is reproduced above with two corrections and
one addition, all verified against the current tree:

* **`PlayerModule.cpp` `set_EncumberDisabled:948`** was listed under `(B)`, but
  the cast already carries the trailing `const MethodInfo*`
  (`void (*)(Il2CppObject*, bool, const MethodInfo*)`). It is **correct**, not a
  `(B)` site, and is therefore not tagged.
* **`IcebreakerScenarioModule.h:150`** was listed under `(D)`, but the write is
  already gated on `klass->instance_size`. It is **correct**, not a `(D)` site,
  and is therefore not tagged.
* **`PlayerModule.cpp:874`** (`TryGetTraderInfo`) is a genuine `(B)` site
  (missing trailing `MethodInfo*`) that was **not** in the walk's master list; it
  is tagged here.
* **`PlayerModule.cpp:885`** (`<Standing>k__BackingField` write) is a genuine
  `(D)` site that was **not** in the walk's master list; it is tagged here.
* The `(E)` list has **7** sites (the walk said "6" but enumerated 7).

Counts of sites tagged: **A = 1, B = 73 (0 live), D = 20 (0 live as of 2026-12-17), E = 7**.
