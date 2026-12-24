#include "engine/VulkanUiOverlayProbe.hpp"
#include "common/Log.hpp"
#include "common/UiUploadPixels.hpp"
#include "common/DetroitMenuShape.hpp"

#include <Windows.h>

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <map>

namespace detroitvr::log { void write(Level, std::string_view) {} }
namespace {
std::map<VkFence, VkResult> fences;
unsigned resets{};
template<class T> T h(uintptr_t value) { return reinterpret_cast<T>(value); }
void require(bool value, const char* why) {
    if (!value) { std::cerr << "FAILED: " << why << '\n'; std::exit(1); }
}
VKAPI_ATTR VkResult VKAPI_CALL status(VkDevice, VkFence fence) {
    const auto found = fences.find(fence);
    return found == fences.end() ? VK_NOT_READY : found->second;
}
VKAPI_ATTR VkResult VKAPI_CALL reset(VkDevice, uint32_t count, const VkFence*) {
    resets += count; return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL unexpected_submit(VkQueue, uint32_t, const VkSubmitInfo*, VkFence) {
    require(false, "UI attribution must not submit GPU work");
    return VK_ERROR_UNKNOWN;
}
}
namespace detroitvr {
struct VulkanUiOverlayTestHarness {
    static void menu_expiry() {
        VulkanUiOverlayProbe p;p.configure(true,true);
        const auto chain=h<VkSwapchainKHR>(99);
        p.m_menu_live=p.m_menu_seen=true;p.m_readback_sequence=7;
        require(!p.consume_present_overlay(chain,1),"current menu not cleared");
        require(!p.consume_present_overlay(chain,1) && !p.consume_present_overlay(chain,1),"tolerate short frame overlap");
        auto clear=p.consume_present_overlay(chain,1);
        require(clear && clear->rgba.empty() && clear->capture_sequence==8 && p.m_published_sequence==8,
                "absent menu invalidates older and pending pixels");
        require(!p.consume_present_overlay(chain,1),"do not repeat clear");
        p.m_menu_live=p.m_menu_seen=true;
        clear=p.consume_present_overlay(chain,2);
        require(clear && clear->capture_sequence==9,"swapchain recreation retires the prior menu immediately");
    }
    static void menu_dynamic_state() {
        VulkanUiOverlayProbe probe;
        probe.configure(true,true);
        const auto pipe=h<VkPipeline>(11);
        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0].module=h<VkShaderModule>(12);stages[0].stage=VK_SHADER_STAGE_VERTEX_BIT;
        stages[1].module=h<VkShaderModule>(13);stages[1].stage=VK_SHADER_STAGE_FRAGMENT_BIT;
        probe.m_scaleform_shader_kinds[stages[0].module]=1;
        probe.m_scaleform_shader_kinds[stages[1].module]=2;
        VkPipelineMultisampleStateCreateInfo ms{};ms.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
        VkVertexInputBindingDescription binding{};
        VkPipelineVertexInputStateCreateInfo vi{};vi.vertexBindingDescriptionCount=1;vi.pVertexBindingDescriptions=&binding;
        VkPipelineDepthStencilStateCreateInfo depth{};VkPipelineRasterizationStateCreateInfo raster{};
        VkPipelineColorBlendAttachmentState blend{};blend.blendEnable=true;
        VkPipelineColorBlendStateCreateInfo color{};color.attachmentCount=1;color.pAttachments=&blend;
        VkDynamicState states[]{VK_DYNAMIC_STATE_BLEND_CONSTANTS,VK_DYNAMIC_STATE_DEPTH_BIAS,VK_DYNAMIC_STATE_STENCIL_REFERENCE};
        VkPipelineDynamicStateCreateInfo dynamic{};dynamic.pDynamicStates=states;dynamic.dynamicStateCount=3;
        VkGraphicsPipelineCreateInfo gp{};gp.stageCount=2;gp.pStages=stages;gp.pMultisampleState=&ms;gp.pVertexInputState=&vi;
        gp.pDepthStencilState=&depth;gp.pRasterizationState=&raster;gp.pColorBlendState=&color;gp.pDynamicState=&dynamic;gp.layout=h<VkPipelineLayout>(14);
        auto accepted=[&] {probe.on_create_graphics_pipelines(1,&gp,&pipe);return probe.m_scaleform_pipelines.at(pipe).menu_layout!=VK_NULL_HANDLE;};
        require(accepted(),"inert dynamic state does not exclude a verified menu pipeline");
        raster.depthBiasEnable=true;require(!accepted(),"active depth bias requires its per-draw value");raster.depthBiasEnable=false;
        blend.dstAlphaBlendFactor=VK_BLEND_FACTOR_CONSTANT_ALPHA;require(!accepted(),"active blend constant requires its per-draw value");
        blend.dstAlphaBlendFactor=VK_BLEND_FACTOR_ZERO;depth.stencilTestEnable=true;require(!accepted(),"active stencil is not reconstructed");
    }
    static void metadata_recording() {
        VulkanUiOverlayProbe probe;
        probe.configure(true, true);
        const auto cb = h<VkCommandBuffer>(31);
        const auto pipeline = h<VkPipeline>(32);
        VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        begin.renderPass = h<VkRenderPass>(33);
        begin.framebuffer = h<VkFramebuffer>(34);
        probe.m_render_passes[begin.renderPass].ui_signature = true;
        probe.m_framebuffers[begin.framebuffer].ui_signature = true;
        probe.m_scaleform_pipelines[pipeline] = {};
        probe.on_begin_command_buffer(cb);
        UiRenderPassRedirect redirect;
        require(!probe.redirect_begin_render_pass(cb, &begin, nullptr, redirect, VK_SUBPASS_CONTENTS_INLINE),
                "metadata callback cannot redirect an already recorded begin");
        probe.m_commands.at(cb).graphics_pipeline = pipeline;
        for (int i = 0; i < 90; ++i) probe.on_draw(cb);
        probe.on_end_render_pass(cb);
        const auto& command = probe.m_commands.at(cb);
        require(command.passes.complete() && command.passes.candidate_draws == 90 && command.observation_only,
                "metadata-only draw callbacks still need a matching pass begin and end");
        auto later=begin;
        later.framebuffer=h<VkFramebuffer>(41);
        probe.m_framebuffers[later.framebuffer].ui_signature=true;
        probe.redirect_begin_render_pass(cb,&later,nullptr,redirect,VK_SUBPASS_CONTENTS_INLINE);
        probe.on_end_render_pass(cb);
        require(command.menu.framebuffer==begin.framebuffer && command.menu.reason,
                "a later empty compatible pass must not overwrite the rejected menu candidate");
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &cb;
        UiReadbackRequest request{};
        require(!probe.before_queue_submit({}, unexpected_submit, 1, &submit, VK_NULL_HANDLE, request) &&
                !request.image,
                "observation does not grant permission to redirect or publish");
        auto& original = probe.m_commands.at(cb);
        original.observation_only = false;
        const auto key = original.passes.candidate;
        const VkCommandBuffer pair[]{cb, h<VkCommandBuffer>(35)};
        auto second = original;
        probe.m_commands.emplace(pair[1], std::move(second));
        for (const auto handle : pair) {
            auto& m=probe.m_commands[handle].menu;m.eligible=true;m.framebuffer=key.framebuffer;
        }
        submit.commandBufferCount = 2;
        submit.pCommandBuffers = pair;
        require(!probe.before_queue_submit({}, unexpected_submit, 1, &submit, VK_NULL_HANDLE, request) &&
                !request.image,
                "two candidate recordings sharing a framebuffer cannot publish or retain permission");
    }
    static void pass_attribution() {
        const auto pass=h<VkRenderPass>(2192);
        const auto fb=h<VkFramebuffer>(2185);
        VulkanUiOverlayProbe::PassLedger p;
        for(int i=0;i<12;++i) {p.begin(h<VkRenderPass>(100+i),fb,false);p.draw(false);p.end();}
        p.begin(pass,fb,true);
        for(int i=0;i<90;++i) p.draw(true);
        require(!p.complete(),"an unfinished UI pass cannot qualify");
        p.end();
        const auto selected=p.candidate;
        p.begin(pass,fb,true);
        require(selected!=p.active,"an empty pass must not redirect using an earlier ordinal");
        p.end();
        require(p.complete() && p.candidate==selected && p.candidate_draws==90 && p.has_other_draws,
            "menu capture: UI pass is identifiable but the command buffer is not UI-only");
        p={};p.begin(pass,fb,true);
        for(int i=0;i<21;++i) p.draw(i<7);
        p.end();require(!p.complete(),"the live seven-of-21 recording is not standalone proof");
        p={};p.begin(pass,fb,true);
        for(int i=0;i<90;++i) p.draw(true);
        p.end();require(p.complete() && !p.has_other_draws,"standalone UI still qualifies");
        p.begin(pass,fb,true);for(int i=0;i<90;++i) p.draw(true);p.end();
        require(!p.complete(),"two plausible UI passes are ambiguous");
    }
    static void setup(VulkanUiOverlayProbe& probe) {
        probe.configure(true, true);
        auto& ring = probe.m_async_readback;
        ring.device = h<VkDevice>(1); ring.extent = {2,1};
        ring.get_fence_status = status; ring.reset_fences = reset;
    }
    static void slot(VulkanUiOverlayProbe& probe, size_t index, uint64_t sequence, void* pixels) {
        auto& slot = probe.m_async_readback.slots[index];
        slot.sequence = sequence; slot.fence = h<VkFence>(10+index);
        slot.mapped = pixels; slot.pending = true;
    }
    static void composed_menu_retention() {
        VulkanUiOverlayProbe p;setup(p);
        auto& slots=p.m_async_readback.slots;
        const auto target=h<VkImage>(40);
        std::array<uint8_t,8> pixels{1,2,3,255,4,5,6,255};
        const auto complete=[&](size_t index,uint64_t sequence,bool composed,VkImage image) {
            slot(p,index,sequence,pixels.data());
            slots[index].source=image;slots[index].composed_menu=composed;
            slots[index].submitted_at=GetTickCount64();
            fences[slots[index].fence]=VK_SUCCESS;
        };
        fences.clear();
        complete(0,1,true,target);complete(1,2,false,target);
        auto overlay=p.consume_overlay();
        require(overlay && overlay->composed_menu && overlay->capture_sequence==1,
            "a complete current menu wins over a simultaneous controls mirror on the same target");
        complete(2,3,false,target);
        require(!p.consume_overlay(),"short-lived menu variation cannot flash a black background");
        p.m_composed_readback_tick=0;
        complete(2,4,false,target);
        overlay=p.consume_overlay();
        require(overlay && !overlay->composed_menu && overlay->capture_sequence==4,
            "an expired menu never keeps an old screen visible over a transition");
        complete(0,5,true,target);p.consume_overlay();
        complete(1,6,false,h<VkImage>(41));
        overlay=p.consume_overlay();
        require(overlay && !overlay->composed_menu && overlay->capture_sequence==6,
            "new framebuffer never inherits another target's composed menu");
    }
    static void source_lifetime() {
        VulkanUiOverlayProbe p; setup(p);
        auto& ring=p.m_async_readback; ring.queue=h<VkQueue>(21);
        const auto key=h<VkFramebuffer>(32);
        const auto image=h<VkImage>(33);
        auto& fb=p.m_framebuffers[key]; fb.generation=4; fb.device=ring.device;
        fb.private_color_image=image; fb.extent=ring.extent;
        // Two in-flight copies of the same target, with an unrelated submit in between.
        std::array<uint8_t,8> pixels{};
        slot(p,0,1,pixels.data()); slot(p,2,2,pixels.data());
        ring.slots[0].source=ring.slots[2].source=image;
        fences.clear();
        p.on_destroy_framebuffer(key);
        require(!p.m_framebuffers.contains(key) && p.m_retired_targets.size()==1,
            "framebuffer is no longer discoverable, but pending transfer retains its allocation");
        auto& replacement=p.m_framebuffers[key]; replacement.generation=5; replacement.private_color_image=image;
        replacement.device=ring.device; replacement.extent=ring.extent;
        p.after_queue_submit(unexpected_submit,VK_SUCCESS,{ring.queue,key,image,4,true});
        p.after_queue_submit(unexpected_submit,VK_SUCCESS,{h<VkQueue>(99),key,image,5,true});
        p.after_queue_submit(unexpected_submit,VK_ERROR_DEVICE_LOST,{ring.queue,key,image,5,true});
        fences[h<VkFence>(10)]=VK_SUCCESS; p.consume_overlay();
        require(p.m_retired_targets.size()==1,"one completed fence cannot retire a shared source");
        fences[h<VkFence>(12)]=VK_SUCCESS; p.consume_overlay();
        require(p.m_retired_targets.empty(),"last reader retires the old private target");
    }
};
}
int main() {
    using namespace detroitvr;
    for (const auto& shape : {ui::main_menu_shape,ui::july_main_menu_shape}) {
        std::vector<uint32_t> variant(shape.begin(),shape.end());
        variant.erase(variant.begin()+5);
        require(ui::is_composed_menu(variant),"one missing draw on a captured main-menu path");
        variant[20]^=0x10000;
        require(!ui::is_composed_menu(variant),"a different shader pair cannot authorize the composed menu");
        variant.assign(shape.begin()+2,shape.end());
        require(!ui::is_composed_menu(variant),"incomplete menu cannot qualify by a common suffix");
    }
    auto retail=ui::retail_main_menu_shape;
    require(ui::is_composed_menu(retail),"complete recorded retail 88-draw main-menu sequence qualifies");
    require(!ui::is_composed_menu(std::span(retail).first(87)),"incomplete retail sequence is not admitted");
    std::swap(retail[13],retail[15]);
    require(!ui::is_composed_menu(retail),"same retail draw count in a different order does not qualify");
    auto alternate=ui::retail_main_menu_alternate;
    require(ui::is_composed_menu(alternate),"recorded retail 89-draw alternate qualifies");
    alternate[13]=0x07080036;
    require(ui::is_composed_menu(alternate),"interior textured quad counts can vary within the reviewed topology");
    alternate[13]=0x07080035;
    require(!ui::is_composed_menu(alternate),"an incomplete textured quad does not match");
    alternate=ui::retail_main_menu_alternate;
    alternate[alternate.size()-2]=0x07080036;
    require(!ui::is_composed_menu(alternate),"the fixed closing geometry remains exact");
    VulkanUiOverlayTestHarness::menu_dynamic_state();
    VulkanUiOverlayTestHarness::menu_expiry();
    VulkanUiOverlayTestHarness::composed_menu_retention();
    const std::array<uint8_t,8> rgba{23,5,251,19, 8,0,1,0}, bgra{251,5,23,19, 1,0,8,0};
    std::array<uint8_t,8> packed{};
    for (auto fmt : {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB})
        require(ui::pack_quad_upload(rgba, packed, fmt) && packed == rgba, "RGBA upload preserves alpha and channel order");
    for (auto fmt : {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB})
        require(ui::pack_quad_upload(rgba, packed, fmt) && packed == bgra, "BGRA upload swaps red/blue only");
    require(!ui::pack_quad_upload(rgba, std::span(packed).first(4), VK_FORMAT_R8G8B8A8_SRGB) &&
            !ui::pack_quad_upload(rgba, packed, VK_FORMAT_R16G16B16A16_SFLOAT) && packed == bgra,
            "invalid size or format leaves the destination unchanged");
    VulkanUiOverlayTestHarness::pass_attribution();
    VulkanUiOverlayTestHarness::metadata_recording();
    VulkanUiOverlayTestHarness::source_lifetime();
    std::array<uint8_t,8> menu{21,34,55,255, 89,144,233,255}, transparent{};
    for (bool delayed_old : {false,true}) {
        fences.clear();resets=0;
        VulkanUiOverlayProbe probe;VulkanUiOverlayTestHarness::setup(probe);
        VulkanUiOverlayTestHarness::slot(probe,0,3,menu.data());
        VulkanUiOverlayTestHarness::slot(probe,1,2,transparent.data());
        fences[h<VkFence>(10)] = VK_SUCCESS;
        fences[h<VkFence>(11)] = delayed_old ? VK_NOT_READY : VK_SUCCESS;
        const auto newest = probe.consume_overlay();
        require(newest && newest->capture_sequence==3 && newest->rgba.size()==8 && newest->rgba[0]==21,
            "wrapped ring publishes newest completed menu, not the older clear in the next slot");
        require(newest->width==2 && newest->height==1 && std::equal(newest->rgba.begin(),newest->rgba.end(),menu.begin(),menu.end()),
            "real overlay conversion retains the full RGBA image and dimensions");
        fences[h<VkFence>(11)] = VK_SUCCESS;
        require(!probe.consume_overlay(),"delayed old empty frame cannot erase published buttons");
        require(resets==2,"both completed slots retire even when older pixels are rejected");
        VulkanUiOverlayTestHarness::slot(probe,2,4,transparent.data());
        fences[h<VkFence>(12)] = VK_SUCCESS;
        const auto clear = probe.consume_overlay();
        require(clear && clear->capture_sequence==4 && clear->rgba.empty() && !probe.consume_overlay(),
            "newer transparent content clears once with its actual capture sequence");
        VulkanUiOverlayTestHarness::slot(probe,0,3,menu.data());
        require(!probe.consume_overlay(),"old menu cannot reappear after the newer clear");
    }
    std::cout << "Actual UI readback publication ordering checks passed (fence API mocks)\n";
}
