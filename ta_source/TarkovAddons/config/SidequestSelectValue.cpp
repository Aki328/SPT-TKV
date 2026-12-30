#include "common.h"
#include "SidequestSelectValue.h"
#include "../module/eft_api.h"
#include "../module/quest_targets.h"
#include "../util/text_fold.h"

SidequestSelectValue::SidequestSelectValue(const std::string& n)
    : ConfigValue(n) {
}

void SidequestSelectValue::rebuild_rows() {
    // THE PLAYER'S QUESTS, published by the quest source, which is the walk
    // that reads every quest's id and every quest's status.
    //
    // The list is read as a SNAPSHOT: it is published whole by the game thread
    // and read here on the render thread, so taking the published pointer is
    // what keeps a row and the quest it names from being two different
    // generations -- and from being a vector being reallocated under a reader.
    const auto quests = eft_api::player_item_quests_snapshot();
    const size_t count = quests ? quests->size() : 0;
    if (count == rows_.size()) {
        bool same = !rows_.empty();
        for (size_t i = 0; same && i < count; ++i) {
            if ((*quests)[i].id != rows_[i].id || (*quests)[i].name != rows_[i].name
                || (*quests)[i].item_count != rows_[i].item_count)
                same = false;
        }
        if (same) return;
    }

    rows_.clear();
    rows_.reserve(count);
    if (!quests) return;
    for (const auto& quest : *quests) {
        row r;
        r.id = quest.id;
        r.name = quest.name;
        r.item_count = quest.item_count;
        // The FOLDED name, folded ONCE per rebuild: the names change when the
        // quest book changes, while the query changes on every keypress, so
        // folding on the query side alone would mean a fold per quest per
        // keystroke.
        r.folded_name = text_fold::folded(r.name);
        rows_.push_back(std::move(r));
    }
}

void SidequestSelectValue::select(const std::string& quest_id) {
    // The ITEMS, resolved ONCE, at the moment the selection changes -- not
    // per loot item, which is what the predicate would otherwise cost.
    std::vector<std::string> ids;
    auto set = std::make_shared<std::unordered_set<std::string>>();
    if (!quest_id.empty() && quest_targets::items_for(quest_id, ids)) {
        set->reserve(ids.size());
        for (const std::string& id : ids) set->insert(id);
        if (ids.size() > 500)
            logger::warn(std::format("sidequest: picked quest {} has {} items (broad handover?)", quest_id, ids.size()));
    }
    logger::debug("sidequest: select quest_id={} resolved_ids={} publishing", quest_id, ids.size());
    sidequest_selection::publish(quest_id, std::move(set));
}

void SidequestSelectValue::draw() {
    rebuild_rows();

    const float sf = menu::get_scale_factor();
    ImGui::PushID(get_imgui_title().c_str());
    const std::string label = i18n::tr(imgui_addons::label_text(get_imgui_title()));
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(menu::palette::txt, "%s", label.c_str());

    // THE SELECTION, NAMED. The same shape as the handbook category's, and for
    // the same reason: the player has to be able to see what they picked
    // without opening a list.
    const std::string picked_id = sidequest_selection::quest_id();
    const row* picked = nullptr;
    for (const row& r : rows_)
        if (r.id == picked_id) { picked = &r; break; }
    if (picked) {
        ImGui::TextColored(menu::palette::txt, "> %s", picked->name.c_str());
    } else {
        ImGui::TextColored(menu::palette::muted, "> %s",
            i18n::tr("loot_sidequest_none").c_str());
    }

    // THE WAY BACK, VISIBLE, and always DRAWN. A reset that only existed while
    // something was picked reads as no reset at all: the 2026-10-22 screenshot
    // showed the card at "> no sidequest picked" and reported "no Reset button
    // on each loot teleport dropdown choice" -- the control was downstream of
    // a selection the player had not made yet. Disabled rather than hidden, so
    // the capability is visible before the first pick, and once a quest is
    // picked there is NO other way back: the results list only ever selects,
    // so without this button the pick was permanent for the session.
    imgui_addons::right_align(ImGui::CalcTextSize(i18n::tr("quest_reset_btn").c_str()).x
        + ImGui::GetStyle().FramePadding.x * 2.f);
    ImGui::BeginDisabled(!picked);
    if (ImGui::SmallButton(i18n::tr("quest_reset_btn").c_str()))
    {
        // An EMPTY id is the cleared selection: publish removes the quest and
        // its item set in one swap, and both cards follow.
        select(std::string());
        // The query is transient: leaving it would reopen the card listing the
        // quest that was just deselected, as if it were still offered.
        query_.clear();
    }
    ImGui::EndDisabled();

    // THE SEARCH BOX.
    ImGui::SetNextItemWidth(-1.f);
    imgui_addons::push_search_padding();
    const bool typed = ImGui::InputTextWithHint("##sidequestsearch",
        i18n::tr("quest_search_txt").c_str(), &query_);
    imgui_addons::pop_search_padding();
    (void)typed;   // the string member IS the query; ImGui writes into it

    // THE RESULTS, INLINE, while there is a query.
    //
    // The list is the player's own quests, so it is short enough to show and
    // the search is the thing that makes it short enough.
    if (!query_.empty()) {
        const std::string needle = text_fold::folded(query_);
        std::vector<size_t> visible;
        for (size_t i = 0; i < rows_.size(); ++i)
            if (rows_[i].folded_name.find(needle) != std::string::npos)
                visible.push_back(i);

        if (visible.empty()) {
            ImGui::TextDisabled("%s", i18n::tr("item_search_no_results_inf").c_str());
        } else {
            const float row_h = ImGui::GetTextLineHeightWithSpacing();
            const float height = (std::min)(static_cast<int>(visible.size()), 8) * row_h + 8.f;
            ImGui::BeginChild("##sidequestresults", ImVec2(-1.f, height), true);
            for (const size_t i : visible) {
                const row& r = rows_[i];
                ImGui::PushID(r.id.c_str());
                // The count beside the name: how many items this quest wants,
                // which is the number the player is chasing.
                const std::string result_label = r.name + " (" + std::to_string(r.item_count) + ")";
                if (ImGui::Selectable(result_label.c_str(), picked_id == r.id)) {
                    select(r.id);
                    query_.clear();
                }
                ImGui::PopID();
            }
            ImGui::EndChild();
        }
    }

    ImGui::Dummy(ImVec2(0, 3.f * sf));
    ImGui::PopID();
}

void SidequestSelectValue::set(const std::string& string) {
    logger::debug("sidequest: config restore quest_id={}", string);
    // A RESTORED selection is a real one: the items are resolved from the
    // table, which is static, so this works at config-load time before the
    // quest book has been read.
    select(string);
}

std::string SidequestSelectValue::get() {
    return sidequest_selection::quest_id();
}

std::string SidequestSelectValue::get_default() {
    return std::string();
}

[[nodiscard]] std::string SidequestSelectValue::get_selected_id() const {
    return sidequest_selection::quest_id();
}

[[nodiscard]] std::shared_ptr<const std::unordered_set<std::string>>
SidequestSelectValue::get_selected_ids() const {
    return sidequest_selection::item_ids();
}

[[nodiscard]] bool SidequestSelectValue::is_empty() const {
    const auto quests = eft_api::player_item_quests_snapshot();
    return !quests || quests->empty();
}
