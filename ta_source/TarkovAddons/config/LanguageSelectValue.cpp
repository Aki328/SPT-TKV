#include "common.h"
#include "LanguageSelectValue.h"

LanguageSelectValue::LanguageSelectValue(const int initial, const std::string& n) : ConfigValue(n), value_(initial), def_(initial) {
}

void LanguageSelectValue::draw() {
    clamp_value();

    const float sf = menu::get_menu_scale_factor();
    ImGui::PushID(get_imgui_title().c_str());
    const std::string combo_label = i18n::tr(imgui_addons::label_text(get_imgui_title()));
    imgui_addons::setting_label(combo_label, 230.f * sf);
    if (disabled_)
        ImGui::BeginDisabled();

    const char* preview = labels_.empty() ? "" : labels_[static_cast<size_t>(value_)].c_str();
    if (ImGui::BeginCombo("##lang", preview))
    {
        for (int i = 0; i < static_cast<int>(labels_.size()); ++i)
        {
            const bool selected = value_ == i;
            if (ImGui::Selectable(labels_[static_cast<size_t>(i)].c_str(), selected))
                value_ = i;
            if (selected)
                ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }

    if (disabled_)
        ImGui::EndDisabled();
    ImGui::Dummy(ImVec2(0, 3.f * sf));
    ImGui::PopID();
}

void LanguageSelectValue::rebuild_labels() {
    labels_.clear();
    locale_codes_.clear();
    for (const i18n::language_entry& entry : i18n::available_languages())
    {
        locale_codes_.push_back(entry.code);
        labels_.push_back(i18n::tr(entry.display_name));
    }
    clamp_value();
}

void LanguageSelectValue::set(const std::string& string) {
    value_ = from_string(string);
    clamp_value();
}

std::string LanguageSelectValue::get() {
    return std::to_string(value_);
}

std::string LanguageSelectValue::get_default() {
    return std::to_string(def_);
}

[[nodiscard]] int LanguageSelectValue::get_value() const {
    return value_;
}

void LanguageSelectValue::set_value(const int v) {
    value_ = v;
    clamp_value();
}

[[nodiscard]] size_t LanguageSelectValue::option_count() const {
    return labels_.size();
}

void LanguageSelectValue::clamp_value() {
    if (labels_.empty())
    {
        // ConfigModule loads the saved config before i18n has discovered the
        // available languages. Keep the parsed index instead of collapsing it
        // to 0; rebuild_labels() clamps it against the real list afterwards.
        if (value_ < 0)
            value_ = 0;
        return;
    }
    if (value_ < 0)
        value_ = 0;
    else if (static_cast<size_t>(value_) >= labels_.size())
        value_ = static_cast<int>(labels_.size()) - 1;
}

int LanguageSelectValue::from_string(const std::string& string) {
    int parsed = 0;
    const char* first = string.c_str();
    const char* last = first + string.size();
    const auto result = std::from_chars(first, last, parsed);
    if (result.ec != std::errc{} || result.ptr != last)
        return -1; // clamped to the first option by clamp_value()
    return parsed;
}
