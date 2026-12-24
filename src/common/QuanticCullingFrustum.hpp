#pragma once

#include "StereoCameraMath.hpp"

namespace detroitvr::stereo {

// Pinned 5FCD40 -> 5FB530 payload, 0xF0 bytes. Native planes face OUTWARD;
// points inside have dot(plane, point) <= 0. This is not StereoCullingVolume's
// inward-plane layout. Near/far are native CPU culling distances, not inferred
// from the depth row (which may encode infinite-far reverse Z).
struct QuanticCullingFrustum {
    std::array<float,60> values{};
};

// Pure payload preparation. Does not update the game's portal lists, visibility
// caches or culling structures. The native 5FDC00 plane-intersection route can
// consume asymmetric planes; do NOT use the symmetric cached-extents shortcut
// 5FBB80 for an OpenXR asymmetric/union frustum.
bool prepare_quantic_culling_frustum(const Matrix4& projection, const Matrix4& inverse_view,
    float native_near, float native_far, QuanticCullingFrustum& output) noexcept;

} // namespace detroitvr::stereo
