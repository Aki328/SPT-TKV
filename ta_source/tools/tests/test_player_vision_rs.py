"""PlayerModule vision: the no-visor toggle must take the RenderStack route.

On the Unity 6 (RS) backend the live visor effect is NOT the MonoBehaviour
VisorEffect on the FPS camera. EmptyEffectController owns a
VisorEffectController, whose Initialize() fetches the RenderStack image
effect (RenderStackInstance.GetImageEffect<VisorEffectStructure.VisorEffect>,
49322 ISIL, VisorEffectController.Initialize), and whose SetIntensity(float)
writes that effect's <Intensity>k__BackingField + <IsEnabled> gate.
Writing the Mono VisorEffect.Intensity field (the pre-RS GetComponent route)
therefore does nothing on RS builds.

These checks are structural (comments stripped first, so a commented-out
call cannot pass them) and pin:
  * probe_vision_backend also returns the RS visor controller, read from
    EmptyEffectController._visorEffectController;
  * apply_visor_rs drives it through VisorEffectController.SetIntensity,
    guarded on the wrapped _visorEffect being fetched (SetIntensity
    dereferences it unconditionally);
  * the call site applies visor through the RS branch when the backend is
    Rs, and only falls back to the Mono GetComponent route otherwise.
"""

from __future__ import annotations

import re
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
CPP = REPO / "TarkovAddons" / "module" / "impl" / "PlayerModule.cpp"
HDR = REPO / "TarkovAddons" / "module" / "impl" / "PlayerModule.h"


def _strip_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.DOTALL)
    return re.sub(r"//[^\n]*", " ", text)


def _cpp() -> str:
    return _strip_comments(CPP.read_text(encoding="utf-8"))


def _hdr() -> str:
    return _strip_comments(HDR.read_text(encoding="utf-8"))


def _body(src: str, start_marker: str) -> str:
    """Text from start_marker to the next top-level closing of that function.

    Good enough for these functions: take the slice up to the following
    function definition.
    """
    start = src.index(start_marker)
    nxt = src.find("\nvoid PlayerModule::", start + len(start_marker))
    nxt2 = src.find("\nPlayerModule::vision_backend PlayerModule::", start + len(start_marker))
    ends = [e for e in (nxt, nxt2) if e != -1]
    return src[start:min(ends)] if ends else src[start:]


def test_probe_returns_rs_visor_controller() -> None:
    src = _cpp()
    assert 'get_field<Il2CppObject*>("_visorEffectController")' in src
    assert re.search(
        r"probe_vision_backend\(\s*Il2CppObject\*& rs_night_vision,\s*"
        r"Il2CppObject\*& rs_thermal,\s*Il2CppObject\*& rs_visor\)",
        src,
    ), "probe_vision_backend must take an rs_visor out-param"


def test_apply_visor_rs_uses_set_intensity_behind_null_guard() -> None:
    body = _body(_cpp(), "void PlayerModule::apply_visor_rs(")
    # SetIntensity dereferences the wrapped effect unconditionally (49322
    # ISIL: Move v0.<Intensity>k__BackingField, value -- no null check), so
    # the wrapped field must be fetched and checked first.
    assert 'get_object_field(visor_controller, "_visorEffect")' in body
    assert body.index('"_visorEffect"') < body.index('"SetIntensity"')
    assert re.search(
        r'call_or_void<void \(\*\)\(Il2CppObject\*, float\)>\s*\(\s*"SetIntensity",\s*1,',
        body,
    )


def test_header_declares_apply_visor_rs() -> None:
    assert "static void apply_visor_rs(Il2CppObject* visor_controller, const bool remove);" in _hdr()


def _free_fn_body(src: str, start_marker: str, end_markers: tuple[str, ...]) -> str:
    start = src.index(start_marker)
    ends = [src.find(m, start + len(start_marker)) for m in end_markers]
    ends = [e for e in ends if e != -1]
    return src[start:min(ends)] if ends else src[start:]


def test_forced_rs_paths_unregister_texture_mask_holder() -> None:
    """Switch(true) registers the controller as a TextureMask holder, which
    enables the _MASK keyword on a mask whose texture/size were never set
    (no ApplyTemplate/SetMask on the forced path) -- the eyecup pass then
    samples a null mask over the whole frame: black screen. The forced
    paths must unregister the holder again after Switch."""
    src = _cpp()
    helper = _free_fn_body(
        src, "inline void disable_rs_texture_mask(",
        ("\n    inline void write_night_vision_settings(",),
    )
    assert 'get_object_field(controller, "_textureMaskEffect")' in helper
    assert re.search(
        r'call_or_void<void \(\*\)\(Il2CppObject\*, Il2CppObject\*, bool\)>\s*'
        r'\(\s*"TryToEnable",\s*2,\s*controller,\s*false\)',
        helper,
    )
    nv = _free_fn_body(
        src, "inline void write_night_vision_settings_rs(",
        ("\n    inline void write_thermal_settings(",),
    )
    assert nv.index('"Switch", 1, true') < nv.index("disable_rs_texture_mask(controller)")
    th = _free_fn_body(
        src, "inline bool write_thermal_settings_rs(",
        ("\n    // Observe-only RenderStack readiness.",),
    )
    assert th.index('"Switch", 1, true') < th.index("disable_rs_texture_mask(controller)")


def test_real_goggles_observer_logs_texture_mask_state() -> None:
    """When the game's own device path turns NV/thermal on (our toggles
    off), log the live state once per activation -- mask holders/size/
    texture above all -- so a forced-path blackout can be diffed against
    the working configuration instead of guessed at."""
    src = _cpp()
    body = _free_fn_body(
        src, "inline void dump_rs_texture_mask_state(",
        ("\nvoid PlayerModule::apply_vision_rs(",),
    )
    assert "inline void observe_real_rs_vision(" in body
    assert 'get_object_field(controller, "_textureMaskEffect")' in body
    assert '"<Size>k__BackingField"' in body
    assert '"_textureMaskHolders"' in body
    assert '"_count"' in body
    assert "vision-real" in body
    # The observer is hooked into the per-frame RS branch.
    assert "observe_real_rs_vision(rs_nv, rs_thermal" in src


def test_thermal_constants_match_game_defaults() -> None:
    """Forced thermal must start from the game's own class defaults, not
    'neutral' guesses: 49322 ISIL ValuesCoefs.ctor sets MainTexColorCoef
    0.2 / MinimumTemperatureValue 0.25 and ThermalVisionUtilities.ctor sets
    DepthFade 0.03. The old 1.0/0.0/1.0 triple saturated the ramp and
    whited out the whole frame."""
    text = (REPO / "TarkovAddons" / "module" / "constants.h").read_text(encoding="utf-8")
    text = _strip_comments(text)

    def value(name: str) -> float:
        m = re.search(rf"\b{name}\s*=\s*(-?[0-9.]+)f?\s*;", text)
        assert m is not None, f"{name} not found in constants.h"
        return float(m.group(1))

    assert value("thermal_depth_fade") == 0.03
    assert value("thermal_main_tex_color_coef") == 0.2
    assert value("thermal_minimum_temperature") == 0.25
    assert value("thermal_ramp_shift") == 0.0
    assert value("thermal_ramp_palette") == 2


def test_thermal_controls_registered_on_player_card() -> None:
    hdr = _hdr()
    for decl in (
        "SelectValue* thermal_palette;",
        "FloatSliderEditableValue* thermal_depth_fade;",
        "FloatSliderEditableValue* thermal_main_coef;",
        "FloatSliderEditableValue* thermal_min_temp;",
        "FloatSliderEditableValue* thermal_ramp_shift;",
    ):
        assert decl in hdr, decl
    src = _cpp()
    for key in (
        "thermal_palette_sel", "thermal_depth_fade_itm", "thermal_main_coef_itm",
        "thermal_min_temp_itm", "thermal_ramp_shift_itm",
    ):
        assert f'"{key}"' in src, key
    # Palette modes are the game's SelectablePalette names, shown literally.
    for mode in ("Fusion", "Rainbow", "WhiteHot", "BlackHot"):
        assert f'"{mode}"' in src, mode
    assert "sync_vision_controls_lock" in src and "sync_vision_controls_lock" in hdr


def test_thermal_writes_read_card_values() -> None:
    src = _cpp()
    assert "thermal_cfg_snapshot(" in src
    mono = _free_fn_body(
        src, "inline void write_thermal_settings(Il2CppObject* thermal)",
        ("\n    inline bool write_thermal_settings_rs(",),
    )
    assert "thermal_cfg_snapshot()" in mono
    assert "constants::vision::thermal_" not in mono
    rs = _free_fn_body(
        src, "inline bool write_thermal_settings_rs(",
        ("\n    inline Il2CppObject* render_stack_instance_ptr()",),
    )
    assert "thermal_cfg_snapshot()" in rs
    assert "constants::vision::thermal_" not in rs
    ramp = _free_fn_body(
        src, "inline Il2CppObject* rs_thermal_whitehot_texture(",
        ("\n    inline void write_night_vision_material_uniforms(",),
    )
    assert "constants::vision::thermal_ramp_palette" not in ramp


def test_thermal_keys_in_all_locales() -> None:
    import json

    keys = (
        "thermal_palette_sel", "thermal_depth_fade_itm", "thermal_main_coef_itm",
        "thermal_min_temp_itm", "thermal_ramp_shift_itm",
    )
    langs = sorted((REPO / "TarkovAddons" / "lang").glob("*.json"))
    assert len(langs) == 19, f"locale count moved: {len(langs)}"
    for lang in langs:
        data = json.loads(lang.read_text(encoding="utf-8"))
        for key in keys:
            assert key in data and data[key], f"{lang.name} missing {key}"


def test_night_vision_controls_registered_on_player_card() -> None:
    hdr = _hdr()
    for decl in (
        "SelectValue* night_vision_profile;",
        "ColorpickerValue* night_vision_tint;",
        "FloatSliderEditableValue* night_vision_intensity;",
        "FloatSliderEditableValue* night_vision_noise_intensity;",
        "FloatSliderEditableValue* night_vision_noise_scale;",
    ):
        assert decl in hdr, decl
    src = _cpp()
    for key in (
        "night_vision_profile_sel", "night_vision_color_clr",
        "night_vision_intensity_itm",
        "night_vision_noise_intensity_itm", "night_vision_noise_scale_itm",
    ):
        assert f'"{key}"' in src, key
    # Per-device phosphor tints (measured Color32 templates), shown literally.
    # NV color is a free Color32 per device in the data, not a two-mode enum.
    for mode in ("PNV-10T", "GPNVG-18", "PVS-14", "Armasight N-15", "57EM"):
        assert f'"{mode}"' in src, mode


def test_device_profile_switch_reverts_tweaks() -> None:
    """Switching a device profile loads its measured values over the sliders
    and picker; tweaks made after a load are discarded by the next switch
    (switching away and back restores the preset, it does not remember)."""
    src = _cpp()
    sync = _free_fn_body(
        src, "void PlayerModule::sync_vision_controls_lock() {",
        ("\n    inline void set_bool_field(",),
    )
    assert "apply_night_vision_profile" in sync
    assert "apply_thermal_profile" in sync
    nv = _free_fn_body(
        src, "void PlayerModule::apply_night_vision_profile(",
        ("\nvoid PlayerModule::apply_thermal_profile(",),
    )
    assert "night_vision_tint->set_value" in nv
    assert "night_vision_intensity->set_value" in nv
    assert "night_vision_noise_intensity->set_value" in nv
    assert "night_vision_noise_scale->set_value" in nv
    th = _free_fn_body(
        src, "void PlayerModule::apply_thermal_profile(",
        ("\nvoid PlayerModule::sync_vision_controls_lock()",),
    )
    assert "thermal_palette->set_value" in th
    assert "thermal_depth_fade->set_value" in th
    assert "thermal_main_coef->set_value" in th
    assert "thermal_min_temp->set_value" in th
    assert "thermal_ramp_shift->set_value" in th


def test_thermal_profile_registered_on_player_card() -> None:
    assert "SelectValue* thermal_profile;" in _hdr()
    src = _cpp()
    assert '"thermal_profile_sel"' in src
    for mode in ("WhiteHot", "T-7", "Fusion", "Rainbow"):
        assert f'"{mode}"' in src, mode


def test_night_vision_writes_read_card_values() -> None:
    src = _cpp()
    assert "night_cfg_snapshot(" in src
    mono = _free_fn_body(
        src, "inline void write_night_vision_settings(Il2CppObject* nv)",
        ("\n    inline void write_night_vision_settings_rs(",),
    )
    assert "night_cfg_snapshot()" in mono
    assert "constants::vision::nvg_" not in mono
    rs = _free_fn_body(
        src, "inline void write_night_vision_settings_rs(",
        ("\n    inline void write_thermal_settings(Il2CppObject* thermal)",),
    )
    assert "night_cfg_snapshot()" in rs
    assert "constants::vision::nvg_" not in rs


def test_night_vision_keys_in_all_locales() -> None:
    import json

    keys = (
        "night_vision_profile_sel", "night_vision_color_clr",
        "night_vision_intensity_itm",
        "night_vision_noise_intensity_itm", "night_vision_noise_scale_itm",
        "thermal_profile_sel",
    )
    langs = sorted((REPO / "TarkovAddons" / "lang").glob("*.json"))
    assert len(langs) == 19, f"locale count moved: {len(langs)}"
    for lang in langs:
        data = json.loads(lang.read_text(encoding="utf-8"))
        for key in keys:
            assert key in data and data[key], f"{lang.name} missing {key}"


def test_call_site_routes_visor_through_rs_branch() -> None:
    src = _cpp()
    rs_branch = src.index("if (backend == vision_backend::rs)")
    else_branch = src.index("else if (cam)", rs_branch)
    rs_block = src[rs_branch:else_branch]
    assert "apply_vision_edge(rs_visor" in rs_block
    assert "&apply_visor_rs" in rs_block
    assert "visor_latch_" in rs_block
    # The Mono GetComponent visor lookup must not run unconditionally on RS:
    # it may only appear in the non-RS branch.
    mono_call = src.index('try_get_camera_component(cam, "", "VisorEffect")')
    assert mono_call > else_branch, "Mono VisorEffect lookup escaped the non-RS branch"
    assert src.count('try_get_camera_component(cam, "", "VisorEffect")') == 1
