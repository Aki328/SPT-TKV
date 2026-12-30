#include "common.h"
#include "ItemSearchValue.h"
#include "../util/text_fold.h"

// `hide_quest_items` keeps quest-item templates out of the dropdown. TRUE for
// most pickers -- see the header for why the weapon-builder spawn path and the
// loot select/filter/teleport paths want it. The Item Spawner picker opts out
// (FALSE) and re-routes quest items into the quest inventory instead.
ItemSearchValue::ItemSearchValue(const std::string& n,
    std::function<void(const std::string&)> on_select,
    bool hide_quest_items, bool multi) : ConfigValue(n) {
    this->on_select_ = std::move(on_select);
    this->hide_quest_items_ = hide_quest_items;
    this->multi_ = multi;
}

void ItemSearchValue::draw() {
    build_index();

    const std::string title = this->get_imgui_title();
    ImGui::PushID(title.c_str());
    // Same lock-out rendering as SelectValue: set_disabled() must gray the
    // input, not just be stored on the base class.
    const bool disabled = this->is_disabled();
    if (disabled) ImGui::BeginDisabled();

    // label
    std::string just_text = title.substr(0, title.find("##"));
    ImGui::PushTextWrapPos(0.f);
    ImGui::TextColored(disabled ? menu::with_alpha(menu::palette::muted, 0.7f) : ImGui::GetStyle().Colors[ImGuiCol_Text],
        "%s", just_text.c_str());
    ImGui::PopTextWrapPos();

    // full-width search input
    //
    // The padding wrapper is what makes this box readable: theme()'s
    // FramePadding is (4, 3), tuned for the dense card rows, and in a field
    // where the typed text IS the content it reads as squished against the
    // left and top edge. Scoped to this one widget -- see the note on
    // push_search_padding().
    ImGui::SetNextItemWidth(-1.f);
    imgui_addons::push_search_padding();
    const bool typed = ImGui::InputTextWithHint("##itemsearch",
        i18n::tr("item_search_hint_inf").c_str(), &query_);
    imgui_addons::pop_search_padding();
    if (typed)
    {
        refilter();
    }

    // current selection summary
    if (!selected_id_.empty())
    {
        // The id is a template slug: mono keeps it scannable as a column of
        // hex, and the name beside it stays in the UI face.
        const bool mono = imgui_addons::push_mono_font();
        ImGui::TextColored(ImGui::GetStyle().Colors[ImGuiCol_CheckMark], "[%s]", selected_id_.c_str());
        imgui_addons::pop_mono_font(mono);
        ImGui::PushTextWrapPos(0.f);
        ImGui::TextColored(ImGui::GetStyle().Colors[ImGuiCol_CheckMark], "> %s",
            selected_name_.c_str());
        ImGui::PopTextWrapPos();
    }
    else if (multi_ && matched_ids_ && matched_ids_->size() > 1)
    {
        // A multi box needs no pick: the count IS the selection, and saying so
        // is what tells the player they do not have to choose one.
        ImGui::TextColored(ImGui::GetStyle().Colors[ImGuiCol_CheckMark],
            "> all %zu matches selected", matched_ids_->size());
    }

    // results list (only while there is a query)
    if (!query_.empty() && !results_.empty())
    {
        const float row_h = ImGui::GetTextLineHeightWithSpacing();
        const float height = (std::min)(static_cast<int>(results_.size()), 8) * row_h + 8.f;

        ImGui::BeginChild("##itemresults", ImVec2(-1.f, height), true);
        // Pinned shared_ptr: the search rows below were built from this
        // exact generation, and prewarm() may publish localized names while this
        // frame is being drawn. Read the SAME generation the rows were built
        // from -- not a fresh snapshot -- so an index and the entries it names
        // can never come from two different generations.
        const game_items::db_snapshot_ptr& db_ptr = index_snapshot_;
        const auto& db = db_ptr->entries;
        for (int idx : results_)
        {
            if (static_cast<size_t>(idx) >= db.size()) continue;
            const game_items::entry& it = db[static_cast<size_t>(idx)];
            ImGui::PushID(idx);

            if (ImGui::Selectable(it.name.c_str(), selected_id_ == it.id))
            {
                if (multi_ && selected_id_ == it.id)
                {
                    // SECOND CLICK ON THE PINNED ROW RELEASES IT.
                    //
                    // Pinning had no inverse, which made the widget strictly
                    // lossy: search something new, the dropdown opens, and the
                    // only available gesture is a click -- which silently narrows
                    // the whole query down to that one row with no way back. From
                    // there the only escape was retyping the query, and the
                    // summary line made it worse by switching to the single-pick
                    // format, so the box looked exactly like a single-select.
                    //
                    // So: clicking the pinned row is the un-pin, which is what
                    // every other multi-select in the world does and what a
                    // player reaching for a toggle expects without being told.
                    //
                    // A pointer swap, not a re-search -- see query_ids_' note for
                    // why calling refilter() here would be iterator invalidation.
                    selected_id_.clear();
                    selected_name_.clear();
                    matched_ids_ = query_ids_;
                    // Deliberately NO on_select_. That callback means "the user
                    // picked an item to act on" (the spawn pickers use it to copy
                    // an id into a textbox) and releasing a pick is the opposite
                    // of acting. It is also nullptr on both multi boxes, so this
                    // is belt-and-braces rather than a live path.
                }
                else
                {
                    selected_id_ = it.id;
                    selected_name_ = it.name;
                    // In multi mode the click IS the pick: it narrows the answer
                    // from "everything the query matched" to this one id, so the
                    // summary line and the loot filter cannot disagree.
                    if (multi_)
                    {
                        auto pinned = std::make_shared<std::unordered_set<std::string>>();
                        pinned->insert(it.id);
                        matched_ids_ = std::move(pinned);
                    }
                    if (on_select_) on_select_(selected_id_);
                }
            }
            ImGui::PopID();
        }
        ImGui::EndChild();

        const std::string refine = results_.size() >= MAX_RESULTS
            ? i18n::tr("item_search_refine_suffix") : std::string();
        if (results_.size() == 1)
            ImGui::TextDisabled("%s%s", i18n::tr("item_search_result_one").c_str(), refine.c_str());
        else
            ImGui::TextDisabled("%d %s%s", static_cast<int>(results_.size()),
                i18n::tr("item_search_results_unit").c_str(), refine.c_str());
    }
    else if (!query_.empty())
    {
        ImGui::TextDisabled("%s", i18n::tr("item_search_no_results_inf").c_str());
    }

    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + ImGui::GetStyle().FramePadding.y * 2 * menu::get_scale_factor());
    ImGui::Dummy({0, 0});
    if (disabled) ImGui::EndDisabled();
    ImGui::PopID();
}

void ItemSearchValue::set(const std::string& string) {
    selected_id_ = string;
    // Recover the display name when the live snapshot is available; if the
    // factory isn't up yet (config load before raid init) draw() retries.
    build_index();
    selected_name_ = game_items::name_by_id(selected_id_);
    // A restored selection is a pinned one. Without this, a multi box reads
    // get_matched_ids() -- which is republished from the QUERY on every
    // keystroke -- so a config restored before any typing selected nothing
    // until the user happened to retype. The click path and this path now mean
    // the same thing, which is the whole point of the field being one field.
    if (multi_ && !selected_id_.empty())
    {
        auto restored = std::make_shared<std::unordered_set<std::string>>();
        restored->insert(selected_id_);
        matched_ids_ = std::move(restored);
    }
}

std::string ItemSearchValue::get() { return selected_id_; }

std::string ItemSearchValue::get_default() { return ""; }

[[nodiscard]] const std::string& ItemSearchValue::get_selected_id() const { return selected_id_; }

[[nodiscard]] std::shared_ptr<const std::unordered_set<std::string>> ItemSearchValue::get_matched_ids() const {
    return matched_ids_;
}

[[nodiscard]] bool ItemSearchValue::is_multi() const { return multi_; }

bool ItemSearchValue::entry_hidden(const game_items::db_snapshot_ptr& db, size_t index) const {
    // Developer/test templates are hidden from EVERY picker, not only the spawn
    // paths. Their names are markers like "!!! DON'T USE !!!" rather than items a
    // player types, and the one thing a picker must never help do is put one in
    // the player's hands -- the spawn path and the loot teleporter refuse them
    // independently, so this is the listing half of the same decision. The flag is
    // precomputed on the entry (see module/dev_items.h); nothing is re-folded here.
    if (index >= db->entries.size()) return false;
    if (db->entries[index].dev_item) return true;
    if (!hide_quest_items_) return false;
    return db->entries[index].quest_item;
}

std::vector<item_search_index::row>& ItemSearchValue::index_rows() {
    static std::vector<item_search_index::row> rows;
    return rows;
}

game_items::db_snapshot_ptr ItemSearchValue::index_snapshot_;

void ItemSearchValue::build_index() {
    auto& rows = index_rows();
    const game_items::db_snapshot_ptr db_ptr = game_items::snapshot();
    const auto& db = db_ptr->entries;
    // Keyed on the published object's IDENTITY, not on its size. Size alone was
    // wrong: prewarm() republishes the same number of entries with localized
    // names, so a size check kept the raw template slugs in the rows for
    // the rest of the session and the search box could never match a real name.
    if (!db.empty() && rows.size() == db.size() && index_snapshot_ == db_ptr) return;
    index_snapshot_ = db_ptr;
    rows.clear();
    if (db.empty()) return;
    rows.reserve(db.size());
    for (const auto& e : db)
    {
        // The haystack carries THREE fields: the localized full name, the
        // localized short name and the template id.
        //
        // text_fold::fold, not std::transform + std::tolower: the latter is
        // ASCII-only in the C locale, and these names are LOCALIZED (5947 of
        // 6001 resolve to a real name), so a Russian or Greek player typing
        // "бинт" matched nothing. See util/text_fold.h for the ranges covered
        // and why a full case table is not carried.
        //
        // The SHORT name is the second field because the ESP DRAWS it: the
        // string on an in-world label is the short name, so a box that searched
        // only the full name could not find what the player had just read.
        item_search_index::row r;
        item_search_index::build(e.name, e.short_name, e.id, r);
        rows.push_back(std::move(r));
    }
}

void ItemSearchValue::refilter() {
    results_.clear();
    // The rows and the entries they index are one PAIR, read from one pointer.
    // build_index() is called first so the rows belong to the generation this
    // pass reads: the prewarm thread republishes the db in the background, and
    // a snapshot fetched here could be a DIFFERENT generation from the rows --
    // which is not a stale name but an out-of-range index.
    build_index();
    // Folded once and reused for every entry -- see contains_folded().
    const std::string q = text_fold::folded(query_);

    // split into terms
    const std::vector<std::string> terms = item_search_index::split_terms(q);
    if (terms.empty())
    {
        // Clearing the box must CLEAR THE ANSWER. This used to return early and
        // leave matched_ids_ holding the previous query's ids, so the comment on
        // the old click handler could claim "clearing the query goes back to the
        // whole matched set" -- and for the clearing case it did not: it went back
        // to the PREVIOUS query's set, which is a different set.
        //
        // That mattered most for the release click, which reads query_ids_ to
        // restore the unpinned answer. Releasing after clearing the box would have
        // handed back the stale set instead of "nothing selected".
        //
        // The pin-clearing below is gated on multi_ and the gating is not
        // optional: the first version of this block cleared selected_id_
        // unconditionally, on the reasoning that a single-pick box "ignores both
        // members entirely". That reasoning was wrong -- get_selected_id() reads
        // selected_id_, which is precisely what was being cleared, and it is the
        // ONLY thing the three spawn pickers (ItemModule, WeaponBuilderModule and
        // the create-item UI) consult. Clearing the search box would have wiped
        // their chosen item, which is not a change this bug report asked for.
        // A picker is expected to keep its pick when you tidy up the query; a
        // multi box is expected to lose it, because there the pick and the set are
        // the same thing and cannot disagree.
        query_ids_ = std::make_shared<const std::unordered_set<std::string>>();
        matched_ids_ = query_ids_;
        if (multi_)
        {
            selected_id_.clear();
            selected_name_.clear();
        }
        return;
    }

    const auto& rows = index_rows();
    const game_items::db_snapshot_ptr& db_ptr = index_snapshot_;
    const auto& db = db_ptr->entries;

    // SCAN EVERY ENTRY, THEN RANK, THEN CUT.
    //
    // The order is the fix. This used to stop the scan at MAX_RESULTS and rank
    // only the forty it had already found, so the ranking could never surface
    // a row that sat late in the db -- and the db's order is the ItemFactory's
    // dictionary order, which is not anything a player would call an order.
    // With the short name in the haystack the match set grows, so a row the
    // player meant (the short name IS what the ESP draws) could be pushed past
    // the cut by rows that merely contain the same letters.
    //
    // The scan is ~6000 substring tests over ~60-byte haystacks, which is
    // sub-millisecond, and it only runs on a keystroke.
    std::vector<int> matches;
    const size_t scan = (std::min)(db.size(), rows.size());
    for (size_t i = 0; i < scan; ++i)
    {
        // Hidden entries are skipped, not just deprioritized: on a spawn
        // picker they must be unselectable, and a full page of quest items
        // would otherwise push real results past MAX_RESULTS.
        if (entry_hidden(db_ptr, i)) continue;
        if (item_search_index::matches(rows[i], terms))
            matches.push_back(static_cast<int>(i));
    }

    // Prefer items whose folded haystack starts with the first term -- either
    // at the start of the FULL name or at the start of the SHORT name.
    //
    // Was _strnicmp(db[a].name, t0): case-insensitive but ASCII-ONLY, and it
    // compared a FOLDED term against an UNFOLDED name. For a Cyrillic or Greek
    // name that test is always false -- every result landed in the arbitrary
    // order the db happened to be in. Both sides now come from the same fold as
    // the match above, so the ranking and the filter cannot disagree about what
    // "same case" means.
    //
    // The SHORT name counts as a start too, because a player who typed
    // "AK-74N" typed the short name -- that is the string on the label in
    // front of them -- and it must not sit below forty rows that contain the
    // same letters somewhere else.
    const std::string& t0 = terms[0];
    std::stable_sort(matches.begin(), matches.end(), [&](int a, int b) {
        const bool sa = item_search_index::prefix_match(rows[static_cast<size_t>(a)], t0);
        const bool sb = item_search_index::prefix_match(rows[static_cast<size_t>(b)], t0);
        if (sa != sb) return sa;
        return false;
    });
    if (matches.size() > static_cast<size_t>(MAX_RESULTS))
        matches.resize(MAX_RESULTS);
    results_ = std::move(matches);

    // The ids behind results_, so a multi-select caller can read the whole
    // selection from a stable container rather than re-deriving it from indices
    // into whichever db snapshot happened to be current when the query changed.
    // Built from the db generation this refilter used, by the snapshots-are-read-
    // together rule the rest of this class follows.
    //
    // PUBLISHED, never mutated in place: the set is built complete and then the
    // member is swapped. A consumer on the game thread holds the previous
    // shared_ptr and reads a set nothing is writing to, which is the whole
    // reason this is not a plain member -- the render thread retypes while the
    // loot filter is walking it (b9ca0b366 is the crash that shape produced).
    auto matched = std::make_shared<std::unordered_set<std::string>>();
    matched->reserve(results_.size());
    for (const int i : results_)
        if (i >= 0 && static_cast<size_t>(i) < db.size())
            matched->insert(db[static_cast<size_t>(i)].id);

    // The pin does not survive a new query. Before the release-click this was
    // NOT true, and it was the worst of the three states rather than one of two:
    // refilter() swapped matched_ids_ back to the whole query while leaving
    // selected_id_ set, so the filter was matching five items and the summary
    // was still naming one. Clearing the pin here is what makes "selected_id_
    // empty" mean "not pinned" -- the invariant get_matched_ids() documents.
    //
    // Gated on multi_ because a single-pick box is not affected: its dropdown
    // selection is the pick, refiltering only re-lists candidates, and clearing
    // the box there should leave the chosen item standing.
    if (multi_ && !selected_id_.empty())
    {
        selected_id_.clear();
        selected_name_.clear();
    }

    // query_ids_ is the unpinned answer; matched_ids_ is the answer. The two are
    // the same pointer exactly when nothing is pinned.
    query_ids_ = std::move(matched);
    matched_ids_ = query_ids_;
}
