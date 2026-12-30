# AGENTS.md

C++ DLL (`TarkovAddons.dll`) that is **manual-mapped into the live 64-bit game
process** — a single image running a two-stage bootstrap: `module/be_stage`
neutralizes BattlEye in-process once IL2CPP decrypts, then the normal mod init
runs. Not a web app, not a library — nothing here runs except inside
`EscapeFromTarkov.exe`. Windows/MSVC only.

## Read this first

`docs/WORKFLOW.md` is the operational document (build, deploy, crash diagnosis,
symbolization, testing). Read it before doing anything. This file only records
what is *not* in it, or what it gets wrong.

| File | What it is |
|---|---|
| `docs/WORKFLOW.md` | How to build/deploy/diagnose/verify. Start here. |
| `docs/ARRAY_ACCESS.md` | How to reach a managed array's elements, and why `arr->data` must never be spelled. Read before touching `Il2CppArray`. |
| `docs/IL2CPP_NAME_RESOLUTION.md` | Why a member resolved by name is not callable through an assumed signature: the 2026-11-07 null-`this` crash, its diagnosis, and the signature/identity gates. Read before casting a `MethodInfo` pointer or using an element of a managed container. |
| `docs/AGENTS_TODO.md` | Outstanding work + what other workstreams own. Long. The raid/Windows-blocked remainder is pinned in a table at its top (2026-11-03). |
| `docs/CLEANUP_AUDIT.md` | Stale-code audit, mostly applied. |
| `CHANGELOG.md` | Retrospective. Trimmed 2026-11-03 to entries dated 2026-10-04 onward; the full 6,651-line history survives in git (`git show f47900667:CHANGELOG.md`). Retractions are deliberate — don't "fix" them. |
| `tools/handoff_*.md`, `tools/premises_*.md` | Per-workstream claims + what would falsify them. |

`Workstream_status_2026-09-24.md` was deleted 2026-11-03 (historical, not
current); it survives in git history. Prefer the executable sources over any
of these.

## Default working method: ub-mode

Every change follows the ub-mode loop (**First Make it Work → Then Make it
Right → Practice**). The skill is vendored at `.opencode/skills/ub-mode`
(github.com/unclebob/ub-mode.git) — read it. Short form: ship the smallest
edit that solves the problem, write the failing test first, subtract before
you add, keep one decision in one place; then fix root causes and test
behavior, not implementation; keep a log, commit small and often.

## The project's central habit: a count nobody measured is an assertion

- **Run the negative control.** Revert the change, confirm the check goes red,
  and confirm it names the right thing. A test that cannot fail is worse than
  no test.
- **A checker that can pass on a comment is not a checker** — strip comments
  before matching. `test_profile_path.py` exists because v1 matched its own
  fix's comment and passed 10/10 against deliberately reverted code.
- **Exit codes carry meaning.** `audit_config_pointers.py` / `verify/audit.py`
  exit **2** when they checked nothing, distinct from 0 (clean) and 1 (found a
  problem). Don't normalize 2 into 0.

## Commands

Two build systems, both maintained. **`python tools\deploy.py build` drives CMake
for Debug and Prod (the default since 2026-10-10) and MSBuild for Release and
"Prod no aimbot", which CMake has no targets for; `--backend msbuild` forces
MSBuild for any configuration.** A missing `cmake.exe` on a machine that has
MSBuild **falls back and says so loudly on stderr**, because the two backends
are not the same artefact; `--backend cmake` turns that off, so automation can
treat a missing toolchain as a stop. See docs/WORKFLOW.md "Build and deploy" for what
CMake must not quietly lose — it already lost `/O2` once, silently.

```powershell
python tools\deploy.py build          # CMake (Ninja), Prod|x64 by default
python tools\deploy.py build --rebuild  # deletes and reconfigures the CMake tree
python tools\deploy.py build --config "Prod no aimbot"   # MSBuild, and says so
python tools\deploy.py build --backend msbuild           # force MSBuild anywhere
python tools\deploy.py build --backend cmake             # CMake or fail: no fallback

tools\configure_cmake.ps1              # the standalone scripts still work
tools\build_cmake.ps1 -Configuration Prod

python tools\deploy.py install        # -> C:\Battlestate Games\BsgLauncher\
python tools\deploy.py uninstall      # keeps settings/logs/symbols unless --purge
python tools\deploy.py --gui          # window (or double-click tools\deploy.pyw)
```

`$env:SLOT` picks the build tree (default `opencode`) for both, so two agents
do not share one `IntDir`/`build/`.

`install`/`uninstall` **prompt before writing**. In automation pass `--yes`, or
`--dry-run` (which needs no prompt). With no TTY and neither flag they *stop* and
say so — this is intentional, not a bug.

The main build produces `TarkovAddons.dll`, `TarkovLauncherBypass.dll`, and
`vk_swiftshader.dll`; `install` requires all three DLLs. SPT staging includes
only `TarkovAddons.dll` and its symbols.

### Verification (none of it builds the project)

```powershell
python -m pytest tools\tests      # 1386 passed, 10 skipped, 74 subtests, 0 failed  (2026-11-12 WINDOWS)
python -m pytest tools\tests -n 16 --dist worksteal -p no:cacheprovider
                                  # the same suite parallel (pytest-xdist): 9:20 -> 1:53 on 16 workers.
                                  # Safe to parallelise: compile drivers build in per-test temp
                                  # dirs, analysis-tree tests are read-only text checks.
                                  # -p no:cacheprovider silences the cache-write noise where
                                  # .pytest_cache is not writable.
tools\harness\run_windows.bat     # 53 native cases
sh tools/harness/run.sh           # 28 portable cases, needs only a C++23 compiler
sh tools/harness/run.sh --coverage  # the same, instrumented; first-party coverage only
python tools\audit_config_pointers.py
python tools\symbolize.py --file "<log>"     # RVA -> symbol, no PDB needed
python tools\test_scope.py run    # only the tests the change can affect
```

- **`test_scope.py run` is a fast path, not a substitute.** The scope is
  *measured* — a trace of what each test reads, expanded through the
  first-party `#include` graph — not declared. Tree-wide tests are left out on
  purpose (`run` prints which; `--with-wide` adds them); a test with an
  UNMEASURABLE scope always runs. **Run the full suite before a merge.**
- **The pytest figure is platform-dependent, and no test re-derives it.** A
  Linux run and a Windows run are different answers; the platform is part of
  the claim. Measured 2026-10-12 on Linux: **480 passed, 23 subtests, 15
  skipped, 4 failed**, three of them Windows-only by construction (they spawn
  `cmd` or compare backslash paths). Measure before quoting; never carry a
  figure forward or derive one platform's figure from the other's. The skip
  count is not stable either — the analysis-tree cases skip when cmake, clang
  or mingw fail to resolve — so if a run disagrees with the last one, run it
  again before writing it down.

More tools exist for finding problems, and they are **reports, not gates** —
they exit 1 on findings (**2 = checked nothing**), so none belongs in a
pass/fail list:

```powershell
python tools\dup_scan.py          # copy/paste clones; ~6 s over the whole tree
python tools\audit_debug_format.py  # logger::debug sites whose DEBUG guard is defeated
python tools\map_icf.py           # what the linker ALREADY folded (costs 0 bytes)
python tools\zone_gap.py          # per-frame module bodies with NO Tracy zone, ranked by size
python tools\quest_condition_fields.py  # condition fields the Quest ESP reads vs what the game declares
python tools\analysis_tree.py     # a clang-usable compile database, for a non-Windows host
python tools\analysis_tree.py --check    # parse every first-party TU against it
tools\run_tidy.ps1                # clang-tidy; ~3.6 min over 79 TUs, 16 jobs
```

- **`dup_scan` and `map_icf` answer different questions, and the second one
  usually wins the argument.** `dup_scan` finds text written twice; it cannot
  tell whether the clone survives into the DLL. MSVC folds identical COMDAT
  functions to a single address, and `map_icf.py` reads the `.map` to prove it
  (`IntSliderEditableValue::set` and `IntTextboxValue::set` share one). So
  treat a `dup_scan` finding as maintainability debt by default and check
  `map_icf.py` before spending a build on it. The fold figures live in
  docs/WORKFLOW.md and are re-derived by `test_map_icf.py`; quote them from there,
  never from memory. Re-derive the raw, unfiltered half with
  `map_icf.py --all` — it moves with every function added, so it is described,
  never transcribed.
- **`analysis_tree.py` is how clang tooling is reached without MSVC** — it
  parses a mingw-configured shadow copy (one MSVC-only line rewritten) under
  `build/analysis/`, never `/tmp`. A different artefact, not a substitute for
  `run_tidy.ps1`'s numbers. `run_tidy.ps1` needs a vcvars64 shell and a tree
  configured with `TA_NO_PCH=ON` — **do not point it at `build\Prod`**, and do
  not set `TA_NO_PCH` in a tree you intend to deploy.
- **`zone_gap.py` is the pre-capture pass.** An unzoned module's time
  disappears into `ModuleManager::apply`'s dynamic row, so nothing warns you.
  Size is not cost — it ranks where to instrument. `--list-zones` strips
  comments, so it reports only live zone names.

There is **no test target in the MSBuild project.** The harness and pytest
suites deliberately compile real headers standalone — fast, and immune to a
concurrent build — so a header-only change is invisible to both. Two green
suites say nothing about the artefact that ships.

**"Verified" means exactly one thing:** full `Prod|x64` build **and** link,
exit 0, 0 errors, 0 warnings, plus `tools/tests` if the change could affect
it. A per-TU `ClCompile` cannot see `LNK2005` and is not what ships. A change
to a header under `TarkovAddons/util/`, or to a case under `tools/harness/`,
**also owes `tools\harness\run_windows.bat`** — that suite is what compiles
`util/*.h` standalone, and pytest names none of them.

### Never put scratch in `/tmp` or `TEMP`

Temp cleanup destroyed an entire earlier test suite and a whole verification
toolchain. `tools/verify/` and `tools/harness/` exist *because* of that.
Recover with `git checkout --`, never from a temp copy.

## Multiple agents share one tree and one branch

- **The branch is shared.** Do not amend, rebase, reset, or `git checkout --`
  a path another session may be editing. On 2026-10-04 `git checkout HEAD --`
  destroyed both ledgers on disk.
- **Never `git add -A`.** A whole-file stage once swept 28 lines of another
  session's work into a commit.
- **Commit before you build** (standing instruction, 2026-10-05): edit →
  verify what needs no compiler → commit → build. A commit made before the
  build is *not* build-verified, and its message must not imply otherwise. If
  the build then fails, the fix is a **new commit**.
- **Use `tools\build.ps1`, not raw MSBuild**, when other agents are active. The
  vcxproj pins one `IntDir`, so concurrent builds collide on the 249 MB PCH, on
  identically-named `.obj`s, and — silently and dangerously — on `*.tlog`, the
  ledger MSBuild reads to decide what it still owes. `build.ps1` gives you a
  private `IntDir` per `-Slot` and **checks the DLL postdates the newest
  source**. Raw MSBuild is fine when you are the only agent; `Prod|x64` is the
  only configuration worth building.
- **`build.ps1` builds ONLY `TarkovAddons\TarkovAddons.vcxproj`.** For a Bypass
  or swiftshader change, build the **solution**, with the `IntDir` override:
  ```powershell
  & $msb TarkovAddons\TarkovAddons.sln /p:Configuration=Prod /p:Platform=x64 `
        /p:IntDir="x64\Prod_docs\" /t:Rebuild /m /v:minimal /nologo
  ```
- **Do NOT verify a Bypass change by building `TarkovLauncherBypass.vcxproj`
  alone.** Standalone, `$(SolutionDir)` resolves to the project directory, so
  the DLL lands in the wrong folder while the deployed copy keeps the previous
  build — confirmed 2026-10-05 by hash. Placement in `out/` is not a build
  dependency; it happens because Bypass's own `OutDir` points there when built
  through the solution.

## MSVC traps this codebase actually hits

- **`std::min`/`std::max` are function-like macros** from `windows.h`. Bare
  `std::min(a, b)` is a syntax error. Use `(std::min)(a, b)`.
- **`far` is an empty macro.** A local named `far` loses its identifier and
  MSVC reports the error three lines later.
- **`__try` is illegal** in any function with destructible objects. Isolate the
  raw dereference in a small helper (`crash_probe.h`'s `safe_read`).
- **`hook_method`'s last argument must be `T2*` — the *address* of the
  caller's trampoline slot** (`&o_foo`). A bare function pointer deduces `T2`
  to the function type and the trampoline store writes through null on first
  install. The `static_assert` is deliberate; by-reference was tried and
  reverted.
- **A PCH consumer needs the literal `#include "common.h"` as its first
  line.** MSVC matches `/Yu` against the *name in the flag*, not the resolved
  path. The header is `TarkovAddons/include/common.h`; `pch.cpp` survives only
  as the `/Yc` carrier.
- **The PCH is not optional.** Under CMake it is
  `target_precompile_headers` restricted to `$<COMPILE_LANGUAGE:CXX>` (an
  unrestricted declaration makes CMake build a second PCH for the one C source
  and dies on `STL1003`); vendored TUs need `SKIP_PRECOMPILE_HEADERS ON`.
- **Do not "fix" the PCH's 249 MB.** Measured irreducible (38 leave-one-out
  builds move it ≤4.7 MB) and nearly free (~5 ms/consumer vs ~171 s saved).
  Optimise PCH *content too few TUs need*, never its bytes.
  `/p:PrecompiledHeader=NotUsing` on the command line is **silently ignored** —
  edit the project file to A/B it.
- `CppClean` races the PCH. `C1083 ... Invalid argument` mid-`Rebuild` →
  `Stop-Process cl,msbuild,mspdbsrv` and retry.
- `MSB8012` once per config is **expected and benign** (the project redirects
  `OutDir`). The only persistent first-party warnings live in
  `TarkovLauncherBypass` (`injector.cpp` C4312, `spoofer.cpp` C4200); the rest
  is SDK/CRT noise.
- **`Debug`/`Release` cannot overwrite `x64\Debug\TarkovAddons.dll` while the
  game holds it** — that warning is the game running, not a build failure.

## Architecture

`TarkovAddons.sln` contains **all three projects**, so one `Rebuild` covers
all twelve x64 configurations: `TarkovAddons`, `TarkovLauncherBypass`,
`TarkovLauncherEntrypoint/vk_swiftshader`.

- **`TarkovAddons/`** — the mod. `dllmain.cpp` is the only real entrypoint;
  `pch.cpp` is the PCH generator. `module/impl/` holds the feature modules
  registered in `module/ModuleManager.h`. Config values are header-defined
  classes in `config/`, audited by `audit_config_pointers.py` over
  `module/impl/*.h`.
- **`module/eft_api.h` is the umbrella, not the home of everything.** It
  `#include`s `module/eft_camera.h` (camera and projection helpers) and
  `module/eft_memory.h` (the addressability probe, its region memo and the
  probe accounting) at FILE scope, then reopens `namespace eft_api`, so every
  existing `eft_api::` caller is unchanged. A new camera or probe helper goes
  in the header that owns the concern. Two facts that bite: those includes
  must stay OUTSIDE a `namespace eft_api { }` block (nesting it hides every
  symbol), and `is_readable_address_cached`'s `size = 8` default lives on its
  DEFINITION in `eft_memory.h` — re-declaring it in the umbrella is a C2572
  for any TU that includes the lean header first, which
  `tools/tests/test_memory_helpers_extract.py` compiles on purpose.
- **`external/`** — `safetyhook` + `nlohmann/json`, shared by both DLL
  projects. `TarkovAddons/external/` holds imgui, nanosvg, stb, tracy
  (mod-only). Both trees are vendored as-is.
- **`il2cpp/`** — vendored Unity-generated headers + `il2utils.h`, `unity.h`,
  `il2cpp_offsets.h`, `compatibility_profile.*`; provenance in
  `il2cpp/PROVENANCE.md`. `Il2CppArray` carries a deliberate extra trailing
  `void* data;` so call sites can write `&arr->data` — **deleting it breaks
  every one of them.** Leave the comment.
- **`compatibility/profiles/<build>/manifest.json`** — per-game-build IL2CPP
  offsets; `test_profile_path.py` holds the reader, the build and `deploy.py`
  to the same path. **A new game build is a procedure:
  `compatibility/REFRESH_RUNBOOK.md`.** Re-derive every symbol from a *named*
  oracle, most-stable-first (exports, then patterns, then RVAs by PDB name),
  and treat `validate` passing as proof of internal consistency only —
  `tools/verify/verify_manifest.py` (bytes) and `tools/verify/ida_manifest.py`
  (names) are the two halves. Conventions: `size` is `SizeOfImage` (not file
  size); `text_sha256` is raw on-disk `.text` bytes.
- The two `compat_profile` implementations (one per DLL) **must not be
  merged**, and `module_paths.h` is deliberately the last undeclared
  cross-project include. Both decided; do not relitigate.

## Runtime

```
build  →  C:\Battlestate Games\BsgLauncher\TarkovAddons.dll
launch →  C:\Battlestate Games\BsgLauncher\BsgLauncher.exe
log    →  C:\Battlestate Games\BsgLauncher\tarkovaddons_log.txt
```

- **Launch through `BsgLauncher.exe`.** Starting `EscapeFromTarkov.exe`
  directly does not load the DLL — no log, no mod, looks like a clean launch.
  A launcher sitting at its UI is a UI state, not a failure. Close the game
  and launcher before installing; a loaded DLL cannot be replaced.
- **Quote the log *file*, never the console copy** — the file is flushed per
  line, the console copy dies with the process — and **copy it aside before
  relaunching**; it is routinely truncated. More than one process writes it:
  group by `pid=` first, then order by time.
- `DEBUG` is **off by default**, but the *argument* to `logger::debug()` is
  still built by the caller every frame. Per-frame traces must avoid string
  building or not exist.
- `install` archives each build's `.map`/`.pdb` to `symbols\<timestamp>\`.
  **Always symbolize against the build that crashed** (`symbolize.py
  --build-stamp <stamp>`); a stale map shifts RVAs and yields plausible,
  invented symbols. WER/minidumps are a bonus, not a plan — the real
  instrument is `util/crash_probe.h` (read-only; it consumes only the
  debugger's own `OutputDebugString` print-family codes).
- **Game reference material:** `D:\Games\Tarkov` is partly encrypted — use
  `TarkovAddons/GameDump/<build>/` for the decrypted copy. Engine is
  **6000.5.7f1** (Unity 6). GameDump and `ISIL-references/` are gitignored —
  regenerate locally, never commit.
- Reading `ISIL-references/IsilDump`: the raw `Disassembly:` section is
  authoritative; **~77% of ISIL is `Nop` padding**, so never measure one
  section against the other. Stack arg N≥5 is `[rsp + 0x20 + (N-5)*8]`, plus
  one hidden trailing `Il2CppMethodInfo*`.

## Do not touch

- **Do not "restore" Segoe UI on the HUD.** The typeface freeze was lifted by
  the user on 2026-10-13: the overlay follows the menu onto Inter, the ammo
  block's numbers onto JetBrains Mono. The loader in `gui/menu/menu.cpp` and
  its fallback chain are deliberate.
- **The ESP/optics *logic* freeze is likewise lifted** (2026-10-13) — those
  files are ordinary first-party code. Two notes survive as engineering facts,
  not permissions: the `dual_active` guards in `EspModule.h` are dead branches
  whose removal is a behaviour change, and the history stays in
  `docs/AGENTS_TODO.md` and `tools/handoff_*.md`.
- `injector.cpp` was listed here with "two memory-corruption bugs".
  **Resolved 2026-10-05: the `CloseHandle` was real and is fixed; the `Flink`
  claim was wrong** — both offsets are 0 (measured), and two `static_assert`s
  pin it. See `docs/AGENTS_TODO.md` §3.1 before repeating it.
- `docs/AGENTS_TODO.md`'s retraction sections and `docs/CLEANUP_AUDIT.md`'s optic items
  are records of what was investigated and *withdrawn*. Several are enforced
  by tests (`test_chams_scan_accounting.py` asserts a retracted "fix" stays
  retracted). Read before acting on anything named as a finding.

## Figures in prose

Prefer re-running the command over quoting a figure from prose:

- The machine-checked figures — the harness case counts and the config-pointer
  count (`test_doc_counts.py`), the linker-fold totals (`test_map_icf.py`) —
  fail when the prose drifts. Update the prose **from the tool**, never the
  assertion.
- Wall-time build figures are properties of the tree they were measured on.
  Compare the two arms of one experiment, never across trees.
- The pytest count is deliberately *not* machine-checked — a cross-document
  agreement check was written and deleted because its only remedies were
  editing accurate history or removing the check. Don't re-add it.
- Nothing in the harness compiles `test_card_fold_realfile.cpp`; count the
  cases the runners execute, not the `.cpp` files in the directory.
