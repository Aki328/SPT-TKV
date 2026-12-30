"""The switch-state store: SetDoorState edges maintain it, the tick reads it.

Why this file exists. EspModule measured switch `is_on` on a 1 s clock by
re-reading WorldInteractiveObject._doorState per switch. The static oracle
(2026-12-14, build 135148982 dump + ISIL) says that read is replaceable:

  * Switch does NOT override set_DoorState (dump: Switch.cs has none) -- the
    virtual setter's base implementation is where Switch writes land;
  * the ONLY direct _doorState write in the Interactive ISIL files is inside
    that base setter, and Switch's own files (Switch, HandleTurnOff,
    SmoothDoorOpenCoroutine) contain no direct field write at all;
  * SetDoorState (called by Switch.Open and the turn-off coroutine) funnels
    into the virtual setter.

So a hook on WorldInteractiveObject.set_DoorState observes every Switch
state write after the original runs. The store degrades safely: a cache
miss (hook not landed, object never written since spawn) falls back to the
field read and seeds the store, so worst case is today's behaviour.

TeleportModule's locked-doors path reached the opposite conclusion for
DOORS (1 Hz compare): Door/KeycardDoor/LootableContainer DO override
set_DoorState, so a base hook misses their writes. Switch does not
override -- that asymmetry is the whole licence for this store, and the
dump check below pins it textually where possible.

Text/shape checks on comment-stripped source, with negative controls.
"""

import re
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
ADDONS = REPO / "TarkovAddons"
EFT_API = ADDONS / "module" / "eft_api.h"
ALWAYS_ON = ADDONS / "module" / "always_on.h"
ESP_CPP = ADDONS / "module" / "impl" / "EspModule.cpp"
ESP_H = ADDONS / "module" / "impl" / "EspModule.h"

_COMMENT_BLOCK = re.compile(r"/\*.*?\*/", re.S)
_COMMENT_LINE = re.compile(r"//[^\n]*")


def stripped(text: str) -> str:
    return _COMMENT_LINE.sub("", _COMMENT_BLOCK.sub("", text))


def namespace_body(text: str, name: str, required: str | None = None) -> str:
    for m in re.finditer(r"namespace\s+" + re.escape(name) + r"\s*\{", text):
        depth = 1
        i = m.end()
        while i < len(text) and depth:
            if text[i] == "{":
                depth += 1
            elif text[i] == "}":
                depth -= 1
            i += 1
        body = text[m.end():i - 1]
        if required is None or required in body:
            return body
    raise AssertionError(f"namespace {name} with {required!r} is missing")


def function_body(text: str, signature: str) -> str:
    m = re.search(re.escape(signature), text)
    if not m:
        raise AssertionError(f"function {signature!r} is missing")
    open_at = text.find("{", m.end())
    depth = 1
    i = open_at + 1
    while i < len(text) and depth:
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
        i += 1
    return text[open_at + 1:i - 1]


def assert_store_shape(eft_api: str) -> None:
    ns = namespace_body(stripped(eft_api), "switch_state", required="uintptr_t key")
    assert re.search(r"\buintptr_t\s+key\b", ns), "switch store is not keyed by address"
    assert "il2cpp::weak_link" in ns, (
        "switch store holds raw pointers: a recycled address would serve the "
        "previous switch's state as this one's")
    assert "bound_epoch" in ns, "switch store is not epoch-bound"
    assert re.search(r"\bversion\s*\(\s*\)", ns), (
        "switch store has no version edge for the Esp tick to publish on")


def assert_hook_records_after_original(eft_api: str) -> None:
    body = function_body(stripped(eft_api), "void hk_switch_set_door_state(")
    orig = body.find("o_switch_set_door_state(")
    note = body.find("switch_state::note_from_hook(")
    assert orig >= 0, "the set_DoorState hook never forwards to the original"
    assert note >= 0, "the set_DoorState hook does not record the written state"
    assert orig < note, (
        "the hook records before the original runs: it would cache a state "
        "the game then declines to write (SetDoorState can early-out)")


def assert_hook_installed(eft_api: str, always_on: str) -> None:
    body = function_body(stripped(eft_api),
                         "void install_switch_set_door_state_hook(")
    assert "hook_method_deferred" in body, (
        "the switch hook is not deferred -- it must land on class init, "
        "never by forcing it")
    assert '"WorldInteractiveObject"' in body and '"set_DoorState"' in body, (
        "the hook is not on WorldInteractiveObject.set_DoorState -- the one "
        "setter Switch (which does not override it) always lands on")
    assert "eft_api::install_switch_set_door_state_hook();" in always_on, (
        "always_on::init does not install the switch-state hook")


def assert_reader_falls_back_to_field(eft_api: str) -> None:
    body = function_body(stripped(eft_api), "bool try_get_switch_is_on(")
    cached = body.find("switch_state::try_cached_is_on(")
    field = body.find('"_doorState"')
    assert cached >= 0, "try_get_switch_is_on does not consult the store first"
    assert field > cached, (
        "try_get_switch_is_on reads _doorState unconditionally -- the store "
        "must be the primary source with the field read as fallback")
    assert "switch_state::note_read(" in body, (
        "the fallback field read does not seed the store")


def assert_tick_publishes_on_edge(esp_cpp: str, esp_h: str) -> None:
    body = function_body(stripped(esp_cpp), "void EspModule::gameworld_update(")
    due = body.find("const bool switch_state_due")
    assert due >= 0, "the switch state due flag is gone"
    window = body[due:due + 600]
    assert re.search(r"switch_state::version\s*\(\s*\)\s*!=\s*switch_state_seen_version_", window), (
        "the switch tick does not go due on a store version edge -- a hook-"
        "observed toggle still waits out the 1 s clock")
    assert re.search(r"switch_state_seen_version_\s*=", body), (
        "the tick never records the store version it published")
    assert re.search(r"switch_state_seen_version_\s*=\s*0", esp_h), (
        "EspModule has no seen-version member to edge against")


class TestSwitchStateStore(unittest.TestCase):
    def setUp(self):
        self.eft_api = EFT_API.read_text(encoding="utf-8", errors="replace")
        self.always_on = ALWAYS_ON.read_text(encoding="utf-8", errors="replace")
        self.esp_cpp = ESP_CPP.read_text(encoding="utf-8", errors="replace")
        self.esp_h = ESP_H.read_text(encoding="utf-8", errors="replace")

    def test_store_shape(self):
        assert_store_shape(self.eft_api)

    def test_hook_records_after_original(self):
        assert_hook_records_after_original(self.eft_api)

    def test_hook_installed(self):
        assert_hook_installed(self.eft_api, self.always_on)

    def test_reader_falls_back_to_field(self):
        assert_reader_falls_back_to_field(self.eft_api)

    def test_tick_publishes_on_edge(self):
        assert_tick_publishes_on_edge(self.esp_cpp, self.esp_h)

    # ---- negative controls

    def test_negative_control_raw_slots_are_caught(self):
        # Anchor inside switch_state: alive_players/loot_items carry the same
        # slot spelling earlier in the file, and a hit there would go red (or
        # not) for the wrong reason.
        ns_start = self.eft_api.index("namespace switch_state")
        broken = (self.eft_api[:ns_start]
                  + self.eft_api[ns_start:].replace(
                      "il2cpp::weak_link link;", "Il2CppObject* link;", 1))
        self.assertNotEqual(broken, self.eft_api)
        with self.assertRaises(AssertionError):
            assert_store_shape(broken)

    def test_negative_control_hook_without_note_is_caught(self):
        broken = self.eft_api.replace("switch_state::note_from_hook(", "", 1)
        self.assertNotEqual(broken, self.eft_api)
        with self.assertRaises(AssertionError):
            assert_hook_records_after_original(broken)

    def test_negative_control_reader_without_store_is_caught(self):
        broken = self.eft_api.replace("switch_state::try_cached_is_on(switch_obj, cached)", "false", 1)
        self.assertNotEqual(broken, self.eft_api)
        with self.assertRaises(AssertionError):
            assert_reader_falls_back_to_field(broken)

    def test_negative_control_tick_without_edge_is_caught(self):
        broken = self.esp_cpp.replace(
            "eft_api::switch_state::version() != switch_state_seen_version_", "false", 1)
        self.assertNotEqual(broken, self.esp_cpp)
        with self.assertRaises(AssertionError):
            assert_tick_publishes_on_edge(broken, self.esp_h)


if __name__ == "__main__":
    unittest.main()
