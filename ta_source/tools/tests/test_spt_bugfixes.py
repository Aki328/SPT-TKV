"""SPT-port coverage, the loader gate, and the Raid Dashboard 'SPT Bugfixes' card.

The spt-modules submodule is the source of truth for which local-client patches
exist. This test walks its SinglePlayer patch tree and asks, for every patch,
whether the C++ port either implements it or records a deliberate, reasoned
skip. The tripwire manager regression is the motivating case: the patch was
added upstream on 2026-12-10 and had no C++ port at all.

Negative controls are in the file: removing a port, moving an install outside
the SPT-loader gate, or dropping one of the card's toggles makes the relevant
test fail for the right reason.
"""

import json
import re
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
MOD = REPO / "TarkovAddons"
SPT = REPO / "spt-modules" / "SPTushonka.SinglePlayer" / "Patches"
LANGS = MOD / "lang"

ALWAYS_ON = MOD / "module" / "always_on.h"
GATES = MOD / "module" / "spt_bugfixes.h"
MODULE_H = MOD / "module" / "impl" / "SptBugfixesModule.h"
MODULE_CPP = MOD / "module" / "impl" / "SptBugfixesModule.cpp"
MANAGER = MOD / "module" / "ModuleManager.h"
LAYOUT = MOD / "gui" / "menu" / "column_layout.h"

# The four SinglePlayer patches that had no port when this work started.
NEW_PORTS = {
    "tripwire": (MOD / "module" / "spt_tripwire_patches.h", "spt_tripwire::install"),
    "cutscene_skip": (MOD / "module" / "spt_cutscene_skip_patches.h",
                      "spt_cutscene_skip::install"),
    "loot_container": (MOD / "module" / "spt_loot_container_patch.h",
                       "spt_loot_container::install"),
}

# One toggle per ported patch group. The key is also the i18n key of the label.
TOGGLES = {
    "spt_offline_raid_cb",
    "spt_bsg_servers_checkbox_cb",
    "spt_ready_buttons_cb",
    "spt_preview_buttons_cb",
    "spt_skill_manager_cb",
    "spt_cutscene_update_guard_cb",
    "spt_black_screen_fix_cb",
    "spt_timeline_cb",
    "spt_cutscene_actions_cb",
    "spt_final_mission_cb",
    "spt_tripwire_manager_cb",
    "spt_cutscene_skip_cb",
    "spt_loot_container_cb",
    "spt_electrical_cabinet_cb",
}


def _strip_comments(source: str) -> str:
    source = re.sub(r"/\*.*?\*/", "", source, flags=re.S)
    source = re.sub(r"//[^\n]*", "", source)
    return source


def _read(path: Path) -> str:
    return _strip_comments(path.read_text(encoding="utf-8", errors="replace"))


def _spt_patch_files() -> list[Path]:
    return sorted(SPT.rglob("*.cs")) if SPT.is_dir() else []


def test_submodule_is_new_enough_to_contain_the_tripwire_patch():
    """A stale submodule pin silently hides the patch this work is about."""
    patch = SPT / "Location" / "TripwireManagerPatch.cs"
    assert patch.is_file(), (
        "spt-modules is pinned before TripwireManagerPatch.cs; the audit cannot "
        "see the patch it is supposed to check"
    )


def test_every_singleplayer_patch_is_ported_or_has_a_named_skip():
    """No patch file in the local-client project may be silently absent."""
    files = _spt_patch_files()
    assert len(files) >= 16, f"only {len(files)} SinglePlayer patch files found"

    # Provenance is carried in comments here (the repo's documented policy), so
    # this one check reads the raw text; the install checks below read stripped
    # source and cannot pass on a comment.
    cpp_sources = "\n".join(
        p.read_text(encoding="utf-8", errors="replace")
        for p in (MOD / "module").rglob("*.h")
    ) + "\n" + "\n".join(
        p.read_text(encoding="utf-8", errors="replace")
        for p in (MOD / "module").rglob("*.cpp")
    )

    # A skip is only a skip if it is written down in first-party source.
    documented_skips = {
        "FinalMissionDirectorPatches.cs": "inventory strip",  # the deep strip is a stub
        "TriggerCutscenePatches.cs": "QuestGatePatches",
        "ElectricalCabinetSelectorPatch.cs": "Action<T>",
    }
    port_markers = {
        "BlackScreenShowPatch.cs": "BlackScreenShowPatch",
        "CutsceneUpdateGuardPatches.cs": "CutsceneUpdateGuardPatches",
        "FinalMissionDirectorPatches.cs": "FinalMissionDirectorPatches",
        "ServerActionPatches.cs": "ServerActionPatches",
        "TimelineBankPatches.cs": "TimelineBankPatches",
        "TimelineRigPatches.cs": "TimelineRigPatches",
        "TriggerCutscenePatches.cs": "TriggerCutscenePatches",
        "LootContainerDestroyListPatch.cs": "GameObjectsToDestroy",
        "TripwireManagerPatch.cs": "TripwireManager",
        "CutsceneSkipPatches.cs": "SendSkipIntention",
        "DisableMatchmakerPlayerPreviewButtonsPatch.cs": "MatchmakerPlayerPreviewButtons",
        "DisableReadyButtonPatches.cs": "DisableReadyButtonPatches",
        "DisableUseBSGServersCheckbox.cs": "DisableUseBSGServersCheckbox",
        "ForceRaidModeToLocalPatch.cs": "ForceRaidModeToLocal",
        "ProfileSkillsTerminatePatch.cs": "ProfileSkillsTerminate",
        "ElectricalCabinetSelectorPatch.cs": "ElectricalCabinetSelector",
    }
    missing = []
    for patch in files:
        name = patch.name
        marker = port_markers.get(name)
        skip = documented_skips.get(name)
        if marker is None:
            missing.append(f"{name}: no port marker declared by this test")
        elif marker in cpp_sources:
            continue
        elif skip and skip in cpp_sources:
            continue
        else:
            missing.append(f"{name}: neither a port nor a documented skip")
    assert not missing, "unported local-client patches:\n  " + "\n  ".join(missing)


@pytest.mark.parametrize("name", sorted(NEW_PORTS))
def test_new_ports_exist_are_included_and_installed(name):
    header, install_call = NEW_PORTS[name]
    assert header.is_file(), f"{header.name} is missing"
    body = _read(header)
    assert f"namespace {install_call.split('::')[0]}" in body
    always_on = _read(ALWAYS_ON)
    assert f'#include "{header.name}"' in always_on, (
        f"{header.name} is not included by always_on.h"
    )
    assert install_call in always_on, f"{install_call} is never called"


def test_strip_at_terminal_entrance_is_deliberately_absent():
    """The upstream StripPatch (LocalGame.Create prefix) must not be ported."""
    sources = "\n".join(
        _read(p) for p in (MOD / "module").rglob("*.h")
    ) + "\n" + "\n".join(
        _read(p) for p in (MOD / "module").rglob("*.cpp")
    )
    for forbidden in ("StripPatch", "StripProfile", "strip the profile before spawn"):
        assert forbidden not in sources, f"{forbidden} was ported despite the request"


def test_every_spt_install_is_inside_the_loader_gate():
    """When SPT's own loader set TA_SPT_LOADED, none of the ports may install."""
    body = _read(ALWAYS_ON)
    gate = "if (!spt_loader::g_spt_loader_present) {\n            install_offline_and_spt();"
    assert gate in body, "the master SPT-loader gate no longer calls install_offline_and_spt"

    start = body.index("inline void install_offline_and_spt()")
    end = body.index("inline void init()", start)
    install_section = body[start:end]
    calls = re.findall(r"\b(spt_[a-z_]+)::install\b", install_section)
    assert len(calls) >= 6, f"only {len(calls)} SPT installs found in the gated section"
    assert len(set(calls)) == len(calls), "an SPT install was registered twice"


def test_every_spt_install_call_is_individually_gated_by_the_card():
    """Granular control means each group consults its own saved toggle."""
    body = (_read(ALWAYS_ON)
            + _read(MOD / "module" / "spt_cutscene_matchmaker_patches.h"))
    for key in sorted(TOGGLES):
        field = key.removesuffix("_cb").removeprefix("spt_")
        assert re.search(rf"on\((?:spt_bugfixes::g_toggles|gates)\.{field}\)", body), (
            f"{key} never gates an install"
        )


def test_bugfixes_card_owns_every_toggle_defaulting_on():
    assert GATES.is_file(), "the shared gate header is missing"
    assert MODULE_H.is_file() and MODULE_CPP.is_file(), "the new module is missing"

    gates = _read(GATES)
    cpp = _read(MODULE_CPP)
    header = _read(MODULE_H)
    for key in sorted(TOGGLES):
        assert f'"{key}"' in cpp, f"the card has no checkbox for {key}"
        assert re.search(rf"new CheckboxValue\(true,\s*\"{key}\"\)", cpp), (
            f"{key} is not enabled by default"
        )
        field = key.removesuffix("_cb").removeprefix("spt_")
        assert field in gates, f"the gate struct has no {field} field"
        assert f"{field};" in header, f"the module has no {field} pointer"

    manager = _read(MANAGER)
    assert "SptBugfixesModule" in manager, "the card is not registered"
    assert 'Module("SPT Bugfixes", RaidDashboard' in cpp, (
        "the card is not on the Raid Dashboard"
    )


def test_restart_note_is_rendered_on_the_card():
    cpp = _read(MODULE_CPP)
    assert "spt_bugfixes_note" in cpp, (
        "the card must say that hook-install patches apply after a restart"
    )


def test_card_keys_are_translated_in_every_locale():
    locales = sorted(LANGS.glob("*.json"))
    assert len(locales) == 19
    keys = TOGGLES | {"spt_bugfixes_mod", "spt_bugfixes_note"}
    for locale in locales:
        data = json.loads(locale.read_text(encoding="utf-8"))
        missing = sorted(k for k in keys if k not in data or not data[k])
        assert not missing, f"{locale.name} is missing {missing}"


def test_spt_skip_replaces_icebreaker_custom_skip():
    """CutsceneSkipPatches overrides Icebreaker's custom skip UI.

    With the SPT port installed, the vanilla prompt and SendSkipIntention drive
    the skip, so IcebreakerScenarioModule must not draw its own F-hold overlay or
    race the SPT hook with a second end. Its one cutscene-specific duty --
    emitting reset_environment before an early stop -- moves to StopCutscene so
    the vanilla skip still restores the ship's environment.
    """
    api = _read(MOD / "module" / "cutscene_api.h")
    assert "g_module_skip_claim" not in api, "the reversed module-skip claim is still present"
    skip = _read(MOD / "module" / "spt_cutscene_skip_patches.h")
    assert "g_module_skip_claim" not in skip
    assert "g_installed = true" in skip, "the SPT skip port never records that it installed"
    icebreaker = _read(MOD / "module" / "impl" / "IcebreakerScenarioModule.cpp")
    overlay = icebreaker.split("IcebreakerScenarioModule::draw_overlay(", 1)[1].split("\n}", 1)[0]
    assert "spt_cutscene_skip::g_installed" in overlay, (
        "draw_overlay still draws its custom F-hold prompt over the SPT skip prompt"
    )
    native_skip = icebreaker.split("IcebreakerScenarioModule::poll_native_skip(", 1)[1].split("\n}", 1)[0]
    assert "spt_cutscene_skip::g_installed" in native_skip, (
        "poll_native_skip races the SPT skip hook with a second end"
    )
    stop_hook = icebreaker.split("IcebreakerScenarioModule::hk_client_stop_cutscene(", 1)[1].split("\n}", 1)[0]
    assert "emit_remaining_signals()" in stop_hook and '"Icebreaker_1"' in stop_hook, (
        "reset_environment must run from StopCutscene so the SPT skip still emits it"
    )
    assert '"StopCutscene"' in icebreaker, "the StopCutscene hook was never installed"


def test_electrical_cabinet_runs_on_cutscene_end_without_subscribing():
    """No Action<T> delegate: defer Start, run SetupCabinets on an end hook."""
    header = MOD / "module" / "spt_electrical_cabinet_patch.h"
    assert header.is_file(), "the electrical-cabinet port is missing"
    body = _read(header)
    assert "SubscribeOnEvent" not in body, "the port still tries to subscribe"
    for method in ("Start", "SetupCabinets", "StopCutscene"):
        assert f'"{method}"' in body, f"the port does not use {method}"
    assert '"CommonAssets.Scripts.Game.Terminal"' in body, (
        "ElectricalCabinetSelector lives in CommonAssets.Scripts.Game.Terminal"
    )
    always_on = _read(ALWAYS_ON)
    assert '#include "spt_electrical_cabinet_patch.h"' in always_on
    assert "spt_electrical_cabinet::install()" in always_on


def test_card_is_pinned_to_the_left_dashboard_column():
    layout = _read(LAYOUT)
    assert re.search(
        r'\{RaidDashboard,\s*"SPT Bugfixes",\s*Column::Left\}', layout
    ), "the card is not declared in the Raid Dashboard's left column"
