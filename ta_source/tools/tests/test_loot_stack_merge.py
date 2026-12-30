"""Compile production loot loops with fake inventory and Unity boundaries."""

import re
import subprocess
import tempfile
import unittest
from pathlib import Path

from tools.tests.test_zone_site_expansion import find_cl, find_vcvars64, msvc_env

ROOT = Path(__file__).resolve().parents[2]
WORLD = ROOT / "TarkovAddons/module/impl/WorldModule.cpp"
WORLD_H = ROOT / "TarkovAddons/module/impl/WorldModule.h"
API = ROOT / "TarkovAddons/module/eft_api.h"


def strip_comments(text):
    return re.sub(r"//[^\n]*", "", re.sub(r"/\*.*?\*/", "", text, flags=re.S))


def block(text, anchor):
    start = text.index(anchor)
    opening = text.index("{", start)
    depth = 1
    end = opening + 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


PRELUDE = r'''
#include <Windows.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#define TA_ZONE_N(name) ((void)0)
#define IL2CPP_TYPE_CLASS 0x12
struct Il2CppType { int type; };
struct MethodInfo { const Il2CppType** parameters; };
struct Il2CppClass { const char* name = "GameWorld"; Il2CppClass* parent = nullptr; };
struct Il2CppImage {};
struct Il2CppObject {
    Il2CppClass* klass = nullptr;
    int count = 1;
    int maximum = 60;
    Il2CppObject* address = nullptr;
    Il2CppObject* item = nullptr;
    Il2CppObject* go = nullptr;
    bool active = true;
    bool valid = true;
    bool registered = true;
};
// Boundary fake: the production path freezes the thrown body here (kinematic, no
// gravity); the merge/fold accounting under test never observes that state.
namespace loot_physics { inline void freeze(Il2CppObject*) {} }
using set_active_fn = void (*)(Il2CppObject*, bool, const MethodInfo*);
static Il2CppClass klass, game_world_class;
static Il2CppImage image;
static Il2CppObject crate, ground;
static bool destroy_faults = false, registration_unreadable = false;
static bool partial = false, refuse_merge = false;
static int destroyed = 0, hidden = 0, go_reads = 0, merge_calls = 0;
static int operations = 0, budget = 100;
static const Il2CppType class_type{IL2CPP_TYPE_CLASS};
static const Il2CppType* destroy_parameters[] = {&class_type};
static const MethodInfo destroy_metadata{destroy_parameters};
static const MethodInfo plain_metadata{nullptr};
static void destroy_loot(Il2CppObject*, Il2CppObject* loot, const MethodInfo* mi) {
    if (mi != &destroy_metadata) RaiseException(0xE0424242, 0, 0, nullptr);
    ++destroyed;
    if (destroy_faults) RaiseException(0xE0424242, 0, 0, nullptr);
    loot->registered = false;
    if (loot->go) loot->go->active = false;
}
static void set_active(Il2CppObject* object, bool active, const MethodInfo* mi) {
    if (mi != &plain_metadata) RaiseException(0xE0424242, 0, 0, nullptr);
    object->active = active;
    ++hidden;
}
static bool list_contains(Il2CppObject*, Il2CppObject* loot, const MethodInfo*) {
    if (registration_unreadable) RaiseException(0xE0424242, 0, 0, nullptr);
    return loot->registered;
}
namespace il2utils {
Il2CppImage* resolve_image(const char*) { return &image; }
const Il2CppClass* resolve_class(Il2CppImage*, const char*, const char*) { return &klass; }
template<class Fn> Fn get_method(const Il2CppClass*, const char* name, int, bool, bool,
                                 const MethodInfo** mi = nullptr) {
    if (std::strcmp(name, "SetActive") == 0) {
        if (mi) *mi = &plain_metadata;
        return reinterpret_cast<Fn>(&set_active);
    }
    if (std::strcmp(name, "DestroyLoot") == 0) {
        if (mi) *mi = &destroy_metadata;
        return reinterpret_cast<Fn>(&destroy_loot);
    }
    if (std::strcmp(name, "Contains") == 0) {
        if (mi) *mi = &plain_metadata;
        return reinterpret_cast<Fn>(&list_contains);
    }
    return nullptr;
}
}
namespace unity {
struct vector3 {};
Il2CppObject* component_get_game_object(Il2CppObject* object) {
    ++go_reads;
    return object->go;
}
}
struct Il2CppObjectInstance {
    Il2CppObject* object;
    explicit Il2CppObjectInstance(Il2CppObject* value) : object(value) {}
    Il2CppObject* get_instance() const { return object; }
    template<class T> T get_field(const char* name) const {
        if (std::strcmp(name, "_item") == 0) return object->item;
        return object;
    }
};
namespace logger { void warn(const std::string&) {} void info(const std::string&) {} }
namespace eft_api {
enum class detach_result { refused, faulted, detached, already_detached };
bool is_il2cpp_object_likely_valid(Il2CppObject* item) { return item && item->valid; }
Il2CppObject* try_get_item_template(Il2CppObject* item) { return item; }
int try_get_item_stack_count(Il2CppObject* item) { return item ? item->count : 1; }
int try_get_item_stack_max(Il2CppObject* item) { return item ? item->maximum : 1; }
Il2CppObject* try_get_item_current_address(Il2CppObject* item) { return item->address; }
detach_result detach_item_from_owner(Il2CppObject* item, Il2CppObject** old = nullptr) {
    if (old) *old = item->address;
    item->address = nullptr;
    return detach_result::detached;
}
bool reattach_item_to_address(Il2CppObject* address, Il2CppObject* item) {
    item->address = address;
    return true;
}
int merge_item_into(Il2CppObject* target, Il2CppObject* source) {
    ++merge_calls;
    ++operations;
    if (refuse_merge) return 0;
    const int available = target->maximum - target->count;
    if (source->count <= 0 || available <= 0) return 0;
    if (source->count > available && !partial) return 0;
    const int transferred = source->count < available ? source->count : available;
    source->count -= transferred;
    target->count += transferred;
    if (!source->count) source->address = nullptr;
    return transferred;
}
}
__ENUM__
__STATS__;
__REAP__
static Il2CppObject thrown_shell;
int throw_item_guarded(Il2CppObject*, Il2CppObject*, Il2CppObject* item, unity::vector3,
                       Il2CppObject** loot_out = nullptr) {
    item->address = &ground;
    if (loot_out) *loot_out = &thrown_shell;
    return 1;
}
struct container_candidate { std::string template_id; Il2CppObject* item; };
using candidate = container_candidate;
container_loot_stats containers(std::vector<candidate>& candidates) {
    container_loot_stats st;
    Il2CppObjectInstance game_world_instance(&ground), main_player(&ground);
    const auto budget_left = [] { return operations < budget; };
    const auto next_ring_pos = [](const std::string&) { return unity::vector3{}; };
    const auto on_thrown = [](const std::string&, Il2CppObject*) {};
    __CONTAINER__
    return st;
}
struct loose_candidate { Il2CppObject* loot; std::string template_id; };
struct queue {
    enum class loot_batch_phase { merge_loose, place_loose, finish };
    loot_batch_phase loot_batch_phase_ = loot_batch_phase::merge_loose;
    std::vector<loose_candidate> loot_batch_items_;
    std::vector<uint8_t> loot_batch_merged_away_;
    size_t loot_batch_cursor_ = 0, loot_batch_group_cursor_ = 0, loot_batch_carrier_cursor_ = 0;
    int loot_batch_merged_ = 0, loot_tp_merged_shells_reaped_ = 0;
    int loot_batch_merge_refused_ = 0, loot_batch_merge_skipped_ = 0;
    int loot_batch_folded_ = 0, loot_batch_fold_refused_ = 0;
    int loot_tp_merged_reap_failures_[10] = {};
    int loot_batch_skipped_merged_ = 0, loot_batch_skipped_dead_ = 0, loot_batch_moved_ = 0;
    Il2CppObjectInstance game_world_instance{&ground};
    void step() {
        const auto budget_left = [] { return operations < budget; };
        const auto move_to_ring = [&](Il2CppObject*, const std::string&) { ++loot_batch_moved_; };
        __LOOSE__
        __PLACE__
    }
    __FOLD__
};
static int failures = 0;
static void check(bool okay, const char* name) {
    if (!okay) { ++failures; std::printf("FAIL %s\n", name); }
}
int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const std::string scenario = argv[1];
    Il2CppObject a, b, c, d, e, shell_a, shell_b, shell_c, shell_d, shell_e,
        go_a, go_b, go_c, go_d, go_e;
    a.address = b.address = c.address = d.address = e.address = &crate;
    shell_a.item = &a; shell_a.go = &go_a;
    shell_b.item = &b; shell_b.go = &go_b;
    shell_c.item = &c; shell_c.go = &go_c;
    shell_d.item = &d; shell_d.go = &go_d;
    shell_e.item = &e; shell_e.go = &go_e;
    if (scenario == "fallback" || scenario == "protected") {
        destroy_faults = true;
        bool go_resolved = false;
        Il2CppObject* go = safe_component_game_object(&shell_a, go_resolved);
        reap_outcome result{};
        reap_merged_shell(&ground, &shell_a, &a, go,
            scenario == "protected" ? &go_a : nullptr, result);
        if (scenario == "fallback") {
            check(result == reap_outcome::hidden && !go_a.active, "loose destruction failure hides shell");
            check(go_reads == 1, "fallback never re-reads torn-down component");
        } else {
            check(result == reap_outcome::guarded && go_a.active && destroyed == 0,
                "protected container stays intact");
        }
    } else if (scenario.starts_with("loose")) {
        queue q;
        a.count = 20; b.count = 40;
        q.loot_batch_items_ = {{&shell_a, "ammo"}, {&shell_b, "ammo"}};
        q.loot_batch_merged_away_ = {0, 0};
        if (scenario == "loose_partial" || scenario == "loose_overflow") a.count = 50;
        partial = scenario == "loose_partial";
        if (scenario == "loose_resume") {
            a.count = b.count = c.count = 10;
            q.loot_batch_items_.push_back({&shell_c, "ammo"});
            q.loot_batch_merged_away_.push_back(0);
            budget = 1;
        }
        if (scenario == "loose_no_go") shell_b.go = nullptr;
        if (scenario == "loose_refused") refuse_merge = true;
        if (scenario == "loose_dead_carrier") shell_a.valid = shell_b.valid = false;
        if (scenario == "loose_overflow_tail" || scenario == "loose_overflow_tail_resume") {
            a.count = 20; b.count = 40; c.count = 40; d.count = 20;
            q.loot_batch_items_ = {{&shell_a, "ammo"}, {&shell_b, "ammo"},
                                   {&shell_c, "ammo"}, {&shell_d, "ammo"}};
            q.loot_batch_merged_away_ = {0, 0, 0, 0};
        }
        if (scenario == "loose_overflow_tail_resume") budget = 2;
        q.step();
        if (scenario == "loose_resume") {
            check(q.loot_batch_group_cursor_ == 2 && a.count == 20 && c.count == 10,
                "budget stops after committed source");
            budget = 100;
            q.step();
            check(a.count == 30 && b.count == 0 && c.count == 0 && merge_calls == 2,
                "resumption does not replay merges");
            check(q.loot_batch_moved_ == 1 && q.loot_batch_merged_ == 2,
                "resumed queue places only surviving carrier");
        } else if (scenario == "loose_partial") {
            check(a.count == 60 && b.count == 30, "partial gain does not erase remainder");
            check(q.loot_batch_merged_ == 0 && go_b.active && q.loot_batch_moved_ == 2,
                "partial source stays visible and is placed");
            check(q.loot_batch_merge_refused_ == 1,
                "a half-transferred stack is reported as refused, not merged");
        } else if (scenario == "loose_overflow") {
            check(a.count == 50 && b.count == 40 && q.loot_batch_moved_ == 2,
                "overflow stays intact and both piles move");
            check(q.loot_batch_merge_refused_ == 1 && q.loot_batch_merge_skipped_ == 0,
                "an overflowing stack is counted as refused");
        } else if (scenario == "loose_no_go") {
            check(q.loot_batch_merge_skipped_ == 1 && q.loot_batch_merge_refused_ == 0,
                "a source with no identifiable shell is skipped, not merged");
            check(b.count == 40 && q.loot_batch_moved_ == 2,
                "a skipped source keeps its units and is placed");
        } else if (scenario == "loose_refused") {
            check(q.loot_batch_merge_refused_ == 1 && q.loot_batch_merge_skipped_ == 0,
                "a game-refused merge is counted, not silent");
            check(a.count == 20 && b.count == 40 && q.loot_batch_moved_ == 2,
                "a refused source keeps its units and is placed");
        } else if (scenario == "loose_dead_carrier") {
            check(q.loot_batch_merge_skipped_ == 2 && q.loot_batch_merge_refused_ == 0,
                "a dead carrier's whole group is counted as never attempted");
            check(q.loot_batch_moved_ == 0 && q.loot_batch_skipped_dead_ == 2,
                "a dead group is neither merged nor moved");
        } else if (scenario == "loose_overflow_tail") {
            check(a.count == 60 && b.count == 0 && c.count == 60 && d.count == 0,
                "a full carrier rotates so the overflow tail folds into one pile");
            check(q.loot_batch_merged_ == 2 && q.loot_batch_moved_ == 2,
                "two carriers survive and are placed; two sources absorbed");
            check(q.loot_batch_merge_refused_ == 1 && q.loot_batch_merge_skipped_ == 0,
                "the one capacity refusal is counted, nothing skipped");
            check(!go_b.active && !go_d.active && go_a.active && go_c.active,
                "only the two absorbed shells are reaped");
        } else if (scenario == "loose_overflow_tail_resume") {
            check(q.loot_batch_group_cursor_ == 3 && q.loot_batch_carrier_cursor_ == 2,
                "budget resumes on the rotated carrier, not the group head");
            check(a.count == 60 && b.count == 0 && c.count == 40 && d.count == 20,
                "the full carrier stopped; the overflow carrier keeps its units");
            budget = 100;
            q.step();
            check(a.count == 60 && b.count == 0 && c.count == 60 && d.count == 0,
                "resuming folds the tail into the rotated carrier");
            check(q.loot_batch_merged_ == 2 && q.loot_batch_moved_ == 2,
                "resumed queue places two surviving carriers");
            check(!go_b.active && !go_d.active && go_a.active && go_c.active,
                "only the two absorbed shells are reaped after resumption");
        } else {
            check(a.count == 60 && b.count == 0 && q.loot_batch_merged_ == 1,
                "full source is absorbed exactly once");
            check(!go_b.active && q.loot_batch_moved_ == 1,
                "exhausted source shell cannot remain interactable");
        }
    } else if (scenario.starts_with("fold")) {
        queue q;
        a.count = 20; b.count = 20; c.count = 30;
        q.loot_batch_items_ = {{&shell_a, "ammo"}, {&shell_b, "ammo"}};
        q.loot_batch_merged_away_ = {0, 0};
        std::vector<loose_candidate> thrown = {{&shell_c, "ammo"}};
        if (scenario == "fold_second_pile") a.count = a.maximum = 60;
        if (scenario == "fold_refused" || scenario == "fold_rotates_refused"
            || scenario == "fold_rotates_chain") {
            a.count = a.maximum = 60;
            b.count = b.maximum = 60;
        }
        if (scenario == "fold_rotates_refused") {
            c.count = 30; d.count = 20;
            thrown.push_back({&shell_d, "ammo"});
        }
        if (scenario == "fold_rotates_chain") {
            c.count = 30; d.count = 40; e.count = 20;
            thrown.push_back({&shell_d, "ammo"});
            thrown.push_back({&shell_e, "ammo"});
        }
        if (scenario == "fold_thrown_only") {
            c.count = 20; d.count = 30;
            thrown.push_back({&shell_d, "ammo"});
            q.loot_batch_items_.clear();
            q.loot_batch_merged_away_.clear();
        }
        if (scenario == "fold_merged_away") {
            a.count = 0;
            q.loot_batch_merged_away_[0] = 1;
        }
        if (scenario == "fold_nonstackable") {
            // A "rifle" pile (max 1) beside an "ammo" stack (max 60), in ONE call, so
            // the test separates "this template cannot stack" from "the fold is dead":
            // the ammo pile must still fold while the rifle pile is never offered.
            d.count = d.maximum = 1;
            e.count = e.maximum = 1;
            q.loot_batch_items_ = {{&shell_a, "ammo"}, {&shell_b, "ammo"}, {&shell_d, "rifle"}};
            q.loot_batch_merged_away_ = {0, 0, 0};
            thrown.push_back({&shell_e, "rifle"});
        }
        if (scenario == "fold_no_shell") shell_c.go = nullptr;
        if (scenario == "fold_no_ground") thrown[0].template_id = "rifle";
        q.fold_thrown_piles(&ground, thrown);
        if (scenario == "fold_second_pile") {
            check(a.count == 60 && b.count == 50 && c.count == 0,
                "a full pile in front of a roomy one does not stop the fold");
            check(q.loot_batch_folded_ == 1 && q.loot_batch_fold_refused_ == 0,
                "the fold is counted once, against no refusal");
        } else if (scenario == "fold_refused") {
            check(a.count == 60 && b.count == 60 && c.count == 30 && go_c.active,
                "a refused fold keeps every unit and the shell alive");
            check(q.loot_batch_folded_ == 0 && q.loot_batch_fold_refused_ == 1,
                "a refused fold is counted, not silent");
        } else if (scenario == "fold_merged_away") {
            check(a.count == 0 && b.count == 50 && c.count == 0,
                "an absorbed shell is not used as a fold target");
            check(q.loot_batch_folded_ == 1, "the fold lands in the surviving pile");
        } else if (scenario == "fold_rotates_refused") {
            check(c.count == 50 && d.count == 0 && !go_d.active && go_c.active,
                "a pile no ground pile could take becomes the next fold carrier");
            check(q.loot_batch_folded_ == 1 && q.loot_batch_fold_refused_ == 1,
                "only the pile left holding its units is reported as refused");
        } else if (scenario == "fold_rotates_chain") {
            check(c.count == 30 && d.count == 60 && e.count == 0,
                "the newest carrier is taken only while it has room");
            check(!go_e.active && go_c.active && go_d.active,
                "only the pile that folded is reaped; both carriers stay in the world");
            check(q.loot_batch_folded_ == 1 && q.loot_batch_fold_refused_ == 2,
                "two carriers survive, so two refusals and one fold");
        } else if (scenario == "fold_thrown_only") {
            check(c.count == 50 && d.count == 0 && !go_d.active && go_c.active,
                "with nothing lying on the ground, thrown piles still fold into each other");
            check(q.loot_batch_folded_ == 1 && q.loot_batch_fold_refused_ == 0,
                "the first pile of a template is a carrier, not a refusal");
        } else if (scenario == "fold_nonstackable") {
            check(a.count == 50 && c.count == 0 && !go_c.active,
                "the stackable pile still folds in the same pass");
            check(merge_calls == 1 && q.loot_batch_fold_refused_ == 0,
                "a template that does not stack is never offered to the game's Merge, "
                "and is not reported as a refusal");
            check(d.count == 1 && e.count == 1 && go_e.active,
                "every non-stackable pile keeps its unit and stays in the world");
        } else if (scenario == "fold_no_shell") {
            check(c.count == 30 && go_c.active && q.loot_batch_merge_skipped_ == 1,
                "a pile with no resolvable shell is skipped before any merge");
            check(q.loot_batch_folded_ == 0 && merge_calls == 0,
                "a skipped pile never reaches the game's Merge");
        } else if (scenario == "fold_no_ground") {
            check(c.count == 30 && merge_calls == 0 && q.loot_batch_folded_ == 0,
                "a template with no ground pile has nothing to fold into");
            check(q.loot_batch_merge_skipped_ == 0 && q.loot_batch_fold_refused_ == 0,
                "a lone pile is neither skipped nor refused");
        } else {
            check(a.count == 50 && c.count == 0 && !go_c.active,
                "a thrown pile is folded into a ground pile and its shell hidden");
            check(q.loot_batch_folded_ == 1 && q.loot_tp_merged_shells_reaped_ == 1,
                "the fold and its reap are counted");
            check(merge_calls == 1 && q.loot_batch_fold_refused_ == 0,
                "one merge, no refusal");
        }
    } else {
        a.count = 20; b.count = 40;
        std::vector<candidate> items = {{"ammo", &a}, {"ammo", &b}};
        if (scenario == "container_overflow") a.count = 50;
        if (scenario == "container_refused") refuse_merge = true;
        if (scenario == "container_nonstackable") {
            a.count = b.count = a.maximum = b.maximum = 1;
        }
        if (scenario == "container_budget") {
            a.count = b.count = c.count = 10;
            items.push_back({"ammo", &c});
            budget = 1;
        }
        const auto stats = containers(items);
        if (scenario == "container_budget") {
            check(a.count == 20 && b.count == 0 && c.count == 10 && c.address == &crate,
                "budget leaves unvisited source owned with all units conserved");
            check(stats.timed_out && stats.merge_groups_cut == 1 && stats.merge_cut_pending_extras == 1,
                "budget reports exact unconsumed tail");
        } else if (scenario == "container_overflow") {
            check(a.count == 50 && b.count == 40 && stats.thrown == 2,
                "container overflow becomes another ground carrier");
            check(a.address == &ground && b.address == &ground,
                "overflow does not stay stranded in container");
        } else if (scenario == "container_refused") {
            check(a.count == 20 && b.count == 40 && stats.thrown == 2,
                "refused merge preserves source and throws it individually");
        } else if (scenario == "container_nonstackable") {
            check(stats.thrown == 2 && a.count == 1 && b.count == 1,
                "nonstackable siblings move individually");
        } else {
            check(a.count == 60 && b.count == 0 && stats.thrown == 1 && stats.merge_absorbed == 1,
                "container full merge conserves all units");
            check(b.address == nullptr && a.address == &ground,
                "full source is removed from original owner");
        }
    }
    return failures ? 1 : 0;
}
'''


def compile_probe(world=None):
    source = strip_comments(WORLD.read_text(encoding="utf-8-sig") if world is None else world)
    header = strip_comments(WORLD_H.read_text(encoding="utf-8-sig"))
    reap = "\n".join(block(source, anchor) for anchor in (
        "static bool loot_shell_is_registered(", "static set_active_fn resolve_set_active(",
        "static void reap_merged_shell_call(", "inline bool guarded_set_active(",
        "static void reap_merged_shell(", "inline Il2CppObject* safe_component_game_object("))
    cpp = PRELUDE.replace("__ENUM__", block(header, "enum class reap_outcome") + ";")
    cpp = cpp.replace("__STATS__", block(header, "struct container_loot_stats"))
    cpp = cpp.replace("__REAP__", reap)
    cpp = cpp.replace("__CONTAINER__", block(source, "for (size_t i = 0; i < candidates.size();)"))
    cpp = cpp.replace("__LOOSE__", block(source, "if (loot_batch_phase_ == loot_batch_phase::merge_loose)"))
    cpp = cpp.replace("__PLACE__", block(source, "if (loot_batch_phase_ == loot_batch_phase::place_loose)"))
    fold = block(source, "void WorldModule::fold_thrown_piles(")
    fold = re.sub(r"void WorldModule::fold_thrown_piles\([^)]*\)",
                  "void fold_thrown_piles(Il2CppObject* game_world, "
                  "const std::vector<loose_candidate>& thrown_piles)", fold, count=1)
    fold = fold.replace("loot_batch_entry", "loose_candidate")
    cpp = cpp.replace("__FOLD__", fold)
    return compile_cpp(cpp)


def compile_cpp(cpp):
    vcvars = find_vcvars64()
    if not vcvars:
        raise unittest.SkipTest("MSVC toolchain unavailable")
    env = msvc_env(vcvars)
    output = ROOT / "build/loot_merge_tests"
    output.mkdir(exist_ok=True)
    tmp = tempfile.TemporaryDirectory(prefix="probe-", dir=output)
    directory = Path(tmp.name)
    driver = directory / "probe.cpp"
    exe = directory / "probe.exe"
    driver.write_text(cpp, encoding="utf-8")
    result = subprocess.run(
        [find_cl(env), "/nologo", "/EHsc", "/std:c++20", "/W3", f"/Fe:{exe}",
         f"/Fo{directory / 'probe.obj'}", str(driver)],
        cwd=directory, env=env, capture_output=True, text=True, timeout=120)
    if result.returncode:
        tmp.cleanup()
        raise AssertionError(result.stdout + result.stderr)
    return tmp, exe


class TestLootStackMerge(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp, cls.exe = compile_probe()
        cls.addClassCleanup(cls.tmp.cleanup)

    def run_case(self, scenario, exe=None):
        result = subprocess.run([str(exe or self.exe), scenario],
                                capture_output=True, text=True, timeout=15)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_null_protection_allows_destruction_fallback(self):
        self.run_case("fallback")

    def test_protected_game_object_is_never_destroyed(self):
        self.run_case("protected")

    def test_loose_full_merge_reaps_only_exhausted_source(self):
        self.run_case("loose_full")

    def test_loose_partial_gain_keeps_remainder(self):
        self.run_case("loose_partial")

    def test_loose_overflow_preserves_both_piles(self):
        self.run_case("loose_overflow")

    def test_loose_budget_resumes_without_replaying_merge(self):
        self.run_case("loose_resume")

    def test_loose_missing_game_object_is_counted_not_merged(self):
        self.run_case("loose_no_go")

    def test_loose_game_refusal_is_counted_not_silent(self):
        self.run_case("loose_refused")

    def test_loose_dead_carrier_group_is_counted_as_skipped(self):
        self.run_case("loose_dead_carrier")

    def test_loose_full_carrier_rotates_to_fold_the_tail(self):
        self.run_case("loose_overflow_tail")

    def test_loose_carrier_rotation_survives_budget_resumption(self):
        self.run_case("loose_overflow_tail_resume")

    def test_thrown_pile_folds_into_ground_pile(self):
        self.run_case("fold_full")

    def test_fold_skips_a_full_pile_and_uses_the_next(self):
        self.run_case("fold_second_pile")

    def test_fold_refusal_keeps_both_piles(self):
        self.run_case("fold_refused")

    def test_fold_rotation_uses_a_refused_pile_as_the_next_carrier(self):
        self.run_case("fold_rotates_refused")

    def test_fold_rotation_prefers_the_newest_carrier_with_room(self):
        self.run_case("fold_rotates_chain")

    def test_fold_folds_thrown_piles_with_no_ground_pile_at_all(self):
        self.run_case("fold_thrown_only")

    def test_fold_never_targets_an_absorbed_shell(self):
        self.run_case("fold_merged_away")

    def test_fold_without_a_shell_is_skipped_before_merging(self):
        self.run_case("fold_no_shell")

    def test_fold_skips_a_template_that_does_not_stack(self):
        self.run_case("fold_nonstackable")

    def test_fold_with_no_ground_pile_does_nothing(self):
        self.run_case("fold_no_ground")

    def test_container_overflow_becomes_another_carrier(self):
        self.run_case("container_overflow")

    def test_container_full_merge_conserves_count_and_owner(self):
        self.run_case("container_full")

    def test_container_refusal_preserves_and_places_source(self):
        self.run_case("container_refused")

    def test_container_budget_reports_exact_remaining_tail(self):
        self.run_case("container_budget")

    def test_nonstackable_siblings_are_placed_individually(self):
        self.run_case("container_nonstackable")


API_PROBE = r'''
#include <Windows.h>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
struct Il2CppClass { const char* name; Il2CppClass* parent = nullptr; };
struct Il2CppImage {};
struct Il2CppObject {
    Il2CppClass* klass;
    int count = 1, maximum = 60;
    Il2CppObject* address = nullptr;
    Il2CppObject* owner = nullptr;
};
struct MethodInfo {};
static Il2CppClass item_class{"Item"}, owner_class{"ItemController"},
    manipulator_class{"ItemManipulator"}, result_class{"MergeResult"};
static Il2CppImage image;
static MethodInfo metadata;
static Il2CppObject owner{&owner_class}, address{&owner_class},
    planned{&result_class}, actual{&result_class}, error{&result_class};
struct native_result { Il2CppObject* value; Il2CppObject* error; };
static int adds = 0, executions = 0, rollbacks = 0, pending_transfer = 0;
static bool refuse_plan = false, refuse_execution = false, empty_result = false,
    begin_changes_count = false, faults = false, half_execution = false;
static std::vector<int> lifecycle;
static Il2CppObject* target_for_event;
static Il2CppObject* get_owner(Il2CppObject* source, const MethodInfo* mi) {
    if (mi != &metadata) RaiseException(0xE0424242, 0, 0, nullptr);
    return source->owner;
}
static native_result* add(native_result* out, Il2CppObject* where, Il2CppObject* source,
    bool simulate, const MethodInfo*) {
    ++adds;
    if (!simulate) source->address = where;
    *out = {&actual, nullptr};
    return out;
}
static native_result* merge(native_result* out, Il2CppObject* source, Il2CppObject* target,
    Il2CppObject* controller, bool simulate, const MethodInfo* mi) {
    if (controller != source->owner || mi != &metadata) {
        *out = {nullptr, &error}; return out;
    }
    lifecycle.push_back(simulate ? 10 : 20);
    if (faults) RaiseException(0xE0424242, 0, 0, nullptr);
    if ((simulate && refuse_plan) || (!simulate && refuse_execution)) {
        *out = {nullptr, &error}; return out;
    }
    if (empty_result) { *out = {nullptr, nullptr}; return out; }
    if (!simulate) {
        ++executions;
        target->count += source->count;
        if (half_execution) {
            pending_transfer = source->count;
        } else {
            source->count = 0;
            source->address = nullptr;
        }
    }
    *out = {simulate ? &planned : &actual, nullptr};
    return out;
}
static void roll_back(Il2CppObject* result, const MethodInfo* mi) {
    if (mi != &metadata || result != &actual) RaiseException(0xE0424242, 0, 0, nullptr);
    ++rollbacks;
    target_for_event->count -= pending_transfer;
    pending_transfer = 0;
}
static void raise_events(Il2CppObject* result, Il2CppObject* controller, int status,
    const MethodInfo* mi) {
    if (mi != &metadata || controller != &owner) RaiseException(0xE0424242, 0, 0, nullptr);
    if (status == 0 && result != &planned) RaiseException(0xE0424242, 0, 0, nullptr);
    if (status == 1 && result != &actual) RaiseException(0xE0424242, 0, 0, nullptr);
    if (status == 2 && result != &planned && result != &actual)
        RaiseException(0xE0424242, 0, 0, nullptr);
    lifecycle.push_back(status);
    if (status == 0 && begin_changes_count) ++target_for_event->count;
}
namespace il2utils {
Il2CppImage* resolve_image(const char*) { return &image; }
const Il2CppClass* resolve_class(Il2CppImage*, const char*, const char* name) {
    if (std::strcmp(name, "Item") == 0) return &item_class;
    if (std::strcmp(name, "ItemController") == 0) return &owner_class;
    if (std::strcmp(name, "MergeResult") == 0) return &result_class;
    return &manipulator_class;
}
template<class Fn> Fn get_method(const Il2CppClass*, const char* name, int, bool, bool,
    const MethodInfo** mi = nullptr) {
    if (mi) *mi = &metadata;
    void* pointer = nullptr;
    if (std::strcmp(name, "Add") == 0) pointer = reinterpret_cast<void*>(&add);
    if (std::strcmp(name, "Merge") == 0) pointer = reinterpret_cast<void*>(&merge);
    if (std::strcmp(name, "get_Owner") == 0) pointer = reinterpret_cast<void*>(&get_owner);
    if (std::strcmp(name, "RaiseEvents") == 0) pointer = reinterpret_cast<void*>(&raise_events);
    if (std::strcmp(name, "RollBack") == 0) pointer = reinterpret_cast<void*>(&roll_back);
    return reinterpret_cast<Fn>(pointer);
}
}
namespace eft_api {
bool is_il2cpp_object_likely_valid(Il2CppObject* object) { return object != nullptr; }
int try_get_item_stack_count(Il2CppObject* item) { return item->count; }
int try_get_item_stack_max(Il2CppObject* item) { return item->maximum; }
Il2CppObject* try_get_item_current_address(Il2CppObject* item) { return item->address; }
__API__
}
static int failures = 0;
static void check(bool good, const char* name) {
    if (!good) { ++failures; std::printf("FAIL %s\n", name); }
}
int main(int argc, char** argv) {
    if (argc != 2) return 2;
    std::string scenario = argv[1];
    Il2CppObject target{&item_class}, source{&item_class};
    target.count = 20; source.count = 40;
    target.owner = source.owner = &owner;
    target.address = source.address = &address;
    target_for_event = &target;
    if (scenario == "overflow") target.count = 50;
    if (scenario == "wide") {
        target.maximum = INT_MAX; target.count = INT_MAX - 5; source.count = 10;
    }
    if (scenario == "plan_refused") refuse_plan = true;
    if (scenario == "execute_refused") refuse_execution = true;
    if (scenario == "empty_result") empty_result = true;
    if (scenario == "changed_at_begin") begin_changes_count = true;
    if (scenario == "fault") faults = true;
    if (scenario == "no_owner") source.owner = nullptr;
    if (scenario == "zero") source.count = 0;
    if (scenario == "half_execution") half_execution = true;
    const int before = target.count, original = source.count;
    const int transferred = eft_api::merge_item_into(&target, &source);
    check(adds == 0, "stack merge never calls ItemAddress.Add");
    if (scenario == "full") {
        check(transferred == 40 && target.count == 60 && source.count == 0
            && !source.address, "game merge consumes source and conserves units");
        check(executions == 1 && lifecycle == std::vector<int>{10, 0, 20, 1},
            "simulate then Begin then execute once then Succeed on actual result");
    } else {
        check(transferred == 0 && source.count == original && source.address == &address,
            "failed or oversized source remains owned and unchanged");
        check(target.count == before + (begin_changes_count ? 1 : 0),
            "refused merge does not change carrier");
        if (scenario == "execute_refused")
            check(lifecycle == std::vector<int>{10, 0, 20, 2}, "failed execution closes Begin");
        if (scenario == "changed_at_begin")
            check(lifecycle == std::vector<int>{10, 0, 2} && executions == 0,
                "reentrant change cancels before mutation");
        if (scenario == "half_execution")
            check(rollbacks == 1 && lifecycle == std::vector<int>{10, 0, 20, 2},
                "half-applied merge is rolled back rather than duplicated");
    }
    return failures ? 1 : 0;
}
'''


def compile_api_probe(api=None):
    source = strip_comments(API.read_text(encoding="utf-8-sig") if api is None else api)
    if "inline int stack_merge_call(" in source:
        names = ("inline int stack_merge_call(", "inline int stack_merge_guarded(")
    else:
        names = ("inline bool merge_item_call(", "inline bool merge_item_guarded(")
    helpers = "\n".join(block(source, name) for name in names)
    if "struct item_operation_result" in source:
        helpers = block(source, "struct item_operation_result") + ";\n" + helpers
    public = block(source, "inline int merge_item_into(")
    definitions = "namespace detail {\n" + helpers + "\n}\n" + public
    return compile_cpp(API_PROBE.replace("__API__", definitions))


class TestGameStackMergeApi(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp, cls.exe = compile_api_probe()
        cls.addClassCleanup(cls.tmp.cleanup)

    def test_game_operation_and_lifecycle(self):
        result = subprocess.run([str(self.exe), "full"], capture_output=True, text=True, timeout=15)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_failures_capacity_and_reentrant_changes_preserve_source(self):
        for scenario in ("overflow", "wide", "plan_refused", "execute_refused", "empty_result",
                         "changed_at_begin", "fault", "no_owner", "zero", "half_execution"):
            with self.subTest(scenario=scenario):
                result = subprocess.run([str(self.exe), scenario], capture_output=True,
                                        text=True, timeout=15)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
