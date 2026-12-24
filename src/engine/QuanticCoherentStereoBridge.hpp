#pragma once

#include <atomic>

namespace detroitvr {

// Quarantines retail mode-4 activation after the 2026-09-05 null fog-shader
// crash. The Vulkan attribution observer may run, but this gate must not
// activate engine VR state or admit a stereo pair until that route is proven.
class QuanticCoherentStereoBridge {
public:
    void configure(bool enabled);

    [[nodiscard]] bool lifecycle_active() const noexcept;
    [[nodiscard]] bool coherent() const noexcept;

private:
    std::atomic_bool m_attempted{};
};

} // namespace detroitvr
