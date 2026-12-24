#pragma once

#include "PrivateCameraPackedZone.hpp"

#include <filesystem>

namespace detroitvr {

// Called under the resource journal lock. This owns matched private pipelines,
// not permission to apply a native eye or substitute an application's submit.
class PrivatePackedWriterCache {
public:
    struct Pair {
        std::shared_ptr<const PrivateCameraPackedZone::Template> pass;
        PrivateCameraPackedZone::Writer writer;
        uint32_t slot{};
    };
    bool capture(const PrivateCameraResources&,const PrivateCameraGpuDispatch&,const std::filesystem::path&,
        VkPipeline,const VkGraphicsPipelineCreateInfo&) noexcept;
    std::optional<Pair> find(const PrivateCameraResources&,VkPipeline,uint64_t generation) const noexcept;
    struct WorldInventory {
        std::shared_ptr<const PrivateCameraPackedZone::Template> pass;
        // Camera buffers and descriptor clones still have to be provided by the applied eye owner.
        std::vector<std::vector<PrivateCameraPackedZone::WriterDraw>> children;
    };
    std::optional<WorldInventory> pending_world(const PrivateCameraResources&,
        const PrivateCameraResources::Submission&,uint32_t batch,uint32_t slot) const noexcept;
    void forget(VkPipeline pipeline) noexcept {m_writers.erase(pipeline);}
    void forget_pass(VkRenderPass pass) noexcept;
    void clear() noexcept {m_writers.clear();m_passes.clear();}

    static std::shared_ptr<const std::vector<uint32_t>> variant(const std::filesystem::path&,
        std::span<const uint32_t> original,int slot) noexcept;

private:
    struct WriterEntry {uint64_t generation{};VkRenderPass native_pass{};Pair pair;};
    struct PassEntry {
        uint64_t generation{};
        uint32_t slot{};
        std::shared_ptr<const PrivateCameraPackedZone::Template> value;
        std::weak_ptr<PrivateCameraGpuBatch> writer_batch;
        uint32_t writer_count{};
    };
    std::map<VkPipeline,WriterEntry> m_writers;
    std::map<VkRenderPass,PassEntry> m_passes;
};

} // namespace detroitvr
