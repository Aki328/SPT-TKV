"""The shared loot store: one authoritative LootItems read, many consumers.

Why this file exists. `GameWorld.OnLootSpawn` is hooked at boot and publishes
`game_state::loot_spawn_dirty`, but that flag is consumed in exactly ONE place
(EspModule's loose-loot scan). Four other modules re-read
`GameWorld.LootItems._iteration` on their own 250/500/1500 ms clocks and never
see the signal. This is the same shape the 11 `AllAlivePlayersList` walks were
in before `87f8dff63` -- and the same fix: a mod-owned store maintained by the
game's signal, with weak links, a slow authoritative heal and an epoch clear.

This is a text/shape check, not a behaviour check: it cannot prove the store
holds the right objects (that needs the game). Conventions borrowed from
test_chams_scan_accounting.py and test_scene_search_consolidation.py: comments
are stripped before matching, and locators are anchored on content never on a
line number.

Scope of this first stage: the store itself, the hook that feeds it, and the
Chams loot scan as the first consumer. The other three walkers are pinned as
they are converted.
"""

import re
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
ADDONS = REPO / "TarkovAddons"
EFT_API = ADDONS / "module" / "eft_api.h"
CHAMS = ADDONS / "module" / "impl" / "ChamsModule.cpp"
ESP = ADDONS / "module" / "impl" / "EspModule.cpp"
WORLD = ADDONS / "module" / "impl" / "WorldModule.cpp"

_COMMENT_BLOCK = re.compile(r"/\*.*?\*/", re.S)
_COMMENT_LINE = re.compile(r"//[^\n]*")


def stripped(text: str) -> str:
    """A checker that can pass on a comment is not a checker."""
    return _COMMENT_LINE.sub("", _COMMENT_BLOCK.sub("", text))


def namespace_body(text: str, name: str, required: str | None = None) -> str:
    """The namespace body containing `required`.

    There is a forward declaration of loot_items before the OnLootSpawn hook,
    so "the first namespace with that name" is not "the store".
    """
    bodies = []
    for m in re.finditer(r"namespace\s+" + re.escape(name) + r"\s*\{", text):
        depth = 1
        i = m.end()
        while i < len(text) and depth:
            if text[i] == "{":
                depth += 1
            elif text[i] == "}":
                depth -= 1
            i += 1
        if depth:
            raise AssertionError(f"namespace {name} is not closed")
        bodies.append(text[m.end():i - 1])
    for body in bodies:
        if required is None or required in body:
            return body
    raise AssertionError(f"namespace {name} with {required!r} is missing")


def function_body(text: str, signature: str) -> str:
    m = re.search(re.escape(signature), text)
    if not m:
        raise AssertionError(f"function {signature!r} is missing")
    open_at = text.find("{", m.end())
    if open_at < 0:
        raise AssertionError(f"function {signature!r} has no body")
    depth = 1
    i = open_at + 1
    while i < len(text) and depth:
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
        i += 1
    if depth:
        raise AssertionError(f"function {signature!r} has an unclosed body")
    return text[open_at + 1:i - 1]


def assert_store_shape(eft_api: str) -> None:
    text = stripped(eft_api)
    ns = namespace_body(text, "loot_items", required="uintptr_t key")

    assert re.search(r"\buintptr_t\s+key\b", ns), (
        "the loot store is not keyed by object address -- identity is what every "
        "consumer already uses, and what the heal reconciles against"
    )
    assert "il2cpp::weak_link" in ns, (
        "the loot store holds raw pointers: a collected LootItem whose address was "
        "recycled passes every klass heuristic and reads as a live item"
    )
    assert re.search(r"\bfor_each_live\s*\(", ns), (
        "the store has no read side -- consumers still have to walk the game list"
    )
    assert re.search(r"\bmaybe_heal\s*\(", ns), (
        "the store has no cadence: the authoritative read would happen every frame"
    )

    # The authoritative field reads live on the cadence side (maybe_heal), not
    # in heal_from_list, so a consumer can never trigger a managed read itself.
    function_body(ns, "inline void heal_from_list(")
    maybe = function_body(ns, "inline void maybe_heal(")
    assert '"LootItems"' in maybe and '"_iteration"' in maybe, (
        "maybe_heal does not re-read GameWorld.LootItems._iteration -- that list is "
        "the authoritative membership the hooks cannot supply (despawn is unsignalled)"
    )
    assert "bound_epoch" in ns, (
        "the store is not bound to world_epoch: a raid-to-raid transit would keep "
        "the previous world's LootItem slots"
    )


def assert_hook_feeds_store(eft_api: str) -> None:
    body = function_body(stripped(eft_api), "inline void hk_game_world_on_loot_spawn(")
    assert re.search(r"loot_items\s*::\s*note_spawn\s*\(\s*\)", body), (
        "OnLootSpawn does not publish the store's spawn signal -- the store would "
        "only discover new loot on the slow heal"
    )
    assert "mark_loot_spawn_dirty" in body, (
        "the ESP's existing dirty flag was removed: it still has its own scan and "
        "must keep its signal until that scan is migrated too"
    )


def assert_chams_uses_store(chams: str) -> None:
    body = function_body(stripped(chams), "void ChamsModule::scan_item_chams(")
    assert re.search(r"loot_items\s*::\s*maybe_heal\s*\(", body), (
        "the Chams loot scan does not heal the shared store -- it is still walking "
        "the game list on its own 250 ms clock"
    )
    assert re.search(r"loot_items\s*::\s*live_view\s*\(", body), (
        "the Chams loot scan does not read the store's live view"
    )
    assert '"LootItems"' not in body and '"_iteration"' not in body, (
        "the Chams loot scan still reads GameWorld.LootItems._iteration directly -- "
        "the duplicate per-tick walk the shared store exists to remove"
    )

    # The OFF edge / 8 s re-paint sweep walks the same list. It must share the
    # store too, or the module still has two independent clocks on one list.
    restore = function_body(stripped(chams), "void ChamsModule::unpaint_all_items(")
    assert re.search(r"loot_items\s*::\s*maybe_heal\s*\(", restore), (
        "the item-chams restore sweep still re-reads the game list on its own clock"
    )
    assert re.search(r"loot_items\s*::\s*live_view\s*\(", restore), (
        "the item-chams restore sweep does not read the shared store's live view"
    )
    assert '"LootItems"' not in restore and '"_iteration"' not in restore, (
        "the item-chams restore sweep still holds a direct LootItems read"
    )


def assert_walker_uses_store(text: str, signature: str, label: str) -> None:
    body = function_body(stripped(text), signature)
    assert re.search(r"loot_items\s*::\s*maybe_heal\s*\(", body), (
        f"{label} does not heal the shared loot store -- it still walks "
        "GameWorld.LootItems on its own clock"
    )
    assert re.search(r"loot_items\s*::\s*live_view\s*\(", body), (
        f"{label} does not read the shared store's live view"
    )
    assert '"LootItems"' not in body and '"_iteration"' not in body, (
        f"{label} still holds a direct LootItems._iteration read"
    )


def assert_esp_corpse_registry_uses_store(esp: str) -> None:
    assert_walker_uses_store(esp, "void EspModule::scan_corpse_registry(", "the ESP corpse registry")


def assert_esp_radar_corpse_uses_store(esp: str) -> None:
    assert_walker_uses_store(
        esp, "void EspModule::scan_bot_corpses_for_minimap(", "the radar bot-corpse scan")


def assert_world_preview_uses_store(world: str) -> None:
    assert_walker_uses_store(
        world, "void WorldModule::refresh_loot_teleport_preview(", "the loot-teleport preview")


class TestLootItemsStore(unittest.TestCase):
    def setUp(self):
        self.eft_api = EFT_API.read_text(encoding="utf-8", errors="replace")
        self.chams = CHAMS.read_text(encoding="utf-8", errors="replace")
        self.esp = ESP.read_text(encoding="utf-8", errors="replace")
        self.world = WORLD.read_text(encoding="utf-8", errors="replace")

    def test_store_shape(self):
        assert_store_shape(self.eft_api)

    def test_hook_feeds_store(self):
        assert_hook_feeds_store(self.eft_api)

    def test_chams_uses_store(self):
        assert_chams_uses_store(self.chams)

    def test_esp_corpse_registry_uses_store(self):
        assert_esp_corpse_registry_uses_store(self.esp)

    def test_esp_radar_corpse_uses_store(self):
        assert_esp_radar_corpse_uses_store(self.esp)

    def test_world_preview_uses_store(self):
        assert_world_preview_uses_store(self.world)

    # ---- negative controls: restore the old shape and watch each check go red

    def test_negative_control_raw_slots_are_caught(self):
        # The forward declaration comes first, and alive_players (between it
        # and the definition) has an identical slot struct -- anchor on the
        # definition's `struct slot`, or the control goes red for the wrong
        # reason.
        m = re.search(r"namespace\s+loot_items\s*\{\s*struct\s+slot", self.eft_api)
        start = m.end()
        broken = self.eft_api[:start] + self.eft_api[start:].replace(
            "il2cpp::weak_link link;", "Il2CppObject* link;", 1)
        with self.assertRaises(AssertionError):
            assert_store_shape(broken)

    def test_negative_control_chams_direct_walk_is_caught(self):
        broken = self.chams.replace(
            'eft_api::loot_items::live_view();',
            'game_world_instance.get_field<Il2CppObject*>("_iteration");', 1)
        with self.assertRaises(AssertionError):
            assert_chams_uses_store(broken)

    def test_negative_control_hook_without_signal_is_caught(self):
        broken = self.eft_api.replace(
            "loot_items::note_spawn();", "", 1)
        with self.assertRaises(AssertionError):
            assert_hook_feeds_store(broken)
