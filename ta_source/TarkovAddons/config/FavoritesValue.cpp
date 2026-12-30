#include "common.h"
#include "FavoritesValue.h"

FavoritesValue::FavoritesValue(const std::string& n) : ConfigValue(n) {
}

bool FavoritesValue::contains(const std::string& name) const {
    std::lock_guard<std::mutex> lk(mtx());
    return items_.count(name) > 0;
}

void FavoritesValue::toggle(const std::string& name) {
    const std::string s = sanitize(name);
    if (s.empty()) return;
    std::lock_guard<std::mutex> lk(mtx());
    const auto it = items_.find(s);
    if (it != items_.end())
        items_.erase(it);
    else
        items_.insert(s);
}

void FavoritesValue::clear() {
    std::lock_guard<std::mutex> lk(mtx());
    items_.clear();
}

std::set<std::string> FavoritesValue::all() const {
    std::lock_guard<std::mutex> lk(mtx());
    return items_;
}

void FavoritesValue::draw() {
    const std::string title = this->get_imgui_title();
    ImGui::PushID(title.c_str());

    // snapshot under lock, then render the snapshot (keeps the lock hold short)
    std::set<std::string> snapshot;
    {
        std::lock_guard<std::mutex> lk(mtx());
        snapshot = items_;
    }

    const std::string label = title.substr(0, title.find("##"));
    const std::string clear_label = i18n::tr("favorites_clear_btn");
    imgui_addons::setting_label(label + " (" + std::to_string(snapshot.size()) + ")",
        ImGui::CalcTextSize(clear_label.c_str()).x + ImGui::GetStyle().FramePadding.x * 2.f);
    if (ImGui::SmallButton(clear_label.c_str())) clear();

    std::string to_remove;
    for (const auto& n : snapshot)
    {
        ImGui::PushID(n.c_str());
        if (ImGui::SmallButton("x")) to_remove = n;
        ImGui::SameLine();
        ImGui::TextDisabled("%s", n.c_str());
        ImGui::PopID();
    }
    if (!to_remove.empty())
    {
        std::lock_guard<std::mutex> lk(mtx());
        items_.erase(to_remove);
    }

    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + ImGui::GetStyle().FramePadding.y * 2 * menu::get_scale_factor());
    ImGui::Dummy({0, 0});
    ImGui::PopID();
}

void FavoritesValue::set(const std::string& string) {
    std::lock_guard<std::mutex> lk(mtx());
    items_.clear();
    size_t start = 0;
    while (start <= string.size())
    {
        const size_t bar = string.find('|', start);
        std::string tok = (bar == std::string::npos) ? string.substr(start) : string.substr(start, bar - start);
        if (!tok.empty()) items_.insert(tok);
        if (bar == std::string::npos) break;
        start = bar + 1;
    }
}

std::string FavoritesValue::get() {
    std::lock_guard<std::mutex> lk(mtx());
    std::string out;
    for (const auto& n : items_)
    {
        if (!out.empty()) out += '|';
        out += n;
    }
    return out;
}

std::string FavoritesValue::get_default() { return ""; }

std::mutex& FavoritesValue::mtx() {
    static std::mutex m;
    return m;
}

std::string FavoritesValue::sanitize(const std::string& in) {
    std::string o;
    o.reserve(in.size());
    for (const char c : in) o += (c == ';' || c == '|') ? ' ' : c;
    return o;
}
