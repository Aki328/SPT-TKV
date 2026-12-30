@echo off
rem Build and run the Windows half of the native test harness.
rem
rem   tools\harness\run_windows.bat      (exit 0 = pass, 1 = fail)
rem
rem pe_resource.h is nothing but Win32 -- GetModuleHandleExW, VirtualQuery,
rem ReadProcessMemory, FindResourceW -- so run.sh cannot compile it. It does not
rem need the project build, the game, or a deployed DLL though: only an MSVC
rem toolchain and rc.exe. That is all this needs.
rem
rem The portable cases (test_config.cpp, test_card_fold.cpp) are ALSO built and
rem run here, with /std:c++latest, so this is a Windows-only way to run the whole
rem harness. They were run.sh-only until now, which made them unreachable on a
rem machine with MSVC but no compiler-for-Linux -- i.e. exactly this one, so
rem test_config.cpp could not be re-run here either and a new portable case would
rem have shipped unverified. run.sh remains the cross-platform entry point and
rem runs the same two.
rem
rem test_module_paths.cpp is the third case and is Windows-ONLY by nature: it covers
rem shared/module_paths.h, which is nothing but Win32. It is not portable and is not
rem expected to become so.
rem
rem It needs no shim and no stubs. It briefly did -- it also covered
rem util/data_migration.h, whose logger dependency needed a link-level stub because
rem MSVC resolves a quoted include against the including file's own directory first.
rem That header moved to tools/migrate_legacy.py, which is covered by pytest, so
rem both of those went away with it.

setlocal EnableDelayedExpansion

rem --- LINE ENDINGS ARE LOAD-BEARING -------------------------------------------
rem Keep this file CRLF. Measured 2026-10-10 with LF-only endings: cmd.exe
rem failed to find the :portable label for the native_memo call ("The system
rem cannot find the batch label specified - portable"), reproduced 3/3, 14 of
rem the 15 cases run, exit 1. The same content as CRLF ran 15/15. The failure
rem is position-sensitive -- the previous, 783-byte-shorter revision passed
rem either way -- so a green run at LF is not evidence, and an editor that
rem rewrites this file as LF can reintroduce it. `.gitattributes` (repo root)
rem pins *.bat to CRLF at checkout; check the endings if a case goes missing.

set "HERE=%~dp0"
set "OUT=%TEMP%\ta_harness"
if not exist "%OUT%" mkdir "%OUT%" || exit /b 1

rem --- locate MSVC ------------------------------------------------------------
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
  echo run_windows: vswhere.exe not found; cannot locate an MSVC toolchain.
  echo               Install "Desktop development with C++" or run this from a
  echo               "Developer Command Prompt".
  exit /b 1
)

set "VCVARS="
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
  if exist "%%i\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%%i\VC\Auxiliary\Build\vcvars64.bat"
)
if not defined VCVARS (
  echo run_windows: found a Visual Studio install but no vcvars64.bat with the C++ tools.
  exit /b 1
)

call "%VCVARS%" >nul || (echo run_windows: vcvars64.bat failed & exit /b 1)
pushd "%HERE%" || exit /b 1

rem --- resources --------------------------------------------------------------
rem rc.exe is what gives the harness something real to read. Without real RCDATA
rem in the image, "the reader finds the payload" is not a test of anything.
echo === compiling resources
rc /nologo /fo "%OUT%\pe_resource_test.res" pe_resource_test.rc || (popd & exit /b 1)

rem --- portable cases (the ones run.sh runs) -----------------------------------
rem /std:c++latest because run.sh passes -std=c++23 and one of the cases uses
rem std::string::starts_with. Building them here at a lower standard than they
rem are developed against is how a case starts failing for a toolchain reason
rem and gets mistaken for a real regression.
set "RESULT=0"
call :portable config test_config.cpp stubs.cpp ..\..\TarkovAddons\config\ConfigValue.cpp || set "RESULT=1"
call :portable card_fold test_card_fold.cpp || set "RESULT=1"
rem quest_label_dedupe is PORTABLE: plain arithmetic, no IL2CPP, no ImGui and
rem no Win32. It decides which of a quest's markers keeps the label -- the
rem quest overlay used to draw one label per marker, so a quest with two
rem objectives a metre apart was labelled twice, in two colours, on top of itself.
call :portable quest_label_dedupe test_quest_label_dedupe.cpp || set "RESULT=1"
rem module_paths is Windows-only and needs neither the shim nor a stub.
call :portable module_paths test_module_paths.cpp || set "RESULT=1"
rem probe_memo is Windows-only too: the table it covers answers "is this address inside
rem a committed VirtualQuery region", which is Win32. No shim, no stubs.
call :portable probe_memo test_probe_memo.cpp || set "RESULT=1"
rem ballistics is PORTABLE: module/ballistics.h is header-only, includes no
rem IL2CPP, no ImGui and no Win32 -- it carries its own vector type on purpose,
rem so the solver can be checked here and not only on a Windows host. The case
rem checks the SOLVER against the closed-form projectile solution (an exact
rem oracle), the drag lookup against the game's own rule, and the 5.56 drop
rem against the published G1 band. See the case for the long form.
call :portable ballistics test_ballistics.cpp || set "RESULT=1"
rem native_memo is PORTABLE in the same way: the syscall is stubbed with a bool, because
rem what is under test is the TTL, the slot table and the "never cache a dead answer" rule.
rem Those are the parts that can be wrong; VirtualQuery itself is the OS's problem.
call :portable native_memo test_native_memo.cpp || set "RESULT=1"
rem range_slot_index is PORTABLE for the same reason: the optics table cannot be included
rem (it pulls in the whole lens pipeline), so the test copies the page-hash and slot-index
rem arithmetic and asserts the two properties that can actually be wrong -- the index
rem staying in range, which is what catches a missing mask, and consecutive pages not
rem collapsing onto one slot, which is what the >> 52 mis-edit does.
call :portable range_slot_index test_range_slot_index.cpp || set "RESULT=1"
rem export_lookup is Windows-only like probe_memo: it compiles the REAL scan.h, and it is
rem there because il2cpp_offsets.h grew a hand-rolled PE export reader that runs on the
rem GetProcAddress failure path. A parser that faults there turns a diagnosable startup
rem failure into a crash during diagnosis, so it is tested before anyone relies on it.
call :portable export_lookup test_export_lookup.cpp || set "RESULT=1"
rem il2cpp_call_abi is Windows-only like export_lookup: it compiles the REAL
rem il2cpp/Il2CppObjectInstance.h and pins il2utils::with_methodinfo -- the trait
rem that appends the hidden trailing MethodInfo* to every checked-wrapper call.
rem The static_asserts use the exact declared shapes the call sites use; a
rem "simplification" of the trait would still compile at every call site and
rem silently resume passing a garbage trailing slot, which is how the 2026-10-08
rem Dictionary<object,object>::Add crash happened. The runtime half exercises the
rem wrappers' miss path (null instance -> on_miss, no call through null).
rem The two extra sources are the link dependencies the case was missing when it
rem was added in 1e3e7c8f1: it includes the real Il2CppObjectInstance.h and calls
rem into it, so Il2CppObjectInstance.cpp has to be linked, and that in turn needs
rem safetyhook. Without them this case could only ever report LNK2019 -- it has
rem never passed since it was committed.
rem
rem NOT built via :portable, because that puts shim\ first on the include path
rem and Il2CppObjectInstance.cpp's own `#include "common.h"` would then resolve
rem to the portable stand-in -- which has no <windows.h>, so PVOID in
rem il2cpp-class-internals.h:605 is undefined (C3646/C4430). Here the real
rem TarkovAddons\include\ is what must win.
rem Zydis.c is safetyhook's own dependency; safetyhook.cpp references
rem ZydisDecoderInit/ZydisDecoderDecodeInstruction and cannot link without it.
rem meta_key is the allocation-free content-based memo key used by
rem resolve_field/resolve_method. Needs no shim and no Win32: meta_key.h includes
rem only <cstddef>/<cstdint>/<cstring>. The negative control is the point -- it
rem compiles the rejected pointer-keyed variant and asserts it returns the WRONG
rem entry when the allocator reuses an address.
call :native meta_key test_meta_key.cpp || set "RESULT=1"
rem class_init_ledger is the crash-path attribution rings (boehm-alloc +
rem create-class): which allocation CONTAINS a freed victim, with size and
rem the mod-initiated (ours) bit, plus the bump-region history that answers
rem offset/gen for victims from older regions. :native because the header
rem is windows.h + atomics only and must compile lean (crash_probe.h pulls
rem it into the standalone harness cases). The containing-match preference
rem is negative-controlled in the case header: fuzzy-only flips it red.
call :native class_init_ledger test_class_init_ledger.cpp || set "RESULT=1"
rem klass_watch_policy pins which classes klass_clobber may watch and when a
rem watch retires silently (recycled Boehm slot, uninitialized, null name, or a
rem parentless System.Object / interface). Pure leaf header, no shim needed.
call :native klass_watch_policy test_klass_watch_policy.cpp || set "RESULT=1"
rem debug_gate pins truthy parsing + the fresh-install default-OFF diagnostic
rem policy (with backward compatibility for explicit legacy cfg values).
call :native debug_gate test_debug_gate.cpp || set "RESULT=1"
rem hasparent_guard pins the proactive HasParentUnsafe guard's hot-path probe:
rem direct __try-guarded reads only (no VirtualQuery syscall per IsAssignableFrom
rem interface entry, which pinned the Unity main thread at 100% on 2026-12-17).
call :native hasparent_guard test_hasparent_guard.cpp || set "RESULT=1"
rem game_log_mirror is the bounded ring that carries the GAME's own error text
rem into our log, so a world-drop refusal can say what the game said while it was
rem refusing. Portable for the same reason meta_key is: game_log_mirror.h includes
rem only <array>/<cstdint>/<mutex>/<string> -- the IL2CPP half lives in
rem game_log_mirror_hooks.h and is deliberately not reachable from here, so this
rem compiles the REAL header rather than a transcription of it. The properties
rem held are the ones the refusal line leans on: an exact count past the print
rem cap, and "0 captured" rather than silence when the mirror saw nothing.
call :portable game_log_mirror test_game_log_mirror.cpp || set "RESULT=1"
rem bundle_state is the ELoadState mapping the on-demand bundle loader rests on.
rem Portable for the same reason: bundle_state.h includes only <cstdint> -- the
rem IL2CPP half lives in bundle_loader.h and is deliberately not reachable from
rem here, so this compiles the REAL header. The case exists because the first
rem version of the loader tested `state == 4` for "loaded", and 4 is FAILED
rem (Loaded is 0) -- the comparison shipped, and a comparison is exactly what a
rem checker can hold and a log line cannot.
call :portable bundle_state test_bundle_state.cpp || set "RESULT=1"
rem asset_pool_state is the TaskStatus mapping the asset-pool readiness gate
rem rests on. Portable for the same reason bundle_state is: the header includes
rem only <cstdint> -- the IL2CPP half lives in pool_loader.h and is deliberately
rem not reachable from here. The case exists because pool_ready() tested only
rem that PoolsDictionary had an ENTRY, while AddToken creates that entry (and its
rem TaskCompletionSource) before any pool exists -- so a throw against an
rem unbuilt pool produced a loot entity whose AssetPoolObject.Colliders had
rem never been collected, i.e. no solid collider, i.e. the item falls through the
rem floor. The only ready state is RanToCompletion (5), and a comparison is
rem exactly what a checker can hold.
call :portable asset_pool_state test_asset_pool_state.cpp || set "RESULT=1"
rem The debugger gate. MEASURED 2026-10-10, by the matrix this case now runs
rem end-to-end: OutputDebugStringA raises 0x40010006 in-process on EVERY call,
rem debugger or not, and a debug port makes the kernel convert the print raises
rem into OUTPUT_DEBUG_STRING_EVENTs before any in-process delivery -- so a print
rem flood pays a VEH visit per event with or without a debugger (that is the
rem 2026-10-09 100% CPU; "attaching a debugger created the events" was backwards
rem and is retracted in the case's header). The per-event STACK WALK the flood
rem used to pay as well is the print_capture_policy case below -- it is gone as
rem of 2026-10-10. Since that date the print codes are also CONSUMED wherever
rem they are delivered: skipping left them unhandled, and on a classic-delivery
rem model the kernel's answer is a second-chance stop per call. The case asserts
rem the predicate matrix, calls the real handler, then debugs itself; the parent
rem DECIDES which measured delivery model the machine runs (classic: consume arm
rem zero second-chance stops, control arm at least one; converted, this machine:
rem no print exception delivered at all, >=4 string events per arm -- the
rem consume arm is dormant here and says so).
call :native debugger_gate test_debugger_gate.cpp || set "RESULT=1"
rem print_capture_policy: the cost half of the same 2026-10-10 work. A routine
rem OutputDebugString event is captured by HEAD ONLY now -- the string survives
rem (head-captured params), the walk that cost ~0.8-2.0 ms per event (measured,
rem figures in the case) does not run, and Event::walked lets the report say
rem "not scanned" instead of printing zeroes. The case also asserts that a
rem FATAL print and a FATAL throw still walk while a routine throw does not --
rem the walk is gated on `fatal` alone since 2026-11-02, when a 2 Hz handled
rem exception paid a 16 KB walk per raise -- and a negative control proves the
rem walk WOULD have found frames, so the empty frame list cannot pass vacuously.
call :native print_capture_policy test_print_capture_policy.cpp || set "RESULT=1"
rem deep_walk_bounds: the deep stack walk's frame list must stay inside its
rem array, and the image cache must not go empty when a parse fails. The
rem general list holds kFramesPerEvent (24) entries and the deep terminator
rem stops the loop only when BOTH budgets are full -- so a stack with more
rem than 24 code frames and fewer than 12 of ours (the ordinary shape of a
rem crash in game code) used to keep the index running past the end of four
rem arrays. The case puts a block of code addresses on the stack, so the
rem count is exact rather than a function of the compiler's frame layout,
rem and asserts the invariant from three sides: the count, the next slot's
rem publication flag, and the event's own walked/deep fields. It is the only
rem coverage of the walk's bounds, and the walk is the part of the probe
rem that touches every captured event.
call :native deep_walk_bounds test_deep_walk_bounds.cpp || set "RESULT=1"
rem freed_type_classifier pins classify_freed_type_fault's case 10 (the
rem SetupFields ENTRY-POINT size_inited probe at GameAssembly+0x5D90F7) to the
rem exact instruction with ANY fault address, like its sibling case 7. The
rem 2026-12-14 SPT crash faulted there on a garbage klass (0x88606000259, fault
rem 0x8860600038F) that the former fault == -1 gate missed, so the widening is
rem held by a case whose two variable-garbage arms go red if the gate narrows
rem again -- and whose neighbour/WRITE/non-AV arms go red if it widens past the
rem pin into the region.
call :native freed_type_classifier test_freed_type_classifier.cpp || set "RESULT=1"
call :native il2cpp_call_abi test_il2cpp_call_abi.cpp ^
    ..\..\TarkovAddons\il2cpp\Il2CppObjectInstance.cpp ^
    ..\..\external\safetyhook\safetyhook.cpp ^
    ..\..\external\safetyhook\Zydis.c || set "RESULT=1"
rem gc_write_barrier compiles the REAL Il2CppObjectInstance.h / il2utils.h and
rem pins the Boehm write-barrier routing on both reference-store paths: a
rem pointer write into a reference field must call il2cpp_gc_wbarrier_set_field
rem (never a raw store), an unresolved barrier must refuse the write, and a
rem value-typed field must still write directly. Negative control in the case.
call :native gc_write_barrier test_gc_write_barrier.cpp ^
    ..\..\TarkovAddons\il2cpp\Il2CppObjectInstance.cpp ^
    ..\..\external\safetyhook\safetyhook.cpp ^
    ..\..\external\safetyhook\Zydis.c || set "RESULT=1"
rem quest_objectives_text is PORTABLE and needs no shim and no stub: it compiles
rem TarkovAddons/module/quest_objective_text.h, which is header-only and has no
rem IL2CPP, no ImGui and no Win32 in it. That header is a separate file for
rem exactly this reason -- the objective text shaping (verb per condition class,
rem target joining, duplicate summing, ordering, UTF-8 truncation, ASCII folding)
rem is the part with decisions in it that a wrong answer would hide in the UI.
rem The other half of the objective summary, in quest_objectives.h, reads
rem Conditions off a live quest and is NOT covered here.
call :portable quest_objectives_text test_quest_objectives_text.cpp || set "RESULT=1"
rem text_fold is PORTABLE and needs no shim and no stub for the same reason: it
rem compiles TarkovAddons/util/text_fold.h, header-only with no IL2CPP, no ImGui
rem and no Win32. It covers the UTF-8 case folding the ITEM SEARCH uses -- the
rem mechanism that makes a Russian or Greek player's query match a localized name.
rem std::tolower is ASCII-only in the C locale (nothing here calls setlocale), and
rem 5947 of 6001 item names are localized, so the search silently matched nothing
rem for non-Latin scripts. It also pins the idempotence and malformed-input
rem behaviour the index build depends on.
call :portable text_fold test_text_fold.cpp || set "RESULT=1"
rem hideout_probe_index is PORTABLE: the region-lookup policy behind the hideout walk's
rem addressability memo is <cstdint>/<vector>-only on purpose, so this case compiles the
rem SHIPPED header and drives it with a fake memory map. It pins the two failures that
rem matter: a region answer must serve every object inside it (not only the pointer that
rem was asked about), and a failed probe must cover exactly its own address, never its
rem neighbour.
call :portable hideout_probe_index test_hideout_probe_index.cpp || set "RESULT=1"
rem item_contents is PORTABLE: the header that decides whether a just-created
rem item arrived with an empty stack slot needs only <string> and <vector>. The
rem spawner builds items with GetPresetItem, which returns a bare CreateItem for
rem a template with no stored preset, so an ammo box spawned from the menu can
rem arrive 0/120 while the same box found in a raid arrives full. The case holds
rem the boundary that keeps the warning from becoming noise: a count or capacity
rem the reader could not resolve (-1) is NOT treated as an empty container.
call :portable item_contents test_item_contents.cpp || set "RESULT=1"
rem item_presets is PORTABLE for the same reason item_contents is: it compiles
rem TarkovAddons/module/item_presets.h, header-only over <string> and <vector>.
rem That header decides which of the game's stored builds the spawner offers for
rem the selected item, and which build a chosen dropdown row means. The mapping
rem is the dangerous half: the dropdown's row index and the game's own list
rem index are different numbers for every row after the default, so an
rem off-by-one spawns a real, fully-modded item -- just not the chosen one.
call :portable item_presets test_item_presets.cpp || set "RESULT=1"
rem dev_items is PORTABLE for the same reason text_fold is: it compiles
rem TarkovAddons/module/dev_items.h, header-only over <string> and the fold it
rem shares. That header decides which templates the item spawner refuses to
rem create and the loot teleporter refuses to move -- carrying one out of a raid
rem is the reported ban risk -- so the case asserts every marker spelling the
rem live dump contained AND the false-positive guard that matters most: DevTac
rem is a real helmet brand, and matching bare "dev" would hide four real helmets
rem while looking correct.
call :portable dev_items test_dev_items.cpp || set "RESULT=1"
rem honeypot_spawns is PORTABLE for the same reason: it compiles
rem TarkovAddons/module/honeypot_spawns.h, header-only over <string>. That header
rem is the table of authored loot positions that exist to catch a reach cheat,
rem and both the loot ESP and the Loot Teleporter refuse what it names. The
rem assertions that matter point BOTH ways: the proved void coordinate must be
rem caught, and the five REAL LEDX shelf spots in the very same authored group
rem must not be -- the trap is a LEDX, so "is this a LEDX" is the wrong question
rem and would hide every genuine one on Labs while looking correct.
call :portable honeypot_spawns test_honeypot_spawns.cpp || set "RESULT=1"
rem loot_categories is PORTABLE for the same reason: it compiles the REAL
rem TarkovAddons/module/item_categories.h, which needs nothing but <string> and
rem <unordered_set>. It covers the class-name -> loot-category table that replaced
rem substring matching over the item's display name. That table is the only place the
rem mapping decisions live (MedicalSuppliesTemplate is barter not medical, a MOD is
rem barter not a weapon, EquipmentTemplate is armor, containers are unclassified and
rem must say so), and every one of them is a judgement call that a later well-meaning
rem edit would silently flip. It does NOT cover reading tpl->klass->name, which needs a
rem live runtime and is reported by the class-tally log line in game_item_db.h.
call :portable loot_categories test_loot_categories.cpp || set "RESULT=1"
rem wishlist_groups is PORTABLE for the same reason as loot_categories above: it
rem compiles the REAL item_categories.h, and the wishlist half of that header is
rem pure functions over a struct of string sets -- no IL2CPP, no ImGui, no Win32.
rem It exists because llvm-cov over the portable set measured that header at 5 of 11
rem functions executed: loot_class_is_known, wishlist_all_mask, filter_sets::add,
rem filter_sets::in_group, classify_id and classify_group were never called by any
rem test, while the predicate they feed -- wishlist_allows -- was. That is the whole
rem chain that turns the game's EWishlistGroup dictionary into an answer, untested
rem except for its last step. Negative-controlled 2026-10-12: flipping
rem classify_id's hideout-priority order, dropping add()'s union write, and
rem ignoring in_group's !ready guard each fail it, and each name the right thing.
call :portable wishlist_groups test_wishlist_groups.cpp || set "RESULT=1"
rem column_layout is PORTABLE for the same reason: it compiles the REAL
rem TarkovAddons/gui/menu/column_layout.h, which needs nothing but <string_view>,
rem <vector> and module/ModuleCategory.h -- no ImGui, no IL2CPP, no Win32. That is
rem what lets the menu's two-column layout be asserted at all. The layout used to be
rem eleven `m->name == "..."` predicates inside the draw loop and cost three defects
rem in one afternoon (2026-10-03); the boundary is now resolved from the cards that
rem will actually be shown, before any of them is drawn. Its last case reads
rem ModuleManager.h as text and checks the table's names and the registration order,
rem because the table keys on module names and a rename would otherwise break the
rem layout with nothing failing.
call :portable column_layout test_column_layout.cpp || set "RESULT=1"
rem survival_clamp is PORTABLE for the same reason: it compiles the REAL
rem TarkovAddons/module/survival_clamp.h, which needs nothing but <cstdint>. That
rem header was lifted out of PlayerModule.h precisely so the decision table behind
rem the three survival modes -- god_mode, "Buddha Mode" (god_mode2) and semi_god --
rem could be checked without the game. The two hooks that CALL it live in
rem semi_god:: (PlayerModule.h) and are NOT covered here; what is covered is that
rem each mode clamps exactly the parts it claims to. The assertion that matters
rem most is the buddha-vs-semi difference, because both arms work and the failure
rem mode is a working feature that is simply the wrong one.
rem Negative-controlled 2026-10-12 -- six mutations each fail it by name, and one
rem mutation was claimed as a control, measured green, and removed from the list
rem because `>=` and `>` are the same function at the clamp's boundary. See the
rem long form at the head of test_survival_clamp.cpp.
call :portable survival_clamp test_survival_clamp.cpp || set "RESULT=1"

rem fast_actions is the scaling arithmetic behind the Player Actions card
rem (PlayerActionsModule): per-action multipliers over the hands animator speed
rem parameters (reload, draw/holster, med use, jam repair) and over the mag
rem load/unload ctor argument. PORTABLE for the same reason survival_clamp is:
rem it compiles the REAL TarkovAddons/module/fast_actions.h, which needs nothing
rem but <algorithm>. The hooks that CALL it live in player_actions_hooks
rem (PlayerActionsModule.h) and are NOT covered here; what is covered is that
rem multiplier N means exactly N times the game's own value, that 1.0 is exactly
rem "off", that typed values outside the slider range clamp, and that every
rem guard fails open (a negative scaled delay would reach Task.Delay, which
rem throws). The assertion that matters most is the multiply-vs-divide pair:
rem the animator parameters take a multiplier, the mag load ctor argument takes
rem a divisor, and a swap between the two still "works" -- it is just 25x
rem slower instead of 5x faster.
rem Negative-controlled 2026-11-05 -- six mutations of fast_actions.h each
rem fail it by name. See the long form at the head of test_fast_actions.cpp.
call :portable fast_actions test_fast_actions.cpp || set "RESULT=1"

rem auto_pve is the automatic PvE profile-selection policy: which profile
rem status is submittable, when the startup flow may select, and how the PvE
rem mode lock redirects a Regular or PvpSeason request. Pure constexpr policy
rem in module/auto_pve_policy.h, no Win32 -- portable for the same reason
rem survival_clamp is. The negative control for the decisions lives in
rem run_auto_pve.py (--negative-control), which mutates the header and
rem expects this same case to fail.
call :portable auto_pve test_auto_pve.cpp || set "RESULT=1"

rem action_ring_match pins exact-vs-proximity labelling on
rem action_ring::format_match: a +0xC0 neighbour gch.release inside the 4 KB
rem window must read match=proximity, never match=exact (pid 18500 misread).
call :portable action_ring_match test_action_ring_match.cpp || set "RESULT=1"

rem cutscene_theater_policy pins which bank entries the AUTOMATIC raid-start
rem intro may play: an entry bound to a scene HandlerStartCutscene trigger
rem (Icebreaker_1 on rally_point_cutscene) starts at its zone, not at boot.
call :portable cutscene_theater_policy test_cutscene_theater_policy.cpp || set "RESULT=1"

rem quick_search is the fuzzy ranking behind the menu's quick-jump palette
rem (Ctrl+K). Portable for the same reason column_layout is: the header is pure
rem functions over strings, with no ImGui, no IL2CPP and no Win32, because
rem menu.cpp needs the artwork, resources.h and the DX hook and can be linked
rem by nothing. The assertions that matter are the ORDERING ones -- a matcher
rem that finds the right row fourth is a palette nobody uses twice, and "it
rem matched something" would not catch that. Cyrillic folding is asserted
rem deliberately: std::tolower is ASCII-only in this project's C locale, which
rem is the measured defect util/text_fold.h was written for.
call :portable quick_search test_quick_search.cpp || set "RESULT=1"

rem hotkey_conflicts is the grouping behind the key-conflict report in the
rem hotkeys panel. Portable for the same reason: bookkeeping over
rem (key, label) rows, no ImGui and no Win32. The literal menu-toggle key it
rem uses is static_asserted against VK_INSERT in hotkeys.h and asserted again
rem inside the case, so the two cannot drift silently. The load-bearing rule is
rem that key 0 -- unbound -- never collides, or the default configuration
rem would open with a page of false conflicts.
call :portable hotkey_conflicts test_hotkey_conflicts.cpp || set "RESULT=1"
rem hotkey_input is the gate in front of EVERY binding: is this keystroke ours at
rem all? Three causes, all detectable from inside the process: a keybind rebind is
rem waiting for the next key, an ImGui text field has the keyboard (io.WantTextInput,
rem published from dxhook right after ImGui::NewFrame), or the foreground window
rem belongs to another process (GetAsyncKeyState is global and focus-blind).
rem Portable for the same reason hotkey_conflicts is: three bools and an edge latch,
rem no ImGui and no Win32 -- and it is portable because the decision is a TRUTH
rem TABLE, which is the one shape a source grep cannot check. The latch half is the
rem half the old code got wrong: it returned before latching, so a key held across a
rem rebind fired the moment the rebind landed.
rem Negative-controlled 2026-10-30 -- five mutations of hotkey_input.h each fail it
rem by name; see the case for the list.
call :portable hotkey_input test_hotkey_input.cpp || set "RESULT=1"

rem big_map_markers is what the big map's legend names and which markers a
rem click can teleport to. Portable for the same reason hotkey_input is: the
rem answer is a table (kind -> label key, kind -> teleportable), and the legend
rem and the ring around a clickable marker both read it, so they cannot promise
rem different things. See the case for what each assertion protects and for the
rem four mutations it was negative-controlled with.
call :portable big_map_markers test_big_map_markers.cpp || set "RESULT=1"

rem teleport_area is the pure half of the exfil/transit landing fix: an XZ
rem rectangle, a uniform random point in it, and the candidate loop that falls
rem back to the centre. Portable for the same reason big_map_markers is -- the
rem header is floats only, split off from teleport_area_game.h (which reads
rem colliders and probes the navmesh, so it cannot be linked without the game).
call :portable teleport_area test_teleport_area.cpp || set "RESULT=1"

rem changed_marker_layout is where the changed-from-default gutter dot goes.
rem Portable for the same reason: arithmetic on four floats, no ImGui and no
rem Win32, because its call site in menu.cpp cannot be linked by anything.
rem Negative-controlled 2026-10-14 -- three mutations, one per position this
rem header exists to reject (row top, row centre, unbounded hit area), each of
rem which fails the case by name. The assertion that matters most is that the
rem dot does not MOVE when the row grows: in this menu the row height is content
rem (a two-line slider, a search row that grows with the number of results), and
rem both earlier positions were functions of it.
call :portable changed_marker_layout test_changed_marker_layout.cpp || set "RESULT=1"

rem item_search_index is the haystack the ITEM SEARCH matches against, and the
rem ranking it orders the dropdown by. Portable for the same reason: it is
rem string arithmetic over the two display names the item db now carries (the
rem localized full name AND the localized short name) plus the template id.
rem
rem It exists because the search and the screen disagreed about what an item was
rem called: the ESP DRAWS the short name for every in-world label, and the
rem search box matched the full name only, so a player who read a short name
rem off a label could not type it into the loot filter. The search lived in an
rem ImGui class that nothing can link, so the index was lifted into a header
rem and this case compiles the REAL one rather than a transcription of it.
call :portable item_search_index test_item_search_index.cpp || set "RESULT=1"

rem lens_size_frame_summary: the lens-size gate's PER-FRAME decisions. This one
rem links the REAL optics_lens_pipeline.h rather than re-declaring the shape --
rem lenssize_stubs.cpp supplies the three out-of-line symbols its inline globals
rem need (InlineHook::~InlineHook, Allocation::~Allocation, vector3::vector3).
rem The discriminating case is alternating reject/accept, which must report
rem TIMER STARVED, against a long reject run plus a fired re-baseline, which must
rem not. A summary that always claimed starvation would be indistinguishable from
rem one that measured it.
call :portable lens_size_summary test_lens_size_summary.cpp lenssize_stubs.cpp || set "RESULT=1"
rem footprint_cost MEASURES rather than asserts: it fills a real
rem unordered_map<MetaKey, void*, MetaKeyHash> -- the actual key type -- and takes
rem the slope of GetProcessMemoryInfo to get bytes-per-node and the bucket array.
rem That constant is what the mod footprint reporter uses, so the "how much of the
rem game's 31 GB is ours" question rests on a measurement instead of sizeof()
rem arithmetic. The negative control frees the map and asserts the memory returns.
rem :native because it needs real <windows.h> and <psapi.h>.
call :native footprint_cost test_footprint_cost.cpp || set "RESULT=1"

rem price_table is the item price table behind the loot ESP's price tiers:
rem which of an item's three prices a source wants, and which of six tiers a
rem price falls into. Portable for the same reason: pure functions over
rem integers, with no ImGui, no IL2CPP and no Win32. It needs the nlohmann
rem include path (now on the :portable line) because price_json.h reads the
rem four file shapes the table arrives in -- the publisher's raw object, the
rem batch script's array, and this mod's own file -- and the SAX reader that
rem keeps the 17 MB raw file from costing 93 MB of DOM.
rem
rem The assertions that matter are the boundary ones: an item with no price
rem is UNKNOWN and not tier 1, a price equal to a bound is in the NEXT tier,
rem and priceRUB beats price because price is in the item's own currency.
rem Negative-controlled 2026-10-20 -- five mutations of the two headers each
rem fail it by name. See the case for the long form.
call :portable price_table test_price_table.cpp || set "RESULT=1"

rem build_gate is where a GAME UPDATE is supposed to become loud. The launcher
rem patches the game from the compatibility manifest's offsets, and before this
rem gate a profile that no longer belonged to the running binary degraded into
rem one "... rejected by byte check" warning per patch target -- three of them
rem for an update that had invalidated all three, and not one of which said the
rem game had changed. :native because compat_profile.h opens with <windows.h>;
rem what is compiled is the REAL header, and what is held is the decision half
rem (compare_identity). The I/O half reads a live module's own PE headers and
rem needs a mapped target; the decision is the part that can be wrong in the way
rem that hides an update.
call :native build_gate test_build_gate.cpp || set "RESULT=1"

rem infected_kind covers the zombie arm of eft_api::classify_wild_spawn_role:
rem the roles the game's own WildSpawnTypeExtension.IsInfected answers for
rem (60..64), the screamer (83) that IsInfected does NOT answer for and which is
rem therefore pinned by hand, and the ordering that keeps an infected PMC from
rem being read as a player and an infected Tagilla from being read as a boss.
rem
rem :native_module, not :native, because eft_api.h is a module header: it pulls
rem ImGui (through menu.h), the tracy bridge and the il2cpp headers, so it needs
rem the same include set CMakeLists gives the DLL -- see :native_module.
rem
rem It has to be able to lose, and it was proved to: widening the set boundary
rem to drop infectedTagilla, removing the hand-pinned screamer, and changing the
rem classifier's answer each turn it red and name the role, measured
rem 2026-10-31 against backup-protected copies of the header (doing this by
rem editing the live tree would mean racing the other sessions on it).
rem
rem Why it can run with no game: the infected arm returns BEFORE the classifier
rem consults WildSpawnTypeExtension, so these roles never reach il2cpp. A role
rem outside the set would, which is why the boundary is checked through the pure
rem is_infected_role_by_enum and not through the classifier.
call :native_module infected_kind test_infected_kind.cpp || set "RESULT=1"

rem wild_spawn_pins is the regression guard for role 9: pmcBot IS the Raider
rem type, and only 51/52 are PMC bots -- WildSpawnTypeExtension.IsPmcBot's own
rem body compares against 0x33/0x34. The "collision" that made this confusing
rem is a display key: roles 9, 51 and 52 all carry ScavRole/PmcBot, which the
rem Russian locale renders "Рейдер". Role 9 was pinned as PMC once, which left
rem npc_kind::raider with no producer and made every Raider read as a PMC bot.
rem
rem The pin table is pure, and classify_wild_spawn_role consults it BEFORE any
rem predicate, so these assertions need no game; the classifier checks are what
rem hold that ordering -- a predicate moved above the pin dies in
rem wild_spawn_methods() in this harness.
call :native_module wild_spawn_pins test_wild_spawn_pins.cpp || set "RESULT=1"

rem quest_place_spots is the arithmetic behind "one marker per location" on a
rem place objective: is this the same spot (10 cm, 3D) and is this the same
rem marker (quest name + kind + spot). Portable for the same reason price_table
rem is: float arithmetic and a string_view compare, with no Win32, no IL2CPP and
rem no ImGui. It exists because the trigger cache kept ONE trigger per zone id,
rem so a quest that offered several places to put an item drew exactly one of
rem them; the collect now emits one POI per distinct spot, and these two rules
rem are what stop that from turning one location into a cluster and several
rem conditions into several identical markers.
call :portable quest_place_spots test_quest_place_spots.cpp || set "RESULT=1"

rem --- build ------------------------------------------------------------------
echo === building pe_resource_test.exe
cl /nologo /std:c++20 /EHsc /W3 /O2 /MT ^
   pe_resource_test.cpp "%OUT%\pe_resource_test.res" ^
   /Fe:"%OUT%\pe_resource_test.exe" ^
   /Fo:"%OUT%\\" ^
   /link /SUBSYSTEM:CONSOLE || (popd & exit /b 1)

rem --- run --------------------------------------------------------------------
echo === running pe_resource_test
"%OUT%\pe_resource_test.exe" || set "RESULT=1"

popd
exit /b %RESULT%

rem ---------------------------------------------------------------------------
rem :portable <name> <src> [extra sources...]
rem   Builds and runs one run.sh case against shim\common.h. shim/ has to come
rem   first on the include path so the one `#include "common.h"` in
rem   ConfigValue.cpp resolves to the portable stand-in rather than the real
rem   TarkovAddons\include\common.h, which opens with <windows.h>.
:portable
echo === building %~1
cl /nologo /std:c++latest /EHsc /W3 /O2 /MT /I shim /I ..\.. /I ..\..\external ^
   /Fe:"%OUT%\%~1.exe" /Fo:"%OUT%\\" ^
   %~2 %3 %4 %5 || ( echo   BUILD FAILED & exit /b 1 )
echo === running %~1
"%OUT%\%~1.exe" || exit /b 1
exit /b 0

rem ---------------------------------------------------------------------------
rem :native <name> <src> [extra sources...]
rem   Same as :portable, but WITHOUT shim\ on the include path: these cases
rem   compile real project sources that legitimately need <windows.h>, so the
rem   real TarkovAddons\include\common.h must resolve instead of the stand-in.
rem   ..\..\external is for safetyhook/Zydis.h.
:native
echo === building %~1
cl /nologo /std:c++latest /EHsc /W3 /O2 /MT /I ..\..\TarkovAddons\include ^
   /I ..\.. /I ..\..\external ^
   /Fe:"%OUT%\%~1.exe" /Fo:"%OUT%\\" ^
   %~2 %3 %4 %5 || ( echo   BUILD FAILED & exit /b 1 )
echo === running %~1
"%OUT%\%~1.exe" || exit /b 1
exit /b 0

rem ---------------------------------------------------------------------------
rem :native_module <name> <src> [extra sources...]
rem   Same as :native, plus the rest of the include set TarkovAddons\CMakeLists.txt
rem   gives the DLL (target_include_directories, "the module's own headers"):
rem   the project root for `module/...`, TarkovAddons\ for quoted includes that
rem   cross directories, and external/imgui + external/tracy -- a module header
rem   that pulls menu.h or tracy_bridge.h cannot compile without them.
rem   Kept separate from :native so the eight cases that only need
rem   <windows.h> keep the narrow path they were proved on.
:native_module
echo === building %~1
cl /nologo /std:c++latest /EHsc /W3 /O2 /MT ^
   /I ..\..\TarkovAddons /I ..\..\TarkovAddons\include ^
   /I ..\..\TarkovAddons\external /I ..\..\TarkovAddons\external\imgui ^
   /I ..\..\TarkovAddons\external\tracy /I ..\..\shared ^
   /I ..\.. /I ..\..\external ^
   /Fe:"%OUT%\%~1.exe" /Fo:"%OUT%\\" ^
   %~2 %3 %4 %5 || ( echo   BUILD FAILED & exit /b 1 )
echo === running %~1
"%OUT%\%~1.exe" || exit /b 1
exit /b 0
