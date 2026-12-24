#pragma once

#include <array>
#include <cstdint>

namespace detroitvr::ui {

struct AngularBounds {
    float left_tangent{};
    float right_tangent{};
    float down_tangent{};
    float up_tangent{};
};

struct PixelRect {
    uint32_t x{};
    uint32_t y{};
    uint32_t width{};
    uint32_t height{};
};

struct QuadEye {
    // Column-major rigid transform from a centered quad's local plane (z=0)
    // into this eye's space. The eye looks along -Z. Tangents are positive.
    std::array<float, 16> quad_to_eye{};
    AngularBounds bounds;
};

// Largest width <= requested_width for which all corners fit both eyes.
// Height is width/aspect. Invalid or behind-eye placement returns zero.
float fit_stereo_quad_width(float requested_width, float aspect,
    float safe_fraction, const std::array<QuadEye, 2>& eyes) noexcept;

float fit_head_locked_width(
    float requested_width,
    float distance,
    float aspect,
    float safe_fraction,
    const AngularBounds& bounds) noexcept;

PixelRect aspect_fit_rect(
    uint32_t source_width,
    uint32_t source_height,
    uint32_t destination_width,
    uint32_t destination_height) noexcept;

} // namespace detroitvr::ui
