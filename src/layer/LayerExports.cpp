#include "layer/LayerState.hpp"
#include "layer/NativeOutput.hpp"
#include "common/StockProfile.hpp"
#include "common/StockNativeTiming.hpp"
#include "common/StockMappedRead.hpp"
#include "common/QuanticShaderContract.hpp"
#include "layer/IatBridge.hpp"
#include "layer/VulkanDeviceChain.hpp"
#include "layer/PrivateQueueSubmitForward.hpp"
#include "layer/PrivateCommandForward.hpp"
#include "layer/FlatSkinningReadback.hpp"
#include "runtime/StockDisplayLaunch.hpp"
#include "layer/StockGeometryLab.hpp"
#include "layer/StockAtlas.hpp"
#include "layer/StockPipelineProbe.hpp"
#include "layer/StockMultiview.hpp"
#include "layer/IatHookPlan.hpp"

#include "common/Log.hpp"
#include "runtime/PrivateCameraPresentBridge.hpp"
#include "engine/PrivateCameraSubmit.hpp"
#include "engine/StockTextureHandoff.hpp"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <iomanip>
#include <optional>
#include <sstream>
#include <string_view>
#include <type_traits>
#include <utility>

namespace atlas = detroitvr::atlas;
namespace mv = detroitvr::mv;
namespace {

// The first render-pass probe used broad direct-IAT interception. Steam's
// fossilize layer can recursively re-enter vkCreateInstance after that patch
// set is installed, so keep this collector compiled but unavailable until it
// is rebuilt around a layer-safe dispatch path.
constexpr bool kDirectIatDepthProbeSupported = false;
detroitvr::FlatSkinningReadback g_skinning_readback;
detroitvr::StockTextureHandoff g_stock_texture_handoff;
detroitvr::StockTextureUploadFences g_upload_fences;

// Stock AFR doesn't observe bindless materials. Forward these through the
// same import/loader chain, without setting up a recorder on either side.
struct StockSampleRoute {
    std::atomic<VkDevice> device{};
    PFN_vkUpdateDescriptorSets app{},next{};
    std::atomic_bool starts_here{};
} g_sample_route;

bool stock_texture_handoff_enabled() {
    static const bool armed=[] {
        wchar_t flag[2]{};
        return GetEnvironmentVariableW(L"DETROITVR_TEST_TEXTURE_HANDOFF",flag,2)==1 && flag[0]==L'1';
    }();
    if(!armed) return false;
    const auto& cfg=detroitvr::LayerState::instance().config();
    return cfg.enabled && cfg.private_camera_resource_tracking &&
        (cfg.stock_eye_gpu_audit || (cfg.uses_openxr() && cfg.uses_private_stereo()));
}

bool direct_iat_depth_probe_enabled(const detroitvr::Config& config) {
    return config.vulkan_depth_probe && kDirectIatDepthProbeSupported;
}

// Command entry points returned through the Vulkan layer dispatch chain are
// safe to observe: each wrapper calls the next layer directly and never
// rewrites another layer's import table. This deliberately remains separate
// from the disabled broad IAT experiment above.
bool dispatch_depth_probe_enabled(const detroitvr::Config& config) {
    return config.vulkan_depth_probe;
}

bool direct_iat_renderpass_probe_enabled(const detroitvr::Config& config) {
    return config.vulkan_renderpass_iat_probe;
}

bool direct_iat_attachment_probe_enabled(const detroitvr::Config& config) {
    return config.vulkan_attachment_iat_probe;
}

bool verified_sequential_stereo_enabled(
    const detroitvr::Config& config) {
    return config.enabled && config.uses_openxr() &&
        config.monoscopic_preview && config.openxr_scene_copy &&
        config.vulkan_synchronized_sequential_stereo &&
        config.stereo_validation &&
        config.stereo_require_compute_coherence;
}

bool direct_iat_camera_binding_probe_enabled(const detroitvr::Config& config) {
    return config.vulkan_camera_binding_probe || config.vulkan_camera_upload_probe ||
        verified_sequential_stereo_enabled(config) ||
        config.vulkan_native_same_frame_stereo;
}

bool direct_iat_camera_upload_probe_enabled(const detroitvr::Config& config) {
    return config.vulkan_camera_upload_probe ||
        verified_sequential_stereo_enabled(config) ||
        config.vulkan_native_same_frame_stereo;
}

bool direct_iat_camera_diagnostics_enabled(const detroitvr::Config& config) {
    return config.vulkan_camera_binding_probe || config.vulkan_camera_upload_probe;
}

bool direct_attachment_observation_enabled(const detroitvr::Config& config) {
    return dispatch_depth_probe_enabled(config) || direct_iat_attachment_probe_enabled(config);
}

bool native_same_frame_stereo_enabled(const detroitvr::Config& config) {
    return config.enabled && config.uses_openxr() &&
        config.monoscopic_preview && config.openxr_scene_copy &&
        config.vulkan_native_same_frame_stereo;
}

bool quantic_native_stereo_enabled(const detroitvr::Config& config) {
    return config.enabled && config.uses_openxr() &&
        config.monoscopic_preview && config.openxr_scene_copy &&
        config.uses_quantic_native();
}

bool quantic_output_probe_enabled(const detroitvr::Config& config) {
    return quantic_native_stereo_enabled(config);
}

bool ui_overlay_enabled(const detroitvr::Config& config) {
    return config.tracks_openxr_ui();
}

bool scaleform_ui_tracking_enabled(const detroitvr::Config& config) {
    // UI attribution must never alter the proven stereo hook surface. Keep it
    // dormant unless the separate UI experiment is explicitly requested.
    return ui_overlay_enabled(config);
}

using detroitvr::DeviceState;
using detroitvr::GameVulkanCopyContext;
using detroitvr::InstanceState;
using detroitvr::LayerState;
using detroitvr::QueueState;
using detroitvr::SwapchainState;
using detroitvr::UiRenderPassRedirect;

bool private_camera_recording_tracking_enabled(const detroitvr::Config& config) {
    // The private owner tracks replacement commands and their allocations.
    // Stock keeps the original command stream. Its resource journal must
    // see the actual module even when the optional DoF finish is changed.
    return config.enabled && ((config.private_camera_resource_tracking && !config.uses_stock_stereo()) ||
        direct_iat_camera_binding_probe_enabled(config));
}

bool observe_camera_imports(const detroitvr::Config& config) {
    return config.stock_eye_gpu_audit || (config.uses_openxr() && (config.uses_private_stereo() || config.uses_stock_stereo()));
}

bool upload_fences_enabled(const detroitvr::Config& config) {
    return config.enabled && config.private_camera_resource_tracking && observe_camera_imports(config);
}

bool ordinary_upload_fences(const VkDeviceCreateInfo& info) {
    for(auto* ext=reinterpret_cast<const VkBaseInStructure*>(info.pNext);ext;ext=ext->pNext)
        if(ext->sType==VK_STRUCTURE_TYPE_DEVICE_GROUP_DEVICE_CREATE_INFO &&
            reinterpret_cast<const VkDeviceGroupDeviceCreateInfo*>(ext)->physicalDeviceCount>1) return false;
    for(uint32_t n{};n<info.enabledExtensionCount;++n) {
        const std::string_view name=info.ppEnabledExtensionNames[n];
        if(name=="VK_KHR_external_fence_win32" || name=="VK_KHR_external_fence_fd" ||
            name=="VK_EXT_swapchain_maintenance1" || name=="VK_KHR_swapchain_maintenance1")
            return false; // Other operations can signal or replace these payloads.
    }
    return true;
}

detroitvr::PrivateCameraResources* private_resource_observer(VkDevice device) {
    auto& layer = LayerState::instance();
    const auto& config = layer.config();
    return config.enabled && config.private_camera_resource_tracking && layer.is_primary_device(device)
        ? &layer.private_camera_resources() : nullptr;
}

bool fixed_draw_observation(const detroitvr::Config& config) {
    return config.enabled && config.private_camera_resource_tracking &&
        (config.stock_eye_gpu_audit || config.uses_private_stereo() || config.uses_stock_stereo() ||
            LayerState::instance().scene_zone_tracing());
}

bool track_flat_sync_calls() {
    static const bool requested=[] {
        wchar_t value[2]{};
        return GetEnvironmentVariableW(L"DETROITVR_TRACE_SYNC_CALLS",value,2)==1 && value[0]==L'1';
    }();
    return requested && LayerState::instance().scene_zone_tracing();
}

bool track_camera_sync_calls(const detroitvr::Config& config) {
    return config.stock_eye_gpu_audit || (config.uses_openxr() &&
        (config.uses_private_stereo() || config.uses_stock_stereo() || track_flat_sync_calls()));
}

bool read_display_vertices(uintptr_t pointer, void* output, size_t size) noexcept {
    if (!pointer || !output || size!=detroitvr::PrivateDisplayVertexLayout::bytes || size>UINTPTR_MAX-pointer) return false;
    __try { std::memcpy(output,reinterpret_cast<const void*>(pointer),size); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool read_scene_color_constants(uintptr_t pointer,void* output,size_t size) noexcept {
    if(!pointer || !output || !size || size>detroitvr::PrivateCameraResources::max_scene_color_constants ||
        size>UINTPTR_MAX-pointer) return false;
    __try {detroitvr::copy_mapped_input(output,reinterpret_cast<const void*>(pointer),size);return true;}
    __except (EXCEPTION_EXECUTE_HANDLER) {return false;}
}

class OpenVRRuntimeCallScope {
public:
    OpenVRRuntimeCallScope() { LayerState::instance().enter_openvr_runtime_call(); }
    ~OpenVRRuntimeCallScope() { LayerState::instance().leave_openvr_runtime_call(); }
};

thread_local uint32_t g_iat_forward_depth{};

template<auto Command>
PFN_vkVoidFunction device_entry() {
    const auto& cfg=LayerState::instance().config();
    if(cfg.enabled && cfg.uses_openxr() && (cfg.uses_private_stereo() || cfg.uses_stock_stereo()))
        return reinterpret_cast<PFN_vkVoidFunction>(&detroitvr::VulkanDeviceEntry<Command>::call);
    return reinterpret_cast<PFN_vkVoidFunction>(Command);
}

class IatForwardScope {
public:
    explicit IatForwardScope(bool active) : m_active(active) {
        if (m_active) {
            ++g_iat_forward_depth;
        }
    }

    ~IatForwardScope() {
        if (m_active) {
            --g_iat_forward_depth;
        }
    }

private:
    bool m_active{};
};

template <typename T>
T device_proc(VkDevice device, const char* name) {
    if (!device || !name) return nullptr;
    auto& layer = LayerState::instance();
    // Cache only the next layer's entry; the IAT fallback still depends on
    // which side of the loader chain entered this call.
    static thread_local detroitvr::VulkanNextProcCache<T> cache;
    return cache.find(device, layer.device_dispatch_generation(), name, [&]() -> T {
        const auto state = layer.get_device(device);
        return state != nullptr ? reinterpret_cast<T>(state->next_get_device_proc_addr(device, name)) : nullptr;
    });
}

// Optional procedure lookups do not invalidate the graph. A command we
// cannot account for still shuts off proof before it reaches the driver.
template<const char* Name, class Fn> struct UntrackedSyncCall;
template<const char* Name,class Result,class First,class... Rest>
struct UntrackedSyncCall<Name,Result (VKAPI_PTR*)(First,Rest...)> {
    static VKAPI_ATTR Result VKAPI_CALL call(First handle,Rest... args) {
        auto& state=LayerState::instance();
        VkDevice device{};
        if constexpr(std::is_same_v<First,VkDevice>) device=handle;
        if constexpr(std::is_same_v<First,VkQueue>) {
            if(const auto queue=state.get_queue(handle)) device=queue->device;
            else device=state.device_for_dispatchable(handle);
        }
        if constexpr(std::is_same_v<First,VkCommandBuffer>) device=state.device_for_dispatchable(handle);
        const auto next=device_proc<Result (VKAPI_PTR*)(First,Rest...)>(device,Name);
        if(!next) {
            if constexpr(!std::is_void_v<Result>) return VK_ERROR_INITIALIZATION_FAILED;
            else return;
        }
        if(auto* resources=private_resource_observer(device)) {
            static std::atomic_bool logged{};
            if(!logged.exchange(true)) detroitvr::log::write(detroitvr::log::Level::Warning,
                std::string("Camera recorder encountered unsupported Vulkan operation: ")+Name);
            resources->suspend_binary_sync();
            if(g_upload_fences.active(device)) g_upload_fences.invalidate(device);
        }
        return next(handle,args...);
    }
};

#define UNSUPPORTED_VULKAN_SYNC(X) \
    X(vkQueueSubmit2) X(vkQueueSubmit2KHR) X(vkQueueBindSparse) X(vkImportSemaphoreWin32HandleKHR) \
    X(vkMapMemory2) X(vkMapMemory2KHR) X(vkUnmapMemory2) X(vkUnmapMemory2KHR) \
    X(vkBindImageMemory2) X(vkBindImageMemory2KHR) X(vkBindBufferMemory2) X(vkBindBufferMemory2KHR) \
    X(vkUpdateDescriptorSetWithTemplate) X(vkUpdateDescriptorSetWithTemplateKHR) \
    X(vkCmdPipelineBarrier2) X(vkCmdPipelineBarrier2KHR) X(vkCmdCopyBufferToImage2) X(vkCmdCopyBufferToImage2KHR) \
    X(vkCmdCopyImage2) X(vkCmdCopyImage2KHR) X(vkCmdBlitImage2) X(vkCmdBlitImage2KHR) \
    X(vkCmdResolveImage2) X(vkCmdResolveImage2KHR) X(vkCopyMemoryToImage) X(vkCopyMemoryToImageEXT) \
    X(vkCopyImageToImage) X(vkCopyImageToImageEXT) X(vkTransitionImageLayout) X(vkTransitionImageLayoutEXT) \
    X(vkCmdWaitEvents2) X(vkCmdWaitEvents2KHR)
#define NAME_OF(Function) constexpr char name_##Function[]=#Function;
UNSUPPORTED_VULKAN_SYNC(NAME_OF)
#undef NAME_OF

PFN_vkVoidFunction untracked_binary_sync(const char* name) {
#define MATCH_UNTRACKED(Function) if(std::strcmp(name,name_##Function)==0) \
        return reinterpret_cast<PFN_vkVoidFunction>(&UntrackedSyncCall<name_##Function,PFN_##Function>::call);
    UNSUPPORTED_VULKAN_SYNC(MATCH_UNTRACKED)
#undef MATCH_UNTRACKED
    return nullptr;
}
#undef UNSUPPORTED_VULKAN_SYNC

template <typename T>
T next_device_proc_or_iat(VkDevice device, const char* name) {
    // The layer-chain entry is always preferred once the device is known. An
    // IAT target can point at an outer overlay such as RTSS, which may call
    // back into this layer and recurse indefinitely.
    if (const auto next = device_proc<T>(device, name); next != nullptr) {
        return next;
    }
    return reinterpret_cast<T>(detroitvr::IatBridge::instance().original(name));
}

template <typename T>
struct IatAwareDispatch {
    T function{};
    bool forward_to_iat{};
};

template<auto Command>
struct RecordingCall {
    using Route=detroitvr::PrivateCommandForward<Command>;
    using Fn=decltype(Command);
    Fn fn;
    detroitvr::PrivateCameraResources* resources;
    bool nested, import, legacy;
    Fn resolved_next{};
    explicit operator bool() const {return fn!=nullptr;}
    bool forward_only() const {return nested || legacy;}
    template<class... A> decltype(auto) operator()(A... args) const {
        if(nested) return Route::downstream(fn,args...);
        IatForwardScope scope(import);
        if(import && !legacy) return Route::imported(fn,[this]{resources->unsupported();},args...,resolved_next);
        return fn(args...);
    }
};

template<auto Command>
decltype(Command) recording_import(VkDevice device,const char* name) {
    // Never reuse an outer entry on the loader callback or a nested forward.
    if(g_iat_forward_depth || detroitvr::VulkanDeviceChain::active()) return nullptr;
    using Fn=decltype(Command);
    static thread_local detroitvr::VulkanNextProcCache<Fn> imports;
    return imports.find(device,LayerState::instance().device_dispatch_generation(),name,[&] {
        return reinterpret_cast<Fn>(detroitvr::IatBridge::instance().original(name));
    });
}

template<auto Command>
RecordingCall<Command> recording_call(VkDevice device,const char* name,detroitvr::PrivateCameraResources* resources) {
    using Fn=decltype(Command);
    if(detroitvr::PrivateCommandForward<Command>::active)
        return {device_proc<Fn>(device,name),resources,true,false,false};
    if(auto original=resources ? recording_import<Command>(device,name) : nullptr) {
        const auto& cfg=LayerState::instance().config();
        const bool legacy=!observe_camera_imports(cfg);
        Fn next{};
        using Arguments=typename detroitvr::PrivateCommandForward<Command>::Args;
        if constexpr(std::is_same_v<std::tuple_element_t<0,Arguments>,VkCommandBuffer> ||
                     std::is_same_v<Fn,PFN_vkUpdateDescriptorSets>) {
            if(!legacy && cfg.uses_stock_stereo()) next=device_proc<Fn>(device,name);
        }
        return {original,resources,false,true,legacy,next};
    }
    return {next_device_proc_or_iat<Fn>(device,name),resources,false,false,false};
}

// A verified device entry lets us record once at the outer call even if the
// loader never re-enters. Without one, already-issued draws are metadata only.
template<auto Command,class Body,class... A>
decltype(auto) observe_graphics_call(VkDevice device,const char* name,detroitvr::PrivateCameraResources* resources,
    Body body,A... args) {
    using Route=detroitvr::PrivateCommandForward<Command>;
    using Fn=typename Route::Fn;
    const auto reject=[&]{if(resources) resources->unsupported();};
    if(Route::active)
        return Route::observe_callback(device_proc<Fn>(device,name),body,reject,args...);
    if(auto app=resources ? recording_import<Command>(device,name) : nullptr) {
        IatForwardScope scope(true);
        const auto& cfg=LayerState::instance().config();
        if(!observe_camera_imports(cfg)) return app(args...);
        auto lock=cfg.uses_stock_stereo() ? detroitvr::PrivateCameraResources::Lock{} : resources->lock();
        if(auto next=device_proc<Fn>(device,name))
            return Route::record_import(app,body,reject,next);
        return Route::observe_import(app,body,reject,args...);
    }
    return body(next_device_proc_or_iat<Fn>(device,name),false);
}

template <typename T>
IatAwareDispatch<T> required_device_dispatch(VkDevice device, const char* name) {
    const auto original = reinterpret_cast<T>(detroitvr::IatBridge::instance().original(name));
    // Direct imports initially need RTSS's outer forwarding. RTSS then routes
    // back through the Vulkan layer; only that nested re-entry must use our
    // next pointer or the two layers recurse forever.
    if (original != nullptr && g_iat_forward_depth == 0) {
        return {original, true};
    }
    if (const auto next = device_proc<T>(device, name); next != nullptr) {
        return {next, false};
    }
    return {original, false};
}

template<auto Command,class... Args>
auto forward_stock_fence(VkDevice device,const char* name,bool& observe,Args... args) {
    using Route=detroitvr::PrivateCommandForward<Command>;
    using Fn=typename Route::Fn;
    if(Route::active) {
        observe=false;
        return Route::downstream(device_proc<Fn>(device,name),device,args...);
    }
    const auto dispatch=g_upload_fences.active(device) ? required_device_dispatch<Fn>(device,name) :
        IatAwareDispatch<Fn>{next_device_proc_or_iat<Fn>(device,name),false};
    if(!dispatch.function) {
        observe=false;
        if constexpr(!std::is_void_v<std::invoke_result_t<Fn,VkDevice,Args...>>) return VK_ERROR_INITIALIZATION_FAILED;
        else return;
    }
    IatForwardScope scope(dispatch.forward_to_iat);
    if(dispatch.forward_to_iat)
        return Route::imported(dispatch.function,[&] {
            observe=false;
            if(g_upload_fences.active(device)) g_upload_fences.invalidate(device);
        },device,args...);
    return dispatch.function(device,args...);
}

template<auto Command,class Capture,class... Args>
void observe_fixed_draw(VkCommandBuffer cb,const char* name,VkDynamicState state,Capture capture,Args... args) {
    const auto device=LayerState::instance().primary_device();
    auto* resources=private_resource_observer(device);
    using Fn=decltype(Command);
    if(resources && observe_camera_imports(LayerState::instance().config())) {
        const auto fn=recording_call<Command>(device,name,resources);
        if(fn.forward_only()) return fn(cb,args...);
        if constexpr(std::is_same_v<Fn,PFN_vkCmdSetStencilCompareMask>) {
            if(fn && atlas::enabled() && (state==VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK ||
                                          state==VK_DYNAMIC_STATE_STENCIL_WRITE_MASK ||
                                          state==VK_DYNAMIC_STATE_STENCIL_REFERENCE))
                atlas::stencil(cb,state,args...);
        }
        if(mv::enabled() && fn) {
            if constexpr(std::is_same_v<Fn,PFN_vkCmdBindIndexBuffer>) mv::index(cb,args...);
            else if constexpr(std::is_same_v<Fn,PFN_vkCmdSetDepthBias>) mv::bias(cb,args...);
            else if constexpr(std::is_same_v<Fn,PFN_vkCmdSetBlendConstants>) mv::blend(cb,args...);
            else if constexpr(std::is_same_v<Fn,PFN_vkCmdSetStencilCompareMask>) mv::stencil(cb,state,args...);
            else if constexpr(!std::is_same_v<Fn,PFN_vkCmdSetLineWidth> && !std::is_same_v<Fn,PFN_vkCmdSetDepthBounds>)
                mv::reject(cb);
        }
        // The stock path never replays fixed draw state. Index count and
        // arguments are read at the actual draw, not the bound index range.
        if(state!=VK_DYNAMIC_STATE_VIEWPORT && state!=VK_DYNAMIC_STATE_SCISSOR &&
            !(state==VK_DYNAMIC_STATE_MAX_ENUM && detroitvr::stock_display_launch.load(std::memory_order_relaxed)==
                detroitvr::StockDisplayLaunch::Geometry) &&
            LayerState::instance().config().uses_stock_stereo() && fn)
            return fn(cb,args...);
        auto lock=resources->lock();
        if(!fn) {resources->invalidate_draw_state(cb,state);return;}
        fn(cb,args...);
        capture(*resources);
        return;
    }
    const auto dispatch=required_device_dispatch<Fn>(device,name);
    if(dispatch.forward_to_iat) {
        if(resources) resources->invalidate_draw_state(cb,state);
        IatForwardScope forward(true);
        if(dispatch.function) dispatch.function(cb,args...);
        return;
    }
    auto lock=resources ? resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    if(dispatch.function) {
        dispatch.function(cb,args...);
        if(resources) capture(*resources);
    } else if(resources) resources->invalidate_draw_state(cb,state);
}

std::optional<GameVulkanCopyContext> game_vulkan_context(
    VkDevice device) {
    auto& layer = LayerState::instance();
    const auto device_state = layer.get_device(device);
    if (device_state == nullptr) {
        return std::nullopt;
    }
    const auto instance_state =
        layer.get_instance(device_state->instance);
    if (instance_state == nullptr) {
        return std::nullopt;
    }
    GameVulkanCopyContext context{};
    context.physical_device = device_state->physical_device;
    context.device = device;
    context.get_device_proc_addr =
        device_state->next_get_device_proc_addr;
    context.get_memory_properties =
        reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
            instance_state->next_get_instance_proc_addr(
                device_state->instance,
                "vkGetPhysicalDeviceMemoryProperties"));
    if (const auto queue =
            layer.primary_queue_for_device(device);
        queue.has_value()) {
        context.queue = queue->first;
        context.queue_family = queue->second.family;
    }
    return context;
}

bool bind_private_camera_for_command(
    VkCommandBuffer command_buffer,
    VkPipelineBindPoint bind_point) {
    auto& layer = LayerState::instance();
    const auto& config = layer.config();
    if (config.vulkan_native_same_frame_stereo) {
        return LayerState::instance().camera_binding_probe()
            .prepare_recorded_camera_command(command_buffer, bind_point);
    }
    if (!verified_sequential_stereo_enabled(config) ||
        (bind_point != VK_PIPELINE_BIND_POINT_GRAPHICS &&
            bind_point != VK_PIPELINE_BIND_POINT_COMPUTE)) {
        return false;
    }

    const auto device = layer.primary_device();
    const auto device_state = layer.get_device(device);
    if (device_state == nullptr) {
        return false;
    }
    const auto instance_state = layer.get_instance(device_state->instance);
    if (instance_state == nullptr) {
        return false;
    }
    const auto get_memory_properties =
        reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
            instance_state->next_get_instance_proc_addr(
                device_state->instance,
                "vkGetPhysicalDeviceMemoryProperties"));
    const auto bind_descriptor_sets =
        next_device_proc_or_iat<PFN_vkCmdBindDescriptorSets>(
            device, "vkCmdBindDescriptorSets");
    return layer.camera_binding_probe().bind_private_camera_command(
        device,
        device_state->physical_device,
        get_memory_properties,
        device_state->next_get_device_proc_addr,
        bind_descriptor_sets,
        command_buffer,
        bind_point);
}

void restore_private_camera_for_command(
    VkCommandBuffer command_buffer,
    VkPipelineBindPoint bind_point) {
    auto& layer = LayerState::instance();
    const auto device = layer.primary_device();
    const auto bind_descriptor_sets =
        next_device_proc_or_iat<PFN_vkCmdBindDescriptorSets>(
            device, "vkCmdBindDescriptorSets");
    (void)layer.camera_binding_probe().restore_private_camera_command(
        bind_descriptor_sets, command_buffer, bind_point);
}

std::unique_ptr<detroitvr::PrivateCameraConsumers::Scope> private_consumer_scope(
    detroitvr::PrivateCameraResources* resources, VkCommandBuffer command, VkPipelineBindPoint point,
    bool has_work, bool legacy_bound,
    const std::optional<detroitvr::PrivateCameraResources::RecordedCameraCommand::DrawArguments>& draw = {}) {
    auto& layer = LayerState::instance();
    if (!resources || !has_work) return {};
    if (legacy_bound) {
        layer.private_camera_live_stream().reject(layer.private_camera_recordings(),layer.private_camera_consumers(),
            detroitvr::PrivateCameraLiveStream::Failure::ConsumerRejected);
        layer.private_camera_consumers().reset(layer.private_camera_recordings());
        return {};
    }
    layer.prepare_private_camera_command(command,point);
    // Publish the applied eye above, but keep the native secondary intact.
    // The packed submit owns descriptor rebinding for these draws.
    if(point==VK_PIPELINE_BIND_POINT_GRAPHICS && layer.defer_private_packed_world(command)) return {};
    if(point==VK_PIPELINE_BIND_POINT_COMPUTE && layer.defer_private_reflection_tail(command)) return {};
    if (!layer.private_camera_consumers().active()) return {};
    const auto bind = next_device_proc_or_iat<PFN_vkCmdBindDescriptorSets>(layer.primary_device(), "vkCmdBindDescriptorSets");
    const auto motion=draw ? layer.private_camera_live_stream().motion_binding(*resources,command,*draw) : std::nullopt;
    return layer.private_camera_consumers().before(*resources, layer.private_camera_recordings(), command, point, bind,motion);
}

void log_extensions(const char* scope, const std::vector<std::string>& extensions) {
    if (extensions.empty()) {
        return;
    }
    std::ostringstream stream;
    stream << "DetroitVR requested " << scope << " Vulkan extensions:";
    for (const auto& extension : extensions) {
        stream << ' ' << extension;
    }
    detroitvr::log::write(detroitvr::log::Level::Info, stream.str());
}

void append_scene_copy_extensions(
    PFN_vkGetInstanceProcAddr next_gipa,
    VkPhysicalDevice physical_device,
    std::vector<std::string>& extensions) {
    if (next_gipa == nullptr || physical_device == VK_NULL_HANDLE) {
        return;
    }
    const auto enumerate_extensions = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
        next_gipa(VK_NULL_HANDLE, "vkEnumerateDeviceExtensionProperties"));
    if (enumerate_extensions == nullptr) {
        return;
    }
    uint32_t count{};
    if (enumerate_extensions(physical_device, nullptr, &count, nullptr) != VK_SUCCESS || count == 0) {
        return;
    }
    std::vector<VkExtensionProperties> available(count);
    if (enumerate_extensions(physical_device, nullptr, &count, available.data()) != VK_SUCCESS) {
        return;
    }
    const auto append_if_supported = [&](const char* name) {
        const bool supported = std::any_of(available.begin(), available.begin() + count, [name](const auto& extension) {
            return std::strcmp(extension.extensionName, name) == 0;
        });
        const bool already_requested = std::find(extensions.begin(), extensions.end(), name) != extensions.end();
        if (supported && !already_requested) {
            extensions.emplace_back(name);
        }
        return supported;
    };
    const bool external_memory = append_if_supported(VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME);
    const bool external_memory_win32 = append_if_supported(VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME);
    if (!external_memory || !external_memory_win32) {
        detroitvr::log::write(
            detroitvr::log::Level::Warning,
            "Detroit Vulkan device does not expose the optional external-memory extensions required for scene copying");
    }
}

std::string format_uuid(const uint8_t* uuid) {
    std::ostringstream stream;
    stream << std::hex << std::setfill('0');
    for (uint32_t index = 0; index < VK_UUID_SIZE; ++index) {
        stream << std::setw(2) << static_cast<uint32_t>(uuid[index]);
    }
    return stream.str();
}

void log_device_identity(
    PFN_vkGetInstanceProcAddr next_gipa,
    VkInstance instance,
    VkPhysicalDevice physical_device,
    const detroitvr::Config& config) {
    if (next_gipa == nullptr || instance == VK_NULL_HANDLE || physical_device == VK_NULL_HANDLE) {
        return;
    }
    const auto get_properties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
        next_gipa(instance, "vkGetPhysicalDeviceProperties2"));
    if (get_properties2 == nullptr) {
        return;
    }
    VkPhysicalDeviceIDProperties id_properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    properties.pNext = &id_properties;
    get_properties2(physical_device, &properties);
    const auto uuid = format_uuid(id_properties.deviceUUID);
    std::ostringstream stream;
    stream << "Detroit Vulkan GPU name='" << properties.properties.deviceName << "' uuid=" << uuid;
    if (!config.openvr_output_device_uuid.empty()) {
        stream << " SteamVR-preflight name='" << config.openvr_output_device_name
               << "' uuid=" << config.openvr_output_device_uuid
               << " match=" << (uuid == config.openvr_output_device_uuid ? "true" : "false");
    }
    detroitvr::log::write(detroitvr::log::Level::Info, stream.str());
}

template<auto Command,bool Reset>
static void record_event_marker(VkCommandBuffer cb,VkEvent event,VkPipelineStageFlags stages,const char* name) {
    const auto device=LayerState::instance().primary_device();
    auto* resources=private_resource_observer(device);
    const auto fn=recording_call<Command>(device,name,resources);
    if(fn.forward_only()) return fn(cb,event,stages);
    if(!fn.fn) {if(resources) resources->unsupported();return;}
    auto lock=resources ? resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    fn(cb,event,stages);
    if(resources) resources->event_marker(cb,event,stages,Reset);
}

template<auto Command,class... Args>
static void menu_guard_command(const char* name,bool enter,VkCommandBuffer cb,Args... args) {
    const auto device=LayerState::instance().primary_device();
    auto* resources=private_resource_observer(device);
    const auto fn=recording_call<Command>(device,name,resources);
    if(!fn) return;
    fn(cb,args...);
    if(!fn.forward_only() && scaleform_ui_tracking_enabled(LayerState::instance().config()))
        LayerState::instance().ui_overlay_probe().menu_guard(cb,enter);
}
void note_stock_hud(const detroitvr::StockHudDraw& hud) noexcept try {
    static std::atomic_uint samples[3][2]{};
    const bool marker=hud.kind==detroitvr::StockHudKind::Marker;
    const bool strip=hud.kind==detroitvr::StockHudKind::Strip;
    if(strip) if(auto* xr=LayerState::instance().stereo_if_started()) xr->note_stock_subtitle(hud.pair,hud.eye,hud.subtitle_band());
    const auto n=++samples[marker ? 2 : int(strip)][hud.eye];
    if(n>2 && n%600) return;
    const auto& v=hud.adjusted;
    std::ostringstream line;
    line<<"Stock HUD placed: kind="<<(strip ? "subtitle" : marker ? "marker" : "screen")<<" pair="<<hud.pair
        <<" eye="<<hud.eye<<" n="<<n<<" viewport="<<v.x<<','<<v.y<<','<<v.width<<','<<v.height;
    detroitvr::log::write(detroitvr::log::Level::Info,line.str());
} catch(...) {}

// Bounded by program, full/partial clip and outcome. A scene pair alone
// cannot tell us that a newly encountered prompt was actually paired.
void sample_graded_hud(const detroitvr::PrivateCameraResources::HudSample& h,
                       bool indexed,uint32_t count,bool placed,bool subrange) noexcept try {
    if(!h.pair) return;
    const bool clipped=h.scissor.offset.x>h.viewport.x || h.scissor.offset.y>h.viewport.y ||
        h.scissor.offset.x+float(h.scissor.extent.width)<h.viewport.x+h.viewport.width ||
        h.scissor.offset.y+float(h.scissor.extent.height)<h.viewport.y+h.viewport.height;
    // A small icon and a longer text batch may share the same program.
    // A hash collision is not evidence that we have already seen this draw.
    static std::atomic_uint64_t seen[1024]{};
    const uint64_t flags=unsigned(placed) | (unsigned(clipped)<<1) | (unsigned(subrange)<<2) |
        (unsigned(indexed)<<3) | (unsigned(count==6)<<4) | (uint64_t(h.raster_flags)<<5);
    const uint64_t key=(h.vs^(h.fs>>3)^(h.fs<<61)^(flags*0x9e3779b97f4a7c15ULL))|1ULL;
    const size_t start=(key^(key>>32))&1023;
    bool first{};
    for(size_t i=0;i<8;++i) {
        auto& bucket=seen[(start+i)&1023];
        auto old=bucket.load(std::memory_order_relaxed);
        if(!old && bucket.compare_exchange_strong(old,key,std::memory_order_relaxed)) {
            first=true;
            break;
        }
        if(old==key) return;
    }
    if(!first) return;
    std::ostringstream line;
    line<<"Native graded HUD: pair="<<h.pair<<" vs="<<std::hex<<h.vs<<" fs="<<h.fs<<std::dec
        <<" kind="<<unsigned(h.kind)<<" indexed="<<indexed<<" count="<<count<<" paired="<<placed
        <<" viewport="<<h.viewport.x<<','<<h.viewport.y<<','<<h.viewport.width<<','<<h.viewport.height
        <<" clip="<<h.scissor.offset.x<<','<<h.scissor.offset.y<<','
        <<h.scissor.extent.width<<','<<h.scissor.extent.height<<" subrange="<<subrange
        <<" rasterFlags="<<std::hex<<h.raster_flags;
    detroitvr::log::write(detroitvr::log::Level::Info,line.str());
} catch(...) {}

template<class Draw>
void draw_stock_hud(VkDevice device,detroitvr::PrivateCameraResources& resources,VkCommandBuffer cb,
    PFN_vkCmdSetViewport self,PFN_vkCmdSetScissor self_clip,bool indexed,uint32_t count,Draw draw,
    bool subrange=false,bool marker_only=false) {
    detroitvr::PrivateCameraResources::HudSample sample{};
    const auto inspect=atlas::single();
    const auto hud=resources.stock_hud_raster(cb,indexed,count,inspect ? &sample : nullptr,marker_only);
    if(!hud) {
        if(sample.pair) sample_graded_hud(sample,indexed,count,false,subrange);
        return void(draw());
    }
    if(hud->kind==detroitvr::StockHudKind::Marker && atlas::enabled() && !hud->eye) {
        const bool paired=draw(&*hud);
        if(paired && hud->prompt_mask) resources.stock_prompt_mask_recorded(cb,hud->pair);
        if(sample.pair) sample_graded_hud(sample,indexed,count,paired,subrange);
        return;
    }
    const auto set=device_proc<PFN_vkCmdSetViewport>(device,"vkCmdSetViewport");
    if(!set || set==self) return void(draw());
    const auto clip=hud->clip ? device_proc<PFN_vkCmdSetScissor>(device,"vkCmdSetScissor") : nullptr;
    if(hud->clip && (!clip || clip==self_clip)) return void(draw());
    // Bypass the observer for temporary raster state. Both the Vulkan state
    // and the game's raster ledger must be unchanged for the following draw.
    if(atlas::enabled() && !hud->eye && clip) {
        const auto f=atlas::Recorder::active.load();
        if(f && f->pair==hud->pair && f->color && f->valid()) {
            if(const auto packed=atlas::pack_hud(*f,*hud)) {
                for(const auto& t:packed->tiles) {
                    set(cb,0,1,&t.viewport);
                    clip(cb,0,1,&t.scissor);
                    draw();
                }
                ++f->hud;
                if(hud->kind==detroitvr::StockHudKind::Screen)
                    f->text_clips.add(f->screen_regions.observe(f->size,packed->tiles,true));
                if(sample.pair) sample_graded_hud(sample,indexed,count,true,subrange);
                clip(cb,0,1,&hud->clip->original);
                set(cb,0,1,&hud->original);
                note_stock_hud(*hud);
                note_stock_hud(packed->right);
                return;
            }
            ++f->missed;
        }
    }
    if(sample.pair) sample_graded_hud(sample,indexed,count,false,subrange);
    set(cb,0,1,&hud->adjusted);
    if(clip) clip(cb,0,1,&hud->clip->adjusted);
    draw();
    if(clip) clip(cb,0,1,&hud->clip->original);
    set(cb,0,1,&hud->original);
    note_stock_hud(*hud);
}
} // namespace

extern "C" {

VKAPI_ATTR void VKAPI_CALL vkDestroyDevice(VkDevice device, const VkAllocationCallbacks* allocator);
VKAPI_ATTR void VKAPI_CALL vkGetDeviceQueue(VkDevice device, uint32_t queue_family_index, uint32_t queue_index, VkQueue* queue);
VKAPI_ATTR VkResult VKAPI_CALL vkCreateSwapchainKHR(VkDevice device, const VkSwapchainCreateInfoKHR* create_info, const VkAllocationCallbacks* allocator, VkSwapchainKHR* swapchain);
VKAPI_ATTR void VKAPI_CALL vkDestroySwapchainKHR(VkDevice device, VkSwapchainKHR swapchain, const VkAllocationCallbacks* allocator);
VKAPI_ATTR VkResult VKAPI_CALL vkGetSwapchainImagesKHR(VkDevice device, VkSwapchainKHR swapchain, uint32_t* image_count, VkImage* images);
VKAPI_ATTR VkResult VKAPI_CALL vkAcquireNextImageKHR(VkDevice device, VkSwapchainKHR swapchain, uint64_t timeout, VkSemaphore semaphore, VkFence fence, uint32_t* image_index);
VKAPI_ATTR VkResult VKAPI_CALL vkAcquireNextImage2KHR(VkDevice device, const VkAcquireNextImageInfoKHR* acquire_info, uint32_t* image_index);
VKAPI_ATTR VkResult VKAPI_CALL vkQueuePresentKHR(VkQueue queue, const VkPresentInfoKHR* present_info);
VKAPI_ATTR VkResult VKAPI_CALL vkCreateFence(VkDevice device,const VkFenceCreateInfo* info,
    const VkAllocationCallbacks* allocator,VkFence* fence);
VKAPI_ATTR void VKAPI_CALL vkDestroyFence(VkDevice device,VkFence fence,const VkAllocationCallbacks* allocator);
VKAPI_ATTR VkResult VKAPI_CALL vkResetFences(VkDevice device,uint32_t count,const VkFence* fences);
VKAPI_ATTR VkResult VKAPI_CALL vkGetFenceStatus(VkDevice device,VkFence fence);
VKAPI_ATTR VkResult VKAPI_CALL vkWaitForFences(VkDevice device,uint32_t count,const VkFence* fences,
    VkBool32 wait_all,uint64_t timeout);
VKAPI_ATTR VkResult VKAPI_CALL vkCreateSemaphore(VkDevice device, const VkSemaphoreCreateInfo* info, const VkAllocationCallbacks* allocator, VkSemaphore* semaphore);
VKAPI_ATTR void VKAPI_CALL vkDestroySemaphore(VkDevice device, VkSemaphore semaphore, const VkAllocationCallbacks* allocator);
VKAPI_ATTR VkResult VKAPI_CALL vkCreateImage(VkDevice device, const VkImageCreateInfo* create_info, const VkAllocationCallbacks* allocator, VkImage* image);
VKAPI_ATTR void VKAPI_CALL vkDestroyImage(VkDevice device, VkImage image, const VkAllocationCallbacks* allocator);
VKAPI_ATTR VkResult VKAPI_CALL vkCreateImageView(VkDevice device, const VkImageViewCreateInfo* create_info, const VkAllocationCallbacks* allocator, VkImageView* image_view);
VKAPI_ATTR void VKAPI_CALL vkDestroyImageView(VkDevice device, VkImageView image_view, const VkAllocationCallbacks* allocator);
VKAPI_ATTR VkResult VKAPI_CALL vkCreateSampler(VkDevice device, const VkSamplerCreateInfo* info, const VkAllocationCallbacks* allocator, VkSampler* sampler);
VKAPI_ATTR void VKAPI_CALL vkDestroySampler(VkDevice device, VkSampler sampler, const VkAllocationCallbacks* allocator);
VKAPI_ATTR VkResult VKAPI_CALL vkCreateRenderPass(VkDevice device, const VkRenderPassCreateInfo* create_info, const VkAllocationCallbacks* allocator, VkRenderPass* render_pass);
VKAPI_ATTR void VKAPI_CALL vkDestroyRenderPass(VkDevice device, VkRenderPass render_pass, const VkAllocationCallbacks* allocator);
VKAPI_ATTR VkResult VKAPI_CALL vkCreateFramebuffer(VkDevice device, const VkFramebufferCreateInfo* create_info, const VkAllocationCallbacks* allocator, VkFramebuffer* framebuffer);
VKAPI_ATTR void VKAPI_CALL vkDestroyFramebuffer(VkDevice device, VkFramebuffer framebuffer, const VkAllocationCallbacks* allocator);
VKAPI_ATTR VkResult VKAPI_CALL vkCreateShaderModule(VkDevice device, const VkShaderModuleCreateInfo* create_info, const VkAllocationCallbacks* allocator, VkShaderModule* shader_module);
VKAPI_ATTR void VKAPI_CALL vkDestroyShaderModule(VkDevice device, VkShaderModule shader_module, const VkAllocationCallbacks* allocator);
VKAPI_ATTR VkResult VKAPI_CALL vkCreateGraphicsPipelines(VkDevice device, VkPipelineCache pipeline_cache, uint32_t create_info_count, const VkGraphicsPipelineCreateInfo* create_infos, const VkAllocationCallbacks* allocator, VkPipeline* pipelines);
VKAPI_ATTR VkResult VKAPI_CALL vkCreateComputePipelines(VkDevice device, VkPipelineCache pipeline_cache, uint32_t create_info_count, const VkComputePipelineCreateInfo* create_infos, const VkAllocationCallbacks* allocator, VkPipeline* pipelines);
VKAPI_ATTR void VKAPI_CALL vkDestroyPipeline(VkDevice device, VkPipeline pipeline, const VkAllocationCallbacks* allocator);
VKAPI_ATTR VkResult VKAPI_CALL vkAllocateDescriptorSets(
    VkDevice device,
    const VkDescriptorSetAllocateInfo* allocate_info,
    VkDescriptorSet* descriptor_sets);
VKAPI_ATTR void VKAPI_CALL vkCmdFillBuffer(VkCommandBuffer command_buffer, VkBuffer destination, VkDeviceSize offset, VkDeviceSize size, uint32_t data);
VKAPI_ATTR void VKAPI_CALL vkCmdSetViewport(VkCommandBuffer command_buffer, uint32_t first, uint32_t count, const VkViewport* viewports);
VKAPI_ATTR void VKAPI_CALL vkCmdBeginConditionalRenderingEXT(VkCommandBuffer command_buffer, const VkConditionalRenderingBeginInfoEXT* begin);
VKAPI_ATTR void VKAPI_CALL vkCmdBeginQuery(VkCommandBuffer,VkQueryPool,uint32_t,VkQueryControlFlags);
VKAPI_ATTR void VKAPI_CALL vkCmdEndQuery(VkCommandBuffer,VkQueryPool,uint32_t);
VKAPI_ATTR void VKAPI_CALL vkCmdEndConditionalRenderingEXT(VkCommandBuffer);

VKAPI_ATTR void VKAPI_CALL vkCmdSetScissor(VkCommandBuffer command_buffer, uint32_t first, uint32_t count, const VkRect2D* scissors);
VKAPI_ATTR void VKAPI_CALL vkCmdBindIndexBuffer(VkCommandBuffer cb,VkBuffer b,VkDeviceSize off,VkIndexType type);
VKAPI_ATTR void VKAPI_CALL vkCmdSetLineWidth(VkCommandBuffer cb,float value);
VKAPI_ATTR void VKAPI_CALL vkCmdSetDepthBias(VkCommandBuffer cb,float constant,float clamp,float slope);
VKAPI_ATTR void VKAPI_CALL vkCmdSetBlendConstants(VkCommandBuffer cb,const float* values);
VKAPI_ATTR void VKAPI_CALL vkCmdSetDepthBounds(VkCommandBuffer cb,float minimum,float maximum);
VKAPI_ATTR void VKAPI_CALL vkCmdSetStencilCompareMask(VkCommandBuffer cb,VkStencilFaceFlags faces,uint32_t value);
VKAPI_ATTR void VKAPI_CALL vkCmdSetStencilWriteMask(VkCommandBuffer cb,VkStencilFaceFlags faces,uint32_t value);
VKAPI_ATTR void VKAPI_CALL vkCmdSetStencilReference(VkCommandBuffer cb,VkStencilFaceFlags faces,uint32_t value);
VKAPI_ATTR void VKAPI_CALL vkCmdBindIndexBuffer2(VkCommandBuffer cb,VkBuffer b,VkDeviceSize off,VkDeviceSize size,VkIndexType type);
VKAPI_ATTR void VKAPI_CALL vkCmdBindIndexBuffer2KHR(VkCommandBuffer cb,VkBuffer b,VkDeviceSize off,VkDeviceSize size,VkIndexType type);
VKAPI_ATTR void VKAPI_CALL vkCmdSetViewportWithCount(VkCommandBuffer cb,uint32_t count,const VkViewport* values);
VKAPI_ATTR void VKAPI_CALL vkCmdSetViewportWithCountEXT(VkCommandBuffer cb,uint32_t count,const VkViewport* values);
VKAPI_ATTR void VKAPI_CALL vkCmdSetScissorWithCount(VkCommandBuffer cb,uint32_t count,const VkRect2D* values);
VKAPI_ATTR void VKAPI_CALL vkCmdSetScissorWithCountEXT(VkCommandBuffer cb,uint32_t count,const VkRect2D* values);
VKAPI_ATTR void VKAPI_CALL vkCmdSetDepthBias2EXT(VkCommandBuffer cb,const VkDepthBiasInfoEXT* values);
VKAPI_ATTR void VKAPI_CALL vkCmdBindVertexBuffers(VkCommandBuffer command_buffer, uint32_t first,
    uint32_t count, const VkBuffer* buffers, const VkDeviceSize* offsets);
VKAPI_ATTR void VKAPI_CALL vkCmdBindVertexBuffers2(VkCommandBuffer command_buffer, uint32_t first,
    uint32_t count, const VkBuffer* buffers, const VkDeviceSize* offsets, const VkDeviceSize* sizes, const VkDeviceSize* strides);
VKAPI_ATTR void VKAPI_CALL vkCmdBindVertexBuffers2EXT(VkCommandBuffer command_buffer, uint32_t first,
    uint32_t count, const VkBuffer* buffers, const VkDeviceSize* offsets, const VkDeviceSize* sizes, const VkDeviceSize* strides);
VKAPI_ATTR void VKAPI_CALL vkCmdCopyImageToBuffer(VkCommandBuffer command_buffer, VkImage source, VkImageLayout layout, VkBuffer destination, uint32_t region_count, const VkBufferImageCopy* regions);
VKAPI_ATTR VkResult VKAPI_CALL vkCreateDescriptorPool(VkDevice device,
    const VkDescriptorPoolCreateInfo* create_info, const VkAllocationCallbacks* allocator, VkDescriptorPool* pool);
VKAPI_ATTR VkResult VKAPI_CALL vkBindImageMemory(VkDevice device, VkImage image, VkDeviceMemory memory, VkDeviceSize offset);
VKAPI_ATTR void VKAPI_CALL vkCmdCopyQueryPoolResults(VkCommandBuffer command_buffer, VkQueryPool query_pool,
    uint32_t first_query, uint32_t query_count, VkBuffer destination, VkDeviceSize offset, VkDeviceSize stride, VkQueryResultFlags flags);
VKAPI_ATTR VkResult VKAPI_CALL vkFreeDescriptorSets(
    VkDevice device,
    VkDescriptorPool descriptor_pool,
    uint32_t descriptor_set_count,
    const VkDescriptorSet* descriptor_sets);
VKAPI_ATTR VkResult VKAPI_CALL vkResetDescriptorPool(
    VkDevice device,
    VkDescriptorPool descriptor_pool,
    VkDescriptorPoolResetFlags flags);
VKAPI_ATTR void VKAPI_CALL vkDestroyDescriptorPool(
    VkDevice device,
    VkDescriptorPool descriptor_pool,
    const VkAllocationCallbacks* allocator);
VKAPI_ATTR VkResult VKAPI_CALL vkCreateDescriptorSetLayout(
    VkDevice device,
    const VkDescriptorSetLayoutCreateInfo* create_info,
    const VkAllocationCallbacks* allocator,
    VkDescriptorSetLayout* set_layout);
VKAPI_ATTR void VKAPI_CALL vkDestroyDescriptorSetLayout(
    VkDevice device,
    VkDescriptorSetLayout set_layout,
    const VkAllocationCallbacks* allocator);
VKAPI_ATTR VkResult VKAPI_CALL vkCreatePipelineLayout(
    VkDevice device,
    const VkPipelineLayoutCreateInfo* create_info,
    const VkAllocationCallbacks* allocator,
    VkPipelineLayout* pipeline_layout);
VKAPI_ATTR void VKAPI_CALL vkDestroyPipelineLayout(
    VkDevice device,
    VkPipelineLayout pipeline_layout,
    const VkAllocationCallbacks* allocator);
VKAPI_ATTR VkResult VKAPI_CALL vkCreateCommandPool(VkDevice device,const VkCommandPoolCreateInfo* info,
    const VkAllocationCallbacks* allocator,VkCommandPool* pool);
VKAPI_ATTR VkResult VKAPI_CALL vkAllocateCommandBuffers(
    VkDevice device,
    const VkCommandBufferAllocateInfo* allocate_info,
    VkCommandBuffer* command_buffers);
VKAPI_ATTR void VKAPI_CALL vkFreeCommandBuffers(
    VkDevice device,
    VkCommandPool command_pool,
    uint32_t command_buffer_count,
    const VkCommandBuffer* command_buffers);
VKAPI_ATTR VkResult VKAPI_CALL vkResetCommandBuffer(
    VkCommandBuffer command_buffer,
    VkCommandBufferResetFlags flags);
VKAPI_ATTR VkResult VKAPI_CALL vkResetCommandPool(
    VkDevice device,
    VkCommandPool command_pool,
    VkCommandPoolResetFlags flags);
VKAPI_ATTR void VKAPI_CALL vkDestroyCommandPool(
    VkDevice device,
    VkCommandPool command_pool,
    const VkAllocationCallbacks* allocator);
VKAPI_ATTR VkResult VKAPI_CALL vkBeginCommandBuffer(VkCommandBuffer command_buffer, const VkCommandBufferBeginInfo* begin_info);
VKAPI_ATTR VkResult VKAPI_CALL vkEndCommandBuffer(VkCommandBuffer command_buffer);
VKAPI_ATTR void VKAPI_CALL vkCmdBeginRenderPass(VkCommandBuffer command_buffer, const VkRenderPassBeginInfo* begin_info, VkSubpassContents contents);
VKAPI_ATTR void VKAPI_CALL vkCmdEndRenderPass(VkCommandBuffer command_buffer);
VKAPI_ATTR void VKAPI_CALL vkCmdPipelineBarrier(VkCommandBuffer command_buffer, VkPipelineStageFlags source_stages, VkPipelineStageFlags destination_stages, VkDependencyFlags flags, uint32_t memory_count, const VkMemoryBarrier* memory, uint32_t buffer_count, const VkBufferMemoryBarrier* buffers, uint32_t image_count, const VkImageMemoryBarrier* images);
VKAPI_ATTR void VKAPI_CALL vkCmdWaitEvents(VkCommandBuffer command_buffer, uint32_t event_count, const VkEvent* events, VkPipelineStageFlags source_stages, VkPipelineStageFlags destination_stages, uint32_t memory_count, const VkMemoryBarrier* memory, uint32_t buffer_count, const VkBufferMemoryBarrier* buffers, uint32_t image_count, const VkImageMemoryBarrier* images);
VKAPI_ATTR void VKAPI_CALL vkCmdSetEvent(VkCommandBuffer cb,VkEvent event,VkPipelineStageFlags stages);
VKAPI_ATTR void VKAPI_CALL vkCmdResetEvent(VkCommandBuffer cb,VkEvent event,VkPipelineStageFlags stages);
VKAPI_ATTR void VKAPI_CALL vkCmdCopyImage(VkCommandBuffer command_buffer, VkImage source, VkImageLayout source_layout, VkImage destination, VkImageLayout destination_layout, uint32_t region_count, const VkImageCopy* regions);
VKAPI_ATTR void VKAPI_CALL vkCmdBlitImage(VkCommandBuffer command_buffer, VkImage source, VkImageLayout source_layout, VkImage destination, VkImageLayout destination_layout, uint32_t region_count, const VkImageBlit* regions, VkFilter filter);
VKAPI_ATTR void VKAPI_CALL vkCmdResolveImage(VkCommandBuffer command_buffer, VkImage source, VkImageLayout source_layout, VkImage destination, VkImageLayout destination_layout, uint32_t region_count, const VkImageResolve* regions);
VKAPI_ATTR void VKAPI_CALL vkCmdNextSubpass(VkCommandBuffer command_buffer, VkSubpassContents contents);
VKAPI_ATTR void VKAPI_CALL vkCmdClearColorImage(VkCommandBuffer command_buffer, VkImage image, VkImageLayout layout, const VkClearColorValue* color, uint32_t range_count, const VkImageSubresourceRange* ranges);
VKAPI_ATTR void VKAPI_CALL vkCmdClearDepthStencilImage(VkCommandBuffer command_buffer, VkImage image, VkImageLayout layout, const VkClearDepthStencilValue* depth_stencil, uint32_t range_count, const VkImageSubresourceRange* ranges);
VKAPI_ATTR void VKAPI_CALL vkCmdCopyBufferToImage(VkCommandBuffer command_buffer, VkBuffer source, VkImage destination, VkImageLayout layout, uint32_t region_count, const VkBufferImageCopy* regions);
VKAPI_ATTR void VKAPI_CALL vkCmdClearAttachments(VkCommandBuffer command_buffer, uint32_t attachment_count, const VkClearAttachment* attachments, uint32_t rect_count, const VkClearRect* rectangles);
VKAPI_ATTR void VKAPI_CALL vkUpdateDescriptorSets(
    VkDevice device,
    uint32_t descriptor_write_count,
    const VkWriteDescriptorSet* descriptor_writes,
    uint32_t descriptor_copy_count,
    const VkCopyDescriptorSet* descriptor_copies);
static VKAPI_ATTR void VKAPI_CALL stock_device_update(VkDevice,uint32_t,const VkWriteDescriptorSet*,
    uint32_t,const VkCopyDescriptorSet*);
VKAPI_ATTR void VKAPI_CALL vkCmdBindDescriptorSets(
    VkCommandBuffer command_buffer,
    VkPipelineBindPoint pipeline_bind_point,
    VkPipelineLayout layout,
    uint32_t first_set,
    uint32_t descriptor_set_count,
    const VkDescriptorSet* descriptor_sets,
    uint32_t dynamic_offset_count,
    const uint32_t* dynamic_offsets);
VKAPI_ATTR void VKAPI_CALL vkCmdBindPipeline(
    VkCommandBuffer command_buffer,
    VkPipelineBindPoint pipeline_bind_point,
    VkPipeline pipeline);
VKAPI_ATTR void VKAPI_CALL vkCmdDraw(
    VkCommandBuffer command_buffer,
    uint32_t vertex_count,
    uint32_t instance_count,
    uint32_t first_vertex,
    uint32_t first_instance);
VKAPI_ATTR void VKAPI_CALL vkCmdDrawIndexed(
    VkCommandBuffer command_buffer,
    uint32_t index_count,
    uint32_t instance_count,
    uint32_t first_index,
    int32_t vertex_offset,
    uint32_t first_instance);
VKAPI_ATTR void VKAPI_CALL vkCmdDrawIndirect(
    VkCommandBuffer command_buffer,
    VkBuffer buffer,
    VkDeviceSize offset,
    uint32_t draw_count,
    uint32_t stride);
VKAPI_ATTR void VKAPI_CALL vkCmdDrawIndexedIndirect(
    VkCommandBuffer command_buffer,
    VkBuffer buffer,
    VkDeviceSize offset,
    uint32_t draw_count,
    uint32_t stride);
VKAPI_ATTR void VKAPI_CALL vkCmdDispatch(
    VkCommandBuffer command_buffer,
    uint32_t group_count_x,
    uint32_t group_count_y,
    uint32_t group_count_z);
VKAPI_ATTR void VKAPI_CALL vkCmdDispatchIndirect(
    VkCommandBuffer command_buffer,
    VkBuffer buffer,
    VkDeviceSize offset);
VKAPI_ATTR void VKAPI_CALL vkCmdExecuteCommands(
    VkCommandBuffer command_buffer,
    uint32_t command_buffer_count,
    const VkCommandBuffer* command_buffers);
VKAPI_ATTR VkResult VKAPI_CALL vkCreateBuffer(
    VkDevice device,
    const VkBufferCreateInfo* create_info,
    const VkAllocationCallbacks* allocator,
    VkBuffer* buffer);
VKAPI_ATTR void VKAPI_CALL vkDestroyBuffer(VkDevice device, VkBuffer buffer, const VkAllocationCallbacks* allocator);
VKAPI_ATTR VkResult VKAPI_CALL vkAllocateMemory(
    VkDevice device,
    const VkMemoryAllocateInfo* allocate_info,
    const VkAllocationCallbacks* allocator,
    VkDeviceMemory* memory);
VKAPI_ATTR void VKAPI_CALL vkFreeMemory(VkDevice device, VkDeviceMemory memory, const VkAllocationCallbacks* allocator);
VKAPI_ATTR VkResult VKAPI_CALL vkBindBufferMemory(
    VkDevice device,
    VkBuffer buffer,
    VkDeviceMemory memory,
    VkDeviceSize memory_offset);
VKAPI_ATTR VkResult VKAPI_CALL vkMapMemory(
    VkDevice device,
    VkDeviceMemory memory,
    VkDeviceSize offset,
    VkDeviceSize size,
    VkMemoryMapFlags flags,
    void** mapped_data);
VKAPI_ATTR void VKAPI_CALL vkUnmapMemory(VkDevice device, VkDeviceMemory memory);
VKAPI_ATTR VkResult VKAPI_CALL vkFlushMappedMemoryRanges(
    VkDevice device,
    uint32_t memory_range_count,
    const VkMappedMemoryRange* memory_ranges);
VKAPI_ATTR VkResult VKAPI_CALL vkQueueSubmit(
    VkQueue queue,
    uint32_t submit_count,
    const VkSubmitInfo* submits,
    VkFence fence);
VKAPI_ATTR void VKAPI_CALL vkCmdCopyBuffer(
    VkCommandBuffer command_buffer,
    VkBuffer source,
    VkBuffer destination,
    uint32_t region_count,
    const VkBufferCopy* regions);
VKAPI_ATTR void VKAPI_CALL vkCmdPushConstants(
    VkCommandBuffer command_buffer,
    VkPipelineLayout layout,
    VkShaderStageFlags stage_flags,
    uint32_t offset,
    uint32_t size,
    const void* values);
VKAPI_ATTR void VKAPI_CALL vkCmdUpdateBuffer(
    VkCommandBuffer command_buffer,
    VkBuffer destination,
    VkDeviceSize destination_offset,
    VkDeviceSize data_size,
    const void* data);

VKAPI_ATTR VkResult VKAPI_CALL vkCreateInstance(const VkInstanceCreateInfo* create_info, const VkAllocationCallbacks* allocator, VkInstance* instance) {
    if (create_info == nullptr || instance == nullptr) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    auto* link_info = detroitvr::find_instance_link_info(create_info);
    if (link_info == nullptr || link_info->u.pLayerInfo == nullptr) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    auto* layer_link = link_info->u.pLayerInfo;
    const auto next_gipa = layer_link->pfnNextGetInstanceProcAddr;
    const auto next_create_instance = reinterpret_cast<PFN_vkCreateInstance>(next_gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    link_info->u.pLayerInfo = layer_link->pNext;
    if (next_create_instance == nullptr) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    const auto& config = LayerState::instance().config();
    // OpenVR may create an internal Vulkan instance after Detroit reaches its
    // first present. Only the first, game-owned instance may receive the
    // launcher preflight extensions; touching OpenVR's own instance is unsafe.
    const bool is_game_instance = config.enabled && !LayerState::instance().has_observed_instance()
        && !LayerState::instance().is_auxiliary_runtime_call();
    const auto height=is_game_instance && config.uses_openxr() && config.uses_stock_stereo()
        ? detroitvr::output::request() : 0u;
    auto required=config.openvr_instance_extensions;
    if(height) {
        required.clear();
        for(auto name:detroitvr::output::instance_extensions) required.emplace_back(name);
    }
    const auto extension_names = is_game_instance && (!config.uses_openxr() || height)
        ? detroitvr::merge_extensions(create_info->enabledExtensionCount, create_info->ppEnabledExtensionNames, required)
        : std::vector<const char*>{};
    VkInstanceCreateInfo adjusted_create_info = *create_info;
    if (!extension_names.empty()) {
        adjusted_create_info.enabledExtensionCount = static_cast<uint32_t>(extension_names.size());
        adjusted_create_info.ppEnabledExtensionNames = extension_names.data();
        log_extensions("instance", required);
    }
    // Only the launcher talks to OpenVR before creation. The layer receives
    // the preflight extension list and preserves Detroit's boot ordering.
    const auto result = next_create_instance(&adjusted_create_info, allocator, instance);
    if (result == VK_SUCCESS) {
        LayerState::instance().add_instance(InstanceState{*instance, next_gipa,
            create_info->pApplicationInfo ? create_info->pApplicationInfo->apiVersion : 0u,height}, is_game_instance);
        if (config.enabled) {
            detroitvr::log::write(
                detroitvr::log::Level::Info,
                is_game_instance ? "Observed Detroit Vulkan instance creation" : "Observed auxiliary Vulkan instance creation");
        }
    }
    return result;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyInstance(VkInstance instance, const VkAllocationCallbacks* allocator) {
    const auto state = LayerState::instance().get_instance(instance);
    if (state == nullptr) {
        return;
    }
    const auto destroy_instance = reinterpret_cast<PFN_vkDestroyInstance>(state->next_get_instance_proc_addr(instance, "vkDestroyInstance"));
    LayerState::instance().remove_instance(instance);
    if (destroy_instance != nullptr) {
        destroy_instance(instance, allocator);
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateDevice(VkPhysicalDevice physical_device, const VkDeviceCreateInfo* create_info, const VkAllocationCallbacks* allocator, VkDevice* device) {
    if (create_info == nullptr || device == nullptr) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    auto* link_info = detroitvr::find_device_layer_info(create_info,VK_LAYER_LINK_INFO);
    if (link_info == nullptr || link_info->u.pLayerInfo == nullptr) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    auto* layer_link = link_info->u.pLayerInfo;
    const auto next_gipa = layer_link->pfnNextGetInstanceProcAddr;
    const auto next_gdpa = layer_link->pfnNextGetDeviceProcAddr;
    const auto* loader_data=detroitvr::find_device_layer_info(create_info,VK_LOADER_DATA_CALLBACK);
    const auto set_loader_data=loader_data ? loader_data->u.pfnSetDeviceLoaderData : nullptr;
    const auto next_create_device = reinterpret_cast<PFN_vkCreateDevice>(next_gipa(VK_NULL_HANDLE, "vkCreateDevice"));
    link_info->u.pLayerInfo = layer_link->pNext;
    if (next_create_device == nullptr) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    const auto& config = LayerState::instance().config();
    const bool is_game_device = config.enabled && !LayerState::instance().has_primary_device()
        && !LayerState::instance().is_auxiliary_runtime_call();
    const auto game_instance = is_game_device ? LayerState::instance().latest_instance() : VK_NULL_HANDLE;
    if (is_game_device && !config.uses_openxr() && (config.monoscopic_preview || config.external_scene_copy)) {
        // Initializing OpenVR here is safe, but querying GetOutputDevice with
        // Detroit's instance is not: WMR returns an opaque device wrapper
        // which is not part of the game's physical-device enumeration.
        OpenVRRuntimeCallScope openvr_call{};
        if (LayerState::instance().ensure_openvr()) {
            detroitvr::log::write(
                detroitvr::log::Level::Info,
                "OpenVR scene runtime initialized before Detroit's primary Vulkan device creation; output-device probing is disabled for WMR safety");
        } else {
            detroitvr::log::write(
                detroitvr::log::Level::Warning,
                "OpenVR scene runtime was unavailable before Detroit's Vulkan device creation; presentation will remain fail-safe");
        }
    }
    if (is_game_device) {
        log_device_identity(next_gipa, game_instance, physical_device, config);
    }
    auto requested_device_extensions = !config.uses_openxr() ? config.openvr_device_extensions : std::vector<std::string>{};
    detroitvr::gpu::Access access;
    if(config.enabled && is_game_device && config.uses_openxr() && config.uses_stock_stereo() &&
       GetEnvironmentVariableW(L"DETROITVR_GPU_COPY",nullptr,0)) {
        if(auto instance=LayerState::instance().get_instance(game_instance))
            access=detroitvr::gpu::probe(game_instance,instance->api_version,next_gipa,physical_device);
        if(access.enabled) for(auto name:detroitvr::gpu::required) requested_device_extensions.emplace_back(name);
        else detroitvr::log::write(detroitvr::log::Level::Info,"GPU copy: no game external-memory support; using host");
    }
    if (config.enabled && is_game_device && !config.uses_openxr() && config.external_scene_copy) {
        append_scene_copy_extensions(next_gipa, physical_device, requested_device_extensions);
    }
    // Qualify application fences before the layer requests presentation
    // scaling. We never add present fences or replace any fence payloads.
    bool scale_output=false;
    unsigned output_height{};
    if(is_game_device) if(auto inst=LayerState::instance().get_instance(game_instance);inst && inst->output_height) {
        scale_output=ordinary_upload_fences(*create_info) &&
            detroitvr::output::device_support(*inst,physical_device,*create_info,output_height);
        if(scale_output) requested_device_extensions.emplace_back(VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
        else detroitvr::log::write(detroitvr::log::Level::Warning,
            "Native output: device scaling unsupported, using desktop resolution");
    }
    const auto extension_names = config.enabled && is_game_device
        ? detroitvr::merge_extensions(create_info->enabledExtensionCount, create_info->ppEnabledExtensionNames, requested_device_extensions)
        : std::vector<const char*>{};
    VkDeviceCreateInfo adjusted_create_info = *create_info;
    VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT scaling{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT,
        const_cast<void*>(create_info->pNext),VK_TRUE};
    if(scale_output) adjusted_create_info.pNext=&scaling;
    if (!extension_names.empty()) {
        adjusted_create_info.enabledExtensionCount = static_cast<uint32_t>(extension_names.size());
        adjusted_create_info.ppEnabledExtensionNames = extension_names.data();
        log_extensions("device", requested_device_extensions);
    }
    mv::Request multiview_request;
    atlas::ProbeFeature cacheProbe;
    bool useProbe=false;
    if(is_game_device && config.enabled && config.uses_openxr() && atlas::enabled())
        if(auto inst=LayerState::instance().get_instance(game_instance)) {
            multiview_request.prepare(game_instance,next_gipa,physical_device,inst->api_version,adjusted_create_info,
                                      scale_output ? output_height : 0);
            useProbe=cacheProbe.prepare(game_instance,next_gipa,physical_device,inst->api_version,adjusted_create_info);
        }
    const auto result = next_create_device(physical_device, &adjusted_create_info, allocator, device);
    if (result != VK_SUCCESS) {
        return result;
    }

    DeviceState state{};
    state.instance = game_instance;
    state.device = *device;
    state.physical_device = physical_device;
    state.gpu_access=access;
    state.output_scaling=scale_output;
    state.output_height=output_height;
    if(is_game_device && config.enabled && config.uses_openxr() && config.uses_stock_stereo()) {
        wchar_t preset[2]{};
        if(GetEnvironmentVariableW(L"DETROITVR_TEXTURES",preset,2)==1 && preset[0]>=L'1' && preset[0]<=L'4') {
            const auto props=reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(next_gipa(game_instance,"vkGetPhysicalDeviceProperties"));
            if(props && detroitvr::private_camera_device_feature(adjusted_create_info,&VkPhysicalDeviceFeatures::samplerAnisotropy)) {
                VkPhysicalDeviceProperties p{};
                props(physical_device,&p);
                state.textures={unsigned(preset[0]-L'0'),p.limits.maxSamplerAnisotropy,p.limits.maxSamplerLodBias};
            } else detroitvr::log::write(detroitvr::log::Level::Warning,"Texture filter: anisotropy not enabled by game; using stock");
        }
    }
    state.precise_coverage_enabled=detroitvr::PrivateReflectionCoverage::enabled(adjusted_create_info);
    if(config.uses_stock_stereo()) {
        bool multiview=false;
        for(auto* f=reinterpret_cast<const VkBaseInStructure*>(adjusted_create_info.pNext);f;f=f->pNext) {
            if(f->sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES)
                multiview|=reinterpret_cast<const VkPhysicalDeviceMultiviewFeatures*>(f)->multiview!=VK_FALSE;
            if(f->sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES)
                multiview|=reinterpret_cast<const VkPhysicalDeviceVulkan11Features*>(f)->multiview!=VK_FALSE;
        }
        detroitvr::log::write(detroitvr::log::Level::Info,multiview ?
            "Stock device creation multiviewEnabled=1" : "Stock device creation multiviewEnabled=0");
    }
    state.independent_blend_enabled=detroitvr::private_camera_device_feature(adjusted_create_info,&VkPhysicalDeviceFeatures::independentBlend);
    if (game_instance && config.private_camera_resource_tracking) {
        const auto memory_properties=reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
            next_gipa(game_instance,"vkGetPhysicalDeviceMemoryProperties"));
        if (memory_properties) memory_properties(physical_device,&state.memory_properties);
    }
    if(game_instance && config.stock_eye_matrix_sync) {
        const auto query=reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
            next_gipa(game_instance,"vkGetPhysicalDeviceQueueFamilyProperties"));
        uint32_t count{};
        if(query) query(physical_device,&count,nullptr);
        if(count && count<=64) {
            state.stock_sync_families.resize(count);
            query(physical_device,&count,state.stock_sync_families.data());
            state.stock_sync_families.resize(count);
        }
    }
    state.next_get_device_proc_addr = next_gdpa;
    state.set_loader_data = set_loader_data;
    state.destroy_device = reinterpret_cast<PFN_vkDestroyDevice>(next_gdpa(*device, "vkDestroyDevice"));
    state.get_device_queue = reinterpret_cast<PFN_vkGetDeviceQueue>(next_gdpa(*device, "vkGetDeviceQueue"));
    state.get_device_queue2 = reinterpret_cast<PFN_vkGetDeviceQueue2>(next_gdpa(*device, "vkGetDeviceQueue2"));
    state.create_swapchain = reinterpret_cast<PFN_vkCreateSwapchainKHR>(next_gdpa(*device, "vkCreateSwapchainKHR"));
    state.destroy_swapchain = reinterpret_cast<PFN_vkDestroySwapchainKHR>(next_gdpa(*device, "vkDestroySwapchainKHR"));
    state.get_swapchain_images = reinterpret_cast<PFN_vkGetSwapchainImagesKHR>(next_gdpa(*device, "vkGetSwapchainImagesKHR"));
    state.acquire_next_image = reinterpret_cast<PFN_vkAcquireNextImageKHR>(next_gdpa(*device, "vkAcquireNextImageKHR"));
    state.queue_present = reinterpret_cast<PFN_vkQueuePresentKHR>(next_gdpa(*device, "vkQueuePresentKHR"));
    LayerState::instance().add_device(std::move(state), is_game_device);
    const bool is_primary_device = LayerState::instance().is_primary_device(*device);
    if(is_primary_device && atlas::enabled()) if(auto dev=LayerState::instance().get_device(*device)) {
        mv::open(*dev,multiview_request);
        atlas::open(*dev,game_instance && next_gipa ? reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
            next_gipa(game_instance,"vkGetPhysicalDeviceProperties")) : nullptr,useProbe);
    }
#ifdef DETROITVR_PROFILE
    if (is_primary_device && config.enabled && config.uses_stock_stereo()) {
        detroitvr::profile::start();
        detroitvr::log::write(detroitvr::log::Level::Info,"Tracy 0.13.1 local on-demand client enabled");
    }
#endif
    if (is_primary_device && config.private_camera_resource_tracking) {
        const bool ordinary=scale_output || ordinary_upload_fences(adjusted_create_info);
        if(upload_fences_enabled(config) && ordinary)
            g_upload_fences.begin_device(*device);
        wchar_t timing_flag[2]{};
        const bool flat_profile=LayerState::instance().scene_zone_tracing() &&
            GetEnvironmentVariableW(L"DETROITVR_TRACE_PROFILE",timing_flag,2)==1 && timing_flag[0]==L'1';
        detroitvr::flat_recorder::detailed_skinning_audit.store(flat_profile,std::memory_order_relaxed);
        detroitvr::flat_recorder::enabled.store(LayerState::instance().recorder_profiling_requested() || flat_profile,
            std::memory_order_relaxed);
        LayerState::instance().private_camera_resources().reset();
        VkPhysicalDeviceProperties device_properties{};
        if(game_instance) if(const auto properties=reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
            next_gipa(game_instance,"vkGetPhysicalDeviceProperties")))
            properties(physical_device,&device_properties);
        if(config.uses_stock_stereo()) {
            auto& resources=LayerState::instance().private_camera_resources();
            const bool robust=detroitvr::private_camera_device_feature(adjusted_create_info,
                &VkPhysicalDeviceFeatures::robustBufferAccess);
            resources.enable_stock_sample_filter(2,robust,detroitvr::StockMarkerLimits::from(device_properties.limits));
            detroitvr::log::write(detroitvr::log::Level::Info,robust ?
                "Stock AFR: bounded matrix lanes, device robust buffer access enabled." :
                "Stock AFR: strict matrix descriptor bounds, robust buffer access not enabled.");
            if(ordinary) {
                const auto map=reinterpret_cast<PFN_vkMapMemory>(next_gdpa(*device,"vkMapMemory"));
                const auto unmap=reinterpret_cast<PFN_vkUnmapMemory>(next_gdpa(*device,"vkUnmapMemory"));
                if(map && unmap && map!=vkMapMemory && unmap!=vkUnmapMemory) {
                    resources.configure_stock_selector_read(*device,map,unmap);
                    detroitvr::log::write(detroitvr::log::Level::Info,"Stock AFR: exact coherent selector reads, no background unmap watches.");
                }
            }
        }
        if(config.uses_private_stereo() || config.stock_eye_gpu_audit)
            LayerState::instance().private_camera_resources().enable_material_uploads();
        wchar_t viewport_trace_flag[2]{};
        if(config.stock_eye_gpu_audit ||
            (GetEnvironmentVariableW(L"DETROITVR_VIEWPORT_TRACE",viewport_trace_flag,2)==1 && viewport_trace_flag[0]==L'1'))
            LayerState::instance().private_camera_resources().enable_viewport_trace();
        LayerState::instance().private_camera_resources().configure_image_aliasing(adjusted_create_info,
            device_properties.limits.bufferImageGranularity);
        LayerState::instance().reset_private_image_dependencies();
        if(LayerState::instance().scene_zone_tracing() && !config.private_camera_native_tracking) {
            auto guard=LayerState::instance().private_camera_resources().lock();
            const auto installed=LayerState::instance().get_device(*device);
            if(installed) g_skinning_readback.initialize(*device,next_gdpa,installed->memory_properties,adjusted_create_info,
                LayerState::instance().private_camera_resources());
        }
        if(!g_skinning_readback.only(*device)) {
            if(fixed_draw_observation(config)) LayerState::instance().private_camera_resources().enable_draw_journal(
                LayerState::instance().scene_zone_tracing());
            if(!config.private_camera_zone_shader_pack.empty())
                LayerState::instance().private_camera_resources().enable_packed_writer_sources();
        }
    }
    if (is_primary_device) {
        // Resource ownership is established before Detroit's first present.
        // Arm the opt-in camera tracker now so long-lived mapped UBOs are not
        // missed while the renderer is still bootstrapping.
        LayerState::instance().apply_vulkan_camera_binding_probe();
        LayerState::instance().apply_ui_overlay_probe();
    }
    if (config.enabled) {
        detroitvr::log::write(
            detroitvr::log::Level::Info,
            is_primary_device ? "Observed Detroit Vulkan device creation" : "Observed auxiliary Vulkan device creation");
    }

    // The flat trace stays in the loader's dispatch chain. Shader creation
    // from an outer pipeline-cache layer may carry that layer's device;
    // forwarding it into the application's import trampoline is unsafe.
    if (is_primary_device && LayerState::instance().config().enabled && !LayerState::instance().scene_zone_tracing()) {
        // Direct imports must be observed because Detroit does not route every
        // present through vkGetDeviceProcAddr. The wrappers themselves forward
        // through the layer's verified next dispatch, never the IAT target.
        const std::array iat_bindings{
            detroitvr::IatHookBinding{"vkGetDeviceQueue", reinterpret_cast<void*>(vkGetDeviceQueue)},
            detroitvr::IatHookBinding{"vkCreateSwapchainKHR", reinterpret_cast<void*>(vkCreateSwapchainKHR)},
            detroitvr::IatHookBinding{"vkDestroySwapchainKHR", reinterpret_cast<void*>(vkDestroySwapchainKHR)},
            detroitvr::IatHookBinding{"vkGetSwapchainImagesKHR", reinterpret_cast<void*>(vkGetSwapchainImagesKHR)},
            detroitvr::IatHookBinding{"vkAcquireNextImageKHR", reinterpret_cast<void*>(vkAcquireNextImageKHR)},
            detroitvr::IatHookBinding{"vkAcquireNextImage2KHR", reinterpret_cast<void*>(vkAcquireNextImage2KHR), false},
            detroitvr::IatHookBinding{"vkQueuePresentKHR", reinterpret_cast<void*>(vkQueuePresentKHR)},
        };
        const auto& runtime_config = LayerState::instance().config();
        detroitvr::IatHookPlan combined_hooks;
        const auto install_selected_hooks = [&](const detroitvr::IatHookBinding* bindings, std::size_t count) {
            if (runtime_config.private_camera_resource_tracking) return combined_hooks.add({bindings, count});
            return detroitvr::IatBridge::instance().install_vulkan_device_hooks(bindings, count);
        };
        if (runtime_config.private_camera_resource_tracking) {
            if(g_upload_fences.active(*device)) {
                const std::array fence_bindings{
                    detroitvr::IatHookBinding{"vkCreateFence",reinterpret_cast<void*>(vkCreateFence),false},
                    detroitvr::IatHookBinding{"vkDestroyFence",reinterpret_cast<void*>(vkDestroyFence),false},
                    detroitvr::IatHookBinding{"vkResetFences",reinterpret_cast<void*>(vkResetFences),false},
                    detroitvr::IatHookBinding{"vkGetFenceStatus",reinterpret_cast<void*>(vkGetFenceStatus),false},
                    detroitvr::IatHookBinding{"vkWaitForFences",reinterpret_cast<void*>(vkWaitForFences),false},
                };
                if(!combined_hooks.add(fence_bindings)) g_upload_fences.end_device(*device);
            }
            if(runtime_config.stock_eye_matrix_sync) {
                const std::array pool_binding{detroitvr::IatHookBinding{
                    "vkCreateCommandPool",reinterpret_cast<void*>(vkCreateCommandPool),false}};
                combined_hooks.add(pool_binding);
            }
            if(fixed_draw_observation(runtime_config)) {
                const std::array raster_bindings{
                detroitvr::IatHookBinding{"vkCmdBindIndexBuffer",reinterpret_cast<void*>(vkCmdBindIndexBuffer),false},
                detroitvr::IatHookBinding{"vkCmdSetLineWidth",reinterpret_cast<void*>(vkCmdSetLineWidth),false},
                detroitvr::IatHookBinding{"vkCmdSetDepthBias",reinterpret_cast<void*>(vkCmdSetDepthBias),false},
                detroitvr::IatHookBinding{"vkCmdSetBlendConstants",reinterpret_cast<void*>(vkCmdSetBlendConstants),false},
                detroitvr::IatHookBinding{"vkCmdSetDepthBounds",reinterpret_cast<void*>(vkCmdSetDepthBounds),false},
                detroitvr::IatHookBinding{"vkCmdSetStencilCompareMask",reinterpret_cast<void*>(vkCmdSetStencilCompareMask),false},
                detroitvr::IatHookBinding{"vkCmdSetStencilWriteMask",reinterpret_cast<void*>(vkCmdSetStencilWriteMask),false},
                detroitvr::IatHookBinding{"vkCmdSetStencilReference",reinterpret_cast<void*>(vkCmdSetStencilReference),false},
                };
                if(!install_selected_hooks(raster_bindings.data(),raster_bindings.size()))
                    LayerState::instance().private_camera_resources().unsupported();
            }
            const std::array private_resource_bindings{
                detroitvr::IatHookBinding{"vkCreateSemaphore", reinterpret_cast<void*>(vkCreateSemaphore), false},
                detroitvr::IatHookBinding{"vkDestroySemaphore", reinterpret_cast<void*>(vkDestroySemaphore), false},
                detroitvr::IatHookBinding{"vkCmdWaitEvents", reinterpret_cast<void*>(vkCmdWaitEvents), false},
                detroitvr::IatHookBinding{"vkCmdBindVertexBuffers", reinterpret_cast<void*>(vkCmdBindVertexBuffers), false},
                detroitvr::IatHookBinding{"vkCmdBindVertexBuffers2", reinterpret_cast<void*>(vkCmdBindVertexBuffers2), false},
                detroitvr::IatHookBinding{"vkCmdBindVertexBuffers2EXT", reinterpret_cast<void*>(vkCmdBindVertexBuffers2EXT), false},
                detroitvr::IatHookBinding{"vkCreateSampler", reinterpret_cast<void*>(vkCreateSampler), false},
                detroitvr::IatHookBinding{"vkDestroySampler", reinterpret_cast<void*>(vkDestroySampler), false},
                detroitvr::IatHookBinding{"vkCmdPipelineBarrier", reinterpret_cast<void*>(vkCmdPipelineBarrier), false},
                detroitvr::IatHookBinding{"vkCmdCopyImage", reinterpret_cast<void*>(vkCmdCopyImage), false},
                detroitvr::IatHookBinding{"vkCmdBlitImage", reinterpret_cast<void*>(vkCmdBlitImage), false},
                detroitvr::IatHookBinding{"vkCmdResolveImage", reinterpret_cast<void*>(vkCmdResolveImage), false},
                detroitvr::IatHookBinding{"vkCmdClearColorImage", reinterpret_cast<void*>(vkCmdClearColorImage), false},
                detroitvr::IatHookBinding{"vkCmdClearDepthStencilImage", reinterpret_cast<void*>(vkCmdClearDepthStencilImage), false},
                detroitvr::IatHookBinding{"vkCmdCopyBufferToImage", reinterpret_cast<void*>(vkCmdCopyBufferToImage), false},
                detroitvr::IatHookBinding{"vkCmdClearAttachments", reinterpret_cast<void*>(vkCmdClearAttachments), false},
                detroitvr::IatHookBinding{"vkCmdBeginQuery", reinterpret_cast<void*>(vkCmdBeginQuery), false},
                detroitvr::IatHookBinding{"vkCmdEndQuery", reinterpret_cast<void*>(vkCmdEndQuery), false},
                detroitvr::IatHookBinding{"vkCmdEndConditionalRenderingEXT", reinterpret_cast<void*>(vkCmdEndConditionalRenderingEXT), false},
                detroitvr::IatHookBinding{"vkCmdBeginConditionalRenderingEXT", reinterpret_cast<void*>(vkCmdBeginConditionalRenderingEXT), false},
                detroitvr::IatHookBinding{"vkCreateImage", reinterpret_cast<void*>(vkCreateImage), false},
                detroitvr::IatHookBinding{"vkDestroyImage", reinterpret_cast<void*>(vkDestroyImage), false},
                detroitvr::IatHookBinding{"vkCreateImageView", reinterpret_cast<void*>(vkCreateImageView), false},
                detroitvr::IatHookBinding{"vkDestroyImageView", reinterpret_cast<void*>(vkDestroyImageView), false},
                detroitvr::IatHookBinding{"vkCreateRenderPass", reinterpret_cast<void*>(vkCreateRenderPass), false},
                detroitvr::IatHookBinding{"vkDestroyRenderPass", reinterpret_cast<void*>(vkDestroyRenderPass), false},
                detroitvr::IatHookBinding{"vkCreateFramebuffer", reinterpret_cast<void*>(vkCreateFramebuffer), false},
                detroitvr::IatHookBinding{"vkDestroyFramebuffer", reinterpret_cast<void*>(vkDestroyFramebuffer), false},
                detroitvr::IatHookBinding{"vkCmdBeginRenderPass", reinterpret_cast<void*>(vkCmdBeginRenderPass), false},
                detroitvr::IatHookBinding{"vkCmdNextSubpass", reinterpret_cast<void*>(vkCmdNextSubpass), false},
                detroitvr::IatHookBinding{"vkCmdEndRenderPass", reinterpret_cast<void*>(vkCmdEndRenderPass), false},

                detroitvr::IatHookBinding{"vkCreateShaderModule", reinterpret_cast<void*>(vkCreateShaderModule), false},
                detroitvr::IatHookBinding{"vkDestroyShaderModule", reinterpret_cast<void*>(vkDestroyShaderModule), false},
                detroitvr::IatHookBinding{"vkCreateGraphicsPipelines", reinterpret_cast<void*>(vkCreateGraphicsPipelines), false},
                detroitvr::IatHookBinding{"vkCreateComputePipelines", reinterpret_cast<void*>(vkCreateComputePipelines), false},
                detroitvr::IatHookBinding{"vkDestroyPipeline", reinterpret_cast<void*>(vkDestroyPipeline), false},
                detroitvr::IatHookBinding{"vkCmdBindPipeline", reinterpret_cast<void*>(vkCmdBindPipeline), false},
                detroitvr::IatHookBinding{"vkCmdSetViewport", reinterpret_cast<void*>(vkCmdSetViewport), false},
                detroitvr::IatHookBinding{"vkCmdSetScissor", reinterpret_cast<void*>(vkCmdSetScissor), false},
                detroitvr::IatHookBinding{"vkCmdCopyImageToBuffer", reinterpret_cast<void*>(vkCmdCopyImageToBuffer), false},
                detroitvr::IatHookBinding{"vkCmdFillBuffer", reinterpret_cast<void*>(vkCmdFillBuffer), false},
                detroitvr::IatHookBinding{"vkQueueSubmit", reinterpret_cast<void*>(vkQueueSubmit), false},
                detroitvr::IatHookBinding{"vkCmdExecuteCommands", reinterpret_cast<void*>(vkCmdExecuteCommands), false},
                detroitvr::IatHookBinding{"vkDestroyDevice", reinterpret_cast<void*>(vkDestroyDevice), false},
                detroitvr::IatHookBinding{"vkCmdCopyQueryPoolResults", reinterpret_cast<void*>(vkCmdCopyQueryPoolResults), false},
                detroitvr::IatHookBinding{"vkBindImageMemory", reinterpret_cast<void*>(vkBindImageMemory), false},
                detroitvr::IatHookBinding{"vkCreateDescriptorSetLayout", reinterpret_cast<void*>(vkCreateDescriptorSetLayout), false},
                detroitvr::IatHookBinding{"vkDestroyDescriptorSetLayout", reinterpret_cast<void*>(vkDestroyDescriptorSetLayout), false},
                detroitvr::IatHookBinding{"vkCreatePipelineLayout", reinterpret_cast<void*>(vkCreatePipelineLayout), false},
                detroitvr::IatHookBinding{"vkDestroyPipelineLayout", reinterpret_cast<void*>(vkDestroyPipelineLayout), false},
                detroitvr::IatHookBinding{"vkAllocateDescriptorSets", reinterpret_cast<void*>(vkAllocateDescriptorSets), false},
                detroitvr::IatHookBinding{"vkFreeDescriptorSets", reinterpret_cast<void*>(vkFreeDescriptorSets), false},
                detroitvr::IatHookBinding{"vkResetDescriptorPool", reinterpret_cast<void*>(vkResetDescriptorPool), false},
                detroitvr::IatHookBinding{"vkDestroyDescriptorPool", reinterpret_cast<void*>(vkDestroyDescriptorPool), false},
                detroitvr::IatHookBinding{"vkUpdateDescriptorSets", reinterpret_cast<void*>(vkUpdateDescriptorSets), false},
                detroitvr::IatHookBinding{"vkCreateBuffer", reinterpret_cast<void*>(vkCreateBuffer), false},
                detroitvr::IatHookBinding{"vkDestroyBuffer", reinterpret_cast<void*>(vkDestroyBuffer), false},
                detroitvr::IatHookBinding{"vkAllocateMemory", reinterpret_cast<void*>(vkAllocateMemory), false},
                detroitvr::IatHookBinding{"vkFreeMemory", reinterpret_cast<void*>(vkFreeMemory), false},
                detroitvr::IatHookBinding{"vkBindBufferMemory", reinterpret_cast<void*>(vkBindBufferMemory), false},
                detroitvr::IatHookBinding{"vkMapMemory", reinterpret_cast<void*>(vkMapMemory), false},
                detroitvr::IatHookBinding{"vkUnmapMemory", reinterpret_cast<void*>(vkUnmapMemory), false},
                detroitvr::IatHookBinding{"vkAllocateCommandBuffers", reinterpret_cast<void*>(vkAllocateCommandBuffers), false},
                detroitvr::IatHookBinding{"vkFreeCommandBuffers", reinterpret_cast<void*>(vkFreeCommandBuffers), false},
                detroitvr::IatHookBinding{"vkResetCommandBuffer", reinterpret_cast<void*>(vkResetCommandBuffer), false},
                detroitvr::IatHookBinding{"vkResetCommandPool", reinterpret_cast<void*>(vkResetCommandPool), false},
                detroitvr::IatHookBinding{"vkDestroyCommandPool", reinterpret_cast<void*>(vkDestroyCommandPool), false},
                detroitvr::IatHookBinding{"vkBeginCommandBuffer", reinterpret_cast<void*>(vkBeginCommandBuffer), false},
                detroitvr::IatHookBinding{"vkEndCommandBuffer", reinterpret_cast<void*>(vkEndCommandBuffer), false},
                detroitvr::IatHookBinding{"vkCmdBindDescriptorSets", reinterpret_cast<void*>(vkCmdBindDescriptorSets), false},
                detroitvr::IatHookBinding{"vkCmdCopyBuffer", reinterpret_cast<void*>(vkCmdCopyBuffer), false},
                detroitvr::IatHookBinding{"vkCmdUpdateBuffer", reinterpret_cast<void*>(vkCmdUpdateBuffer), false},
                detroitvr::IatHookBinding{"vkCmdDraw", reinterpret_cast<void*>(vkCmdDraw), false},
                detroitvr::IatHookBinding{"vkCmdDrawIndexed", reinterpret_cast<void*>(vkCmdDrawIndexed), false},
                detroitvr::IatHookBinding{"vkCmdDrawIndirect", reinterpret_cast<void*>(vkCmdDrawIndirect), false},
                detroitvr::IatHookBinding{"vkCmdDrawIndexedIndirect", reinterpret_cast<void*>(vkCmdDrawIndexedIndirect), false},
                detroitvr::IatHookBinding{"vkCmdDispatch", reinterpret_cast<void*>(vkCmdDispatch), false},
                detroitvr::IatHookBinding{"vkCmdDispatchIndirect", reinterpret_cast<void*>(vkCmdDispatchIndirect), false},
                detroitvr::IatHookBinding{"vkCreateDescriptorPool", reinterpret_cast<void*>(vkCreateDescriptorPool), false},
            };
            if(observe_camera_imports(runtime_config)) {
                const std::array events{
                    detroitvr::IatHookBinding{"vkCmdSetEvent",reinterpret_cast<void*>(vkCmdSetEvent),false},
                    detroitvr::IatHookBinding{"vkCmdResetEvent",reinterpret_cast<void*>(vkCmdResetEvent),false},
                };
                combined_hooks.add(events);
            }
            if (!install_selected_hooks(
                    private_resource_bindings.data(), private_resource_bindings.size())) {
                LayerState::instance().private_camera_resources().unsupported();
                detroitvr::log::write(detroitvr::log::Level::Error, "Private resource observer: incomplete import coverage; admission disabled");
            }
        }

        if (runtime_config.vulkan_depth_probe && !kDirectIatDepthProbeSupported) {
            static std::atomic_bool depth_probe_blocked_logged{false};
            if (!depth_probe_blocked_logged.exchange(true)) {
                detroitvr::log::write(detroitvr::log::Level::Info,
                    "Detroit Vulkan render probe is using only layer-dispatch observation; the unsafe broad IAT collector remains disabled");
            }
        }
        if (quantic_output_probe_enabled(runtime_config)) {
            // Detroit bypasses vkGetDeviceProcAddr for much of this path. Keep
            // the exact Output_VR observer narrow and read-only; notably, it
            // does not allocate, rewrite descriptors, observe draws, or touch
            // UBO contents.
            const std::array quantic_output_bindings{
                detroitvr::IatHookBinding{"vkGetDeviceQueue", reinterpret_cast<void*>(vkGetDeviceQueue)},
                detroitvr::IatHookBinding{"vkCreateSwapchainKHR", reinterpret_cast<void*>(vkCreateSwapchainKHR)},
                detroitvr::IatHookBinding{"vkDestroySwapchainKHR", reinterpret_cast<void*>(vkDestroySwapchainKHR)},
                detroitvr::IatHookBinding{"vkGetSwapchainImagesKHR", reinterpret_cast<void*>(vkGetSwapchainImagesKHR)},
                detroitvr::IatHookBinding{"vkAcquireNextImageKHR", reinterpret_cast<void*>(vkAcquireNextImageKHR)},
                detroitvr::IatHookBinding{"vkAcquireNextImage2KHR", reinterpret_cast<void*>(vkAcquireNextImage2KHR), false},
                detroitvr::IatHookBinding{"vkQueuePresentKHR", reinterpret_cast<void*>(vkQueuePresentKHR)},
                detroitvr::IatHookBinding{"vkBeginCommandBuffer", reinterpret_cast<void*>(vkBeginCommandBuffer), false},
                detroitvr::IatHookBinding{"vkCreateImage", reinterpret_cast<void*>(vkCreateImage), false},
                detroitvr::IatHookBinding{"vkDestroyImage", reinterpret_cast<void*>(vkDestroyImage), false},
                detroitvr::IatHookBinding{"vkCreateImageView", reinterpret_cast<void*>(vkCreateImageView), false},
                detroitvr::IatHookBinding{"vkDestroyImageView", reinterpret_cast<void*>(vkDestroyImageView), false},
                detroitvr::IatHookBinding{"vkCreateShaderModule", reinterpret_cast<void*>(vkCreateShaderModule), false},
                detroitvr::IatHookBinding{"vkDestroyShaderModule", reinterpret_cast<void*>(vkDestroyShaderModule), false},
                detroitvr::IatHookBinding{"vkCreateComputePipelines", reinterpret_cast<void*>(vkCreateComputePipelines), false},
                detroitvr::IatHookBinding{"vkDestroyPipeline", reinterpret_cast<void*>(vkDestroyPipeline), false},
                detroitvr::IatHookBinding{"vkCreateDescriptorSetLayout", reinterpret_cast<void*>(vkCreateDescriptorSetLayout), false},
                detroitvr::IatHookBinding{"vkDestroyDescriptorSetLayout", reinterpret_cast<void*>(vkDestroyDescriptorSetLayout), false},
                detroitvr::IatHookBinding{"vkAllocateDescriptorSets", reinterpret_cast<void*>(vkAllocateDescriptorSets), false},
                detroitvr::IatHookBinding{"vkFreeDescriptorSets", reinterpret_cast<void*>(vkFreeDescriptorSets), false},
                detroitvr::IatHookBinding{"vkResetDescriptorPool", reinterpret_cast<void*>(vkResetDescriptorPool), false},
                detroitvr::IatHookBinding{"vkDestroyDescriptorPool", reinterpret_cast<void*>(vkDestroyDescriptorPool), false},
                detroitvr::IatHookBinding{"vkUpdateDescriptorSets", reinterpret_cast<void*>(vkUpdateDescriptorSets), false},
                detroitvr::IatHookBinding{"vkCmdBindDescriptorSets", reinterpret_cast<void*>(vkCmdBindDescriptorSets), false},
                detroitvr::IatHookBinding{"vkCmdBindPipeline", reinterpret_cast<void*>(vkCmdBindPipeline), false},
                detroitvr::IatHookBinding{"vkCmdSetViewport", reinterpret_cast<void*>(vkCmdSetViewport), false},
                detroitvr::IatHookBinding{"vkCmdSetScissor", reinterpret_cast<void*>(vkCmdSetScissor), false},
                detroitvr::IatHookBinding{"vkCmdDispatch", reinterpret_cast<void*>(vkCmdDispatch), false},
                detroitvr::IatHookBinding{"vkCmdDispatchIndirect", reinterpret_cast<void*>(vkCmdDispatchIndirect), false},
                detroitvr::IatHookBinding{"vkCmdExecuteCommands", reinterpret_cast<void*>(vkCmdExecuteCommands), false},
                detroitvr::IatHookBinding{"vkQueueSubmit", reinterpret_cast<void*>(vkQueueSubmit), false},
            };
            install_selected_hooks(
                quantic_output_bindings.data(), quantic_output_bindings.size());
        } else if (verified_sequential_stereo_enabled(runtime_config) &&
            !direct_iat_camera_diagnostics_enabled(runtime_config)) {
            // The sequential path needs ownership plus the exact descriptor
            // binding, but not per-draw or broad payload diagnostics.
            // Keep command-buffer allocation/free/reset on Detroit's original
            // IAT path; bypassing its outer Vulkan owner invalidates later
            // direct commands such as vkCmdResetQueryPool.
            const std::array sequential_camera_bindings{
                detroitvr::IatHookBinding{"vkGetDeviceQueue", reinterpret_cast<void*>(vkGetDeviceQueue)},
                detroitvr::IatHookBinding{"vkCreateSwapchainKHR", reinterpret_cast<void*>(vkCreateSwapchainKHR)},
                detroitvr::IatHookBinding{"vkDestroySwapchainKHR", reinterpret_cast<void*>(vkDestroySwapchainKHR)},
                detroitvr::IatHookBinding{"vkGetSwapchainImagesKHR", reinterpret_cast<void*>(vkGetSwapchainImagesKHR)},
                detroitvr::IatHookBinding{"vkAcquireNextImageKHR", reinterpret_cast<void*>(vkAcquireNextImageKHR)},
                detroitvr::IatHookBinding{"vkAcquireNextImage2KHR", reinterpret_cast<void*>(vkAcquireNextImage2KHR), false},
                detroitvr::IatHookBinding{"vkQueuePresentKHR", reinterpret_cast<void*>(vkQueuePresentKHR)},
                detroitvr::IatHookBinding{"vkAllocateCommandBuffers", reinterpret_cast<void*>(vkAllocateCommandBuffers), false},
                detroitvr::IatHookBinding{"vkFreeCommandBuffers", reinterpret_cast<void*>(vkFreeCommandBuffers), false},
                detroitvr::IatHookBinding{"vkResetCommandBuffer", reinterpret_cast<void*>(vkResetCommandBuffer), false},
                detroitvr::IatHookBinding{"vkResetCommandPool", reinterpret_cast<void*>(vkResetCommandPool), false},
                detroitvr::IatHookBinding{"vkDestroyCommandPool", reinterpret_cast<void*>(vkDestroyCommandPool), false},
                detroitvr::IatHookBinding{"vkEndCommandBuffer", reinterpret_cast<void*>(vkEndCommandBuffer), false},
                detroitvr::IatHookBinding{"vkDestroyDevice", reinterpret_cast<void*>(vkDestroyDevice), false},
                detroitvr::IatHookBinding{"vkBeginCommandBuffer", reinterpret_cast<void*>(vkBeginCommandBuffer), false},
                detroitvr::IatHookBinding{"vkCreateImageView", reinterpret_cast<void*>(vkCreateImageView), false},
                detroitvr::IatHookBinding{"vkDestroyImageView", reinterpret_cast<void*>(vkDestroyImageView), false},
                detroitvr::IatHookBinding{"vkCreateRenderPass", reinterpret_cast<void*>(vkCreateRenderPass), false},
                detroitvr::IatHookBinding{"vkDestroyRenderPass", reinterpret_cast<void*>(vkDestroyRenderPass), false},
                detroitvr::IatHookBinding{"vkCreateDescriptorSetLayout", reinterpret_cast<void*>(vkCreateDescriptorSetLayout), false},
                detroitvr::IatHookBinding{"vkDestroyDescriptorSetLayout", reinterpret_cast<void*>(vkDestroyDescriptorSetLayout), false},
                detroitvr::IatHookBinding{"vkCreatePipelineLayout", reinterpret_cast<void*>(vkCreatePipelineLayout), false},
                detroitvr::IatHookBinding{"vkDestroyPipelineLayout", reinterpret_cast<void*>(vkDestroyPipelineLayout), false},
                detroitvr::IatHookBinding{"vkUpdateDescriptorSets", reinterpret_cast<void*>(vkUpdateDescriptorSets), false},
                detroitvr::IatHookBinding{"vkCreateFramebuffer", reinterpret_cast<void*>(vkCreateFramebuffer), false},
                detroitvr::IatHookBinding{"vkDestroyFramebuffer", reinterpret_cast<void*>(vkDestroyFramebuffer), false},
                detroitvr::IatHookBinding{"vkCreateShaderModule", reinterpret_cast<void*>(vkCreateShaderModule), false},
                detroitvr::IatHookBinding{"vkDestroyShaderModule", reinterpret_cast<void*>(vkDestroyShaderModule), false},
                detroitvr::IatHookBinding{"vkCreateGraphicsPipelines", reinterpret_cast<void*>(vkCreateGraphicsPipelines), false},
                detroitvr::IatHookBinding{"vkCreateComputePipelines", reinterpret_cast<void*>(vkCreateComputePipelines), false},
                detroitvr::IatHookBinding{"vkDestroyPipeline", reinterpret_cast<void*>(vkDestroyPipeline), false},
                detroitvr::IatHookBinding{"vkCmdBeginRenderPass", reinterpret_cast<void*>(vkCmdBeginRenderPass), false},
                detroitvr::IatHookBinding{"vkCmdBindDescriptorSets", reinterpret_cast<void*>(vkCmdBindDescriptorSets), false},
                detroitvr::IatHookBinding{"vkCmdBindPipeline", reinterpret_cast<void*>(vkCmdBindPipeline), false},
                detroitvr::IatHookBinding{"vkCmdSetViewport", reinterpret_cast<void*>(vkCmdSetViewport), false},
                detroitvr::IatHookBinding{"vkCmdSetScissor", reinterpret_cast<void*>(vkCmdSetScissor), false},
                detroitvr::IatHookBinding{"vkCmdDispatch", reinterpret_cast<void*>(vkCmdDispatch), false},
                detroitvr::IatHookBinding{"vkCmdDispatchIndirect", reinterpret_cast<void*>(vkCmdDispatchIndirect), false},
                detroitvr::IatHookBinding{"vkCmdDraw", reinterpret_cast<void*>(vkCmdDraw), false},
                detroitvr::IatHookBinding{"vkCmdDrawIndexed", reinterpret_cast<void*>(vkCmdDrawIndexed), false},
                detroitvr::IatHookBinding{"vkCmdDrawIndirect", reinterpret_cast<void*>(vkCmdDrawIndirect), false},
                detroitvr::IatHookBinding{"vkCmdDrawIndexedIndirect", reinterpret_cast<void*>(vkCmdDrawIndexedIndirect), false},
                detroitvr::IatHookBinding{"vkCmdExecuteCommands", reinterpret_cast<void*>(vkCmdExecuteCommands), false},
                detroitvr::IatHookBinding{"vkCreateBuffer", reinterpret_cast<void*>(vkCreateBuffer), false},
                detroitvr::IatHookBinding{"vkDestroyBuffer", reinterpret_cast<void*>(vkDestroyBuffer), false},
                detroitvr::IatHookBinding{"vkAllocateMemory", reinterpret_cast<void*>(vkAllocateMemory), false},
                detroitvr::IatHookBinding{"vkFreeMemory", reinterpret_cast<void*>(vkFreeMemory), false},
                detroitvr::IatHookBinding{"vkBindBufferMemory", reinterpret_cast<void*>(vkBindBufferMemory), false},
                detroitvr::IatHookBinding{"vkMapMemory", reinterpret_cast<void*>(vkMapMemory), false},
                detroitvr::IatHookBinding{"vkUnmapMemory", reinterpret_cast<void*>(vkUnmapMemory), false},
                detroitvr::IatHookBinding{"vkFlushMappedMemoryRanges", reinterpret_cast<void*>(vkFlushMappedMemoryRanges), false},
                detroitvr::IatHookBinding{"vkQueueSubmit", reinterpret_cast<void*>(vkQueueSubmit), false},
            };
            install_selected_hooks(
                sequential_camera_bindings.data(), sequential_camera_bindings.size());
        } else if (direct_iat_camera_upload_probe_enabled(runtime_config)) {
            // The upload tracer deliberately excludes instance/device creation
            // and resource allocation outside ordinary buffer ownership. It
            // only follows buffers which the binding probe already identifies.
            const std::array camera_upload_probe_bindings{
                detroitvr::IatHookBinding{"vkGetDeviceQueue", reinterpret_cast<void*>(vkGetDeviceQueue)},
                detroitvr::IatHookBinding{"vkCreateSwapchainKHR", reinterpret_cast<void*>(vkCreateSwapchainKHR)},
                detroitvr::IatHookBinding{"vkDestroySwapchainKHR", reinterpret_cast<void*>(vkDestroySwapchainKHR)},
                detroitvr::IatHookBinding{"vkGetSwapchainImagesKHR", reinterpret_cast<void*>(vkGetSwapchainImagesKHR)},
                detroitvr::IatHookBinding{"vkAcquireNextImageKHR", reinterpret_cast<void*>(vkAcquireNextImageKHR)},
                detroitvr::IatHookBinding{"vkAcquireNextImage2KHR", reinterpret_cast<void*>(vkAcquireNextImage2KHR), false},
                detroitvr::IatHookBinding{"vkQueuePresentKHR", reinterpret_cast<void*>(vkQueuePresentKHR)},
                detroitvr::IatHookBinding{"vkAllocateCommandBuffers", reinterpret_cast<void*>(vkAllocateCommandBuffers), false},
                detroitvr::IatHookBinding{"vkFreeCommandBuffers", reinterpret_cast<void*>(vkFreeCommandBuffers), false},
                detroitvr::IatHookBinding{"vkResetCommandBuffer", reinterpret_cast<void*>(vkResetCommandBuffer), false},
                detroitvr::IatHookBinding{"vkResetCommandPool", reinterpret_cast<void*>(vkResetCommandPool), false},
                detroitvr::IatHookBinding{"vkDestroyCommandPool", reinterpret_cast<void*>(vkDestroyCommandPool), false},
                detroitvr::IatHookBinding{"vkEndCommandBuffer", reinterpret_cast<void*>(vkEndCommandBuffer), false},
                detroitvr::IatHookBinding{"vkDestroyDevice", reinterpret_cast<void*>(vkDestroyDevice), false},
                detroitvr::IatHookBinding{"vkBeginCommandBuffer", reinterpret_cast<void*>(vkBeginCommandBuffer), false},
                detroitvr::IatHookBinding{"vkCreateImageView", reinterpret_cast<void*>(vkCreateImageView), false},
                detroitvr::IatHookBinding{"vkDestroyImageView", reinterpret_cast<void*>(vkDestroyImageView), false},
                detroitvr::IatHookBinding{"vkCreateRenderPass", reinterpret_cast<void*>(vkCreateRenderPass), false},
                detroitvr::IatHookBinding{"vkDestroyRenderPass", reinterpret_cast<void*>(vkDestroyRenderPass), false},
                detroitvr::IatHookBinding{"vkCreateDescriptorSetLayout", reinterpret_cast<void*>(vkCreateDescriptorSetLayout), false},
                detroitvr::IatHookBinding{"vkDestroyDescriptorSetLayout", reinterpret_cast<void*>(vkDestroyDescriptorSetLayout), false},
                detroitvr::IatHookBinding{"vkCreatePipelineLayout", reinterpret_cast<void*>(vkCreatePipelineLayout), false},
                detroitvr::IatHookBinding{"vkDestroyPipelineLayout", reinterpret_cast<void*>(vkDestroyPipelineLayout), false},
                detroitvr::IatHookBinding{"vkUpdateDescriptorSets", reinterpret_cast<void*>(vkUpdateDescriptorSets), false},
                detroitvr::IatHookBinding{"vkCreateFramebuffer", reinterpret_cast<void*>(vkCreateFramebuffer), false},
                detroitvr::IatHookBinding{"vkDestroyFramebuffer", reinterpret_cast<void*>(vkDestroyFramebuffer), false},
                detroitvr::IatHookBinding{"vkCreateShaderModule", reinterpret_cast<void*>(vkCreateShaderModule), false},
                detroitvr::IatHookBinding{"vkDestroyShaderModule", reinterpret_cast<void*>(vkDestroyShaderModule), false},
                detroitvr::IatHookBinding{"vkCreateGraphicsPipelines", reinterpret_cast<void*>(vkCreateGraphicsPipelines), false},
                detroitvr::IatHookBinding{"vkCreateComputePipelines", reinterpret_cast<void*>(vkCreateComputePipelines), false},
                detroitvr::IatHookBinding{"vkDestroyPipeline", reinterpret_cast<void*>(vkDestroyPipeline), false},
                detroitvr::IatHookBinding{"vkCmdBeginRenderPass", reinterpret_cast<void*>(vkCmdBeginRenderPass), false},
                detroitvr::IatHookBinding{"vkCmdBindDescriptorSets", reinterpret_cast<void*>(vkCmdBindDescriptorSets), false},
                detroitvr::IatHookBinding{"vkCmdBindPipeline", reinterpret_cast<void*>(vkCmdBindPipeline), false},
                detroitvr::IatHookBinding{"vkCmdSetViewport", reinterpret_cast<void*>(vkCmdSetViewport), false},
                detroitvr::IatHookBinding{"vkCmdSetScissor", reinterpret_cast<void*>(vkCmdSetScissor), false},
                detroitvr::IatHookBinding{"vkCmdDispatch", reinterpret_cast<void*>(vkCmdDispatch), false},
                detroitvr::IatHookBinding{"vkCmdDispatchIndirect", reinterpret_cast<void*>(vkCmdDispatchIndirect), false},
                detroitvr::IatHookBinding{"vkCmdDraw", reinterpret_cast<void*>(vkCmdDraw), false},
                detroitvr::IatHookBinding{"vkCmdDrawIndexed", reinterpret_cast<void*>(vkCmdDrawIndexed), false},
                detroitvr::IatHookBinding{"vkCmdDrawIndirect", reinterpret_cast<void*>(vkCmdDrawIndirect), false},
                detroitvr::IatHookBinding{"vkCmdDrawIndexedIndirect", reinterpret_cast<void*>(vkCmdDrawIndexedIndirect), false},
                detroitvr::IatHookBinding{"vkCmdExecuteCommands", reinterpret_cast<void*>(vkCmdExecuteCommands), false},
                detroitvr::IatHookBinding{"vkCreateBuffer", reinterpret_cast<void*>(vkCreateBuffer), false},
                detroitvr::IatHookBinding{"vkDestroyBuffer", reinterpret_cast<void*>(vkDestroyBuffer), false},
                detroitvr::IatHookBinding{"vkAllocateMemory", reinterpret_cast<void*>(vkAllocateMemory), false},
                detroitvr::IatHookBinding{"vkFreeMemory", reinterpret_cast<void*>(vkFreeMemory), false},
                detroitvr::IatHookBinding{"vkBindBufferMemory", reinterpret_cast<void*>(vkBindBufferMemory), false},
                detroitvr::IatHookBinding{"vkMapMemory", reinterpret_cast<void*>(vkMapMemory), false},
                detroitvr::IatHookBinding{"vkUnmapMemory", reinterpret_cast<void*>(vkUnmapMemory), false},
                detroitvr::IatHookBinding{"vkFlushMappedMemoryRanges", reinterpret_cast<void*>(vkFlushMappedMemoryRanges), false},
                detroitvr::IatHookBinding{"vkQueueSubmit", reinterpret_cast<void*>(vkQueueSubmit), false},
                detroitvr::IatHookBinding{"vkCmdCopyBuffer", reinterpret_cast<void*>(vkCmdCopyBuffer), false},
                detroitvr::IatHookBinding{"vkCmdPushConstants", reinterpret_cast<void*>(vkCmdPushConstants), false},
                detroitvr::IatHookBinding{"vkCmdUpdateBuffer", reinterpret_cast<void*>(vkCmdUpdateBuffer), false},
            };
            install_selected_hooks(
                camera_upload_probe_bindings.data(), camera_upload_probe_bindings.size());
        } else if (ui_overlay_enabled(runtime_config)) {
            const std::array ui_overlay_bindings{
                detroitvr::IatHookBinding{"vkGetDeviceQueue", reinterpret_cast<void*>(vkGetDeviceQueue)},
                detroitvr::IatHookBinding{"vkCreateSwapchainKHR", reinterpret_cast<void*>(vkCreateSwapchainKHR)},
                detroitvr::IatHookBinding{"vkDestroySwapchainKHR", reinterpret_cast<void*>(vkDestroySwapchainKHR)},
                detroitvr::IatHookBinding{"vkGetSwapchainImagesKHR", reinterpret_cast<void*>(vkGetSwapchainImagesKHR)},
                detroitvr::IatHookBinding{"vkAcquireNextImageKHR", reinterpret_cast<void*>(vkAcquireNextImageKHR)},
                detroitvr::IatHookBinding{"vkAcquireNextImage2KHR", reinterpret_cast<void*>(vkAcquireNextImage2KHR), false},
                detroitvr::IatHookBinding{"vkQueuePresentKHR", reinterpret_cast<void*>(vkQueuePresentKHR)},
                detroitvr::IatHookBinding{"vkAllocateCommandBuffers", reinterpret_cast<void*>(vkAllocateCommandBuffers), false},
                detroitvr::IatHookBinding{"vkFreeCommandBuffers", reinterpret_cast<void*>(vkFreeCommandBuffers), false},
                detroitvr::IatHookBinding{"vkResetCommandBuffer", reinterpret_cast<void*>(vkResetCommandBuffer), false},
                detroitvr::IatHookBinding{"vkResetCommandPool", reinterpret_cast<void*>(vkResetCommandPool), false},
                detroitvr::IatHookBinding{"vkDestroyCommandPool", reinterpret_cast<void*>(vkDestroyCommandPool), false},
                detroitvr::IatHookBinding{"vkEndCommandBuffer", reinterpret_cast<void*>(vkEndCommandBuffer), false},
                detroitvr::IatHookBinding{"vkDestroyDevice", reinterpret_cast<void*>(vkDestroyDevice), false},
                detroitvr::IatHookBinding{"vkBeginCommandBuffer", reinterpret_cast<void*>(vkBeginCommandBuffer), false},
                detroitvr::IatHookBinding{"vkCreateImageView", reinterpret_cast<void*>(vkCreateImageView), false},
                detroitvr::IatHookBinding{"vkDestroyImageView", reinterpret_cast<void*>(vkDestroyImageView), false},
                detroitvr::IatHookBinding{"vkCreateRenderPass", reinterpret_cast<void*>(vkCreateRenderPass), false},
                detroitvr::IatHookBinding{"vkDestroyRenderPass", reinterpret_cast<void*>(vkDestroyRenderPass), false},
                detroitvr::IatHookBinding{"vkCreateFramebuffer", reinterpret_cast<void*>(vkCreateFramebuffer), false},
                detroitvr::IatHookBinding{"vkDestroyFramebuffer", reinterpret_cast<void*>(vkDestroyFramebuffer), false},
                detroitvr::IatHookBinding{"vkCreateShaderModule", reinterpret_cast<void*>(vkCreateShaderModule), false},
                detroitvr::IatHookBinding{"vkDestroyShaderModule", reinterpret_cast<void*>(vkDestroyShaderModule), false},
                detroitvr::IatHookBinding{"vkCreateGraphicsPipelines", reinterpret_cast<void*>(vkCreateGraphicsPipelines), false},
                detroitvr::IatHookBinding{"vkDestroyPipeline", reinterpret_cast<void*>(vkDestroyPipeline), false},
                detroitvr::IatHookBinding{"vkUpdateDescriptorSets", reinterpret_cast<void*>(vkUpdateDescriptorSets), false},
                detroitvr::IatHookBinding{"vkCmdBeginRenderPass", reinterpret_cast<void*>(vkCmdBeginRenderPass), false},
                detroitvr::IatHookBinding{"vkCmdBindDescriptorSets", reinterpret_cast<void*>(vkCmdBindDescriptorSets), false},
                detroitvr::IatHookBinding{"vkCmdBindPipeline", reinterpret_cast<void*>(vkCmdBindPipeline), false},
                detroitvr::IatHookBinding{"vkCmdSetViewport", reinterpret_cast<void*>(vkCmdSetViewport), false},
                detroitvr::IatHookBinding{"vkCmdSetScissor", reinterpret_cast<void*>(vkCmdSetScissor), false},
                detroitvr::IatHookBinding{"vkCmdDrawIndexed", reinterpret_cast<void*>(vkCmdDrawIndexed), false},
                detroitvr::IatHookBinding{"vkQueueSubmit", reinterpret_cast<void*>(vkQueueSubmit), false},
            };
            install_selected_hooks(
                ui_overlay_bindings.data(), ui_overlay_bindings.size());
        } else if (direct_iat_camera_binding_probe_enabled(runtime_config)) {
            // Direct-imported command functions are the only reliable view of
            // Detroit's renderer here. These command callbacks are optional:
            // the six presentation imports remain the sole required bridge.
            const std::array camera_binding_probe_bindings{
                detroitvr::IatHookBinding{"vkGetDeviceQueue", reinterpret_cast<void*>(vkGetDeviceQueue)},
                detroitvr::IatHookBinding{"vkCreateSwapchainKHR", reinterpret_cast<void*>(vkCreateSwapchainKHR)},
                detroitvr::IatHookBinding{"vkDestroySwapchainKHR", reinterpret_cast<void*>(vkDestroySwapchainKHR)},
                detroitvr::IatHookBinding{"vkGetSwapchainImagesKHR", reinterpret_cast<void*>(vkGetSwapchainImagesKHR)},
                detroitvr::IatHookBinding{"vkAcquireNextImageKHR", reinterpret_cast<void*>(vkAcquireNextImageKHR)},
                detroitvr::IatHookBinding{"vkAcquireNextImage2KHR", reinterpret_cast<void*>(vkAcquireNextImage2KHR), false},
                detroitvr::IatHookBinding{"vkQueuePresentKHR", reinterpret_cast<void*>(vkQueuePresentKHR)},
                detroitvr::IatHookBinding{"vkAllocateCommandBuffers", reinterpret_cast<void*>(vkAllocateCommandBuffers), false},
                detroitvr::IatHookBinding{"vkFreeCommandBuffers", reinterpret_cast<void*>(vkFreeCommandBuffers), false},
                detroitvr::IatHookBinding{"vkResetCommandBuffer", reinterpret_cast<void*>(vkResetCommandBuffer), false},
                detroitvr::IatHookBinding{"vkResetCommandPool", reinterpret_cast<void*>(vkResetCommandPool), false},
                detroitvr::IatHookBinding{"vkDestroyCommandPool", reinterpret_cast<void*>(vkDestroyCommandPool), false},
                detroitvr::IatHookBinding{"vkEndCommandBuffer", reinterpret_cast<void*>(vkEndCommandBuffer), false},
                detroitvr::IatHookBinding{"vkDestroyDevice", reinterpret_cast<void*>(vkDestroyDevice), false},
                detroitvr::IatHookBinding{"vkBeginCommandBuffer", reinterpret_cast<void*>(vkBeginCommandBuffer), false},
                detroitvr::IatHookBinding{"vkCreateDescriptorSetLayout", reinterpret_cast<void*>(vkCreateDescriptorSetLayout), false},
                detroitvr::IatHookBinding{"vkDestroyDescriptorSetLayout", reinterpret_cast<void*>(vkDestroyDescriptorSetLayout), false},
                detroitvr::IatHookBinding{"vkCreatePipelineLayout", reinterpret_cast<void*>(vkCreatePipelineLayout), false},
                detroitvr::IatHookBinding{"vkDestroyPipelineLayout", reinterpret_cast<void*>(vkDestroyPipelineLayout), false},
                detroitvr::IatHookBinding{"vkCreateRenderPass", reinterpret_cast<void*>(vkCreateRenderPass), false},
                detroitvr::IatHookBinding{"vkDestroyRenderPass", reinterpret_cast<void*>(vkDestroyRenderPass), false},
                detroitvr::IatHookBinding{"vkUpdateDescriptorSets", reinterpret_cast<void*>(vkUpdateDescriptorSets), false},
                detroitvr::IatHookBinding{"vkCreateFramebuffer", reinterpret_cast<void*>(vkCreateFramebuffer), false},
                detroitvr::IatHookBinding{"vkDestroyFramebuffer", reinterpret_cast<void*>(vkDestroyFramebuffer), false},
                detroitvr::IatHookBinding{"vkCreateShaderModule", reinterpret_cast<void*>(vkCreateShaderModule), false},
                detroitvr::IatHookBinding{"vkDestroyShaderModule", reinterpret_cast<void*>(vkDestroyShaderModule), false},
                detroitvr::IatHookBinding{"vkCreateGraphicsPipelines", reinterpret_cast<void*>(vkCreateGraphicsPipelines), false},
                detroitvr::IatHookBinding{"vkCreateComputePipelines", reinterpret_cast<void*>(vkCreateComputePipelines), false},
                detroitvr::IatHookBinding{"vkDestroyPipeline", reinterpret_cast<void*>(vkDestroyPipeline), false},
                detroitvr::IatHookBinding{"vkCmdBeginRenderPass", reinterpret_cast<void*>(vkCmdBeginRenderPass), false},
                detroitvr::IatHookBinding{"vkCmdBindDescriptorSets", reinterpret_cast<void*>(vkCmdBindDescriptorSets), false},
                detroitvr::IatHookBinding{"vkCmdBindPipeline", reinterpret_cast<void*>(vkCmdBindPipeline), false},
                detroitvr::IatHookBinding{"vkCmdSetViewport", reinterpret_cast<void*>(vkCmdSetViewport), false},
                detroitvr::IatHookBinding{"vkCmdSetScissor", reinterpret_cast<void*>(vkCmdSetScissor), false},
                detroitvr::IatHookBinding{"vkCmdDispatch", reinterpret_cast<void*>(vkCmdDispatch), false},
                detroitvr::IatHookBinding{"vkCmdDispatchIndirect", reinterpret_cast<void*>(vkCmdDispatchIndirect), false},
                detroitvr::IatHookBinding{"vkCmdDraw", reinterpret_cast<void*>(vkCmdDraw), false},
                detroitvr::IatHookBinding{"vkCmdDrawIndexed", reinterpret_cast<void*>(vkCmdDrawIndexed), false},
                detroitvr::IatHookBinding{"vkCmdDrawIndirect", reinterpret_cast<void*>(vkCmdDrawIndirect), false},
                detroitvr::IatHookBinding{"vkCmdDrawIndexedIndirect", reinterpret_cast<void*>(vkCmdDrawIndexedIndirect), false},
                detroitvr::IatHookBinding{"vkCmdExecuteCommands", reinterpret_cast<void*>(vkCmdExecuteCommands), false},
            };
            install_selected_hooks(
                camera_binding_probe_bindings.data(), camera_binding_probe_bindings.size());
        } else if (direct_iat_depth_probe_enabled(runtime_config)) {
            const std::array depth_probe_bindings{
                detroitvr::IatHookBinding{"vkGetDeviceQueue", reinterpret_cast<void*>(vkGetDeviceQueue)},
                detroitvr::IatHookBinding{"vkCreateSwapchainKHR", reinterpret_cast<void*>(vkCreateSwapchainKHR)},
                detroitvr::IatHookBinding{"vkDestroySwapchainKHR", reinterpret_cast<void*>(vkDestroySwapchainKHR)},
                detroitvr::IatHookBinding{"vkGetSwapchainImagesKHR", reinterpret_cast<void*>(vkGetSwapchainImagesKHR)},
                detroitvr::IatHookBinding{"vkAcquireNextImageKHR", reinterpret_cast<void*>(vkAcquireNextImageKHR)},
                detroitvr::IatHookBinding{"vkAcquireNextImage2KHR", reinterpret_cast<void*>(vkAcquireNextImage2KHR), false},
                detroitvr::IatHookBinding{"vkQueuePresentKHR", reinterpret_cast<void*>(vkQueuePresentKHR)},
                detroitvr::IatHookBinding{"vkCreateImage", reinterpret_cast<void*>(vkCreateImage)},
                detroitvr::IatHookBinding{"vkDestroyImage", reinterpret_cast<void*>(vkDestroyImage)},
                detroitvr::IatHookBinding{"vkCreateImageView", reinterpret_cast<void*>(vkCreateImageView)},
                detroitvr::IatHookBinding{"vkDestroyImageView", reinterpret_cast<void*>(vkDestroyImageView)},
                detroitvr::IatHookBinding{"vkCreateRenderPass", reinterpret_cast<void*>(vkCreateRenderPass)},
                detroitvr::IatHookBinding{"vkDestroyRenderPass", reinterpret_cast<void*>(vkDestroyRenderPass)},
                detroitvr::IatHookBinding{"vkCreateFramebuffer", reinterpret_cast<void*>(vkCreateFramebuffer)},
                detroitvr::IatHookBinding{"vkDestroyFramebuffer", reinterpret_cast<void*>(vkDestroyFramebuffer)},
                detroitvr::IatHookBinding{"vkCmdBeginRenderPass", reinterpret_cast<void*>(vkCmdBeginRenderPass)},
            };
            install_selected_hooks(
                depth_probe_bindings.data(), depth_probe_bindings.size());
        } else if (direct_iat_attachment_probe_enabled(runtime_config)) {
            // This is intentionally limited to image views and framebuffers.
            // It gives the pass-order probe attachment provenance without
            // restoring the allocation hooks that re-entered Steam's layer.
            const std::array attachment_probe_bindings{
                detroitvr::IatHookBinding{"vkGetDeviceQueue", reinterpret_cast<void*>(vkGetDeviceQueue)},
                detroitvr::IatHookBinding{"vkCreateSwapchainKHR", reinterpret_cast<void*>(vkCreateSwapchainKHR)},
                detroitvr::IatHookBinding{"vkDestroySwapchainKHR", reinterpret_cast<void*>(vkDestroySwapchainKHR)},
                detroitvr::IatHookBinding{"vkGetSwapchainImagesKHR", reinterpret_cast<void*>(vkGetSwapchainImagesKHR)},
                detroitvr::IatHookBinding{"vkAcquireNextImageKHR", reinterpret_cast<void*>(vkAcquireNextImageKHR)},
                detroitvr::IatHookBinding{"vkAcquireNextImage2KHR", reinterpret_cast<void*>(vkAcquireNextImage2KHR), false},
                detroitvr::IatHookBinding{"vkQueuePresentKHR", reinterpret_cast<void*>(vkQueuePresentKHR)},
                detroitvr::IatHookBinding{"vkCreateImageView", reinterpret_cast<void*>(vkCreateImageView)},
                detroitvr::IatHookBinding{"vkDestroyImageView", reinterpret_cast<void*>(vkDestroyImageView)},
                detroitvr::IatHookBinding{"vkCreateFramebuffer", reinterpret_cast<void*>(vkCreateFramebuffer)},
                detroitvr::IatHookBinding{"vkDestroyFramebuffer", reinterpret_cast<void*>(vkDestroyFramebuffer)},
                detroitvr::IatHookBinding{"vkCmdBeginRenderPass", reinterpret_cast<void*>(vkCmdBeginRenderPass)},
            };
            install_selected_hooks(
                attachment_probe_bindings.data(), attachment_probe_bindings.size());
        } else if (direct_iat_renderpass_probe_enabled(runtime_config)) {
            // This deliberately adds one command entry point only. It is
            // enough to recover render-pass ordering while avoiding the
            // resource-lifecycle hooks that recursed through Steam's layer.
            const std::array renderpass_probe_bindings{
                detroitvr::IatHookBinding{"vkGetDeviceQueue", reinterpret_cast<void*>(vkGetDeviceQueue)},
                detroitvr::IatHookBinding{"vkCreateSwapchainKHR", reinterpret_cast<void*>(vkCreateSwapchainKHR)},
                detroitvr::IatHookBinding{"vkDestroySwapchainKHR", reinterpret_cast<void*>(vkDestroySwapchainKHR)},
                detroitvr::IatHookBinding{"vkGetSwapchainImagesKHR", reinterpret_cast<void*>(vkGetSwapchainImagesKHR)},
                detroitvr::IatHookBinding{"vkAcquireNextImageKHR", reinterpret_cast<void*>(vkAcquireNextImageKHR)},
                detroitvr::IatHookBinding{"vkAcquireNextImage2KHR", reinterpret_cast<void*>(vkAcquireNextImage2KHR), false},
                detroitvr::IatHookBinding{"vkQueuePresentKHR", reinterpret_cast<void*>(vkQueuePresentKHR)},
                detroitvr::IatHookBinding{"vkCmdBeginRenderPass", reinterpret_cast<void*>(vkCmdBeginRenderPass)},
            };
            install_selected_hooks(
                renderpass_probe_bindings.data(), renderpass_probe_bindings.size());
        } else {
            install_selected_hooks(iat_bindings.data(), iat_bindings.size());
        }
        if (runtime_config.private_camera_resource_tracking) {
            const auto bindings = combined_hooks.bindings();
            if (!combined_hooks.valid() || !detroitvr::IatBridge::instance().install_vulkan_device_hooks(
                    bindings.data(), bindings.size(), true)) {
                if(g_upload_fences.active(*device)) g_upload_fences.end_device(*device);
                LayerState::instance().private_camera_resources().unsupported();
                detroitvr::log::write(detroitvr::log::Level::Error,
                    "Private resource observer: combined import installation failed; admission disabled");
            }
        }
    }
    if(is_primary_device && config.enabled && config.private_camera_resource_tracking &&
        config.uses_stock_stereo() && !g_skinning_readback.only(*device) &&
        !direct_iat_camera_binding_probe_enabled(config) && !quantic_output_probe_enabled(config)) {
        if (config.uses_openxr() && !detroitvr::log::start_stock_writer())
            detroitvr::log::write(detroitvr::log::Level::Warning, "Stock AFR log worker unavailable; logging synchronously");
        const auto next=reinterpret_cast<PFN_vkUpdateDescriptorSets>(next_gdpa(*device,"vkUpdateDescriptorSets"));
        const auto app=reinterpret_cast<PFN_vkUpdateDescriptorSets>(
            detroitvr::IatBridge::instance().original("vkUpdateDescriptorSets"));
        if(next && next!=vkUpdateDescriptorSets && app && app!=vkUpdateDescriptorSets) {
            g_sample_route.app=app;
            g_sample_route.next=next;
            g_sample_route.starts_here.store(false,std::memory_order_relaxed);
            g_sample_route.device.store(*device,std::memory_order_release);
            detroitvr::log::write(detroitvr::log::Level::Info,"Stock AFR: forwarding unobserved sampled bindings directly.");
        }
    }
    return result;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyDevice(VkDevice device, const VkAllocationCallbacks* allocator) {
    if (private_resource_observer(device) && g_iat_forward_depth == 0) {
        if (const auto original = reinterpret_cast<PFN_vkDestroyDevice>(detroitvr::IatBridge::instance().original("vkDestroyDevice"))) {
            IatForwardScope forward(true);
            return original(device, allocator);
        }
    }
    const auto state = LayerState::instance().get_device(device);
    if (state == nullptr) {
        return;
    }
    if (LayerState::instance().is_primary_device(device)) {
        // These resources belong to Detroit's device, not the XR device.
        g_sample_route.device.store(VK_NULL_HANDLE,std::memory_order_release);
        if (auto* runtime = LayerState::instance().openxr_if_started()) runtime->release_game_device(device);
        if(g_upload_fences.active(device)) g_upload_fences.end_device(device);
        if(atlas::enabled()) atlas::shutdown(device);
        if(mv::status.load()!=mv::Status::Off) mv::close(device);
        if(detroitvr::stock_display_launch.load()==detroitvr::StockDisplayLaunch::Geometry) {
            auto guard=LayerState::instance().private_camera_resources().lock();
            detroitvr::StockGeometryLab::instance().shutdown(device);
        }
        if(stock_texture_handoff_enabled()) {
            auto guard=LayerState::instance().private_camera_resources().lock();
            const auto destroy=device_proc<PFN_vkDestroySemaphore>(device,"vkDestroySemaphore");
            g_stock_texture_handoff.retire([&](VkSemaphore s){if(destroy) destroy(device,s,nullptr);});
        }
        if(g_skinning_readback.active()) {
            auto guard=LayerState::instance().private_camera_resources().lock();
            g_skinning_readback.shutdown();
        }
        LayerState::instance().reset_private_image_dependencies();
        auto& recordings = LayerState::instance().private_camera_recordings();
        LayerState::instance().private_camera_live_stream().reset(recordings,LayerState::instance().private_camera_consumers());
        LayerState::instance().private_camera_consumers().reset(recordings);
        if (recordings.retained_batches() != 0) {
            const auto idle = next_device_proc_or_iat<PFN_vkDeviceWaitIdle>(device, "vkDeviceWaitIdle");
            if (idle) recordings.finish_device_shutdown(idle(device));
        } else {
            recordings.finish_device_shutdown(VK_SUCCESS); // No GPU camera resources exist.
        }
        LayerState::instance().camera_binding_probe()
            .release_private_resources(
                device, state->next_get_device_proc_addr);
        LayerState::instance().camera_binding_probe().reset();
        LayerState::instance().ui_overlay_probe().release_device(device);
        LayerState::instance().ui_overlay_probe().reset();
        LayerState::instance().depth_probe().reset();
        LayerState::instance().quantic_output_probe().reset();
        detroitvr::log::stop_stock_writer();
#ifdef DETROITVR_PROFILE
        detroitvr::profile::stop();
#endif
    }
    LayerState::instance().remove_device(device);
    if (state->destroy_device != nullptr) {
        state->destroy_device(device, allocator);
    }
}

static void check_stock_sample_chain(VkDevice device) {
    // The loader's device dispatch table is not populated inside vkCreateDevice.
    if(!device || g_sample_route.device.load(std::memory_order_acquire)!=device ||
        g_sample_route.starts_here.load(std::memory_order_acquire)) return;
    const auto loader=GetModuleHandleW(L"vulkan-1.dll");
    if(!loader) return;
    using Update=PFN_vkUpdateDescriptorSets;
    const auto exported=reinterpret_cast<Update>(GetProcAddress(loader,"vkUpdateDescriptorSets"));
    const auto gdpa=reinterpret_cast<PFN_vkGetDeviceProcAddr>(GetProcAddress(loader,"vkGetDeviceProcAddr"));
    if(!gdpa || !detroitvr::stock_sample_chain_starts_here(g_sample_route.app,exported,
        reinterpret_cast<Update>(gdpa(device,"vkUpdateDescriptorSets")),stock_device_update,g_sample_route.next)) return;
    if(!g_sample_route.starts_here.exchange(true,std::memory_order_release))
        detroitvr::log::write(detroitvr::log::Level::Info,"Stock AFR: verified single-pass sampled texture forwarding");
}

VKAPI_ATTR void VKAPI_CALL vkGetDeviceQueue(VkDevice device, uint32_t queue_family_index, uint32_t queue_index, VkQueue* queue) {
    if (g_iat_forward_depth != 0) {
        const auto dispatch = required_device_dispatch<PFN_vkGetDeviceQueue>(device, "vkGetDeviceQueue");
        if (dispatch.function != nullptr) {
            dispatch.function(device, queue_family_index, queue_index, queue);
        }
        return;
    }
    const auto state = LayerState::instance().get_device(device);
    const auto dispatch = required_device_dispatch<PFN_vkGetDeviceQueue>(device, "vkGetDeviceQueue");
    if (dispatch.function == nullptr) {
        return;
    }
    IatForwardScope forward_scope{dispatch.forward_to_iat};
    dispatch.function(device, queue_family_index, queue_index, queue);
    if (state != nullptr && LayerState::instance().is_primary_device(device) && queue != nullptr && *queue != VK_NULL_HANDLE) {
        LayerState::instance().add_queue(*queue, QueueState{device, queue_family_index, queue_index});
        check_stock_sample_chain(device);
        PFN_vkGetPhysicalDeviceProperties2 get_properties2{};
        if (const auto instance_state = LayerState::instance().get_instance(state->instance); instance_state != nullptr) {
            get_properties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
                instance_state->next_get_instance_proc_addr(state->instance, "vkGetPhysicalDeviceProperties2"));
        }
        if (!LayerState::instance().config().uses_openxr()) {
            LayerState::instance().openvr().bind_vulkan(
                state->instance, state->physical_device, device, *queue, queue_family_index, get_properties2);
        }
    }
}

VKAPI_ATTR void VKAPI_CALL vkGetDeviceQueue2(VkDevice device, const VkDeviceQueueInfo2* queue_info, VkQueue* queue) {
    const auto state = LayerState::instance().get_device(device);
    if (state == nullptr || state->get_device_queue2 == nullptr || queue_info == nullptr) {
        return;
    }
    state->get_device_queue2(device, queue_info, queue);
    if (LayerState::instance().is_primary_device(device) && queue != nullptr && *queue != VK_NULL_HANDLE) {
        LayerState::instance().add_queue(*queue, QueueState{device, queue_info->queueFamilyIndex, queue_info->queueIndex});
        check_stock_sample_chain(device);
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateSwapchainKHR(VkDevice device, const VkSwapchainCreateInfoKHR* create_info, const VkAllocationCallbacks* allocator, VkSwapchainKHR* swapchain) {
    if (g_iat_forward_depth != 0) {
        const auto dispatch = required_device_dispatch<PFN_vkCreateSwapchainKHR>(device, "vkCreateSwapchainKHR");
        return dispatch.function != nullptr
            ? dispatch.function(device, create_info, allocator, swapchain)
            : VK_ERROR_INITIALIZATION_FAILED;
    }
    auto* private_resources = private_resource_observer(device);
    auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    const auto state = LayerState::instance().get_device(device);
    const auto dispatch = required_device_dispatch<PFN_vkCreateSwapchainKHR>(device, "vkCreateSwapchainKHR");
    VkSwapchainCreateInfoKHR with_copy{};
    const auto& config=LayerState::instance().config();
    VkImageUsageFlags copy_usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if(config.stock_spectator_left) copy_usage|=VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (create_info && state && config.uses_stock_stereo() &&
        LayerState::instance().is_primary_device(device) && (create_info->imageUsage & copy_usage)!=copy_usage &&
        create_info->imageArrayLayers==1 && !(create_info->flags & VK_SWAPCHAIN_CREATE_PROTECTED_BIT_KHR)) {
        const auto instance=LayerState::instance().get_instance(state->instance);
        const auto capabilities=instance ? reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>(
            instance->next_get_instance_proc_addr(state->instance,"vkGetPhysicalDeviceSurfaceCapabilitiesKHR")) : nullptr;
        VkSurfaceCapabilitiesKHR caps{};
        if (capabilities && capabilities(state->physical_device,create_info->surface,&caps)==VK_SUCCESS &&
            (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) {
            with_copy=*create_info;
            with_copy.imageUsage|=caps.supportedUsageFlags & copy_usage;
            create_info=&with_copy;
        }
    }
    // Presentation affects the physical desktop only. The recorder still
    // sees the original chain with the exact render extent and copy usage.
    VkSwapchainCreateInfoKHR scaled{};
    auto presentation=detroitvr::output::presentation(create_info ? create_info->pNext : nullptr);
    const auto* submit=create_info;
    detroitvr::output::Display offer{};
    if(state && state->output_scaling && create_info) {
        offer=detroitvr::output::state.pending();
        if(offer.matches(device,create_info->surface,create_info->imageExtent)) {
            scaled=*create_info;
            scaled.pNext=&presentation;
            submit=&scaled;
        }
    }
    IatForwardScope forward_scope{dispatch.forward_to_iat};
    const auto result = dispatch.function != nullptr
        ? dispatch.function(device, submit, allocator, swapchain)
        : VK_ERROR_INITIALIZATION_FAILED;
    if (result == VK_SUCCESS && state != nullptr && create_info != nullptr && swapchain != nullptr) {
        if(submit==&scaled) detroitvr::output::state.created(offer,*swapchain);
        if (private_resources) private_resources->swapchain(*swapchain, *create_info);
        const bool readable=create_info->imageArrayLayers==1 && !(create_info->flags & VK_SWAPCHAIN_CREATE_PROTECTED_BIT_KHR);
        LayerState::instance().add_swapchain(*swapchain, SwapchainState{device, create_info->imageExtent, create_info->imageFormat, create_info->surface,
            readable ? create_info->imageUsage : 0u});
        if (LayerState::instance().is_primary_device(device) &&
            quantic_output_probe_enabled(LayerState::instance().config())) {
            LayerState::instance().quantic_output_probe().on_create_swapchain(
                *swapchain, create_info);
        }
        std::ostringstream stream;
        stream << "Observed Vulkan swapchain " << create_info->imageExtent.width << 'x' << create_info->imageExtent.height
               << " format=" << create_info->imageFormat << " usage=" << create_info->imageUsage
               << " colorSpace=" << create_info->imageColorSpace;
        detroitvr::log::write(detroitvr::log::Level::Info, stream.str());
        if (create_info->imageFormat == VK_FORMAT_A2B10G10R10_UNORM_PACK32 ||
            create_info->imageFormat == VK_FORMAT_A2R10G10B10_UNORM_PACK32) {
            detroitvr::log::write(detroitvr::log::Level::Warning,
                "10-bit game output cannot be copied to OpenXR. Disable HDR in Detroit or launch with -TemporarySdr.");
        }
    }
    return result;
}

VKAPI_ATTR void VKAPI_CALL vkDestroySwapchainKHR(VkDevice device, VkSwapchainKHR swapchain, const VkAllocationCallbacks* allocator) {
    if (g_iat_forward_depth != 0) {
        const auto dispatch = required_device_dispatch<PFN_vkDestroySwapchainKHR>(device, "vkDestroySwapchainKHR");
        if (dispatch.function != nullptr) {
            dispatch.function(device, swapchain, allocator);
        }
        return;
    }
    if(LayerState::instance().config().uses_stock_stereo() && LayerState::instance().is_primary_device(device))
        if(auto* xr=LayerState::instance().stereo_if_started()) xr->release_stock_swapchain(device,swapchain);
    auto* private_resources = private_resource_observer(device);
    auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    if (LayerState::instance().is_primary_device(device) &&
        quantic_output_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().quantic_output_probe().on_destroy_swapchain(
            swapchain);
    }
    detroitvr::output::state.destroyed(device,swapchain);
    LayerState::instance().remove_swapchain(swapchain);
    if (private_resources) private_resources->destroy_swapchain(swapchain);
    const auto dispatch = required_device_dispatch<PFN_vkDestroySwapchainKHR>(device, "vkDestroySwapchainKHR");
    if (dispatch.function != nullptr) {
        IatForwardScope forward_scope{dispatch.forward_to_iat};
        dispatch.function(device, swapchain, allocator);
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetSwapchainImagesKHR(VkDevice device, VkSwapchainKHR swapchain, uint32_t* image_count, VkImage* images) {
    if (g_iat_forward_depth != 0) {
        const auto dispatch = required_device_dispatch<PFN_vkGetSwapchainImagesKHR>(device, "vkGetSwapchainImagesKHR");
        return dispatch.function != nullptr
            ? dispatch.function(device, swapchain, image_count, images)
            : VK_ERROR_INITIALIZATION_FAILED;
    }
    auto* private_resources = private_resource_observer(device);
    auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    const auto dispatch = required_device_dispatch<PFN_vkGetSwapchainImagesKHR>(device, "vkGetSwapchainImagesKHR");
    IatForwardScope forward_scope{dispatch.forward_to_iat};
    const auto result = dispatch.function != nullptr
        ? dispatch.function(device, swapchain, image_count, images)
        : VK_ERROR_INITIALIZATION_FAILED;
    if ((result == VK_SUCCESS || result == VK_INCOMPLETE) && images != nullptr && image_count != nullptr) {
        if (private_resources) private_resources->swapchain_images(swapchain, {images, *image_count}, result);
        LayerState::instance().set_swapchain_images(swapchain, {images, *image_count}, result);
        if (LayerState::instance().is_primary_device(device) &&
            quantic_output_probe_enabled(LayerState::instance().config())) {
            LayerState::instance().quantic_output_probe()
                .on_get_swapchain_images(swapchain, *image_count, images);
        }
    }
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL vkAcquireNextImageKHR(VkDevice device, VkSwapchainKHR swapchain, uint64_t timeout, VkSemaphore semaphore, VkFence fence, uint32_t* image_index) {
    if (g_iat_forward_depth != 0) {
        const auto dispatch = required_device_dispatch<PFN_vkAcquireNextImageKHR>(device, "vkAcquireNextImageKHR");
        return dispatch.function != nullptr
            ? dispatch.function(device, swapchain, timeout, semaphore, fence, image_index)
            : VK_ERROR_INITIALIZATION_FAILED;
    }
    DVR_ZONE("Detroit acquire image");
    detroitvr::flat_recorder::Scope acquire_timer(detroitvr::flat_recorder::Phase::Acquire);
    if(fence && g_upload_fences.active(device)) g_upload_fences.forget(device,fence);
    if (auto* resources = private_resource_observer(device)) resources->forget_semaphore(semaphore);
    const auto dispatch = required_device_dispatch<PFN_vkAcquireNextImageKHR>(device, "vkAcquireNextImageKHR");
    IatForwardScope forward_scope{dispatch.forward_to_iat};
    const auto result = dispatch.function != nullptr
        ? dispatch.function(device, swapchain, timeout, semaphore, fence, image_index)
        : VK_ERROR_INITIALIZATION_FAILED;
    if ((result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) && image_index != nullptr) {
        LayerState::instance().acquired_swapchain_image(swapchain, *image_index, result);
    }
    if(result!=VK_SUCCESS && detroitvr::output::state.ready && detroitvr::output::state.current().swapchain==swapchain) {
        static std::atomic_uint count{};
        if(count.fetch_add(1)<4) detroitvr::log::write(detroitvr::log::Level::Info,
            "Native output: acquire result="+std::to_string(result));
    }
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL vkAcquireNextImage2KHR(VkDevice device,
    const VkAcquireNextImageInfoKHR* acquire_info, uint32_t* image_index) {
    const auto dispatch = required_device_dispatch<PFN_vkAcquireNextImage2KHR>(device, "vkAcquireNextImage2KHR");
    if (g_iat_forward_depth != 0) {
        return dispatch.function ? dispatch.function(device, acquire_info, image_index) : VK_ERROR_INITIALIZATION_FAILED;
    }
    if(acquire_info && acquire_info->fence && g_upload_fences.active(device))
        g_upload_fences.forget(device,acquire_info->fence);
    if (auto* resources = private_resource_observer(device); resources && acquire_info)
        resources->forget_semaphore(acquire_info->semaphore);
    IatForwardScope forward_scope{dispatch.forward_to_iat};
    const auto result = dispatch.function ? dispatch.function(device, acquire_info, image_index) : VK_ERROR_INITIALIZATION_FAILED;
    if (acquire_info && image_index && (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR))
        LayerState::instance().acquired_swapchain_image(acquire_info->swapchain, *image_index, result);
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateFence(VkDevice device,const VkFenceCreateInfo* info,
    const VkAllocationCallbacks* allocator,VkFence* fence) {
    bool observe=g_upload_fences.active(device);
    const auto result=forward_stock_fence<vkCreateFence>(device,"vkCreateFence",observe,info,allocator,fence);
    if(observe && result==VK_SUCCESS && info && fence) g_upload_fences.created(device,*fence,*info);
    return result;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyFence(VkDevice device,VkFence fence,const VkAllocationCallbacks* allocator) {
    bool observe=g_upload_fences.active(device) && !detroitvr::PrivateCommandForward<vkDestroyFence>::active;
    if(observe) g_upload_fences.forget(device,fence);
    forward_stock_fence<vkDestroyFence>(device,"vkDestroyFence",observe,fence,allocator);
}

VKAPI_ATTR VkResult VKAPI_CALL vkResetFences(VkDevice device,uint32_t count,const VkFence* fences) {
    bool observe=g_upload_fences.active(device);
    const auto result=forward_stock_fence<vkResetFences>(device,"vkResetFences",observe,count,fences);
    if(observe && result==VK_SUCCESS && fences) g_upload_fences.reset(device,{fences,count});
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetFenceStatus(VkDevice device,VkFence fence) {
    bool observe=g_upload_fences.active(device) && !detroitvr::PrivateCommandForward<vkGetFenceStatus>::active;
    detroitvr::StockTextureUploadFences::Observations observed;
    const auto count=observe ? g_upload_fences.observe(device,{&fence,1},VK_TRUE,observed) : 0;
    const auto result=forward_stock_fence<vkGetFenceStatus>(device,"vkGetFenceStatus",observe,fence);
    if(observe && count) g_upload_fences.completed(device,{observed.data(),count},result);
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL vkWaitForFences(VkDevice device,uint32_t count,const VkFence* fences,
    VkBool32 wait_all,uint64_t timeout) {
    DVR_ZONE("Detroit wait fences");
    detroitvr::flat_recorder::Scope wait_timer(detroitvr::flat_recorder::Phase::WaitFences);
    bool observe=g_upload_fences.active(device) && !detroitvr::PrivateCommandForward<vkWaitForFences>::active;
    detroitvr::StockTextureUploadFences::Observations observed;
    const auto found=observe && fences ? g_upload_fences.observe(device,{fences,count},wait_all,observed) : 0;
    const auto result=forward_stock_fence<vkWaitForFences>(device,"vkWaitForFences",observe,count,fences,wait_all,timeout);
    if(observe && found) g_upload_fences.completed(device,{observed.data(),found},result);
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateSemaphore(VkDevice device, const VkSemaphoreCreateInfo* info,
    const VkAllocationCallbacks* allocator, VkSemaphore* semaphore) {
    auto* resources = private_resource_observer(device);
    const auto dispatch = required_device_dispatch<PFN_vkCreateSemaphore>(device, "vkCreateSemaphore");
    const bool observe = resources && g_iat_forward_depth == 0;
    auto lock = observe ? resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    IatForwardScope forward{dispatch.forward_to_iat};
    const auto result = dispatch.function ? dispatch.function(device, info, allocator, semaphore) : VK_ERROR_INITIALIZATION_FAILED;
    if (observe && result == VK_SUCCESS && info && semaphore) resources->semaphore(*semaphore, *info);
    return result;
}

VKAPI_ATTR void VKAPI_CALL vkDestroySemaphore(VkDevice device, VkSemaphore semaphore, const VkAllocationCallbacks* allocator) {
    auto* resources = private_resource_observer(device);
    const bool observe = resources && g_iat_forward_depth == 0;
    auto lock = observe ? resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    if (observe) resources->forget_semaphore(semaphore);
    const auto dispatch = required_device_dispatch<PFN_vkDestroySemaphore>(device, "vkDestroySemaphore");
    IatForwardScope forward{dispatch.forward_to_iat};
    if (dispatch.function) dispatch.function(device, semaphore, allocator);
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateImage(
    VkDevice device,
    const VkImageCreateInfo* create_info,
    const VkAllocationCallbacks* allocator,
    VkImage* image) {
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkCreateImage>(device,"vkCreateImage",private_resources);
    if(fn.forward_only()) { return fn(device, create_info, allocator, image); }
    auto private_resource_lock = private_resources && !LayerState::instance().config().uses_stock_stereo()
        ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    const auto result = fn.fn != nullptr ? fn(device, create_info, allocator, image) : VK_ERROR_INITIALIZATION_FAILED;
    if (private_resources && result == VK_SUCCESS && create_info && image) private_resources->image(*image, *create_info);
    if(mv::observing() && result==VK_SUCCESS && image) mv::image(device,*image,create_info);
    if(result==VK_SUCCESS && image && LayerState::instance().is_primary_device(device) &&
       scaleform_ui_tracking_enabled(LayerState::instance().config()))
        LayerState::instance().ui_overlay_probe().menu_image(*image,create_info);
    if (result == VK_SUCCESS && LayerState::instance().is_primary_device(device) &&
        dispatch_depth_probe_enabled(LayerState::instance().config()) && image != nullptr) {
        LayerState::instance().depth_probe().on_create_image(*image, create_info);
    }
    if (result == VK_SUCCESS && image != nullptr &&
        LayerState::instance().is_primary_device(device) &&
        quantic_output_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().quantic_output_probe().on_create_image(
            *image, create_info);
    }
    return result;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyImage(VkDevice device, VkImage image, const VkAllocationCallbacks* allocator) {
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkDestroyImage>(device,"vkDestroyImage",private_resources);
    if(fn.forward_only()) { return fn(device, image, allocator); }
    if(mv::observing()) mv::image(device,image,nullptr);
    if(LayerState::instance().is_primary_device(device) && scaleform_ui_tracking_enabled(LayerState::instance().config()))
        LayerState::instance().ui_overlay_probe().menu_image(image,nullptr);
    auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    if (LayerState::instance().is_primary_device(device) && dispatch_depth_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().depth_probe().on_destroy_image(image);
    }
    if (LayerState::instance().is_primary_device(device) &&
        quantic_output_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().quantic_output_probe().on_destroy_image(image);
    }
    if (fn.fn != nullptr) {
        fn(device, image, allocator);
        if (private_resources) {
            private_resources->destroy_image(image);
            if(image) LayerState::instance().retire_private_alpha_image(image);
        }
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateSampler(VkDevice device, const VkSamplerCreateInfo* info,
    const VkAllocationCallbacks* allocator, VkSampler* sampler) {
    auto* resources = private_resource_observer(device);
    const auto next=recording_call<vkCreateSampler>(device,"vkCreateSampler",resources);
    if(next.forward_only()) { return next(device, info, allocator, sampler); }
    std::optional<VkSamplerCreateInfo> filtered;
    if(info && resources && detroitvr::StockTextureQuality::eligible(*info)) {
        if(const auto state=LayerState::instance().get_device(device);state && state->textures.preset)
            filtered=state->textures.apply(*info);
    }
    const auto* actual=filtered ? &*filtered : info;
    VkResult result=VK_ERROR_INITIALIZATION_FAILED;
    {
        auto lock = resources ? resources->lock() : detroitvr::PrivateCameraResources::Lock{};
        if(next) result=next(device,actual,allocator,sampler);
        if(filtered && (result==VK_ERROR_OUT_OF_DEVICE_MEMORY || result==VK_ERROR_TOO_MANY_OBJECTS)) {
            actual=info;
            result=next(device,info,allocator,sampler);
        }
        if(resources && result==VK_SUCCESS && actual && sampler) resources->sampler(*sampler,*actual);
    }
    // Do not advertise the requested filter as applied if creation failed or
    // the game had to use its original sampler. Keep I/O outside the recorder.
    if(filtered && result==VK_SUCCESS && sampler) {
        static std::atomic_uint notes{};
        static std::atomic_bool warned{};
        if(actual==info) {
            if(!warned.exchange(true)) detroitvr::log::write(detroitvr::log::Level::Warning,
                "Texture filter: allocation fallback; using stock for affected samplers");
        } else if(notes.load(std::memory_order_relaxed)<8 && notes.fetch_add(1)<8) {
            std::ostringstream msg;
            msg<<"Texture filter: original="<<(info->anisotropyEnable ? info->maxAnisotropy : 1.f)
               <<" maxLod="<<info->maxLod<<" applied="<<actual->maxAnisotropy<<" bias="<<actual->mipLodBias;
            detroitvr::log::write(detroitvr::log::Level::Info,msg.str());
        }
    }
    return result;
}

VKAPI_ATTR void VKAPI_CALL vkDestroySampler(VkDevice device, VkSampler sampler, const VkAllocationCallbacks* allocator) {
    auto* resources = private_resource_observer(device);
    const auto next=recording_call<vkDestroySampler>(device,"vkDestroySampler",resources);
    if(next.forward_only()) { return next(device, sampler, allocator); }
    auto lock = resources ? resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    if (resources) resources->destroy_sampler(sampler);
    if (next) next(device, sampler, allocator);
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateImageView(
    VkDevice device,
    const VkImageViewCreateInfo* create_info,
    const VkAllocationCallbacks* allocator,
    VkImageView* image_view) {
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkCreateImageView>(device,"vkCreateImageView",private_resources);
    if(fn.forward_only()) { return fn(device, create_info, allocator, image_view); }
    auto private_resource_lock = private_resources && !LayerState::instance().config().uses_stock_stereo()
        ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    const auto result = fn.fn != nullptr ? fn(device, create_info, allocator, image_view) : VK_ERROR_INITIALIZATION_FAILED;
    if (private_resources && result == VK_SUCCESS && create_info && image_view) private_resources->image_view(*image_view, *create_info);
    if(mv::observing() && result==VK_SUCCESS && image_view) mv::view(device,*image_view,create_info);
    if (result == VK_SUCCESS && LayerState::instance().is_primary_device(device) &&
        direct_attachment_observation_enabled(LayerState::instance().config()) && image_view != nullptr) {
        LayerState::instance().depth_probe().on_create_image_view(*image_view, create_info);
    }
    if (result == VK_SUCCESS && image_view != nullptr &&
        LayerState::instance().is_primary_device(device) &&
        scaleform_ui_tracking_enabled(
            LayerState::instance().config())) {
        LayerState::instance().ui_overlay_probe().on_create_image_view(
            *image_view, create_info);
    }
    if (result == VK_SUCCESS && image_view != nullptr &&
        LayerState::instance().is_primary_device(device) &&
        quantic_output_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().quantic_output_probe().on_create_image_view(
            *image_view, create_info);
    }
    return result;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyImageView(VkDevice device, VkImageView image_view, const VkAllocationCallbacks* allocator) {
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkDestroyImageView>(device,"vkDestroyImageView",private_resources);
    if(fn.forward_only()) { return fn(device, image_view, allocator); }
    auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    if (LayerState::instance().is_primary_device(device) && direct_attachment_observation_enabled(LayerState::instance().config())) {
        LayerState::instance().depth_probe().on_destroy_image_view(image_view);
    }
    if (LayerState::instance().is_primary_device(device) &&
        scaleform_ui_tracking_enabled(
            LayerState::instance().config())) {
        LayerState::instance().ui_overlay_probe().on_destroy_image_view(image_view);
    }
    if (LayerState::instance().is_primary_device(device) &&
        quantic_output_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().quantic_output_probe().on_destroy_image_view(
            image_view);
    }
    if(mv::observing()) mv::view(device,image_view,nullptr);
    if (private_resources) private_resources->destroy_image_view(image_view);
    if (fn.fn != nullptr) {
        fn(device, image_view, allocator);
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateRenderPass(
    VkDevice device,
    const VkRenderPassCreateInfo* create_info,
    const VkAllocationCallbacks* allocator,
    VkRenderPass* render_pass) {
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkCreateRenderPass>(device,"vkCreateRenderPass",private_resources);
    if(fn.forward_only()) { return fn(device, create_info, allocator, render_pass); }
    auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    const auto result = fn.fn != nullptr ? fn(device, create_info, allocator, render_pass) : VK_ERROR_INITIALIZATION_FAILED;
    if (private_resources && result == VK_SUCCESS && create_info && render_pass) private_resources->render_pass(*render_pass, *create_info);
    if(result==VK_SUCCESS && render_pass && atlas::enabled()) atlas::pass(device,*render_pass,create_info);
    if(mv::observing() && result==VK_SUCCESS && render_pass) mv::pass(device,*render_pass,create_info);
    if (result == VK_SUCCESS && LayerState::instance().is_primary_device(device) &&
        dispatch_depth_probe_enabled(LayerState::instance().config()) && render_pass != nullptr) {
        LayerState::instance().depth_probe().on_create_render_pass(*render_pass, create_info);
    }
    if (result == VK_SUCCESS && render_pass != nullptr &&
        LayerState::instance().is_primary_device(device) &&
        direct_iat_camera_binding_probe_enabled(
            LayerState::instance().config())) {
        LayerState::instance().camera_binding_probe().on_create_render_pass(
            *render_pass, create_info);
    }
    if (result == VK_SUCCESS && render_pass != nullptr &&
        LayerState::instance().is_primary_device(device) &&
        scaleform_ui_tracking_enabled(
            LayerState::instance().config())) {
        if (const auto context =
                game_vulkan_context(device);
            context.has_value()) {
            LayerState::instance().ui_overlay_probe()
                .on_create_render_pass(
                    *context, *render_pass, create_info);
        }
    }
    return result;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyRenderPass(VkDevice device, VkRenderPass render_pass, const VkAllocationCallbacks* allocator) {
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkDestroyRenderPass>(device,"vkDestroyRenderPass",private_resources);
    if(fn.forward_only()) { return fn(device, render_pass, allocator); }
    if(atlas::enabled()) atlas::pass(device,render_pass,nullptr);
    if(mv::observing()) mv::pass(device,render_pass,nullptr);
    auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    if (LayerState::instance().is_primary_device(device) && dispatch_depth_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().depth_probe().on_destroy_render_pass(render_pass);
    }
    if (LayerState::instance().is_primary_device(device) &&
        direct_iat_camera_binding_probe_enabled(
            LayerState::instance().config())) {
        LayerState::instance().camera_binding_probe().on_destroy_render_pass(
            render_pass);
    }
    if (LayerState::instance().is_primary_device(device) &&
        scaleform_ui_tracking_enabled(
            LayerState::instance().config())) {
        LayerState::instance().ui_overlay_probe().on_destroy_render_pass(render_pass);
    }
    if (private_resources) {
        LayerState::instance().private_packed_writers().forget_pass(render_pass);
        private_resources->destroy_render_pass(render_pass);
    }
    if (fn.fn != nullptr) {
        fn(device, render_pass, allocator);
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateFramebuffer(
    VkDevice device,
    const VkFramebufferCreateInfo* create_info,
    const VkAllocationCallbacks* allocator,
    VkFramebuffer* framebuffer) {
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkCreateFramebuffer>(device,"vkCreateFramebuffer",private_resources);
    if(fn.forward_only()) { return fn(device, create_info, allocator, framebuffer); }
    auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    const auto result = fn.fn != nullptr ? fn(device, create_info, allocator, framebuffer) : VK_ERROR_INITIALIZATION_FAILED;
    if (private_resources && result == VK_SUCCESS && create_info && framebuffer) private_resources->framebuffer(*framebuffer, *create_info);
    if(mv::observing() && result==VK_SUCCESS && framebuffer) mv::framebuffer(device,*framebuffer,create_info);
    if (result == VK_SUCCESS && LayerState::instance().is_primary_device(device) &&
        direct_attachment_observation_enabled(LayerState::instance().config()) && framebuffer != nullptr) {
        LayerState::instance().depth_probe().on_create_framebuffer(*framebuffer, create_info);
    }
    if (result == VK_SUCCESS && LayerState::instance().is_primary_device(device) &&
        direct_iat_camera_binding_probe_enabled(LayerState::instance().config()) && framebuffer != nullptr) {
        LayerState::instance().camera_binding_probe().on_create_framebuffer(*framebuffer, create_info);
    }
    if (result == VK_SUCCESS && framebuffer != nullptr &&
        LayerState::instance().is_primary_device(device) &&
        scaleform_ui_tracking_enabled(
            LayerState::instance().config())) {
        if (const auto context =
                game_vulkan_context(device);
            context.has_value()) {
            LayerState::instance().ui_overlay_probe()
                .on_create_framebuffer(
                    *context, *framebuffer, create_info);
        }
    }
    return result;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyFramebuffer(VkDevice device, VkFramebuffer framebuffer, const VkAllocationCallbacks* allocator) {
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkDestroyFramebuffer>(device,"vkDestroyFramebuffer",private_resources);
    if(fn.forward_only()) { return fn(device, framebuffer, allocator); }
    auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    if (LayerState::instance().is_primary_device(device) && direct_attachment_observation_enabled(LayerState::instance().config())) {
        LayerState::instance().depth_probe().on_destroy_framebuffer(framebuffer);
    }
    if (LayerState::instance().is_primary_device(device) &&
        direct_iat_camera_binding_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().camera_binding_probe().on_destroy_framebuffer(framebuffer);
    }
    if (LayerState::instance().is_primary_device(device) &&
        scaleform_ui_tracking_enabled(
            LayerState::instance().config())) {
        LayerState::instance().ui_overlay_probe().on_destroy_framebuffer(framebuffer);
    }
    if (private_resources) private_resources->destroy_framebuffer(framebuffer);
    if(mv::observing()) mv::framebuffer(device,framebuffer,nullptr);
    if (fn.fn != nullptr) {
        fn(device, framebuffer, allocator);
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateShaderModule(
    VkDevice device,
    const VkShaderModuleCreateInfo* create_info,
    const VkAllocationCallbacks* allocator,
    VkShaderModule* shader_module) {
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkCreateShaderModule>(device,"vkCreateShaderModule",private_resources);
    if(fn.forward_only()) { return fn(device, create_info, allocator, shader_module); }
    auto& layer = LayerState::instance();
    auto private_resource_lock = private_resources && !layer.config().uses_stock_stereo()
        ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    const auto primary_device = layer.is_primary_device(device);
    VkShaderModuleCreateInfo replacement_info{};
    auto replace_verified_matrix =
        primary_device &&
        direct_iat_camera_binding_probe_enabled(layer.config()) &&
        layer.camera_binding_probe().prepare_verified_matrix_shader_create_info(
            create_info, replacement_info);
    std::array<uint32_t,8056/sizeof(uint32_t)> focus;
    const auto& cfg=layer.config();
    const bool stock_module=!replace_verified_matrix && primary_device && cfg.enabled && cfg.uses_openxr() &&
        cfg.uses_stock_stereo() && create_info && create_info->pCode;
    const bool replace_focus=stock_module && cfg.stock_disable_dof &&
        (create_info->codeSize==8004 || create_info->codeSize==8056) &&
        detroitvr::stock_sharp_focus({create_info->pCode,create_info->codeSize/sizeof(uint32_t)},
            {focus.data(),create_info->codeSize/sizeof(uint32_t)});
    std::unique_ptr<detroitvr::StockTaaColorModule> current_color;
    std::unique_ptr<detroitvr::StockTaaAreaModule> area_color;
    bool center_depth=false;
    if(replace_focus) {
        replacement_info=*create_info;
        replacement_info.pCode=focus.data();
    } else if(stock_module && cfg.stock_taa_current_color && !create_info->pNext && !create_info->flags &&
              create_info->codeSize==detroitvr::kStockTaaBytes) {
        current_color=detroitvr::stock_taa_current_color({create_info->pCode,create_info->codeSize/sizeof(uint32_t)});
        if(current_color) {
            center_depth=layer.stock_center_depth() && detroitvr::stock_taa_center_depth(*current_color);
            replacement_info=*create_info;
            replacement_info.codeSize=current_color->size()*sizeof(uint32_t);
            replacement_info.pCode=current_color->data();
        }
    } else if(stock_module && cfg.stock_taa_current_color && !create_info->pNext && !create_info->flags &&
              create_info->codeSize==detroitvr::kStockTaaDownsampleBytes) {
        area_color=detroitvr::stock_taa_area_color({create_info->pCode,create_info->codeSize/sizeof(uint32_t)});
        if(area_color) {
            replacement_info=*create_info;
            replacement_info.codeSize=area_color->size()*sizeof(uint32_t);
            replacement_info.pCode=area_color->data();
        }
    }
    const bool replaced=replace_verified_matrix || replace_focus || current_color || area_color;
    const auto* driver_create_info = replaced ? &replacement_info : create_info;
    auto result = fn.fn != nullptr
        ? fn(device, driver_create_info, allocator, shader_module)
        : VK_ERROR_INITIALIZATION_FAILED;
    if(replace_focus && result==VK_SUCCESS) {
        static std::atomic_bool logged{};
        if(!logged.exchange(true)) detroitvr::log::write(detroitvr::log::Level::Info,
            "Stock AFR: verified sharp DoF finish accepted; original exposure preserved");
    }
    if(current_color && result==VK_SUCCESS) {
        static std::atomic_bool logged{};
        if(!logged.exchange(true)) detroitvr::log::write(detroitvr::log::Level::Info,
            center_depth ? "Stock AFR: simulator current-color and center-depth TAA accepted; awaiting submitted dispatch" :
                "Stock AFR: current-color TAA comparison module accepted; awaiting submitted dispatch");
    }
    if(area_color && result==VK_SUCCESS) {
        static std::atomic_bool logged{};
        if(!logged.exchange(true)) detroitvr::log::write(detroitvr::log::Level::Info,
            "Stock AFR: supersampled area-color module accepted; awaiting submitted dispatch");
    }
    if (result != VK_SUCCESS && replaced && fn.fn != nullptr) {
        static std::atomic_bool replacement_fallback_logged{false};
        if (!replacement_fallback_logged.exchange(true)) {
            detroitvr::log::write(
                detroitvr::log::Level::Warning,
                area_color ? "Stock AFR: driver rejected area-color TAA, retrying original shader" :
                current_color ? "Stock AFR: driver rejected current-color TAA comparison, retrying original shader" :
                replace_focus ? "Stock AFR: driver rejected sharp DoF finish, retrying original shader" :
                "Detroit's Vulkan driver rejected the guarded matrix shader; retrying the original module and keeping sequential stereo inactive");
        }
        if (shader_module != nullptr) {
            *shader_module = VK_NULL_HANDLE;
        }
        driver_create_info=create_info;
        result = fn(device, driver_create_info, allocator, shader_module);
        replace_verified_matrix = false;
    }
    if (private_resources && result == VK_SUCCESS && shader_module && create_info)
        private_resources->shader(*shader_module, *driver_create_info);
    if (result == VK_SUCCESS && shader_module != nullptr &&
        primary_device &&
        direct_iat_camera_binding_probe_enabled(layer.config())) {
        // Classify by Detroit's original bytes even when the driver receives
        // the guarded replacement, preserving all exact pipeline fingerprints.
        layer.camera_binding_probe().on_create_shader_module(
            *shader_module, create_info, replace_verified_matrix);
    }
    if (result == VK_SUCCESS && shader_module != nullptr &&
        primary_device &&
        scaleform_ui_tracking_enabled(
            layer.config())) {
        layer.ui_overlay_probe()
            .on_create_shader_module(*shader_module, create_info);
    }
    if (result == VK_SUCCESS && shader_module != nullptr &&
        primary_device && quantic_output_probe_enabled(layer.config())) {
        layer.quantic_output_probe().on_create_shader_module(
            *shader_module, create_info);
    }
    if(result==VK_SUCCESS && stock_module && shader_module && atlas::enabled())
        atlas::module(device,*shader_module,driver_create_info);
    return result;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyShaderModule(
    VkDevice device,
    VkShaderModule shader_module,
    const VkAllocationCallbacks* allocator) {
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkDestroyShaderModule>(device,"vkDestroyShaderModule",private_resources);
    if(fn.forward_only()) { return fn(device, shader_module, allocator); }
    if(atlas::enabled()) atlas::module(device,shader_module,nullptr);
    auto private_resource_lock = private_resources && !LayerState::instance().config().uses_stock_stereo()
        ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    if (private_resources) private_resources->destroy_shader(shader_module);
    if (LayerState::instance().is_primary_device(device) &&
        direct_iat_camera_binding_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().camera_binding_probe().on_destroy_shader_module(
            shader_module);
    }
    if (LayerState::instance().is_primary_device(device) &&
        scaleform_ui_tracking_enabled(
            LayerState::instance().config())) {
        LayerState::instance().ui_overlay_probe()
            .on_destroy_shader_module(shader_module);
    }
    if (LayerState::instance().is_primary_device(device) &&
        quantic_output_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().quantic_output_probe().on_destroy_shader_module(
            shader_module);
    }
    if (fn.fn != nullptr) {
        fn(device, shader_module, allocator);
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateGraphicsPipelines(
    VkDevice device,
    VkPipelineCache pipeline_cache,
    uint32_t create_info_count,
    const VkGraphicsPipelineCreateInfo* create_infos,
    const VkAllocationCallbacks* allocator,
    VkPipeline* pipelines) {
    auto* private_resources = private_resource_observer(device);
    const auto observe=[&](PFN_vkCreateGraphicsPipelines fn,bool metadata_only) -> VkResult {
        DVR_ZONE("Detroit graphics pipelines");
        // A new stock pipeline isn't visible to other game threads until we
        // return. Serialize publication, not the driver's shader compilation.
        const bool stock=private_resources && LayerState::instance().config().uses_stock_stereo();
        auto private_resource_lock = private_resources && !stock ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};
        const bool timing=stock && atlas::enabled();
        if(timing) ++detroitvr::native_timing::originals;
        const auto start=timing ? std::chrono::steady_clock::now():std::chrono::steady_clock::time_point{};
        const auto result = fn != nullptr
            ? fn(device, pipeline_cache, create_info_count, create_infos, allocator, pipelines)
            : VK_ERROR_INITIALIZATION_FAILED;
        if(timing) {
            --detroitvr::native_timing::originals;
            detroitvr::native_timing::game.record(std::chrono::steady_clock::now()-start);
        }
        if(stock && result==VK_SUCCESS && create_infos && pipelines && atlas::enabled())
            for(uint32_t i=0;i<create_info_count;++i) if(pipelines[i])
                atlas::pipeline(device,pipelines[i],create_infos+i);
        if (private_resources && fn && create_infos && pipelines) {
            if(stock) private_resource_lock=private_resources->lock();
            for (uint32_t i{}; i<create_info_count; ++i) if (pipelines[i]) {
                const auto& info=create_infos[i];
                private_resources->pipeline(pipelines[i],info.layout,VK_PIPELINE_BIND_POINT_GRAPHICS,
                    info.stageCount<=6 && info.pStages ? std::span(info.pStages,info.stageCount) : std::span<const VkPipelineShaderStageCreateInfo>{},
                    !info.pNext && (info.flags & (VK_PIPELINE_CREATE_LIBRARY_BIT_KHR | VK_PIPELINE_CREATE_DERIVATIVE_BIT))==0);
                private_resources->graphics_raster(pipelines[i],info);
                if(!metadata_only && result==VK_SUCCESS) LayerState::instance().capture_private_packed_writer(device,pipelines[i],info);
            }
        }
        if ((result == VK_SUCCESS || result == VK_PIPELINE_COMPILE_REQUIRED_EXT) &&
            LayerState::instance().is_primary_device(device) &&
            direct_iat_camera_binding_probe_enabled(LayerState::instance().config())) {
            LayerState::instance().camera_binding_probe().on_create_graphics_pipelines(
                create_info_count, create_infos, pipelines);
        }
        if ((result == VK_SUCCESS ||
                result == VK_PIPELINE_COMPILE_REQUIRED_EXT) &&
            LayerState::instance().is_primary_device(device) &&
            scaleform_ui_tracking_enabled(
                LayerState::instance().config())) {
            LayerState::instance().ui_overlay_probe()
                .on_create_graphics_pipelines(
                    create_info_count, create_infos, pipelines);
        }
        return result;
    };
    return observe_graphics_call<vkCreateGraphicsPipelines>(device,"vkCreateGraphicsPipelines",private_resources,observe,device, pipeline_cache, create_info_count, create_infos, allocator, pipelines);
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateComputePipelines(
    VkDevice device,
    VkPipelineCache pipeline_cache,
    uint32_t create_info_count,
    const VkComputePipelineCreateInfo* create_infos,
    const VkAllocationCallbacks* allocator,
    VkPipeline* pipelines) {
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkCreateComputePipelines>(device,"vkCreateComputePipelines",private_resources);
    if(fn.forward_only()) { return fn(device, pipeline_cache, create_info_count, create_infos, allocator, pipelines); }
    const bool stock=private_resources && LayerState::instance().config().uses_stock_stereo();
    auto private_resource_lock = private_resources && !stock ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    const auto result = fn.fn != nullptr
        ? fn(device, pipeline_cache, create_info_count, create_infos, allocator, pipelines)
        : VK_ERROR_INITIALIZATION_FAILED;
    if (private_resources && fn && create_infos && pipelines) {
        if(stock) private_resource_lock=private_resources->lock();
        for (uint32_t i{}; i<create_info_count; ++i) if (pipelines[i]) {
            const auto& info=create_infos[i];
            private_resources->pipeline(pipelines[i],info.layout,VK_PIPELINE_BIND_POINT_COMPUTE,std::span(&info.stage,1),
                !info.pNext && (info.flags & (VK_PIPELINE_CREATE_LIBRARY_BIT_KHR | VK_PIPELINE_CREATE_DERIVATIVE_BIT))==0);
        }
    }
    if ((result == VK_SUCCESS || result == VK_PIPELINE_COMPILE_REQUIRED_EXT) &&
        LayerState::instance().is_primary_device(device) &&
        direct_iat_camera_binding_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().camera_binding_probe().on_create_compute_pipelines(
            create_info_count, create_infos, pipelines);
    }
    if ((result == VK_SUCCESS || result == VK_PIPELINE_COMPILE_REQUIRED_EXT) &&
        LayerState::instance().is_primary_device(device) &&
        quantic_output_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().quantic_output_probe()
            .on_create_compute_pipelines(
                create_info_count, create_infos, pipelines);
    }
    return result;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyPipeline(
    VkDevice device,
    VkPipeline pipeline,
    const VkAllocationCallbacks* allocator) {
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkDestroyPipeline>(device,"vkDestroyPipeline",private_resources);
    if(fn.forward_only()) { return fn(device, pipeline, allocator); }
    if(atlas::enabled()) atlas::pipeline(device,pipeline,nullptr);
    auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    if (private_resources) {
        LayerState::instance().private_packed_writers().forget(pipeline);
        private_resources->destroy_pipeline(pipeline);
    }
    if (LayerState::instance().is_primary_device(device) &&
        direct_iat_camera_binding_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().camera_binding_probe().on_destroy_pipeline(pipeline);
    }
    if (LayerState::instance().is_primary_device(device) &&
        scaleform_ui_tracking_enabled(
            LayerState::instance().config())) {
        LayerState::instance().ui_overlay_probe().on_destroy_pipeline(
            pipeline);
    }
    if (LayerState::instance().is_primary_device(device) &&
        quantic_output_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().quantic_output_probe().on_destroy_pipeline(
            pipeline);
    }
    if (fn.fn != nullptr) {
        fn(device, pipeline, allocator);
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdFillBuffer(VkCommandBuffer command_buffer, VkBuffer destination, VkDeviceSize offset, VkDeviceSize size, uint32_t data) {
    const auto device = LayerState::instance().primary_device();
    auto* resources = private_resource_observer(device);
    const auto fn=recording_call<vkCmdFillBuffer>(device,"vkCmdFillBuffer",resources);
    if(fn.forward_only()) { return fn(command_buffer, destination, offset, size, data); }
    auto guard = resources ? resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    if (fn) {
        if (resources) resources->gpu_write(destination, offset, size,command_buffer);
        fn(command_buffer, destination, offset, size, data);
        if (resources) resources->buffer_write(command_buffer, destination, offset, size);
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdCopyImageToBuffer(VkCommandBuffer command_buffer, VkImage source, VkImageLayout layout, VkBuffer destination, uint32_t region_count, const VkBufferImageCopy* regions) {
    const auto device = LayerState::instance().primary_device();
    auto* resources = private_resource_observer(device);
    const auto fn=recording_call<vkCmdCopyImageToBuffer>(device,"vkCmdCopyImageToBuffer",resources);
    if(fn.forward_only()) { return fn(command_buffer, source, layout, destination, region_count, regions); }
    auto guard = resources ? resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    if (fn) {
        if (resources) resources->gpu_write(destination, 0, VK_WHOLE_SIZE,command_buffer);
        fn(command_buffer, source, layout, destination, region_count, regions);
        if (resources) resources->buffer_write(command_buffer, destination, 0, VK_WHOLE_SIZE);
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkBindImageMemory(VkDevice device, VkImage image, VkDeviceMemory memory, VkDeviceSize offset) {
    auto* resources = private_resource_observer(device);
    const auto fn=recording_call<vkBindImageMemory>(device,"vkBindImageMemory",resources);
    if(fn.forward_only()) { return fn(device, image, memory, offset); }
    // Resolve loader exports before taking the shared binding/map lock. The
    // bind and publication must still exclude temporary selector maps.
    PFN_vkGetImageMemoryRequirements requirements_fn{};
    if(resources && fn) {
        constexpr auto name="vkGetImageMemoryRequirements";
        if(fn.import) {
            static thread_local detroitvr::VulkanNextProcCache<PFN_vkGetImageMemoryRequirements> exports;
            requirements_fn=exports.find(device,LayerState::instance().device_dispatch_generation(),name,[&] {
                return reinterpret_cast<PFN_vkGetImageMemoryRequirements>(
                    GetProcAddress(GetModuleHandleW(L"vulkan-1.dll"),name));
            });
        } else requirements_fn=device_proc<PFN_vkGetImageMemoryRequirements>(device,name);
    }
    auto guard = resources ? resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    const auto result = fn ? fn(device, image, memory, offset) : VK_ERROR_INITIALIZATION_FAILED;
    if (resources && result == VK_SUCCESS) {
        VkMemoryRequirements requirements{};
        if (requirements_fn) requirements_fn(device, image, &requirements);
        bool alias_does_not_require_dedicated_memory = false;
        if (requirements.size && resources->needs_alias_requirements(image, memory)) {
            PFN_vkGetImageMemoryRequirements2KHR query{};
            if (fn.import) {
                const auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
                    GetProcAddress(GetModuleHandleW(L"vulkan-1.dll"), "vkGetDeviceProcAddr"));
                if (gdpa) query = reinterpret_cast<PFN_vkGetImageMemoryRequirements2KHR>(
                    gdpa(device, "vkGetImageMemoryRequirements2KHR"));
            } else {
                query = device_proc<PFN_vkGetImageMemoryRequirements2KHR>(device, "vkGetImageMemoryRequirements2KHR");
            }
            if (query) {
                VkImageMemoryRequirementsInfo2 req{VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2};
                req.image = image;
                VkMemoryDedicatedRequirements dedication{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS};
                dedication.requiresDedicatedAllocation = VK_TRUE;
                VkMemoryRequirements2 out{VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2, &dedication};
                query(device, &req, &out);
                alias_does_not_require_dedicated_memory = !dedication.requiresDedicatedAllocation &&
                    out.memoryRequirements.size == requirements.size;
            }
        }
        resources->bind_image_memory(image, memory, offset, requirements.size, alias_does_not_require_dedicated_memory);
    }
    return result;
}

VKAPI_ATTR void VKAPI_CALL vkCmdCopyQueryPoolResults(VkCommandBuffer command_buffer, VkQueryPool query_pool,
    uint32_t first_query, uint32_t query_count, VkBuffer destination, VkDeviceSize offset, VkDeviceSize stride, VkQueryResultFlags flags) {
    const auto device = LayerState::instance().primary_device();
    auto* resources = private_resource_observer(device);
    const auto fn=recording_call<vkCmdCopyQueryPoolResults>(device,"vkCmdCopyQueryPoolResults",resources);
    if(fn.forward_only()) { return fn(command_buffer, query_pool, first_query, query_count, destination, offset, stride, flags); }
    auto guard = resources ? resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    if (fn) {
        fn(command_buffer, query_pool, first_query, query_count, destination, offset, stride, flags);
        if (resources) resources->buffer_write(command_buffer, destination, 0, VK_WHOLE_SIZE);
        if (resources) resources->gpu_write(destination, 0, VK_WHOLE_SIZE,command_buffer);
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateDescriptorPool(VkDevice device,
    const VkDescriptorPoolCreateInfo* create_info, const VkAllocationCallbacks* allocator, VkDescriptorPool* pool) {
    auto* resources = private_resource_observer(device);
    const auto fn=recording_call<vkCreateDescriptorPool>(device,"vkCreateDescriptorPool",resources);
    if(fn.forward_only()) { return fn(device, create_info, allocator, pool); }
    auto guard = resources ? resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    const auto result = fn ? fn(device, create_info, allocator, pool) : VK_ERROR_INITIALIZATION_FAILED;
    if (resources && result == VK_SUCCESS && create_info && pool) resources->pool(*pool, *create_info);
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL vkAllocateDescriptorSets(
    VkDevice device,
    const VkDescriptorSetAllocateInfo* allocate_info,
    VkDescriptorSet* descriptor_sets) {
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkAllocateDescriptorSets>(device,"vkAllocateDescriptorSets",private_resources);
    if(fn.forward_only()) { return fn(device, allocate_info, descriptor_sets); }
    // A new set isn't visible to the app until we return. The pool is
    // externally synchronized; don't block unrelated stock recorders in the ICD.
    auto private_resource_lock = private_resources && !LayerState::instance().config().uses_stock_stereo()
        ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    const auto result = fn.fn != nullptr
        ? fn(device, allocate_info, descriptor_sets)
        : VK_ERROR_INITIALIZATION_FAILED;
    if (result == VK_SUCCESS && allocate_info != nullptr &&
        descriptor_sets != nullptr &&
        LayerState::instance().is_primary_device(device) &&
        quantic_output_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().quantic_output_probe()
            .on_allocate_descriptor_sets(
                allocate_info,
                descriptor_sets);
    }
    if (private_resources && result == VK_SUCCESS && allocate_info && descriptor_sets) private_resources->allocated(*allocate_info, std::span(descriptor_sets, allocate_info->descriptorSetCount));
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL vkFreeDescriptorSets(
    VkDevice device,
    VkDescriptorPool descriptor_pool,
    uint32_t descriptor_set_count,
    const VkDescriptorSet* descriptor_sets) {
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkFreeDescriptorSets>(device,"vkFreeDescriptorSets",private_resources);
    if(fn.forward_only()) { return fn(device, descriptor_pool, descriptor_set_count, descriptor_sets); }
    auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    const auto result = fn.fn != nullptr
        ? fn(device, descriptor_pool, descriptor_set_count, descriptor_sets)
        : VK_ERROR_INITIALIZATION_FAILED;
    if (LayerState::instance().is_primary_device(device) &&
        quantic_output_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().quantic_output_probe()
            .on_free_descriptor_sets(
                descriptor_set_count, descriptor_sets, result);
    }
    if (private_resources && result == VK_SUCCESS) private_resources->freed(std::span(descriptor_sets, descriptor_set_count));
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL vkResetDescriptorPool(
    VkDevice device,
    VkDescriptorPool descriptor_pool,
    VkDescriptorPoolResetFlags flags) {
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkResetDescriptorPool>(device,"vkResetDescriptorPool",private_resources);
    if(fn.forward_only()) { return fn(device, descriptor_pool, flags); }
    auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    const auto result = fn.fn != nullptr
        ? fn(device, descriptor_pool, flags)
        : VK_ERROR_INITIALIZATION_FAILED;
    if (LayerState::instance().is_primary_device(device) &&
        quantic_output_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().quantic_output_probe()
            .on_reset_descriptor_pool(descriptor_pool, result);
    }
    if (private_resources && result == VK_SUCCESS) private_resources->reset_pool(descriptor_pool, false);
    return result;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyDescriptorPool(
    VkDevice device,
    VkDescriptorPool descriptor_pool,
    const VkAllocationCallbacks* allocator) {
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkDestroyDescriptorPool>(device,"vkDestroyDescriptorPool",private_resources);
    if(fn.forward_only()) { return fn(device, descriptor_pool, allocator); }
    auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    if (LayerState::instance().is_primary_device(device) &&
        quantic_output_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().quantic_output_probe()
            .on_destroy_descriptor_pool(descriptor_pool);
    }
    if (fn.fn != nullptr) {
        fn(device, descriptor_pool, allocator);
    }
    if (private_resources) private_resources->reset_pool(descriptor_pool, true);
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateDescriptorSetLayout(
    VkDevice device,
    const VkDescriptorSetLayoutCreateInfo* create_info,
    const VkAllocationCallbacks* allocator,
    VkDescriptorSetLayout* set_layout) {
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkCreateDescriptorSetLayout>(device,"vkCreateDescriptorSetLayout",private_resources);
    if(fn.forward_only()) { return fn(device, create_info, allocator, set_layout); }
    auto private_resource_lock = private_resources && !LayerState::instance().config().uses_stock_stereo()
        ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    const auto result = fn.fn != nullptr
        ? fn(device, create_info, allocator, set_layout)
        : VK_ERROR_INITIALIZATION_FAILED;
    if (result == VK_SUCCESS && set_layout != nullptr &&
        LayerState::instance().is_primary_device(device) &&
        direct_iat_camera_binding_probe_enabled(
            LayerState::instance().config())) {
        LayerState::instance().camera_binding_probe()
             .on_create_descriptor_set_layout(*set_layout, create_info);
    }
    if (result == VK_SUCCESS && set_layout != nullptr &&
        LayerState::instance().is_primary_device(device) &&
        quantic_output_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().quantic_output_probe()
            .on_create_descriptor_set_layout(*set_layout, create_info);
    }
    if (private_resources && result == VK_SUCCESS && create_info && set_layout) private_resources->layout(*set_layout, *create_info);
    return result;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyDescriptorSetLayout(
    VkDevice device,
    VkDescriptorSetLayout set_layout,
    const VkAllocationCallbacks* allocator) {
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkDestroyDescriptorSetLayout>(device,"vkDestroyDescriptorSetLayout",private_resources);
    if(fn.forward_only()) { return fn(device, set_layout, allocator); }
    auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    if (LayerState::instance().is_primary_device(device) &&
        direct_iat_camera_binding_probe_enabled(
            LayerState::instance().config())) {
        LayerState::instance().camera_binding_probe()
             .on_destroy_descriptor_set_layout(set_layout);
    }
    if (LayerState::instance().is_primary_device(device) &&
        quantic_output_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().quantic_output_probe()
            .on_destroy_descriptor_set_layout(set_layout);
    }
    if (fn.fn != nullptr) {
        fn(device, set_layout, allocator);
    }
    if (private_resources) private_resources->destroy_layout(set_layout);
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreatePipelineLayout(
    VkDevice device,
    const VkPipelineLayoutCreateInfo* create_info,
    const VkAllocationCallbacks* allocator,
    VkPipelineLayout* pipeline_layout) {
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkCreatePipelineLayout>(device,"vkCreatePipelineLayout",private_resources);
    if(fn.forward_only()) { return fn(device, create_info, allocator, pipeline_layout); }
    auto private_resource_lock = private_resources && !LayerState::instance().config().uses_stock_stereo()
        ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    const auto result = fn.fn != nullptr
        ? fn(device, create_info, allocator, pipeline_layout)
        : VK_ERROR_INITIALIZATION_FAILED;
    if (result == VK_SUCCESS && pipeline_layout != nullptr &&
        LayerState::instance().is_primary_device(device) &&
        direct_iat_camera_binding_probe_enabled(
            LayerState::instance().config())) {
        LayerState::instance().camera_binding_probe()
            .on_create_pipeline_layout(*pipeline_layout, create_info);
    }
    if (result == VK_SUCCESS && pipeline_layout && atlas::enabled())
        atlas::layout(device,*pipeline_layout,create_info);
    if (private_resources && result == VK_SUCCESS && create_info && pipeline_layout) private_resources->pipeline_layout(*pipeline_layout, *create_info);
    return result;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyPipelineLayout(
    VkDevice device,
    VkPipelineLayout pipeline_layout,
    const VkAllocationCallbacks* allocator) {
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkDestroyPipelineLayout>(device,"vkDestroyPipelineLayout",private_resources);
    if(fn.forward_only()) { return fn(device, pipeline_layout, allocator); }
    if(atlas::enabled()) atlas::layout(device,pipeline_layout,nullptr);
    auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    if (LayerState::instance().is_primary_device(device) &&
        direct_iat_camera_binding_probe_enabled(
            LayerState::instance().config())) {
        LayerState::instance().camera_binding_probe()
            .on_destroy_pipeline_layout(pipeline_layout);
    }
    if (fn.fn != nullptr) {
        fn(device, pipeline_layout, allocator);
    }
    if (private_resources) private_resources->destroy_pipeline_layout(pipeline_layout);
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateCommandPool(VkDevice device,const VkCommandPoolCreateInfo* info,
    const VkAllocationCallbacks* allocator,VkCommandPool* pool) {
    auto* resources=private_resource_observer(device);
    const auto fn=recording_call<vkCreateCommandPool>(device,"vkCreateCommandPool",resources);
    if(!fn) return VK_ERROR_INITIALIZATION_FAILED;
    if(fn.forward_only()) return fn(device,info,allocator,pool);
    const auto result=fn(device,info,allocator,pool);
    if(resources && result==VK_SUCCESS && info && pool && info->sType==VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO &&
        !info->pNext && !(info->flags&VK_COMMAND_POOL_CREATE_PROTECTED_BIT)) {
        const auto owner=LayerState::instance().get_device(device);
        if(owner && info->queueFamilyIndex<owner->stock_sync_families.size())
            resources->stock_sync_pool(*pool,owner->stock_sync_families[info->queueFamilyIndex].queueFlags);
    }
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL vkAllocateCommandBuffers(
    VkDevice device,
    const VkCommandBufferAllocateInfo* allocate_info,
    VkCommandBuffer* command_buffers) {
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkAllocateCommandBuffers>(device,"vkAllocateCommandBuffers",private_resources);
    if(fn.forward_only()) return fn(device, allocate_info, command_buffers);
    auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    if (fn.fn == nullptr || allocate_info == nullptr || command_buffers == nullptr) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    const auto result = fn(device, allocate_info, command_buffers);
    if(result==VK_SUCCESS && atlas::enabled())
        atlas::allocated(device,allocate_info->commandPool,{command_buffers,allocate_info->commandBufferCount});
    if(result==VK_SUCCESS && mv::enabled())
        mv::allocated(device,allocate_info->commandPool,allocate_info->level,
                      {command_buffers,allocate_info->commandBufferCount});
    if (result == VK_SUCCESS &&
        LayerState::instance().is_primary_device(device)) {
        const auto& config = LayerState::instance().config();
        if (private_camera_recording_tracking_enabled(config)) {
            LayerState::instance().private_camera_recordings().allocated(
                allocate_info->commandPool, allocate_info->level,
                std::span(command_buffers, allocate_info->commandBufferCount));
        }
        if (direct_iat_camera_binding_probe_enabled(config)) {
            LayerState::instance().camera_binding_probe()
                .on_allocate_command_buffers(
                    allocate_info->commandPool,
                    allocate_info->commandBufferCount,
                    command_buffers);
        }
        if (scaleform_ui_tracking_enabled(config)) {
            LayerState::instance().ui_overlay_probe()
                .on_allocate_command_buffers(
                    allocate_info->commandPool,
                    allocate_info->commandBufferCount,
                    command_buffers);
        }
    }
    if (private_resources && result == VK_SUCCESS) private_resources->commands(allocate_info->commandPool, allocate_info->level, std::span(command_buffers, allocate_info->commandBufferCount));
    return result;
}

VKAPI_ATTR void VKAPI_CALL vkFreeCommandBuffers(
    VkDevice device,
    VkCommandPool command_pool,
    uint32_t command_buffer_count,
    const VkCommandBuffer* command_buffers) {
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkFreeCommandBuffers>(device,"vkFreeCommandBuffers",private_resources);
    if(fn.forward_only()) return fn(device, command_pool, command_buffer_count, command_buffers);
    if(!fn.fn) return;
    if(atlas::enabled() && command_buffers) atlas::released(device,command_pool,{command_buffers,command_buffer_count});
    if(mv::enabled() && command_buffers) mv::forget(device,command_pool,{command_buffers,command_buffer_count});
    auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    {
        fn(device, command_pool, command_buffer_count, command_buffers);
    }
    if (LayerState::instance().is_primary_device(device) &&
        private_camera_recording_tracking_enabled(
            LayerState::instance().config())) {
        LayerState::instance().private_camera_recordings().freed(
            std::span(command_buffers, command_buffer_count));
    }
    if (LayerState::instance().is_primary_device(device) &&
        direct_iat_camera_binding_probe_enabled(
            LayerState::instance().config())) {
        LayerState::instance().camera_binding_probe().on_free_command_buffers(
            command_pool, command_buffer_count, command_buffers);
    }
    if (LayerState::instance().is_primary_device(device) &&
        scaleform_ui_tracking_enabled(LayerState::instance().config())) {
        LayerState::instance().ui_overlay_probe().on_free_command_buffers(
            command_pool, command_buffer_count, command_buffers);
    }
    if (private_resources) private_resources->free_commands(std::span(command_buffers, command_buffer_count));
}

VKAPI_ATTR VkResult VKAPI_CALL vkResetCommandBuffer(
    VkCommandBuffer command_buffer,
    VkCommandBufferResetFlags flags) {
    DVR_COST(Reset);
    const auto device = LayerState::instance().primary_device();
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkResetCommandBuffer>(device,"vkResetCommandBuffer",private_resources);
    if(fn.forward_only()) return fn(command_buffer, flags);
    auto private_resource_lock = private_resources && !LayerState::instance().config().uses_stock_stereo()
        ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    if (fn.fn == nullptr) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    const auto result = fn(command_buffer, flags);
    if(result==VK_SUCCESS && atlas::enabled()) atlas::reset(command_buffer);
    if(result==VK_SUCCESS && mv::enabled()) mv::forget(device,{}, {&command_buffer,1});
    if (result == VK_SUCCESS &&
        private_camera_recording_tracking_enabled(
            LayerState::instance().config())) {
        LayerState::instance().private_camera_recordings().reset(command_buffer);
    }
    if (result == VK_SUCCESS &&
        direct_iat_camera_binding_probe_enabled(
            LayerState::instance().config())) {
        LayerState::instance().camera_binding_probe().on_reset_command_buffer(
            command_buffer);
    }
    if (result == VK_SUCCESS &&
        scaleform_ui_tracking_enabled(LayerState::instance().config())) {
        LayerState::instance().ui_overlay_probe().on_reset_command_buffer(
            command_buffer);
    }
    if (private_resources && result == VK_SUCCESS) private_resources->reset_command(command_buffer);
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL vkResetCommandPool(
    VkDevice device,
    VkCommandPool command_pool,
    VkCommandPoolResetFlags flags) {
    DVR_COST(Reset);
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkResetCommandPool>(device,"vkResetCommandPool",private_resources);
    if(fn.forward_only()) return fn(device, command_pool, flags);
    auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    if (fn.fn == nullptr) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    const auto result = fn(device, command_pool, flags);
    if(result==VK_SUCCESS && atlas::enabled()) atlas::reset_pool(device,command_pool,false);
    if(result==VK_SUCCESS && mv::enabled()) mv::reset_pool(device,command_pool,false);
    if (result == VK_SUCCESS &&
        LayerState::instance().is_primary_device(device) &&
        private_camera_recording_tracking_enabled(
            LayerState::instance().config())) {
        LayerState::instance().private_camera_recordings().pool_reset(command_pool, false);
    }
    if (result == VK_SUCCESS &&
        LayerState::instance().is_primary_device(device) &&
        direct_iat_camera_binding_probe_enabled(
            LayerState::instance().config())) {
        LayerState::instance().camera_binding_probe().on_reset_command_pool(
            command_pool);
    }
    if (result == VK_SUCCESS &&
        LayerState::instance().is_primary_device(device) &&
        scaleform_ui_tracking_enabled(LayerState::instance().config())) {
        LayerState::instance().ui_overlay_probe().on_reset_command_pool(
            command_pool);
    }
    if (private_resources && result == VK_SUCCESS) private_resources->reset_command_pool(command_pool, false);
    return result;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyCommandPool(
    VkDevice device,
    VkCommandPool command_pool,
    const VkAllocationCallbacks* allocator) {
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkDestroyCommandPool>(device,"vkDestroyCommandPool",private_resources);
    if(fn.forward_only()) return fn(device, command_pool, allocator);
    if(!fn.fn) return;
    if(atlas::enabled()) atlas::reset_pool(device,command_pool,true);
    if(mv::enabled()) mv::reset_pool(device,command_pool,true);
    auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    if (LayerState::instance().is_primary_device(device) &&
        private_camera_recording_tracking_enabled(
            LayerState::instance().config())) {
        LayerState::instance().private_camera_recordings().pool_reset(command_pool, true);
    }
    if (LayerState::instance().is_primary_device(device) &&
        direct_iat_camera_binding_probe_enabled(
            LayerState::instance().config())) {
        LayerState::instance().camera_binding_probe().on_destroy_command_pool(
            command_pool);
    }
    if (LayerState::instance().is_primary_device(device) &&
        scaleform_ui_tracking_enabled(LayerState::instance().config())) {
        LayerState::instance().ui_overlay_probe().on_destroy_command_pool(
            command_pool);
    }
    {
        fn(device, command_pool, allocator);
    }
    if (private_resources) private_resources->reset_command_pool(command_pool, true);
}

VKAPI_ATTR VkResult VKAPI_CALL vkBeginCommandBuffer(
    VkCommandBuffer command_buffer,
    const VkCommandBufferBeginInfo* begin_info) {
    const auto device = LayerState::instance().primary_device();
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkBeginCommandBuffer>(device,"vkBeginCommandBuffer",private_resources);
    if(fn.forward_only()) return fn(command_buffer, begin_info);
    DVR_ZONE("Detroit recording begin");
    DVR_COST(Begin);
    // Stock never rewrites commands. The app externally synchronizes the
    // command pool; don't serialize independent workers inside the driver.
    auto private_resource_lock = private_resources && !LayerState::instance().config().uses_stock_stereo()
        ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    if (fn.fn == nullptr || begin_info == nullptr) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    const auto& runtime_config = LayerState::instance().config();
    const auto replay_safe_requested =
        native_same_frame_stereo_enabled(runtime_config) &&
        begin_info->pNext == nullptr;
    const auto adjusted = LayerState::instance().same_frame_stereo().replay_safe_begin_info(
        replay_safe_requested, *begin_info);
    auto recording=adjusted;
    VkCommandBufferInheritanceInfo inherited{};
    VkCommandBufferInheritanceConditionalRenderingInfoEXT condition{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_CONDITIONAL_RENDERING_INFO_EXT,nullptr,VK_TRUE};
    const bool guarded=mv::enabled() && mv::inherit(adjusted);
    if(guarded) {
        inherited=*adjusted.pInheritanceInfo;
        inherited.pNext=&condition;
        recording.pInheritanceInfo=&inherited;
    }
    const auto result = fn(command_buffer, &recording);
    if(result==VK_SUCCESS && atlas::enabled()) atlas::begin(command_buffer,recording.flags);
    if(result==VK_SUCCESS && mv::enabled()) mv::begin(command_buffer,adjusted,guarded);
    if (private_camera_recording_tracking_enabled(runtime_config)) {
        LayerState::instance().private_camera_recordings().began(command_buffer, adjusted.flags, result);
    }
    LayerState::instance().same_frame_stereo().on_begin_command_buffer(
        replay_safe_requested,
        command_buffer,
        result);
    if (result == VK_SUCCESS &&
        scaleform_ui_tracking_enabled(runtime_config)) {
        LayerState::instance().ui_overlay_probe().on_begin_command_buffer(
            command_buffer);
    }
    if (result == VK_SUCCESS &&
        direct_iat_camera_binding_probe_enabled(runtime_config)) {
        LayerState::instance().camera_binding_probe().on_begin_command_buffer(
            command_buffer, &adjusted);
    }
    if (result == VK_SUCCESS && quantic_output_probe_enabled(runtime_config)) {
        LayerState::instance().quantic_output_probe().on_begin_command_buffer(
            command_buffer);
    }
    if (private_resources) private_resources->begin(command_buffer, result, &adjusted);
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL vkEndCommandBuffer(VkCommandBuffer command_buffer) {
    const auto device = LayerState::instance().primary_device();
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkEndCommandBuffer>(device,"vkEndCommandBuffer",private_resources);
    if(fn.forward_only()) return fn(command_buffer);
    DVR_ZONE("Detroit recording end");
    DVR_COST(End);
    auto private_resource_lock = private_resources && !LayerState::instance().config().uses_stock_stereo()
        ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    if (!fn.fn) return VK_ERROR_INITIALIZATION_FAILED;
    const auto result = fn(command_buffer);
    if(mv::enabled()) mv::finish(command_buffer,result);
    if (private_camera_recording_tracking_enabled(LayerState::instance().config())) {
        LayerState::instance().private_camera_recordings().ended(command_buffer, result);
    }
    if (private_resources) private_resources->end(command_buffer, result);
    return result;
}

VKAPI_ATTR void VKAPI_CALL vkCmdBeginRenderPass(
    VkCommandBuffer command_buffer,
    const VkRenderPassBeginInfo* begin_info,
    VkSubpassContents contents) {
    DVR_COST(RenderPass);
    const auto device = LayerState::instance().primary_device();

    auto* private_resources = private_resource_observer(device);
    const auto observe=[&](PFN_vkCmdBeginRenderPass fn,bool metadata_only) -> void {
        auto private_resource_lock = private_resources && !LayerState::instance().config().uses_stock_stereo()
            ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};
        if(metadata_only && LayerState::instance().private_camera_live_stream().pending())
            LayerState::instance().private_camera_live_stream().reject(LayerState::instance().private_camera_recordings(),
                LayerState::instance().private_camera_consumers(),detroitvr::PrivateCameraLiveStream::Failure::ConsumerRejected);
        if (fn == nullptr) {
            return;
        }
        UiRenderPassRedirect ui_redirect{};
        const VkRenderPassBeginInfo* effective_begin = begin_info;
        if (scaleform_ui_tracking_enabled(
                LayerState::instance().config())) {
            const auto pipeline_barrier =
                metadata_only ? nullptr : next_device_proc_or_iat<PFN_vkCmdPipelineBarrier>(
                    device, "vkCmdPipelineBarrier");
            if (LayerState::instance().ui_overlay_probe()
                    .redirect_begin_render_pass(
                        command_buffer, begin_info,
                        pipeline_barrier, ui_redirect, contents)) {
                effective_begin = ui_redirect.finalize();
            }
        }
        auto& layer=LayerState::instance();
        if(!metadata_only && private_resources && effective_begin && effective_begin==begin_info && contents==VK_SUBPASS_CONTENTS_INLINE &&
            layer.private_camera_live_stream().pending()) {
            const auto barrier=device_proc<PFN_vkCmdPipelineBarrier>(device,"vkCmdPipelineBarrier");
            const auto copy=device_proc<PFN_vkCmdCopyImage>(device,"vkCmdCopyImage");
            layer.private_camera_live_stream().prepare_motion_snapshot(*private_resources,layer.private_camera_recordings(),
                layer.private_camera_consumers(),command_buffer,*begin_info,barrier,copy);
        }
        if(mv::observing() && !metadata_only && effective_begin==begin_info && begin_info)
            mv::inspect(command_buffer,*begin_info,contents);
        fn(command_buffer, effective_begin, contents);
        if (private_resources && effective_begin) private_resources->begin_render_pass(command_buffer, *effective_begin, contents);
        const auto& runtime_config = LayerState::instance().config();
        if (dispatch_depth_probe_enabled(runtime_config)) {
            LayerState::instance().depth_probe().on_begin_render_pass(begin_info);
        }
        if (direct_iat_renderpass_probe_enabled(runtime_config) || direct_iat_attachment_probe_enabled(runtime_config)) {
            LayerState::instance().depth_probe().on_direct_begin_render_pass(begin_info);
        }
        if (!metadata_only && direct_iat_camera_binding_probe_enabled(runtime_config)) {
            LayerState::instance().camera_binding_probe().on_begin_render_pass(command_buffer, begin_info);
        }
    };
    return observe_graphics_call<vkCmdBeginRenderPass>(device,"vkCmdBeginRenderPass",private_resources,observe,command_buffer, begin_info, contents);
}

VKAPI_ATTR void VKAPI_CALL vkCmdPipelineBarrier(VkCommandBuffer command_buffer, VkPipelineStageFlags source_stages, VkPipelineStageFlags destination_stages, VkDependencyFlags flags, uint32_t memory_count, const VkMemoryBarrier* memory, uint32_t buffer_count, const VkBufferMemoryBarrier* buffers, uint32_t image_count, const VkImageMemoryBarrier* images) {
    if(mv::enabled()) mv::reject(command_buffer);
    const auto device = LayerState::instance().primary_device();
    auto* resources = private_resource_observer(device);
    const auto observe=[&](PFN_vkCmdPipelineBarrier fn,bool metadata_only) -> void {
        auto guard = resources && !LayerState::instance().config().uses_stock_stereo()
            ? resources->lock() : detroitvr::PrivateCameraResources::Lock{};
        if(metadata_only && LayerState::instance().private_camera_live_stream().pending())
            LayerState::instance().private_camera_live_stream().reject(LayerState::instance().private_camera_recordings(),
                LayerState::instance().private_camera_consumers(),detroitvr::PrivateCameraLiveStream::Failure::ConsumerRejected);
        if (fn) {
            fn(command_buffer, source_stages, destination_stages, flags, memory_count, memory, buffer_count, buffers, image_count, images);
            if (resources) {
                resources->pipeline_barrier(command_buffer, source_stages, destination_stages, flags, std::span(memory, memory_count), std::span(buffers, buffer_count), std::span(images, image_count));
                if(!metadata_only) LayerState::instance().private_camera_consumers().mirror_barriers(*resources,
                    LayerState::instance().private_camera_recordings(), command_buffer, fn);
            }
        }
    };
    return observe_graphics_call<vkCmdPipelineBarrier>(device,"vkCmdPipelineBarrier",resources,observe,command_buffer, source_stages, destination_stages, flags, memory_count, memory, buffer_count, buffers, image_count, images);
}

VKAPI_ATTR void VKAPI_CALL vkCmdWaitEvents(VkCommandBuffer command_buffer, uint32_t event_count,
    const VkEvent* events, VkPipelineStageFlags source_stages, VkPipelineStageFlags destination_stages,
    uint32_t memory_count, const VkMemoryBarrier* memory, uint32_t buffer_count, const VkBufferMemoryBarrier* buffers,
    uint32_t image_count, const VkImageMemoryBarrier* images) {
    DVR_COST(Event);
    const auto device = LayerState::instance().primary_device();
    auto* resources=private_resource_observer(device);
    const auto& cfg=LayerState::instance().config();
    if(track_camera_sync_calls(cfg)) {
        const auto fn=recording_call<vkCmdWaitEvents>(device,"vkCmdWaitEvents",resources);
        if(!fn.fn && !fn.nested) {if(resources) resources->unsupported();return;}
        const auto call=[&]{fn(command_buffer,event_count,events,source_stages,destination_stages,
            memory_count,memory,buffer_count,buffers,image_count,images);};
        if(fn.forward_only()) return call();
        auto lock=resources ? resources->lock() : detroitvr::PrivateCameraResources::Lock{};
        call();
        if(resources) resources->event_wait(command_buffer,{events,event_count},source_stages,destination_stages,
            {memory,memory_count},{buffers,buffer_count},{images,image_count});
        return;
    }
    if(resources && image_count && !g_iat_forward_depth) resources->suspend_binary_sync();
    const auto dispatch = required_device_dispatch<PFN_vkCmdWaitEvents>(device, "vkCmdWaitEvents");
    IatForwardScope forward{dispatch.forward_to_iat};
    if (dispatch.function) dispatch.function(command_buffer, event_count, events, source_stages,
        destination_stages, memory_count, memory, buffer_count, buffers, image_count, images);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetEvent(VkCommandBuffer cb,VkEvent event,VkPipelineStageFlags stages) {
    DVR_COST(Event);
    record_event_marker<vkCmdSetEvent,false>(cb,event,stages,"vkCmdSetEvent");
}
VKAPI_ATTR void VKAPI_CALL vkCmdResetEvent(VkCommandBuffer cb,VkEvent event,VkPipelineStageFlags stages) {
    DVR_COST(Event);
    record_event_marker<vkCmdResetEvent,true>(cb,event,stages,"vkCmdResetEvent");
}

VKAPI_ATTR void VKAPI_CALL vkCmdCopyImage(VkCommandBuffer command_buffer, VkImage source, VkImageLayout source_layout, VkImage destination, VkImageLayout destination_layout, uint32_t region_count, const VkImageCopy* regions) {
    DVR_COST(Transfer);
    const auto device = LayerState::instance().primary_device();
    auto* resources = private_resource_observer(device);
    const auto fn=recording_call<vkCmdCopyImage>(device,"vkCmdCopyImage",resources);
    if(fn.forward_only()) { return fn(command_buffer, source, source_layout, destination, destination_layout, region_count, regions); }
    // Stock image transfers only append to the caller's command buffer.
    // Each observer locks its own publication before the wrapper returns.
    auto guard = resources && !LayerState::instance().config().uses_stock_stereo()
        ? resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    if (fn) {
        fn(command_buffer, source, source_layout, destination, destination_layout, region_count, regions);
        if (resources) resources->copy_image(command_buffer, source, source_layout, destination, destination_layout, std::span(regions, region_count));
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdBlitImage(VkCommandBuffer command_buffer, VkImage source, VkImageLayout source_layout, VkImage destination, VkImageLayout destination_layout, uint32_t region_count, const VkImageBlit* regions, VkFilter filter) {
    DVR_COST(Transfer);
    const auto device = LayerState::instance().primary_device();
    auto* resources = private_resource_observer(device);
    const auto fn=recording_call<vkCmdBlitImage>(device,"vkCmdBlitImage",resources);
    if(fn.forward_only()) { return fn(command_buffer, source, source_layout, destination, destination_layout, region_count, regions, filter); }
    auto guard = resources && !LayerState::instance().config().uses_stock_stereo()
        ? resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    if (fn) {
        fn(command_buffer, source, source_layout, destination, destination_layout, region_count, regions, filter);
        if (resources) resources->blit_image(command_buffer, source, source_layout, destination, destination_layout, std::span(regions, region_count), filter);
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdResolveImage(VkCommandBuffer command_buffer, VkImage source, VkImageLayout source_layout, VkImage destination, VkImageLayout destination_layout, uint32_t region_count, const VkImageResolve* regions) {
    DVR_COST(Transfer);
    const auto device = LayerState::instance().primary_device();
    auto* resources = private_resource_observer(device);
    const auto fn=recording_call<vkCmdResolveImage>(device,"vkCmdResolveImage",resources);
    if(fn.forward_only()) { return fn(command_buffer, source, source_layout, destination, destination_layout, region_count, regions); }
    auto guard = resources && !LayerState::instance().config().uses_stock_stereo()
        ? resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    if (fn) {
        fn(command_buffer, source, source_layout, destination, destination_layout, region_count, regions);
        if (resources) resources->resolve_image(command_buffer, source, source_layout, destination, destination_layout, std::span(regions, region_count));
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdClearColorImage(VkCommandBuffer command_buffer, VkImage image, VkImageLayout layout, const VkClearColorValue* color, uint32_t range_count, const VkImageSubresourceRange* ranges) {
    DVR_COST(Transfer);
    const auto device = LayerState::instance().primary_device();
    auto* resources = private_resource_observer(device);
    const auto fn=recording_call<vkCmdClearColorImage>(device,"vkCmdClearColorImage",resources);
    if(fn.forward_only()) { return fn(command_buffer, image, layout, color, range_count, ranges); }
    // Stock clears, like stock draws, are serialized by the command
    // buffer owner. clear_image takes the ledger lock before publication.
    auto guard = resources && !LayerState::instance().config().uses_stock_stereo()
        ? resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    if (fn) {
        fn(command_buffer, image, layout, color, range_count, ranges);
        if (resources) {
            if (color && ranges) {
                VkClearValue value{}; value.color = *color;
                resources->clear_image(command_buffer, image, layout, value, false, std::span(ranges, range_count));
            } else resources->unsupported();
        }
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdClearDepthStencilImage(VkCommandBuffer command_buffer, VkImage image, VkImageLayout layout, const VkClearDepthStencilValue* depth_stencil, uint32_t range_count, const VkImageSubresourceRange* ranges) {
    DVR_COST(Transfer);
    const auto device = LayerState::instance().primary_device();
    auto* resources = private_resource_observer(device);
    const auto fn=recording_call<vkCmdClearDepthStencilImage>(device,"vkCmdClearDepthStencilImage",resources);
    if(fn.forward_only()) { return fn(command_buffer, image, layout, depth_stencil, range_count, ranges); }
    auto guard = resources && !LayerState::instance().config().uses_stock_stereo()
        ? resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    if (fn) {
        fn(command_buffer, image, layout, depth_stencil, range_count, ranges);
        if (resources) {
            if (depth_stencil && ranges) {
                VkClearValue value{}; value.depthStencil = *depth_stencil;
                resources->clear_image(command_buffer, image, layout, value, true, std::span(ranges, range_count));
            } else resources->unsupported();
        }
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdCopyBufferToImage(VkCommandBuffer command_buffer, VkBuffer source, VkImage destination, VkImageLayout layout, uint32_t region_count, const VkBufferImageCopy* regions) {
    DVR_COST(Transfer);
    const auto device = LayerState::instance().primary_device();
    auto* resources = private_resource_observer(device);
    const auto fn=recording_call<vkCmdCopyBufferToImage>(device,"vkCmdCopyBufferToImage",resources);
    if(fn.forward_only()) { return fn(command_buffer, source, destination, layout, region_count, regions); }
    auto guard = resources && !LayerState::instance().config().uses_stock_stereo()
        ? resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    if (fn) {
        fn(command_buffer, source, destination, layout, region_count, regions);
        if (resources) {
            if (regions) resources->buffer_to_image(command_buffer, source, destination, layout, std::span(regions, region_count));
            else resources->unsupported();
        }
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdClearAttachments(VkCommandBuffer command_buffer, uint32_t attachment_count, const VkClearAttachment* attachments, uint32_t rect_count, const VkClearRect* rectangles) {
    if(mv::enabled()) mv::reject(command_buffer);
    DVR_COST(Transfer);
    const auto device = LayerState::instance().primary_device();
    auto* resources = private_resource_observer(device);
    const auto fn=recording_call<vkCmdClearAttachments>(device,"vkCmdClearAttachments",resources);
    if(fn.forward_only()) { return fn(command_buffer, attachment_count, attachments, rect_count, rectangles); }
    auto guard = resources ? resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    if (fn) {
        fn(command_buffer, attachment_count, attachments, rect_count, rectangles);
        if(scaleform_ui_tracking_enabled(LayerState::instance().config())) LayerState::instance().ui_overlay_probe().on_non_inline_work(command_buffer);
        if (resources) {
            if (attachments && rectangles) resources->clear_attachments(command_buffer, std::span(attachments, attachment_count), std::span(rectangles, rect_count));
            else resources->unsupported();
        }
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdNextSubpass(VkCommandBuffer command_buffer, VkSubpassContents contents) {
    DVR_COST(RenderPass);
    const auto device = LayerState::instance().primary_device();
    auto* resources = private_resource_observer(device);
    const auto fn=recording_call<vkCmdNextSubpass>(device,"vkCmdNextSubpass",resources);
    if(fn.forward_only()) { return fn(command_buffer, contents); }
    auto guard = resources ? resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    if (fn) {
        fn(command_buffer, contents);
        if(scaleform_ui_tracking_enabled(LayerState::instance().config()))
            LayerState::instance().ui_overlay_probe().on_non_inline_work(command_buffer);
        if (resources) resources->next_subpass(command_buffer);
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdEndRenderPass(VkCommandBuffer command_buffer) {
    DVR_COST(RenderPass);
    const auto device = LayerState::instance().primary_device();
    auto* resources = private_resource_observer(device);
    auto observe=[&](PFN_vkCmdEndRenderPass fn,bool metadata_only) {
        auto guard=resources && !LayerState::instance().config().uses_stock_stereo()
            ? resources->lock() : detroitvr::PrivateCameraResources::Lock{};
        if(!fn) return;
        fn(command_buffer);
        if(mv::enabled() && !metadata_only) atlas::replaced(command_buffer,mv::end(command_buffer));
        if(resources && atlas::enabled() && !metadata_only) atlas::sample_depth(command_buffer);
        if(scaleform_ui_tracking_enabled(LayerState::instance().config()))
            LayerState::instance().ui_overlay_probe().on_end_render_pass(command_buffer,!metadata_only);
        if(resources) resources->end_render_pass(command_buffer);
    };
    return observe_graphics_call<vkCmdEndRenderPass>(device,"vkCmdEndRenderPass",resources,observe,command_buffer);
}

static __declspec(noinline) void record_descriptor_updates(
    VkDevice device,
    uint32_t descriptor_write_count,
    const VkWriteDescriptorSet* descriptor_writes,
    uint32_t descriptor_copy_count,
    const VkCopyDescriptorSet* descriptor_copies) {
    DVR_COST(Descriptor);
    if(g_skinning_readback.forward_unrelated(device,descriptor_write_count,descriptor_writes,descriptor_copy_count,descriptor_copies))
        return;
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkUpdateDescriptorSets>(device,"vkUpdateDescriptorSets",private_resources);
    if(fn.forward_only()) { return fn(device, descriptor_write_count, descriptor_writes, descriptor_copy_count, descriptor_copies); }
    if(!fn.fn) return;
    if(private_resources && !private_resources->recording_available()) private_resources=nullptr;
    bool attempt_noop{},observation_only{};
    if(private_resources && descriptor_write_count==1 && descriptor_writes && !descriptor_copy_count) {
        const auto& config=LayerState::instance().config();
        const auto& w=*descriptor_writes;
        if(config.uses_stock_stereo() && w.sType==VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET && !w.pNext &&
            w.descriptorCount && w.pImageInfo &&
            private_resources->skip_stock_sample(w) &&
            !direct_iat_camera_binding_probe_enabled(config) && !quantic_output_probe_enabled(config)) {
            // This binding is outside the stock matrix/display ledger. Keep
            // the real update but don't time every bindless texture write.
            return fn(device,descriptor_write_count,descriptor_writes,descriptor_copy_count,descriptor_copies);
        }
        const bool diagnostic=!fn.import && !config.private_camera_native_tracking &&
            detroitvr::flat_recorder::enabled.load(std::memory_order_relaxed);
        const bool observed_stereo=config.uses_openxr() && (config.uses_private_stereo() || config.uses_stock_stereo());
        attempt_noop=(diagnostic || observed_stereo) &&
            (!scaleform_ui_tracking_enabled(config) || descriptor_writes->dstBinding!=2 || descriptor_writes->dstArrayElement!=0) &&
            !direct_iat_camera_binding_probe_enabled(config) && !quantic_output_probe_enabled(config);
        observation_only=!diagnostic;
        static const bool disable_memo=[] {
            wchar_t value[2]{};
            return GetEnvironmentVariableW(L"DETROITVR_DISABLE_DESCRIPTOR_MEMO",value,2)==1 && value[0]==L'1';
        }();
        if(attempt_noop && !disable_memo && private_resources->memoized_descriptor_noop(*descriptor_writes)) {
            detroitvr::flat_recorder::Scope timing(detroitvr::flat_recorder::Phase::DescriptorMemoHits);
            return fn(device,descriptor_write_count,descriptor_writes,descriptor_copy_count,descriptor_copies);
        }
    }
    const auto forward=[&] {
        detroitvr::flat_recorder::Scope timing(detroitvr::flat_recorder::Phase::DescriptorForward);
        fn(device,descriptor_write_count,descriptor_writes,descriptor_copy_count,descriptor_copies);
    };
    // For independent stock writes the app must synchronize a given
    // descriptor with other updates and its consuming submission. Publish
    // before returning, but don't serialize unrelated workers in the ICD.
    // Copies need both the source snapshot and destination under the lock.
    const bool parallel=private_resources && attempt_noop && descriptor_writes && !descriptor_writes->pNext &&
        LayerState::instance().config().uses_stock_stereo() && !scaleform_ui_tracking_enabled(LayerState::instance().config());
    if(parallel) forward();
    auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    detroitvr::flat_recorder::Scope hold(detroitvr::flat_recorder::Phase::DescriptorLockHold,private_resources!=nullptr);
    if(attempt_noop && private_resources->redundant_descriptor_write(private_resource_lock,*descriptor_writes,observation_only)) {
        hold.stop();
        private_resource_lock.unlock();
        detroitvr::flat_recorder::Scope timing(detroitvr::flat_recorder::Phase::DescriptorDuplicates);
        if(parallel) return;
        return fn(device,descriptor_write_count,descriptor_writes,descriptor_copy_count,descriptor_copies);
    }
    if(!parallel) forward();
    const bool ui_descriptor_update=descriptor_copy_count || descriptor_write_count!=1 || !descriptor_writes ||
        (descriptor_writes->dstBinding==2 && descriptor_writes->dstArrayElement==0);
    if (ui_descriptor_update && LayerState::instance().is_primary_device(device) &&
        scaleform_ui_tracking_enabled(
            LayerState::instance().config())) {
        LayerState::instance().ui_overlay_probe()
            .on_update_descriptor_sets(
                descriptor_write_count,
                descriptor_writes,
                descriptor_copy_count,
                descriptor_copies);
    }
    if (!fn.import && LayerState::instance().is_primary_device(device) &&
        direct_iat_camera_binding_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().camera_binding_probe()
            .on_update_descriptor_sets(
                device,
                fn.fn,
                descriptor_write_count,
                descriptor_writes,
                descriptor_copy_count,
                descriptor_copies);
    }
    if (LayerState::instance().is_primary_device(device) &&
        quantic_output_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().quantic_output_probe()
            .on_update_descriptor_sets(
                descriptor_write_count,
                descriptor_writes,
                descriptor_copy_count,
                descriptor_copies);
    }
    if (private_resources) private_resources->updated_locked(private_resource_lock,
        std::span(descriptor_writes, descriptor_write_count),std::span(descriptor_copies, descriptor_copy_count));
}

static inline bool unobserved_stock_sample(VkDevice device,uint32_t count,const VkWriteDescriptorSet* writes,
    uint32_t copies) noexcept {
    return count==1 && !copies && writes && device && g_sample_route.device.load(std::memory_order_acquire)==device &&
        writes->sType==VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET && !writes->pNext && writes->descriptorCount &&
        writes->pImageInfo && LayerState::instance().private_camera_resources().skip_stock_sample(*writes) &&
        !detroitvr::PrivateCommandForward<vkUpdateDescriptorSets>::active;
}

// The loader entry is already inside the device chain. Never send it
// back through the game's import. Keep the scoped path for tracked writes,
// copies, other devices and reentries from a tracked call.
static VKAPI_ATTR void VKAPI_CALL stock_device_update(VkDevice device,uint32_t count,
    const VkWriteDescriptorSet* writes,uint32_t copies,const VkCopyDescriptorSet* copy) {
    if(unobserved_stock_sample(device,count,writes,copies))
        return g_sample_route.next(device,count,writes,copies,copy);
    return detroitvr::VulkanDeviceEntry<vkUpdateDescriptorSets>::call(device,count,writes,copies,copy);
}

static PFN_vkVoidFunction descriptor_update_entry() {
    const auto& cfg=LayerState::instance().config();
    if(cfg.enabled && cfg.uses_openxr() && cfg.uses_stock_stereo())
        return reinterpret_cast<PFN_vkVoidFunction>(&stock_device_update);
    return device_entry<vkUpdateDescriptorSets>();
}

VKAPI_ATTR void VKAPI_CALL vkUpdateDescriptorSets(VkDevice device,uint32_t count,
    const VkWriteDescriptorSet* writes,uint32_t copies,const VkCopyDescriptorSet* copy) {
    if(unobserved_stock_sample(device,count,writes,copies)) {
        if(g_iat_forward_depth || detroitvr::VulkanDeviceChain::active())
            return g_sample_route.next(device,count,writes,copies,copy);
        // The verified callback would repeat this exact predicate and call
        // next. Preserve one real update per call, including redundant writes.
        const bool direct=g_sample_route.starts_here.load(std::memory_order_acquire);
#ifdef DETROITVR_PROFILE
        // Sparse driver samples only; do not time spans across unrelated calls.
        thread_local unsigned sample{};
        if(++sample==257) {
            sample=0;
            DVR_COST(Sample257);
            if(direct) return g_sample_route.next(device,count,writes,copies,copy);
            return g_sample_route.app(device,count,writes,copies,copy);
        }
#endif
        if(detroitvr::flat_recorder::enabled.load(std::memory_order_relaxed)) {
            thread_local unsigned batch{};
            if(++batch==1024) {
                detroitvr::flat_recorder::count(detroitvr::flat_recorder::Phase::StockUnobservedSamples,batch);
                batch=0;
#ifdef DETROITVR_PROFILE
                // Locate bindless bursts between submits. Time one actual
                // forward, not a span across 1024 unrelated Vulkan calls.
                DVR_ZONE("Detroit sampled texture forward");
                if(direct) return g_sample_route.next(device,count,writes,copies,copy);
                return g_sample_route.app(device,count,writes,copies,copy);
#endif
            }
        }
        if(direct) return g_sample_route.next(device,count,writes,copies,copy);
        return g_sample_route.app(device,count,writes,copies,copy);
    }
    return record_descriptor_updates(device,count,writes,copies,copy);
}

VKAPI_ATTR void VKAPI_CALL vkCmdBindDescriptorSets(
    VkCommandBuffer command_buffer,
    VkPipelineBindPoint pipeline_bind_point,
    VkPipelineLayout layout,
    uint32_t first_set,
    uint32_t descriptor_set_count,
    const VkDescriptorSet* descriptor_sets,
    uint32_t dynamic_offset_count,
    const uint32_t* dynamic_offsets) {
    const auto device = LayerState::instance().primary_device();
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkCmdBindDescriptorSets>(device,"vkCmdBindDescriptorSets",private_resources);
    if(fn.forward_only()) { return fn(command_buffer, pipeline_bind_point, layout, first_set, descriptor_set_count, descriptor_sets, dynamic_offset_count, dynamic_offsets); }
    if(fn.fn && private_resources && LayerState::instance().config().uses_stock_stereo()) {
        if(mv::enabled()) mv::sets(command_buffer,pipeline_bind_point,layout,first_set,descriptor_set_count,
                                   descriptor_sets,dynamic_offset_count,dynamic_offsets);
        fn(command_buffer,pipeline_bind_point,layout,first_set,descriptor_set_count,descriptor_sets,dynamic_offset_count,dynamic_offsets);
        return private_resources->stock_bind(command_buffer,layout,first_set,
            std::span(descriptor_sets,descriptor_set_count),std::span(dynamic_offsets,dynamic_offset_count),pipeline_bind_point);
    }
    auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    if (fn.fn == nullptr) {
        return;
    }
    fn(command_buffer, pipeline_bind_point, layout, first_set, descriptor_set_count, descriptor_sets, dynamic_offset_count, dynamic_offsets);
    if (scaleform_ui_tracking_enabled(
            LayerState::instance().config())) {
        LayerState::instance().ui_overlay_probe()
            .on_bind_descriptor_sets(
                command_buffer,
                pipeline_bind_point,
                first_set,
                descriptor_set_count,
                descriptor_sets, layout, dynamic_offset_count);
    }
    if (direct_iat_camera_binding_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().camera_binding_probe().on_bind_descriptor_sets(
            command_buffer,
            pipeline_bind_point,
            layout,
            first_set,
            descriptor_set_count,
            descriptor_sets,
            dynamic_offset_count,
            dynamic_offsets);
    }
    if (quantic_output_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().quantic_output_probe().on_bind_descriptor_sets(
            command_buffer,
            pipeline_bind_point,
            layout,
            first_set,
            descriptor_set_count,
            descriptor_sets);
    }
    if (private_resources) private_resources->bind(command_buffer, pipeline_bind_point, layout, first_set, std::span(descriptor_sets, descriptor_set_count), std::span(dynamic_offsets, dynamic_offset_count));
}

VKAPI_ATTR void VKAPI_CALL vkCmdBeginQuery(VkCommandBuffer cb,VkQueryPool pool,uint32_t query,VkQueryControlFlags flags) {
    if(mv::enabled()) mv::reject(cb,"query",true);
    menu_guard_command<vkCmdBeginQuery>("vkCmdBeginQuery",true,cb,pool,query,flags);
}
VKAPI_ATTR void VKAPI_CALL vkCmdEndQuery(VkCommandBuffer cb,VkQueryPool pool,uint32_t query) {
    if(mv::enabled()) mv::reject(cb,"query",true);
    menu_guard_command<vkCmdEndQuery>("vkCmdEndQuery",false,cb,pool,query);
}
VKAPI_ATTR void VKAPI_CALL vkCmdEndConditionalRenderingEXT(VkCommandBuffer cb) {
    menu_guard_command<vkCmdEndConditionalRenderingEXT>("vkCmdEndConditionalRenderingEXT",false,cb);
}
VKAPI_ATTR void VKAPI_CALL vkCmdBeginConditionalRenderingEXT(VkCommandBuffer command_buffer,
    const VkConditionalRenderingBeginInfoEXT* begin) {
    if(mv::enabled()) mv::reject(command_buffer,"conditional",true);
    if(scaleform_ui_tracking_enabled(LayerState::instance().config()) && !g_iat_forward_depth)
        LayerState::instance().ui_overlay_probe().menu_guard(command_buffer,true);
    const auto device=LayerState::instance().primary_device();
    auto* resources=private_resource_observer(device);
    auto lock=resources ? resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    if(resources) resources->conditional_rendering(command_buffer);
    if(g_iat_forward_depth==0) {
        if(const auto original=reinterpret_cast<PFN_vkCmdBeginConditionalRenderingEXT>(
            detroitvr::IatBridge::instance().original("vkCmdBeginConditionalRenderingEXT"))) {
            IatForwardScope forward(true);
            return original(command_buffer,begin);
        }
    }
    const auto next=device_proc<PFN_vkCmdBeginConditionalRenderingEXT>(device,"vkCmdBeginConditionalRenderingEXT");
    if(next) next(command_buffer,begin);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetViewport(VkCommandBuffer command_buffer,
    uint32_t first, uint32_t count, const VkViewport* viewports) {
    DVR_COST(Fixed);
    const auto device=LayerState::instance().primary_device();
    auto* resources=private_resource_observer(device);
    const auto next=recording_call<vkCmdSetViewport>(device,"vkCmdSetViewport",resources);
    if(next.forward_only()) {
        if(!next.nested) resources->invalidate_draw_state(command_buffer,VK_DYNAMIC_STATE_VIEWPORT);
        return next(command_buffer, first, count, viewports); }
    auto lock=resources && !LayerState::instance().config().uses_stock_stereo() ? resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    if (next) next(command_buffer,first,count,viewports);
    if(next && atlas::enabled()) atlas::viewport(command_buffer,!first && count==1 ? viewports : nullptr);
    if(next && scaleform_ui_tracking_enabled(LayerState::instance().config()))
        LayerState::instance().ui_overlay_probe().menu_viewport(command_buffer,first==0 && count==1 ? viewports : nullptr);
    if (resources) {
        if (next && viewports && count && first<16 && count<=16-first)
            resources->set_viewports(command_buffer,first,std::span(viewports,count));
        else resources->unsupported();
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdBindVertexBuffers(VkCommandBuffer command_buffer,
    uint32_t first, uint32_t count, const VkBuffer* buffers, const VkDeviceSize* offsets) {
    const auto device=LayerState::instance().primary_device();
    auto* resources=private_resource_observer(device);
    const auto next=recording_call<vkCmdBindVertexBuffers>(device,"vkCmdBindVertexBuffers",resources);
    if(atlas::enabled()) atlas::reserve_vertex_input(command_buffer,first,count);
    if(next.forward_only()) {
        if(!next.nested) resources->invalidate_vertex_bindings(command_buffer);
        return next(command_buffer, first, count, buffers, offsets); }
    auto lock=resources && !LayerState::instance().config().uses_stock_stereo() ? resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    if (next) next(command_buffer,first,count,buffers,offsets);
    if(next && mv::enabled()) mv::vertices(command_buffer,first,count,buffers,offsets);
    if(next && scaleform_ui_tracking_enabled(LayerState::instance().config()))
        LayerState::instance().ui_overlay_probe().menu_vertex(command_buffer,first==0 && count==1 && buffers && offsets ? buffers[0] : VK_NULL_HANDLE,offsets && count ? offsets[0] : 0);
    if (resources) {
        if (next && buffers && offsets && count && first<32 && count<=32-first) {
            if(LayerState::instance().config().uses_stock_stereo())
                return resources->stock_vertices(command_buffer,first,std::span(buffers,count),std::span(offsets,count));
            resources->bind_vertices(command_buffer,first,std::span(buffers,count),std::span(offsets,count));
        } else resources->invalidate_vertex_bindings(command_buffer);
    }
}

// Extended size/stride semantics are deliberately not accepted by the pinned
// static display layout. Forward them unchanged and forget old vertex state.
VKAPI_ATTR void VKAPI_CALL vkCmdBindVertexBuffers2(VkCommandBuffer command_buffer,
    uint32_t first, uint32_t count, const VkBuffer* buffers, const VkDeviceSize* offsets,
    const VkDeviceSize* sizes, const VkDeviceSize* strides) {
    if(mv::enabled()) mv::reject(command_buffer);
    const auto device=LayerState::instance().primary_device();
    auto* resources=private_resource_observer(device);
    if (resources && g_iat_forward_depth==0) {
        if(atlas::enabled()) atlas::reserve_vertex_input(command_buffer,first,count);
        if (const auto original=reinterpret_cast<PFN_vkCmdBindVertexBuffers2>(detroitvr::IatBridge::instance().original("vkCmdBindVertexBuffers2"))) {
            resources->invalidate_vertex_bindings(command_buffer);
            IatForwardScope forward(true);
            return original(command_buffer,first,count,buffers,offsets,sizes,strides);
        }
    }
    auto lock=resources ? resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    const auto next=next_device_proc_or_iat<PFN_vkCmdBindVertexBuffers2>(device,"vkCmdBindVertexBuffers2");
    if (next) next(command_buffer,first,count,buffers,offsets,sizes,strides);
    if (resources) resources->invalidate_vertex_bindings(command_buffer);
}

VKAPI_ATTR void VKAPI_CALL vkCmdBindVertexBuffers2EXT(VkCommandBuffer command_buffer,
    uint32_t first, uint32_t count, const VkBuffer* buffers, const VkDeviceSize* offsets,
    const VkDeviceSize* sizes, const VkDeviceSize* strides) {
    if(mv::enabled()) mv::reject(command_buffer);
    const auto device=LayerState::instance().primary_device();
    auto* resources=private_resource_observer(device);
    if (resources && g_iat_forward_depth==0) {
        if(atlas::enabled()) atlas::reserve_vertex_input(command_buffer,first,count);
        if (const auto original=reinterpret_cast<PFN_vkCmdBindVertexBuffers2EXT>(detroitvr::IatBridge::instance().original("vkCmdBindVertexBuffers2EXT"))) {
            resources->invalidate_vertex_bindings(command_buffer);
            IatForwardScope forward(true);
            return original(command_buffer,first,count,buffers,offsets,sizes,strides);
        }
    }
    auto lock=resources ? resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    const auto next=next_device_proc_or_iat<PFN_vkCmdBindVertexBuffers2EXT>(device,"vkCmdBindVertexBuffers2EXT");
    if (next) next(command_buffer,first,count,buffers,offsets,sizes,strides);
    if (resources) resources->invalidate_vertex_bindings(command_buffer);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetScissor(VkCommandBuffer command_buffer,
    uint32_t first, uint32_t count, const VkRect2D* scissors) {
    DVR_COST(Fixed);
    const auto device=LayerState::instance().primary_device();
    auto* resources=private_resource_observer(device);
    const auto next=recording_call<vkCmdSetScissor>(device,"vkCmdSetScissor",resources);
    if(next.forward_only()) {
        if(!next.nested) resources->invalidate_draw_state(command_buffer,VK_DYNAMIC_STATE_SCISSOR);
        return next(command_buffer, first, count, scissors); }
    auto lock=resources && !LayerState::instance().config().uses_stock_stereo() ? resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    if (next) next(command_buffer,first,count,scissors);
    if(next && atlas::enabled()) atlas::scissor(command_buffer,!first && count==1 ? scissors : nullptr);
    if(next && scaleform_ui_tracking_enabled(LayerState::instance().config()))
        LayerState::instance().ui_overlay_probe().menu_scissor(command_buffer,first==0 && count==1 ? scissors : nullptr);
    if (resources) {
        if (next && scissors && count && first<16 && count<=16-first)
            resources->set_scissors(command_buffer,first,std::span(scissors,count));
        else resources->unsupported();
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdBindIndexBuffer(VkCommandBuffer cb,VkBuffer b,VkDeviceSize off,VkIndexType type) {
    observe_fixed_draw<vkCmdBindIndexBuffer>(cb,"vkCmdBindIndexBuffer",VK_DYNAMIC_STATE_MAX_ENUM,
        [&](auto& r){r.bind_index(cb,b,off,type); if(scaleform_ui_tracking_enabled(LayerState::instance().config()))
            LayerState::instance().ui_overlay_probe().menu_index(cb,type==VK_INDEX_TYPE_UINT16 ? b : VK_NULL_HANDLE,off);},b,off,type);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetLineWidth(VkCommandBuffer cb,float value) {
    observe_fixed_draw<vkCmdSetLineWidth>(cb,"vkCmdSetLineWidth",VK_DYNAMIC_STATE_LINE_WIDTH,
        [&](auto& r){r.set_line_width(cb,value);},value);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetDepthBias(VkCommandBuffer cb,float constant,float clamp,float slope) {
    observe_fixed_draw<vkCmdSetDepthBias>(cb,"vkCmdSetDepthBias",VK_DYNAMIC_STATE_DEPTH_BIAS,
        [&](auto& r){r.set_depth_bias(cb,constant,clamp,slope);},constant,clamp,slope);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetBlendConstants(VkCommandBuffer cb,const float* values) {
    observe_fixed_draw<vkCmdSetBlendConstants>(cb,"vkCmdSetBlendConstants",VK_DYNAMIC_STATE_BLEND_CONSTANTS,
        [&](auto& r){r.set_blend_constants(cb,values);},values);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetDepthBounds(VkCommandBuffer cb,float minimum,float maximum) {
    observe_fixed_draw<vkCmdSetDepthBounds>(cb,"vkCmdSetDepthBounds",VK_DYNAMIC_STATE_DEPTH_BOUNDS,
        [&](auto& r){r.set_depth_bounds(cb,minimum,maximum);},minimum,maximum);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetStencilCompareMask(VkCommandBuffer cb,VkStencilFaceFlags faces,uint32_t value) {
    observe_fixed_draw<vkCmdSetStencilCompareMask>(cb,"vkCmdSetStencilCompareMask",VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
        [&](auto& r){r.set_stencil(cb,VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,faces,value);},faces,value);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetStencilWriteMask(VkCommandBuffer cb,VkStencilFaceFlags faces,uint32_t value) {
    observe_fixed_draw<vkCmdSetStencilWriteMask>(cb,"vkCmdSetStencilWriteMask",VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
        [&](auto& r){r.set_stencil(cb,VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,faces,value);},faces,value);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetStencilReference(VkCommandBuffer cb,VkStencilFaceFlags faces,uint32_t value) {
    observe_fixed_draw<vkCmdSetStencilReference>(cb,"vkCmdSetStencilReference",VK_DYNAMIC_STATE_STENCIL_REFERENCE,
        [&](auto& r){r.set_stencil(cb,VK_DYNAMIC_STATE_STENCIL_REFERENCE,faces,value);},faces,value);
}

VKAPI_ATTR void VKAPI_CALL vkCmdBindIndexBuffer2(VkCommandBuffer cb,VkBuffer b,VkDeviceSize off,VkDeviceSize size,VkIndexType type) {
    observe_fixed_draw<vkCmdBindIndexBuffer2>(cb,"vkCmdBindIndexBuffer2",VK_DYNAMIC_STATE_MAX_ENUM,
        [&](auto& r){r.invalidate_draw_state(cb,VK_DYNAMIC_STATE_MAX_ENUM);},b,off,size,type);
}

VKAPI_ATTR void VKAPI_CALL vkCmdBindIndexBuffer2KHR(VkCommandBuffer cb,VkBuffer b,VkDeviceSize off,VkDeviceSize size,VkIndexType type) {
    observe_fixed_draw<vkCmdBindIndexBuffer2KHR>(cb,"vkCmdBindIndexBuffer2KHR",VK_DYNAMIC_STATE_MAX_ENUM,
        [&](auto& r){r.invalidate_draw_state(cb,VK_DYNAMIC_STATE_MAX_ENUM);},b,off,size,type);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetViewportWithCount(VkCommandBuffer cb,uint32_t count,const VkViewport* values) {
    observe_fixed_draw<vkCmdSetViewportWithCount>(cb,"vkCmdSetViewportWithCount",VK_DYNAMIC_STATE_VIEWPORT,
        [&](auto& r){r.invalidate_draw_state(cb,VK_DYNAMIC_STATE_VIEWPORT);},count,values);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetViewportWithCountEXT(VkCommandBuffer cb,uint32_t count,const VkViewport* values) {
    observe_fixed_draw<vkCmdSetViewportWithCountEXT>(cb,"vkCmdSetViewportWithCountEXT",VK_DYNAMIC_STATE_VIEWPORT,
        [&](auto& r){r.invalidate_draw_state(cb,VK_DYNAMIC_STATE_VIEWPORT);},count,values);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetScissorWithCount(VkCommandBuffer cb,uint32_t count,const VkRect2D* values) {
    observe_fixed_draw<vkCmdSetScissorWithCount>(cb,"vkCmdSetScissorWithCount",VK_DYNAMIC_STATE_SCISSOR,
        [&](auto& r){r.invalidate_draw_state(cb,VK_DYNAMIC_STATE_SCISSOR);},count,values);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetScissorWithCountEXT(VkCommandBuffer cb,uint32_t count,const VkRect2D* values) {
    observe_fixed_draw<vkCmdSetScissorWithCountEXT>(cb,"vkCmdSetScissorWithCountEXT",VK_DYNAMIC_STATE_SCISSOR,
        [&](auto& r){r.invalidate_draw_state(cb,VK_DYNAMIC_STATE_SCISSOR);},count,values);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetDepthBias2EXT(VkCommandBuffer cb,const VkDepthBiasInfoEXT* values) {
    observe_fixed_draw<vkCmdSetDepthBias2EXT>(cb,"vkCmdSetDepthBias2EXT",VK_DYNAMIC_STATE_DEPTH_BIAS,
        [&](auto& r){r.invalidate_draw_state(cb,VK_DYNAMIC_STATE_DEPTH_BIAS);},values);
}

static PFN_vkVoidFunction fixed_draw_dispatch(const char* name) noexcept {
    if(std::strcmp(name,"vkCmdBindIndexBuffer")==0) return device_entry<vkCmdBindIndexBuffer>();
    if(std::strcmp(name,"vkCmdSetLineWidth")==0) return device_entry<vkCmdSetLineWidth>();
    if(std::strcmp(name,"vkCmdSetDepthBias")==0) return device_entry<vkCmdSetDepthBias>();
    if(std::strcmp(name,"vkCmdSetBlendConstants")==0) return device_entry<vkCmdSetBlendConstants>();
    if(std::strcmp(name,"vkCmdSetDepthBounds")==0) return device_entry<vkCmdSetDepthBounds>();
    if(std::strcmp(name,"vkCmdSetStencilCompareMask")==0) return device_entry<vkCmdSetStencilCompareMask>();
    if(std::strcmp(name,"vkCmdSetStencilWriteMask")==0) return device_entry<vkCmdSetStencilWriteMask>();
    if(std::strcmp(name,"vkCmdSetStencilReference")==0) return device_entry<vkCmdSetStencilReference>();
    if(std::strcmp(name,"vkCmdBindIndexBuffer2")==0) return device_entry<vkCmdBindIndexBuffer2>();
    if(std::strcmp(name,"vkCmdBindIndexBuffer2KHR")==0) return device_entry<vkCmdBindIndexBuffer2KHR>();
    if(std::strcmp(name,"vkCmdSetViewportWithCount")==0) return device_entry<vkCmdSetViewportWithCount>();
    if(std::strcmp(name,"vkCmdSetViewportWithCountEXT")==0) return device_entry<vkCmdSetViewportWithCountEXT>();
    if(std::strcmp(name,"vkCmdSetScissorWithCount")==0) return device_entry<vkCmdSetScissorWithCount>();
    if(std::strcmp(name,"vkCmdSetScissorWithCountEXT")==0) return device_entry<vkCmdSetScissorWithCountEXT>();
    if(std::strcmp(name,"vkCmdSetDepthBias2EXT")==0) return device_entry<vkCmdSetDepthBias2EXT>();
    return nullptr;
}

VKAPI_ATTR void VKAPI_CALL vkCmdBindPipeline(
    VkCommandBuffer command_buffer,
    VkPipelineBindPoint pipeline_bind_point,
    VkPipeline pipeline) {
    const auto device = LayerState::instance().primary_device();
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkCmdBindPipeline>(device,"vkCmdBindPipeline",private_resources);
    if(fn.forward_only()) { return fn(command_buffer, pipeline_bind_point, pipeline); }
    if(fn.fn && private_resources && LayerState::instance().config().uses_stock_stereo()) {
        fn(command_buffer,pipeline_bind_point,pipeline);
        if(pipeline_bind_point==VK_PIPELINE_BIND_POINT_GRAPHICS && atlas::enabled())
            atlas::bind(command_buffer,pipeline);
        if(pipeline_bind_point==VK_PIPELINE_BIND_POINT_GRAPHICS)
            return private_resources->stock_graphics_pipeline(command_buffer,pipeline);
        if(pipeline_bind_point==VK_PIPELINE_BIND_POINT_COMPUTE)
            return private_resources->stock_compute_pipeline(command_buffer,pipeline);
        return private_resources->bind_pipeline(command_buffer,pipeline_bind_point,pipeline);
    }
    auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    if (fn.fn == nullptr) {
        return;
    }
    fn(command_buffer, pipeline_bind_point, pipeline);
    if (private_resources) private_resources->bind_pipeline(command_buffer,pipeline_bind_point,pipeline);
    if (scaleform_ui_tracking_enabled(
            LayerState::instance().config())) {
        LayerState::instance().ui_overlay_probe().on_bind_pipeline(
            command_buffer, pipeline_bind_point, pipeline);
    }
    if (direct_iat_camera_binding_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().camera_binding_probe().on_bind_pipeline(
            command_buffer, pipeline_bind_point, pipeline);
    }
    if (quantic_output_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().quantic_output_probe().on_bind_pipeline(
            command_buffer, pipeline_bind_point, pipeline);
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdDraw(
    VkCommandBuffer command_buffer,
    uint32_t vertex_count,
    uint32_t instance_count,
    uint32_t first_vertex,
    uint32_t first_instance) {
    const auto device = LayerState::instance().primary_device();
    auto* private_resources = private_resource_observer(device);
    const auto observe=[&](PFN_vkCmdDraw fn,bool metadata_only) -> void {
        if(fn && private_resources && LayerState::instance().config().uses_stock_stereo()) {
            uint64_t stamp{};
            auto draw=[&](const detroitvr::StockHudDraw* marker=nullptr) {
                stamp=atlas::render(command_buffer,[&]{fn(command_buffer,vertex_count,instance_count,first_vertex,first_instance);},marker);
                return stamp!=0;
            };
            // A glyph run can share a vertex stream with its outline. Only
            // verified depth-tested markers may bypass the single-quad gate.
            const bool batch=vertex_count!=6 || instance_count!=1 || first_vertex || first_instance;
            if(!metadata_only && LayerState::instance().config().stock_hud_safe_area &&
                (!batch || (atlas::single() && vertex_count>=3 && instance_count)))
                draw_stock_hud(device,*private_resources,command_buffer,vkCmdSetViewport,vkCmdSetScissor,
                    false,vertex_count,draw,batch,batch);
            else draw();
            if(!metadata_only && vertex_count==3 && instance_count==1 && !first_vertex && !first_instance)
                atlas::motion_triangle(command_buffer);
            return private_resources->stock_draw(command_buffer,
                detroitvr::PrivateCameraResources::ShaderCommand::Draw,vertex_count && instance_count,
                detroitvr::PrivateCameraResources::RecordedCameraCommand::DrawArguments{
                    vertex_count,instance_count,first_vertex,first_instance},{},{},read_scene_color_constants,stamp);
        }
        auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};
        if(metadata_only && LayerState::instance().private_camera_live_stream().pending())
            LayerState::instance().private_camera_live_stream().reject(LayerState::instance().private_camera_recordings(),
                LayerState::instance().private_camera_consumers(),detroitvr::PrivateCameraLiveStream::Failure::ConsumerRejected);

        if (fn == nullptr) {
            return;
        }
        const auto verified_scaleform_draw =
            scaleform_ui_tracking_enabled(
                LayerState::instance().config()) &&
            LayerState::instance().ui_overlay_probe()
                .is_verified_scaleform_draw(command_buffer);
        bool private_camera_bound{};
        if (!metadata_only && direct_iat_camera_binding_probe_enabled(
                LayerState::instance().config()) &&
            !verified_scaleform_draw) {
            private_camera_bound = bind_private_camera_for_command(
                command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS);
        }
        const detroitvr::PrivateCameraResources::RecordedCameraCommand::DrawArguments draw{
            vertex_count,instance_count,first_vertex,first_instance};
        auto consumer_scope = private_consumer_scope(metadata_only ? nullptr : private_resources, command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
            vertex_count && instance_count, private_camera_bound,verified_scaleform_draw ? std::nullopt : std::optional(draw));
        fn(command_buffer, vertex_count, instance_count, first_vertex, first_instance);
        if (private_resources) private_resources->shader_command(command_buffer,
            detroitvr::PrivateCameraResources::ShaderCommand::Draw, vertex_count && instance_count, !private_camera_bound,
            draw,
            {},read_scene_color_constants);
        if (consumer_scope) { (void)consumer_scope->recorded(); consumer_scope.reset(); }
        if (!metadata_only && private_resources) LayerState::instance().private_camera_live_stream().after(*private_resources,
            LayerState::instance().private_camera_recordings(),LayerState::instance().private_camera_consumers(),command_buffer);
        if (private_camera_bound) {
            restore_private_camera_for_command(
                command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS);
        }
        if (scaleform_ui_tracking_enabled(
                LayerState::instance().config())) {
            LayerState::instance().ui_overlay_probe().on_draw(command_buffer);
        }
        if (!metadata_only && direct_iat_camera_binding_probe_enabled(LayerState::instance().config())) {
            LayerState::instance().camera_binding_probe().on_draw(command_buffer, false);
        }
        if (private_resources) private_resources->potential_shader_writes(command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS);
    };
    return observe_graphics_call<vkCmdDraw>(device,"vkCmdDraw",private_resources,observe,command_buffer, vertex_count, instance_count, first_vertex, first_instance);
}

VKAPI_ATTR void VKAPI_CALL vkCmdDrawIndexed(
    VkCommandBuffer command_buffer,
    uint32_t index_count,
    uint32_t instance_count,
    uint32_t first_index,
    int32_t vertex_offset,
    uint32_t first_instance) {
    const auto device = LayerState::instance().primary_device();
    auto* private_resources = private_resource_observer(device);
    const auto observe=[&](PFN_vkCmdDrawIndexed fn,bool metadata_only) -> void {
        if(fn && private_resources && LayerState::instance().config().uses_stock_stereo()) {
            uint64_t stamp{};
            auto draw=[&](const detroitvr::StockHudDraw* marker=nullptr) {
                const mv::Indexed args{index_count,instance_count,first_index,vertex_offset,first_instance};
                stamp=atlas::render(command_buffer,[&]{fn(command_buffer,index_count,instance_count,first_index,vertex_offset,first_instance);},
                                    marker,metadata_only?nullptr:&args);
                return stamp!=0;
            };
            // Scaleform can batch multiple controls into subranges of a
            // single mesh. Preserve the exact original indices for both
            // tiles; the graded pass and shader checks still apply.
            const bool subrange=first_index || vertex_offset;
            const bool batch=instance_count!=1 || first_instance;
            if(!metadata_only && LayerState::instance().config().stock_hud_safe_area &&
                index_count && instance_count && ((!batch && !subrange) || atlas::single()))
                draw_stock_hud(device,*private_resources,command_buffer,vkCmdSetViewport,vkCmdSetScissor,
                    true,index_count,draw,subrange || batch,batch);
            else draw();
            return private_resources->stock_draw(command_buffer,
                detroitvr::PrivateCameraResources::ShaderCommand::DrawIndexed,index_count && instance_count,{},
                detroitvr::PrivateCameraResources::RecordedCameraCommand::IndexedArguments{
                    index_count,instance_count,first_index,vertex_offset,first_instance},{},nullptr,stamp);
        }
        auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};
        if(metadata_only && LayerState::instance().private_camera_live_stream().pending())
            LayerState::instance().private_camera_live_stream().reject(LayerState::instance().private_camera_recordings(),
                LayerState::instance().private_camera_consumers(),detroitvr::PrivateCameraLiveStream::Failure::ConsumerRejected);

        if (fn == nullptr) {
            return;
        }
        const auto verified_scaleform_draw =
            scaleform_ui_tracking_enabled(
                LayerState::instance().config()) &&
            LayerState::instance().ui_overlay_probe()
                .is_verified_scaleform_draw(command_buffer);
        bool private_camera_bound{};
        if (!metadata_only && direct_iat_camera_binding_probe_enabled(
                LayerState::instance().config()) &&
            !verified_scaleform_draw) {
            private_camera_bound = bind_private_camera_for_command(
                command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS);
        }
        auto consumer_scope = private_consumer_scope(metadata_only ? nullptr : private_resources, command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
            index_count && instance_count, private_camera_bound);
        fn(command_buffer, index_count, instance_count, first_index, vertex_offset, first_instance);
        if (private_resources) private_resources->shader_command(command_buffer,
            detroitvr::PrivateCameraResources::ShaderCommand::DrawIndexed, index_count && instance_count, !private_camera_bound,
            {}, {}, nullptr, detroitvr::PrivateCameraResources::RecordedCameraCommand::IndexedArguments{
                index_count, instance_count, first_index, vertex_offset, first_instance});
        if (consumer_scope) { (void)consumer_scope->recorded(); consumer_scope.reset(); }
        if (!metadata_only && private_resources) LayerState::instance().private_camera_live_stream().after(*private_resources,
            LayerState::instance().private_camera_recordings(),LayerState::instance().private_camera_consumers(),command_buffer);
        if (private_camera_bound) {
            restore_private_camera_for_command(
                command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS);
        }
        if (scaleform_ui_tracking_enabled(
                LayerState::instance().config())) {
            const bool simple = instance_count == 1 && !first_index && !vertex_offset && !first_instance;
            LayerState::instance().ui_overlay_probe().on_draw(command_buffer, simple ? index_count : 0);
        }
        if (!metadata_only && direct_iat_camera_binding_probe_enabled(LayerState::instance().config())) {
            LayerState::instance().camera_binding_probe().on_draw(command_buffer, true);
        }
        if (private_resources) private_resources->potential_shader_writes(command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS);
    };
    return observe_graphics_call<vkCmdDrawIndexed>(device,"vkCmdDrawIndexed",private_resources,observe,command_buffer, index_count, instance_count, first_index, vertex_offset, first_instance);
}

VKAPI_ATTR void VKAPI_CALL vkCmdDrawIndirect(
    VkCommandBuffer command_buffer,
    VkBuffer buffer,
    VkDeviceSize offset,
    uint32_t draw_count,
    uint32_t stride) {
    const auto device = LayerState::instance().primary_device();
    auto* private_resources = private_resource_observer(device);
    const auto observe=[&](PFN_vkCmdDrawIndirect fn,bool metadata_only) -> void {
        if(fn && private_resources && LayerState::instance().config().uses_stock_stereo()) {
            const auto stamp=atlas::render(command_buffer,[&] {fn(command_buffer, buffer, offset, draw_count, stride);});
            return private_resources->stock_draw(command_buffer,
                detroitvr::PrivateCameraResources::ShaderCommand::DrawIndirect,draw_count != 0,{},{},{},nullptr,stamp);
        }
        auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};
        if(metadata_only && LayerState::instance().private_camera_live_stream().pending())
            LayerState::instance().private_camera_live_stream().reject(LayerState::instance().private_camera_recordings(),
                LayerState::instance().private_camera_consumers(),detroitvr::PrivateCameraLiveStream::Failure::ConsumerRejected);

        if (fn == nullptr) {
            return;
        }
        const auto verified_scaleform_draw =
            scaleform_ui_tracking_enabled(
                LayerState::instance().config()) &&
            LayerState::instance().ui_overlay_probe()
                .is_verified_scaleform_draw(command_buffer);
        bool private_camera_bound{};
        if (!metadata_only && direct_iat_camera_binding_probe_enabled(
                LayerState::instance().config()) &&
            !verified_scaleform_draw) {
            private_camera_bound = bind_private_camera_for_command(
                command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS);
        }
        auto consumer_scope = private_consumer_scope(metadata_only ? nullptr : private_resources, command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
            draw_count != 0, private_camera_bound);
        fn(command_buffer, buffer, offset, draw_count, stride);
        if (private_resources) private_resources->shader_command(command_buffer,
            detroitvr::PrivateCameraResources::ShaderCommand::DrawIndirect, draw_count != 0, !private_camera_bound);
        if (consumer_scope) { (void)consumer_scope->recorded(); consumer_scope.reset(); }
        if (!metadata_only && private_resources) LayerState::instance().private_camera_live_stream().after(*private_resources,
            LayerState::instance().private_camera_recordings(),LayerState::instance().private_camera_consumers(),command_buffer);
        if (private_camera_bound) {
            restore_private_camera_for_command(
                command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS);
        }
        if (scaleform_ui_tracking_enabled(
                LayerState::instance().config())) {
            LayerState::instance().ui_overlay_probe().on_draw(command_buffer);
        }
        if (!metadata_only && direct_iat_camera_binding_probe_enabled(
                LayerState::instance().config())) {
            LayerState::instance().camera_binding_probe().on_draw(
                command_buffer, false);
        }
        if (private_resources) private_resources->potential_shader_writes(command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS);
    };
    return observe_graphics_call<vkCmdDrawIndirect>(device,"vkCmdDrawIndirect",private_resources,observe,command_buffer, buffer, offset, draw_count, stride);
}

VKAPI_ATTR void VKAPI_CALL vkCmdDrawIndexedIndirect(
    VkCommandBuffer command_buffer,
    VkBuffer buffer,
    VkDeviceSize offset,
    uint32_t draw_count,
    uint32_t stride) {
    const auto device = LayerState::instance().primary_device();
    auto* private_resources = private_resource_observer(device);
    const auto observe=[&](PFN_vkCmdDrawIndexedIndirect fn,bool metadata_only) -> void {
        if(fn && private_resources && LayerState::instance().config().uses_stock_stereo()) {
            const mv::Indexed args{draw_count,0,0,0,0,buffer,offset,stride};
            const auto stamp=atlas::render(command_buffer,[&] {fn(command_buffer, buffer, offset, draw_count, stride);},
                                           nullptr,metadata_only?nullptr:&args);
            return private_resources->stock_draw(command_buffer,
                detroitvr::PrivateCameraResources::ShaderCommand::DrawIndexedIndirect,draw_count != 0,{},{},
                detroitvr::PrivateCameraResources::RecordedCameraCommand::IndirectArguments{buffer,offset,draw_count,stride},nullptr,stamp);
        }
        auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};
        if(metadata_only && LayerState::instance().private_camera_live_stream().pending())
            LayerState::instance().private_camera_live_stream().reject(LayerState::instance().private_camera_recordings(),
                LayerState::instance().private_camera_consumers(),detroitvr::PrivateCameraLiveStream::Failure::ConsumerRejected);

        if (fn == nullptr) {
            return;
        }
        const auto verified_scaleform_draw =
            scaleform_ui_tracking_enabled(
                LayerState::instance().config()) &&
            LayerState::instance().ui_overlay_probe()
                .is_verified_scaleform_draw(command_buffer);
        bool private_camera_bound{};
        if (!metadata_only && direct_iat_camera_binding_probe_enabled(
                LayerState::instance().config()) &&
            !verified_scaleform_draw) {
            private_camera_bound = bind_private_camera_for_command(
                command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS);
        }
        auto consumer_scope = private_consumer_scope(metadata_only ? nullptr : private_resources, command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
            draw_count != 0, private_camera_bound);
        fn(command_buffer, buffer, offset, draw_count, stride);
        if (private_resources) private_resources->shader_command(command_buffer,
            detroitvr::PrivateCameraResources::ShaderCommand::DrawIndexedIndirect, draw_count != 0, !private_camera_bound,
            {}, {}, nullptr, {}, detroitvr::PrivateCameraResources::RecordedCameraCommand::IndirectArguments{
                buffer, offset, draw_count, stride});
        if (consumer_scope) { (void)consumer_scope->recorded(); consumer_scope.reset(); }
        if (!metadata_only && private_resources) LayerState::instance().private_camera_live_stream().after(*private_resources,
            LayerState::instance().private_camera_recordings(),LayerState::instance().private_camera_consumers(),command_buffer);
        if (private_camera_bound) {
            restore_private_camera_for_command(
                command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS);
        }
        if (scaleform_ui_tracking_enabled(
                LayerState::instance().config())) {
            LayerState::instance().ui_overlay_probe().on_draw(command_buffer);
        }
        if (!metadata_only && direct_iat_camera_binding_probe_enabled(
                LayerState::instance().config())) {
            LayerState::instance().camera_binding_probe().on_draw(
                command_buffer, true);
        }
        if (private_resources) private_resources->potential_shader_writes(command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS);
    };
    return observe_graphics_call<vkCmdDrawIndexedIndirect>(device,"vkCmdDrawIndexedIndirect",private_resources,observe,command_buffer, buffer, offset, draw_count, stride);
}

VKAPI_ATTR void VKAPI_CALL vkCmdDispatch(
    VkCommandBuffer command_buffer,
    uint32_t group_count_x,
    uint32_t group_count_y,
    uint32_t group_count_z) {
    DVR_COST(Dispatch);
    const auto device = LayerState::instance().primary_device();
    auto* private_resources = private_resource_observer(device);
    const auto observe=[&](PFN_vkCmdDispatch fn,bool metadata_only) -> void {
        if(fn && private_resources && LayerState::instance().config().uses_stock_stereo()) {
            fn(command_buffer, group_count_x, group_count_y, group_count_z);
            auto lock=private_resources->lock();
            private_resources->shader_command(command_buffer,
                detroitvr::PrivateCameraResources::ShaderCommand::Dispatch,group_count_x && group_count_y && group_count_z,true,
                {},std::array<uint32_t,3>{group_count_x,group_count_y,group_count_z},read_scene_color_constants,{},{},lock);
            if(!metadata_only && LayerState::instance().config().stock_eye_matrix_sync)
                LayerState::instance().record_stock_matrix_sync(command_buffer,read_scene_color_constants,
                    device_proc<PFN_vkCmdPipelineBarrier>(device,"vkCmdPipelineBarrier"));
            return private_resources->potential_shader_writes(command_buffer,VK_PIPELINE_BIND_POINT_COMPUTE,lock);
        }
        auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};
        if(fn && private_resources && g_skinning_readback.only(device)) {
            if(!metadata_only && g_skinning_readback.want_copy() &&
                private_resources->capture_skinning_only(command_buffer,{group_count_x,group_count_y,group_count_z}))
                g_skinning_readback.record(*private_resources,command_buffer);
            return fn(command_buffer,group_count_x,group_count_y,group_count_z);
        }
        if(metadata_only && LayerState::instance().private_camera_live_stream().pending())
            LayerState::instance().private_camera_live_stream().reject(LayerState::instance().private_camera_recordings(),
                LayerState::instance().private_camera_consumers(),detroitvr::PrivateCameraLiveStream::Failure::ConsumerRejected);

        if (fn == nullptr) {
            return;
        }
        bool private_camera_bound{};
        if (!metadata_only && direct_iat_camera_binding_probe_enabled(
                LayerState::instance().config())) {
            private_camera_bound = bind_private_camera_for_command(
                command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE);
        }
        if (!metadata_only && private_resources && !private_camera_bound && group_count_x && group_count_y && group_count_z)
            LayerState::instance().prepare_private_camera_command(command_buffer,VK_PIPELINE_BIND_POINT_COMPUTE);
        const bool postprocess_recorded=!metadata_only && private_resources && !private_camera_bound &&
            LayerState::instance().dispatch_private_camera_compute(command_buffer,
                {group_count_x,group_count_y,group_count_z},read_scene_color_constants);
        const bool generated_recorded=!metadata_only && !postprocess_recorded && private_resources && !private_camera_bound &&
            LayerState::instance().private_camera_consumers().dispatch_generated(*private_resources,
                LayerState::instance().private_camera_recordings(),command_buffer,{group_count_x,group_count_y,group_count_z},fn,
                device_proc<PFN_vkCmdBindDescriptorSets>(device,"vkCmdBindDescriptorSets"),
                device_proc<PFN_vkCmdCopyBuffer>(device,"vkCmdCopyBuffer"),
                device_proc<PFN_vkCmdPipelineBarrier>(device,"vkCmdPipelineBarrier"));
        if (!generated_recorded && !postprocess_recorded) {
            auto consumer_scope = private_consumer_scope(metadata_only ? nullptr : private_resources, command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                group_count_x && group_count_y && group_count_z, private_camera_bound);
            const auto record_dispatch=[&] {
                private_resources->shader_command(command_buffer,
                    detroitvr::PrivateCameraResources::ShaderCommand::Dispatch, group_count_x && group_count_y && group_count_z, !private_camera_bound,
                    {},std::array<uint32_t,3>{group_count_x,group_count_y,group_count_z},read_scene_color_constants);
            };
            const bool audit=!metadata_only && private_resources && !private_camera_bound &&
                g_skinning_readback.active() && g_skinning_readback.want_copy();
            if(audit) {
                record_dispatch();
                g_skinning_readback.record(*private_resources,command_buffer);
            }
            fn(command_buffer, group_count_x, group_count_y, group_count_z);
            if (private_resources && !audit) record_dispatch();
            if (consumer_scope) { (void)consumer_scope->recorded(); consumer_scope.reset(); }
            if(!metadata_only && !audit && !private_camera_bound && private_resources &&
                LayerState::instance().config().stock_eye_matrix_sync)
                LayerState::instance().record_stock_matrix_sync(command_buffer,read_scene_color_constants,
                    device_proc<PFN_vkCmdPipelineBarrier>(device,"vkCmdPipelineBarrier"));
            static const bool matrix_barrier_probe=[] {
                wchar_t flag[2]{};
                return GetEnvironmentVariableW(L"DETROITVR_TEST_STOCK_MATRIX_BARRIER",flag,2)==1 && flag[0]==L'1';
            }();
            if(matrix_barrier_probe && !metadata_only && !audit && !private_camera_bound && private_resources &&
                LayerState::instance().config().uses_private_stereo()) {
                if(const auto barrier=private_resources->stock_matrix_barrier_probe(command_buffer)) {
                    if(const auto insert=device_proc<PFN_vkCmdPipelineBarrier>(device,"vkCmdPipelineBarrier")) {
                        // The command's pool need not support graphics stages. The dependency's
                        // memory scope is restricted to the stock matrix output interval.
                        constexpr auto src=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,dst=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
                        insert(command_buffer,src,dst,0,0,nullptr,1,&*barrier,0,nullptr);
                        private_resources->pipeline_barrier(command_buffer,src,dst,0,{},std::span(&*barrier,1),{});
                    }
                }
            }
        }
        if (!metadata_only && private_resources) LayerState::instance().private_camera_live_stream().after(*private_resources,
            LayerState::instance().private_camera_recordings(),LayerState::instance().private_camera_consumers(),command_buffer);
        if (private_camera_bound) {
            const auto bind_descriptor_sets =
                next_device_proc_or_iat<PFN_vkCmdBindDescriptorSets>(
                    device, "vkCmdBindDescriptorSets");
            (void)LayerState::instance().camera_binding_probe()
                .restore_private_camera_command(
                    bind_descriptor_sets,
                    command_buffer,
                    VK_PIPELINE_BIND_POINT_COMPUTE);
        }
        if (!metadata_only && direct_iat_camera_binding_probe_enabled(
                LayerState::instance().config())) {
            LayerState::instance().camera_binding_probe().on_dispatch(
                command_buffer);
        }
        if (quantic_output_probe_enabled(LayerState::instance().config())) {
            LayerState::instance().quantic_output_probe().on_dispatch(
                command_buffer, group_count_x, group_count_y, group_count_z);
        }
        if (private_resources) private_resources->potential_shader_writes(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE);
    };
    return observe_graphics_call<vkCmdDispatch>(device,"vkCmdDispatch",private_resources,observe,command_buffer, group_count_x, group_count_y, group_count_z);
}

VKAPI_ATTR void VKAPI_CALL vkCmdDispatchIndirect(
    VkCommandBuffer command_buffer,
    VkBuffer buffer,
    VkDeviceSize offset) {
    const auto device = LayerState::instance().primary_device();
    auto* private_resources = private_resource_observer(device);
    const auto observe=[&](PFN_vkCmdDispatchIndirect fn,bool metadata_only) -> void {
        auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};
        if(metadata_only && LayerState::instance().private_camera_live_stream().pending())
            LayerState::instance().private_camera_live_stream().reject(LayerState::instance().private_camera_recordings(),
                LayerState::instance().private_camera_consumers(),detroitvr::PrivateCameraLiveStream::Failure::ConsumerRejected);

        if (fn == nullptr) {
            return;
        }
        bool private_camera_bound{};
        if (!metadata_only && direct_iat_camera_binding_probe_enabled(
                LayerState::instance().config())) {
            private_camera_bound = bind_private_camera_for_command(
                command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE);
        }
        if (private_resources) LayerState::instance().private_camera_consumers().reject_generated_indirect(
            *private_resources,LayerState::instance().private_camera_recordings(),command_buffer);
        auto consumer_scope = private_consumer_scope(metadata_only ? nullptr : private_resources, command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
            true, private_camera_bound);
        fn(command_buffer, buffer, offset);
        if (private_resources) private_resources->shader_command(command_buffer,
            detroitvr::PrivateCameraResources::ShaderCommand::DispatchIndirect, true, !private_camera_bound);
        if (consumer_scope) { (void)consumer_scope->recorded(); consumer_scope.reset(); }
        if (!metadata_only && private_resources) LayerState::instance().private_camera_live_stream().after(*private_resources,
            LayerState::instance().private_camera_recordings(),LayerState::instance().private_camera_consumers(),command_buffer);
        if (private_camera_bound) {
            const auto bind_descriptor_sets =
                next_device_proc_or_iat<PFN_vkCmdBindDescriptorSets>(
                    device, "vkCmdBindDescriptorSets");
            (void)LayerState::instance().camera_binding_probe()
                .restore_private_camera_command(
                    bind_descriptor_sets,
                    command_buffer,
                    VK_PIPELINE_BIND_POINT_COMPUTE);
        }
        if (!metadata_only && direct_iat_camera_binding_probe_enabled(
                LayerState::instance().config())) {
            LayerState::instance().camera_binding_probe().on_dispatch(
                command_buffer);
        }
        if (quantic_output_probe_enabled(LayerState::instance().config())) {
            LayerState::instance().quantic_output_probe().on_dispatch_indirect(
                command_buffer, buffer, offset);
        }
        if (private_resources) private_resources->potential_shader_writes(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE);
    };
    return observe_graphics_call<vkCmdDispatchIndirect>(device,"vkCmdDispatchIndirect",private_resources,observe,command_buffer, buffer, offset);
}

VKAPI_ATTR void VKAPI_CALL vkCmdExecuteCommands(
    VkCommandBuffer command_buffer,
    uint32_t command_buffer_count,
    const VkCommandBuffer* command_buffers) {
    DVR_COST(Execute);
    const auto device = LayerState::instance().primary_device();
    auto* resources = private_resource_observer(device);
    const auto fn=recording_call<vkCmdExecuteCommands>(device,"vkCmdExecuteCommands",resources);
    if(fn.forward_only()) return fn(command_buffer, command_buffer_count, command_buffers);
    auto guard = resources && !LayerState::instance().config().uses_stock_stereo()
        ? resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    if (fn.fn == nullptr) {
        return;
    }
    if(!mv::enabled() || !mv::defer(command_buffer,{command_buffers,command_buffer_count}))
        fn(command_buffer, command_buffer_count, command_buffers);
    if(atlas::enabled()) atlas::executed(command_buffer,{command_buffers,command_buffer_count});
    if(scaleform_ui_tracking_enabled(LayerState::instance().config()))
        LayerState::instance().ui_overlay_probe().on_non_inline_work(command_buffer);
    if (resources) resources->executed(command_buffer, std::span(command_buffers, command_buffer_count));
    if (private_camera_recording_tracking_enabled(
            LayerState::instance().config())) {
        LayerState::instance().private_camera_recordings().executed(
            command_buffer, std::span(command_buffers, command_buffer_count));
    }
    if (direct_iat_camera_binding_probe_enabled(
            LayerState::instance().config())) {
        LayerState::instance().camera_binding_probe().on_execute_commands(
            command_buffer, command_buffer_count, command_buffers);
    }
    if (quantic_output_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().quantic_output_probe().on_execute_commands(
            command_buffer, command_buffer_count, command_buffers);
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateBuffer(
    VkDevice device,
    const VkBufferCreateInfo* create_info,
    const VkAllocationCallbacks* allocator,
    VkBuffer* buffer) {
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkCreateBuffer>(device,"vkCreateBuffer",private_resources);
    if(fn.forward_only()) { return fn(device, create_info, allocator, buffer); }
    auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    const auto result = fn.fn != nullptr ? fn(device, create_info, allocator, buffer) : VK_ERROR_INITIALIZATION_FAILED;
    if (result == VK_SUCCESS && buffer != nullptr && LayerState::instance().is_primary_device(device) &&
        direct_iat_camera_upload_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().camera_binding_probe().on_create_buffer(*buffer, create_info);
    }
    if (private_resources && result == VK_SUCCESS && create_info && buffer) private_resources->buffer(*buffer, *create_info);
    if(mv::accepting() && result==VK_SUCCESS && buffer && create_info &&
       (create_info->usage&VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT)) mv::buffer(device,*buffer,create_info);
    return result;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyBuffer(VkDevice device, VkBuffer buffer, const VkAllocationCallbacks* allocator) {
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkDestroyBuffer>(device,"vkDestroyBuffer",private_resources);
    if(fn.forward_only()) { return fn(device, buffer, allocator); }
    if(mv::accepting()) mv::buffer(device,buffer,nullptr);
    auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    if (LayerState::instance().is_primary_device(device) &&
        direct_iat_camera_upload_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().camera_binding_probe().on_destroy_buffer(buffer);
    }
    if (fn.fn != nullptr) {
        fn(device, buffer, allocator);
        if (private_resources) private_resources->destroy_buffer(buffer);
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkAllocateMemory(
    VkDevice device,
    const VkMemoryAllocateInfo* allocate_info,
    const VkAllocationCallbacks* allocator,
    VkDeviceMemory* memory) {
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkAllocateMemory>(device,"vkAllocateMemory",private_resources);
    if(fn.forward_only()) { return fn(device, allocate_info, allocator, memory); }
    auto private_resource_lock = private_resources && !LayerState::instance().config().uses_stock_stereo()
        ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    const auto result = fn.fn != nullptr ? fn(device, allocate_info, allocator, memory) : VK_ERROR_INITIALIZATION_FAILED;
    if (result == VK_SUCCESS && memory != nullptr && LayerState::instance().is_primary_device(device) &&
        direct_iat_camera_upload_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().camera_binding_probe().on_allocate_memory(*memory, allocate_info);
    }
    if (private_resources && result == VK_SUCCESS && allocate_info && memory) {
        const auto state=LayerState::instance().get_device(device);
        const auto properties=state ? state->memory_properties : VkPhysicalDeviceMemoryProperties{};
        private_resources->memory(*memory,*allocate_info,allocate_info->memoryTypeIndex<properties.memoryTypeCount &&
            properties.memoryTypeCount<=VK_MAX_MEMORY_TYPES ? properties.memoryTypes[allocate_info->memoryTypeIndex].propertyFlags : 0);
    }
    return result;
}

VKAPI_ATTR void VKAPI_CALL vkFreeMemory(VkDevice device, VkDeviceMemory memory, const VkAllocationCallbacks* allocator) {
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkFreeMemory>(device,"vkFreeMemory",private_resources);
    if(fn.forward_only()) { return fn(device, memory, allocator); }
    auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    if (LayerState::instance().is_primary_device(device) &&
        direct_iat_camera_upload_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().camera_binding_probe().on_free_memory(memory);
    }
    if (fn.fn != nullptr) {
        fn(device, memory, allocator);
    }
    if (private_resources) private_resources->free_memory(memory);
}

VKAPI_ATTR VkResult VKAPI_CALL vkBindBufferMemory(
    VkDevice device,
    VkBuffer buffer,
    VkDeviceMemory memory,
    VkDeviceSize memory_offset) {
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkBindBufferMemory>(device,"vkBindBufferMemory",private_resources);
    if(fn.forward_only()) { return fn(device, buffer, memory, memory_offset); }
    auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    const auto result = fn.fn != nullptr ? fn(device, buffer, memory, memory_offset) : VK_ERROR_INITIALIZATION_FAILED;
    if (result == VK_SUCCESS && LayerState::instance().is_primary_device(device) &&
        direct_iat_camera_upload_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().camera_binding_probe().on_bind_buffer_memory(buffer, memory, memory_offset);
    }
    if (private_resources && result == VK_SUCCESS) private_resources->bind_memory(buffer, memory, memory_offset);
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL vkMapMemory(
    VkDevice device,
    VkDeviceMemory memory,
    VkDeviceSize offset,
    VkDeviceSize size,
    VkMemoryMapFlags flags,
    void** mapped_data) {
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkMapMemory>(device,"vkMapMemory",private_resources);
    if(fn.forward_only()) { return fn(device, memory, offset, size, flags, mapped_data); }
    DVR_COST(Map);
    auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    const auto result = fn.fn != nullptr ? fn(device, memory, offset, size, flags, mapped_data) : VK_ERROR_MEMORY_MAP_FAILED;
    if (result == VK_SUCCESS && mapped_data != nullptr && LayerState::instance().is_primary_device(device) &&
        direct_iat_camera_upload_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().camera_binding_probe().on_map_memory(memory, offset, size, *mapped_data);
    }
    if (private_resources && result == VK_SUCCESS && mapped_data)
        private_resources->mapped(memory, offset, size, reinterpret_cast<uintptr_t>(*mapped_data), private_resource_lock);
    return result;
}

VKAPI_ATTR void VKAPI_CALL vkUnmapMemory(VkDevice device, VkDeviceMemory memory) {
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkUnmapMemory>(device,"vkUnmapMemory",private_resources);
    if(fn.forward_only()) { return fn(device, memory); }
    DVR_COST(Unmap);
    auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    if (LayerState::instance().is_primary_device(device) &&
        direct_iat_camera_upload_probe_enabled(LayerState::instance().config())) {
        // The pointer is valid only until the real Vulkan unmap call returns.
        LayerState::instance().camera_binding_probe().on_unmap_memory(memory);
    }
    if (fn.fn != nullptr) {
        if (private_resources) private_resources->before_unmap(memory,read_display_vertices,read_scene_color_constants,private_resource_lock);
        fn(device, memory);
    }
    if (private_resources) private_resources->unmapped(memory,private_resource_lock);
}

VKAPI_ATTR VkResult VKAPI_CALL vkFlushMappedMemoryRanges(
    VkDevice device,
    uint32_t memory_range_count,
    const VkMappedMemoryRange* memory_ranges) {
    const auto fn = next_device_proc_or_iat<PFN_vkFlushMappedMemoryRanges>(device, "vkFlushMappedMemoryRanges");
    if (LayerState::instance().is_primary_device(device) &&
        direct_iat_camera_upload_probe_enabled(LayerState::instance().config())) {
        // Keep explicit-flush diagnostics read-only. Stereo writes happen only
        // at the exact submitted command graph and are flushed separately.
        LayerState::instance().camera_binding_probe().on_flush_mapped_memory_ranges(memory_range_count, memory_ranges);
    }
    return fn != nullptr ? fn(device, memory_range_count, memory_ranges) : VK_ERROR_INITIALIZATION_FAILED;
}

VKAPI_ATTR VkResult VKAPI_CALL vkQueueSubmit(
    VkQueue queue,
    uint32_t submit_count,
    const VkSubmitInfo* submits,
    VkFence fence) {
    const auto queue_state = LayerState::instance().get_queue(queue);
    const auto device = queue_state != nullptr ? queue_state->device : LayerState::instance().primary_device();
    using Forward=detroitvr::PrivateQueueSubmitForward;
    if (Forward::active()) return Forward::downstream({queue,submit_count,submits,fence},
        device_proc<PFN_vkQueueSubmit>(device,"vkQueueSubmit"));
    DVR_ZONE("Detroit queue submit");
    DVR_RECORD(submit());
    const auto& submit_config=LayerState::instance().config();
    const bool original_only=submit_config.uses_stock_stereo() &&
        !private_camera_recording_tracking_enabled(submit_config);
    auto* private_resources = private_resource_observer(device);
    const auto original=private_resources ? recording_import<vkQueueSubmit>(device,"vkQueueSubmit") : nullptr;
    if (original) {
        private_resources->note_submit_import_forward();
        const auto& cfg=LayerState::instance().config();
        if (!observe_camera_imports(cfg)) {
            IatForwardScope forward(true);
            return original(queue,submit_count,submits,fence);
        }
    }
    // prepare_submission retires the prior journal under the lock. Pin its
    // immutable storage until unlock so destroying a large execution list
    // cannot block the next camera, draw recorder or presentation thread.
    std::shared_ptr<const detroitvr::PrivateCameraResources::Submission> retired_stock_submit;
    auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};
    detroitvr::flat_recorder::Scope hold(detroitvr::flat_recorder::Phase::SubmitLockHold,private_resources!=nullptr);
    if(private_resources && queue_state && !original && g_skinning_readback.only(device)) {
        const auto fn=device_proc<PFN_vkQueueSubmit>(device,"vkQueueSubmit");
        if(!fn) return VK_ERROR_INITIALIZATION_FAILED;
        const auto result=fn(queue,submit_count,submits,fence);
        static uint64_t diagnostic_submit{};
        g_skinning_readback.submitted(*private_resources,queue,std::span(submits,submit_count),result,++diagnostic_submit);
        return result;
    }
    bool submitted_world_camera{};
    detroitvr::PrivateCameraSubmit private_submit_waits;
    // An original-only recording cannot own a private semaphore or a
    // replacement command. The original resource and wait journal still runs.
    if (private_resources && !original_only) {
        const auto prepared=private_submit_waits.prepare(LayerState::instance().private_camera_recordings(),
            std::span(submits,submit_count));
        // Do not forward unprotected private work if allocating the private
        // submit headers fails. No application submit has happened yet.
        if (prepared!=VK_SUCCESS) return prepared;
        submits=private_submit_waits.data(submits);
    }
    if (queue_state != nullptr && LayerState::instance().is_primary_device(queue_state->device) &&
        direct_iat_camera_upload_probe_enabled(LayerState::instance().config())) {
        // Host-coherent final UBOs do not generate a flush callback. This is
        // the last CPU-side point before Detroit submits their draw commands.
        const auto& runtime_config = LayerState::instance().config();
        auto& camera = LayerState::instance().camera_binding_probe();
        const auto sequential_pose_needed =
            verified_sequential_stereo_enabled(runtime_config) &&
            camera.should_refresh_pose_for_render();
        if (sequential_pose_needed ||
            runtime_config.vulkan_native_same_frame_stereo) {
            if (auto* runtime = LayerState::instance().openxr_if_started()) runtime->refresh_stereo_pose_for_render();
        }
        const auto renderer_snapshot =
            verified_sequential_stereo_enabled(runtime_config)
            ? LayerState::instance().renderer_bridge_probe().active_view()
            : std::optional<detroitvr::RendererViewFingerprint>{};
        submitted_world_camera =
            camera.on_queue_submit(
                queue, submit_count, submits, renderer_snapshot);
        const auto flush = next_device_proc_or_iat<
            PFN_vkFlushMappedMemoryRanges>(
            device, "vkFlushMappedMemoryRanges");
        if (!camera.flush_camera_writes(device, flush)) {
            camera.restore_same_frame_camera();
            (void)camera.flush_camera_writes(device, flush);
            static std::atomic_bool flush_failed_logged{false};
            if (!flush_failed_logged.exchange(true)) {
                detroitvr::log::write(
                    detroitvr::log::Level::Warning,
                    "Detroit stereo camera write was restored because its mapped Vulkan allocation could not be flushed safely");
            }
        }
    }
    const auto fn = original ? device_proc<PFN_vkQueueSubmit>(device,"vkQueueSubmit") :
        next_device_proc_or_iat<PFN_vkQueueSubmit>(device, "vkQueueSubmit");
    if (!original && fn == nullptr) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    bool ui_capture_armed{};
    detroitvr::UiReadbackRequest ui_request{};
    if (fn && queue_state != nullptr &&
        LayerState::instance().is_primary_device(queue_state->device) &&
        scaleform_ui_tracking_enabled(
            LayerState::instance().config())) {
        const auto device_state =
            LayerState::instance().get_device(queue_state->device);
        if (device_state != nullptr) {
            GameVulkanCopyContext game_context{};
            game_context.physical_device = device_state->physical_device;
            game_context.device = queue_state->device;
            game_context.queue = queue;
            game_context.queue_family = queue_state->family;
            game_context.get_device_proc_addr =
                device_state->next_get_device_proc_addr;
            if (const auto instance_state =
                    LayerState::instance().get_instance(device_state->instance);
                instance_state != nullptr) {
                game_context.get_memory_properties =
                    reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
                        instance_state->next_get_instance_proc_addr(
                            device_state->instance,
                            "vkGetPhysicalDeviceMemoryProperties"));
            }
            ui_capture_armed =
                LayerState::instance().ui_overlay_probe().before_queue_submit(
                    game_context, fn, submit_count, submits, fence, ui_request);
        }
    }
    auto quantic_submission =
        detroitvr::VulkanQuanticOutputProbe::PreparedSubmission{};
    auto quantic_engine_stereo_coherent = false;
    if (queue_state != nullptr &&
        LayerState::instance().is_primary_device(queue_state->device) &&
        quantic_output_probe_enabled(LayerState::instance().config())) {
        quantic_engine_stereo_coherent = LayerState::instance()
            .quantic_coherent_stereo()
            .coherent();
        quantic_submission = LayerState::instance()
            .quantic_output_probe()
            .prepare_queue_submit(
                queue, submit_count, submits,
                quantic_engine_stereo_coherent);
    }
    if(original_only && private_resources) retired_stock_submit=private_resources->last_submission();
    auto private_submission = private_resources ? private_resources->prepare_submission(queue,
        queue_state ? queue_state->family : VK_QUEUE_FAMILY_IGNORED, std::span(submits, submit_count), fence,
        read_scene_color_constants,LayerState::instance().config().stock_eye_gpu_audit || LayerState::instance().scene_zone_tracing() ||
            LayerState::instance().config().uses_private_stereo()) : nullptr;
    if (private_submission && queue_state)
        LayerState::instance().snapshot_private_acquisitions(queue_state->device, *private_submission);
    const bool texture_probe=private_resources && queue_state && stock_texture_handoff_enabled();
    auto texture_handoff=texture_probe ? g_stock_texture_handoff.prepare(
        private_resources->stock_binary_sync_active() ? private_submission.get() : nullptr,
        queue,std::span(submits,submit_count),[&]() -> VkSemaphore {
            const auto create=device_proc<PFN_vkCreateSemaphore>(device,"vkCreateSemaphore");
            VkSemaphore semaphore{};
            const VkSemaphoreCreateInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            if(!create || create(device,&info,nullptr,&semaphore)!=VK_SUCCESS) return VK_NULL_HANDLE;
            private_resources->semaphore(semaphore,info);
            return semaphore;
        }) : detroitvr::StockTextureHandoff::Plan{};
    if(!texture_handoff.headers.empty()) {
        submits=texture_handoff.data(submits);
        texture_handoff.use_synchronization(*private_submission);
    }
    detroitvr::PrivateCameraPackedSubmit packed;
    const bool observe_upload_fences=queue_state && g_upload_fences.active(device);
    bool upload_device_submit{};
    auto submit_at_device=[&](PFN_vkQueueSubmit downstream) -> VkResult {
        if (private_submission && queue_state && !original_only) {
            auto& state=LayerState::instance();
            if(const auto eye=state.private_camera_live_stream().packed_eye(queue)) {
                if(auto request=state.select_private_packed_submit(*private_submission,*eye,read_scene_color_constants)) {
                    detroitvr::PrivateCameraPackedZone::SubmitCommands api;
                    const auto load=[&](auto& entry,const char* name) {
                        entry=device_proc<std::decay_t<decltype(entry)>>(device,name);
                    };
                    load(api.draw.pipeline,"vkCmdBindPipeline");
                    load(api.draw.descriptors,"vkCmdBindDescriptorSets");
                    load(api.draw.vertices,"vkCmdBindVertexBuffers");
                    load(api.draw.index,"vkCmdBindIndexBuffer");
                    load(api.draw.draw,"vkCmdDraw");
                    load(api.draw.indexed,"vkCmdDrawIndexed");
                    load(api.draw.indirect,"vkCmdDrawIndexedIndirect");
                    load(api.draw.raster.viewport,"vkCmdSetViewport");
                    load(api.draw.raster.scissor,"vkCmdSetScissor");
                    load(api.draw.raster.line_width,"vkCmdSetLineWidth");
                    load(api.draw.raster.depth_bias,"vkCmdSetDepthBias");
                    load(api.draw.raster.blend_constants,"vkCmdSetBlendConstants");
                    load(api.draw.raster.depth_bounds,"vkCmdSetDepthBounds");
                    load(api.draw.raster.stencil_compare,"vkCmdSetStencilCompareMask");
                    load(api.draw.raster.stencil_write,"vkCmdSetStencilWriteMask");
                    load(api.draw.raster.stencil_reference,"vkCmdSetStencilReference");
                    load(api.writer.begin,"vkCmdBeginRenderPass");
                    load(api.writer.execute,"vkCmdExecuteCommands");
                    load(api.writer.end,"vkCmdEndRenderPass");
                    load(api.writer.barrier,"vkCmdPipelineBarrier");
                    load(api.clear,"vkCmdClearColorImage");
                    api.reflection.pipeline=api.draw.pipeline;
                    api.reflection.descriptors=api.draw.descriptors;
                    api.reflection.draw=api.draw.draw;
                    api.reflection.begin=api.writer.begin;
                    api.reflection.end=api.writer.end;
                    api.reflection.barrier=api.writer.barrier;
                    api.reflection.raster=api.draw.raster;
                    api.reflection.vertices=api.draw.vertices;
                    load(api.reflection.dispatch,"vkCmdDispatch");
                    load(api.reflection.copy,"vkCmdCopyImage");
                    load(api.reflection.reset_query,"vkCmdResetQueryPool");
                    load(api.reflection.begin_query,"vkCmdBeginQuery");
                    load(api.reflection.end_query,"vkCmdEndQuery");
                    (void)packed.prepare(std::move(*request),*eye,*private_resources,*private_submission,
                        state.private_camera_recordings(),std::span(submits,submit_count),api,read_scene_color_constants);
                }
            }
            submits=packed.data(submits);
        }
        if(observe_upload_fences) {
            upload_device_submit=downstream!=nullptr;
            if(upload_device_submit && private_submission && !private_submission->submitted_depth_alpha.empty())
                private_submission->alpha_upload_completions=g_upload_fences.before_submit(device);
        }
        DVR_ZONE("Detroit downstream submit");
        if(original_only && private_submission && private_resources && queue_state &&
                detroitvr::stock_display_launch.load(std::memory_order_relaxed)==detroitvr::StockDisplayLaunch::Geometry) {
            if(auto dev=LayerState::instance().get_device(device))
                return detroitvr::StockGeometryLab::instance().forward(*dev,*private_resources,
                    read_scene_color_constants,*private_submission,submit_count,submits,fence,downstream);
        }
        return downstream(queue, submit_count, submits, fence);
    };
    const auto outcome=[&] {
        detroitvr::flat_recorder::Scope timing(detroitvr::flat_recorder::Phase::SubmitForward);
        IatForwardScope forward(original!=nullptr);
        return Forward::submit({queue,submit_count,submits,fence},original,fn,submit_at_device);
    }();
    const auto result=outcome.application;
    if(result==VK_SUCCESS && outcome.consistent && atlas::enabled() && submits)
        atlas::submitted(queue,{submits,submit_count});
    if(texture_probe) {
        const bool accepted=result==VK_SUCCESS && outcome.consistent;
        g_stock_texture_handoff.complete(texture_handoff,accepted);
        if(accepted && texture_handoff.release) {
            static unsigned signals{};
            if(signals++<256) {
                const auto& ticket=*texture_handoff.release;
                std::ostringstream line;
                line<<"Stock texture handoff signal: image="<<ticket.image.image<<':'<<ticket.image.image_generation
                    <<" seed_mips="<<ticket.seed_mips
                    <<" queue="<<queue<<" submit="<<(private_submission ? private_submission->sequence : 0)
                    <<" semaphore="<<ticket.signal;
                detroitvr::log::write(detroitvr::log::Level::Info,line.str());
            }
        }
        if(accepted && !texture_handoff.used.empty()) {
            static unsigned receipts{};
            if(receipts++<8) detroitvr::log::write(detroitvr::log::Level::Info,
                "Stock texture handoff probe submitted wait(s): "+std::to_string(texture_handoff.used.size()));
        }
    }
    if(private_resources && queue_state && outcome.consistent && !original && g_skinning_readback.active())
        g_skinning_readback.submitted(*private_resources,queue,std::span(submits,submit_count),result,
            private_submission ? private_submission->sequence : 0);
    if (private_resources) {
        if (!outcome.consistent) {
            private_submission.reset();
            static std::atomic_bool reported{false};
            if (!reported.exchange(true)) detroitvr::log::write(detroitvr::log::Level::Warning,
                "Private queue submit: downstream call or result differed from the application submit; discarding eye evidence");
        }
        packed.complete(outcome.execution,private_submission);
        if(observe_upload_fences && fence) {
            if(upload_device_submit && outcome.consistent && result==VK_SUCCESS && private_submission &&
                private_submission->recordings_current && !private_submission->replacement && texture_handoff.headers.empty())
                g_upload_fences.submitted(device,fence,queue,queue_state->family,private_submission->sequence);
            else g_upload_fences.forget(device,fence);
        }
        private_resources->complete_submission(std::move(private_submission), result);
    }
    if (queue_state && LayerState::instance().is_primary_device(queue_state->device) &&
        private_camera_recording_tracking_enabled(LayerState::instance().config())) {
        if (private_resources) {
            LayerState::instance().private_camera_recordings().submitted_original(
                queue, std::span(submits, submit_count), outcome.execution, *private_resources);
        } else for (uint32_t i = 0; i < submit_count; ++i) {
            LayerState::instance().private_camera_recordings().submitted(queue,
                std::span(submits[i].pCommandBuffers, submits[i].commandBufferCount), result);
        }
    }
    // The dependency observer can reject an active eye. Register the actual
    // submitted storage and its retirement marker before that can happen.
    if (private_resources) LayerState::instance().observe_private_image_dependencies();
    if (ui_capture_armed) {
        LayerState::instance().ui_overlay_probe().after_queue_submit(fn, result, ui_request);
    }
    if (queue_state != nullptr &&
        LayerState::instance().is_primary_device(queue_state->device)) {
        const auto& runtime_config = LayerState::instance().config();
        if (quantic_output_probe_enabled(runtime_config)) {
            LayerState::instance().quantic_output_probe()
                .complete_queue_submit(
                    std::move(quantic_submission), result,
                    quantic_engine_stereo_coherent &&
                        LayerState::instance()
                            .quantic_coherent_stereo()
                            .coherent());
        }
        if (native_same_frame_stereo_enabled(runtime_config) && !ui_capture_armed) {
            const auto wait_idle = next_device_proc_or_iat<PFN_vkQueueWaitIdle>(
                queue_state->device, "vkQueueWaitIdle");
            LayerState::instance().same_frame_stereo().record_submit(
                true, queue, fn, wait_idle, submit_count, submits, result, submitted_world_camera);
        }
    }
    return result;
}

VKAPI_ATTR void VKAPI_CALL vkCmdCopyBuffer(
    VkCommandBuffer command_buffer,
    VkBuffer source,
    VkBuffer destination,
    uint32_t region_count,
    const VkBufferCopy* regions) {
    const auto device = LayerState::instance().primary_device();
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkCmdCopyBuffer>(device,"vkCmdCopyBuffer",private_resources);
    if(fn.forward_only()) { return fn(command_buffer, source, destination, region_count, regions); }
    auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    if (fn.fn == nullptr) {
        return;
    }
    fn(command_buffer, source, destination, region_count, regions);
    VkDeviceSize start=0,bytes=VK_WHOLE_SIZE;
    if(private_resources && LayerState::instance().config().uses_stock_stereo() &&
        regions && region_count && region_count<=256) {
        // One conservative envelope keeps both the submit record and CPU
        // hazard ledger bounded without claiming unrelated arena prefixes.
        VkDeviceSize lo=VK_WHOLE_SIZE,hi=0;
        for(const auto& r:std::span(regions,region_count)) {
            if(!r.size || r.dstOffset>VK_WHOLE_SIZE-r.size) {hi=0;break;}
            lo=std::min(lo,r.dstOffset);hi=std::max(hi,r.dstOffset+r.size);
        }
        if(lo<hi) {start=lo;bytes=hi-lo;}
    }
    if (private_resources) private_resources->buffer_write(command_buffer, destination, start, bytes);
    if (direct_iat_camera_upload_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().camera_binding_probe().on_cmd_copy_buffer(source, destination, region_count, regions);
    }
    if (private_resources) private_resources->gpu_write(destination, start, bytes,command_buffer);
}

VKAPI_ATTR void VKAPI_CALL vkCmdPushConstants(
    VkCommandBuffer command_buffer,
    VkPipelineLayout layout,
    VkShaderStageFlags stage_flags,
    uint32_t offset,
    uint32_t size,
    const void* values) {
    const auto device = LayerState::instance().primary_device();
    const auto fn = next_device_proc_or_iat<PFN_vkCmdPushConstants>(device, "vkCmdPushConstants");
    if(mv::enabled()) mv::reject(command_buffer);
    if (fn == nullptr) {
        return;
    }
    fn(command_buffer, layout, stage_flags, offset, size, values);
    if (direct_iat_camera_upload_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().camera_binding_probe().on_cmd_push_constants(
            command_buffer, stage_flags, offset, size, values);
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdUpdateBuffer(
    VkCommandBuffer command_buffer,
    VkBuffer destination,
    VkDeviceSize destination_offset,
    VkDeviceSize data_size,
    const void* data) {
    const auto device = LayerState::instance().primary_device();
    auto* private_resources = private_resource_observer(device);
    const auto fn=recording_call<vkCmdUpdateBuffer>(device,"vkCmdUpdateBuffer",private_resources);
    if(fn.forward_only()) { return fn(command_buffer, destination, destination_offset, data_size, data); }
    auto private_resource_lock = private_resources ? private_resources->lock() : detroitvr::PrivateCameraResources::Lock{};

    if (fn.fn == nullptr) {
        return;
    }
    fn(command_buffer, destination, destination_offset, data_size, data);
    if (private_resources) private_resources->buffer_write(command_buffer, destination, destination_offset, data_size);
    if (direct_iat_camera_upload_probe_enabled(LayerState::instance().config())) {
        LayerState::instance().camera_binding_probe().on_cmd_update_buffer(
            command_buffer, destination, destination_offset, data_size, data);
    }
    if (private_resources) private_resources->gpu_write(destination, destination_offset, data_size,command_buffer);
}

VKAPI_ATTR VkResult VKAPI_CALL vkQueuePresentKHR(VkQueue queue, const VkPresentInfoKHR* present_info) {
    if(!g_iat_forward_depth) DVR_MARK("Detroit present");
    detroitvr::flat_recorder::Scope present_timer(detroitvr::flat_recorder::Phase::Present,g_iat_forward_depth==0);
    std::optional<detroitvr::PrivateNativeRouteEvidence::Prediction> private_prediction;
    const auto queue_state = LayerState::instance().get_queue(queue);
    const auto device_state = queue_state != nullptr ? LayerState::instance().get_device(queue_state->device) : nullptr;
    if (g_iat_forward_depth != 0) {
        const auto device = queue_state != nullptr ? queue_state->device : LayerState::instance().primary_device();
        const auto dispatch = required_device_dispatch<PFN_vkQueuePresentKHR>(device, "vkQueuePresentKHR");
        return dispatch.function != nullptr
            ? dispatch.function(queue, present_info)
            : VK_ERROR_INITIALIZATION_FAILED;
    }
    DVR_ZONE("Detroit queue present");
    DVR_RECORD(present());
    const bool is_primary_device = queue_state != nullptr && LayerState::instance().is_primary_device(queue_state->device);
    if(is_primary_device && stock_texture_handoff_enabled()) {
        auto guard=LayerState::instance().private_camera_resources().lock();
        g_stock_texture_handoff.unrelated_queue_operation(queue);
        static uint64_t presentations{};
        if(++presentations==1 || presentations%600==0) {
            const auto c=g_stock_texture_handoff.counters();
            std::ostringstream line;
            line<<"Stock texture handoff diagnostics: submits="<<c.submits<<" unknown="<<c.unknown
                <<" nonindependent="<<c.nonindependent<<" seed_matches="<<c.seed_matches
                <<" seed_blocked="<<c.seed_blocked<<" release_matches="<<c.release_matches
                <<" release_blocked="<<c.release_blocked<<" missing_seed="<<c.missing_seed
                <<" signals="<<c.signals_planned<<" waits="<<c.waits_planned<<" accepted_waits="<<c.accepted_waits
                <<" failed="<<c.failed<<" poisoned="<<c.poisoned
                <<" sync_active="<<LayerState::instance().private_camera_resources().stock_binary_sync_active();
            detroitvr::log::write(detroitvr::log::Level::Info,line.str());
        }
    }
    if(is_primary_device && g_skinning_readback.active()) {
        auto guard=LayerState::instance().private_camera_resources().lock();
        g_skinning_readback.present();
    }
    const auto private_ticket=is_primary_device && LayerState::instance().config().render_mode=="afr" ?
        LayerState::instance().begin_private_native_present() : 0;
    if (auto* resources = queue_state ? private_resource_observer(queue_state->device) : nullptr;
        resources && present_info && present_info->pWaitSemaphores) {
        auto lock = resources->lock();
        for (uint32_t i{}; i < present_info->waitSemaphoreCount; ++i)
            resources->forget_semaphore(present_info->pWaitSemaphores[i],true);
    }
    if (is_primary_device) LayerState::instance().cancel_rejected_private_camera_frame();
    const VkPresentInfoKHR* effective_present_info = present_info;
    VkPresentInfoKHR copied_present_info{};
    VkSemaphore copied_ready_semaphore{};
    detroitvr::StereoRuntime::StockCopySubmission stock_copy;
    std::optional<detroitvr::StockAfrCamera::Target> stock_panel_target;
    bool request_openxr_startup{};
    bool scene_copy_submitted{};
    bool scene_copy_requested{};
    VkExtent2D scene_copy_extent{};
    VkFormat scene_copy_format{VK_FORMAT_UNDEFINED};
    VkImage scene_copy_source_image{};
    bool scene_copy_target_valid{};
    std::optional<detroitvr::CameraSwapchainAcquisition> stock_probe_acquisition;
    if (is_primary_device && present_info != nullptr && present_info->swapchainCount > 0 &&
        present_info->pSwapchains != nullptr && present_info->pImageIndices != nullptr) {
        LayerState::instance().apply_quantic_coherent_stereo();
        LayerState::instance().apply_engine_vr_mode();
        LayerState::instance().apply_camera_system_probe();
        LayerState::instance().apply_renderer_bridge_probe();
        LayerState::instance().apply_synchronized_sequential_stereo();
        LayerState::instance().apply_vulkan_camera_binding_probe();
        LayerState::instance().apply_ui_overlay_probe();
        const auto& runtime_config = LayerState::instance().config();
        if (LayerState::instance().config().verbose_logging) {
            static std::atomic_bool direct_present_logged{false};
            if (!direct_present_logged.exchange(true)) {
                detroitvr::log::write(detroitvr::log::Level::Info,
                    "Observed first direct Vulkan present through the Detroit IAT bridge");
            }
        }
        const auto tracked = LayerState::instance().get_swapchain(present_info->pSwapchains[0]);
        // Acquisition order is not presentation order. The explicit present
        // index identifies the image synchronized by pWaitSemaphores.
        const auto present_index = present_info->pImageIndices[0];
        const auto presented_image = tracked ? detroitvr::camera_present_image(tracked->images, present_index) : VK_NULL_HANDLE;
        const auto acquired = tracked ? tracked->camera_identity.lookup(present_index) : std::nullopt;
        if(runtime_config.stock_eye_probe!="off" && present_info->swapchainCount==1 && !present_info->pNext &&
            acquired && acquired->image==presented_image) stock_probe_acquisition=acquired;
        const bool stock_path=runtime_config.uses_stock_stereo();
        const bool exact_present=present_info->swapchainCount==1 && !present_info->pNext;
        std::optional<detroitvr::StockAfrCamera::Ready> stock_frame;
        std::optional<detroitvr::StockAfrCamera::Target> stock_target;
        if(stock_path && tracked && (tracked->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) &&
            exact_present && acquired && acquired->image==presented_image) {
            const detroitvr::StockAfrCamera::Target target{queue,present_info->pSwapchains[0],
                acquired->swapchain_generation,acquired->acquire_sequence,
                tracked->extent.width,tracked->extent.height,static_cast<uint32_t>(tracked->format)};
            stock_target=target;
        }
        const std::span<const VkSemaphore> private_present_waits=present_info->pWaitSemaphores && present_info->waitSemaphoreCount<=16
            ? std::span(present_info->pWaitSemaphores,present_info->waitSemaphoreCount) : std::span<const VkSemaphore>{};
        const auto private_source=runtime_config.private_camera_resource_tracking && acquired && presented_image
            ? LayerState::instance().observe_private_display_present(queue,
                {present_info->pSwapchains[0],acquired->swapchain_generation,acquired->acquire_sequence,presented_image,present_index},
                present_info->swapchainCount==1 && !present_info->pNext ? private_present_waits : std::span<const VkSemaphore>{},
                runtime_config.uses_private_stereo(),exact_present,private_prediction,
                stock_target,stock_frame) : std::nullopt;
        if(runtime_config.private_camera_resource_tracking && (!acquired || !presented_image))
            LayerState::instance().private_camera_resources().finish_draw_window(queue,nullptr);
        if(runtime_config.uses_private_stereo())
            LayerState::instance().cancel_rejected_private_camera_frame();
        const auto private_frame = presented_image && !runtime_config.uses_stock_stereo() ? LayerState::instance().private_camera_recordings().take_present_frame(
            queue, reinterpret_cast<uintptr_t>(present_info->pSwapchains[0]), acquired ? acquired->swapchain_generation : 0,
            acquired ? acquired->acquire_sequence : 0, reinterpret_cast<uintptr_t>(presented_image), present_index) :
            detroitvr::PrivateCameraRecordingOwner::PresentFrame{};
        const bool private_associated = private_frame.status != detroitvr::PrivateCameraRecordingOwner::PresentStatus::Unrelated;
        const bool private_requested = runtime_config.uses_private_stereo();
        const bool private_path = private_associated || private_requested;
        if (quantic_output_probe_enabled(runtime_config)) {
            LayerState::instance().quantic_output_probe().on_present(
                tracked != nullptr ? tracked->extent : VkExtent2D{},
                LayerState::instance()
                    .quantic_coherent_stereo()
                    .coherent());
        }
        if (direct_iat_attachment_probe_enabled(runtime_config) && tracked != nullptr) {
            LayerState::instance().depth_probe().on_direct_present_images(tracked->images);
        }
        if (dispatch_depth_probe_enabled(runtime_config) || direct_iat_renderpass_probe_enabled(runtime_config) ||
            direct_iat_attachment_probe_enabled(runtime_config)) {
            LayerState::instance().depth_probe().on_present();
        }
        if (direct_iat_camera_binding_probe_enabled(runtime_config)) {
            LayerState::instance().camera_binding_probe().on_present();
        }
        request_openxr_startup = runtime_config.enabled && runtime_config.uses_openxr() &&
            runtime_config.needs_openxr_presentation();
        if (request_openxr_startup) {
            bool submitted{};
            {
                if (auto* runtime = LayerState::instance().openxr_if_started()) {
                    OpenVRRuntimeCallScope runtime_call{};
                    auto& openxr = *runtime;
                    LayerState::instance().apply_openxr_live_controls();
                    if (runtime_config.openxr_ui_quad && !stock_path) {
                        if (auto overlay =
                                LayerState::instance().ui_overlay_probe()
                                    .consume_present_overlay(present_info->swapchainCount==1 ? present_info->pSwapchains[0] : VK_NULL_HANDLE,
                                        acquired ? acquired->swapchain_generation : 0);
                            overlay.has_value()) {
                            if (overlay->rgba.empty()) {
                                openxr.clear_ui_overlay(overlay->capture_sequence);
                            } else {
                                openxr.update_ui_overlay(
                                    overlay->width,
                                    overlay->height,
                                    std::move(overlay->rgba), overlay->capture_sequence,overlay->composed_menu);
                            }
                        }
                    }
                    if (runtime_config.openxr_scene_copy && tracked != nullptr && device_state != nullptr &&
                        presented_image != VK_NULL_HANDLE) {
                        GameVulkanCopyContext game_context{};
                        game_context.physical_device = device_state->physical_device;
                        game_context.device = queue_state->device;
                        game_context.gpu_access=device_state->gpu_access;
                        game_context.queue = queue;
                        game_context.queue_family = queue_state->family;
                        game_context.get_device_proc_addr = device_state->next_get_device_proc_addr;
                        if (const auto instance_state = LayerState::instance().get_instance(device_state->instance);
                            instance_state != nullptr) {
#ifdef DETROITVR_PROFILE
                            game_context.instance=device_state->instance;
                            game_context.get_instance_proc_addr=instance_state->next_get_instance_proc_addr;
#endif
                            game_context.get_memory_properties = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
                                instance_state->next_get_instance_proc_addr(
                                    device_state->instance, "vkGetPhysicalDeviceMemoryProperties"));
                        }
                        const auto source_image = presented_image;
                        const auto use_quantic_native_stereo =
                            quantic_native_stereo_enabled(runtime_config);
                        const auto use_same_frame_stereo =
                            native_same_frame_stereo_enabled(runtime_config) &&
                            !use_quantic_native_stereo;
                        const auto use_renderer_snapshot_stereo =
                            runtime_config.renderer_snapshot_sequential_stereo &&
                            !use_same_frame_stereo &&
                            !use_quantic_native_stereo;
                        const auto use_vulkan_camera_stereo =
                            verified_sequential_stereo_enabled(runtime_config) &&
                            !use_same_frame_stereo && !use_renderer_snapshot_stereo &&
                            !use_quantic_native_stereo;
                        const auto use_legacy_sequential_stereo = runtime_config.synchronized_sequential_stereo &&
                            !use_vulkan_camera_stereo && !use_renderer_snapshot_stereo &&
                            !use_same_frame_stereo && !use_quantic_native_stereo;
                        const auto use_sequential_stereo =
                            use_renderer_snapshot_stereo ||
                            use_vulkan_camera_stereo ||
                            use_legacy_sequential_stereo;
                        if (use_vulkan_camera_stereo) {
                            openxr.set_mono_fallback_safe_area(
                                !LayerState::instance()
                                     .camera_binding_probe()
                                     .world_rendering_observed());
                        }
                        const auto rendered_eye = use_renderer_snapshot_stereo
                            ? LayerState::instance().renderer_bridge_probe().rendered_eye_pending()
                            : use_vulkan_camera_stereo
                            ? LayerState::instance().camera_binding_probe().rendered_eye_pending()
                            : use_legacy_sequential_stereo
                                ? LayerState::instance().synchronized_sequential_stereo().rendered_eye_pending()
                                : std::nullopt;
                        const bool sequential_capture_attempted = rendered_eye.has_value();
                        if (!private_path && !stock_path) openxr.discard_private_camera_frames();
                        const bool mirror_left=stock_path && runtime_config.stock_spectator_left && stock_target &&
                            (tracked->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT);
                        detroitvr::StereoRuntime& display_runtime=openxr;
                        if(stock_path && stock_frame && stock_frame->receipt.stock_scene())
                            stock_copy=display_runtime.queue_stock_eye_copy(game_context,source_image,
                                static_cast<uint32_t>(private_present_waits.size()),private_present_waits.data(),
                                stock_frame->receipt,mirror_left);
                        if(stock_path && stock_target &&
                            stock_copy.result==detroitvr::PrivateSceneCaptureResult::RejectedBeforeSubmit) {
                            auto& camera=LayerState::instance().stock_afr_camera();
                            if(stock_frame) {
                                camera.missed_eye(*stock_frame);
                                display_runtime.abandon_private_camera_frame(stock_frame->receipt.pose,stock_frame->receipt.engine_frame,
                                    true,stock_frame->right_image_conflict);
                            }
                            const detroitvr::StereoRuntime::StockDisplayImage display{
                                stock_target->swapchain,stock_target->generation,stock_target->acquisition,
                                present_index,source_image,tracked->extent,tracked->format};
                            const auto recovery=camera.panel_for(*stock_target);
                            // A clean WSI image can clear the native drain without
                            // replacing a world projection with a flat panel.
                            const bool hold_world=recovery.value_or(false) && display_runtime.hold_stock_world();
                            if(hold_world) stock_panel_target=stock_target;
                            // Do not switch the monitor from the XR left lens to
                            // Detroit's authored camera on normal AFR gaps. Real
                            // panels, camera cuts and a required drain still win.
                            uint64_t recovery_cut{};
                            if(mirror_left && (!recovery || *recovery)) {
                                bool draining{};
                                const auto right=stock_frame && stock_frame->receipt.eye==1 ?
                                    stock_frame->receipt.pair : 0;
                                const auto dropped_left=stock_frame && !recovery && !stock_frame->receipt.eye &&
                                    stock_frame->receipt.stock_shared_pose && stock_frame->receipt.stock_scene() ?
                                    stock_frame->receipt.pair : 0;
                                // A single-frame lease can expire before it acquires a
                                // receipt. It is still a world gap, not a panel or a
                                // missing right eye. Only the monitor may hold the
                                // preceding image, subject to the same cut/WSI chain.
                                const bool atlas_gap=detroitvr::stock_single_source() && (!recovery || hold_world);
                                const auto cut=right || dropped_left ? stock_frame->receipt.camera_cut :
                                    (!stock_frame || atlas_gap) ? camera.spectator_cut(*stock_target,&draining) : 0;
                                // On Native, recovery must read the clean game image before
                                // restoring the desktop. Never consume its wait with a hold.
                                const bool native=detroitvr::single_display(detroitvr::stock_display_launch.load());
                                if((draining || native) && recovery && !hold_world) recovery_cut=cut;
                                else if(cut) stock_copy=display_runtime.queue_stock_spectator(game_context,display,
                                    static_cast<uint32_t>(private_present_waits.size()),private_present_waits.data(),cut,right,
                                    atlas_gap || dropped_left || (!stock_frame && !draining && !recovery),dropped_left);
                                if(atlas_gap && stock_frame && stock_frame->monitor.rejected_acquire) {
                                    static std::atomic_uint32_t reports{};
                                    if(reports.fetch_add(1,std::memory_order_relaxed)<16) {
                                        std::ostringstream line;
                                        line<<"Desktop late-frame hold: queued="<<bool(stock_copy.present_status)
                                            <<" acquisition="<<display.acquisition<<" shot="<<cut
                                            <<" current="<<stock_frame->monitor.current_cut;
                                        detroitvr::log::write(detroitvr::log::Level::Info,line.str());
                                    }
                                }
                            }
                            if(recovery && !hold_world &&
                                stock_copy.result==detroitvr::PrivateSceneCaptureResult::RejectedBeforeSubmit) {
                                stock_copy=display_runtime.queue_stock_panel_copy(game_context,display,
                                    static_cast<uint32_t>(private_present_waits.size()),private_present_waits.data(),*recovery,recovery_cut);
                                if(stock_copy.present_status) stock_panel_target=stock_target;
                            }
                        }
                        scene_copy_submitted = stock_path ? stock_copy.result==detroitvr::PrivateSceneCaptureResult::Captured :
                            ((!private_path ||
                            (private_frame.status == detroitvr::PrivateCameraRecordingOwner::PresentStatus::Ready &&
                             private_source && private_source->matches(private_frame.receipt))) &&
                            openxr.prepare_scene_copy(game_context, tracked->extent, tracked->format));
                        bool same_frame_pair_ready{};
                        if (stock_path || private_path) {
                            if (!private_requested && !scene_copy_submitted &&
                                private_frame.status==detroitvr::PrivateCameraRecordingOwner::PresentStatus::Ready)
                                openxr.abandon_private_camera_frame(private_frame.receipt.pose,private_frame.receipt.engine_frame);
                            const auto outcome = stock_path
                                ? [&]() -> detroitvr::PrivateCameraPresentOutcome {
                                        if(stock_copy.result==detroitvr::PrivateSceneCaptureResult::SubmissionUncertain)
                                            return {detroitvr::PrivatePresentWaits::SubmissionUncertain,false};
                                        if(scene_copy_submitted) return {detroitvr::PrivatePresentWaits::Consumed,false};
                                        return {detroitvr::PrivatePresentWaits::Untouched,false};
                                    }()
                                : private_requested
                                ? LayerState::instance().stereo_frames().present(openxr,
                                    private_frame, source_image, private_present_waits, scene_copy_submitted)
                                : detroitvr::present_private_camera_frame(openxr,
                                    scene_copy_submitted ? &private_frame.receipt : nullptr, source_image, private_present_waits);
                            if (private_frame.status==detroitvr::PrivateCameraRecordingOwner::PresentStatus::Ready &&
                                outcome.waits!=detroitvr::PrivatePresentWaits::Consumed) {
                                LayerState::instance().cancel_private_native_history(private_frame.receipt);
                            }
                            if (outcome.waits == detroitvr::PrivatePresentWaits::SubmissionUncertain) {
                                // The bridge cannot safely forward or retry a
                                // possibly consumed binary semaphore. Fail the
                                // intercepted operation, not fabricate success.
                                detroitvr::log::write(detroitvr::log::Level::Error,
                                    "Private camera copy submission is uncertain; refusing to reuse Detroit's present waits");
                                if (present_info->pResults) std::fill_n(present_info->pResults,
                                    present_info->swapchainCount, VK_ERROR_UNKNOWN);
                                return VK_ERROR_UNKNOWN;
                            }
                            if (outcome.waits == detroitvr::PrivatePresentWaits::Consumed) {
                                copied_present_info = *present_info;
                                copied_present_info.waitSemaphoreCount = stock_path ? 1u : 0u;
                                copied_present_info.pWaitSemaphores = stock_path ? &stock_copy.present_ready : nullptr;
                                effective_present_info = &copied_present_info;
                            }
                            submitted = outcome.hmd_submitted;
                            if (private_requested) {
                                const auto state = LayerState::instance().stereo_frames().status();
                                static std::atomic<int> last_blocker{-1};
                                if (last_blocker.exchange(static_cast<int>(state.blocker)) != static_cast<int>(state.blocker)) {
                                    std::ostringstream message;
                                    message << "Stereo request=" << detroitvr::StereoFrameCoordinator::name(state.requested)
                                        << " blocker=" << detroitvr::StereoFrameCoordinator::name(state.blocker)
                                        << " projection_submitted=" << state.projection_submitted
                                        << " mono_fallback=disabled";
                                    detroitvr::log::write(detroitvr::log::Level::Info, message.str());
                                }
                            }
                        } else if (scene_copy_submitted && use_same_frame_stereo) {
                            auto& camera = LayerState::instance().camera_binding_probe();
                            auto& replay = LayerState::instance().same_frame_stereo();
                            const auto flush_camera =
                                next_device_proc_or_iat<
                                    PFN_vkFlushMappedMemoryRanges>(
                                    queue_state->device,
                                    "vkFlushMappedMemoryRanges");
                            // The first copy consumes Detroit's present waits
                            // but deliberately does not signal the replacement
                            // present semaphore yet. Only the completed second
                            // eye (or the mono fallback below) signals it once.
                            const auto left_ready =
                                camera.prepare_same_frame_eye(0) &&
                                camera.flush_camera_writes(
                                    queue_state->device, flush_camera) &&
                                openxr.capture_scene_from_game_for_eye(
                                    source_image,
                                    present_info->waitSemaphoreCount,
                                    present_info->pWaitSemaphores,
                                    0,
                                    false);
                            const auto right_ready =
                                left_ready &&
                                camera.prepare_same_frame_eye(1) &&
                                camera.flush_camera_writes(
                                    queue_state->device, flush_camera) &&
                                replay.replay(queue) &&
                                openxr.capture_scene_from_game_for_eye(
                                    source_image, 0, nullptr, 1, false);
                            camera.restore_same_frame_camera();
                            (void)camera.flush_camera_writes(
                                queue_state->device, flush_camera);
                            replay.finish_frame();
                            same_frame_pair_ready = right_ready;
                            if (!same_frame_pair_ready) {
                                // If the left readback consumed Detroit's
                                // binary present wait, issue a final guarded
                                // copy with no wait to produce exactly one
                                // replacement signal and preserve presentation.
                                scene_copy_submitted = left_ready
                                    ? openxr.capture_scene_from_game(
                                        source_image, 0, nullptr, false)
                                    : openxr.capture_scene_from_game(
                                        source_image,
                                        present_info->waitSemaphoreCount,
                                        present_info->pWaitSemaphores,
                                        false);
                            }
                        } else if (scene_copy_submitted) {
                            scene_copy_submitted = rendered_eye.has_value()
                                ? openxr.capture_scene_from_game_for_eye(
                                    source_image,
                                    present_info->waitSemaphoreCount,
                                    present_info->pWaitSemaphores,
                                    *rendered_eye)
                                : openxr.capture_scene_from_game(
                                    source_image,
                                    present_info->waitSemaphoreCount,
                                    present_info->pWaitSemaphores);
                            if (scene_copy_submitted && rendered_eye.has_value()) {
                                if (use_renderer_snapshot_stereo) {
                                    LayerState::instance().renderer_bridge_probe().confirm_eye_captured(*rendered_eye);
                                } else if (use_vulkan_camera_stereo) {
                                    LayerState::instance().camera_binding_probe().confirm_eye_captured(*rendered_eye);
                                } else {
                                    LayerState::instance().synchronized_sequential_stereo().confirm_eye_captured(*rendered_eye);
                                }
                            }
                        }
                        if (!stock_path && !private_associated && use_sequential_stereo && sequential_capture_attempted) {
                            static std::atomic_uint32_t capture_log_budget{0};
                            const auto log_index = capture_log_budget.fetch_add(1, std::memory_order_relaxed);
                            if (log_index < 4) {
                                std::ostringstream stream;
                                stream << (use_renderer_snapshot_stereo
                                               ? "Detroit renderer-snapshot sequential frame "
                                               : use_vulkan_camera_stereo
                                                   ? "Detroit Vulkan-camera sequential frame "
                                                   : "Detroit renderer-source sequential frame ")
                                       << (scene_copy_submitted ? "captured" : "dropped")
                                       << " eye=" << *rendered_eye;
                                detroitvr::log::write(
                                    scene_copy_submitted ? detroitvr::log::Level::Info : detroitvr::log::Level::Warning,
                                    stream.str());
                            }
                        }
                        if (!stock_path && !private_path) copied_ready_semaphore = openxr.scene_copy_ready_semaphore();
                        if (!stock_path && !private_path && scene_copy_submitted &&
                            (use_same_frame_stereo ||
                                copied_ready_semaphore != VK_NULL_HANDLE)) {
                            copied_present_info = *present_info;
                            if (use_same_frame_stereo) {
                                // Both readbacks and every replay batch wait
                                // for their queues to become idle, so the
                                // original present waits have already been
                                // consumed and no binary semaphore is reused.
                                copied_present_info.waitSemaphoreCount = 0;
                                copied_present_info.pWaitSemaphores = nullptr;
                            } else {
                                copied_present_info.waitSemaphoreCount = 1;
                                copied_present_info.pWaitSemaphores =
                                    &copied_ready_semaphore;
                            }
                            effective_present_info = &copied_present_info;
                            submitted = (use_sequential_stereo || same_frame_pair_ready)
                                ? openxr.submit_captured_sequential_scene()
                                : openxr.submit_captured_scene();
                            if (submitted) {
                                LayerState::instance().apply_openxr_head_tracking();
                            }
                            static std::atomic_bool copy_logged{false};
                            if (!copy_logged.exchange(true)) {
                                detroitvr::log::write(
                                    detroitvr::log::Level::Info,
                                    "OpenXR scene-copy staging consumed Detroit's present wait and preserved desktop presentation through its replacement semaphore");
                            }
                        }
                    } else if (!private_requested && !stock_path) {
                        submitted = openxr.submit_smoke();
                    }
                }
            }
            static std::atomic_bool openxr_smoke_logged{false};
            if (submitted && !openxr_smoke_logged.exchange(true)) {
                detroitvr::log::write(
                    detroitvr::log::Level::Info,
                    runtime_config.openxr_scene_copy
                        ? "OpenXR WMR scene presentation is active; Detroit desktop presentation remains unchanged"
                        : "OpenXR WMR smoke presentation is active; Detroit desktop presentation remains unchanged");
            }
        } else if (!private_requested && tracked != nullptr && device_state != nullptr && runtime_config.monoscopic_preview &&
            presented_image != VK_NULL_HANDLE) {
            scene_copy_extent = tracked->extent;
            scene_copy_format = tracked->format;
            scene_copy_target_valid = true;
            auto& openvr = LayerState::instance().openvr();
            const auto& config = LayerState::instance().config();
            if (config.external_scene_copy) {
                scene_copy_requested = true;
                scene_copy_source_image = presented_image;
                GameVulkanCopyContext game_context{};
                game_context.physical_device = device_state->physical_device;
                game_context.device = queue_state->device;
                game_context.queue = queue;
                game_context.queue_family = queue_state->family;
                game_context.get_device_proc_addr = device_state->next_get_device_proc_addr;
                if (const auto instance_state = LayerState::instance().get_instance(device_state->instance); instance_state != nullptr) {
                    game_context.get_memory_properties = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
                        instance_state->next_get_instance_proc_addr(device_state->instance, "vkGetPhysicalDeviceMemoryProperties"));
                }
                {
                    // The OpenVR bridge is auxiliary; it may create Vulkan
                    // objects, but must never become Detroit's tracked device.
                    OpenVRRuntimeCallScope openvr_call{};
                    if (LayerState::instance().ensure_openvr() &&
                        openvr.prepare_scene_copy(game_context, tracked->extent, tracked->format, config.openvr_output_device_uuid)) {
                        scene_copy_submitted = openvr.copy_scene_from_game(
                            scene_copy_source_image,
                            present_info->waitSemaphoreCount,
                            present_info->pWaitSemaphores);
                    }
                }
                copied_ready_semaphore = openvr.scene_copy_ready_semaphore();
                if (scene_copy_submitted && copied_ready_semaphore != VK_NULL_HANDLE) {
                    copied_present_info = *present_info;
                    copied_present_info.waitSemaphoreCount = 1;
                    copied_present_info.pWaitSemaphores = &copied_ready_semaphore;
                    effective_present_info = &copied_present_info;
                    static std::atomic_bool copy_logged{false};
                    if (!copy_logged.exchange(true)) {
                        detroitvr::log::write(detroitvr::log::Level::Info,
                            "Detroit scene-copy bridge is replacing desktop-present waits with its copied-scene semaphore");
                    }
                }
            } else {
                bool submitted{};
                {
                    OpenVRRuntimeCallScope openvr_call{};
                    if (LayerState::instance().ensure_openvr()) {
                        submitted = openvr.submit_owned_vulkan_smoke(
                            tracked->extent,
                            tracked->format,
                            config.openvr_output_device_uuid);
                    }
                }
                static std::atomic_bool preview_logged{false};
                if (submitted && !preview_logged.exchange(true)) {
                    detroitvr::log::write(detroitvr::log::Level::Info,
                        "OpenVR-owned Vulkan smoke test is submitting to both eyes; Detroit desktop presentation remains active");
                }
            }
        }
        if (tracked != nullptr && LayerState::instance().config().verbose_logging) {
            static std::atomic_bool logged{false};
            if (!logged.exchange(true)) {
                detroitvr::log::write(detroitvr::log::Level::Info, "Observed first Vulkan present. Presentation redirection remains disabled until the native camera path is verified.");
            }
        }
    }
    const auto device = queue_state != nullptr ? queue_state->device : LayerState::instance().primary_device();
    const auto dispatch = required_device_dispatch<PFN_vkQueuePresentKHR>(device, "vkQueuePresentKHR");
    if (present_info && present_info->pSwapchains && present_info->pImageIndices) {
        for (uint32_t i{}; i < present_info->swapchainCount; ++i)
            LayerState::instance().begin_swapchain_present(present_info->pSwapchains[i], present_info->pImageIndices[i]);
    }
    IatForwardScope forward_scope{dispatch.forward_to_iat};
    detroitvr::flat_recorder::Scope forward_timer(detroitvr::flat_recorder::Phase::ForwardPresent);
    const auto result = [&] {
        DVR_ZONE("Detroit downstream present");
        return dispatch.function != nullptr ? dispatch.function(queue, effective_present_info)
            : VK_ERROR_INITIALIZATION_FAILED;
    }();
    forward_timer.stop();
    if(stock_copy.present_status || stock_panel_target) {
        const auto status=(result==VK_SUCCESS || result==VK_SUBOPTIMAL_KHR) &&
            present_info->pResults ? present_info->pResults[0] : result;
        if(stock_copy.present_status) stock_copy.presented(status);
        if(stock_panel_target && (status==VK_SUCCESS || status==VK_SUBOPTIMAL_KHR))
            LayerState::instance().stock_afr_camera().panel_presented(*stock_panel_target);
    }
    if(stock_probe_acquisition)
        LayerState::instance().note_stock_probe_present(*stock_probe_acquisition,present_info->pSwapchains[0],
            present_info->waitSemaphoreCount,
            result==VK_SUCCESS && present_info->pResults ? present_info->pResults[0] : result);
    if(private_ticket)
        LayerState::instance().finish_private_native_present(private_ticket,std::move(private_prediction),
            result==VK_SUCCESS && present_info && present_info->pResults && present_info->swapchainCount==1 ?
                present_info->pResults[0] : result);
    if(is_primary_device && (result==VK_SUCCESS || result==VK_SUBOPTIMAL_KHR))
        LayerState::instance().note_scene_zone_present();
    else if(is_primary_device && private_resource_observer(device))
        LayerState::instance().private_camera_resources().finish_draw_window(queue,nullptr);
    if (is_primary_device) {
        auto& camera = LayerState::instance().camera_binding_probe();
        camera.restore_same_frame_camera();
        const auto flush = next_device_proc_or_iat<
            PFN_vkFlushMappedMemoryRanges>(
            device, "vkFlushMappedMemoryRanges");
        (void)camera.flush_camera_writes(device, flush);
        LayerState::instance().same_frame_stereo().finish_frame();
        camera.finish_frame();
    }
    if (scene_copy_requested) {
        auto& openvr = LayerState::instance().openvr();
        bool submitted{};
        bool copied_scene_submitted{};
        bool copy_ready{};
        if (scene_copy_submitted) {
            copy_ready = openvr.wait_for_scene_copy();
        }
        if (scene_copy_submitted && copy_ready) {
            OpenVRRuntimeCallScope openvr_call{};
            copied_scene_submitted = openvr.submit_copied_scene();
            submitted = copied_scene_submitted;
        }
        if (!submitted && scene_copy_target_valid) {
            bool direct_scene_ready = result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR;
            if (direct_scene_ready && device_state != nullptr) {
                const auto queue_wait_idle = device_proc<PFN_vkQueueWaitIdle>(queue_state->device, "vkQueueWaitIdle");
                direct_scene_ready = queue_wait_idle != nullptr && queue_wait_idle(queue) == VK_SUCCESS;
            }
            if (direct_scene_ready) {
                OpenVRRuntimeCallScope openvr_call{};
                if (LayerState::instance().ensure_openvr()) {
                    submitted = openvr.submit_monoscopic_preview(
                        scene_copy_source_image,
                        scene_copy_extent,
                        scene_copy_format);
                }
                static std::atomic_bool direct_scene_logged{false};
                if (submitted && !direct_scene_logged.exchange(true)) {
                    detroitvr::log::write(detroitvr::log::Level::Info,
                        "Detroit's finished game-owned swapchain image is submitting directly to OpenVR; both eyes are intentionally monoscopic");
                }
            }
        }
        if (!submitted && scene_copy_target_valid) {
            OpenVRRuntimeCallScope openvr_call{};
            submitted = LayerState::instance().ensure_openvr() && openvr.submit_owned_vulkan_smoke(
                scene_copy_extent,
                scene_copy_format,
                LayerState::instance().config().openvr_output_device_uuid);
            static std::atomic_bool submit_fallback_logged{false};
            if (submitted && !submit_fallback_logged.exchange(true)) {
                detroitvr::log::write(detroitvr::log::Level::Warning,
                    "Detroit scene delivery failed; continuing with the known-good OpenVR smoke image");
            }
        }
        static std::atomic_bool copied_scene_logged{false};
        if (copied_scene_submitted && !copied_scene_logged.exchange(true)) {
            detroitvr::log::write(detroitvr::log::Level::Info,
                "Detroit's copied scene is submitting to OpenVR; both eyes are still intentionally monoscopic");
        } else if (scene_copy_submitted && !copy_ready) {
            detroitvr::log::write(detroitvr::log::Level::Warning,
                "Detroit scene-copy bridge could not wait for the game copy queue");
        }
    }
    if (request_openxr_startup && (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR)) {
        LayerState::instance().request_openxr_startup_after_present();
    }
    return result;
}

static PFN_vkVoidFunction stock_fence_dispatch(const char* name) {
    if(std::strcmp(name,"vkCreateFence")==0) return device_entry<vkCreateFence>();
    if(std::strcmp(name,"vkDestroyFence")==0) return device_entry<vkDestroyFence>();
    if(std::strcmp(name,"vkResetFences")==0) return device_entry<vkResetFences>();
    if(std::strcmp(name,"vkGetFenceStatus")==0) return device_entry<vkGetFenceStatus>();
    if(std::strcmp(name,"vkWaitForFences")==0) return device_entry<vkWaitForFences>();
    return nullptr;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char* name) {
    if (name == nullptr) {
        return nullptr;
    }
    if (std::strcmp(name, "vkQueuePresentKHR") == 0 || std::strcmp(name, "vkCreateSwapchainKHR") == 0) {
        static std::atomic_bool device_dispatch_logged{false};
        if (!device_dispatch_logged.exchange(true)) {
            detroitvr::log::write(detroitvr::log::Level::Info, "Detroit requested Vulkan device presentation dispatch through DetroitVR");
        }
    }
    if (auto* resources = private_resource_observer(device)) {
        const auto& cfg=LayerState::instance().config();
        const auto track_sync=track_camera_sync_calls(cfg);
        if(g_upload_fences.active(device))
            if(const auto observe=stock_fence_dispatch(name))
                return device_proc<PFN_vkVoidFunction>(device,name) ? observe : nullptr;
        if(fixed_draw_observation(cfg))
            if(const auto capture=fixed_draw_dispatch(name))
                return device_proc<PFN_vkVoidFunction>(device,name) ? capture : nullptr;
        if (std::strcmp(name, "vkCreateSemaphore") == 0) return device_entry<vkCreateSemaphore>();
        if (std::strcmp(name, "vkDestroySemaphore") == 0) return device_entry<vkDestroySemaphore>();
        if(track_sync) {
            if(std::strcmp(name,"vkCmdSetEvent")==0) return device_entry<vkCmdSetEvent>();
            if(std::strcmp(name,"vkCmdResetEvent")==0) return device_entry<vkCmdResetEvent>();
        }
        if (std::strcmp(name, "vkCmdWaitEvents") == 0) return device_entry<vkCmdWaitEvents>();
        if (const auto observe=untracked_binary_sync(name)) {
            const auto fn = device_proc<PFN_vkVoidFunction>(device,name);
            if(track_sync) return fn ? observe : nullptr;
            if (fn) resources->suspend_binary_sync();
            return fn;
        }
        if (std::strcmp(name,"vkCmdBeginQuery")==0 && device_proc<PFN_vkVoidFunction>(device,name)) return device_entry<vkCmdBeginQuery>();
        if (std::strcmp(name,"vkCmdEndQuery")==0 && device_proc<PFN_vkVoidFunction>(device,name)) return device_entry<vkCmdEndQuery>();
        if (std::strcmp(name,"vkCmdEndConditionalRenderingEXT")==0 && device_proc<PFN_vkVoidFunction>(device,name)) return device_entry<vkCmdEndConditionalRenderingEXT>();
        if (std::strcmp(name, "vkCmdBeginConditionalRenderingEXT") == 0)
            return device_proc<PFN_vkVoidFunction>(device,name) ? device_entry<vkCmdBeginConditionalRenderingEXT>() : nullptr;
        if (std::strcmp(name, "vkCmdBindVertexBuffers") == 0) return device_entry<vkCmdBindVertexBuffers>();
        if (std::strcmp(name, "vkCmdBindVertexBuffers2") == 0) return device_proc<PFN_vkVoidFunction>(device,name) ? device_entry<vkCmdBindVertexBuffers2>() : nullptr;
        if (std::strcmp(name, "vkCmdBindVertexBuffers2EXT") == 0) return device_proc<PFN_vkVoidFunction>(device,name) ? device_entry<vkCmdBindVertexBuffers2EXT>() : nullptr;
        if (std::strcmp(name, "vkCreateSampler") == 0) return device_entry<vkCreateSampler>();
        if (std::strcmp(name, "vkDestroySampler") == 0) return device_entry<vkDestroySampler>();
        if (std::strcmp(name, "vkCmdPipelineBarrier") == 0) return device_entry<vkCmdPipelineBarrier>();
        if (std::strcmp(name, "vkCmdCopyImage") == 0) return device_entry<vkCmdCopyImage>();
        if (std::strcmp(name, "vkCmdBlitImage") == 0) return device_entry<vkCmdBlitImage>();
        if (std::strcmp(name, "vkCmdResolveImage") == 0) return device_entry<vkCmdResolveImage>();
        if (std::strcmp(name, "vkCmdClearColorImage") == 0) return device_entry<vkCmdClearColorImage>();
        if (std::strcmp(name, "vkCmdClearDepthStencilImage") == 0) return device_entry<vkCmdClearDepthStencilImage>();
        if (std::strcmp(name, "vkCmdCopyBufferToImage") == 0) return device_entry<vkCmdCopyBufferToImage>();
        if (std::strcmp(name, "vkCmdClearAttachments") == 0) return device_entry<vkCmdClearAttachments>();
        if (std::strcmp(name, "vkCreateImage") == 0) return device_entry<vkCreateImage>();
        if (std::strcmp(name, "vkDestroyImage") == 0) return device_entry<vkDestroyImage>();
        if (std::strcmp(name, "vkCreateImageView") == 0) return device_entry<vkCreateImageView>();
        if (std::strcmp(name, "vkDestroyImageView") == 0) return device_entry<vkDestroyImageView>();
        if (std::strcmp(name, "vkCreateRenderPass") == 0) return device_entry<vkCreateRenderPass>();
        if (std::strcmp(name, "vkDestroyRenderPass") == 0) return device_entry<vkDestroyRenderPass>();
        if (std::strcmp(name, "vkCreateFramebuffer") == 0) return device_entry<vkCreateFramebuffer>();
        if (std::strcmp(name, "vkDestroyFramebuffer") == 0) return device_entry<vkDestroyFramebuffer>();
        if (std::strcmp(name, "vkCmdBeginRenderPass") == 0) return device_entry<vkCmdBeginRenderPass>();
        if (std::strcmp(name, "vkCmdNextSubpass") == 0) return device_entry<vkCmdNextSubpass>();
        if (std::strcmp(name, "vkCmdEndRenderPass") == 0) return device_entry<vkCmdEndRenderPass>();
        if (std::strcmp(name, "vkCreateShaderModule") == 0) return device_entry<vkCreateShaderModule>();
        if (std::strcmp(name, "vkDestroyShaderModule") == 0) return device_entry<vkDestroyShaderModule>();
        if (std::strcmp(name, "vkCreateGraphicsPipelines") == 0) return device_entry<vkCreateGraphicsPipelines>();
        if (std::strcmp(name, "vkCreateComputePipelines") == 0) return device_entry<vkCreateComputePipelines>();
        if (std::strcmp(name, "vkDestroyPipeline") == 0) return device_entry<vkDestroyPipeline>();
        if (std::strcmp(name, "vkCmdBindPipeline") == 0) return device_entry<vkCmdBindPipeline>();
        if (std::strcmp(name, "vkCmdSetViewport") == 0) return device_entry<vkCmdSetViewport>();
        if (std::strcmp(name, "vkCmdSetScissor") == 0) return device_entry<vkCmdSetScissor>();
        if (std::strcmp(name, "vkCmdCopyImageToBuffer") == 0) return device_entry<vkCmdCopyImageToBuffer>();
        if (std::strcmp(name, "vkCmdFillBuffer") == 0) return device_entry<vkCmdFillBuffer>();
        if (std::strcmp(name, "vkQueueSubmit") == 0) return device_entry<vkQueueSubmit>();
        if (std::strcmp(name, "vkCmdExecuteCommands") == 0) return device_entry<vkCmdExecuteCommands>();
        if (std::strcmp(name, "vkDestroyDevice") == 0) return device_entry<vkDestroyDevice>();
        if (std::strcmp(name, "vkCmdCopyQueryPoolResults") == 0) return device_entry<vkCmdCopyQueryPoolResults>();
        if (std::strcmp(name, "vkBindImageMemory") == 0) return device_entry<vkBindImageMemory>();
        if (std::strcmp(name, "vkCreateDescriptorSetLayout") == 0) return device_entry<vkCreateDescriptorSetLayout>();
        if (std::strcmp(name, "vkDestroyDescriptorSetLayout") == 0) return device_entry<vkDestroyDescriptorSetLayout>();
        if (std::strcmp(name, "vkCreatePipelineLayout") == 0) return device_entry<vkCreatePipelineLayout>();
        if (std::strcmp(name, "vkDestroyPipelineLayout") == 0) return device_entry<vkDestroyPipelineLayout>();
        if (std::strcmp(name, "vkAllocateDescriptorSets") == 0) return device_entry<vkAllocateDescriptorSets>();
        if (std::strcmp(name, "vkFreeDescriptorSets") == 0) return device_entry<vkFreeDescriptorSets>();
        if (std::strcmp(name, "vkResetDescriptorPool") == 0) return device_entry<vkResetDescriptorPool>();
        if (std::strcmp(name, "vkDestroyDescriptorPool") == 0) return device_entry<vkDestroyDescriptorPool>();
        if (std::strcmp(name, "vkUpdateDescriptorSets") == 0) return descriptor_update_entry();
        if (std::strcmp(name, "vkCreateBuffer") == 0) return device_entry<vkCreateBuffer>();
        if (std::strcmp(name, "vkDestroyBuffer") == 0) return device_entry<vkDestroyBuffer>();
        if (std::strcmp(name, "vkAllocateMemory") == 0) return device_entry<vkAllocateMemory>();
        if (std::strcmp(name, "vkFreeMemory") == 0) return device_entry<vkFreeMemory>();
        if (std::strcmp(name, "vkBindBufferMemory") == 0) return device_entry<vkBindBufferMemory>();
        if (cfg.stock_eye_matrix_sync && std::strcmp(name,"vkCreateCommandPool")==0)
            return device_entry<vkCreateCommandPool>();
        if (std::strcmp(name, "vkMapMemory") == 0) return device_entry<vkMapMemory>();
        if (std::strcmp(name, "vkUnmapMemory") == 0) return device_entry<vkUnmapMemory>();
        if (std::strcmp(name, "vkAllocateCommandBuffers") == 0) return device_entry<vkAllocateCommandBuffers>();
        if (std::strcmp(name, "vkFreeCommandBuffers") == 0) return device_entry<vkFreeCommandBuffers>();
        if (std::strcmp(name, "vkResetCommandBuffer") == 0) return device_entry<vkResetCommandBuffer>();
        if (std::strcmp(name, "vkResetCommandPool") == 0) return device_entry<vkResetCommandPool>();
        if (std::strcmp(name, "vkDestroyCommandPool") == 0) return device_entry<vkDestroyCommandPool>();
        if (std::strcmp(name, "vkBeginCommandBuffer") == 0) return device_entry<vkBeginCommandBuffer>();
        if (std::strcmp(name, "vkEndCommandBuffer") == 0) return device_entry<vkEndCommandBuffer>();
        if (std::strcmp(name, "vkCmdBindDescriptorSets") == 0) return device_entry<vkCmdBindDescriptorSets>();
        if (std::strcmp(name, "vkCmdCopyBuffer") == 0) return device_entry<vkCmdCopyBuffer>();
        if (std::strcmp(name, "vkCmdUpdateBuffer") == 0) return device_entry<vkCmdUpdateBuffer>();
        if (std::strcmp(name, "vkCmdDraw") == 0) return device_entry<vkCmdDraw>();
        if (std::strcmp(name, "vkCmdDrawIndexed") == 0) return device_entry<vkCmdDrawIndexed>();
        if (std::strcmp(name, "vkCmdDrawIndirect") == 0) return device_entry<vkCmdDrawIndirect>();
        if (std::strcmp(name, "vkCmdDrawIndexedIndirect") == 0) return device_entry<vkCmdDrawIndexedIndirect>();
        if (std::strcmp(name, "vkCmdDispatch") == 0) return device_entry<vkCmdDispatch>();
        if (std::strcmp(name, "vkCmdDispatchIndirect") == 0) return device_entry<vkCmdDispatchIndirect>();
        if (std::strcmp(name, "vkCreateDescriptorPool") == 0) return device_entry<vkCreateDescriptorPool>();
    }
    if (std::strcmp(name, "vkDestroyDevice") == 0) return device_entry<vkDestroyDevice>();
    if (std::strcmp(name, "vkGetDeviceQueue") == 0) return device_entry<vkGetDeviceQueue>();
    if (std::strcmp(name, "vkGetDeviceQueue2") == 0) return device_entry<vkGetDeviceQueue2>();
    if (std::strcmp(name, "vkCreateSwapchainKHR") == 0) return device_entry<vkCreateSwapchainKHR>();
    if (std::strcmp(name, "vkDestroySwapchainKHR") == 0) return device_entry<vkDestroySwapchainKHR>();
    if (std::strcmp(name, "vkGetSwapchainImagesKHR") == 0) return device_entry<vkGetSwapchainImagesKHR>();
    if (std::strcmp(name, "vkAcquireNextImageKHR") == 0) return device_entry<vkAcquireNextImageKHR>();
    if (std::strcmp(name, "vkAcquireNextImage2KHR") == 0) return device_entry<vkAcquireNextImage2KHR>();
    if (std::strcmp(name, "vkQueuePresentKHR") == 0) return device_entry<vkQueuePresentKHR>();
    if (LayerState::instance().is_primary_device(device) &&
        (direct_iat_camera_binding_probe_enabled(LayerState::instance().config()) ||
            scaleform_ui_tracking_enabled(LayerState::instance().config()))) {
        if (std::strcmp(name, "vkAllocateCommandBuffers") == 0) return device_entry<vkAllocateCommandBuffers>();
        if (std::strcmp(name, "vkFreeCommandBuffers") == 0) return device_entry<vkFreeCommandBuffers>();
        if (std::strcmp(name, "vkResetCommandBuffer") == 0) return device_entry<vkResetCommandBuffer>();
        if (std::strcmp(name, "vkResetCommandPool") == 0) return device_entry<vkResetCommandPool>();
        if (std::strcmp(name, "vkDestroyCommandPool") == 0) return device_entry<vkDestroyCommandPool>();
        if (std::strcmp(name, "vkEndCommandBuffer") == 0) return device_entry<vkEndCommandBuffer>();
    }
    if ((direct_iat_camera_upload_probe_enabled(LayerState::instance().config()) ||
            quantic_output_probe_enabled(
                LayerState::instance().config()) ||
            scaleform_ui_tracking_enabled(
                LayerState::instance().config())) &&
        LayerState::instance().is_primary_device(device) && std::strcmp(name, "vkQueueSubmit") == 0) {
        return device_entry<vkQueueSubmit>();
    }
    if (quantic_output_probe_enabled(LayerState::instance().config()) &&
        LayerState::instance().is_primary_device(device)) {
        if (std::strcmp(name, "vkBeginCommandBuffer") == 0) return device_entry<vkBeginCommandBuffer>();
        if (std::strcmp(name, "vkCreateImage") == 0) return device_entry<vkCreateImage>();
        if (std::strcmp(name, "vkDestroyImage") == 0) return device_entry<vkDestroyImage>();
        if (std::strcmp(name, "vkCreateImageView") == 0) return device_entry<vkCreateImageView>();
        if (std::strcmp(name, "vkDestroyImageView") == 0) return device_entry<vkDestroyImageView>();
        if (std::strcmp(name, "vkCreateShaderModule") == 0) return device_entry<vkCreateShaderModule>();
        if (std::strcmp(name, "vkDestroyShaderModule") == 0) return device_entry<vkDestroyShaderModule>();
        if (std::strcmp(name, "vkCreateComputePipelines") == 0) return device_entry<vkCreateComputePipelines>();
        if (std::strcmp(name, "vkDestroyPipeline") == 0) return device_entry<vkDestroyPipeline>();
        if (std::strcmp(name, "vkCreateDescriptorSetLayout") == 0) return device_entry<vkCreateDescriptorSetLayout>();
        if (std::strcmp(name, "vkDestroyDescriptorSetLayout") == 0) return device_entry<vkDestroyDescriptorSetLayout>();
        if (std::strcmp(name, "vkAllocateDescriptorSets") == 0) return device_entry<vkAllocateDescriptorSets>();
        if (std::strcmp(name, "vkFreeDescriptorSets") == 0) return device_entry<vkFreeDescriptorSets>();
        if (std::strcmp(name, "vkResetDescriptorPool") == 0) return device_entry<vkResetDescriptorPool>();
        if (std::strcmp(name, "vkDestroyDescriptorPool") == 0) return device_entry<vkDestroyDescriptorPool>();
        if (std::strcmp(name, "vkUpdateDescriptorSets") == 0) return descriptor_update_entry();
        if (std::strcmp(name, "vkCmdBindDescriptorSets") == 0) return device_entry<vkCmdBindDescriptorSets>();
        if (std::strcmp(name, "vkCmdBindPipeline") == 0) return device_entry<vkCmdBindPipeline>();
        if (std::strcmp(name, "vkCmdSetViewport") == 0) return device_entry<vkCmdSetViewport>();
        if (std::strcmp(name, "vkCmdSetScissor") == 0) return device_entry<vkCmdSetScissor>();
        if (std::strcmp(name, "vkCmdDispatch") == 0) return device_entry<vkCmdDispatch>();
        if (std::strcmp(name, "vkCmdDispatchIndirect") == 0) return device_entry<vkCmdDispatchIndirect>();
        if (std::strcmp(name, "vkCmdExecuteCommands") == 0) return device_entry<vkCmdExecuteCommands>();
    }
    if (direct_iat_camera_binding_probe_enabled(LayerState::instance().config()) &&
        LayerState::instance().is_primary_device(device)) {
        if (std::strcmp(name, "vkCreateShaderModule") == 0) return device_entry<vkCreateShaderModule>();
        if (std::strcmp(name, "vkDestroyShaderModule") == 0) return device_entry<vkDestroyShaderModule>();
        if (std::strcmp(name, "vkCreateGraphicsPipelines") == 0) return device_entry<vkCreateGraphicsPipelines>();
        if (std::strcmp(name, "vkCreateComputePipelines") == 0) return device_entry<vkCreateComputePipelines>();
        if (std::strcmp(name, "vkDestroyPipeline") == 0) return device_entry<vkDestroyPipeline>();
        if (std::strcmp(name, "vkCreateDescriptorSetLayout") == 0) return device_entry<vkCreateDescriptorSetLayout>();
        if (std::strcmp(name, "vkDestroyDescriptorSetLayout") == 0) return device_entry<vkDestroyDescriptorSetLayout>();
        if (std::strcmp(name, "vkCreatePipelineLayout") == 0) return device_entry<vkCreatePipelineLayout>();
        if (std::strcmp(name, "vkDestroyPipelineLayout") == 0) return device_entry<vkDestroyPipelineLayout>();
        if (std::strcmp(name, "vkCreateRenderPass") == 0) return device_entry<vkCreateRenderPass>();
        if (std::strcmp(name, "vkDestroyRenderPass") == 0) return device_entry<vkDestroyRenderPass>();
        if (std::strcmp(name, "vkBeginCommandBuffer") == 0) return device_entry<vkBeginCommandBuffer>();
        if (std::strcmp(name, "vkUpdateDescriptorSets") == 0) return descriptor_update_entry();
        if (std::strcmp(name, "vkCreateFramebuffer") == 0) return device_entry<vkCreateFramebuffer>();
        if (std::strcmp(name, "vkDestroyFramebuffer") == 0) return device_entry<vkDestroyFramebuffer>();
        if (std::strcmp(name, "vkCmdBeginRenderPass") == 0) return device_entry<vkCmdBeginRenderPass>();
        if (std::strcmp(name, "vkCmdBindDescriptorSets") == 0) return device_entry<vkCmdBindDescriptorSets>();
        if (std::strcmp(name, "vkCmdBindPipeline") == 0) return device_entry<vkCmdBindPipeline>();
        if (std::strcmp(name, "vkCmdSetViewport") == 0) return device_entry<vkCmdSetViewport>();
        if (std::strcmp(name, "vkCmdSetScissor") == 0) return device_entry<vkCmdSetScissor>();
        if (std::strcmp(name, "vkCmdDispatch") == 0) return device_entry<vkCmdDispatch>();
        if (std::strcmp(name, "vkCmdDispatchIndirect") == 0) return device_entry<vkCmdDispatchIndirect>();
        if (std::strcmp(name, "vkCmdExecuteCommands") == 0) return device_entry<vkCmdExecuteCommands>();
        if (std::strcmp(name, "vkCmdDrawIndirect") == 0) return device_entry<vkCmdDrawIndirect>();
        if (std::strcmp(name, "vkCmdDrawIndexedIndirect") == 0) return device_entry<vkCmdDrawIndexedIndirect>();
        if (std::strcmp(name, "vkCmdDraw") == 0) return device_entry<vkCmdDraw>();
        if (std::strcmp(name, "vkCmdDrawIndexed") == 0) return device_entry<vkCmdDrawIndexed>();
    }
    if (direct_iat_camera_upload_probe_enabled(LayerState::instance().config()) &&
        LayerState::instance().is_primary_device(device)) {
        if (std::strcmp(name, "vkCreateBuffer") == 0) return device_entry<vkCreateBuffer>();
        if (std::strcmp(name, "vkDestroyBuffer") == 0) return device_entry<vkDestroyBuffer>();
        if (std::strcmp(name, "vkAllocateMemory") == 0) return device_entry<vkAllocateMemory>();
        if (std::strcmp(name, "vkFreeMemory") == 0) return device_entry<vkFreeMemory>();
        if (std::strcmp(name, "vkBindBufferMemory") == 0) return device_entry<vkBindBufferMemory>();
        if (std::strcmp(name, "vkMapMemory") == 0) return device_entry<vkMapMemory>();
        if (std::strcmp(name, "vkUnmapMemory") == 0) return device_entry<vkUnmapMemory>();
        if (std::strcmp(name, "vkFlushMappedMemoryRanges") == 0) return device_entry<vkFlushMappedMemoryRanges>();
        if (direct_iat_camera_diagnostics_enabled(LayerState::instance().config())) {
            if (std::strcmp(name, "vkCmdCopyBuffer") == 0) return device_entry<vkCmdCopyBuffer>();
            if (std::strcmp(name, "vkCmdPushConstants") == 0) return device_entry<vkCmdPushConstants>();
            if (std::strcmp(name, "vkCmdUpdateBuffer") == 0) return device_entry<vkCmdUpdateBuffer>();
        }
    }
    if (scaleform_ui_tracking_enabled(
            LayerState::instance().config()) &&
        LayerState::instance().is_primary_device(device)) {
        if (std::strcmp(name, "vkBeginCommandBuffer") == 0) return device_entry<vkBeginCommandBuffer>();
        if (std::strcmp(name, "vkCreateImageView") == 0) return device_entry<vkCreateImageView>();
        if (std::strcmp(name, "vkDestroyImageView") == 0) return device_entry<vkDestroyImageView>();
        if (std::strcmp(name, "vkCreateRenderPass") == 0) return device_entry<vkCreateRenderPass>();
        if (std::strcmp(name, "vkDestroyRenderPass") == 0) return device_entry<vkDestroyRenderPass>();
        if (std::strcmp(name, "vkCreateFramebuffer") == 0) return device_entry<vkCreateFramebuffer>();
        if (std::strcmp(name, "vkDestroyFramebuffer") == 0) return device_entry<vkDestroyFramebuffer>();
        if (std::strcmp(name, "vkCmdBeginRenderPass") == 0) return device_entry<vkCmdBeginRenderPass>();
        if (std::strcmp(name, "vkUpdateDescriptorSets") == 0) return descriptor_update_entry();
        if (std::strcmp(name, "vkCreateShaderModule") == 0) return device_entry<vkCreateShaderModule>();
        if (std::strcmp(name, "vkDestroyShaderModule") == 0) return device_entry<vkDestroyShaderModule>();
        if (std::strcmp(name, "vkCreateGraphicsPipelines") == 0) return device_entry<vkCreateGraphicsPipelines>();
        if (std::strcmp(name, "vkDestroyPipeline") == 0) return device_entry<vkDestroyPipeline>();
        if (std::strcmp(name, "vkCmdBindDescriptorSets") == 0) return device_entry<vkCmdBindDescriptorSets>();
        if (std::strcmp(name, "vkCmdBindPipeline") == 0) return device_entry<vkCmdBindPipeline>();
        if (std::strcmp(name, "vkCmdSetViewport") == 0) return device_entry<vkCmdSetViewport>();
        if (std::strcmp(name, "vkCmdSetScissor") == 0) return device_entry<vkCmdSetScissor>();
        if (std::strcmp(name, "vkCmdDrawIndexed") == 0) return device_entry<vkCmdDrawIndexed>();
    }
    if (dispatch_depth_probe_enabled(LayerState::instance().config()) && LayerState::instance().is_primary_device(device)) {
        if (std::strcmp(name, "vkCreateImage") == 0) return device_entry<vkCreateImage>();
        if (std::strcmp(name, "vkDestroyImage") == 0) return device_entry<vkDestroyImage>();
        if (std::strcmp(name, "vkCreateImageView") == 0) return device_entry<vkCreateImageView>();
        if (std::strcmp(name, "vkDestroyImageView") == 0) return device_entry<vkDestroyImageView>();
        if (std::strcmp(name, "vkCreateRenderPass") == 0) return device_entry<vkCreateRenderPass>();
        if (std::strcmp(name, "vkDestroyRenderPass") == 0) return device_entry<vkDestroyRenderPass>();
        if (std::strcmp(name, "vkCreateFramebuffer") == 0) return device_entry<vkCreateFramebuffer>();
        if (std::strcmp(name, "vkDestroyFramebuffer") == 0) return device_entry<vkDestroyFramebuffer>();
        if (std::strcmp(name, "vkCmdBeginRenderPass") == 0) return device_entry<vkCmdBeginRenderPass>();
    }
    const auto state = LayerState::instance().get_device(device);
    return state != nullptr ? state->next_get_device_proc_addr(device, name) : nullptr;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance, const char* name) {
    if (name == nullptr) {
        return nullptr;
    }
    if (std::strcmp(name, "vkGetInstanceProcAddr") == 0) return reinterpret_cast<PFN_vkVoidFunction>(vkGetInstanceProcAddr);
    if (std::strcmp(name, "vkGetDeviceProcAddr") == 0) return reinterpret_cast<PFN_vkVoidFunction>(vkGetDeviceProcAddr);
    if (std::strcmp(name, "vkCreateInstance") == 0) return reinterpret_cast<PFN_vkVoidFunction>(vkCreateInstance);
    if (std::strcmp(name, "vkDestroyInstance") == 0) return reinterpret_cast<PFN_vkVoidFunction>(vkDestroyInstance);
    if (std::strcmp(name, "vkCreateDevice") == 0) return reinterpret_cast<PFN_vkVoidFunction>(vkCreateDevice);
    const auto state = LayerState::instance().get_instance(instance);
    if(state && state->output_height && std::strcmp(name,"vkGetPhysicalDeviceSurfaceCapabilitiesKHR")==0 &&
       state->next_get_instance_proc_addr(instance,name))
        return reinterpret_cast<PFN_vkVoidFunction>(detroitvr::output::surface_caps);
    if (state && LayerState::instance().config().enabled && LayerState::instance().config().private_camera_resource_tracking) {
        const auto track_sync=track_camera_sync_calls(LayerState::instance().config());
        if(upload_fences_enabled(LayerState::instance().config()))
            if(const auto observe=stock_fence_dispatch(name))
                return state->next_get_instance_proc_addr(instance,name) ? observe : nullptr;
        if (std::strcmp(name, "vkCreateSemaphore") == 0) return device_entry<vkCreateSemaphore>();
        if (std::strcmp(name, "vkDestroySemaphore") == 0) return device_entry<vkDestroySemaphore>();
        if(track_sync) {
            if(std::strcmp(name,"vkCmdSetEvent")==0) return device_entry<vkCmdSetEvent>();
            if(std::strcmp(name,"vkCmdResetEvent")==0) return device_entry<vkCmdResetEvent>();
        }
        if (std::strcmp(name, "vkCmdWaitEvents") == 0) return device_entry<vkCmdWaitEvents>();
        if (std::strcmp(name, "vkQueueSubmit") == 0) return device_entry<vkQueueSubmit>();
        if (std::strcmp(name, "vkUpdateDescriptorSets") == 0) return descriptor_update_entry();
        if (const auto observe=untracked_binary_sync(name)) {
            const auto fn = state->next_get_instance_proc_addr(instance,name);
            if(track_sync) return fn ? observe : nullptr;
            if (fn) LayerState::instance().private_camera_resources().suspend_binary_sync();
            return fn;
        }
    }
    if(state && std::strcmp(name,"vkCmdBeginQuery")==0 && LayerState::instance().config().private_camera_resource_tracking && state->next_get_instance_proc_addr(instance,name)) return device_entry<vkCmdBeginQuery>();
    if(state && std::strcmp(name,"vkCmdEndQuery")==0 && LayerState::instance().config().private_camera_resource_tracking && state->next_get_instance_proc_addr(instance,name)) return device_entry<vkCmdEndQuery>();
    if(state && std::strcmp(name,"vkCmdEndConditionalRenderingEXT")==0 && LayerState::instance().config().private_camera_resource_tracking && state->next_get_instance_proc_addr(instance,name)) return device_entry<vkCmdEndConditionalRenderingEXT>();
    if (state && std::strcmp(name,"vkCmdBeginConditionalRenderingEXT")==0 && LayerState::instance().config().enabled &&
        LayerState::instance().config().private_camera_resource_tracking && state->next_get_instance_proc_addr(instance,name))
        return device_entry<vkCmdBeginConditionalRenderingEXT>();
    const bool vertex_command=std::strcmp(name,"vkCmdBindVertexBuffers")==0 ||
        std::strcmp(name,"vkCmdBindVertexBuffers2")==0 || std::strcmp(name,"vkCmdBindVertexBuffers2EXT")==0;
    if (state && vertex_command && LayerState::instance().config().enabled && LayerState::instance().config().private_camera_resource_tracking &&
        state->next_get_instance_proc_addr(instance,name)) {
        if (std::strcmp(name, "vkCmdBindVertexBuffers") == 0) return device_entry<vkCmdBindVertexBuffers>();
        if (std::strcmp(name, "vkCmdBindVertexBuffers2") == 0) return device_entry<vkCmdBindVertexBuffers2>();
        if (std::strcmp(name, "vkCmdBindVertexBuffers2EXT") == 0) return device_entry<vkCmdBindVertexBuffers2EXT>();
    }
    return state != nullptr ? state->next_get_instance_proc_addr(instance, name) : nullptr;
}

VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateInstanceLayerProperties(uint32_t* property_count, VkLayerProperties* properties) {
    if (property_count == nullptr) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    if (properties == nullptr) {
        *property_count = 1;
        return VK_SUCCESS;
    }
    if (*property_count == 0) {
        return VK_INCOMPLETE;
    }
    VkLayerProperties property{};
    std::strncpy(property.layerName, "VK_LAYER_DETROIT_VR", VK_MAX_EXTENSION_NAME_SIZE - 1);
    property.specVersion = VK_API_VERSION_1_1;
    property.implementationVersion = 1;
    std::strncpy(
        property.description,
        "DetroitVR OpenXR/OpenVR Vulkan bridge",
        VK_MAX_DESCRIPTION_SIZE - 1);
    properties[0] = property;
    *property_count = 1;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateDeviceLayerProperties(VkPhysicalDevice, uint32_t* property_count, VkLayerProperties* properties) {
    return vkEnumerateInstanceLayerProperties(property_count, properties);
}

VKAPI_ATTR VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface* version) {
    if (version == nullptr || version->sType != LAYER_NEGOTIATE_INTERFACE_STRUCT) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    version->loaderLayerInterfaceVersion = std::min(version->loaderLayerInterfaceVersion, 2u);
    version->pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
    version->pfnGetDeviceProcAddr = vkGetDeviceProcAddr;
    version->pfnGetPhysicalDeviceProcAddr = nullptr;
    return VK_SUCCESS;
}

} // extern "C"
