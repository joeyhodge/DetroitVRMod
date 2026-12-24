#pragma once

#include <cstdint>
#include <optional>

namespace detroitvr {

class OpenXRRuntime;

// Owns Detroit-build-validated Camera3D observation and renderer-consumer
// hooks. It changes only the source matrix during the consumer's immediate
// renderer-owned copy, then restores authored camera state before return.
class QuanticSequentialStereoBridge {
public:
    void configure(
        bool enabled,
        float ipd_multiplier,
        float world_scale,
        OpenXRRuntime* openxr);
    std::optional<uint32_t> rendered_eye_pending() const noexcept;
    void confirm_eye_captured(uint32_t eye) noexcept;

private:
    class Impl;
    Impl* m_impl{};
    bool m_attempted{};
};

} // namespace detroitvr
