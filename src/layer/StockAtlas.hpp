#pragma once
#include "common/StockAtlasFrame.hpp"
#include <span>

namespace detroitvr {
struct DeviceState;
namespace atlas {
void open(const DeviceState&) noexcept;
void shutdown(VkDevice) noexcept;
void pass(VkDevice,VkRenderPass,const VkRenderPassCreateInfo*) noexcept;
void module(VkDevice,VkShaderModule,const VkShaderModuleCreateInfo*) noexcept;
void pipeline(VkDevice,VkPipeline,const VkGraphicsPipelineCreateInfo*) noexcept;
void begin(VkCommandBuffer) noexcept;
void bind(VkCommandBuffer,VkPipeline) noexcept;
void reserve_vertex_input(VkCommandBuffer,uint32_t first,uint32_t count) noexcept;
void viewport(VkCommandBuffer,const VkViewport*) noexcept;
void scissor(VkCommandBuffer,const VkRect2D*) noexcept;
void executed(VkCommandBuffer,std::span<const VkCommandBuffer>) noexcept;
void submitted(VkQueue,std::span<const VkSubmitInfo>) noexcept;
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
    void select(unsigned eye) const noexcept;
    void restore() const noexcept;
};
std::optional<Raster> resolve(VkCommandBuffer,const StockHudDraw* marker=nullptr) noexcept;
template<class Draw> uint64_t render(VkCommandBuffer command,Draw&& draw,const StockHudDraw* marker=nullptr) {
    if(enabled()) if(auto state=resolve(command,marker)) {
        if(!state->fullscreen) {
            state->select(0);
            draw();
        }
        state->select(1);
        draw();
        state->restore();
        return state->schedule;
    }
    draw();
    return 0;
}
} // namespace atlas
} // namespace detroitvr
