#pragma once

#include "PrivateCameraGpuBatch.hpp"
#include "PrivateCameraImageLineage.hpp"
#include "runtime/CameraRenderIdentity.hpp"

#include <memory>
#include <mutex>
#include <set>
#include <span>
#include <unordered_map>
#include <variant>
#include <vector>

namespace detroitvr {

class PrivateCameraResources;

// Owns immutable camera batches THROUGH recording reuse and actual GPU uses.
// This is not a camera detector. A renderer adapter must first prepare the
// complete family and prove the final image's dependency on that family.
// No engine calls, original descriptor writes or game re-submissions occur here.
class PrivateCameraRecordingOwner {
public:
    using Transaction = uint64_t;
    enum class PresentStatus { Unrelated, Rejected, Ready };
    struct PresentFrame {
        PresentStatus status{PresentStatus::Unrelated};
        CameraRenderReceipt receipt{};
    };

    void allocated(VkCommandPool pool, VkCommandBufferLevel level,
        std::span<const VkCommandBuffer> commands);
    void freed(std::span<const VkCommandBuffer> commands);
    void pool_reset(VkCommandPool pool, bool destroyed);
    void reset(VkCommandBuffer command);
    void began(VkCommandBuffer command, VkCommandBufferUsageFlags flags, VkResult result);
    void ended(VkCommandBuffer command, VkResult result);
    void executed(VkCommandBuffer primary, std::span<const VkCommandBuffer> secondary);

    // BEFORE recording a private copy/update. Admission failure cannot remove
    // GPU work already in the recording, so this survives abandon/invalidation.
    bool require_transfer_wait(VkCommandBuffer command);
    VkPipelineStageFlags submission_wait_stages(std::span<const VkCommandBuffer> commands) const;

    // All descriptors/resources must already exist before the first redirect.
    // required_members contains BOTH viewport producer and every direct pass.
    // Receipt image/acquisition comes from the proven renderer transaction,
    // never from "whichever swapchain was last seen" at presentation.
    Transaction adopt(std::unique_ptr<PrivateCameraGpuBatch> batch,
        CameraRenderReceipt receipt, std::span<const uint32_t> required_members);
    enum class MemberRoute { ViewportProducer, DirectPass, GeneratedConsumer, LifetimeOnly };
    // Streaming recording: each appended chunk is sealed BEFORE exposure and
    // can retire independently. No existing descriptor is edited when a later
    // pass arrives. The final target is supplied at the renderer output boundary,
    // never inferred by Present. An open/incomplete stream cannot yield an eye.
    Transaction begin_stream(CameraRenderReceipt camera, PrivateCameraImageLineage::EyeState eye_state = {});
    std::optional<CameraRenderReceipt> stream_camera(Transaction transaction) const;
    struct SubmittedEye {
        PrivateCameraImageLineage::Camera camera;
        std::vector<PrivateCameraImageLineage::Producer> producers;
    };
    // Exact submitted uses of an admitted eye, not an image-coverage claim.
    std::optional<SubmittedEye> submitted_eye(Transaction transaction) const;
    // Partial prefix used only to prove a depth producer before later color
    // draws submit. Never use this prefix to finish an OpenXR eye.
    std::optional<SubmittedEye> submitted_eye_depth_prefix(Transaction transaction) const;
    std::vector<PrivateCameraImageLineage::Member> accepted_packed_world_members(Transaction transaction) const;
    bool append(Transaction transaction, uint32_t member, MemberRoute route,
        std::unique_ptr<PrivateCameraGpuBatch> batch);
    // Binding retention only. Never contributes a graphics producer or sets
    // the frame's graphics queue; the compute-to-image edge needs its own proof.
    bool append_compute(Transaction transaction, uint32_t member, VkQueue queue,
        std::unique_ptr<PrivateCameraGpuBatch> batch);
    bool finish_stream(Transaction transaction, const CameraRenderReceipt& output,
        std::span<const uint32_t> complete_members);
    // Retain BEFORE vkCmdBindDescriptorSets. Even an early return before the
    // draw leaves a recorded descriptor reference; it is not scene evidence.
    bool bound(VkCommandBuffer command, Transaction transaction, uint32_t member);
    bool referenced(VkCommandBuffer command, Transaction transaction, uint32_t member,
        uint64_t resource_recording = 0, uint64_t resource_event = 0);
    // An executed lifetime-only pass joins submission order but can NEVER fill
    // a missing viewport/direct/generated camera member.
    bool auxiliary_referenced(VkCommandBuffer command, Transaction transaction, uint32_t member,
        uint64_t resource_recording, uint64_t resource_event);
    bool accepts(VkCommandBuffer command, Transaction transaction, uint32_t member) const;
    bool scene_output(VkCommandBuffer command, Transaction transaction);
    void abandon(Transaction transaction);
    // Loss of output observability rejects receipts, but does not release any
    // recorded/submitted GPU storage or invent a completion marker.
    void invalidate_image_outputs();

    // Called once AFTER the original submission, while its external queue lock
    // is still held. Markers retain storage; their failures never replace the
    // application's VkResult. Does not infer synchronization across queues.
    void submitted(VkQueue queue, std::span<const VkCommandBuffer> primary, VkResult result);
    // The resource observer snapshots the ENTIRE original vkQueueSubmit call.
    // Join its real call/batch and command coordinates, not this owner's clock.
    void submitted_original(VkQueue queue, std::span<const VkSubmitInfo> submits,
        VkResult result, const PrivateCameraResources& resources);
    // Final lineage is resolved after original submission. No command is
    // appended to an ended recording; no newer pose replaces the recorded one.
    // Exact WSI write coordinates survive subsequent submissions/CB resets;
    // visibility still comes from the independent dependency resolver.
    // Acquires the resource lock before this owner's lock, as recording does.
    // Caller must externally synchronize the original queue, as with
    // vkQueuePresentKHR. A successful join appends a final-output fence.
    bool finish_submitted_stream(Transaction transaction, const PrivateCameraResources& resources,
        const PrivateCameraImageLineage::Link& output, std::span<const uint32_t> complete_members);
    std::optional<CameraRenderReceipt> take_receipt(Transaction transaction,
        VkQueue queue, uint64_t swapchain, uint64_t swapchain_generation,
        uint64_t acquire_sequence, uint64_t image, uint32_t image_index);
    // Join Present's actual image/acquisition to the original submission, not
    // a global last-eye/last-transaction value. Ambiguous/incomplete private
    // work must not be resubmitted as an allegedly safe mono camera image.
    PresentFrame take_present_frame(VkQueue queue, uint64_t swapchain,
        uint64_t swapchain_generation, uint64_t acquire_sequence, uint64_t image, uint32_t image_index);
    enum class CompletionStatus { Rejected, Pending, Complete };
    struct CompletedFrame {
        CompletionStatus status{CompletionStatus::Rejected};
        CameraRenderReceipt receipt{};
    };
    // For same-eye history publication: unlike take_present_frame, this waits
    // for actual markers to signal (nonblocking poll). It neither consumes the
    // presentation receipt nor retires the allocations retained by recordings.
    CompletedFrame completed_frame(Transaction transaction);
    // Device-owned lease, not recording/completion evidence. Register external
    // history keepers BEFORE GPU recording. No back-reference/cycle: this owner
    // keeps the final batch reference until safe collection or terminal cleanup.
    // Up to 64 keepers; failure is noexcept and must reject GPU recording.
    bool register_external_batch(const std::shared_ptr<PrivateCameraGpuBatch>& batch) noexcept;
    void collect();
    void finish_device_shutdown(VkResult actual_device_wait_idle_result);
    size_t retained_batches() const;
    size_t live_recordings() const;

private:
    struct Frame {
        std::vector<std::unique_ptr<PrivateCameraGpuBatch>> batches;
        std::unordered_map<uint32_t, size_t> member_batches;
        std::unordered_map<uint32_t, MemberRoute> member_routes;
        std::unordered_map<uint32_t, VkQueue> compute_members;
        CameraRenderReceipt receipt;
        PrivateCameraImageLineage::EyeState eye_state;
        std::vector<uint32_t> required;
        std::vector<uint32_t> submitted_members;
        std::vector<size_t> submitted_chunks;
        VkQueue queue{};
        bool output_submitted{}, abandoned{}, consumed{};
        bool streaming{}, sealed{}, viewport{}, direct{};
        uint64_t original_call{}, original_execution{};
        uint32_t original_batch{};
        bool unjoined_use{};
        std::set<PrivateCameraImageLineage::Producer> producers;
        struct SubmittedImage {
            PrivateCameraImageLineage::Resource resource;
            PrivateCameraImageLineage::Operation operation;
            uint64_t swapchain_epoch{}, acquire_sequence{};
        };
        // Latest observed write for each WSI image. No whole submission or
        // transient command recording is retained by this receipt join.
        std::vector<SubmittedImage> submitted_images;
        bool completion_unknown() const;
        bool descriptors_current() const;
        void abandon_completion();
    };
    enum class UseKind { Bound, Consumed, Auxiliary, Output };
    struct Use { std::shared_ptr<Frame> frame; uint32_t member; UseKind kind;
        VkCommandBuffer command{}; uint64_t resource_recording{}, resource_event{}; };
    struct OriginalUse { Transaction transaction{}; uint32_t member{}; VkCommandBuffer command{};
        uint64_t recording{}, event{}, execution{}; };
    struct OriginalTracking {
        std::vector<std::shared_ptr<Frame>> frames;
        std::vector<PrivateCameraGpuBatch*> batches;
    };
    struct OriginalBatch { uint64_t call{}; uint32_t batch{}; bool valid{}; std::vector<OriginalUse> uses;
        OriginalTracking* tracking{}; };
    struct Recording {
        uint64_t generation{};
        VkCommandBufferLevel level{};
        bool valid{true}, executable{};
        bool transfer_wait{};
        std::vector<std::variant<Use, std::shared_ptr<Recording>>> events;
    };
    struct Command {
        VkCommandPool pool{};
        VkCommandBufferLevel level{};
        std::shared_ptr<Recording> recording;
    };
    void invalidate(Command& command);
    std::optional<SubmittedEye> submitted_eye_impl(Transaction transaction,bool complete) const;
    bool append_batch(Transaction transaction, uint32_t member, MemberRoute route, VkQueue compute_queue,
        std::unique_ptr<PrivateCameraGpuBatch> batch);
    bool register_use(VkCommandBuffer command, Transaction transaction, uint32_t member, UseKind kind,
        uint64_t resource_recording = 0, uint64_t resource_event = 0);
    void submitted_batch(VkQueue queue, std::span<const VkCommandBuffer> primary,
        VkResult result, const OriginalBatch* original);
    void collect_locked();
    void collect_external_locked();
    void bookkeeping_failed();

    mutable std::mutex m_mutex;
    std::unordered_map<VkCommandBuffer, Command> m_commands;
    std::unordered_map<Transaction, std::shared_ptr<Frame>> m_frames;
    std::vector<std::shared_ptr<PrivateCameraGpuBatch>> m_external_batches;
    uint64_t m_generation{}, m_transaction{}, m_submit{};
    uint64_t m_original_call{};
    VkQueue m_original_queue{};
    bool m_failed{};
    bool m_private_transfers{};
};

} // namespace detroitvr
