#pragma once

#include <atomic>
#include <cstdint>

namespace detroitvr {

// This only recognizes the CameraSystem layout verified for the current
// Detroit retail executable. It deliberately has no camera-write operation.
class QuanticCameraProbe {
public:
    void observe(bool enabled);
    std::uintptr_t active_camera_system() const noexcept;

private:
    struct Snapshot {
        float angle_x{};
        float angle_y{};
        float angle_z{};
        float position_x{};
        float position_y{};
        float position_z{};
        float center_x{};
        float center_y{};
        float center_z{};
        float at_x{};
        float at_y{};
        float at_z{};
        float focal_angle_v{};
    };

    struct Targets {
        std::uintptr_t camera_system{};
    };

    void start_worker();
    void worker();
    void observe_display_manager();
    Targets find_targets() const;
    bool read_snapshot(std::uintptr_t address, Snapshot& snapshot) const;
    static bool plausible_snapshot(const Snapshot& snapshot);
    static bool dormant_snapshot(const Snapshot& snapshot);
    bool validate_target_binary() const;

    std::atomic_bool m_worker_started{};
    std::atomic_bool m_binary_validated{};
    std::atomic_bool m_rescan_requested{true};
    std::atomic<std::uintptr_t> m_camera_system{};
    std::atomic_uint64_t m_last_display_state{~uint64_t{0}};
    std::atomic_uint64_t m_last_log_tick{};
    std::atomic_uint32_t m_dormant_camera_samples{};
};

} // namespace detroitvr
