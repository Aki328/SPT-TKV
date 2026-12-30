"""The exfil status store: set_Status edges maintain it, readers query it.

Why this file exists. `hk_exfil_set_status` already fires on every status
writer with the point and the new value in hand -- and used them only to
set one global changed flag, after a pre-read dereference of the point.
Every exfil reader then re-asked the game (`get_Status` call or backing
field) per point per scan: EspModule's 1 Hz layer rebuild, TeleportModule's
1 Hz refresh, and `exfil_eligibility_of`'s live status check.

The store (`eft_api::exfil_status_store`) keeps the written byte per point --
weak-link slot keyed by address, epoch-bound -- and `get_exfil_status`
becomes store-first with the old getter/field chain as fallback+seed, so
a point the hook has never seen (set before the deferred hook landed)
still reads authoritatively. Membership (the controller's point arrays,
eligibility re-takes) and the countdown/label walks stay where they are:
they are discovery, not status, and remain on their clocks (hybrid).

Text/shape checks on comment-stripped source, with negative controls.
"""

import re
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
ADDONS = REPO / "TarkovAddons"
EFT_API = ADDONS / "module" / "eft_api.h"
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
    ns = namespace_body(stripped(eft_api), "exfil_status_store", required="uintptr_t key")
    assert re.search(r"\buintptr_t\s+key\b", ns), "exfil store is not keyed by address"
    assert "il2cpp::weak_link" in ns, (
        "exfil store holds raw pointers: a recycled address would serve the "
        "previous point's status as this one's")
    assert "bound_epoch" in ns, "exfil store is not epoch-bound"
    assert re.search(r"\bversion\s*\(\s*\)", ns), (
        "exfil store has no version edge for the Esp tick to publish on")


def assert_hook_uses_store(eft_api: str) -> None:
    body = function_body(stripped(eft_api), "void hk_exfil_set_status(")
    orig = body.find("o_exfil_set_status(")
    note = body.find("exfil_status_store::note_from_hook(")
    assert orig >= 0, "the set_Status hook never forwards to the original"
    assert note >= 0, "the set_Status hook does not record the written status"
    assert orig < note, "the hook records before the original runs"
    assert "get_exfil_status(" not in body, (
        "the hook still pre-reads the point through get_exfil_status -- the "
        "store now knows the previous status, and an unknown prev must set "
        "the changed flag conservatively instead")
    assert "note_exfil_status_changed()" in body, (
        "the hook dropped the eligibility refresh signal")


def assert_reader_store_first(eft_api: str) -> None:
    body = function_body(stripped(eft_api), "int get_exfil_status(")
    cached = body.find("exfil_status_store::try_cached(")
    getter = body.find('"get_Status"')
    assert cached >= 0, "get_exfil_status does not consult the store first"
    assert 0 <= cached < getter, (
        "get_exfil_status still calls get_Status unconditionally -- the "
        "store must be primary, the getter chain the fallback")
    assert "exfil_status_store::note_read(" in body, (
        "the fallback read does not seed the store")


def assert_tick_publishes_on_edge(esp_cpp: str, esp_h: str) -> None:
    body = function_body(stripped(esp_cpp), "void EspModule::gameworld_update(")
    due = body.find("const bool exfil_state_due")
    assert due >= 0, "the exfil state due flag is gone"
    window = body[due:due + 600]
    assert re.search(r"exfil_status_store::version\s*\(\s*\)\s*!=\s*exfil_status_seen_version_", window), (
        "the exfil tick does not go due on a store version edge -- a status "
        "flip still waits out the 1 s clock")
    assert re.search(r"exfil_status_seen_version_\s*=", body), (
        "the exfil tick never records the store version it published")
    assert re.search(r"exfil_status_seen_version_\s*=\s*0", esp_h), (
        "EspModule has no exfil seen-version member to edge against")


class TestExfilStatusStore(unittest.TestCase):
    def setUp(self):
        self.eft_api = EFT_API.read_text(encoding="utf-8", errors="replace")
        self.esp_cpp = ESP_CPP.read_text(encoding="utf-8", errors="replace")
        self.esp_h = ESP_H.read_text(encoding="utf-8", errors="replace")

    def test_store_shape(self):
        assert_store_shape(self.eft_api)

    def test_hook_uses_store(self):
        assert_hook_uses_store(self.eft_api)

    def test_reader_store_first(self):
        assert_reader_store_first(self.eft_api)

    def test_tick_publishes_on_edge(self):
        assert_tick_publishes_on_edge(self.esp_cpp, self.esp_h)

    # ---- negative controls

    def test_negative_control_raw_slots_are_caught(self):
        ns_start = self.eft_api.index("namespace exfil_status_store")
        broken = (self.eft_api[:ns_start]
                  + self.eft_api[ns_start:].replace(
                      "il2cpp::weak_link link;", "Il2CppObject* link;", 1))
        self.assertNotEqual(broken, self.eft_api)
        with self.assertRaises(AssertionError):
            assert_store_shape(broken)

    def test_negative_control_hook_without_note_is_caught(self):
        broken = self.eft_api.replace("exfil_status_store::note_from_hook(", "", 1)
        self.assertNotEqual(broken, self.eft_api)
        with self.assertRaises(AssertionError):
            assert_hook_uses_store(broken)

    def test_negative_control_hook_preread_is_caught(self):
        broken = self.eft_api.replace(
            "exfil_status_store::try_cached(exfil_point, before)",
            "get_exfil_status(exfil_point)", 1)
        self.assertNotEqual(broken, self.eft_api)
        with self.assertRaises(AssertionError):
            assert_hook_uses_store(broken)

    def test_negative_control_reader_without_store_is_caught(self):
        broken = self.eft_api.replace("exfil_status_store::try_cached(exfil_point, cached)", "false", 1)
        self.assertNotEqual(broken, self.eft_api)
        with self.assertRaises(AssertionError):
            assert_reader_store_first(broken)

    def test_negative_control_tick_without_edge_is_caught(self):
        broken = self.esp_cpp.replace(
            "eft_api::exfil_status_store::version() != exfil_status_seen_version_", "false", 1)
        self.assertNotEqual(broken, self.esp_cpp)
        with self.assertRaises(AssertionError):
            assert_tick_publishes_on_edge(broken, self.esp_h)


if __name__ == "__main__":
    unittest.main()
