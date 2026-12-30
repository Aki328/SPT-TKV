#!/usr/bin/env bash
# Build and run the native test harness.
#
#   tools/harness/run.sh              # build + run every case
#   tools/harness/run.sh --coverage   # the same, instrumented, and report it
#
# Runs on Linux or Windows-hosted Linux, needs only a C++23 compiler -- no MSVC,
# no mingw, no project build, no game. That is the whole point: the coverage
# WORKFLOW.md records as lost was lost because it could only be run by one person
# on one machine, in a temp directory. This runs anywhere and lives in the repo.
#
# Case count here and in run_windows.bat are deliberately different: this file is
# the portable subset, that one is the full native set. loot_categories was already
# built by run_windows.bat's :portable helper and is only new HERE -- the point is
# that the loot taxonomy is now the shared predicate for two modules (see
# item_categories::loot_category_allows), so its table should be checked by
# everyone, not only by whoever is on Windows.
#
# --coverage adds clang's source-based coverage (-fprofile-instr-generate
# -fcoverage-mapping) and writes a merged report to tools/harness/coverage/.
# It is OPT-IN and clang-only: g++ has no equivalent of the coverage *mapping*, so
# with CXX=g++ the flag exits 2 and says so rather than reporting gcno line counts
# and calling them the same thing. Needs llvm-profdata and llvm-cov on PATH.
#
# This is the ONLY executable coverage of real code in this repository. Every other
# candidate needs the game, which is why the harness exists at all.
#
# A TRAP this flag exists to make hard to hit by accident, measured 2026-10-12:
# `llvm-cov report a b c -instr-profile=merged` uses ONLY THE FIRST BINARY's
# coverage mapping and silently ignores the rest. It reported a flawless 100% over
# 2 of the 6 first-party files. With several binaries you must pass one -object per
# binary; emit_coverage_report below does. Do not hand-roll this.
set -uo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/../.." && pwd)
CXX=${CXX:-g++}
OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT

COVERAGE=0
for arg in "$@"; do
  case "$arg" in
    --coverage) COVERAGE=1 ;;
    -h|--help) sed -n '2,30p' "$0"; exit 0 ;;
    *) echo "unknown option: $arg (try --help)" >&2; exit 2 ;;
  esac
done

if [ "$COVERAGE" = 1 ]; then
  case "$(basename "$CXX")" in
    clang|clang++|clang-*) ;;
    *) echo "--coverage needs clang (CXX=$CXX). g++ has no coverage mapping." >&2
       exit 2 ;;
  esac
fi

# The first-party files these cases actually compile. Listed explicitly so the
# report can exclude the harness itself and the shim: coverage of the test is not
# coverage of the thing under test, and a total mixing the two reads as a bigger
# number than it is. quick_search.h and hotkey_conflicts.h joined on 2026-10-12
# with the menu quick-jump work. survival_clamp.h was MISSING until the same
# change, even though test_survival_clamp.cpp has compiled it since it landed --
# an absent file silently drops out of the report, which is the same failure the
# exclusion list was written for. changed_marker_layout.h joined 2026-10-14, the
# day the gutter dot's position moved off the row height and onto the label line.
# column_layout.h is correctly absent: its case
# is Windows-only, so no portable case compiles it. fast_actions.h joined
# 2026-11-05 with the Player Actions card; the same absence-is-silent rule is
# why it is listed from the day its case lands.
FIRST_PARTY=(
  "$REPO/TarkovAddons/config/ConfigValue.cpp"
  "$REPO/TarkovAddons/config/ConfigValue.h"
  "$REPO/TarkovAddons/gui/menu/card_fold_state.h"
  "$REPO/TarkovAddons/gui/menu/changed_marker_layout.h"
  "$REPO/TarkovAddons/gui/menu/hotkey_conflicts.h"
  "$REPO/TarkovAddons/gui/menu/quick_search.h"
  "$REPO/TarkovAddons/module/dev_items.h"
  "$REPO/TarkovAddons/module/honeypot_spawns.h"
  "$REPO/TarkovAddons/module/action_ring.h"
  "$REPO/TarkovAddons/module/asset_pool_state.h"
  "$REPO/TarkovAddons/module/fast_actions.h"
  "$REPO/TarkovAddons/module/hideout_probe_index.h"
  "$REPO/TarkovAddons/module/item_categories.h"
  "$REPO/TarkovAddons/module/quest_objective_text.h"
  "$REPO/TarkovAddons/module/survival_clamp.h"
  "$REPO/TarkovAddons/module/teleport_area.h"
  "$REPO/TarkovAddons/util/text_fold.h"
  "$REPO/TarkovAddons/util/item_search_index.h"
)

emit_coverage_report() {
  command -v llvm-profdata >/dev/null || { echo "llvm-profdata not on PATH" >&2; return 2; }
  command -v llvm-cov      >/dev/null || { echo "llvm-cov not on PATH" >&2; return 2; }
  # Fail closed FIRST. A report built from zero profiles is a table of nans.
  compgen -G "$OUT/*.profraw" >/dev/null || {
    echo "no .profraw produced -- the binaries were not instrumented" >&2; return 2; }

  local dest="$HERE/coverage"
  mkdir -p "$dest"
  # llvm-cov needs the FIRST binary POSITIONALLY as well as one -object per binary.
  # Passing only -object flags makes it treat the trailing source-filter paths as
  # objects and it fails with "The file was not recognized as a valid object file".
  local first="" objects=() bin
  for bin in "$OUT"/*; do
    case "$bin" in *.profraw|*.profdata|*.log) continue ;; esac
    [ -x "$bin" ] || continue
    if [ -z "$first" ]; then first="$bin"; else objects+=(-object "$bin"); fi
  done
  [ -n "$first" ] || { echo "no instrumented binaries in $OUT" >&2; return 2; }

  llvm-profdata merge -sparse "$OUT"/*.profraw -o "$OUT/merged.profdata" || return 2
  llvm-cov report "$first" "${objects[@]}" -instr-profile="$OUT/merged.profdata" \
      "${FIRST_PARTY[@]}" > "$dest/report.txt" 2>"$dest/report.stderr" || {
    echo "llvm-cov failed:" >&2; cat "$dest/report.stderr" >&2; return 2; }

  echo ""
  echo "coverage, first-party files only -- $dest/report.txt"
  cat "$dest/report.txt"
  if [ -s "$dest/report.stderr" ]; then
    echo ""
    echo "llvm-cov stderr. 'functions have mismatched data' means two binaries compiled"
    echo "the same header differently; per-file figures still agree (verified), but"
    echo "check this before quoting a TOTAL:"
    cat "$dest/report.stderr"
  fi
}

status=0
run_case() {
  local name=$1 src=$2; shift 2
  printf '\n=== %s\n' "$name"
  local extra=()
  [ "$COVERAGE" = 1 ] && extra=(-fprofile-instr-generate -fcoverage-mapping)
  # ..\external is for nlohmann/json.hpp, which the price_table case needs: it
  # reads the four file shapes the price table arrives in. It is on the path
  # for every case rather than passed to one, because the portable case
  # counter in tools/tests/test_doc_counts.py matches a run_case line only
  # when the line is `run_case <name> <src>.cpp` and nothing else -- a case
  # that carries its own flags is a case the counter cannot see, and a
  # counter that cannot see a case is a count that is wrong.
  if ! "$CXX" -std=c++23 "${extra[@]}" -I "$HERE/shim" -I "$REPO" -I "$REPO/external" "$@" \
       "$HERE/$src" "$HERE/stubs.cpp" "$REPO/TarkovAddons/config/ConfigValue.cpp" \
       -o "$OUT/$name" 2>"$OUT/$name.log"; then
    echo "  BUILD FAILED"
    head -20 "$OUT/$name.log"
    status=1
    return
  fi
  if [ "$COVERAGE" = 1 ]; then
    LLVM_PROFILE_FILE="$OUT/$name.profraw" "$OUT/$name" || status=1
  else
    "$OUT/$name" || status=1
  fi
}

run_case config test_config.cpp
run_case card_fold test_card_fold.cpp
# quest_label_dedupe.h is plain arithmetic with no IL2CPP, no ImGui and no Win32,
# for the same reason card_fold_state.h is.
run_case quest_label_dedupe test_quest_label_dedupe.cpp
run_case loot_categories test_loot_categories.cpp
# quest_objective_text.h is header-only with no IL2CPP, no ImGui and no Win32, so
# this case needs neither the shim nor the i18n stub that config's case needs --
# run_case links stubs.cpp unconditionally, and stubs.cpp only defines i18n::tr,
# so an extra definition here is harmless rather than a duplicate.
run_case quest_objectives_text test_quest_objectives_text.cpp
# text_fold.h is header-only with no IL2CPP, no ImGui and no Win32, for the same
# reason quest_objectives_text needs neither shim nor i18n stub -- see the comment
# above that case. It covers the UTF-8 case folding the ITEM SEARCH uses, which
# is the mechanism that makes a Russian or Greek player's query match a localized
# name. std::tolower (ASCII-only in the C locale) is the behaviour it replaced.
run_case text_fold test_text_fold.cpp
# hideout_probe_index.h decides which committed region contains a pointer, so one probe
# can answer for every object on the page. That is the fix for a hideout refresh pass whose
# 30.4 ms p50 was 97% addressability probes (30 probes for 27 AreaInfo objects at ~130 us
# each). Portable for text_fold's reason: the header is <cstdint>/<vector>-only precisely so
# this case compiles the SHIPPED lookup and feeds it a fake memory map -- including the
# region boundary, a failed probe that must not shadow its neighbour, and the cap.
run_case hideout_probe_index test_hideout_probe_index.cpp
# dev_items.h decides which templates are developer/test items: the spawner
# refuses them, the loot teleporter refuses to move them, and no picker lists
# them. Portable for the same reason text_fold is -- header-only over <string>,
# with the fold it shares. The assertions that matter point BOTH ways: every
# marker spelling the live dump contained must be caught, and DevTac (a real
# helmet brand) must not be, because "dev" is the marker a hurried implementation
# would reach for and it would quietly hide four real helmets.
run_case dev_items test_dev_items.cpp
# honeypot_spawns.h is the table of authored loot positions that exist to catch a
# reach cheat; the loot ESP refuses to draw them and the Loot Teleporter refuses
# to move them. Portable for text_fold's reason -- header-only over <string>.
# The assertions point BOTH ways: the proved void coordinate must be caught, and
# the five real LEDX shelf spots in the same authored group must not be. The trap
# IS a LEDX, so matching the template alone would hide every genuine one on Labs.
run_case honeypot_spawns test_honeypot_spawns.cpp
# item_contents reports a created item whose stack slot arrived empty. The
# spawner builds with GetPresetItem, which falls back to a bare CreateItem when
# the template has no stored preset -- so a menu-spawned ammo box can be 0/120
# where a found one is full. Header-only over <string>/<vector>, and the case
# pins the fail-closed boundary: an unresolved count or capacity (-1) is not an
# empty container, because a moved field must not turn the warning into noise.
run_case item_contents test_item_contents.cpp
# asset_pool_state decides when the raid's asset pool is READY for a template:
# only TaskStatus.RanToCompletion (5). Portable for bundle_state's reason -- the
# header is <cstdint> only, and the IL2CPP half lives in pool_loader.h. The bug
# it pins: pool_ready() treated "PoolsDictionary has an entry" as ready, while
# AddToken creates the entry (and its TaskCompletionSource) before any pool
# object exists, so a throw could produce an entity with no solid collider --
# which falls through the floor.
run_case asset_pool_state test_asset_pool_state.cpp
# item_presets decides which of the game's stored builds the spawner offers for
# the selected item, and which build a chosen dropdown row means. Header-only
# over <string>/<vector>. The assertions that matter are the mapping ones: the
# dropdown's row index and the game's list index are different numbers for every
# row after the default, so an off-by-one spawns a real, fully-modded item --
# just not the one that was clicked. Also pins that a nameless preset is not
# offered and that two builds sharing a name stay separately reachable.
run_case item_presets test_item_presets.cpp
# ballistics is the ballistic solver the aimbot uses to work out where a shot
# actually lands, rather than aiming flat and letting the bullet fall short.
# Header-only, no IL2CPP, no ImGui and no Win32: it carries its own vector
# type precisely so this case can check the maths here and not only on a
# Windows host. The oracle is the closed-form projectile solution, which is
# exact -- with the drag switched off the solver has to reproduce it, and it
# does, to under a millimetre of drop.
run_case ballistics test_ballistics.cpp
# wishlist_groups covers the wishlist half of item_categories.h -- the part the
# loot_categories case above does not reach. It exists because llvm-cov over these
# cases measured that header at 5 of 11 functions executed, with the entire
# dictionary-walk -> group -> mask -> predicate chain untested except its last step.
# Portable for the same reason as the two above: pure functions over string sets.
# Negative-controlled 2026-10-12 -- three mutations of item_categories.h each fail
# it by name. See run_windows.bat for the long form.
run_case wishlist_groups test_wishlist_groups.cpp
# survival_clamp is the damage clamp behind the three survival modes (god_mode,
# "Buddha Mode"/god_mode2, semi_god_mode). Header-only with no IL2CPP, no ImGui and
# no Win32 -- it was lifted out of PlayerModule.h precisely so the decision table
# could be checked without the game. Negative-controlled 2026-10-12: five mutations
# of survival_clamp.h each fail it by name. See run_windows.bat for the long form.
run_case survival_clamp test_survival_clamp.cpp

# fast_actions is the scaling arithmetic behind the Player Actions card
# (PlayerActionsModule): per-action multipliers over the animator speed
# parameters and the mag load/unload ctor argument. Header-only with no IL2CPP,
# no ImGui and no Win32, lifted out of the module for the same reason
# survival_clamp was. Negative-controlled 2026-11-05: six mutations of
# fast_actions.h each fail it by name. See run_windows.bat for the long form.
run_case fast_actions test_fast_actions.cpp

# quick_search is the fuzzy ranking behind the menu's quick-jump palette
# (Ctrl+K). Portable for the same reason column_layout needs nothing: the
# header is pure functions over strings -- no ImGui, no IL2CPP, no Win32 --
# because menu.cpp itself cannot be linked by any test that does not have the
# game's headers, the artwork and the DX hook. The assertions that matter are
# the ordering ones: a matcher that finds the right row fourth is a feature
# nobody uses twice, and no amount of "it matched something" would catch that.
# Cyrillic folding is asserted on purpose -- std::tolower is ASCII-only in this
# project's C locale, which is the defect util/text_fold.h exists for.
run_case quick_search test_quick_search.cpp

# hotkey_conflicts is the grouping behind the key-conflict report in the
# hotkeys panel. Portable for the same reason: it is bookkeeping over
# (key, label) rows with no ImGui and no Win32 -- the literal for the menu
# toggle key is asserted here and again in hotkeys.h against VK_INSERT, which
# is what lets the header stay compilable off-Windows. The load-bearing rule
# is that key 0 (unbound) never collides.
run_case hotkey_conflicts test_hotkey_conflicts.cpp

# hotkey_input is the gate in front of every binding: is this keystroke ours?
# Portable for the same reason hotkey_conflicts is -- three bools and an edge
# latch, no ImGui and no Win32 -- and it is here rather than only in the Windows
# runner because the decision is a truthtable, which is the one shape a source
# grep cannot check. hotkeys::tick, which is where the three causes are actually
# gathered, needs GetForegroundWindow and so is covered by
# tools/tests/test_bigmap_controls.py instead.
run_case hotkey_input test_hotkey_input.cpp

# big_map_markers is what the big map's legend names and which of its markers a
# click can teleport to. Portable for the same reason: the answer is a table
# (kind -> label key, kind -> teleportable), the legend and the ring around a
# clickable marker both read it, and the case is what stops the two lists from
# drifting while every source-text check stays green.
run_case big_map_markers test_big_map_markers.cpp

# teleport_area is the pure half of the exfil/transit landing fix: an XZ
# rectangle, a uniform random point in it, and the candidate loop that falls
# back to the centre. Portable for the same reason as big_map_markers -- the
# header is a handful of floats with no IL2CPP, no ImGui and no Win32, split off
# from teleport_area_game.h (which reads colliders and probes the navmesh, and
# therefore cannot be linked without the game).
run_case teleport_area test_teleport_area.cpp

# changed_marker_layout is where the changed-from-default gutter dot goes.
# Portable for the same reason: it is arithmetic on four floats, with no ImGui
# and no Win32, because the call site in menu.cpp cannot be linked by anything.
# What matters is that the answer does not DEPEND ON THE ROW'S HEIGHT -- in this
# menu the row height is content (a two-line slider, and a search row that grows
# with the number of results), so a height-derived position slides while the user
# reads the label. That is what the two earlier versions did.
run_case changed_marker_layout test_changed_marker_layout.cpp

# item_search_index is the haystack the ITEM SEARCH matches against, and the
# ranking it orders the dropdown by. Portable for the same reason: it is string
# arithmetic over the two display names the item db now carries (the localized
# full name AND the localized short name) plus the template id.
#
# It exists because the search and the screen disagreed about what an item was
# called: the ESP DRAWS the short name for every in-world label, and the search
# box matched the full name only, so a player who read a short name off a label
# could not type it into the loot filter. The search lived in an ImGui class
# that nothing can link, so the index was lifted into a header and THIS case
# compiles the REAL one rather than a transcription of it.
run_case item_search_index test_item_search_index.cpp

# price_table is the item price table behind the loot ESP's price tiers: which
# of an item's three prices a source wants, and which of six tiers a price
# falls into. Portable for the same reason: pure functions over integers, with
# no ImGui, no IL2CPP and no Win32. It needs the nlohmann include path because
# price_json.h reads the four file shapes the table arrives in -- the
# publisher's raw object, the batch script's array, and this mod's own file --
# and the SAX reader that keeps the 17 MB raw file from costing 93 MB of DOM.
#
# The assertions that matter are the boundary ones: an item with no price is
# UNKNOWN and not tier 1, a price equal to a bound is in the NEXT tier, and
# priceRUB beats price because price is in the item's own currency.
# Negative-controlled 2026-10-20 -- five mutations of the two headers each fail
# it by name. See the case for the long form.
run_case price_table test_price_table.cpp

# quest_place_spots is the arithmetic behind "one marker per location" on a
# place objective: is this the same spot (10 cm, 3D) and is this the same marker
# (quest name + kind + spot). Portable for the same reason everything above is:
# it is float arithmetic and a string_view compare, with no Win32, no IL2CPP and
# no ImGui. It exists because the trigger cache used to keep ONE trigger per
# zone id, so a quest that offered several places to put an item drew exactly
# one of them; the collect now emits one POI per distinct spot, and these two
# rules are what stop that from turning one location into a cluster and several
# conditions into several identical markers.
run_case quest_place_spots test_quest_place_spots.cpp

# auto_pve is the automatic PvE profile-selection policy: which profile status
# is submittable, when the startup flow may select, and how the PvE mode lock
# redirects a Regular or PvpSeason request. Pure constexpr policy in
# module/auto_pve_policy.h -- portable for the same reason as the cases above:
# no Win32, no IL2CPP, no ImGui. The negative control for the policy decisions
# lives in run_auto_pve.py (--negative-control), which mutates the header and
# expects this same case to fail.
run_case auto_pve test_auto_pve.cpp

# action_ring_match pins exact-vs-proximity labelling on action_ring::format_match:
# a +0xC0 neighbour gch.release inside the 4 KB window must read match=proximity,
# never match=exact. Portable: action_ring.h is <atomic>/<cstdint>/<cstdio> only.
run_case action_ring_match test_action_ring_match.cpp

# cutscene_theater_policy pins which bank entries the AUTOMATIC raid-start intro
# may play: an entry bound to a scene HandlerStartCutscene trigger (Icebreaker_1
# on rally_point_cutscene) starts at its zone, not at boot. Portable: pure policy.
run_case cutscene_theater_policy test_cutscene_theater_policy.cpp

printf '\n'
if [ "$status" -eq 0 ]; then
  echo "harness: OK"
else
  echo "harness: FAILED"
fi

# The report runs even when a case failed, because a partial run still says which
# lines were reached -- but it cannot rescue the exit status.
if [ "$COVERAGE" = 1 ]; then
  emit_coverage_report || echo "coverage report FAILED -- see above" >&2
fi

exit "$status"
