"""Shared hands/animator accessor: lazy resolve, identity-validated reuse.

Why this file exists. PlayerActionsModule's tick refresh and its
`is_local_animator` fallback each walked `get_HandsController` ->
`get_FirearmsAnimator` managed calls (the consecutive crash-probe lines
3051/3052 in the SPT action-ring trace). The fallback runs on every
non-local shared-setter call, so bots' animators paid the walk per call.

`get_HandsController` is a verified pure field return (ISIL:
`mov rax,[rcx+0xB30]; ret` -- Player._handsController), so the shared
accessor validates its cache with one memoised field read instead of a
managed call, and only pays the getter on identity change (weapon
switch, new raid, collected controller). The animator is cached per
hands identity and validated against its backing field where the hands
class has one. Worst case is the old walk, paid on change only.

Text/shape checks on comment-stripped source, with negative controls.
The liveness pins on g_main_player (weak handle, .live() fallbacks) are
unchanged and stay covered by test_liveness_sweep.py.
"""

import re
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
ADDONS = REPO / "TarkovAddons"
EFT_API = ADDONS / "module" / "eft_api.h"
ACTIONS_H = ADDONS / "module" / "impl" / "PlayerActionsModule.h"
ACTIONS_CPP = ADDONS / "module" / "impl" / "PlayerActionsModule.cpp"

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


def assert_accessor_shape(eft_api: str) -> None:
    ns = namespace_body(stripped(eft_api), "hands_state", required="weak_link")
    assert re.search(r"il2cpp::weak_link\s+player_link\b", ns), (
        "the hands cache does not weak-link the player identity")
    assert re.search(r"il2cpp::weak_link\s+hands_link\b", ns), (
        "the hands cache does not weak-link the hands controller")
    assert "bound_epoch" in ns, "the hands cache is not epoch-bound"


def assert_hands_accessor_lazy(eft_api: str) -> None:
    body = function_body(stripped(eft_api), "Il2CppObject* live_hands_controller(")
    field = body.find('get_field<Il2CppObject*>("_handsController")')
    getter = body.find('"get_HandsController"')
    assert field >= 0, "the accessor does not validate via the _handsController field"
    assert 0 <= field < getter, (
        "the accessor calls the managed getter before the field validation -- "
        "the cache must be checked with the field read first")
    assert "hands_link.get() ==" in body, (
        "the accessor does not identity-check the cached hands")


def assert_animator_accessor_reuses(eft_api: str) -> None:
    body = function_body(stripped(eft_api), "Il2CppObject* live_firearms_animator(")
    cached = body.find("animator_link.get()")
    getter = body.find('"get_FirearmsAnimator"')
    assert cached >= 0, "the animator accessor never reads the cached animator"
    assert 0 <= cached < getter, (
        "the animator getter runs before the cache check -- reuse must come first")


def assert_actions_uses_accessor(actions_h: str, actions_cpp: str) -> None:
    tick = function_body(stripped(actions_cpp), "void PlayerActionsModule::gameworld_update(")
    assert "hands_state::live_firearms_animator(" in tick, (
        "the PlayerActions tick still calls get_FirearmsAnimator itself -- "
        "the animator entry point resolves (and caches) the hands inside")
    assert '"get_HandsController"' not in tick and '"get_FirearmsAnimator"' not in tick, (
        "the PlayerActions tick still holds the direct getter walk")

    fallback = function_body(stripped(actions_h), "bool is_local_animator(")
    assert "hands_state::live_firearms_animator(" in fallback, (
        "is_local_animator's fallback still walks the getters itself")
    assert '"get_FirearmsAnimator"' not in fallback, (
        "is_local_animator still holds the direct animator walk")
    assert "g_main_player.live()" in fallback, (
        "the fallback stopped reading the weak-handle oracle (test_liveness_sweep)")


class TestHandsAccessor(unittest.TestCase):
    def setUp(self):
        self.eft_api = EFT_API.read_text(encoding="utf-8", errors="replace")
        self.actions_h = ACTIONS_H.read_text(encoding="utf-8", errors="replace")
        self.actions_cpp = ACTIONS_CPP.read_text(encoding="utf-8", errors="replace")

    def test_accessor_shape(self):
        assert_accessor_shape(self.eft_api)

    def test_hands_accessor_lazy(self):
        assert_hands_accessor_lazy(self.eft_api)

    def test_animator_accessor_reuses(self):
        assert_animator_accessor_reuses(self.eft_api)

    def test_actions_uses_accessor(self):
        assert_actions_uses_accessor(self.actions_h, self.actions_cpp)

    # ---- negative controls

    def test_negative_control_raw_links_are_caught(self):
        ns_start = self.eft_api.index("namespace hands_state")
        tail = self.eft_api[ns_start:]
        tail = tail.replace("il2cpp::weak_link player_link;", "Il2CppObject* player_link;", 1)
        tail = tail.replace("il2cpp::weak_link hands_link;", "Il2CppObject* hands_link;", 1)
        broken = self.eft_api[:ns_start] + tail
        self.assertNotEqual(broken, self.eft_api)
        with self.assertRaises(AssertionError):
            assert_accessor_shape(broken)

    def test_negative_control_getter_first_is_caught(self):
        broken = self.eft_api.replace(
            'Il2CppObjectInstance(player_obj).get_field<Il2CppObject*>("_handsController")',
            'Il2CppObjectInstance(player_obj).get_field<Il2CppObject*>("_player")', 1)
        self.assertNotEqual(broken, self.eft_api)
        with self.assertRaises(AssertionError):
            assert_hands_accessor_lazy(broken)

    def test_negative_control_tick_walk_is_caught(self):
        broken = self.actions_cpp.replace("hands_state::live_firearms_animator(", "", 1)
        self.assertNotEqual(broken, self.actions_cpp)
        with self.assertRaises(AssertionError):
            assert_actions_uses_accessor(self.actions_h, broken)


if __name__ == "__main__":
    unittest.main()
