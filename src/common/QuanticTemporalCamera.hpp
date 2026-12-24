#pragma once

#include "StereoCameraMath.hpp"

#include <cstddef>
#include <span>
#include <vector>

namespace detroitvr::stereo {

inline constexpr size_t kQuanticTaaConstantsSize = 496;

// Original 33E240 builds historyVP * inverse(currentVP). The upload loop
// 33F0DE..33F2EA then left-multiplies the native cropped-UV transform. These
// are not S_PASS matrices and must not contain the opposite eye's history.
struct QuanticTemporalMatrices {
    Matrix4 previous{}, previous_previous{};
};
bool prepare_quantic_temporal_matrices(const Matrix4& current_view_projection,
    const Matrix4& previous_view_projection, const Matrix4& earlier_view_projection,
    const Matrix4& cropped_uv, QuanticTemporalMatrices& output) noexcept;

// Exactly the captured mono TAA ABI, active record 0. Inactive record 1 and
// ALL remaining native constants stay byte-identical. This does not initialize
// history images, resolve jitter/crop ownership, or authorize a live dispatch.
bool prepare_quantic_taa_constants(std::span<const std::byte> source,
    const Matrix4& current_view_projection, const Matrix4& previous_view_projection,
    const Matrix4& earlier_view_projection, const Matrix4& cropped_uv,
    std::vector<std::byte>& output);

} // namespace detroitvr::stereo
