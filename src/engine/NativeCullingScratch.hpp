#pragma once

#include "common/PrivateCameraFamily.hpp"
#include "common/QuanticCullingFrustum.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace detroitvr {

// Private DATA for pinned 16A7E0's mono math only, not a constructed CAMERA or
// scene node. Never pass these records to a virtual method, loader, visibility
// job or destructor. No engine object or original renderer source is modified.
// Synchronous, single-owner prepare -> begin -> original math -> complete.
class NativeCullingScratch {
public:
    static constexpr size_t component_size = 0x600, settings_size = 0x90;
    enum class State { Empty, Prepared, AwaitingMath, Validated, Rejected };
    struct Call {
        uint64_t unused_first{};
        uintptr_t settings{}, component{}, primary_frustum{};
        float aspect{}, vertical_fov{};
        uint8_t native_stereo{}, alternate{};
    };
    struct Result {
        stereo::Matrix4 view{}, projection{}, alternate_projection{};
        stereo::QuanticCullingFrustum component_frustum{}, primary_frustum{};
        float aspect{}, vertical_fov{};
    };

    NativeCullingScratch() = default;
    NativeCullingScratch(const NativeCullingScratch&) = delete;
    NativeCullingScratch& operator=(const NativeCullingScratch&) = delete;
    NativeCullingScratch(NativeCullingScratch&&) = delete;
    NativeCullingScratch& operator=(NativeCullingScratch&&) = delete;

    // Eye is the already prepared GPU camera, not another HMD pose to apply.
    // far_override is the independently sampled 142A10161/142A10188 setting.
    // Native CPU near/far remain independent of the GPU depth encoding.
    // Rejects settings83's null-primary-frustum route and orthographic cameras.
    bool prepare(std::span<const std::byte> component, std::span<const std::byte> settings,
        const stereo::PrivateEyeCamera& eye, std::optional<float> far_override = {}) noexcept;
    // Supplies exactly eight Win64 arguments. This does NOT invoke engine code
    // or verify its code pins; a future native owner must do that before calling.
    bool begin(uint64_t original_unused_first, Call& output) noexcept;
    bool complete() noexcept;
    // Check exactly the owned mono publication fields against this computed
    // eye. This does not prove either caller ran or that its workers drained.
    bool matches_primary_publication(const stereo::Matrix4& view, const stereo::Matrix4& projection,
        const stereo::QuanticCullingFrustum& primary, const stereo::QuanticCullingFrustum& component) const noexcept;
    bool reset() noexcept;
    State state() const noexcept { return m_state; }
    const Result* result() const noexcept { return m_state == State::Validated ? &m_result : nullptr; }
    // The viewport publishes the camera limits, not the optional component far override.
    std::array<float,2> viewport_clip() const noexcept { return {m_near,m_far}; }
    const stereo::Matrix4* eye_world() const noexcept {return result() ? &m_eye.inverse_view : nullptr;}

private:
    struct alignas(16) Storage {
        std::array<std::byte, component_size> component{};
        std::array<std::byte, settings_size> settings{};
        std::array<std::byte, 0x40> reference{};
        std::array<std::byte, 0x140> node{};
        stereo::QuanticCullingFrustum primary{};
    } m_data{}, m_input{};
    stereo::PrivateEyeCamera m_eye{};
    Result m_result{};
    float m_aspect{}, m_fov{}, m_near{}, m_far{}, m_component_far{};
    State m_state{State::Empty};
};

} // namespace detroitvr
