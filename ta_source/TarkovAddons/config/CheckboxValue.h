#pragma once
#include <sstream>
#include <vector>

#include "ConfigValue.h"
#include "../gui/menu/imgui_addons.h"

#pragma pack(push, 1)
class CheckboxValue : public ConfigValue
{
  public:
    CheckboxValue(const bool initial, const std::string& n, const bool safety_switch = false);

    void draw() override;

    // Favorites uses the same live value but intentionally omits the star,
    // because this card is the quick-toggle destination rather than editor.
    //
    // VIRTUAL because FavoritesModule calls it through a CheckboxValue*
    // (FavoritesModule.cpp:21), so a derived class that overrides it to
    // mirror the value somewhere else -- into an atomic the game's own thread
    // reads, say -- was silently never called before this. The override
    // looked like it worked and did not.
    virtual void draw_favorite();

    [[nodiscard]] static const std::vector<CheckboxValue*>& all_toggles();

    void set(const std::string& string) override;

    std::string get() override;

    std::string get_default() override;

    [[nodiscard]] bool get_value() const;

    // VIRTUAL for the same reason as draw_favorite() above: hotkeys::try_toggle
    // writes it through a CheckboxValue* (module/hotkeys.h:195), so a derived
    // class that overrides it to publish the value to another thread was never
    // called on the hotkey path.
    virtual void set_value(const bool v);

  private:
    bool value_;
    bool def_;
    bool safety_switch_ = false;
    inline static std::vector<CheckboxValue*> all_toggles_{};

    static std::string to_string(bool v);

    static bool from_string(std::string string);
};
#pragma pack(pop)
