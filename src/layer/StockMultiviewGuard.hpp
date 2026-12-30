#pragma once
#include "shaders/generated/StockMultiviewGuardSpirv.hpp"
#include <vulkan/vulkan.h>
#include <array>
#include <span>
#include <vector>

// These functions come from the next layer, never the game's entry points.
#define DVR_MV_GUARD_CALLS(X) X(CreateDescriptorSetLayout) X(DestroyDescriptorSetLayout) \
    X(CreatePipelineLayout) X(DestroyPipelineLayout) X(CreateShaderModule) X(DestroyShaderModule) \
    X(CreateComputePipelines) X(DestroyPipeline) X(CreateDescriptorPool) X(DestroyDescriptorPool) \
    X(AllocateDescriptorSets) X(UpdateDescriptorSets) X(CreateBuffer) X(DestroyBuffer) \
    X(GetBufferMemoryRequirements) X(BindBufferMemory) X(MapMemory) X(UnmapMemory) \
    X(CmdCopyBuffer) X(CmdFillBuffer) X(CmdPushConstants) X(CmdDispatch) X(CmdDrawIndexedIndirect)

namespace detroitvr::mv {
struct IndirectInputs {
    static constexpr uint32_t capacity=4096, flags=16;
    static constexpr VkDeviceSize stride=sizeof(VkDrawIndexedIndirectCommand);
    static constexpr VkDeviceSize base=flags*4, bytes=base+capacity*stride;
    static_assert(stride==20);
    struct Run { VkBuffer source; uint32_t first,count; };
    std::array<Run,32> runs{};
    unsigned used{};
    bool repacked{};
    std::vector<VkBufferCopy> regions;

    bool append(VkBuffer b,VkDeviceSize size,VkDeviceSize offset,uint32_t count,uint32_t step) {
        if(!b || !count || count>32 || count>capacity-regions.size() || step%4 ||
           (count>1 && step<stride) || offset%4 || offset>size ||
           VkDeviceSize(count-1)*step+stride>size-offset) return false;
        // Keep the same order as Draw::record, even when a later secondary
        // switches back to an earlier source. One verdict covers all runs.
        if(!used || b!=runs[used-1].source) {
            if(used==runs.size()) return false;
            runs[used++]={b,uint32_t(regions.size()),0};
        }
        runs[used-1].count+=count;
        repacked|=step!=32;
        for(unsigned j=0;j<count;++j)
            regions.push_back({offset+VkDeviceSize(step)*j,base+regions.size()*stride,stride});
        return true;
    }
};

struct GuardPipeline {
    VkDescriptorSetLayout layout{};
    VkPipelineLayout pipelineLayout{};
    VkPipeline pipeline{};
    VkDescriptorPool pool{};
    static constexpr unsigned maxOwners=32;
    template<class Api> void release(const Api& a,VkDevice d) noexcept {
        if(pool) a.DestroyDescriptorPool(d,pool,nullptr);
        if(pipeline) a.DestroyPipeline(d,pipeline,nullptr);
        if(pipelineLayout) a.DestroyPipelineLayout(d,pipelineLayout,nullptr);
        if(layout) a.DestroyDescriptorSetLayout(d,layout,nullptr);
        *this={};
    }
    template<class Api> bool create(const Api& a,VkDevice d) noexcept {
        constexpr auto compute=VK_SHADER_STAGE_COMPUTE_BIT;
        constexpr auto type=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        VkDescriptorSetLayoutBinding binding{0,type,1,compute,nullptr};
        VkDescriptorSetLayoutCreateInfo set{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,1,&binding};
        if(a.CreateDescriptorSetLayout(d,&set,nullptr,&layout)!=VK_SUCCESS) {layout={};return false;}
        VkDescriptorPoolSize poolSize{type,maxOwners};
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,maxOwners,1,&poolSize};
        if(a.CreateDescriptorPool(d,&pi,nullptr,&pool)!=VK_SUCCESS) {pool={};return false;}
        VkPushConstantRange pc{compute,0,12};
        VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&layout,1,&pc};
        if(a.CreatePipelineLayout(d,&li,nullptr,&pipelineLayout)!=VK_SUCCESS) {pipelineLayout={};return false;}
        auto& code=shaders::kStockMultiviewGuardSpirv;
        VkShaderModuleCreateInfo si{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,nullptr,0,code.size()*4,code.data()};
        VkShaderModule shader{};
        if(a.CreateShaderModule(d,&si,nullptr,&shader)!=VK_SUCCESS) return false;
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage={VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,compute,shader,"main"};
        ci.layout=pipelineLayout;
        auto result=a.CreateComputePipelines(d,{},1,&ci,nullptr,&pipeline);
        a.DestroyShaderModule(d,shader,nullptr);
        return result==VK_SUCCESS;
    }
};

// One buffer per non-simultaneous primary. The GPU makes the decision; no
// CPU or queue wait is needed. The CPU reads verdicts only on legal reuse.
struct GuardBuffer {
    VkBuffer buffer{};
    VkDeviceMemory memory{};
    VkDescriptorSet set{};
    uint32_t* verdicts{};
    uint32_t slots{};
    template<class Api> void release(const Api& a,VkDevice d) noexcept {
        if(verdicts) a.UnmapMemory(d,memory);
        if(buffer) a.DestroyBuffer(d,buffer,nullptr);
        if(memory) a.FreeMemory(d,memory,nullptr);
        *this={};
    }
    template<class Api> bool create(const Api& a,VkDevice d,const VkPhysicalDeviceMemoryProperties& props,
                                    const GuardPipeline& pipeline) noexcept {
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size=IndirectInputs::bytes;
        info.usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT|
            VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT;
        if(a.CreateBuffer(d,&info,nullptr,&buffer)!=VK_SUCCESS) {buffer={};return false;}
        VkMemoryRequirements req{};
        a.GetBufferMemoryRequirements(d,buffer,&req);
        constexpr auto wanted=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        for(unsigned j=0;j<props.memoryTypeCount;++j) {
            if(!(req.memoryTypeBits&(1u<<j)) || (props.memoryTypes[j].propertyFlags&wanted)!=wanted) continue;
            VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,nullptr,{},buffer};
            VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,&dedicated,req.size,j};
            if(a.AllocateMemory(d,&alloc,nullptr,&memory)!=VK_SUCCESS) {memory={};return false;}
            if(a.BindBufferMemory(d,buffer,memory,0)!=VK_SUCCESS) return false;
            void* mapped{};
            if(a.MapMemory(d,memory,0,req.size,0,&mapped)!=VK_SUCCESS) return false;
            verdicts=static_cast<uint32_t*>(mapped);
            break;
        }
        if(!verdicts) return false;
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,pipeline.pool,1,&pipeline.layout};
        if(a.AllocateDescriptorSets(d,&ai,&set)!=VK_SUCCESS) return false;
        VkDescriptorBufferInfo data{buffer,0,info.size};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,set,0,0,1,
                                   VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&data,nullptr};
        a.UpdateDescriptorSets(d,1,&write,0,nullptr);
        return true;
    }
    bool available() const noexcept {return set && slots<IndirectInputs::flags;}
    template<class Api> unsigned record(const Api& a,VkCommandBuffer cb,const GuardPipeline& pipeline,
                                       const IndirectInputs& src,uint32_t limit) noexcept {
        const unsigned slot=slots++;
        verdicts[slot]=~0u;
        auto sync=[&](VkPipelineStageFlags from,VkPipelineStageFlags to,VkAccessFlags old,VkAccessFlags next) {
            VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,old,next};
            a.CmdPipelineBarrier(cb,from,to,0,1,&barrier,0,nullptr,0,nullptr);
        };
        constexpr auto transfer=VK_PIPELINE_STAGE_TRANSFER_BIT,compute=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        constexpr auto reads=VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT|VK_PIPELINE_STAGE_CONDITIONAL_RENDERING_BIT_EXT;
        sync(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,transfer,VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT,
             VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_TRANSFER_WRITE_BIT);
        a.CmdFillBuffer(cb,buffer,4*slot,4,0);
        const auto n=uint32_t(src.regions.size());
        for(unsigned i=0;i<src.used;++i) {
            const auto& r=src.runs[i];
            a.CmdCopyBuffer(cb,r.source,buffer,r.count,src.regions.data()+r.first);
        }
        sync(transfer,compute,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT);
        a.CmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline.pipeline);
        a.CmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline.pipelineLayout,0,1,&set,0,nullptr);
        const uint32_t pc[]{n,limit,slot};
        a.CmdPushConstants(cb,pipeline.pipelineLayout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof pc,pc);
        a.CmdDispatch(cb,(n+63)/64,1,1);
        sync(transfer|compute,reads|VK_PIPELINE_STAGE_HOST_BIT,VK_ACCESS_TRANSFER_WRITE_BIT|VK_ACCESS_SHADER_WRITE_BIT,
             VK_ACCESS_INDIRECT_COMMAND_READ_BIT|VK_ACCESS_CONDITIONAL_RENDERING_READ_BIT_EXT|VK_ACCESS_HOST_READ_BIT);
        return slot;
    }
    template<class Api> void condition(const Api& a,VkCommandBuffer cb,unsigned slot,bool multiview) const noexcept {
        VkConditionalRenderingBeginInfoEXT info{VK_STRUCTURE_TYPE_CONDITIONAL_RENDERING_BEGIN_INFO_EXT};
        info.buffer=buffer;info.offset=slot*4;
        if(multiview) info.flags=VK_CONDITIONAL_RENDERING_INVERTED_BIT_EXT;
        a.CmdBeginConditionalRenderingEXT(cb,&info);
    }
};
} // namespace detroitvr::mv
