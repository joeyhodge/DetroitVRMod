#include "common/UiQuadLayout.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace detroitvr::ui {

float fit_stereo_quad_width(float requested, float aspect, float safe,
    const std::array<QuadEye, 2>& eyes) noexcept {
    if (!std::isfinite(requested) || !std::isfinite(aspect) || !std::isfinite(safe) ||
        requested <= 0 || aspect <= 0 || safe <= 0 || safe > 1) return 0;
    double width = requested;
    for (const auto& eye : eyes) {
        const auto& m = eye.quad_to_eye;
        const auto& b = eye.bounds;
        for (float v : m) if (!std::isfinite(v)) return 0;
        for (float v : {b.left_tangent, b.right_tangent, b.down_tangent, b.up_tangent})
            if (!std::isfinite(v) || v <= 0) return 0;
        if (std::abs(m[3]) > 1e-5f || std::abs(m[7]) > 1e-5f ||
            std::abs(m[11]) > 1e-5f || std::abs(m[15] - 1) > 1e-5f) return 0;
        for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) {
            double dot{};
            for (int k = 0; k < 3; ++k) dot += double(m[i*4+k]) * m[j*4+k];
            if (std::abs(dot - (i == j ? 1.0 : 0.0)) > .002) return 0;
        }
        const double determinant = m[0]*(double(m[5])*m[10]-double(m[6])*m[9]) -
            m[4]*(double(m[1])*m[10]-double(m[2])*m[9]) +
            m[8]*(double(m[1])*m[6]-double(m[2])*m[5]);
        if (determinant < .998 || determinant > 1.002) return 0;
        // Each corner/clip-plane inequality is affine in width. Intersect
        // those intervals directly, including eye separation and tilt.
        const auto limit = [&](double a, double c) {
            if (c > 0) return false;
            if (a > 0) width = std::min(width, -c/a);
            return true;
        };
        for (int x : {-1, 1}) for (int y : {-1, 1}) {
            const double dx = .5*x*m[0] + .5*y*m[4]/aspect;
            const double dy = .5*x*m[1] + .5*y*m[5]/aspect;
            const double dz = .5*x*m[2] + .5*y*m[6]/aspect;
            const double l = double(b.left_tangent)*safe, r = double(b.right_tangent)*safe;
            const double d = double(b.down_tangent)*safe, u = double(b.up_tangent)*safe;
            if (!limit(dx+dz*r, m[12]+double(m[14])*r) ||
                !limit(-dx+dz*l, -m[12]+double(m[14])*l) ||
                !limit(dy+dz*u, m[13]+double(m[14])*u) ||
                !limit(-dy+dz*d, -m[13]+double(m[14])*d) ||
                !limit(dz, double(m[14])+1e-4)) return 0;
        }
    }
    if (!std::isfinite(width) || width <= 0) return 0;
    return std::nextafter(static_cast<float>(width), 0.0f);
}

float fit_head_locked_width(
    float requested_width,
    float distance,
    float aspect,
    float safe_fraction,
    const AngularBounds& bounds) noexcept {
    if (!std::isfinite(requested_width) ||
        !std::isfinite(distance) || !std::isfinite(aspect) ||
        !std::isfinite(safe_fraction) ||
        requested_width <= 0.0f || distance <= 0.0f ||
        aspect <= 0.0f || safe_fraction <= 0.0f ||
        bounds.left_tangent <= 0.0f ||
        bounds.right_tangent <= 0.0f ||
        bounds.down_tangent <= 0.0f ||
        bounds.up_tangent <= 0.0f) {
        return std::max(requested_width, 0.0f);
    }
    const auto safe_width = distance *
        (bounds.left_tangent + bounds.right_tangent) *
        safe_fraction;
    const auto safe_height = distance *
        (bounds.down_tangent + bounds.up_tangent) *
        safe_fraction;
    return std::max(
        0.0f,
        std::min(
            {requested_width, safe_width,
            safe_height * aspect}));
}

PixelRect aspect_fit_rect(
    uint32_t source_width,
    uint32_t source_height,
    uint32_t destination_width,
    uint32_t destination_height) noexcept {
    if (source_width == 0 || source_height == 0 ||
        destination_width == 0 || destination_height == 0) {
        return {};
    }

    uint32_t fitted_width{};
    uint32_t fitted_height{};
    const auto source_cross =
        static_cast<uint64_t>(source_width) *
        destination_height;
    const auto destination_cross =
        static_cast<uint64_t>(destination_width) *
        source_height;
    if (source_cross >= destination_cross) {
        fitted_width = destination_width;
        fitted_height = static_cast<uint32_t>(
            (static_cast<uint64_t>(source_height) *
                 destination_width +
                source_width / 2U) /
            source_width);
    } else {
        fitted_height = destination_height;
        fitted_width = static_cast<uint32_t>(
            (static_cast<uint64_t>(source_width) *
                 destination_height +
                source_height / 2U) /
            source_height);
    }
    fitted_width = std::min(fitted_width, destination_width);
    fitted_height = std::min(fitted_height, destination_height);
    return PixelRect{
        (destination_width - fitted_width) / 2U,
        (destination_height - fitted_height) / 2U,
        fitted_width,
        fitted_height,
    };
}

} // namespace detroitvr::ui
