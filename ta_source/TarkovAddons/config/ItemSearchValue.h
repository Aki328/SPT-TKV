#pragma once
#include <algorithm>
#include <cctype>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string.h>
#include <unordered_set>
#include <vector>

#include "ConfigValue.h"
#include "../module/game_item_db.h"
#include "../gui/menu/imgui_addons.h"
#include "../util/i18n.h"
#include "../util/item_search_index.h"

/**
 * Search box with autocomplete over the LIVE game item database
 * (game_items::snapshot() — every ItemTemplate from the in-raid ItemFactory,
 * named in the game's current locale). Type a name or id, click a result ->
 * the selected BSG id is stored and pushed to a target via on_select.
 */
#pragma pack(push, 1)
class ItemSearchValue : public ConfigValue
{
  public:
    // `hide_quest_items` keeps quest-item templates out of the dropdown.
    //
    // TRUE for most pickers: the weapon builder spawns through the generic
    // create-item path, which mishandles quest items (they land in
    // QuestRaidItems and the placement animation breaks); and the
    // select/filter/teleport pickers (ESP loot filter, Loot Teleport) because a
    // quest item is never something a player types into a loot search -- they
    // have their own dedicated paths on both cards ("Quest Item" category on
    // ESP, the "Teleport Quest Loot" button on Loot Teleport), which read the
    // game's quest-loot objects directly and do not go through this box.
    //
    // The Item Spawner picker passes FALSE: it lists quest items again, and its
    // Create path re-routes them into the quest inventory rather than the
    // backpack, so the generic path's mishandling cannot occur.
    explicit ItemSearchValue(const std::string& n,
        std::function<void(const std::string&)> on_select = nullptr,
        bool hide_quest_items = false,
        bool multi = false);

    void draw() override;

    // persisted value = the selected id
    void set(const std::string& string) override;

    std::string get() override;
    std::string get_default() override;

    [[nodiscard]] const std::string& get_selected_id() const;

    // The complete set of ids the current query matches -- or, when the user
    // has clicked a row, the one they pinned. A multi-select box reports this
    // instead of get_selected_id(), so a caller does not have to know which one
    // the user happened to click.
    //
    // THE STATE MACHINE, which is two states and not three, and which only a
    // multi box has (a single-pick box has no pin to release, so get_selected_id()
    // is the whole of its answer and matched_ids_ is never read):
    //
    //   selected_id_ EMPTY   ->  matched_ids_ IS query_ids_  (the whole query)
    //   selected_id_ SET     ->  matched_ids_ IS {selected_id_} (pinned)
    //
    // So "is this pinned" is not a flag that can drift out of step with the
    // pointer -- it IS the pointer's identity, and there is no state in which the
    // summary line shows one answer while the loot filter matches another. That
    // was not true before the release-click: refilter() republished matched_ids_
    // from the query on every keystroke while leaving selected_id_ alone, so
    // typing one more character after a click silently swapped the filter's
    // answer back to the whole query and left the UI still claiming a single
    // pick. The comment at the old click handler described that as intended.
    //
    // A shared_ptr to an IMMUTABLE set, not a reference into the live member.
    // refilter() and the click path run on the RENDER thread while the loot
    // filters run on the GAME thread, and handing the game a pointer into a
    // container being rehashed is the crash b9ca0b366 already fixed once for
    // ESP -- "the render thread handed the game thread a pointer the game
    // thread could free", same shape, same failure. The reader holds its own
    // reference for the call, so a swap underneath it is invisible.
    [[nodiscard]] std::shared_ptr<const std::unordered_set<std::string>> get_matched_ids() const;
    [[nodiscard]] bool is_multi() const;

  private:
    static constexpr int MAX_RESULTS = 40;

    std::string query_;
    std::string selected_id_;
    std::string selected_name_;
    std::function<void(const std::string&)> on_select_;
    bool hide_quest_items_ = false;
    // True = this box selects every result the query matches, so the caller does
    // not depend on the user clicking one of them. See get_matched_ids().
    bool multi_ = false;

    std::vector<int> results_;

    // What the current query matched, published immutable. See
    // get_matched_ids() for why this is not a plain member. Never empty in
    // practice -- an empty query publishes an empty set rather than null, so a
    // multi box reads "nothing selected" and not "no answer".
    std::shared_ptr<const std::unordered_set<std::string>> matched_ids_ =
        std::make_shared<const std::unordered_set<std::string>>();

    // What the current query matched, independent of any pin. The UNPINNED
    // answer, kept so that clicking a result is a reversible pointer swap rather
    // than a re-search.
    //
    // Why not just call refilter() to release: refilter() reassigns results_, and
    // the release happens INSIDE the `for (int idx : results_)` loop that draws
    // the dropdown. Reassigning the vector being range-iterated is iterator
    // invalidation -- undefined behaviour, and on MSVC the sort it also performs
    // means the loop would not merely be invalid, it would read a different
    // order than the one the user is looking at. Holding the query's own set
    // makes release O(1) and provably cannot touch results_.
    //
    // Starts EMPTY, not equal to matched_ids_. A config-restored pin (see set())
    // therefore releases to "nothing selected" rather than to a query that was
    // never typed -- which is also the only reachable answer, since the dropdown
    // is not drawn at all without a query, so there is no row left to click.
    std::shared_ptr<const std::unordered_set<std::string>> query_ids_ =
        std::make_shared<const std::unordered_set<std::string>>();

    // True when this entry must not appear in the dropdown. Developer/test entries
    // are hidden from every picker; quest entries only from the pickers built with
    // hide_quest_items (see the ctor note). See module/dev_items.h.
    bool entry_hidden(const game_items::db_snapshot_ptr& db, size_t index) const;

    // The folded haystack per published game_items entry: the localized FULL
    // name, the localized SHORT name and the template id.
    //
    // The builder and the two questions asked of a row live in
    // util/item_search_index.h, not here, so the harness can compile the REAL
    // index: this class is an ImGui class and nothing can link it.
    static std::vector<item_search_index::row>& index_rows();

    // Which published game_items database the rows were built from. game_items
    // republishes the same entry count with localized names after its background
    // prewarm, so the rows must be keyed on the object's identity, not on
    // its size -- otherwise the search box keeps matching raw template slugs.
    //
    // The rows and the entries they index are read as a PAIR, from this one
    // pointer: refilter() must not fetch a fresh snapshot of its own, because
    // the prewarm thread can republish between the two reads, which would hand
    // the matcher rows belonging to a different generation.
    static game_items::db_snapshot_ptr index_snapshot_;

    static void build_index();

    void refilter();
};
#pragma pack(pop)
