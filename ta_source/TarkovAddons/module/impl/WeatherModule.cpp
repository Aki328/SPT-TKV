#include "common.h"
#include "WeatherModule.h"
#include "../game_state.h"
#include "../eft_api.h"
#include "../../util/logger.h"

#include <cstring>

// -----------------------------------------------------------------------------
// Guarded writes
//
// __try is illegal in a function whose frame holds anything with a destructor
// (MSVC C2712), so the raw dereference lives in these POD-only helpers and the
// callers stay clean -- the same rule crash_probe::safe_read follows.
namespace {

bool safe_write_float(void* addr, const float value) {
    __try {
        *reinterpret_cast<float*>(addr) = value;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool safe_write_bool(void* addr, const bool value) {
    __try {
        *reinterpret_cast<bool*>(addr) = value;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool safe_read_float(void* addr, float& out) {
    __try {
        out = *reinterpret_cast<float*>(addr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool safe_read_bool(void* addr, bool& out) {
    __try {
        out = *reinterpret_cast<bool*>(addr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Resolve `name_a` (then `name_b`) on `obj` and __try-write `value` into it.
// Observe-only: il2utils::resolve_field walks the class hierarchy and stops
// (returns null) at the first class whose `initialized` bit is not observed, so
// this never forces Class::Init. The resolved offset is bounds-checked against
// klass->instance_size so a stale offset lands nowhere, and the store itself is
// __try-guarded.
bool weather_write_float(Il2CppObject* obj, const char* name_a, const char* name_b, const float value) {
    if (!il2utils::is_plausible_managed_pointer(obj)) return false;
    const Il2CppClass* klass = obj->klass;
    if (!il2utils::is_plausible_managed_pointer(klass)) return false;
    const FieldInfo* field = il2utils::resolve_field(klass, name_a);
    if (!field) field = il2utils::resolve_field(klass, name_b);
    if (!field) return false;
    if (field->offset < 0 || static_cast<uint32_t>(field->offset) >= klass->instance_size) return false;
    void* slot = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(obj) + field->offset);
    return safe_write_float(slot, value);
}

bool weather_write_bool(Il2CppObject* obj, const char* name_a, const char* name_b, const bool value) {
    if (!il2utils::is_plausible_managed_pointer(obj)) return false;
    const Il2CppClass* klass = obj->klass;
    if (!il2utils::is_plausible_managed_pointer(klass)) return false;
    const FieldInfo* field = il2utils::resolve_field(klass, name_a);
    if (!field) field = il2utils::resolve_field(klass, name_b);
    if (!field) return false;
    if (field->offset < 0 || static_cast<uint32_t>(field->offset) >= klass->instance_size) return false;
    void* slot = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(obj) + field->offset);
    return safe_write_bool(slot, value);
}

// Read-back counterparts of the writers below: resolve the same way, then
// __try-read. False = field unresolvable/unreadable, which callers treat as
// "write anyway" (the old unconditional behaviour) rather than "skip".
bool weather_read_float(Il2CppObject* obj, const char* name_a, const char* name_b, float& out) {
    if (!il2utils::is_plausible_managed_pointer(obj)) return false;
    const Il2CppClass* klass = obj->klass;
    if (!il2utils::is_plausible_managed_pointer(klass)) return false;
    const FieldInfo* field = il2utils::resolve_field(klass, name_a);
    if (!field) field = il2utils::resolve_field(klass, name_b);
    if (!field) return false;
    if (field->offset < 0 || static_cast<uint32_t>(field->offset) >= klass->instance_size) return false;
    void* slot = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(obj) + field->offset);
    return safe_read_float(slot, out);
}

bool weather_read_bool(Il2CppObject* obj, const char* name_a, const char* name_b, bool& out) {
    if (!il2utils::is_plausible_managed_pointer(obj)) return false;
    const Il2CppClass* klass = obj->klass;
    if (!il2utils::is_plausible_managed_pointer(klass)) return false;
    const FieldInfo* field = il2utils::resolve_field(klass, name_a);
    if (!field) field = il2utils::resolve_field(klass, name_b);
    if (!field) return false;
    if (field->offset < 0 || static_cast<uint32_t>(field->offset) >= klass->instance_size) return false;
    void* slot = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(obj) + field->offset);
    return safe_read_bool(slot, out);
}

Il2CppObject* weather_read_object(Il2CppObject* obj, const char* name_a, const char* name_b) {
    if (!il2utils::is_plausible_managed_pointer(obj)) return nullptr;
    const Il2CppClass* klass = obj->klass;
    if (!il2utils::is_plausible_managed_pointer(klass)) return nullptr;
    const FieldInfo* field = il2utils::resolve_field(klass, name_a);
    if (!field) field = il2utils::resolve_field(klass, name_b);
    if (!field) return nullptr;
    if (field->offset < 0 || static_cast<uint32_t>(field->offset) >= klass->instance_size) return nullptr;
    void* slot = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(obj) + field->offset);
    if (!eft_api::is_readable_address_cached(slot, sizeof(void*))) return nullptr;
    Il2CppObject* out = nullptr;
    std::memcpy(&out, slot, sizeof(void*));
    return out;
}

// WeatherController.Instance (static IWeatherController) -> the live controller.
Il2CppObject* weather_controller_instance() {
    Il2CppImage* image = il2utils::resolve_image("Assembly-CSharp.dll");
    if (!image) return nullptr;
    const Il2CppClass* wc = il2utils::resolve_class(image, "EFT.Weather", "WeatherController");
    if (!wc) return nullptr;
    const FieldInfo* inst = il2utils::resolve_field(wc, "Instance");
    if (!inst) return nullptr;
    // Observe-only static read: il2cpp_class_static_fields returns null until the
    // class is initialized, and never forces Class::Init.
    void* sf = il2cpp::il2cpp_class_static_fields(wc);
    if (!sf) return nullptr;
    void* slot = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(sf) + inst->offset);
    if (!eft_api::is_readable_address_cached(slot, sizeof(void*))) return nullptr;
    Il2CppObject* controller = nullptr;
    std::memcpy(&controller, slot, sizeof(void*));
    return controller;
}

// Set the debug override's time-of-day. Both debug controller variants back a
// `Date` TOD_CycleParameters object (_date on WeatherDebug, <Date>k__BackingField
// on EmptyWeatherDebugController); the visible hour is the TOD_CycleParameters
// `_hour` float (Range 0..24).
bool weather_set_hour(Il2CppObject* debug, const float hour) {
    Il2CppObject* date = weather_read_object(debug, "_date", "<Date>k__BackingField");
    if (!date) return false;
    return weather_write_float(date, "_hour", "_hour", hour);
}

bool weather_get_hour(Il2CppObject* debug, float& hour) {
    Il2CppObject* date = weather_read_object(debug, "_date", "<Date>k__BackingField");
    if (!date) return false;
    return weather_read_float(date, "_hour", "_hour", hour);
}

// Enum option index -> live-state float. Index 0 is "keep" and is filtered out
// by the caller before these run.
float cloudiness_to_value(const int idx) {
    switch (idx) {
    case 1: return constants::weather::cloudiness_clear;
    case 2: return constants::weather::cloudiness_partly;
    case 3: return constants::weather::cloudiness_cloudy;
    case 4: return constants::weather::cloudiness_thunder;
    default: return 0.0f;
    }
}

float rain_to_value(const int idx) {
    switch (idx) {
    case 1: return constants::weather::rain_none;
    case 2: return constants::weather::rain_light;
    case 3: return constants::weather::rain_medium;
    case 4: return constants::weather::rain_heavy;
    default: return 0.0f;
    }
}

float fog_to_value(const int idx) {
    switch (idx) {
    case 1: return constants::weather::fog_none;
    case 2: return constants::weather::fog_light;
    case 3: return constants::weather::fog_medium;
    case 4: return constants::weather::fog_heavy;
    default: return 0.0f;
    }
}

float wind_to_value(const int idx) {
    switch (idx) {
    case 1: return constants::weather::wind_calm;
    case 2: return constants::weather::wind_light;
    case 3: return constants::weather::wind_medium;
    case 4: return constants::weather::wind_strong;
    default: return 0.0f;
    }
}

} // namespace

WeatherModule::WeatherModule()
    : Module("Weather", MapStuff, "weather_mod"),
      section_(conf(new MenuSectionValue("weather_sec"))),
      enabled_cb_(conf(new CheckboxValue(false, "weather_enabled_cb"))),
      cloudiness_(conf(new SelectValue(0, std::vector<const char*>{
          "weather_keep", "weather_cloud_clear", "weather_cloud_partly",
          "weather_cloud_cloudy", "weather_cloud_thunder"}, "weather_cloudiness_itm"))),
      rain_(conf(new SelectValue(0, std::vector<const char*>{
          "weather_keep", "weather_rain_none", "weather_rain_light",
          "weather_rain_medium", "weather_rain_heavy"}, "weather_rain_itm"))),
      fog_(conf(new SelectValue(0, std::vector<const char*>{
          "weather_keep", "weather_fog_none", "weather_fog_light",
          "weather_fog_medium", "weather_fog_heavy"}, "weather_fog_itm"))),
      wind_(conf(new SelectValue(0, std::vector<const char*>{
          "weather_keep", "weather_wind_calm", "weather_wind_light",
          "weather_wind_medium", "weather_wind_strong"}, "weather_wind_itm"))),
      hour_(conf(new FloatSliderEditableValue(-1.f, -1.f, 24.f, "weather_hour_itm"))),
      flow_(conf(new SelectValue(0, std::vector<const char*>{
          "weather_keep", "weather_flow_x1", "weather_flow_x2",
          "weather_flow_x4", "weather_flow_x8"}, "weather_flow_itm"))) {
}

void WeatherModule::init() {
    // The cached IWeatherDebug pointer is per-world state, cleared uniformly at
    // every world boundary (raid start, raid end, transit) -- the same reason
    // WorldModule registers its loot state here rather than only on !is_in_raid.
    game_state::register_world_reset(&WeatherModule::reset_weather_debug,
        "WeatherModule::reset_weather_debug");
}

void WeatherModule::reset_weather_debug() {
    weather_debug_.reset();
}

Il2CppObject* WeatherModule::resolve_weather_debug() {
    Il2CppObject* controller = weather_controller_instance();
    return controller
        ? weather_read_object(controller, "_weatherDebug", "_weatherDebug")
        : nullptr;
}

void WeatherModule::gameworld_update(const Il2CppClass*, Il2CppObjectInstance, Il2CppObjectInstance) {
    TA_ZONE_N("WeatherModule::gameworld_update");
    // In-raid only: the weather controller does not exist in the hideout/menu.
    if (!game_state::is_in_raid.load(std::memory_order_relaxed)) return;
    if (!enabled_cb_->get_value()) return;

    // get_or_resolve() returns the weakly-linked IWeatherDebug object, or
    // re-resolves (and re-links) it when the GC collected it -- never a stale
    // recycled pointer. Fail closed: a null resolve retries next tick.
    Il2CppObject* debug = weather_debug_.get_or_resolve();
    if (!debug) return;

    // Read-back before every store: the game itself rewrites these fields
    // on weather events (CopyParams overwrites cloud/fog/rain/wind and the
    // controller clears isEnabled), so a config-edge latch would lose the
    // override until the user touched a control. Comparing live-vs-desired
    // writes only on mismatch -- settled ticks pay reads, not stores -- and
    // any event reset is re-applied next tick. A failed read writes anyway
    // (the old unconditional behaviour), never skips.
    //
    // The game's ControlComponents/ControlRain/ControlScattering/ControlWind
    // read the debug override only while Enabled is set.
    bool live_enabled = false;
    if (!weather_read_bool(debug, "isEnabled", "<Enabled>k__BackingField", live_enabled) || !live_enabled)
        weather_write_bool(debug, "isEnabled", "<Enabled>k__BackingField", true);

    const int cloud = cloudiness_->get_value();
    if (cloud > 0) {
        const float wanted = cloudiness_to_value(cloud);
        float live = 0.f;
        if (!weather_read_float(debug, "_cloudDensity", "<CloudDensity>k__BackingField", live) || live != wanted)
            weather_write_float(debug, "_cloudDensity", "<CloudDensity>k__BackingField", wanted);
    }
    const int rain = rain_->get_value();
    if (rain > 0) {
        const float wanted = rain_to_value(rain);
        float live = 0.f;
        if (!weather_read_float(debug, "_rain", "<Rain>k__BackingField", live) || live != wanted)
            weather_write_float(debug, "_rain", "<Rain>k__BackingField", wanted);
    }
    const int fog = fog_->get_value();
    if (fog > 0) {
        const float wanted = fog_to_value(fog);
        float live = 0.f;
        if (!weather_read_float(debug, "_fog", "<Fog>k__BackingField", live) || live != wanted)
            weather_write_float(debug, "_fog", "<Fog>k__BackingField", wanted);
    }
    const int wind = wind_->get_value();
    if (wind > 0) {
        const float wanted = wind_to_value(wind);
        float live = 0.f;
        if (!weather_read_float(debug, "_windMagnitude", "<WindMagnitude>k__BackingField", live) || live != wanted)
            weather_write_float(debug, "_windMagnitude", "<WindMagnitude>k__BackingField", wanted);
    }
    const float hour = hour_->get_value();
    if (hour >= 0.0f) {
        float live_hour = 0.f;
        if (!weather_get_hour(debug, live_hour) || live_hour != hour)
            weather_set_hour(debug, hour);
    }
    // Time-flow has no live debug field: ETimeFlowType is a raid-settings value
    // (TimeAndWeatherSettings.TimeFlowType), not part of the in-raid debug state.
    // The flow_ control is kept for parity with the card but writes nothing.
}
