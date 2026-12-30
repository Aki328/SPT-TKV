"""The held-and-dereferenced caches must read the GC's weak link, not a klass heuristic.

THE DEFECT THIS EXISTS TO KEEP FIXED
====================================

A raw Il2CppObject* stored in the manual-mapped DLL's .data/.bss is NOT a GC
root, so the collector can free the object and recycle its address. The klass
heuristics (is_il2cpp_object_likely_valid / is_live_object) inspect the object's
CURRENT contents, and a recycled object -- a different live object now wearing
the address -- has valid contents, so every one of those checks passes and the
dereference proceeds through garbage. The only authoritative "is THIS object
still alive?" signal is the GC's own disappearing link (weak_link / the
weak_object_handle oracle).

This file grows one assert-group per migrated site. Each group pins the shape:
the cache is a weak handle, the dereference reads `live()` (the oracle), and the
klass heuristic survives ONLY on the untracked degrade path (older profile),
never as the primary gate.

WHY A TEXT TEST
---------------
The defect is a statement about which check sits before which dereference, and
the failure (write/read through a recycled object) is not observable without a
live game + a forced GC. Same tool and same honesty rules as
test_aimbot_shot_origin.py: comments/strings stripped before matching, negative
controls that re-introduce each defect and MUST fail.
"""

from __future__ import annotations

import re
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
PLAYER_ACTIONS_H = REPO / "TarkovAddons" / "module" / "impl" / "PlayerActionsModule.h"
PLAYER_ACTIONS_CPP = REPO / "TarkovAddons" / "module" / "impl" / "PlayerActionsModule.cpp"
DOORS_H = REPO / "TarkovAddons" / "module" / "impl" / "DoorsModule.h"
DOORS_CPP = REPO / "TarkovAddons" / "module" / "impl" / "DoorsModule.cpp"
FINAL_ENDING_H = REPO / "TarkovAddons" / "module" / "final_ending_map.h"
SPT_FINAL_MISSION_H = REPO / "TarkovAddons" / "module" / "spt_final_mission_director.h"
PLAYER_MODULE_H = REPO / "TarkovAddons" / "module" / "impl" / "PlayerModule.h"
PLAYER_MODULE_CPP = REPO / "TarkovAddons" / "module" / "impl" / "PlayerModule.cpp"
QUEST_ESP_H = REPO / "TarkovAddons" / "module" / "quest_esp.h"
ICEBREAKER_H = REPO / "TarkovAddons" / "module" / "impl" / "IcebreakerScenarioModule.h"
ICEBREAKER_CPP = REPO / "TarkovAddons" / "module" / "impl" / "IcebreakerScenarioModule.cpp"
EFT_API_H = REPO / "TarkovAddons" / "module" / "eft_api.h"
COMMON_HOOKS_H = REPO / "TarkovAddons" / "module" / "common_hooks.h"
COMMON_HOOKS_CPP = REPO / "TarkovAddons" / "module" / "common_hooks.cpp"
ASSET_BUNDLES_H = REPO / "TarkovAddons" / "assets" / "asset_bundles.h"
ITEM_MODULE_H = REPO / "TarkovAddons" / "module" / "impl" / "ItemModule.h"
CHAMS_H = REPO / "TarkovAddons" / "module" / "impl" / "ChamsModule.h"
CHAMS_CPP = REPO / "TarkovAddons" / "module" / "impl" / "ChamsModule.cpp"

_COMMENTS_AND_LITERALS = re.compile(
    r'"(?:\\.|[^"\\])*"'
    r"|'(?:\\.|[^'\\])*'"
    r"|/\*.*?\*/"
    r"|//[^\n]*",
    re.DOTALL,
)


def code_only(text: str) -> str:
    out, pos = [], 0
    for m in _COMMENTS_AND_LITERALS.finditer(text):
        out.append(text[pos : m.start()])
        out.append(" " * (m.end() - m.start()))
        pos = m.end()
    out.append(text[pos:])
    return "".join(out)


# --------------------------------------------------------------------------
# PlayerActionsModule: g_main_player is dereferenced by the mismatch fallbacks.
# --------------------------------------------------------------------------


def assert_main_player_is_a_weak_handle(header: str) -> None:
    """g_main_player must be a weak handle, not a raw cached pointer.

    It is dereferenced by is_local_animator / is_local_body_animator (the
    get_HandsController / PlayerAnimator fallback walks), so a raw pointer there
    is the recycled-object dereference this sweep exists to close.
    """
    code = code_only(header)
    assert re.search(r"\bil2cpp::weak_object_handle\s+g_main_player\s*;", code), (
        "g_main_player is not declared as il2cpp::weak_object_handle"
    )
    assert not re.search(r"\bIl2CppObject\s*\*\s*g_main_player\s*=", code), (
        "g_main_player is still a raw Il2CppObject*"
    )


def assert_fallbacks_read_the_oracle(header: str) -> None:
    """The fallback walks must dereference g_main_player.live(), not the raw handle.

    `g_main_player.live()` is the GC's disappearing-link answer; a raw read of the
    handle (or an is_il2cpp_object_likely_valid on it) is the old heuristic that a
    recycled player address passes.
    """
    code = code_only(header)
    assert code.count("g_main_player.live()") >= 2, (
        "the two mismatch fallbacks do not both read g_main_player.live()"
    )
    # The klass heuristic may only survive on the untracked degrade path, applied
    # to the LOCAL the oracle returned -- never directly to the handle.
    assert "is_il2cpp_object_likely_valid(g_main_player)" not in code, (
        "a fallback still applies the klass heuristic directly to the g_main_player handle"
    )


def assert_acquire_and_reset_are_weak_ops(cpp: str) -> None:
    """The acquire/reset points must attach()/reset() the handle, not raw-assign it.

    `g_main_player = obj` and `g_main_player = nullptr` cannot compile against a
    weak_object_handle (its assignment is deleted), so a revert that keeps the raw
    assignment is caught by the text check before the build.
    """
    code = code_only(cpp)
    assert "g_main_player.attach(" in code, (
        "gameworld_update does not attach() the fresh MainPlayer to the handle"
    )
    assert "g_main_player.reset()" in code, (
        "reset_local_identity does not reset() the handle"
    )
    assert not re.search(r"g_main_player\s*=\s*(?:nullptr|main_player\.get_instance\(\))", code), (
        "g_main_player is still raw-assigned instead of attach()/reset()"
    )


def test_main_player_is_a_weak_handle():
    assert_main_player_is_a_weak_handle(PLAYER_ACTIONS_H.read_text(encoding="utf-8", errors="replace"))


def test_fallbacks_read_the_oracle():
    assert_fallbacks_read_the_oracle(PLAYER_ACTIONS_H.read_text(encoding="utf-8", errors="replace"))


def test_acquire_and_reset_are_weak_ops():
    assert_acquire_and_reset_are_weak_ops(PLAYER_ACTIONS_CPP.read_text(encoding="utf-8", errors="replace"))


# --------------------------------------------------------------------------
# negative controls
# --------------------------------------------------------------------------


def test_negative_control_raw_pointer_is_caught():
    broken = PLAYER_ACTIONS_H.read_text(encoding="utf-8", errors="replace").replace(
        "inline il2cpp::weak_object_handle g_main_player;",
        "inline Il2CppObject* g_main_player = nullptr;",
    )
    with pytest.raises(AssertionError):
        assert_main_player_is_a_weak_handle(broken)


def test_negative_control_heuristic_gate_is_caught():
    # Restore the old shape: the fallback re-validates the raw handle with the
    # klass heuristic instead of reading the oracle.
    broken = PLAYER_ACTIONS_H.read_text(encoding="utf-8", errors="replace").replace(
        "Il2CppObject* main_player = g_main_player.live();\n"
        "        if (!main_player) return false;\n"
        "        if (!g_main_player.gc_tracked()\n"
        "            && !eft_api::is_il2cpp_object_likely_valid(main_player))\n"
        "            return false;",
        "if (!g_main_player) return false;\n"
        "        if (!eft_api::is_il2cpp_object_likely_valid(g_main_player)) return false;\n"
        "        Il2CppObject* main_player = g_main_player;",
    )
    with pytest.raises(AssertionError):
        assert_fallbacks_read_the_oracle(broken)


def test_negative_control_raw_assign_is_caught():
    broken = PLAYER_ACTIONS_CPP.read_text(encoding="utf-8", errors="replace").replace(
        "player_actions_hooks::g_main_player.attach(main_player.get_instance());",
        "player_actions_hooks::g_main_player = main_player.get_instance();",
    )
    with pytest.raises(AssertionError):
        assert_acquire_and_reset_are_weak_ops(broken)


# --------------------------------------------------------------------------
# DoorsModule: g_main_player_ is dereferenced (get_RaidId) on the unlock path.
# --------------------------------------------------------------------------


def assert_doors_player_is_a_weak_handle(header: str) -> None:
    code = code_only(header)
    assert re.search(r"\bil2cpp::weak_object_handle\s+g_main_player_\s*;", code), (
        "DoorsModule::g_main_player_ is not a weak_object_handle"
    )
    assert not re.search(r"\bIl2CppObject\s*\*\s*g_main_player_\s*=", code), (
        "DoorsModule::g_main_player_ is still a raw Il2CppObject*"
    )


def assert_doors_unlock_reads_the_oracle(cpp: str) -> None:
    code = code_only(cpp)
    assert "g_main_player_.live()" in code, (
        "the unlock path does not read g_main_player_.live()"
    )
    assert "g_main_player_.attach(" in code, "gameworld_update does not attach() the player"
    assert "g_main_player_.reset()" in code, "application_update does not reset() the player"
    assert not re.search(r"g_main_player_\s*=", code), (
        "g_main_player_ is still raw-assigned instead of attach()/reset()/live()"
    )


def test_doors_player_is_a_weak_handle():
    assert_doors_player_is_a_weak_handle(DOORS_H.read_text(encoding="utf-8", errors="replace"))


def test_doors_unlock_reads_the_oracle():
    assert_doors_unlock_reads_the_oracle(DOORS_CPP.read_text(encoding="utf-8", errors="replace"))


def test_negative_control_doors_raw_pointer_is_caught():
    broken = DOORS_H.read_text(encoding="utf-8", errors="replace").replace(
        "static inline il2cpp::weak_object_handle g_main_player_;",
        "static inline Il2CppObject* g_main_player_ = nullptr;",
    )
    with pytest.raises(AssertionError):
        assert_doors_player_is_a_weak_handle(broken)


# --------------------------------------------------------------------------
# final_ending_map: probed_zone() is a per-raid cache dereferenced by zone_pairs().
# --------------------------------------------------------------------------


def assert_final_ending_zone_is_a_weak_handle(header: str) -> None:
    code = code_only(header)
    assert re.search(r"\bil2cpp::weak_object_handle\s*&\s*probed_zone\s*\(", code), (
        "probed_zone() no longer returns a weak_object_handle&"
    )
    assert "zone.attach(" in code, "the probe does not attach() the found zone"
    assert "zone = zones[0]" not in code, "the zone is still raw-assigned"
    assert "probed_zone().reset()" in code, "reset() does not reset() the zone"


def test_final_ending_zone_is_a_weak_handle():
    assert_final_ending_zone_is_a_weak_handle(FINAL_ENDING_H.read_text(encoding="utf-8", errors="replace"))


def test_negative_control_final_ending_raw_zone_is_caught():
    broken = FINAL_ENDING_H.read_text(encoding="utf-8", errors="replace").replace(
        "zone.attach(zones[0]);",
        "zone = zones[0];",
    )
    with pytest.raises(AssertionError):
        assert_final_ending_zone_is_a_weak_handle(broken)


# --------------------------------------------------------------------------
# spt_final_mission_director: g_world/g_bank/g_zone are per-raid objects the
# cutscene/evacuation drives dereference.
# --------------------------------------------------------------------------


def assert_final_mission_state_is_weak_handles(header: str) -> None:
    code = code_only(header)
    for member in ("g_world", "g_bank", "g_zone"):
        assert re.search(rf"\bil2cpp::weak_object_handle\s+{member}\s*;", code), (
            f"{member} is not a weak_object_handle"
        )
        assert not re.search(rf"\bIl2CppObject\s*\*\s*{member}\s*=", code), (
            f"{member} is still a raw Il2CppObject*"
        )
    # acquire/reset must go through the handle, not raw assignment.
    assert "g_world.attach(" in code and "g_bank.attach(" in code and "g_zone.attach(" in code, (
        "begin() does not attach() the freshly obtained objects"
    )
    assert "g_world.reset()" in code and "g_bank.reset()" in code and "g_zone.reset()" in code, (
        "reset() does not reset() the handles"
    )


def test_final_mission_state_is_weak_handles():
    assert_final_mission_state_is_weak_handles(
        SPT_FINAL_MISSION_H.read_text(encoding="utf-8", errors="replace")
    )


def test_negative_control_final_mission_raw_world_is_caught():
    broken = SPT_FINAL_MISSION_H.read_text(encoding="utf-8", errors="replace").replace(
        "inline il2cpp::weak_object_handle g_world;   // GameWorld, captured at OnGameStarted",
        "inline Il2CppObject* g_world = nullptr;      // GameWorld, captured at OnGameStarted",
    )
    with pytest.raises(AssertionError):
        assert_final_mission_state_is_weak_handles(broken)


# --------------------------------------------------------------------------
# PlayerModule: fly_main_player is dereferenced every frame by noclip_tick.
# local_health_controller is compare-only (never dereferenced) and stays raw.
# --------------------------------------------------------------------------


def assert_fly_player_is_a_weak_handle(header: str, cpp: str) -> None:
    h, c = code_only(header), code_only(cpp)
    assert re.search(r"\bil2cpp::weak_object_handle\s+fly_main_player\s*;", h), (
        "fly_main_player is not a weak_object_handle"
    )
    assert "fly_main_player.live()" in c, "noclip_tick does not read fly_main_player.live()"
    assert "fly_main_player.attach(" in c, "gameworld_update does not attach() the player"
    assert "fly_main_player.reset()" in c, "application_update does not reset() the player"


def test_fly_player_is_a_weak_handle():
    assert_fly_player_is_a_weak_handle(
        PLAYER_MODULE_H.read_text(encoding="utf-8", errors="replace"),
        PLAYER_MODULE_CPP.read_text(encoding="utf-8", errors="replace"),
    )


def test_negative_control_fly_player_raw_pointer_is_caught():
    broken = PLAYER_MODULE_H.read_text(encoding="utf-8", errors="replace").replace(
        "inline il2cpp::weak_object_handle fly_main_player;",
        "inline Il2CppObject* fly_main_player = nullptr;",
    )
    with pytest.raises(AssertionError):
        assert_fly_player_is_a_weak_handle(
            broken, PLAYER_MODULE_CPP.read_text(encoding="utf-8", errors="replace")
        )


# --------------------------------------------------------------------------
# quest_esp: completion_profile() is a raid-scoped Profile dereferenced by the
# counter probe.
# --------------------------------------------------------------------------


def assert_completion_profile_is_a_weak_handle(header: str) -> None:
    code = code_only(header)
    assert re.search(
        r"\bil2cpp::weak_object_handle\s*&\s*completion_profile\s*\(", code
    ), "completion_profile() no longer returns a weak_object_handle&"
    assert "completion_profile().attach(" in code, "start_collect_cycle does not attach() the profile"
    assert "completion_profile().reset()" in code, "clear_caches does not reset() the profile"
    assert "completion_profile() = nullptr" not in code, "the profile is still raw-assigned"


def test_completion_profile_is_a_weak_handle():
    assert_completion_profile_is_a_weak_handle(QUEST_ESP_H.read_text(encoding="utf-8", errors="replace"))


def test_negative_control_completion_profile_raw_is_caught():
    broken = QUEST_ESP_H.read_text(encoding="utf-8", errors="replace").replace(
        "completion_profile().attach(try_read_obj_field(main_player, \"Profile\"));",
        "completion_profile() = try_read_obj_field(main_player, \"Profile\");",
    )
    with pytest.raises(AssertionError):
        assert_completion_profile_is_a_weak_handle(broken)


# --------------------------------------------------------------------------
# IcebreakerScenarioModule: the dereferenced directors/colliders are weak handles;
# the identity-compared *_client_ refs and last_client_/logged_bank_ stay raw.
# --------------------------------------------------------------------------


def assert_icebreaker_directors_are_weak_handles(header: str, cpp: str) -> None:
    h, c = code_only(header), code_only(cpp)
    for member in ("playable_director_", "cutscene_root_", "scenario_rally_zone_", "scenario_rally_collider_"):
        assert re.search(rf"\bil2cpp::weak_object_handle\s+{member}\s*;", h), (
            f"{member} is not a weak_object_handle"
        )
    assert "il2cpp::weak_object_handle last_server_" in h, "last_server_ is not a weak handle"
    # The identity-compared refs stay raw.
    assert re.search(r"\bIl2CppObject\s*\*\s*playable_director_client_\s*=", h), (
        "playable_director_client_ was wrongly migrated (it is compare-only)"
    )
    assert "last_client_" in h and "logged_bank_" in h, "compare-only members missing"
    # acquire/reset go through the handle, not raw assignment.
    assert "playable_director_.attach(" in c and "cutscene_root_.attach(" in c, (
        "ensure_directors_registered does not attach() the directors"
    )
    assert "scenario_rally_zone_.attach(" in c and "scenario_rally_collider_.attach(" in c, (
        "discover_scenario_trigger does not attach() the rally objects"
    )
    assert "playable_director_.reset()" in c and "scenario_rally_zone_.reset()" in c, (
        "reset_raid does not reset() the directors"
    )


def test_icebreaker_directors_are_weak_handles():
    assert_icebreaker_directors_are_weak_handles(
        ICEBREAKER_H.read_text(encoding="utf-8", errors="replace"),
        ICEBREAKER_CPP.read_text(encoding="utf-8", errors="replace"),
    )


def test_negative_control_icebreaker_raw_director_is_caught():
    broken = ICEBREAKER_H.read_text(encoding="utf-8", errors="replace").replace(
        "inline static il2cpp::weak_object_handle playable_director_;",
        "inline static Il2CppObject *playable_director_ = nullptr;",
    )
    with pytest.raises(AssertionError):
        assert_icebreaker_directors_are_weak_handles(
            broken, ICEBREAKER_CPP.read_text(encoding="utf-8", errors="replace")
        )


# --------------------------------------------------------------------------
# eft_api: exfil_raid_clock's cached_game is a raid-scoped AbstractGame cache
# dereferenced by try_get_field_object.
# --------------------------------------------------------------------------


def assert_exfil_clock_cached_game_is_a_weak_handle(header: str) -> None:
    code = code_only(header)
    assert "static il2cpp::weak_object_handle cached_game;" in code, (
        "cached_game is not a weak_object_handle"
    )
    assert "cached_game.attach(" in code, "the raid clock does not attach() the found game"
    assert "cached_game.reset()" in code, "the raid clock does not reset() the game on raid change"
    assert "cached_game.live()" in code, "the raid clock does not read cached_game.live()"


def test_exfil_clock_cached_game_is_a_weak_handle():
    assert_exfil_clock_cached_game_is_a_weak_handle(EFT_API_H.read_text(encoding="utf-8", errors="replace"))


def test_negative_control_exfil_clock_raw_game_is_caught():
    broken = EFT_API_H.read_text(encoding="utf-8", errors="replace").replace(
        "static il2cpp::weak_object_handle cached_game;",
        "static Il2CppObject* cached_game = nullptr;",
    )
    with pytest.raises(AssertionError):
        assert_exfil_clock_cached_game_is_a_weak_handle(broken)


# --------------------------------------------------------------------------
# common_hooks: asset_bundle_load_object is the AssetBundleCreateRequest held
# across the async load and dereferenced by check_progress.
# --------------------------------------------------------------------------


def assert_asset_bundle_load_is_pinned(header: str, cpp: str) -> None:
    h, c = code_only(header), code_only(cpp)
    assert re.search(r"\bil2cpp::gchandle_owner\s+asset_bundle_load_object\s*;", h), (
        "asset_bundle_load_object is not pinned with gchandle_owner"
    )
    assert c.count("asset_bundle_load_object = try_start_load()") >= 3, (
        "the three try_start_load() sites do not pin the request"
    )
    assert "asset_bundle_load_object = nullptr" in c, "the Failed arm does not release the request"


def test_asset_bundle_load_is_pinned():
    assert_asset_bundle_load_is_pinned(
        COMMON_HOOKS_H.read_text(encoding="utf-8", errors="replace"),
        COMMON_HOOKS_CPP.read_text(encoding="utf-8", errors="replace"),
    )


def test_negative_control_asset_bundle_raw_is_caught():
    broken = COMMON_HOOKS_H.read_text(encoding="utf-8", errors="replace").replace(
        "inline il2cpp::gchandle_owner asset_bundle_load_object;",
        "inline Il2CppObject* asset_bundle_load_object = nullptr;",
    )
    with pytest.raises(AssertionError):
        assert_asset_bundle_load_is_pinned(
            broken, COMMON_HOOKS_CPP.read_text(encoding="utf-8", errors="replace")
        )


# --------------------------------------------------------------------------
# asset_bundles: asset_bundle (the loaded managed wrapper) is PINNED so the GC
# cannot collect it between raids and recycle its address into a live Unity object
# that is_unity_object_alive() would then wrongly accept.
# --------------------------------------------------------------------------


def assert_asset_bundle_is_pinned(header: str) -> None:
    code = code_only(header)
    assert re.search(r"\bil2cpp::gchandle_owner\s+asset_bundle\s*;", code), (
        "asset_bundle is not pinned with gchandle_owner"
    )
    assert not re.search(r"\bIl2CppObject\s*\*\s*asset_bundle\s*;", code), (
        "asset_bundle is still a raw Il2CppObject* (collectable between raids)"
    )


def test_asset_bundle_is_pinned():
    assert_asset_bundle_is_pinned(ASSET_BUNDLES_H.read_text(encoding="utf-8", errors="replace"))


def test_negative_control_asset_bundle_raw_wrapper_is_caught():
    broken = ASSET_BUNDLES_H.read_text(encoding="utf-8", errors="replace").replace(
        "inline il2cpp::gchandle_owner asset_bundle;",
        "inline Il2CppObject* asset_bundle;",
    )
    with pytest.raises(AssertionError):
        assert_asset_bundle_is_pinned(broken)


# --------------------------------------------------------------------------
# item_factory and the chams shader cache: single/collection caches of pure
# Il2CppObject* are pinned so the GC cannot collect them out from under a deref.
# --------------------------------------------------------------------------


def assert_item_factory_is_pinned(header: str) -> None:
    code = code_only(header)
    assert re.search(r"\bil2cpp::gchandle_owner\s+item_factory\s*;", code), (
        "item_factory is not pinned with gchandle_owner"
    )
    assert not re.search(r"\bIl2CppObject\s*\*\s*item_factory\s*;", code), (
        "item_factory is still a raw Il2CppObject*"
    )


def assert_shader_cache_values_are_pinned(header: str) -> None:
    code = code_only(header)
    assert re.search(
        r"std::unordered_map<int,\s*il2cpp::gchandle_owner>\s+item_shader_cache_", code
    ), "item_shader_cache_ values are not pinned (gchandle_owner)"
    assert not re.search(
        r"std::unordered_map<int,\s*Il2CppObject\s*\*>\s+item_shader_cache_", code
    ), "item_shader_cache_ still holds raw Il2CppObject* values"


def test_item_factory_is_pinned():
    assert_item_factory_is_pinned(ITEM_MODULE_H.read_text(encoding="utf-8", errors="replace"))


def test_shader_cache_values_are_pinned():
    assert_shader_cache_values_are_pinned(CHAMS_H.read_text(encoding="utf-8", errors="replace"))


def test_negative_control_item_factory_raw_is_caught():
    broken = ITEM_MODULE_H.read_text(encoding="utf-8", errors="replace").replace(
        "inline il2cpp::gchandle_owner item_factory;",
        "inline Il2CppObject* item_factory;",
    )
    with pytest.raises(AssertionError):
        assert_item_factory_is_pinned(broken)


def test_negative_control_shader_cache_raw_is_caught():
    broken = CHAMS_H.read_text(encoding="utf-8", errors="replace").replace(
        "std::unordered_map<int, il2cpp::gchandle_owner> item_shader_cache_;",
        "std::unordered_map<int, Il2CppObject*> item_shader_cache_;",
    )
    with pytest.raises(AssertionError):
        assert_shader_cache_values_are_pinned(broken)


# --------------------------------------------------------------------------
# ChamsModule: the three saved-material maps (item / container / player skin)
# hold weak_object_handle entries; the restore and paint paths pin()/live() the
# oracle before set_materials / set_mainTexture.
# --------------------------------------------------------------------------


def assert_chams_saved_materials_are_weak(header: str) -> None:
    code = code_only(header)
    assert re.search(
        r"std::unordered_map<uintptr_t,\s*std::vector<std::vector<il2cpp::weak_object_handle>>>\s+original_item_materials",
        code,
    ), "original_item_materials values are not weak_object_handle"
    assert re.search(
        r"std::unordered_map<uintptr_t,\s*std::vector<std::vector<il2cpp::weak_object_handle>>>\s+original_container_materials",
        code,
    ), "original_container_materials values are not weak_object_handle"
    assert re.search(r"std::vector<il2cpp::weak_object_handle>\s+renderers\s*;", code), (
        "player_skin_save::renderers is not a weak_object_handle vector"
    )
    assert re.search(r"std::vector<std::vector<il2cpp::weak_object_handle>>\s+materials\s*;", code), (
        "player_skin_save::materials is not a weak_object_handle vector"
    )


def assert_chams_saved_materials_are_pinned_at_the_write_site(cpp: str) -> None:
    code = code_only(cpp)
    assert "saved_h.pin()" in code, (
        "restore_renderer_list does not pin() the saved material before set_materials"
    )
    assert "original_material->live()" in code, (
        "apply_chams_to_material does not read the weak oracle (live()) before set_mainTexture"
    )
    assert ".attach(shared_elems[m])" in code, (
        "capture_renderer_materials does not attach() the material at capture time"
    )


def test_chams_saved_materials_are_weak():
    assert_chams_saved_materials_are_weak(CHAMS_H.read_text(encoding="utf-8", errors="replace"))


def test_chams_saved_materials_are_pinned_at_the_write_site():
    assert_chams_saved_materials_are_pinned_at_the_write_site(
        CHAMS_CPP.read_text(encoding="utf-8", errors="replace")
    )


def test_negative_control_chams_raw_materials_are_caught():
    broken = CHAMS_H.read_text(encoding="utf-8", errors="replace").replace(
        "std::unordered_map<uintptr_t, std::vector<std::vector<il2cpp::weak_object_handle>>> original_item_materials =",
        "std::unordered_map<uintptr_t, std::vector<std::vector<Il2CppObject*>>> original_item_materials =",
    )
    with pytest.raises(AssertionError):
        assert_chams_saved_materials_are_weak(broken)


def test_negative_control_chams_restore_raw_store_is_caught():
    broken = CHAMS_CPP.read_text(encoding="utf-8", errors="replace").replace(
        "original = saved_h.pin();",
        "original = nullptr;",
    )
    with pytest.raises(AssertionError):
        assert_chams_saved_materials_are_pinned_at_the_write_site(broken)


# --------------------------------------------------------------------------
# PlayerActionsModule: the beacon/handler field writes (set_field) pin their
# write target through a weak oracle.
# --------------------------------------------------------------------------


def assert_beacon_and_handler_pin_the_write_target(header: str) -> None:
    code = code_only(header)
    assert "beacon_held.pin()" in code, "hk_beacon_timer does not pin() the beacon"
    assert "beacon_held.attach(" in code, "hk_beacon_timer does not attach() the beacon"
    assert "handler_held.pin()" in code, "hk_plant_trigger does not pin() the handler"
    assert "handler_held.attach(" in code, "hk_plant_trigger does not attach() the handler"


def test_beacon_and_handler_pin_the_write_target():
    assert_beacon_and_handler_pin_the_write_target(
        PLAYER_ACTIONS_H.read_text(encoding="utf-8", errors="replace")
    )


def test_negative_control_beacon_raw_set_field_is_caught():
    broken = PLAYER_ACTIONS_H.read_text(encoding="utf-8", errors="replace").replace(
        "Il2CppObject* held_beacon = beacon_held.pin();",
        "Il2CppObject* held_beacon = beacon;",
    )
    with pytest.raises(AssertionError):
        assert_beacon_and_handler_pin_the_write_target(broken)


# --------------------------------------------------------------------------
# eft_api::alive_players: the event-driven alive set holds weak links, not raw
# player pointers. note_registered attaches at obtain time; for_each_live and
# live_count read link.get() (the GC's authoritative disappearing-link answer).
# --------------------------------------------------------------------------


def assert_alive_players_slot_is_a_weak_link(header: str) -> None:
    code = code_only(header)
    assert re.search(r"\bil2cpp::weak_link\s+link\s*;", code), (
        "alive_players::slot does not hold an il2cpp::weak_link"
    )
    assert not re.search(r"\bIl2CppObject\s*\*\s*link\s*;", code), (
        "alive_players::slot still holds a raw Il2CppObject*"
    )


def assert_alive_players_reads_the_oracle(header: str) -> None:
    code = code_only(header)
    assert "link.acquire(" in code, (
        "note_registered does not attach() the weak link at obtain time"
    )
    assert "s.link.get()" in code, (
        "for_each_live / live_count do not read the weak oracle (link.get())"
    )
    assert "it->link.get()" in code, (
        "heal_from_list does not read the weak oracle before the membership sweep"
    )


def test_alive_players_slot_is_a_weak_link():
    assert_alive_players_slot_is_a_weak_link(EFT_API_H.read_text(encoding="utf-8", errors="replace"))


def test_alive_players_reads_the_oracle():
    assert_alive_players_reads_the_oracle(EFT_API_H.read_text(encoding="utf-8", errors="replace"))


def test_negative_control_alive_players_raw_link_is_caught():
    broken = EFT_API_H.read_text(encoding="utf-8", errors="replace").replace(
        "il2cpp::weak_link link;",
        "Il2CppObject* link;",
    )
    with pytest.raises(AssertionError):
        assert_alive_players_slot_is_a_weak_link(broken)


if __name__ == "__main__":
    import sys

    sys.exit(pytest.main([__file__, "-q"]))
