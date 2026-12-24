#pragma once

#include <cstdint>
#include <optional>

namespace detroitvr {

// Tracks the original inner call inside one original outer preparation. Only
// the outer return may publish the completed camera, including later bounds.
// This neither calls the engine nor grants camera/culling admission.
class NativeCameraPreparationCall {
public:
    NativeCameraPreparationCall(uint64_t camera, uint64_t settings, uint64_t thread)
        : m_camera(camera), m_settings(settings), m_thread(thread), m_valid(camera && settings && thread) {}

    bool enter(uint64_t camera, uint64_t settings, uint64_t component, uint64_t thread, uint8_t mode) noexcept {
        if (!m_valid || m_entered || !component || mode>1 ||
            camera!=m_camera || settings!=m_settings || thread!=m_thread) return reject();
        m_entered=true; m_component=component; return true;
    }
    bool returned(uint64_t camera, uint64_t settings, uint64_t component, uint64_t thread) noexcept {
        if (!m_valid || !m_entered || m_returned || component!=m_component ||
            camera!=m_camera || settings!=m_settings || thread!=m_thread) return reject();
        m_returned=true; return true;
    }
    // The pinned builder does NOT consume incoming RCX. Its caller leaves a
    // volatile value there, not the viewport. Camera ownership is the outer
    // scope's m_camera; only preserve this raw value through the paired return.
    bool enter_culling(uint64_t unused_first, uint64_t settings, uint64_t component, uint64_t thread,
        uint8_t stereo, uint8_t alternate) noexcept {
        if (!m_valid || !m_entered || m_returned || m_culling_entered || stereo || alternate ||
            settings!=m_settings || component!=m_component || thread!=m_thread) return reject();
        m_unused_first=unused_first;m_culling_entered=true; return true;
    }
    bool returned_culling(uint64_t unused_first, uint64_t settings, uint64_t component, uint64_t thread) noexcept {
        if (!m_valid || !m_culling_entered || m_culling_returned || m_returned ||
            unused_first!=m_unused_first || settings!=m_settings || component!=m_component || thread!=m_thread) return reject();
        m_culling_returned=true; return true;
    }
    uint64_t camera() const noexcept {return m_valid && m_entered ? m_camera : 0;}
    bool render_boundary(uint64_t camera,uint64_t settings,uint64_t component,uint64_t thread) const noexcept {
        return m_valid && m_entered && !m_returned && !m_culling_entered &&
            camera==m_camera && settings==m_settings && component==m_component && thread==m_thread;
    }
    bool culling_complete() const noexcept { return m_valid && m_culling_returned; }
    std::optional<uint64_t> component() const noexcept {
        return m_valid && m_returned ? std::optional(m_component) : std::nullopt;
    }
private:
    bool reject() noexcept { m_valid=false; return false; }
    uint64_t m_camera{}, m_settings{}, m_thread{}, m_component{}, m_unused_first{};
    bool m_valid{}, m_entered{}, m_returned{}, m_culling_entered{}, m_culling_returned{};
};

} // namespace detroitvr
