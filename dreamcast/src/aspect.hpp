// Continuous viewport geometry: no list of aspect ratios and no 4:3/4:1 cap.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace dreamcast::aspect {
inline float valid(float factor) { return std::isfinite(factor) && factor > 0 ? factor : 1.0f; }
inline float factor(float ratio) { return valid(ratio * 0.75f); }
inline float ui_scale(float factor) { return std::min(valid(factor), 1.0f); }
inline uint32_t extent(double pixels, uint32_t limit) {
    return static_cast<uint32_t>(std::clamp(std::isnan(pixels) ? 1.0 : std::round(pixels), 1.0, double(std::max(limit, 1u))));
}
}  // namespace dreamcast::aspect
