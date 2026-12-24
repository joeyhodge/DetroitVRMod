#pragma once

#include "StereoCameraMath.hpp"

namespace detroitvr::stereo {

// Vulkan clip volume: -w <= x,y <= w and 0 <= z <= w. This is a
// UNION of two frusta, not twelve intersected planes or averaged FOVs.
// Value-only: the native culling dispatcher must explicitly use this volume.
class StereoCullingVolume {
public:
    bool prepare(const std::array<Matrix4,2>& eye_view_projections) noexcept;
    bool visible_aabb(Vector3 minimum, Vector3 maximum) const noexcept;
    bool visible_sphere(Vector3 center, float radius) const noexcept;
    bool ready() const noexcept { return m_ready; }
    void reset() noexcept { m_ready = false; }
private:
    struct Plane { std::array<double,4> p{}; bool active{}; };
    std::array<std::array<Plane,6>,2> m_planes{};
    bool m_ready{};
};

} // namespace detroitvr::stereo
