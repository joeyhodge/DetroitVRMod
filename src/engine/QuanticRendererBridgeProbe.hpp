#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace detroitvr {

class OpenXRRuntime;

constexpr std::size_t kRendererSnapshotMatrixCount = 32;

enum class RendererViewRepresentation : uint32_t {
    ColumnDirect = 1,
    ColumnInverse = 2,
};

// A verified renderer-owned world view captured immediately after Detroit
// copies the active CameraSystem into its final renderer snapshot.
struct RendererViewFingerprint {
    std::array<float, 16> view_matrix{};
    RendererViewRepresentation representation{RendererViewRepresentation::ColumnInverse};
    // Additional raw renderer snapshot matrices, including perspective and
    // pre-combined view-projection forms when Detroit supplies them.
    std::array<std::array<float, 16>, kRendererSnapshotMatrixCount> matrices{};
    std::array<uint32_t, kRendererSnapshotMatrixCount> matrix_offsets{};
    uint32_t matrix_count{};
    uint64_t sequence{};
};

// Maps the active CameraSystem into Detroit's renderer-owned view snapshot.
// Discovery is read-only; the optional stereo path writes only that verified
// renderer destination after the game's original snapshot copy returns.
class QuanticRendererBridgeProbe {
public:
    void configure(
        bool enabled,
        bool synchronized_stereo,
        float ipd_multiplier,
        float world_scale,
        float head_translation_scale,
        std::uintptr_t active_camera_system,
        OpenXRRuntime* openxr);
    std::optional<RendererViewFingerprint> active_view() const noexcept;
    std::optional<uint32_t> rendered_eye_pending() const noexcept;
    void confirm_eye_captured(uint32_t eye) noexcept;

private:
    class Impl;

    std::atomic_bool m_attempted{};
    Impl* m_impl{}; // Process-lifetime while an inline detour can still fire.
    unsigned long long m_last_sample_sequence{};
    unsigned long long m_last_no_match_log_tick{};
    bool m_logged_snapshot{};
};

} // namespace detroitvr
