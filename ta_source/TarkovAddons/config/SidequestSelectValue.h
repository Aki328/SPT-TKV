#pragma once
#include <algorithm>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

#include "ConfigValue.h"
#include "../gui/menu/imgui_addons.h"
#include "../module/sidequest_selection.h"
#include "../util/i18n.h"

/**
 * A searchable picker over the player's SIDEQUESTS -- the quests that name
 * items.
 *
 * WHY THIS EXISTS, and it is the shape the handbook category dropdown already
 * proved:
 *
 * The player has a sidequest and wants the items it wants. Those items are
 * ordinary loot the game does not flag, so the only thing that can name them
 * is the quest's own target list -- which the quest TARGET table carries,
 * already expanded by the server.
 *
 * The list is the player's own quests, BY NAME, because "Fuel Shortage" is
 * what the player sees in the game and "5a0327ba86f77456b9154236" is not.
 * The name is a localisation key ("<id> name"), resolved through the game's
 * own table.
 *
 * THE SELECTION IS SHARED, and this class is a VIEW of it rather than an
 * owner: the ESP card and the Loot Teleporter card both show this picker and
 * both act on the same quest. See module/sidequest_selection.h for why two
 * independent pickers were rejected.
 *
 * The search is TRANSIENT, like the handbook category's: it decides which
 * options are listed while the player is choosing, and it is not persisted.
 */
class SidequestSelectValue : public ConfigValue
{
  public:
    SidequestSelectValue(const std::string& n);

    void draw() override;

    void set(const std::string& string) override;

    std::string get() override;

    std::string get_default() override;

    // The selected quest id, or EMPTY for none.
    [[nodiscard]] std::string get_selected_id() const;

    // The selected quest's ITEM ids, as the set the predicate reads.
    //
    // The published one, so the caller and the picker cannot disagree about
    // which quest is selected.
    [[nodiscard]] std::shared_ptr<const std::unordered_set<std::string>>
    get_selected_ids() const;

    // True when the quest book has not been read yet, so there is nothing to
    // pick from and the control has nothing to say.
    [[nodiscard]] bool is_empty() const;

    // Choose a quest, and publish it with its items.
    //
    // PUBLIC, because the ESP card and the teleporter card may want to set
    // the selection from somewhere other than a click.
    void select(const std::string& quest_id);

  private:
    // The transient query. NOT shared: two cards showing the same picker
    // would otherwise share a half-typed query, which is a strange thing to
    // type into.
    std::string query_;

    // The rows as last drawn: the quest id, the name, and the count. Held so
    // the selection can be resolved without re-reading the published list.
    struct row {
        std::string id;
        std::string name;
        std::string folded_name;
        size_t item_count = 0;
    };
    std::vector<row> rows_;

    void rebuild_rows();
};
