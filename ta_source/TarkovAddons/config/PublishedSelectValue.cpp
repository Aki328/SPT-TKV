#include "common.h"
#include "PublishedSelectValue.h"

PublishedSelectValue::PublishedSelectValue(int initial, const std::vector<const char*>& options,
    const std::string& n, std::atomic<int>& published,
    const bool translate_options, const bool label_above)
    : SelectValue(initial, options, n, translate_options, label_above), published_(published) {
    publish();
}

void PublishedSelectValue::publish() {
    published_.store(get_value(), std::memory_order_relaxed);
}

void PublishedSelectValue::draw() {
    SelectValue::draw();
    publish();
}

void PublishedSelectValue::set_value(const int v) {
    SelectValue::set_value(v);
    publish();
}

void PublishedSelectValue::set(const std::string& value) {
    SelectValue::set(value);
    publish();
}
