#include "runtime/OpenXRRuntime.hpp"
#include "runtime/StockSceneRect.hpp"
#include "runtime/StockHudFraming.hpp"
#include "runtime/StockDisplayLaunch.hpp"
#include "runtime/StockGpuTiming.hpp"
#include "runtime/OpenVRVulkanBridge.hpp"
#include "runtime/PrivateCameraPresentBridge.hpp"
#include "runtime/StereoFrameCoordinator.hpp"
#include "common/Log.hpp"
#include "engine/PrivateNativeRecorder.hpp"
#include "engine/StockAfrCamera.hpp"
#include "engine/StockDisplayRepeat.hpp"
#include "engine/StockPairedViewport.hpp"
#include "engine/StockSingleViewport.hpp"
#include "fixtures/NativeCullingInputFixture.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <map>
#include <future>
#include <thread>

// Compile the real runtime/frame assembly, replacing only API endpoints. Never
// load a runtime, start a session, write the user's log, or open an HMD/window.
namespace {
std::vector<std::string> projection_logs;
}
namespace detroitvr::log {
void write(Level, std::string_view line) {
    if(line.starts_with("OpenXR accepted private projection pair=") ||
        line.starts_with("OpenXR accepted stock AFR projection pair=") ||
        line.starts_with("OpenXR accepted stock sync projection pair=")) projection_logs.emplace_back(line);
}
}
namespace {
void require(bool b, const char* why) { if (!b) { std::cerr << "FAILED: " << why << '\n'; std::exit(1); } }
template<class T> T h(uintptr_t n) { return reinterpret_cast<T>(n); }
void motion_session_tests() {
    using namespace detroitvr;
    static unsigned actions,attached,released,syncs;
    static bool held,fail_attach;
    static XrAction menu;
    static XrResult status=XR_SUCCESS;
    const auto instance=h<XrInstance>(1);
    const auto session=h<XrSession>(2);
    const auto proc=[](XrInstance,const char* name,PFN_xrVoidFunction* out)->XrResult {
        const std::string_view id{name};
        // Use the real function types so this fake catches signature drift.
        const auto bind=[&](auto fn) { *out=reinterpret_cast<PFN_xrVoidFunction>(fn);return XR_SUCCESS; };
        if(id=="xrCreateActionSet") return bind(PFN_xrCreateActionSet{
            [](XrInstance,const XrActionSetCreateInfo*,XrActionSet* set) {
                *set=h<XrActionSet>(3);return XR_SUCCESS;
            }});
        if(id=="xrCreateAction") return bind(PFN_xrCreateAction{
            [](XrActionSet,const XrActionCreateInfo* info,XrAction* action) {
                *action=h<XrAction>(4+actions++);
                if(std::string_view(info->actionName)=="menu") menu=*action;
                return XR_SUCCESS;
            }});
        if(id=="xrDestroyActionSet") return bind(PFN_xrDestroyActionSet{
            [](XrActionSet) {++released;return XR_SUCCESS;}});
        if(id=="xrStringToPath") return bind(PFN_xrStringToPath{
            [](XrInstance,const char*,XrPath* outPath) {static XrPath p{};*outPath=++p;return XR_SUCCESS;}});
        if(id=="xrSuggestInteractionProfileBindings") return bind(PFN_xrSuggestInteractionProfileBindings{
            [](XrInstance,const XrInteractionProfileSuggestedBinding* b) {
                require(b->countSuggestedBindings==5,"no haptic bindings without the haptics entrypoint");
                return XR_SUCCESS;
            }});
        if(id=="xrAttachSessionActionSets") return bind(PFN_xrAttachSessionActionSets{
            [](XrSession,const XrSessionActionSetsAttachInfo* info) {
                require(info->countActionSets==1,"settings use one action set");
                ++attached;
                return fail_attach ? XR_ERROR_RUNTIME_FAILURE : XR_SUCCESS;
            }});
        if(id=="xrSyncActions") return bind(PFN_xrSyncActions{
            [](XrSession,const XrActionsSyncInfo*) {++syncs;return status;}});
        if(id=="xrGetActionStateBoolean") return bind(PFN_xrGetActionStateBoolean{
            [](XrSession,const XrActionStateGetInfo* gi,XrActionStateBoolean* b) {
                b->isActive=true;b->currentState=gi->action==menu && held;return XR_SUCCESS;
            }});
        if(id=="xrGetActionStateFloat") return bind(PFN_xrGetActionStateFloat{
            [](XrSession,const XrActionStateGetInfo*,XrActionStateFloat*) {return XR_SUCCESS;}});
        if(id=="xrGetActionStateVector2f") return bind(PFN_xrGetActionStateVector2f{
            [](XrSession,const XrActionStateGetInfo*,XrActionStateVector2f*) {return XR_SUCCESS;}});
        return XR_ERROR_FUNCTION_UNSUPPORTED;
    };
    StockXrActions xr;
    require(xr.setup(proc,instance,session) && actions==5 && attached==1,"no haptic support required");
    require(!xr.setup(proc,instance,session) && attached==1,"never attach twice");
    xr.sample(session,false);
    require(!syncs,"unfocused session does not sync");
    xr.sample(session,true);
    held=true;
    xr.sample(session,true);
    require(xr.controls()==LiveControls::Menu,"settings click reaches the controls mailbox");
    status=XR_SESSION_NOT_FOCUSED;
    xr.sample(session,true);
    require(!xr.controls(),"lost focus clears held input");
    status=XR_SUCCESS;
    xr.sample(session,true);
    require(!xr.controls(),"do not open the menu from an already-held button");
    xr.release();
    fail_attach=true;
    require(!xr.setup(proc,instance,session),"failed attach leaves controllers disabled");
    xr.sample(session,true);
    xr.release();
    xr.release();
    require(released==2 && syncs==4 && !xr.controls(),"failed attach cannot poll or leak actions");
}

void timestamp_slot_tests() {
    using detroitvr::profile::StockGpuTiming;
    static unsigned resets,writes,reads,destroys;
    StockGpuTiming slot;
    slot.pool=h<VkQueryPool>(1);
    slot.period=2.f;
    slot.mask=UINT32_MAX;
    slot.reset=[](VkCommandBuffer,VkQueryPool,uint32_t first,uint32_t count) {
        require(!first && count==2,"reset precisely the two owned timestamp queries");
        ++resets;
    };
    slot.write=[](VkCommandBuffer,VkPipelineStageFlagBits stage,VkQueryPool,uint32_t index) {
        require(index==writes%2 && stage==(index ? VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT :
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT),"record the start and end in the owning command buffer");
        ++writes;
    };
    slot.results=[](VkDevice,VkQueryPool,uint32_t,uint32_t count,size_t size,void* data,
        VkDeviceSize stride,VkQueryResultFlags flags) {
        require(count==2 && size==16 && stride==8 && flags==VK_QUERY_RESULT_64_BIT,
            "timestamp sampling never requests WAIT or a partial result");
        auto* samples=static_cast<uint64_t*>(data);
        samples[0]=0xfffffff0;
        samples[1]=0x10;
        return reads++ ? VK_NOT_READY : VK_SUCCESS;
    };
    slot.destroy=[](VkDevice,VkQueryPool,const VkAllocationCallbacks*) {++destroys;};
    const auto cmd=h<VkCommandBuffer>(3);
    const auto device=h<VkDevice>(4);
    slot.begin(cmd,false);slot.end(cmd);
    require(!resets && !writes && !slot.pending,"disconnected profiling adds no GPU commands");
    slot.begin(cmd,true);slot.end(cmd);
    slot.begin(cmd,true);slot.end(cmd);
    require(resets==1 && writes==2 && !reads && slot.pending,"pending slot cannot be reset");
    const auto ms=slot.collect(device,true);
    require(ms && std::abs(*ms-64.e-6)<1.e-10 && !slot.pending,
        "timestamp delta wraps at valid bits, then converts nanoseconds to milliseconds");
    slot.begin(cmd,true);slot.end(cmd);
    require(!slot.collect(device,false) && !slot.pending && reads==2,
        "drop an unavailable sample rather than delaying frame delivery");
    slot.release(device);slot.release(device);
    require(!slot.pool && destroys==1,"retire slot exactly once");
}
struct Fake {
    std::function<void()> during_upload;
    std::function<void()> during_delivery;
    std::function<VkResult()> right_fence_wait;
    unsigned right_polls{};
    bool right_ready_on_retry{};
    // Most fixtures use 2x2 pixels. The motion sweep needs a full continuity grid.
    static constexpr size_t grid_bytes=sizeof(detroitvr::StockEyeContinuity::Grid);
    size_t eye_bytes{16};
    std::array<uint8_t,grid_bytes> readback{};
    std::array<uint8_t,2*grid_bytes> upload{};
    std::array<std::array<uint8_t,grid_bytes>,2> stock_readback{};
    std::array<uint8_t,16> desktop_left{};
    std::vector<uint8_t> spectator;
    bool mirror_write{},mirror_read{},mirror_layout{};
    std::vector<uint8_t> copied_eyes;
    std::vector<VkImage> copy_destinations;
    unsigned blits{};
    XrDuration past_target{};
    std::vector<VkSemaphore> game_waits;
    std::array<XrCompositionLayerProjectionView,2> submitted{};
    std::map<VkFence,bool> completed;
    uint32_t game_submits{}, game_signals{}, game_cpu_waits{}, xr_submits{}, acquisitions{}, releases{}, layer_count{};
    bool fail_game{}, fail_game_wait{}, fail_reset_ui{}, space_change{}, should_render{true};
    XrTime predicted{1'030'000'000};
    uint32_t waits{}, begins{}, ends{}, locates{};
    bool strict_order{}, waited{}, begun{}, invalid_views{}, allow_discard{}, pipeline{};
    XrResult wait_result{XR_SUCCESS}, begin_result{XR_SUCCESS}, locate_result{XR_SUCCESS}, end_result{XR_SUCCESS};
    XrTime ended_time{}, located_time{};
    float locate_offset{99.0f};
    bool reject_prediction_once{};
    float ipd{1.f};
    bool canted{};
    XrQuaternionf locate_orientation{0,0,0,1};
    XrSessionState event_state{XR_SESSION_STATE_UNKNOWN};
    unsigned session_begins{}, session_ends{};
    uint8_t read_value{};
    XrCompositionLayerQuad submitted_quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
} f;
VKAPI_ATTR VkResult VKAPI_CALL reset_cb(VkCommandBuffer,VkCommandBufferResetFlags) {
    return f.fail_reset_ui ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL begin_cb(VkCommandBuffer,const VkCommandBufferBeginInfo*) { return VK_SUCCESS; }
VKAPI_ATTR VkResult VKAPI_CALL end_cb(VkCommandBuffer) { return VK_SUCCESS; }
VKAPI_ATTR void VKAPI_CALL barrier(VkCommandBuffer,VkPipelineStageFlags from,VkPipelineStageFlags to,VkDependencyFlags,
    uint32_t,const VkMemoryBarrier*,uint32_t buffers,const VkBufferMemoryBarrier* accesses,uint32_t images,const VkImageMemoryBarrier* layouts) {
    if(buffers && accesses->buffer==h<VkBuffer>(180)) {
        require((to&VK_PIPELINE_STAGE_TRANSFER_BIT) && (accesses->srcAccessMask&VK_ACCESS_TRANSFER_WRITE_BIT),
            "shared spectator buffer accesses are ordered");
        f.mirror_read=accesses->dstAccessMask==VK_ACCESS_TRANSFER_READ_BIT;
        f.mirror_write=accesses->dstAccessMask==VK_ACCESS_TRANSFER_WRITE_BIT;
    }
    if(images && layouts->newLayout==VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL &&
        (layouts->image==h<VkImage>(41) || layouts->image==h<VkImage>(42))) {
        f.mirror_layout=true;
        if(layouts->oldLayout==VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)
            require((f.read_value ? f.stock_readback[0][0]==f.read_value : f.stock_readback[1][0]==34) &&
                layouts->srcAccessMask==VK_ACCESS_TRANSFER_READ_BIT,
                "right-eye or recovery capture precedes spectator overwrite");
    }
    if(images && layouts->oldLayout==VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL &&
        layouts->newLayout==VK_IMAGE_LAYOUT_PRESENT_SRC_KHR) {
        require(layouts->srcAccessMask==VK_ACCESS_TRANSFER_WRITE_BIT && f.mirror_layout,
            "spectator transfer is restored for presentation");
        f.mirror_layout=false;
    }
    for(uint32_t i=0;i<buffers;++i) if(accesses[i].srcAccessMask&VK_ACCESS_HOST_WRITE_BIT)
        require(from&VK_PIPELINE_STAGE_HOST_BIT,"host staging writes must be included in the barrier's source stages");
}
VKAPI_ATTR void VKAPI_CALL read_image(VkCommandBuffer,VkImage source,VkImageLayout,VkBuffer buffer,uint32_t,const VkBufferImageCopy*) {
    if(buffer==h<VkBuffer>(180)) {
        require(f.mirror_write && source==h<VkImage>(41),"only cache the left image");
        f.desktop_left.fill(17);return;
    }
    auto& destination=buffer==h<VkBuffer>(110) ? f.stock_readback[0] :
        buffer==h<VkBuffer>(111) ? f.stock_readback[1] : f.readback;
    std::fill_n(destination.begin(),f.eye_bytes,f.read_value ? f.read_value : source == h<VkImage>(41) ? 17 : 34);
}
VKAPI_ATTR void VKAPI_CALL restore_desktop(VkCommandBuffer,VkBuffer buffer,VkImage,VkImageLayout layout,
    uint32_t,const VkBufferImageCopy*) {
    require(f.mirror_read && f.mirror_layout && buffer==h<VkBuffer>(180) &&
        layout==VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,"restore the left snapshot to WSI only");
    f.spectator.push_back(f.desktop_left[0]);
}
VKAPI_ATTR void VKAPI_CALL upload_image(VkCommandBuffer,VkBuffer,VkImage dest,VkImageLayout,uint32_t,const VkBufferImageCopy* region) {
    require(region->bufferOffset==0 || region->bufferOffset==f.eye_bytes,"upload uses a distinct in-bounds staging slice");
    f.copied_eyes.push_back(f.upload[region->bufferOffset]);
    f.copy_destinations.push_back(dest);
}
VKAPI_ATTR void VKAPI_CALL blit(VkCommandBuffer,VkImage,VkImageLayout,VkImage,VkImageLayout,uint32_t,const VkImageBlit*,VkFilter) {
    ++f.blits;
}
VKAPI_ATTR VkResult VKAPI_CALL reset_fences(VkDevice,uint32_t count,const VkFence* fences) {
    for (uint32_t i=0;i<count;++i) f.completed[fences[i]] = false; return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL submit(VkQueue queue,uint32_t count,const VkSubmitInfo* info,VkFence fence) {
    require(count == 1 && info[0].commandBufferCount == 1 && fence, "one bridge command with its own fence");
    if (queue == h<VkQueue>(9)) {
        ++f.game_submits;
        f.game_signals += info[0].signalSemaphoreCount;
        for (uint32_t i{}; i < info[0].waitSemaphoreCount; ++i) f.game_waits.push_back(info[0].pWaitSemaphores[i]);
        if (f.fail_game) return VK_ERROR_DEVICE_LOST;
    }
    else ++f.xr_submits;
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL wait_fences(VkDevice device,uint32_t count,const VkFence* fences,VkBool32 all,uint64_t timeout) {
    if(count && fences[0]==h<VkFence>(131)) {
        require(f.right_fence_wait && count==1 && all && timeout==1'000'000 && device==h<VkDevice>(8),
            "only the live right fence gets a finite worker sleep");
        return f.right_fence_wait();
    }
    if(count && fences[0]==h<VkFence>(25) && f.during_upload) f.during_upload();
    f.game_cpu_waits+=device==h<VkDevice>(8);
    if (f.fail_game_wait && count && fences[0]==h<VkFence>(12)) return VK_ERROR_DEVICE_LOST;
    for (uint32_t i=0;i<count;++i) f.completed[fences[i]] = true; return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL fence_status(VkDevice,VkFence fence) {
    if(fence==h<VkFence>(131) && ++f.right_polls==2 && f.right_ready_on_retry) f.completed[fence]=true;
    return f.completed[fence] ? VK_SUCCESS : VK_NOT_READY;
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL no_device_proc(VkDevice,const char*) {return nullptr;}
VKAPI_ATTR void VKAPI_CALL no_memory_props(VkPhysicalDevice,VkPhysicalDeviceMemoryProperties*) {}
VKAPI_ATTR void VKAPI_CALL no_free_cb(VkDevice,VkCommandPool,uint32_t,const VkCommandBuffer*) {}
XRAPI_ATTR XrResult XRAPI_CALL poll(XrInstance,XrEventDataBuffer* event) {
    if (f.event_state!=XR_SESSION_STATE_UNKNOWN) {
        XrEventDataSessionStateChanged changed{XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED};
        changed.session=h<XrSession>(2);changed.state=f.event_state;f.event_state=XR_SESSION_STATE_UNKNOWN;
        std::memcpy(event,&changed,sizeof(changed));return XR_SUCCESS;
    }
    if (!f.space_change) return XR_EVENT_UNAVAILABLE;
    f.space_change=false;
    XrEventDataReferenceSpaceChangePending change{XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING};
    change.session=h<XrSession>(2); change.referenceSpaceType=XR_REFERENCE_SPACE_TYPE_LOCAL; change.changeTime=f.predicted;
    std::memcpy(event,&change,sizeof(change)); return XR_SUCCESS;
}
XRAPI_ATTR XrResult XRAPI_CALL begin_session(XrSession,const XrSessionBeginInfo*) {
    ++f.session_begins;return XR_SUCCESS;
}
XRAPI_ATTR XrResult XRAPI_CALL end_session(XrSession) {
    ++f.session_ends;f.waited=f.begun=false;return XR_SUCCESS;
}
XRAPI_ATTR XrResult XRAPI_CALL counter_to_time(XrInstance,const LARGE_INTEGER* qpc,XrTime* time) {
    require(qpc && qpc->QuadPart && f.ends,"sample the handoff without delaying EndFrame for conversion");
    *time=f.ended_time+f.past_target;
    return XR_SUCCESS;
}
XRAPI_ATTR XrResult XRAPI_CALL wait_frame(XrSession,const XrFrameWaitInfo*,XrFrameState* state) {
    if(f.strict_order) require(!f.waited && (!f.begun || f.allow_discard || f.pipeline),"one early wait, no outstanding frame stolen");
    if(f.during_delivery) f.during_delivery();
    ++f.waits;if(XR_FAILED(f.wait_result)) return f.wait_result;f.waited=true;
    state->predictedDisplayTime=f.predicted; state->predictedDisplayPeriod=11'000'000;
    state->shouldRender=f.should_render; return XR_SUCCESS;
}
XRAPI_ATTR XrResult XRAPI_CALL begin_frame(XrSession,const XrFrameBeginInfo*) {
    if(f.strict_order) require(f.waited && (!f.begun || f.allow_discard),"begin requires the matching wait");
    if(f.begun && f.allow_discard) {
        ++f.begins;f.waited=false;f.allow_discard=false;return XR_FRAME_DISCARDED;
    }
    ++f.begins;if(XR_FAILED(f.begin_result)) return f.begin_result;f.waited=false;f.begun=true;return f.begin_result;
}
bool matches_runtime_fov(const XrFovf& lens,unsigned eye) {
    if(!f.canted) return lens.angleLeft==-.9f && lens.angleRight==.9f &&
        lens.angleUp==.9f && lens.angleDown==-.9f;
    return lens.angleLeft==(eye ? -.78226f : -.858143f) &&
        lens.angleRight==(eye ? .858143f : .78226f) && lens.angleUp==.811794f && lens.angleDown==-.81283f;
}
XRAPI_ATTR XrResult XRAPI_CALL locate(XrSession,const XrViewLocateInfo* info,XrViewState* state,uint32_t capacity,uint32_t* n,XrView* views) {
    ++f.locates;f.located_time=info->displayTime;if(XR_FAILED(f.locate_result)) return f.locate_result;
    if(f.reject_prediction_once) {f.reject_prediction_once=false;return XR_ERROR_TIME_INVALID;}
    require(capacity==2,"paired locate"); *n=2;
    state->viewStateFlags=XR_VIEW_STATE_ORIENTATION_VALID_BIT|(f.invalid_views ? 0 : XR_VIEW_STATE_POSITION_VALID_BIT);
    for(unsigned i=0;i<2;++i) { views[i]={XR_TYPE_VIEW}; views[i].pose={f.locate_orientation,{f.locate_offset+i*f.ipd,3,0}}; views[i].fov={-.9f,.9f,.9f,-.9f}; }
    if(f.canted) for(unsigned i=0;i<2;++i) {
        const float half=i ? -.024f : .024f;
        views[i].pose.orientation={0,std::sin(half),0,std::cos(half)};
        views[i].fov={i ? -.78226f : -.858143f,i ? .858143f : .78226f,.811794f,-.81283f};
    }
    return XR_SUCCESS;
}
XRAPI_ATTR XrResult XRAPI_CALL acquire(XrSwapchain,const XrSwapchainImageAcquireInfo*,uint32_t* index) {
    ++f.acquisitions; *index=0; return XR_SUCCESS;
}
XRAPI_ATTR XrResult XRAPI_CALL wait_image(XrSwapchain,const XrSwapchainImageWaitInfo*) { return XR_SUCCESS; }
XRAPI_ATTR XrResult XRAPI_CALL release(XrSwapchain,const XrSwapchainImageReleaseInfo*) {
    require(f.completed[h<VkFence>(25)],"copy fence completed before xrReleaseSwapchainImage"); ++f.releases; return XR_SUCCESS;
}
XRAPI_ATTR XrResult XRAPI_CALL end_frame(XrSession,const XrFrameEndInfo* info) {
    if(f.strict_order) require(f.begun && (!f.waited || f.pipeline),"end exactly one successfully begun frame");
    ++f.ends;f.begun=false;f.ended_time=info->displayTime;
    f.layer_count=info->layerCount;
    if (info->layerCount==1 && info->layers[0]->type==XR_TYPE_COMPOSITION_LAYER_QUAD) {
        f.submitted_quad=*reinterpret_cast<const XrCompositionLayerQuad*>(info->layers[0]);
        return f.end_result;
    }
    if(info->layerCount) {
        require(info->layerCount<=2 && info->layers[0]->type==XR_TYPE_COMPOSITION_LAYER_PROJECTION,"world projection precedes overlay");
        if(info->layerCount==2) {
            require(info->layers[1]->type==XR_TYPE_COMPOSITION_LAYER_QUAD,"overlay after the world projection");
            f.submitted_quad=*reinterpret_cast<const XrCompositionLayerQuad*>(info->layers[1]);
        }
        auto* p=reinterpret_cast<const XrCompositionLayerProjection*>(info->layers[0]);
        require(p->space==h<XrSpace>(3) && p->viewCount==2,"LOCAL-space paired projection");
        std::copy_n(p->views,2,f.submitted.begin());
    }
    return f.end_result;
}
}

namespace detroitvr {
struct OpenXRRuntimeTestHarness {
    static void setup(OpenXRRuntime& r) {
        r.m_instance=h<XrInstance>(1); r.m_session=h<XrSession>(2); r.m_local_space=h<XrSpace>(3);
        r.m_session_running=true; r.m_presentation_ready=true;
        r.m_private_session_epoch=r.m_private_space_epoch=1;
        r.m_poll_event=poll; r.m_wait_frame=wait_frame; r.m_begin_frame=begin_frame; r.m_end_frame=end_frame; r.m_locate_views=locate;
        r.m_begin_session=begin_session;r.m_end_session=end_session;
        r.m_acquire_swapchain_image=acquire; r.m_wait_swapchain_image=wait_image; r.m_release_swapchain_image=release;
        r.m_vk_device=h<VkDevice>(20); r.m_vk_queue=h<VkQueue>(21); r.m_command_buffer=h<VkCommandBuffer>(22);
        r.m_submission_fence=h<VkFence>(25);
        r.m_vk_reset_command_buffer=reset_cb; r.m_vk_begin_command_buffer=begin_cb; r.m_vk_end_command_buffer=end_cb;
        r.m_vk_cmd_pipeline_barrier=barrier; r.m_vk_cmd_copy_buffer_to_image=upload_image; r.m_vk_cmd_blit_image=blit;
        r.m_vk_reset_fences=reset_fences; r.m_vk_wait_for_fences=wait_fences; r.m_vk_queue_submit=submit;
        r.m_scene_upload.mapped=f.upload.data(); r.m_scene_upload.buffer=h<VkBuffer>(26); r.m_scene_upload.image=h<VkImage>(27);
        r.m_color_format=VK_FORMAT_B8G8R8A8_SRGB;
        r.m_scene_upload.extent={2,2}; r.m_scene_upload.format=VK_FORMAT_B8G8R8A8_UNORM; r.m_scene_upload.byte_size=16;
        for(unsigned i=0;i<2;++i) {
            auto& s=r.m_swapchains[i]; s.handle=h<XrSwapchain>(30+i); s.width=s.height=2;
            s.images.push_back({XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR,nullptr,h<VkImage>(32+i)});
        }
        auto& c=r.m_game_scene_capture; c.device=h<VkDevice>(8); c.queue=h<VkQueue>(9);
        c.buffer=h<VkBuffer>(10); c.command_buffer=h<VkCommandBuffer>(11); c.submission_fence=h<VkFence>(12); c.ready_semaphore=h<VkSemaphore>(13);
        c.mapped=f.readback.data(); c.byte_size=16; c.extent={2,2}; c.format=VK_FORMAT_B8G8R8A8_UNORM;
        c.reset_command_buffer=reset_cb; c.begin_command_buffer=begin_cb; c.end_command_buffer=end_cb;
        c.cmd_pipeline_barrier=barrier; c.cmd_copy_image_to_buffer=read_image; c.queue_submit=submit;
        c.reset_fences=reset_fences; c.wait_for_fences=wait_fences;
    }
    static void sample(OpenXRRuntime& r, unsigned sample) {
        std::array<XrView,2> views{};
        for(unsigned eye=0;eye<2;++eye) {
            views[eye]={XR_TYPE_VIEW}; views[eye].pose={{0,0,0,1},{(eye ? .032f : -.032f)+sample*.01f,1.7f,.2f}};
            views[eye].fov={-.8f,.8f,.8f,-.8f};
        }
        r.m_pose_refresh_requested=false;
        r.update_head_pose(views,XR_VIEW_STATE_ORIENTATION_VALID_BIT|XR_VIEW_STATE_POSITION_VALID_BIT,1'000'000'000+sample*11'000'000);
    }
    static void corrupt_size(OpenXRRuntime& r) { r.m_sequential_scene_bytes[1].clear(); }
    static void no_copy_buffer(OpenXRRuntime& r) {r.m_game_scene_capture.mapped=nullptr;}
    static GameVulkanCopyContext stock_copies(OpenXRRuntime& r) {
        auto& game=r.m_game_scene_capture;
        game.get_fence_status=fence_status;game.free_command_buffers=no_free_cb;
        r.m_stock_worker_active=true; // The test services completion explicitly.
        r.m_stock_copy_swapchain=h<VkSwapchainKHR>(40);r.m_stock_copy_generation=1;
        for(uint32_t eye{};eye<2;++eye) {
            auto& slot=r.m_stock_readbacks[eye];slot.buffer=h<VkBuffer>(110+eye);
            slot.mapped=f.stock_readback[eye].data();slot.command=h<VkCommandBuffer>(120+eye);
            slot.fence=h<VkFence>(130+eye);slot.ready=h<VkSemaphore>(140+eye);
        }
        return {h<VkPhysicalDevice>(7),game.device,game.queue,0,no_device_proc,no_memory_props};
    }
    static void finish_stock(OpenXRRuntime& r,bool stale) {
        r.m_stock_pose_interest_until={};
        if(stale) r.m_private_schedule->stock_expiry=std::chrono::steady_clock::now();
        r.finish_stock_copies();
    }
    static void uncached_right(OpenXRRuntime& r) { r.m_stock_readbacks[1].uncached=true; }
    static void last_right_moment(OpenXRRuntime& r,bool pending_panel) {
        require(r.m_private_schedule && r.m_private_schedule->delivery_paced &&
            r.m_private_schedule->stock_queued_eyes==1,"only left has been submitted");
        r.m_stock_world_visible=true;
        r.m_stock_display_kind=OpenXRRuntime::StockFrameKind::World;
        r.m_stock_pose_interest_until=std::chrono::steady_clock::now()+std::chrono::milliseconds(100);
        r.m_stock_panel_pending=pending_panel;
        r.m_private_schedule->stock_expiry=std::chrono::steady_clock::now()+std::chrono::milliseconds(8);
    }
    static void check_right_saved(const OpenXRRuntime& r) {
        require(r.m_stock_outcomes.skipped_queue_right==1 && r.m_stock_outcomes.delivery_guard==1 &&
            !r.m_stock_outcomes.right_queued && !r.m_stock_readbacks[1].serial &&
            !r.m_stock_readbacks[1].receipt,"late right recorded once without touching its WSI slot");
        require(r.m_stock_outcomes.guard_samples==1 && !r.m_stock_outcomes.guard_tail_us,
            "rejected before queue has a matched right claim and no invented GPU tail");
        require(r.m_stock_pose_requested==!r.m_stock_panel_pending &&
            r.m_stock_outcomes.guard_retries==unsigned(!r.m_stock_panel_pending),
            "early guard keeps the world retry but never preempts a pending menu");
    }
    static void overlap(OpenXRRuntime& r,bool cancel,bool expired=false,bool busy=false,unsigned change=0) {
        f.pipeline=true;
        f.predicted+=33'000'000;
        r.m_stock_display_kind=cancel ? OpenXRRuntime::StockFrameKind::World : OpenXRRuntime::StockFrameKind::Panel;
        r.m_private_schedule->stock_sampled-=std::chrono::milliseconds(20);
        const auto previous=r.m_private_schedule->pose;
        r.prefetch_stock_frame_locked();
        r.prefetch_stock_frame_locked();
        require(f.waits==2 && f.begins==1 && f.waited && f.begun && !f.ends,
            "one pipelined wait must not discard the current upload");
        CameraRenderPose next;
        CameraFrameKey key{101,2,3,55,3};
        std::optional<OpenXRRuntime::AlternateEye> left;
        const auto select_next=[&] {
            require(r.begin_stock_camera_frame(key,next) && next.schedule!=previous.schedule &&
                next.display_time==f.predicted,"successor locates against its own wait");
            const auto claim=[&] {
                const auto take=[&](uint64_t cut,uint64_t swapchain) {
                    return r.claim_private_alternate_eye(key,next,change ? 2 : 1,1,cut,h<VkQueue>(9),
                        h<VkSwapchainKHR>(swapchain),1,2,2,VK_FORMAT_B8G8R8A8_UNORM,CameraLeaseDomain::StockOpenXR,11);
                };
                if(change) require(!take(1,40) && !take(2,41),"same-cut owner change and new surface both rejected");
                return take(change ? 2 : 1,40);
            };
            if(change==3) {
                std::unique_lock holder(r.m_frame_call_mutex);
                left=std::async(std::launch::async,claim).get();
                holder.unlock();
                r.drain_stock_cancellations_locked();
            } else left=claim();
            require(left && !left->eye && left->lease.current(),"overlapping left has an independent lease");
        };
        if(!busy) select_next();
        else f.during_upload=[&] {
            require(!r.m_private_schedule,"the old upload must have detached its camera before waiting");
            std::async(std::launch::async,select_next).get();
        };
        if(cancel) r.request_recenter();
        for(unsigned i{};i<2;++i) {
            auto& slot=r.m_stock_readbacks[i];
            require(slot.receipt && slot.receipt->pose.schedule==previous.schedule &&
                r.publish_rendered_pixels(*slot.receipt,slot,16),"only the original pair enters the XR upload");
            slot.receipt.reset();slot.serial=0;
        }
        std::unique_lock frame(r.m_frame_call_mutex);
        require(r.submit_captured_scene_locked(true,true) && f.ends==1 && f.ended_time==previous.display_time &&
            f.layer_count==1 && f.waited && !f.begun && r.hold_stock_world(),
            "the completed frame submits before promoting the next camera");
        f.during_upload={};
        require(left && !r.m_stock_admission_open && r.m_stock_outcomes.borrowed==(busy ? (change ? 4u : 2u) : 0u),
            "admission permits the next begin and claim only during the driver's wait");
        frame.unlock();
        if(expired) r.m_stock_ahead->stock_expiry=std::chrono::steady_clock::now();
        const bool promoted=r.service_stock_pose_request_locked();
        if(expired) {
            require(promoted && f.ends==1 && f.begins==2 && !left->lease.current() &&
                r.m_private_schedule && r.m_private_schedule->stock_cancelled && !r.m_stock_ahead,
                "expired prefetch consumes Begin and revokes the lease, not an empty End");
            f.allow_discard=true;
            f.predicted+=100'000'000;
            require(r.replace_missed_stock_frame_locked() && f.ends==1 && f.waits==3 && f.begins==3 &&
                r.m_stock_outcomes.discarded==1 && r.m_private_schedule->pose.schedule!=next.schedule,
                "a fresh wait replaces an invalid promotion without a zero-layer flash");
            require(r.close_private_schedule_empty() && f.ends==2,"balanced discard teardown");
            return;
        }
        require(promoted!=cancel && left->lease.current()!=cancel && f.waits==2 && f.begins==2 &&
            !f.waited && !r.m_stock_ahead,"consume the queued wait exactly once even on recenter");
        if(!cancel) {
            require(r.m_private_schedule && r.m_private_schedule->pose.schedule==next.schedule &&
                r.m_stock_outcomes.overlapped==1 && r.m_stock_outcomes.promoted==1,
                "promotion keeps the left pose and its remaining time budget");
            if(change) {
                CameraRenderPose second;
                const CameraFrameKey right{101,2,4,55,4};
                require(!r.m_released_stock_projection && r.m_stock_outcomes.cut_left==1 &&
                    r.begin_stock_camera_frame(right,second) && same_camera_render_pose(next,second),
                    "old EndFrame cannot reinstall a repeat across the new cut");
                const auto take=[&](uint64_t cut) {
                    return r.claim_private_alternate_eye(right,next,2,1,cut,h<VkQueue>(9),h<VkSwapchainKHR>(40),
                        1,2,2,VK_FORMAT_B8G8R8A8_UNORM,CameraLeaseDomain::StockOpenXR,12);
                };
                require(!take(1) && take(2).has_value(),"new right must match the fresh left cut");
            }
            require(r.abandon_private_camera_frame(next,3),"retire the second schedule independently");
        }
        require(f.ends==2 && !f.begun && !left->lease.current(),"balanced XR frames on pipeline teardown");
    }
    static void restart_cut(OpenXRRuntime& r,const CameraFrameKey& key,const CameraRenderPose& old,
        const CameraRenderLease& first,const CameraRenderReceipt& prior,bool stage,const GameVulkanCopyContext& game) {
        auto& slot=r.m_stock_readbacks[0];
        if(stage) {
            require(r.publish_rendered_pixels(prior,slot,16),"pre-cut left already in staging");
            slot.receipt.reset();slot.serial=0;
        }
        const auto expiry=r.m_private_schedule->stock_expiry;
        const auto expected_frames=unsigned(!r.m_private_schedule->delivery_paced);
        if(!expected_frames) r.m_display_observed-=std::chrono::milliseconds(25);
        CameraRenderPose fresh;
        const auto restart=[&](uint64_t surface) {
            return r.claim_private_alternate_eye(key,old,2,1,2,h<VkQueue>(9),h<VkSwapchainKHR>(surface),1,2,2,
                VK_FORMAT_B8G8R8A8_UNORM,CameraLeaseDomain::StockOpenXR,11,&fresh);
        };
        {
            const auto attempts=r.m_stock_cut_retries.load();
            std::unique_lock holder{r.m_frame_call_mutex};
            auto blocked=std::async(std::launch::async,[&]{return restart(40);});
            const auto status=blocked.wait_for(std::chrono::seconds(1));
            holder.unlock();
            require(status==std::future_status::ready && !blocked.get() && !fresh.schedule &&
                first.current()!=stage && r.m_private_schedule->stock_expiry==expiry &&
                r.m_stock_cut_retries==attempts+1 && !r.m_stock_cut_recovered,
                "a contended camera cut retries once within budget without consuming the old right turn");
        }
        require(!restart(41) && first.current()!=stage && !fresh.schedule,"cut cannot authorize a different swapchain");
        f.invalid_views=true;
        require(!restart(40) && first.current()!=stage && !fresh.schedule,"no restart on invalid tracking");
        f.invalid_views=false;
        const auto left=restart(40);
        require(fresh.views[0].fov.angleUp==old.views[0].fov.angleUp &&
            fresh.views[1].fov.angleDown==old.views[1].fov.angleDown,
            "cut rebuilds the projection at the reserved HUD size, not the next requested size");
        require(left && !left->eye && left->lease.current() && !first.current() &&
            fresh.sequence>old.sequence && fresh.schedule>old.schedule &&
            (expected_frames ? fresh.display_time==old.display_time && r.m_private_schedule->stock_expiry==expiry :
                fresh.display_time>old.display_time && r.m_private_schedule->stock_expiry>=expiry) &&
            !r.m_private_schedule->stock_queued_eyes &&
            !r.m_private_schedule->captured_eyes && !r.m_private_pair.pending_left() &&
            r.m_stock_outcomes.cut_restart==1 && r.m_stock_outcomes.cut_queued==1 &&
            r.m_stock_outcomes.cut_staged==unsigned(stage) && f.waits==expected_frames && f.begins==expected_frames && !f.ends,
            "a cut only renews display timing if the discarded eye owned no XR frame");
        require(!r.publish_rendered_pixels(prior,slot,16) && !r.abandon_private_camera_frame(old,key.engine_frame) &&
            !restart(40) && left->lease.current(),"late old pixels and stale cancellation cannot reach the new shot");
        if(!stage) {
            require(slot.serial && slot.receipt && slot.receipt->pose.schedule==old.schedule,
                "pending Vulkan work stays pinned under its own receipt");
            auto replacement=prior;
            replacement.pair=left->pair;replacement.pose=fresh;replacement.engine_frame=key.engine_frame;
            replacement.camera_owner=2;replacement.camera_cut=2;replacement.acquire_sequence=11;
            replacement.rendered_fov=fresh.views[0].fov;
            require(r.readback_receipt_current(replacement),"the new shot must have a live independent owner");
            const auto wait=h<VkSemaphore>(91);
            auto queue=[&] {return r.queue_stock_eye_copy(game,h<VkImage>(41),1,&wait,replacement,false);};
            auto pinned=[&] {
                return queue().result==PrivateSceneCaptureResult::RejectedBeforeSubmit && f.game_submits==1 &&
                    slot.serial && slot.receipt && slot.receipt->pose.schedule==old.schedule;
            };
            r.m_stock_present_status[0]=0;
            require(pinned(),"a completed GPU copy alone cannot retire a cut slot");
            r.m_stock_present_status[0]=1;
            f.completed[slot.fence]=false;
            require(pinned(),"a successful Present alone cannot retire a cut slot");
            f.completed[slot.fence]=true;
            r.m_stock_admission_open=true;
            require(pinned(),"borrowed admission cannot retire a possible worker source");
            r.m_stock_admission_open=false;
            ++replacement.image;
            require(r.queue_stock_eye_copy(game,h<VkImage>(replacement.image),1,&wait,replacement,false).result==
                PrivateSceneCaptureResult::RejectedBeforeSubmit,"a different image cannot reclaim the slot");
            --replacement.image;
            const auto copy=queue();
            require(copy.result==PrivateSceneCaptureResult::Captured && f.game_submits==2 &&
                slot.receipt && slot.receipt->pose.schedule==fresh.schedule && r.m_stock_outcomes.retired_slots==1,
                "a reacquired, completed cut slot takes the fresh eye without waiting for a scan");
            copy.presented(VK_SUCCESS);
            f.completed[slot.fence]=true;
        }
        CameraRenderPose right;
        CameraFrameKey next=key;++next.scope;++next.engine_frame;
        require(r.begin_stock_camera_frame(next,right) && same_camera_render_pose(fresh,right),
            "the next right belongs to the new pose");
        auto lease=r.claim_private_alternate_eye(next,right,2,1,2,h<VkQueue>(9),h<VkSwapchainKHR>(40),1,2,2,
            VK_FORMAT_B8G8R8A8_UNORM,CameraLeaseDomain::StockOpenXR,12);
        require(lease && lease->eye==1 && lease->pair==left->pair && r.abandon_private_camera_frame(right,next.engine_frame)
            && !left->lease.current() && !lease->lease.current() && f.ends==expected_frames,
            "the replacement shot retires only a real XR frame");
    }
    static void lose_staged_left(OpenXRRuntime& r,bool wrong_pair) {
        auto& slot=r.m_stock_readbacks[0];
        const auto receipt=*slot.receipt;
        slot.receipt.reset();slot.serial=0;
        require(r.publish_rendered_pixels(receipt,slot,16),"left reached staging before the right eye");
        auto& left=r.m_scene_upload.stock[0];
        if(wrong_pair) ++left.pair;
        else ++left.schedule;
    }
    static void check_direct_staging(OpenXRRuntime& r,bool uncached) {
        const auto& eyes=r.m_scene_upload.stock;
        require(eyes[0].schedule && eyes[0].schedule==eyes[1].schedule && eyes[0].pair==eyes[1].pair &&
            eyes[0].sampled==16 && eyes[1].sampled==16 && eyes[0].sample[0]==std::byte{17} &&
            eyes[1].sample[0]==std::byte{34},"paired staging preserves per-eye source samples");
        require(r.m_pending_sequential_scene_bytes[0].empty() &&
            r.m_pending_sequential_scene_bytes[1].size()==(uncached ? 16u : 0u) &&
            r.m_sequential_scene_bytes[0].empty() && r.m_sequential_scene_bytes[1].empty() &&
            !r.m_sequential_scene_valid[0] && !r.m_sequential_scene_valid[1],
            "cached stock readbacks do not retain duplicate images or authorize a legacy upload");
        require(!r.m_stock_outcomes.dark && !r.m_stock_outcomes.same_pixels &&
            r.m_stock_outcomes.claim_total_us+r.m_stock_outcomes.spacing_total_us+
            r.m_stock_outcomes.right_render_total_us+r.m_stock_outcomes.right_tail_total_us==r.m_stock_outcomes.max_age_us,
            "fresh pair interval accounts for the whole latency exactly once");
    }
    static void stop_simulator(OpenXRRuntime& r) {
        std::scoped_lock lock{r.m_frame_call_mutex};
        require(!r.stop_requested_locked(),"no stop request outside an isolated preview");
        wchar_t existing[1024]{};
        const auto len=GetModuleFileNameW(nullptr,existing,DWORD(std::size(existing)));
        require(len && len<std::size(existing),"a read-only marker for the isolated monitor");
        r.m_simulator_stop_file=existing;
        require(r.start_simulator_stop_monitor() && !r.start_simulator_stop_monitor(),"one monitor per preview");
        const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(2);
        while(!r.stop_requested_locked() && std::chrono::steady_clock::now()<until) Sleep(1);
        require(r.stop_requested_locked(),"the stop request can arrive while delivery owns the frame lock");
        r.retire_stock_simulator_locked();
        require(!r.stop_requested_locked() && !r.ready() && !r.presentation_ready() && !r.m_stock_worker_active && !r.m_private_schedule &&
            r.m_game_scene_capture.device==h<VkDevice>(8) && r.m_stock_readbacks[0].ready==h<VkSemaphore>(140),
            "retirement keeps Detroit's pending presentation and WSI resources alive");
    }
    static void native_monitor_recovery(OpenXRRuntime& r,OpenXRRuntime::StockDisplayImage target) {
        require(!r.spectator_can_recover(target,1),"AFR still requires a matching right");
        const auto prior=stock_display_launch.exchange(StockDisplayLaunch::NativeHeadset);
        require(r.spectator_can_recover(target,1) && !r.spectator_can_recover(target,2) &&
            !r.spectator_can_recover(target,0),"Native can follow the whole atlas only on the same shot");
        const auto saved=r.m_stock_spectator.saved;
        r.m_stock_spectator.saved=std::chrono::steady_clock::now()-std::chrono::milliseconds(365);
        require(r.spectator_can_follow(target,1,0,true) && !r.spectator_can_follow(target,2,0,true) &&
            !r.spectator_can_recover(target,1),"only a verified Native world gap may bridge a delayed camera");
        r.m_stock_spectator.saved-=std::chrono::milliseconds(65);
        require(!r.spectator_can_follow(target,1,0,true),"desktop bridge is bounded");
        r.m_stock_spectator.saved=saved;
        ++target.acquisition;
        require(!r.spectator_can_recover(target,1),"never restore across missing presents");
        stock_display_launch.store(prior);
    }
    static void spectator(OpenXRRuntime& r) {
        r.m_stock_spectator.attempted=r.m_stock_spectator.bound=true;
        r.m_stock_spectator.buffer=h<VkBuffer>(180);
        r.m_game_scene_capture.cmd_copy_buffer_to_image=restore_desktop;
    }
    static auto monitor_only(OpenXRRuntime& r,const GameVulkanCopyContext& game,
                             OpenXRRuntime::StockDisplayImage target,VkSemaphore wait) {
        const auto prior=stock_display_launch.exchange(StockDisplayLaunch::NativeHeadset);
        auto& hold=r.m_monitor_slots[target.index];
        hold.command=h<VkCommandBuffer>(220);hold.fence=h<VkFence>(230);hold.ready=h<VkSemaphore>(240);
        auto& busy=r.m_stock_readbacks[target.index];
        busy.serial=77;
        busy.submission_uncertain=true;
        require(!r.queue_stock_spectator(game,target,1,&wait,1,0,true).present_status,
            "independent mirror never retries an uncertain WSI submission");
        busy.submission_uncertain=false;
        auto result=r.queue_stock_spectator(game,target,1,&wait,1,0,true);
        require(result.present_status==&r.m_monitor_status[target.index] && result.present_ready==hold.ready &&
            busy.serial==77 && !hold.serial && !hold.receipt && !hold.mapped && r.m_gap_isolated==1,
            "monitor can present without borrowing an active XR readback");
        busy.serial=0;
        f.completed[hold.fence]=true;
        stock_display_launch.store(prior);
        return result;
    }
    template<class F>
    static auto during_composition(OpenXRRuntime& r,F copy) {
        std::unique_lock compositor(r.m_frame_call_mutex);
        auto result=std::async(std::launch::async,copy);
        const bool returned=result.wait_for(std::chrono::milliseconds(150))==std::future_status::ready;
        compositor.unlock();
        require(returned,"desktop-only copies cannot wait on xrEndFrame");
        return result.get();
    }
    static bool service_stock_pose(OpenXRRuntime& r) {return r.service_stock_pose_request_locked();}
    static void wmr_clock(OpenXRRuntime& r) {
        using namespace std::chrono;
        r.m_pair_pacing=true;
        XrFrameState last{XR_TYPE_FRAME_STATE};
        last.predictedDisplayPeriod=11'000'000;
        last.predictedDisplayTime=f.predicted;
        last.shouldRender=XR_TRUE;
        r.observe_display_clock(last);
        const auto at=r.m_display_observed;
        require(r.stock_tracking_time(at)==f.predicted &&
            r.stock_tracking_time(at+22ms)==f.predicted+22'000'000 &&
            r.stock_tracking_time(at+32ms)==f.predicted+33'000'000 &&
            !r.stock_tracking_time(at-1ms),
            "a fractional tick targets the next display slot, not the one already missed");
        r.m_display_clock.predictedDisplayTime=INT64_MAX-11'000'000;
        require(r.stock_tracking_time(at+11ms)==INT64_MAX && !r.stock_tracking_time(at+12ms),
            "rounding up cannot wrap the runtime clock");
        r.m_display_clock=last;
        f.ipd=.064f;
    }
    static void prediction() {
        using namespace std::chrono;
        f={};
        OpenXRRuntime r;setup(r);wmr_clock(r);
        r.m_session_state=XR_SESSION_STATE_FOCUSED;
        r.m_stock_world_visible=true;
        r.m_stock_display_kind=OpenXRRuntime::StockFrameKind::World;
        auto now=steady_clock::now();
        auto& prediction=r.m_prediction;
        constexpr int64_t tick=11'000'000;
        const auto train=[&](uint64_t cut,int count) {
            for(int i=0;i<count;++i) prediction.observe(35'000'000,tick,1,cut,now);
        };
        train(42,11);
        require(!prediction.lead,"a handful of hitches cannot advance the view");
        train(42,25);
        require(prediction.lead==tick/2 && !prediction.target(INT64_MAX,tick,1,now).advance &&
            !prediction.target(1,tick,2,now).advance && !prediction.target(1,tick,1,now+101ms).advance,
            "bounded advance cannot cross overflow, recenter or a gap");
        prediction.observe(2'230'000,tick,1,42,now);
        require(prediction.lead==230'000,"fall immediately on faster deliveries");
        train(43,1);require(!prediction.lead,"new shot discards old distribution");
        train(43,24);
        OpenXRRuntime::ScheduledCameraFrame s;
        require(r.reserve_stock_render_locked(s),"test reservation");
        CameraRenderPose p;
        auto at=steady_clock::now();
        const auto base=r.stock_tracking_time(at);
        require(r.locate_stock_claim(s,p,at) && s.prediction.base==base &&
            p.display_time==base+tick/2 && s.state.predictedDisplayTime==p.display_time &&
            f.located_time==p.display_time && f.locates==1,"advanced pose is a real atomic stereo Locate");
        const auto sequence=r.m_eye_view_sequence;
        p.schedule=s.pose.schedule;
        s.pose=p;
        r.m_performance_requested=true;
        f.locate_offset+=.01f;
        r.audit_stock_prediction(s,at);
        r.audit_stock_prediction(s,at+10ms);
        require(f.locates==2 && f.located_time==p.display_time && r.m_eye_view_sequence==sequence &&
            r.m_stock_outcomes.prediction.samples==1 && r.m_stock_outcomes.prediction.max_offset_um>=9900,
            "bounded same-time audit never updates the camera or consumes a sequence");
        f.reject_prediction_once=true;
        require(r.locate_stock_claim(s,p,at) && f.locates==4 && p.display_time==base &&
            !s.prediction.advance && !prediction.lead && r.m_stock_outcomes.prediction.invalid==1,
            "unsupported future time retries on the unadjusted tick");
        r.m_display_observed=at-60ms;
        at-=35ms;
        const auto stale=r.stock_tracking_time(at);
        require(r.locate_stock_claim(s,p,at) && f.locates==6 && p.display_time>stale &&
            r.m_stock_outcomes.prediction.retries==1 && !f.waits && !f.begins,
            "stalled locate re-samples before either eye is owned, without frame calls");
        auto& stats=r.m_stock_outcomes.prediction;
        stats.delivered({100'000'000,5'000'000},135'000'000);
        require(stats.base.percentile(95)==35 && stats.remaining.percentile(50)==30,
            "separate target delta from time spent rendering");
        StockDeliveryMonitor m;
        m.observe_fence(28000);
        for(int i=0;i<7;++i) m.observe_fence(9000);
        require(!m.fence_calibrated() && m.tail_window(now,now-48ms,40000,now+52ms)==0us,
            "cold fence samples do not arm the native pacing waits");
        m.observe_fence(9000);
        require(m.fence_calibrated() && m.assist_start(now)==7600us,"eight usable observations arm the copy tail");
        require(m.tail_window(now,now-48ms,40000,now+52ms)==1500us &&
            m.tail_window(now,now-41ms,40000,now+59ms)==0us &&
            m.tail_window(now,now-48ms,40000,now+10ms)==0us &&
            m.tail_window(now,now-28ms,20000,now+72ms)==0us,"only pace near a measured fence with slack");
        m={};
        require(!m.fence_calibrated(),"panel discards the old fence calibration");
        for(int n=0;n<8;++n) m.observe_fence(13000);
        require(m.single_assist(now,60ms)==12250us && m.assist_start(now)==8000us,
            "slow Native GPUs reserve fence wakeups for the measured tail without altering AFR");
        require(m.single_assist(now,23ms)==8000us,"do not defer urgent copies");
        m.record(80,'X',0,85000,100000,now);
        m.record(81,'X',0,85000,100000,now);
        require(m.single_assist(now,60ms)==8000us &&
            m.single_assist(now+600ms,60ms)==12250us,"pressure temporarily restores the conservative path");
        m={};
        for(int n=0;n<8;++n) m.observe_fence(24000);
        require(m.single_assist(now,60ms)==18000us,"long GPU tail remains bounded");
    }
    static void native_overlap() {
        using Check=OpenXRRuntime::StockSubtitleContinuity;
        Check subtitles;
        subtitles.observe(71,71,1,3,true);
        subtitles.observe(72,72,1,1,true);
        require(subtitles.observe(73,73,1,3,true)==Check::Event::Hole,"both HUD tiles share one tick");
        const auto saved=stock_display_launch.exchange(StockDisplayLaunch::NativeHeadset);
        for(unsigned scenario=0;scenario<4;++scenario) {
            f={};f.strict_order=true;
            OpenXRRuntime r;setup(r);wmr_clock(r);stock_copies(r);
            r.m_stock_world_visible=true;
            r.m_stock_display_kind=OpenXRRuntime::StockFrameKind::World;
            const CameraFrameKey first{101,2,1,55,1},second{101,2,2,55,2},third{101,2,3,55,3};
            CameraRenderPose p[3];
            require(!r.begin_stock_camera_frame(first,p[0]) && service_stock_pose(r),"native starts from worker clock");
            auto claim=[&](const auto& key,unsigned i) {
                f.locate_offset+=.01f;
                require(r.begin_stock_camera_frame(key,p[i]),"reserve an independent native camera");
                auto a=r.claim_private_alternate_eye(key,p[i],1,1,1,h<VkQueue>(9),h<VkSwapchainKHR>(40),
                    1,2,2,VK_FORMAT_B8G8R8A8_UNORM,CameraLeaseDomain::StockOpenXR,i+1);
                require(a && !a->eye && a->pair==p[i].schedule,"one native lease per game tick");
                return std::move(a->lease);
            };
            auto a=claim(first,0);
            auto b=claim(second,1);
            CameraRenderPose extra;
            require(!r.begin_stock_camera_frame({101,2,4,55,4},extra) && !r.m_atlas_tail,
                "nonadjacent tick cannot consume the last slot");
            auto c=claim(third,2);
            require(p[0].schedule<p[1].schedule && p[1].schedule<p[2].schedule && f.locates==3 &&
                !r.begin_stock_camera_frame({101,2,4,55,4},extra) && r.m_stock_outcomes.atlas_full==1 &&
                !r.m_stock_turn && !r.m_expected_right_tick,"never add a fourth slot or an AFR right");
            if(scenario==0) {
                require(r.prepare_stock_render_locked(true) && !a.current() && b.current() && c.current() &&
                    r.m_private_schedule->key==second && r.m_stock_ahead->key==third && !r.m_atlas_tail,
                    "native camera, pose and lease advance together");
                require(r.prepare_stock_render_locked(true) && !b.current() && c.current() &&
                    r.m_private_schedule->key==third && !r.m_stock_ahead,"promote only once");
            } else if(scenario==1) {
                require(r.cancel_camera_locked(p[2],3,true,false) && a.current() && b.current() &&
                    !c.current() && !r.m_atlas_tail,"cancelling the tail preserves both predecessors");
            } else if(scenario==2) {
                require(r.cancel_camera_locked(p[1],2,true,false) && a.current() && !b.current() &&
                    !c.current() && !r.m_atlas_tail,"a cancelled predecessor invalidates its tail");
            } else {
                r.request_recenter();
                require(r.prepare_stock_render_locked(true) && !a.current() && !b.current() &&
                    !c.current() && !r.m_atlas_tail && !r.m_stock_ahead,"no native pose crosses recenter");
            }
            r.cancel_stock_ahead();
            r.close_private_schedule_empty();
            require(!f.waits && !f.begins && !f.ends,"native reservations do not create compositor frames");
        }
        stock_display_launch.store(saved);
    }
    static void wmr_budget(OpenXRRuntime& r) {
        using namespace std::chrono;
        OpenXRRuntime::StockFenceAssist assist;
        const auto start=steady_clock::now();
        StockFirstProjection first;
        require(!first.defer(start,start+15ms),"no startup hold without a displayed panel");
        first.panel=start;
        require(!first.defer(start,start+32ms) && first.defer(start,start+27ms),
            "reserve room for the parking lot first upload before waiting on XR");
        require(!first.defer(start,start+22ms) && first.defer(start,start+20ms),
            "relax the extra reserve on the next candidate");
        first.panel=start+40ms;
        require(!first.defer(start+40ms,start+55ms),"a slow startup cannot keep rearming the reserve");
        first={};first.panel=start;
        require(!first.defer(start+251ms,start+271ms) && !first.defer(start-1ms,start+15ms),
            "neither stale nor future panel timestamps allow extra deferrals");
        first.uploaded=true;
        require(!first.defer(start,start+15ms),"no startup hold after the first projection upload");
        require(assist.available(start,start,1,23ms),"initial right fence may assist");
        require(!assist.available(start+2ms,start,1,65ms,2500us,true) &&
            assist.available(start+3ms,start,1,65ms,2500us,true),"GPU tail can wake on a Native pair with ample slack");
        require(!assist.available(start+4ms,start,1,31ms) && !assist.available(start+6ms,start,1,46ms) &&
            assist.available(start+5ms,start,1,31ms),"target the actual fence tail on slow renders only");
        assist.record(start+5ms,1ms,1);
        require(!assist.available(start+6ms,start,1,30ms,5ms,true,true) &&
            assist.available(start+6ms,start,1,20ms,5ms,true,true) &&
            assist.available(start+6ms,start,2,30ms,5ms,true,true),
            "one steady single-source wait per image, keep the urgent rescue and independent serials");
        require(assist.available(start+6ms,start,1,30ms),"second tail attempt after a timeout");
        assist.record(start+6ms,1ms,1);
        require(!assist.available(start+7ms,start,1,29ms) && assist.available(start+7ms,start,2,29ms),
            "two early waits per serial, not per scheduling pass");
        assist={};
        assist.record(start,2029us,1);
        require(!assist.available(start+1999ms,start,2,23ms) &&
            !assist.available(start+2s,start+1996ms,2,23ms) &&
            assist.available(start+2s,start+1995ms,2,23ms),"isolated oversleep backs off then retries late in the copy");
        assist.record(start+2s,1ms,2);
        require(assist.available(start+2001ms,start+1995ms,2,23ms),"a timeout can cover the next ms of the tail");
        assist.record(start+2001ms,1ms,2);
        require(!assist.available(start+3s,start,2,23ms) && assist.available(start+3s,start,3,23ms),
            "after a slow wait at most two assists per right image");
        assist.record(start+3s,2ms,3);
        require(!assist.available(start+6s,start,4,30ms),"repeated oversleep reverts to polling");
        require(!assist.available(start+32999ms,start,4,23ms) && assist.available(start+33s,start,4,23ms),
            "cluster of slow waits cools down without another headset launch");
        assist={};
        assist.record(start,3083us,1);
        assist.record(start+84s,2064us,2);
        require(!assist.available(start+85s,start,3,23ms) && assist.available(start+86s,start,3,23ms) &&
            !assist.available(start+86s,start,2,23ms),"r98 Fugitives: isolated delays 84s apart recover independently");
        assist={};
        assist.record(start,4ms,1);
        require(!assist.available(start+120s,start,2,23ms),"a single severe oversleep disables timed waits");
        using Subtitle=OpenXRRuntime::StockSubtitleContinuity;
        using Event=Subtitle::Event;
        Subtitle line;
        require(line.observe(1,2,23,0)==Event::None && line.observe(3,4,23,2)==Event::None &&
            line.observe(5,6,23,3)==Event::Edge && line.observe(7,8,23,1)==Event::None &&
            line.observe(9,10,23,0)==Event::Edge,"AFR line onset and exit require chronological neighbours");
        line.observe(11,12,23,3);
        line.observe(13,14,23,2);
        require(line.observe(15,16,23,3)==Event::Hole,"only a split inside a continuous line is a one-eye hole");
        line.observe(17,18,23,1);
        require(line.observe(21,22,23,3)==Event::None,"do not infer subtitle misses across a skipped pair");
        line.observe(23,24,23,1);
        require(line.observe(25,26,24,3)==Event::None,"camera cut breaks subtitle history");
        line.observe(27,28,24,1);
        require(line.observe(29,30,24,4)==Event::None,"missing grade cannot classify a subtitle edge");
        line.observe(31,32,24,1);
        require(line.observe(33,34,24,3)==Event::None,"first split after a missing grade remains unclassified");
        auto& budget=r.m_stock_delivery_budget;
        require(budget.guard(11'000'000)==11ms && budget.guard(22'000'000)==12ms,
            "cold delivery reserves one bounded refresh");
        for(int i=0;i<31;++i) budget.record(3ms);
        require(budget.guard(11'000'000)==11ms,"do not reclaim time from partial evidence");
        budget.record(4ms);
        require(budget.guard(11'000'000)==8ms,"a warm transfer can fit inside the former 11ms guard");
        budget.record(6ms);
        require(budget.guard(11'000'000)==10ms,"keep the recent peak plus four milliseconds");
        budget.record(14ms);
        require(budget.guard(11'000'000)==11ms,"a spike removes all reclaimed headroom");
        for(int i=0;i<32;++i) budget.record(2ms);
        require(budget.guard(11'000'000)==8ms,"a spike ages out only after a full new window");
        auto clock=r.m_display_clock;
        ++clock.predictedDisplayPeriod;
        r.observe_display_clock(clock);
        require(budget.guard(11'000'000)==8ms,"nanosecond rounding is not a refresh change");
        r.observe_display_clock({XR_TYPE_FRAME_STATE});
        require(budget.guard(11'000'000)==11ms,"loss of renderable timing discards cost history");
        wmr_clock(r);
    }
    static void prepare_moving_shot(OpenXRRuntime& r,bool trim) {
        using namespace std::chrono;
        auto& prior=*r.m_private_schedule;
        require(prior.stock_right && prior.leases[1],"two applied cameras before lead control");
        r.m_stock_world_visible=true;
        r.m_stock_display_kind=OpenXRRuntime::StockFrameKind::World;
        const auto now=steady_clock::now();
        prior.stock_sampled=now-60ms;
        prior.stock_expiry=now+40ms;
        r.prefetch_stock_frame_locked();
        require(r.m_stock_ahead && !r.m_stock_ahead->key.engine_frame &&
            !r.m_stock_ahead->pose.sequence,"only an unlocated successor can be paced");
        auto key=*prior.stock_right;
        ++key.engine_frame;++key.scope;
        r.m_stock_submit_thread=GetCurrentThreadId();
        require(r.stock_lead_budget(key,now)==0us,"never wait on your own WSI path");
        r.m_stock_submit_thread=GetCurrentThreadId()==1 ? 2 : 1;
        const auto claims=prior.claim_us;
        prior.claim_us={0,16'000};
        const auto budget=r.stock_lead_budget(key,now);
        require(budget>=6ms && budget<=8ms && r.stock_lead_budget(key,now+8ms)==0us &&
            r.stock_lead_budget(key,now-20ms)==0us && r.stock_lead_budget(key,now+36ms)==0us,
            "trim reserves an entire right tick, copy and XR guard");
        prior.claim_us[1]=32'000;
        require(r.stock_lead_budget(key,now)==0us,"slow right tick must not inherit a delay");
        prior.claim_us[1]=23'000;
        const auto early=now-14ms;
        require(native_lead_window(now,now-50ms,now+50ms,now+25ms,10ms)==5ms &&
            native_lead_window(now,now-36ms,now+50ms,now+25ms,10ms)==0us &&
            native_lead_window(now,now-55ms,now+50ms,now+9ms,10ms)==0us &&
            native_lead_window(now,now-74ms,now+26ms,now+25ms,10ms)==0us,
            "Native lead cannot spend either the current delivery guard or successor reservation");
        OpenXRRuntime::StockBacklog backlog;
        {
            StockDeliveryMonitor pressure;
            pressure.record(1,'X',220,100090,101000,now-80ms);
            pressure.record(1,'X',220,100090,101000,now-50ms);
            require(!pressure.late_queue(now),"do not double-charge a single slow frame");
            pressure.record(2,'G',220,90100,96000,now);
            require(pressure.late_queue(now) && !pressure.late_queue(now+410ms) &&
                native_lead_window(now,now-52ms,now+48ms,now+65ms,9ms,true)==12ms &&
                native_lead_window(now,now-74ms,now+26ms,now+65ms,9ms,true)==0us,
                "late queues pace only an unlocated successor, with both original deadlines intact");
            for(unsigned n=0;n<8;++n) pressure.record(3+n,'T',200,51000,64000,now+10ms*n);
            require(!pressure.late_queue(now+100ms),"successful delivery clears backpressure");
            pressure.record(12,'X',220,17000,103000,now+120ms);
            pressure.record(13,'G',220,60000,97000,now+150ms);
            require(!pressure.late_queue(now+150ms),"early submissions must not confuse GPU lag with late recording");
        }
        auto delayed=prior.key;
        delayed.engine_frame=10;
        backlog.missed(delayed,early-120ms);
        backlog.missed(delayed,early-90ms);
        require(!backlog.clustered,"two reports from the same pair cannot change pacing");
        delayed.engine_frame+=2;
        backlog.missed(delayed,early-60ms);
        delayed.engine_frame+=2;
        require(backlog.clustered && backlog.nearby(delayed,early) && !backlog.nearby(delayed,early+250ms),
            "recent independent misses activate short-lived pressure");
        ++delayed.lifetime;
        require(!backlog.nearby(delayed,early),"replacement frontend does not inherit backpressure");
        const auto saved=prior.key;
        delayed=prior.key;
        delayed.engine_frame=10;
        r.m_stock_backlog.missed(delayed,early-110ms);
        prior.key.engine_frame=14;
        require(r.stock_lead_budget(key,early)==0us,"a single miss does not slow a normal camera");
        delayed.engine_frame=12;
        r.m_stock_backlog.missed(delayed,early-50ms);
        require(r.stock_lead_budget(key,early)==6ms && r.stock_lead_budget(key,now+8ms)==0us,
            "clustered misses pace only the next unlocated left, retaining the complete right tail");
        prior.key=saved;
        r.m_stock_backlog={};
        prior.claim_us=claims;
        require(!r.stock_lead_budget(*prior.stock_right,now).count(),"right tick is never delayed");
        prior.stock_queued_eyes=1;
        require(!r.stock_lead_budget(key,now).count(),"do not extrapolate an unknown left submit");
        prior.claim_us={2'000,30'000};
        prior.queued_us[0]=49'000;
        require(r.stock_lead_budget(key,now)==0us && r.stock_lead_budget(key,now-6ms)==0us,
            "slow renders are not a reason to stall a successor after the left has queued");
        prior.queued_us[0]=39'000;
        require(r.stock_lead_budget(key,now)==0us,"do not wait even with a short estimated lead");
        prior.queued_us[0]=61'000;
        require(!r.stock_lead_budget(key,now).count(),"ignore a future timestamp");
        prior.queued_us[0]=49'000;
        require(!r.stock_lead_budget(key,now+30ms).count(),"do not delay after a long camera stall");
        prior.stock_right_conflict=true;
        require(!r.stock_lead_budget(key,now).count(),"conflicting camera ticks cannot phase another Locate");
        prior.stock_right_conflict=false;
        prior.stock_queued_eyes=3;
        require(!r.stock_lead_budget(key,now).count(),"no delay after right submit");
        prior.claim_us=claims;
        prior.queued_us[0]=0;
        prior.stock_queued_eyes=0;
        r.m_stock_panel_pending=true;
        require(!r.stock_lead_budget(key,now).count(),"menu preempts lead control");
        r.m_stock_panel_pending=false;
        ++key.lifetime;
        require(!r.stock_lead_budget(key,now).count(),"a different camera owner cannot inherit a pacing hint");
        if(!trim) r.m_stock_submit_thread=0;
    }
    static void advance_after_left_copy(OpenXRRuntime& r,const CameraFrameKey& key) {
        using namespace std::chrono;
        auto& prior=*r.m_private_schedule;
        auto& slot=r.m_stock_readbacks[0];
        require(slot.receipt && r.publish_rendered_pixels(*slot.receipt,slot,16),
            "left completed on the worker before the next camera callback");
        slot.receipt.reset();slot.serial=0;
        require(!prior.leases[0]->live && prior.leases[1]->live && r.stock_left_staged(prior),
            "completed is distinct from revoked");
        r.m_stock_world_visible=true;
        r.m_stock_display_kind=OpenXRRuntime::StockFrameKind::World;
        r.m_stock_submit_thread=GetCurrentThreadId()==1 ? 2 : 1;
        const auto now=steady_clock::now();
        prior.stock_sampled=now-65ms;
        prior.stock_expiry=now+35ms;
        prior.claim_us={1'000,32'000};
        prior.queued_us[0]=54'000;
        r.prefetch_stock_frame_locked();
        require(r.stock_lead_budget(key,now)==0us,"a staged left cannot delay the next pose");
        auto& staged=r.m_scene_upload.stock[0];
        ++staged.schedule;
        require(!r.stock_left_staged(prior),"different staged schedule");
        --staged.schedule;
        ++staged.pair;
        require(!r.stock_left_staged(prior),"different staged pair");
        --staged.pair;
        r.m_stock_panel_pending=true;
        require(!r.stock_lead_budget(key,now).count(),"a panel cancels phase adjustment");
        r.m_stock_panel_pending=false;
        CameraRenderPose next;
        require(r.begin_stock_camera_frame(key,next) && !r.m_stock_outcomes.lead_samples &&
            next.schedule>prior.pose.schedule && r.m_stock_ahead->pose.sequence==next.sequence &&
            r.stock_left_staged(prior) && !prior.leases[0]->live && prior.leases[1]->live &&
            !f.waits && !f.begins && !f.game_cpu_waits,
            "new pose only, no old lease revival, compositor wait, or partial delivery");
        r.cancel_stock_ahead();
        r.close_private_schedule_empty();
    }
    static void verify_moving_shot(OpenXRRuntime& r,bool trim,bool cut) {
        using namespace std::chrono;
        require(r.m_stock_ahead && r.m_stock_ahead->stock_expiry-r.m_stock_ahead->stock_sampled==100ms &&
            r.m_stock_outcomes.lead_samples==unsigned(trim) && !f.waits && !f.begins &&
            r.m_stock_outcomes.cut_left==unsigned(cut),
            "trim occurs before Locate without stretching either pose or borrowing an XR frame");
        r.cancel_stock_ahead();
        r.close_private_schedule_empty();
    }
    static void enable_grid(OpenXRRuntime& r) {
        f.eye_bytes=Fake::grid_bytes;
        r.m_scene_upload.extent=r.m_game_scene_capture.extent={StockEyeContinuity::side,StockEyeContinuity::side};
        r.m_scene_upload.byte_size=r.m_game_scene_capture.byte_size=f.eye_bytes;
    }
    static void check_inspection_sweep(const OpenXRRuntime& r,unsigned dropped) {
        const auto& o=r.m_stock_outcomes;
        require(o.rmb_left==19 && o.rmb_right==19-dropped && o.rmb_pairs==18-dropped && o.rmb_edges==2,
            "only timely pairs with both button samples count; transitions do not count");
        require(o.late_before_right==dropped && o.expired==dropped && f.waits==20-dropped &&
            f.begins==f.waits && f.ends==f.waits && f.releases==2*f.ends,
            "an expired right never borrows a compositor frame");
        require(!o.cut_left && !o.cut_restart && r.m_stock_travel[0]==19 && r.m_stock_travel[1]==19,
            "the 38 fast steps retain one camera cut across completed pairs");
        require(o.grade_pairs==19-dropped && o.grade_split==1 && o.immediate_eyes==1 &&
            o.subtitle_pairs==4-dropped && o.subtitle_left==1 && o.subtitle_right==1,
            "count HUD marks once per delivered pair, excluding lost rights and stale ring slots");
    }
    static void offset_camera_clock(OpenXRRuntime& r) {
        r.m_display_observed=std::chrono::steady_clock::now()-std::chrono::milliseconds(20);
    }
    static void wmr_stalled_camera(OpenXRRuntime& r) {
        using namespace std::chrono;
        const auto now=steady_clock::now();
        r.m_stock_display_kind=OpenXRRuntime::StockFrameKind::World;
        r.m_stock_world_visible=true;
        r.m_display_observed=now-milliseconds(158);
        // Two unclaimed 75 ms slots elapsed during the r71 camera stall.
        auto& first=*r.m_private_schedule;
        first.stock_sampled=now-milliseconds(158);
        first.stock_expiry=now-milliseconds(83);
        r.m_stock_pose_interest_until=now+milliseconds(67);
        require(!r.defer_stock_deadline_locked() && r.replace_missed_stock_frame_locked(),
            "the first missed reservation uses the normal active-world retry");
        auto& second=*r.m_private_schedule;
        second.stock_sampled=now-milliseconds(83);
        second.stock_expiry=now-milliseconds(8);
        const auto id=second.pose.schedule;
        r.m_stock_pose_interest_until=now-milliseconds(130);
        require(!r.defer_stock_deadline_locked(),"do not keep an idle worker alive beyond the tick grace");
        r.m_stock_pose_interest_until=now-milliseconds(8);
        r.m_stock_panel_pending=true;
        require(!r.defer_stock_deadline_locked(),"a pending panel supersedes a stalled camera");
        r.m_stock_panel_pending=false;
        r.m_recenter_requested=true;
        require(!r.defer_stock_deadline_locked(),"recenter cannot borrow the old coordinate system");
        r.m_recenter_requested=false;
        second.stock_queued_eyes=1;
        require(!r.renew_idle_stock_tick(now),"returning tick cannot renew any queued eye");
        require(!r.defer_stock_deadline_locked(),"never keep a queued eye during an idle gap");
        second.stock_queued_eyes=0;
        second.stock_cancelled=true;
        require(!r.renew_idle_stock_tick(now),"returning tick cannot revive abandoned work");
        require(!r.defer_stock_deadline_locked(),"a cancelled reservation cannot be revived");
        second.stock_cancelled=false;
        const auto before=second.pose.schedule;
        require(r.renew_idle_stock_tick(now) && second.pose.schedule>before && !second.pose.sequence &&
            !r.renew_idle_stock_tick(now) && !f.waits && !f.begins && !f.locates,
            "a returning tick may replace one expired pose-free reservation without an XR wait");
        second.stock_sampled=now-milliseconds(83);
        second.stock_expiry=now-milliseconds(8);
        CameraRenderPose stale{};
        require(r.defer_stock_deadline_locked() && r.m_private_schedule->pose.schedule>id &&
            r.m_private_schedule->stock_expiry==now+milliseconds(117) &&
            !r.sample_private_camera_pose(stale) && !f.locates && !f.waits && !f.begins && !f.ends &&
            r.m_stock_outcomes.tick_gaps==1,
            "keep only a new, pose-free reservation through the 158 ms tick gap");
        auto parked=std::move(r.m_private_schedule);
        r.m_private_schedule.reset();
        const auto observed=r.m_display_observed,interest=r.m_stock_pose_interest_until;
        r.m_display_observed=now-milliseconds(3357);
        r.m_stock_pose_interest_until=now-milliseconds(3207);
        r.m_stock_panel_pending=true;
        require(!r.restart_stock_tick_locked(now),"a panel owns the return from a long camera stall");
        r.m_stock_panel_pending=false;
        require(r.m_stock_worker_active && r.restart_stock_tick_locked(now) && r.m_private_schedule->stock_tick_gap &&
            !r.m_private_schedule->pose.sequence && r.m_private_schedule->pose.schedule>parked->pose.schedule &&
            r.m_private_schedule->stock_expiry>now && !r.restart_stock_tick_locked(now) &&
            !f.locates && !f.waits && !f.begins && !f.ends,
            "first returning Native tick reserves once without reusing a pre-cut image or pose");
        const auto mode=stock_display_launch.exchange(StockDisplayLaunch::NativeHeadset);
        r.m_private_schedule->stock_expiry=now-milliseconds(1);
        const auto parked_id=r.m_private_schedule->pose.schedule;
        r.m_stock_panel_pending=true;
        require(!r.renew_idle_stock_tick(now),"panel blocks late ticket replacement");
        r.m_stock_panel_pending=false;
        require(r.renew_idle_stock_tick(now) && r.m_private_schedule->pose.schedule>parked_id &&
            !r.m_private_schedule->pose.sequence && !r.renew_idle_stock_tick(now) &&
            !f.locates && !f.begins && !f.waits,"an expired parked ticket can be replaced once without driver waits");
        stock_display_launch.store(mode);
        r.m_private_schedule=std::move(parked);
        r.m_display_observed=observed;
        r.m_stock_pose_interest_until=interest;
    }
    static void wmr_rescan(OpenXRRuntime& r) {
        using namespace std::chrono;
        r.m_stock_display_kind=OpenXRRuntime::StockFrameKind::World;
        r.m_stock_world_visible=true;
        r.m_stock_pose_interest_until=steady_clock::now()+milliseconds(100);
        const auto previous=r.m_private_schedule->pose.schedule;
        r.m_stock_panel_pending=true;
        r.request_guard_successor_locked(*r.m_private_schedule);
        require(!r.m_stock_pose_requested,"guard recovery cannot preempt a menu");
        r.m_stock_panel_pending=false;
        r.request_guard_successor_locked(*r.m_private_schedule);
        require(r.m_stock_pose_requested && r.close_private_schedule_empty() && service_stock_pose(r) &&
            r.m_private_schedule->pose.schedule>previous && !r.m_private_schedule->pose.sequence &&
            !r.m_private_schedule->stock_queued_eyes && !f.locates && !f.waits && !f.begins && !f.ends,
            "a guard miss can reserve a fresh identity but no pose or pixels");
        r.request_guard_successor_locked(*r.m_private_schedule);
        require(!r.m_stock_pose_requested && r.m_stock_outcomes.guard_retries==1,"one retry per camera tick");
        r.m_stock_ahead.emplace();
        require(r.reserve_stock_render_locked(*r.m_stock_ahead),"prepare the next camera");
        r.m_stock_ahead->stock_queued_eyes=1;
        r.m_stock_wake.wait_until(steady_clock::now());
        require(r.close_private_schedule_empty() && service_stock_pose(r) &&
            r.m_stock_wake.wait_until(steady_clock::now()) && !r.m_stock_wake.wait_until(steady_clock::now()) &&
            !f.waits && !f.begins && !f.ends,"promotion of a queued copy posts exactly one immediate scan");
        r.close_private_schedule_empty();
    }
    static void wmr_finish(OpenXRRuntime& r,unsigned scenario,const CameraRenderPose& pose) {
        using namespace std::chrono;
        require(!f.waits && !f.ends && !f.acquisitions && r.m_private_schedule->delivery_paced,
            "queuing the pair cannot start a WMR frame");
        if(scenario==47) {
            const auto& s=*r.m_private_schedule;
            require(!s.stock_tick_gap && s.stock_expiry-s.stock_sampled==milliseconds(100) &&
                r.m_stock_outcomes.tick_resumes==1 && f.located_time>=f.predicted+154'000'000,
                "first returning camera uses a fresh tracking sample and the normal image deadline");
        }
        if(scenario==49) {
            // A claim 20 ms after the prior Wait would have used +11 ms in
            // r72. A new Wait at +121 ms would then have ended with zero layers.
            require(pose.display_time>=f.predicted+22'000'000,"no backward rounding of a late camera");
            f.predicted+=121'000'000;
        } else f.predicted=pose.display_time+55'000'000;
        if(scenario==50) f.predicted=pose.display_time+100'000'001;
        if(scenario==51) f.predicted=pose.display_time-11'000'001;
        if(scenario==52) f.predicted=0;
        for(auto& swap:r.m_swapchains) {swap.width=2472;swap.height=2416;}
        if(scenario==42) {
            auto& left=r.m_stock_readbacks[0];
            require(left.receipt && r.publish_rendered_pixels(*left.receipt,left,16),"left staged before a delayed right");
            left.receipt.reset();left.serial=0;
        }
        if(scenario==42 || scenario==63) r.m_private_schedule->stock_expiry=steady_clock::now()+milliseconds(9);
        if(scenario==43) r.m_swapchains[1].height=1;
        if(scenario==71) r.m_color_format=VK_FORMAT_R8G8B8A8_SRGB;
        if(scenario==35 || scenario==44) {
            r.m_counter_to_time=counter_to_time;
            f.past_target=scenario==44 ? 3'400'000 : -1'000'000;
        }
        if(scenario==38) f.wait_result=XR_ERROR_RUNTIME_FAILURE;
        if(scenario==39) f.begin_result=XR_ERROR_RUNTIME_FAILURE;
        if(scenario==40) f.should_render=false;
        if(scenario==41) {
            r.m_private_schedule->stock_sampled-=milliseconds(18);
            r.prefetch_stock_frame_locked();
            require(r.m_stock_ahead && r.m_stock_ahead->delivery_paced && !f.waits,
                "a speculative camera is not a second compositor Wait");
            f.during_delivery=[&] {
                require(f.game_submits==2 && f.copied_eyes.empty(),"both original submissions precede XR");
                auto concurrent=std::async(std::launch::async,[&] {
                    CameraRenderPose next;
                    return r.begin_stock_camera_frame({101,2,3,55,3},next) && next.schedule>pose.schedule;
                });
                require(concurrent.get(),"the next camera can claim during WMR throttling");
            };
        }
        if(scenario==68 || scenario==69) {
            r.m_ui_image_ready=true;
            r.m_stock_first_projection.panel=steady_clock::now();
            r.m_stock_first_projection.uploaded=scenario==69;
            r.m_private_schedule->stock_expiry=steady_clock::now()+milliseconds(26);
        }
        if(scenario==61) {
            r.m_stock_fence_assist.disabled=true;
            r.m_private_schedule->stock_expiry=steady_clock::now()+milliseconds(23);
            f.completed[h<VkFence>(131)]=false;
            f.right_polls=0;
            f.right_ready_on_retry=true;
        }
        const bool assist=(scenario>=56 && scenario<=59) || scenario==67;
        if(assist) {
            r.m_private_schedule->stock_expiry=steady_clock::now()+milliseconds(scenario==67 ? 40 : 23);
            if(scenario==67) r.m_stock_readbacks[1].queued=steady_clock::now()-milliseconds(5);
            f.completed[h<VkFence>(131)]=false;
            f.right_polls=0;
            f.right_fence_wait=[&] {
                require(r.m_stock_admission_open && r.m_private_schedule->captured_eyes==1 &&
                    r.m_stock_readbacks[1].serial && !f.waits && !f.acquisitions,
                    "keep admission open and pin right while waiting, before OpenXR");
                if(scenario==58) return VK_ERROR_DEVICE_LOST;
                if(scenario==59) r.m_private_schedule->stock_expiry=steady_clock::now();
                f.completed[h<VkFence>(131)]=true;
                return scenario==57 ? VK_TIMEOUT : VK_SUCCESS;
            };
        }
        finish_stock(r,scenario==36);
        f.right_fence_wait={};
        f.during_delivery={};
        if(assist) {
            require(r.m_stock_outcomes.fence_naps==1 && r.m_stock_outcomes.fence_hits==unsigned(scenario==56 || scenario==59 || scenario==67)
                && !r.m_stock_admission_open && !r.m_stock_readbacks[1].serial,"one right-fence assist, slot released");
            if(scenario==57) require(f.right_polls>=2,"timeout does not certify pixels; repoll the fence");
            if(scenario==58 || scenario==59) {
                require(!f.waits && !f.acquisitions && !f.ends && !r.m_stock_outcomes.right_staged &&
                    r.m_stock_readbacks[1].poisoned==(scenario==58),"failure or expiry never reaches XR");
                return;
            }
        } else require(!r.m_stock_outcomes.fence_naps,"no fence assists on ready, failed or early pairs");
        if(scenario==36 || scenario==37 || scenario==42 || scenario==63 || scenario==68) {
            require(!f.waits && !f.begins && !f.ends && !f.acquisitions && r.m_stock_outcomes.render_skips,
                "expired and failed-present pairs do not send black or discard a compositor frame");
            if(scenario==68) require(r.m_stock_outcomes.first_deferrals==1 && !r.m_stock_outcomes.empty &&
                !r.m_stock_first_projection.uploaded && r.m_stock_outcomes.delivery_guard==1,
                "a tight cold pair is counted and dropped before spending a compositor frame");
            if(scenario==42) require(r.m_stock_outcomes.delivery_guard==1 &&
                r.m_stock_outcomes.skipped_staging==1 && !r.m_stock_outcomes.right_staged,
                "don't copy a full right image that already missed the cold delivery guard");
            if(scenario==63) require(r.m_stock_outcomes.delivery_guard==1 &&
                r.m_stock_outcomes.skipped_left==1 && !r.m_stock_outcomes.right_staged &&
                !r.m_stock_readbacks[0].serial && !r.m_stock_readbacks[1].serial &&
                !r.m_scene_upload.stock[0].schedule && !r.m_scene_upload.stock[1].schedule,
                "skip both staging copies when the whole queued pair is already too late");
        } else if(scenario==38 || scenario==39) {
            require(f.waits==1 && f.begins==unsigned(scenario==39) && !f.ends && !f.acquisitions &&
                r.m_private_schedule_failed,"failed delivery Wait/Begin never guesses how to end a frame");
        } else if(scenario==40) {
            require(f.waits==1 && f.begins==1 && f.ends==1 && !f.acquisitions && !f.layer_count &&
                !r.m_stock_outcomes.empty && r.m_stock_outcomes.delivery_no_render==1,
                "shouldRender false ends exactly once and acquires no images");
        } else if(scenario==50 || scenario==51 || scenario==52) {
            const auto& o=r.m_stock_outcomes;
            require(f.waits==1 && f.begins==1 && f.ends==1 && !f.acquisitions && !f.layer_count &&
                o.empty==1 && o.delivery_pose_old==unsigned(scenario==50) &&
                o.delivery_pose_ahead==unsigned(scenario==51) && o.delivery_bad_clock==unsigned(scenario==52),
                "invalid or out-of-budget display timestamps never relabel or publish stale eyes");
        } else {
            require(f.waits==1 && f.begins==1 && f.ends==1 && f.ended_time==f.predicted &&
                f.layer_count==1 && f.acquisitions==2 && f.releases==2 && !r.m_stock_outcomes.empty &&
                !r.m_stock_outcomes.discarded && r.m_stock_outcomes.delivery_begins==1 &&
                f.submitted[0].pose.position.x==pose.views[0].pose.position.x &&
                f.submitted[1].pose.position.x==pose.views[1].pose.position.x &&
                f.submitted[0].fov.angleDown==pose.views[0].fov.angleDown,
                "one current display time, both original eye poses and no black frame");
            const auto& o=r.m_stock_outcomes;
            const bool wide=scenario==46 || scenario==53 || scenario==55;
            const bool fitted=scenario==49 || scenario==54;
            require(o.fitted_pairs==unsigned(fitted) && o.wide_pairs==unsigned(wide) &&
                o.raw_pairs==unsigned(!wide && !fitted),"interval counts actual accepted optics, not requested optics");
            if(!wide && !fitted) for(unsigned i=0;i<2;++i) {
                require(matches_runtime_fov(pose.views[i].fov,i) && matches_runtime_fov(f.submitted[i].fov,i),
                    "WMR full lens retains every located angle through native camera and xrEndFrame");
            }
            if(scenario==61) require(f.right_polls>=2,"a slow driver falls back to regular polls");
            require(o.delivery_timed==unsigned(scenario==35 || scenario==44) &&
                o.delivery_past_target==unsigned(scenario==44) && o.delivery_max_past_us==(scenario==44 ? 3400 : 0),
                "record late handoffs only when a runtime clock conversion was available");
            if(scenario==71) {
                require(f.blits==2 && f.submitted[0].subImage.imageRect.extent.width==2472 &&
                    f.submitted[1].subImage.imageRect.extent.height==2416,
                    "RGBA-only runtime gets both BGRA eyes through a conversion blit");
            } else if(scenario==43) {
                require(f.blits==2 && f.submitted[0].subImage.imageRect.extent.width==2472 &&
                    f.submitted[1].subImage.imageRect.extent.height==1,
                    "if one target is too small both eyes must use the full-size blit path");
            } else {
                require(!f.blits && f.copy_destinations==std::vector<VkImage>{h<VkImage>(32),h<VkImage>(33)} &&
                    f.copied_eyes==std::vector<uint8_t>{17,34} && std::ranges::all_of(f.submitted,[](const auto& view){
                        const auto& rect=view.subImage.imageRect;
                        return !rect.offset.x && !rect.offset.y && rect.extent.width==2 && rect.extent.height==2;
                    }),"two direct uploads must match the exact rectangles given to OpenXR");
            }
        }
    }
    static void expire_after_projection(OpenXRRuntime& r) {
        const auto now=std::chrono::steady_clock::now();
        auto& old=*r.m_private_schedule;
        old.stock_expiry=now;
        r.m_stock_pose_interest_until=now+std::chrono::milliseconds(100);
        auto& prior=r.m_released_stock_projection.emplace();
        prior.expiry=now;prior.space=r.m_local_space;
        prior.session_epoch=old.pose.session_epoch;prior.space_epoch=old.pose.space_epoch;
        prior.cut=old.target->cut;prior.display_time=old.pose.display_time-11'000'000;
        r.m_stock_display_kind=OpenXRRuntime::StockFrameKind::World;
        f.allow_discard=true;
    }
    static void active_world_discard(OpenXRRuntime& r) {
        expire_after_projection(r);
        r.m_released_stock_projection.reset();
        r.m_stock_world_visible=true;
        const auto old=r.m_private_schedule->pose.schedule;
        r.m_stock_panel_pending=true;
        require(!r.replace_missed_stock_frame_locked(),"never displace the UI with a pending camera");
        r.m_stock_panel_pending=false;
        f.predicted+=110'000'000;
        require(r.replace_missed_stock_frame_locked() && !f.ends && !f.acquisitions &&
            r.m_private_schedule->pose.schedule>old && r.m_stock_outcomes.discarded==1,
            "active world can skip an expired pair without an empty layer or any released image");
        r.m_private_schedule->stock_expiry=std::chrono::steady_clock::now();
        require(!r.replace_missed_stock_frame_locked(),"the worker cannot self-renew interest");
        require(r.defer_stock_deadline_locked() && r.m_private_schedule->stock_cancelled,
            "park only the expired Begin until the next camera tick");
        const auto parked=r.m_private_schedule->pose.schedule;
        const auto expiry=r.m_private_schedule->stock_expiry;
        const auto now=std::chrono::steady_clock::now();
        r.m_stock_pose_interest_until=now-std::chrono::milliseconds(130);
        require(!r.defer_stock_deadline_locked(),"a prolonged camera absence cannot park the XR session");
        r.m_stock_pose_interest_until=now-std::chrono::milliseconds(90);
        r.m_stock_panel_pending=true;
        require(!r.defer_stock_deadline_locked(),"the menu immediately supersedes a tick gap");
        r.m_stock_panel_pending=false;
        r.m_recenter_requested=true;
        require(!r.defer_stock_deadline_locked(),"recenter preempts a tick gap");
        r.m_recenter_requested=false;
        ++r.m_private_space_epoch;
        require(!r.defer_stock_deadline_locked(),"space change invalidates a parked world");
        --r.m_private_space_epoch;
        r.m_private_schedule->stock_queued_eyes=1;
        require(!r.defer_stock_deadline_locked(),"a queued eye is not an empty frame");
        r.m_private_schedule->stock_queued_eyes=0;
        r.m_stock_ahead.emplace();
        require(!r.defer_stock_deadline_locked(),"a pipelined Wait cannot be parked behind its predecessor");
        r.m_stock_ahead.reset();
        r.m_private_schedule->key.engine_frame=3;
        require(!r.defer_stock_deadline_locked(),"never extend ownership across a camera gap");
        r.m_private_schedule->key.engine_frame=0;
        CameraRenderPose stale{};
        const auto located=f.locates;
        require(r.defer_stock_deadline_locked() && r.defer_stock_deadline_locked() &&
            r.m_stock_outcomes.tick_gaps==1 && !r.stock_world_active(*r.m_private_schedule) &&
            r.m_private_schedule->stock_expiry==expiry && !r.sample_private_camera_pose(stale) &&
            !r.replace_missed_stock_frame_locked() && !f.ends && !f.acquisitions && f.locates==located,
            "240ms r68 gap cannot submit black, repeat an eye, re-locate or renew an expired lease");
        require(!r.begin_stock_camera_frame({3,3,3,3,3},stale) && !r.defer_stock_deadline_locked(),
            "resuming tick can request a fresh Begin but never claim the parked pose");
        f.predicted+=110'000'000;
        f.allow_discard=true;
        require(r.replace_missed_stock_frame_locked() && !f.ends && f.begins==3 && f.waits==3 &&
            f.locates>located && r.m_private_schedule->pose.schedule>parked &&
            r.m_stock_outcomes.tick_resumes==1 && r.m_stock_outcomes.discarded==2,
            "another camera tick earns exactly one new Wait/Begin and a fresh tracking sample");
        require(r.close_private_schedule_empty() && f.ends==1,"end only the final outstanding frame");
    }
    static void missed_stock_pair(OpenXRRuntime& r) {
        expire_after_projection(r);
        auto& prior=*r.m_released_stock_projection;
        ++prior.cut;
        require(!r.replace_missed_stock_frame_locked(),"no retry across a camera cut");
        --prior.cut;
        prior.expiry-=std::chrono::seconds(1);
        require(!r.replace_missed_stock_frame_locked(),"no retry after a long world gap");
        prior.expiry+=std::chrono::seconds(1);
        r.m_stock_display_kind=OpenXRRuntime::StockFrameKind::Panel;
        require(!r.replace_missed_stock_frame_locked(),"do not discard a real menu");
        r.m_stock_display_kind=OpenXRRuntime::StockFrameKind::World;
        f.wait_result=XR_ERROR_RUNTIME_FAILURE;
        require(!r.replace_missed_stock_frame_locked() && r.m_private_schedule &&
            !r.m_released_stock_projection && !f.ends && !f.waited && f.begun,
            "failed wait retains only the old frame to close");
        require(r.close_private_schedule_empty() && f.ends==1 && !f.layer_count,"retire the failed retry");
    }
    static void expire_during_upload(OpenXRRuntime& r,bool fail_wait) {
        expire_after_projection(r);
        auto& deadline=r.m_private_schedule->stock_expiry;
        // Cross the deadline by exactly 1 ms *at the copy fence*. Under
        // CPU load sleep_until can overshoot the 25 ms replacement window.
        deadline+=std::chrono::milliseconds(30);
        f.during_upload=[&r,deadline] {r.m_test_upload_finish=deadline+std::chrono::milliseconds(1);};
        f.predicted+=44'000'000;
        f.should_render=XR_FALSE; // close only the replacement on a successful wait
        if(fail_wait) f.wait_result=XR_ERROR_RUNTIME_FAILURE;
        r.finish_stock_copies();
        f.during_upload={};
        r.m_test_upload_finish={};
        require(f.acquisitions==2 && f.releases==2 && !f.layer_count && f.waits==2 && f.ends==1 &&
            f.begins==(fail_wait ? 1 : 2) && !f.begun && !f.waited && !r.m_private_schedule &&
            !r.m_released_stock_projection && r.m_stock_outcomes.late_after_upload==1 &&
            r.m_stock_outcomes.discarded==(fail_wait ? 0 : 1) && !r.m_stock_outcomes.pairs,
            "expired upload retires both images and never repeats them or double ends a frame");
    }
    static void reject_stock_right(OpenXRRuntime& r,const CameraRenderPose& pose,uint64_t frame,bool deferred) {
        expire_after_projection(r);
        r.m_private_schedule->stock_expiry+=std::chrono::milliseconds(90);
        f.predicted+=44'000'000;
        if(deferred) {
            std::unique_lock frame_lock(r.m_frame_call_mutex);
            const auto enqueue=[&](CameraRenderPose cancelled,uint64_t engine) {
                auto result=std::async(std::launch::async,[&] {
                    return r.abandon_private_camera_frame(cancelled,engine,true,true);
                });
                require(!result.get() && !r.m_private_schedule->stock_cancelled,
                    "a busy callback cannot claim a cancellation it has only enqueued");
            };
            auto stale=pose;
            ++stale.sequence;
            enqueue(stale,frame);
            enqueue(pose,frame+1);
            r.drain_stock_cancellations_locked();
            require(!r.m_private_schedule->stock_cancelled && !r.m_stock_outcomes.right_conflicts,
                "neither stale pose nor unrelated frame cancels the right");
            enqueue(pose,frame);
            r.drain_stock_cancellations_locked();
            r.drain_stock_cancellations_locked();
            require(r.m_private_schedule->stock_cancelled,"exact deferred cancellation accepted");
        } else require(r.abandon_private_camera_frame(pose,frame,true,true),"cancel exact right");
        require(r.m_stock_outcomes.right_conflicts==1 && r.replace_missed_stock_frame_locked() &&
            f.waits==2 && f.begins==2 && !f.ends && !f.acquisitions && !r.m_released_stock_projection &&
            r.m_stock_outcomes.discarded==1 && !r.replace_missed_stock_frame_locked(),
            "an image conflict on the exact right can spend one retry before expiry without submitting pixels");
        require(r.close_private_schedule_empty(),"retire only the fresh reservation");
    }
    static void discard_stock_pair(OpenXRRuntime& r) {
        expire_after_projection(r);
        r.m_private_schedule->stock_sampled=r.m_private_schedule->stock_expiry-std::chrono::milliseconds(100);
        r.m_released_stock_projection->expiry=r.m_private_schedule->stock_sampled-std::chrono::milliseconds(30);
        const auto sequence=r.m_private_schedule->pose.schedule;
        f.predicted+=110'000'000;
        require(r.replace_missed_stock_frame_locked() && f.begins==2 && f.waits==2 && !f.ends &&
            !r.m_released_stock_projection && r.m_stock_outcomes.discarded==1 &&
            r.m_private_schedule && !r.m_private_schedule->key.engine_frame &&
            r.m_private_schedule->pose.schedule>sequence && !r.m_private_schedule->stock_queued_eyes &&
            !r.replace_missed_stock_frame_locked(),"one discard starts a new, unclaimed frame, never a retry loop");
        require(r.close_private_schedule_empty() && f.ends==1 && !f.layer_count,"close the replacement only");
    }
    static void repeat_gap(OpenXRRuntime& r,bool diagnostic=false) {
        const auto released=f.releases;
        const auto eyes=f.submitted;
        f.locate_offset+=1;
        f.predicted+=diagnostic ? 170'000'000 : 11'000'000;
        r.m_released_stock_projection->eye_spacing_us=60000;
        r.m_stock_pose_requested=true;
        require(service_stock_pose(r),"stage the next stock pose");
        const auto& sample=*r.m_private_schedule;
        const auto interval=sample.stock_expiry-sample.stock_sampled;
        require(interval==std::chrono::nanoseconds(66'000'000),
            "wait for a measured engine tick without spending the full pair budget");
        require(r.close_private_schedule_empty() && f.layer_count==1 &&
            r.m_stock_outcomes.repeats==1 && r.m_stock_outcomes.pairs==1 && f.releases==released &&
            f.submitted[0].pose.position.x==eyes[0].pose.position.x &&
            f.submitted[1].pose.position.x==eyes[1].pose.position.x,
            "unclaimed refresh repeats both released images with the original pose, not another pair");
        if(diagnostic) r.m_released_stock_projection->expiry=std::chrono::steady_clock::now();
        f.predicted+=diagnostic ? 11'000'000 : 100'000'000;
        r.m_stock_pose_requested=true;
        require(service_stock_pose(r) && r.close_private_schedule_empty() && !f.layer_count &&
            !r.m_released_stock_projection && r.m_stock_outcomes.repeats==1 && r.m_stock_outcomes.empty==1 &&
            f.releases==released,"reject expired images on either clock and count the empty frame");
    }
    static void diagnostic_latency(OpenXRRuntime& r) {r.m_measure_simulator_latency=true;}
    static void delayed_claim(OpenXRRuntime& r) {r.m_private_schedule->stock_sampled-=std::chrono::milliseconds(150);}
    static bool measured_late(const OpenXRRuntime& r) {
        return r.m_stock_outcomes.pairs==1 && r.m_stock_outcomes.late_pairs==1 &&
            r.m_stock_outcomes.max_age_us>=150000;
    }
    static void stock_panel(OpenXRRuntime& r) {
        r.configure_ui_quad(true,false,.82f,2,2,0);
        r.m_color_format=VK_FORMAT_R8G8B8A8_SRGB;
        r.m_ui_swapchain.handle=h<XrSwapchain>(60);
        r.m_ui_swapchain.width=r.m_ui_swapchain.height=2;
        r.m_ui_swapchain.images.push_back({XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR,nullptr,h<VkImage>(61)});
        r.m_ui_upload.mapped=f.upload.data(); r.m_ui_upload.buffer=h<VkBuffer>(62); r.m_ui_upload.byte_size=16;
    }
    static void completed_ui(OpenXRRuntime& r) {
        r.configure_ui_quad(true,false,.82f,2,2,0);
        r.m_ui_width=1920;r.m_ui_height=1080;r.m_ui_rgba={1,2,3,255};
        r.m_ui_image_ready=true;r.m_ui_upload_dirty=false;
        r.m_ui_swapchain.handle=h<XrSwapchain>(60);r.m_ui_swapchain.width=1920;r.m_ui_swapchain.height=1080;
    }
    static void controller_routes(OpenXRRuntime& r) {
        using Kind=OpenXRRuntime::StockFrameKind;
        using motion::Content;
        require(r.controller_content()==Content::None,"no game controls before first panel");
        r.m_stock_display_kind=Kind::Panel;
        r.m_ui_composed_menu=true;
        r.m_stock_display_serial=r.m_ui_capture_sequence=77;
        r.m_stock_panel_time=std::chrono::steady_clock::now();
        require(r.controller_content()==Content::Panel,"controller may target the current game panel");
        r.m_last_settings_visible=true;
        require(r.controller_content()==Content::None,"settings block cursor commands to Detroit");
        r.m_last_settings_visible=false;
        r.m_uploaded_settings_only=true;
        require(r.controller_content()==Content::None,"an old settings-only quad cannot drive Detroit");
        r.m_uploaded_settings_only=false;
        r.m_stock_display_kind=Kind::Recovery;
        require(r.controller_content()==Content::None,"never treat a recovery frame as a game menu");
        r.m_stock_display_kind=Kind::Panel;
        r.m_stock_panel_time-=std::chrono::milliseconds(130);
        require(r.controller_content()==Content::None,"ignore stale game panels");
        r.m_stock_panel_time=std::chrono::steady_clock::now();
        ++r.m_stock_display_serial;
        require(r.controller_content()==Content::None,"an eye queued over a panel blocks menu input");
        r.m_stock_display_kind=Kind::World;
        r.m_stock_world_visible=true;
        require(r.controller_content()==Content::World,"live gameplay controls");
        r.m_stock_panel_pending=true;
        require(r.controller_content()==Content::None,"stop world controls before the panel arrives");
    }
    static void settings_quad_tests(OpenXRRuntime& r) {
        completed_ui(r);
        LiveControls::Update input{};input.menu_open=true;
        r.update_stock_menu(input);
        for(int n=0;n<2000 && !r.m_stock_menu.snapshot();++n)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        r.m_uploaded_menu=r.m_stock_menu.snapshot();
        std::array<XrView,2> views{};
        for(unsigned i=0;i<2;++i) {
            views[i]={XR_TYPE_VIEW};
            views[i].pose={{0,0,0,1},{i ? .032f : -.032f,1,0}};
            views[i].fov={-.8f,.8f,.8f,-.8f};
        }
        XrCompositionLayerQuad q{XR_TYPE_COMPOSITION_LAYER_QUAD};
        const auto state=r.m_session_state;
        r.m_session_state=XR_SESSION_STATE_VISIBLE;
        auto waiting=views;
        for(auto& v:waiting) v.pose.position.x+=2;
        require(r.make_ui_quad(waiting,q) && r.m_ui_anchor_provisional,"pre-focus menu uses a temporary anchor");
        r.m_session_state=XR_SESSION_STATE_FOCUSED;
        require(r.make_ui_quad(views,q) && !r.m_ui_anchor_provisional && std::abs(q.pose.position.x)<.001f,
            "first focused frame places menu in front of headset");
        r.m_session_state=XR_SESSION_STATE_VISIBLE;
        require(r.make_ui_quad(waiting,q) && std::abs(q.pose.position.x)<.001f,"dashboard leaves panel stationary");
        r.m_session_state=XR_SESSION_STATE_FOCUSED;
        require(r.make_ui_quad(waiting,q) && std::abs(q.pose.position.x)<.001f,"refocus does not drag the menu");
        r.m_session_state=state;
        require(!r.make_settings_quad(views,q),"a cached pause image cannot be submitted over the world");
        r.m_uploaded_settings_only=true;
        require(r.make_settings_quad(views,q) && q.space==r.m_local_space && !q.layerFlags &&
            q.eyeVisibility==XR_EYE_VISIBILITY_BOTH && q.subImage.imageRect.extent.width==768 &&
            q.subImage.imageRect.extent.height==576 && std::abs(q.size.width/q.size.height-4.f/3)<.001f &&
            std::abs(q.pose.position.z+1.5f)<.001f,"opaque, unstretched settings on its own LOCAL layer");
        for(auto& v:views) v.pose.position.x+=.25f;
        require(r.make_settings_quad(views,q) && std::abs(q.pose.position.x)<.001f,"settings stay where opened");
        ++r.m_private_space_epoch;
        require(r.make_settings_quad(views,q) && std::abs(q.pose.position.x-.25f)<.001f,"recenter invalidates the anchor");
        input.menu_open=false;r.update_stock_menu(input);
    }
    static void ui_sequence_tests(OpenXRRuntime& r) {
        r.update_ui_overlay(1920,1080,std::vector<uint8_t>(1920*1080*4,1),10);
        r.clear_ui_overlay(9);
        require(r.m_ui_capture_sequence==10 && !r.m_ui_rgba.empty(),"old clear cannot erase newer UI in runtime");
        r.update_ui_overlay(UINT32_MAX,UINT32_MAX,{},11);
        require(r.m_ui_capture_sequence==10,"invalid extent cannot advance the accepted UI sequence");
        r.clear_ui_overlay(11);
        require(r.m_ui_rgba.empty() && !r.m_ui_anchor_valid,"new UI clear retires content and its anchor");
        r.update_ui_overlay(1920,1080,std::vector<uint8_t>(1920*1080*4,1),10);
        require(r.m_ui_rgba.empty() && r.m_ui_capture_sequence==11,"old menu cannot return after current clear");
    }
    static void failed_ui_recording(OpenXRRuntime& r) {
        r.configure_ui_quad(true,false,.82f,2,2,0);
        r.update_ui_overlay(2,2,std::vector<uint8_t>(16,255),11);
        r.m_color_format=VK_FORMAT_B8G8R8A8_SRGB;
        r.m_ui_swapchain.handle=h<XrSwapchain>(60); r.m_ui_swapchain.width=r.m_ui_swapchain.height=2;
        r.m_ui_swapchain.images.push_back({XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR,nullptr,h<VkImage>(61)});
        r.m_ui_upload.mapped=f.upload.data(); r.m_ui_upload.buffer=h<VkBuffer>(62); r.m_ui_upload.byte_size=16;
        r.m_ui_image_ready=true; f.fail_reset_ui=true;
        require(!r.submit_ui_only_frame() && !r.ready() && f.acquisitions==1 && !f.releases && !f.ends,
                "an unwritten acquired UI image is never released as the newest quad");
    }
    static void drain_turn(OpenXRRuntime& r) { r.drain_stock_cancellations_locked(); }
    static void blocked_right_turn(OpenXRRuntime& r,const CameraFrameKey& key) {
        std::unique_lock holder{r.m_turn_mutex};
        require(r.m_expected_right_tick.load()==key.engine_frame,"exact successor expected during handoff");
        auto result=std::async(std::launch::async,[&] {
            CameraRenderPose pose{};
            return r.begin_reserved_right(key,pose,nullptr) || pose.schedule;
        });
        const auto status=result.wait_for(std::chrono::seconds(1));
        holder.unlock();
        require(status==std::future_status::ready && !result.get() &&
            r.m_expected_right_tick.load()==key.engine_frame,"contended turn times out without consuming the right");
    }
    static auto busy_turn(OpenXRRuntime& r,auto action) {
        std::unique_lock holder{r.m_frame_call_mutex};
        auto result=std::async(std::launch::async,action);
        const auto status=result.wait_for(std::chrono::seconds(1));
        holder.unlock();
        require(status==std::future_status::ready,"reserved successor never waits on XR lifecycle");
        return result.get();
    }
    static void scheduler_lock_tests(OpenXRRuntime& r) {
        std::promise<void> locked,release;auto released=release.get_future();
        std::thread holder([&] {std::unique_lock lock(r.m_frame_call_mutex);locked.set_value();released.wait();});
        locked.get_future().wait();
        auto request=std::async(std::launch::async,[&] {
            CameraRenderPose value;return r.begin_private_camera_frame({1,1,1,1,1},value);
        });
        const bool returned=request.wait_for(std::chrono::seconds(2))==std::future_status::ready;
        release.set_value();holder.join();
        require(returned && !request.get() && !f.waits,"early camera callback never waits behind frame/GPU mutex");
        const auto probe=[&] {
            CameraRenderPose value{};
            return r.begin_stock_camera_frame({1,1,1,1,1},value) || value.schedule;
        };
        const auto visible=r.m_stock_world_visible.exchange(false);
        const auto expected=r.m_expected_right_tick.exchange(0);
        const auto retries=r.m_stock_begin_retries.load();
        require(!busy_turn(r,probe) && r.m_stock_begin_retries==retries,"no bridge for panel");
        r.m_stock_world_visible=true;
        require(!busy_turn(r,probe) && r.m_stock_begin_retries==retries+1 && !r.m_stock_begin_acquired,
                "busy world retry is bounded and cannot manufacture a pose");
        r.m_expected_right_tick=1;
        require(!busy_turn(r,probe) && r.m_stock_begin_retries==retries+1 && !f.waits,
                "expected right takes only its own turn path");
        r.m_expected_right_tick=expected;
        r.m_stock_world_visible=visible;
        r.m_stock_begin_retries=retries;
        r.m_stock_pose_interest_pending=false;
    }
    static void early_pose_tests(OpenXRRuntime& r) {
        CameraRenderPose p;
        require(!r.try_snapshot_private_camera_pose(p),"early startup cannot invent a pose");
        sample(r,0);
        // A pending locate refresh must not be performed by the nonblocking
        // native callback or change its frame scheduling state.
        r.m_pose_refresh_requested=true; r.m_next_pose_display_time=2'000'000'000;
        require(r.try_snapshot_private_camera_pose(p) && p.display_time==1'000'000'000 &&
            p.views[0].pose.position.x<1 && r.m_pose_refresh_requested,"early snapshot copies cached atomic locate only");
        auto retained=p;
        sample(r,1);
        require(retained.display_time==1'000'000'000 && r.try_snapshot_private_camera_pose(p) &&
            p.sequence!=retained.sequence,"new runtime sample cannot rewrite retained native pose");
        for (auto mutex:{&r.m_frame_call_mutex,&r.m_pose_mutex}) {
            std::promise<void> locked,release;auto released=release.get_future();
            std::thread holder([&] {std::unique_lock lock(*mutex);locked.set_value();released.wait();});
            locked.get_future().wait();
            auto request=std::async(std::launch::async,[&] {CameraRenderPose value;return r.try_snapshot_private_camera_pose(value);});
            const bool returned=request.wait_for(std::chrono::seconds(2))==std::future_status::ready;
            release.set_value();holder.join();
            require(returned && !request.get(),"native preparation cannot wait behind runtime frame or pose locks");
        }
        r.m_private_space_change_time=p.display_time+1;
        require(!r.try_snapshot_private_camera_pose(p),"old reference-space sample is rejected");
        r.m_private_space_change_time=0;r.m_presentation_ready=false;
        require(!r.try_snapshot_private_camera_pose(p),"stopped runtime cannot lend a stale pose");
    }
    static void recenter_tests(OpenXRRuntime& r) {
        completed_ui(r);
        require(r.submit_ui_only_frame(),"initial UI establishes a real LOCAL anchor");
        CameraRenderPose before,after;
        require(r.try_snapshot_private_camera_pose(before),"initial valid camera baseline");
        CameraRenderReceipt old;old.pose=before;old.eye=0;old.pair=old.engine_frame=1;
        old.camera_owner=old.camera_generation=old.recording_transaction=old.submit_sequence=old.acquire_sequence=old.swapchain_generation=1;
        old.queue=9;old.swapchain=40;old.image=41;old.width=old.height=2;
        old.format=VK_FORMAT_B8G8R8A8_UNORM;old.rendered_fov=before.views[0].fov;
        CameraRenderPair eligibility;
        require(eligibility.inspect(old)==CameraPairResult::PendingLeft,"old receipt is otherwise eligible before the recenter");
        const auto anchor=r.m_ui_anchor;
        const auto waits=f.waits,locates=f.locates,ends=f.ends;
        std::promise<void> locked,release;auto released=release.get_future();
        std::thread holder([&] {std::unique_lock lock(r.m_frame_call_mutex);locked.set_value();released.wait();});
        locked.get_future().wait();
        auto request=std::async(std::launch::async,[&] {r.request_recenter();r.request_recenter();});
        const bool returned=request.wait_for(std::chrono::seconds(2))==std::future_status::ready;
        release.set_value();holder.join();request.get();
        require(returned && f.waits==waits && f.locates==locates && f.ends==ends &&
            r.m_private_space_epoch==before.space_epoch && r.m_ui_anchor.position.x==anchor.position.x,
            "input thread queues without XR calls, locks, baseline or UI mutation");
        r.m_pending_sequential_scene_valid=r.m_sequential_scene_valid={true,true};
        r.m_pending_sequential_projection_valid=r.m_sequential_projection_valid=true;
        r.m_sequential_render_pose_valid=true;
        require(!r.m_private_pair_active,"legacy pair retirement does not depend on an active private pair");
        f.locate_offset+=10;f.predicted+=11'000'000;
        f.locate_orientation={0,.70710678f,0,.70710678f};
        require(r.submit_ui_only_frame() && r.try_snapshot_private_camera_pose(after),"fresh frame applies queued recenter");
        require(after.space_epoch==before.space_epoch+1 && after.sequence>before.sequence &&
            std::abs(after.relative_poses[0].position.x+after.relative_poses[1].position.x)<1e-4f &&
            std::abs(after.relative_poses[0].position.y)<1e-4f &&
            std::abs(after.relative_poses[0].position.z+.5f)<1e-4f &&
            std::abs(after.relative_poses[0].orientation.y)<1e-4f &&
            std::abs(after.relative_poses[0].orientation.w-1)<1e-4f && r.m_ui_anchor.position.x>anchor.position.x+9,
            "requests coalesce, new baseline removes head rotation/translation, eye offset is preserved and UI reanchors");
        require(!r.m_pending_sequential_scene_valid[0] && !r.m_sequential_scene_valid[1] &&
            !r.m_pending_sequential_projection_valid && !r.m_sequential_projection_valid && !r.m_sequential_render_pose_valid,
            "all retained sequential eye/pose validity is retired without freeing GPU resources");
        require(r.capture_scene_from_game_for_render(h<VkImage>(41),0,nullptr,old)==PrivateSceneCaptureResult::RejectedBeforeSubmit &&
            !f.game_submits,"pre-recenter receipt cannot enter a game copy or consume a semaphore");
        r.request_recenter();f.invalid_views=true;f.predicted+=11'000'000;
        require(!r.submit_ui_only_frame() && !r.try_snapshot_private_camera_pose(after) &&
            !r.m_private_camera_baselined && !r.m_ui_anchor_valid,
            "tracking loss never latches stale coordinates as the new baseline");
        f.invalid_views=false;f.locate_offset+=10;f.predicted+=11'000'000;
        require(r.submit_ui_only_frame() && r.try_snapshot_private_camera_pose(after) &&
            after.space_epoch==before.space_epoch+2,"fresh valid tracking completes the pending baseline without another keypress");
        r.request_recenter();r.m_presentation_ready=false;
        const auto epoch=r.m_private_space_epoch;
        require(!r.begin_private_camera_frame({1,1,1,1,1},after) && r.m_recenter_requested &&
            r.m_private_space_epoch==epoch,"unavailable session leaves the request queued");
        r.m_presentation_ready=true;
        r.m_private_space_epoch=UINT64_MAX;
        require(!r.submit_ui_only_frame() && r.m_private_schedule_failed && r.m_private_space_epoch==UINT64_MAX,
            "space epoch exhaustion fails closed instead of reusing an old camera identity");
    }
};
}

namespace {
detroitvr::CameraRenderReceipt scheduled_receipt(const detroitvr::CameraRenderPose& pose,unsigned frame) {
    const auto eye=frame%2;
    detroitvr::CameraRenderReceipt r;r.pose=pose;r.eye=eye;r.pair=1+frame/2;r.engine_frame=1+frame;
    r.camera_owner=r.camera_generation=1;r.recording_transaction=r.submit_sequence=r.acquire_sequence=1+frame;
    r.queue=9;r.swapchain=40;r.swapchain_generation=1;r.image=41+eye;r.image_index=eye;
    r.camera_cut=r.image_generation=1;r.output_version=r.output_execution=1+frame;
    r.width=r.height=2;r.format=VK_FORMAT_B8G8R8A8_UNORM;r.rendered_fov={-.6f,.6f,.4f,-.4f};return r;
}

std::optional<detroitvr::NativeLateEyeFrustum::AppliedEye> apply_native_eye_fixture(
    const detroitvr::PrivateNativeEyeRequest& request,const detroitvr::NativeCameraCullingInput& input) {
    using namespace detroitvr;
    using Late=NativeLateEyeFrustum;
    NativeCullingScratch scratch;
    NativeCullingScratch::Call call;
    require(request.plan->prepare_math(request.eye,scratch) && scratch.begin(input.unused_first,call),"prepare native scratch");
    const auto& eye=request.plan->family()->eyes[request.eye];
    stereo::Matrix4 projection{};
    projection[5]=1/std::tan(call.vertical_fov*0.5f);projection[0]=projection[5]/call.aspect;
    projection[11]=-1;projection[10]=.00001f;projection[14]=.1f;
    stereo::QuanticCullingFrustum component,primary;
    const bool custom=input.component_bytes[0x192]==std::byte{1};
    const float near_plane=custom ? .2f : .1f,far_plane=custom ? 333.f : 10000.f;
    require(stereo::prepare_quantic_culling_frustum(projection,eye.inverse_view,near_plane,
        input.component_far_override.value_or(far_plane),component) &&
        stereo::prepare_quantic_culling_frustum(projection,eye.inverse_view,near_plane,far_plane,primary),"fixture CPU frusta");
    const auto put=[](uintptr_t dest,const auto& value) {
        std::memcpy(reinterpret_cast<void*>(dest),&value,sizeof(value));
    };
    put(call.component+0x19c,call.vertical_fov);put(call.component+0x1a4,call.aspect);
    put(call.component+0x340,eye.view);put(call.component+0x300,projection);put(call.component+0x410,projection);
    put(call.component+0x470,component);put(call.component+0x3d8,uint8_t{});put(call.primary_frustum,primary);
    require(scratch.complete(),"validate scratch result");

    const auto& s=input.source;
    const NativeCameraWorkerDrain::Owner owner{s.frontend,s.camera,input.component,0xc00000,0xd00000,0xe00000,
        s.frame_scope,s.camera_lifetime,input.thread,s.cpu_frame,0,0,0,false};
    const Late::Key key{owner,input.preparation,0xf00000,input.pose->sequence,input.pose->schedule,request.eye};
    const Late::Lists lists{{{0x1000000,0x1100000},{0x1200000,0x1300000}}};
    Late late;
    const auto first=owner.frontend+Late::scratch_offset;
    if(request.stock_bank) {
        // Waiting for Hank can have only the derived volume list active.
        const Late::List list{lists[0].object,lists[0].workspace,Late::derived_stock_prepare_rva};
        const testfixtures::DerivedCameraReader read(owner.viewport,list.object,scratch);
        const auto packet=owner.viewport+0xd0,proj=owner.viewport+0x1730;
        require(late.begin_stock(key,std::span(&list,1),scratch) &&
            late.derived_prepared(key,list,Late::StockCaller::Dispatch,packet,proj,0,read) &&
            late.derived_published(key,list,first,read) && late.appended(key) &&
            late.derived_prepared(key,list,Late::StockCaller::Reprepare,packet,proj,first,read) &&
            late.derived_consumed(key,list,first,read),"derived-only worker validates the selected stock camera");
    } else {
        require(late.begin(key,lists,scratch),"begin late worker ownership");
        for (size_t i{};i<lists.size();++i) {
            const auto* frustum=late.copy_source(key,lists[i],owner.viewport+Late::viewport_offset,
                lists[i].workspace+Late::workspace_offset);
            require(frustum && late.published(key,lists[i],first+i*Late::scratch_stride,*frustum),
                "publish this eye to each late worker");
        }
        require(late.appended(key) && late.consumed(key,lists[0],first,primary) &&
            late.consumed(key,lists[1],first+Late::scratch_stride,primary),"consume original late copies");
    }
    NativeCameraWorkerDrain drain(owner);
    using Boundary=NativeCameraWorkerDrain::Boundary;
    require(drain.completed(Boundary::PreVisibility,true) && drain.completed(Boundary::MainVisibility,true) &&
        drain.begin_late(true) && drain.completed(Boundary::LateVisibility,true) &&
        drain.completed(Boundary::PrimaryAppend,true) && drain.finish(owner) &&
        late.finish(key,drain.drained()),"finish and drain exact worker route");
    NativeCameraPreparedState state;
    state.component=input.component;state.settings=input.settings;state.display_camera=input.display;
    state.history_reset_before=input.history_reset_before;
    state.early_culling_input=std::make_shared<const NativeCameraCullingInput>(input);
    state.applied_placement_eye=request.eye;
    state.native_view=eye.view;state.native_projection=projection;state.primary_frustum=primary.values;
    state.applied_render_projections=std::array{eye.projection,eye.unjittered_projection};
    if(request.stock_bank) {
        state.stock_bank=request.stock_bank;
        state.packet_sources=request.stock_bank->after;
        state.render_sources_before_culling=request.stock_bank->before;
        state.culling_builder_matrices=std::array{eye.view,projection};
        NativeCameraPreparation p{s,input.preparation,input.thread,input.pose,state};
        {
            NativeCameraWorkerDrain d(owner);
            auto held=owner;held.holding_thread=24280;held.nesting=2;
            Late untouched;
            require(d.completed(Boundary::PreVisibility,true) && d.defer_locked_main(held) &&
                d.begin_deferred_late_drop(owner) && d.completed(Boundary::LateVisibility,true) &&
                d.completed(Boundary::PrimaryAppend,true) && !request.discard_busy_late_stock(p,d,owner,late) &&
                request.discard_busy_late_stock(p,d,owner,untouched) && !d.drained() &&
                !request.discard_busy_late_stock(p,d,owner,untouched) &&
                !late.issue(d,std::make_shared<const NativeCameraPreparation>(p)),
                "locked main return can discard only an untouched, fully returned stock request");
        }
        {
            NativeCameraWorkerDrain d(owner);
            auto held=owner;held.holding_thread=15268;held.nesting=1;
            Late untouched;
            require(d.completed(Boundary::PreVisibility,true) && d.completed(Boundary::MainVisibility,true) &&
                d.begin_busy_late_drop(held) && d.defer_locked_late(held) &&
                d.completed(Boundary::PrimaryAppend,true) && !request.discard_busy_late_stock(p,d,owner,late) &&
                request.discard_busy_late_stock(p,d,owner,untouched) && !d.drained() &&
                !late.issue(d,std::make_shared<const NativeCameraPreparation>(p)),
                "Partners lock-only return: retire the untouched placement but never publish an eye");
        }
        {
            NativeCameraWorkerDrain busy_entry(owner);
            auto busy=owner;
            busy.jobs=1;
            Late untouched;
            require(busy_entry.completed(Boundary::PreVisibility,true) &&
                busy_entry.completed(Boundary::MainVisibility,true) && busy_entry.begin_busy_late_drop(busy) &&
                busy_entry.completed(Boundary::LateVisibility,true) &&
                busy_entry.completed(Boundary::PrimaryAppend,true),"stock cancellation still needs all original returns");
            auto wrong=p;
            ++wrong.source.camera_lifetime;
            require(!request.discard_busy_late_stock(p,busy_entry,owner,late) &&
                !request.discard_busy_late_stock(wrong,busy_entry,owner,untouched),
                "a redirected frustum or another camera cannot cancel a busy entry");
            require(request.discard_busy_late_stock(p,busy_entry,owner,untouched) &&
                !request.discard_busy_late_stock(p,busy_entry,owner,untouched) && !busy_entry.drained() &&
                !late.issue(busy_entry,std::make_shared<const NativeCameraPreparation>(p)),
                "a busy entry drops only the original attempt and can never certify an eye");
        }
        {
            NativeCameraWorkerDrain missing(owner);
            Late unmatched;
            auto k=key;
            k.options=state.settings;
            const auto& list=lists.front();
            const auto source=owner.viewport+Late::viewport_offset;
            const auto dest=list.workspace+Late::workspace_offset;
            const auto record=owner.frontend+Late::scratch_offset;
            require(unmatched.begin(k,std::span(lists).first(1),scratch) &&
                unmatched.copy_source(k,list,source,dest) && unmatched.published(k,list,record,primary) &&
                !unmatched.stock_reprepared(k,list,source,dest,record,primary) &&
                unmatched.missing_append() && !unmatched.active_key(),"reprepare cannot stand in for a primary append");
            require(!request.discard_unmatched_stock(p,missing,owner,unmatched) &&
                missing.completed(Boundary::PreVisibility,true) && missing.completed(Boundary::MainVisibility,true) &&
                missing.begin_late(true) && missing.completed(Boundary::LateVisibility,true),"require original late return");
            auto busy=owner;
            ++busy.jobs;
            require(!request.discard_unmatched_stock(p,missing,busy,unmatched) &&
                !request.discard_unmatched_stock(p,missing,owner,late) &&
                !request.discard_unmatched_stock(p,drain,owner,unmatched),"reject busy and mismatched worker states");
            ++p.sequence;
            require(!request.discard_unmatched_stock(p,missing,owner,unmatched),"no cross-preparation recovery");
            --p.sequence;
            require(request.discard_unmatched_stock(p,missing,owner,unmatched) &&
                !request.discard_unmatched_stock(p,missing,owner,unmatched) && !missing.drained() &&
                !missing.finish(owner) && !unmatched.issue(drain,std::make_shared<const NativeCameraPreparation>(p)),
                "retire the unmatched attempt exactly once without a native or presentation receipt");
        }
        {
            auto k=key;
            k.options=state.settings;
            Late empty,active;
            NativeCameraWorkerDrain missing(owner);
            require(!empty.missed_inactive_append() &&
                active.begin(k,std::span(lists).first(1),scratch) &&
                active.copy_source(k,lists.front(),owner.viewport+Late::viewport_offset,
                    lists.front().workspace+Late::workspace_offset) &&
                active.published(k,lists.front(),owner.frontend+Late::scratch_offset,primary) &&
                !active.missed_inactive_append() && !active.missing_append(),
                "never infer missing publication on a worker with active scratch");
            require(empty.begin_inactive_stock(k,scratch) && empty.missed_inactive_append() &&
                !empty.missed_inactive_append() && !empty.active_key() && empty.missing_append() &&
                !request.discard_unmatched_stock(p,missing,owner,empty),
                "idle return with no reprepare still needs exact worker completion");
            require(missing.completed(Boundary::PreVisibility,true) && missing.completed(Boundary::MainVisibility,true) &&
                missing.begin_late(true) && missing.completed(Boundary::LateVisibility,true) &&
                request.discard_unmatched_stock(p,missing,owner,empty) &&
                !request.discard_unmatched_stock(p,missing,owner,empty) && !missing.drained() &&
                !empty.issue(drain,std::make_shared<const NativeCameraPreparation>(p)) && !empty.appended(k),
                "a missed resident append cancels once and cannot later issue an eye");
        }
        Late inactive;
        Late resident,changed;
        require(resident.begin_inactive_stock(key,scratch) && resident.appended(key) && resident.finish(key,true) &&
            resident.issue(drain,std::make_shared<const NativeCameraPreparation>(p)) &&
            !resident.issue(drain,std::make_shared<const NativeCameraPreparation>(p)),
            "verified inactive world still requires a real primary publication and issues once");
        require(changed.begin_inactive_stock(key,scratch) &&
            !changed.copy_source(key,lists[0],owner.viewport+Late::viewport_offset,lists[0].workspace+Late::workspace_offset) &&
            !changed.appended(key),"unexpected late copy revokes the inactive lane");
        using Unarmed=PrivateNativeEyeRequest::Unarmed;
        const auto drop=[&](Unarmed why) {
            return request.can_drop_unarmed_stock(why,p,drain,inactive);
        };
        auto contended=owner;
        ++contended.jobs;
        auto other=owner;
        ++other.worker;
        require(request.late_publication(owner,owner,true)==Unarmed::None &&
            request.late_publication(owner,owner,false)==Unarmed::PublicationChanged &&
            request.late_publication(owner,contended,true)==Unarmed::Contended &&
            request.late_publication(owner,std::nullopt,false)==Unarmed::None &&
            request.late_publication(owner,other,false)==Unarmed::None,
            "distinguish a changed frustum from missing evidence or a different late worker");
        ++contended.worker;
        require(request.late_publication(owner,contended,false)==Unarmed::None &&
            !drop(Unarmed::None),"unrelated worker contention must not permit cancellation");
        require(drop(Unarmed::Inactive) && drop(Unarmed::PublicationChanged) && drop(Unarmed::Contended) &&
            !inactive.issue(drain,std::make_shared<const NativeCameraPreparation>(p)),
            "unarmed late visibility can retire a drained stock attempt but cannot issue an eye");
        require(!request.can_drop_unarmed_stock(Unarmed::PublicationChanged,p,NativeCameraWorkerDrain(owner),inactive) &&
            !request.can_drop_unarmed_stock(Unarmed::Contended,p,drain,late),"no recovery for undrained or consumed lists");
        ++p.source.camera_lifetime;
        require(!drop(Unarmed::Inactive) && !drop(Unarmed::PublicationChanged),"camera address reuse cannot retire a placement");
        --p.source.camera_lifetime;
        p.state.packet_sources[0][0]+=1;
        require(!drop(Unarmed::Inactive) && !drop(Unarmed::Contended),"changed camera publication still quarantines");
        p.state=state;
        inactive.reject();
        require(!drop(Unarmed::Inactive) && !drop(Unarmed::PublicationChanged),"a rejected late copy is not an empty list");
    }
    return late.issue(drain,std::make_shared<const NativeCameraPreparation>(
        NativeCameraPreparation{s,input.preparation,input.thread,input.pose,state}));
}

void native_recorder_reservation() {
    using namespace detroitvr;
    f={};f.strict_order=true;
    OpenXRRuntime r;OpenXRRuntimeTestHarness::setup(r);
    PrivateNativeRecorder recorder;
    auto fixture=testfixtures::native_culling_fixture();
    auto& input=fixture.input;
    const auto key=PrivateNativeEyeRequest::frame_key(input.source);
    const PrivateNativeRecorder::Target target{1,1,h<VkQueue>(9),h<VkSwapchainKHR>(40),2,2,VK_FORMAT_B8G8R8A8_UNORM};
    CameraRenderPose pose;
    require(r.begin_private_camera_frame(key,pose),"reserve an XR frame for the observed engine frame");
    input.pose=std::make_shared<const CameraRenderPose>(pose);
    require(!recorder.ready() && !recorder.claim(input,r).lease &&
        !recorder.install({fixture.mapping,1,1,{}}),
        "a valid native camera alone does not authorize the private path");
    bool target_changed_during_select=true;
    bool unowned_ao{};
    require(recorder.install({fixture.mapping,1,1,[&](const auto&) {
        if(std::exchange(target_changed_during_select,false)) recorder.retire_target(target.swapchain);
        auto next=target;
        if(unowned_ao) next.ao_queue=h<VkQueue>(10);
        return next;
    }}), "install exact target policy fixture");
    require(!recorder.claim(input,r).lease,"a target retired during selection cannot claim an eye");
    unowned_ao=true;
    require(!recorder.claim(input,r).lease,"a compute queue without a validated AO program cannot claim an eye");
    unowned_ao=false;
    const auto request=recorder.claim(input,r);
    require(request.matches(input) && request.eye==0 && !recorder.claim(input,r).lease,"claim the native render exactly once");
    const auto applied=apply_native_eye_fixture(request,input);
    require(applied && request.matches(*applied),"issue native worker receipt for the same render projection");
    auto invalid=request;invalid.eye=1;
    require(!recorder.admit(invalid,*applied),"another eye cannot borrow the native worker receipt");
    const auto admission=recorder.admit(request,*applied);
    require(admission && admission->camera.camera_cut==admission->eye_state.cut &&
        admission->camera.pair==pose.schedule && admission->eye_state.applied_culling==input.preparation &&
        admission->temporal==PrivateCameraLiveStream::TemporalMode::CurrentOnlyReset &&
        admission->parameters.reset_history && admission->current()==admission->eye_state &&
        !recorder.admit(request,*applied),"bind the applied cull and cold history to one receipt");
    PrivateCameraImageLineage::Link image{};
    image.operation.queue=9;image.target.swapchain=40;image.target.generation=1;
    image.resource.width=2;image.resource.height=2;image.resource.format=VK_FORMAT_B8G8R8A8_UNORM;
    require(admission->native_output && admission->native_output->matches(image),"admission pins final-image route");
    ++image.target.generation;
    require(!admission->native_output->matches(image),"recreated swapchain cannot inherit the admission");

    auto stale=pose;++stale.schedule;
    recorder.cancel(key.engine_frame,stale);
    require(admission->current()==admission->eye_state,"stale cancellation cannot invalidate the current eye");
    recorder.retire_target(h<VkSwapchainKHR>(99));
    require(admission->current()==admission->eye_state,"unrelated swapchain retirement is ignored");
    recorder.cancel(key.engine_frame,pose);
    require(!admission->current() && !recorder.admit(request,*applied),"exact cancellation retires the recording history");
    require(r.abandon_private_camera_frame(pose,key.engine_frame),"release the corresponding XR reservation");

    ++input.source.cpu_frame;++input.source.frame_scope;++input.preparation;++input.source.camera_lifetime;
    input.display.cpu_frame=input.source.cpu_frame;
    CameraRenderPose later;
    f.predicted+=11'000'000;
    require(r.begin_private_camera_frame(PrivateNativeEyeRequest::frame_key(input.source),later),"begin successor after cancellation");
    input.pose=std::make_shared<const CameraRenderPose>(later);
    const auto successor=recorder.claim(input,r);
    require(successor.matches(input) && successor.eye==0,"new ownership starts at left");
    const auto next_applied=apply_native_eye_fixture(successor,input);
    require(next_applied.has_value(),"issue successor culling receipt");
    const auto next=recorder.admit(successor,*next_applied);
    require(next && next->eye_state.history_epoch>admission->eye_state.history_epoch &&
        next->eye_state.cut>admission->eye_state.cut && next->current()==next->eye_state,
        "successor uses a fresh cut and history epoch");
    recorder.retire_target(target.swapchain);
    require(!next->current() && !recorder.ready(),"owned swapchain retirement revokes in-flight recording");
}

void scheduled_frames() {
    using namespace detroitvr;
    f={};f.strict_order=true;f.locate_offset=0;projection_logs.clear();
    {
        OpenXRRuntime r;OpenXRRuntimeTestHarness::setup(r);
        OpenXRRuntimeTestHarness::scheduler_lock_tests(r);
        CameraRenderPose empty;
        require(!r.begin_private_camera_frame({},empty) && !f.waits,"invalid native key cannot advance XR");
        for(unsigned frame=0;frame<4;++frame) {
            const auto eye=frame%2;
            const CameraFrameKey key{101,2,1+frame,55,1+frame};CameraRenderPose pose;
            require(r.begin_private_camera_frame(key,pose) && pose.schedule && pose.display_time==f.predicted,
                "real runtime early wait/begin/locate produces owned scheduled pose");
            require(f.waits==frame+1 && f.begins==frame+1 && f.locates==frame+1 && f.ends==frame,
                "OpenXR frame started before native work, not at later Present");
            const auto waits=f.waits,locates=f.locates;
            CameraRenderPose repeat;
            require(r.begin_private_camera_frame(key,repeat) && same_camera_render_pose(pose,repeat) &&
                f.waits==waits && f.locates==locates,"duplicate matching frame reuses its immutable sample");
            auto other=key;other.scope++;
            require(!r.begin_private_camera_frame(other,repeat) && f.waits==waits,"another native frame cannot steal outstanding reservation");
            const auto cadence=CameraRenderCadence::AlternateSimulation;
            require(!r.claim_private_camera_eye(other,pose,cadence,eye) &&
                !r.claim_private_camera_eye(key,pose,CameraRenderCadence::SameSimulation,eye),
                "only the actual native key and cadence can claim the OpenXR frame");
            auto receipt=scheduled_receipt(pose,frame);
            receipt.projection_path={{7,20+frame,1},{7,20+frame,2},{8,30+frame,3},{7,40+frame,4},50+frame};
            const auto selected=r.claim_private_alternate_eye(key,pose,receipt.camera_owner,receipt.camera_generation,
                receipt.camera_cut,h<VkQueue>(receipt.queue),h<VkSwapchainKHR>(receipt.swapchain),
                receipt.swapchain_generation,receipt.width,receipt.height,receipt.format);
            require(selected && selected->eye==eye,"choose right only after the adjacent left eye was copied");
            receipt.pair=selected->pair;
            require(receipt.pair==pose.schedule-eye,"both receipts use the left-eye reservation as their pair id");
            const auto* lease=&selected->lease;
            require(lease && lease->current() && lease->matches(key,pose,cadence,eye) &&
                !lease->matches(key,pose,cadence,1u-eye) &&
                !r.claim_private_camera_eye(key,pose,cadence,eye) &&
                !r.claim_private_camera_eye(key,pose,cadence,1u-eye),"AFR reservation has exactly one applied eye");
            require(!r.submit_smoke() && f.waits==waits && f.ends==frame,"smoke cannot begin/end over private work");
            const auto uncorrelated=present_private_camera_frame(r,nullptr,h<VkImage>(41),{});
            require(!uncorrelated.hmd_submitted && uncorrelated.waits==PrivatePresentWaits::Untouched && f.ends==frame,
                "a delayed uncorrelated Present cannot end or reset the scheduled frame or retained pair");
            auto old_pose=pose;--old_pose.schedule;
            require(!r.abandon_private_camera_frame(old_pose,key.engine_frame) &&
                !r.abandon_private_camera_frame(pose,key.engine_frame+1) && f.ends==frame,
                "cancellation needs this exact reservation and native engine frame");
            OpenXRRuntimeTestHarness::sample(r,5+frame);
            require(r.sample_private_camera_pose(repeat) && same_camera_render_pose(pose,repeat) && f.locates==locates,
                "newer cached head pose cannot replace the scheduled render pose");
            auto stale=receipt;stale.pose.schedule+=100;
            const auto stale_present=present_private_camera_frame(r,&stale,h<VkImage>(receipt.image),{});
            require(!stale_present.hmd_submitted && stale_present.waits==PrivatePresentWaits::Untouched && f.ends==frame,
                "stale receipt cannot discard the current reservation or complete retained pair");
            for(unsigned bad=0;bad<14;++bad) {
                auto invalid=receipt;
                if(bad==0)invalid.pose.schedule++;
                if(bad==1)invalid.pose.schedule=0;
                if(bad==2)invalid.engine_frame++;
                if(bad==3)invalid.pose.views[eye].pose.position.x+=.001f;
                if(bad==4)invalid.cadence=CameraRenderCadence::SameSimulation;
                if(bad==5)invalid.pair++;
                if(bad==6)invalid.camera_owner++;
                if(bad==7)invalid.camera_generation++;
                if(bad==8)invalid.camera_cut++;
                if(bad==9)invalid.swapchain_generation++;
                if(bad==10)invalid.image_generation=0;
                if(bad==11)invalid.output_version=0;
                if(bad==12)invalid.output_execution=0;
                if(bad==13)invalid.camera_cut=0;
                const auto submits=f.game_submits;
                require(r.capture_scene_from_game_for_render(h<VkImage>(receipt.image),0,nullptr,invalid)==PrivateSceneCaptureResult::RejectedBeforeSubmit &&
                    f.game_submits==submits,"wrong ticket/frame/pose/cadence rejects before consuming application waits");
            }
            const auto wait=h<VkSemaphore>(91+eye);
            const auto outcome=present_private_camera_frame(r,&receipt,h<VkImage>(receipt.image),{&wait,1});
            require(!lease->current(),"a submitted eye cannot retain native admission");
            require(outcome.waits==PrivatePresentWaits::Consumed && outcome.hmd_submitted==(frame!=0),
                "scheduled present retains complete previous pair during next left, never flickers empty between pairs");
            if(frame==2) require(f.submitted[0].pose.position.x==0 && f.submitted[1].pose.position.x==1.01f,
                "incomplete next pair does not replace either complete eye with a new pose");
            require(f.waits==waits && f.locates==locates && f.ends==frame+1 && f.ended_time==pose.display_time,
                "Present ends SAME frame: no second wait/begin/locate or fabricated display time");
            require(!r.begin_private_camera_frame(key,repeat) && f.waits==waits,"finished key cannot start another XR frame");
            require(!r.submit_captured_private_scene() && f.ends==frame+1 && f.waits==waits,"duplicate Present cannot replay a finished reservation");
            require(projection_logs.size()==(frame+1)/2,"first two distinct pairs logged; incomplete and retained pairs do not count");
            if(frame==1) {
                const auto& line=projection_logs.front();
                const auto right=line.find(" eye[1]");
                require(right!=std::string::npos && line.substr(0,right).find("coarseProbe=7:20:1 fineProbe=7:20:2 reflectionDraw=8:30:3 ssrRay=7:40:4 reflectionStore=50")!=std::string::npos &&
                    line.substr(right).find("coarseProbe=7:21:1 fineProbe=7:21:2 reflectionDraw=8:31:3 ssrRay=7:41:4 reflectionStore=51")!=std::string::npos,
                    "xrEndFrame diagnostic preserves each retained eye's submitted cluster, reflection and ray identities");
            }
            f.predicted+=11'000'000;f.locate_offset+=.01f;
        }
        require(f.game_submits==4 && f.copied_eyes==std::vector<uint8_t>{17,34,17,34,17,34},"durable distinct eyes through actual scheduled runtime path");
        require(f.submitted[0].pose.position.x==.02f && f.submitted[1].pose.position.x==1.03f,
            "composition uses each eye's own actual render pose");
    }
    {
        f={};f.strict_order=true;
        OpenXRRuntime r;OpenXRRuntimeTestHarness::setup(r);
        auto fixture=testfixtures::native_culling_fixture();
        auto& input=fixture.input;
        const auto key=PrivateNativeEyeRequest::frame_key(input.source);
        CameraRenderPose pose;
        require(r.begin_private_camera_frame(key,pose),"begin reservation for cancellation");
        input.pose=std::make_shared<const CameraRenderPose>(pose);
        auto plan=std::make_shared<NativeCameraCullingPlan>();
        require(plan->prepare(input,fixture.mapping),"native culling plan for the reserved input");
        const auto claim=r.claim_private_camera_eye(key,pose,CameraRenderCadence::AlternateSimulation,0);
        const PrivateNativeEyeRequest request{plan,claim,0};
        require(request.matches(input) && request.may_observe_late(input,0) && !request.may_observe_late(input,1) &&
            !PrivateNativeEyeRequest{plan,{},0}.matches(input) &&
            !PrivateNativeEyeRequest{plan,claim,1}.matches(input),
            "native placement needs the original lease for its exact eye");
        auto stale=input;++stale.preparation;
        require(!request.matches(stale),"a newer preparation cannot reuse the old plan");
        auto later_pose=pose;++later_pose.sequence;
        stale=input;stale.pose=std::make_shared<const CameraRenderPose>(later_pose);
        require(!request.matches(stale),"a newer pose cannot reuse the old eye");
        require(claim && claim->current() && r.abandon_private_camera_frame(pose,key.engine_frame) &&
            !claim->current() && !request.matches(input) && !request.may_observe_late(input,0) &&
            !r.claim_private_camera_eye(key,pose,CameraRenderCadence::AlternateSimulation,0),
            "cancel revokes all outstanding copies without an XR lock in callers");
    }
    for(unsigned failure=0;failure<7;++failure) {
        f={};f.strict_order=true;OpenXRRuntime r;OpenXRRuntimeTestHarness::setup(r);
        if(failure==0)f.wait_result=XR_ERROR_RUNTIME_FAILURE;
        if(failure==1)f.begin_result=XR_ERROR_RUNTIME_FAILURE;
        if(failure==2)f.locate_result=XR_ERROR_RUNTIME_FAILURE;
        if(failure==3)f.invalid_views=true;
        if(failure==4)f.should_render=false;
        if(failure==5)f.predicted=0;
        if(failure==6){f.should_render=false;f.end_result=XR_ERROR_RUNTIME_FAILURE;}
        CameraRenderPose output;output.schedule=99;
        require(!r.begin_private_camera_frame({1,1,1,1,1},output) && output.schedule==99,
            "failed scheduling never publishes partial pose");
        const unsigned expected_end=(failure==2 || failure==3 || failure==4 || failure==6) ? 1 : 0;
        require(f.ends==expected_end && f.layer_count==0 && !f.acquisitions,"failure path respects begin/end order and submits no layers");
        if(failure==1 || failure==5 || failure==6) {
            const auto waits=f.waits;
            require(!r.begin_private_camera_frame({1,1,2,1,2},output) && !r.submit_captured_private_scene() && f.waits==waits,
                "uncertain frame call order is quarantined until session reset, never retried");
        }
    }
    for(unsigned failure=0;failure<3;++failure) {
        f={};f.strict_order=true;OpenXRRuntime r;OpenXRRuntimeTestHarness::setup(r);CameraRenderPose pose;
        require(r.begin_private_camera_frame({1,1,1,1,1},pose),"begin abandoned/stale frame");
        if(failure==0)f.space_change=true;
        if(failure==1)OpenXRRuntimeTestHarness::no_copy_buffer(r);
        if(failure==2)r.discard_private_camera_frames();
        require(!r.submit_captured_private_scene() && !f.ends,"no anonymous Present can cancel an uncaptured frame");
        require(r.abandon_private_camera_frame(pose,1) && f.waits==1 && f.begins==1 && f.ends==1 && !f.acquisitions,
            "space change/missing copy/rejected camera ends the owner's reserved frame empty without waiting again");
        require(!r.abandon_private_camera_frame(pose,1) && f.ends==1,"owner cancellation is one shot");
    }
    for(const auto result:{XR_ERROR_RUNTIME_FAILURE,XR_SESSION_LOSS_PENDING,XR_SUCCESS}) {
        projection_logs.clear();f={};f.strict_order=true;
        OpenXRRuntime r;OpenXRRuntimeTestHarness::setup(r);
        for(unsigned frame=0;frame<2;++frame) {
            CameraRenderPose pose;const CameraFrameKey key{101,2,1+frame,55,1+frame};
            require(r.begin_private_camera_frame(key,pose),"schedule frame for unsuccessful XR completion");
            auto receipt=scheduled_receipt(pose,frame);
            const auto claim=r.claim_private_alternate_eye(key,pose,receipt.camera_owner,receipt.camera_generation,
                receipt.camera_cut,h<VkQueue>(receipt.queue),h<VkSwapchainKHR>(receipt.swapchain),
                receipt.swapchain_generation,receipt.width,receipt.height,receipt.format);
            require(claim.has_value(),"claim eye for unsuccessful XR completion");
            receipt.pair=claim->pair;
            receipt.projection_path={{7,20+frame,1},{7,20+frame,2},{8,30+frame,3},{7,40+frame,4},50+frame};
            if(frame) {
                f.end_result=result;
                if(result==XR_SUCCESS) receipt.projection_path.fine_probe={};
            }
            present_private_camera_frame(r,&receipt,h<VkImage>(receipt.image),{});
            f.predicted+=11'000'000;
        }
        require(f.layer_count==1 && f.copied_eyes.size()==2 && projection_logs.empty(),
            "a failed endFrame, loss pending, or incomplete right-eye graph cannot attest the pair");
    }
    for (bool uncertain:{false,true}) {
        f={};f.strict_order=true;OpenXRRuntime r;OpenXRRuntimeTestHarness::setup(r);CameraRenderPose pose;
        require(r.begin_private_camera_frame({1,1,1,1,1},pose),"begin rejected present frame");
        auto receipt=scheduled_receipt(pose,0);
        if (uncertain) f.fail_game_wait=true;
        else ++receipt.image;
        const auto result=present_private_camera_frame(r,&receipt,h<VkImage>(41),{});
        require(result.waits==(uncertain ? PrivatePresentWaits::SubmissionUncertain : PrivatePresentWaits::Untouched) &&
            !result.hmd_submitted && f.ends==1 && !f.begun && !f.acquisitions,
            "matching failed/uncertain camera capture cancels only its reservation without acquiring XR images");
    }
    {
        f={};f.strict_order=true;f.begin_result=XR_FRAME_DISCARDED;
        OpenXRRuntime r;OpenXRRuntimeTestHarness::setup(r);CameraRenderPose pose;
        require(r.begin_private_camera_frame({1,1,1,1,1},pose),
            "FRAME_DISCARDED is a successful begin, not a failed call-order state");
        const auto receipt=scheduled_receipt(pose,0);
        require(r.capture_scene_from_game_for_render(h<VkImage>(41),0,nullptr,receipt)==PrivateSceneCaptureResult::Captured,
            "scheduled eye captured before end");
        require(!r.sample_private_camera_pose(pose),"captured reservation cannot be sampled for another render");
        require(!r.submit_captured_private_scene() && f.ends==1 && !f.begun,"successful discarded begin still ends once");
    }
    {
        f={};f.strict_order=true;
        OpenXRRuntime r;OpenXRRuntimeTestHarness::setup(r);CameraRenderPose pose;
        require(r.begin_private_camera_frame({1,1,1,1,1},pose),"begin before session stop");
        f.event_state=XR_SESSION_STATE_STOPPING;
        require(!r.submit_captured_private_scene() && f.session_ends==1 && !f.ends && !f.begun,
            "stopping terminates outstanding reservation through EndSession, not an extra EndFrame");
        f.event_state=XR_SESSION_STATE_READY;f.predicted+=11'000'000;
        CameraRenderPose resumed;
        require(r.begin_private_camera_frame({1,1,2,1,2},resumed) && f.session_begins==1 &&
            resumed.space_epoch!=pose.space_epoch && resumed.schedule>pose.schedule,
            "session restart obtains a fresh reservation and invalidates old reference-space ownership");
        const auto stale=scheduled_receipt(pose,0);
        require(r.capture_scene_from_game_for_render(h<VkImage>(41),0,nullptr,stale)==PrivateSceneCaptureResult::RejectedBeforeSubmit &&
            !f.game_submits,"old session work cannot consume application waits after restart");
        require(!r.submit_captured_private_scene() && !f.ends && r.abandon_private_camera_frame(resumed,2) && f.ends==1,
            "resumed frame requires its owner's explicit empty completion without a camera receipt");
    }
    std::cout << "Early scheduled native-frame / OpenXR presentation connection tests passed (API mocks, no live camera admission).\n";
}

void scheduled_stock_pair() {
    using namespace detroitvr;
    f={};f.strict_order=true;f.locate_offset=0;projection_logs.clear();
    OpenXRRuntime r;OpenXRRuntimeTestHarness::setup(r);
    const auto claim=[&](const CameraFrameKey& key,const CameraRenderReceipt& receipt,uint64_t latest_present) {
        return r.claim_private_alternate_eye(key,receipt.pose,receipt.camera_owner,receipt.camera_generation,
            receipt.camera_cut,h<VkQueue>(receipt.queue),h<VkSwapchainKHR>(receipt.swapchain),
            receipt.swapchain_generation,receipt.width,receipt.height,receipt.format,CameraLeaseDomain::StockOpenXR,latest_present);
    };
    CameraRenderPose pose;
    const CameraFrameKey left_key{101,2,1,55,1},right_key{101,2,3,55,3};
    require(r.begin_private_camera_frame(left_key,pose),"reserve stock left eye");
    auto left=scheduled_receipt(pose,0);left.acquire_sequence=10;left.output_version=0;
    left.stock_matrix_writer={9,1,1};left.stock_world_draw={9,1,2};
    const auto left_eye=claim(left_key,left,9);
    require(left_eye && left_eye->eye==0 && !left_eye->expected_acquire,"new stock pair starts at left");
    left.pair=left_eye->pair;
    require(r.capture_scene_from_game_for_render(h<VkImage>(left.image),0,nullptr,left)==PrivateSceneCaptureResult::Captured &&
        !r.submit_captured_private_scene() && !f.layer_count,"stock left cannot alone show a projection");
    f.predicted+=23'000'000;f.locate_offset=0.07f;
    require(r.begin_private_camera_frame(right_key,pose),"reserve pipelined stock right eye");
    auto right=scheduled_receipt(pose,1);right.engine_frame=3;right.acquire_sequence=12;right.output_version=0;
    right.stock_matrix_writer={9,2,1};right.stock_world_draw={9,2,2};
    const auto right_eye=claim(right_key,right,10);
    require(right_eye && right_eye->eye==1 && right_eye->expected_acquire==12 && right_eye->pair==left.pair,
        "an intervening Present may still be queued when the right camera is prepared");
    right.pair=right_eye->pair;
    auto old=right;--old.acquire_sequence;
    require(r.capture_scene_from_game_for_render(h<VkImage>(old.image),0,nullptr,old)==PrivateSceneCaptureResult::RejectedBeforeSubmit &&
        f.game_submits==1,"the intervening unowned acquisition must not consume the right-eye copy");
    require(r.capture_scene_from_game_for_render(h<VkImage>(right.image),0,nullptr,right)==PrivateSceneCaptureResult::Captured &&
        r.submit_captured_private_scene() && f.layer_count==1 && f.copied_eyes==std::vector<uint8_t>{17,34} &&
        f.acquisitions==2 && projection_logs.size()==1,"distinct stock images reach a matched OpenXR projection");
}

void same_state_frames() {
    using namespace detroitvr;
    f={};f.strict_order=true;f.locate_offset=0;
    OpenXRRuntime r;OpenXRRuntimeTestHarness::setup(r);
    CameraRenderPose pose,repeat;
    const CameraFrameKey key{101,2,1,55,1};
    require(r.begin_private_camera_frame(key,pose,CameraRenderCadence::SameSimulation),"same-state owns one XR reservation");
    auto left=scheduled_receipt(pose,0),right=scheduled_receipt(pose,1);
    left.cadence=right.cadence=CameraRenderCadence::SameSimulation;
    right.engine_frame=left.engine_frame;right.acquire_sequence=left.acquire_sequence;
    right.image=left.image;right.image_index=left.image_index;right.submit_sequence=left.submit_sequence;
    left.image_generation=right.image_generation=9;
    left.output_version=1;right.output_version=2;left.output_execution=10;right.output_execution=20;
    require(r.capture_scene_from_game_for_render(h<VkImage>(41),0,nullptr,right)==PrivateSceneCaptureResult::RejectedBeforeSubmit &&
        !f.game_submits,"right eye cannot start a same-state pair");
    f.read_value=17;
    require(r.capture_scene_from_game_for_render(h<VkImage>(41),0,nullptr,left)==PrivateSceneCaptureResult::Captured,
        "first eye becomes durable before its desktop image is overwritten");
    r.request_recenter();
    require(!r.submit_captured_private_scene() && !r.submit_ui_only_frame() && !f.ends,
        "neither present nor UI can end an incomplete same-state reservation");
    require(r.begin_private_camera_frame(key,repeat,CameraRenderCadence::SameSimulation) && same_camera_render_pose(pose,repeat) &&
        f.waits==1 && f.begins==1 && f.locates==1,"second eye uses the original reservation and immutable pose");
    require(!r.begin_private_camera_frame(key,repeat,CameraRenderCadence::AlternateSimulation),"cannot change cadence inside a reservation");
    require(r.capture_scene_from_game_for_render(h<VkImage>(41),0,nullptr,left)==PrivateSceneCaptureResult::RejectedBeforeSubmit &&
        f.game_submits==1,"duplicate eye cannot consume another binary wait");
    f.read_value=34;
    const auto wait=h<VkSemaphore>(91);
    require(r.capture_scene_from_game_for_render(h<VkImage>(41),1,&wait,right)==PrivateSceneCaptureResult::Captured &&
        r.submit_captured_private_scene(),"two ordered content versions complete one same-state XR frame");
    require(f.waits==1 && f.begins==1 && f.locates==1 && f.ends==1 && f.game_submits==2 &&
        f.game_waits==std::vector<VkSemaphore>{wait} && f.copied_eyes==std::vector<uint8_t>{17,34},
        "one XR frame, one consumed final-present wait, distinct durable eye contents");
    require(f.submitted[0].pose.position.x==pose.views[0].pose.position.x &&
        f.submitted[1].pose.position.x==pose.views[1].pose.position.x,"submitted poses belong to this same-state render");
    f.locate_offset+=10;f.predicted+=11'000'000;
    CameraRenderPose recentered;
    require(r.begin_private_camera_frame({101,2,2,55,2},recentered,CameraRenderCadence::SameSimulation) &&
        recentered.space_epoch==pose.space_epoch+1 && recentered.sequence>pose.sequence &&
        std::abs(recentered.relative_poses[0].position.x+.5f)<1e-4f,
        "recenter waits through both captures and submission, then applies to the next early reservation");
    require(r.abandon_private_camera_frame(recentered,2),"test retires only its own new reservation");
}

void adjacent_stock_copies() {
    using namespace detroitvr;
    for(unsigned scenario{};scenario<72;++scenario) {
        struct ModeGuard { ~ModeGuard() { StockDisplayRepeat::required=false; } } guard;
        const bool synced=scenario==70;
        StockDisplayRepeat::required=synced;
        f={};f.strict_order=true;projection_logs.clear();OpenXRRuntime r;OpenXRRuntimeTestHarness::setup(r);
        const bool wmr=scenario>=35;
        if(wmr) OpenXRRuntimeTestHarness::wmr_clock(r);
        if(scenario==60) f.ipd=.012f; // valid pose, implausible baseline for a binocular window
        const bool wide=scenario==46 || scenario==53 || scenario==55;
        f.canted=scenario==35 || scenario==54 || scenario==55 || scenario==46;
        if(scenario==35) f.ipd=.068f;
        if(!scenario || wide || scenario==49 || scenario==54 || scenario==60)
            require(r.cycle_stock_framing()==StockFraming::Fitted,"first F8 requests Fitted");
        if(wide) {
            f.ipd=.064f;
            require(r.cycle_stock_framing()==StockFraming::Wide,"second F8 requests Wide");
        }
        if(scenario==49) OpenXRRuntimeTestHarness::wmr_budget(r);
        if(scenario==3) OpenXRRuntimeTestHarness::diagnostic_latency(r);
        const auto game=OpenXRRuntimeTestHarness::stock_copies(r);
        if(scenario==3) OpenXRRuntimeTestHarness::uncached_right(r);
        const CameraFrameKey left_key{101,2,1,55,1},right_key{101,2,2,55,2},skipped{101,2,3,55,3};
        CameraRenderPose pose,right_pose;
        require(!r.begin_stock_camera_frame(left_key,pose) && !f.waits && !f.begins,
            "the engine requests an unowned pose without waiting on XR");
        require(OpenXRRuntimeTestHarness::service_stock_pose(r),"pose service");
        if(scenario==62) {
            OpenXRRuntimeTestHarness::wmr_rescan(r);
            continue;
        }
        if(scenario==47 || scenario==48) OpenXRRuntimeTestHarness::wmr_stalled_camera(r);
        if(scenario==49) OpenXRRuntimeTestHarness::offset_camera_clock(r);
        if(scenario==48) {
            r.request_recenter();
            require(!r.begin_stock_camera_frame(left_key,pose) && !f.locates,
                "recenter while the worker is idle preempts the returning camera");
            OpenXRRuntimeTestHarness::finish_stock(r,false);
            require(!f.waits && !f.begins && !f.ends && !f.acquisitions,
                "discarding an idle camera never issues a compositor operation");
            continue;
        }
        if(scenario==13) {
            require(!r.begin_stock_camera_frame(left_key,pose,nullptr,true) &&
                !r.begin_stock_camera_frame(right_key,pose,nullptr,true) && f.locates==1 &&
                r.begin_stock_camera_frame(skipped,pose,nullptr,true) && f.locates==2 &&
                f.waits==1 && f.begins==1 && !f.ends,
                "defer a new left by at most two ticks, then locate again at claim");
            require(r.abandon_private_camera_frame(pose,skipped.engine_frame) && f.ends==1 &&
                !f.acquisitions && !f.layer_count,"unsubmitted deferred reservation retires exactly once");
            continue;
        }
        if(!scenario) {
            f.ipd=.064f;
        }
        if(scenario==7) {
            f.invalid_views=true;
            require(!r.begin_stock_camera_frame(left_key,pose) && f.locates==2,
                "invalid late tracking cannot claim the worker's older sample");
            OpenXRRuntimeTestHarness::finish_stock(r,false);
            require(f.ends==1 && !f.acquisitions && !f.layer_count,"retire an unclaimed frame exactly once");
            continue;
        }
        f.locate_offset+=.125f;
        StockFraming left_fit{};
        require(r.begin_stock_camera_frame(left_key,pose,&left_fit) && f.locates==(wmr ? 1u : 2u) &&
            pose.views[0].pose.position.x==f.locate_offset,
            "the first camera gets a fresh sample within the worker's frame");
        f.locate_offset+=.125f;
        if(scenario==3) OpenXRRuntimeTestHarness::delayed_claim(r);
        const auto claim=[&](const CameraFrameKey& key) {
            return r.claim_private_alternate_eye(key,pose,1,1,1,h<VkQueue>(9),h<VkSwapchainKHR>(40),1,2,2,
                VK_FORMAT_B8G8R8A8_UNORM,CameraLeaseDomain::StockOpenXR,1);
        };
        if(scenario>=26 && scenario<=28) {
            auto detached=OpenXRRuntimeTestHarness::busy_turn(r,[&] {
                auto wrong=left_key;
                ++wrong.lifetime;
                require(!claim(wrong) && !claim(right_key) &&
                    !r.claim_private_alternate_eye(left_key,pose,1,1,1,h<VkQueue>(9),h<VkSwapchainKHR>(40),
                        1,2,2,VK_FORMAT_B8G8R8A8_UNORM,CameraLeaseDomain::StockOpenXR,0),
                    "latching does not authorize another camera, a right-first turn or an invalid acquisition");
                auto left=claim(left_key);
                require(left && !claim(left_key),"only one left claim under worker contention");
                return left;
            });
            require(!detached->eye && detached->lease.current(),"reserved left survives worker contention");
            if(scenario==26) {
                require(r.abandon_private_camera_frame(pose,1) && !detached->lease.current() &&
                    !claim(left_key) && f.ends==1 && !f.acquisitions,"retiring a detached left revokes its lease");
                continue;
            }
            if(scenario==27) OpenXRRuntimeTestHarness::drain_turn(r);
            auto successor=OpenXRRuntimeTestHarness::busy_turn(r,[&] {
                require(r.begin_stock_camera_frame(right_key,right_pose) && same_camera_render_pose(pose,right_pose),
                    "reserved left may hand off the pose to the adjacent right only");
                return claim(right_key);
            });
            OpenXRRuntimeTestHarness::drain_turn(r);
            require(successor && successor->eye==1 && successor->pair==detached->pair &&
                successor->lease.current() && detached->lease.current() && !claim(left_key) && !claim(right_key),
                "worker adopts a detached pair exactly once, together or separately");
            require(r.abandon_private_camera_frame(right_pose,2) && !successor->lease.current() &&
                !detached->lease.current() && f.ends==1 && !f.acquisitions,"both reserved leases retire together");
            continue;
        }
        const auto a=claim(left_key);
        if(scenario==35) require(left_fit==StockFraming::Full &&
            r.cycle_stock_framing()==StockFraming::Fitted,"changing framing cannot shrink the in-flight full pair");
        // For this symmetric outward cant the inner lens edge limits the
        // common horizontal tangent. This reference uses scalar angles.
        const float radius=f.canted ?
            std::min(.70f,std::tan(std::atan(.78f*std::tan(.78226f))-.048f)-f.ipd/4) : .70f;
        if(wide || scenario==49 || scenario==54) {
            const auto& l=pose.views[0].fov;
            const auto& right=pose.views[1].fov;
            const auto close=[](float a,float b){return std::abs(a-b)<1e-5f;};
            const auto& q=pose.views[0].pose.orientation;
            const auto tilt=2*std::atan2(q.x,q.w);
            require(left_fit==(wide ? StockFraming::Wide : StockFraming::Fitted) && close(l.angleUp,-l.angleDown) &&
                close(std::tan(l.angleUp+tilt),radius*9/16*(wide ? 1.16f : .91f)) &&
                close(std::tan(l.angleDown+tilt),-radius*9/16*(wide ? .68f : .51f)) &&
                close(std::tan(l.angleRight)-std::tan(l.angleLeft),2*std::tan(l.angleUp)*16/9) &&
                close(std::tan(l.angleDown),std::tan(right.angleDown)) &&
                close(std::tan(l.angleUp),std::tan(right.angleUp)) &&
                close(2*(std::tan(l.angleRight)-std::tan(right.angleRight)),f.ipd) &&
                close(2*(std::tan(l.angleLeft)-std::tan(right.angleLeft)),f.ipd),
                "center the stock vertical lens while preserving the reading margins and convergence");
            if(wide) require(r.cycle_stock_framing(true)==StockFraming::Fitted,"request fitted after wide left");
        }
        if(!scenario) {
            const auto& l=pose.views[0].fov;
            const auto& right=pose.views[1].fov;
            const auto close_enough=[](float a,float b) {return std::abs(a-b)<1e-5f;};
            require(l.angleUp<.5f && l.angleDown>-.5f &&
                close_enough((std::tan(l.angleRight)-std::tan(l.angleLeft))/(std::tan(l.angleUp)-std::tan(l.angleDown)),16.f/9.f) &&
                close_enough(std::tan(l.angleDown),-.70f*9/16*.88f) &&
                close_enough(std::tan(l.angleUp),.70f*9/16*1.12f) &&
                close_enough(l.angleDown,right.angleDown) && close_enough(l.angleUp,right.angleUp) &&
                close_enough(2*(std::tan(l.angleRight)-std::tan(right.angleRight)),f.ipd) &&
                close_enough(2*(std::tan(l.angleLeft)-std::tan(right.angleLeft)),f.ipd),
                "matching edges of the 16:9 dialogue window converge at two meters");
            auto unsupported=pose;
            unsupported.views[1].pose.orientation={0,.6f,0,.8f};
            const auto before=unsupported;
            require(!fit_stock_dialogue(unsupported) && same_camera_render_pose(unsupported,before),
                "unsupported canted optics retain both lenses");
            require(r.cycle_stock_framing()==StockFraming::Wide,"switch modes after the left claim");
        }
        require(a && !a->eye && !r.begin_stock_camera_frame(skipped,right_pose),"a skipped tick cannot become the right eye");
        if(scenario>=21 && scenario<=24) {
            auto unrelated=right_key; ++unrelated.lifetime;
            r.stock_missed_tick(unrelated,true);
            r.stock_missed_tick(skipped,true);
            OpenXRRuntimeTestHarness::drain_turn(r);
            require(a->lease.current(),"a different owner or a later tick cannot retire the right reservation");
            if(scenario==24) OpenXRRuntimeTestHarness::blocked_right_turn(r,right_key);
            if(scenario==21) {
                r.stock_missed_tick(right_key,true);
                OpenXRRuntimeTestHarness::drain_turn(r);
                require(!a->lease.current() && !r.begin_stock_camera_frame(right_key,right_pose),
                    "definitively closed successor retires left without waiting for expiry");
                OpenXRRuntimeTestHarness::finish_stock(r,false);
                require(f.ends==1 && !f.acquisitions,"closed successor never authorizes a partial projection");
                continue;
            }
            const auto begin=[&] {
                require(!r.begin_stock_camera_frame(unrelated,right_pose),"turn cannot be claimed by wrong owner");
                return r.begin_stock_camera_frame(right_key,right_pose);
            };
            require((scenario==22 ? begin() : OpenXRRuntimeTestHarness::busy_turn(r,begin)) &&
                same_camera_render_pose(pose,right_pose),"reserved right uses the exact same pose");
            const auto reserve=[&] {
                require(!r.claim_private_alternate_eye(right_key,pose,1,1,2,h<VkQueue>(9),h<VkSwapchainKHR>(40),
                    1,2,2,VK_FORMAT_B8G8R8A8_UNORM,CameraLeaseDomain::StockOpenXR,1),"reject a camera cut during handoff");
                return claim(right_key);
            };
            const auto leased=scenario==23 ? reserve() : OpenXRRuntimeTestHarness::busy_turn(r,reserve);
            r.stock_missed_tick(right_key,true);
            OpenXRRuntimeTestHarness::drain_turn(r);
            require(leased && leased->eye==1 && leased->pair==a->pair && leased->lease.current() && !claim(right_key),
                "worker adopts the unique right claim before delayed tick notifications");
            require(r.abandon_private_camera_frame(right_pose,2) && !leased->lease.current() && !a->lease.current() &&
                f.ends==1 && !f.acquisitions,"adopted turn and both leases retire together");
            continue;
        }
        StockFraming right_fit{};
        require(r.begin_stock_camera_frame(right_key,right_pose,&right_fit,true) && right_fit==left_fit &&
            f.locates==(wmr ? 1u : 2u) && same_camera_render_pose(pose,right_pose),
            "a pacing hint cannot skip a reserved right or change its original predicted pose");
        if(scenario==33 || scenario==34 || scenario==45 || scenario==46) {
            auto prior=scheduled_receipt(pose,0);
            prior.pair=a->pair;prior.acquire_sequence=10;prior.stock_shared_pose=true;
            prior.rendered_fov=pose.views[0].fov;prior.output_version=0;
            prior.stock_matrix_writer={9,1,1};prior.stock_world_draw={9,1,2};
            const auto wait=h<VkSemaphore>(90);
            auto copied=r.queue_stock_eye_copy(game,h<VkImage>(41),1,&wait,prior,false);
            require(copied.result==PrivateSceneCaptureResult::Captured,"queue original left before camera cut");
            copied.presented(VK_SUCCESS);
            f.completed[h<VkFence>(130)]=true;
            OpenXRRuntimeTestHarness::restart_cut(r,right_key,pose,a->lease,prior,scenario==34 || scenario==46,game);
            continue;
        }
        const auto b=claim(right_key);
        require(b && b->eye==1 && b->pair==a->pair && f.waits==unsigned(!wmr) && f.begins==unsigned(!wmr) && !f.ends && !f.game_submits,
            "one camera reservation owns two distinct native eyes before any copy");
        if(synced) {
            const NativeCameraOwnership::Identity primary{101,2,1,1,77,1,55,42};
            auto secondary=primary;
            ++secondary.frame_scope;
            ++secondary.cpu_frame;
            StockDisplayRepeat batch{primary,pose.schedule,123,{}};
            require(batch.accept(secondary,pose.schedule,{}),"identical camera, same display update");
            batch.right_lease=a->lease;
            require(!batch.publish(),"left lease cannot certify a second render");
            batch.right_lease=b->lease;
            auto wrong=batch;
            ++wrong.right_frame.scope;
            require(!wrong.publish(),"a different recording with the same engine tick cannot certify this lease");
            wrong=batch;
            ++wrong.right_frame.lifetime;
            require(!wrong.publish(),"a recycled frontend cannot certify this lease");
            require(batch.publish() && !batch.publish(),"only one witness for this specific right lease");
        }
        auto left=scheduled_receipt(pose,0),right=scheduled_receipt(right_pose,1);
        left.pair=right.pair=a->pair;left.acquire_sequence=10;right.acquire_sequence=11;
        left.stock_shared_pose=right.stock_shared_pose=true;
        const bool mirror=scenario==0 || scenario==2 || scenario==8 || scenario==25 || scenario==29 || scenario==64;
        if(mirror) OpenXRRuntimeTestHarness::spectator(r);
        for(auto* eye:{&left,&right}) {
            eye->rendered_fov=pose.views[eye->eye].fov;
            eye->output_version=0;
            eye->stock_matrix_writer={9,eye->submit_sequence,1};eye->stock_world_draw={9,eye->submit_sequence,2};
        }
        const auto wait0=h<VkSemaphore>(90),wait1=h<VkSemaphore>(91);
        const auto queue=[&](const auto& eye,const VkSemaphore& wait) {
            return r.queue_stock_eye_copy(game,h<VkImage>(eye.image),1,&wait,eye,mirror);
        };
        auto wrong_lens=left;
        wrong_lens.rendered_fov.angleLeft+=.01f;
        require(queue(wrong_lens,wait0).result==PrivateSceneCaptureResult::RejectedBeforeSubmit && !f.game_submits,
            "a stock camera using the wrong lens cannot consume the game's wait");
        require(queue(right,wait1).result==PrivateSceneCaptureResult::RejectedBeforeSubmit && !f.game_submits,
            "right capture cannot precede the matched left acquisition");
        const auto first=queue(left,wait0);
        auto wrong=right;++wrong.acquire_sequence;
        require(first.result==PrivateSceneCaptureResult::Captured && first.present_ready==h<VkSemaphore>(140) &&
            queue(wrong,wait1).result==PrivateSceneCaptureResult::RejectedBeforeSubmit,"only the immediately following acquisition is valid");
        first.presented(VK_SUCCESS);
        if(scenario==66) {
            f.completed[h<VkFence>(130)]=true;
            b->lease.note_right(CameraRenderLease::Milestone::Applied);
            OpenXRRuntimeTestHarness::advance_after_left_copy(r,skipped);
            continue;
        }
        if(scenario==64 || scenario==65) {
            OpenXRRuntimeTestHarness::last_right_moment(r,scenario==65);
            const auto skipped=queue(right,wait1);
            require(skipped.result==PrivateSceneCaptureResult::RejectedBeforeSubmit &&
                !skipped.present_status && !skipped.present_ready && f.game_submits==1 &&
                f.game_waits==std::vector<VkSemaphore>{wait0},"impossible right leaves the game's wait available");
            OpenXRRuntimeTestHarness::check_right_saved(r);
            require(r.abandon_private_camera_frame(right_pose,right.engine_frame,true),
                "caller may cancel only the missed pair");
            if(mirror) {
                OpenXRRuntime::StockDisplayImage t{h<VkSwapchainKHR>(40),1,11,1,h<VkImage>(42),{2,2},VK_FORMAT_B8G8R8A8_UNORM};
                const auto desktop=r.queue_stock_spectator(game,t,1,&wait1,right.camera_cut,right.pair);
                require(desktop.present_status && f.spectator==std::vector<uint8_t>{17} &&
                    f.game_waits==std::vector<VkSemaphore>{wait0,wait1},"monitor uses the missed right wait exactly once");
                desktop.presented(VK_SUCCESS);
                f.completed[h<VkFence>(131)]=true;
            }
            f.completed[h<VkFence>(130)]=true;
            OpenXRRuntimeTestHarness::finish_stock(r,false);
            require(!f.waits && !f.begins && !f.ends && !f.acquisitions && !f.game_cpu_waits &&
                !a->lease.current() && !b->lease.current(),"discarded readback cannot submit an empty WMR frame");
            continue;
        }
        if(scenario==8 || scenario==25 || scenario==29) {
            OpenXRRuntime::StockDisplayImage t{h<VkSwapchainKHR>(40),1,11,1,h<VkImage>(42),{2,2},VK_FORMAT_B8G8R8A8_UNORM};
            const auto hold=[&](uint64_t pair) {return r.queue_stock_spectator(game,t,1,&wait1,1,pair);};
            require(hold(0).result==PrivateSceneCaptureResult::RejectedBeforeSubmit &&
                hold(a->pair+1).result==PrivateSceneCaptureResult::RejectedBeforeSubmit && f.game_submits==1,
                "an arbitrary gap cannot stand in for a missing right copy");
            require(!r.queue_stock_spectator(game,t,1,&wait1,2,0,true).present_status &&
                !r.queue_stock_spectator(game,t,1,&wait1,1,a->pair+1,true).present_status,
                "a world gap cannot cross cuts or hide a mismatched right");
            OpenXRRuntimeTestHarness::native_monitor_recovery(r,t);
            auto next=scenario==25 ? OpenXRRuntimeTestHarness::monitor_only(r,game,t,wait1) : hold(a->pair);
            require(next.result==PrivateSceneCaptureResult::Captured && f.spectator==std::vector<uint8_t>{17} &&
                f.game_submits==2 && !f.game_cpu_waits,"a verified world gap or identified late right restores only the desktop");
            next.presented(VK_SUCCESS);
            f.completed[h<VkFence>(130)]=true;f.completed[h<VkFence>(131)]=true;
            OpenXRRuntimeTestHarness::finish_stock(r,true);
            require(!f.acquisitions && f.copied_eyes.empty() && f.ends==1 && !f.layer_count,
                "a desktop restore cannot manufacture an XR pair");
            OpenXRRuntimeTestHarness::stock_copies(r);
            OpenXRRuntimeTestHarness::stock_panel(r);
            f.read_value=62;
            t.index=0;t.image=h<VkImage>(41);++t.acquisition;
            if(scenario==29) {
                const auto gap_left=[&](uint64_t cut,uint64_t pair) {
                    return r.queue_stock_spectator(game,t,1,&wait0,cut,0,true,pair);
                };
                require(!gap_left(2,a->pair+1).present_status && !gap_left(1,a->pair).present_status,
                    "missed left cannot cross a cut or recycle the saved pair");
                const auto gap=gap_left(1,a->pair+1);
                require(gap.present_status && f.spectator.back()==17,"hold monitor left across the rejected next left");
                gap.presented(VK_SUCCESS);f.completed[h<VkFence>(130)]=true;
                t.index=1;t.image=h<VkImage>(42);++t.acquisition;
                require(!hold(a->pair+2).present_status,"never hide a different right with a held pair");
                auto missed=hold(a->pair+1);
                require(missed.present_status && f.spectator.size()==3 && f.spectator.back()==17 &&
                    !f.acquisitions && f.copied_eyes.empty(),"only the corresponding right can follow the monitor hold");
                missed.presented(VK_SUCCESS);f.completed[h<VkFence>(131)]=true;
                t.index=0;t.image=h<VkImage>(41);++t.acquisition;
                require(!hold(a->pair+1).present_status,"recovery consumes the monitor turn exactly once");
                continue;
            }
            const auto recovery=r.queue_stock_panel_copy(game,t,1,&wait0,true,1);
            require(recovery.present_status && f.spectator==std::vector<uint8_t>{17,17} &&
                f.stock_readback[0][0]==62 && !f.mirror_layout && !f.game_cpu_waits,
                "recovery reads the clean game image before restoring left on the monitor");
            recovery.presented(VK_SUCCESS);f.completed[h<VkFence>(130)]=true;
            OpenXRRuntimeTestHarness::finish_stock(r,false);
            OpenXRRuntimeTestHarness::stock_copies(r);
            t.index=1;t.image=h<VkImage>(42);++t.acquisition;
            const auto menu=r.queue_stock_panel_copy(game,t,1,&wait1,false,1);
            require(menu.present_status && f.spectator.size()==2,"a menu never restores a world image");
            menu.presented(VK_SUCCESS);f.completed[h<VkFence>(131)]=true;
            OpenXRRuntimeTestHarness::finish_stock(r,false);
            continue;
        }
        if(scenario==4) {
            OpenXRRuntimeTestHarness::stop_simulator(r);
            require(!a->lease.current() && !b->lease.current() && !f.game_cpu_waits &&
                f.ends==1 && !f.layer_count && !f.session_ends && !f.acquisitions &&
                queue(right,wait1).result==PrivateSceneCaptureResult::RejectedBeforeSubmit && f.game_submits==1 &&
                !r.begin_stock_camera_frame(skipped,right_pose),
                "stop mid-pair ends once, revokes both eyes, never retries a wait or restarts XR");
            continue;
        }
        if(scenario==14 || scenario==20) {
            OpenXRRuntimeTestHarness::reject_stock_right(r,right_pose,right_key.engine_frame,scenario==20);
            f.completed[h<VkFence>(130)]=true;
            OpenXRRuntimeTestHarness::finish_stock(r,false);
            require(!a->lease.current() && !b->lease.current() && !f.acquisitions &&
                !f.layer_count && f.ends==1 && f.game_submits==1 && !f.game_cpu_waits,
                "the old left retires without acquiring XR images or waiting for an impossible right");
            continue;
        }
        const auto second=queue(right,wait1);
        require(second.result==PrivateSceneCaptureResult::Captured && second.present_ready==h<VkSemaphore>(141) &&
            f.game_submits==2 && f.game_signals==2 && f.game_waits==std::vector<VkSemaphore>{wait0,wait1} &&
            !f.game_cpu_waits && !f.ends && f.copied_eyes.empty(),"queue each wait once and return to Present without waiting on GPU or XR");
        second.presented(scenario==2 || scenario==37 ? VK_ERROR_OUT_OF_DATE_KHR : VK_SUCCESS);
        require(!f.mirror_layout && f.spectator==(mirror ? std::vector<uint8_t>{17} : std::vector<uint8_t>{}),
            "only the enabled monitor path gets the left eye on right-eye presents");
        f.completed[h<VkFence>(130)]=true;f.completed[h<VkFence>(131)]=true;
        if(wmr) {
            OpenXRRuntimeTestHarness::wmr_finish(r,scenario,pose);
            if(synced) require(projection_logs.size()==1 &&
                projection_logs[0].find("stock sync projection pair=")!=std::string::npos &&
                projection_logs[0].find("route=synced-sequential batch=123 ticks=1:2")!=std::string::npos,
                "only a verified display batch reaches synchronized projection submission");
            if(scenario==60) require(left_fit==StockFraming::Full && projection_logs.size()==1 &&
                projection_logs[0].find("framing=raw resumed=1")!=std::string::npos &&
                projection_logs[0].find("eyeDeltaMm=")!=std::string::npos && f.submitted[0].fov.angleDown==-.9f,
                "retain original tracking and report fallback rather than claiming a working toggle");
            if(scenario==35) for(unsigned i=0;i<2;++i) {
                require(f.submitted[i].pose.orientation.y==std::sin(i ? -.024f : .024f) &&
                    std::abs(pose.relative_poses[i].orientation.y-f.submitted[i].pose.orientation.y)<1e-5f &&
                    projection_logs.size()==1 && projection_logs[0].find("framing=raw resumed=1")!=std::string::npos &&
                    projection_logs[0].find("rightFov=")!=std::string::npos &&
                    projection_logs[0].find("lensFovMatch=1")!=std::string::npos,
                    "full lens retains the runtime cant and reports the delivered pair after F8");
            } else if(f.canted) for(unsigned i=0;i<2;++i) {
                require(std::abs(pose.relative_poses[i].orientation.y)<1e-5f &&
                    std::abs(pose.views[i].pose.orientation.y)<1e-5f &&
                    f.submitted[i].pose.orientation.y==pose.views[i].pose.orientation.y &&
                    f.submitted[i].fov.angleLeft==pose.views[i].fov.angleLeft &&
                    f.submitted[i].fov.angleDown==pose.views[i].fov.angleDown,
                    "canted optics: native, culling and submitted cameras must agree");
            }
            if(wide || scenario==49 || scenario==54) require(projection_logs.size()==1 &&
                projection_logs[0].find(wide ? "framing=wide resumed=1" : "framing=fitted resumed=1")!=std::string::npos &&
                projection_logs[0].find("lensFovMatch=0")!=std::string::npos,
                "report only the framing actually delivered, even if F8 changed during the pair");
            continue;
        }
        if(scenario==17) {
            OpenXRRuntimeTestHarness::active_world_discard(r);
            require(!a->lease.current() && !b->lease.current(),"discarded eyes cannot be published");
            OpenXRRuntimeTestHarness::finish_stock(r,false);
            continue;
        }
        if(scenario>=15) {
            OpenXRRuntimeTestHarness::overlap(r,scenario==16,scenario==18,scenario==19 || scenario==31,
                scenario>=30 ? scenario-29 : 0);
            continue;
        }
        if(scenario>=11) {
            OpenXRRuntimeTestHarness::expire_during_upload(r,scenario==12);
            require(!a->lease.current() && !b->lease.current(),"late upload revokes both leases");
            continue;
        }
        if(scenario>=9) {
            if(scenario==9) OpenXRRuntimeTestHarness::discard_stock_pair(r);
            else OpenXRRuntimeTestHarness::missed_stock_pair(r);
            OpenXRRuntimeTestHarness::finish_stock(r,false);
            require(!f.acquisitions && !a->lease.current() && !b->lease.current() && f.ends==1,
                "the old readbacks cannot cross the discard");
            continue;
        }
        if(scenario>=5) OpenXRRuntimeTestHarness::lose_staged_left(r,scenario==6);
        OpenXRRuntimeTestHarness::finish_stock(r,scenario==1);
        if(scenario>=5) require(!f.acquisitions && !f.layer_count,"never acquire XR images for a mixed upload");
        require(f.ends==1 && !a->lease.current() && !b->lease.current(),"one XR frame ends and both native leases retire");
        require(a->lease.identifies(left_key,pose,CameraRenderCadence::AlternateSimulation,0,CameraLeaseDomain::StockOpenXR) &&
            !a->lease.identifies(right_key,pose,CameraRenderCadence::AlternateSimulation,0,CameraLeaseDomain::StockOpenXR) &&
            !a->lease.matches(left_key,pose,CameraRenderCadence::AlternateSimulation,0,CameraLeaseDomain::StockOpenXR),
            "an expired lease still identifies its own drained placement but cannot publish an eye");
        if(scenario==3) require(OpenXRRuntimeTestHarness::measured_late(r),"late preview does not count toward headset cadence");
        if(mirror) {
            OpenXRRuntime::StockDisplayImage t{h<VkSwapchainKHR>(40),1,12,0,h<VkImage>(41),{2,2},VK_FORMAT_B8G8R8A8_UNORM};
            const auto hold=[&](uint64_t cut) {return r.queue_stock_spectator(game,t,1,&wait0,cut);};
            require(!hold(2).present_status,"never carry a spectator image across a camera cut");
            ++t.acquisition;
            require(!hold(1).present_status,"no replay across an unknown acquisition");
            --t.acquisition;
            ++t.extent.width;
            require(!hold(1).present_status,"spectator cannot resize a prepared transfer slot");
            --t.extent.width;
            const auto next=OpenXRRuntimeTestHarness::during_composition(r,[&]{return hold(1);});
            if(scenario==2) require(!next.present_status,"failed present invalidates the spectator snapshot");
            else {
                require(next.present_status && f.spectator==std::vector<uint8_t>{17,17} && !f.mirror_layout &&
                    f.game_submits==3 && !f.game_cpu_waits && f.ends==1 && f.releases==2,
                    "intervening desktop frames reuse only left without creating an XR frame or CPU wait");
                next.presented(VK_SUCCESS);
                for(t.acquisition=13;t.acquisition<=25;++t.acquisition) {
                    f.completed[h<VkFence>(130)]=true;
                    const auto gap=hold(1);
                    require(gap.present_status && f.spectator.back()==17 && !f.game_cpu_waits &&
                        f.ends==1 && f.releases==2,"only the desktop bridges contiguous clean acquisitions");
                    gap.presented(VK_SUCCESS);
                }
                f.completed[h<VkFence>(130)]=true;
                require(!hold(1).present_status,"even an unbroken desktop gap has a hard limit");
            }
        }
        if(!scenario || scenario==3) {
            require(f.layer_count==1 && f.copied_eyes==std::vector<uint8_t>{17,34},"initial stock pair");
            for(unsigned i=0;i<2;++i)
                require(f.submitted[i].fov.angleLeft==pose.views[i].fov.angleLeft &&
                    f.submitted[i].fov.angleUp==pose.views[i].fov.angleUp,
                    "submit the rendered lenses, even after a mid-pair toggle");
            OpenXRRuntimeTestHarness::check_direct_staging(r,scenario==3);
            OpenXRRuntimeTestHarness::repeat_gap(r,scenario==3);
            continue;
        }
        require((scenario==0 || scenario==3) ? f.layer_count==1 && f.copied_eyes==std::vector<uint8_t>{17,34} :
            !f.layer_count && f.copied_eyes.empty(),"only a fresh, completed and presented pair supplies two distinct eyes");
    }
}

void stock_viewport_pacing() {
    using namespace detroitvr;
    auto token=std::make_shared<const uint64_t>(7);
    StockViewportPacing pacing;
    const auto record=[&](uint64_t tick,uint64_t period) {
        StockViewportPublication p{tick%period!=0,576,25407616+(tick%period)*204800};
        if(!p.accepted) p.conflict=token;
        pacing.observe(7,tick,p);
    };
    for(auto tick:{100,101,104,105}) record(tick,3);
    require(!pacing.delay_left(7,110),"one collision cannot steer a pair");
    for(auto tick:{109,110,113,114}) record(tick,3);
    require(!pacing.delay_left(7,115) && pacing.delay_left(7,116) && pacing.delay_left(7,117) &&
        !pacing.delay_left(7,118) && !pacing.delay_left(8,117) && !pacing.delay_left(7,123),
        "avoid a repeated live collision on either eye, never across a cut or long gap");
    {
        auto changed=pacing;
        changed.observe(8,115,{true,576,25407616+204800});
        require(changed.delay_left(8,116) && changed.delay_left(8,117) && !changed.delay_left(8,118) &&
            !changed.delay_left(7,116),"a new shot can confirm the old physical ring without carrying the old cut");
        for(auto bad:{StockViewportPublication{true,577,25407616+204800},
                      StockViewportPublication{true,576,25407616+204801}}) {
            changed=pacing;
            changed.observe(8,115,bad);
            require(!changed.delay_left(8,116),"new address or generation invalidates timing after a cut");
        }
        changed=pacing;
        const auto other=std::make_shared<const uint64_t>(7);
        changed.observe(8,117,{false,576,25407616,other});
        require(!changed.delay_left(8,119),"a replacement binding is not the original collision");
        changed=pacing;
        changed.observe(8,118,{true,576,25407616+204800});
        require(!changed.delay_left(8,119),"a longer gap needs new timing evidence");
    }
    uint64_t next=116;
    for(int pair=0;pair<12;++pair) {
        const auto start=next;
        while(next-start<2 && pacing.delay_left(7,next)) ++next;
        require(next%3==1 && !pacing.delay_left(7,next),"start a fresh pair on two observed clean slots");
        record(next,3);record(next+1,3);
        next+=4;
    }
    require(pacing.delay_left(7,next),"same live binding remains a hazard");
    token.reset();
    require(!pacing.delay_left(7,next),"destroying the conflicting image immediately stops deferrals");
    token=std::make_shared<const uint64_t>(8);
    for(auto tick:{200,201,202,203,204}) record(tick,4);
    require(pacing.delay_left(7,207) && pacing.delay_left(7,208) && !pacing.delay_left(7,205),
        "a four-slot rotation is also derived from physical addresses");
    pacing.observe(7,205,{true,577,25407616+204800});
    require(!pacing.delay_left(7,207),"a new allocation at the same offset invalidates the prediction");
    for(auto tick:{300,301,303,304}) record(tick,3);
    require(!pacing.delay_left(7,305),"no delay without two demonstrated clean neighbors");
}

void stock_camera_shot_change(bool reset,bool paced) {
    using namespace detroitvr;
    f={};f.strict_order=true;OpenXRRuntime r;OpenXRRuntimeTestHarness::setup(r);
    OpenXRRuntimeTestHarness::stock_copies(r);
    if(paced) OpenXRRuntimeTestHarness::wmr_clock(r);
    StockAfrCamera camera;
    StockAfrCamera::Target target{h<VkQueue>(9),h<VkSwapchainKHR>(40),1,10,2,2,VK_FORMAT_B8G8R8A8_UNORM};
    camera.update_target(target);
    CameraRenderPose pose;
    std::optional<CameraRenderLease> old;
    for(unsigned i=0;i<3;++i) {
        auto input=testfixtures::native_culling_fixture().input;
        input.source.frame_scope+=i;
        input.source.cpu_frame+=i;input.display.cpu_frame+=i;
        if(i && !reset) input.renderer_sources[4][12]+=2.f;
        if(i==2) input.renderer_sources[1]=input.renderer_sources[3];
        input.history_reset_before=reset && i==1;
        auto frame=input.source;frame.camera=frame.camera_lifetime=0;
        if(!i) require(!camera.begin(r,frame,pose) && OpenXRRuntimeTestHarness::service_stock_pose(r),
            "prime the shot");
        const auto last=pose;
        require(camera.begin(r,frame,pose) && (!i || same_camera_render_pose(last,pose)),
            "engine tick starts with the current reservation");
        if(i==1 && paced) OpenXRRuntimeTestHarness::offset_camera_clock(r);
        std::optional<CameraRenderLease> restart;
        input.stock_render_view=camera.select(r,input.source,pose,input.renderer_sources[4],1.f,
            input.history_reset_before,&restart);
        require(restart.has_value()==(i==1),"only an actual right-to-left cut supplies a restart lease");
        require(input.stock_render_view && input.stock_render_view->eye==unsigned(i==2) &&
            input.stock_render_view->pair_origin.has_value()==(i==2),"left, shot change to fresh left, right");
        if(i==1) {
            require(old && !old->current() && pose.schedule>last.schedule && pose.sequence>last.sequence &&
                (paced ? pose.display_time>last.display_time : pose.display_time==last.display_time),
                "cut invalidates the old pose and its lease; only a paced cut advances tracking time");
            NativeCameraPreparations preparations;
            require(preparations.begin_frame(frame,input.thread,&last),"start the early frame with its original pose");
            const auto ticket=preparations.begin_camera(input.source,input.thread);
            auto wrong=ticket;++wrong.thread;
            auto change=pose;++change.space_epoch;
            auto retimed=pose;++retimed.display_time;
            auto other=last;++other.schedule;
            const auto key=PrivateNativeEyeRequest::frame_key(input.source);
            auto different=key;++different.scope;
            require(!restart->permits_stock_restart(different,last,pose) &&
                !restart->permits_stock_restart(key,other,pose) &&
                !preparations.restart_stock_pose(ticket,last,pose,*old) &&
                !preparations.restart_stock_pose(ticket,last,retimed,*restart),
                "wrong frame, wrong predecessor, expired lease and fabricated display time cannot relatch");
            require(!preparations.restart_stock_pose(wrong,last,pose,*restart) &&
                !preparations.restart_stock_pose(ticket,last,change,*restart) &&
                preparations.restart_stock_pose(ticket,last,pose,*restart) &&
                !preparations.restart_stock_pose(ticket,last,pose,*restart),
                "only the open native preparation may consume the replacement once");
        }
        input.pose=std::make_shared<const CameraRenderPose>(pose);
        auto mismatch=input;mismatch.history_reset_before^=1;
        require(!camera.claim(mismatch).lease,"reset identity cannot change between selection and culling");
        const auto request=camera.claim(input);
        require(request.stock_bank && request.stock_bank->before[1]==input.renderer_sources[1] &&
            request.stock_bank->before[0]!=request.stock_bank->before[1] &&
            request.stock_bank->after[0]==request.stock_bank->after[1] &&
            request.stock_bank->after[2]==request.stock_bank->after[3],
            "opposite desktop jitter phases cannot move the XR raster center on a cut or its right eye");
        require(request.matches(input) && request.stock_bank && request.stock_bank->after[4]==request.stock_bank->after[5] &&
            request.stock_bank->after[0]==request.stock_bank->after[2],"new shot starts with zero motion per eye");
        const auto applied=apply_native_eye_fixture(request,input);
        require(applied && camera.complete(request,*applied),"the native cull uses the selected pose");
        if(!i) old=request.lease;
        if(i==1) {
            auto outgoing=target;++outgoing.acquisition;
            require(camera.spectator_cut(target)==2 && camera.spectator_cut(outgoing)==2,
                "selecting a replacement cannot authorize a stale desktop image");
            require(!camera.take(outgoing,nullptr),"retired left cannot reach OpenXR");
            camera.update_target(outgoing);
            auto later=outgoing;++later.acquisition;
            auto resized=outgoing;++resized.generation;
            require(camera.spectator_cut(outgoing)==1 && camera.spectator_cut(later)==2 &&
                !camera.spectator_cut(resized),"only the deferred WSI slot belongs to the outgoing shot");
        }
        if(i==2) require(camera.cancel(frame,pose) && r.abandon_private_camera_frame(pose,frame.cpu_frame),
            "retire the confirmed new pair");
    }
    const auto frames=unsigned(!paced);
    // An early Wait includes the bootstrap Locate. Paced rendering reserves
    // timing only and locates once per left (original and replacement).
    require(f.begins==frames && f.waits==frames && f.ends==frames && f.locates==2+frames,
        "one new locate, not a new frame wait");
}

void stock_moving_shot(unsigned scenario) {
    using namespace detroitvr;
    f={};f.strict_order=true;OpenXRRuntime r;OpenXRRuntimeTestHarness::setup(r);
    OpenXRRuntimeTestHarness::stock_copies(r);
    OpenXRRuntimeTestHarness::wmr_clock(r);
    StockAfrCamera camera;
    const StockAfrCamera::Target target{h<VkQueue>(9),h<VkSwapchainKHR>(40),1,10,2,2,VK_FORMAT_B8G8R8A8_UNORM};
    camera.update_target(target);
    CameraRenderPose pose{};
    const auto base=testfixtures::native_culling_fixture().input;
    const bool cut=scenario==1 || scenario==2;
    const auto shift_for=[scenario](unsigned i) {
        if(scenario==3) return i ? .32f+.46f*(i-1) : 0.f;
        return i>=2 && scenario==1 ? -.16f+.03f*(i-2) : .22f*i;
    };
    for(unsigned i=0;i<4;++i) {
        auto input=base;
        input.source.frame_scope+=i;
        input.source.cpu_frame+=i;input.display.cpu_frame+=i;
        const auto shift=shift_for(i);
        input.renderer_sources[4][12]+=shift;
        input.history_reset_before=scenario==2 && i==2;
        auto frame=input.source;frame.camera=frame.camera_lifetime=0;
        if(!i) require(!camera.begin(r,frame,pose) && OpenXRRuntimeTestHarness::service_stock_pose(r),
            "prime the moving shot");
        if(i==2) OpenXRRuntimeTestHarness::prepare_moving_shot(r,scenario==0);
        require(camera.begin(r,frame,pose),"moving camera reservation");
        input.stock_render_view=camera.select(r,input.source,pose,input.renderer_sources[4],1.f,input.history_reset_before);
        require(input.stock_render_view && input.stock_render_view->eye==(i%2) &&
            camera.spectator_cut(target)==1+unsigned(i>=2 && cut),
            "consecutive travel stays continuous; reversal over .35 m and history edge still cut");
        require(input.stock_render_view->motion_reference.has_value()==(scenario==3 && i==3),
            "only the fast right turn must revalidate a motion reference");
        if(i%2) {
            auto origin=base.renderer_sources[4];
            origin[12]+=shift_for(i-1);
            require(input.stock_render_view->pair_origin==origin,"right uses its own left, not the previous right");
        }
        input.pose=std::make_shared<const CameraRenderPose>(pose);
        const auto request=camera.claim(input);
        const auto applied=apply_native_eye_fixture(request,input);
        require(applied && camera.complete(request,*applied),"apply both views of a moving camera");
    }
    OpenXRRuntimeTestHarness::verify_moving_shot(r,scenario==0,cut);
}

detroitvr::NativeCameraOwnership::Table stock_upload_fixture(
        const detroitvr::NativeCameraPreparations::Snapshot& p) {
    using namespace detroitvr;
    auto packet=std::make_shared<NativeCameraOwnership::Packet>();
    packet->identity=p->source;packet->identity.selection=1;packet->preparation=p;
    const auto& frame=p->source;
    testfixtures::put(packet->bytes,0x28,frame.cpu_frame);
    for(size_t i=0;i<p->state.packet_sources.size();++i)
        testfixtures::put(packet->bytes,p->state.packet_offsets[i],p->state.packet_sources[i]);
    NativeCameraOwnership::Table table{frame.frontend,frame.allocation,frame.frame_scope,frame.backend};
    table.members.push_back({packet});
    return table;
}

// Exercise the real camera, culling, viewport publication and paced delivery
// together. The orbit, writer/draw metadata, pixels and XR endpoints are fixtures.
void stock_inspection_sweep(bool late_burst) {
    using namespace detroitvr;
    f={};f.strict_order=true;
    OpenXRRuntime r;
    OpenXRRuntimeTestHarness::setup(r);
    OpenXRRuntimeTestHarness::wmr_clock(r);
    OpenXRRuntimeTestHarness::enable_grid(r);
    GameVulkanCopyContext game{};
    StockAfrCamera camera;
    constexpr auto side=StockEyeContinuity::side;
    StockAfrCamera::Target target{h<VkQueue>(9),h<VkSwapchainKHR>(40),1,10,side,side,VK_FORMAT_B8G8R8A8_UNORM};
    camera.update_target(target);
    stereo::Matrix4 left{};
    CameraRenderPose pose{};
    unsigned dropped{};
    for(unsigned i=0;i<40;++i) {
        const auto eye=i%2;
        auto input=testfixtures::native_culling_fixture().input;
        input.source.frame_scope+=i;input.source.cpu_frame+=i;input.display.cpu_frame+=i;
        input.preparation+=i;
        const auto angle=glm::radians(i ? 6.f+9.f*(i-1) : 0.f);
        auto& view=input.renderer_sources[4];
        view={std::cos(angle),0,-std::sin(angle),0, 0,1,0,0,
            std::sin(angle),0,std::cos(angle),0, 0,0,-3,1};
        auto frame=input.source;frame.camera=frame.camera_lifetime=0;
        if(!eye) {
            left=view;
            // finish_stock retires the worker. Re-arm manual servicing, not a background thread.
            game=OpenXRRuntimeTestHarness::stock_copies(r);
            require(!camera.begin(r,frame,pose) && OpenXRRuntimeTestHarness::service_stock_pose(r),
                "service one fresh camera request per simulated pair");
        }
        require(camera.begin(r,frame,pose),"reserve each adjacent tick of the sweep");
        input.stock_render_view=camera.select(r,input.source,pose,view,1.f);
        const auto& selected=input.stock_render_view;
        require(selected && selected->eye==eye && selected->authored==view &&
            (!eye || selected->pair_origin==left) && camera.spectator_cut(target)==1,
            "one left rig per pair, without reusing a previous camera or cutting the turn");
        input.pose=std::make_shared<const CameraRenderPose>(pose);
        const auto request=camera.claim(input);
        require(request.matches(input) && request.stock_bank && request.stock_bank->before[4]==selected->applied,
            "the cull and stock bank consume the selected view");
        const auto applied=apply_native_eye_fixture(request,input);
        require(applied && camera.complete(request,*applied),"complete the applied camera before upload");
        const auto p=applied->preparation();
        const auto table=stock_upload_fixture(p);
        std::optional<CameraRenderLease> witness;
        StockHudLens hud{};
        require(camera.uploaded(table,{},{true,576,25407616},witness,&hud)==p && witness && witness->current() &&
            hud.eye==eye && hud.pair,
            "publish the actual pose and its own history");
        require(hud.tuning==(i<2 ? StockHudTuning{} : StockHudTuning{2,1}),
            "a mid-pair HUD change takes effect on the next left and right together");
        if(i!=3) r.note_stock_grade(hud.pair,eye,i==4);
        if(i<=2 || i==5 || (i>=14 && i<=19)) {
            r.note_stock_subtitle(hud.pair,eye);
            r.note_stock_subtitle(hud.pair,eye);
        }
        if(!i) {
            LiveControls::Update change{};
            change.hud_controls=change.hud_changed=true;
            change.hud={2,1};
            r.update_stock_menu(change);
        }
        ++target.acquisition;
        if(late_burst && eye && i>=15 && i<=19) {
            // Three right images miss Present. Never let a later right
            // complete one of their abandoned left images, even mid-turn.
            OpenXRRuntimeTestHarness::finish_stock(r,true);
            auto expired=camera.take(target,p.get());
            require(expired && expired->rejection && !witness->current() &&
                !std::strcmp(expired->rejection,"expired-lease") && expired->receipt.eye==1,
                "late right is recognized for the monitor only");
            camera.missed_eye(*expired);
            camera.update_target(target);
            ++dropped;
            continue;
        }
        auto ready=camera.take(target,p.get());
        require(ready && !ready->rejection && ready->preparation==p && ready->receipt.eye==eye,
            "the next acquisition consumes this eye");
        camera.update_target(target);
        auto& receipt=ready->receipt;
        receipt.queue=9;receipt.submit_sequence=i+1;receipt.swapchain=40;receipt.swapchain_generation=1;
        receipt.acquire_sequence=target.acquisition;receipt.image=41+eye;receipt.image_index=eye;
        receipt.width=receipt.height=side;receipt.format=target.format;
        receipt.image_generation=1;receipt.output_execution=i+1;
        receipt.stock_matrix_writer={9,i+1,1};receipt.stock_world_draw={9,i+1,2};
        r.stock_inspection_input(i!=0 && i!=39);
        f.read_value=uint8_t(32+i);
        const auto wait=h<VkSemaphore>(90+eye);
        const auto copy=r.queue_stock_eye_copy(game,h<VkImage>(receipt.image),1,&wait,receipt,false);
        require(copy.result==PrivateSceneCaptureResult::Captured,"capture one distinct source per acquisition");
        copy.presented(VK_SUCCESS);
        f.completed[h<VkFence>(130+eye)]=true;
        const auto completed=i/2-dropped;
        require(f.ends==completed,"never submit an incomplete pair");
        if(eye) {
            f.predicted=pose.display_time+55'000'000;
            OpenXRRuntimeTestHarness::finish_stock(r,false);
            require(f.ends==completed+1 && f.layer_count==1 && f.copied_eyes.size()==2*f.ends &&
                f.copied_eyes[2*completed]==31+i && f.copied_eyes[2*completed+1]==32+i && !f.game_cpu_waits,
                "the current pair reaches the mock runtime in order without a wait on the game thread");
        }
    }
    OpenXRRuntimeTestHarness::check_inspection_sweep(r,late_burst ? 3 : 0);
}

void native_late_monitor(bool cut,bool uploaded) {
    using namespace detroitvr;
    const auto old=stock_display_launch.exchange(StockDisplayLaunch::NativeHeadset);
    f={};f.strict_order=true;
    OpenXRRuntime r;OpenXRRuntimeTestHarness::setup(r);
    OpenXRRuntimeTestHarness::wmr_clock(r);
    StockAfrCamera camera;
    StockAfrCamera::Target target{h<VkQueue>(9),h<VkSwapchainKHR>(40),1,10,2,2,VK_FORMAT_B8G8R8A8_UNORM};
    for(unsigned i=0;i<2;++i) {
        OpenXRRuntimeTestHarness::stock_copies(r);
        camera.update_target(target);
        auto input=testfixtures::native_culling_fixture().input;
        input.source.frame_scope+=i;input.source.cpu_frame+=i;input.display.cpu_frame+=i;
        input.preparation+=i;
        input.history_reset_before=cut && i;
        auto frame=input.source;frame.camera=frame.camera_lifetime=0;
        CameraRenderPose pose{};
        require(!camera.begin(r,frame,pose) && OpenXRRuntimeTestHarness::service_stock_pose(r) &&
            camera.begin(r,frame,pose),"prime Native monitor sample");
        input.pose=std::make_shared<const CameraRenderPose>(pose);
        input.stock_render_view=camera.select(r,input.source,pose,input.renderer_sources[4],1.f,input.history_reset_before);
        const auto request=camera.claim(input);
        const auto applied=apply_native_eye_fixture(request,input);
        require(applied && camera.complete(request,*applied),"Native monitor placement");
        const auto p=applied->preparation();
        std::optional<CameraRenderLease> witness;
        if(!i || uploaded) require(camera.uploaded(stock_upload_fixture(p),{},{true,576,25407616},witness)==p,
            "Native monitor upload");
        ++target.acquisition;
        if(!i) {
            const auto good=camera.take(target,p.get());
            require(good && !good->rejection && good->receipt.camera_cut==1,"outgoing monitor frame");
            OpenXRRuntimeTestHarness::finish_stock(r,true);
            continue;
        }
        require(!camera.take(target,nullptr),"first WSI image cannot consume a deferred Native frame");
        camera.update_target(target);
        OpenXRRuntimeTestHarness::finish_stock(r,true);
        ++target.acquisition;
        auto late=camera.take(target,p.get());
        require(late && late->rejection && !std::strcmp(late->rejection,uploaded ? "expired-lease" : "native-upload") &&
            !late->receipt.stock_scene() && !late->preparation,"a missed Native acquisition cannot reach XR");
        camera.missed_eye(*late);
        bool draining{};
        require(!camera.spectator_cut(target) && camera.spectator_cut(target,&draining)==1 && draining,
            "only the desktop can hold the previous shot at acquire +2");
        auto other=target;++other.generation;
        require(!camera.spectator_cut(other,&draining),"never restore to another swapchain generation");
        auto later=target;++later.acquisition;
        require(!camera.spectator_cut(later,&draining),"a stale world candidate cannot cover a menu");
        camera.update_target(target);
        ++frame.cpu_frame;++frame.frame_scope;
        require(!camera.begin(r,frame,pose) && camera.spectator_cut(later,&draining)==1 && draining,
            "a continuing world candidate may keep the desktop stable during the drain");
        camera.panel_presented(later);
        require(camera.spectator_cut(target,&draining)==1+unsigned(cut) && !draining,
            "the first clean present retires the outgoing monitor shot");
        camera.retire_target(target.swapchain);
        require(!camera.spectator_cut(target,&draining),"retired monitor cannot survive a resize");
    }
    stock_display_launch.store(old);
}

void stock_publication_handoff() {
    using namespace detroitvr;
    f={};f.strict_order=true;OpenXRRuntime r;OpenXRRuntimeTestHarness::setup(r);
    OpenXRRuntimeTestHarness::stock_copies(r);
    StockAfrCamera camera;
    StockAfrCamera::Target target{h<VkQueue>(9),h<VkSwapchainKHR>(40),1,10,2,2,VK_FORMAT_B8G8R8A8_UNORM};
    camera.update_target(target);
    const auto conflict=std::make_shared<const uint64_t>(7);
    uint64_t pair{};
    for(unsigned eye=0;eye<2;++eye) {
        auto input=testfixtures::native_culling_fixture(eye).input;
        input.source.frame_scope+=eye;
        auto frame=input.source;frame.camera=frame.camera_lifetime=0;
        CameraRenderPose pose{};
        if(!eye) require(!camera.begin(r,frame,pose) && OpenXRRuntimeTestHarness::service_stock_pose(r),
            "worker has a fresh pose for the publication test");
        require(camera.begin(r,frame,pose),"reserve the adjacent engine tick");
        input.pose=std::make_shared<const CameraRenderPose>(pose);
        if(eye) input.renderer_sources[4][12]+=.02f;
        input.stock_render_view=camera.select(r,input.source,pose,input.renderer_sources[4],1.f);
        require(input.stock_render_view && input.stock_render_view->pair_origin.has_value()==bool(eye),
            "the left rig survives WSI retirement until the adjacent right selects it");
        const auto request=camera.claim(input);
        require(request.matches(input) && request.eye==eye,"claim the expected native eye");
        const auto applied=apply_native_eye_fixture(request,input);
        require(applied && camera.complete(request,*applied),"complete the native cull before publication");
        const auto p=applied->preparation();
        const auto table=stock_upload_fixture(p);
        StockViewportPublication publication{!eye,576,25407616};
        if(eye) publication.conflict=conflict;
        std::optional<CameraRenderLease> witness;
        StockHudLens lens{};lens.pair=99;
        const auto uploaded=camera.uploaded(table,{},publication,witness,&lens);
        if(eye) {
            require(!uploaded && !witness && !lens.pair && !camera.uploaded(table,{},{true,576,25407616},witness) && !witness,
                "a rejected publication cannot be made valid by a second callback");
        } else require(uploaded==p && witness && witness->current(),"only an accepted publication provides a witness");
        ++target.acquisition;
        const auto ready=camera.take(target,eye ? nullptr : p.get());
        if(!eye) {
            require(ready && !ready->rejection && ready->preparation==p && ready->receipt.pair,"valid left handoff");
            pair=ready->receipt.pair;
        } else {
            require(ready && ready->rejection && std::strcmp(ready->rejection,"viewport-image-overlap")==0 &&
                ready->right_image_conflict && !ready->preparation && ready->receipt.eye==1 &&
                ready->receipt.pair==pair && !ready->receipt.stock_scene(),
                "a conflicted right identifies the monitor restore, never an XR image");
            camera.missed_eye(*ready);
            bool draining=true;
            require(camera.spectator_cut(target,&draining) && !draining && !camera.panel_for(target),
                "late exact right must not strand the next pair or expose a modified panel");
            require(r.abandon_private_camera_frame(pose,frame.cpu_frame,true,true),"retire the incomplete pair");
            OpenXRRuntimeTestHarness::finish_stock(r,false);
            require(!f.acquisitions && !f.layer_count && f.ends==1,"no queued left, no early retry or partial submission");
        }
        camera.update_target(target);
    }
}

void stock_wake_handoff() {
    using namespace detroitvr;
    using namespace std::chrono;
    OpenXRRuntime::StockCopyWake wake;
    std::atomic<int> state{};
    OpenXRRuntime::StockCopySubmission submitted{PrivateSceneCaptureResult::Captured,{},&state,&wake};
    require(!wake.wait_until(steady_clock::now()),"worker starts with no pending signal");
    // Scan finished; both submit and present beat registration of the waiter.
    wake.notify_one();
    submitted.presented(VK_SUCCESS);
    require(wake.wait_until(steady_clock::now()) && state.load()==1,"retain a pre-sleep Present");
    require(!wake.wait_until(steady_clock::now()),"coalesce burst, do not spin on stale notifications");
    auto waiter=std::async(std::launch::async,[&] {
        return wake.wait_until(steady_clock::now()+seconds(1)) && state.load()==-1;
    });
    submitted.presented(VK_ERROR_OUT_OF_DATE_KHR);
    require(waiter.get(),"failed Present also wakes the worker");
}

void stock_rotated_window() {
    using namespace detroitvr;
    const auto xr=[](glm::quat q){return XrQuaternionf{q.x,q.y,q.z,q.w};};
    const auto quat=[](XrQuaternionf q){return glm::quat{q.w,q.x,q.y,q.z};};
    const auto head=glm::angleAxis(.74f,glm::vec3{0,1,0})*glm::angleAxis(-.35f,glm::vec3{1,0,0});
    const auto origin=glm::angleAxis(-.3f,glm::vec3{0,1,0});
    std::array<XrView,2> lenses{};
    for(unsigned eye=0;eye<2;++eye) {
        const auto pos=head*glm::vec3{eye ? .032f : -.032f,0,0};
        const auto lens=head*glm::angleAxis(eye ? -.048f : .048f,glm::vec3{0,1,0});
        lenses[eye]={XR_TYPE_VIEW};
        lenses[eye].pose={xr(eye ? -lens : lens),{pos.x+1,pos.y+2,pos.z}};
        lenses[eye].fov={eye ? -.78226f : -.858143f,eye ? .858143f : .78226f,.811794f,-.81283f};
    }
    CameraRenderPose raw;
    require(make_camera_render_pose(1,2,3,4,XR_VIEW_STATE_ORIENTATION_VALID_BIT|XR_VIEW_STATE_POSITION_VALID_BIT,
        lenses,{xr(origin),{1,2,0}},raw),"rotated WMR tracking fixture");
    {
        auto p=raw;
        p.relative_poses[0].position={.168f,0,0};
        p.relative_poses[1].position={.232f,0,0};
        const auto before=p;
        require(!calibrate_stock_pair(p,{6}) && same_camera_render_pose(p,before),"invalid scale has no effect");
        require(calibrate_stock_pair(p,{5,-5,2,3}) &&
            std::abs(p.relative_poses[0].position.x-.0544f)<.00001f &&
            std::abs(p.relative_poses[1].position.x-.1056f)<.00001f &&
            std::abs(p.relative_poses[0].position.y-.02f)<.00001f &&
            std::abs(p.relative_poses[1].position.z+.03f)<.00001f &&
            !calibrate_stock_pair(p,{5,-5,2,3}),"midpoint travel separate from IPD and single calibration per lease");
        p.relative_poses=before.relative_poses;
        require(!same_camera_render_pose(p,before),"same calibration required for both receipts");
        p.calibration={};
        require(same_camera_render_pose(p,before),"physical poses and asymmetry never change");
        auto rig=before;
        StockCameraTuning tuning{};
        tuning.lateral=-10;tuning.dolly=3;tuning.yaw=4;tuning.hud_depth=5;
        const auto q=glm::angleAxis(.6f,glm::vec3(0,1,0));
        for(auto& eye:rig.relative_poses) eye.orientation=xr(q);
        require(calibrate_stock_pair(rig,tuning),"rig offset");
        const auto a=rig.relative_poses[0],b=rig.relative_poses[1];
        require(std::abs(std::hypot(a.position.x-b.position.x,a.position.z-b.position.z)-.064f)<1.e-5f &&
            std::abs((a.position.x+b.position.x)*.5f-.1f)<1.e-5f &&
            std::abs((a.position.z+b.position.z)*.5f+.3f)<1.e-5f && a.orientation.y>q.y &&
            tuning.reading_distance()==3.f,"yaw assist rotates the pair, not IPD or midpoint");
        for(int guard=1;guard<=2;++guard) {
            auto shot=before;
            auto bounded=tuning;
            bounded.guard=int8_t(guard);
            bounded.height=6;
            for(auto& eye:shot.relative_poses) eye.orientation=xr(q);
            require(calibrate_stock_pair(shot,bounded),"tight shot with custom rig");
            const auto l=shot.relative_poses[0],r=shot.relative_poses[1];
            const float distance=glm::length(glm::vec3{l.position.x+r.position.x,
                l.position.y+r.position.y,l.position.z+r.position.z})*.5f;
            require((guard==2 ? distance<1.e-6f : distance<.060001f && distance>.05f) &&
                std::abs(std::hypot(l.position.x-r.position.x,l.position.z-r.position.z)-.064f)<1.e-5f &&
                l.orientation.y==a.orientation.y && r.orientation.y==b.orientation.y,
                "bound the midpoint including offsets, preserve both orientations and stereo separation");
        }
        auto lean=before;
        lean.relative_poses[0].position.x=-.012f;
        lean.relative_poses[1].position.x=.052f;
        StockCameraTuning guard;
        guard.guard=1;
        require(calibrate_stock_pair(lean,guard) && lean.relative_poses[0].position.x==-.012f &&
            lean.relative_poses[1].position.x==.052f,"small natural leans remain unaltered");
    }
    constexpr VkRect2D viewport{{},{1920,1080}};
    constexpr VkViewport original{0,0,1920,1080,0,1};
    // Detroit stores the bottom line near row 97 of the 1080p graded
    // attachment. Verify the final display sample rather than the viewport.
    const auto display_y=[](const VkViewport& rect,float stored) {
        return 1.f-(rect.y+rect.height*stored)/1080.f;
    };
    require(stock_hud_kind(0x684ded5403a9d805ULL,0x50f4277d81062b5aULL)==StockHudKind::Strip &&
        stock_hud_kind(0xc548fb16ffcad58bULL,0x7e80b2ba18f48b3aULL)==StockHudKind::Screen &&
        stock_hud_kind(0xc548fb16ffcad58bULL,0x50f4277d81062b5aULL)==StockHudKind::None,
        "match complete screen programs, not a shared shader stage");
    {
        // WMR Zen Garden: raw 68 mm IPD, asymmetric lens centres, both eyes
        // seeing the same marker input. Compare rays, not viewport pixels.
        auto wmr=raw;
        wmr.views[0].fov={-.858143f,.78226f,.811794f,-.81283f};
        wmr.views[1].fov={-.78205f,.861411f,.815369f,-.808761f};
        for(unsigned i=0;i<2;++i)
            wmr.views[i].pose={{0,0,0,1},{i ? .034f : -.034f,0,0}};
        StockHudTuning settings{};
        settings.shared_markers=1;settings.marker_zoom=2;
        const auto a=stock_hud_lens(wmr,81,0,settings),b=stock_hud_lens(wmr,81,1,settings);
        const auto left=stock_hud_draw(a,StockHudKind::Marker,viewport,original,viewport);
        const auto right=stock_hud_draw(b,StockHudKind::Marker,viewport,original,viewport);
        require(left && right && left->eye==0 && right->eye==1,"adjust both marker viewports");
        for(float pos:{.27f,.50f,.68f}) {
            auto ray=[&](const auto& lens,const auto& v) {
                const auto& view=wmr.views[lens.eye];
                const float x=(v.x+pos*v.width)/original.width;
                const float y=1-(v.y+pos*v.height)/original.height;
                return glm::vec2{view.pose.position.x+2*(std::tan(view.fov.angleLeft)+x*lens.span_x),
                    2*(std::tan(view.fov.angleUp)-y*lens.span_y)};
            };
            require(glm::length(ray(a,left->adjusted)-ray(b,right->adjusted))<.00001f,
                "shared marker edges coincide at the reading plane even off centre");
        }
        settings.shared_markers=0;
        for(unsigned i=0;i<2;++i) {
            const auto lens=stock_hud_lens(wmr,82,i,settings);
            const auto plain=stock_hud_lens(wmr,82,i);
            const auto zoomed=stock_marker_viewport(lens,original,false);
            require(std::abs(zoomed.width-1.4f*original.width)<.001f &&
                std::abs(zoomed.x+lens.axis_x*(zoomed.width-original.width))<.001f &&
                std::abs(zoomed.y+(1-lens.axis_y)*(zoomed.height-original.height))<.001f &&
                std::abs(lens.axis_x*lens.span_x+std::tan(wmr.views[i].fov.angleLeft))<.00001f,
                "separate-eye marker zoom keeps distant parallel rays parallel");
            for(auto kind:{StockHudKind::Screen,StockHudKind::Strip}) {
                const auto p=stock_hud_draw(plain,kind,viewport,original,viewport);
                const auto q=stock_hud_draw(lens,kind,viewport,original,viewport);
                require(p && q && p->adjusted.x==q->adjusted.x && p->adjusted.y==q->adjusted.y &&
                    p->adjusted.width==q->adjusted.width && p->adjusted.height==q->adjusted.height,
                    "prompt size never moves the hints or subtitle strip");
            }
        }
    }
    for(unsigned eye=0;eye<2;++eye) {
        const auto lens=stock_hud_lens(raw,73,eye);
        const auto strip=stock_hud_draw(lens,StockHudKind::Strip,viewport,original,viewport);
        const auto hud=stock_hud_draw(lens,StockHudKind::Screen,viewport,original,viewport);
        const auto raised=stock_hud_lens(raw,73,eye,{0,0,3,2});
        const auto raised_hud=stock_hud_draw(raised,StockHudKind::Screen,viewport,original,viewport);
        const auto depth_marker=stock_hud_draw(raised,StockHudKind::Marker,viewport,original,viewport);
        require(hud && raised_hud && raised_hud->adjusted.y>hud->adjusted.y &&
            depth_marker && (eye ? depth_marker->adjusted.x>0 : depth_marker->adjusted.x<0) &&
            !stock_hud_draw(lens,StockHudKind::Marker,viewport,original,viewport),
            "projected depth relief is independent of hint placement and off by default");
        const VkRect2D text_band{{0,53},{1920,99}};
        const auto band=stock_hud_draw(lens,StockHudKind::Strip,viewport,original,text_band);
        require(band && band->subtitle_band() && strip && !strip->subtitle_band(),
                "only a bounded text scissor can gate contrast");
        require(strip && !strip->clip && band && band->clip && band->adjusted.y==strip->adjusted.y &&
            band->clip->original.offset.y==53 && band->clip->original.extent.height==99 &&
            band->clip->adjusted.offset.y<=band->adjusted.y+band->adjusted.height*53.f/1080 &&
            band->clip->adjusted.offset.y+band->clip->adjusted.extent.height>=band->adjusted.y+band->adjusted.height*152.f/1080 &&
            !stock_hud_draw(lens,StockHudKind::Screen,viewport,original,text_band) &&
            !stock_hud_draw(lens,StockHudKind::Strip,viewport,original,{{0,0},{1920,0}}) &&
            !stock_hud_draw(lens,StockHudKind::Strip,viewport,original,{{0,180},{1920,120}}),
            "only a verified full-width subtitle band follows the lifted viewport, with reversible bounds");
        require(strip && hud && lens.pair==73 && lens.eye==eye && strip->original.width==1920 &&
            ((lens.center_x>.5f)==(eye==0)),"full-lens stereo aware HUD centering");
        const auto inset=stock_hud_lens(raw,73,eye,{0,0,0,0,3,0});
        const auto inset_hud=stock_hud_draw(inset,StockHudKind::Screen,viewport,original,viewport);
        const auto unchanged=stock_hud_draw(inset,StockHudKind::Strip,viewport,original,viewport);
        const auto fitted=stock_hud_lens(raw,73,eye,{0,0,0,0,0,3});
        const auto narrow=stock_hud_draw(fitted,StockHudKind::Strip,viewport,original,text_band);
        require(inset_hud && unchanged && narrow && narrow->clip && inset_hud->adjusted.width<hud->adjusted.width &&
            unchanged->adjusted.width==strip->adjusted.width && narrow->adjusted.width<strip->adjusted.width,
            "HUD inset and subtitle inset are independent and preserve the clipped band");
        const float baseline=display_y(strip->adjusted,98.f/1080);
        const auto& v=hud->adjusted;
        require(baseline>.57f && baseline<.63f && v.x>120 && v.x+v.width<1800 &&
            display_y(v,1.f)>.18f && display_y(v,0.f)<.79f && display_y(v,.5f)<.5f,
            "raise captured hallway subtitle and protect the date and hints");
        for(const auto tuning:{StockHudTuning{-3,-2},StockHudTuning{3,2}}) {
            const auto adjusted=stock_hud_lens(raw,73,eye,tuning);
            const auto text=stock_hud_draw(adjusted,StockHudKind::Strip,viewport,original,viewport);
            const auto hints=stock_hud_draw(adjusted,StockHudKind::Screen,viewport,original,viewport);
            require(text && hints && text->adjusted.width==strip->adjusted.width &&
                (display_y(text->adjusted,.123f)-display_y(strip->adjusted,.123f))*tuning.subtitle_lift<0 &&
                (hints->adjusted.width-v.width)*tuning.hud_scale>0,
                "both WMR eyes fit at adjustment extremes without rescaling subtitles");
        }
        require(!stock_hud_draw(stock_hud_lens(raw,73,eye,{4,0}),StockHudKind::Strip,viewport,original,viewport) &&
            !stock_hud_draw(stock_hud_lens(raw,73,eye,{0,-3}),StockHudKind::Screen,viewport,original,viewport),
            "ignore out-of-bounds HUD tuning");
        require(!stock_hud_draw(lens,StockHudKind::None,viewport,original,viewport) &&
            !stock_hud_draw(lens,StockHudKind::Strip,viewport,original,{{},{1412,45}}) &&
            !stock_hud_draw({},StockHudKind::Screen,viewport,original,viewport) &&
            !stock_hud_draw(lens,StockHudKind::Screen,viewport,{0,0,1024,1024,0,1},viewport),
            "leave unknown, clipped, unauthenticated and non-screen draws alone");
    }
    CameraRenderPose sim{};
    auto sim_views=lenses;
    for(unsigned eye=0;eye<2;++eye) {
        sim_views[eye].pose={{0,0,0,1},{eye ? .032f : -.032f,1.7f,0}};
        sim_views[eye].fov={eye ? -.69813168f : -.94247776f,eye ? .94247776f : .69813168f,.76759577f,-.94719017f};
    }
    require(make_camera_render_pose(1,2,3,4,XR_VIEW_STATE_ORIENTATION_VALID_BIT|XR_VIEW_STATE_POSITION_VALID_BIT,
        sim_views,{{0,0,0,1},{0,1.7f,0}},sim),"Partners simulator lenses");
    for(unsigned eye=0;eye<2;++eye) {
        const auto strip=stock_hud_draw(stock_hud_lens(sim,338,eye),StockHudKind::Strip,viewport,original,viewport);
        require(strip && std::abs(display_y(strip->adjusted,.123f)*924-440.f)<2,
            "Partners: subtitle in both final eye images must move up from row 751 of 924");
    }
    auto narrow=raw;
    narrow.views[0].fov.angleRight=.63f;
    const auto a=stock_hud_lens(narrow,12,0),b=stock_hud_lens(narrow,12,1);
    require(a.pair && b.pair && a.fit==b.fit && a.fit<1 &&
        stock_hud_draw(a,StockHudKind::Strip,viewport,original,viewport) &&
        stock_hud_draw(b,StockHudKind::Strip,viewport,original,viewport),"fit both eyes together on narrower lenses");
    for(const auto mode:{StockHudWindow::Fitted,StockHudWindow::Wide}) {
        auto render=raw;
        require(fit_stock_dialogue(render,mode),"asymmetric rotated lens fit");
        // Compare actual image coordinates on the reading plane, not just
        // the requested field of view. Increasing lift alone clips the hint.
        const auto anchor=[&](unsigned eye,float u,float v) {
            const auto& f=render.views[eye].fov;
            const float x=(1-u)*std::tan(f.angleLeft)+u*std::tan(f.angleRight);
            const float y=(1-v)*std::tan(f.angleUp)+v*std::tan(f.angleDown);
            const auto& p=render.views[eye].pose;
            const auto relative=glm::vec3{p.position.x-1,p.position.y-2,p.position.z};
            return glm::conjugate(head)*(relative+quat(p.orientation)*glm::vec3{2*x,2*y,-2});
        };
        const auto hint=anchor(0,.97f,.05f),subtitle=anchor(0,.5f,.93f);
        require(glm::length(hint-anchor(1,.97f,.05f))<1e-5f &&
            glm::length(subtitle-anchor(1,.5f,.93f))<1e-5f,"both eyes agree on HUD anchors");
        const float half=2*std::min(.70f,std::tan(std::atan(.78f*std::tan(.78226f))-.048f)-.016f);
        const float old_half=half*(mode==StockHudWindow::Fitted ? .78f : 1.f);
        const float old_center=half*(mode==StockHudWindow::Fitted ? .16f : .20f);
        require(hint.x>0 && hint.x<.94f*old_half && hint.y<(old_center+.90f*old_half)*9/16 &&
            subtitle.y>(old_center-.86f*old_half+.08f*half)*9/16,
            "upper-right hint moves in and down while bottom subtitle moves up in both modes");
        for(unsigned i=0;i<2;++i) {
            const auto& view=render.views[i];
            const auto virtual_head=quat(view.pose.orientation);
            const auto tilt=glm::conjugate(head)*virtual_head;
            require(std::abs(tilt.y)+std::abs(tilt.z)<1e-5f && tilt.x*tilt.w>0 &&
                std::abs(glm::dot(origin*quat(render.relative_poses[i].orientation),virtual_head))>.999999f &&
                !std::memcmp(&view.pose.position,&lenses[i].pose.position,sizeof(XrVector3f)) &&
                !std::memcmp(&render.relative_poses[i].position,&raw.relative_poses[i].position,sizeof(XrVector3f)),
                "recentered native and submitted views agree and retain physical eye positions");
            const auto& fov=lenses[i].fov;
            for(float x:{view.fov.angleLeft,view.fov.angleRight}) for(float y:{view.fov.angleDown,view.fov.angleUp}) {
                const auto ray=glm::conjugate(quat(lenses[i].pose.orientation))*virtual_head*
                    glm::vec3{std::tan(x),std::tan(y),-1};
                require(ray.z<0 && ray.x/-ray.z>=.78f*std::tan(fov.angleLeft)-1e-5f &&
                    ray.x/-ray.z<=.78f*std::tan(fov.angleRight)+1e-5f &&
                    ray.y/-ray.z>=.78f*std::tan(fov.angleDown)-1e-5f &&
                    ray.y/-ray.z<=.78f*std::tan(fov.angleUp)+1e-5f,
                    "prompt and subtitle corners remain inside the original binocular safety margin");
            }
        }
    }
}

void stock_camera_transition(detroitvr::StockFraming framing,bool paced=false) {
    using namespace detroitvr;
    f={};f.strict_order=true;OpenXRRuntime r;OpenXRRuntimeTestHarness::setup(r);
    f.ipd=.064f;
    if(paced) {
        OpenXRRuntimeTestHarness::wmr_clock(r);
        f.canted=true;
    }
    const bool dialogue=framing==StockFraming::Fitted;
    if(framing!=StockFraming::Full)
        require(r.cycle_stock_framing(!dialogue)==framing,"explicit reading mode before native placement");
    OpenXRRuntimeTestHarness::stock_copies(r);
    StockAfrCamera camera;
    StockAfrCamera::Target target{h<VkQueue>(9),h<VkSwapchainKHR>(40),1,10,2,2,VK_FORMAT_B8G8R8A8_UNORM};
    camera.update_target(target);
    require(camera.panel_for(target)==false,"flat startup is a clean panel");
    auto input=testfixtures::native_culling_fixture().input;
    auto frame=input.source;frame.camera=frame.camera_lifetime=0;
    CameraRenderPose pose{};
    require(!camera.begin(r,frame,pose) && OpenXRRuntimeTestHarness::service_stock_pose(r) &&
        camera.begin(r,frame,pose),"stock controller uses the worker sample");
    input.pose=std::make_shared<const CameraRenderPose>(pose);
    input.stock_render_view=camera.select(r,input.source,pose,input.renderer_sources[4],1.f);
    require(input.stock_render_view.has_value(),"tracked native primary camera");
    const auto request=camera.claim(input);
    require(request.matches(input) && request.stock_bank && request.eye==0 &&
        request.stock_bank->before[4]==input.stock_render_view->applied &&
        request.stock_bank->after[0]==request.plan->family()->eyes[0].unjittered_projection &&
        request.stock_bank->after[0]!=input.renderer_sources[0] &&
        request.plan->rendered_fovs()[0].angleLeft==pose.views[0].fov.angleLeft,
        "stock applies the XR lens, not the original cinematic rectangle");
    if(framing==StockFraming::Full) {
        for(unsigned i=0;i<2;++i) {
            const auto& lens=request.plan->rendered_fovs()[i];
            const auto& p=request.plan->family()->eyes[i].unjittered_projection;
            // Rays at the four physical lens limits must land on the actual clip edges.
            const auto edge=[&](int axis,float angle,float side) {
                const auto clip=p[5*axis]*std::tan(angle)+p[8+axis]*p[11];
                return std::abs(clip-side*std::copysign(1.f,p[5*axis]))<1e-5f;
            };
            require(matches_runtime_fov(lens,i) && edge(0,lens.angleLeft,-1) && edge(0,lens.angleRight,1) &&
                edge(1,lens.angleDown,-1) && edge(1,lens.angleUp,1),
                "default full runtime FOV reaches both native projection matrices without F8");
        }
    } else if(paced) {
        const float radius=std::tan(std::atan(.78f*std::tan(.78226f))-.048f)-f.ipd/4;
        for(unsigned i=0;i<2;++i) {
            const auto& lens=request.plan->rendered_fovs()[i];
            const auto& q=pose.views[i].pose.orientation;
            const auto tilt=2*std::atan2(q.x,q.w);
            require(std::abs(lens.angleUp+lens.angleDown)<1e-5f &&
                std::abs(std::tan(lens.angleDown+tilt)+radius*9/16*(dialogue ? .51f : .68f))<1e-5f,
                "raised subtitle boundary reaches both native eye plans on canted optics");
        }
    } else if(dialogue) require(std::abs(std::tan(request.plan->rendered_fovs()[0].angleLeft)+.684f)<1e-5f,
        "the requested fitted lens reaches the native culling plan");
    require(apply_native_eye_fixture(request,input).has_value(),"stock worker transition checks");
    target.acquisition=11;
    require(camera.spectator_cut(target)!=0,"current world has a spectator cut");
    require(!camera.take(target,nullptr),"previous desktop present cannot consume an unsubmitted eye");
    require(camera.cancel(frame,pose) && r.abandon_private_camera_frame(pose,frame.cpu_frame,true),
        "an interrupted native eye does not reach OpenXR");
    require(!camera.spectator_cut(target),"never conceal recovery with an abandoned spectator image");
    auto stale=input;++stale.preparation;
    require(!request.matches(input) && request.may_observe_late(input,0) && !request.may_observe_late(input,1) &&
        !request.may_observe_late(stale,0),"stock drain can inspect the exact placement after expiry but cannot submit it");
    OpenXRRuntimeTestHarness::finish_stock(r,false);
    for(uint64_t n=10;n<=12;++n) {
        target.acquisition=n;
        require(!camera.panel_for(target).has_value(),"no partially modified desktop frame as a panel");
    }
    target.acquisition=13;
    require(camera.panel_for(target)==true,"first clean frame is marked recovery");
    camera.panel_presented(target);
    target.acquisition=14;
    require(camera.panel_for(target)==false,"return to ordinary panel after world activity stops");
    OpenXRRuntimeTestHarness::stock_copies(r);
    camera.update_target(target);
    ++frame.cpu_frame;++frame.frame_scope;
    f.predicted+=11'000'000;
    require(!camera.begin(r,frame,pose) && OpenXRRuntimeTestHarness::service_stock_pose(r) &&
        camera.begin(r,frame,pose),"rearm after a clean panel");
    input.source.frame_scope=frame.frame_scope;input.source.cpu_frame=frame.cpu_frame;
    require(camera.select(r,input.source,pose,input.renderer_sources[4],1.f).has_value(),"eye before resize");
    camera.retire_target(target.swapchain);
    require(r.abandon_private_camera_frame(pose,frame.cpu_frame,true),"retire old XR schedule");
    OpenXRRuntimeTestHarness::finish_stock(r,false);
    OpenXRRuntimeTestHarness::stock_copies(r);
    ++target.generation;target.acquisition=1;target.height=3;
    camera.update_target(target);
    ++frame.cpu_frame;++frame.frame_scope;
    f.predicted+=11'000'000;
    require(!camera.begin(r,frame,pose) && OpenXRRuntimeTestHarness::service_stock_pose(r) &&
        camera.begin(r,frame,pose),"retired target cannot strand the next swapchain in panel drain");
    require(camera.cancel(frame,pose) && r.abandon_private_camera_frame(pose,frame.cpu_frame),"release post-resize request");
}

void stock_display_panels() {
    using namespace detroitvr;
    for(unsigned scenario{};scenario<5;++scenario) {
        f={};f.strict_order=true;OpenXRRuntime r;OpenXRRuntimeTestHarness::setup(r);
        const auto game=OpenXRRuntimeTestHarness::stock_copies(r);
        OpenXRRuntimeTestHarness::stock_panel(r);
        const auto wait=h<VkSemaphore>(90);
        const auto panel=[&](uint32_t index,uint64_t acquisition) {
            return r.queue_stock_panel_copy(game,{h<VkSwapchainKHR>(40),1,acquisition,index,h<VkImage>(41+index),
                {2,2},VK_FORMAT_B8G8R8A8_UNORM},1,&wait,scenario==3);
        };
        CameraRenderPose pose;
        if(scenario==4) OpenXRRuntimeTestHarness::wmr_clock(r);
        if(scenario>=3) {
            require(!r.begin_stock_camera_frame({101,2,1,55,1},pose) &&
                OpenXRRuntimeTestHarness::service_stock_pose(r),"unclaimed pose before recovery");
        }
        const auto first=panel(1,1);
        require(first.result==PrivateSceneCaptureResult::Captured && first.present_ready==h<VkSemaphore>(141) &&
            panel(1,1).result==PrivateSceneCaptureResult::RejectedBeforeSubmit &&
            !f.ends && !f.game_cpu_waits && f.game_submits==1,"panel uses the selected WSI image once, no Present-thread wait");
        first.presented(scenario==1 ? VK_ERROR_OUT_OF_DATE_KHR : VK_SUCCESS);
        f.completed[h<VkFence>(131)]=true;
        if(scenario==2) {
            const auto newer=panel(0,2);
            require(newer.result==PrivateSceneCaptureResult::Captured,"second panel queued before first fence poll");
            newer.presented(VK_SUBOPTIMAL_KHR);f.completed[h<VkFence>(130)]=true;
        }
        auto& pixels=f.stock_readback[scenario==2 ? 0 : 1];
        pixels[0]=1;pixels[1]=2;pixels[2]=3;pixels[3]=0;
        OpenXRRuntimeTestHarness::finish_stock(r,scenario==3);
        if(scenario==1) require(!f.ends && !f.xr_submits,"failed desktop present never publishes a panel");
        else require(f.ends==1 && f.waits==1 && f.begins==1 && f.layer_count==1 &&
            f.submitted_quad.space==h<XrSpace>(3) && !f.submitted_quad.layerFlags && f.upload[0]==3 &&
            f.upload[1]==2 && f.upload[2]==1 && !f.upload[3] && f.releases==1 && !f.game_cpu_waits,
            "newest complete BGRA picture reaches the opaque LOCAL panel, even during pose expiry");
        if(scenario==4) {
            OpenXRRuntimeTestHarness::stock_copies(r);
            require(!r.begin_stock_camera_frame({101,2,2,55,2},pose) &&
                OpenXRRuntimeTestHarness::service_stock_pose(r) &&
                r.begin_stock_camera_frame({101,2,3,55,3},pose) && f.waits==1 && f.ends==1 &&
                r.abandon_private_camera_frame(pose,3) && f.ends==1,
                "a speculative WMR render cannot delay pause or leave an empty Begin after resume");
        }
    }
}

void ui_and_coordinator() {
    using namespace detroitvr;
    f={};f.strict_order=true;f.locate_offset=10;
    OpenXRRuntime r;OpenXRRuntimeTestHarness::setup(r);OpenXRRuntimeTestHarness::completed_ui(r);
    StereoFrameCoordinator coordinator;coordinator.configure(StereoMethod::SameState);
    const auto wait=h<VkSemaphore>(99);
    auto outcome=coordinator.present(r,{},h<VkImage>(41),{&wait,1});
    require(!outcome.hmd_submitted && outcome.waits==PrivatePresentWaits::Untouched && !f.game_submits &&
        f.layer_count==1 && f.submitted_quad.space==h<XrSpace>(3) && coordinator.status().ui_submitted &&
        coordinator.status().blocker==StereoFrameCoordinator::Blocker::NativeAdmission,
        "unavailable stereo presents UI only, never copies the world or consumes application waits");
    const auto anchor=f.submitted_quad.pose;const auto size=f.submitted_quad.size;
    require(anchor.position.x>10 && anchor.position.y==3 && anchor.position.z==-2 && size.width>0,
        "menu anchors in front of the actual seated reference rather than the LOCAL origin");
    f.locate_offset=20;f.predicted+=11'000'000;
    outcome=coordinator.present(r,{},h<VkImage>(41),{&wait,1});
    require(f.submitted_quad.pose.position.x==anchor.position.x && f.submitted_quad.size.width==size.width &&
        f.submitted_quad.size.height==size.height && !f.game_submits && f.waits==2 && f.ends==2,
        "LOCAL quad stays fixed when the head moves and does not resize from the new gaze");
    f.space_change=true;f.predicted+=11'000'000;
    coordinator.present(r,{},h<VkImage>(41),{});
    require(f.submitted_quad.pose.position.x>20,"reference-space change creates a fresh coherent UI anchor");
    r.clear_ui_overlay();f.predicted+=11'000'000;
    coordinator.present(r,{},h<VkImage>(41),{});
    require(!f.layer_count && !f.acquisitions && !f.game_submits && !coordinator.status().projection_submitted,
        "missing UI cannot become a black quad or a mono gameplay fallback");
    OpenXRRuntimeTestHarness::ui_sequence_tests(r);
}
}

static void display_repeat_contract() {
    using Repeat=detroitvr::StockDisplayRepeat;
    using Sample=detroitvr::StockPairedViewport;
    Sample recorder;
    Sample::Key l{12,360,1,{1,2,3,4,12}},r{12,360,1,{1,2,4,4,13}};
    Sample::Packed leftRows{},rightRows{},out{};
    leftRows.fill(std::byte{1});
    rightRows.fill(std::byte{2});
    recorder.observe(0,l,leftRows);
    recorder.observe(1,r,rightRows);
    require(!recorder.take(l,r,out),"no shared reset word for dissimilar history");
    rightRows[384]=rightRows[784]=std::byte{1};
    recorder.observe(0,l,leftRows);
    recorder.observe(1,r,rightRows);
    auto other=r;
    ++other.frame.scope;
    require(!recorder.take(l,other,out) && recorder.take(l,r,out) && !recorder.take(l,r,out),
        "one viewport publication per exact pair");
    for(size_t i=0;i<out.size();++i) {
        const auto j=i%400;
        const auto expected=j>=384 ? unsigned(j==384) : unsigned(1+j%128/64);
        require(std::to_integer<unsigned>(out[i])==expected,"packed current, previous and view; zeroed padding");
    }
    {
        detroitvr::StockSingleViewport single;
        detroitvr::stereo::PrivateCameraFamily family{};
        for(unsigned i=0;i<2;++i) {
            auto& e=family.eyes[i];
            e.view[12]=i ? .032f : -.032f;
            e.view_projection[12]=i ? .1f : -.1f;
            e.unjittered_view_projection[12]=i ? .11f : -.11f;
        }
        Sample::Packed upload{},expected{};
        for(size_t off:{0,400}) for(unsigned i=0;i<2;++i) {
            const auto& e=family.eyes[i];
            const auto& vp=off ? e.unjittered_view_projection : e.view_projection;
            for(size_t where:{0,128,256}) {
                const auto& value=where==256 ? e.view : vp;
                std::memcpy(expected.data()+off+where+i*64,value.data(),64);
                if(!i) std::memcpy(upload.data()+off+where,value.data(),64);
            }
        }
        auto prior=l;
        --prior.schedule;--prior.pair;--prior.frame.scope;prior.frame.engine_frame-=2;
        require(single.publish(prior,family,true,upload),"seed single-tick history");
        family.eyes[1].view_projection[12]=.3f;
        std::memcpy(expected.data()+64,family.eyes[1].view_projection.data(),64);
        require(single.publish(l,family,false,upload),"single-tick publication");
        const auto before=single.find(l.frame);
        require(before && before->continued && before->rows==expected && !single.find(r.frame),
            "right eye and right history are available before second renderer tick");
        require(!single.check(r,expected) && single.check(l,expected)==true && !single.check(l,expected),
            "only the exact schedule can consume paired check");
        ++l.cut;
        require(single.publish(l,family,false,upload) && !single.find(l.frame)->continued &&
            single.check(l,expected)==false,"cut cannot inherit prior right VP");
        std::fill_n(upload.data()+385,15,std::byte{0xa5});
        std::fill_n(upload.data()+785,15,std::byte{0x7c});
        upload[784]=std::byte{1};
        require(single.publish(l,family,true,upload),"CPU viewport padding is not a camera reset");
        const auto padded=single.find(l.frame);
        require(padded && padded->rows[384]==std::byte{} && padded->rows[784]==std::byte{1},
            "camera shift byte is independent per row");
        for(size_t i=1;i<16;++i)
            require(padded->rows[384+i]==std::byte{} && padded->rows[784+i]==std::byte{},
                "private B28 must not copy CPU viewport padding");
        upload[384]=std::byte{2};
        require(!single.publish(l,family,false,upload) && !single.find(l.frame),"corrupt viewport word");
        const char* reason{};
        require(!single.check(l,expected,&reason) && reason && std::string_view(reason)=="reset-byte",
            "invalid retry reports its own reason instead of retaining prior success");
        --l.cut;
    }
    auto input=detroitvr::testfixtures::native_culling_fixture().input;
    const auto view=input.renderer_sources[4];
    auto right=input.source;
    ++right.frame_scope;
    ++right.cpu_frame;
    Repeat left{input.source,22,4,view};
    {
        Repeat::Scope scope(left);
        require(Repeat::current==&left,"second view borrows the enclosing render only");
        require(left.accept(right,22,view) && !left.accept(right,22,view),"one right per display batch");
    }
    require(!Repeat::current,"no scope survives into the next gameplay call");
    for(unsigned i{};i<7;++i) {
        Repeat pair{input.source,22,4,view};
        auto candidate=right;
        auto matrix=view;
        if(i==0) ++candidate.cpu_frame;
        if(i==1) ++candidate.camera_lifetime;
        if(i==2) ++candidate.backend;
        if(i==3) ++candidate.allocation;
        if(i==4) candidate.frame_scope=input.source.frame_scope;
        if(i==5) matrix[12]+=0.001f;
        require(!pair.accept(candidate,i==6 ? 21 : 22,matrix),"no foreign or moved second view");
    }
}

int main() {
    motion_session_tests();
    display_repeat_contract();
    {
        using Monitor=detroitvr::StockEyeContinuity;
        {
            Monitor test;
            Monitor::Stats samples;
            Monitor::Grid dim{},brighter{};
            dim.fill(std::byte{40});brighter.fill(std::byte{55});
            for(unsigned n{};n<4;++n)
                test.observe({1,n+1,1920,1080,960,1080,0,0,1},n%2 ? brighter : dim,dim,samples);
            require(samples.oscillating_left==1 && !samples.oscillating_right,
                "detect native lighting alternation at one frame per pair");
            test.observe({1,6,1920,1080,960,1080,0,0,1},dim,dim,samples);
            require(samples.triples==2,"do not correlate lighting across skipped frames");
            Monitor::Stats stats;
            Monitor::Frame pair{2,7,2560,1440,1280,1440,0,0,1};
            pair.lighting={true,true,false,true,false};
            test.observe(pair,brighter,dim,stats);
            pair.tick++;
            pair.lighting={true,false,true,false,true};
            test.observe(pair,dim,dim,stats);
            pair.tick++;
            pair.lighting={};
            test.observe(pair,dim,brighter,stats);
            require(stats.exposure_split==2 && stats.multiple_ibl==2 && stats.distinct_ibl==1 &&
                stats.unknown_ibl==1 && stats.clipped_ibl==1 && stats.unverified_ibl==1 &&
                stats.split_multiple_ibl==1 && stats.split_clipped_ibl==1,
                "attribute exposure differences to the exact submitted pair, not the last light pass");
        }
        {
            Monitor::Grid blue{};
            for(size_t i=0;i<blue.size();i+=4) blue[i]=std::byte{82};
            require(Monitor::blue_bias(blue,true)==82 && Monitor::blue_bias(blue,false)==-82,
                "inspection tint diagnostics respect source channel order");
        }
        {
            Monitor test;
            Monitor::Stats samples;
            Monitor::Grid dim{},brighter{};
            dim.fill(std::byte{40});brighter.fill(std::byte{55});
            for(unsigned n=0;n<7;++n)
                test.observe({n<4 ? 1u : 2u,n*2+1,1920,1080,1920,1080},n%2 ? brighter : dim,dim,samples);
            require(!samples.left && samples.oscillating_left==1 && !samples.oscillating_right &&
                !samples.oscillating_both && samples.exposure_split==3,
                "count low-amplitude alternating tiles across adjacent pairs but never across shots");
        }
        Monitor::Grid normal{},pulse{};
        normal.fill(std::byte{20});
        pulse.fill(std::byte{100});
        Monitor audit;
        Monitor::Stats stats;
        Monitor::Frame frame{1,1,1920,1080,1920,1080};
        const auto feed=[&](const auto& l,const auto& r) {
            audit.observe(frame,l,r,stats);
            frame.tick+=2;
        };
        feed(normal,normal);feed(pulse,normal);feed(normal,normal);
        require(stats.triples==1 && stats.left==1 && !stats.right && !stats.both && stats.max_delta==80,
            "an isolated same-eye brightness reversal is not a stereo disparity");
        ++frame.cut;
        feed(pulse,pulse);feed(normal,normal);feed(pulse,pulse);
        require(stats.triples==2 && stats.both==1,"reset at cut and count shared lighting separately");
        frame.tick+=2;
        feed(normal,normal);feed(normal,pulse);
        frame.crop_w-=2;
        feed(normal,normal);
        require(stats.triples==2 && stats.crop_changes==1 && !stats.right,
            "no brightness comparison across lost ticks or moving lens borders");
    }
    timestamp_slot_tests();
    native_recorder_reservation();
    scheduled_stock_pair();
    using namespace detroitvr;
    {OpenXRRuntime r;OpenXRRuntimeTestHarness::setup(r);OpenXRRuntimeTestHarness::early_pose_tests(r);}
    f={};
    {OpenXRRuntime r;OpenXRRuntimeTestHarness::setup(r);OpenXRRuntimeTestHarness::recenter_tests(r);}
    f={};
    const auto capture_pair=[](OpenXRRuntime& r, bool both=true) {
        std::array<CameraRenderReceipt,2> receipts{};
        for(unsigned eye=0;eye<(both ? 2U : 1U);++eye) {
            OpenXRRuntimeTestHarness::sample(r,eye);
            auto& a=receipts[eye]; require(r.sample_private_camera_pose(a.pose),"actual runtime atomic pose sampler");
            a.eye=eye; a.pair=1; a.engine_frame=1+eye; a.camera_owner=a.camera_generation=1;
            a.recording_transaction=a.submit_sequence=a.acquire_sequence=1+eye;
            a.queue=9; a.swapchain=40; a.swapchain_generation=1; a.image=41+eye; a.image_index=eye;
            a.width=a.height=2; a.format=VK_FORMAT_B8G8R8A8_UNORM; a.rendered_fov={-.6f,.6f,.4f,-.4f};
            auto invalid=a; ++invalid.image;
            const auto before=f.game_submits;
            require(r.capture_scene_from_game_for_render(h<VkImage>(a.image),0,nullptr,invalid)==PrivateSceneCaptureResult::RejectedBeforeSubmit && f.game_submits==before,
                "wrong image rejected before game semaphore/copy submission");
            require(r.capture_scene_from_game_for_render(h<VkImage>(a.image),0,nullptr,a)==PrivateSceneCaptureResult::Captured,"real capture path accepts exact render receipt");
        }
        return receipts;
    };
    {
        OpenXRRuntime r; OpenXRRuntimeTestHarness::setup(r); OpenXRRuntimeTestHarness::failed_ui_recording(r);
    }
    f={};
    {
        OpenXRRuntime r; OpenXRRuntimeTestHarness::setup(r); capture_pair(r);
        OpenXRRuntimeTestHarness::completed_ui(r);
        require(r.submit_captured_private_scene() && f.layer_count==2 && f.submitted_quad.subImage.swapchain==h<XrSwapchain>(60) &&
                f.submitted_quad.eyeVisibility==XR_EYE_VISIBILITY_BOTH && f.submitted_quad.space==h<XrSpace>(3),
                "a ready HUD submits over, not behind, the two-eye world projection");
    }
    f={};
    {
        OpenXRRuntime r; OpenXRRuntimeTestHarness::setup(r); const auto receipts=capture_pair(r);
        require(r.submit_captured_private_scene(),"receipt-backed private frame submitted");
        require(f.game_submits==2 && f.xr_submits==1 && f.releases==2,"two eye uploads share one fenced submit, no queue idle");
        require(f.copied_eyes==std::vector<uint8_t>{17,34},"retained eye bytes do not alias the newest capture");
        for(unsigned eye=0;eye<2;++eye) {
            require(f.submitted[eye].pose.position.x==receipts[eye].pose.views[eye].pose.position.x &&
                f.submitted[eye].fov.angleUp==.4f,"xrEndFrame uses actual render pose/FOV, not new 99-meter pose");
        }
        r.discard_private_camera_frames();
        require(!r.submit_captured_private_scene() && f.layer_count==0 && f.acquisitions==2,"discard cannot silently submit mono");
    }
    {
        f={}; OpenXRRuntime r; OpenXRRuntimeTestHarness::setup(r); capture_pair(r);
        f.should_render=false;
        require(!r.submit_captured_private_scene() && f.ends==1 && !f.layer_count && !f.acquisitions,
            "a successful empty xrEndFrame is not a submitted projection");
    }
    {
        f={}; OpenXRRuntime r; OpenXRRuntimeTestHarness::setup(r); capture_pair(r);
        f.end_result=XR_SESSION_LOSS_PENDING;
        require(!r.submit_captured_private_scene() && f.ends==1 && f.acquisitions==2,
            "a session-loss result is not a confirmed projection");
    }
    {
        f={}; OpenXRRuntime r; OpenXRRuntimeTestHarness::setup(r);
        f.should_render=false;
        require(!r.submit_smoke() && f.ends==1 && !f.layer_count && !f.acquisitions,
            "the smoke path also distinguishes an empty frame from a projection");
    }
    {
        f={}; OpenXRRuntime r; OpenXRRuntimeTestHarness::setup(r);
        const auto original=capture_pair(r);
        require(r.submit_captured_private_scene(),"old camera pair is initially eligible");
        auto orphan=original[1];
        orphan.camera_cut=2;
        ++orphan.pair;
        orphan.recording_transaction+=2;orphan.acquire_sequence+=2;orphan.submit_sequence+=2;
        const auto submits=f.game_submits, acquisitions=f.acquisitions;
        require(r.capture_scene_from_game_for_render(h<VkImage>(orphan.image),0,nullptr,orphan)==
            PrivateSceneCaptureResult::RejectedBeforeSubmit && f.game_submits==submits &&
            !r.submit_captured_private_scene() && f.acquisitions==acquisitions && !f.layer_count,
            "a certified cut discards retained XR images even when the first new receipt is a right eye");
    }
    for(unsigned failure=0;failure<5;++failure) {
        f={}; OpenXRRuntime r; OpenXRRuntimeTestHarness::setup(r); capture_pair(r,failure!=0);
        if(failure==1) OpenXRRuntimeTestHarness::corrupt_size(r);
        if(failure==2) f.predicted+=1'000'000'000;
        if(failure==3) f.space_change=true;
        if(failure==4) f.predicted=1'000'000'000;
        require(!r.submit_captured_private_scene() && f.acquisitions==0 && f.layer_count==0,
            "missing eye, mismatched bytes, stale/future pose or changed space never acquires/submits a mono image");
    }
    for (unsigned failure=0;failure<2;++failure) {
        f={}; OpenXRRuntime r; OpenXRRuntimeTestHarness::setup(r);
        auto a=capture_pair(r,false)[0];
        a.pair=2; a.engine_frame+=2; a.acquire_sequence+=2; a.submit_sequence+=2; a.recording_transaction+=2;
        f.fail_game=failure==0; f.fail_game_wait=failure==1;
        require(r.capture_scene_from_game_for_render(h<VkImage>(a.image),0,nullptr,a)==PrivateSceneCaptureResult::SubmissionUncertain,
            "failed submit/wait cannot masquerade as unconsumed semaphore rejection");
        require(!r.submit_captured_private_scene() && f.layer_count==0,"failed capture never publishes a stereo pair");
    }
    std::cout << "Real OpenXR private-frame capture/submission API-mock tests passed\n";
    f={};
    {
        OpenXRRuntime r; OpenXRRuntimeTestHarness::setup(r);
        const auto receipts=capture_pair(r);
        r.discard_private_camera_frames();
        f.game_submits=0; f.game_waits.clear(); f.copied_eyes.clear();
        for (unsigned eye{}; eye < 2; ++eye) {
            const auto wait=h<VkSemaphore>(91+eye);
            const auto outcome=present_private_camera_frame(r, &receipts[eye], h<VkImage>(receipts[eye].image), {&wait,1});
            require(outcome.waits==PrivatePresentWaits::Consumed && f.completed[h<VkFence>(12)] && !f.game_signals,
                "successful fenced private copy leaves no waits for Present");
            require(outcome.hmd_submitted==(eye==1),"no mono fallback while waiting for the other eye");
        }
        require(f.game_submits==2 && f.game_waits==std::vector<VkSemaphore>{h<VkSemaphore>(91),h<VkSemaphore>(92)},
            "each application's binary present wait is submitted exactly once");
        require(f.copied_eyes==std::vector<uint8_t>{17,34},"present bridge preserves distinct eye bytes");
        const auto before=f.game_submits;
        const auto rejected=present_private_camera_frame(r,nullptr,h<VkImage>(43),{});
        require(rejected.waits==PrivatePresentWaits::Untouched && !rejected.hmd_submitted &&
            f.game_submits==before && f.layer_count==0,"incomplete private work neither copies nor submits old stereo/mono");
    }
    for (unsigned failure{}; failure < 3; ++failure) {
        f={}; OpenXRRuntime r; OpenXRRuntimeTestHarness::setup(r);
        auto a=capture_pair(r,false)[0];
        r.discard_private_camera_frames(); f.game_submits=0; f.game_waits.clear();
        f.fail_game=failure==1; f.fail_game_wait=failure==2;
        const auto wait=h<VkSemaphore>(95);
        const auto outcome=present_private_camera_frame(r, &a, h<VkImage>(a.image+(failure==0)), {&wait,1});
        require(outcome.waits==(failure==0 ? PrivatePresentWaits::Untouched : PrivatePresentWaits::SubmissionUncertain) &&
            !outcome.hmd_submitted,"capture failure preserves the exact present-wait disposition");
        require(f.game_submits==(failure==0 ? 0U : 1U),"no retry or fallback consumes the same waits twice");
    }
    std::cout << "Private present bridge and binary-wait disposition tests passed\n";
    scheduled_frames();
    same_state_frames();
    {
        const VkExtent2D size{1920,1017};
        std::vector<std::byte> left(4*size.width*size.height);
        for(unsigned y{};y<size.height;++y)
            std::fill_n(left.begin()+4*(size.width*y+56),4*1808,std::byte{23});
        auto right=left;
        const auto active=stock_scene_rect(size,left,right);
        require(active.offset.x==56 && !active.offset.y && active.extent.width==1808 && active.extent.height==1017,
            "preserve optical centers by excluding equal black borders in both windowed eyes");
        right[4*27]=std::byte{11};
        require(stock_scene_rect(size,left,right).extent.width==size.width,
            "keep both whole images if either eye has content in the proposed crop");
        require(stock_scene_rect({16,9},{},{}).extent.width==16,"leave native aspect alone");
    }
    {
        const VkExtent2D size{1904,1041};
        std::vector<std::byte> left(4*size.width*size.height);
        for(unsigned y{};y<size.height;++y)
            std::fill_n(left.begin()+4*(size.width*y+26),4*1850,std::byte{23});
        auto right=left;
        const auto active=stock_scene_rect(size,left,right);
        require(active.offset.x==26 && active.extent.width==1850 && active.extent.height==1041,
            "windowed crop accounts for independent alignment of both edges");
        for(unsigned y{};y<size.height;++y) right[4*(size.width*y+1876)]=std::byte{23};
        require(stock_scene_rect(size,left,right).extent.width==size.width,
            "asymmetric inter-eye limits never crop either eye");
        std::fill(right.begin(),right.end(),std::byte{});
        require(stock_scene_rect(size,right,right).extent.width==size.width,"dark scene is not padding evidence");
    }
    {
        // Non-aligned start and pitch, different left/right padding. Alpha
        // and the bottom two RGB bits are not evidence of scene content.
        const VkExtent2D size{181,90};
        std::vector<std::byte> storage(1+4*size.width*size.height,std::byte{3});
        auto pixels=std::span(storage).subspan(1);
        for(unsigned y{};y<size.height;++y) {
            for(unsigned x{};x<size.width;++x) pixels[4*(y*size.width+x)+3]=std::byte{255};
            std::fill_n(pixels.begin()+4*(y*size.width+10),4*160,std::byte{88});
        }
        const auto rect=stock_eye_rect(size,pixels);
        require(rect.offset.x==10 && rect.extent.width==160,"unaligned stock crop ignores alpha and RGB noise");
        for(unsigned edge:{0u,180u}) for(unsigned x{};x<8;++x) for(unsigned c{};c<3;++c) {
            auto& channel=pixels[4*(89*size.width+(edge ? edge-x : x))+c];
            channel=std::byte{4};
            require(stock_eye_rect(size,pixels).extent.width==181,"single occupied border channel vetoes crop");
            channel=std::byte{3};
        }
        const VkExtent2D tall{160,110};
        std::vector<std::byte> rows(4*tall.width*tall.height);
        std::fill_n(rows.begin()+4*tall.width*10,4*tall.width*90,std::byte{64});
        require(stock_eye_rect(tall,rows).offset.y==10,"letterbox scan uses row stride, not side padding");
    }
    adjacent_stock_copies();
    detroitvr::OpenXRRuntimeTestHarness::native_overlap();
    detroitvr::OpenXRRuntimeTestHarness::prediction();
    stock_viewport_pacing();
    for(bool paced:{false,true}) {
        stock_camera_shot_change(false,paced);
        stock_camera_shot_change(true,paced);
    }
    for(unsigned i=0;i<4;++i) stock_moving_shot(i);
    stock_inspection_sweep(false);
    stock_inspection_sweep(true);
    stock_publication_handoff();
    for(bool cut:{false,true}) for(bool upload:{false,true}) native_late_monitor(cut,upload);
    stock_wake_handoff();
    stock_rotated_window();
    {
        detroitvr::OpenXRRuntime routes;
        detroitvr::OpenXRRuntimeTestHarness::controller_routes(routes);
    }
    {
        detroitvr::OpenXRRuntime settings;
        detroitvr::OpenXRRuntimeTestHarness::setup(settings);
        detroitvr::OpenXRRuntimeTestHarness::settings_quad_tests(settings);
    }
    stock_camera_transition(detroitvr::StockFraming::Full);
    stock_camera_transition(detroitvr::StockFraming::Fitted);
    stock_camera_transition(detroitvr::StockFraming::Full,true);
    stock_camera_transition(detroitvr::StockFraming::Fitted,true);
    stock_camera_transition(detroitvr::StockFraming::Wide,true);
    stock_display_panels();
    ui_and_coordinator();
}
