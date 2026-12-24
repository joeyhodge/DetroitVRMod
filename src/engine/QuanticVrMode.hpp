#pragma once

#include <cstdint>

namespace detroitvr {

// Detroit keeps a dormant SetVrMode console command. This wrapper uses its
// small state-only implementation as an opt-in probe before any camera hook.
class QuanticVrMode {
public:
    void apply_once(uint32_t mode);

private:
    bool m_attempted{};
    bool m_applied{};
};

} // namespace detroitvr
