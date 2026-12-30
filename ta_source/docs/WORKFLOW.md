# docs/WORKFLOW.md

How to build, deploy, diagnose and verify this project. Written 2026-09-30
because all of it had to be re-derived from scratch otherwise — none of it was
written down anywhere, and several parts of it are actively misleading if you
guess rather than check.

Companion documents: `docs/AGENTS_TODO.md` (what is still outstanding),
`docs/CLEANUP_AUDIT.md` (the stale-code record), `TarkovAddons/il2cpp/PROVENANCE.md`
(where the vendored IL2CPP headers came from and how that was verified).

---

## Build and deploy

**There are two build systems.** Both are maintained. They must produce
interchangeable artefacts, and `tools/tests/test_cmake_prod_flags.py` exists
because they did not. **`python tools\deploy.py build` now drives CMake** (since
2026-10-10), which makes CMake the default path for everything that reads the
deploy folder; MSBuild stays for the two configurations CMake has no targets
for and for `--backend msbuild`.

| | CMake (default) | MSBuild (legacy) |
|---|---|---|
| configure | `tools\configure_cmake.ps1`, or automatically by `deploy.py build` | none needed |
| build | `python tools\deploy.py build` (CMake: Debug, Prod), or `tools\build_cmake.ps1` | `python tools\deploy.py build --backend msbuild` (Release, Prod no aimbot, or any config on request), or `tools\build.ps1 -Slot <n>` |
| generator | Ninja | MSBuild |
| build tree | `build\Prod\x64\<slot>\` | `x64\Prod_<slot>\` |
| output | `TarkovAddons\out\prod\with_aimbot\` (via `copy_out.ps1`) | same |
| analysis | `build\analysis\x64\tidy\` (`-DTA_NO_PCH=ON`, **never deployed**) | n/a |

```powershell
# The default: CMake for Debug and Prod. Configures the tree on first use.
python tools\deploy.py build --config Prod
python tools\deploy.py build --rebuild              # deletes and reconfigures the tree

# The same thing through the standalone scripts, unchanged:
tools\configure_cmake.ps1 -Configuration Prod
tools\build_cmake.ps1 -Configuration Prod

# MSBuild, for Release / "Prod no aimbot" (no CMake target exists for them):
python tools\deploy.py build --config "Prod no aimbot"   # MSBuild is chosen, and says so
python tools\deploy.py build --backend msbuild           # force it for any configuration

# One MSBuild project only, private IntDir:
tools\build.ps1 -Slot <n>
```

`deploy.py build` searches for `cmake.exe` and `vcvars64.bat` the way it already
searched for MSBuild and says how to install either if missing; it stages the
Prod output with `copy_out.ps1`, so `install` keeps reading the same folder.
`--backend cmake` with a configuration CMake does not define is an error rather
than a silent toolchain switch, and a missing CMake never falls back to MSBuild
by itself.

**The CMake tree relinks the three DLLs on every build, even a no-op one
(~20 s).** None of the DLLs exports anything, so `link.exe` writes no import
library, while CMake declares `<target>.lib` as a second output of every link
edge — ninja sees the missing file and re-runs the link forever. Pre-existing:
`build_cmake.ps1` has the same behaviour on the same tree. Not "fixed" by
exporting symbols, which would change the DLL bytes the MSBuild path does not
produce.

`$env:SLOT` selects the build tree (default `opencode`), which is how two
agents avoid colliding on one `IntDir`/`build/` — see "Multiple agents share one
tree" in `AGENTS.md`. **Until 2026-10-10 it selected the MSBuild tree and
silently ignored the CMake one**: `configure_cmake.bat` hardcoded `opencode`,
so `build_cmake.ps1 -Rebuild` with a private slot deleted that slot, configured
`opencode` instead, and reported `Configure failed; no build.ninja`. Both are
fixed; `deploy.py` reads the same variable for its CMake tree. `tools/tests`
does not cover the scripts, so the check is simply to run a build with
`$env:SLOT` set and see the tree you asked for.

**Do not compare build times across the two.** MSBuild is `/MP`-disabled per
project (`MultiProcessorCompilation false`) and parallelises at the project
level; Ninja parallelises per translation unit. Neither number is a baseline
for the other.

### What the CMake conversion actually bought

The stated reason for switching to CMake was to reach better tooling. Worth
separating, because the two halves have very different values:

**Duplicate-code detection — CMake contributes nothing to it.** No build
system has a notion of code content; it builds a dependency graph. What CMake
gave is `compile_commands.json`, which Ninja exports and the Visual Studio
generator does not, and that is the input every clang-based tool needs.

**Coverage — the only executable coverage of real code here, and it needs no
game.** `tools/harness` compiles six headers of first-party code portably; with
clang it can instrument them:

```sh
sh tools/harness/run.sh --coverage          # clang only; exits 2 under CXX=g++
```

Measured 2026-10-12, first-party files only: **376/402 lines, 93.53%**;
functions 48/51. It covers six files out of 186, and that ceiling is the point —
everything else needs the game.

**Two traps, both of which produced a clean wrong answer here:**

- `llvm-cov report a b c -instr-profile=p` uses **only the first binary's**
  coverage mapping and silently ignores the rest. It reported a flawless **100%**
  over 2 of the 6 files. Several binaries need one `-object` each **and** the
  first binary positionally.
- The **first binary must be positional as well**; with only `-object` flags,
  llvm-cov treats the trailing source filters as objects and fails with
  *"The file was not recognized as a valid object file"*.

`run.sh --coverage` does both correctly and refuses to emit a report built from
zero profiles.

**A static head start on Tracy zones — `tools/zone_gap.py`.** "Unzoned" is the
most expensive state a hot function can be in and nothing warns you, because
`ModuleManager::apply` names every module dynamically so it still gets a tidy
row:

```powershell
python tools\zone_gap.py                    # ranked gaps; exit 1 = found, 2 = checked nothing
python tools\zone_gap.py --min-lines 40
python tools\zone_gap.py --json
python tools\zone_gap.py --list-zones --names   # the zone inventory, comments stripped
```

Measured 2026-10-12: **14 of 31 registered modules carry no `TA_ZONE_N` in
their own files**, largest unzoned per-frame body first —
`WorldModule::gameworld_update` at **194 lines**. **Size is not cost**: it ranks
where to instrument, not what is slow, and this project has measured 83× swings
in call count between sessions on one binary.

`--list-zones` reports **156 live names / 157 call sites / 30 files**, where a
plain `rg` scan says 158. Both extras are not zones: one is a usage example
inside a `//` comment in `tracy_bridge.h`, the other a **deliberately
commented-out** zone at `QuestModule.cpp:1142`. Comments are stripped before
counting, because a checker that can pass on a comment is not a checker —
which is what `test_profile_path.py` exists for, reached here by a new route.

**clang-tidy — works, and is cheap enough to run on demand.** Measured
2026-10-10 on this tree, LLVM 23.1.3 from `C:\Program Files\LLVM`:

```powershell
tools\run_tidy.ps1                                        # 79 TUs, 16 jobs
tools\run_tidy.ps1 -File module\impl\WorldModule.cpp      # one file
tools\run_tidy.ps1 -File module\impl\WorldModule.cpp -Checks '*'
tools\run_tidy.ps1 -Trace                                 # include analyzer path traces
```

Whole first-party tree: **253 diagnostics in 216 s**, 41 files. The output is
a report, not a gate — there is no test target in this project and turning
these into errors would only make people mute them.

Two things had to be solved first, and both were measured rather than guessed:

1. **clang cannot read a cl.exe-produced PCH.** Pointed at the normal build
   tree it fails immediately: `file '...cmake_pch.cxx.pch' is not a valid PCH
   file: file doesn't start with precompiled file magic`. Hence
   `-DTA_NO_PCH=ON` (top-level `CMakeLists.txt`, default **OFF**, analysis
   trees only) and a separate tree at `build\analysis\x64\tidy`. **Never point
   this at `build\Prod`** — `test_tidy_config.py` asserts it does not.
2. **The Windows SDK include paths live in `INCLUDE`**, set by `vcvars64.bat`,
   not in `-I` flags in the database. `run_tidy.ps1` therefore runs
   clang-tidy from inside a vcvars64 shell.

**The check list is curated, and `.clang-tidy` says why.** Unfiltered,
clang-tidy produces **1067 warnings on a 2 KB file** — essentially all inside
`external/imgui/imgui.h` and the SDK. With the header filter it is 1. So
`HeaderFilterRegex` does the real work, and it needs *negative lookaheads*:
clang-tidy reports a header by the path it was reached through, which for an
include inside `module/impl` is
`.../TarkovAddons/module/impl/../../il2cpp/libil2cpp/il2cpp-api-types.h`, and
a plain allow-list for `.../TarkovAddons/module/...` accepts the whole
Unity-generated tree two `..` away.

Six checks are disabled, each with its measured justification in the file.
The two that matter most are the ones that fire on this codebase's
deliberate design:

- `clang-analyzer-security.ArrayBound` — every hit is `&loot_array->data[i]`
  over `loot_array->max_length`, i.e. the extra trailing `void* data;` on
  `Il2CppArray` that "Do not touch" says must not be removed. The analyzer
  cannot see that the loop bound and the array length come from the same
  object.
- `performance-no-int-to-ptr` — the IL2CPP field-access idiom
  `*(T**)(uintptr_t + field->offset)`, used ~70 times. The offset genuinely
  is a runtime integer.

There is real signal underneath them: `clang-analyzer-deadcode.DeadStores`
(`AimbotModule.cpp:554`), `bugprone-use-after-move`,
`bugprone-unchecked-string-to-number-conversion`,
`bugprone-switch-missing-default-case` are each worth one look. **None of
them has been triaged** — this is a fresh report on a fresh tool, and a
finding from it is not yet a claim.

`test_tidy_config.py` (9 cases) runs the header-filter regex over every
header on disk in both directions, and asserts no check is disabled without a
comment naming the file and hit count that justifies it.

### Finding duplicated code

`tools/dup_scan.py` is a token-level clone detector in the PMD-CPD family.
CMake did not write it and could not have.

```powershell
python tools\dup_scan.py                    # whole tree, >= 10 duplicated lines
python tools\dup_scan.py --min-lines 25     # only big offenders
python tools\dup_scan.py --renamed          # ignore identifier names too
python tools\dup_scan.py --format json      # machine-readable
python tools\dup_scan.py --list-files       # what it would scan
```

Exit 0 = clean, 1 = duplication found, **2 = it checked nothing**, the same
contract as `audit_config_pointers.py`.

Measured 2026-12-17, on this tree: **310 first-party files, of which 291 are
large enough to compare at the default 50-token window, 684,766 tokens** (~13 s;
the wall time is a property of the host, the counts are a property of the tree).
The file count and token band are re-derived by `test_dup_scan.py`, which pins
both rather than trusting this paragraph; re-measure rather than transcribe.
At `--min-lines 10` it reports **90 code clones**, **10 data tables** (suppressed
without `--data`), and **23 mass-duplication buckets** over 96 hits that it
declines to compare. The largest code clone is 58 lines —
`EspModule.cpp:802-859`/`LootTeleportModule.cpp:250-276`, the item-selection
filter the Loot Teleporter card deliberately duplicates from the ESP card (see
`LootTeleportModule.h`). The next two are 45 and 44 lines:
`QuestModule.cpp:1510-1554`/`1784-1816` and
`ChamsModule.cpp:877-920`/`2065-2088` — the first being near-identical
quest-condition completion blocks, which is the kind of pair where a fix applied
to one copy is silently absent from the other.

(The 2026-11-03 figures this paragraph carried were 242 files / 231 comparable /
543,373 tokens / 73 clones, with the same pairs 40-odd lines further down. The
clone did not change; the line numbers did, which is why they are re-derived
rather than trusted.)

Three properties worth knowing before trusting or dismissing it:

- **It does not preprocess.** `#ifdef` branches are lexed as written, so two
  mutually exclusive branches can be reported as a clone. Macros are not
  expanded either.
- **A hash is a bucket key, never evidence.** Candidates are bucketed by a
  rolling polynomial hash and then re-checked token by token, so a collision
  cannot invent a finding. `test_dup_scan.py` shrinks the modulus to 2**8 to
  force collisions and asserts nothing unverified is reported; that control
  was itself negative-controlled by deleting the verification.
- **Data tables are separated from code.** Without that, `WorldModule.h`'s
  90-line `spawn_bot_roles_[]` won the entire report — every entry lexes to
  the same `NUM , } , { NUM ,` once comments are gone, so the array matches
  itself. `--data` shows the suppressed ones.

It skips, and prints the count for, every exclusion: `external/` (106),
`libil2cpp/` (6), `include/` (1, `common.h` — the `#include "common.h"` that
opens all 82 TUs is therefore invisible to it), `GameDump/` (841), and the two
embedded-data headers `gui/menu/resources.h` and `assets/asset_bundles.h`.

### Which duplicated code actually costs bytes

`dup_scan.py` stops at the source, so it cannot tell you whether a clone
survives into the DLL. `tools/map_icf.py` starts from the other end: MSVC's
linker performs Identical COMDAT Folding, and two functions that compile to
byte-identical machine code end up at ONE address in the `.map` file.

```powershell
python tools\map_icf.py                  # newest .map under out/ or x64/
python tools\map_icf.py --unfolded       # near-duplicates that did NOT fold
python tools\map_icf.py --all            # unfiltered, incl. compiler thunks
python tools\map_icf.py --format json
```

Exit 0 = nothing folded, 1 = duplication found, **2 = it checked nothing**.

**The raw number is a lie and the default is the honest one.** Grouping every
symbol that shares an address — call it *twenty thousand* symbols in a couple of
thousand groups — is almost entirely three categories which are not duplicated
logic: `$unwind$` unwind records (several thousand of them, the largest single
group over a thousand symbols — sharing an address there means "no unwind info",
not "identical code"), compiler-generated thunks (`?dtor$N`, `??_R0`..`??_R4`),
and std/imgui template instantiations.
After excluding those: **162 groups, 674 first-party symbols, 512 copies the
linker already removed.** Re-derived 2026-12-17 from the newest `Prod` `.map`
in the tree. This figure moves with every build — the
linker's folding changes as functions move and as other workstreams land — so
re-run `map_icf.py` rather than transcribe it. For context, the immediately
preceding builds on this branch read 160/669/509 (2026-12-16), 166/631/465 (2026-12-15), 165/631/466 (2026-12-14), 164/627/463 (2026-12-08), 136/445/309 (2026-11-28), 130/420/290 (2026-11-12),
136/521/385 (2026-11-10, shared-helper-extraction build), 136/517/381, and lower
through the menu/bigmap builds; do not carry any of those forward.
`--all` shows the raw view, labelled.

**The raw half is deliberately NOT quoted as a figure, and that is a decision,
not an omission.** It moves with every function added to the tree — this
session's raw total moved three times across three builds of *near-identical*
source, which is why quoting it had produced three different numbers in three
files at once in an earlier session. The first-party half is stable because it
only counts hand-written symbols; it is the half worth pinning, and the half
`test_map_icf.py` machine-checks. Re-derive the raw half with `map_icf.py --all`
when you want it, and do not transcribe it into prose — `test_map_icf.py` fails
if you do.

**The finding that should change a plan:** of what survives, the largest
first-party group is 108 symbols, and it is not one piece of logic written twice
— 99 of them are empty per-module virtual overrides (`draw_overlay` 31,
`init` 22, `application_update` 22, `gameworld_update` 17, three `set`, plus one
each of `draw`, `clear_runtime_cache`, `draw_menu_extra` and
`prepare_menu_draw`), and the other nine are `operator delete` plus a tail of
one-off no-op stubs (`find_me`, three hook trampolines, `_guard_check_icall_nop`,
`init_imgui` and the two ImGui render-state resets). The hook an earlier
version of this paragraph named as the largest hand-written group
(`draw_menu_extra_before_values`, "one per module") does not hold on this tree:
6 modules override it, 7 symbols carry the name in the `.map` — six sharing one
address and one sitting alone — and the six fold.

Re-measured 2026-10-20 again, from the build that carries the Appearance card
with the ESP and Chams cards moved to the Visuals tab: 112 / 443 / 331, and
the largest group 103 with 87 empty per-module virtual overrides — the same
structural breakdown as the measurement above, because the ESP and Chams
category change adds no functions and no folds. The three new modules are nine
of those nine-extra overrides (three each of `draw_overlay`, `application_update`
and `gameworld_update` — their `init` and `draw_menu_extra` have bodies, so
they do not fold), and the rest of the move is another workstream's in-flight
work on the same branch. The point of quoting the breakdown is that the group
grew without anything being written twice: a new module brings three empty
overrides with it, and the linker folds all of them.

**And read the exact figures above as a reading of one `.map`, not a property of
the code.** Two builds of this tree taken ten minutes apart — no source change
between them beyond reordering one declaration — measured 107 and 113 groups.
`find_default_map()` returns whichever `.map` in the shared `out\` is newest, so
in a multi-agent tree this paragraph can go stale without anyone editing code
or prose. Only `test_map_icf.py` re-derives it, and only where a `.map` exists,
which is why the Linux run skips this check entirely. The structural finding is
stable across both builds: **almost nothing the linker folds here is code a
human wrote.**

So the duplication that costs *bytes* in this codebase is small and mostly
trivial. `dup_scan`'s clone list is overwhelmingly **maintainability** debt,
not a size problem — merging the biggest finding will not make the DLL smaller.

The classification is by mangled-name pattern and is approximate; it is a
filter to make the number readable and `--all` is one flag away. Three filter
bugs hid real findings during development, the worst being a bare `std@@`
match that reclassified `IntSliderEditableValue::set(std::string const&)` — a
genuine `dup_scan` clone pair — as library code and deleted it from the report
while still exiting 0. `test_map_icf.py` (24 cases) writes every rule as a
positive/negative pair and ends with an end-to-end check that that clone is
still visible in the real report, because two of the three bugs broke
*grouping* rather than the label and a unit test on `classify()` alone would
not have caught them.

---

### What CMake must not quietly lose

The conversion (`e605d6395`) shipped a Prod build with **no optimization at
all**, and it was not visible in the CMakeLists: `CMAKE_BUILD_TYPE=Prod` is not
one of CMake's four built-in build types, so `CMAKE_CXX_FLAGS_PROD` was empty
and no `/O2` was ever passed — while `LINK_FLAGS_PROD` *was* honoured (CMake
does accept `LINK_FLAGS_<CONFIG>` for arbitrary configuration names) and
`/LTCG /OPT:REF` duly linked 82 translation units compiled at `/Od`.
`tools/tests/test_cmake_prod_flags.py` asserts on the generated `build.ninja`,
not on the CMakeLists text, and is the regression test for this.

Three further things the vcxproj had and a naive port loses:

- **The PCH.** `include/common.h` is the old `pch.h` and is precompiled again
  under both systems. Under CMake it is restricted to
  `$<COMPILE_LANGUAGE:CXX>` (otherwise CMake builds a second PCH for the one C
  source, `Zydis.c`, and drags `common.h` into a C compiler: `STL1003`), and
  every vendored TU sets `SKIP_PRECOMPILE_HEADERS ON` to match the vcxproj's
  `NotUsing` — without that, `safetyhook.cpp` fails on windows.h's `min`/`max`
  macros colliding with its `std::min` (C2589/C2059).
- **`/bigobj` is per-source**, not target-wide: `map_editor.cpp` and the imgui
  TUs need it.
- **`include\` is on the include path** in the vcxproj, because every TU says
  `#include "common.h"` unqualified and MSVC matches `/Yu` against the name in
  the flag rather than the resolved path.

### One tool does both, with a window or without

**`tools/deploy.py`**. Requires Python 3.10+ and nothing outside the standard
library. It drives CMake for Debug and Prod, and MSBuild for Release and
"Prod no aimbot"; `--backend msbuild` forces MSBuild for any configuration.

```powershell
python tools\deploy.py --gui        # window: Build / Install / Uninstall
python tools\deploy.py build        # same thing from a shell
python tools\build_diag.py           # build and stage the TarkovAddons.dll trampoline
python tools\deploy.py install      # copy a build into the BsgLauncher folder
python tools\deploy.py uninstall    # remove it, keeping your settings
```

`--gui` opens the window; on Windows you can also just double-click
`tools\deploy.pyw`. Every flag works headless, which is the point — the same
commands work in a pipeline, and `python tools\deploy.py` with no arguments
prints the full option list.

`build` finds MSBuild by itself (PATH, then `vswhere`, then the default install
locations, each one checked by actually running it) and, if it cannot, says
which workload to install and links to Microsoft's download. It also warns when
the **v145** toolset is missing, which is the one failure that otherwise shows up
a couple of minutes later as a bare `MSB8020`.

Under the hood:

```powershell
python tools\deploy.py build --rebuild
```

which is equivalent to the raw invocation, and is what you want when changing
toolchain settings:

```powershell
$msb = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\MSBuild\Current\Bin\MSBuild.exe"
cd D:\TarkovAddonsReloaded\TarkovAddons
& $msb TarkovAddons.sln /p:Configuration=Prod /p:Platform=x64 /t:Rebuild /m /v:minimal /nologo
```

Clean `Prod|x64` rebuild via **MSBuild** is **~128-132 s** with the PCH on the
current tree; via **CMake** it is **~45 s** (Ninja, 98 steps). Both report
**0 errors and 0 code warnings**. The main target outputs
`out\prod\with_aimbot\TarkovAddonsMod.dll` with `TarkovAddonsMod.pdb` and
`TarkovAddonsMod.map`.

The diagnostic trampoline is a separate target. After the main build, run
`python tools\build_diag.py`; it builds `TarkovAddons/diag` in its own tree and
stages `TarkovAddons.dll` beside the real mod. Use `--flavor no_aimbot` after a
"Prod no aimbot" build. It also writes `TarkovAddons.dll.sha256`; `install`
refuses an unmarked or mismatched stage2, so a stale pre-rename main DLL cannot
pass as the trampoline. `deploy.py install` requires both DLLs and refuses a
launcher payload that contains only the main build's three DLLs.

> The 118 s / 456 MB figure that used to be quoted here was measured on an older
> tree and **does not reproduce**; `docs/AGENTS_TODO.md` item 10 says so explicitly
> where it re-measured it. Treat a wall-time number as a property of the tree it
> was measured on, never as a baseline to compare another tree against. Compare
> the arms of one experiment against each other.

All twelve x64 configurations (4 each for `TarkovAddons`,
`TarkovLauncherBypass`, `vk_swiftshader`) build clean:

```powershell
foreach($p in @("TarkovAddons\TarkovAddons.vcxproj",
                "TarkovLauncherBypass\TarkovLauncherBypass.vcxproj",
                "TarkovLauncherEntrypoint\vk_swiftshader\vk_swiftshader.vcxproj")){
  foreach($c in @("Debug","Release","Prod","Prod no aimbot")){
    & $msb "D:\TarkovAddonsReloaded\$p" /p:Configuration=$c /p:Platform=x64 /t:Rebuild /m /v:minimal /nologo
  }
}
```

`MSB8012` (TargetPath vs `Link.OutputFile`) is emitted once per config and is
**expected and benign** — the project deliberately redirects output to
`out\<config>\<flavor>\`. It is not one of the "0 warnings" above, which counts
compiler warnings.

### The precompiled header — a trap worth knowing before you touch it

`pch.cpp` carries `/Yc"pch.h"`; the other 70 first-party TUs carry
`/Yu"pch.h"`. Two things must both hold or **all 71 fail with C1010 at end of
file**:

1. Every consumer must contain the **literal** `#include "pch.h"`, as the first
   line. MSVC matches `/Yu` against the *name in the flag*, not the resolved
   path — so `#include "../pch.h"` resolves to the same file and still fails,
   because the compiler considers the PCH never included. This happened once
   already and cost a full day of bisecting.
2. `$(ProjectDir)` must be on `AdditionalIncludeDirectories` (all four
   configs), or a bare `"pch.h"` cannot resolve from `config/` or
   `module/impl/`.

Also:

- The PCH is **249 MB**, and that is not reducible in any way worth taking —
  see "What the 249 MB actually is" below before proposing a trim. It is
  rewritten on every clean build (4.4 s measured), and `CppClean` races it — a
  surviving `cl.exe` holding it produces `C1083 ... Invalid argument` on
  `pch.cpp` in the middle of a `Rebuild`. `Stop-Process cl,msbuild,mspdbsrv` and
  retry. `docs/AGENTS_TODO.md` item 10 records the measured answer on
  `nlohmann/json.hpp`: **keep the include**, it saves ~8 s (5.8%), and the
  prediction that dropping it would shrink the PCH to "a few MB" is false.
- **The PCH changes the generated code.** `.text` differs from a non-PCH build
  (the PCH build is ~10 KB larger). Two clean builds with identical settings
  *are* byte-identical, so this is the PCH and not build noise. Relevant when
  bisecting a behavioural regression.
- `/p:PrecompiledHeader=NotUsing` on the command line is **silently ignored**.
  To A/B the PCH you must edit the project file.

The PCH is worth keeping: ~118 s vs ~299 s on the tree it was measured on, and
456 MB vs 889 MB of intermediate `.obj`. It is a 2.5× win on a clean build. Both
arms of that pair are the meaningful number; the absolute has since moved to
~128-132 s for the with-PCH arm on a newer tree. Carrying the 249 MB costs
~4.7 s of that, so the margin is ~36:1.

### What the 249 MB actually is

Measured 2026-10-04 by rebuilding the PCH outside MSBuild, with the `Prod|x64`
`cl` command line taken verbatim from
`x64\Prod\TarkovAddons.tlog\CL.command.1.tlog` and only `/Yc`, `/Fp`, `/Fo`,
`/Fd` and the source file changed. **The first rung reproduces the shipping
artefact — 249.3 MB against the 249.4 MB in `x64\Prod`** — which is what makes
the rest of the ladder attributable to content rather than to different flags.

| PCH contents | MB | share |
| --- | --- | --- |
| `#pragma once` alone (floor, not removable) | 4.0 | 1.6% |
| `windows.h` | +19.3 | 7.7% |
| `psapi.h`, `shlobj.h` | +5.8 | 2.3% |
| the 38 standard headers | +163.3 | **65.5%** |
| `nlohmann/json.hpp` | +56.9 | 22.8% |
| **total = today's `pch.h`** | **249.3** | |

Two comments in the tree were wrong about this and are now corrected:
`pch.h` called `windows.h` "the single most expensive header in the build by a
wide margin" (7.7% of the PCH), and `docs/AGENTS_TODO.md` item 10 attributed the
255 MB to `nlohmann/json.hpp` (22.8%).

**It cannot be made smaller.** Thirty-eight leave-one-out builds — the full
`pch.h` minus one standard header each — move it by at most **4.7 MB**
(`<random>`; then `<deque>` 1.4, `<unordered_set>` 1.1, `<set>` 0.6, and the
other 34 at ≤0.1 MB, which is noise). The headers overlap almost completely:
each one's cost is its shared transitive closure of locale, allocator and
`<xstring>`, so there is no single fat header left to cut.
`WIN32_LEAN_AND_MEAN` + `NOMINMAX`, the only remaining lever, is worth
**6.8 MB** (249.3 → 242.5) and re-imports exactly the hidden-dependency risk
`pch.h` refuses to take.

**And the size is nearly free.** A trivial consumer TU against a 254 MB PCH, a
30 MB PCH and a 4 MB PCH takes 0.039 / 0.037 / 0.034 s (median of 7): **5 ms to
carry 250 MB**, ~0.35 s across the 70 consumers, and that is a floor because a
real TU instantiates more of it. Add the 4.4 s it takes to write the PCH and
carrying the whole thing costs **~4.7 s per clean build against ~171 s of
benefit**. That is the exchange rate the json result obeys: dropping json saves
57 MB ≈ 1.1 ms/TU ≈ **0.08 s** of mapping and costs **7.9 s** of re-parsing,
~99:1 against. **PCH size is nearly free; PCH content that too few TUs need is
what costs.** Optimise the second, never the first.

**Where the remaining 128 s is, if you want the next win.** Front-end cost only
(`/Zs`), PCH already loaded: `config/CheckboxValue.cpp` 0.19 s,
`module/impl/WorldModule.cpp` 2.30 s, `QuestModule.cpp` 3.27 s,
`ModuleManager.cpp` 4.91 s, `gui/menu/menu.cpp` 5.24 s. The light TU is the
ideal case — the PCH erases 94% of its front end (0.19 s vs 3.01 s without) —
but the ~35 TUs that pull the module graph still spend 2.3–5.2 s each in the
front end, which is on the order of 100 s of the 128 s build. That cost is the
project headers `pch.h` deliberately excludes, so **it will never appear in the
PCH's byte count.** Chasing it means `ModuleManager.h`'s fan-out, not the PCH,
and it is a separate experiment from anything on this page.

Harness is scratch, not in the repo, and may be gone:
`%LOCALAPPDATA%\Temp\opencode\pchprobe\` — `build_arm.ps1` builds one arm,
`consume_real.ps1` times real TUs against it.

---

## Deploy and run

The DLL is **manual-mapped into the game process**; the game is 64-bit only.

```
build  →  C:\Battlestate Games\BsgLauncher\TarkovAddonsMod.dll
stage2 →  C:\Battlestate Games\BsgLauncher\TarkovAddons.dll
launch →  C:\Battlestate Games\BsgLauncher\BsgLauncher.exe
log    →  C:\Battlestate Games\BsgLauncher\tarkovaddons_log.txt
```

### Deploying

`install` copies the whole build tree into the BsgLauncher folder — four DLLs
(`TarkovAddons.dll` trampoline, `TarkovAddonsMod.dll`, `TarkovLauncherBypass.dll`,
and `vk_swiftshader.dll`), the real mod's `.pdb`/`.map` symbols, and everything
under `ta\` that the build ships. The folder is found by searching drives **C:
through F:** for `Battlestate Games\BsgLauncher`. If it finds more than one it
refuses to pick and asks for `--path`, because deploying into a folder you do not
read produces a mod that looks like it does nothing at all.

It only ever writes the files listed above. `ta\configs\`, `ta\maps\`,
`ta\tarkov_prices.json` and the two log files belong to you, so re-running
`install` to update is safe.

**It also archives symbols per build**, into `symbols\<PE-TimeDateStamp>\` beside the
DLL, newest 8 builds retained (~44 MB each, so the retention is not optional). This
exists because a crash names its build but `out\` only ever holds one: install overwrote
the single map slot with a later build, and a crash from the build before it became
permanently unnameable. The directory is **survived by `uninstall`** on purpose — it is
the only thing that can name a crash from a build you have since replaced. `--purge`
removes it. If archiving fails you get a warning and the install still succeeds, because
the mod being updated matters more than its post-mortem.

Since 2026-10-01 `install` also runs a read-only **preflight** over any pre-3.2
data it finds and reports it; the import itself happens only with `--yes`, or
after the interactive question. `install --dry-run` shows the preflight and
touches nothing.

**The per-build IL2CPP manifest lives at `ta\compatibility\profiles\`, and so does
the runtime look for it.** That agreement was broken until 2026-10-01 — the build
wrote under `ta\` and `load_for_module` read `<dll dir>/compatibility/profiles`
without it, so every launch silently took the legacy fallback
(`No compatibility profile found; using legacy IL2CPP resolver`) and the profile
was never once loaded. Fixed by using the same `data_directory_wide()` accessor
the launcher process already used; `tools/tests/test_profile_path.py` now asserts
the three paths still agree.

**Verified 2026-10-02: the profile loads.** `IL2CPP compatibility profile
loaded: eft-1.1.5.1.47510` appears in the log for the first time in the project's
history, and `eft-1.2.0.0.47888` loaded the same way on 2026-10-07.

**The fail-closed path that made reachable is armed and diagnosed.** A
deployment that ships a profile which does not match the running game stops the
mod rather than using stale data, and every profile's required IL2CPP symbols
are enforced (14 on Unity 2022, 17 on Unity 6). Both were unreachable while the lookup was broken. They worked — too
well, in one case: **3 launches in 4 stopped with `Mod startup stopped: IL2CPP
API is incomplete`**, because the 6 `export`-resolver symbols are resolved by
`GetProcAddress`, which refused the module (`ERROR_MOD_NOT_FOUND`) even though
the image stayed mapped and readable. **Resolved 2026-10-02, not with a retry:**
the export resolver now hand-parses the export table when `GetProcAddress`
fails, and logs how many symbols needed the direct read
(`docs/AGENTS_TODO.md` §5.9 has the full diagnosis).

So: **if a launch refuses to start, read the log before concluding anything.**
A profile that genuinely does not match and a resolver failure say different
things, and the log says which in one line.

```powershell
python tools\deploy.py install                        # deploy with_aimbot
python tools\deploy.py install --flavor no_aimbot
python tools\deploy.py install --dry-run              # list every file, change nothing
python tools\deploy.py install --path 'G:\Games\BsgLauncher'
```

`uninstall` reverses it from the list of names, not from `out\`, so it still
works on a machine that never had this checkout. Your settings, caches and logs
survive by default:

```powershell
python tools\deploy.py uninstall
python tools\deploy.py uninstall --purge              # also deletes settings and logs
```

`install` and `uninstall` **ask before they write**, and print exactly what they
are about to touch. `--yes` skips the question; `--dry-run` does not need it,
because it cannot do harm. With no terminal to ask on and neither flag, both stop
and say which flag to pass rather than assuming yes. `--force` is unrelated: it
overwrites read-only files and attempts a copy over a file the game currently has
loaded, which otherwise fails.

A loaded DLL cannot be replaced, so close Escape from Tarkov and the Battlestate
client first. `install` says so when it detects them running, and checks every
destination before copying any of them, so a locked file cannot leave the folder
half-updated.

**Launch through `BsgLauncher.exe`.** Starting `EscapeFromTarkov.exe` directly
does not load the DLL — no log, no mod, and the process looks like a clean
launch. The launcher may sit at its UI waiting for input, in which case the game
never starts; that is a UI state, not a failure.

The log is **flushed per line to the file copy** specifically so a process crash
still leaves the last statement on disk. The console copy is batched and dies
with the process. Field reports should always quote the file.

**More than one process writes that file, by design** — the launcher and the
bypass append to the same path. That is why the line prefix carries **`pid=`** as
well as `tid=` (added 2026-10-02):

```
[2026-10-02 19:37:38.015 pid=8124 tid=7860 ERROR] ...
```

Thread ids are small and recycled across processes, so `tid` alone cannot
distinguish two writers. It has already cost an inference: a log showed five
seconds of activity *after* a `FATAL` crash report, which cannot happen in a
process that died — either the report was not fatal or two processes were
appending, and only `pid` can tell those apart. When reading a log with
interleaved writers, **group by `pid` first, then order by time.** Nothing in the
tree parses the prefix, so the format change is safe.

The crash probe's own `crash probe:` lines are written without a timestamp
prefix, which is deliberate — it has its own file handle and must not depend on
the logger, since the logger is what recorded one of the faults it reports.

### Log levels

`DEBUG` `INFO` `WARN` `ERROR` `CRASH`. `CRASH` is reserved for
`util/crash_probe.h` and is the only level with a background colour (white on
red) in the console. Grep a crash with:

```powershell
Select-String -Path $log -Pattern '\] CRASH\]'
```

`DEBUG` is **off by default** — `DebugLogModule::init()` calls
`set_debug_enabled(false)` during startup. Anything you need to survive a crash
must not be behind that toggle; that is why the chams failure paths are `ERROR`
and only the per-step traces are `DEBUG`.

### Commit before you build

Agreed 2026-10-05. The order is: **edit, verify what can be verified without a compiler,
commit, then build.** If the build fails, the fix is a **new commit** — never an amend, because
the branch is shared and the broken state was briefly public.

**Why commit first.** Two reasons, and the second is the one that actually costs.

1. It removes the "restore from backup and re-apply" recovery path. That path is the most
   destructive thing in this workflow: on 2026-10-04 it destroyed both ledgers on disk
   (`git checkout HEAD --` before capturing content) and it cost four attempts on a single
   probe patch. A commit is the backup that does not need re-applying.
2. Building is slow and the tree is shared. A change that sits uncommitted across a build is a
   change that another session's `git add -A` or `git checkout` can absorb or lose. On the same
   day this happened twice: `3c2b57d8` swept 28 lines of another session's work because I staged
   a whole file, and `git stash`-free editing left the working tree as the only copy of work
   that had not been built yet.

**The cost, stated plainly so nobody improves on it by accident.** A commit made before the
build is **not build-verified**, and its message must not claim otherwise. If the build then
fails, the history contains a commit that does not compile — which is only acceptable because
the very next commit fixes it and says so. The failure mode to avoid is not the broken commit;
it is a commit message that *implies* a verification that had not happened.

For the same reason, a "verified" claim in a commit message means one thing only: **Prod|x64
full build + link, exit 0, 0 errors, 0 warnings**, plus `tools/tests` if the change could affect
them. Per-TU `ClCompile` is not a substitute — it cannot see `LNK2005`, and it is not what the
delivered artifact is.


### Per-frame logging costs real time

There are two `logger::debug` overloads, and only one of them guards its
arguments. `debug(std::string)` takes a message that the **caller already built**;
the variadic `debug(std::format_string<Args...>, Args&&...)` checks
`debug_enabled()` *before* `std::format` runs, so its arguments cost nothing when
the Debug Log toggle is off.

The trap is that `logger::debug(std::format("x={}", n))` looks like the second
form and binds to the first: the formatting happens at the call site, before
either overload is entered. `logger::debug("x=" + std::to_string(n))` is the same
thing spelled differently. Both allocate and concatenate on every frame
regardless. `skeleton_visibility.h` records the bill for the shape — 140,875
eager `std::format` calls, 64.87 s — and the per-frame breadcrumbs in
`common_hooks.h` and `Progress:` in `asset_bundles.h` were removed outright for
the same reason.

Write the arguments, not the message:

```cpp
logger::debug("x={} y={}", n, m);            // guarded
logger::debug(std::format("x={}", n));       // NOT guarded
```

`python tools/audit_debug_format.py` finds the second shape anywhere in the tree
(exit 0 clean / 1 findings / **2 checked nothing**), and also counts `{}` against
each site's arguments, which is otherwise a compile error someone hits on a
machine that has MSVC. It masks comments before matching: a `'` in a `//` comment
otherwise opens an unterminated char literal to a paren matcher and the whole
call disappears from the report.

---

## Diagnosing a crash

**WER is enabled again** (it was disabled machine-wide until 2026-10-03), so a crash
produces a WER event and *may* produce a minidump. Two cautions, both measured:

- **Do not rely on the dump.** With `LocalDumps` configured for the game, five
  crashes on 2026-10-03 produced two dumps and WER logged all five, with no pattern.
  Run `tools\enable_localdumps.ps1` as Administrator (it writes HKLM and nothing
  else) and treat a dump as a bonus, not a plan.
- **WER does not carry `ExceptionRecord.ExceptionInformation[1]`** — the address
  that was actually unreadable or unwritable. It gives you the faulting module, the
  fault offset and the thread, which is enough to *locate* a fault and not enough to
  *diagnose* one. That single field is the whole difference, and it is what
  `util/crash_probe.h` prints first.

**The probe is therefore still the standing instrument**, and it is more load-bearing
now than when this paragraph was first written. It only reads, and every real fault
still returns `EXCEPTION_CONTINUE_SEARCH`, so it cannot change behaviour. The one
disposition it does not search is the debugger's own print family (`0x40010006` /
`0x4001000A`, consumed while a debugger is attached, added 2026-10-10). Where a
machine delivers those raises as exceptions, leaving them unhandled means WinDbg
answers second-chance on every call; where the kernel converts them to debug-string
events before in-process delivery — measured on this machine, 2026-10-10 — the
consumption is never reached. The other half of the same change is what makes an
ODS flood affordable with no debugger attached: a routine print event is captured
**head-only** (histogram, ring record, and the string's `{length, pointer}` — no
stack walk), and the report says "not scanned" rather than printing an empty frame
list. Measured per print before: 788 µs shallow, 1985 µs over deep junk; head-only:
0.01 µs, with the throw controls unmoved. `tools/harness/test_debugger_gate.cpp`
asserts the disposition matrix and prints which model the machine runs;
`tools/harness/test_print_capture_policy.cpp` asserts the capture policy
(routine prints deferred, FATAL prints still walked). Keep both.

**And copy `tarkovaddons_log.txt` aside before relaunching.** It is routinely
truncated by hand before a test run, which is good practice and is why a report is
readable when you get one — but it means the previous session's log is gone. It is
also the only artefact that reliably survives a crash; see
`docs/AGENTS_TODO.md` §5.17.

Four things it taught us, all worth not re-learning:

- **It must not latch on the first exception of any kind.** `0xE06D7363` is
  `msc::exception` — a C++ *throw*, raised by `_CxxThrowException` and caught by
  an ordinary handler. Unity and IL2CPP throw constantly. The first version
  spent its one-shot report on one of those and stayed silent through the fault
  that actually killed the process. It now reports only non-continuable codes
  and counts the rest.
- **Empty is not an answer.** "our frames:" followed by nothing reads as a
  truncated line. It now says so explicitly.
- **A diagnostic that runs inside the crash can become the crash.** For a month it
  killed the process itself: it ran a 152-byte stack frame and an IAT call *before*
  its report, and a thread with under 160 bytes left faulted at the call. A fault
  inside a vectored handler is not catchable — no other handler, no `__except`, no
  `std::terminate` — so every fatal fault on a starved thread was destroyed by the
  probe, silently. Capture is now ordered so the cheap part runs first and the
  expensive part is behind a guard.
- **`AddVectoredExceptionHandler` is a list; the other two are single slots.**
  `SetUnhandledExceptionFilter` and `std::set_terminate` are one pointer each,
  last writer wins, and the game takes both while it starts up. So an unhandled C++
  exception is structurally invisible to the probe. It now *detects and logs* that
  displacement rather than reclaiming the slot, because reclaiming it would
  suppress Battlestate's own crash dialog and minidump. If a log line says
  `WARNING (vectored handler): the terminate handler is 0x..., not ours`, that is
  the explanation for a silent `0xE06D7363`, and it is not a probe bug.

`tools\probe_test` is a standalone harness for all of the above — it compiles the
header against a real Windows process and asserts the report/no-report split, the
stack-starved case, the displacement detection and repair, and that a displaced
foreign handler still **runs** behind the probe's report rather than being removed
by it. 46 assertions, no game required:

```
tools\probe_test\run.sh          # or build it by hand; see its README
```

If you only ever read one line of this file, make it the next one.

### When there is a minidump, use it before anything else

`tools\probe_test\run.sh` verifies the probe. It does not tell you what crashed.
When `%LOCALAPPDATA%\CrashDumps\*.dmp` has a dump for the crash, start there —
it carries more than the log does, and on 2026-10-04 the difference was the whole
case:

| | probe report | the dump |
|---|---|---|
| stack covered | 4 KB from RSP | 20+ KB, the full captured region |
| our frames found | 0 | 3, including the function that was throwing |
| exception `ExceptionInformation[0]` | yes | yes |
| **live globals** | no | **yes** |

That last row is what closed a two-week-old `0xE06D7363`. The chain, in order:

```powershell
$d = "$env:LOCALAPPDATA\CrashDumps\EscapeFromTarkov.exe.<pid>.dmp"

python tools\minidump_read.py $d exception        # code, flags, ExceptionInformation, registers
python tools\minidump_read.py $d frames --ours     # stack words inside OUR image, with slot offsets
python tools\pe_disasm.py "C:\...\TarkovAddonsMod.dll" 0x1A75EF 0x18 0x10
python tools\xref_global.py "C:\...\TarkovAddonsMod.dll" 0x5B89A8 --reads
python tools\minidump_read.py $d global 0x5B89A8   # what the cached pointer actually holds
```

`pe_disasm` tells you a frame is a **return address** and what kind of call
produced it; `xref_global` finds the 74 other places that read the same global
and the one that fills it; `global` reads the value out of the dump, which is
usually a pointer into `GameAssembly.dll` — i.e. an il2cpp-compiled **managed
method**. Name it by looking the RVA up in a `dump.cs` **whose GameAssembly.dll
is byte-identical to the installed one**:

```powershell
Get-FileHash "D:\Games\Tarkov\GameAssembly.dll"
Select-String -Path TarkovAddons\GameDump\<build>\dump.cs -Pattern 'RVA: 0x1FC8080' -Context 0,1
```

```
// RVA: 0x1FC8080 Offset: 0x1FC7280 VA: 0x181FC8080
    public GameObject get_gameObject() { }
```

Two rules this workflow exists to enforce:

- **A frame is a return address only if the byte before it ends a `call`.** Two
  reported frames in one crash were epilogue and inlined-`memcpy` instructions
  that had already executed, and both symbolised to clean function names. See
  `tools\probe_test\README.md`.
- **Check the hashes before trusting a `dump.cs`.** A stale one produces a
  confident, wrong method name rather than an error.

### RVA → symbol

There is **no PDB needed here**. The linker writes a `.map` next to the DLL
(`out\<config>\...\TarkovAddonsMod.map`), and that is the symbol source. Image base
is **`0x180000000`**, so `RVA = VA - 0x180000000`. The `.map` internal timestamp
(`Timestamp is <hex> (<date>)`) must match the link that produced the DLL you
are looking at, or the RVAs are meaningless — RVA layout shifts between builds.

**Use `tools/symbolize.py` rather than doing it by hand**, including for a crash log:

```powershell
# the frames straight out of a crash probe report
python tools\symbolize.py --file "C:\Battlestate Games\BsgLauncher\tarkovaddons_log.txt"

# a specific build, using the archive install maintains
python tools\symbolize.py --build-stamp 0x6AC00784 0x1AD7AA
```

**Always symbolize against the build that crashed.** `install` archives each build's
`.map` and `.pdb` under `symbols\<PE-TimeDateStamp>\` beside the DLL, newest 8 builds
retained, and the stamp is the same `build stamp=` field the crash probe prints. Pass
`--build-stamp` and the tool picks the matching map; ask for one that is not archived and
it says so and lists what it has, rather than quietly symbolizing against `out\`.

This is not hypothetical. A crash at 22:0x ran build `0x6AC00784`, a later install had
already replaced the single map slot with `0x6AC0093E`, and **10 of its 11 frames landed
mid-instruction** — they decoded to `menu::draw +0x1D5B` and friends, a plausible and
entirely invented call chain. A function entry starts with a push/sub/endbr64/REX prefix,
so a stale RVA under a shifted layout gives garbage that still looks like a symbol. If a
resolved address does not decode to a plausible instruction, the map is the wrong one.

`.text` in a DLL can be hashed straight out of the file: parse the section
table and SHA-256 the `SizeOfRawData` bytes at `PointerToRawData`.

**If the fault is inside GameAssembly and the faulting instruction dereferences a
register near a function's entry, the callee may be a name-resolved method invoked
through the wrong signature** — `this` in `RCX` instead of `RDX`, or a struct return
where a pointer return was assumed. Diagnosing that class of crash (the 2026-11-07
null-`this` AV is the worked example) is `docs/IL2CPP_NAME_RESOLUTION.md`.

### Tracy profiles

Debug builds archive Tracy samples. A profile is a ZSTD/ZIP container whose
useful data is SQLite; unwrapping it to the per-sample CSVs Tracy also ships
can produce 9 GB+ output from a 400 MB archive. `tools/tracy_parser.py` queries
the database directly:

```powershell
python TarkovAddons\tools\tracy_parser.py profile.tracy --query cpu --limit 30
python TarkovAddons\tools\tracy_parser.py profile.tracy --query frames --out reports/
python TarkovAddons\tools\tracy_parser.py profile.tracy --query info
```

It detects ZSTD and plain ZIP archives, locates `tracy.sqlite3`, and exports
top CPU stacks, largest frames, and event counts without materializing the
full sample column grid.

---

## Reference material for the game

`D:\Games\Tarkov` is **partly encrypted**, and the split matters:

| artefact | readable? | use it for |
| --- | --- | --- |
| `UnityPlayer.dll` | **yes** | the engine version, from `VS_VERSION_INFO` |
| `GameAssembly.dll` | **yes** | PE facts, section hashes |
| `global-metadata.dat` | **no** — obfuscated across the whole file | nothing; use `GameDump/` |

- `boot.config` **has no `unity-version` key.** The version resource is the
  working source, not a fallback.
- `global-metadata.dat`'s first 8 bytes are `38 F4 41 03 7C 14 3B 94`, not
  `AF 1B B1 FA` + version. The encryption is total — zero shared bytes with the
  decrypted copy in `GameDump/`, so no version can be recovered from the
  shipped file.

`TarkovAddons\GameDump\` is where to look instead:

- `<build>\global-metadata.dat` — **decrypted**, sits *beside* `DiffableCs/`, not
  inside it. Metadata **version 31**.
- `<build>\DiffableCs\`, `<build>\dump.cs` — type references. Note `DiffableCs`
  emits **no** nested types, while `ISIL-references\IsilDump` emits one file per
  `_NestedType_`; comparing the two as raw name sets measures a naming
  convention, not build age.
- `2022.3.43\` — the **extracted Unity libil2cpp source** for the exact engine
  line, from `unity.bepinex.dev/libil2cpp-source/`. This is the reference that
  settled the vendored-headers question; see `TarkovAddons/il2cpp/PROVENANCE.md`.

### Reading `ISIL-references/IsilDump` without being misled

These dumps are the only evidence available for what the game actually does, and
every method carries **two** sections: a raw `Disassembly:` listing and a
reconstructed `ISIL:` listing. The raw one is authoritative and the ISIL one is a
convenience. Four things about them cost me a wrong conclusion each; all four are
now measured, not folklore.

**1. The ISIL is ~77% `Nop` padding — do not measure listing completeness
against it.** I compared raw instruction lines to ISIL indices, concluded the raw
sections were truncated, and wrote up a "9,773 files truncated" figure. Wrong.
Measured over all **28,830** methods carrying both sections and ≥200 ISIL
instructions: median Nop share of the ISIL **76.5%**, median raw ÷ non-Nop-ISIL
**2.06**, and **28,307 (98.19%)** carry a raw section ≥95% complete. Raw is
~2× non-Nop ISIL because the reconstruction collapses multi-instruction
sequences. The sections are effectively complete.

**2. ISIL drops stack-passed arguments, then annotates the survivors by guess.**
The 4th argument of `LocalTransitController..ctor` is annotated
`v1415 @ stack_-148 (System.Int32)` — for a `LocalRaidSettings` parameter. The
type is not a hint, it is a mis-annotation. ISIL also records stack-slot stores
barely at all — `LocalGameCreate d__229` has exactly **5** (four `xmm` spills and
one saving `rcx`) across a 1,872-instruction method — so you cannot find the
argument by looking for one. **Go to the raw section.**

**3. You cannot map ISIL to raw by call address.** Address tokens are shared
generic-instantiation thunks, not per-call-site: `180112600` appears at ISIL 619,
913 and 1202 and all three resolve to the *same* raw line. Nor is the order the
same — in an async state machine the `switch (<>1__state)` jump table lands at
**82%** of the raw listing but **1.8%** of the ISIL (`LocalGameCreate d__229`: the
`shl r8,4` stride is raw line 784 of 951, against ISIL 33 of 1872). Anchor on
recognisable instructions (`mov` from a field offset, a call to a VA you can look
up in `dump.cs`) and read outward, rather than trying to align the two listings.

**4. `dump.cs` prints `0x0` for fields of open generics — that is not the
offset.** `BaseLocalGame<TPlayerOwner>` is an open generic (`dump.cs:328881`) and
Il2CppDumper emits no field offsets for the definition, so `_raidSettings` reads
`// 0x0` at `dump.cs:328904`. The instantiated layout, which is what the game
actually walks, puts it at `0xE8`. Reading `0x0` as the offset suggests the field
could not hold a reference at all.

**Decoding a stack argument, once you are in the raw listing.** Count the
prologue's `push`es and the `sub rsp` to get `rsp = entry_rsp - delta` — in
`LocalGameCreate d__229` that is 7 pushes + `sub rsp,1C0h` = `0x1F8`. Then for
`N`-th declared parameter, `N ≥ 5`:

```
slot = [rsp + 0x20 + (N - 5) * 8]
```

and register params 1–4 are `rcx`/`rdx`/`r8`/`r9`. Expect **one extra trailing
machine parameter** beyond the declared ones — the hidden `Il2CppMethodInfo*`.
`LocalGame.Create` has 18 declared and 19 machine slots, so `raidSettings` (18th)
is `[rsp+88h]`, not `[rsp+80h]`. Getting this off by one silently attributes the
wrong object.

The payoff is that this promotes inferences to proofs. It is how §19.6c of
`docs/CLEANUP_AUDIT.md` establishes that `TarkovApplication._localRaidSettings` and
`LocalTransitController._localRaidSettings` are the *same object*, and how the
branch direction §19.7 still infers could be confirmed instead.

The game reports **2022.3.43f2** (not the publicly reported f1), and its build
is `1.2.0.0.47888` (measured 2026-10-07; the previous build was
`1.1.5.1.47510`); the `GameDump` directory `120047888` decodes to that same
version with no separators (`1|2|0|0|47888`, same scheme as the old
`1|1|5|1|47510` → `115147510`).

`compatibility\profiles\1.2.0.0.47888\manifest.json` is **correct and observed
loading live** — all three of its module fields match the installed game, and
the 2026-10-07 launch logged `IL2CPP compatibility profile loaded:
eft-1.2.0.0.47888`. Two conventions it does not spell out, both recovered by
measurement: `size` is `SizeOfImage`, **not** the on-disk file size (they differ
by 2.79 MB / 0.94 MB on this build), and `text_sha256` is the raw `.text`
on-disk bytes, not `VirtualSize`. A validator comparing `st_size` will reject a
good install.

### Unity 6000.5.7f1 / game build 1.3.5.0.48914 (staged)

The paragraphs above describe the 2022.3.43f2 / 1.2.0.0.47888 reference. The
new `GameDump/135048914` binaries report **Unity 6000.5.7f1**
(`0c6bc16b2908`, file version `6000.5.7.814017`). The supplied Unity source
archive uses the IL2CPP v107 ABI; EFT's decrypted metadata version is not yet
independently established because it retains v31 magic and a shifted header.
`compatibility/profiles/1.3.5.0.48914/manifest.json` is deliberately `staged`:
its PE identities and 17 export mappings are measured, but runtime resolution,
native Unity offsets and in-game behavior are not yet verified.

- `GameAssembly.dll` still has encrypted executable bytes, but its raw on-disk
  export directory is readable and is a valid existence/RVA oracle. It cannot
  identify semantic APIs because the export names are obfuscated. The unstripped
  `GameAssembly.pdb` public symbols name all 17 required aliases and give their
  RVAs. `llvm-pdbutil dump --publics` prints the section as hex but the
  section-relative offset as **decimal**; RVA is section base plus that decimal
  offset. UnityPlayer's ordered IL2CPP resolver independently supplies the
  matching aliases: `IL2CPP_API_NAME_N` labels the alias **following** the
  diagnostic. `tools/verify/unityplayer_il2cpp_resolver.py` checks all three
  oracles and their exact hashes. The PE/PDB CodeView GUIDs differ, so the pinned
  PDB hash plus 17 public-name/RVA matches is the identity gate.
- The decrypted metadata is at
  `GameDump/135048914/EscapeFromTarkov_Data/il2cpp_data/Metadata/global-metadata.dat`.
  Its header has sanity `0xFAB11BAF`, stale version `31`, and an extra `1` at
  `0x08` preceding the 32 section triples at `0x0C`. Moving the 384-byte table to
  `0x08` normalizes the layout for a v107 reader without changing absolute
  section offsets; that ABI compatibility does not prove the metadata's version.
- Unity 6 keeps `Il2CppClass` at 312 bytes but moves `fields` to `0x80`,
  `methods` to `0x88`, `implementedInterfaces` to `0x90`, `static_fields` to
  `0xA0`, `typeHierarchy` to `0xB0` and `nestedTypes` to `0xC8`. First-party
  reads go through the generation-aware accessors in `il2cpp/exports.h`.
  Fields, methods, interfaces, static fields and nested types are independently
  lazy in Unity 6; their accessors prime the corresponding table through the
  public iterator APIs before returning the array. Dictionary identity walks
  `parent` links instead of reading the lazily built `typeHierarchy` array.
- Two public API arities changed: Unity 6 uses three arguments for
  `il2cpp_class_get_method_from_name` and two for
  `il2cpp_field_get_value_object`. Legacy profiles retain their old body casts.
- `UnityEngine.Collider` belongs to `UnityEngine.PhysicsModule.dll` on both
  generations, not `UnityEngine.CoreModule.dll`; the teleport-area and
  drop-collision lookups now resolve it from PhysicsModule.
- `il2utils::get_method` returns a callable `resolved_method` that retains the
  resolved `MethodInfo*`. Declared signatures gain the hidden trailing argument;
  already-expanded signatures are forwarded unchanged. Converting the adapter to
  a raw function pointer deliberately loses that protection, so hook/API-alias
  boundaries must supply `MethodInfo*` themselves. The Windows ABI harness covers
  register/stack boundaries, primitive and struct returns, void calls, and misses.
- `Collider.get_bounds` returns a 24-byte struct through the MSVC hidden result
  buffer. The decrypted `GameAssembly_decrypted.dll` body writes 24 zero bytes
  through RCX and reads `this` from RDX; the Icebreaker rally-zone call therefore
  passes an explicit `collider_bounds*` first argument. The decrypted image is a
  local, gitignored code oracle, not a replacement for the hash-bound on-disk PE.

The Unity 6 managed migration adds no BattlEye, HWID or anti-cheat patch
targets. Launcher/bypass work in the shared tree is a separate, unverified
workstream. A green build verifies the DLL, not the migration; native camera,
physics, rendering/swapchain and AssetBundle assumptions still need their own
oracles and a normal authorized launch.

---

## Vendored third-party code

`il2cpp/libil2cpp/` is Unity's generated IL2CPP output, converted C→C++. The
upstream is `js6pak/libil2cpp-archive` (or the equivalent per-version zip from
`unity.bepinex.dev/libil2cpp-source/`). Verified by comparing **ordered member
sequences per struct** against 2022.3.43: 112 of 113 structs match exactly.

**Record the archive URL, the commit SHA or zip filename, and the date in the
commit that vendors the code.** `bb8615f1` did not, and it has cost real
re-derivation; see `PROVENANCE.md`.

### One deliberate divergence — do not "fix" it

`Il2CppArray` carries an extra trailing `void* data;` that upstream does not
have. It exists so ~70 call sites can spell element 0 as `&arr->data`. It is
safe because every use takes its *address* and none dereferences it, and because
the resulting `sizeof` of 48 vs upstream's 40 is used only as the length
argument to `is_readable_address()` / `readable_range()` — strictly more
conservative, never an element offset. **Deleting it breaks every one of those
call sites.** It is commented in place; leave the comment and the member.

### MSVC gotchas this codebase relies on

- `std::min` / `std::max` are function-like **macros** from `windows.h`. Bare
  `std::min(a, b)` is a syntax error. Use `(std::min)(a, b)` or `std::min<T>(a, b)`.
- `__try` is illegal in any function with objects needing destruction. Isolate
  the raw dereference in a small helper, as `crash_probe.h`'s `safe_read` does.
- `hook_method`'s last parameter must be `T2*` (the *address* of the caller's
  orig pointer). Passing a bare function pointer deduces `T2` to the function
  type and the trampoline store becomes a write through null.
- **`std::partition` and `std::stable_partition` invoke the predicate with ONE
  argument on this toolchain** (MSVC 14.51.36231), where the standard specifies
  `pred(*it, *it)`. A binary lambda fails to compile with
  `C2064: ... argument list "(T)"` reported from *inside* `<algorithm>` --
  `algorithm(6961)`, `(6974)`, `(6986)` in `partition`, and `(7219)`, `(7232)`
  in `_Stable_partition_unchecked` -- so the diagnostic names an STL line and
  never your own. Confirmed on a standalone 25-line program with no project
  code, and read back out of the header to be sure it was not our call site:
  both overloads call `_Pred(*_First)` with one argument, and `xutility`'s
  `_Pass_fn` is a *factory* that returns `_Func` unchanged rather than wrapping a
  binary predicate into a unary one.

  **Use `std::stable_sort` with the binary predicate instead.** It is unaffected,
  and for a small ordered key it is *equivalent*: sorting by a key with a stable
  sort leaves equal keys in their original relative order, which is what
  partitioning by that key does. Measured: ranks `{2,0,1,0,2,1}` tagged `0,1` in
  pairs sort to ranks `001122` with tags `010101` — every bucket keeps the input
  order. `order_by_outstanding()` has always used `std::stable_sort`, which is
  why this never surfaced before.

---

## Testing

There is **no test target in the build.** This project produces a DLL that runs
inside someone else's process, so everything is verified by standalone harnesses
compiled against the real headers, plus in-game launches.

Two runners, both in the repository, both exit 0 on pass and 1 on fail:

```powershell
tools\harness\run_windows.bat   # all 53 cases; needs MSVC + rc.exe
sh tools/harness/run.sh         # the 28 portable ones; needs a C++23 compiler
python -m pytest tools/tests    # 1386 passed, 10 skipped, 74 subtests, 0 failed  (measured 2026-11-12 on WINDOWS; see AGENTS.md for why the platform is part of the claim)
python -m pytest tools/tests -n 16 --dist worksteal -p no:cacheprovider
                                # the same suite parallel (pytest-xdist): 9:20 -> 1:53 on 16
                                # workers. Safe: compile drivers use per-test temp dirs,
                                # analysis-tree tests are read-only.
```

**Which runner a change owes is not a matter of taste: pytest compiles the
headers its cases name, and it names none under `TarkovAddons/util/`.** So a
change to a header there, or to a case under `tools/harness/`, is unverified
until `run_windows.bat` has run. That gap has a body: `d5f645534` (2026-11-02)
made the crash probe's stack walk fatal-only, verified with scoped pytest
alone, and left `test_print_capture_policy.cpp` asserting the old policy —
red, unnoticed, for eight days, because nothing in the pytest path compiles
`util/crash_probe.h`. The mirror rule holds too: **a case that asserts a policy
goes stale the moment the policy moves**, so when you change a gate, grep the
harness for the case that pins it rather than trusting the commit that changed
it.

Neither runner needs the project build, the game, or a deployed DLL. Current
state, measured 2026-10-12 after the menu quick-jump work landed, with the
`test_loot_categories`, `test_wishlist_groups`, `test_column_layout` and
`test_item_search_index` rows and the `test_build_gate` row re-measured
2026-10-31 (the first four had gone stale against the code they compile, and the
last is the version-gate case added that day):

| case | covers | reports |
|---|---|---|
| `test_config.cpp` | `config/ConfigValue.h` | 53 passed, 0 failed |
| `test_card_fold.cpp` | `gui/menu/card_fold_state.h` | 25/25 passed |
| `test_module_paths.cpp` | `shared/module_paths.h` | 27 passed, 0 failed |
| `test_probe_memo.cpp` | the region-memo arithmetic | all assertions passed (0 failures) |
| `test_native_memo.cpp` | the 16-slot native-object memo | all assertions passed (0 failures) |
| `test_range_slot_index.cpp` | the optics page-hash slot index | all tests passed |
| `test_export_lookup.cpp` | `scan::find_export_by_hand`, a hand-rolled PE export reader | 43/43 passed |
| `test_meta_key.cpp` | `il2cpp/meta_key.h`, the allocation-free memo key | OK (0 failures), 14 checks |
| `test_debugger_gate.cpp` | `util/crash_probe.h`'s debugger gate, end-to-end with its own debuggees | 47 passed, 0 failed |
| `test_print_capture_policy.cpp` | `util/crash_probe.h`'s capture policy: routine prints **and routine throws** are captured head-only, and the stack walk is gated on `fatal` alone | 26 passed, 0 failed |
| `test_deep_walk_bounds.cpp` | `util/crash_probe.h`'s deep stack walk: the frame list stays inside its array, and a failed image parse does not empty the walk's cache | OK (0 failures), 13 checks |
| `test_il2cpp_call_abi.cpp` | `il2utils::resolved_method` and `Il2CppObjectInstance`'s checked-wrapper ABI | 8 passed, 0 failed |
| `test_gc_write_barrier.cpp` | `il2utils::try_write_field` and `Il2CppObjectInstance::set_field` route reference stores through `il2cpp_gc_wbarrier_set_field` and fail closed when it is unresolved | 7 passed, 0 failed |
| `test_action_ring_match.cpp` | `action_ring::format_match` labels exact hits `match=exact` and 4 KB neighbours `match=proximity` with the signed delta | 4 passed, 0 failed |
| `test_cutscene_theater_policy.cpp` | `cutscene_theater::should_auto_play_intro_entry` skips scene-trigger-bound timelines (e.g. `Icebreaker_1`) in the automatic raid-start intro | 4 passed, 0 failed |
| `test_klass_watch_policy.cpp` | `klass_clobber::should_watch_klass_parent` arms only live initialized classes (parent +0x58 and typeHierarchy +0xB0) and retires recycled/parentless slots silently | 10 passed, 0 failed |
| `test_debug_gate.cpp` | `debug_gate_detail::truthy` / `diagnostic_enabled` keep diagnostics OFF on a fresh install while honouring explicit legacy cfg values | 11 passed, 0 failed |
| `test_quest_objectives_text.cpp` | `module/quest_objective_text.h`, the quest checklist text | 197 passed, 0 failed |
| `test_text_fold.cpp` | `util/text_fold.h`, the UTF-8 case fold the item search uses | 33 assertions, 0 failed |
| `test_loot_categories.cpp` | `module/item_categories.h`, the class-name → loot-category table and the teleport filters | 129 assertions, 0 failed |
| `test_wishlist_groups.cpp` | `module/item_categories.h`, the wishlist half | 64 passed, 0 failed |
| `test_column_layout.cpp` | `gui/menu/column_layout.h` + the registration order it depends on | 96 assertions, 0 failed |
| `test_survival_clamp.cpp` | `module/survival_clamp.h`, the three survival modes | OK, 0 failures |
| `test_quick_search.cpp` | `gui/menu/quick_search.h`, the quick-jump ranking | 24 assertions, 0 failed |
| `test_hotkey_conflicts.cpp` | `gui/menu/hotkey_conflicts.h`, shared keybinds | 19 assertions, 0 failed |
| `test_hotkey_input.cpp` | `module/hotkey_input.h`, the key-press gate: a rebind armed, a text field open, or another process in the foreground | 39 assertions, 0 failed |
| `test_item_search_index.cpp` | `util/item_search_index.h`, the item search's haystack over BOTH display names and its ranking | 45 assertions, 0 failed |
| `test_lens_size_summary.cpp` | the lens-size gate's per-frame decisions | OK, 0 failures |
| `test_ballistics.cpp` | `module/ballistics.h`, the trajectory solver | all checks passed |
| `test_price_table.cpp` | `module/price_table.h` + `module/price_json.h`, the item price table, the source selector and the six price bands | 62 checks, 0 failures |
| `test_build_gate.cpp` | `TarkovLauncherBypass/util/compat_profile.h`, the decision half of the version gate: does the running module match the profile, and does the mismatch message name both sides | 18 assertions, 0 failed |
| `test_dev_items.cpp` | `module/dev_items.h`, which templates the spawner refuses and the loot teleporter will not move | 33 assertions, 0 failed |
| `test_honeypot_spawns.cpp` | `module/honeypot_spawns.h`, the authored void coordinate the loot ESP refuses to draw and the teleporter refuses to move — and the five real LEDX shelf spots in the same group, which it must not catch | 25 assertions, 0 failed |
| `test_quest_place_spots.cpp` | `module/quest_place_spots.h`, which place markers are the same spot and which are distinct locations of one objective | 20 assertions, 0 failed |
| `pe_resource_test.cpp` | `util/pe_resource.h` + real RCDATA | 55/55 assertions |

`tools/harness/README.md` is the authority on what each case asserts and how
each was negative-controlled. `tools/tests` is pytest, not unittest;
`tools/README.md` §12 still prints a `unittest discover` line, which also works
(120 tests) but under-reports — pytest counts the subtests, and the
parametrised cases, that unittest does not.

`run.sh` runs `test_config`, `test_card_fold`, `test_quest_label_dedupe`,
`test_loot_categories`, `test_quest_objectives_text`, `test_text_fold`,
`test_dev_items`, `test_honeypot_spawns`, `test_item_contents`, `test_item_presets`, `test_ballistics`,
`test_wishlist_groups`, `test_survival_clamp`, `test_fast_actions`,
`test_quick_search`, `test_hotkey_conflicts`, `test_hotkey_input`,
`test_big_map_markers`, `test_changed_marker_layout`, `test_item_search_index`,
`test_price_table`, `test_quest_place_spots`, `test_auto_pve` and
`test_action_ring_match` and `test_cutscene_theater_policy`: the other
twenty-five need `WideCharToMultiByte`, `GetModuleHandleW` or `rc.exe`.
`run_windows.bat` builds all fifty-three.

**All three counts in this section were verified by running the runners on
2026-10-05, because they had drifted apart and the drift was invisible.** The
pytest count was printed as 155 here, 149 in `tools/README.md` and 139 in
`tools/verify/README.md` while the suite was actually past 220 — three files
disagreeing, none of them by running it. The native-case count was 11 here and 9
in `tools/harness/README.md`, which contradicted *itself* three lines apart
("9", then "all eight", then "the eight above") and omitted two cases its own
runner compiles. The lesson is the one `audit_config_pointers.py` exits 2 to
enforce: **a count nobody measured is an assertion, not evidence.**

The native-case count is now re-derived from `run_windows.bat` on every run, by
`tools/tests/test_doc_counts.py`, so the three places that quote it cannot drift
apart again — which is what found the stale counts still sitting in
`docs/AGENTS_TODO.md` after this file and `tools/README.md` had been corrected. The
pytest figure is not machine-checked, and the test file explains why a check for
it was written and then deleted rather than shipped.

**A harness case is worth writing when the thing under test has a decision in it
that a wrong answer would hide.** `test_column_layout.cpp` is the current example:
the menu's column boundary used to be eleven `m->name == "..."` predicates evaluated
while drawing, and it cost three layout defects in one afternoon. The case asserts
the boundary for both toggle states, and then reads `ModuleManager.h` and
`module/impl/*.cpp` as source text to check that every left-column card is registered
before the first right-column one — because the table keys on module *names*, so a
rename or a reorder would otherwise break the layout with nothing failing. That
check was negative-controlled by reinstating the original defect and confirming it
reports `Debug Log must be registered before Favorites`.

### Running only the tests a change can affect

`tools/tests` is 900+ cases and a change is often twenty lines. Running the
whole batch for every edit is slow enough that people stop running it, and a
suite that is not run is worth nothing. `tools/test_scope.py` answers the
question *"which of those tests could possibly notice this change?"* and runs
exactly those:

```powershell
python tools\test_scope.py select     # what WOULD run, and which file asked for it
python tools\test_scope.py run        # run exactly those
python tools\test_scope.py explain TarkovAddons\module\impl\HideoutModule.cpp
python tools\test_scope.py report     # every test file's scope, widest first
python tools\test_scope.py check      # is the map honest
python tools\test_scope.py derive     # re-measure the map (one full suite run)

python -m pytest tools/tests --scope-changed   # the same thing from inside pytest
```

**The map is MEASURED, not declared.** `derive` runs the suite under an audit
hook (`tools/scope_trace.py`) that records every repository file each test
opens, and writes `tools/tests/scope.json`. Three sources are unioned, because
each one alone is wrong in a different way:

| source | what it is | why it is there |
|---|---|---|
| reads | the files the test opened | exact, for the paths the run took |
| declared | the paths the test NAMES in its own source | a test that hands a header to the compiler reads it in the child, where the hook cannot see it |
| spawned | the paths the test handed to a child process | the child's reads are invisible to the parent; its COMMAND LINE is not |

A child process that could not be traced — because it was not Python, or
because it was started with an environment that dropped the variable — has an
**unknown** scope when it ran *inside* the repository, and the test that
started it is then selected for every change. That is the honest default: a
scope that guesses small is a scope that misses. A child that ran in a
*temporary* directory cannot reach a repository file it was never given, so
its scope is empty — otherwise every test that compiles a copy of a header
would run for every change.

**The include graph is part of the answer.** Changing a header can break a
test that never opens it: the test compiles a translation unit, and that unit
includes the header. The changed set is therefore expanded through the
first-party `#include "..."` graph before it is matched — for **headers only**.
Nobody includes a `.cpp`, and expanding one would drag in `common.h`, which
everything includes, so a twenty-line change to one module would select the
whole suite.

**What it is not.** It is not a proof that nothing else was affected, and it
is not a replacement for the full run before a merge. `check` exists to keep
it honest: a test file that is not in the map is a **hole**, because scoping
would skip it silently, for every change, forever — and `check` exits 1 when
it finds one. `select` exits 2 when the selection would be empty, because
"nothing was checked" is not "everything passed".

**Two kinds of test, and only one of them is in the fast path.** A test whose
scope covers a large part of the tree is a **tree-wide invariant**: it reads
everything, so every change selects it, and it is most of the suite's wall
time. Those are reported separately and **left out of a scoped run by
default** — `run` prints how many there are and which files they are in, and
`--with-wide` runs them as well. The full suite still runs before a merge,
which is where the tree-wide invariants belong.

**A third kind is not a kind of test but a hole in the map.** A test that
started a child process whose scope could not be measured — a child that was
not Python, or one started with an environment that dropped the trace
variable — has an **unmeasurable** scope. It might be about anything, so it
**always runs**; it is never left out. That is deliberately different from a
tree-wide test, which is left out on purpose: skipping an unknown is
guessing, and a scope map is not allowed to guess small.

Measured on this tree, 2026-10-22: the suite is 966 cases in **7m19s**, and a
twenty-line change to `TarkovAddons/module/impl/HideoutModule.cpp` selects
**77** of them, which run in **1m40s**; a change to `tools/deploy.py`
selects **3**, in **2.3 s**; a change to `docs/WORKFLOW.md` selects **8**, in
**3.1 s**. The tree-wide ones are most of the difference, and `--with-wide`
runs them too.

### A static audit, not a test

`python tools\audit_config_pointers.py` checks 526 config pointers across 40
module headers — every config-value pointer in every `module/impl/*.h` must
actually be constructed. It exists because `AimbotModule::show_cone` was
declared, documented, dereferenced, had its i18n key in all 19 `lang/*.json`,
and was missing from the constructor's init list, so it held indeterminate
memory and crashed on the first rendered frame in a raid. Nothing about that is
visible in review; a checklist is the cheap answer. It exits 0 when clean, 1
when a pointer is unconstructed, and **2 when it checked nothing at all** — a
checker that reports success because it looked at nothing is the failure mode
this project keeps paying for. That figure is re-derived from the tool by
`tools/tests/test_doc_counts.py` on every run, so it is stated once, here, and
nowhere else.

`tools\dup_scan.py` shares that exit-code contract for the same reason, and
`tools\run_tidy.ps1` **exits 2 rather than reporting a clean run** if its file
filter matched nothing — three tools that would rather fail loudly than print
a vacuous pass.

### The two new tool suites

`test_dup_scan.py` (21 cases) and `test_tidy_config.py` (9 cases) are worth
reading for how they are built rather than for what they assert. Both exist
because the tools they cover can fail *silently and green*:

- **Every duplicate-detection case has its own negative control.** A test that
  says "identical bodies were found" proves nothing unless there is a paired
  "one changed token breaks it" beside it.
  `test_forced_hash_collision_cannot_invent_a_clone` shrinks the hash modulus
  to 2\*\*8 so nearly every window collides, then asserts nothing unverified
  was reported.
- **That collision test was itself a green stub, once.** Its first version only
  asserted that the collided run equalled the clean run. It **passed with the
  exact-comparison deleted**, because every spurious clone was absorbed by the
  overlap filter and the output was therefore identical anyway. It was
  rewritten to assert the property that actually distinguishes the two
  implementations, and re-negative-controlled by deleting the comparison
  again — which makes it fail with `a clone invented by a hash collision was
  reported as a finding`.
- **`test_tidy_config.py` runs the header filter over every header on disk**,
  not over a hand-written fixture, in both directions: vendored must not
  match, first-party must. A filter that quietly starts leaking again is worse
  than no filter, and a sample list would not notice. It also caught a real
  defect on the way in — `TarkovAddons/dllmain.cpp` was listed in an
  alternation followed by a mandatory separator, so it could never have
  matched, which is harmless only because `HeaderFilterRegex` governs headers
  and not the main translation unit.
- **The documented counts are re-derived, not trusted.** The 177 files /
  405,781 tokens `dup_scan.py` quotes are checked against the real tree in
  `test_the_whole_first_party_tree_meets_the_documented_scale`, so they cannot
  drift the way the three pytest counts quoted in this file had.

A fourth thing that was true and is worth recording because it cost the same
twice: **a test that passes for the wrong reason is worse than no test.** The
first `test_dup_scan.py` helper took `tmp_path` as a named parameter and then
built its command line from `\*args` alone, so every case silently scanned the
**repository** instead of its fixture — and three still passed, including
`test_exit_2_when_nothing_was_checked`, which was checking "exit 2 means I
looked at nothing" against a run that had looked at 174 files and found 365
clones.

**Three `tools/tests` failures are pre-existing on `21a13849a` and unrelated to
all of the above.** `test_brace_balance.py::test_negative_control_detects_stray_brace`
injects an anchor (`return status == 2 || status == 4 || status == 5;`) that
no longer exists in `TeleportModule.cpp`, so its negative control is stale and
demonstrates nothing. `test_call_through_null_scan.py::test_scanner_recurses_into_module_impl`
gets `[]` back from its own `targets()` for `TarkovAddons/module/impl/` — which
means that scanner is currently returning a clean result while examining
nothing, which is the precise failure `test_doc_counts.py` was written about
and the reason its scanner exits 2 rather than 0. Neither was touched here;
both belong to whichever workstream owns those files.

**`test_profile_path.py` is the one that is not testing code, and it is the one
to read first.** 10 cases asserting that the manifest's reader, the build's
`<Link>` and `deploy.py`'s destination still name the same directory — because
they did not, for the lifetime of the project, and nothing noticed. It exists
because the harness cannot run `compatibility_profile.cpp` and `manifest_tool.py
validate` only checks the manifest *file*, not where the build puts it.

Read it for how it matches, not for what it asserts. It strips `//` and `/* */`
comments before searching the loader's body, because the first version matched
the fix's own explanatory comment and its negative control passed 10/10 against
deliberately reverted code. **A checker that can pass on a comment is not a
checker**, and that is the same failure `tools/verify/README.md` documents three
times over. The general rule this project keeps re-learning: *run the negative
control, and check that it actually fails.*

**An earlier, larger set of harnesses is genuinely gone.** Those lived in
`%LOCALAPPDATA%\Temp\opencode\ta_tests` and were destroyed by temp cleanup. They
covered the `ta/configs` migration (46 assertions, 9 scenarios), the config
parser (19), a 1-byte heap overflow in `wide_to_utf8` (8), the RCDATA asset path
(15, against the real built DLL mapped the way a manual mapper would) and the
RCDATA bounds check (16). The results stand as evidence; the ability to re-run
them did not survive. `util/data_migration.h` has since moved to
`tools/migrate_legacy.py`, whose 42 pytest cases cover the migration scenarios —
so of that lost set, the config parser and RCDATA path are covered again, and the
migration is covered in a different language.

Still uncovered, stated plainly: the **i18n translation table** (it needs
`i18n.cpp`, real `lang/*.json` and a way to assert on translated output — the
largest remaining hole), `il2utils.h` (it includes `safetyhook.hpp` and reaches
`globals.h`; a partial stub would be the green stub this repo warns against), and
running against a *deployed* `TarkovAddonsMod.dll`, so a packaging regression is
not caught by the harness.

Two safety notes from writing them, worth keeping:

- `_dupenv_s` reads the **CRT** environment copy, so `SetEnvironmentVariableW`
  does **not** redirect it. A harness must use `_wputenv_s` and then verify via
  `_dupenv_s` before doing anything destructive. A harness bug once moved 23
  real user files by running against the real `%APPDATA%`.
  `test_module_paths.cpp` applies the three-way guard; `migrate_legacy.py` needs
  none, because it takes the roots as **arguments** and there is no ambient
  environment to get wrong.
- The logger holds its log file open, so `remove_all` bails partway on Windows.
  Harnesses should report that rather than fail silently.
