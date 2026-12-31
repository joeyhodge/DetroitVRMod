#include "runtime/StockEyeResolve.hpp"
#include "shaders/generated/StockEyeResolveSpirv.hpp"
#include "shaders/generated/StockReconstructSpirv.hpp"
#include "shaders/generated/StockFidelityFxSpirv.hpp"

namespace detroitvr::gpu {
#define DVR_VK(name) auto name=fn<PFN_##name>(#name); if(!name) return false

bool Resolve::warm(VkDevice d,PFN_vkGetDeviceProcAddr proc) {
    if(!d || !proc || device) return false;
    device=d;
    get=proc;
    copy=fn<PFN_vkCmdCopyBuffer>("vkCmdCopyBuffer");
    bind=fn<PFN_vkCmdBindPipeline>("vkCmdBindPipeline");
    descriptor=fn<PFN_vkCmdBindDescriptorSets>("vkCmdBindDescriptorSets");
    push=fn<PFN_vkCmdPushConstants>("vkCmdPushConstants");
    dispatch=fn<PFN_vkCmdDispatch>("vkCmdDispatch");
    barrier=fn<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier");
    if(!copy || !bind || !descriptor || !push || !dispatch || !barrier) return false;
    DVR_VK(vkCreateDescriptorSetLayout);
    DVR_VK(vkCreateDescriptorPool);
    DVR_VK(vkAllocateDescriptorSets);
    DVR_VK(vkUpdateDescriptorSets);
    update=vkUpdateDescriptorSets;
    DVR_VK(vkCreatePipelineLayout);
    DVR_VK(vkCreateShaderModule);
    DVR_VK(vkDestroyShaderModule);
    DVR_VK(vkCreateComputePipelines);
    const VkDescriptorSetLayoutBinding bindings[]{
        {0,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT},
        {1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT},
        {2,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT},
        {3,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT}};
    VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    sl.pBindings=bindings;sl.bindingCount=4;
    if(vkCreateDescriptorSetLayout(device,&sl,nullptr,&layout)!=VK_SUCCESS) return false;
    VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,8};
    VkDescriptorPoolCreateInfo pc{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pc.maxSets=2;pc.poolSizeCount=1;pc.pPoolSizes=&size;
    if(vkCreateDescriptorPool(device,&pc,nullptr,&pool)!=VK_SUCCESS) return false;
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool=pool;ai.descriptorSetCount=1;ai.pSetLayouts=&layout;
    if(vkAllocateDescriptorSets(device,&ai,&set)!=VK_SUCCESS) return false;
    if(vkAllocateDescriptorSets(device,&ai,&alternate)!=VK_SUCCESS) return false;
    VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(Shape)};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount=1;pl.pSetLayouts=&layout;pl.pushConstantRangeCount=1;pl.pPushConstantRanges=&range;
    if(vkCreatePipelineLayout(device,&pl,nullptr,&pipeline_layout)!=VK_SUCCESS) return false;
    VkShaderModuleCreateInfo shader{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    shader.codeSize=shaders::kStockEyeResolveSpirv.size()*sizeof(uint32_t);
    shader.pCode=shaders::kStockEyeResolveSpirv.data();
    VkShaderModule module{};
    if(vkCreateShaderModule(device,&shader,nullptr,&module)!=VK_SUCCESS) return false;
    VkComputePipelineCreateInfo cp{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    cp.layout=pipeline_layout;
    cp.stage.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cp.stage.stage=VK_SHADER_STAGE_COMPUTE_BIT;
    cp.stage.module=module;
    cp.stage.pName="main";
    const auto status=vkCreateComputePipelines(device,VK_NULL_HANDLE,1,&cp,nullptr,&pipeline);
    vkDestroyShaderModule(device,module,nullptr);
    return status==VK_SUCCESS && pipeline;
}
// Descriptor set and compute pipeline belong to the XR device, not
// a particular Detroit resolution. Only the buffers change on resize.
bool Resolve::prepare(VkDevice d,PFN_vkGetDeviceProcAddr proc,const VkPhysicalDeviceMemoryProperties& props,
                      VkDeviceSize per_eye,bool motion,VkDeviceSize requested_output,bool use_fidelity) {
    if(!per_eye || per_eye>64ull*1024*1024 || bytes || (!device && !warm(d,proc))) return false;
    if(!pipeline || d!=device || get!=proc) return false;
    if(requested_output) {
        if(requested_output<per_eye || requested_output>64ull*1024*1024 || requested_output%4) return false;
        write_constants=fn<PFN_vkCmdUpdateBuffer>("vkCmdUpdateBuffer");
        fx_requested=motion && use_fidelity;
        if(!reconstruct || (fx_requested && !fidelity)) {
            DVR_VK(vkCreateShaderModule);
            DVR_VK(vkDestroyShaderModule);
            DVR_VK(vkCreateComputePipelines);
            auto build=[&](const auto& code,VkPipeline& target,bool row=false,bool extra=true) {
                if(target) return true;
                VkShaderModuleCreateInfo shader{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
                shader.codeSize=code.size()*sizeof(uint32_t);
                shader.pCode=code.data();
                VkShaderModule module{};
                if(vkCreateShaderModule(device,&shader,nullptr,&module)!=VK_SUCCESS) return false;
                VkComputePipelineCreateInfo cp{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
                cp.layout=pipeline_layout;
                cp.stage={VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
                cp.stage.stage=VK_SHADER_STAGE_COMPUTE_BIT;
                cp.stage.module=module;cp.stage.pName="main";
                const VkBool32 flags[]{VK_TRUE,extra ? VK_TRUE:VK_FALSE};
                const VkSpecializationMapEntry items[]{{0,0,sizeof(VkBool32)},{1,sizeof(VkBool32),sizeof(VkBool32)}};
                const VkSpecializationInfo specialization{2,items,sizeof(flags),flags};
                if(row) cp.stage.pSpecializationInfo=&specialization;
                VkPipeline result_pipeline{};
                const auto status=vkCreateComputePipelines(device,VK_NULL_HANDLE,1,&cp,nullptr,&result_pipeline);
                vkDestroyShaderModule(device,module,nullptr);
                if(status!=VK_SUCCESS || !result_pipeline) return false;
                target=result_pipeline;
                return true;
            };
            if(!build(shaders::kStockReconstructSpirv,reconstruct)) return false;
            if(fx_requested && build(shaders::kStockFidelityFxSpirv,fidelity) &&
               build(shaders::kStockFidelityFxSpirv,fidelity_row,true))
                build(shaders::kStockFidelityFxSpirv,fidelity_row_base,true,false);
        }
    }
    bytes=per_eye;
    output_bytes=requested_output ? requested_output : bytes;
    DVR_VK(vkCreateBuffer);
    DVR_VK(vkGetBufferMemoryRequirements);
    DVR_VK(vkAllocateMemory);
    DVR_VK(vkBindBufferMemory);
    const auto create=[&](VkBufferUsageFlags use,VkBuffer& buf,VkDeviceMemory& mem) {
        VkBufferCreateInfo b{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        b.size=2*(use==VK_BUFFER_USAGE_TRANSFER_DST_BIT ? bytes : output_bytes);
        b.usage=use|VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        if(vkCreateBuffer(device,&b,nullptr,&buf)!=VK_SUCCESS) return false;
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device,buf,&req);
        uint32_t idx=0;
        for(;idx<props.memoryTypeCount;++idx) {
            auto flags=props.memoryTypes[idx].propertyFlags;
            if((req.memoryTypeBits&(1u<<idx)) && (flags&VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) &&
               !(flags&(VK_MEMORY_PROPERTY_PROTECTED_BIT|VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT))) break;
        }
        if(idx>=props.memoryTypeCount) return false;
        VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,nullptr,req.size,idx};
        return vkAllocateMemory(device,&info,nullptr,&mem)==VK_SUCCESS &&
            vkBindBufferMemory(device,buf,mem,0)==VK_SUCCESS;
    };
    if(!create(VK_BUFFER_USAGE_TRANSFER_DST_BIT,source,input_mem) ||
       !create(VK_BUFFER_USAGE_TRANSFER_SRC_BIT,result,output_mem)) return false;

    if(motion && !create(VK_BUFFER_USAGE_TRANSFER_SRC_BIT,previous,previous_mem)) {
        if(previous) fn<PFN_vkDestroyBuffer>("vkDestroyBuffer")(device,previous,nullptr);
        if(previous_mem) fn<PFN_vkFreeMemory>("vkFreeMemory")(device,previous_mem,nullptr);
        previous={};previous_mem={};
    }
    // The two output bindings are private and invariant until a resize.
    // Imported input lanes, in contrast, must be rebound on every submit.
    const auto outputs=[&](VkDescriptorSet dst,VkBuffer out,VkBuffer history_buffer) {
        VkDescriptorBufferInfo info[]{{out,0,2*output_bytes},{history_buffer,0,2*output_bytes}};
        VkWriteDescriptorSet writes[2]{};
        for(unsigned i=0;i<2;++i) {
            auto& w=writes[i];
            w.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w.dstSet=dst; w.dstBinding=1+2*i; w.descriptorCount=1;
            w.descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            w.pBufferInfo=info+i;
        }
        update(device,2,writes,0,nullptr);
    };
    outputs(set,result,previous ? previous : result);
    if(previous) outputs(alternate,previous,result);
    return true;
}
#undef DVR_VK

void Resolve::release() {
    if(fidelity_row_base) fn<PFN_vkDestroyPipeline>("vkDestroyPipeline")(device,fidelity_row_base,nullptr);
    if(fidelity_row) fn<PFN_vkDestroyPipeline>("vkDestroyPipeline")(device,fidelity_row,nullptr);
    if(fidelity) fn<PFN_vkDestroyPipeline>("vkDestroyPipeline")(device,fidelity,nullptr);
    if(reconstruct) fn<PFN_vkDestroyPipeline>("vkDestroyPipeline")(device,reconstruct,nullptr);
    if(pipeline) fn<PFN_vkDestroyPipeline>("vkDestroyPipeline")(device,pipeline,nullptr);
    if(pipeline_layout) fn<PFN_vkDestroyPipelineLayout>("vkDestroyPipelineLayout")(device,pipeline_layout,nullptr);
    if(pool) fn<PFN_vkDestroyDescriptorPool>("vkDestroyDescriptorPool")(device,pool,nullptr);
    if(layout) fn<PFN_vkDestroyDescriptorSetLayout>("vkDestroyDescriptorSetLayout")(device,layout,nullptr);
    release_images();
    *this={};
}

void Resolve::release_images() {
    for(auto buf:{source,result,previous}) if(buf) fn<PFN_vkDestroyBuffer>("vkDestroyBuffer")(device,buf,nullptr);
    for(auto mem:{input_mem,output_mem,previous_mem}) if(mem) fn<PFN_vkFreeMemory>("vkFreeMemory")(device,mem,nullptr);
    source=result=previous={};
    input_mem=output_mem=previous_mem={};
    history={};
    budget={};
    bytes=output_bytes=0;
    reconstruction_mode=0;
    fx_requested=fx_dispatched=fx_row=false;
    temporal=expand=clarity=false;
}

void Resolve::record(VkCommandBuffer cmd,const std::array<VkBuffer,2>& inputs,
                     const std::array<VkDeviceSize,2>& offsets,bool packed,Shape shape,bool direct,bool mono,const HudPlan& hud) {
    const auto order=[&](VkPipelineStageFlags from,VkPipelineStageFlags to,VkAccessFlags before,VkAccessFlags after) {
        VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        b.srcAccessMask=before;b.dstAccessMask=after;
        barrier(cmd,from,to,0,1,&b,0,nullptr,0,nullptr);
    };
    constexpr auto compute=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    constexpr auto transfer=VK_PIPELINE_STAGE_TRANSFER_BIT;
    // Neighbor motion reads require a fully retired, separate history.
    // Order last use of both buffers, including the preceding pair's XR copy.
    order(compute|transfer|VK_PIPELINE_STAGE_HOST_BIT,transfer|compute,
        VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_HOST_WRITE_BIT,
        VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_TRANSFER_WRITE_BIT|VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT);
    // The previous XR submission fence has retired before command buffer
    // reset. Update the two input bindings now, never while a pair is pending.
    // Separate views avoid unaligned offsets for odd-sized stereo captures.
    const bool shared=packed || mono;
    if(shape.guidance && (!direct || !packed || !shape.dst_height || !previous ||
       bytes<sizeof(reconstruction::Transform) || !write_constants)) {
        shape.guidance=shape.reuse=0;
    }
    if(shape.guidance && shape.reuse) {
        // Direct input leaves the local staging buffer idle. Reuse it for
        // both per-eye transforms rather than an additional descriptor set.
        write_constants(cmd,source,0,sizeof(history.transform),&history.transform);
        order(transfer,compute,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT);
    }
    if(!direct) {
        for(unsigned i=0;i<(shared ? 1u : 2u);++i) {
            VkBufferCopy region{offsets[i],i*bytes,bytes};
            copy(cmd,inputs[i],source,1,&region);
        }
        order(transfer,compute,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT);
    } else if(!shared) shape.right0-=shape.stride;
    if(previous) {
        std::swap(set,alternate);
        std::swap(previous,result);
        std::swap(previous_mem,output_mem);
    } else shape.motion=0;
    VkDescriptorBufferInfo buffers[2]{};
    VkWriteDescriptorSet writes[2]{};
    for(unsigned i=0;i<2;++i) {
        buffers[i]=direct ? VkDescriptorBufferInfo{inputs[shared ? 0u : i],0,bytes} :
                                 VkDescriptorBufferInfo{source,0,2*bytes};
        if(shape.guidance) {
            if(!i) buffers[i].range=bytes*(1+shape.guidance);
            else buffers[i]={source,0,sizeof(history.transform)};
        }
        auto& w=writes[i];
        w.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w.dstSet=set;
        w.dstBinding=i*2;
        w.descriptorCount=1;
        w.descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        w.pBufferInfo=&buffers[i];
    }
    update(device,2,writes,0,nullptr);
    fx_dispatched=fx_requested && fidelity && shape.guidance==2 && shape.reuse &&
        !mono && !shape.vignette && (shape.dst_width>shape.width || shape.dst_height>shape.height);
    bool row=fidelity_row && shape.dst_height==shape.height && shape.dst_width>shape.width;
    if(fx_dispatched) for(int i=0;i<4;++i) {
        const float shift=history.transform.sample_uv[i]*(i%2 ? shape.height:shape.width);
        if(!(std::abs(shift)<=.501f)) fx_dispatched=false;
        if(shift!=0.f) row=false;
    }
    fx_row=fx_dispatched && row;
    const auto row_pipeline=fidelity_row_base && shape.native_light<=1 ? fidelity_row_base : fidelity_row;
    bind(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,fx_dispatched ? (row ? row_pipeline:fidelity) :
         shape.dst_height ? reconstruct : pipeline);
    descriptor(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline_layout,0,1,&set,0,nullptr);
    push(cmd,pipeline_layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(shape),&shape);
    dispatch(cmd,(shape.dst_width+15)/16,(shape.rows()+7)/8,mono ? 1u : 2u);
    if(shape.dst_height && shape.full_width && packed && !mono && hud.count) {
        // Late HUD patches never access history or jitter. Avoid running
        // them through the more register-heavy temporal pipeline.
        if(fx_dispatched) bind(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,reconstruct);
        // Disjoint output ranges: no cross-dispatch dependency or new image.
        for(unsigned i=0;i<hud.count;i++) {
            const auto& patch=hud.patches[i];
            const auto l=patch.rects[0].extent,r=patch.rects[1].extent;
            shape.reserved=patch.offset;
            shape.overlay=patch.masks;
            push(cmd,pipeline_layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(shape),&shape);
            dispatch(cmd,(std::max(l.width,r.width)+15)/16,(std::max(l.height,r.height)+7)/8,2);
        }
    }
    order(compute,transfer,VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT);
}
} // namespace detroitvr::gpu
