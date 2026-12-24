#include "NativeCullingScratch.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <glm/gtc/type_ptr.hpp>

namespace detroitvr {
namespace {

using stereo::Matrix4;
template<class T, class Buffer> T read(const Buffer& b, size_t offset) noexcept {
    T value;
    std::memcpy(&value, b.data() + offset, sizeof(value));
    return value;
}
template<class Buffer, class T> void write(Buffer& b, size_t offset, const T& value) noexcept {
    std::memcpy(b.data() + offset, &value, sizeof(value));
}
bool close(float a, float b) noexcept {
    return std::isfinite(a) && std::isfinite(b) &&
        std::abs(a-b) <= 0.00003f + 0.000003f * std::max(std::abs(a), std::abs(b));
}
template<size_t N> bool close(const std::array<float,N>& a, const std::array<float,N>& b) noexcept {
    for (size_t i{}; i<N; ++i) if (!close(a[i], b[i])) return false;
    return true;
}
Matrix4 save(const glm::mat4& m) noexcept {
    Matrix4 value;
    std::memcpy(value.data(), glm::value_ptr(m), sizeof(value));
    return value;
}
bool proper_pose(const Matrix4& m) noexcept {
    return stereo::rigid_view_matrix(m) && std::abs(glm::determinant(glm::make_mat4(m.data()))-1) < 0.0003f;
}
bool perspective(const Matrix4& p) noexcept {
    return stereo::finite_matrix(p) && p[0]!=0 && p[5]!=0 && p[14]!=0 && p[11]==-1 &&
        p[1]==0 && p[2]==0 && p[3]==0 && p[4]==0 && p[6]==0 && p[7]==0 &&
        p[12]==0 && p[13]==0 && p[15]==0;
}
bool coherent(const stereo::PrivateEyeCamera& eye) noexcept {
    if (!proper_pose(eye.view) || !proper_pose(eye.inverse_view) ||
        !perspective(eye.projection) || !perspective(eye.unjittered_projection)) return false;
    const auto v=glm::make_mat4(eye.view.data()), world=glm::make_mat4(eye.inverse_view.data());
    const auto p=glm::make_mat4(eye.projection.data()), u=glm::make_mat4(eye.unjittered_projection.data());
    // Compare the inverse values directly. Multiplying float VP by its inverse
    // into an absolute identity residual loses precision at real world scales
    // (even a correct 100-units/m camera can exceed that residual threshold).
    // Keep the existing element-wise tolerances; do not relax frustum checks.
    return close(save(glm::inverse(v)),eye.inverse_view) && close(save(glm::inverse(world)),eye.view) &&
        close(save(p*v),eye.view_projection) && close(save(u*v),eye.unjittered_view_projection) &&
        close(save(glm::inverse(p*v)),eye.inverse_view_projection);
}
bool envelope(const stereo::PrivateEyeCamera& eye, float& aspect, float& fov) noexcept {
    float x{},y{};
    for (const auto* p : {&eye.projection,&eye.unjittered_projection}) {
        for (float edge : {-1.0f,1.0f}) {
            x=std::max(x,std::abs((edge+(*p)[8])/(*p)[0]));
            y=std::max(y,std::abs((edge+(*p)[9])/(*p)[5]));
        }
    }
    if (!std::isfinite(x) || !std::isfinite(y) || x<0.00001f || y<0.00001f || x>100 || y>100) return false;
    // Both actual projections, including jitter, must fit after native float
    // sin/tan/atan roundoff. No eye-union pose or guessed symmetric runtime FOV.
    x=std::nextafter(x*1.0001f, std::numeric_limits<float>::infinity());
    y=std::nextafter(y*1.0001f, std::numeric_limits<float>::infinity());
    aspect=x/y;
    fov=2*std::atan(y);
    return std::isfinite(aspect) && aspect>0 && std::isfinite(fov) && fov>0 && fov<3.13f;
}
bool output_byte(size_t offset) noexcept {
    constexpr std::array<std::array<size_t,2>,8> ranges{{
        {0x19c,0x1a8},{0x1ac,0x1b4},{0x1e4,0x1e8},{0x300,0x3c0},
        {0x3d8,0x3d9},{0x3dc,0x3e4},{0x410,0x450},{0x470,0x560}}};
    return std::any_of(ranges.begin(),ranges.end(),[&](auto r){return r[0]<=offset && offset<r[1];});
}
bool frustum_matches(const stereo::QuanticCullingFrustum& actual, const Matrix4& p,
    const Matrix4& world, float near, float far) noexcept {
    stereo::QuanticCullingFrustum expected;
    return actual.values[56]==near && actual.values[57]==far &&
        stereo::prepare_quantic_culling_frustum(p,world,near,far,expected) && close(expected.values,actual.values);
}
bool contains_eye(const Matrix4& native_p, const stereo::PrivateEyeCamera& eye) noexcept {
    // Native culling uses its own near/far. Check XY ray coverage independently
    // of those ranges, in camera space to avoid far-distance cancellation.
    if (!perspective(native_p)) return false;
    for (const auto* eye_p : {&eye.projection,&eye.unjittered_projection}) {
        for (float x : {-1.0f,1.0f}) for (float y : {-1.0f,1.0f}) {
            const auto nx=native_p[0]*(x+(*eye_p)[8])/(*eye_p)[0]-native_p[8];
            const auto ny=native_p[5]*(y+(*eye_p)[9])/(*eye_p)[5]-native_p[9];
            if (!std::isfinite(nx) || !std::isfinite(ny) || std::abs(nx)>1 || std::abs(ny)>1) return false;
        }
    }
    return true;
}
} // namespace

bool NativeCullingScratch::reset() noexcept {
    if (m_state==State::AwaitingMath) return false;
    m_data={}; m_input={}; m_eye={}; m_result={};
    m_aspect=m_fov=m_near=m_far=m_component_far=0;
    m_state=State::Empty;
    return true;
}

bool NativeCullingScratch::prepare(std::span<const std::byte> component, std::span<const std::byte> settings,
    const stereo::PrivateEyeCamera& eye, std::optional<float> far_override) noexcept {
    if (!reset()) return false;
    m_state=State::Rejected;
    if (component.size()!=component_size || settings.size()!=settings_size ||
        std::to_integer<uint8_t>(component[0x192])>1 || component[0x450]!=std::byte{} ||
        settings[0x83]!=std::byte{} ||
        !coherent(eye) || !envelope(eye,m_aspect,m_fov)) return false;
    m_near=component[0x192]==std::byte{1} ? read<float>(component,0x194) : 0.1f;
    m_far=component[0x192]==std::byte{1} ? read<float>(component,0x198) : 10000.0f;
    m_component_far=far_override.value_or(m_far);
    if (!std::isfinite(m_near) || !std::isfinite(m_far) || !std::isfinite(m_component_far) ||
        m_near<=0 || m_far<=m_near || m_component_far<=m_near) return false;
    std::copy(component.begin(),component.end(),m_data.component.begin());
    std::copy(settings.begin(),settings.end(),m_data.settings.begin());
    write(m_data.component,0x148,reinterpret_cast<uintptr_t>(m_data.reference.data()));
    write(m_data.reference,0,uint32_t{1<<21});
    write(m_data.reference,0x30,reinterpret_cast<uintptr_t>(m_data.node.data()));
    write(m_data.node,0x120,uint32_t{2});
    write(m_data.node,0x80,eye.inverse_view);
    // The effective GPU eye world already includes the authored lens basis.
    // Normalize ONLY this private culling projection to the angular envelope;
    // authored lens shifts, crop and projection offsets must not apply twice.
    for (auto offset : {0x1f0,0x1f4,0x1f8,0x1fc,0x3ec,0x3f0}) write(m_data.component,offset,0.0f);
    write(m_data.component,0x1a8,1.0f);
    m_input=m_data;
    m_eye=eye;
    m_state=State::Prepared;
    return true;
}

bool NativeCullingScratch::begin(uint64_t original_unused_first, Call& output) noexcept {
    if (m_state!=State::Prepared) return false;
    output={original_unused_first,reinterpret_cast<uintptr_t>(m_data.settings.data()),
        reinterpret_cast<uintptr_t>(m_data.component.data()),reinterpret_cast<uintptr_t>(&m_data.primary),
        m_aspect,m_fov,0,0};
    m_state=State::AwaitingMath;
    return true;
}

bool NativeCullingScratch::complete() noexcept {
    if (m_state!=State::AwaitingMath) return false;
    m_state=State::Rejected;
    if (m_data.settings!=m_input.settings || m_data.reference!=m_input.reference || m_data.node!=m_input.node) return false;
    for (size_t i{}; i<component_size; ++i)
        if (!output_byte(i) && m_data.component[i]!=m_input.component[i]) return false;
    Result result{read<Matrix4>(m_data.component,0x340),read<Matrix4>(m_data.component,0x300),
        read<Matrix4>(m_data.component,0x410),read<stereo::QuanticCullingFrustum>(m_data.component,0x470),
        m_data.primary,m_aspect,m_fov};
    constexpr std::array<std::array<size_t,2>,7> float_outputs{{
        {0x19c,0x1a8},{0x1ac,0x1b4},{0x1e4,0x1e8},{0x300,0x3c0},
        {0x3dc,0x3e4},{0x410,0x450},{0x470,0x560}}};
    for (auto range : float_outputs) for (auto offset=range[0]; offset<range[1]; offset+=4)
        if (!std::isfinite(read<float>(m_data.component,offset))) return false;
    if (!close(result.view,m_eye.view) || !proper_pose(result.view) ||
        !contains_eye(result.projection,m_eye) || !contains_eye(result.alternate_projection,m_eye) ||
        !frustum_matches(result.component_frustum,result.projection,m_eye.inverse_view,m_near,m_component_far) ||
        !frustum_matches(result.primary_frustum,result.alternate_projection,m_eye.inverse_view,m_near,m_far) ||
        !close(read<float>(m_data.component,0x19c),m_fov) ||
        !close(read<float>(m_data.component,0x1a4),m_aspect) || m_data.component[0x3d8]!=std::byte{}) return false;
    m_result=result;
    m_state=State::Validated;
    return true;
}

bool NativeCullingScratch::matches_primary_publication(const stereo::Matrix4& view, const stereo::Matrix4& projection,
    const stereo::QuanticCullingFrustum& primary, const stereo::QuanticCullingFrustum& component) const noexcept {
    return m_state==State::Validated &&
        std::memcmp(view.data(),m_result.view.data(),sizeof(view))==0 &&
        std::memcmp(projection.data(),m_result.projection.data(),sizeof(projection))==0 &&
        std::memcmp(primary.values.data(),m_result.primary_frustum.values.data(),sizeof(primary.values))==0 &&
        std::memcmp(component.values.data(),m_result.component_frustum.values.data(),sizeof(component.values))==0;
}

static_assert(sizeof(uintptr_t)==8 && sizeof(stereo::Matrix4)==64 && sizeof(stereo::QuanticCullingFrustum)==0xf0);
} // namespace detroitvr
