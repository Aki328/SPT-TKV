# Hand-off: code quality & performance audit (2026-11-02)

A whole-tree audit pass, run from a clean checkout on the Linux host (HEAD
`f7be5255c`). Every number below was measured today, with the exact command.
Nothing in the tree was changed. This document complements
`.opencode/handoff-archive/REMAINING_JOBS.md` — it does not re-list the open
functional jobs there (optics packet reject, ghost items, aimbot stabilization,
etc.) except where they intersect quality gates.

> **2026-11-12 — the build half is done; the suite is what remains.** The
> `Prod|x64` build **is** the artefact `tools/deploy.py install` copies — there
> is no second build to make. It was built and installed on 2026-11-12: the
> built and deployed DLLs are byte-identical (SHA-256 `43D80785…`,
> 09:40:10), and the install archived symbols as stamp `6AF55F4A`. So item 6 of
> "What I would do, in order" below is now only the **test** half: the last full
> Windows run is green — **1,386 passed / 10 skipped / 0 failed, 0 errors** at
> HEAD `8dd45f72b` (2026-11-12, parallel) — after the compile probes and the
> fold figures were repaired the same day. Do not schedule build and install as
> two steps, and do not read the installed artefact as a test claim.
>
> The two items that remain are clang-only on this host (no clang/mingw, so the
> analysis-tree cases skip): the post-rewrite `analysis_tree.py --check` re-run,
> and `ZoneTargetTests`' gate 3 → 4 once a host measures 4/4 parsing.
> `tools/tests/test_analysis_tree.py` keeps the gate at 3 until then, by design.

## Progress log

- **2026-11-02 — §2.3 FIXED.** `switch_symbol_size_itm` / `switch_symbol_txt`
  added to all 19 locales (committed with this document). Values follow the
  sibling `*_symbol_*` keys per locale; en = "Switch Symbol" / "Switch Symbol
  Size". `test_i18n_key_coverage.py` 5/5 green; the three other lang-reading
  test files (`test_migrate_legacy`, `test_zone_site_expansion`,
  `test_audit_config_pointers`) 51 passed, 2 skipped.
- **2026-11-02 — §2.5 item 5 DONE.** Module fan-out backlog item closed in
  `docs/PERFORMANCE_BACKLOG.md` with the per-module-zone evidence; the dispatch
  table idea is dead unless a fresh capture shows dispatch itself hot.
- **2026-11-02 — §2.1 partial (the 64-crash family) FIXED.** One edit in the
  shared helper `msvc_env()` (`tools/tests/test_zone_site_expansion.py`):
  `vcvars is None` now raises `unittest.SkipTest` instead of crashing on the
  `cmd` spawn. The 14 compile-driver files: 96 passed, 65 skipped, 0 failed
  (was 64 crashed). Windows behaviour is unchanged — vcvars exists there, so
  the guard never fires.
- **2026-11-02 — §2.1 DONE (environment tests).**
  `test_test_scope.py`'s two changed-files tests now skip on a clean tree
  (they asserted the tree is never clean). `test_build_wait_watchlist.py`
  gains `on_windows_ps()`; the covers/excludes tests skip unless the
  available PowerShell reports Windows path semantics — the excludes test
  was passing *vacuously* on POSIX pwsh (backslash patterns never match
  forward-slash paths, so `assertFalse` could not fail). The string-based
  pattern-liveness control still runs everywhere. 30 passed, 2 skipped.
- **2026-11-02 — §2.2 code landed in `89907fe00`, and the gate has now been RUN
  (73 of 90, on a toolchain host).** The same in-progress commit widened
  `REWRITES` in `tools/analysis_tree.py` (fn-pointer casts through `void*`, the
  `find_hook` signature, `static_cast<void*>(<fn>)`) and amended
  `test_rewrites_land_only_in_known_files` in the direction §2.2 asked for. The
  run then named four causes, two of them real defects in the tree — see the
  progress entry below. §1's row now carries the measured figure.
  **Verified since, without a toolchain:** after the rewrites, **zero**
  function-pointer `static_cast`s survive anywhere in the shadow sources (walk
  of all 241 first-party files, comments masked). That is the class §2.2 blamed
  for 18 of the 25 failures plus the 5 `find_hook` ones, so those are closed
  tree-wide and not just where the idiom started. Encoded as
  `test_no_function_pointer_cast_survives_the_rewrites`, with two controls: the
  covered spelling must stay quiet, and an uncovered spelling
  (`virtualMethodPointer`) must be reported. Tree-scale control: injecting that
  uncovered shape into `module/quest_targets.h` turned the test red and named
  the file and line.
  **Still unmeasured, and deliberately so:** the three single-site failures §2.2
  named — `injector.cpp` (`DWORD`), `AimbotModule.cpp` (`DLL_OFFSET_FILE`
  redefinition), `dxhook.cpp` (`FARPROC`→`void*`) — are NOT rewritten, and
  `test_rewrites_land_only_in_known_files` forbids rewrites from reaching them.
  If `--check` still reports three failures, those are the three. And whether the
  four zone-target bodies are now 4 of 4 parsing is a clang-only claim; the gate
  stays at 3 and its comment says why.
- **2026-11-02 — §1's non-compiler rows re-derived after the §2.4 pass** (it
  touched 20 module files, so the rows that scan module bodies were re-run, not
  carried): `zone_gap.py` 37 modules / 24 self-zoned / **0** unzoned bodies ≥10
  lines; `audit_call_through.py` **0** unguarded, 82 resolve-only (unchanged, and
  still REMAINING_JOBS #5's open review); `dup_scan.py` figures re-derived into
  docs/WORKFLOW.md above.
- **2026-11-02 — the parse gate ran (73 of 90) and named TWO defects in the tree,
  both fixed; the last two parse failures are now rewritten in the shadow.**
  `analysis_tree.py --check` on a toolchain host reported 73/90 parse with four
  distinct causes, and the first two were real build breakers that NO earlier
  check in this pass could see:
  1. **`skeleton_visibility.h:2402` — a half-finished rewrite from `89907fe00`.**
     The `vis-breakdown` concatenation had its head replaced with a format string
     and its statement closed early (`... + "]"));`), leaving the
     `+ " | mask=" ...` tail — five mask columns and three origin counters —
     dangling in every TU that includes the header. The compiler says
     `extraneous ')' before ';'` in AimbotModule, AppearanceModule, DoorsModule,
     EspModule and MapModule, none of which mention the real file.
     **§2.4's claim that "221 call sites parse, 0 findings" was therefore
     incomplete**: the audit tool checks each *call* for balanced parentheses and
     the tree for balanced *braces*, and this defect is balanced in both — it is
     a statement boundary, not a bracket. The message text of those five mask
     columns was silently dropped; the fix restores all of them as arguments.
  2. **`PlayerModule.h:371` — a raw enum constant.** The §2.4 conversion wrote
     `logger::debug("Always Survive: {} -> {}", exit_status, kExitStatusSurvived)`
     where the original was `std::to_string(kExitStatusSurvived)`. An unscoped
     enum converts to `int` implicitly, which is why `std::to_string` accepted it
     and `std::format` does not: ten TUs failed on
     `is_default_constructible_v<std::formatter<EExitStatus>>`. Now
     `static_cast<int>(...)`.
  Both are now shapes `audit_debug_format.py` reports (`orphaned`, `enum-arg`),
  and both controls are the REAL broken revisions: `git show HEAD:` of
  skeleton_visibility.h yields `orphaned` at 2415, and `git show 2a5f9af84:` of
  PlayerModule.h yields `enum-arg` at 371 (raw constant named in the message).
  That is the lesson worth carrying: a checker that validates *call* structure
  cannot see a defect in *statement* structure, and "0 findings" meant "0 of the
  things I look for".
  3. The remaining two failures were the single-site pair §2.2 named, and §2.2's
     parenthetical was partly WRONG: `AimbotModule.cpp` was not a
     `DLL_OFFSET_FILE` redefinition, it was (1). dxhook.cpp
     (`void* p = GetProcAddress(...)` x3, plus one `reinterpret_cast<void*>`
     around the same call) and injector.cpp (`unknown type name 'DWORD'` —
     `<wbemcli.h>` precedes the Windows typedefs under mingw) are now rewrites
     2/2b/3 in `analysis_tree.py`. The dxhook one rewrites the three
     DECLARATIONS to `FARPROC` (what `GetProcAddress` returns), which also makes
     the existing `reinterpret_cast<long(__stdcall*)(...)>(p)` casts legal; the
     injector one inserts the `#include <windows.h>` it already depended on.
     Both are shadow-only, as §2.2 required. `test_rewrites_land_only_in_known_files`
     immediately caught rewrite 2b leaking into `hooking.cpp`, where the same
     expression RETURNS a `void*` and parses fine — it is keyed on `lib_d_3d11`
     now, and the allowlist names the two files individually rather than by
     prefix.
  **Unverified:** whether the shadow now parses 90 of 90. No clang here. The
  evidence is that every remaining reported cause is addressed and each rewrite
  lands exactly once, in the intended file (diffed).
- **2026-11-02 — dup_scan figures in docs/WORKFLOW.md re-derived.** The paragraph
  still carried 240 files / 229 comparable / 535,664 tokens / 72 clones with the
  clone pairs 40-odd lines higher up. Re-measured: 241 / 230 / 537,385 / 73, with
  the pairs at `EspModule.cpp:800-857` and friends. The clones did not change;
  the line numbers did (§2.5 said the same thing on 2026-11-02, so the prose was
  the last place still wrong).
- **2026-11-02 — §2.4 DONE.** The same in-progress commit had
  converted 52 sites and was *not* in a buildable state: it added a second
  definition of the `debug` template to `logger.cpp` (logger.cpp includes
  logger.h, so that is a redefinition — C2995), and one converted site
  (`eft_api.h` cam-choice) built a ternary between a `const char*` and a
  `std::string`, which has no common type. Both removed/fixed; the template
  stays in `logger.h` where every caller instantiates it.
  Re-derived with `python tools/audit_debug_format.py` (new, §1 below):
  **221 call sites parsed, 0 findings**. 168 formatted (52 pre-existing + 76
  `std::format` wrappers unwrapped + 40 concatenations rewritten), 41 bare
  literals, 12 pre-built strings passed to the plain overload.
  **The 267 in §2.4 is a `grep -c` and it over-counts.** Measured: 267 lines
  contain the text, but only **221 are call sites**. 17 occurrences sit inside
  comments — including a 20-line commented-out block at `ItemModule.h:535-556`
  that would otherwise be "fixed" forever — and 41 are prose mentions not
  followed by `(`. The tool masks comments before matching, which is why its
  count is the one to quote.
  Two supporting edits: the truncated comment in `util/logger.h` now states the
  binding trap and points at the checker, and the "Per-frame logging" section of
  docs/WORKFLOW.md was corrected — it said the argument is *always* built by the
  caller, which stopped being true when the variadic overload landed.
  **Not build-verified.** This host has no MSVC, no clang, and g++ 12 has no
  `<format>`, so the rewrite was checked by: the audit tool (0 findings), brace
  balance over 137 files (`test_brace_balance.py`, negative control fired), a
  scan for mixed-type ternaries in argument lists, and reading every hunk. The
  first Windows build is the real gate.

## 1. Gate status, measured 2026-11-02

| Gate | Command | Result | Exit |
|---|---|---|---|
| Portable harness | `sh tools/harness/run.sh` | 21 cases, all OK (clang++ 23.1.4) | 0 |
| Config pointers | `python tools/audit_config_pointers.py` | 418 pointers / 36 module headers, all constructed | 0 |
| Debug guard | `python tools/audit_debug_format.py` | 221 call sites, 0 findings (§2.4) | 0 |
| Zone coverage | `python tools/zone_gap.py` | 0 unzoned per-frame bodies ≥10 lines; 37 modules, 24 self-zoned | 0 |
| Quest field reads | `python tools/quest_condition_fields.py TarkovAddons/GameDump/1.3.0.0.48484/dump.cs` | 0 unresolvable reads over 65 Condition subclasses | 0 |
| Call-through-null | `python tools/audit_call_through.py` | UNGUARDED: 0; resolve-only: 82 (open review, REMAINING_JOBS #5) | 0 |
| Clone scan | `python tools/dup_scan.py` | 73 code clones (see §3.1) | 1 (by design) |
| Clang parse | `python tools/analysis_tree.py --check` | **73 of 90 TUs parse** (2026-11-02, toolchain host; the denominator is 90 now, not 80 — the tree grew). All 17 causes addressed, see §2.2 | 1 |
| pytest suite | `python -m pytest tools/tests -q` | **1103 passed, 41 skipped, 67 failed** in 404 s (see §2.1) | 1 |

Evidence trail: the full `--check` output is kept at
`build/analysis_check_2026-11-02.log` (gitignored, regenerate with the command
above). The pytest failure list reproduces with `--lf` in 26 s.

## 2. Findings that matter

### 2.1 Linux pytest suite is red by construction — 64 of 67 failures are the same `cmd` spawn

Failed tests re-run individually all end in
`FileNotFoundError: [Errno 2] No such file or directory: 'cmd'` — they are
compile-driver tests that locate MSVC through `cmd /c vcvars64.bat`
(`msvc_env()` in `tools/tests/test_zone_site_expansion.py:183`). 17 test files
do this; most were added 2026-10-19..24 (crash_probe family, hideout family,
quest_targets, sidequest_selection, managed_pointer_validity,
array_data_idiom, state_machine ring cursor). On 2026-10-12 the Linux run
failed 4; today it fails 67. The tests neither skip nor fail-closed on a
non-Windows host — they crash in fixture setup, which also discards any
signal the other (real) failures in the same file could give.

The remaining 3 of 67:

- `test_i18n_key_coverage` — **real product bug**, §2.3.
- `test_build_wait_watchlist::test_watchlist_covers_the_first_party_tree` —
  fails only because this host's `pwsh` reports forward-slash paths and the
  test asserts the backslash paths Windows PowerShell reports (the test's own
  docstring says so). `build.ps1`'s watch list itself is correct; Windows-only
  by construction.
- `test_test_scope::test_a_modified_file_is_reported_as_modified` — asserts
  the working tree is never clean; fails on a clean checkout by design.

**Recommendation.** Mark the compile-driver files
`pytest.mark.skipif(not shutil.which("cmd"))` (or gate `msvc_env` itself) so a
green Linux run means green again, and add the missing-cmd case to the skip
reason. The Windows run remains the authoritative figure (docs/WORKFLOW.md).
**Falsifier:** a Linux run that reports the skips and passes the rest.
**Do not** delete or weaken the negative controls inside those files — the
`test_negative_control_*` cases are the value; only the skip condition is new.

### 2.2 Clang parse gate (`analysis_tree.py`) has silently lost most of `module/impl/`

`--check` parses 55/80 first-party TUs; 25 FAIL, and the failures cluster on
exactly two MSVC-isms:

- 18× `static_cast from 'void *' to '<fn ptr>'` — the tree's standard
  hook-dispatch idiom (MSVC permits it; ISO C++ does not). The shadow tree
  rewrites this at exactly one site (`il2cpp/il2utils.h:412`); the same idiom
  has since spread into `WorldModule.cpp`, `ItemModule.cpp`, `QuestModule.cpp`,
  `dllmain.cpp`, `ModuleManager.cpp`, `menu.cpp`, and 11 more.
- 5× `no matching function for call to 'find_hook'` — same family,
  `find_hook`'s `void*` parameters (known since the tool was built; its own
  test docstring says "WeaponModule needs one more rewrite").
- 2× single-site: `injector.cpp` (`DWORD` under the mingw config),
  `AimbotModule.cpp` (`DLL_OFFSET_FILE` redefinition), `dxhook.cpp`
  (`FARPROC`→`void*`).

Consequence: `ZoneTargetTests::test_the_four_unzoned_bodies_are_reachable`
fails on this host — only `TeleportModule.cpp` and `WeaponBuilderModule.cpp`
of its four targets still parse (`WorldModule.cpp` regressed when the cast
idiom landed in it; the test was written when 3 of 4 parsed). The clang gate
is the only syntax gate reachable without MSVC, and it currently cannot see
most of the per-frame module bodies it was built to watch.

**Recommendation.** Widen `REWRITES` in `tools/analysis_tree.py` to cover the
`void*`→fn-ptr cast idiom and the `find_hook` signature tree-wide, and amend
`test_rewrites_land_only_in_known_files` *deliberately* — it currently forbids
rewrites landing outside il2cpp headers, which is the exact thing that must
change. Keep the rewrite list measured-from-tree (the test already counts
sites) rather than hand-listed.
**Falsifier:** `--check` exits 0 and the zone-target test passes on this host.
**Do not** "fix" the 25 files by editing first-party source to be clang-clean —
the casts are load-bearing on MSVC and the idiom is deliberate; the shadow is
the right place.

### 2.3 REAL: two minimap config keys are untranslated in all 19 languages

`test_i18n_key_coverage` (which needs no compiler and is *not* in the cmd
family) reports:

```
switch_symbol_size_itm, switch_symbol_txt   — missing in br ch cs en es fr ge
                                            hu it jp kr pl po ro ru sk sr tu tw
```

The keys are defined at `TarkovAddons/module/impl/MinimapModule.cpp:54-55`
(`minimap_sym_switch`, the ⚡ switch marker, and its size slider). No
`TarkovAddons/lang/*.json` contains either key, so `i18n::tr()` echoes the raw
key as the visible label for every user, English included.

**Recommendation.** Add both keys to the 19 lang JSONs (the project has
`tools/add_*.py` generators for exactly this). One session, minutes of work,
unblocks a red gate.
**Falsifier:** `python -m pytest tools/tests/test_i18n_key_coverage.py -q`
green.
**Do not** silence the test by renaming the keys or marking the widgets
non-label — the badge IS user-facing text; that would be the test passing on
a comment, which is this repo's named anti-pattern.

### 2.4 `logger::debug` unconditional string-building grew: 61 of 267 sites

`rg 'logger::debug\(' TarkovAddons` = 267 call sites (247 on 2026-10-23).
61 build a `std::string` unconditionally — string concatenation or
`std::to_string` passed to the *plain* `debug(std::string)` overload, e.g.
`material_catalogue.h:331,343,352,360`, `always_on.h:784,985,988`,
`game_log_mirror_hooks.h:143`, `scan.cpp:39,58`. The guarded variadic
overload (`util/logger.h:27`) already exists; these sites predate it or were
missed. Most are init- or error-path, so the runtime cost is small — the
value is consistency and not re-introducing per-frame builds.

**Recommendation.** Convert the per-walk and any per-frame ones first
(`material_catalogue.h` is the only confirmed per-walk cluster; re-derive the
hot set with `rg 'logger::debug' <file>` over the per-frame bodies from
§3.1 before editing); the rest can ride along.
**Falsifier:** a grep that finds no `logger::debug("..." + ...)` sites left.
**Do not** convert the `logger::crash`/`error` paths — they are deliberately
ungated (see the comment at `util/logger.h:57-73`).

### 2.5 Backlog deltas since 2026-10-23 (`docs/PERFORMANCE_BACKLOG.md`)

- **Clone count 72 → 73.** Largest is unchanged:
  `EspModule.cpp:800-857` (58 lines, `ensure_wishlist_sets`) ==
  `LootTeleportModule.cpp:250-276` — the line numbers moved, the clone did
  not. Also large: two 45-line quest-condition walks inside
  `QuestModule.cpp` (`:1512` == `:1786`), 44 lines of chams logic inside
  `ChamsModule.cpp` (`:860` == `:2036`). Per house rule: `dup_scan` findings
  are maintainability debt, not bytes — run `map_icf.py` against a real `.map`
  (Windows build) before merging anything; the skeleton_visibility merge is
  already open as REMAINING_JOBS #7 and is blocked on a raid trace, not code.
- **Instrumentation grew, healthily:** 169 distinct zone names (2026-10-15) →
  190. Zone gate: 0 gaps. The 2026-10-23 "unzoned bodies" item stays closed.
- **Module fan-out item (backlog §"Module fan-out"): recommend CLOSING.**
  The 2026-10-01 profile's 318 µs/call self-time on
  `ModuleManager::apply` was unzoned per-frame bodies attributed to the
  caller, not dispatch cost — the per-module named zones added since (`TA_ZONE_N(m->name.data())`,
  `ModuleManager.cpp:78`) decompose it. What remains is
  ~110 k indirect `std::function`+virtual calls per session, each ns-scale.
  Reopen only if a fresh capture shows dispatch itself hot.
- **VirtualQuery bypasses:** unchanged — six actual `VirtualQuery` calls in
  core paths (`eft_api.h`, `optics_lens_pipeline.h`, `hideout_reflection.h`,
  `skeleton_visibility.h`, `unity.h`, `game_item_db.h`), the rest are
  crash-probe/pe-resource (init/fault-time). Not re-measured as hot; leave.
- **PCH:** untouched, per the measured-irreducible ruling. No action.

### 2.6 Structural concentration (no action proposed — flag only)

First-party code is ~197 k lines excluding vendored/`GameDump`, and it
concentrates: `module/eft_api.h` alone is 12,890 lines; `EspModule.cpp` 9,536;
`optics_lens_pipeline.h` 4,841; `crash_probe.h` 4,016; `skeleton_visibility.h`
3,711. `eft_api.h` in particular is a god-header included by nearly every
module, which makes it the tree's main serialization point (most edits to
shared helpers touch it → full rebuild of ~80 TUs, and every agent's merge
surface). A split by subsystem would pay off, but it is a multi-session
structural change on a branch other agents share — **discuss and sequence
before starting; do not begin it unilaterally.**

## 3. What I would do, in order

Status as of the §2.4 pass: items 1-5 are done in code, with the caveat that
nothing on this host could compile the C++ (no MSVC, no clang, g++ 12 has no
`<format>`), so the artefact itself is unverified.

1. ~~§2.3 i18n keys~~ — done (§2.3).
2. ~~§2.1 skip-guards on the 17 compile-driver files~~ — done (§2.1).
3. ~~§2.2 widen the shadow rewrites~~ — code landed in `89907fe00`; `--check`
   has not been re-run since, because this host has no clang.
4. ~~§2.4 convert the per-walk debug sites~~ — done, 0 findings. §2.4's "sweep
   the rest as touched" is now a gate rather than a habit: the checker exists.
5. ~~Close the fan-out backlog item in `docs/PERFORMANCE_BACKLOG.md`~~ — done (§2.5).

Next, for whoever has a toolchain:

6. Build `Prod|x64` and run the full `tools/tests` suite. This pass changed 20
   first-party files' `logger::debug` call sites and one header contract; the
   only one of those that a green suite can speak for is the Python side.
7. ~~Re-run `python tools/analysis_tree.py --check`~~ — done (73 of 90; §1 has
   the figure). What is still open is the re-run after the shadow rewrites for
   dxhook/injector, which should read 90 of 90 if each of the four causes was
   the last one in its file. If it does, §2.2's falsifier is met and the
   `ZoneTargetTests` gate can go from 3 to 4.
8. **`ZoneTargetTests::test_the_four_unzoned_bodies_are_reachable`** on that same
   run: if all four parse, raise the gate and delete the comment that explains
   why it was 3.

### Baseline note — one pre-existing portable-harness failure on g++ 12

`sh tools/harness/run.sh` reports 20 of 21 cases OK and **BUILD FAILED** on
`hotkey_conflicts`, which uses `std::tuple` and `std::get` without
`#include <tuple>` (`tools/harness/test_hotkey_conflicts.cpp:42`, "structured
binding refers to incomplete type"). It compiles on clang, which reaches
`<tuple>` through another header; g++ 12 does not. Unrelated to §2.4 and left
alone here — it belongs to whoever owns that case. Do not read the harness's
"FAILED" line as evidence about this pass.

## 4. Do-not list (house rules this pass followed)

- Do not quote any figure here without the command in §1 — re-run instead.
- Do not "fix" the 25 clang-parse failures by editing first-party source (§2.2).
- Do not treat `dup_scan` clones as bytes; `map_icf.py` needs a Windows `.map`
  and was not available here.
- Do not normalize tool exit 2 into 0, do not delete the negative controls,
  and do not edit `docs/AGENTS_TODO.md` retraction sections.
- The pytest totals are platform-specific (Linux today vs the Windows figure
  in docs/WORKFLOW.md); never carry one into the other's prose.

## 5. Method note

Clean checkout (no local edits; the two tests that assume a dirty tree or a
Windows path separator were checked against that fact). The full suite was
run twice (403 s and, for the failure list only, 26 s via `--lf`); the
failure set was identical. The analysis-tree check was run twice after the
first exit code was masked by a pipe; the second run's real exit (1) and full
output are in the log named above.
