#pragma once

#include "PrivateCameraResources.hpp"

namespace detroitvr {

// Execution connector, not an admission heuristic. The native frame adapter
// supplies a complete, prepared camera family only after culling/history and
// generated-index coverage are established. No configuration flag admits it.
class PrivateCameraConsumers {
public:
    struct Route {
        PrivateCameraResources::BufferSlice original;
        PrivateCameraSharedBuffer replacement;
        QuanticCameraBufferRole role{};
        uint64_t contents{}, producer{}; // required for CPU-owned inputs
        VkPipeline writer{}; uint64_t writer_generation{}; // exact generated producer
    };
    bool activate(PrivateCameraRecordingOwner& owner, PrivateCameraGpuDispatch api, uint64_t transaction, std::span<const Route> routes);
    // Late native uploads add/replace exact CPU intervals. Already recorded
    // descriptors and their allocations remain immutable and retained.
    bool extend(PrivateCameraRecordingOwner& owner, uint64_t transaction, std::span<const Route> routes);
    // Close recording without abandoning the frame. Submission/image proof
    // happens later; this list contains only actually consumed clone members.
    std::optional<std::vector<PrivateCameraImageLineage::Member>> finish(
        PrivateCameraRecordingOwner& owner, uint64_t transaction);
    void reset(PrivateCameraRecordingOwner& owner);
    bool active() const;
    // Returns true only if the original dispatch was already recorded. On
    // rejection, abandon the private frame and let the wrapper forward once.
    // Requires the resource lock, just like before(). No indirect replay.
    bool dispatch_generated(PrivateCameraResources& resources, PrivateCameraRecordingOwner& owner,
        VkCommandBuffer command, std::array<uint32_t,3> groups,
        PFN_vkCmdDispatch dispatch, PFN_vkCmdBindDescriptorSets bind,
        PFN_vkCmdCopyBuffer copy, PFN_vkCmdPipelineBarrier barrier);
    void reject_generated_indirect(PrivateCameraResources& resources, PrivateCameraRecordingOwner& owner,
        VkCommandBuffer command);
    // AFTER the original pipeline barrier and its resource record. Preserve
    // original scopes; mirror only exact routed buffer ranges outside a pass.
    bool mirror_barriers(PrivateCameraResources& resources, PrivateCameraRecordingOwner& owner,
        VkCommandBuffer command, PFN_vkCmdPipelineBarrier next);

    class Scope;
    // Caller holds resources.lock() through the original call AND Scope::recorded.
    // All descriptor groups are built/retained before any bind. Restore is RAII.
    std::unique_ptr<Scope> before(PrivateCameraResources& resources, PrivateCameraRecordingOwner& owner,
        VkCommandBuffer command, VkPipelineBindPoint point,
        PFN_vkCmdBindDescriptorSets next, const std::optional<PrivateCameraResources::MotionBinding>& motion = {});
    class Scope {
    public:
        ~Scope();
        bool recorded(); // after the original command's resource metadata was recorded
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;
    private:
        friend class PrivateCameraConsumers;
        struct Binding { PrivateCameraResources::BoundSet source; PrivateCameraDescriptor clone;
            PrivateCameraResources::RecordedCameraCommand::Redirection change; };
        Scope(PrivateCameraConsumers& parent, PrivateCameraResources& resources, PrivateCameraRecordingOwner& owner,
            std::unique_lock<std::mutex> lock, PrivateCameraResources::CommandPoint point, PFN_vkCmdBindDescriptorSets next);
        PrivateCameraConsumers& m_parent;
        PrivateCameraResources& m_resources;
        PrivateCameraRecordingOwner& m_owner;
        std::unique_lock<std::mutex> m_lock;
        PrivateCameraResources::CommandPoint m_point;
        PFN_vkCmdBindDescriptorSets m_next{};
        std::vector<Binding> m_bindings;
        bool m_bound{}, m_recorded{};
        std::optional<PrivateCameraResources::RecordedCameraCommand::GeneratedSeed> m_seed;
        void bind();
    };
private:
    struct Cached { PrivateCameraResources::BoundSet source; std::vector<size_t> routes;
        std::vector<PrivateCameraBufferBinding> replacements; PrivateCameraDescriptor descriptor; uint32_t member{};
        PrivateCameraRecordingOwner::MemberRoute route{}; bool consumed{}, viewport{}, direct{}, generated{}, motion{}; };
    bool extend_locked(PrivateCameraRecordingOwner& owner, std::span<const Route> routes);
    void reject(PrivateCameraRecordingOwner& owner);
    std::unique_ptr<Scope> before_locked(PrivateCameraResources& resources, PrivateCameraRecordingOwner& owner,
        VkCommandBuffer command, VkPipelineBindPoint point, PFN_vkCmdBindDescriptorSets next,
        std::unique_lock<std::mutex> lock, bool defer_bind, const std::optional<PrivateCameraResources::MotionBinding>& motion = {});
    mutable std::mutex m_mutex;
    uint64_t m_transaction{};
    PrivateCameraGpuDispatch m_api{};
    uint32_t m_next_member{};
    uint32_t m_lifetime_member{UINT32_MAX};
    std::vector<uint32_t> m_route_lifetimes;
    std::vector<Route> m_routes;
    std::vector<Cached> m_cache;
    std::vector<VkBuffer> m_generated_written;
};

} // namespace detroitvr
