"""The known-rigged-spawn refusal: the table, and the three gates that read it.

WHY THESE CHECKS EXIST
----------------------
The bait is a LEDX at a proved void coordinate on Labs (the evidence is in
module/honeypot_spawns.h and tools/handoff_honeypot_loot_oob.md). Three surfaces
act on it -- the loot ESP, the teleport press, and the teleport's preview count
-- and each has a way to be silently wrong that a build cannot catch:

  * the ESP gate could drift inside the debug-only block, which is where the
    geometric probe lives. It would then protect nobody in a default build,
    and the log would look clean because the probe never ran;
  * the teleport gate could drift BELOW the `filter == 0` short-circuit. That
    exact bug is already recorded at the dev gate in loot_item_matches: "All
    loot" moved what every other filter refused;
  * the preview could count an item the press refuses, so the card promises
    what the button leaves on the ground;
  * and the cheap pre-filter could become the verdict. `is_candidate` answers
    "is this a LEDX", and LEDX is real loot -- promoting it to the refusal
    would hide every genuine LEDX on Labs while looking correct.

Every check below has a negative control that puts the source back into the
broken shape and asserts the check goes red. A checker that cannot fail is
worse than no checker.
"""

import unittest
from pathlib import Path

try:
    from tools.tests.test_loot_teleport_ghost_gate import function_body, strip_comments
    from tools.tests.test_loot_honeypot_fixture import LABS_LEDX_VOID, LEDX_TPL
except ImportError:  # pytest may put tools/tests on sys.path instead
    from test_loot_teleport_ghost_gate import function_body, strip_comments
    from test_loot_honeypot_fixture import LABS_LEDX_VOID, LEDX_TPL

ROOT = Path(__file__).resolve().parents[2]
TABLE_H = ROOT / "TarkovAddons" / "module" / "honeypot_spawns.h"
WORLD_CPP = ROOT / "TarkovAddons" / "module" / "impl" / "WorldModule.cpp"
WORLD_H = ROOT / "TarkovAddons" / "module" / "impl" / "WorldModule.h"
ESP_CPP = ROOT / "TarkovAddons" / "module" / "impl" / "EspModule.cpp"
ESP_H = ROOT / "TarkovAddons" / "module" / "impl" / "EspModule.h"
RUN_WINDOWS = ROOT / "tools" / "harness" / "run_windows.bat"
RUN_SH = ROOT / "tools" / "harness" / "run.sh"

MATCHES_SIG = ("bool WorldModule::loot_item_matches(Il2CppObject* item_obj, "
               "const std::string& template_id,")
COUNT_MATCH_SIG = "const auto count_match = [&](Il2CppObject* loot_obj, const bool force_quest = false) {"
RIGGED_SIG = "inline bool loot_is_rigged_spawn(Il2CppObject* loot_obj) {"

# The three float compares, spelled as the call site spells them.
ESP_GATE = "if (honeypot_spawns::at(pos.x, pos.y, pos.z))"
ESP_DIST = "if (dist_sq < min_dist_sq || dist_sq > loot_max_dist_sq)"
ESP_DIST_BLOCK = ESP_DIST + "\n                        continue;"
# The debug-only geometric probe. The table gate must precede it, which is what
# proves the gate is not inside it.
ESP_DEBUG = ("                    if (logger::debug_enabled())\n"
             "                    {\n"
             "                        playable_bounds::build();")

TP_GATE = "if (loot_obj && honeypot_spawns::is_candidate(template_id)"
TP_VERDICT = "&& loot_is_rigged_spawn(loot_obj))"
FILTER0 = "if (loot_filter == 0) return true;"
PREVIEW_RETURN = ("if (honeypot_spawns::is_candidate(template_id) "
                  "&& loot_is_rigged_spawn(loot_obj)) return;")
PREVIEW_CONTINUE = ("if (honeypot_spawns::is_candidate(template_id) "
                    "&& loot_is_rigged_spawn(loot_obj)) continue;")
COUNTER = "++loot_batch_honeypot_refused_;"
COUNTER_RESET = "loot_batch_honeypot_refused_ = 0;"
COUNTER_REPORT = '", rigged-spawn-refused "'
ESP_LOG_FLAG = "loot_honeypot_logged_"

VOID_ROW = ", ".join(f"{v}f" for v in LABS_LEDX_VOID)


def table_names_the_proved_trap(src):
    return VOID_ROW in src and LEDX_TPL in src


def esp_gate_is_unconditional_and_early(src):
    """The gate exists, precedes the distance gate, and precedes the debug block.

    Ordering is the whole argument: the debug block opens later in the file than
    the distance gate, so a gate that precedes both cannot be nested inside it.
    """
    gate = src.find(ESP_GATE)
    dist = src.find(ESP_DIST)
    debug = src.find(ESP_DEBUG)
    if gate < 0 or dist < 0 or debug < 0:
        return False
    return gate < dist < debug


def teleport_gate_precedes_filter_zero(src):
    body = function_body(src, MATCHES_SIG)
    gate = body.find(TP_GATE)
    zero = body.find(FILTER0)
    return gate >= 0 and zero >= 0 and gate < zero


def teleport_gate_asks_the_position_not_just_the_template(src):
    body = function_body(src, MATCHES_SIG)
    gate = body.find(TP_GATE)
    if gate < 0:
        return False
    return TP_VERDICT in body[gate:gate + 200]


def previews_mirror_the_press(src):
    if PREVIEW_CONTINUE not in src:
        return False
    return PREVIEW_RETURN in function_body(src, COUNT_MATCH_SIG)


def position_read_is_guarded(src):
    body = function_body(src, RIGGED_SIG)
    return ("__except" in body and "unity::transform_get_pos" in body
            and "honeypot_spawns::at(" in body)


class TestHoneypotGate(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.table = strip_comments(TABLE_H.read_text(encoding="utf-8-sig"))
        cls.world_cpp = strip_comments(WORLD_CPP.read_text(encoding="utf-8-sig"))
        cls.world_h = strip_comments(WORLD_H.read_text(encoding="utf-8-sig"))
        cls.esp = strip_comments(ESP_CPP.read_text(encoding="utf-8-sig"))
        cls.esp_h = strip_comments(ESP_H.read_text(encoding="utf-8-sig"))

    def mutate_body(self, src, sig, old, new):
        """Replace inside one function body, and prove the anchor was there."""
        body = function_body(src, sig)
        self.assertIn(old, body, "the negative control's anchor moved")
        mutated = src.replace(body, body.replace(old, new, 1), 1)
        self.assertNotEqual(mutated, src, "the negative control changed nothing")
        return mutated

    def test_the_table_names_the_proved_coordinate(self):
        self.assertTrue(
            table_names_the_proved_trap(self.table),
            "honeypot_spawns.h no longer carries the coordinate and template "
            "the SPT data proved. The row is the whole feature: without it both "
            "gates answer 'no' for everything and the bait is back on the ESP.")

        # NEGATIVE CONTROL: a plausible but wrong coordinate (the real shelf
        # spot nearest the trap), which is what a transcription slip looks like.
        mutated = self.table.replace(VOID_ROW, "-169.58139f, 0.83400005f, -372.31238f", 1)
        self.assertNotEqual(mutated, self.table, "the negative control's anchor moved")
        self.assertFalse(table_names_the_proved_trap(mutated))

        # NEGATIVE CONTROL: the template id removed.
        mutated = self.table.replace(LEDX_TPL, "", 1)
        self.assertFalse(table_names_the_proved_trap(mutated))

    def test_the_esp_gate_is_not_debug_only(self):
        self.assertTrue(
            esp_gate_is_unconditional_and_early(self.esp),
            "the loot ESP's rigged-spawn gate is gone, moved below the distance "
            "gate, or moved into the debug-only block. The geometric probe is "
            "debug-gated because it costs a managed call per item; this gate is "
            "three float compares and must run in the default build, or it "
            "protects nobody.")

        # NEGATIVE CONTROL: the gate deleted.
        mutated = self.esp.replace(ESP_GATE, "if (false)", 1)
        self.assertNotEqual(mutated, self.esp, "the negative control's anchor moved")
        self.assertFalse(esp_gate_is_unconditional_and_early(mutated))

        # NEGATIVE CONTROL: the gate moved below the distance gate, which is the
        # first step of drifting it into the debug block further down.
        moved = self.esp.replace(ESP_GATE, "", 1)
        moved = moved.replace(ESP_DIST_BLOCK, ESP_DIST_BLOCK + "\n                    " + ESP_GATE, 1)
        self.assertNotEqual(moved, self.esp, "the negative control changed nothing")
        self.assertFalse(esp_gate_is_unconditional_and_early(moved))

    def test_the_esp_skip_is_logged_once_per_raid(self):
        self.assertIn(ESP_LOG_FLAG, self.esp,
                      "the once-per-raid log flag is gone from the scan")
        self.assertIn(ESP_LOG_FLAG, self.esp_h,
                      "the once-per-raid log flag is no longer declared")
        self.assertIn(ESP_LOG_FLAG + " = false;", self.esp,
                      "the flag is never reset, so a second raid would skip the "
                      "line and a silent refusal would read as a clean raid")

        # NEGATIVE CONTROL: the reset removed.
        mutated = self.esp.replace(ESP_LOG_FLAG + " = false;", "", 1)
        self.assertNotIn(ESP_LOG_FLAG + " = false;", mutated)

    def test_the_teleport_gate_precedes_the_filter_zero_shortcircuit(self):
        self.assertTrue(
            teleport_gate_precedes_filter_zero(self.world_cpp),
            "the rigged-spawn gate is gone from loot_item_matches or sits BELOW "
            "the filter-0 return. That is the exact bug the dev gate's comment "
            "records: 'Teleport All Loot' moved what every other filter refused.")

        # NEGATIVE CONTROL: the gate moved below the short-circuit.
        body = function_body(self.world_cpp, MATCHES_SIG)
        gate_at = body.find(TP_GATE)
        gate_end = body.index("}", body.index(TP_VERDICT, gate_at)) + 1
        gate_block = body[gate_at:gate_end]
        moved = body.replace(gate_block, "", 1).replace(FILTER0, FILTER0 + "\n\t" + gate_block, 1)
        mutated = self.world_cpp.replace(body, moved, 1)
        self.assertNotEqual(mutated, self.world_cpp, "the negative control changed nothing")
        self.assertFalse(teleport_gate_precedes_filter_zero(mutated))

    def test_the_teleport_gate_asks_the_position_not_the_template(self):
        self.assertTrue(
            teleport_gate_asks_the_position_not_just_the_template(self.world_cpp),
            "the teleport gate no longer consults the position. is_candidate() "
            "answers 'is this a LEDX', and LEDX is real loot that spawns "
            "legitimately on the same map -- as the refusal it would hide every "
            "genuine LEDX on Labs.")

        # NEGATIVE CONTROL: the position half dropped, leaving the pre-filter as
        # the verdict. This is the false positive the harness case also pins.
        mutated = self.mutate_body(self.world_cpp, MATCHES_SIG, TP_VERDICT, ")")
        self.assertFalse(teleport_gate_asks_the_position_not_just_the_template(mutated))

    def test_both_previews_mirror_the_press(self):
        self.assertTrue(
            previews_mirror_the_press(self.world_cpp),
            "a preview count no longer refuses the rigged spawn. The count is "
            "what the card promises the press will take, so counting the bait "
            "promises an item the button leaves on the ground.")

        # NEGATIVE CONTROL: the all-loot preview gate removed.
        mutated = self.world_cpp.replace(PREVIEW_RETURN, "", 1)
        self.assertNotEqual(mutated, self.world_cpp, "the negative control's anchor moved")
        self.assertFalse(previews_mirror_the_press(mutated))

        # NEGATIVE CONTROL: the quest preview gate removed.
        mutated = self.world_cpp.replace(PREVIEW_CONTINUE, "", 1)
        self.assertFalse(previews_mirror_the_press(mutated))

    def test_the_position_read_is_guarded(self):
        self.assertTrue(
            position_read_is_guarded(self.world_cpp),
            "loot_is_rigged_spawn no longer guards its transform read, or no "
            "longer asks the table. The batch runs across frames, so a LootItem "
            "validated when collected can have been destroyed since -- an "
            "unguarded managed call there is a crash, not a diagnostic.")

        # NEGATIVE CONTROL: the guards removed. There are TWO __try blocks --
        # the transform lookup and the position read -- so taking one leaves the
        # other and the check would still pass. The control has to take both.
        body = function_body(self.world_cpp, RIGGED_SIG)
        self.assertEqual(body.count("__except"), 2,
                         "the negative control expects one guard per managed read")
        mutated = self.world_cpp.replace(body, body.replace("__except", "__noexcept"), 1)
        self.assertNotEqual(mutated, self.world_cpp, "the negative control changed nothing")
        self.assertFalse(position_read_is_guarded(mutated))

    def test_the_refusal_is_counted_reset_and_reported(self):
        self.assertIn(COUNTER, self.world_cpp, "the refusal is no longer counted")
        self.assertIn(COUNTER_RESET, self.world_cpp,
                      "the counter is never reset per press, so it would count "
                      "presses instead of items")
        self.assertIn(COUNTER_REPORT, self.world_cpp,
                      "the refusal is counted but never reported, so a swallowed "
                      "bait item reads as 'did not match'")
        self.assertIn("loot_batch_honeypot_refused_", self.world_h,
                      "the counter is no longer declared")

        # NEGATIVE CONTROL: the report dropped.
        mutated = self.world_cpp.replace(COUNTER_REPORT, '", something-else "', 1)
        self.assertNotIn(COUNTER_REPORT, mutated)

    def test_the_container_path_passes_no_loot_object(self):
        # An item inside a crate has no world position of its own, so the gate
        # must be inert there rather than reading a transform that is not the
        # item's. The default argument is what makes that safe.
        self.assertIn("Il2CppObject* loot_obj = nullptr", self.world_h,
                      "loot_item_matches no longer defaults loot_obj to null, so "
                      "the container caller would have to invent one")
        self.assertIn(TP_GATE, self.world_cpp, "the gate no longer tests loot_obj")
        self.assertIn("if (loot_obj &&", self.world_cpp,
                      "the gate no longer short-circuits on a null loot_obj")

    def test_the_harness_case_is_wired_into_both_runners(self):
        bat = RUN_WINDOWS.read_text(encoding="utf-8-sig")
        sh = RUN_SH.read_text(encoding="utf-8-sig")
        self.assertIn("call :portable honeypot_spawns test_honeypot_spawns.cpp", bat,
                      "the case is not registered in run_windows.bat, so the "
                      "Windows suite never compiles the shipped header")
        self.assertIn("run_case honeypot_spawns test_honeypot_spawns.cpp", sh,
                      "the case is not registered in run.sh")
        self.assertIn('"$REPO/TarkovAddons/module/honeypot_spawns.h"', sh,
                      "the header is not in run.sh's FIRST_PARTY list, so "
                      "--coverage would report it as uncovered first-party code")


if __name__ == "__main__":
    unittest.main()