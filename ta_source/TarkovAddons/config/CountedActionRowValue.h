#pragma once
#include <functional>
#include <optional>

#include "ActionRowValue.h"

// A row whose button carries a LIVE COUNT beside its label.
//
// The count is a SOURCE, not a value: it is read when the button is drawn, so
// what the label shows is what the counter says at that moment. A card that
// copied a number into the button every frame would depend on a draw hook it
// might not run (or run in the wrong order), and even when it did, the number
// would be whatever the previous frame happened to leave there.
//
// The source returns an optional because "there is no number to show" and
// "the number is zero" are different statements: the cutscene theater has no
// count until its bank is ready, while a loot filter really can match nothing.
// nullopt prints the bare label; a value appends " (N)".
//
// The label composition is the base class's -- localized, with the `##module`
// ID suffix stripped -- and the count is appended ON TOP of that. Appending to
// get_imgui_title() instead would put the number behind the "##" that
// label_text() truncates at, and the button would show no number at all.
class CountedActionRowValue : public ActionRowValue
{
  public:
    CountedActionRowValue(const std::function<void()>& action, const std::string& n,
        const std::function<std::optional<int>()>& count);

    [[nodiscard]] std::string displayed_label() const override;

  private:
    std::function<std::optional<int>()> count_;
};
