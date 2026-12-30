# Seasonal perks — what the client applies, and what it cannot

Reference note (2026-11-05). Written from the ISIL dump for build **130148558**,
which `compatibility/profiles/1.3.0.1.48558/manifest.json` records as
byte-identical to `TarkovAddons/GameDump/130148558` (EFT **1.3.0.1.48558**).

Sources (all under `TarkovAddons/ISIL-references/130148558/`):

| What | Where |
|---|---|
| Stat ids | `DiffableCs/Assembly-CSharp/EFT/EPerkRuntimeStatId.cs` |
| Runtime state / stat objects | `DiffableCs/Assembly-CSharp/EFT/PerkRuntimeState.cs`, `NumericPerkRuntimeValue.cs`, `BoolPerkRuntimeValue.cs` |
| Perk manager | `DiffableCs/Assembly-CSharp/EFT/PerkManager.cs` |
| Declared defaults | `IsilDump/Assembly-CSharp/EFT/PerkRuntimeStatRegistry.txt` (`CreateDefinitions`) |
| Disassembly | `IsilDump/Assembly-CSharp/EFT/...` |
| Method RVAs | `il2cpp-pdb/script.json` (`Address` is an RVA; VA = `0x180000000 + RVA`) |

---

## 1. Short answer

**The client implements seasonal perks as 22 typed runtime stats.** A perk's
effect object writes those stats; the local player's movement, health, physical,
firearm and UI code reads them. Anything that is a multiplier or an offset on an
existing client mechanic can therefore be observed here — and overridden from
the client, if you are willing to lie to your own game.

**Lucky and Unlucky have no client representation at all.** There is no stat,
no effect class, and no reader for either. Their effect, whatever it is, lives
on the server. See section 7 — that is a conclusion drawn from the dump, not
from community documentation.

**Bush parameters for OTHER players are replicated from the server**, so a local
override changes only your own client. See section 5.

---

## 2. How a perk becomes a number

```
Profile (+0xC0: Perks)              PerkManager
        └── +0x38: _runtimeState    PerkRuntimeState
                └── +0x10: Values   PerkRuntimeValue[]   (index == EPerkRuntimeStatId)
                        └── NumericPerkRuntimeValue
                                +0x10 Id
                                +0x18 DefaultValue
                                +0x1C Value
                        └── BoolPerkRuntimeValue
                                +0x10 Id
                                +0x18 DefaultValue
                                +0x19 Value
```

`PerkRuntimeState.GetNumericValue(EPerkRuntimeStatId)` (RVA **0x8B5530**)
bounds-checks the id against the array's `max_length`, loads
`Values[id]`, and returns it only when its class is `NumericPerkRuntimeValue`
(otherwise null). `GetBoolValue` (RVA **0x8B55B0**) is the same for
`BoolPerkRuntimeValue`. Perk properties such as
`PerkManager.get_BushSlowdownMultiplier` (RVA **0x8AE0C0**) are three
instructions around one `GetNumericValue` call plus a read of `Value +0x1C`.

A perk effect implements `ISeasonalPerkEffect.TryApply(PerkRuntimeState)` and
writes through `Add`/`Multiply`. `PerkManager.BuildAggregateState` (RVA
**0x8B0270**) first resets every stat to its declared default, then applies
every active effect in registration order. That is the refresh path a stat
override has to survive.

Example — `BushInteractionMultipliersPerkEffect.TryApply` (RVA **0xEFD9E0**,
verified against the raw bytes with capstone because the rendered dump's branch
arrows are ambiguous):

```
template.MultiplierSecondary (+0x14) > 0 ? multiply stat 13 by it
template.MultiplierPrimary   (+0x10) > 0 ? multiply stat 14 by it
```

A non-positive template value is treated as `1.0` — "no effect" — not as a
zero multiplier.

Stat defaults come from `PerkRuntimeStatRegistry.CreateDefinitions`: the
multiplier stats default to `1.0`, the two capacity offsets to `0.0`, and the
boolean stats to `false`.

---

## 3. The 22 stats, and who reads them

"Consumer" means gameplay code in the client. The `PerkManager.get_*` wrapper
and the perk effect classes read every stat too, but those are plumbing, not
consumers.

| id | stat | kind / default | client consumer |
|---:|---|---|---|
| 0 | `PmcExperienceMultiplier` | numeric 1.0 | none in gameplay; `PerkManager.FillSeasonalBonuses`/`AddPmcExperienceBonus` builds a `BonusDescriptor`. XP is awarded by the server. |
| 1 | `EnergyDrainMultiplier` | numeric 1.0 | `ActiveHealthController.get_EnergyDrainMultiplier` (`ActiveHealthController.txt:8596`) |
| 2 | `HydrationDrainMultiplier` | numeric 1.0 | `ActiveHealthController.get_HydrationDrainMultiplier` (`:8774`) |
| 3 | `BleedingChanceMultiplier` | numeric 1.0 | `ActiveHealthController.ApplyDamage` (`:27407`) |
| 4 | `FractureChanceMultiplier` | numeric 1.0 | `ActiveHealthController.ApplyDamage` (`:28098`) |
| 5 | `PersistentFreshWounds` | **bool** false | `ActiveHealthController.DoBleed` (`:34342`); `ActiveHealthController.Wound.get_DefaultWorkTime` (`ActiveHealthController_NestedType_Wound.txt:175`) |
| 6 | `FallDamageMultiplier` | numeric 1.0 | `Physical.OnWeightUpdated` (`Physical.txt:12736`) and `get_PerkFallDamageMultiplier` |
| 7 | `StaminaConsumptionMultiplier` | numeric 1.0 | `Physical.RefreshPerkStaminaConsumptionMultipliers` (`:13575`) |
| 8 | `StaminaRestorationMultiplier` | numeric 1.0 | `Physical.GetStaminaRestorationFunc` (`:14335`) |
| 9 | `HandsStaminaRestorationMultiplier` | numeric 1.0 | `Physical.GetHandsRestorationFunc` (`:14521`) |
| 10 | `StaminaCapacityOffset` | numeric 0.0 | `Physical.GetStaminaCapacityFunc` (`:14985`) |
| 11 | `HandsStaminaCapacityOffset` | numeric 0.0 | `Physical.GetHandsCapacityFunc` (`:15294`), `Physical.HandsStaminaFunction` (`:15681`) |
| 12 | `RunSpeedMultiplier` | numeric 1.0 | `MovementContext.UpdateStrengthCurveCache` (`MovementContext.txt:19142`) |
| 13 | `BushNoiseMultiplier` | numeric 1.0 | `PlayerBridge.get_BushNoiseMultiplier` (`PlayerBridge.txt:464`; RVA **0x25BFA10**) → `TreeInteractive.GetEffectiveRolloff` (RVA **0x13A8470**) |
| 14 | `BushSlowdownMultiplier` | numeric 1.0 | `MovementContext.RefreshObstacleRestrictions` (`MovementContext.txt:13004`; RVA **0x8C4A00**) |
| 15 | `BoltReloadTimeMultiplier` | numeric 1.0 | `FirearmController.GetWeaponReloadAnimationSpeed` (`Player_NestedType_FirearmController.txt:6659`) |
| 16 | `MechanicalKeyUsageChanceMultiplier` | numeric 1.0 | `PerkManager.HasKeyUsageSavePerkActive` (`PerkManager.txt:8141`) → `GetKeyUsageConsumptionChance` → `CardReader`, `KeycardDoor`, `WorldInteractiveObject` |
| 17 | `ElectronicKeyUsageChanceMultiplier` | numeric 1.0 | same path (`PerkManager.txt:8188`) |
| 18 | `RagfairTraderOffersOnly` | **bool** false | `RagFair.get_TraderOffersOnlyForced` (`RagFair.txt:6556`) |
| 19 | `DisableInsurance` | **bool** false | `InsuranceCompany.get_HasInsurers` (`InsuranceCompany.txt:1592`) |
| 20 | `CraftTimeMultiplier` | numeric 1.0 | none in gameplay; `PerkManager.FillSeasonalBonuses`/`AddCraftTimeBonus` builds a `BonusDescriptor`. Craft completion is the server's. |
| 21 | `HandsStaminaConsumptionMultiplier` | numeric 1.0 | `Physical.RefreshPerkStaminaConsumptionMultipliers` (`:13697`) |

Two shapes are worth calling out because they are easy to get wrong:

- The two capacity stats are **offsets**, not multipliers. Their neutral value
  is `0.0`; forcing them to `1.0` would add a whole capacity unit.
- `PersistentFreshWounds`, `RagfairTraderOffersOnly` and `DisableInsurance` are
  **booleans**. They are read through `GetBoolValue`, not `GetNumericValue`, so
  a numeric-only override silently misses them.

---

## 4. Bush-borne, end to end

This is the one perk with two independent client effects, and it is the clearest
worked example of the whole pipeline.

**Entering a bush.** `TreeInteractive.EnterBush` (RVA **0x13A8920**) increments
`MovementContext._bushZoneCount` (`MovementContext.txt` `OnEnterBush`, RVA
**0x8C49D0**, `inc dword ptr [rcx+2E4h]`) and tail-calls
`RefreshObstacleRestrictions`. `ExitBush` (RVA **0x13A8A30**) decrements it.

**Slowdown.** `RefreshObstacleRestrictions` takes the most restrictive
`ObstacleCollider.speedMlp` (`+0x38`) among the obstacles currently entered,
then at IL 419 reads stat **14**, and computes:

```
limit = 1 - (1 - obstacleLimit) * perkStat14          ; IL 454-457
AddStateSpeedLimit(limit, ESpeedLimit.Swamp = 5)      ; IL 904
```

`ESpeedLimit` is declared inside `EFT.Player` (`DiffableCs/.../EFT/Player.cs:2628`;
`Swamp = 5`). So `perkStat14 == 0` removes the bush slowdown entirely,
`== 1` leaves it at the obstacle's own value, and `> 1` makes it worse.

Two preconditions matter:

- **There must be an `ObstacleCollider` entry.** The 1.0 base comes from a
  static float (`[18666B280h]` in this build), and the multiplier applies to the
  obstacle's own `speedMlp`. A bush with no collider entry is not slowed in the
  first place, and the perk has nothing to remove.
- **`get_IsInBushZone`** (RVA **0x8C4850**) is a getter with no consumer. Do not
  use it as the gate for whether bushes affect you.

**Noise.** At the audio end, `PlayerBridge.get_BushNoiseMultiplier` reads stat
**13** from `Profile.Perks` and falls back to `1.0`;
`TreeInteractive.GetEffectiveRolloff` multiplies it into the rustle volume.
`perkStat13 == 0` is silence, `1.0` is the unperked rustle.

---

## 5. The observer side is replicated, not simulated

The client is told the local player's perk parameters by the server and passes
its own to observers:

| Where | Evidence |
|---|---|
| `SeasonalPerksData`/`PerkManager.ReplacePerkEffectParameters` | the perk set and effect parameters arrive from the backend |
| `PerksParamsCommandMessage` (`+0x10` bush noise, `+0x14` bush slowdown, `+0x18` run speed) | `DiffableCs/.../EFT/NextObservedPlayer/PerksParamsCommandMessage.cs` |
| `ObservedPlayerInfoContainer.ApplyPerkParametersCommand` | stores the replicated three values |
| `ObserverBridge.get_BushNoiseMultiplier` (RVA **0x25C04F0**) | reads the replicated value, not a runtime state |

Consequence: changing your own `PerkRuntimeState` changes your movement and
audio on your client. It does not change what other players' clients do, because
their copy of your bush parameters came from the server. Conversely, the
replicated values are why a locally suppressed bush slowdown is invisible to
everyone else — including anti-cheat-adjacent comparisons, which this note does
not attempt to reason about.

---

## 6. What the 22 stats do NOT cover

These perk effects exist in the client as data and/or client-side UI, but they
are not numeric stats and a stat override cannot reach them:

- **Secure-container restrictions.** `CanStoreInSecureContainer` consults
  `PerkManager.SecureContainerRestrictions`, a list of filter rules. The
  restriction is enforced again by the server.
- **Item-use effects (allergy).** `ItemUseEffects` / `ResolvedItemUseEffects` on
  the runtime state, resolved per item template.
- **Item resource drain.** `ItemResourceUsageEffects`, read per item.
- **Skill experience / max-level caps.** `SkillExperienceMultipliers`,
  `SkillMaxLevels`, `GlobalSkillExperienceMultiplier`. Client skills are awarded
  by the server.
- **Trader price multipliers.** Internal `_trader*PriceMultipliers` arrays read
  through `GetTraderPriceMultiplier`; the transaction totals are the server's.
- **Scheduled mail / backend-only effects.** See section 7's mechanism.

XP (stat 0) and craft time (stat 20) are numeric but only ever become a
`BonusDescriptor` on the client; the outcome is server-side. Neutralising them
locally changes the number the client sends or displays, not what the server
grants.

---

## 7. Lucky and Unlucky have no client effect

The dump supports this three ways.

**1. No statistic.** `EPerkRuntimeStatId` has 22 members and none of them is
about luck. A numeric perk effect has nowhere to put a luck value.

**2. No effect class.** A search of `il2cpp-pdb/script.json` for `luck`
(case-insensitive) returns exactly two methods:

```
0x9462A0  EFT.SkillManager$$get_AttentionEliteLuckySearchValue
0x6ABA00  EFT.NextObservedPlayer.ObservedPlayerInventoryInfo.ObservedProfileSkillInfo$$get_AttentionEliteLuckySearchValue
```

and `EBuffId.AttentionEliteLuckySearch = 46` (`EFT/EBuffId.cs:51`). That is the
**Attention skill's elite buff** — an unrelated skill-tree effect on search
speed/quality. It is not the seasonal perk, and changing it would change the
wrong thing.

**3. The backend-only path applies nothing.** `BackendOnlyPerkEffectData`
creates a `BackendOnlyPerkEffect`, which is **not** an `ISeasonalPerkEffect`:
it has no `TryApply`, so it can never be registered on a `PerkRuntimeState`.
The sealed `SeasonalBackendPerkEffect<T1,T2>.TryApply` (RVA **0x6C66F0**, the
same body the linker folded `Array.Empty…` helpers into) is a trivial
`return` — there is no state write to intercept.

So there is no client code path that decides whether Lucky or Unlucky helps or
hurts. Whatever the perks do happens on the backend, before the client sees a
result. Public community references describe both as flavour text with no
stated magnitude, which is consistent with this; the dump alone is enough to
rule the client out.

**What a card can honestly show about them:** that a perk id is active
(`PerkManager.ActivePerkIds`, or the `_activeCommonPerks` / `_activePersonalPerks`
counts), and that it produces **no** delta in any of the 22 stats. It cannot
show a luck magnitude, because the client never receives one, and it cannot
change the outcome.

---

## 8. What a client override can and cannot change

**Can** (local client only): every stat in section 3 with a consumer — energy and
hydration drain, bleeding and fracture chance, persistent fresh wounds, fall
damage, the six stamina stats, run speed, bush noise and slowdown, bolt reload
animation speed, key save chance, the ragfair and insurance UI flags.

**Cannot:**

- Lucky/Unlucky, XP awards, craft completion, insurance settlement, ragfair
  offers, secure-container enforcement, and the trader price actually charged —
  all decided by the server.
- Other players' behaviour. Their bush noise/slowdown/run-speed parameters are
  replicated by the server (section 5).
- Anything list-based or per-item (section 6).

The one sharp edge: the client's key save chance and damage numbers are computed
locally and then reported; forcing them changes what you do, not what the
server records. Treat the card as a local behaviour control, not an authority
override.

---

## 9. Re-deriving this note for a new build

1. `il2cpp-pdb/script.json`'s `ScriptMethod[].Address` is an **RVA**. Resolve a
   name there, then add `0x180000000` (the default `ImageBase` of
   `GameAssembly.dll`) if you need a VA. Never carry an RVA across builds.
2. The stat ids and kinds are in `EPerkRuntimeStatId.cs`; the defaults are the
   `Move [rsp-2C], <imm>` pairs in `PerkRuntimeStatRegistry.CreateDefinitions`.
   Do not infer a default from the stat's name — the capacity offsets are 0.
3. The consumer list is reproducible by grepping the dump for
   `PerkRuntimeState.GetNumericValue` and `PerkRuntimeState.GetBoolValue` and
   taking the last argument; the section-3 table is the result of that scan plus
   one round of reading each enclosing method. The `PerkManager.get_*` hits are
   the wrappers and should be ignored when counting gameplay readers.
4. When a rendered branch looks wrong, disassemble the raw bytes at the RVA from
   `GameDump/<build>/GameAssembly.dll` (capstone) rather than trusting the
   dump's text. `BushInteractionMultipliersPerkEffect.TryApply` is the case that
   taught this: the text reads like a no-op, the bytes show the multiply.
5. Field offsets (`Perks +0xC0`, `_runtimeState +0x38`, `Value +0x1C`) are
   build-specific. Runtime code resolves them by name; only this note hardcodes
   them, as evidence.

---

## 10. The Seasonal Perks card

`module/impl/SeasonalPerksModule` turns the findings above into a control: it
hooks `PerkRuntimeState.GetNumericValue` and `GetBoolValue`, applies only to the
**local** player's runtime state, and offers one checkbox per season-one
**personal modifier**. A checked perk is forced onto the player: the hook
recomputes the statistic from the entry's own `DefaultValue` -- the product of
the checked perks' multipliers, the sum of their offsets, or `true` for the one
boolean -- and writes it over `Value`.

The numbers are carried by the card rather than read from the game, because the
effect classes take them from backend season data this client never stores
(section 2's `SprintSpeedMultiplierPerkEffect` reads `[this+0x10]`). They are the
official wiki's percentages, with the two capacity offsets in the flat stamina
points the wiki states:

| checkbox | stats | forced value |
|---|---|---|
| Bushborne | 13 noise, 14 slowdown | x0.25 each |
| Sprinter | 12 run speed | x1.05 |
| Third Leg | 12 run speed | x0.99 |
| Marathon Runner | 7, 21 stamina drain | x0.80 each |
| Exhaustion | 8, 9 stamina recovery; 10, 11 capacity | x0.80 each; -10 each |
| Youth | 1 energy drain; 10, 11 capacity | x0.80; +10 each |
| Thrombophilia | 3 bleeding | x0.75 |
| Hemophilia | 3 bleeding | x1.25 |
| Polyphagia | 1 energy drain | x0.80 |
| Chronic Fatigue Syndrome | 1 energy drain | x1.20 |
| Hypodipsia | 2 hydration drain | x0.80 |
| Polydipsia | 2 hydration drain | x1.15 |
| Sturdy Bones | 4 fracture, 6 fall damage | x0.75; x0.80 |
| Osteoporosis | 4 fracture, 6 fall damage | x1.25; x1.20 |
| Dr. Jekyll | 5 persistent fresh wounds | `true` |
| Safecracker | 16 mechanical key usage | x0.75 |

**A statistic, not a perk, is the unit of composition.** Perks that share a
statistic multiply (or add) as the game's own aggregate would: Sprinter and
Third Leg checked together give run speed `1.05 x 0.99 = 1.0395`, and Exhaustion
with Youth on capacity gives `-10 + 10 = 0`. Because the target is derived from
`DefaultValue`, a forced statistic **replaces** whatever the profile's own perks
computed rather than stacking on top of it; that keeps a checkbox's effect the
same whether or not the season also granted that perk.

**`id` is one byte, not an `int`.** `EPerkRuntimeStatId` is byte-backed, so the
generated signature is `GetNumericValue(EPerkRuntimeStatId valueId)` with
`valueId` as `uint8_t`; the callers set only `dl` (`mov dl,1` in
`ActiveHealthController.get_EnergyDrainMultiplier`, `movzx ebx,dl` in the
getter). Windows x64 does not define the upper 24 bits of `EDX` on those calls,
so a detour declared with an `int` parameter read unrelated garbage, tripped its
own `id >= 22` guard and skipped every override — that was the 2026-11-09
defect. Both detours take `std::uint8_t`, and the install-time signature check
pins the width so a build that ever widened the enum fails the install instead
of silently flooring the id again. The width is read off the enum **class**
(`EPerkRuntimeStatId`, `actualSize == 1`), not the parameter's signature type:
in IL2CPP metadata an enum parameter is `IL2CPP_TYPE_VALUETYPE`, and the
`uint8_t` in the generated signature is the codegen lowering the enum to its
underlying type — a different thing from the `Il2CppType` the gate inspects.
The first version of the gate demanded `IL2CPP_TYPE_U1` on the parameter
itself, which is never true for an enum, so it refused every install and the
card did nothing while the suite stayed green — the 2026-11-13 defect, fixed by
accepting `VALUETYPE` and checking the class's `actualSize`.

**Changing the checked set rebuilds, writes, then notifies — in that order.**
Several consumers take a copy of a statistic when they are notified rather than
reading it again: `Physical.OnPerksChanged` copies stats 7 and 21 into
`Stamina.ConsumptionMultiplier`, dirties the capacity `Compute<float>` objects
for 8-11, and calls through `WeightRelatedValuesUpdated`, which re-caches the
run-speed curve in `MovementContext+0x384`. Those copies are made *during* the
notification. So each change runs the game's own `PerkManager.BuildAggregateState`
with the hooks suppressed (unchecking a perk has to restore the profile's value,
not leave a forced one behind), writes the forced statistics into the state's
`Values` array, and only then raises `PerkManager.OnChanged`. A write before the
rebuild is erased by it; a write after the notification reaches no cached copy.
The same sequence runs the first time a local state is seen with something
already checked, because the player's `Physical` may have cached before the card
existed. Nothing runs when nothing is checked — the game's aggregate is left
alone. The event is raised through the delegate's own `Invoke`, which is what
`PerkManager.Refresh` compiles to, multicast case included.

**No checkbox exists for a perk the client cannot apply.** The common modifiers
are server-enforced (XP, craft completion, insurance, flea-market offers), and
so are Lucky and Unlucky (section 7) and every perk whose effect is a skill
level, a reward, or a container grant. Several personal modifiers also have a
server-side half that this card does not apply: Third Leg's 5% Therapist
discount, and the server's record of key durability and damage. Stats 15 and 17
(bolt reload speed, electronic-key save chance) have no season-one personal
modifier behind them, so they get no control either; the readout still lists
them, labelled "(no perk)", if they differ from their defaults.

The readout under the checkboxes lists every statistic whose entry currently
differs from its `DefaultValue`, and prints that entry's own `Value` — the
number the game's readers actually get — marked "applied locally" only when that
value is the one the checked set defines. It is not a statement of intent: rows
that merely *should* have been forced show their real value, so a write that
went nowhere is visible instead of being reported as success.

