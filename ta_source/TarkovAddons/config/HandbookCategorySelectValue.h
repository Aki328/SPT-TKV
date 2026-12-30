#pragma once
#include <algorithm>
#include <charconv>
#include <string>
#include <system_error>
#include <vector>

#include "ConfigValue.h"
#include "../gui/menu/imgui_addons.h"
#include "../util/i18n.h"

/**
 * A dropdown over the game's OWN handbook categories.
 *
 * The categories are RUNTIME DATA -- the game handed us 90 of them on
 * 2026-10-20 ("categories 90 items 5220") -- so a static SelectValue cannot
 * hold them. This is the LanguageSelectValue shape: a list of labels plus a
 * parallel vector of the stable keys behind them, because the label is a
 * localised display name and the KEY is the category id, and the id is what
 * the filter compares.
 *
 * Index 0 is ALWAYS "All" and means no restriction. An empty selection and
 * "All" are the same thing, and the predicate treats an empty selected id as
 * "admit everything" -- so a dropdown that has not been rebuilt yet (the
 * handbook has not been reached) filters NOTHING rather than everything, which
 * is the safe direction: a filter that hides all loot would look like a broken
 * ESP.
 *
 * The ids are persisted, not the index: the index moves whenever the game
 * changes its category list, and a saved index would then select a different
 * category. The id does not move.
 */
class HandbookCategorySelectValue : public ConfigValue
{
  public:
    HandbookCategorySelectValue(const std::string& n);

    void draw() override;

    // Rebuild the option list from the handbook table. Cheap to call when
    // nothing has changed, so the callers can call it freely.
    void rebuild_labels();

    void set(const std::string& string) override;

    std::string get() override;

    std::string get_default() override;

    // The selected category id, or EMPTY for "All". This is what the filter
    // compares against.
    [[nodiscard]] const std::string& get_selected_id() const;

    // The selected category's DISPLAY name, for a log or a status line a human
    // reads -- the id is a 24-hex MongoID nobody can look at. Empty when no
    // category is picked; the raw id when the label list has not been built
    // yet, so a scope that cannot be named is still named something.
    [[nodiscard]] std::string get_selected_label() const;

    [[nodiscard]] int get_value() const;

    void set_value(const int v);

    [[nodiscard]] size_t option_count() const;

    // True when the handbook has not been reached, so there is nothing to
    // choose from and the control has nothing to say.
    [[nodiscard]] bool is_empty() const;

  private:
    int value_ = 0;
    std::string selected_id_;   // the persisted choice: a category id, or empty
    std::vector<std::string> labels_;
    std::vector<std::string> category_ids_;   // parallel to labels_; "" is All

    // THE SEARCH, and seventy to ninety categories is no joke to scroll.
    //
    // The query is a TRANSIENT filter, not a persisted value: what is persisted
    // is the SELECTED category id, and the search only decides which options
    // are listed while the player is choosing. Persisting the query would
    // reopen the card with a filter that hides the choice it made.
    std::string query_;
    // The indices the query leaves, so the dropdown lists only what matched
    // and the ALL entry is always at hand.
    std::vector<int> filtered_;
    // The labels, FOLDED, in parallel with labels_.
    //
    // The fold is Unicode-aware (util/text_fold.h) and this is the whole
    // difference between a search that works and one that does not: the
    // category names are LOCALIZED, so a Russian player typing "бинт" against
    // a stored "Бинт" matches nothing under std::tolower, which is the C
    // library's and folds A-Z only. The item search already had this and the
    // handbook search did not.
    //
    // Folded ONCE per label rebuild rather than per keystroke: the labels
    // change when the handbook's table changes, and the query changes on
    // every keypress, so folding on the query side only would mean ninety
    // folds a keystroke.
    std::vector<std::string> folded_labels_;

    void refilter();

    void clamp_value();

    // The index whose id is selected_id_, or 0.
    [[nodiscard]] int index_of(const std::string& id) const;
};
