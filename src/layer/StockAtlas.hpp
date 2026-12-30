#pragma once
#include "common/StockAtlasFrame.hpp"
#include "layer/StockMultiview.hpp"
#include <span>

namespace detroitvr {
struct DeviceState;
namespace atlas {
void open(const DeviceState&,PFN_vkGetPhysicalDeviceProperties,bool) noexcept;
void shutdown(VkDevice) noexcept;
void pass(VkDevice,VkRenderPass,const VkRenderPassCreateInfo*) noexcept;
void layout(VkDevice,VkPipelineLayout,const VkPipelineLayoutCreateInfo*) noexcept;
void module(VkDevice,VkShaderModule,const VkShaderModuleCreateInfo*) noexcept;
void pipeline(VkDevice,VkPipeline,const VkGraphicsPipelineCreateInfo*) noexcept;
void allocated(VkDevice,VkCommandPool,std::span<const VkCommandBuffer>) noexcept;
void released(VkDevice,VkCommandPool,std::span<const VkCommandBuffer>) noexcept;
void reset_pool(VkDevice,VkCommandPool,bool destroy) noexcept;
void reset(VkCommandBuffer) noexcept;
void sample_depth(VkCommandBuffer) noexcept;
void motion_triangle(VkCommandBuffer) noexcept;
void begin(VkCommandBuffer,VkCommandBufferUsageFlags) noexcept;
void bind(VkCommandBuffer,VkPipeline) noexcept;
void reserve_vertex_input(VkCommandBuffer,uint32_t first,uint32_t count) noexcept;
void viewport(VkCommandBuffer,const VkViewport*) noexcept;
void scissor(VkCommandBuffer,const VkRect2D*) noexcept;
void stencil(VkCommandBuffer,VkDynamicState,VkStencilFaceFlags,uint32_t) noexcept;
void executed(VkCommandBuffer,std::span<const VkCommandBuffer>) noexcept;
void submitted(VkQueue,std::span<const VkSubmitInfo>) noexcept;
void replaced(VkCommandBuffer,mv::Count) noexcept;
struct Raster {
    VkCommandBuffer command{};
    VkPipeline original{},alternate{};
    VkViewport v{};
    VkRect2D c{};
    std::array<Tile,2> tiles{};
    VkDeviceSize offset{};
    std::optional<VkDeviceSize> left;
    uint64_t schedule{};
    bool fullscreen{};
    mv::Program multiview{};
    VkBuffer stream{};
    void select(unsigned eye) const noexcept;
    void restore() const noexcept;
};
std::optional<Raster> resolve(VkCommandBuffer,const StockHudDraw* marker=nullptr) noexcept;
template<class Draw> uint64_t render(VkCommandBuffer command,Draw&& draw,const StockHudDraw* marker=nullptr,
                                     const mv::Indexed* indexed=nullptr) {
    if(enabled()) if(auto state=resolve(command,marker)) {
        if(mv::enabled()) {
            if(indexed && state->multiview.handle && !state->left && !state->fullscreen) {
                VkViewport v[]{state->tiles[0].viewport,state->tiles[1].viewport};
                VkRect2D c[]{state->tiles[0].scissor,state->tiles[1].scissor};
                mv::draw(command,state->multiview,state->stream,state->offset,v,c,state->schedule,*indexed);
            } else mv::reject(command,indexed?"special pipeline":"not direct indexed");
        }
        if(!state->fullscreen) {
            state->select(0);
            draw();
        }
        state->select(1);
        draw();
        state->restore();
        return state->schedule;
    }
    if(mv::enabled()) mv::reject(command,"not atlas");
    draw();
    return 0;
}
} // namespace atlas
} // namespace detroitvr
