#include "common.h"
#include "CountedActionRowValue.h"

CountedActionRowValue::CountedActionRowValue(const std::function<void()>& action,
    const std::string& n, const std::function<std::optional<int>()>& count)
    : ActionRowValue(action, n), count_(count) {}

std::string CountedActionRowValue::displayed_label() const {
    // LOCALIZED AND ID-STRIPPED FIRST, count second. The base label is
    // `tr(name)` with "##module" removed; appending to the unstripped title
    // puts the number where label_text() truncates it away, which is exactly
    // how the first version showed no counts anywhere.
    std::string label = ActionRowValue::displayed_label();
    const std::optional<int> count = count_();
    if (count)
        label += " (" + std::to_string(*count) + ")";
    return label;
}
