#pragma once
#include <functional>

#include "CheckboxValue.h"
#include "ConfigValue.h"

#pragma pack(push, 1)
class ActionRowValue : public ConfigValue
{
  public:
    ActionRowValue(const std::function<void()>& action, const std::string& n,
        [[maybe_unused]] const bool sameline = false);

    void draw() override;

    void set_disabled(const bool d);

    void set_button_text(const std::string& text);

    [[nodiscard]] bool is_disabled() const;

    void set(const std::string& string) override;

    std::string get() override;

    std::string get_default() override;

  protected:
    // WHAT THE BUTTON SAYS: the label, localized, with the `##module` ID
    // suffix stripped. draw() submits exactly this string, and a derived
    // button that decorates the label (a live count, say) overrides THIS
    // rather than draw(), so the composition happens once -- after
    // localization, before the button is submitted.
    [[nodiscard]] virtual std::string displayed_label() const;

  private:
    std::function<void()> action_;
    bool disabled_ = false;
    std::string button_text_;
};
#pragma pack(pop)
