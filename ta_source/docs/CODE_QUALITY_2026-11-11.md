# Code-quality audit & cleanup (2026-11-11)

A whole-tree code-quality investigation run from a clean checkout on the Linux
host (HEAD `f3091d4c9`). It complements `tools/handoff_code_quality_perf_2026-11-02.md`,
which was the previous pass and is largely applied. This pass found **six**
issues; four were fixed, two are structural and are documented here with a
concrete plan rather than done unilaterally.

Every gate below was run on the Linux host. Nothing here was build-verified —
there is no MSVC on this host, so the C++ changes owe a `Prod|x64` build + link
and a full `tools/tests` run on Windows before anyone calls them verified.

## Gate status, measured 2026-11-11

| Gate | Result | Exit |
|---|---|---|
| `python tools/audit_config_pointers.py` | 451 pointers / 38 module headers, all constructed | 0 |
| `python tools/audit_debug_format.py` | 227 call sites, 0 findings | 0 |
| `python tools/zone_gap.py` | 39 modules, 26 self-zoned, 0 unzoned bodies ≥10 lines | 0 |
| `python tools/audit_call_through.py` | 0 unguarded, 84 resolve-only | 0 |
| `sh tools/harness/run.sh` | all portable cases OK | 0 |
| `python -m pytest tools/tests -q` | 1259 passed, 132 skipped, 58 subtests, 0 failed (323 s) | 0 |
| `python tools/dup_scan.py --min-lines 25` | 13 code clones + 8 data clones | 1 (by design) |

The pytest figure is green on Linux for the first time in recent history — the
2026-11-02 pass recorded 1103 passed / 67 failed (red by construction on the
`cmd`-spawn compile-driver tests); those skip-guards have since landed.

---

## 1. Twelve modules accidentally inherited `Module` privately — FIXED

**Why it matters.** A `class X : Base` declaration defaults to **private**
inheritance. 25 modules wrote `class X : public Module`; 12 wrote
`class X : Module` — and the 12 are the *large* ones (ESP, Quest, Player, World,
Chams, Aimbot, Config, …). Nothing documented this as deliberate.

The private inheritance was being hidden by the module registry:
`ModuleManager::modules` was `std::vector<PVOID>` (a `void*`), so
`module<T>()` stored `static_cast<PVOID>(value)` and every read site did
`static_cast<Module*>(void_ptr)`. A typed `std::vector<Module*>` would not have
compiled for the private-inheritance modules — `static_cast<Module*>(esp_ptr)`
is ill-formed against a private base — which is why the `void*` was there. The
cost was six casts that erode type safety and a registry that would silently
accept a non-`Module` type.

**What was done.**

- The 12 headers now declare `class X : public Module`:
  `AimbotModule`, `AmmoHudModule`, `ChamsModule`, `ConfigModule`, `EspModule`,
  `MinimapModule`, `PlayerActionsModule`, `PlayerModule`, `QuestModule`,
  `WatermarkModule`, `WeaponModule`, `WorldModule`.
- `ModuleManager::modules` is now `std::vector<Module*>`; `module<T>()` pushes
  `value` directly and is guarded by
  `static_assert(std::is_convertible_v<T*, Module*>, …)` — which is exactly the
  check that would have caught the private inheritance at the point of
  registration.
- The six `static_cast<Module*>` sites in `ModuleManager.cpp` are gone.

## 2. `ModuleManager::init() const` const-cast `this` while mutating — FIXED

**Why it matters.** `init()` was declared `const` but its first line was
`auto* self = const_cast<ModuleManager*>(this);`, and it called the non-const
`m->init()` on every module. A `const` method that mutates through a
`const_cast` is a correctness smell; the `const` was not load-bearing (the only
call site is `get_instance()->init()`, already a non-const pointer).

**What was done.** Dropped `const` from the declaration, deleted the
`const_cast`, and the member accesses now read directly (`esp_module` instead of
`self->esp_module`). The remaining `const_cast`s in the tree are
`const_cast<Il2CppClass*>` against the vendored IL2CPP C API, which is a
const-incorrect SDK — those are correct and were left alone.

## 3. `eft_api.h` god-header fan-out — `eft_camera.h` removed; `eft_memory.h` stays

**Why it matters.** `eft_api.h` is 508 KB and included by **46** translation
units, so it is the tree's main rebuild serialization point. The 2026-11-10
split moved the camera and addressability helpers into `eft_camera.h` (208 KB)
and `eft_memory.h` (24 KB), but `eft_api.h` still re-included both as an
umbrella — so editing either helper still recompiled the ~46 consumers.

**Done (2026-11-11).** A comment-stripped, word-boundary scan showed `eft_api.h`
itself uses **no** `eft_camera.h` symbol, so that include was pure umbrella
fan-out and was removed:

- `eft_api.h`: `#include "eft_camera.h"` deleted.
- Direct `#include "eft_camera.h"` / `"../eft_camera.h"` added to the four files
  that actually use its symbols: `module/common_hooks.cpp` (`get_scope_zoom`),
  `module/impl/AimbotModule.cpp` (`world_to_screen_*`, `resolve_esp_camera_frame`),
  `module/impl/EspModule.cpp` (`world_to_screen`, `get_lens_renderer_from_weapon`,
  `optic_lens_*`, …), `module/impl/WorldModule.cpp` (`world_to_screen`).

**Why `eft_memory.h` stays.** `eft_api.h` itself calls `is_readable_address_cached`
(~25 sites) and `maybe_report_probe_memo`, so it cannot drop `eft_memory.h`; the
`size = 8` default also lives on that function's *definition*, so a forward
declaration in the umbrella would be a C2572. The `eft_memory.h` fan-out is
therefore not reducible while `eft_api.h` keeps those call sites.

**Not attempted — the remaining large re-exports.** `game_item_db.h` (76 KB),
`item_categories.h` (36 KB), `game_state.h` (36 KB), `quest_targets.h`,
`item_contents.h`, `unity.h` and `il2utils.h` are each their own umbrella; the
same comment-stripped scan per header, re-pointing only the consumers that use
each, is a larger separate refactor gated on a `Prod|x64` build.

**Verification.** `tools/analysis_tree.py --rebuild-shadow --check` parses **84 of
90** TUs before *and* after — removing `eft_camera.h` introduced no new parse
failures (the six pre-existing ones are unrelated: `DLL_OFFSET_FILE` redefinition,
the in-progress `ground_probe`/teleport work, and the known `injector`/`dxhook`
MSVC-isms). Not build-verified: the real gate is `Prod|x64`.

## 4. `SelectValue::get_options()` was dead code — FIXED

**Why it matters.** `get_options()` returned `std::vector<const char*>` by
value and had **no callers** anywhere in first-party code — only stale comments
warning about its ownership and a negative-control test asserting the code had
been moved *away* from it (`option_count()` replaced it for the per-frame size
read). Dead code with an ownership contract is worse than dead code: it invites
a future caller to re-introduce the per-frame vector copy the comments were
written to prevent.

**What was done.** Removed the declaration (`config/SelectValue.h`) and the
definition (`config/SelectValue.cpp`), simplified the `option_count()` comment,
and rewrote the four ownership comment blocks in
`QuestModule.{h,cpp}` / `HideoutModule.{h,cpp}` so they no longer instruct a
reader to "not `delete[]` anything returned by `get_options()`" — the method no
longer exists.

## 5. Four pure-virtual hooks force ~99 empty overrides — PARTIALLY DONE

**Why it matters.** `draw_overlay`, `application_update()`,
`gameworld_update()` and `init()` are pure virtual in `Module.h`, so every
module must write all four even when it uses none. `map_icf.py` measured 99
empty per-module overrides for exactly these (the linker folds them to zero
bytes, so the cost is boilerplate, not size). The *other* hooks
(`draw_menu_extra`, `prepare_menu_draw`, `clear_runtime_cache`, …) are already
defaulted no-ops — so the interface is inconsistent about when it forces a
module to acknowledge a hook.

**Done.** The four hooks now carry defaulted no-op bodies in `Module.h`
(commit `7c7aa4d98`), behaviour-neutral: every module still overrides them, and
the empty ones now inherit the same no-op. The `application_update(Il2CppObject*)`
overload keeps its forward-to-no-arg body.

**Deferred: removing the ~87 now-redundant empty overrides — 86 of 87 done, 1
deferred.** The mechanical deletion (76 out-of-line empty bodies, 11 inline
`override {}`, and their declarations) is now `tools/remove_empty_overrides.py`,
a byte-preserving tool with a dry-run and an explicit exclude set; two passes
applied it and removed **86** overrides (across 28 `.cpp` and 27 `.h` files).
The one left is `WorldModule::init`, whose module is still being edited by
another agent's uncommitted loot-physics work; clear the `EXCLUDE` set and
re-run once that lands. Not build-verified — gate the result on a `Prod|x64`
build. Trade-off to note: pure virtual forces a new module author to acknowledge
each hook (a forgetting module is a compile error today, and a silent no-op after
the change); if that guard is wanted, prefer a narrower mechanism (e.g. a comment
contract) rather than 99 empty bodies.

## 6. Redundant `to_string(...)` wrappers in config values — FIXED

**Why it matters.** Several config-value classes carried a private static
`to_string` whose only body was `return std::to_string(v);` — an indirection
that adds a layer without behaviour. The ones with real logic were left alone
(`CheckboxValue::to_string` uses `boolalpha`, `ColorpickerValue::to_string`
formats an `ImVec4`).

**What was done.** Removed the trivial wrappers and inlined `std::to_string`
in `IntTextboxValue`, `SelectValue`, `IntSliderEditableValue`,
`FloatSliderEditableValue` and `LanguageSelectValue`.

---

## Do-not list (house rules followed)

- Never `git add -A`; only the files named above were staged.
- Do not claim build verification — no MSVC on this host; the commit message
  says so.
- Findings 3 and 5 are not "fixed": they are structural/design changes on a
  shared branch and need sequencing, per `tools/handoff_code_quality_perf_2026-11-02.md`.
- The `Il2CppArray` trailing `void* data;` and the other "Do not touch" items in
  `AGENTS.md` were not affected by this pass.
