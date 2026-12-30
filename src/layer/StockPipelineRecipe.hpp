#pragma once
#include <vulkan/vulkan.h>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <type_traits>
#include <unordered_map>

namespace detroitvr::atlas::prewarm {
// Do not hash the app's pointers or guess compatibility from a shader hash.
// Serialize only fixed state and the lifetime IDs of independently pinned
// objects. A hash collision in the index still requires full byte equality.
struct Key {
    std::string bytes;
    template<class T> void append(const T& value) {
        static_assert(std::is_trivially_copyable_v<T> && !std::is_pointer_v<T>);
        bytes.append(reinterpret_cast<const char*>(&value),sizeof(value));
    }
    template<class T> void array(const T* data,uint32_t count) {
        append(count);
        if(count) bytes.append(reinterpret_cast<const char*>(data),sizeof(T)*count);
    }
};

struct Layout {
    VkDevice device{};
    VkPipelineLayout handle{};
    PFN_vkDestroyPipelineLayout destroy{};
    uint64_t id{};
    ~Layout() {if(handle) destroy(device,handle,nullptr);}
};

// Only ordinary single-subpass render passes can enter the private pool.
// Create an exact sibling while all of the application's data is live.
// Neither the driver's original handle nor any of the arrays are borrowed.
struct PassPool {
    std::unordered_map<std::string,VkRenderPass> copies;
    template<class Api> VkRenderPass pin(const Api& api,VkDevice device,const VkRenderPassCreateInfo& ci) {
        if(ci.pNext || ci.flags || ci.attachmentCount>9 || !ci.attachmentCount || !ci.pAttachments ||
           ci.subpassCount!=1 || !ci.pSubpasses || ci.dependencyCount>16 ||
           (ci.dependencyCount && !ci.pDependencies)) return {};
        const auto& s=ci.pSubpasses[0];
        if(s.flags || s.pipelineBindPoint!=VK_PIPELINE_BIND_POINT_GRAPHICS || s.inputAttachmentCount ||
           s.preserveAttachmentCount || s.pResolveAttachments || !s.pDepthStencilAttachment ||
           s.colorAttachmentCount!=ci.attachmentCount-1 || (s.colorAttachmentCount && !s.pColorAttachments))
            return {};
        Key k;
        k.array(ci.pAttachments,ci.attachmentCount);
        k.array(ci.pDependencies,ci.dependencyCount);
        k.append(*s.pDepthStencilAttachment);
        k.array(s.pColorAttachments,s.colorAttachmentCount);
        if(auto i=copies.find(k.bytes);i!=copies.end()) return i->second;
        if(copies.size()>=96) return {};
        auto& slot=copies[std::move(k.bytes)];
        VkRenderPass copy{};
        if(api.CreateRenderPass(device,&ci,nullptr,&copy)==VK_SUCCESS) slot=copy;
        return slot;
    }
    template<class Api> void close(const Api& api,VkDevice device) {
        for(const auto& e:copies) if(e.second) api.DestroyRenderPass(device,e.second,nullptr);
        copies.clear();
    }
};

// The copy is address-stable. All driver pointers in info refer to this
// allocation or a literal. clone() installs our own shader modules.
struct Recipe {
    VkGraphicsPipelineCreateInfo info{};
    VkPipelineShaderStageCreateInfo stages[2]{};
    VkPipelineVertexInputStateCreateInfo vertices{};
    VkPipelineViewportStateCreateInfo viewport{};
    VkPipelineDynamicStateCreateInfo dynamic{};
    VkPipelineRasterizationStateCreateInfo raster{};
    VkPipelineInputAssemblyStateCreateInfo assembly{};
    VkPipelineMultisampleStateCreateInfo sampling{};
    VkPipelineDepthStencilStateCreateInfo depth{};
    VkPipelineColorBlendStateCreateInfo blend{};
    VkVertexInputBindingDescription bindings[15]{};
    VkVertexInputAttributeDescription attributes[14]{};
    VkDynamicState states[16]{};
    VkPipelineColorBlendAttachmentState layers[8]{};
    VkSampleMask mask{};
    VkSpecializationInfo spec{};
    VkSpecializationMapEntry entries[32]{};
    alignas(16) std::byte constants[256]{};
    std::shared_ptr<const Layout> layout;
    Recipe()=default;
    Recipe(const Recipe&)=delete;
    Recipe& operator=(const Recipe&)=delete;

    bool capture(const VkGraphicsPipelineCreateInfo& ci,unsigned vs,unsigned colors,
                 std::shared_ptr<const Layout> pin,VkRenderPass pass) noexcept {
        if(!pin || !pin->handle || !pass || ci.subpass || ci.pNext || ci.flags ||
           !ci.pStages || !ci.stageCount || ci.stageCount>2 || vs>=ci.stageCount ||
           ci.pStages[vs].stage!=VK_SHADER_STAGE_VERTEX_BIT || ci.pStages[vs].pSpecializationInfo ||
           !ci.pVertexInputState || !ci.pDynamicState || !ci.pRasterizationState ||
           ci.pRasterizationState->rasterizerDiscardEnable || !ci.pInputAssemblyState ||
           !ci.pMultisampleState || !ci.pViewportState || !ci.pDepthStencilState ||
           colors>std::size(layers) || (colors && !ci.pColorBlendState)) return false;
        vertices=*ci.pVertexInputState;
        dynamic=*ci.pDynamicState;
        viewport=*ci.pViewportState;
        raster=*ci.pRasterizationState;
        assembly=*ci.pInputAssemblyState;
        sampling=*ci.pMultisampleState;
        depth=*ci.pDepthStencilState;
        if(vertices.pNext || dynamic.pNext || viewport.pNext || raster.pNext || assembly.pNext ||
           sampling.pNext || depth.pNext || viewport.viewportCount!=1 || viewport.scissorCount!=1 ||
           sampling.rasterizationSamples!=VK_SAMPLE_COUNT_1_BIT ||
           assembly.topology==VK_PRIMITIVE_TOPOLOGY_PATCH_LIST ||
           vertices.vertexBindingDescriptionCount>std::size(bindings) ||
           vertices.vertexAttributeDescriptionCount>std::size(attributes) ||
           (vertices.vertexBindingDescriptionCount && !vertices.pVertexBindingDescriptions) ||
           (vertices.vertexAttributeDescriptionCount && !vertices.pVertexAttributeDescriptions) ||
           dynamic.dynamicStateCount>std::size(states) || !dynamic.pDynamicStates) return false;
        bool vp=false,sc=false;
        for(unsigned i=0;i<dynamic.dynamicStateCount;++i) {
            const auto d=states[i]=dynamic.pDynamicStates[i];
            vp|=d==VK_DYNAMIC_STATE_VIEWPORT;
            sc|=d==VK_DYNAMIC_STATE_SCISSOR;
            if(d==VK_DYNAMIC_STATE_VERTEX_INPUT_EXT || d==VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE)
                return false;
        }
        if(!vp || !sc) return false;
        if(vertices.vertexBindingDescriptionCount)
            std::copy_n(vertices.pVertexBindingDescriptions,vertices.vertexBindingDescriptionCount,bindings);
        if(vertices.vertexAttributeDescriptionCount)
            std::copy_n(vertices.pVertexAttributeDescriptions,vertices.vertexAttributeDescriptionCount,attributes);
        for(unsigned i=0;i<vertices.vertexBindingDescriptionCount;++i) if(bindings[i].binding==15) return false;
        for(unsigned i=0;i<vertices.vertexAttributeDescriptionCount;++i) if(attributes[i].location>=14) return false;
        vertices.pVertexBindingDescriptions=bindings;
        vertices.pVertexAttributeDescriptions=attributes;
        dynamic.pDynamicStates=states;
        viewport.pViewports=nullptr;
        viewport.pScissors=nullptr;
        if(sampling.pSampleMask) {mask=*sampling.pSampleMask;sampling.pSampleMask=&mask;}
        if(colors) {
            blend=*ci.pColorBlendState;
            if(blend.pNext || blend.attachmentCount!=colors || !blend.pAttachments) return false;
            std::copy_n(blend.pAttachments,colors,layers);
            blend.pAttachments=layers;
        }
        for(unsigned i=0;i<ci.stageCount;++i) {
            auto& s=stages[i];
            s=ci.pStages[i];
            if(s.pNext || !s.pName || std::strcmp(s.pName,"main") ||
               (i!=vs && s.stage!=VK_SHADER_STAGE_FRAGMENT_BIT)) return false;
            s.pName="main";s.module={};
            if(s.pSpecializationInfo) {
                spec=*s.pSpecializationInfo;
                if(spec.dataSize>sizeof constants || spec.mapEntryCount>std::size(entries) ||
                   !spec.pData || !spec.pMapEntries) return false;
                std::copy_n(spec.pMapEntries,spec.mapEntryCount,entries);
                std::memcpy(constants,spec.pData,spec.dataSize);
                spec.pMapEntries=entries;spec.pData=constants;
                s.pSpecializationInfo=&spec;
            }
        }
        layout=std::move(pin);
        info=ci;
        info.pStages=stages;
        info.pVertexInputState=&vertices;
        info.pInputAssemblyState=&assembly;
        info.pTessellationState=nullptr;
        info.pViewportState=&viewport;
        info.pRasterizationState=&raster;
        info.pMultisampleState=&sampling;
        info.pDepthStencilState=&depth;
        info.pColorBlendState=colors ? &blend : nullptr;
        info.pDynamicState=&dynamic;
        info.layout=layout->handle;
        info.renderPass=pass;
        info.basePipelineHandle={};info.basePipelineIndex=-1;
        return true;
    }

    std::string key(uint64_t vsId,uint64_t fsId,VkRenderPass paired) const {
        Key k;
        k.bytes.reserve(512);
        k.append(vsId);k.append(fsId);k.append(layout->id);
        k.append(uint64_t(uintptr_t(info.renderPass)));k.append(uint64_t(uintptr_t(paired)));
        k.append(info.stageCount);
        for(unsigned i=0;i<info.stageCount;++i) {
            k.append(stages[i].stage);k.append(stages[i].flags);
        }
        k.array(entries,spec.mapEntryCount); k.array(constants,uint32_t(spec.dataSize));
        k.append(vertices.flags); k.array(bindings,vertices.vertexBindingDescriptionCount);
        k.array(attributes,vertices.vertexAttributeDescriptionCount);
        k.append(viewport.flags);k.append(dynamic.flags);k.array(states,dynamic.dynamicStateCount);
        k.append(raster);k.append(assembly);k.append(depth);
        auto ms=sampling;ms.pSampleMask=nullptr;
        k.append(ms);k.append(sampling.pSampleMask ? mask : VkSampleMask(~0u));
        auto color=blend;color.pAttachments=nullptr;
        k.append(color);k.array(layers,blend.attachmentCount);
        return std::move(k.bytes);
    }
};
} // namespace detroitvr::atlas::prewarm
