#pragma once

#include "common/PrivateCameraFamily.hpp"
#include "PrivateCameraImageLineage.hpp"

#include <memory>
#include <optional>

namespace detroitvr {

// History selection is by completed render identity, never engine-frame parity.
// GPU allocations/retirement remain owned by the resource/fence owner. Keeping
// camera matrices here does not claim the native TAA/model bindings are wired.
class PrivateCameraHistory {
public:
    enum class Role { Model, Skinning, Color, Depth, SpeedFlags };
    struct Context {
        uint64_t session{}, space{}, camera_lifetime{}, cut{}, projection_revision{}, model_layout_revision{};
        uint32_t width{}, height{}, format{};
        bool operator==(const Context&) const = default;
    };
    struct Slice {
        Role role{};
        uint64_t resource{}, generation{}, allocation{}, allocation_generation{}, offset{}, size{}, content{};
        uint32_t eye{};
        // Holds the actual allocation/retirement owner, not a borrowed Vk handle.
        std::shared_ptr<const void> lifetime;
    };
    struct Completed {
        Context context;
        PrivateCameraImageLineage::Link output;
        stereo::PrivateEyeCamera matrices;
        std::vector<Slice> resources;
        uint64_t eye_sequence{};
    };
    enum class Selection { Unavailable, ResetRequired, Reuse };
    struct Request {
        Context context;
        uint32_t eye{};
        uint64_t eye_sequence{}, engine_frame{}, pose{};
        // A separately verified native culling operation for THIS pose/frame.
        // Preparing a union frustum in CPU memory cannot issue this token.
        uint64_t culling_proof{};
        // Capture epoch() BEFORE recording. Invalidation retires even pending
        // frames that had not completed when the camera/session changed.
        uint64_t history_epoch{};
        PrivateCameraImageLineage::EyeState eye_state() const noexcept {
            return {context.session,context.space,context.cut,culling_proof,history_epoch,eye_sequence};
        }
    };
    struct EarlierMatrices {
        stereo::PrivateEyeCamera matrices;
        uint64_t eye_sequence{}, engine_frame{}, pose{};
    };
    struct Result {
        Selection selection{Selection::Unavailable};
        std::shared_ptr<const Completed> previous;
        // The captured TAA shader consumes current->previous AND
        // current->previous-previous transforms. Keep the older SAME-eye
        // matrices, without unnecessarily retaining a second set of GPU images.
        std::optional<EarlierMatrices> previous_previous;
    };
    Result inspect(const Request& request) const;
    // Select BOTH transforms from completed SAME-eye frames, then prepare the
    // native TAA prefix. The exact producer uses unjittered PV; source carries
    // separate dejitter constants that must stay unchanged. Caller must also
    // bind the selected GPU histories and prove the original TAA/crop owner.
    // ResetRequired deliberately rejects: zero blend is not initialized images.
    bool prepare_taa(const Request& request, const stereo::PrivateEyeCamera& current,
        const stereo::Matrix4& cropped_uv, std::span<const std::byte> source,
        std::vector<std::byte>& output) const;
    uint64_t epoch() const { return m_epoch; }
    // GPU completion and final-image linkage are both necessary. Until TWO
    // same-eye transforms exist, require initialized history (no stale blend).
    bool commit(const Request& request, Completed completed, bool gpu_completed,
        bool reset_rendered_without_history);
    void invalidate();
private:
    static bool valid(const Context& context);
    static bool valid_resources(std::span<const Slice> resources,uint32_t eye);
    static bool aliases(std::span<const Slice> a,std::span<const Slice> b);
    std::array<std::shared_ptr<const Completed>,2> m_completed;
    std::array<std::optional<EarlierMatrices>,2> m_earlier;
    Context m_latest_context;
    uint64_t m_session{}, m_space{}, m_pose{}, m_engine_frame{};
    uint64_t m_epoch{1};
};

} // namespace detroitvr
