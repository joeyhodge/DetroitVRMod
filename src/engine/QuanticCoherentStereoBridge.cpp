#include "engine/QuanticCoherentStereoBridge.hpp"

#include "common/Log.hpp"

namespace detroitvr {

void QuanticCoherentStereoBridge::configure(bool enabled) {
    if (!enabled || m_attempted.exchange(true, std::memory_order_acq_rel)) {
        return;
    }

    // The retail stereo setter clears camera+0x208, selecting an unpopulated
    // Fog_AlphaBlend VR|INCORPORATE_IBL slot. Matching signatures and loaded
    // Output_VR modules do not establish a safe activation lifecycle.
    // Keep this quarantine free of engine calls, field writes, and hooks.
    log::write(
        log::Level::Warning,
        "Detroit coherent stereo bridge status=native-activation-blocked "
        "reason=missing-retail-vr-ibl-fog-variants "
        "engine_mutations=disabled hooks=disabled stereo_ready=0 "
        "mono_fallback=active; quantic_native currently provides read-only "
        "Vulkan attribution only, not stereoscopic gameplay");
}

bool QuanticCoherentStereoBridge::lifecycle_active() const noexcept {
    return false;
}

bool QuanticCoherentStereoBridge::coherent() const noexcept {
    return false;
}

} // namespace detroitvr
