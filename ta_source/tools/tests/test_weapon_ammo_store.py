"""The weapon/ammo store: identity-checked snapshot, shot-dirtied, TTL-healed.

Why this file exists. `try_read_weapon_ammo` is called every game tick by
the Aimbot (even with aim off) and by AmmoHud. Its traits/name halves are
already memoised; what remained per tick was the walk itself: hands and
item resolves, three count getters, the chamber-slot probe. This store
keeps the last successful snapshot keyed by the (hands controller, weapon)
identity pair -- weak links, epoch-bound -- and serves it while the pair
is unchanged, no shot has fired since, and the heal is younger than the
TTL. Identity mismatch, a shot edge, or TTL expiry falls through to the
existing full walk, which re-seeds the snapshot. Failure paths before the
identity check (unresolved getters, non-firearm hands) are untouched.

WeaponModule's no-jam / infinite-ammo WRITES are deliberately not part of
this store: nothing proves the game does not reset those fields on equip,
so their per-tick assertion stays.

Text/shape checks on comment-stripped source, with negative controls.
"""

import re
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
ADDONS = REPO / "TarkovAddons"
EFT_API = ADDONS / "module" / "eft_api.h"
AIMBOT_H = ADDONS / "module" / "impl" / "AimbotModule.h"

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
    ns = namespace_body(stripped(eft_api), "weapon_state", required="weak_link")
    assert re.search(r"il2cpp::weak_link\s+hands_link\b", ns), (
        "weapon store holds a raw hands pointer: a recycled address would "
        "serve the previous gun's snapshot as this one's")
    assert re.search(r"il2cpp::weak_link\s+weapon_link\b", ns), (
        "weapon store holds a raw weapon pointer: a recycled address would "
        "serve the previous gun's snapshot as this one's")
    assert "bound_epoch" in ns, "weapon store is not epoch-bound"
    assert re.search(r"\bnote_shot\s*\(", ns), "weapon store has no shot edge"
    assert re.search(r"\btry_cached\s*\(", ns), "weapon store has no read side"


def assert_reader_uses_store(eft_api: str) -> None:
    body = function_body(stripped(eft_api), "bool try_read_weapon_ammo(")
    cached = body.find("weapon_state::try_cached(")
    counts = body.find("GetCurrentMagazineCount")
    assert cached >= 0, "try_read_weapon_ammo never consults the store"
    assert 0 <= cached < counts, (
        "the store check sits after the count getters -- the walk it exists "
        "to skip is already running")
    seed = body.find("weapon_state::note_read(")
    assert seed > cached, "a successful full walk does not seed the store"


def assert_shot_hook_dirties(aimbot_h: str) -> None:
    body = function_body(stripped(aimbot_h), "void hk_initiate_shot(")
    assert "weapon_state::note_shot()" in body, (
        "hk_initiate_shot does not dirty the weapon store -- counts would "
        "serve pre-shot values until the TTL heal")


class TestWeaponAmmoStore(unittest.TestCase):
    def setUp(self):
        self.eft_api = EFT_API.read_text(encoding="utf-8", errors="replace")
        self.aimbot_h = AIMBOT_H.read_text(encoding="utf-8", errors="replace")

    def test_store_shape(self):
        assert_store_shape(self.eft_api)

    def test_reader_uses_store(self):
        assert_reader_uses_store(self.eft_api)

    def test_shot_hook_dirties(self):
        assert_shot_hook_dirties(self.aimbot_h)

    # ---- negative controls

    def test_negative_control_raw_links_are_caught(self):
        ns_start = self.eft_api.index("namespace weapon_state")
        tail = self.eft_api[ns_start:]
        tail = tail.replace("il2cpp::weak_link hands_link;", "Il2CppObject* hands_link;", 1)
        tail = tail.replace("il2cpp::weak_link weapon_link;", "Il2CppObject* weapon_link;", 1)
        broken = self.eft_api[:ns_start] + tail
        self.assertNotEqual(broken, self.eft_api)
        with self.assertRaises(AssertionError):
            assert_store_shape(broken)

    def test_negative_control_reader_without_store_is_caught(self):
        broken = self.eft_api.replace("weapon_state::try_cached(", "", 1)
        self.assertNotEqual(broken, self.eft_api)
        with self.assertRaises(AssertionError):
            assert_reader_uses_store(broken)

    def test_negative_control_shot_hook_without_dirty_is_caught(self):
        broken = self.aimbot_h.replace("weapon_state::note_shot()", "", 1)
        self.assertNotEqual(broken, self.aimbot_h)
        with self.assertRaises(AssertionError):
            assert_shot_hook_dirties(broken)


if __name__ == "__main__":
    unittest.main()
