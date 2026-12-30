#include "common.h"
#include <cctype>
#include "HandbookCategorySelectValue.h"
#include "../module/eft_api.h"
#include "../util/text_fold.h"

HandbookCategorySelectValue::HandbookCategorySelectValue(const std::string& n)
    : ConfigValue(n) {
}

void HandbookCategorySelectValue::draw() {
    clamp_value();

    const float sf = menu::get_scale_factor();
    ImGui::PushID(get_imgui_title().c_str());
    const std::string combo_label = i18n::tr(imgui_addons::label_text(get_imgui_title()));
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(disabled_ ? menu::with_alpha(menu::palette::muted, 0.7f) : menu::palette::txt,
        "%s", combo_label.c_str());

    if (disabled_)
        ImGui::BeginDisabled();

    // THE SELECTION, NAMED. This is the item search's shape, and the reason
    // this control is a search field and not a dropdown.
    //
    // A dropdown of ninety rows plus a separate search box above it asked the
    // player to type in one widget and then go and open another one, and the
    // second one showed "All" until it was opened -- so the search looked like
    // it was doing nothing at all. The results are listed HERE, under the
    // box, as the player types, which is what "suggesting" means.
    const bool has_selection = value_ > 0 && static_cast<size_t>(value_) < labels_.size();
    ImGui::TextColored(menu::palette::txt, "> %s",
        has_selection ? labels_[static_cast<size_t>(value_)].c_str()
                      : i18n::tr("hbcat_all").c_str());

    // THE WAY BACK, VISIBLE, and always DRAWN. "All" sits at the top of the
    // search RESULTS, so clearing the selection used to require typing into
    // the search box first -- and the selection is not cosmetic: the QUEST
    // filter composes with it, so a category left picked by an earlier
    // handbook teleport quietly narrows every later quest teleport, which the
    // 2026-10-22 log read as "quest teleport stops working after some time".
    //
    // The first revision drew the button only while a category was picked, and
    // that read as NO button: the same day's screenshot showed "> All" and
    // reported its absence. Disabled rather than hidden, so the capability is
    // visible before there is anything to reset. The label reuses
    // quest_reset_btn for the same reason the search hint reuses
    // quest_search_txt: the word is generic and already localised in every
    // locale, and a second word would only say it twice.
    imgui_addons::right_align(ImGui::CalcTextSize(i18n::tr("quest_reset_btn").c_str()).x
        + ImGui::GetStyle().FramePadding.x * 2.f);
    ImGui::BeginDisabled(!has_selection);
    if (ImGui::SmallButton(i18n::tr("quest_reset_btn").c_str()))
    {
        value_ = 0;
        selected_id_.clear();
        // The query is transient and its results are already stale: a
        // reset that leaves the list open would show the row that was
        // just deselected as if it were still offered.
        query_.clear();
        refilter();
    }
    ImGui::EndDisabled();

    // The search box, above the results.
    //
    // The hint is the generic "Search": it is already localised in every locale,
    // and a second word would only say it twice.
    ImGui::SetNextItemWidth(-1.f);
    imgui_addons::push_search_padding();
    const bool typed = ImGui::InputTextWithHint("##hbcatsearch",
        i18n::tr("quest_search_txt").c_str(), &query_);
    imgui_addons::pop_search_padding();
    if (typed)
        refilter();

    // THE RESULTS, INLINE, while there is a query.
    if (!query_.empty())
    {
        // The count of REAL matches, without the "All" row that is always
        // pinned at the top. "No results" has to mean no category matched --
        // the pinned row would otherwise hide that.
        const bool any_match = filtered_.size() > 1;
        if (!any_match)
        {
            ImGui::TextDisabled("%s", i18n::tr("item_search_no_results_inf").c_str());
        }
        else
        {
            const float row_h = ImGui::GetTextLineHeightWithSpacing();
            const float height = (std::min)(static_cast<int>(filtered_.size()), 8) * row_h + 8.f;
            ImGui::BeginChild("##hbcatresults", ImVec2(-1.f, height), true);
            for (const int idx : filtered_)
            {
                const size_t i = static_cast<size_t>(idx);
                if (i >= labels_.size()) continue;
                if (ImGui::Selectable(labels_[i].c_str(), value_ == idx))
                {
                    value_ = idx;
                    // The ID is the choice, not the index: the index moves when
                    // the game's category list changes, and a persisted index
                    // would then select a DIFFERENT category than the one the
                    // user picked.
                    selected_id_ = category_ids_[i];
                    // The query is TRANSIENT: it only decided which options were
                    // listed while the player was choosing, so picking one ends
                    // the search. Keeping it would leave the results on screen
                    // with the choice already made.
                    query_.clear();
                    refilter();
                }
            }
            ImGui::EndChild();
        }
    }

    if (disabled_)
        ImGui::EndDisabled();
    ImGui::Dummy(ImVec2(0, 3.f * sf));
    ImGui::PopID();
}

void HandbookCategorySelectValue::rebuild_labels() {
    // THE NAMES ARE RESOLVED HERE, EVERY TIME, NOT ONCE AT PROBE TIME.
    //
    // The 2026-10-20 20:23 probe reported "90 categories ... 0 named", and the
    // reason is the same one that makes the whole probe retry: the localisation
    // manager was not up yet, so every lookup missed. A name that arrives LATER
    // has to be able to reach the dropdown.
    //
    // So the RESOLVED LABEL is what the change-detection compares, not the id
    // set. The first version compared the ids only, which meant a late name could
    // never appear -- the dropdown would have shown the raw ids for the rest of
    // the session.
    //
    // The table is an immutable PUBLISHED snapshot (eft_api::handbook_table),
    // because it is written on the game thread and read here, on the render
    // thread. Taking the snapshot is one atomic load, not a map copy.
    const auto table = eft_api::handbook_table_snapshot();

    // The categories, in the GAME'S ORDER.
    //
    // The table carries the order of the Handbook.Categories array, which is the
    // handbook's own arrangement -- the first version sorted the ids ALPHABETICALLY,
    // which is an accident of a std::unordered_map and not anything the game does.
    //
    // A category the items point at but the Categories array does not list is still
    // included, at the end: the items are real and the filter has to be able to
    // reach them.
    std::vector<std::string> ids;
    if (table) {
        std::vector<std::string> seen;
        seen.reserve(table->category_order.size());
        for (const std::string& cid : table->category_order) {
            if (table->category_items.find(cid) == table->category_items.end()) continue;
            if (std::find(seen.begin(), seen.end(), cid) != seen.end()) continue;
            seen.push_back(cid);
            ids.push_back(cid);
        }
        for (const auto& entry : table->category_items) {
            if (std::find(ids.begin(), ids.end(), entry.first) != ids.end()) continue;
            ids.push_back(entry.first);
        }
    }

    // Resolve every label, now, and compare THOSE.
    std::vector<std::string> resolved;
    resolved.reserve(ids.size());
    for (const std::string& id : ids) {
        std::string name;
        if (table) {
            const auto found = table->category_name.find(id);
            if (found != table->category_name.end()) name = found->second;
        }
        // The live lookup, which is what catches a name that arrived after the
        // probe. try_localize_game_key tries "<id>Name" and then "<id>" itself.
        if (name.empty()) name = eft_api::try_localize_game_key(id);
        // The id is the fallback, so the control is never a column of blanks.
        resolved.push_back(name.empty() ? id : name);
    }

    bool same = resolved.size() == labels_.size() && !labels_.empty();
    if (same) {
        for (size_t i = 0; i < resolved.size(); ++i) {
            if (resolved[i] != labels_[i + 1]) { same = false; break; }   // +1: All
        }
    }
    if (same) return;

    labels_.clear();
    category_ids_.clear();
    folded_labels_.clear();
    labels_.push_back(i18n::tr("hbcat_all"));
    category_ids_.push_back(std::string());   // "All" = no restriction
    for (size_t i = 0; i < ids.size(); ++i) {
        labels_.push_back(resolved[i]);
        category_ids_.push_back(ids[i]);
    }
    // The FOLDED labels, in parallel, and folded ONCE: the labels change when
    // the handbook's table changes, while the query changes on every keypress,
    // so folding on the query side alone would mean ninety folds a keystroke.
    folded_labels_.reserve(labels_.size());
    for (const std::string& label : labels_)
        folded_labels_.push_back(text_fold::folded(label));
    clamp_value();
    // The list changed, so the filter has to be re-derived: a category that
    // arrives late has to be searchable immediately.
    refilter();
}

void HandbookCategorySelectValue::refilter() {
    filtered_.clear();
    filtered_.reserve(labels_.size());

    // THE FOLD, and it is the whole difference between a search that works and
    // one that does not.
    //
    // The category names are LOCALIZED, so the player's typing and the stored
    // label differ only by case -- and the case of a CYRILLIC letter is not
    // something std::tolower touches. std::tolower is the C library's, the C
    // library sits in the "C" locale unless something calls setlocale (nothing
    // in this project does), and it folds A-Z and returns every other byte
    // unchanged. So a Russian player typing "бинт" against a stored "Бинт"
    // matched NOTHING, and the search looked broken rather than empty.
    //
    // util/text_fold.h is the same Unicode-aware fold the ITEM search uses, and
    // it covers every alphabet the nineteen shipped locales need.
    const std::string needle = text_fold::folded(query_);

    if (needle.empty())
    {
        for (size_t i = 0; i < labels_.size(); ++i)
            filtered_.push_back(static_cast<int>(i));
        return;
    }

    // "All" is ALWAYS at hand, pinned at the top: it is the way back to no
    // restriction, and a query that happened to match nothing would otherwise
    // hide the only row that can undo the query.
    filtered_.push_back(0);

    for (size_t i = 1; i < labels_.size(); ++i)
    {
        // The folded label when there is one. The folded list is built with the
        // labels, so it is in step with them; the fallback is for the frame
        // between a rebuild and the next one.
        const std::string& hay = (i < folded_labels_.size()) ? folded_labels_[i] : labels_[i];
        if (hay.find(needle) != std::string::npos)
            filtered_.push_back(static_cast<int>(i));
    }
}

void HandbookCategorySelectValue::set(const std::string& string) {
    selected_id_ = string;
    // The list may not be built yet, so the index is resolved when it is.
    value_ = index_of(selected_id_);
    clamp_value();
}

std::string HandbookCategorySelectValue::get() {
    return selected_id_;
}

std::string HandbookCategorySelectValue::get_default() {
    return std::string();
}

[[nodiscard]] const std::string& HandbookCategorySelectValue::get_selected_id() const {
    return selected_id_;
}

[[nodiscard]] std::string HandbookCategorySelectValue::get_selected_label() const {
    if (value_ > 0 && static_cast<size_t>(value_) < labels_.size())
        return labels_[static_cast<size_t>(value_)];
    // The id: the list may not be built yet (the handbook arrives late), and a
    // scope without its name is still better than a scope reported as none.
    return value_ == 0 ? std::string{} : selected_id_;
}

[[nodiscard]] int HandbookCategorySelectValue::get_value() const {
    return value_;
}

void HandbookCategorySelectValue::set_value(const int v) {
    value_ = v;
    if (value_ >= 0 && static_cast<size_t>(value_) < category_ids_.size())
        selected_id_ = category_ids_[static_cast<size_t>(value_)];
    clamp_value();
}

[[nodiscard]] size_t HandbookCategorySelectValue::option_count() const {
    return labels_.size();
}

[[nodiscard]] bool HandbookCategorySelectValue::is_empty() const {
    return category_ids_.size() <= 1;
}

void HandbookCategorySelectValue::clamp_value() {
    if (category_ids_.empty()) {
        value_ = 0;
        return;
    }
    if (value_ < 0)
        value_ = 0;
    else if (static_cast<size_t>(value_) >= category_ids_.size())
        value_ = static_cast<int>(category_ids_.size()) - 1;
}

int HandbookCategorySelectValue::index_of(const std::string& id) const {
    if (id.empty()) return 0;
    for (size_t i = 0; i < category_ids_.size(); ++i) {
        if (category_ids_[i] == id) return static_cast<int>(i);
    }
    return 0;
}
