#pragma once

#include "../Module.h"
#include "../ModuleCategory.h"
#include "../weak_object_cache.h"
#include "../../config/CheckboxValue.h"
#include "../../config/FloatSliderEditableValue.h"
#include "../../config/MenuSectionValue.h"
#include "../../config/SelectValue.h"
#include "../../il2cpp/unity.h"

// In-raid weather override card ("Weather", Map Stuff).
//
// Writes the LIVE in-raid weather state -- WeatherController.Instance's
// IWeatherDebug object -- after spawn, NOT the RaidSettings/StartRaid JSON
// (TimeAndWeatherSettings), which the server treats as an unsaved-raid
// modification. The game's own in-raid weather debug overlay drives the same
// object (WeatherDebugAnimationBridge -> WeatherDebugProxy -> WeatherDebug), so
// this reuses the shipped override path rather than inventing one.
//
// Observe-only and fail-closed: the live object is resolved once per world and
// cleared on the world_reset registry; every resolve gates on the class already
// being initialized (never Class::Init), and every write is __try-guarded.
class WeatherModule : public Module
{
  public:
    WeatherModule();

    MenuSectionValue* section_;
    CheckboxValue* enabled_cb_;
    SelectValue* cloudiness_;
    SelectValue* rain_;
    SelectValue* fog_;
    SelectValue* wind_;
    FloatSliderEditableValue* hour_;
    SelectValue* flow_;

    void init() override;

    void gameworld_update(const Il2CppClass* game_world_class, Il2CppObjectInstance game_world_instance,
        Il2CppObjectInstance main_player) override;

    [[nodiscard]] bool is_active() const override {
        return enabled_cb_->get_value();
    }

  private:
    static void reset_weather_debug();

    // Resolve the live in-raid IWeatherDebug object (observe-only, null while
    // not yet available). This is the resolver the weak cache re-runs when the
    // GC collects the cached object.
    static Il2CppObject* resolve_weather_debug();

    // The resolved in-raid IWeatherDebug object, cached for the current world.
    // Cleared by reset_weather_debug at every world boundary (raid start, raid
    // end, transit). Held through a weak GC link so a collected (recycled)
    // instance is re-resolved instead of written through.
    inline static eft_api::weak_object_cache<Il2CppObject* (*)()> weather_debug_{resolve_weather_debug};
};
