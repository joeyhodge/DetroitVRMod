#include "StereoCullingVolume.hpp"

#include <algorithm>
#include <cmath>
#include <glm/gtc/type_ptr.hpp>

namespace detroitvr::stereo {
namespace {
bool finite(Vector3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
constexpr double kMargin = 1e-5;
}
bool StereoCullingVolume::prepare(const std::array<Matrix4,2>& matrices) noexcept {
    m_ready = false;
    decltype(m_planes) planes{};
    for (size_t eye{}; eye<2; ++eye) {
        const auto& m=matrices[eye];
        if (!finite_matrix(m) || std::abs(glm::determinant(glm::make_mat4(m.data()))) < 1e-12f) return false;
        for (size_t p{}; p<6; ++p) {
            auto& out=planes[eye][p];
            for (size_t c{}; c<4; ++c) {
                if (p<4) out.p[c]=double(m[c*4+3])+(p%2 ? -1.0 : 1.0)*m[c*4+p/2];
                else out.p[c]=p==4 ? double(m[c*4+2]) : double(m[c*4+3])-m[c*4+2];
            }
            const double length=std::hypot(out.p[0],out.p[1],out.p[2]);
            if (length==0) {
                // Reverse-Z infinite-far projections have a constant positive
                // plane. Do not normalize zero or invent a finite far distance.
                if (out.p[3]<0) return false;
                continue;
            }
            for (auto& v:out.p) { v/=length; if (!std::isfinite(v)) return false; }
            out.active=true;
        }
    }
    m_planes=planes; m_ready=true;
    return true;
}
bool StereoCullingVolume::visible_aabb(Vector3 low,Vector3 high) const noexcept {
    if (!m_ready || !finite(low) || !finite(high) || low.x>high.x || low.y>high.y || low.z>high.z) return true;
    for (const auto& eye:m_planes) {
        bool outside=false;
        for (const auto& plane:eye) {
            const auto& p=plane.p;
            const double maximum=p[0]*(p[0]>=0?high.x:low.x)+p[1]*(p[1]>=0?high.y:low.y)+p[2]*(p[2]>=0?high.z:low.z)+p[3];
            if (plane.active && maximum < -kMargin) { outside=true; break; }
        }
        if (!outside) return true;
    }
    return false;
}
bool StereoCullingVolume::visible_sphere(Vector3 center,float radius) const noexcept {
    if (!m_ready || !finite(center) || !std::isfinite(radius) || radius<0) return true;
    for (const auto& eye:m_planes) {
        bool outside=false;
        for (const auto& plane:eye) {
            const auto& p=plane.p;
            const double distance=p[0]*center.x+p[1]*center.y+p[2]*center.z+p[3];
            if (plane.active && distance < -double(radius)-kMargin) { outside=true; break; }
        }
        if (!outside) return true;
    }
    return false;
}
} // namespace detroitvr::stereo
