#include "engine/PrivateDisplayRaster.hpp"
#include "engine/PrivateDisplayGeometry.hpp"

#include <array>
#include <cstdlib>
#include <iostream>
#include <limits>

using namespace detroitvr;
namespace {
void require(bool value, const char* why) {
    if (!value) { std::cerr << why << '\n'; std::exit(1); }
}
struct Fixture {
    VkViewport viewport{0,0,1920,1080,0,1};
    VkRect2D scissor{{0,0},{1920,1080}};
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    VkPipelineViewportStateCreateInfo viewports{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState attachment{};
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    std::array<VkDynamicState,7> states{VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR,
        VK_DYNAMIC_STATE_DEPTH_BIAS,VK_DYNAMIC_STATE_BLEND_CONSTANTS,VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
        VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,VK_DYNAMIC_STATE_STENCIL_REFERENCE};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    VkSampleMask mask{1};
    Fixture() {
        assembly.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
        viewports.viewportCount=viewports.scissorCount=1;
        viewports.pViewports=&viewport; viewports.pScissors=&scissor;
        raster.polygonMode=VK_POLYGON_MODE_FILL;
        samples.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT; samples.pSampleMask=&mask;
        attachment.colorWriteMask=15; blend.attachmentCount=1; blend.pAttachments=&attachment;
        dynamic.dynamicStateCount=7; dynamic.pDynamicStates=states.data();
        info.pInputAssemblyState=&assembly; info.pViewportState=&viewports;
        info.pRasterizationState=&raster; info.pMultisampleState=&samples;
        info.pColorBlendState=&blend; info.pDepthStencilState=&depth;
    }
};
}
int main() {
    for(unsigned scenario{};scenario<7;++scenario) {
        Fixture ao;
        ao.assembly.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        ao.depth.depthTestEnable=ao.depth.depthWriteEnable=VK_TRUE;
        ao.depth.depthCompareOp=VK_COMPARE_OP_ALWAYS;
        ao.attachment.colorWriteMask=VK_COLOR_COMPONENT_R_BIT;
        if(scenario==1) ao.depth.depthCompareOp=VK_COMPARE_OP_LESS;
        if(scenario==2) ao.attachment.colorWriteMask=0;
        if(scenario==3) ao.attachment.blendEnable=VK_TRUE;
        if(scenario==4) ao.depth.stencilTestEnable=VK_TRUE;
        if(scenario==5) ao.info.pDepthStencilState=nullptr;
        if(scenario==6) ao.raster.rasterizerDiscardEnable=VK_TRUE;
        require(PrivateDisplayRasterPipeline::from(ao.info,ao.assembly.topology,false,true).valid==(scenario==0),
            "AO needs an unconditional red-channel write and depth ALWAYS");
    }
    for (unsigned scenario=0; scenario<31; ++scenario) {
        Fixture f;
        switch (scenario) {
        case 1: f.info.pNext=&f; break;
        case 2: f.assembly.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; break;
        case 3: f.assembly.primitiveRestartEnable=true; break;
        case 4: f.viewports.viewportCount=2; break;
        case 5: f.viewports.pScissors=nullptr; break;
        case 6: f.raster.rasterizerDiscardEnable=true; break;
        case 7: f.raster.depthClampEnable=true; break;
        case 8: f.raster.depthBiasEnable=true; break;
        case 9: f.raster.cullMode=VK_CULL_MODE_BACK_BIT; break;
        case 10: f.raster.polygonMode=VK_POLYGON_MODE_LINE; break;
        case 11: f.samples.rasterizationSamples=VK_SAMPLE_COUNT_2_BIT; break;
        case 12: f.samples.alphaToCoverageEnable=true; break;
        case 13: f.mask=0; break;
        case 14: f.blend.logicOpEnable=true; break;
        case 15: f.attachment.blendEnable=true; break;
        case 16: f.attachment.colorWriteMask=7; break;
        case 17: f.depth.depthTestEnable=true; break;
        case 18: f.depth.depthWriteEnable=true; break;
        case 19: f.depth.depthBoundsTestEnable=true; break;
        case 20: f.depth.stencilTestEnable=true; break;
        case 21: f.info.pDynamicState=&f.dynamic; f.states[0]=VK_DYNAMIC_STATE_CULL_MODE; break;
        case 22: f.info.pDynamicState=&f.dynamic; f.states[1]=VK_DYNAMIC_STATE_VIEWPORT; break;
        case 23: f.samples.pNext=&f; break;
        case 24: f.info.pRasterizationState=nullptr; break;
        case 25: f.assembly.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; break;
        case 26: f.info.flags=VK_PIPELINE_CREATE_VIEW_INDEX_FROM_DEVICE_INDEX_BIT; break;
        case 27: f.raster.sType=VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO; break;
        case 28: f.info.pDynamicState=&f.dynamic; f.states[6]=VK_DYNAMIC_STATE_STENCIL_WRITE_MASK; break;
        case 29: f.info.pDynamicState=&f.dynamic; f.raster.depthBiasEnable=true; break;
        case 30: f.info.pDynamicState=&f.dynamic; f.attachment.blendEnable=true; break;
        }
        require(PrivateDisplayRasterPipeline::from(f.info).valid==(scenario==0),"unsupported raster must not claim full extent");
    }
    Fixture f;
    const auto stat=PrivateDisplayRasterPipeline::from(f.info);
    f.info.pDynamicState=&f.dynamic;
    f.viewports.pViewports=nullptr; f.viewports.pScissors=nullptr;
    const auto dyn=PrivateDisplayRasterPipeline::from(f.info);
    require(dyn.valid && dyn.dynamic_viewport && dyn.dynamic_scissor,
        "captured 51742 fan pipeline with seven dynamic states and null creation arrays is valid");
    PrivateDisplayRasterCommands commands;
    commands.bound(&stat);
    require(commands.snapshot(stat)->covers_extent({1920,1080,1}),"static viewport/scissor copied, no borrowed creation pointers");
    commands.bound(&dyn);
    require(!commands.snapshot(dyn),"dynamic values must be set");
    commands.viewport=f.viewport; commands.viewport_after_bind=true;
    require(!commands.snapshot(dyn),"scissor cannot be inferred from viewport");
    commands.scissor=f.scissor; commands.scissor_after_bind=true;
    require(commands.snapshot(dyn)->covers_extent({1920,1080,1}),"actual dynamic state covers output extent");
    commands.bound(&dyn);
    require(commands.snapshot(dyn).has_value(),"dynamic to dynamic preserves defined values");
    commands.bound(&stat); commands.bound(&dyn);
    require(!commands.snapshot(dyn),"intervening static bind invalidates dynamic values");
    commands.bound(&stat); commands.viewport=f.viewport; commands.viewport_after_bind=true;
    require(!commands.snapshot(stat),"setter after static bind cannot be credited as static state");
    commands.bound(&dyn); commands.scissor=f.scissor; commands.scissor_after_bind=true;
    require(commands.snapshot(dyn).has_value(),"set between static and dynamic binds is valid");
    for (unsigned scenario=0; scenario<13; ++scenario) {
        PrivateDisplayRaster state{f.viewport,f.scissor};
        VkExtent3D extent{1920,1080,1};
        switch (scenario) {
        case 1: state.viewport.y=1080; state.viewport.height=-1080; break;
        case 2: state.viewport.width=1919; break;
        case 3: state.viewport.x=1; break;
        case 4: state.scissor.extent.width=1919; break;
        case 5: state.scissor.offset.y=1; break;
        case 6: state.viewport.height=-1080; break;
        case 7: state.viewport.minDepth=.1f; break;
        case 8: state.viewport.maxDepth=std::numeric_limits<float>::quiet_NaN(); break;
        case 9: state.viewport.width=std::numeric_limits<float>::infinity(); break;
        case 10: extent.width=0; break;
        case 11: extent.depth=2; break;
        case 12: state.viewport.width=1919.9999f; break;
        }
        require(state.covers_extent(extent)==(scenario<2),"exact finite raster extent, including negative Vulkan height");
    }
    for (unsigned scenario{};scenario<15;++scenario) {
        VkVertexInputBindingDescription binding{0,24,VK_VERTEX_INPUT_RATE_VERTEX};
        std::array<VkVertexInputAttributeDescription,2> attributes{{{0,0,VK_FORMAT_R32G32B32_SFLOAT,0},
            {8,0,VK_FORMAT_R32G32B32_SFLOAT,12}}};
        VkPipelineVertexInputStateCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        info.vertexBindingDescriptionCount=1;info.pVertexBindingDescriptions=&binding;
        info.vertexAttributeDescriptionCount=2;info.pVertexAttributeDescriptions=attributes.data();
        switch(scenario) {
        case 1: std::swap(attributes[0],attributes[1]); break;
        case 2: binding.stride=20; break;
        case 3: binding.inputRate=VK_VERTEX_INPUT_RATE_INSTANCE; break;
        case 4: attributes[0].format=VK_FORMAT_R32G32B32A32_SFLOAT; break;
        case 5: attributes[1].offset=16; break;
        case 6: attributes[1].location=0; break;
        case 7: attributes[1].binding=1; break;
        case 8: info.pNext=&f; break;
        case 9: info.flags=1; break;
        case 10: info.vertexBindingDescriptionCount=2; break;
        case 11: info.vertexAttributeDescriptionCount=1; break;
        case 12: info.pVertexBindingDescriptions=nullptr; break;
        case 13: info.pVertexAttributeDescriptions=nullptr; break;
        case 14: binding.binding=32; break;
        }
        require(PrivateDisplayVertexLayout::from(&info).valid==(scenario<2),"exact static original vertex layout only");
    }
    constexpr std::array<std::array<float,2>,4> corners{{{-1,-1},{1,-1},{1,1},{-1,1}}};
    for(unsigned start{};start<4;++start) for(unsigned step=1;step<4;step+=2) {
        std::array<float,24> vertices{};
        for(unsigned n{};n<4;++n) {vertices[n*6]=corners[(start+n*step)%4][0];vertices[n*6+1]=corners[(start+n*step)%4][1];}
        auto bytes=std::as_bytes(std::span(vertices));
        require(PrivateDisplayVertexLayout::covers_clip(bytes),"rotations and either fan winding cover clip");
        vertices[0]=std::numeric_limits<float>::quiet_NaN();
        require(!PrivateDisplayVertexLayout::covers_clip(bytes),"NaN vertex rejected");
    }
    for(unsigned scenario{};scenario<8;++scenario) {
        std::array<float,24> vertices{-1,-1,0,0,1,2, 1,-1,0,1,1,0, 1,1,0,1,0,1, -1,1,0,0,0,3};
        switch(scenario) {
        case 1:vertices[0]=-.9999f;break;
        case 2:vertices[2]=.1f;break;
        case 3:vertices[0]=std::numeric_limits<float>::infinity();break;
        case 4:for(unsigned n{};n<6;++n)std::swap(vertices[6+n],vertices[12+n]);break;
        case 5:vertices[12]=vertices[6];vertices[13]=vertices[7];break;
        case 6:vertices[0]=-1.1f;break;
        }
        const auto bytes=std::as_bytes(std::span(vertices));
        require(PrivateDisplayVertexLayout::covers_clip(scenario==7 ? bytes.first(95) : bytes)==(scenario==0),
            "partial, crossed, clipped and unsupported clip fans do not establish full coverage");
    }
    std::cout << "Raster state, exact vertex layout and clip-fan cases passed; upstream scene still separate\n";
}
