#include "common.h"
#include "PublishedCheckboxValue.h"

PublishedCheckboxValue::PublishedCheckboxValue(const bool initial, const std::string& n,
    std::atomic<bool>& published) : CheckboxValue(initial, n), published_(published) {
    publish();
}

void PublishedCheckboxValue::publish() {
    published_.store(get_value(), std::memory_order_relaxed);
}

void PublishedCheckboxValue::draw() {
    CheckboxValue::draw();
    publish();
}

void PublishedCheckboxValue::draw_favorite() {
    CheckboxValue::draw_favorite();
    publish();
}

void PublishedCheckboxValue::set_value(const bool v) {
    CheckboxValue::set_value(v);
    publish();
}

void PublishedCheckboxValue::set(const std::string& value) {
    CheckboxValue::set(value);
    publish();
}
