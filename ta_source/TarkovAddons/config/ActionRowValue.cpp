#include "common.h"
#include "ActionRowValue.h"

ActionRowValue::ActionRowValue(const std::function<void()>& action, const std::string& n,
    [[maybe_unused]] const bool sameline) : ConfigValue(n) {
    this->action_ = action;
}

void ActionRowValue::draw() {
    if (disabled_) ImGui::BeginDisabled();
    // get_imgui_title() returns a std::string BY VALUE, so binding its
    // c_str() to a raw pointer left that pointer dangling the moment the
    // statement ended -- ImGui::Button then read freed memory, which is how
    // the Save/Load buttons lost their captions. Hold the string in a named
    // local so it outlives the call. (The pre-existing
    // ImGui::Button(get_imgui_title().c_str(), ...) was fine: there the
    // temporary lived to the end of that full-expression.)
    const std::string title = this->get_imgui_title();
    // WHAT THE BUTTON SAYS and WHAT IT IS IDENTIFIED BY are two different
    // strings, and they must stay so: a derived button may decorate the label
    // with a live number that changes every refresh, and an ID carrying it
    // would make the button a new widget each time -- hover lost, a click
    // split across two identities.
    const std::string shown = this->displayed_label();
    ImGui::PushID(title.c_str());
    if (imgui_addons::wrapped_button("##action", shown.c_str()))
    {
        if (!disabled_)
            this->action_();
    }
    ImGui::PopID();
    if (disabled_) ImGui::EndDisabled();
    ImGui::Dummy(ImVec2(0, 3.f * menu::get_menu_scale_factor()));
}

std::string ActionRowValue::displayed_label() const {
    // THE ONE PLACE the "##module" ID suffix is removed. Everything a derived
    // button wants to add to the visible text is added on top of THIS result;
    // adding it to get_imgui_title() instead puts it behind the "##" that
    // label_text() truncates at, so the addition silently disappears.
    return imgui_addons::label_text(
        !button_text_.empty() ? button_text_ : this->get_imgui_title());
}

void ActionRowValue::set_disabled(const bool d) {
    disabled_ = d;
}

void ActionRowValue::set_button_text(const std::string& text) {
    button_text_ = text;
}

[[nodiscard]] bool ActionRowValue::is_disabled() const {
    return disabled_;
}

void ActionRowValue::set(const std::string& string) {
}

std::string ActionRowValue::get() {
    return "";
}

std::string ActionRowValue::get_default() {
    return "";
}
