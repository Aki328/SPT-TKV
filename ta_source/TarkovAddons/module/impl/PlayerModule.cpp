#include "common.h"
#include "PlayerModule.h"
#include "../game_structs.h"
#include "../../util/debug_gate.h"

namespace {
    // Live thermal-look controls on the Player card, published by the
    // PlayerModule ctor below and read by the free write helpers further
    // down (thermal_cfg_snapshot). Null until the module exists; the
    // snapshot falls back to constants::vision in that window.
    inline const SelectValue* g_thermal_palette_cfg = nullptr;
    inline const FloatSliderEditableValue* g_thermal_depth_fade_cfg = nullptr;
    inline const FloatSliderEditableValue* g_thermal_main_coef_cfg = nullptr;
    inline const FloatSliderEditableValue* g_thermal_min_temp_cfg = nullptr;
    inline const FloatSliderEditableValue* g_thermal_ramp_shift_cfg = nullptr;
    // Same publication for the NVG-look controls (night_cfg_snapshot).
    inline const ColorpickerValue* g_night_vision_tint_cfg = nullptr;
    inline const FloatSliderEditableValue* g_night_vision_intensity_cfg = nullptr;
    inline const FloatSliderEditableValue* g_night_vision_noise_intensity_cfg = nullptr;
    inline const FloatSliderEditableValue* g_night_vision_noise_scale_cfg = nullptr;
}

PlayerModule::PlayerModule() : Module("Player", Exploit, "player_mod"),
                               section_survival_(conf(new MenuSectionValue("survival_sec"))),
                               god_mode(conf(new CheckboxValue(true, "god_mode_cb"))),
                               semi_god_mode(conf(new CheckboxValue(false, "semi_god_mode_cb"))),
                               god_mode2(conf(new CheckboxValue(false, "god_mode_negative_on_cb"))),
                               infinite_stamina(conf(new CheckboxValue(false, "infinite_stamina_cb"))),
                               no_hunger_thirst(conf(new CheckboxValue(false, "no_hunger_thirst_cb"))),
                               instant_search(conf(new CheckboxValue(false, "instant_search_cb"))),
                               double_search(conf(new CheckboxValue(false, "double_search_cb"))),
                               always_survive(conf(new CheckboxValue(false, "always_survive_cb"))),
                               permanent_mule_stimulant(conf(new CheckboxValue(false, "permanent_mule_stimulant_cb"))),
                               jump_height_multiplier(conf(new FloatSliderEditableValue(1.0f, 1.0f, 3.0f, "jump_height_multiplier_itm"))),
                               exp_type(conf(new SelectValue(0, EXP_TYPE_KEYS, std::size(EXP_TYPE_KEYS), "exp_type_sel"))),
                               exp_amount(conf(new IntSliderEditableValue(10000, 0, 500000, "exp_amount_itm"))),
                               add_exp(conf(new ActionRowValue([&] {
                                   add_exp_impl();
                               },
                                   "add_exp_btn"))),
                               fence_rep_source(conf(new SelectValue(0, {"boss_help_sel", "scav_help_sel", "scav_kill_sel", "boss_kill_sel", "traitor_kill_sel", "exit_standing_sel"}, "fence_rep_source_sel"))), fence_rep_amount(conf(new FloatSliderEditableValue(0.1f, 0, 5, "fence_rep_amount_itm"))), add_fence_rep(conf(new ActionRowValue([&] {
                                   add_fence_rep_impl();
                               },
                                                                                                                                                                                                                                                                                                                "add_fence_rep_btn"))),
    trader_select(conf(new SelectValue(0, TRADER_KEYS, std::size(TRADER_KEYS), "trader_sel", false))), trader_rep_amount(conf(new FloatSliderEditableValue(0.1f, 0, 5, "trader_rep_amount_itm"))), add_trader_rep(conf(new ActionRowValue([&] {
                                   add_trader_rep_impl();
                               },
                                                                                                                                                                                                                           "add_trader_rep_btn"))),
                               skill_select(conf(new SelectValue(0, SKILL_KEYS, std::size(SKILL_KEYS), "skill_sel"))), skill_level(conf(new IntSliderEditableValue(51, 0, 51, "skill_level_itm"))), set_skill(conf(new ActionRowValue([&] {
                                   set_skill_impl();
                               },
                                                                                                                                                                                                        "set_skill_btn"))),
                               section_vision_(conf(new MenuSectionValue("vision_sec"))), thermal_vision(conf(new CheckboxValue(false, "thermal_vision_cb"))), thermal_profile(conf(new SelectValue(0, { "WhiteHot", "T-7", "Fusion", "Rainbow" }, "thermal_profile_sel", /*translate_options=*/false))), thermal_palette(conf(new SelectValue(constants::vision::thermal_ramp_palette, { "Fusion", "Rainbow", "WhiteHot", "BlackHot" }, "thermal_palette_sel", /*translate_options=*/false))), thermal_depth_fade(conf(new FloatSliderEditableValue(constants::vision::thermal_depth_fade, 0.f, 1.f, "thermal_depth_fade_itm"))), thermal_main_coef(conf(new FloatSliderEditableValue(constants::vision::thermal_main_tex_color_coef, 0.01f, 10.f, "thermal_main_coef_itm"))), thermal_min_temp(conf(new FloatSliderEditableValue(constants::vision::thermal_minimum_temperature, -10.f, 10.f, "thermal_min_temp_itm"))), thermal_ramp_shift(conf(new FloatSliderEditableValue(constants::vision::thermal_ramp_shift, -1.f, 1.f, "thermal_ramp_shift_itm"))), night_vision(conf(new CheckboxValue(false, "night_vision_cb"))), night_vision_profile(conf(new SelectValue(0, { "PNV-10T", "GPNVG-18", "PVS-14", "Armasight N-15", "57EM" }, "night_vision_profile_sel", /*translate_options=*/false))), night_vision_tint(conf(new ColorpickerValue({0.f, 1.f, 32.f / 255.f, 1.f}, "night_vision_color_clr"))), night_vision_intensity(conf(new FloatSliderEditableValue(constants::vision::nvg_intensity, 0.f, 3.f, "night_vision_intensity_itm"))), night_vision_noise_intensity(conf(new FloatSliderEditableValue(constants::vision::nvg_noise_intensity, 0.f, 1.f, "night_vision_noise_intensity_itm"))), night_vision_noise_scale(conf(new FloatSliderEditableValue(constants::vision::nvg_noise_scale, 0.f, 50.f, "night_vision_noise_scale_itm"))), no_visor(conf(new CheckboxValue(false, "no_visor_cb"))), third_person(conf(new CheckboxValue(false, "third_person_cb"))), third_person_distance(conf(new FloatSliderEditableValue(2.5f, 0.8f, 8.f, "third_person_distance_itm"))), third_person_height(conf(new FloatSliderEditableValue(0.85f, 0.2f, 2.5f, "third_person_height_itm"))), section_player_misc_(conf(new MenuSectionValue("player_misc_sec"))), far_reach(conf(new CheckboxValue(false, "far_reach_cb"))), flares(conf(new CheckboxValue(false, "flares_cb"))), section_movement_(conf(new MenuSectionValue("movement_sec"))), speed_hack(conf(new CheckboxValue(false, "speed_hack_cb"))), speed(conf(new IntSliderEditableValue(2, 1, 10, "speed_itm"))), fly_hack(conf(new CheckboxValue(false, "fly_hack_cb"))), fly_speed(conf(new IntSliderEditableValue(2, 1, 10, "fly_speed_itm"))) {
    // The third-person distance and height and the flares toggle are back on
    // this card. They were hidden with no card of their own to go to, which
    // left three live settings -- the camera really does read them
    // (PlayerModule.cpp:599, :600, :608) -- that no user could change.
    //
    // Hover text for the three survival modes. The labels alone do not distinguish
    // them -- "God Mode", "Buddha Mode" and "Semi-God Mode" read as one feature with
    // three spellings until you know that one denies damage outright, one floors every
    // body part at 1 HP and one floors only the head and thorax. That difference is
    // the whole feature and it was nowhere in the UI.
    god_mode->set_tooltip("god_mode_tip");
    god_mode2->set_tooltip("god_mode2_tip");
    semi_god_mode->set_tooltip("semi_god_mode_tip");

    // The profile values below are drawn on the Trader Editor and Experience
    // Editor cards, so they are hidden here -- the framework must not draw
    // them a second time, under the same ImGui ID.
    ConfigValue* profile_values[] = {
        exp_type, exp_amount, add_exp,
        fence_rep_source, fence_rep_amount, add_fence_rep,
        trader_select, trader_rep_amount, add_trader_rep,
        skill_select, skill_level, set_skill};
    for (ConfigValue* value : profile_values)
        value->set_hidden_in_owner_menu(true);

    // Publish the thermal-look controls for the free write helpers
    // (thermal_cfg_snapshot reads them per frame while the toggle is on).
    g_thermal_palette_cfg = thermal_palette;
    g_thermal_depth_fade_cfg = thermal_depth_fade;
    g_thermal_main_coef_cfg = thermal_main_coef;
    g_thermal_min_temp_cfg = thermal_min_temp;
    g_thermal_ramp_shift_cfg = thermal_ramp_shift;
    g_night_vision_tint_cfg = night_vision_tint;
    g_night_vision_intensity_cfg = night_vision_intensity;
    g_night_vision_noise_intensity_cfg = night_vision_noise_intensity;
    g_night_vision_noise_scale_cfg = night_vision_noise_scale;
}

void PlayerModule::add_exp_impl() {
    if (!game_state::is_in_raid) return;
    queue_add_exp = true;
}

void PlayerModule::add_fence_rep_impl() {
    if (!game_state::is_in_raid) return;
    queue_add_fence_rep = true;
}

void PlayerModule::add_trader_rep_impl() {
    if (!game_state::is_in_raid) return;
    queue_add_trader_rep = true;
}

void PlayerModule::set_skill_impl() {
    if (!game_state::is_in_raid) return;
    queue_set_skill = true;
}

void PlayerModule::sync_profile_mod_controls_lock() {
    constexpr bool unlocked = true;

    // No section header to arm any more: the "Profile Modifiers" header was
    // deleted because it was hidden and drawn nowhere, and a header is the
    // only thing set_section_active() had to say here.
    const auto dis = [](ConfigValue* v, const bool disabled) { v->set_disabled(disabled); };
    dis(exp_type, !unlocked);
    dis(exp_amount, !unlocked);
    dis(fence_rep_source, !unlocked);
    dis(fence_rep_amount, !unlocked);
    dis(trader_select, !unlocked);
    dis(trader_rep_amount, !unlocked);
    dis(skill_select, !unlocked);
    dis(skill_level, !unlocked);

    add_exp->set_disabled(!unlocked);
    add_fence_rep->set_disabled(!unlocked);
    add_trader_rep->set_disabled(!unlocked);
    set_skill->set_disabled(!unlocked);
}

void PlayerModule::sync_movement_controls_lock() {
    const auto dis = [](ConfigValue* v, const bool disabled) { v->set_disabled(disabled); };
    dis(speed, !speed_hack->get_value());
    dis(fly_speed, !fly_hack->get_value());
    dis(third_person_distance, !third_person->get_value());
    dis(third_person_height, !third_person->get_value());
}

void PlayerModule::apply_night_vision_profile(const int index) {
    // Measured per-device NightVisionTemplate values (items.json Color32
    // normalized /255, alpha 254 -> 1): tint, Intensity, NoiseIntensity,
    // NoiseScale. NV color is a free Color32 per device in the data -- there
    // is no green/white mode enum in code -- so a profile is a preset load
    // over the picker + sliders, not a mode the shader understands.
    struct profile { float r, g, b, intensity, noise_intensity, noise_scale; };
    static const profile profiles[] = {
        {0.f, 1.f, 32.f / 255.f, 2.0f, 0.05f, 1.f},    // Alfa PNV-10T: rgb(0,255,32)
        {83.f / 255.f, 1.f, 69.f / 255.f, 2.27f, 0.02f, 5.f},   // L3 GPNVG-18: rgb(83,255,69)
        {183.f / 255.f, 1.f, 86.f / 255.f, 2.27f, 0.02f, 5.f},  // PVS-14 (pale/white-green): rgb(183,255,86)
        {0.f, 1.f, 243.f / 255.f, 1.8f, 0.04f, 2.f},    // Armasight N-15: rgb(0,255,243)
        {83.f / 255.f, 1.f, 69.f / 255.f, 2.0f, 0.05f, 1.f},    // 57EM: rgb(83,255,69)
    };
    if (index < 0 || index >= static_cast<int>(std::size(profiles))) return;
    const profile& p = profiles[index];
    night_vision_tint->set_value(ImVec4(p.r, p.g, p.b, 1.f));
    night_vision_intensity->set_value(p.intensity);
    night_vision_noise_intensity->set_value(p.noise_intensity);
    night_vision_noise_scale->set_value(p.noise_scale);
}

void PlayerModule::apply_thermal_profile(const int index) {
    // Presets over the palette select + coefficient sliders. Measured:
    // T-7 and the generic ThermalVision template carry the class-default
    // coefficients (0.2/0.25/0.03, see constants::vision) with BlackHot and
    // Fusion (RampShift 0.061) palettes respectively; FLIR/REAP-IR scope
    // settings live in prefab assets, not the item templates, so no measured
    // values exist for them yet -- the vision-real observer logs a real
    // scope's activeState for a later capture.
    struct profile { int palette; float depth_fade, main_coef, min_temp, ramp_shift; };
    const float df = constants::vision::thermal_depth_fade;
    const float mc = constants::vision::thermal_main_tex_color_coef;
    const float mt = constants::vision::thermal_minimum_temperature;
    const float rs = constants::vision::thermal_ramp_shift;
    static const profile profiles[] = {
        {2, df, mc, mt, rs},        // WhiteHot (class defaults)
        {3, df, mc, mt, rs},        // T-7 (BlackHot, measured template)
        {0, df, mc, mt, 0.061f},    // Fusion (generic ThermalVision template)
        {1, df, mc, mt, rs},        // Rainbow
    };
    if (index < 0 || index >= static_cast<int>(std::size(profiles))) return;
    const profile& p = profiles[index];
    thermal_palette->set_value(p.palette);
    thermal_depth_fade->set_value(p.depth_fade);
    thermal_main_coef->set_value(p.main_coef);
    thermal_min_temp->set_value(p.min_temp);
    thermal_ramp_shift->set_value(p.ramp_shift);
}

void PlayerModule::sync_vision_controls_lock() {
    // Profile presets load on SWITCH only: the first sighting latches without
    // applying (values saved in the config file win on load), and a later
    // switch overwrites whatever was tweaked since -- customizing a profile
    // is allowed, but switching away and back restores the preset instead of
    // remembering the override.
    static int s_last_thermal_profile = -1;
    const int thermal_profile_now = thermal_profile->get_value();
    if (s_last_thermal_profile < 0) s_last_thermal_profile = thermal_profile_now;
    else if (thermal_profile_now != s_last_thermal_profile) {
        apply_thermal_profile(thermal_profile_now);
        s_last_thermal_profile = thermal_profile_now;
    }
    static int s_last_night_profile = -1;
    const int night_profile_now = night_vision_profile->get_value();
    if (s_last_night_profile < 0) s_last_night_profile = night_profile_now;
    else if (night_profile_now != s_last_night_profile) {
        apply_night_vision_profile(night_profile_now);
        s_last_night_profile = night_profile_now;
    }

    const auto dis = [](ConfigValue* v, const bool disabled) { v->set_disabled(disabled); };
    const bool thermal_off = !thermal_vision->get_value();
    dis(thermal_profile, thermal_off);
    dis(thermal_palette, thermal_off);
    dis(thermal_depth_fade, thermal_off);
    dis(thermal_main_coef, thermal_off);
    dis(thermal_min_temp, thermal_off);
    dis(thermal_ramp_shift, thermal_off);
    const bool nv_off = !night_vision->get_value();
    dis(night_vision_profile, nv_off);
    dis(night_vision_tint, nv_off);
    dis(night_vision_intensity, nv_off);
    dis(night_vision_noise_intensity, nv_off);
    dis(night_vision_noise_scale, nv_off);
}

Il2CppObject* PlayerModule::try_get_camera_component(Il2CppObject* camera, const char* ns, const char* cls_name) {
    if (!camera) return nullptr;
    static const Il2CppImage* ue = nullptr;
    if (!ue) ue = il2utils::resolve_image("UnityEngine.CoreModule.dll");
    if (!ue) ue = il2utils::resolve_image("UnityEngine.dll");
    Il2CppObject* go = unity::component_get_game_object(camera);
    if (!go) return nullptr;
    const Il2CppImage* img = il2utils::resolve_image("Assembly-CSharp.dll");
    Il2CppObject* type = il2utils::get_system_type(img, ns, cls_name);
    if (!type && img)
        type = il2utils::get_system_type(img, "", cls_name);
    if (!type) return nullptr;
    return unity::gameobject_get_component(go, type);
}

// ---- Full-screen vision effect: direct field writes --------------------------
//
// The NVG/thermal toggle is a full-screen effect: it must render with NO equipped
// device (so it cannot read a device template) and with NO vision-blocking mask
// (no eyecup circle, no vignette). The previous fix fed the equipped device's
// template through ApplyTemplate, which (a) needed a device to exist and (b) ran
// SetMask with the device's mask. This rewrite writes the effect fields directly
// from constants::vision, then pushes them into the material with the
// parameterless ApplySettings / SetMaterialProperties (ApplyTemplate's inner
// step, minus the SetMask it also performs).
//
// The helpers below are the same observe-only raw writes the vision path has
// always used: resolve_field gates on the class being initialized and never
// forces Class::Init, and the offset > 0 guard skips static/const/literal fields
// (which must not be written through an instance pointer).
namespace {
    // ABI-ATTR(D): the raw resolve_field()->offset writes below are now routed
    // through il2utils::try_write_field, which adds the klass-compare liveness
    // gate, instance_size bounds, and a __try-isolated store on top of the
    // resolve.
    inline void set_bool_field(Il2CppObject* obj, const char* name, const bool v) {
        if (!obj || !obj->klass) return;
        if (FieldInfo* f = il2utils::resolve_field(obj->klass, name))
            il2utils::try_write_field(obj, f, v);
    }
    inline void set_float_field(Il2CppObject* obj, const char* name, const float v) {
        if (!obj || !obj->klass) return;
        if (FieldInfo* f = il2utils::resolve_field(obj->klass, name))
            il2utils::try_write_field(obj, f, v);
    }
    inline void set_int_field(Il2CppObject* obj, const char* name, const int v) {
        if (!obj || !obj->klass) return;
        if (FieldInfo* f = il2utils::resolve_field(obj->klass, name))
            il2utils::try_write_field(obj, f, v);
    }
    inline void set_object_field(Il2CppObject* obj, const char* name, Il2CppObject* const v) {
        if (!obj || !obj->klass) return;
        if (FieldInfo* f = il2utils::resolve_field(obj->klass, name))
            il2utils::try_write_field(obj, f, v);
    }
    inline void set_color_field(Il2CppObject* obj, const char* name, const unity::color& c) {
        if (!obj || !obj->klass) return;
        if (FieldInfo* f = il2utils::resolve_field(obj->klass, name))
            il2utils::try_write_field(obj, f, c);
    }
    inline Il2CppObject* get_object_field(Il2CppObject* obj, const char* name) {
        if (!obj || !obj->klass) return nullptr;
        if (FieldInfo* f = il2utils::resolve_field(obj->klass, name))
            if (f->offset > 0) {
                Il2CppObject* v = *reinterpret_cast<Il2CppObject**>(
                    reinterpret_cast<uintptr_t>(obj) + f->offset);
                return eft_api::is_il2cpp_object_likely_valid(v) ? v : nullptr;
            }
        return nullptr;
    }

    // Clear the eyecup overlay (TextureMask MonoBehaviour) to full-screen: Size
    // = 0 with Stretch = false collapses the circle to the whole frame.
    inline void clear_texture_mask(Il2CppObject* mask) {
        if (!mask || !mask->klass) return;
        set_object_field(mask, "Mask", nullptr);
        set_bool_field(mask, "Stretch", constants::vision::mask_stretch_fullscreen);
        set_float_field(mask, "Size", constants::vision::mask_size_fullscreen);
    }

    // RS eyecup: unregister this controller from the RenderStack TextureMask
    // effect after Switch(true). Both controllers' Switch calls
    // _textureMaskEffect.TryToEnable(this, on) (49322 ISIL,
    // ThermalVisionController.Switch / NightVisionController.Switch), which
    // registers the controller as a mask holder and enables the "_MASK"
    // keyword (TextureMask.TryToEnable / get_IsEnabled: enabled iff
    // holders._count > 0 || _hasOverlay). The real device path sets a mask
    // texture + size first (ApplyTemplate -> SetMask); the forced path never
    // does, so the eyecup pass samples a null mask at size 0 over the whole
    // frame -- black screen with nothing else. TryToEnable(this, false)
    // removes only this controller's holdership (HashSet.Remove) and disables
    // the keyword when the last holder leaves, so the forced effect renders
    // full-frame while any other live holder (e.g. a real optic device)
    // keeps its mask. Idempotent; also the state Switch(false) leaves on the
    // falling edge.
    inline void disable_rs_texture_mask(Il2CppObject* controller) {
        if (!controller || !controller->klass) return;
        Il2CppObject* mask = get_object_field(controller, "_textureMaskEffect");
        if (!mask || !mask->klass) return;
        Il2CppObjectInstance(mask).call_or_void<void (*)(Il2CppObject*, Il2CppObject*, bool)>(
            "TryToEnable", 2, controller, false);
    }

    // ---- TA_DEBUG_VISION=1: one dump per rising edge -------------------------
    //
    // The NVG/thermal toggle was still black after writing the effect fields and
    // calling ApplySettings/SetMaterialProperties, so this answers WHY from the
    // live process. Off by default; read once (immutable for the process) via
    // debug_gate, which reads <dll dir>\tarkovaddons_debug.cfg first and then the
    // environment variable. Logs the effect's REAL class, the on-gate byte, each
    // field-write resolution (the no-op signature when a legacy Mono name hits a
    // RenderStack object), and the shader global the renderer actually keys on.
    inline bool ta_debug_vision() {
        static const bool on = debug_gate("TA_DEBUG_VISION");
        return on;
    }

    // Report whether (and where) one field name resolves against the effect. The
    // diagnostic that matters: the legacy Mono names ("Intensity", "Color", ...)
    // resolve to NOTHING on the RenderStack objects, so the current writes are
    // silent no-ops and the material keeps its zero defaults (black).
    template <size_t N>
    inline void vision_debug_field(const char* kind, Il2CppObject* obj, const char (&field)[N]) {
        const char* klass = (obj && obj->klass && obj->klass->name) ? obj->klass->name : "?";
        FieldInfo* f = (obj && obj->klass) ? il2utils::resolve_field(obj->klass, field) : nullptr;
        if (f && f->offset > 0)
            logger::info(std::format("vision-debug[{}]: {}.{} offset=0x{:X}",
                kind, klass, field, static_cast<uint32_t>(f->offset)));
        else
            logger::info(std::format("vision-debug[{}]: {}.{} NOT FOUND", kind, klass, field));
    }

    // Read a shader global the way the renderer does. Unity 6 (6000.5.7f1) strips the
    // scalar shader-global GETTERS from the build: dump.cs (135148982) declares no
    // Shader.GetGlobalFloat / GetGlobalInt / GetGlobalVector / GetGlobalColor overload,
    // and tools/_meta_rev/pdb_symbols.txt names only UnityEngine.Shader::GetGlobalTexture on
    // the read side. The game never reads these back either -- `_nightVisionOn` /
    // `_thermalVisionOn` are private static readonly int caches of Shader.PropertyToID,
    // written out with Shader.SetGlobalFloat(int, float). So the observable "real global"
    // is the PropertyToID int the game keys on; the float value has no managed read-back.
    inline void note_getglobalfloat_stripped_once() {
        static bool noted = false;
        if (noted) return;
        noted = true;
        logger::info("vision-debug: Shader.GetGlobalFloat stripped in this Unity 6 build "
                     "(no GetGlobalFloat in dump.cs/pdb_symbols; only GetGlobalTexture survives) "
                     "-- reporting Shader.PropertyToID instead of the float value");
    }

    template <size_t N>
    inline void vision_debug_global(const char (&prop)[N]) {
        Il2CppImage* unity_engine = il2utils::resolve_image("UnityEngine.CoreModule.dll");
        const Il2CppClass* shader_cls = unity_engine
            ? il2utils::resolve_class(unity_engine, "UnityEngine", "Shader") : nullptr;
        if (!shader_cls) {
            logger::info("vision-debug: UnityEngine.Shader not resolved (shader-global read unavailable)");
            return;
        }

        // The on/off VALUE read: Shader.GetGlobalFloat(string). Unity 6 (6000.5.7f1,
        // dump.cs 135148982) strips this getter -- only SetGlobalFloat* and
        // GetGlobalTexture survive -- so the resolve below normally fails and we fall
        // back to PropertyToID. Written anyway so a build that keeps the getter logs
        // the actual 0.0/1.0 the renderer keys on instead of just the nameID.
        using get_global_float_sig = float (*)(Il2CppString*);
        if (const auto get_global_float = il2utils::get_method<get_global_float_sig>(
                shader_cls, "GetGlobalFloat", 1, /*log_fail=*/false)) {
            const float v = get_global_float(eft_api::cached_string(prop));
            logger::info(std::format("vision-debug: Shader.GetGlobalFloat(\"{}\") = {:.1f}", prop, v));
            return;
        }
        note_getglobalfloat_stripped_once();

        using property_to_id_sig = int (*)(Il2CppString*);
        const auto property_to_id = il2utils::get_method<property_to_id_sig>(
            shader_cls, "PropertyToID", 1, /*log_fail=*/false);
        if (!property_to_id) {
            logger::info("vision-debug: Shader.PropertyToID(string) not resolved");
            return;
        }
        const int id = property_to_id(eft_api::cached_string(prop));
        logger::info(std::format("vision-debug: Shader.PropertyToID(\"{}\") = {}", prop, id));
    }

    // The forced-NVG look, read live from the Player card controls (published
    // by the ctor), mirroring thermal_cfg_snapshot: the tint comes from the
    // color picker (device profiles load it; the user may then tweak it), so
    // both write paths push the same resolved Color. Constants fallback until
    // the module exists.
    struct night_cfg {
        float intensity;
        float noise_intensity;
        float noise_scale;
        float mask_size;
        unity::color color;
    };

    inline night_cfg night_cfg_snapshot() {
        night_cfg cfg{
            constants::vision::nvg_intensity,
            constants::vision::nvg_noise_intensity,
            constants::vision::nvg_noise_scale,
            constants::vision::nvg_mask_size,
            unity::color(constants::vision::nvg_color_r, constants::vision::nvg_color_g,
                         constants::vision::nvg_color_b, constants::vision::nvg_color_a)};
        if (g_night_vision_tint_cfg) {
            const ImVec4 tint = g_night_vision_tint_cfg->get_value();
            cfg.color = unity::color(tint.x, tint.y, tint.z, tint.w);
        }
        if (g_night_vision_intensity_cfg) cfg.intensity = g_night_vision_intensity_cfg->get_value();
        if (g_night_vision_noise_intensity_cfg) cfg.noise_intensity = g_night_vision_noise_intensity_cfg->get_value();
        if (g_night_vision_noise_scale_cfg) cfg.noise_scale = g_night_vision_noise_scale_cfg->get_value();
        return cfg;
    }

    // Write the full-screen NVG tint + push it into the material. Does NOT touch
    // `_on`: the Mono path writes that first, the RS path drives it through
    // StartSwitch on the controller.
    inline void write_night_vision_settings(Il2CppObject* nv) {
        const night_cfg cfg = night_cfg_snapshot();
        set_float_field(nv, "Intensity", cfg.intensity);
        set_color_field(nv, "Color", cfg.color);
        set_float_field(nv, "NoiseIntensity", cfg.noise_intensity);
        set_float_field(nv, "NoiseScale", cfg.noise_scale);
        // No in-shader vignette: null the mask texture and zero the mask size.
        set_object_field(nv, "Mask", nullptr);
        set_float_field(nv, "MaskSize", cfg.mask_size);
        // Push the fields into the material (ApplyTemplate's inner step, without
        // the SetMask it also performs).
        Il2CppObjectInstance(nv).call_or_void<void (*)(Il2CppObject*)>("ApplySettings", 0);
        clear_texture_mask(get_object_field(nv, "TextureMask"));
    }

    // RS (Unity 6 RenderStack) NightVision: the wrapped effect is
    // RenderStackStructure.ImageEffects.NightVisionStructure.NightVision (an
    // IImageEffect), whose tint fields are compiler-generated BACKING fields --
    // NOT the legacy Mono names. Writing "Intensity"/"Color" against it resolves
    // to nothing, and ApplySettings() then pushes the still-zero defaults (black).
    // Write the real backing fields and call the parameterless ApplySettings()
    // (the same call NightVisionController.ApplySettings(template) makes after it
    // copies the template). No SetMask: Switch's TextureMask registration is
    // undone again right after Switch (disable_rs_texture_mask), because with
    // no template behind it the eyecup mask is null/size-0 and blacks the frame.
    //
    // Enable is the CONTROLLER's private Switch(bool), not NightVision.set_IsEnabled
    // alone. set_IsEnabled(true) writes `_isEnabled` (0x40) and rebuilds the setup
    // command buffer, but that is only 2 of the game's 4 steps: it never fires the
    // STATIC SetDefaultState(true) -> DefaultStateChanged -> OnDefaultStateChanged
    // -> RebuildCleanupCommandBuffer chain that settles the `_nightVisionOn` shader
    // global -- the black screen. The controller's Switch runs all 4 steps, exactly
    // as write_thermal_settings_rs already drives ThermalVisionController.Switch.
    // StartSwitch only routes through the StateSwitcher animation (Update -> Switch)
    // and never reaches the static path synchronously, so call Switch directly AFTER
    // ApplySettings, the same order the thermal fix uses.
    inline void write_night_vision_settings_rs(Il2CppObject* controller, Il2CppObject* nv) {
        const night_cfg cfg = night_cfg_snapshot();
        set_float_field(nv, "<Intensity>k__BackingField", cfg.intensity);
        set_color_field(nv, "<CurrentColor>k__BackingField", cfg.color);
        set_float_field(nv, "<NoiseIntensity>k__BackingField", cfg.noise_intensity);
        set_float_field(nv, "<NoiseScale>k__BackingField", cfg.noise_scale);
        // Grain follows the card: a raised noise intensity arms the noise pass
        // instead of the previous hardcoded-off.
        set_bool_field(nv, "<UseNoise>k__BackingField", cfg.noise_intensity > 0.f);
        // NightVisionController.Update (ISIL 135148982) re-pushes the effect's
        // <CurrentColor>k__BackingField (0x50) from the CONTROLLER's `_color`
        // (0x4C) every frame, scaled by the StateSwitcher Value
        // (1 - 2*Value). `_color` is only ever written by ApplySettings(template)
        // (the mod never passes a real template), so it stays at its black default
        // and the per-frame re-push overwrites the effect tint we just wrote.
        // Write the SOURCE field the controller's own Update reads, so the re-push
        // settles on the mod's tint instead of black. A single write is persistent:
        // nothing else writes `_color`, so every subsequent Update re-push reads it.
        set_color_field(controller, "_color", cfg.color);
        Il2CppObjectInstance(nv).call_or_void<void (*)(Il2CppObject*)>("ApplySettings", 0);
        // The full 4-step enable: NightVisionController.Switch(bool) stores
        // _isEnabled (0x40), fires SetDefaultState -> DefaultStateChanged ->
        // RebuildCleanupCommandBuffer (the missing static half), and rebuilds the
        // setup command buffer. The private method never forces Class::Init
        // (il2cpp_class_get_method_from_name gates on `initialized`), matching the
        // thermal path. The hidden trailing MethodInfo* is appended by call_or_void.
        Il2CppObjectInstance(controller).call_or_void<void (*)(Il2CppObject*, bool)>(
            "Switch", 1, true);
        // Switch registered this controller as a TextureMask holder with no
        // mask texture/size behind it (no template on this path): unregister
        // so the eyecup pass does not blacken the frame. See
        // disable_rs_texture_mask.
        disable_rs_texture_mask(controller);
    }

    // The forced-thermal look, read live from the Player card controls
    // (published by the ctor). Until the module exists the snapshot is the
    // measured game class defaults in constants::vision. Both write paths
    // (Mono ThermalVisionUtilities fields and the RS ThermalVisionState)
    // consume this one snapshot so card and shader can never disagree.
    struct thermal_cfg {
        int palette;
        float depth_fade;
        float main_coef;
        float min_temp;
        float ramp_shift;
    };

    inline thermal_cfg thermal_cfg_snapshot() {
        thermal_cfg cfg{
            constants::vision::thermal_ramp_palette,
            constants::vision::thermal_depth_fade,
            constants::vision::thermal_main_tex_color_coef,
            constants::vision::thermal_minimum_temperature,
            constants::vision::thermal_ramp_shift};
        if (g_thermal_palette_cfg) cfg.palette = g_thermal_palette_cfg->get_value();
        if (g_thermal_depth_fade_cfg) cfg.depth_fade = g_thermal_depth_fade_cfg->get_value();
        if (g_thermal_main_coef_cfg) cfg.main_coef = g_thermal_main_coef_cfg->get_value();
        if (g_thermal_min_temp_cfg) cfg.min_temp = g_thermal_min_temp_cfg->get_value();
        if (g_thermal_ramp_shift_cfg) cfg.ramp_shift = g_thermal_ramp_shift_cfg->get_value();
        return cfg;
    }

    inline const char* thermal_palette_name(const int palette) {
        static const char* names[] = {"Fusion", "Rainbow", "WhiteHot", "BlackHot"};
        return (palette >= 0 && palette < 4) ? names[palette] : "?";
    }

    // Write the full-screen thermal heatmap + push it into the material. Does NOT
    // touch `_on` (same split as write_night_vision_settings).
    inline void write_thermal_settings(Il2CppObject* thermal) {
        // Clear thermal artefacts (Stupid.Solutions Thermals) so the heatmap is
        // clean, matching the previous fix.
        set_bool_field(thermal, "IsFpsStuck", false);
        set_bool_field(thermal, "IsGlitch", false);
        set_bool_field(thermal, "IsMotionBlurred", false);
        set_bool_field(thermal, "IsNoisy", false);
        set_bool_field(thermal, "IsPixelated", false);

        // The ramp textures are populated on ThermalVisionUtilities at Init; only
        // the palette selection (and the ramp coefficients) are written here.
        const thermal_cfg cfg = thermal_cfg_snapshot();
        Il2CppObject* utils = get_object_field(thermal, "ThermalVisionUtilities");
        if (utils) {
            set_int_field(utils, "CurrentRampPalette", cfg.palette);
            set_float_field(utils, "DepthFade", cfg.depth_fade);
            Il2CppObject* values = get_object_field(utils, "ValuesCoefs");
            if (values) {
                set_float_field(values, "MainTexColorCoef", cfg.main_coef);
                set_float_field(values, "MinimumTemperatureValue", cfg.min_temp);
                set_float_field(values, "RampShift", cfg.ramp_shift);
            }
        }

        // Push the fields into the material (ApplyTemplate's inner step, without
        // the SetMask it also performs).
        Il2CppObjectInstance(thermal).call_or_void<void (*)(Il2CppObject*)>("SetMaterialProperties", 0);
        clear_texture_mask(get_object_field(thermal, "TextureMask"));
    }

    // RS (Unity 6 RenderStack) ThermalVision: the wrapped effect is
    // RenderStackStructure.ThermalVisionStructure.ThermalVision (an
    // IThermalVision IFeature), whose ramp/coef state is applied through
    // IThermalVision.ApplyState(cameraType, ThermalVisionState) -- NOT a field
    // write, and there is no SetMaterialProperties on the feature to push one.
    // This constructs a ThermalVisionState the same way ThermalVisionStateMapper.Map
    // does (allocate the state + a ValuesCoefs and write the backing fields
    // directly), then drives the feature through ApplyState -- the exact call
    // ThermalVisionController.ApplySettings makes (IThermalVision.ApplyState is
    // interface slot 6, dump.cs 19317; ThermalVision.ApplyState is class slot 10).
    //
    // ThermalVisionState (dump.cs 19322) has the same backing-field layout as
    // ThermalVisionStateParameters (19323); the game's own mapper allocates the
    // state object and writes those backing fields directly (never calling the
    // .ctor), so the `readonly` modifiers are not enforced at the memory level.
    // Overrides stays null: ThermalVisionRuntimeSettings.Resolve / ResolveRampTexture
    // fall back to the feature profile's utilities when Overrides is null, which
    // is the clean device-free path (no glitch / motion-blur / pixelation /
    // fps-stuck), matching the Mono path's artefact-clearing writes.
    //
    // The three Render() gates live on the RENDERER, not on the feature/controller,
    // and are set by its own OnActivated / OnStateApplied event handlers (see the
    // block right before `return true;`). write_thermal_settings_rs drives those
    // handlers directly, so it needs the renderer resolver -- forward-declared here
    // and defined below with the observe-only RenderStack tree walkers it depends on.
    inline Il2CppObject* rs_thermal_renderer(Il2CppObject* tv);

    inline bool write_thermal_settings_rs(Il2CppObject* controller, Il2CppObject* tv) {
        if (!controller || !tv || !tv->klass) return false;
        // ThermalVisionState / ValuesCoefs live in RenderStack.dll
        // (RenderStackStructure.ThermalVisionStructure), NOT Assembly-CSharp.dll.
        // Assembly-CSharp.dll only hosts the EFT.CameraControl.ThermalVisionController
        // wrapper; resolving the state/coef types from the wrong image was the
        // "ApplyState SKIPPED (ThermalVisionState/ValuesCoefs unresolved)" path.
        const Il2CppImage* rs_img = il2utils::resolve_image("RenderStack.dll");
        if (!rs_img) return false;
        const Il2CppClass* state_cls = il2utils::resolve_class(
            rs_img, "RenderStackStructure.ThermalVisionStructure", "ThermalVisionState");
        const Il2CppClass* values_cls = il2utils::resolve_class(
            rs_img, "RenderStackStructure.ThermalVisionStructure", "ValuesCoefs");
        if (!state_cls || !values_cls) return false;
        // Observe-only: Object::New runs Class::Init when the class is not
        // initialised. Gate first so we never allocate through a stale/not-yet-
        // built class.
        if (!il2cpp::il2cpp_class_initialized(state_cls)
            || !il2cpp::il2cpp_class_initialized(values_cls)) return false;

        const thermal_cfg cfg = thermal_cfg_snapshot();

        // ValuesCoefs (dump.cs 19335): three float backing fields. Write them
        // directly (the .ctor does the same three stores).
        Il2CppObject* values = il2cpp::il2cpp_object_new(values_cls);
        if (!values) return false;
        set_float_field(values, "<MainTexColorCoef>k__BackingField", cfg.main_coef);
        set_float_field(values, "<MinimumTemperatureValue>k__BackingField", cfg.min_temp);
        set_float_field(values, "<RampShift>k__BackingField", cfg.ramp_shift);

        // ThermalVisionState (dump.cs 19322): SelectablePalette enum at 0x10,
        // then DepthFade, ValuesCoefs, and the artefact/overrides fields.
        Il2CppObject* state = il2cpp::il2cpp_object_new(state_cls);
        if (!state) return false;
        set_int_field(state, "<CurrentRampPalette>k__BackingField", cfg.palette);
        set_float_field(state, "<DepthFade>k__BackingField", cfg.depth_fade);
        set_object_field(state, "<ValuesCoefs>k__BackingField", values);
        set_bool_field(state, "<IsNoisy>k__BackingField", false);
        set_float_field(state, "<NoiseIntensity>k__BackingField", 0.0f);
        set_bool_field(state, "<IsFpsStuck>k__BackingField", false);
        set_bool_field(state, "<IsGlitch>k__BackingField", false);
        set_bool_field(state, "<IsMotionBlurred>k__BackingField", false);
        set_bool_field(state, "<IsPixelated>k__BackingField", false);
        set_float_field(state, "<BlockCount>k__BackingField", 0.0f);
        // <Overrides>k__BackingField stays null (il2cpp_object_new zeroes it).

        // Drive the feature exactly as ThermalVisionController.ApplySettings does
        // (135148982 ISIL, ThermalVisionController.ApplySettings):
        // _thermalVision.ApplyState(_cameraType, state). _cameraType is
        // RenderStackStructure.Data.CameraType -- a ScriptableObject CLASS
        // (dump.cs TypeDefIndex 19941), i.e. an 8-byte object reference, NOT a
        // 4-byte value enum. Reading it as `int` truncated the pointer, so
        // ApplyState fired StateApplied with a garbage cameraType and the
        // heatmap never applied (the black screen). The hidden trailing
        // MethodInfo* is appended by call_or_void.
        Il2CppObject* camera_type = Il2CppObjectInstance(controller).get_field<Il2CppObject*>("_cameraType");
        Il2CppObjectInstance(tv).call_or_void<void (*)(Il2CppObject*, Il2CppObject*, Il2CppObject*)>(
            "ApplyState", 2, camera_type, state);

        // Enable the feature. The RS ThermalVision (IThermalVision : IFeature) has
        // NO enable byte: its only fields are Profile/Activated/Deactivated/
        // StateApplied, and the renderer keys on the Activated event, not a flag.
        // The on-gate lives on the CONTROLLER: <On>k__BackingField (0x43), read by
        // get_On() (`movzx eax, byte ptr [rcx+43h]`) and written by the PRIVATE
        // set_On() (`mov [rcx+43h], dl`). set_On alone writes the byte but never
        // fires Activated, so the real enable is Switch(bool) (RVA 0x12DC360), the
        // private method every controller path calls (StartSwitch's first-time
        // path, SetImmediate, ApplyTemplate, Dispose): it stores <On>k__BackingField,
        // then dispatches IThermalVision.Activate(_cameraType) (interface slot 4) on
        // rising / Deactivate (slot 5) on falling, then TextureMask.TryToEnable.
        // StartSwitch routes through the StateSwitcher animation (Update -> Switch)
        // and leaves On=0 here -- the black screen -- so call Switch(true) AFTER
        // ApplyState, the exact mirror of the NVG set_IsEnabled(true) fix. The
        // hidden trailing MethodInfo* is appended by call_or_void, and resolving
        // the private Switch never forces Class::Init (il2cpp_class_get_method_from_name
        // gates on `initialized` first, then scans the already-built method table).
        Il2CppObjectInstance(controller).call_or_void<void (*)(Il2CppObject*, bool)>(
            "Switch", 1, true);
        // Same TextureMask holdership as the NVG path: Switch registered this
        // controller with no mask texture/size behind it. Unregister so the
        // eyecup pass cannot blacken the heatmap. See disable_rs_texture_mask.
        disable_rs_texture_mask(controller);

        // ---- The three Render() gates, driven directly on the renderer ------
        //
        // Switch(true) -> IThermalVision.Activate fires the FEATURE's Activated
        // event, and ApplyState fires StateApplied. Those events reach the
        // renderer's OnActivated / OnStateApplied handlers, which are what actually
        // set the three gates Render() keys on: _isActive (0x90) = 1, _activeState
        // (0x80) = state, _runtimeSettings (0x88) = Resolve(state, profile). But
        // both handlers gate on
        //     cameraType == this._featureContext.<CameraType>k__BackingField
        // and silently skip (OnActivated also skips the FeatureContext.AddCommandBuffer
        // calls that attach the draw command buffers) when the controller's
        // _cameraType is a DIFFERENT CameraType instance than the renderer's
        // FeatureContext holds -- the observed case where the events fire but all
        // three gates stay zero and Render() short-circuits. Drive the renderer's
        // own handlers DIRECTLY with the renderer's OWN camera type, so the gate
        // always passes. Both are private, resolved by name through the
        // already-initialized renderer class (no Class::Init); every read is a
        // fault-safe get_field, and every call is a call_or_void that no-ops on a
        // resolver miss. OnActivated is idempotent (early-returns when _isActive is
        // already 1); OnStateApplied recomputes _runtimeSettings through
        // ThermalVisionRuntimeSettings.Resolve(state, profile) -- the same call the
        // event path would have made, so Render()'s runtime-settings dereferences
        // stay valid.
        Il2CppObject* renderer = rs_thermal_renderer(tv);
        if (renderer) {
            Il2CppObjectInstance ri(renderer);
            Il2CppObject* ctx = ri.get_field<Il2CppObject*>("_featureContext");
            Il2CppObject* rct = ctx
                ? Il2CppObjectInstance(ctx).get_field<Il2CppObject*>("<CameraType>k__BackingField")
                : nullptr;
            if (rct) {
                ri.call_or_void<void (*)(Il2CppObject*, Il2CppObject*, Il2CppObject*)>(
                    "OnStateApplied", 2, rct, state);
                ri.call_or_void<void (*)(Il2CppObject*, Il2CppObject*)>(
                    "OnActivated", 1, rct);
            }
        }
        return true;
    }

    // Observe-only RenderStack readiness. RenderStackInstance._instance (the built
    // RenderStack) is a static field with NO .cctor, so reading it never forces
    // Class::Init. It becomes non-null when RenderStackController.Initialize() ->
    // RenderStackInstance.Initialize(profile, volumeSystem) builds the stack at scene
    // load; Dispose()/RecordState() write 0 back into it, so a stale pointer re-arms
    // here. Once non-null, RenderStackInstance.GetFeature / GetImageEffect are safe to
    // call: they null-check _instance and return null instead of faulting (ISIL shows
    // `jbe` to `xor eax,eax; ret`), so controller.Initialize() can re-fetch the feature.
    inline Il2CppObject* render_stack_instance_ptr() {
        static const Il2CppClass* rs = [] {
            Il2CppImage* img = il2utils::resolve_image("RenderStack.dll");
            return img
                ? il2utils::resolve_class(img, "RenderStackStructure.Core", "RenderStackInstance")
                : nullptr;
        }();
        if (!rs || !il2cpp::il2cpp_class_initialized_observe(rs)) return nullptr;
        const void* sf = il2cpp::il2cpp_class_static_fields(rs);
        if (!sf) return nullptr;
        Il2CppObject* instance = nullptr;
        std::memcpy(&instance, sf, sizeof(void*));
        return eft_api::is_il2cpp_object_likely_valid(instance) ? instance : nullptr;
    }

    inline bool render_stack_instance_ready() {
        return render_stack_instance_ptr() != nullptr;
    }

    // Observe-only static value read (bool/int/ref) from a class resolved by
    // (image, namespace, name). Every step gates on the class being initialized and
    // never forces Class::Init: resolve_field stops the walk at an uninitialized
    // class, and il2cpp_class_static_fields returns null while static_fields (0xA0)
    // is not built yet. The blob is read at the field's offset -- the same pattern
    // render_stack_instance_ptr and BotBehaviorModule use for static slots.
    template <typename T>
    inline bool rs_static_value(const char* image, const char* ns, const char* klass,
                                const char* field, T& out) {
        Il2CppImage* img = il2utils::resolve_image(image);
        if (!img) return false;
        const Il2CppClass* cls = il2utils::resolve_class(img, ns, klass);
        if (!cls) return false;
        FieldInfo* f = il2utils::resolve_field(cls, field);
        if (!f) return false;
        void* sf = il2cpp::il2cpp_class_static_fields(cls);
        if (!sf) return false;
        std::memcpy(&out, static_cast<const char*>(sf) + f->offset, sizeof(T));
        return true;
    }

    // ---- TA_DEBUG_VISION=1: RenderStack tree dump --------------------------
    //
    // NVG/thermal is still black even though _isEnabled=1 / settled-enable=1 and the
    // fields are written, so the black is one layer deeper: the RenderStack effect's
    // RenderStackInstance is not producing an image. This walks the whole tree ONCE per
    // rising edge and prints one line per node, so the live gap (registration / pass /
    // material / shader) is visible without per-frame spam.
    //
    // Tree shape (dump.cs 135148982, RenderStack.dll / RenderStackStructure.Core):
    //   RenderStackInstance._instance  (static 0x0) -> RenderStack
    //   RenderStack._features   (0x18) -> FeatureSet
    //   RenderStack._renderers  (0x28) -> List<CameraRenderer>
    //   FeatureSet._features    (0x10) -> List<IFeature>              (ThermalVision)
    //   CameraRenderer._imageEffects (0x18) -> ImageEffects
    //   CameraRenderer._renderers    (0x20) -> List<IFeatureRenderer> (ThermalVisionRenderer)
    //   ImageEffects._imageEffects   (0x20) -> List<IImageEffect>     (NightVision)
    //   NightVision._material        (0x18) -> Material
    //   ThermalVisionRenderer._material (0x70) -> Material
    //   Material.get_shader() -> Shader; Unity names via unity::get_name.
    //
    // Every read is by RESOLVED NAME (no hardcoded offset), observe-only: field reads go
    // through il2utils::try_read_field (fault-safe), and resolve_field / resolve_class gate
    // on class initialization and never force Class::Init. The walk is iterative (max depth
    // 3), node-bounded (64), and item-bounded (16 per list); each field degrades to
    // "<null>"/"<unreadable>".

    // A live reference-typed field for TRAVERSAL, observe-only. Null on a missing field,
    // a read fault, an uninitialized class, or a non-live value.
    inline Il2CppObject* rs_tree_ref(Il2CppObject* obj, const char* name) {
        if (!eft_api::is_il2cpp_object_likely_valid(obj)) return nullptr;
        FieldInfo* f = il2utils::resolve_field(obj->klass, name);
        if (!f) return nullptr;
        Il2CppObject* v = nullptr;
        if (!il2utils::try_read_field<Il2CppObject*>(obj, f, v)) return nullptr;
        return eft_api::is_il2cpp_object_likely_valid(v) ? v : nullptr;
    }

    // The live count of a List<T> (`_size`), observe-only; 0 when unreadable.
    inline int rs_tree_list_size(Il2CppObject* list) {
        if (!eft_api::is_il2cpp_object_likely_valid(list)) return 0;
        FieldInfo* f = il2utils::resolve_field(list->klass, "_size");
        if (!f) return 0;
        int n = 0;
        il2utils::try_read_field<int>(list, f, n);
        return n > 0 ? n : 0;
    }

    // The live elements of a List<T> as Il2CppObject*, bounded. `_items` is the backing
    // array (its max_length is the CAPACITY), `_size` is the live count, so the loop is
    // clamped to the list's own count, never to the array's capacity.
    inline void rs_tree_list_elems(Il2CppObject* list, std::vector<Il2CppObject*>& out, int max_items) {
        if (!eft_api::is_il2cpp_object_likely_valid(list)) return;
        FieldInfo* items_f = il2utils::resolve_field(list->klass, "_items");
        if (!items_f) return;
        Il2CppArray* arr = nullptr;
        if (!il2utils::try_read_field<Il2CppArray*>(list, items_f, arr)) return;
        const int size = rs_tree_list_size(list);
        if (size <= 0) return;
        const int want = (std::min)(size, max_items);
        const auto elems = eft_api::il2cpp_array_range<Il2CppObject*>(arr, static_cast<size_t>(want));
        for (size_t i = 0; i < elems.size(); ++i) {
            Il2CppObject* e = elems[i];
            if (eft_api::is_il2cpp_object_likely_valid(e)) out.push_back(e);
        }
    }

    // A Unity-object label for a value we already hold: the managed name, or the address
    // when the name is empty. Null/invalid degrades to "<null>".
    inline std::string rs_tree_label(Il2CppObject* obj) {
        if (!eft_api::is_il2cpp_object_likely_valid(obj)) return "<null>";
        std::string n = unity::get_name(obj);
        if (!n.empty()) return n;
        return std::format("0x{:X}", reinterpret_cast<uintptr_t>(obj));
    }

    // The VALUE of a reference field, distinguishing "field unreadable" (missing name /
    // read fault / class not initialized) from "field read null". Both are different
    // failure modes, and the lead's gap question needs them apart.
    inline std::string rs_tree_field_label(Il2CppObject* obj, const char* name) {
        if (!eft_api::is_il2cpp_object_likely_valid(obj)) return "<null>";
        FieldInfo* f = il2utils::resolve_field(obj->klass, name);
        if (!f) return "<unreadable>";
        Il2CppObject* v = nullptr;
        if (!il2utils::try_read_field<Il2CppObject*>(obj, f, v)) return "<unreadable>";
        if (!v) return "<null>";
        return rs_tree_label(v);
    }

    // The shader bound to a Material, via Material.get_shader() -> Shader name.
    inline std::string rs_tree_material_shader(Il2CppObject* material) {
        if (!eft_api::is_il2cpp_object_likely_valid(material)) return "<null>";
        Il2CppObjectInstance mi(material);
        const auto get_shader = mi.get_method<Il2CppObject* (*)(Il2CppObject*)>("get_shader", 0, /*log_fail=*/false);
        if (!get_shader) return "<unresolved>";
        return rs_tree_label(get_shader(material));
    }

    // ---- TA_DEBUG_VISION=1: material-uniform read-back ----------------------
    //
    // The managed writes settle in the EFFECT's backing fields (CurrentColor /
    // ThermalVisionState), but "still black" means the question is one layer
    // deeper: did ApplySettings / ApplyState actually push those values into the
    // MATERIAL the shader samples? Material.GetColor / GetFloat / GetTexture read
    // the same native Material property storage that SetColor / SetFloatImpl /
    // SetTextureImpl write, so a read-back here shows set-vs-default directly.
    // The scalar shader-global GETTERS are stripped from this Unity 6 build
    // (note_getglobalfloat_stripped_once), so `_NightVisionOn` / `_ThermalVisionOn`
    // -- written with Shader.SetGlobalFloat -- are reported by PropertyToID only.
    //
    // sret ABI (proven by get_forward / get_Velocity call sites): a struct return
    // (Color) passes a hidden return-buffer pointer FIRST, then `this`. All reads
    // resolve by name, gate on the class being initialized, and never force
    // Class::Init. `get_method_by_param` is used (not bare name+arity) because
    // Material.GetColor/GetFloat overload on (string) vs (int).

    template <size_t N>
    inline bool material_get_color(Il2CppObject* material, const char (&prop)[N], unity::color& out) {
        if (!eft_api::is_il2cpp_object_likely_valid(material)) return false;
        const auto get = Il2CppObjectInstance(material).get_method_by_param<
            unity::color* (*)(unity::color*, Il2CppObject*, Il2CppString*)>(
            "GetColor", 1, 0, IL2CPP_TYPE_STRING, /*log_fail=*/false);
        if (!get) return false;
        get(&out, material, eft_api::cached_string(prop));
        return true;
    }

    template <size_t N>
    inline bool material_get_float(Il2CppObject* material, const char (&prop)[N], float& out) {
        if (!eft_api::is_il2cpp_object_likely_valid(material)) return false;
        const auto get = Il2CppObjectInstance(material).get_method_by_param<
            float (*)(Il2CppObject*, Il2CppString*)>(
            "GetFloat", 1, 0, IL2CPP_TYPE_STRING, /*log_fail=*/false);
        if (!get) return false;
        out = get(material, eft_api::cached_string(prop));
        return true;
    }

    template <size_t N>
    inline Il2CppObject* material_get_texture(Il2CppObject* material, const char (&prop)[N]) {
        if (!eft_api::is_il2cpp_object_likely_valid(material)) return nullptr;
        const auto get = Il2CppObjectInstance(material).get_method_by_param<
            Il2CppObject* (*)(Il2CppObject*, Il2CppString*)>(
            "GetTexture", 1, 0, IL2CPP_TYPE_STRING, /*log_fail=*/false);
        if (!get) return nullptr;
        Il2CppObject* tex = get(material, eft_api::cached_string(prop));
        return eft_api::is_il2cpp_object_likely_valid(tex) ? tex : nullptr;
    }

    // The thermal feature carries no material: ThermalVisionRenderer owns
    // `_material` (0x70) and is reachable via RenderStack._renderers ->
    // CameraRenderer._renderers (List<IFeatureRenderer>), back-linked to the
    // feature by `_feature` (0x10). The renderer also carries `_isActive` (0x90),
    // the byte Render() keys on, so the walk is split: one helper returns the
    // renderer object, the other its material.
    inline Il2CppObject* rs_thermal_renderer(Il2CppObject* tv) {
        if (!tv) return nullptr;
        Il2CppObject* rs = render_stack_instance_ptr();
        if (!rs) return nullptr;
        std::vector<Il2CppObject*> cam_list;
        rs_tree_list_elems(rs_tree_ref(rs, "_renderers"), cam_list, 16);
        for (Il2CppObject* cam : cam_list) {
            std::vector<Il2CppObject*> fx_list;
            rs_tree_list_elems(rs_tree_ref(cam, "_renderers"), fx_list, 16);
            for (Il2CppObject* fx : fx_list) {
                if (rs_tree_ref(fx, "_feature") == tv)
                    return fx;
            }
        }
        return nullptr;
    }

    inline Il2CppObject* rs_thermal_renderer_material(Il2CppObject* tv) {
        Il2CppObject* renderer = rs_thermal_renderer(tv);
        return renderer ? rs_tree_ref(renderer, "_material") : nullptr;
    }

    // ---- direct material-uniform writes -------------------------------------
    //
    // The RS effect's ApplySettings (NVG) / ApplyState (thermal) can leave the
    // MATERIAL at shader defaults even after the effect's own BACKING fields are
    // written (135148982 log: NVG <Intensity>k__BackingField = 1.000 while the
    // material's `_Intensity` reads 0.000, and thermal `_RampTex` reads <null>).
    // The shader samples the material, so the mod's values never reach the pass
    // and the screen stays black. Write the uniforms DIRECTLY on the material,
    // through the same managed SetFloat/SetColor/SetTexture the game's own
    // renderer uses, instead of relying on ApplySettings/ApplyState to push them.
    //
    // Each set resolves by name + first-param STRING filter (the int nameID
    // overloads are declared first and would read our Il2CppString* as a garbage
    // nameID), gates on the class being initialized, and never forces Class::Init.
    // Every value is read fault-safely with the configured constant as fallback,
    // so a failed read can never write a black (0) tint or a null palette.

    // Material.SetFloat(string, float) -> SetFloatImpl(PropertyToID(name), v).
    template <size_t N>
    inline bool material_set_float(Il2CppObject* material, const char (&prop)[N], float v) {
        if (!eft_api::is_il2cpp_object_likely_valid(material)) return false;
        const auto set = Il2CppObjectInstance(material).get_method_by_param<
            void (*)(Il2CppObject*, Il2CppString*, float)>(
            "SetFloat", 2, 0, IL2CPP_TYPE_STRING, /*log_fail=*/false);
        if (!set) return false;
        set(material, eft_api::cached_string(prop), v);
        return true;
    }

    // Material.SetColor(string, Color) -> SetColorImpl(PropertyToID(name), c).
    template <size_t N>
    inline bool material_set_color(Il2CppObject* material, const char (&prop)[N], const unity::color& c) {
        if (!eft_api::is_il2cpp_object_likely_valid(material)) return false;
        const auto set = Il2CppObjectInstance(material).get_method_by_param<
            void (*)(Il2CppObject*, Il2CppString*, const unity::color*)>(
            "SetColor", 2, 0, IL2CPP_TYPE_STRING, /*log_fail=*/false);
        if (!set) return false;
        set(material, eft_api::cached_string(prop), &c);
        return true;
    }

    // Material.SetTexture(string, Texture) -> SetTextureImpl(PropertyToID(name), t).
    template <size_t N>
    inline bool material_set_texture(Il2CppObject* material, const char (&prop)[N], Il2CppObject* tex) {
        if (!eft_api::is_il2cpp_object_likely_valid(material)) return false;
        const auto set = Il2CppObjectInstance(material).get_method_by_param<
            void (*)(Il2CppObject*, Il2CppString*, Il2CppObject*)>(
            "SetTexture", 2, 0, IL2CPP_TYPE_STRING, /*log_fail=*/false);
        if (!set) return false;
        set(material, eft_api::cached_string(prop), tex);
        return true;
    }

    // The WhiteHot ramp texture, resolved the way the game's
    // ThermalVisionRuntimeSettings.ResolveRampTexture falls back when
    // state.Overrides is null (our constructed state):
    //   ThermalVision.<Profile>k__BackingField             (0x10)
    //     -> ThermalVisionProfile._thermalVisionUtilities  (0x58)
    //     -> ThermalVisionUtilities.RampTexPalletteConnectors (0x10, List)
    //     -> RampTexPalletteConnector.SelectablePalette    (0x10) == WhiteHot (2)
    //     -> RampTexPalletteConnector.Texture              (0x18)
    // Offsets are pinned from dump.cs 19333 / ISIL 135148982 (ResolveRampTexture,
    // get_ThermalVisionUtilities, RampPaletteEntry). Every step is observe-only
    // and fault-safe; null when the chain is not built yet or any read faults.
    //
    // WhiteHot == 2 is CONFIRMED, not assumed: both SelectablePalette enums
    // (RenderStackStructure.ThermalVisionStructure.SelectablePalette, TypeDefIndex
    // 19332, and ThermalVisionComponent.SelectablePalette, TypeDefIndex 11704) declare
    // Fusion=0 Rainbow=1 WhiteHot=2 BlackHot=3, and ThermalVisionStateMapper.MapPalette
    // is an identity map. Each connector's palette value and resolved Texture name are
    // logged so the live palette->texture binding is visible (a texture asset may be
    // named anything -- e.g. the WhiteHot slot can point at a texture the devs named
    // "GrayscaleRevertRamp" -- which the enum value alone cannot show).
    inline Il2CppObject* rs_thermal_whitehot_texture(Il2CppObject* tv) {
        Il2CppObject* profile = rs_tree_ref(tv, "<Profile>k__BackingField");
        if (!profile) return nullptr;
        Il2CppObject* utilities = rs_tree_ref(profile, "_thermalVisionUtilities");
        if (!utilities) return nullptr;
        Il2CppObject* connectors = rs_tree_ref(utilities, "RampTexPalletteConnectors");
        if (!connectors) return nullptr;
        std::vector<Il2CppObject*> elems;
        rs_tree_list_elems(connectors, elems, 16);
        for (Il2CppObject* c : elems) {
            if (!eft_api::is_il2cpp_object_likely_valid(c)) continue;
            int palette = -1;
            if (FieldInfo* pf = il2utils::resolve_field(c->klass, "SelectablePalette"))
                il2utils::try_read_field<int>(c, pf, palette);
            Il2CppObject* tex = nullptr;
            if (FieldInfo* tf = il2utils::resolve_field(c->klass, "Texture"))
                il2utils::try_read_field<Il2CppObject*>(c, tf, tex);
            if (ta_debug_vision())
                logger::info(std::format("vision-debug[thermal-rs]: ramp-connector palette={} texture={}",
                    palette, rs_tree_label(tex)));
            if (palette != thermal_cfg_snapshot().palette) continue;
            return eft_api::is_il2cpp_object_likely_valid(tex) ? tex : nullptr;
        }
        return nullptr;
    }

    // Push the NVG tint DIRECTLY onto the material: `_Intensity` (the flat shader
    // multiplier; 0 = black) and `_Color` (the phosphor tint). Values come from
    // the effect's backing fields -- ISIL 135148982 get/set_Intensity read/write
    // [rcx+48h] and get/set_CurrentColor read/write [rcx+50h], so <Intensity>
    // k__BackingField is 0x48 (the earlier 0x50 reading was CurrentColor, not
    // Intensity) -- with the configured constants as fault-safe fallback.
    inline void write_night_vision_material_uniforms(Il2CppObject* nv) {
        if (!nv) return;
        Il2CppObject* material = rs_tree_ref(nv, "_material");   // 0x18
        if (!material) return;

        float intensity = constants::vision::nvg_intensity;
        if (FieldInfo* f = il2utils::resolve_field(nv->klass, "<Intensity>k__BackingField"))
            il2utils::try_read_field<float>(nv, f, intensity);
        material_set_float(material, "_Intensity", intensity);

        unity::color color(
            constants::vision::nvg_color_r,
            constants::vision::nvg_color_g,
            constants::vision::nvg_color_b,
            constants::vision::nvg_color_a);
        if (FieldInfo* cf = il2utils::resolve_field(nv->klass, "<CurrentColor>k__BackingField"))
            il2utils::try_read_field<unity::color>(nv, cf, color);
        material_set_color(material, "_Color", color);
    }

    // Push the thermal palette DIRECTLY onto the material: `_RampTex` is the
    // WhiteHot ramp texture (null today = no palette = black). The palette is the
    // game's own WhiteHot texture from the feature profile's utilities; when it
    // cannot be resolved fault-safely, log <ramp-unresolved> once and leave the
    // material untouched rather than write a null texture.
    inline void write_thermal_material_uniforms(Il2CppObject* tv) {
        if (!tv) return;
        Il2CppObject* material = rs_thermal_renderer_material(tv);  // 0x70
        if (!material) return;
        Il2CppObject* ramp = rs_thermal_whitehot_texture(tv);
        if (ramp) {
            material_set_texture(material, "_RampTex", ramp);
            return;
        }
        static bool ramp_unresolved_logged = false;
        if (!ramp_unresolved_logged) {
            ramp_unresolved_logged = true;
            logger::info("vision-debug[thermal-rs]: <ramp-unresolved> (WhiteHot Texture "
                         "not reachable via ThermalVision.Profile._thermalVisionUtilities."
                         "RampTexPalletteConnectors)");
        }
    }

    // NVG: the tint is the material's `_Color` and `_Intensity` (written by
    // ApplySettings); the enable is the `_NightVisionOn` shader global.
    inline void dump_nvg_material_uniforms(Il2CppObject* nv) {
        Il2CppObject* material = rs_tree_ref(nv, "_material");
        if (!material) {
            logger::info("vision-debug[nvg-rs]: material=<null> (no _material on NightVision)");
            return;
        }
        unity::color c{0.f, 0.f, 0.f, 0.f};
        const bool color_ok = material_get_color(material, "_Color", c);
        float intensity = 0.f;
        const bool intensity_ok = material_get_float(material, "_Intensity", intensity);
        logger::info(std::format(
            "vision-debug[nvg-rs]: material=0x{:X} shader={} _Color={} _Intensity={}",
            reinterpret_cast<uintptr_t>(material), rs_tree_material_shader(material),
            color_ok ? std::format("({:.3f},{:.3f},{:.3f},{:.3f})", c.r, c.g, c.b, c.a)
                     : std::string("<unresolved>"),
            intensity_ok ? std::format("{:.3f}", intensity) : std::string("<unresolved>")));
        vision_debug_global("_NightVisionOn");
        // The on/off VALUE the renderer writes to the global (RebuildSetupCommandBuffer:
        // SetGlobalFloat(NightVisionOnId, _isEnabled || _defaultNightVisionEnabled)).
        // GetGlobalFloat is stripped, so read the two inputs and the game's cached
        // PropertyToID instead of the global float itself.
        const bool is_enabled = Il2CppObjectInstance(nv).get_field<bool>("_isEnabled");
        bool default_enabled = false;
        const bool default_ok = rs_static_value<bool>(
            "RenderStack.dll", "RenderStackStructure.ImageEffects.NightVisionStructure",
            "NightVision", "_defaultNightVisionEnabled", default_enabled);
        int on_id = -1;
        rs_static_value<int>(
            "RenderStack.dll", "RenderStackStructure.ImageEffects.NightVisionStructure",
            "NightVision", "NightVisionOnId", on_id);
        logger::info(std::format(
            "vision-debug[nvg-rs]: _isEnabled={} _defaultNightVisionEnabled={} NightVisionOnId={} global_predicted={}",
            is_enabled ? 1 : 0,
            default_ok ? (default_enabled ? 1 : 0) : -1,
            on_id,
            (is_enabled || default_enabled) ? 1 : 0));
    }

    // Thermal: the palette is the material's `_RampTex` (selected by
    // CurrentRampPalette -> ResolveRampTexture), plus the floats ApplyState wrote.
    inline void dump_thermal_material_uniforms(Il2CppObject* tv) {
        Il2CppObject* material = rs_thermal_renderer_material(tv);
        if (!material) {
            logger::info("vision-debug[thermal-rs]: material=<null> (ThermalVisionRenderer not found / no _material)");
            return;
        }
        float depth_fade = 0.f;
        const bool df_ok = material_get_float(material, "_DepthFade", depth_fade);
        float ramp_shift = 0.f;
        const bool rs_ok = material_get_float(material, "_RampShift", ramp_shift);
        Il2CppObject* ramp = material_get_texture(material, "_RampTex");
        logger::info(std::format(
            "vision-debug[thermal-rs]: material=0x{:X} shader={} _DepthFade={} _RampShift={} _RampTex={}",
            reinterpret_cast<uintptr_t>(material), rs_tree_material_shader(material),
            df_ok ? std::format("{:.3f}", depth_fade) : std::string("<unresolved>"),
            rs_ok ? std::format("{:.3f}", ramp_shift) : std::string("<unresolved>"),
            rs_tree_label(ramp)));
        vision_debug_global("_ThermalVisionOn");
        // The on/off value the renderer keys on (ThermalVisionRenderer.Render reads
        // `_isActive` (0x90) and skips the draw while it is 0; the cleanup command
        // buffer SetGlobalFloat(ThermalVisionOnId, ...) follows the same byte).
        Il2CppObject* renderer = rs_thermal_renderer(tv);
        const bool is_active = renderer
            ? Il2CppObjectInstance(renderer).get_field<bool>("_isActive") : false;
        int on_id = -1;
        rs_static_value<int>(
            "RenderStack.dll", "RenderStackStructure.ThermalVisionStructure",
            "ThermalVisionRenderer", "ThermalVisionOnId", on_id);
        logger::info(std::format(
            "vision-debug[thermal-rs]: renderer=0x{:X} _isActive={} ThermalVisionOnId={} global_predicted={}",
            reinterpret_cast<uintptr_t>(renderer),
            is_active ? 1 : 0, on_id, is_active ? 1 : 0));
    }

    // ---- TA_DEBUG_VISION=1: render-layer probe ------------------------------
    //
    // NVG/thermal is still black with _isEnabled=1, global_predicted=1, the material
    // correct and the property name right, so the remaining suspect is the RENDER
    // layer: either the effect's Render()/Blit pass never runs (the effect is not in
    // the ACTIVE camera's image-effects / feature-renderer list), or the setup command
    // buffer's SetGlobalFloat(NightVisionOnId/ThermalVisionOnId, 1) never executes.
    //
    // ISIL 135148982 search result: NEITHER NightVision NOR ThermalVisionRenderer has an
    // isBuilt/enabled bool on its command buffers. NightVision._setupCommandBuffer (0x28)
    // / _cleanupCommandBuffer (0x30) and ThermalVisionRenderer's five _*Cb fields
    // (0x48..0x68) are readonly CommandBuffers created in .ctor and refilled by
    // RebuildSetupCommandBuffer / RebuildShaderStateSetupCommandBuffers; the enable byte
    // (_isEnabled 0x40 / _isActive 0x90) IS the "rebuilt with value=1" signal, because
    // those Rebuild* methods compute the SetGlobalFloat value FROM the enable byte.
    // Shader.GetGlobalFloat is stripped from this Unity 6 build (see
    // note_getglobalfloat_stripped_once), so the render-layer proxy is (a) membership in
    // the active camera's list and (b) the CommandBuffer's native m_Ptr (UnityEngine.
    // Object.m_Ptr at 0x10, inherited) as the attached/live signal.
    //
    // NightVision.Render (ISIL Slot 6) does NOT gate on _isEnabled -- it just
    // CommandBuffer.Blit(context.Source -> Destination, _material) -- so the ImageEffects
    // system gates on get_IsEnabled() + list membership. ThermalVisionRenderer.Render
    // gates on _isActive (0x90) AND _activeState (0x80) != null AND _runtimeSettings
    // (0x88) != null, so those three are the thermal "pass will run" signal.

    // Does the IImageEffect sit in some camera-renderer's ImageEffects list? The active
    // camera is the one whose ImageEffects._imageEffects list contains the effect, so
    // this reuses the existing rs-tree walk (RenderStack._renderers -> CameraRenderer.
    // _imageEffects -> ImageEffects._imageEffects) and compares identity.
    inline bool rs_image_effect_in_active_camera(Il2CppObject* ie) {
        if (!eft_api::is_il2cpp_object_likely_valid(ie)) return false;
        Il2CppObject* rs = render_stack_instance_ptr();
        if (!rs) return false;
        std::vector<Il2CppObject*> cam_list;
        rs_tree_list_elems(rs_tree_ref(rs, "_renderers"), cam_list, 16);
        for (Il2CppObject* cam : cam_list) {
            Il2CppObject* image_effects = rs_tree_ref(cam, "_imageEffects");
            if (!image_effects) continue;
            std::vector<Il2CppObject*> ie_list;
            rs_tree_list_elems(rs_tree_ref(image_effects, "_imageEffects"), ie_list, 16);
            for (Il2CppObject* e : ie_list)
                if (e == ie) return true;
        }
        return false;
    }

    // The native m_Ptr of a Unity CommandBuffer (UnityEngine.Object.m_Ptr at 0x10,
    // inherited). Zero means the CommandBuffer object has no live native backing --
    // the closest managed-side "command buffer built/attached" signal, since neither
    // NightVision nor ThermalVisionRenderer keeps an isBuilt/enabled bool.
    inline uintptr_t rs_command_buffer_native_ptr(Il2CppObject* cb) {
        if (!eft_api::is_il2cpp_object_likely_valid(cb)) return 0;
        FieldInfo* f = il2utils::resolve_field(cb->klass, "m_Ptr");
        if (!f) return 0;
        uintptr_t p = 0;
        il2utils::try_read_field<uintptr_t>(cb, f, p);
        return p;
    }

    // NVG: one line that separates (a) not in the active camera's image-effects list,
    // (b) setup command buffer not built/attached, vs (c) both on but still black.
    inline void dump_nvg_render_layer(Il2CppObject* nv) {
        const bool enabled = Il2CppObjectInstance(nv).get_field<bool>("_isEnabled");
        const bool in_camera = rs_image_effect_in_active_camera(nv);
        Il2CppObject* setup_cb = rs_tree_ref(nv, "_setupCommandBuffer");
        const uintptr_t cb_ptr = rs_command_buffer_native_ptr(setup_cb);
        logger::info(std::format(
            "vision-debug[nvg-rs]: render-layer _isEnabled={} in_active_camera_image_effects={} setup_cb=0x{:X} setup_cb_m_Ptr=0x{:X}",
            enabled ? 1 : 0, in_camera ? 1 : 0,
            reinterpret_cast<uintptr_t>(setup_cb), cb_ptr));
    }

    // Thermal: the Render() gate is _isActive (0x90) AND _activeState (0x80) AND
    // _runtimeSettings (0x88) all live, plus renderer membership in a camera-renderer's
    // feature-renderer list (rs_thermal_renderer walks RenderStack._renderers ->
    // CameraRenderer._renderers and returns null when absent). One line separates
    // (a) renderer not in a camera, (b) Render() gate closed / command buffer not built,
    // vs (c) everything on but still black.
    inline void dump_thermal_render_layer(Il2CppObject* tv) {
        Il2CppObject* renderer = rs_thermal_renderer(tv);
        const bool in_camera = renderer != nullptr;
        const bool is_active = renderer
            ? Il2CppObjectInstance(renderer).get_field<bool>("_isActive") : false;
        const bool has_state = renderer && rs_tree_ref(renderer, "_activeState") != nullptr;
        const bool has_runtime = renderer && rs_tree_ref(renderer, "_runtimeSettings") != nullptr;
        Il2CppObject* setup_cb = renderer ? rs_tree_ref(renderer, "_shaderStateBeforeGBufferCb") : nullptr;
        const uintptr_t cb_ptr = rs_command_buffer_native_ptr(setup_cb);
        logger::info(std::format(
            "vision-debug[thermal-rs]: render-layer _isActive={} in_active_camera_renderers={} _activeState={} _runtimeSettings={} shader_state_cb=0x{:X} cb_m_Ptr=0x{:X}",
            is_active ? 1 : 0, in_camera ? 1 : 0,
            has_state ? 1 : 0, has_runtime ? 1 : 0,
            reinterpret_cast<uintptr_t>(setup_cb), cb_ptr));
    }

    // ---- Real-goggles observer -------------------------------------------------
    //
    // When the game's OWN device path turns NV/thermal on (player equips and
    // switches real goggles; our toggles off), log the live state once per
    // activation so a forced-path blackout can be diffed against the working
    // configuration instead of guessed at. The texture-mask line is the point:
    // holders/size/maskTex are exactly the values the forced path used to leave
    // at null/0 (see disable_rs_texture_mask). The compact lines are info-level
    // and once-per-activation (ritual toggle events are rare, so this never
    // spam-logs per frame); the full field dump stays behind TA_DEBUG_VISION,
    // alongside the forced path's rising-edge dumps under the same gate.
    // unity::color has no default constructor, so get_field<color> cannot be
    // used; read into a pre-initialized value instead. Misses read as black.
    inline unity::color read_color_field_observe(Il2CppObject* obj, const char* name) {
        unity::color out(0.f, 0.f, 0.f, 0.f);
        if (!obj || !obj->klass) return out;
        if (FieldInfo* f = il2utils::resolve_field(obj->klass, name))
            il2utils::try_read_field<unity::color>(obj, f, out);
        return out;
    }

    inline void dump_rs_texture_mask_state(const char* kind, Il2CppObject* controller) {
        Il2CppObject* mask = get_object_field(controller, "_textureMaskEffect");
        if (!mask) {
            logger::info(std::format("vision-real[{}]: textureMask=<null>", kind));
            return;
        }
        Il2CppObject* holders = get_object_field(mask, "_textureMaskHolders");
        const int holder_count = holders
            ? Il2CppObjectInstance(holders).get_field<int>("_count") : -1;
        const bool has_overlay = Il2CppObjectInstance(mask).get_field<bool>("_hasOverlay");
        const float size = Il2CppObjectInstance(mask).get_field<float>("<Size>k__BackingField");
        Il2CppObject* mask_tex = get_object_field(mask, "<Mask>k__BackingField");
        logger::info(std::format(
            "vision-real[{}]: textureMask=0x{:X} holders={} hasOverlay={} size={:.3f} maskTex=0x{:X}",
            kind, reinterpret_cast<uintptr_t>(mask), holder_count, has_overlay ? 1 : 0, size,
            reinterpret_cast<uintptr_t>(mask_tex)));
    }

    // Observe-only; never writes. forced_* suppresses the matching kind: while
    // our toggle drives the same controller, its On/_isEnabled is our own doing
    // and the forced rising-edge dumps already describe it.
    inline void observe_real_rs_vision(Il2CppObject* nv_controller, Il2CppObject* thermal_controller,
                                       const bool forced_nv, const bool forced_thermal) {
        struct latch { Il2CppObject* controller = nullptr; bool was_on = false; };
        static latch s_thermal;
        static latch s_nv;

        if (thermal_controller && thermal_controller->klass) {
            if (s_thermal.controller != thermal_controller) {
                s_thermal.controller = thermal_controller;
                s_thermal.was_on = false;
            }
            const bool on = !forced_thermal
                && Il2CppObjectInstance(thermal_controller).get_field<bool>("<On>k__BackingField");
            if (on && !s_thermal.was_on) {
                Il2CppObject* tv = get_object_field(thermal_controller, "_thermalVision");
                const bool is_optic = Il2CppObjectInstance(thermal_controller).get_field<bool>("_isOptic");
                logger::info(std::format(
                    "vision-real[thermal-rs]: REAL device active controller=0x{:X} _isOptic={} tv=0x{:X} klass={}",
                    reinterpret_cast<uintptr_t>(thermal_controller), is_optic ? 1 : 0,
                    reinterpret_cast<uintptr_t>(tv),
                    (tv && tv->klass && tv->klass->name) ? tv->klass->name : "(null)"));
                dump_rs_texture_mask_state("thermal-rs", thermal_controller);
                if (ta_debug_vision() && tv) {
                    dump_thermal_material_uniforms(tv);
                    dump_thermal_render_layer(tv);
                    Il2CppObject* renderer = rs_thermal_renderer(tv);
                    Il2CppObject* state = renderer ? rs_tree_ref(renderer, "_activeState") : nullptr;
                    if (state) {
                        Il2CppObjectInstance si(state);
                        Il2CppObject* coefs = get_object_field(state, "<ValuesCoefs>k__BackingField");
                        Il2CppObject* overrides = get_object_field(state, "<Overrides>k__BackingField");
                        logger::info(std::format(
                            "vision-real[thermal-rs]: activeState palette={} depthFade={:.3f} "
                            "coefs(main={:.3f} minTemp={:.3f} rampShift={:.3f}) overrides=0x{:X}",
                            si.get_field<int>("<CurrentRampPalette>k__BackingField"),
                            si.get_field<float>("<DepthFade>k__BackingField"),
                            coefs ? Il2CppObjectInstance(coefs).get_field<float>("<MainTexColorCoef>k__BackingField") : 0.f,
                            coefs ? Il2CppObjectInstance(coefs).get_field<float>("<MinimumTemperatureValue>k__BackingField") : 0.f,
                            coefs ? Il2CppObjectInstance(coefs).get_field<float>("<RampShift>k__BackingField") : 0.f,
                            reinterpret_cast<uintptr_t>(overrides)));
                    }
                }
            }
            s_thermal.was_on = on;
        }

        if (nv_controller && nv_controller->klass) {
            if (s_nv.controller != nv_controller) {
                s_nv.controller = nv_controller;
                s_nv.was_on = false;
            }
            Il2CppObject* nv = get_object_field(nv_controller, "_nightVisionEffect");
            const bool on = !forced_nv && nv
                && Il2CppObjectInstance(nv).get_field<bool>("_isEnabled");
            if (on && !s_nv.was_on) {
                const unity::color tint = read_color_field_observe(nv, "<CurrentColor>k__BackingField");
                logger::info(std::format(
                    "vision-real[nvg-rs]: REAL device active controller=0x{:X} effect=0x{:X} "
                    "intensity={:.3f} noiseIntensity={:.3f} noiseScale={:.3f} useNoise={} "
                    "color=({:.3f},{:.3f},{:.3f},{:.3f})",
                    reinterpret_cast<uintptr_t>(nv_controller), reinterpret_cast<uintptr_t>(nv),
                    Il2CppObjectInstance(nv).get_field<float>("<Intensity>k__BackingField"),
                    Il2CppObjectInstance(nv).get_field<float>("<NoiseIntensity>k__BackingField"),
                    Il2CppObjectInstance(nv).get_field<float>("<NoiseScale>k__BackingField"),
                    Il2CppObjectInstance(nv).get_field<bool>("<UseNoise>k__BackingField") ? 1 : 0,
                    tint.r, tint.g, tint.b, tint.a));
                dump_rs_texture_mask_state("nvg-rs", nv_controller);
                if (ta_debug_vision()) {
                    const unity::color src = read_color_field_observe(nv_controller, "_color");
                    logger::info(std::format(
                        "vision-real[nvg-rs]: controller _color=({:.3f},{:.3f},{:.3f},{:.3f})",
                        src.r, src.g, src.b, src.a));
                }
            }
            s_nv.was_on = on;
        }
    }

    // ---- TA_DEBUG_VISION=1: NightVision.Render entry probe -------------------
    //
    // The render-layer dumps prove the effect sits in the active camera's image-effects
    // list with a live setup command buffer (m_Ptr != 0), but "still black" leaves one
    // question unanswered: does the ImageEffects pass actually run NightVision.Render
    // (slot 6) -- the CommandBuffer.Blit(context.Source -> Destination, _material) that
    // draws the NVG image? A MidHook at the method entry logs "Render called" once,
    // proving the pass executes. (If it never logs, the setup command buffer's
    // SetGlobalFloat(NightVisionOnId, 1) never reaches the camera, so `_NightVisionOn`
    // stays 0 and the shader outputs black.) Observe-only: the destination returns
    // without touching ctx, so the original body runs unchanged.
    //
    // MidHook (not InlineHook) because the probe only needs to observe entry and never
    // call through: Render returns a RenderResult struct (sret) + ImageEffectContext,
    // whose full ABI is irrelevant to "did the pass run". The methodPointer is fixed for
    // the process lifetime (il2utils.h:536), so it is resolved once off nv->klass and the
    // hook object stays alive at namespace scope (its destructor resets the hook).
    inline SafetyHookMid g_nv_render_hook{};
    inline bool g_nv_render_hook_installed = false;

    inline void hk_night_vision_render(safetyhook::Context& ctx) {
        (void)ctx;
        static bool logged = false;
        if (logged) return;
        logged = true;
        logger::info("vision-debug[nvg-rs]: Render called (slot 6 Blit pass executes)");
    }

    // Install once, idempotently, on the settled edge. StartDisabled so the trampoline is
    // captured before any caller can reach the handler, matching class_init_observe.h.
    inline void install_night_vision_render_probe(Il2CppObject* nv) {
        if (g_nv_render_hook_installed) return;
        if (!eft_api::is_il2cpp_object_likely_valid(nv) || !nv->klass) return;
        const MethodInfo* render = il2utils::resolve_method(nv->klass, "Render", 1);
        if (!render || !render->methodPointer) {
            logger::warn("vision-debug[nvg-rs]: Render(1) not resolved -- Render-entry probe not installed");
            return;
        }
        auto created = safetyhook::MidHook::create(
            render->methodPointer, &hk_night_vision_render,
            safetyhook::MidHook::StartDisabled);
        if (!created) {
            logger::warn("vision-debug[nvg-rs]: Render-entry MidHook create FAILED");
            return;
        }
        g_nv_render_hook = std::move(*created);
        if (!g_nv_render_hook.enable()) {
            logger::warn("vision-debug[nvg-rs]: Render-entry MidHook enable FAILED");
            return;
        }
        g_nv_render_hook_installed = true;
        logger::info(std::format(
            "vision-debug[nvg-rs]: Render-entry MidHook installed at 0x{:X} (slot 6)",
            reinterpret_cast<uintptr_t>(render->methodPointer)));
    }

    // ---- TA_DEBUG_VISION=1: CommandBuffer.SetGlobalFloat probe ---------------
    //
    // The render-layer dumps prove the effect is registered with a live command
    // buffer and the Blit pass runs, but the screen stays black with
    // global_predicted=1. The one link not yet observed is the actual
    // SetGlobalFloat(NightVisionOnId / ThermalVisionOnId, 1) the Rebuild*CommandBuffer
    // methods record. Hook UnityEngine.Rendering.CommandBuffer.SetGlobalFloat(int, float)
    // (RVA 0x553F190, dump.cs 24135 / 1194630) and log the nameID/value pairs the game
    // actually writes, so "SetGlobalFloat(415, 1)" is either proven or disproven at
    // render time.
    //
    // Observe-only: the forward is unconditional, so the hook cannot change game
    // behaviour. The method is a FreeFunction binding (HasExplicitThis) whose managed
    // thunk (ISIL 135148982) takes (this=RCX, nameID=EDX, value=XMM2) and forwards
    // (this->m_Ptr, nameID, value) -- it reads no trailing MethodInfo*, so the 3-arg
    // hook signature is exact. NightVisionOnId is the constant 415; ThermalVisionOnId
    // is the game's cached Shader.PropertyToID, read once via rs_static_value<int> at
    // install time. The hot path is two int compares; only a latch / 2 s-rate-limited
    // match ever builds a string.
    using set_global_float_sig = void (*)(Il2CppObject*, int, float);
    inline set_global_float_sig o_command_buffer_set_global_float = nullptr;
    inline bool g_set_global_float_hook_installed = false;
    inline int g_thermal_vision_on_id = -1;

    inline void hk_command_buffer_set_global_float(Il2CppObject* self, int nameID, float value) {
        if (nameID == 415 || nameID == g_thermal_vision_on_id) {
            // Per-id latch + 2 s rate limit: log a value change immediately, then a
            // heartbeat at most every ~2 s while it holds. Two static records (one per
            // id) so an NVG and a thermal write do not cross-cancel each other's
            // heartbeat. Allocation-free on the hot path; only a match reaches
            // std::format.
            struct sighting { int id; float value; ULONGLONG ms; };
            static sighting s_nvg{-1, 0.f, 0};
            static sighting s_thermal{-1, 0.f, 0};
            sighting& s = (nameID == 415) ? s_nvg : s_thermal;
            const ULONGLONG now = GetTickCount64();
            if (s.id != nameID || s.value != value || now - s.ms >= 2000) {
                s.id = nameID;
                s.value = value;
                s.ms = now;
                logger::info(std::format("setglobalfloat id={} value={}", nameID, value));
            }
        }
        if (o_command_buffer_set_global_float)
            o_command_buffer_set_global_float(self, nameID, value);
    }

    inline void install_set_global_float_probe() {
        if (g_set_global_float_hook_installed) return;

        // ThermalVisionOnId is a static readonly int (Shader.PropertyToID cache);
        // read it once, observe-only (rs_static_value never forces Class::Init). It
        // stays -1 until ThermalVisionRenderer's static fields are built.
        if (g_thermal_vision_on_id == -1) {
            int tid = -1;
            if (rs_static_value<int>("RenderStack.dll", "RenderStackStructure.ThermalVisionStructure",
                    "ThermalVisionRenderer", "ThermalVisionOnId", tid)
                && tid != -1)
                g_thermal_vision_on_id = tid;
        }

        Il2CppImage* ue = il2utils::resolve_image("UnityEngine.CoreModule.dll");
        if (!ue) ue = il2utils::resolve_image("UnityEngine.dll");
        if (!ue) return;
        const Il2CppClass* cb_cls = il2utils::resolve_class(ue, "UnityEngine.Rendering", "CommandBuffer");
        if (!cb_cls) return;
        // Observe-only: CommandBuffer's method table is built by the game's own
        // Class::Init. Wait instead of forcing it; the class is long-initialized by
        // the time a vision toggle fires in-raid, so this passes first try.
        if (!il2cpp::il2cpp_class_initialized_observe(cb_cls)) return;

        // SetGlobalFloat is overloaded (string, float) and (int, float); select the
        // int-nameID overload by its first parameter type (I4).
        il2utils::hook_method_by_param(cb_cls, "SetGlobalFloat", 2, 0, IL2CPP_TYPE_I4,
            hk_command_buffer_set_global_float, &o_command_buffer_set_global_float);
        if (o_command_buffer_set_global_float) {
            g_set_global_float_hook_installed = true;
            logger::info(std::format(
                "vision-debug: CommandBuffer.SetGlobalFloat(int,float) hooked (RVA 0x553F190); "
                "NightVisionOnId=415 ThermalVisionOnId={}",
                g_thermal_vision_on_id));
        }
    }

    inline void dump_render_stack_tree() {
        int budget = 64;
        const auto emit = [&budget](const char* kind, const char* name, uintptr_t id,
                                    const std::string& material, const std::string& shader,
                                    const std::string& child) {
            if (budget <= 0) return;
            --budget;
            logger::info(std::format(
                "vision-debug[rs-tree]: {} name={} id=0x{:X} material={} shader={} child={}",
                kind, name ? name : "?", id, material, shader, child));
        };

        Il2CppObject* rs = render_stack_instance_ptr();
        if (!rs) {
            emit("root", nullptr, 0, "<null>", "<null>", "RenderStackInstance._instance not ready");
            return;
        }
        const char* rs_name = (rs->klass && rs->klass->name) ? rs->klass->name : "RenderStack";

        Il2CppObject* features = rs_tree_ref(rs, "_features");           // FeatureSet
        std::vector<Il2CppObject*> cam_list;
        rs_tree_list_elems(rs_tree_ref(rs, "_renderers"), cam_list, 16); // List<CameraRenderer>

        emit("root", rs_name, reinterpret_cast<uintptr_t>(rs), "<null>", "<null>",
             std::format("features={} renderers={}", features ? "1" : "0", cam_list.size()));

        if (features) {
            std::vector<Il2CppObject*> feat_list;
            rs_tree_list_elems(rs_tree_ref(features, "_features"), feat_list, 16);
            emit("feature-set",
                 (features->klass && features->klass->name) ? features->klass->name : "FeatureSet",
                 reinterpret_cast<uintptr_t>(features), "<null>", "<null>",
                 std::format("features={}", feat_list.size()));
            for (Il2CppObject* feat : feat_list) {
                if (budget <= 0) break;
                const char* fname = (feat->klass && feat->klass->name) ? feat->klass->name : "?";
                // IFeature (ThermalVision) carries no material; its profile holds the shader.
                Il2CppObject* profile = rs_tree_ref(feat, "<Profile>k__BackingField");
                Il2CppObject* sh = profile ? rs_tree_ref(profile, "_shader") : nullptr;
                emit("feature", fname, reinterpret_cast<uintptr_t>(feat), "<null>",
                     rs_tree_label(sh), "-");
            }
        }

        for (Il2CppObject* cam : cam_list) {
            if (budget <= 0) break;
            const char* cname = (cam->klass && cam->klass->name) ? cam->klass->name : "?";
            Il2CppObject* image_effects = rs_tree_ref(cam, "_imageEffects"); // ImageEffects
            std::vector<Il2CppObject*> fx_list;
            rs_tree_list_elems(rs_tree_ref(cam, "_renderers"), fx_list, 16); // List<IFeatureRenderer>
            std::vector<Il2CppObject*> ie_list;
            if (image_effects)
                rs_tree_list_elems(rs_tree_ref(image_effects, "_imageEffects"), ie_list, 16); // List<IImageEffect>

            emit("camera-renderer", cname, reinterpret_cast<uintptr_t>(cam), "<null>", "<null>",
                 std::format("image-effects={} feature-renderers={}", ie_list.size(), fx_list.size()));

            if (image_effects)
                emit("image-effects",
                     (image_effects->klass && image_effects->klass->name) ? image_effects->klass->name : "ImageEffects",
                     reinterpret_cast<uintptr_t>(image_effects), "<null>", "<null>",
                     std::format("effects={}", ie_list.size()));

            for (Il2CppObject* ie : ie_list) {
                if (budget <= 0) break;
                const char* iname = (ie->klass && ie->klass->name) ? ie->klass->name : "?";
                Il2CppObject* material = rs_tree_ref(ie, "_material");
                emit("image-effect", iname, reinterpret_cast<uintptr_t>(ie),
                     rs_tree_field_label(ie, "_material"), rs_tree_material_shader(material), "-");
            }

            for (Il2CppObject* fx : fx_list) {
                if (budget <= 0) break;
                const char* rname = (fx->klass && fx->klass->name) ? fx->klass->name : "?";
                Il2CppObject* material = rs_tree_ref(fx, "_material");
                emit("feature-renderer", rname, reinterpret_cast<uintptr_t>(fx),
                     rs_tree_field_label(fx, "_material"), rs_tree_material_shader(material), "-");
            }
        }
    }
} // namespace

void PlayerModule::apply_thermal(Il2CppObject* thermal, const bool on) {
    if (!thermal || !thermal->klass) return;
    set_bool_field(thermal, "_on", on);
    if (!on) return;
    write_thermal_settings(thermal);
    if (ta_debug_vision()) {
        const char* k = thermal->klass->name ? thermal->klass->name : "?";
        logger::info(std::format("vision-debug[thermal-mono]: effect=0x{:X} klass={} _on=1",
            reinterpret_cast<uintptr_t>(thermal), k));
        vision_debug_field("thermal-mono", thermal, "IsFpsStuck");
        vision_debug_field("thermal-mono", thermal, "ThermalVisionUtilities");
        vision_debug_global("_thermalVisionOn");
    }
}

// NightVision.On is a PROPERTY whose only backing store is the private `_on` at
// 0xC4 (dump.cs:162645); both of the game's accessors are one-instruction field
// accesses (set_On = `mov [rcx+0C4h], dl`, RVA 0x1265020), so writing `_on`
// directly is exactly what the game does. OnPreCull/OnPostRender key off that
// byte alone (flip Shader.SetGlobalFloat(_nightVisionOn) + re-record the command
// buffer), and EffectsController.ResetEffectsInstant reads `_on` the same way --
// `_on` is the durable state, which is why it does not decay while the toggle is
// on.
//
// `_on` alone flips the shader global but leaves the material at defaults (black),
// so the tint fields are written directly and pushed via ApplySettings() -- the
// inner step ApplyTemplate used to run, without the SetMask it also performed.
// Not calling StartSwitch/SetMask (and not touching SwitchComponentsOn/Off)
// keeps the circular vignette Switch() would set up out of the picture, and the
// TextureMask overlay is explicitly cleared to full-screen. OpticComponentUpdater.
// CopyComponentFromOptic disables this component while a scope camera owns the
// frame, so the toggle silently does nothing mid-ADS instead of fighting the game.
void PlayerModule::apply_night_vision(Il2CppObject* nv, const bool on) {
    if (!nv || !nv->klass) return;
    set_bool_field(nv, "_on", on);
    if (!on) return;
    write_night_vision_settings(nv);
    if (ta_debug_vision()) {
        const char* k = nv->klass->name ? nv->klass->name : "?";
        logger::info(std::format("vision-debug[nvg-mono]: effect=0x{:X} klass={} _on=1",
            reinterpret_cast<uintptr_t>(nv), k));
        vision_debug_field("nvg-mono", nv, "Intensity");
        vision_debug_field("nvg-mono", nv, "Color");
        vision_debug_global("_nightVisionOn");
    }
}

void PlayerModule::apply_visor(Il2CppObject* visor, const bool remove) {
    if (!visor || !visor->klass) return;
    // VisorEffect.Intensity public field
    set_float_field(visor, "Intensity", remove ? 0.f : 1.f);
}

void PlayerModule::apply_visor_rs(Il2CppObject* visor_controller, const bool remove) {
    if (!visor_controller || !visor_controller->klass) return;

    // The RS visor effect is fetched by the controller's own Initialize()
    // (RenderStackInstance.GetImageEffect<VisorEffectStructure.VisorEffect>,
    // 49322 ISIL VisorEffectController.Initialize) into _visorEffect. Until
    // the RenderStack is built that fetch returns null, and SetIntensity
    // dereferences _visorEffect unconditionally (49322 ISIL SetIntensity:
    // `Move v0.<Intensity>k__BackingField, value` with no null check), so
    // never call it blind. Mirror apply_vision_rs: once
    // RenderStackInstance._instance is live, re-running Initialize() safely
    // re-fetches; a falling edge that never forced anything writes nothing.
    Il2CppObject* effect = get_object_field(visor_controller, "_visorEffect");
    if (!effect) {
        if (!remove) return;
        if (!render_stack_instance_ready()) return;
        Il2CppObjectInstance(visor_controller).call_or_void<void (*)(Il2CppObject*)>("Initialize", 0);
        effect = get_object_field(visor_controller, "_visorEffect");
        if (!effect) return;
    }

    // SetIntensity writes the RS effect's <Intensity>k__BackingField and
    // re-derives <IsEnabled> from (value > 0 && _visible) -- the exact write
    // the Mono path approximates with the Intensity field, on the object
    // that actually renders on RS builds.
    Il2CppObjectInstance(visor_controller).call_or_void<void (*)(Il2CppObject*, float)>(
        "SetIntensity", 1, remove ? 0.f : 1.f);
}

void PlayerModule::apply_vision_edge(Il2CppObject* target, const bool enabled,
    const bool neutral_value, vision_edge_latch& latch,
    void (*apply)(Il2CppObject*, const bool)) {
    if (enabled)
    {
        apply(target, true);
        latch.forced = true;
        latch.forced_target = target;
        return;
    }
    if (!latch.forced) return;
    // Only clear the very component we forced: after a camera/raid change
    // forced_target is a stale pointer, and clearing the fresh component
    // would stomp state the game's own path owns. The neutral write never
    // applies settings (on == false short-circuits inside each apply).
    if (latch.forced_target == target) apply(target, neutral_value);
    latch.forced = false;
    latch.forced_target = nullptr;
}

PlayerModule::vision_backend PlayerModule::probe_vision_backend(
    Il2CppObject*& rs_night_vision, Il2CppObject*& rs_thermal, Il2CppObject*& rs_visor) {
    rs_night_vision = nullptr;
    rs_thermal = nullptr;
    rs_visor = nullptr;
    Il2CppImage* img = il2utils::resolve_image("Assembly-CSharp.dll");
    if (!img) return vision_backend::unknown;
    const Il2CppClass* cm = il2utils::resolve_class(img, "EFT.CameraControl", "CameraManager");
    if (!cm) return vision_backend::unknown;
    // Observe the static _instance slot WITHOUT il2cpp_field_static_get_value /
    // Class::SetupFields: forcing that init races the game's own lazy
    // CameraManager.get_Instance() and faults the interface dispatch slow path
    // (il2cpp_interface_dispatch reading klass->interface_offsets_count off a
    // null klass -- the 0x12E crash). Read the slot directly, gated on the class
    // being initialized, and require the singleton to be LIVE so a freed
    // instance re-acquires next frame (the guard optics::lens::
    // optic_camera_from_manager already applies).
    {
        static int s_last = -1;
        const int now = il2cpp::il2cpp_class_initialized_observe(cm) ? 1 : 0;
        if (now != s_last) {
            s_last = now;
            logger::debug("vision-probe: CameraManager initialized={}", now != 0);
        }
    }
    if (!il2cpp::il2cpp_class_initialized_observe(cm)) return vision_backend::unknown;
    const void* cm_static_fields = il2cpp::il2cpp_class_static_fields(cm);
    if (!cm_static_fields) return vision_backend::unknown;
    Il2CppObject* inst = nullptr;
    std::memcpy(&inst, cm_static_fields, sizeof(void*));
    if (!eft_api::is_live_object(inst))
    {
        static bool logged = false;
        if (!logged)
        {
            logged = true;
            logger::info("liveness: PlayerModule probe_vision_backend reacquiring "
                         "CameraManager (instance not live)");
        }
        return vision_backend::unknown;
    }

    const Il2CppClass* rs_klass = il2utils::resolve_class(img, "EFT.CameraControl", "CameraManagerRs");
    const Il2CppClass* mono_klass = il2utils::resolve_class(img, "EFT.CameraControl", "CameraManagerMono");
    if (rs_klass && inst->klass == rs_klass)
    {
        Il2CppObjectInstance cam_mgr(inst);
        Il2CppObject* ec = cam_mgr.get_field<Il2CppObject*>("_effectController");
        if (ec && ec->klass)
        {
            Il2CppObjectInstance effect(ec);
            rs_night_vision = effect.get_field<Il2CppObject*>("_nightVisionController");
            rs_thermal = effect.get_field<Il2CppObject*>("_thermalVisionController");
            rs_visor = effect.get_field<Il2CppObject*>("_visorEffectController");
        }
        return vision_backend::rs;
    }
    if (mono_klass && inst->klass == mono_klass) return vision_backend::mono;
    return vision_backend::unknown;
}

// RS NightVisionController / ThermalVisionController have no `_on` field: the On
// state is driven through a StateSwitcher and the interface `On` is get-only.
// StartSwitch(bool) is the interface toggle (INightVision.StartSwitch /
// IThermalVision.StartSwitch) -- the RS analog of the Mono path's bare `_on`
// write -- and it drives the switcher + RenderStack feature itself (Activate /
// Deactivate + the shader global), so we do not guess which byte the renderer
// keys on. StartSwitch only toggles: the settings are then written onto the
// wrapped RenderStack effect the controller owns.
//
//   * NightVisionController._nightVisionEffect is the IImageEffect
//     (RenderStackStructure.ImageEffects.NightVisionStructure.NightVision); its
//     tint fields are compiler-generated BACKING fields, so
//     write_night_vision_settings_rs writes those and calls ApplySettings().
//   * ThermalVisionController._thermalVision is the RS IThermalVision feature;
//     its ramp/coef state is applied through ApplyState(cameraType,
//     ThermalVisionState). write_thermal_settings_rs constructs that state the
//     way ThermalVisionStateMapper.Map does (allocate + write backing fields) and
//     calls ApplyState -- no field write on the feature, no template needed.
void PlayerModule::apply_vision_rs(Il2CppObject* controller, const bool on) {
    if (!controller || !controller->klass) return;

    // The wrapped effect differs by controller: NightVisionController owns
    // _nightVisionEffect (an IImageEffect.NightVision), ThermalVisionController
    // owns _thermalVision (an RS IThermalVision feature). The two fields are
    // disjoint, so identify the controller by WHICH field exists on its klass,
    // not by which field's value is currently non-null. The old
    // `if (nv) ... else if (tv)` silently dropped the thermal toggle whenever
    // `_thermalVision` was still null (feature not fetched yet): no settings
    // write and no `thermal-rs` debug line, so the black screen left no trace.
    Il2CppObject* nv = get_object_field(controller, "_nightVisionEffect");
    Il2CppObject* tv = get_object_field(controller, "_thermalVision");
    const bool thermal_controller =
        il2utils::resolve_field(controller->klass, "_thermalVision") != nullptr;

    // Bounded TA_DEBUG_VISION=1 dump: one line group per (controller, rising
    // edge), so the live gap is visible without per-frame log spam. The fetch
    // path below adds its own once-per-(controller, rs_ready) log, which is the
    // moment Initialize() is (or is not) re-run.
    static bool s_dbg_thermal_on = false;
    static bool s_dbg_nvg_on = false;
    bool* const dbg_slot = thermal_controller ? &s_dbg_thermal_on : &s_dbg_nvg_on;
    const bool dbg_rising = ta_debug_vision() && on && !*dbg_slot;
    *dbg_slot = on;

    // The feature is an INSTANCE field populated by the game's own chain
    //   CameraManagerRs.SetCamera ("FPS Camera RS")
    //     -> SetEffectController -> new EmptyEffectController(player)
    //     -> RegisterCameras (reads RenderStackInstance._instance)
    //     -> EmptyEffectController.Initialize
    //         -> NightVisionController.Initialize  (GetImageEffect<NightVision>  -> _nightVisionEffect)
    //         -> ThermalVisionController.Initialize (GetFeature<IThermalVision>   -> _thermalVision)
    // That chain is NOT device-gated: it runs on the FPS camera at raid start for every
    // player; the optic/scope device path is OpticCameraManagerRs, a separate controller.
    // The feature is therefore device-free reachable once the RenderStack is built
    // (RenderStackInstance._instance != null) and SetCamera has run.
    //
    // Until then StartSwitch -> Switch dereferences the still-null feature and throws
    // NullReferenceException. Neither controller has a .cctor, so Class::Init cannot
    // create the feature. The reachable signal is RenderStackInstance._instance: once
    // non-null, GetFeature/GetImageEffect null-check it and return null (never NRE), so
    // re-running the controller's own Initialize() safely re-fetches the feature. We
    // never force Class::Init and never call Initialize() while _instance is null.
    if ((thermal_controller && !tv) || (!thermal_controller && !nv))
    {
        if (!on) return; // falling edge never forced it on: nothing to switch off

        const bool rs_ready = render_stack_instance_ready();
        static Il2CppObject* s_null_logged = nullptr;
        static bool s_null_rs_ready = false;
        if (s_null_logged != controller || s_null_rs_ready != rs_ready)
        {
            s_null_logged = controller;
            s_null_rs_ready = rs_ready;
            logger::info(std::format("vision-rs: {} feature null, RenderStack ready={}; {}",
                thermal_controller ? "thermal" : "night-vision", rs_ready ? 1 : 0,
                rs_ready ? "re-running controller.Initialize()"
                         : "waiting for RenderStack build"));
            if (ta_debug_vision())
                logger::info(std::format("vision-debug[{}]: backend=Rs render_stack_ready={} feature_before_Initialize=0x{:X}",
                    thermal_controller ? "thermal-rs" : "nvg-rs", rs_ready ? 1 : 0,
                    reinterpret_cast<uintptr_t>(thermal_controller ? tv : nv)));
        }
        if (!rs_ready) return; // GetFeature/GetImageEffect need a non-null _instance

        // Safe trigger (RenderStack ready): controller.Initialize() re-fetches the
        // feature through the null-guarded RenderStackInstance statics. Fall through
        // to StartSwitch if it materialised; otherwise keep retrying next frame.
        Il2CppObjectInstance(controller).call_or_void<void (*)(Il2CppObject*)>("Initialize", 0);
        nv = get_object_field(controller, "_nightVisionEffect");
        tv = get_object_field(controller, "_thermalVision");
        if (ta_debug_vision() && s_null_logged == controller)
            logger::info(std::format("vision-debug[{}]: feature_after_Initialize=0x{:X}",
                thermal_controller ? "thermal-rs" : "nvg-rs",
                reinterpret_cast<uintptr_t>(thermal_controller ? tv : nv)));
        if ((thermal_controller && !tv) || (!thermal_controller && !nv))
        {
            s_null_logged = nullptr; // re-log when the feature or readiness changes
            return;
        }
    }

    Il2CppObjectInstance inst(controller);
    inst.call_or_void<void (*)(Il2CppObject*, bool)>("StartSwitch", 1, on);

    if (on)
    {
        if (thermal_controller)
        {
            if (tv)
            {
                const bool applied = write_thermal_settings_rs(controller, tv);
                // ApplyState may leave the material's `_RampTex` at null; push the
                // WhiteHot palette directly onto the renderer's material.
                write_thermal_material_uniforms(tv);
                if (dbg_rising)
                    logger::info(std::format("vision-debug[thermal-rs]: ApplyState {}",
                        applied
                            ? "called"
                            : "SKIPPED (ThermalVisionState/ValuesCoefs unresolved or not initialized)"));
            }
            else if (dbg_rising)
                logger::info("vision-debug[thermal-rs]: ApplyState NOT called (_thermalVision null)");
        }
        else if (nv)
        {
            write_night_vision_settings_rs(controller, nv);
            // ApplySettings may leave the material's `_Intensity`/`_Color` at
            // their zero defaults; push the tint directly onto the material.
            write_night_vision_material_uniforms(nv);
            if (dbg_rising)
                logger::info("vision-debug[nvg-rs]: ApplySettings + Switch(true) called");
        }
    }

    // TA_DEBUG_VISION=1: the real class of the wrapped effect (RenderStack, not
    // the legacy Mono component), the on-gate byte, and the shader global the
    // renderer keys on.
    if (dbg_rising)
    {
        const char* ck = controller->klass->name ? controller->klass->name : "?";
        logger::info(std::format("vision-debug[rs]: controller=0x{:X} klass={} backend=Rs render_stack_ready={}",
            reinterpret_cast<uintptr_t>(controller), ck,
            render_stack_instance_ready() ? 1 : 0));

        if (thermal_controller)
        {
            const char* ek = (tv && tv->klass && tv->klass->name) ? tv->klass->name : "(null)";
            logger::info(std::format("vision-debug[thermal-rs]: effect=0x{:X} klass={}",
                reinterpret_cast<uintptr_t>(tv), ek));
            if (tv)
            {
                const bool on_state = Il2CppObjectInstance(controller).get_field<bool>("<On>k__BackingField");
                logger::info(std::format("vision-debug[thermal-rs]: On={}", on_state ? 1 : 0));
                const thermal_cfg applied_cfg = thermal_cfg_snapshot();
                logger::info(std::format("vision-debug[thermal-rs]: ApplyState ran (palette={} depthFade={:.3f})",
                    thermal_palette_name(applied_cfg.palette), applied_cfg.depth_fade));
                vision_debug_global("_thermalVisionOn");
            }
            else
            {
                logger::info("vision-debug[thermal-rs]: _thermalVision is NULL "
                             "(RS feature not initialized); StartSwitch ran, no state applied");
            }
        }
        else if (nv)
        {
            const char* ek = nv->klass && nv->klass->name ? nv->klass->name : "?";
            logger::info(std::format("vision-debug[nvg-rs]: effect=0x{:X} klass={}",
                reinterpret_cast<uintptr_t>(nv), ek));
            const bool enabled = Il2CppObjectInstance(nv).get_field<bool>("_isEnabled");
            logger::info(std::format("vision-debug[nvg-rs]: _isEnabled={}", enabled ? 1 : 0));
            vision_debug_field("nvg-rs", nv, "Intensity");
            vision_debug_field("nvg-rs", nv, "Color");
            vision_debug_field("nvg-rs", nv, "NoiseIntensity");
            vision_debug_field("nvg-rs", nv, "NoiseScale");
            vision_debug_field("nvg-rs", nv, "Mask");
            vision_debug_field("nvg-rs", nv, "MaskSize");
            vision_debug_field("nvg-rs", nv, "<Intensity>k__BackingField");
            vision_debug_field("nvg-rs", nv, "<CurrentColor>k__BackingField");
            const float readback = Il2CppObjectInstance(nv).get_field<float>("<Intensity>k__BackingField");
            logger::info(std::format("vision-debug[nvg-rs]: <Intensity>k__BackingField = {:.3f}", readback));
            vision_debug_global("_nightVisionOn");
        }

        // The whole RenderStack tree, once per rising edge (both NVG and thermal):
        // registration, the effect/feature lists, and each effect's material + bound
        // shader, so the live gap is visible one layer below the effect fields.
        dump_render_stack_tree();
        // The SetGlobalFloat probe must land BEFORE the game's own Update() settles
        // StartSwitch -> Switch -> SetDefaultState -> RebuildSetupCommandBuffer (a few
        // frames later), so install on the rising edge rather than the settled edge.
        install_set_global_float_probe();
    }

    // Decisive TA_DEBUG_VISION check: StartSwitch does NOT enable the effect
    // synchronously -- the first call stores _targetState and the game's own
    // Update() later runs Switch(on) -> Activate()/SetDefaultState(). The
    // On/_isEnabled read above is therefore taken before the switch settles.
    // Sample the settled state a few frames later and log it once per rising
    // edge, so the next run can separate (a) enable never fired from
    // (b) state never reached the material.
    if (ta_debug_vision())
    {
        struct settle_probe { Il2CppObject* controller; int frames_left; };
        static settle_probe s_settle{};
        if (dbg_rising)
        {
            s_settle.controller = controller;
            s_settle.frames_left = 45;
        }
        else if (s_settle.controller == controller && s_settle.frames_left > 0)
        {
            if (--s_settle.frames_left == 0)
            {
                const bool settled_on = thermal_controller
                    ? Il2CppObjectInstance(controller).get_field<bool>("<On>k__BackingField")
                    : (nv ? Il2CppObjectInstance(nv).get_field<bool>("_isEnabled") : false);
                logger::info(std::format("vision-debug[{}]: settled-enable={} (45 frames after rising edge)",
                    thermal_controller ? "thermal-rs" : "nvg-rs", settled_on ? 1 : 0));
                // The uniform read-back: does the MATERIAL now hold the values we
                // wrote (ApplySettings / ApplyState reached SetColor / SetFloatImpl),
                // or is it still at shader defaults? Fired once per rising edge.
                if (thermal_controller && tv)
                {
                    dump_thermal_material_uniforms(tv);
                    dump_thermal_render_layer(tv);
                }
                else if (nv)
                {
                    dump_nvg_material_uniforms(nv);
                    dump_nvg_render_layer(nv);
                    // Settled-edge proof the Blit pass runs: hook NightVision.Render
                    // (slot 6) once, then "Render called" fires on the next frame's
                    // ImageEffects pass. Absent that line, the setup command buffer's
                    // SetGlobalFloat never reached the camera.
                    install_night_vision_render_probe(nv);
                }
                s_settle.controller = nullptr;
            }
        }
    }
}

Il2CppObject* PlayerModule::try_get_player_camera_position_transform(Il2CppObject* player) {
    if (!player || !player->klass) return nullptr;
    // get_CameraPosition is a pure `mov rax,[rcx+0x3B8]; ret` field return --
    // read <CameraPosition>k__BackingField directly instead of the managed call.
    Il2CppObject* tr = *reinterpret_cast<Il2CppObject**>(
        reinterpret_cast<uintptr_t>(player) + game_structs::Player::camera_position);
    if (eft_api::is_il2cpp_object_likely_valid(tr)) return tr;
    return nullptr;
}

void PlayerModule::apply_point_of_view(Il2CppObject* player, const int pov,
    const float tp_distance, const float tp_height) {
    if (!player || !player->klass) return;
    Il2CppObjectInstance p(player);
    // set_PointOfView(EPointOfView) — 0 FP, 1 TP, 2 FreeCamera
    if (const auto set_pov = p.get_method<void (*)(Il2CppObject*, int)>("set_PointOfView", 1, false))
        set_pov(player, pov);

    // Third person: pull camera back + up so we are not inside the head mesh.
    if (pov == 1)
    {
        Il2CppObject* cam_tr = try_get_player_camera_position_transform(player);
        if (cam_tr)
        {
            const float dist = (std::max)(0.5f, tp_distance);
            const float height = (std::max)(0.1f, tp_height);
            // Local space: -Z is behind the player, +Y is up. Vector3 is passed
            // by reference in the IL2CPP ABI.
            const unity::vector3 local_pos{0.f, height, -dist};
            if (const auto set_lp = Il2CppObjectInstance(cam_tr).get_method<void (*)(Il2CppObject*, const unity::vector3*)>("set_localPosition", 1, false))
                set_lp(cam_tr, &local_pos);
        }
    }
}

void PlayerModule::apply_far_reach() {
    // EFTHardSettings.Instance — LOOT_RAYCAST_DISTANCE / DOOR_RAYCAST_DISTANCE / DelayToOpenContainer
    static const Il2CppImage* img = il2utils::resolve_image("Assembly-CSharp.dll");
    if (!img) return;
    const Il2CppClass* hs = il2utils::resolve_class(img, "", "EFTHardSettings");
    if (!hs) hs = il2utils::resolve_class(img, "EFT", "EFTHardSettings");
    if (!hs) return;
    const MethodInfo* get_inst = il2utils::resolve_method(hs, "get_Instance", 0);
    if (!get_inst || !get_inst->methodPointer) return;
    Il2CppObject* inst = il2utils::bind_method<Il2CppObject* (*)(const MethodInfo*)>(get_inst)(get_inst);
    if (!inst || !inst->klass) return;
    auto set_f = [&](const char* name, float v) {
        if (FieldInfo* f = il2utils::resolve_field(inst->klass, name))
            il2utils::try_write_field(inst, f, v);  // ABI-ATTR(D): resolve_field()->offset write — hardened via try_write_field
    };
    set_f("LOOT_RAYCAST_DISTANCE", 12.f);
    set_f("DOOR_RAYCAST_DISTANCE", 12.f);
    set_f("DelayToOpenContainer", 0.f);
    set_f("POSE_CHANGING_SPEED", 15.f);
    set_f("PICKUP_DELAY", 0.f);
}

bool PlayerModule::player_is_aiming(Il2CppObject* player) {
    if (!player || !player->klass) return false;
    // HandsController (FirearmController).IsAiming. get_HandsController is a pure
    // `mov rax,[rcx+0xB30]; ret` field return -- read _handsController directly.
    Il2CppObject* hands = *reinterpret_cast<Il2CppObject**>(
        reinterpret_cast<uintptr_t>(player) + game_structs::Player::hands_controller);
    if (!eft_api::is_il2cpp_object_likely_valid(hands) || !hands->klass) return false;
    Il2CppObjectInstance h(hands);
    // get_IsAiming is VIRTUAL (the base returns false), so it stays a managed
    // call; see the getter-sweep note. Not swapped to a field read.
    if (const auto get_aim = h.get_method<bool (*)(Il2CppObject*)>("get_IsAiming", 0, false))
        return get_aim(hands);
    return false;
}


void PlayerModule::try_call_airdrop(Il2CppObjectInstance& game_world, Il2CppObject* local_player) {
    unity::vector3 pos{0, 0, 0};
    if (local_player)
    {
        Il2CppObject* go = unity::component_get_game_object(local_player);
        Il2CppObject* tr = go ? unity::gameobject_get_transform(go) : nullptr;
        if (tr) pos = unity::transform_get_pos(tr);
    }
    // GameWorld.InitAirdrop(string lootTemplateId, bool takeNearbyPoint, Vector3 position)
    // Vector3 position is passed by reference in the IL2CPP ABI.
    Il2CppObjectInstance& gw = game_world;
    if (const auto init = gw.get_method<void (*)(Il2CppObject*, Il2CppString*, bool, const unity::vector3*)>(
            "InitAirdrop", 3, false))
    {
        init(gw.get_instance(), eft_api::cached_string(""), true, &pos);
        logger::info("Airdrop called (flares)");
        return;
    }
    if (const auto init2 = gw.get_method<void (*)(Il2CppObject*, Il2CppString*, bool, const unity::vector3*)>(
            "InitAirdrop", 3, true))
    {
        init2(gw.get_instance(), nullptr, true, &pos);
        logger::info("Airdrop called (flares)");
    }
    else
        logger::warn("InitAirdrop not found");
}


void PlayerModule::sync_god_mode_state() {
    const bool gm1 = god_mode->get_value();
    const bool gm2 = god_mode2->get_value();
    const bool semi = semi_god_mode->get_value();

    if (gm1 && (gm2 || semi))
    {
        god_mode2->set_value(false);
        semi_god_mode->set_value(false);
    }
    else if (gm2 && semi)
    {
        semi_god_mode->set_value(false);
    }

    god_mode2->set_disabled(gm1 || semi);
    semi_god_mode->set_disabled(gm1 || gm2);
    god_mode->set_disabled(gm2 || semi);
}


void PlayerModule::application_update() {
    TA_ZONE_N("player::application_update");
    sync_god_mode_state();
    sync_profile_mod_controls_lock();
    sync_movement_controls_lock();
    sync_vision_controls_lock();

    if (!game_state::is_in_raid)
    {
        fly_main_player.reset();
        // The vision latches name camera components of the raid that just ended.
        // The next raid can reuse their addresses, and the latched identity is
        // only a pointer compare -- a reused address would make the one-shot
        // neutral write land on a fresh component the game's own path owns.
        thermal_latch_ = {};
        night_vision_latch_ = {};
        visor_latch_ = {};
        // The survival edge state names the dead raid's health controller the
        // same way: identity-only (compared, never dereferenced), but drop it
        // at the edge anyway so no stale managed pointer survives the transit.
        // The next raid re-fires the edge through the new-controller arm.
        semi_god::applied_controller = nullptr;
        semi_god::applied_mode = survival_clamp::mode::off;
        semi_god::fall_owner = nullptr;
        semi_god::fall_saved = false;
        semi_god::saved_fall_height = 0.0f;
        return;
    }

    Il2CppObject* fly_player = fly_main_player.live();
    if (fly_hack->get_value() && fly_player)
        noclip_tick(fly_player, fly_speed->get_value(), fly_up_key, fly_down_key);
}

void PlayerModule::gameworld_update(const Il2CppClass* game_world_class, Il2CppObjectInstance game_world_instance,
    Il2CppObjectInstance main_player) {
    TA_ZONE_N("player::gameworld_update");
    sync_god_mode_state();
    sync_profile_mod_controls_lock();
    sync_movement_controls_lock();
    sync_vision_controls_lock();
    fly_main_player.attach(main_player.get_instance());

    // NO PLAYER, NO PROFILE. Added 2026-10-12 after the crash in pid 15628
    // (EscapeFromTarkov.exe.15628.dmp).
    //
    // The Profile is read directly off `main_player.get_instance()` as the
    // `<Profile>k__BackingField` field (get_Profile is a pure
    // `mov rax,[rcx+0xAB0]; ret`). When the game hands gameworld_update a null
    // player, that field read is a null dereference -- the game's own
    // get_Profile does NOT null-check:
    //
    //     GameAssembly+0x419B0E0   mov rax, qword ptr [rcx + 0xab0]   ; rcx == NULL
    //     GameAssembly+0x419B0E7   ret
    //
    // +0xAB0 is `Player.<Profile>k__BackingField` (dump.cs:267334), which is why the
    // faulting address is exactly 0xAB0 and not the 0xFFFFFFFFFFFFFFFF sentinel the other
    // crash family reads. Note the neighbouring getter `get_ProfileId` at +0x419B0C0 reads
    // the SAME offset and DOES test it first -- the game's own asymmetry, not ours.
    //
    // Returning is the right shape and not a papering-over: everything below this point
    // derives from the local player -- its Profile, its stamina, its god-mode state -- and
    // with no player there is nothing for any of it to mean. The three sync_* helpers above
    // have already run, and they only mirror config values onto toggles.
    if (!main_player.get_instance())
        return;

    // get_Profile is a pure field return, so the Profile is read straight off the
    // backing field at game_structs::Player::profile (0xAB0) instead of resolving
    // and calling the managed getter every frame.
    Il2CppObject* profile_obj = *reinterpret_cast<Il2CppObject**>(
        reinterpret_cast<uintptr_t>(main_player.get_instance()) + game_structs::Player::profile);
    Il2CppObjectInstance main_profile(profile_obj);

    if (infinite_stamina->get_value())
    {
        Il2CppObjectInstance physical(main_player.get_field<Il2CppObject*>("Physical"));

        Il2CppObjectInstance stamina(physical.get_field<Il2CppObject*>("Stamina"));
        stamina.set_field("Current", 100.0f);

        Il2CppObjectInstance stamina_hands(physical.get_field<Il2CppObject*>("HandsStamina"));
        stamina_hands.set_field("Current", 100.0f);

        Il2CppObjectInstance oxygen(physical.get_field<Il2CppObject*>("Oxygen"));
        oxygen.set_field("Current", 100.0f);
    }

    // Cache get_ActiveHealthController MethodInfo after first resolution.
    static const MethodInfo* get_health_controller_method = nullptr;
    if (!get_health_controller_method)
        get_health_controller_method = il2utils::resolve_method(
            main_player.get_instance()->klass, "get_ActiveHealthController", 0);

    Il2CppObject* health_controller_obj = nullptr;
    if (get_health_controller_method && get_health_controller_method->methodPointer)
        health_controller_obj = il2utils::bind_method<Il2CppObject* (*)(Il2CppObject*)>(get_health_controller_method)(main_player.get_instance());
    Il2CppObjectInstance health_controller(health_controller_obj);

    // All three survival modes resolve to one enum, and everything downstream --
    // the ChangeHealth/Kill hooks and the edge writes in apply_mode_state --
    // reads that single value. The three are mutually exclusive (enforced by
    // sync_god_mode_state), so the order here is only a tie-break that cannot
    // currently be reached.
    survival_clamp::mode survival_mode = survival_clamp::mode::off;
    if (god_mode->get_value())
        survival_mode = survival_clamp::mode::god;
    else if (god_mode2->get_value())
        survival_mode = survival_clamp::mode::buddha;
    else if (semi_god_mode->get_value())
        survival_mode = survival_clamp::mode::semi;

    // Event/edge-driven survival (the alive-players store pattern): sync()
    // only tracks the local controller + hook install state (early-outs when
    // settled), apply_mode_state() writes persistent fields only on an
    // (mode, controller) transition, and the damage protection itself fires
    // per damage EVENT in the hooks -- god denies negative deltas at
    // ChangeHealth and clears negative effects per denied hit, buddha/semi
    // clamp at 1 HP, Kill is gated for all three. Nothing here re-applies
    // managed calls per tick any more. Buddha deliberately still does not
    // touch the damage coefficient: damage must LAND for its 1 HP clamp to
    // be the thing stopping it (see survival_clamp.h).
    semi_god::sync(health_controller.get_instance(), survival_mode);
    semi_god::apply_mode_state(health_controller.get_instance(), survival_mode);

    if (no_hunger_thirst->get_value())
    {
        // On the player's ActiveHealthController these are arity-2:
        // ChangeEnergy(float value, IHealthEffect effect) /
        // ChangeHydration(float value, IHealthEffect effect) -- the arity-1
        // overloads exist only on OfflineHealthController, which is a different
        // hierarchy from get_ActiveHealthController(). A direct refill has no
        // driving effect, so the effect is null; the effect is only forwarded to
        // the EnergyChangedEvent/HydrationChangedEvent (Action<float, IHealthEffect>)
        // bookkeeping, matching the game's own null-effect direct changes.
        health_controller.call_or_void<void (*)(Il2CppObject*, float, void*)>(
            "ChangeEnergy", 2, 100.0f, nullptr);
        health_controller.call_or_void<void (*)(Il2CppObject*, float, void*)>(
            "ChangeHydration", 2, 100.0f, nullptr);
    }

    // Cache get_Skills MethodInfo after first resolution.
    static const MethodInfo* get_skills_method = nullptr;
    if (!get_skills_method)
        get_skills_method = il2utils::resolve_method(main_player.get_instance()->klass, "get_Skills", 0);

    Il2CppObject* skill_manager_obj = nullptr;
    if (get_skills_method && get_skills_method->methodPointer)
        skill_manager_obj = il2utils::bind_method<Il2CppObject* (*)(Il2CppObject*)>(get_skills_method)(
            main_player.get_instance());
    Il2CppObjectInstance skill_manager(skill_manager_obj);

    // The checkbox is labelled "Lucky Search" in every locale (renamed from
    // "Instant Search" on 2026-10-14), and that label is the accurate one: this is
    // the Lucky Search mechanic, not a search-speed one.
    //
    // What the game does with this value, from ISIL-references/120047965:
    // ActiveSearchContentOperation..ctor rolls Random.Range(0f, 1f), compares it
    // against a threshold derived from this skill, and stores the outcome in its
    // own public bool `Instant` (offset 0x50) --
    //     Instant = (roll - threshold >= 0) && (roll - threshold != 0)
    // ONE roll, not two; there is no second loot-table roll anywhere. When
    // Instant is set, SinglePlayerSearchContentOperation.ExecuteInternal plays
    // GUISounds "looting_luck2" and takes the no-animation path, and SearchContent
    // skips the Random.Range(1,3)-second delay the normal search pays. Maxing
    // the skill value drives the threshold to ~0, so Instant is true nearly always.
    //
    // The identifier stays `instant_search` on purpose: the hotkey id
    // "exploit.instant_search" is persisted to disk (hotkeys.h honours legacy
    // spellings on the way in, the way "exploit.god_mode2" is still honoured for
    // "exploit.buddha_mode"), so renaming it is a migration, not a rename.
    if (instant_search->get_value())
    {
        Il2CppObjectInstance attention_elite_lucky_search(
            skill_manager.get_field<Il2CppObject*>("AttentionEliteLuckySearch"));

        attention_elite_lucky_search.set_field("Value", 100000.0f);
    }

    // The Search skill's Elite sub-perk: SkillManager.SearchDouble, built with
    // BuffType = 1 (EBuffType.Elite) and EBuffId 97, aggregated in
    // CreatePractical() beside SearchBuffSpeed. It is a BooleanBuff, so Value is
    // a real bool at 0x30 -- not the float Lucky Search takes.
    //
    // What it gates, from ISIL-references/120047965, PlayerSearchController::
    // CanStartNewSearchOperation():
    //     if (_profile == null)        return false;
    //     if (_profile.Skills == null) return _searchOperationsList.Count < 1;
    //     if (skillQuery(...))         return _searchOperationsList.Count < 2;
    //     else                        return _searchOperationsList.Count < 1;
    // Normally zero searches may be in flight at once; with this one, one --
    // i.e. a second container can be opened while the first is still searching.
    // The list is the BindableList<SearchContentOperation> at field 0x40 that
    // SearchContents appends to, so the gate is read at search START, not during.
    //
    // NOT PROVEN ONLINE. That skill query is a generic call through
    // IInventoryProfileSkillInfo, so identifying it as SearchDouble is structural
    // (a bool in the Search group gating the only 1 -> 2 gate in the search path)
    // rather than read off a resolved token. And searching goes out through
    // NetworkSearchContentOperation, so the server may enforce its own
    // concurrency regardless of what this writes. Untested in a raid.
    if (double_search->get_value())
    {
        Il2CppObjectInstance search_double(
            skill_manager.get_field<Il2CppObject*>("SearchDouble"));

        search_double.set_field("Value", true);
    }

    // --- Vision / camera / misc (Stupid.Solutions) ---
    {
        Il2CppObject* cam = unity::get_current_camera();

        // nv_bug: touch each component only while its toggle is on, plus one
        // neutral write on the falling edge. With the toggle off the old code
        // wrote `false`/`1.0f` here every frame, reverting the byte the game's
        // own NV/Thermal path had just set -- real goggles flickered or never lit.
        //
        // RenderStack (Unity 6): NV/Thermal left the camera MonoBehaviours for
        // plain controllers on the camera manager's effect controller, so we probe
        // which backend is live and dispatch. Pre-Unity-6 has only the Mono path;
        // an `unknown` backend (manager not built yet) also falls back to Mono.
        Il2CppObject* rs_nv = nullptr;
        Il2CppObject* rs_thermal = nullptr;
        Il2CppObject* rs_visor = nullptr;
        const vision_backend backend = il2cpp_offsets::unity6000_runtime()
            ? probe_vision_backend(rs_nv, rs_thermal, rs_visor)
            : vision_backend::mono;
        if (backend != logged_backend_)
        {
            logger::info(std::format("vision backend: {}",
                backend == vision_backend::rs ? "Rs"
                : backend == vision_backend::mono ? "Mono" : "unknown"));
            logged_backend_ = backend;
        }

        // The full-screen effect is written directly onto the effect component:
        // no equipped device and no template, so the toggle renders regardless of
        // what is (or is not) on the player's head, with no eyecup/vignette mask.
        if (backend == vision_backend::rs)
        {
            // Real configured goggles (our toggles off): capture the game's own
            // device-driven state once per activation for diffing against the
            // forced path above/below. Observe-only, edge-triggered inside.
            observe_real_rs_vision(rs_nv, rs_thermal,
                night_vision->get_value(), thermal_vision->get_value());
            if (rs_thermal)
                apply_vision_edge(rs_thermal, thermal_vision->get_value(), false, thermal_latch_, &apply_vision_rs);
            if (rs_nv)
                apply_vision_edge(rs_nv, night_vision->get_value(), false, night_vision_latch_, &apply_vision_rs);
            // Visor takes the RS controller route too: the Mono VisorEffect
            // component GetComponent finds on the FPS camera is not the
            // RenderStack visor effect that renders (see apply_visor_rs).
            if (rs_visor)
                apply_vision_edge(rs_visor, no_visor->get_value(), false, visor_latch_, &apply_visor_rs);
        }
        else if (cam)
        {
            if (Il2CppObject* thermal = try_get_camera_component(cam, "", "ThermalVision"))
                apply_vision_edge(thermal, thermal_vision->get_value(), false, thermal_latch_, &apply_thermal);
            // ThermalVision is in the image's root namespace; the NVG sibling
            // lives in BSG.CameraEffects, so the namespace must be spelled out
            // here -- get_system_type does not search.
            if (Il2CppObject* nv = try_get_camera_component(cam, "BSG.CameraEffects", "NightVision"))
                apply_vision_edge(nv, night_vision->get_value(), false, night_vision_latch_, &apply_night_vision);
            if (Il2CppObject* visor = try_get_camera_component(cam, "", "VisorEffect"))
                apply_vision_edge(visor, no_visor->get_value(), false, visor_latch_, &apply_visor);
        }

        // Third person only when not aiming — ADS forces FirstPerson so optics work.
        const bool aiming = player_is_aiming(main_player.get_instance());
        const int pov = (third_person->get_value() && !aiming) ? 1 : 0;

        apply_point_of_view(main_player.get_instance(), pov,
            third_person_distance->get_value(),
            third_person_height->get_value());

        if (far_reach->get_value())
            apply_far_reach();

        if (queue_call_airdrop)
        {
            queue_call_airdrop = false;
            if (flares->get_value())
                try_call_airdrop(game_world_instance, main_player.get_instance());
        }
    }

    if (queue_add_exp)
    {
        queue_add_exp = false;
        Il2CppObjectInstance eft_stats(
            main_profile.call_or<Il2CppObject*>("get_EftStats", 0, nullptr));

        Il2CppObjectInstance session_counters(eft_stats.get_field<Il2CppObject*>("SessionCounters"));

        const Il2CppImage* assembly_csharp = il2utils::resolve_image("Assembly-CSharp.dll");
        const Il2CppClass* predefined_counters = il2utils::resolve_class(assembly_csharp, "EFT.Counters",
            "PredefinedCounters");

        // The field name comes from EXP_TYPE_API, which the static_asserts in
        // PlayerModule.h keep the same length as the dropdown exp_type clamps to,
        // so this index is in range.
        const char* reason_name = EXP_TYPE_API[exp_type->get_value()];
        const auto reason_field = il2utils::get_static_field<Il2CppObject*>(
            predefined_counters, reason_name);

        // Consumption policy: ABANDON, do not guess. `reason` is handed to a game
        // method, and the previous code passed an indeterminate pointer there --
        // `T value;` default-initialises, so for T = Il2CppObject* it was whatever
        // was on the stack if the read did not happen. Skipping the call leaves the
        // EXP simply not applied, which is visible and harmless; passing garbage
        // is neither.
        if (!reason_field.present())
        {
            logger::warn("Add EXP: EFT.Counters." + std::string(reason_name)
                + " did not resolve; EXP not applied");
            return;
        }

        // Checked accessor (the 2026-10-14 sweep). The reason_field policy above
        // still stands: a resolve miss on the STATIC field abandons the EXP
        // rather than guessing; this one fails closed to a no-op.
        session_counters.call_or_void<void (*)(Il2CppObject*, int, Il2CppObject*)>(
            "AddInt", 2, exp_amount->get_value(), reason_field.value);

        logger::debug("Added EXP");
    }

    if (queue_add_fence_rep)
    {
        queue_add_fence_rep = false;
        // get_Loyalty is a pure `mov rax,[rcx+0xAF8]; ret` field return -- read
        // <Loyalty>k__BackingField directly instead of the managed call.
        Il2CppObjectInstance loyalty_data(
            *reinterpret_cast<Il2CppObject**>(
                reinterpret_cast<uintptr_t>(main_player.get_instance()) + game_structs::Player::loyalty));

        loyalty_data.call_or_void<void (*)(Il2CppObject*, double, int)>(
            "KillAsSavage", 2, fence_rep_amount->get_value(), fence_rep_source->get_value());

        logger::debug("Added Fence Rep");
    }

    if (queue_add_trader_rep)
    {
        queue_add_trader_rep = false;
        std::string trader_id_key = std::string(TRADER_API[trader_select->get_value()]) + "_ID";

        logger::debug("Resolving Profile class");
        const Il2CppClass* profile_class = il2utils::resolve_class(game_world_class->image, "EFT", "Profile");
        logger::debug("Getting TraderInfo class, got profile (is_null={})",
            (profile_class == nullptr ? "true" : "false"));
        const Il2CppClass* trader_info_class = il2utils::resolve_class_nested(profile_class, "TraderInfo");
        if (!trader_info_class)
        {
            logger::warn("trader_info_class null");
            return;
        }
        logger::debug("Resolve field {}", trader_id_key);
        FieldInfo* id_field = il2utils::resolve_field(trader_info_class, trader_id_key.c_str());
        if (!id_field)
        {
            logger::warn("id_field null for " + trader_id_key);
            return;
        }
        if (!id_field->type)
        {
            logger::warn("id_field->type null for " + trader_id_key);
            return;
        }

        // EFT.Profile.TraderInfo.<TRADER>_ID is a `public const string` -- a LITERAL
        // field, not a static-storage field (the decompiled dump shows "Field offset:
        // 0x0" and the value lives in the metadata blob). Unity's Field::StaticGetValue
        // routes a literal to GetDefaultFieldValue and never runs Class::SetupFields, so
        // this read is already observe-only: it cannot force-init TraderInfo and race
        // the game's lazy class init. A static-storage read (il2cpp_class_static_fields
        // + memcpy) would instead read TraderIdToType out of the first static slot -- the
        // wrong value. Keep the literal read and only fail closed on a null result.
        Il2CppObject* trader_id_obj = nullptr;
        il2cpp::il2cpp_field_static_get_value(id_field, &trader_id_obj);
        if (!trader_id_obj)
        {
            static bool logged = false;
            if (!logged)
            {
                logged = true;
                logger::warn("trader rep: " + trader_id_key + " did not resolve; "
                             "trader rep not applied");
            }
            return;
        }
        Il2CppString* trader_id = reinterpret_cast<Il2CppString*>(trader_id_obj);

        const MethodInfo* try_get_method = il2utils::resolve_method(profile_class, "TryGetTraderInfo", 2);
        if (!try_get_method || !try_get_method->methodPointer)
        {
            logger::warn("TryGetTraderInfo method not found");
            return;
        }
        const auto try_get_trader_info = il2utils::bind_method<bool (*)(Il2CppObject*, Il2CppString*, Il2CppObject**)>(try_get_method);

        logger::debug("Finding trader info...");
        Il2CppObject* trader_info = nullptr;
        if (try_get_trader_info(main_profile.get_instance(), trader_id, &trader_info) && trader_info)
        {
            const FieldInfo* standing_field = il2utils::resolve_field(trader_info->klass, "<Standing>k__BackingField");
            if (standing_field)
            {
                // Read the current standing through the checked instance reader,
                // then write the new total through the shared hardened store so
                // the += cannot corrupt a neighbouring region on a stale offset.
                const double current = Il2CppObjectInstance(trader_info)
                    .get_field<double>("<Standing>k__BackingField");
                il2utils::try_write_field(trader_info, standing_field,
                    current + trader_rep_amount->get_value());  // ABI-ATTR(D): resolve_field()->offset write — hardened via try_write_field
            }
        }

        logger::info("Added Trader Rep");
    }

    if (queue_set_skill)
    {
        queue_set_skill = false;

        Il2CppObjectInstance skill_controller(
            main_player.call_or<Il2CppObject*>("get_Skills", 0, nullptr));

        if (const auto skill_ptr = skill_controller.get_field<Il2CppObject*>(SKILL_API[skill_select->get_value()]))
        {
            Il2CppObjectInstance skill_instance(skill_ptr);

            skill_instance.call_or_void<void (*)(Il2CppObject*, int)>(
                "SetLevel", 1, skill_level->get_value());

            logger::debug("Set Skill: {} Level: {}", SKILL_API[skill_select->get_value()],
                skill_level->get_value());
        }
        else
        {
            logger::warn("Skill not found: " + std::string(SKILL_API[skill_select->get_value()]));
        }
    }

    do_speed = speed_hack->get_value();
    speed_value = speed->get_value();

    should_survive = always_survive->get_value();

    mule_stimulant_enabled = permanent_mule_stimulant->get_value();
    jump_height_multiplier_value = jump_height_multiplier->get_value();

    // EncumberDisabled is what the game flips for AI to ignore weight, and its
    // setter does the propagation: new overweight limits, recomputed
    // Overweight/WalkSpeedLimit/Inertia, WeightRelatedValuesUpdated raised. Apply
    // it here rather than waiting for OnWeightUpdated, which only runs when the
    // game recomputes weight and can be minutes apart. Reading the flag back
    // keeps the apply idempotent per Physical without remembering one.
    //
    // The inertia limits are widened first, and the order is load-bearing: the
    // setter's disabled branch returns before touching them, so values written
    // before it are what its OnWeightUpdated reads. Written after it, the apply
    // would land on the next recompute instead of now.
    Il2CppObject* physical_obj = main_player.get_field<Il2CppObject*>("Physical");
    if (physical_obj && set_encumber_disabled_method && set_encumber_disabled_method->methodPointer)
    {
        const bool encumber_disabled = *reinterpret_cast<bool*>(
            reinterpret_cast<uintptr_t>(physical_obj) + game_structs::PhysicalBase::encumber_disabled);
        if (encumber_disabled != mule_stimulant_enabled)
        {
            if (mule_stimulant_enabled)
            {
                float* inertia_limits = reinterpret_cast<float*>(
                    reinterpret_cast<uintptr_t>(physical_obj) + game_structs::PhysicalBase::base_inertia_limits);
                inertia_limits[0] = constants::movement::mule_inertia_limit_low;
                inertia_limits[1] = constants::movement::mule_inertia_limit_high;
            }
            il2utils::bind_method<void (*)(Il2CppObject*, bool, const MethodInfo*)>(set_encumber_disabled_method)(
                physical_obj, mule_stimulant_enabled, set_encumber_disabled_method);
        }
    }
}

void PlayerModule::init() {
    const Il2CppImage* image = il2utils::resolve_image("Assembly-CSharp.dll");
    init_fly_hack_offsets();

    // The PlayerCameraController.FixedUpdate hook is owned by always_on so the shared
    // ESP/optics camera cache keeps refreshing even when this module is disabled by
    // TA_DISABLE_MODULES. This module only registers its speed step on that hook.
    always_on::register_player_speed_step(player_speed_step);

    // local game stop -- DEFERRED: LocalGame is not initialized at boot, so the
    // synchronous hook_method FAILed with "null method".
    const Il2CppClass* local_game = il2utils::resolve_class(image, "EFT", "LocalGame");
    il2utils::hook_method_deferred(local_game, "Stop", 4, hk_local_game_stop, &o_local_game_stop);

    // Permanent mule stimulant: the game's own EncumberDisabled switch, declared
    // on PhysicalBase and applied to the player's Physical in gameworld_update.
    // Resolved when PhysicalBase initializes (deferred): the boot-time resolve
    // FAILed on a half-built method table.
    const Il2CppClass* physical_base = il2utils::resolve_class(image, "", "PhysicalBase");
    il2utils::resolve_when_initialized(physical_base, [physical_base]() {
        set_encumber_disabled_method =
            il2utils::resolve_method(physical_base, "set_EncumberDisabled", 1);
        if (!set_encumber_disabled_method)
            logger::warn("PhysicalBase::set_EncumberDisabled not resolved");
    });

    const Il2CppClass* jump_player_state = il2utils::resolve_class(image, "EFT", "JumpPlayerState");
    if (jump_player_state) {
        // DEFERRED: installs when JumpPlayerState initializes.
        il2utils::hook_method_deferred(jump_player_state, "Enter", 1,
            hk_jump_state_enter, &o_jump_state_enter);
    } else {
        logger::warn("JumpPlayerState class not resolved");
    }
}
