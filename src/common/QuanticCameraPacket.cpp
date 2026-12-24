#include "QuanticCameraPacket.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <cstring>
#include <glm/gtc/type_ptr.hpp>
#include <glm/mat4x4.hpp>

namespace detroitvr::stereo {
namespace {
glm::mat4 matrix(std::span<const std::byte> bytes, std::size_t at) noexcept {
    Matrix4 value{};
    std::memcpy(value.data(), bytes.data() + at, sizeof(value));
    return glm::make_mat4(value.data());
}

Matrix4 save(const glm::mat4& value) noexcept {
    Matrix4 result{};
    std::memcpy(result.data(), glm::value_ptr(value), sizeof(result));
    return result;
}

bool near(const glm::mat4& a, const glm::mat4& b) noexcept {
    for (int c{}; c < 4; ++c) {
        for (int r{}; r < 4; ++r) {
            if (!std::isfinite(a[c][r]) || !std::isfinite(b[c][r]) ||
                std::abs(a[c][r] - b[c][r]) > 0.0002f) return false;
        }
    }
    return true;
}

// A translated view-projection and its float inverse can cancel terms
// thousands of times larger than the expected identity entry. Bound each
// dot product separately; never relax the source or viewport comparisons.
bool inverse_pair(const glm::mat4& vp,const glm::mat4& inverse) noexcept {
    if(near(vp*inverse,glm::mat4{1})) return true;
    for(int c=0;c<4;++c) for(int r=0;r<4;++r) {
        double sum{},scale{};
        for(int k=0;k<4;++k) {
            const double term=double(vp[k][r])*inverse[c][k];
            sum+=term;
            scale+=std::abs(term);
        }
        const double bound=std::clamp(4.0*std::numeric_limits<float>::epsilon()*scale,0.0002,0.001);
        if(!std::isfinite(sum) || std::abs(sum-(r==c ? 1.0 : 0.0))>bound) return false;
    }
    return true;
}

bool projection_valid(QuanticPacketProjection value) noexcept {
    return value == QuanticPacketProjection::Unjittered || value == QuanticPacketProjection::Jittered;
}

bool view_valid(const glm::mat4& value) noexcept {
    return rigid_view_matrix(save(value)) && std::abs(glm::determinant(value) - 1.0f) < 0.0002f;
}

bool decode_authored(const glm::mat4& view, const glm::mat4& projection,
                     const glm::mat4& jittered, AuthoredCamera& output) noexcept {
    if (!view_valid(view) || !std::isfinite(jittered[2][3]) || std::abs(jittered[2][3]) < 0.9f)
        return false;
    AuthoredCamera candidate{save(view), save(projection),
        {(jittered[2][0] - projection[2][0]) / jittered[2][3],
         (jittered[2][1] - projection[2][1]) / jittered[2][3]}};
    auto expected = projection;
    for (int c{}; c < 4; ++c) {
        expected[c][0] += candidate.jitter_ndc[0] * projection[c][3];
        expected[c][1] += candidate.jitter_ndc[1] * projection[c][3];
    }
    PrivateCameraFamily checked{};
    const auto identity = save(glm::mat4{1});
    if (!near(expected, jittered) || !prepare_private_camera_family(candidate, {identity, identity}, {},
            checked, CameraProjectionPolicy::PreserveAuthored)) return false;
    output = candidate;
    return true;
}
} // namespace

QuanticPacketResult decode_quantic_renderer_sources(const std::array<Matrix4,6>& sources,
    uint32_t cpu_frame, QuanticPacketSource& output) noexcept {
    QuanticPacketSource candidate{}; candidate.cpu_frame=cpu_frame;
    const auto at=[&](size_t index) {return glm::make_mat4(sources[index].data());};
    if (!decode_authored(at(4),at(0),at(1),candidate.current) ||
        !decode_authored(at(5),at(2),at(3),candidate.previous)) return QuanticPacketResult::Inconsistent;
    output=candidate;
    return QuanticPacketResult::Matched;
}

QuanticPacketResult decode_quantic_packet_source(
    std::span<const std::byte> packet, QuanticPacketSource& output) noexcept {
    if (packet.size() != kQuanticCameraPacketSize) return QuanticPacketResult::InvalidExtent;
    if (packet[0x4B] != std::byte{0} && packet[0x4B] != std::byte{1})
        return QuanticPacketResult::Unsupported;
    if (!near(matrix(packet, 0x2D0), glm::mat4{0}) ||
        !near(matrix(packet, 0x3D0), glm::mat4{1})) return QuanticPacketResult::Unsupported;
    uint32_t frame{}; std::memcpy(&frame,packet.data()+0x28,4);
    std::array<Matrix4,6> sources{};
    constexpr size_t offsets[]{0x50,0x110,0x190,0x210,0x290,0x350};
    for (size_t i{};i<sources.size();++i) std::memcpy(sources[i].data(),packet.data()+offsets[i],64);
    return decode_quantic_renderer_sources(sources,frame,output);
}

bool same_quantic_packet_source(const QuanticPacketSource& a, const QuanticPacketSource& b) noexcept {
    const auto same = [](const AuthoredCamera& x, const AuthoredCamera& y) {
        return near(glm::make_mat4(x.view.data()), glm::make_mat4(y.view.data())) &&
            near(glm::make_mat4(x.projection.data()), glm::make_mat4(y.projection.data())) &&
            std::isfinite(x.jitter_ndc[0]) && std::isfinite(x.jitter_ndc[1]) &&
            std::isfinite(y.jitter_ndc[0]) && std::isfinite(y.jitter_ndc[1]) &&
            std::abs(x.jitter_ndc[0] - y.jitter_ndc[0]) <= 0.0002f &&
            std::abs(x.jitter_ndc[1] - y.jitter_ndc[1]) <= 0.0002f;
    };
    return a.cpu_frame == b.cpu_frame && same(a.current, b.current) && same(a.previous, b.previous);
}

QuanticPacketResult decode_quantic_camera_packet(
    std::span<const std::byte> packet, AuthoredCamera& output) noexcept {
    if (packet.size() != kQuanticCameraPacketSize) return QuanticPacketResult::InvalidExtent;
    if (packet[0x4B] != std::byte{0}) return QuanticPacketResult::Dirty;
    // The frozen walking proof is mono, with an identity post-projection
    // transform. Refuse stereo packets and other transforms until proven.
    if (!near(matrix(packet, 0x2D0), glm::mat4{0}) ||
        !near(matrix(packet, 0x3D0), glm::mat4{1})) return QuanticPacketResult::Unsupported;
    const auto view = matrix(packet, 0x290), previous = matrix(packet, 0x350);
    const auto p = matrix(packet, 0x50), jp = matrix(packet, 0x110);
    AuthoredCamera current{}, history{};
    if (!decode_authored(view, p, jp, current) ||
        !decode_authored(previous, matrix(packet, 0x190), matrix(packet, 0x210), history) ||
        !near(matrix(packet, 0x410), p * view) ||
        !near(matrix(packet, 0x610), jp * view) ||
        !near(matrix(packet, 0x490), matrix(packet, 0x190) * previous) ||
        !near(matrix(packet, 0x710), matrix(packet, 0x210) * previous) ||
        !near(view * matrix(packet, 0x510), glm::mat4{1}) ||
        !inverse_pair(matrix(packet, 0x410),matrix(packet, 0x590)) ||
        !inverse_pair(matrix(packet, 0x610),matrix(packet, 0x690)))
        return QuanticPacketResult::Inconsistent;
    output = current;
    return QuanticPacketResult::Matched;
}

QuanticPacketResult match_quantic_packet_pass(
    std::span<const std::byte> packet, std::span<const std::byte> pass,
    QuanticPacketProjection projection) noexcept {
    if (pass.size() < kQuanticPassCameraPrefix) return QuanticPacketResult::InvalidExtent;
    if (!projection_valid(projection)) return QuanticPacketResult::Unsupported;
    AuthoredCamera ignored{};
    const auto result = decode_quantic_camera_packet(packet, ignored);
    if (result != QuanticPacketResult::Matched) return result;
    const bool jittered = projection == QuanticPacketProjection::Jittered;
    struct Copy { std::size_t destination, source; };
    const Copy copies[]{{0, jittered ? 0x610U : 0x410U}, {64, 0x410}, {128, 0x290},
        {192, 0x510}, {256, 0x110}, {640, jittered ? 0x710U : 0x490U}, {704, 0x490},
        {768, 0x350}, {896, 0x210}, {1280, jittered ? 0x110U : 0x50U}, {1408, 0x50},
        {1536, jittered ? 0x690U : 0x590U}};
    for (const auto& copy : copies) {
        if (!near(matrix(pass, copy.destination), matrix(packet, copy.source)))
            return QuanticPacketResult::WrongOutput;
    }
    if (!near(matrix(pass, 832) * matrix(packet, 0x350), glm::mat4{1}) ||
        !near(matrix(pass, 448), glm::mat4{0})) return QuanticPacketResult::WrongOutput;
    const auto inverse_view = matrix(packet, 0x510);
    for (int vector{}; vector < 2; ++vector) {
        float actual[4]{};
        std::memcpy(actual, pass.data() + 1664 + vector * 32, sizeof(actual));
        for (int component{}; component < 4; ++component) {
            const float expected = component == 3 ? static_cast<float>(vector) : inverse_view[vector + 2][component];
            if (!std::isfinite(actual[component]) || std::abs(actual[component] - expected) > 0.0002f)
                return QuanticPacketResult::WrongOutput;
        }
    }
    return QuanticPacketResult::Matched;
}

QuanticPacketResult match_quantic_packet_viewport(
    std::span<const std::byte> packet, std::span<const std::byte> viewport,
    QuanticPacketProjection projection) noexcept {
    if (viewport.size() != kQuanticViewportStride) return QuanticPacketResult::InvalidExtent;
    if (!projection_valid(projection)) return QuanticPacketResult::Unsupported;
    AuthoredCamera ignored{};
    const auto result = decode_quantic_camera_packet(packet, ignored);
    if (result != QuanticPacketResult::Matched) return result;
    const bool jittered = projection == QuanticPacketProjection::Jittered;
    if (!near(matrix(viewport, 0), matrix(packet, jittered ? 0x610 : 0x410)) ||
        !near(matrix(viewport, 128), matrix(packet, jittered ? 0x710 : 0x490)) ||
        !near(matrix(viewport, 256), matrix(packet, 0x290)) ||
        !near(matrix(viewport, 320), glm::mat4{0})) return QuanticPacketResult::WrongOutput;
    return QuanticPacketResult::Matched;
}

} // namespace detroitvr::stereo
