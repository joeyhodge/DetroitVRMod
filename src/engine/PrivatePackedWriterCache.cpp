#include "PrivatePackedWriterCache.hpp"

#include "common/QuanticShaderContract.hpp"
#include "PrivateSceneZoneScope.hpp"

#include <algorithm>
#include <fstream>

namespace detroitvr {

std::shared_ptr<const std::vector<uint32_t>> PrivatePackedWriterCache::variant(const std::filesystem::path& root,
    std::span<const uint32_t> original,int slot) noexcept try {
    if(!root.is_absolute()) return {};
    const auto digest=quantic_program_fingerprint(original);
    const auto pin=digest ? quantic_zone_variant(original.size_bytes(),*digest,slot) : std::nullopt;
    if(!pin || pin->replacement_bytes<20 || pin->replacement_bytes%4 || pin->replacement_bytes>128*1024) return {};
    const auto name=slot==-1 ? std::string("reflection-validity.spv") :
        std::string(pin->source_hash)+"-"+std::to_string(slot)+".spv";
    std::ifstream file(root/name,std::ios::binary|std::ios::ate);
    if(!file || file.tellg()!=static_cast<std::streamoff>(pin->replacement_bytes)) return {};
    auto words=std::make_shared<std::vector<uint32_t>>(pin->replacement_bytes/4);
    if(!file.seekg(0).read(reinterpret_cast<char*>(words->data()),static_cast<std::streamsize>(pin->replacement_bytes)) ||
        file.peek()!=std::char_traits<char>::eof() || file.bad() ||
        !matches_quantic_zone_validity_program(original,*words,slot)) return {};
    return words;
} catch(...) {return {};}

bool PrivatePackedWriterCache::capture(const PrivateCameraResources& resources,const PrivateCameraGpuDispatch& api,
    const std::filesystem::path& path,VkPipeline pipeline,const VkGraphicsPipelineCreateInfo& info) noexcept try {
    if(!api.valid() || !api.independent_blend_enabled || path.empty() || !pipeline || m_writers.size()>=1024 ||
        info.pNext || info.flags || info.subpass || info.basePipelineHandle || info.stageCount!=2 || !info.pStages)
        return false;
    const auto source=resources.packed_writer_source(pipeline);
    if(!source || source->pass.handle!=info.renderPass) return false;
    if(const auto previous=m_writers.find(pipeline);previous!=m_writers.end()) {
        if(previous->second.generation==source->generation) return bool(previous->second.pair.writer);
        m_writers.erase(previous);
    }
    const auto words=variant(path,*source->fragment_words,int(source->slot));
    if(!words) return false;
    auto pass=m_passes.find(info.renderPass);
    if(pass!=m_passes.end() && (pass->second.generation!=source->pass.generation || pass->second.slot!=source->slot)) {
        forget_pass(info.renderPass);
        pass=m_passes.end();
    }
    if(pass==m_passes.end()) {
        if(m_passes.size()>=64 || !api.image_format_properties || !api.physical_device) return false;
        VkImageFormatProperties format{};
        if(api.image_format_properties(api.physical_device,PrivateCameraGpuBatch::scene_zone_mask_format,VK_IMAGE_TYPE_2D,
            VK_IMAGE_TILING_OPTIMAL,PrivateCameraGpuBatch::scene_zone_mask_usage,0,&format)!=VK_SUCCESS ||
            !(format.sampleCounts&VK_SAMPLE_COUNT_1_BIT)) return false;
        const auto storage=std::make_shared<PrivateCameraGpuBatch>(api);
        auto value=PrivateCameraPackedZone::prepare_template(storage,source->pass,source->slot);
        if(!value) return false;
        pass=m_passes.emplace(info.renderPass,PassEntry{source->pass.generation,source->slot,std::move(value)}).first;
    }
    auto& entry=pass->second;
    auto storage=entry.writer_batch.lock();
    // Share ownership across multiple pipelines so a 379-draw frame stays
    // within the packed submit's bounded keeper count.
    if(!storage || entry.writer_count==16) {
        storage=std::make_shared<PrivateCameraGpuBatch>(api);
        entry.writer_batch=storage;
        entry.writer_count=0;
    }
    const auto& paired=entry.value;
    auto writer=paired->pair_writer(resources,storage,pipeline,source->generation,info,source->fragment,
        *source->fragment_words,*words);
    if(!writer) return false;
    ++entry.writer_count;
    return m_writers.emplace(pipeline,WriterEntry{source->generation,source->pass.handle,
        {paired,std::move(writer),source->slot}}).second;
} catch(...) {return false;}

std::optional<PrivatePackedWriterCache::Pair> PrivatePackedWriterCache::find(const PrivateCameraResources& resources,
    VkPipeline native,uint64_t generation) const noexcept {
    const auto e=m_writers.find(native);
    if(e==m_writers.end() || e->second.generation!=generation || !e->second.pair.writer ||
        !e->second.pair.pass->current() || !resources.pipeline_graphics_pass(native,generation)) return {};
    return e->second.pair;
}

std::optional<PrivatePackedWriterCache::WorldInventory> PrivatePackedWriterCache::pending_world(
    const PrivateCameraResources& resources,const PrivateCameraResources::Submission& submit,
    uint32_t batch,uint32_t slot) const noexcept try {
    const auto lock=resources.lock();
    const auto pending=resources.pending_world_primary(submit,batch,slot);
    if(!pending) return {};
    WorldInventory plan;
    plan.children.reserve(pending->children.size());
    size_t draw_count{};
    for(const auto& child:pending->children) {
        const auto& scope=child.scope();
        const auto site=PrivateSceneZoneScope::attachment_index(scope,PrivateSceneZoneScope::walking_load_scope(scope));
        if(!site || child.draws().size()>4096-draw_count) return {};
        auto& draws=plan.children.emplace_back();
        draws.reserve(child.draws().size());
        for(const auto& draw:child.draws()) {
            const auto pair=find(resources,draw.pipeline,draw.pipeline_generation);
            if(!pair || pair->slot!=*site || (plan.pass && pair->pass!=plan.pass)) return {};
            plan.pass=pair->pass;
            draws.push_back({child.first()+draws.size(),pair->writer});
        }
        draw_count+=draws.size();
    }
    return draw_count && plan.pass ? std::optional(std::move(plan)) : std::nullopt;
} catch(...) {return {};}

void PrivatePackedWriterCache::forget_pass(VkRenderPass pass) noexcept {
    std::erase_if(m_writers,[&](const auto& row){return row.second.native_pass==pass;});
    m_passes.erase(pass);
}

} // namespace detroitvr
