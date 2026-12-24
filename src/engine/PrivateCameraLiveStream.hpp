#pragma once

#include "PrivateCameraConsumers.hpp"
#include "PrivateCameraDisplayRoute.hpp"
#include "PrivateCameraImageGraph.hpp"
#include "PrivateNativeCameraFrame.hpp"
#include "PrivateCameraTemporalPass.hpp"
#include "PrivateHbaoResources.hpp"
#include "PrivateGeneratedGeometry.hpp"
#include "PrivateCameraPackedZone.hpp"

#include <functional>

namespace detroitvr {

// Joins native source preparation to the actual Vulkan recording path. This
// executor does not grant native culling/history admission or infer final pixels.
class PrivateCameraLiveStream {
public:
    enum class TemporalMode { Unavailable, CurrentOnlyReset };
    struct NativeOutput {
        VkQueue queue{};
        VkSwapchainKHR swapchain{};
        uint64_t generation{};
        uint32_t width{},height{},format{};
        bool valid() const noexcept {return queue && swapchain && generation && width && height && format;}
        bool matches(const PrivateCameraImageLineage::Link& image) const noexcept {
            return valid() && image.operation.queue==reinterpret_cast<uintptr_t>(queue) &&
                image.target.swapchain==reinterpret_cast<uintptr_t>(swapchain) && image.target.generation==generation &&
                image.resource.width==width && image.resource.height==height && image.resource.format==format;
        }
    };
    struct Admission {
        NativeCameraPreparations::Snapshot preparation;
        PrivateNativeCameraFrame::Parameters parameters;
        CameraRenderReceipt camera;
        PrivateCameraImageLineage::EyeState eye_state;
        // Ask the native/history owner for the current applied lease at each
        // command. A valid-looking lease for another cut or pose is not ours.
        // Must not reenter this executor, enter OpenXR, or take resource locks:
        // the callback runs under the recording executor's mutex.
        std::function<std::optional<PrivateCameraImageLineage::EyeState>()> current;
        // Explicit bootstrap intent from the native/resource owner, not a
        // profile toggle or permission to borrow the game's mono history.
        TemporalMode temporal{TemporalMode::Unavailable};
        bool current_only_ssr{};
        // Optional same-eye owner for the captured b53 history publication.
        // Reuses the native binding; never substitutes diagnostic replay bytes.
        std::function<bool(const PrivateCameraResources::Source&)> certify_motion_history;
        struct Hbao {
            NativeLateEyeFrustum::AppliedEye native;
            VkQueue compute{};
            std::shared_ptr<const std::vector<uint32_t>> code;
            stereo::Matrix4 authored{};
            stereo::QuanticProjectionBranch branch{};
        };
        std::optional<Hbao> hbao;
        std::optional<NativeOutput> native_output;
    };
    enum class State { Idle, AwaitingProducer, Recording, AwaitingImage, Linked, Rejected };
    enum class Failure {
        None, InvalidAdmission, LostAdmission, WrongDevice, SourceOrder,
        WrongSource, MissingProducer, Allocation, ConsumerRejected, MissingFamily,
        MissingImage, StaleImage, MissingGeometry,
    };
    struct Status { State state{}; Failure failure{}; uint64_t transaction{}; size_t publications{}; };

    // Called by the native adapter AFTER it owns applied culling/history, but
    // BEFORE the first producer. Rejects overlap; never steals another XR frame.
#ifdef DETROITVR_TESTING
    bool admit_fixture(Admission admission);
#endif
    bool admit_native(Admission admission,const NativeLateEyeFrustum::AppliedEye& native,
        CameraRenderLease lease);
    // Value-only query for the native reservation owner. Does not take a
    // resource lock, invoke a lease callback, or enter OpenXR.
    bool owns_reservation(const NativeCameraPreparations::Snapshot& preparation) const;
    bool pending() const;
    std::optional<PrivateCameraImageLineage::Camera> packed_eye(VkQueue queue) const;
    std::optional<PrivateCameraImageLineage::Camera> cluster_compute_eye(VkQueue queue) const;
    bool defer_packed_world(PrivateCameraResources&,VkCommandBuffer) noexcept;
    bool bind_packed_world(PrivateCameraResources&,const PrivateCameraResources::Submission&,PrivateCameraPackedZone&,
        const PrivateCameraPackedZone::Eye&,uint32_t batch,uint32_t slot,
        std::vector<std::vector<PrivateCameraPackedZone::WriterDraw>>&,PrivateCameraResources::HostReader) noexcept;
    bool bind_packed_reflection(PrivateCameraResources&,PrivateCameraPackedZone&,const PrivateCameraPackedZone::Eye&,
        const PrivateCameraResources::PendingReflectionPrimary&,PrivateCameraResources::HostReader,
        std::vector<PrivateCameraPackedZone::EyeBuffer>&,std::vector<PrivateCameraPackedZone::EyeBuffer>&) noexcept;
    Status status() const;
    // Caller holds resources.lock(), including the original command and its
    // metadata recording. All GPU function pointers bypass the layer wrappers.
    bool before(PrivateCameraResources& resources, PrivateCameraRecordingOwner& owner,
        PrivateCameraConsumers& consumers, PrivateCameraGpuDispatch api,
        VkCommandBuffer command, VkPipelineBindPoint point);
    void after(PrivateCameraResources& resources, PrivateCameraRecordingOwner& owner,
        PrivateCameraConsumers& consumers, VkCommandBuffer command);
    // Caller holds resources.lock() across both the inserted and native calls.
    void prepare_motion_snapshot(PrivateCameraResources& resources, PrivateCameraRecordingOwner& owner,
        PrivateCameraConsumers& consumers, VkCommandBuffer command, const VkRenderPassBeginInfo& begin,
        PFN_vkCmdPipelineBarrier barrier, PFN_vkCmdCopyImage copy);
    std::optional<PrivateCameraResources::MotionBinding> motion_binding(PrivateCameraResources& resources, VkCommandBuffer command,
        const PrivateCameraResources::RecordedCameraCommand::DrawArguments& draw);
    // Returns true only after recording the ONE replacement dispatch. False
    // means the wrapper must forward the original once, even on rejection.
    bool dispatch_temporal(PrivateCameraResources& resources, PrivateCameraRecordingOwner& owner,
        PrivateCameraConsumers& consumers, VkCommandBuffer command, std::array<uint32_t,3> groups,
        const PrivateCameraTemporalCommands& api);
    bool dispatch_ssr(PrivateCameraResources& resources,PrivateCameraRecordingOwner& owner,
        PrivateCameraConsumers& consumers,VkCommandBuffer command,std::array<uint32_t,3> groups,
        const PrivateCameraTemporalCommands& api);
    bool dispatch_ssr_ray(PrivateCameraResources& resources,PrivateCameraRecordingOwner& owner,
        PrivateCameraConsumers& consumers,VkCommandBuffer command,std::array<uint32_t,3> groups,
        PrivateCameraResources::HostReader read,const PrivateCameraTemporalCommands& api);
    bool dispatch_cluster(PrivateCameraResources&,PrivateCameraRecordingOwner&,PrivateCameraConsumers&,
        VkCommandBuffer,std::array<uint32_t,3>,PrivateCameraResources::HostReader,const PrivateHbaoCommands&);
    bool dispatch_hbao(PrivateCameraResources& resources,PrivateCameraRecordingOwner& owner,
        PrivateCameraConsumers& consumers,VkCommandBuffer command,std::array<uint32_t,3> groups,
        PrivateCameraResources::HostReader read,const PrivateHbaoCommands& api,
        const PrivateCameraImageDependencies& dependencies);
    void observe_submission(PrivateCameraRecordingOwner& owner, PrivateCameraConsumers& consumers,
        const PrivateCameraResources::Submission& submission, const PrivateCameraImageDependencies::Report& report);
    struct TemporalImages {
        CameraRenderReceipt camera;
        PrivateCameraImageLineage::EyeState eye_state;
        std::array<PrivateCameraSharedImage,3> images;
        std::shared_ptr<const void> lifetime;
        bool current_only_reset{};
    };
    // Only a linked eye with signaled camera AND final-output fences can
    // export these copies. Model/skinning and same-eye history policy still
    // belong to the history owner; three completed images alone are not enough.
    std::optional<TemporalImages> completed_temporal_images(PrivateCameraRecordingOwner& owner) const;
    // Exact output boundary, NOT a request to guess an image from Present.
    bool close(PrivateCameraRecordingOwner& owner, PrivateCameraConsumers& consumers);
    // Even without an eligible display, end incomplete work at its owned
    // output boundary so the XR timing reservation can be returned.
    struct PresentResolution {
        PrivateCameraImageGraph::Rejection rejection{};
        std::optional<PrivateCameraCopySource> copy;
        NativeCameraPreparations::Snapshot applied_preparation;
        VkQueue verified_compute{};
    };
    PresentResolution resolve_present(PrivateCameraResources& resources,
        PrivateCameraRecordingOwner& owner, PrivateCameraConsumers& consumers,
        const PrivateCameraDisplayRoute* display, const PrivateCameraResources::Submission* submission,
        std::span<const VkSemaphore> waits);
    std::vector<PrivateCameraImageLineage::Member> members() const;
    std::optional<CameraRenderReceipt> camera() const;
    // Returns the reservation requiring cancellation, without entering OpenXR
    // while holding the resource/recording locks. Caller must cancel it outside.
    std::optional<CameraRenderReceipt> reject(PrivateCameraRecordingOwner& owner,
        PrivateCameraConsumers& consumers, Failure failure);
    std::optional<CameraRenderReceipt> take_rejected();
    void reset(PrivateCameraRecordingOwner& owner, PrivateCameraConsumers& consumers);

private:
    bool admit_impl(Admission admission,const NativeLateEyeFrustum::AppliedEye* native,
        std::optional<CameraRenderLease> lease);
    bool link(PrivateCameraResources& resources, PrivateCameraRecordingOwner& owner,
        const PrivateCameraImageGraph::Result& proof, const PrivateCameraDisplayRoute* display);
    struct Publication {
        PrivateCameraResources::BufferSlice slice;
        QuanticCameraBufferRole role{};
        uint64_t contents{}, producer{};
        PrivateCameraSharedBuffer replacement;
    };
    bool current() const;
    bool direct_world_read(const PrivateCameraResources::RecordedCameraCommand& call) const;
    bool start(PrivateCameraResources& resources, PrivateCameraRecordingOwner& owner,
        PrivateCameraConsumers& consumers, const PrivateCameraResources::CameraSource& viewport,
        VkCommandBuffer command, VkPipelineBindPoint point);
    bool pass(PrivateCameraResources& resources, PrivateCameraRecordingOwner& owner,
        PrivateCameraConsumers& consumers, const PrivateCameraResources::CameraSource& source);
    void fail(PrivateCameraRecordingOwner& owner, PrivateCameraConsumers& consumers, Failure failure);
    static std::optional<PrivateCameraConsumers::Route> upload(PrivateCameraGpuBatch& batch,
        PrivateCameraResources& resources, const PrivateCameraResources::CameraSource& source,
        std::span<const std::byte> bytes);
    mutable std::mutex m_mutex;
    Admission m_admission;
    std::optional<CameraRenderLease> m_native_lease;
    PrivateNativeCameraFrame m_source;
    PrivateCameraGpuDispatch m_api;
    Status m_status;
    std::vector<Publication> m_publications;
    std::vector<PrivateCameraImageLineage::Member> m_members;
    std::optional<CameraRenderReceipt> m_rejected;
    std::unique_ptr<PrivateCameraTemporalPass> m_temporal;
    std::shared_ptr<PrivateCameraGpuBatch> m_temporal_keeper;
    std::optional<PrivateCameraImageDependencies::Write> m_temporal_color;
    struct MotionSnapshot {
        VkCommandBuffer command{};
        PrivateCameraResources::MotionBoundary boundary;
        PrivateCameraSharedImage image;
    };
    std::optional<MotionSnapshot> m_motion_snapshot;
    PrivateCameraImageGraph m_image_graph;
    PrivateCameraSharedBuffer m_eye_viewport;
    std::optional<Publication> m_eye_generated;
    PrivateGeneratedGeometry m_generated;
    bool m_hbao_recorded{},m_hbao_submitted{},m_packed_output_required{},m_ssr_recorded{};
    std::optional<PrivateCameraImageDependencies::HbaoDepthInputs> m_hbao_depth;
    std::optional<PrivateCameraResources::CommandPoint> m_ssr_ray;
    std::optional<PrivateCameraImageDependencies::Report::SsrRayExecution> m_ssr_ray_submitted;
};

} // namespace detroitvr
