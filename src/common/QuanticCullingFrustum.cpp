#include "QuanticCullingFrustum.hpp"

#include <cmath>
#include <glm/gtc/type_ptr.hpp>

namespace detroitvr::stereo {

bool prepare_quantic_culling_frustum(const Matrix4& projection, const Matrix4& inverse_view,
    float near_distance, float far_distance, QuanticCullingFrustum& output) noexcept {
    if (!finite_matrix(projection) || !rigid_view_matrix(inverse_view) ||
        !std::isfinite(near_distance) || !std::isfinite(far_distance) || near_distance<=0 || far_distance<=near_distance) return false;
    const auto p=glm::make_mat4(projection.data()),world=glm::make_mat4(inverse_view.data());
    // Only the verified right-handed perspective family, including off-center
    // and Y-flipped projections. Orthographic/oblique/reflective cameras reject.
    if (p[0][0]==0 || p[1][1]==0 || p[2][3]!=-1 || p[3][3]!=0 ||
        p[0][1]!=0 || p[1][0]!=0 || p[0][2]!=0 || p[1][2]!=0 ||
        p[0][3]!=0 || p[1][3]!=0 || p[3][0]!=0 || p[3][1]!=0 ||
        !std::isfinite(glm::determinant(p)) || std::abs(glm::determinant(p))<1e-12f ||
        std::abs(glm::determinant(world)-1)>0.0003f) return false;
    QuanticCullingFrustum result;
    const auto put=[&](size_t vector,glm::vec4 value) {
        for(size_t i{};i<4;++i) result.values[vector*4+i]=value[static_cast<int>(i)];
    };
    const auto row=[&](int r) { return glm::vec4{p[0][r],p[1][r],p[2][r],p[3][r]}; };
    glm::vec4 planes[6]{{0,0,1,near_distance},{0,0,-1,-far_distance},
        -(row(3)+row(0)),-(row(3)-row(0)),-(row(3)-row(1)),-(row(3)+row(1))};
    const glm::mat3 rotation{world}; const glm::vec3 position{world[3]};
    for(size_t i{};i<6;++i) {
        const auto length=glm::length(glm::vec3{planes[i]});
        if(!std::isfinite(length) || length<=0) return false;
        planes[i]/=length;
        auto normal=rotation*glm::vec3{planes[i]};
        put(i,{normal,planes[i].w-glm::dot(normal,position)});
    }
    put(6,world[3]);
    put(7,world*glm::vec4{-1,0,0,0});
    put(8,world*glm::vec4{0,1,0,0});
    put(9,world*glm::vec4{0,0,-1,0});
    const size_t directions[]{4,5,2,3};
    for(size_t i{};i<4;++i) put(10+i,world*glm::vec4{glm::vec3{planes[directions[i]]},0});
    result.values[56]=near_distance;result.values[57]=far_distance;
    result.values[58]=near_distance*(1-p[2][0])/p[0][0];
    result.values[59]=near_distance*(1+p[2][1])/p[1][1];
    for(auto value:result.values) if(!std::isfinite(value)) return false;
    output=result;
    return true;
}

} // namespace detroitvr::stereo
