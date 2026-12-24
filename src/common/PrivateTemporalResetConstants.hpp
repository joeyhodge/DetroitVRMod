#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>

namespace detroitvr {

struct PrivateTemporalResetExtent {
    uint32_t width{}, height{};
    bool operator==(const PrivateTemporalResetExtent&) const = default;
};

// Actual mip-zero view dimensions, not requested allocation sizes or the
// previous-image descriptors. Formats/aspects/usages/samplers remain the
// resource adapter's responsibility. Dimensions and dispatch limits are mandatory.
struct PrivateTemporalResetDimensions {
    PrivateTemporalResetExtent color, depth, motion, luminance, flags; // b1/3/4/5/6
    PrivateTemporalResetExtent color_output, depth_output, speed_output, contours_output; // b16..19
    std::array<uint32_t, 3> groups{};
    std::array<uint32_t, 3> max_groups{65535, 65535, 65535}; // Vulkan minimum limits
};

enum class PrivateTemporalResetCoverage { FullImages, ViewportOnly };
enum class PrivateTemporalResetConstantsError {
    None, Size, Dimensions, Luminance, Scale, Viewport, Crop,
    Exposure, ContourThreshold, Dispatch, IncompleteImages,
};

struct PrivateTemporalResetConstantsValidation {
    PrivateTemporalResetConstantsError error{PrivateTemporalResetConstantsError::Size};
    uint32_t x{}, y{}, width{}, height{};
    float contour_threshold{}, min_exposure{};
    bool covers_full_outputs{};
    explicit operator bool() const noexcept { return error == PrivateTemporalResetConstantsError::None; }
};

// Bounds/ABI admission for the OWNED PrivateTemporalReset shader only. It does
// not admit the original TAA shader, native camera/culling, image contents,
// GPU visibility, descriptor versions or a submitted-image lineage receipt.
//
// Read the correlated immutable native upload, not a reconstructed/zero-filled
// b52. Exact ABI: sizes at 272/288, viewport 304, clamp 320, crop rectangle 336,
// contour threshold 416, minimum exposure 420, upsample factors 440/444.
// Matrices, blends, jitter, prior exposure and debug fields are reset-dead.
// Do not reject their arbitrary bits (or pretend they initialize histories).
//
// Tails ARE permitted: the owned shader clamps padded input fetches and all
// 64 workgroup invocations publish shared contours and reach a workgroup barrier
// before the write guard. No subgroup feature or lane assignment is used. This is
// not a claim that padded original-TAA invocations were safe or equivalent.
// FullImages is the default so a valid cropped write cannot certify unwritten
// image regions. ViewportOnly must never be promoted to whole-image evidence.
inline PrivateTemporalResetConstantsValidation validate_private_temporal_reset_constants(
    std::span<const std::byte> source, const PrivateTemporalResetDimensions& d,
    PrivateTemporalResetCoverage coverage = PrivateTemporalResetCoverage::FullImages) noexcept {
    using Error = PrivateTemporalResetConstantsError;
    using Result = PrivateTemporalResetConstantsValidation;
    static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);
    if (source.size() != 496) return {Error::Size};

    // Texel centers (integer + 0.5) remain exactly representable in binary32.
    // This is far above ordinary device image limits, which the caller also
    // validates against the actual device. No signed/float coordinate wrap.
    constexpr uint32_t max_dimension = 1u << 23;
    const auto valid_extent = [](PrivateTemporalResetExtent e) {
        return e.width && e.height && e.width <= max_dimension && e.height <= max_dimension;
    };
    for (const auto e : {d.color, d.depth, d.motion, d.flags,
            d.color_output, d.depth_output, d.speed_output, d.contours_output})
        if (!valid_extent(e)) return {Error::Dimensions};
    if (d.luminance != PrivateTemporalResetExtent{1, 1}) return {Error::Luminance};
    if (d.color != d.depth || d.motion != d.depth || d.flags != d.depth) return {Error::Dimensions};

    const auto load = [&]<class T>(size_t offset) {
        T value{};
        std::memcpy(&value, source.data() + offset, sizeof(value));
        return value;
    };
    const auto render = load.template operator()<std::array<float, 4>>(272);
    const auto texture = load.template operator()<std::array<float, 4>>(288);
    const std::array<float, 4> expected{
        static_cast<float>(d.depth.width), static_cast<float>(d.depth.height),
        1.0f / static_cast<float>(d.depth.width), 1.0f / static_cast<float>(d.depth.height)};
    for (size_t n{}; n != 4; ++n)
        if (!std::isfinite(render[n]) || !std::isfinite(texture[n]) ||
            render[n] != expected[n] || texture[n] != expected[n]) return {Error::Scale};
    if (load.template operator()<float>(440) != 1.0f ||
        load.template operator()<float>(444) != 1.0f) return {Error::Scale};

    const auto viewport = load.template operator()<std::array<int32_t, 4>>(304);
    if (viewport[0] < 0 || viewport[1] < 0 || viewport[2] <= 0 || viewport[3] <= 0 ||
        ((viewport[0] | viewport[1]) & 1)) return {Error::Viewport};
    const auto x = static_cast<uint32_t>(viewport[0]), y = static_cast<uint32_t>(viewport[1]);
    const auto w = static_cast<uint32_t>(viewport[2]), h = static_cast<uint32_t>(viewport[3]);
    const uint64_t right = uint64_t{x} + w, bottom = uint64_t{y} + h;
    const auto fits = [&](PrivateTemporalResetExtent e) { return right <= e.width && bottom <= e.height; };
    if (!fits(d.depth) || !fits(d.color_output) || !fits(d.depth_output) || !fits(d.speed_output))
        return {Error::Viewport};
    // For odd extents the last even pixel still writes a half-resolution texel.
    const auto half_right = (right + 1) / 2, half_bottom = (bottom + 1) / 2;
    if (half_right > d.contours_output.width || half_bottom > d.contours_output.height) return {Error::Viewport};

    const auto upper = load.template operator()<std::array<int32_t, 2>>(320);
    const auto crop = load.template operator()<std::array<float, 4>>(336);
    if (upper[0] != static_cast<int32_t>(right - 1) || upper[1] != static_cast<int32_t>(bottom - 1))
        return {Error::Crop};
    const std::array<float, 4> expected_crop{
        static_cast<float>(x), static_cast<float>(y), static_cast<float>(right), static_cast<float>(bottom)};
    for (size_t n{}; n != 4; ++n)
        if (!std::isfinite(crop[n]) || crop[n] != expected_crop[n]) return {Error::Crop};

    const auto exposure = load.template operator()<float>(420);
    if (!std::isfinite(exposure) || exposure <= 0.0f) return {Error::Exposure};
    const auto threshold = load.template operator()<float>(416);
    // Native converts threshold*length(diagonal) to int32. INT_MAX rounds up
    // when represented as float; require strictly below that exclusive bound.
    if (!std::isfinite(threshold) || threshold <= 0.0f ||
        !(threshold * 1.4142135623730951f < 2147483648.0f)) return {Error::ContourThreshold};

    const std::array<uint32_t, 3> expected_groups{(w + 7) / 8, (h + 7) / 8, 1};
    if (d.groups != expected_groups) return {Error::Dispatch};
    for (size_t n{}; n != 3; ++n)
        if (!d.max_groups[n] || d.groups[n] > d.max_groups[n]) return {Error::Dispatch};

    const bool full = !x && !y && w == d.depth.width && h == d.depth.height &&
        d.color_output == d.depth && d.depth_output == d.depth && d.speed_output == d.depth &&
        d.contours_output == PrivateTemporalResetExtent{static_cast<uint32_t>(half_right), static_cast<uint32_t>(half_bottom)};
    if (coverage == PrivateTemporalResetCoverage::FullImages && !full) return {Error::IncompleteImages};
    if (coverage != PrivateTemporalResetCoverage::FullImages && coverage != PrivateTemporalResetCoverage::ViewportOnly)
        return {Error::IncompleteImages};
    return Result{Error::None, x, y, w, h, threshold, exposure, full};
}

} // namespace detroitvr
