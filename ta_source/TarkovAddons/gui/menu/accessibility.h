#pragma once
#include <cmath>

namespace accessibility {
    // Config files can contain values outside a slider's interactive bounds.
    inline float bounded_scale(float value) {
        if (!std::isfinite(value)) return 1.f;
        return value < 0.75f ? 0.75f : (value > 1.5f ? 1.5f : value);
    }
}
