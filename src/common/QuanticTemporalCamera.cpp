#include "QuanticTemporalCamera.hpp"

#include <cmath>
#include <cstring>
#include <glm/gtc/type_ptr.hpp>

namespace detroitvr::stereo {
namespace {
bool invertible(const Matrix4& value) {
    if (!finite_matrix(value)) return false;
    const float d=glm::determinant(glm::make_mat4(value.data()));
    return std::isfinite(d) && std::abs(d)>1e-12f;
}
bool crop_valid(const Matrix4& value) {
    if (!finite_matrix(value)) return false;
    const auto m=glm::make_mat4(value.data());
    // Perspective divide is performed by the shader AFTER this transform.
    // Permit a flipped Y axis, but no depth remap, shear or projective crop.
    if (m[2][2]!=1 || m[3][3]!=1 || m[0][0]==0 || m[1][1]==0) return false;
    for (int c=0;c<4;++c) for (int r=0;r<4;++r)
        if (!(c==r || (c==3 && r<2)) && m[c][r]!=0) return false;
    for (int r=0;r<2;++r)
        if (m[3][r]-std::abs(m[r][r]) < -0.00001f ||
            m[3][r]+std::abs(m[r][r]) > 1.00001f) return false;
    return true;
}
Matrix4 save(const glm::mat4& m) {
    Matrix4 result; std::memcpy(result.data(),glm::value_ptr(m),sizeof(result)); return result;
}
}

bool prepare_quantic_temporal_matrices(const Matrix4& current, const Matrix4& previous,
    const Matrix4& earlier, const Matrix4& crop, QuanticTemporalMatrices& output) noexcept {
    if (!invertible(current) || !invertible(previous) || !invertible(earlier) || !crop_valid(crop)) return false;
    const auto inverse=glm::inverse(glm::make_mat4(current.data()));
    const auto cropped=glm::make_mat4(crop.data());
    QuanticTemporalMatrices candidate{
        save(cropped*(glm::make_mat4(previous.data())*inverse)),
        save(cropped*(glm::make_mat4(earlier.data())*inverse))};
    if (!finite_matrix(candidate.previous) || !finite_matrix(candidate.previous_previous)) return false;
    output=candidate; return true;
}

bool prepare_quantic_taa_constants(std::span<const std::byte> source, const Matrix4& current,
    const Matrix4& previous, const Matrix4& earlier, const Matrix4& crop, std::vector<std::byte>& output) {
    if (source.size()!=kQuanticTaaConstantsSize) return false;
    QuanticTemporalMatrices matrices;
    if (!prepare_quantic_temporal_matrices(current,previous,earlier,crop,matrices)) return false;
    std::vector<std::byte> candidate(source.begin(),source.end());
    std::memcpy(candidate.data(),matrices.previous.data(),64);
    std::memcpy(candidate.data()+64,matrices.previous_previous.data(),64);
    output=std::move(candidate); return true;
}
} // namespace detroitvr::stereo
