"""Tier 1 getter -> verified-offset migrations must stay migrated. 2026-12-15.

THE CLAIM THIS POLICES. `docs/DONATED_OFFSETS_STATUS.md` classifies five
auto-property getters as safe to read from their backing fields on the VERIFIED
1.3.5.1.48982 build, and a second wave (2026-12-15) of getters proven pure
field returns against 1.3.5.1.49322 DiffableCs/ISIL/PDB. Each was a managed
call in a per-frame path:

    get_Quests                     eft_api::refresh_active_quest_item_ids
    get_Id (on QuestTemplate)      eft_api::refresh_active_quest_item_ids
    get_ProceduralWeaponAnimation  eft_camera::get_scope_zoom
    get_DelaysModels               WorldModule::refresh_game_spawn_queue
    get_Inventory                  WeaponBuilderModule::refresh_weapons
    get_QuestController            eft_api::refresh_active_quest_item_ids (+3 sites)
    get_ProgressCheckers           quest_objectives::progress_checkers (+2 sites)
    get_AdjustableOpticData        eft_camera::get_scope_zoom
    get_Count / get_CreatedTime    WorldModule::refresh_game_spawn_queue

Each must now use a game_structs constant whose value came from dump.cs
135148982 (wave 1) or 49322 DiffableCs/ISIL/PDB (wave 2), and must no longer
resolve/invoke that getter in its function.

WHY COMMENTS ARE BLANKED. These call sites now carry long comments naming the
getter they replaced ("get_Quests is a compiler-generated auto-property...").
A raw search would satisfy itself on the explanation. Every assertion below
runs on comment-stripped text.

WHY THE FUNCTION IS EXTRACTED. `get_Id` and `get_Inventory` are resolved
elsewhere in the same files (e.g. eft_api.h:10296, WeaponBuilderModule.cpp:252).
A whole-file absence check would demand unrelated migrations and hide a
regression in the one function that matters. The function body is found by
brace matching from its definition, not by a line number.
"""

from __future__ import annotations

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
MODULE = ROOT / "TarkovAddons" / "module"
GAME_STRUCTS = MODULE / "game_structs.h"

# (relative path, function, getters that must be gone, constants that must be present)
SITES = [
    (
        "eft_api.h",
        "refresh_active_quest_item_ids",
        ["get_Quests", "get_Id", "get_QuestController", "get_ProgressCheckers"],
        [
            "game_structs::QuestController::quests",
            "game_structs::QuestTemplate::id",
            "game_structs::Player::quest_controller",
            "game_structs::Conditional::progress_checkers",
        ],
    ),
    (
        "eft_camera.h",
        "get_scope_zoom",
        ["get_ProceduralWeaponAnimation", "get_AdjustableOpticData"],
        [
            "game_structs::Player::procedural_weapon_animation",
            "game_structs::SightComponent::adjustable_optic_data",
        ],
    ),
    (
        "impl/WorldModule.cpp",
        "refresh_game_spawn_queue",
        ["get_DelaysModels", "get_Count", "get_CreatedTime"],
        [
            "game_structs::SpawnDelaysService::delays_models",
            "game_structs::SpawnDelayModel::count",
            "game_structs::SpawnDelayModel::created_time",
        ],
    ),
    (
        "impl/WeaponBuilderModule.cpp",
        "refresh_weapons",
        ["get_Inventory"],
        ["game_structs::InventoryController::inventory"],
    ),
    (
        "quest_objectives.h",
        "progress_checkers",
        ["get_ProgressCheckers"],
        ["game_structs::Conditional::progress_checkers"],
    ),
    (
        "quest_esp.h",
        "find_progress_checker",
        ["get_ProgressCheckers"],
        ["game_structs::Conditional::progress_checkers"],
    ),
    (
        "quest_esp.h",
        "foreach_outstanding_condition",
        ["get_QuestController", "get_Quests"],
        [
            "game_structs::Player::quest_controller",
            "game_structs::QuestController::quests",
        ],
    ),
    (
        "final_ending_map.h",
        "probe",
        ["get_QuestController"],
        ["game_structs::Player::quest_controller"],
    ),
    (
        "impl/QuestModule.cpp",
        "gameworld_update",
        ["get_QuestController", "get_Profile", "get_Quests"],
        [
            "game_structs::Player::quest_controller",
            "game_structs::Player::profile",
            "game_structs::QuestController::quests",
        ],
    ),
    (
        "impl/EspModule.cpp",
        "matches_loot_teleport_filter",
        ["get_Profile"],
        ["game_structs::Player::profile"],
    ),
    (
        "impl/LootTeleportModule.cpp",
        "matches_filter",
        ["get_Profile"],
        ["game_structs::Player::profile"],
    ),
    (
        "impl/SeasonalPerksModule.cpp",
        "gameworld_update",
        ["get_Profile"],
        ["game_structs::Player::profile"],
    ),
    (
        "impl/ItemModule.cpp",
        "gameworld_update",
        ["get_Profile"],
        ["game_structs::Player::profile"],
    ),
    (
        "impl/AimbotModule.cpp",
        "gameworld_update",
        ["get_Profile"],
        ["game_structs::Player::profile"],
    ),
    (
        "impl/WorldModule.cpp",
        "gameworld_update",
        ["get_Profile"],
        ["game_structs::Player::profile"],
    ),
    (
        "impl/WorldModule.cpp",
        "try_set_movement_transform_pos",
        ["get_MovementContext"],
        ["game_structs::Player::movement_context"],
    ),
    (
        "optics_lens_pipeline.h",
        "resolve_fov_nodes",
        ["get_PlayerBody"],
        ["game_structs::Player::player_body"],
    ),
    (
        "impl/ChamsModule.cpp",
        "collect_player_renderers",
        ["get_PlayerBody"],
        ["game_structs::Player::player_body"],
    ),
]

# (struct, member, verified offset)
CONSTANTS = [
    ("QuestController", "quests", 0x68),
    ("QuestTemplate", "id", 0x10),
    ("Player", "procedural_weapon_animation", 0x3C0),
    ("SpawnDelaysService", "delays_models", 0x28),
    ("InventoryController", "inventory", 0x100),
    ("Player", "quest_controller", 0xB38),
    ("SightComponent", "adjustable_optic_data", 0x20),
    ("Conditional", "progress_checkers", 0x40),
    ("SpawnDelayModel", "count", 0x20),
    ("SpawnDelayModel", "created_time", 0x34),
    ("Player", "profile", 0xAB0),
    ("Player", "movement_context", 0x60),
    ("Player", "player_body", 0x1A0),
]


def strip_comments(text: str) -> str:
    """Blank C++ comments, preserving line structure and string literals."""
    text = re.sub(r"/\*.*?\*/", lambda m: re.sub(r"[^\n]", " ", m.group(0)), text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def _braced(src: str, opening: int) -> str:
    # Braces inside string/char literals (logger format strings, "{" text)
    # must not move the depth counter, or extraction stops mid-function.
    depth = 0
    i = opening
    n = len(src)
    while i < n:
        c = src[i]
        if c in ('"', "'"):
            quote = c
            i += 1
            while i < n:
                if src[i] == "\\":
                    i += 2
                    continue
                if src[i] == quote:
                    i += 1
                    break
                i += 1
            continue
        if c == "{":
            depth += 1
        elif c == "}":
            depth -= 1
            if depth == 0:
                return src[opening : i + 1]
        i += 1
    raise AssertionError("unmatched braces")


def _function_body(src: str, name: str) -> str:
    """Return the body of `name(...) { ... }`, skipping call sites before it.

    A call site followed by a bare block (`obj.name(); { ... }`) can satisfy
    the brace test below and extract the wrong body, so member-access calls
    (preceded by `.` or `>`) are skipped in favour of a qualified/free
    definition. Falls back to the legacy first-match scan if none qualifies.
    """
    needle = name + "("

    def scan(skip_member_calls: bool) -> str | None:
        pos = 0
        while True:
            i = src.find(needle, pos)
            if i < 0:
                return None
            if skip_member_calls and i > 0 and src[i - 1] in ".>":
                pos = i + 1
                continue
            depth = 0
            close = -1
            for j in range(i + len(name), len(src)):
                if src[j] == "(":
                    depth += 1
                elif src[j] == ")":
                    depth -= 1
                    if depth == 0:
                        close = j
                        break
            if close < 0:
                raise AssertionError(f"{name}: unmatched parentheses")
            k = close + 1
            while k < len(src) and src[k].isspace():
                k += 1
            if k < len(src) and src[k] == "{":
                return _braced(src, k)
            pos = i + 1  # a call site, not the definition

    body = scan(skip_member_calls=True)
    if body is None:
        body = scan(skip_member_calls=False)
    if body is None:
        raise AssertionError(f"{name}: no function definition found")
    return body


def _struct_body(src: str, name: str) -> str:
    anchor = "struct " + name
    i = src.find(anchor)
    if i < 0:
        raise AssertionError(f"{name}: no struct definition found")
    k = i + len(anchor)
    while k < len(src) and src[k].isspace():
        k += 1
    if src[k] != "{":
        raise AssertionError(f"{name}: no opening brace after struct declaration")
    return _braced(src, k)


class Tier1GetterOffsets(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.structs = strip_comments(GAME_STRUCTS.read_text(encoding="utf-8"))

    def test_verified_constants_present(self):
        for struct, member, offset in CONSTANTS:
            with self.subTest(struct=struct, member=member):
                body = _struct_body(self.structs, struct)
                pattern = rf"\b{re.escape(member)}\s*=\s*0x{offset:X}\b"
                self.assertRegex(
                    body,
                    pattern,
                    f"game_structs.h::{struct}::{member} is not 0x{offset:X} "
                    f"(the verified 48982 dump.cs offset)",
                )

    def test_provenance_comments_present(self):
        raw = GAME_STRUCTS.read_text(encoding="utf-8")
        for struct, _member, _offset in CONSTANTS:
            with self.subTest(struct=struct):
                body = _struct_body(raw, struct)
                self.assertTrue(
                    "dump.cs:" in body or "DiffableCs" in body,
                    f"game_structs.h::{struct} has no dump.cs/DiffableCs provenance comment",
                )

    def test_hot_functions_do_not_resolve_getters(self):
        for rel, func, forbidden, required in SITES:
            with self.subTest(file=rel, function=func):
                path = MODULE / rel
                body = strip_comments(path.read_text(encoding="utf-8"))
                body = _function_body(body, func)
                for getter in forbidden:
                    self.assertNotIn(
                        '"' + getter + '"',
                        body,
                        f"{rel}::{func} still resolves/invokes \"{getter}\" "
                        f"instead of reading its verified backing-field offset",
                    )
                for constant in required:
                    self.assertIn(
                        constant,
                        body,
                        f"{rel}::{func} does not use {constant}",
                    )


if __name__ == "__main__":
    unittest.main()
