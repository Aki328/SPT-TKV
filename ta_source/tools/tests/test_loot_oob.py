"""Honeypot loot diagnostic: the playable-bounds + inside-geometry probes.

The GameDump proves a pickup-validation anti-cheat exists --
LootItem.PerformPickUpValidation plus GameWorld.ItemTooFarError /
ItemOwnerCandidateWallHackError -- but the check itself is server-side and the
honeypot designation is POSITIONAL (the flag defaults true for every item, and
the error types are never constructed in the client IL). So the only client
signal is where the item is, and two properties make a position illegitimate:

  outside map bounds: outside GlobalColliderBoundsZone's BoxCollider, the box
                      bounding the map's colliders -- the "noclip teleport
                      blocks / bounces the player" case.
  inside geometry:    INSIDE solid loot-obstruction geometry, so nobody can
                      stand or reach there -- the "buried in a wall to catch a
                      reach cheat" case. NOT covered by the bounds box: an item
                      buried in a wall is still well inside the map.

Both are static per raid and independent of where the player stands.

THREE REGRESSIONS THIS FILE PINS, each measured in a raid:

  1. The signed-LayerMask sentinel. `static int mask = -1` guarded `mask < 0`:
     the resolved masks have bit 31 set, so they are negative as int32 and the
     guard rejected every real mask. Build 6AF5EC5E scanned 399,432 items over
     three raids and cast ZERO rays. Masks are now latched with a separate bool.
  2. The 1 cm "inside" epsilon. Collider.ClosestPoint returns the INPUT POINT
     ITSELF when the point is inside, and a surface point otherwise. A distance
     threshold cannot separate "resting on" from "buried in" -- it logged 118,992
     hits over 243 ordinary templates. The test is now bit-exact equality.
  3. The wrong oracle. GameWorld.BorderZones is NULL on Labs (14 arming attempts,
     all zones=0, zero probes across 12 raids): BorderZone is the "walked off the
     outdoor map edge" trigger and Labs is a sealed indoor map.

The probe is gated behind logger::debug_enabled() in the loose-loot scan (so the
default build pays nothing), and once per item per raid via
ItemCacheData::honeypot_checked.

Text checks run against COMMENT-STRIPPED source -- a checker that can pass on a
comment is not a checker -- and each is negative-controlled by mutating a copy
into the shape the check exists to catch.
"""

import unittest
from pathlib import Path

try:
    from tools.tests.test_loot_teleport_ghost_gate import function_body, strip_comments
except ImportError:  # pytest may put tools/tests on sys.path instead
    from test_loot_teleport_ghost_gate import function_body, strip_comments

ROOT = Path(__file__).resolve().parents[2]
WORLD_CPP = ROOT / "TarkovAddons" / "module" / "impl" / "WorldModule.cpp"
WORLD_H = ROOT / "TarkovAddons" / "module" / "impl" / "WorldModule.h"
ESP_CPP = ROOT / "TarkovAddons" / "module" / "impl" / "EspModule.cpp"
BOUNDS_H = ROOT / "TarkovAddons" / "module" / "playable_bounds.h"

BUILD_SIG = "inline void build() {"
OUTSIDE_SIG = "inline bool outside_map(const unity::vector3& pos) {"
INSIDE_SIG = "inline bool inside_geometry(const unity::vector3& pos, const char** hit_collider) {"
VERDICT_SIG = "inline bool unreachable(const unity::vector3& pos, std::string& why) {"
RESET_SIG = "inline void reset() {"
MASK_SIG = "inline void resolve_obstruction_mask() {"
BOUNDS_MI_SIG = "inline const MethodInfo* get_bounds_method() {"
OVERLAP_MI_SIG = "inline const MethodInfo* overlap_sphere_method() {"
CLOSEST_MI_SIG = "inline const MethodInfo* closest_point_method() {"
GROUND_SCAN_SIG = "void EspModule::gameworld_update("
CLEAR_SIG = "void EspModule::clear_runtime_cache()"

ORACLE = '"GlobalColliderBoundsZone"'
BOX_FIELD = 'get_field<Il2CppObject*>("BoxCollider")'
SCENE_WALK = "scene_search::find_objects(type, false, GetTickCount64(), 60000)"
SRET_SIG = "using get_bounds_fn = void (*)(unity::bounds*, Il2CppObject*, const MethodInfo*);"
EXTENTS_GUARD = ("if (b.m_v_extents.x <= 0.f || b.m_v_extents.y <= 0.f "
                 "|| b.m_v_extents.z <= 0.f) continue;")
MASK_BOOL_GATE = "if (!g_mask_ready) return false;"
MASK_LATCH = "g_mask_ready = true;"
EXACT_EQUALITY = "if (nearest.x != pos.x || nearest.y != pos.y || nearest.z != pos.z) continue;"
NO_BOUNDS_GATE = "if (!g_has_bounds) return false;"
UNARMED_GATE = "if (!g_built) return false;"
CLOSEST_COUNTER = "++g_closest_calls;"
CLOSEST_CALL = "closest(&nearest, collider, &pos, closest_mi)"
VALIDITY_RECHECK = "if (!eft_api::is_il2cpp_object_likely_valid(collider)) continue;"
ARRAY_RANGE = "eft_api::il2cpp_array_range<Il2CppObject*>(colliders)"
COUNTER_THEN_CALL = ("++g_closest_calls;\n"
                     "        unity::vector3 nearest{};\n"
                     "        closest(&nearest, collider, &pos, closest_mi);")
CALL_THEN_COUNTER = ("unity::vector3 nearest{};\n"
                     "        closest(&nearest, collider, &pos, closest_mi);\n"
                     "        ++g_closest_calls;")

GATE_CALL_ANCHOR = ("                    if (logger::debug_enabled())\n"
                    "                    {\n"
                    "                        playable_bounds::build();")
ARMED_LOG = "loot-oob: scan armed (bounds={}, ready={})"
ARMED_ARGS = "playable_bounds::has_bounds()"
DEDUP_GATE = "if (!item_entry.honeypot_checked)"
DEDUP_SET = "item_entry.honeypot_checked = true;"
SCANNED_COUNTER = "++loot_oob_scanned_;"
PROBE_CALL = "if (playable_bounds::unreachable(pos, oob_why))"
DONE_LOG = "loot-oob: raid scan done: {} item(s) checked, {} closest-point probe(s), "
DONE_ARGS = "playable_bounds::closest_calls()"
RESET_CALL = "playable_bounds::reset();"

DEAD_SYMBOLS = ("check_loot_out_of_bounds", "loot_oob_flag", "loot_oob_suffix",
                "loot_oob_ground_mask", "position_has_ground_below",
                "position_is_wall_hacked", "g_ground_mask", "g_los_mask")


def build_uses_the_bounds_box(src):
    body = function_body(src, BUILD_SIG)
    return (ORACLE in body and BOX_FIELD in body and SCENE_WALK in body
            and EXTENTS_GUARD in body)


def bounds_call_uses_the_measured_sret(src):
    return SRET_SIG in src


def mask_is_latched_with_a_bool_not_a_sign_test(src):
    body = function_body(src, MASK_SIG)
    return (MASK_LATCH in body
            and "g_obstruction_mask < 0" not in src
            and "g_obstruction_mask >= 0" not in src
            and MASK_BOOL_GATE in function_body(src, INSIDE_SIG))


def inside_test_is_exact_equality(src):
    body = function_body(src, INSIDE_SIG)
    return EXACT_EQUALITY in body and "eps" not in body


def resolvers_gate_their_signatures(src):
    gates = {
        BOUNDS_MI_SIG: ("m->return_type->type != IL2CPP_TYPE_VALUETYPE", "m->parameters_count != 0"),
        OVERLAP_MI_SIG: ("m->return_type->type != IL2CPP_TYPE_SZARRAY", "m->parameters_count != 3"),
        CLOSEST_MI_SIG: ("m->return_type->type != IL2CPP_TYPE_VALUETYPE", "m->parameters_count != 1"),
    }
    for sig, wanted in gates.items():
        body = function_body(src, sig)
        if "!m->methodPointer" not in body:
            return False
        if not all(g in body for g in wanted):
            return False
    return True


def probes_refuse_when_unarmed(src):
    return (UNARMED_GATE in function_body(src, VERDICT_SIG)
            and NO_BOUNDS_GATE in function_body(src, OUTSIDE_SIG))


def inside_probe_counts_before_calling(src):
    body = function_body(src, INSIDE_SIG)
    count = body.find(CLOSEST_COUNTER)
    call = body.find(CLOSEST_CALL)
    return (count >= 0 and call > count
            and VALIDITY_RECHECK in body and ARRAY_RANGE in body
            and "->data" not in body)


def reset_drops_the_bounds(src):
    body = function_body(src, RESET_SIG)
    return ("g_map_bounds = unity::bounds{};" in body
            and "g_built = false;" in body and "g_has_bounds = false;" in body)


def scan_gates_builds_and_dedups(src):
    body = function_body(src, GROUND_SCAN_SIG)
    return (GATE_CALL_ANCHOR in body
            and ARMED_LOG in body and ARMED_ARGS in body
            and DEDUP_GATE in body and DEDUP_SET in body
            and SCANNED_COUNTER in body and PROBE_CALL in body)


def raid_end_reports_the_split_and_resets(src):
    body = function_body(src, CLEAR_SIG)
    done = body.find(DONE_LOG)
    return done >= 0 and DONE_ARGS in body and body.find(RESET_CALL) > done


def old_probes_are_gone(world_cpp, world_h):
    return not any(sym in world_cpp or sym in world_h for sym in DEAD_SYMBOLS)


class TestPlayableBounds(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.bounds = strip_comments(BOUNDS_H.read_text(encoding="utf-8-sig"))
        cls.world_cpp = strip_comments(WORLD_CPP.read_text(encoding="utf-8-sig"))
        cls.world_h = strip_comments(WORLD_H.read_text(encoding="utf-8-sig"))
        cls.esp = strip_comments(ESP_CPP.read_text(encoding="utf-8-sig"))

    def mutate_body(self, src, sig, old, new):
        """Replace inside one function body, and prove the anchor was there."""
        body = function_body(src, sig)
        self.assertIn(old, body, "the negative control's anchor moved")
        mutated = src.replace(body, body.replace(old, new, 1), 1)
        self.assertNotEqual(mutated, src, "the negative control changed nothing")
        return mutated

    def test_build_uses_the_maps_bounds_box(self):
        self.assertTrue(
            build_uses_the_bounds_box(self.bounds),
            "build no longer reads GlobalColliderBoundsZone.BoxCollider through "
            "the shared scene walk, or dropped the zero-extents guard. "
            "GameWorld.BorderZones is NULL on Labs -- that oracle never armed "
            "once in 12 raids. A zero-extents box would put every item outside.")

        # NEGATIVE CONTROL: back to the oracle that measured null on Labs.
        mutated = self.mutate_body(self.bounds, BUILD_SIG, ORACLE, '"BorderZone"')
        self.assertFalse(build_uses_the_bounds_box(mutated))

        # NEGATIVE CONTROL: the zero-extents guard removed.
        mutated = self.mutate_body(self.bounds, BUILD_SIG, EXTENTS_GUARD, "")
        self.assertFalse(build_uses_the_bounds_box(mutated))

        # NEGATIVE CONTROL: the shared scene walk replaced by a private one.
        mutated = self.mutate_body(self.bounds, BUILD_SIG, SCENE_WALK, "find_objects_privately(type)")
        self.assertFalse(build_uses_the_bounds_box(mutated))

    def test_bounds_call_uses_the_measured_sret(self):
        self.assertTrue(
            bounds_call_uses_the_measured_sret(self.bounds),
            "the Collider.get_bounds signature is no longer the explicit "
            "hidden-result-buffer form measured in teleport_area_game.h. A "
            "value-type return receives the buffer in RCX and this in RDX; "
            "getting this wrong writes the Bounds into the collider object.")

        # NEGATIVE CONTROL: collapsed to a pointer-return shape.
        mutated = self.bounds.replace(
            SRET_SIG, "using get_bounds_fn = unity::bounds* (*)(Il2CppObject*, const MethodInfo*);", 1)
        self.assertNotEqual(mutated, self.bounds, "the negative control's anchor moved")
        self.assertFalse(bounds_call_uses_the_measured_sret(mutated))

    def test_mask_is_latched_with_a_bool_not_a_sign_test(self):
        self.assertTrue(
            mask_is_latched_with_a_bool_not_a_sign_test(self.bounds),
            "the obstruction mask is guarded by a sign test again, or its bool "
            "latch is gone. A LayerMask with bit 31 set is NEGATIVE as int32: "
            "that sentinel rejected the correctly resolved mask and made build "
            "6AF5EC5E cast zero rays across 399,432 items.")

        # NEGATIVE CONTROL: the bool latch replaced by the old sign test.
        mutated = self.bounds.replace(MASK_BOOL_GATE, "if (g_obstruction_mask < 0) return false;", 1)
        self.assertNotEqual(mutated, self.bounds, "the negative control's anchor moved")
        self.assertFalse(mask_is_latched_with_a_bool_not_a_sign_test(mutated))

        # NEGATIVE CONTROL: the latch never set, so the mask never becomes usable.
        mutated = self.mutate_body(self.bounds, MASK_SIG, MASK_LATCH, "")
        self.assertFalse(mask_is_latched_with_a_bool_not_a_sign_test(mutated))

    def test_inside_test_is_exact_equality(self):
        self.assertTrue(
            inside_test_is_exact_equality(self.bounds),
            "the inside-geometry test is no longer bit-exact equality, or an "
            "epsilon came back. ClosestPoint returns the input point ITSELF when "
            "the point is inside; a distance threshold cannot separate 'resting "
            "on a surface' from 'buried in it' and logged 118,992 false hits.")

        # NEGATIVE CONTROL: the 1 cm epsilon restored.
        mutated = self.mutate_body(
            self.bounds, INSIDE_SIG, EXACT_EQUALITY,
            "const float dx = nearest.x - pos.x, dy = nearest.y - pos.y, dz = nearest.z - pos.z;\n"
            "        if (dx * dx + dy * dy + dz * dz > 1e-4f) continue;")
        self.assertFalse(inside_test_is_exact_equality(mutated))

    def test_resolvers_gate_their_signatures(self):
        self.assertTrue(
            resolvers_gate_their_signatures(self.bounds),
            "get_bounds / OverlapSphere / ClosestPoint no longer gate return "
            "type, parameter count and a non-null methodPointer before the call "
            "cast. The name is not the type (docs/IL2CPP_NAME_RESOLUTION.md); "
            "a wrong overload reached through the cast is the 2026-11-07 crash.")

        for sig, gate in ((BOUNDS_MI_SIG, "m->parameters_count != 0"),
                          (OVERLAP_MI_SIG, "m->return_type->type != IL2CPP_TYPE_SZARRAY"),
                          (CLOSEST_MI_SIG, "m->parameters_count != 1")):
            with self.subTest(sig=sig):
                mutated = self.mutate_body(self.bounds, sig, gate, "false")
                self.assertFalse(resolvers_gate_their_signatures(mutated))

    def test_probes_refuse_when_unarmed(self):
        self.assertTrue(
            probes_refuse_when_unarmed(self.bounds),
            "unreachable/outside_map no longer return false when the probe never "
            "armed or no bounds box was read. An unmeasured position must not be "
            "reported as a honeypot -- that is how a cold-start paints every item.")

        # NEGATIVE CONTROL: the unarmed guard inverted.
        mutated = self.mutate_body(self.bounds, VERDICT_SIG, UNARMED_GATE,
                                   "if (!g_built) return true;")
        self.assertFalse(probes_refuse_when_unarmed(mutated))

        # NEGATIVE CONTROL: the no-box guard inverted.
        mutated = self.mutate_body(self.bounds, OUTSIDE_SIG, NO_BOUNDS_GATE,
                                   "if (!g_has_bounds) return true;")
        self.assertFalse(probes_refuse_when_unarmed(mutated))

    def test_inside_probe_counts_before_calling(self):
        self.assertTrue(
            inside_probe_counts_before_calling(self.bounds),
            "inside_geometry no longer counts ClosestPoint calls BEFORE the "
            "managed call, or dropped the per-element validity check / the "
            "array range. Without the counter a raid that never invoked the game "
            "reads identically to one that did and found nothing -- the ambiguity "
            "that hid the dead raycast across 399,432 items.")

        # NEGATIVE CONTROL: the counter removed.
        mutated = self.mutate_body(self.bounds, INSIDE_SIG, CLOSEST_COUNTER, "")
        self.assertFalse(inside_probe_counts_before_calling(mutated))

        # NEGATIVE CONTROL: the counter moved AFTER the call.
        mutated = self.mutate_body(self.bounds, INSIDE_SIG, COUNTER_THEN_CALL, CALL_THEN_COUNTER)
        self.assertFalse(inside_probe_counts_before_calling(mutated))

        # NEGATIVE CONTROL: the validity re-check removed.
        mutated = self.mutate_body(self.bounds, INSIDE_SIG, VALIDITY_RECHECK, "")
        self.assertFalse(inside_probe_counts_before_calling(mutated))

        # NEGATIVE CONTROL: a raw ->data walk instead of the array range.
        mutated = self.mutate_body(self.bounds, INSIDE_SIG, ARRAY_RANGE,
                                   "reinterpret_cast<Il2CppObject**>(&colliders->data)")
        self.assertFalse(inside_probe_counts_before_calling(mutated))

    def test_reset_drops_the_bounds(self):
        self.assertTrue(
            reset_drops_the_bounds(self.bounds),
            "reset no longer clears the bounds box and both latches. The box is "
            "read from one raid's scene; carrying it into the next tests the "
            "previous map's geometry.")

        for anchor in ("g_map_bounds = unity::bounds{};", "g_built = false;", "g_has_bounds = false;"):
            with self.subTest(anchor=anchor):
                mutated = self.mutate_body(self.bounds, RESET_SIG, anchor, "")
                self.assertFalse(reset_drops_the_bounds(mutated))

    def test_scan_gates_builds_and_dedups(self):
        self.assertTrue(
            scan_gates_builds_and_dedups(self.esp),
            "the loose-loot scan no longer debug-gates playable_bounds::build, "
            "reports bounds availability when it arms, probes once per item via "
            "honeypot_checked, and calls unreachable. Without the gate the "
            "default build pays a managed probe per item; without the dedup an "
            "item is re-probed every ~250 ms for a static answer.")

        # NEGATIVE CONTROL: the debug gate removed.
        ungated = GATE_CALL_ANCHOR.replace("if (logger::debug_enabled())\n                    ", "")
        mutated = self.esp.replace(GATE_CALL_ANCHOR, ungated, 1)
        self.assertNotEqual(mutated, self.esp, "the negative control's anchor moved")
        self.assertFalse(scan_gates_builds_and_dedups(mutated))

        # NEGATIVE CONTROL: the once-per-item mark removed.
        mutated = self.esp.replace(DEDUP_SET, "", 1)
        self.assertNotEqual(mutated, self.esp, "the negative control's anchor moved")
        self.assertFalse(scan_gates_builds_and_dedups(mutated))

        # NEGATIVE CONTROL: bounds availability dropped from the armed line, so
        # "no bounds box" becomes indistinguishable from "no honeypots".
        mutated = self.esp.replace(ARMED_ARGS, "false", 1)
        self.assertNotEqual(mutated, self.esp, "the negative control's anchor moved")
        self.assertFalse(scan_gates_builds_and_dedups(mutated))

        # NEGATIVE CONTROL: the probe call replaced by a constant verdict.
        mutated = self.esp.replace(PROBE_CALL, "if (false)", 1)
        self.assertNotEqual(mutated, self.esp, "the negative control's anchor moved")
        self.assertFalse(scan_gates_builds_and_dedups(mutated))

    def test_raid_end_reports_the_split_and_resets(self):
        self.assertTrue(
            raid_end_reports_the_split_and_resets(self.esp),
            "clear_runtime_cache no longer reports the closest-point count and "
            "the two hit tallies before resetting, or no longer resets at all. "
            "The report must precede the reset or it prints zeroes.")

        # NEGATIVE CONTROL: the reset moved BEFORE the report.
        body = function_body(self.esp, CLEAR_SIG)
        reordered = body.replace(RESET_CALL, "", 1).replace(DONE_LOG, RESET_CALL + " " + DONE_LOG, 1)
        mutated = self.esp.replace(body, reordered, 1)
        self.assertNotEqual(mutated, self.esp, "the negative control's anchor moved")
        self.assertFalse(raid_end_reports_the_split_and_resets(mutated))

        # NEGATIVE CONTROL: the reset removed entirely.
        mutated = self.esp.replace(RESET_CALL, "", 1)
        self.assertNotEqual(mutated, self.esp, "the negative control's anchor moved")
        self.assertFalse(raid_end_reports_the_split_and_resets(mutated))

        # NEGATIVE CONTROL: the probe count dropped from the report.
        mutated = self.esp.replace(DONE_ARGS, "0", 1)
        self.assertNotEqual(mutated, self.esp, "the negative control's anchor moved")
        self.assertFalse(raid_end_reports_the_split_and_resets(mutated))

    def test_the_dead_probes_stay_deleted(self):
        self.assertTrue(
            old_probes_are_gone(self.world_cpp, self.world_h),
            "a ground-below / player-LOS honeypot probe is back in WorldModule. "
            "Both are the wrong shape (a rigidbody rests on something; the player "
            "moves), and both carried the signed-LayerMask sentinel that made "
            "them fire zero casts. The replacement is playable_bounds.h.")

        for sym in ("check_loot_out_of_bounds", "g_ground_mask"):
            with self.subTest(symbol=sym):
                self.assertFalse(old_probes_are_gone(self.world_cpp + "\n" + sym, self.world_h))


if __name__ == "__main__":
    unittest.main()
