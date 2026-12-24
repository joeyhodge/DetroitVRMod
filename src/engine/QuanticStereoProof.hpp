#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cmath>

namespace detroitvr {

inline bool valid_quantic_eye_matrix_pair(
    const std::array<float, 16>& left,
    const std::array<float, 16>& right,
    float* maximum_difference = nullptr) noexcept {
    float difference{};
    for (std::size_t index{}; index < left.size(); ++index) {
        if (!std::isfinite(left[index]) || !std::isfinite(right[index]) ||
            std::abs(left[index]) > 1000000.0f ||
            std::abs(right[index]) > 1000000.0f) {
            return false;
        }
        difference = std::max(
            difference, std::abs(left[index] - right[index]));
    }
    if (maximum_difference != nullptr) {
        *maximum_difference = difference;
    }
    return difference > 0.00001f;
}

} // namespace detroitvr
