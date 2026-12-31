#include "runtime/OpenXRRuntime.hpp"
#include "runtime/OpenXRVulkanAdapter.hpp"
#include "runtime/SimulatorSync.hpp"
#include "runtime/StockGpuBridge.hpp"
#include "runtime/StockGpuRegions.hpp"
#include "runtime/StockDisplayLaunch.hpp"
#include "runtime/StockMultiviewLaunch.hpp"
#include "runtime/StockMonoUi.hpp"
#include "engine/StockDisplayRepeat.hpp"
#include "engine/StockPairedViewport.hpp"
#include "engine/StockSingleViewport.hpp"
#include "common/StockAtlasFrame.hpp"
#include "runtime/StockAtlasViews.hpp"
#include <utility>
#include <fstream>

#include "common/Log.hpp"
#include "common/StockProfile.hpp"
#include "common/StockNativeTiming.hpp"
#include "common/StockMappedRead.hpp"
#include "common/UiQuadLayout.hpp"
#include "common/UiUploadPixels.hpp"
#include "runtime/StockSceneRect.hpp"
#include "runtime/StockHudFraming.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>
#include <sstream>
#include <string_view>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>

namespace detroitvr {
namespace {

constexpr auto stock_tick_interest = std::chrono::milliseconds(150);
constexpr auto unclaimed_tick_grace = std::chrono::milliseconds(125);

bool same_fov(const XrFovf& a,const XrFovf& b) noexcept {
    return a.angleLeft==b.angleLeft && a.angleRight==b.angleRight &&
        a.angleUp==b.angleUp && a.angleDown==b.angleDown;
}

template <typename Function>
bool resolve_xr(PFN_xrGetInstanceProcAddr get_proc, XrInstance instance, const char* name, Function& function) {
    PFN_xrVoidFunction resolved{};
    if (get_proc == nullptr || XR_FAILED(get_proc(instance, name, &resolved)) || resolved == nullptr) {
        function = nullptr;
        return false;
    }
    function = reinterpret_cast<Function>(resolved);
    return true;
}

template <typename Function>
Function vk_instance_proc(PFN_vkGetInstanceProcAddr get_proc, VkInstance instance, const char* name) {
    return get_proc != nullptr ? reinterpret_cast<Function>(get_proc(instance, name)) : nullptr;
}

template <typename Function>
Function vk_device_proc(PFN_vkGetDeviceProcAddr get_proc, VkDevice device, const char* name) {
    return get_proc != nullptr ? reinterpret_cast<Function>(get_proc(device, name)) : nullptr;
}

bool contains_extension(const std::vector<XrExtensionProperties>& extensions, const char* name) {
    return std::any_of(extensions.begin(), extensions.end(), [name](const auto& extension) {
        return std::strcmp(extension.extensionName, name) == 0;
    });
}

bool supports_cpu_scene_copy(VkFormat format) {
    switch (format) {
    case VK_FORMAT_R8G8B8A8_UNORM:
    case VK_FORMAT_R8G8B8A8_SRGB:
    case VK_FORMAT_B8G8R8A8_UNORM:
    case VK_FORMAT_B8G8R8A8_SRGB:
        return true;
    default:
        return false;
    }
}

uint32_t find_memory_type(
    uint32_t type_bits,
    const VkPhysicalDeviceMemoryProperties& properties,
    VkMemoryPropertyFlags required) {
    for (uint32_t index = 0; index < properties.memoryTypeCount; ++index) {
        if ((type_bits & (1U << index)) != 0 &&
            (properties.memoryTypes[index].propertyFlags & required) == required) {
            return index;
        }
    }
    return properties.memoryTypeCount;
}

VkDeviceSize scene_byte_size(VkExtent2D extent) {
    return static_cast<VkDeviceSize>(extent.width) * static_cast<VkDeviceSize>(extent.height) * 4U;
}

void set_identity_pose(XrPosef& pose) {
    pose.orientation = XrQuaternionf{0.0f, 0.0f, 0.0f, 1.0f};
    pose.position = XrVector3f{0.0f, 0.0f, 0.0f};
}

XrQuaternionf normalized_quaternion(XrQuaternionf value) {
    const auto magnitude = std::sqrt(
        value.x * value.x + value.y * value.y + value.z * value.z +
        value.w * value.w);
    if (!std::isfinite(magnitude) || magnitude < 0.0001f) {
        return XrQuaternionf{0.0f, 0.0f, 0.0f, 1.0f};
    }
    const auto inverse = 1.0f / magnitude;
    return XrQuaternionf{
        value.x * inverse,
        value.y * inverse,
        value.z * inverse,
        value.w * inverse,
    };
}

XrQuaternionf multiply_quaternions(
    const XrQuaternionf& left,
    const XrQuaternionf& right) {
    return normalized_quaternion(XrQuaternionf{
        left.w * right.x + left.x * right.w + left.y * right.z -
            left.z * right.y,
        left.w * right.y - left.x * right.z + left.y * right.w +
            left.z * right.x,
        left.w * right.z + left.x * right.y - left.y * right.x +
            left.z * right.w,
        left.w * right.w - left.x * right.x - left.y * right.y -
            left.z * right.z,
    });
}

XrVector3f rotate_vector(
    const XrQuaternionf& orientation,
    const XrVector3f& value) {
    const auto q = normalized_quaternion(orientation);
    const XrVector3f qv{q.x, q.y, q.z};
    const auto cross = [](const XrVector3f& left, const XrVector3f& right) {
        return XrVector3f{
            left.y * right.z - left.z * right.y,
            left.z * right.x - left.x * right.z,
            left.x * right.y - left.y * right.x,
        };
    };
    const auto first = cross(qv, value);
    const auto second = cross(qv, first);
    return XrVector3f{
        value.x + 2.0f * (q.w * first.x + second.x),
        value.y + 2.0f * (q.w * first.y + second.y),
        value.z + 2.0f * (q.w * first.z + second.z),
    };
}

std::filesystem::path current_module_directory() {
    HMODULE module{};
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&current_module_directory),
            &module) ||
        module == nullptr) {
        return {};
    }
    std::array<wchar_t, 32768> path{};
    const auto length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    return length > 0 && length < path.size() ? std::filesystem::path{path.data()}.parent_path() : std::filesystem::path{};
}

} // namespace

bool OpenXRRuntime::load_openxr_loader() {
    if (m_openxr_loader != nullptr) {
        return true;
    }
    // Use the SDK loader built alongside the layer. It discovers the active
    // runtime, so a PC without SteamVR or Mixed Reality Portal is also valid.
    const auto directory=current_module_directory();
    if(directory.empty()) return false;
    const auto loaded_path=directory / L"openxr_loader.dll";
    m_openxr_loader=LoadLibraryExW(loaded_path.c_str(),nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (m_openxr_loader == nullptr) {
        log::write(
            log::Level::Warning,
            "Missing or incompatible openxr_loader.dll beside the DetroitVR layer. Rebuild the complete package.");
        return false;
    }
    m_get_instance_proc_addr = reinterpret_cast<PFN_xrGetInstanceProcAddr>(
        GetProcAddress(m_openxr_loader, "xrGetInstanceProcAddr"));
    if (m_get_instance_proc_addr == nullptr ||
        !resolve_xr(m_get_instance_proc_addr, XR_NULL_HANDLE, "xrEnumerateInstanceExtensionProperties", m_enumerate_instance_extensions) ||
        !resolve_xr(m_get_instance_proc_addr, XR_NULL_HANDLE, "xrCreateInstance", m_create_instance)) {
        log::write(log::Level::Warning, "OpenXR bridge found an incomplete OpenXR loader");
        FreeLibrary(m_openxr_loader);
        m_openxr_loader = nullptr;
        return false;
    }
    log::write(log::Level::Info, "OpenXR bridge loaded the package-local Khronos dispatch loader");
    return true;
}

bool OpenXRRuntime::load_vulkan_loader() {
    if (m_vulkan_loader != nullptr) {
        return true;
    }
    m_vulkan_loader = LoadLibraryW(L"vulkan-1.dll");
    if (m_vulkan_loader == nullptr) {
        log::write(log::Level::Warning, "OpenXR bridge could not load vulkan-1.dll");
        return false;
    }
    m_vk_get_instance_proc_addr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        GetProcAddress(m_vulkan_loader, "vkGetInstanceProcAddr"));
    if (m_vk_get_instance_proc_addr == nullptr) {
        log::write(log::Level::Warning, "OpenXR bridge found an incomplete Vulkan loader");
        FreeLibrary(m_vulkan_loader);
        m_vulkan_loader = nullptr;
        return false;
    }
    return true;
}

bool OpenXRRuntime::resolve_openxr_function(const char* name, PFN_xrVoidFunction* function) const {
    return m_get_instance_proc_addr != nullptr &&
        XR_SUCCEEDED(m_get_instance_proc_addr(m_instance, name, function)) && *function != nullptr;
}

bool OpenXRRuntime::create_instance() {
    uint32_t extension_count{};
    const auto enumerate_result = m_enumerate_instance_extensions(nullptr, 0, &extension_count, nullptr);
    if (XR_FAILED(enumerate_result) || extension_count == 0) {
        log_xr_result("xrEnumerateInstanceExtensionProperties", enumerate_result);
        return false;
    }
    std::vector<XrExtensionProperties> extensions(extension_count);
    for (auto& extension : extensions) {
        extension.type = XR_TYPE_EXTENSION_PROPERTIES;
    }
    const auto list_result = m_enumerate_instance_extensions(nullptr, extension_count, &extension_count, extensions.data());
    if (XR_FAILED(list_result) || extension_count>extensions.size()) {
        log_xr_result("xrEnumerateInstanceExtensionProperties(list)", list_result);
        return false;
    }
    extensions.resize(extension_count);
#ifdef DETROITVR_TESTING
    if(m_test_legacy_rgba) std::erase_if(extensions,[](const auto& ext) {
        return std::string_view(ext.extensionName)==XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME;
    });
#endif
    const auto binding=xr_vk::binding(contains_extension(extensions,XR_KHR_VULKAN_ENABLE_EXTENSION_NAME),
        contains_extension(extensions,XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME));
    if (binding==xr_vk::Binding::None) {
        log::write(
            log::Level::Error,
            "OpenXR requires XR_KHR_vulkan_enable2 or XR_KHR_vulkan_enable. Select a Vulkan-capable PC runtime. WMR needs OpenXR-Vk-D3D12.");
        return false;
    }
    m_vulkan_enable2=binding==xr_vk::Binding::Enable2;

    const bool counter_time=contains_extension(extensions,XR_KHR_WIN32_CONVERT_PERFORMANCE_COUNTER_TIME_EXTENSION_NAME);
    const char* requested_extensions[7] = {
        m_vulkan_enable2 ? XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME : XR_KHR_VULKAN_ENABLE_EXTENSION_NAME};
    uint32_t enabled_count=1;
    if(counter_time) requested_extensions[enabled_count++]=XR_KHR_WIN32_CONVERT_PERFORMANCE_COUNTER_TIME_EXTENSION_NAME;
    m_refresh_extension=contains_extension(extensions,XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME);
    if(m_refresh_extension) requested_extensions[enabled_count++]=XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME;
    wchar_t mode[2]{};
    const bool controllers=GetEnvironmentVariableW(L"DETROITVR_MOTION_MENU",mode,2)==1 &&
        (mode[0]==L'1' || mode[0]==L'2');
    m_hp_controller=controllers && contains_extension(extensions,XR_EXT_HP_MIXED_REALITY_CONTROLLER_EXTENSION_NAME);
    if(m_hp_controller) requested_extensions[enabled_count++]=XR_EXT_HP_MIXED_REALITY_CONTROLLER_EXTENSION_NAME;
    const auto base_count=enabled_count;
    const auto optional_controller=[&](const char* name) {
        if(!controllers || !contains_extension(extensions,name)) return false;
        requested_extensions[enabled_count++]=name;
        return true;
    };
    m_controller_profiles={optional_controller(ExtraControllerProfiles::plus_name),
        optional_controller(ExtraControllerProfiles::pro_name),optional_controller(ExtraControllerProfiles::frame_name)};
    XrInstanceCreateInfo create_info{XR_TYPE_INSTANCE_CREATE_INFO};
    std::strncpy(create_info.applicationInfo.applicationName, "DetroitVR", XR_MAX_APPLICATION_NAME_SIZE - 1);
    create_info.applicationInfo.applicationVersion = 1;
    std::strncpy(create_info.applicationInfo.engineName, "DetroitVR", XR_MAX_ENGINE_NAME_SIZE - 1);
    create_info.applicationInfo.engineVersion = 1;
    // The inbox WMR runtime on this Windows build advertises OpenXR 1.0.
    // Requesting the newer header's 1.1 version makes xrCreateInstance fail
    // before the Vulkan-to-D3D12 API layer can be negotiated.
    create_info.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
    create_info.enabledExtensionCount = enabled_count;
    create_info.enabledExtensionNames = requested_extensions;
    auto create_result = m_create_instance(&create_info, &m_instance);
    if(create_result==XR_ERROR_EXTENSION_NOT_PRESENT && enabled_count!=base_count) {
        log::write(log::Level::Warning,"OpenXR optional motion profile unavailable; retrying with base profiles");
        m_controller_profiles={};
        create_info.enabledExtensionCount=base_count;
        m_instance=XR_NULL_HANDLE;
        create_result=m_create_instance(&create_info,&m_instance);
    }
    if (XR_FAILED(create_result)) {
        log_xr_result("xrCreateInstance", create_result);
        m_instance = XR_NULL_HANDLE;
        return false;
    }

    const bool functions_ready =
        resolve_xr(m_get_instance_proc_addr, m_instance, "xrDestroyInstance", m_destroy_instance) &&
        resolve_xr(m_get_instance_proc_addr, m_instance, "xrGetSystem", m_get_system) &&
        resolve_xr(
            m_get_instance_proc_addr,
            m_instance,
            "xrEnumerateEnvironmentBlendModes",
            m_enumerate_environment_blend_modes) &&
        resolve_xr(m_get_instance_proc_addr, m_instance, "xrCreateSession", m_create_session) &&
        resolve_xr(m_get_instance_proc_addr, m_instance, "xrDestroySession", m_destroy_session) &&
        resolve_xr(m_get_instance_proc_addr, m_instance, "xrPollEvent", m_poll_event) &&
        resolve_xr(m_get_instance_proc_addr, m_instance, "xrBeginSession", m_begin_session) &&
        resolve_xr(m_get_instance_proc_addr, m_instance, "xrEndSession", m_end_session) &&
        resolve_xr(m_get_instance_proc_addr, m_instance, "xrWaitFrame", m_wait_frame) &&
        resolve_xr(m_get_instance_proc_addr, m_instance, "xrBeginFrame", m_begin_frame) &&
        resolve_xr(m_get_instance_proc_addr, m_instance, "xrEndFrame", m_end_frame) &&
        resolve_xr(m_get_instance_proc_addr, m_instance, "xrCreateReferenceSpace", m_create_reference_space) &&
        resolve_xr(m_get_instance_proc_addr, m_instance, "xrDestroySpace", m_destroy_space) &&
        resolve_xr(m_get_instance_proc_addr, m_instance, "xrLocateViews", m_locate_views) &&
        resolve_xr(m_get_instance_proc_addr, m_instance, "xrEnumerateViewConfigurationViews", m_enumerate_view_configuration_views) &&
        resolve_xr(m_get_instance_proc_addr, m_instance, "xrEnumerateSwapchainFormats", m_enumerate_swapchain_formats) &&
        resolve_xr(m_get_instance_proc_addr, m_instance, "xrCreateSwapchain", m_create_swapchain) &&
        resolve_xr(m_get_instance_proc_addr, m_instance, "xrDestroySwapchain", m_destroy_swapchain) &&
        resolve_xr(m_get_instance_proc_addr, m_instance, "xrEnumerateSwapchainImages", m_enumerate_swapchain_images) &&
        resolve_xr(m_get_instance_proc_addr, m_instance, "xrAcquireSwapchainImage", m_acquire_swapchain_image) &&
        resolve_xr(m_get_instance_proc_addr, m_instance, "xrWaitSwapchainImage", m_wait_swapchain_image) &&
        resolve_xr(m_get_instance_proc_addr, m_instance, "xrReleaseSwapchainImage", m_release_swapchain_image);
    const auto resolve=[&](const char* name,auto& fn){return resolve_xr(m_get_instance_proc_addr,m_instance,name,fn);};
    const bool graphics_ready=m_vulkan_enable2 ?
        resolve("xrCreateVulkanDeviceKHR",m_create_vulkan_device) :
        resolve("xrGetVulkanDeviceExtensionsKHR",m_device_extensions);
    if (!functions_ready || !graphics_ready) {
        log::write(log::Level::Warning, "OpenXR Vulkan interop extension did not provide all required entry points");
        return false;
    }

    wchar_t requested[16]{};
    const auto n=GetEnvironmentVariableW(L"DETROITVR_OPENXR_MODE",requested,DWORD(std::size(requested)));
    if(n>=std::size(requested)) return false;
    const std::wstring_view portable{requested,n};
    PFN_xrGetInstanceProperties get_instance_properties{};
    XrInstanceProperties properties{XR_TYPE_INSTANCE_PROPERTIES};
    std::string_view runtime_name;
    if (resolve_xr(m_get_instance_proc_addr, m_instance, "xrGetInstanceProperties", get_instance_properties) &&
        XR_SUCCEEDED(get_instance_properties(m_instance, &properties))) {
        log::write(log::Level::Info, std::string("OpenXR runtime selected: ") + properties.runtimeName);
        runtime_name=properties.runtimeName;
        const auto opted_in=[](const wchar_t* name) {
            wchar_t value[2]{};
            return GetEnvironmentVariableW(name,value,2)==1 && value[0]==L'1';
        };
        const bool isolated=std::string_view(properties.runtimeName)=="OpenXR Simulator Runtime" &&
            opted_in(L"SIMXR_AUTOMATION_ONLY");
        m_pair_pacing=!portable.empty() || runtime_name=="Windows Mixed Reality Runtime" ||
            (isolated && opted_in(L"DETROITVR_SIMULATE_WMR_PACING"));
        m_fixed_prediction=opted_in(L"DETROITVR_FIXED_PREDICTION");
        m_legacy_pacing=opted_in(L"DETROITVR_LEGACY_PACING");
        if(m_pair_pacing)
            log::write(log::Level::Info,"Stock XR delivery pacing: reserve camera first; wait/begin only for complete eye pairs");
        if(m_pair_pacing && counter_time && resolve_xr(m_get_instance_proc_addr,m_instance,
            "xrConvertWin32PerformanceCounterToTimeKHR",m_counter_to_time))
            log::write(log::Level::Info,"Stock XR delivery: timing EndFrame entry against runtime display clock");
        m_measure_simulator_latency=isolated && opted_in(L"DETROITVR_SIMULATOR_LATENCY");
        if(isolated && opted_in(L"DETROITVR_SIMULATOR_STOP")) {
            wchar_t dir[1024]{};
            const auto len=GetEnvironmentVariableW(L"SIMXR_DATA_DIR",dir,DWORD(std::size(dir)));
            if(len && len<std::size(dir) && std::filesystem::path(dir).is_absolute()) {
                m_simulator_stop_file=(std::filesystem::path(dir)/L"stop-stock-xr.request").wstring();
                if(!start_simulator_stop_monitor()) {
                    log::write(log::Level::Error,"Cannot arm isolated simulator stop monitor");
                    return false;
                }
            }
        }
        if(m_measure_simulator_latency)
            log::write(log::Level::Warning,"Simulator latency diagnostic only: reporting pairs over 100 ms separately.");
    }

    const auto launch=stock_display_launch.load(std::memory_order_acquire);
    const bool wmr_requested=GetEnvironmentVariableW(L"DETROITVR_WMR_SYNC",nullptr,0)!=0;
    const bool native_requested=GetEnvironmentVariableW(L"DETROITVR_WMR_NATIVE",nullptr,0)!=0;
    const bool steamvr=GetEnvironmentVariableW(L"DETROITVR_STEAMVR",nullptr,0)!=0;
    const bool mono_wmr=GetEnvironmentVariableW(L"DETROITVR_WMR_MONO",nullptr,0)!=0;
    wchar_t ui_option[2]{};
    m_mono_project_ui=mono_display(launch) && GetEnvironmentVariableW(L"DETROITVR_MONO_UI",ui_option,2)==1 &&
        ui_option[0]==L'1';
    m_mono_settings_logged=false;
    if(!epic_runtime_matches(GetEnvironmentVariableW(L"DETROITVR_EPIC_SIMULATOR",nullptr,0)!=0,
                             GetEnvironmentVariableW(L"DETROITVR_EPIC_WMR",nullptr,0)!=0,runtime_name) ||
       !display_runtime(launch,stock_synced_sequential.load(std::memory_order_acquire),wmr_requested,runtime_name,native_requested,portable,steamvr,mono_wmr) ||
       (mono_display(launch) && !m_pair_pacing) ||
       (launch==StockDisplayLaunch::Off && (GetEnvironmentVariableW(L"DETROITVR_SIMULATOR_REPEAT",nullptr,0) ||
                                             GetEnvironmentVariableW(L"DETROITVR_SIMULATOR_TARGETS",nullptr,0)))) {
        log::write(log::Level::Error,"OpenXR refused: requested display route not armed for this runtime");
        return false;
    }
    XrSystemGetInfo system_info{XR_TYPE_SYSTEM_GET_INFO};
    system_info.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    const auto system_result = m_get_system(m_instance, &system_info, &m_system_id);
    if (XR_FAILED(system_result)) {
        log_xr_result("xrGetSystem", system_result);
        m_system_id = XR_NULL_SYSTEM_ID;
        return false;
    }
    PFN_xrGetSystemProperties system_properties{};
    XrSystemProperties system{XR_TYPE_SYSTEM_PROPERTIES};
    if(!resolve("xrGetSystemProperties",system_properties) ||
       XR_FAILED(system_properties(m_instance,m_system_id,&system))) {
        log::write(log::Level::Error,"OpenXR could not query the headset properties");
        return false;
    }
    const auto id=headset_id(runtime_name,system.vendorId,system.systemName);
    wchar_t expected[17]{};
    const auto len=GetEnvironmentVariableW(L"DETROITVR_PROFILE_ID",expected,DWORD(std::size(expected)));
    if(len && (len!=16 || !valid_headset_id(expected) || std::wstring(id.begin(),id.end())!=expected)) {
        log::write(log::Level::Error,"OpenXR refused: runtime or headset changed after preflight; relaunch DetroitVR");
        return false;
    }
    m_limit_width=system.graphicsProperties.maxSwapchainImageWidth;
    m_layer_limit=std::max(1u,system.graphicsProperties.maxLayerCount);
    m_limit_height=system.graphicsProperties.maxSwapchainImageHeight;
    {
        std::lock_guard lock{m_stats_mutex};
        HeadsetInfo::label(m_headset.runtime,runtime_name);
        HeadsetInfo::label(m_headset.model,system.systemName);
        if(len) HeadsetInfo::label(m_headset.profile,id);
    }
    log::write(log::Level::Info,std::string("OpenXR headset: ")+m_headset.model.data()+
        (len ? " profile="+id : " launch preferences"));
    if (!select_environment_blend_mode()) {
        return false;
    }
    log::write(log::Level::Info, std::string("OpenXR HMD binding: ")+requested_extensions[0]);
    return true;
}

bool OpenXRRuntime::select_environment_blend_mode() {
    uint32_t mode_count{};
    const auto count_result = m_enumerate_environment_blend_modes(
        m_instance,
        m_system_id,
        XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
        0,
        &mode_count,
        nullptr);
    if (XR_FAILED(count_result) || mode_count == 0) {
        log_xr_result("xrEnumerateEnvironmentBlendModes", count_result);
        log::write(
            log::Level::Warning,
            "OpenXR runtime returned no environment blend modes for primary stereo");
        return false;
    }

    std::vector<XrEnvironmentBlendMode> modes(mode_count);
    const auto list_result = m_enumerate_environment_blend_modes(
        m_instance,
        m_system_id,
        XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
        mode_count,
        &mode_count,
        modes.data());
    if (XR_FAILED(list_result) || mode_count == 0) {
        log_xr_result("xrEnumerateEnvironmentBlendModes(list)", list_result);
        return false;
    }
    modes.resize(mode_count);

    const auto opaque = std::find(
        modes.begin(), modes.end(), XR_ENVIRONMENT_BLEND_MODE_OPAQUE);
    m_environment_blend_mode =
        opaque != modes.end() ? *opaque : modes.front();

    std::ostringstream stream;
    stream << "OpenXR environment blend mode selected="
           << static_cast<int32_t>(m_environment_blend_mode)
           << (opaque != modes.end()
                   ? " (opaque)"
                   : " (runtime-preferred fallback; opaque unavailable)");
    log::write(log::Level::Info, stream.str());
    return true;
}

bool OpenXRRuntime::create_vulkan_device() {
    xr_vk::Adapter adapter;
    if(!adapter.select(m_instance,m_system_id,m_vulkan_enable2,m_get_instance_proc_addr,m_vk_get_instance_proc_addr)) {
        log::write(log::Level::Error,adapter.error);
        return false;
    }
    m_vk_instance=std::exchange(adapter.instance,VK_NULL_HANDLE);
    m_vk_physical_device=adapter.physical;
    m_vk_destroy_instance=adapter.destroy;
    m_vk_get_queue_family_properties = vk_instance_proc<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
        m_vk_get_instance_proc_addr, m_vk_instance, "vkGetPhysicalDeviceQueueFamilyProperties");
    m_vk_get_memory_properties = vk_instance_proc<PFN_vkGetPhysicalDeviceMemoryProperties>(
        m_vk_get_instance_proc_addr, m_vk_instance, "vkGetPhysicalDeviceMemoryProperties");
    m_vk_create_device = vk_instance_proc<PFN_vkCreateDevice>(m_vk_get_instance_proc_addr, m_vk_instance, "vkCreateDevice");
    m_vk_get_device_proc_addr = vk_instance_proc<PFN_vkGetDeviceProcAddr>(m_vk_get_instance_proc_addr, m_vk_instance, "vkGetDeviceProcAddr");
    if (m_vk_destroy_instance == nullptr || m_vk_get_queue_family_properties == nullptr || m_vk_get_memory_properties == nullptr || m_vk_create_device == nullptr ||
        m_vk_get_device_proc_addr == nullptr) {
        log::write(log::Level::Warning, "OpenXR bridge could not resolve Vulkan instance functions");
        return false;
    }

    uint32_t family_count{};
    m_vk_get_queue_family_properties(m_vk_physical_device, &family_count, nullptr);
    std::vector<VkQueueFamilyProperties> families(family_count);
    m_vk_get_queue_family_properties(m_vk_physical_device, &family_count, families.data());
    const auto family = std::find_if(families.begin(), families.end(), [](const auto& value) {
        return (value.queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0 && value.queueCount != 0;
    });
    if (family == families.end()) {
        log::write(log::Level::Warning, "OpenXR Vulkan graphics device has no graphics queue family");
        return false;
    }
    m_queue_family = static_cast<uint32_t>(std::distance(families.begin(), family));
    const auto get_props=vk_instance_proc<PFN_vkGetPhysicalDeviceProperties>(
        m_vk_get_instance_proc_addr,m_vk_instance,"vkGetPhysicalDeviceProperties");
    VkPhysicalDeviceProperties props{};
    if(get_props) get_props(m_vk_physical_device,&props);
    m_budget_query=nullptr;
    if(adapter.api_version>=VK_API_VERSION_1_1 && props.apiVersion>=VK_API_VERSION_1_1) {
        const auto list=vk_instance_proc<PFN_vkEnumerateDeviceExtensionProperties>(
            m_vk_get_instance_proc_addr,m_vk_instance,"vkEnumerateDeviceExtensionProperties");
        uint32_t count{};
        if(list && list(m_vk_physical_device,nullptr,&count,nullptr)==VK_SUCCESS && count && count<=4096) {
            const auto exts=std::unique_ptr<VkExtensionProperties[]>(new(std::nothrow) VkExtensionProperties[count]);
            if(exts && list(m_vk_physical_device,nullptr,&count,exts.get())==VK_SUCCESS &&
               std::any_of(exts.get(),exts.get()+count,[](const auto& e){
                   return std::string_view(e.extensionName)==VK_EXT_MEMORY_BUDGET_EXTENSION_NAME;
               }))
                m_budget_query=vk_instance_proc<PFN_vkGetPhysicalDeviceMemoryProperties2>(
                    m_vk_get_instance_proc_addr,m_vk_instance,"vkGetPhysicalDeviceMemoryProperties2");
        }
    }
    m_compute_available=(family->queueFlags&VK_QUEUE_COMPUTE_BIT)!=0 &&
        adapter.api_version>=VK_API_VERSION_1_1 && props.apiVersion>=VK_API_VERSION_1_1;
    const float queue_priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_info.queueFamilyIndex = m_queue_family;
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &queue_priority;
    VkDeviceCreateInfo device_create_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    device_create_info.queueCreateInfoCount = 1;
    device_create_info.pQueueCreateInfos = &queue_info;
    XrVulkanDeviceCreateInfoKHR xr_device_info{XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR};
    xr_device_info.systemId = m_system_id;
    xr_device_info.pfnGetInstanceProcAddr = m_vk_get_instance_proc_addr;
    xr_device_info.vulkanPhysicalDevice = m_vk_physical_device;
    xr_device_info.vulkanCreateInfo = &device_create_info;
    VkResult vk_result = VK_SUCCESS;
    m_xr_access={};
    if(GetEnvironmentVariableW(L"DETROITVR_GPU_COPY",nullptr,0))
        m_xr_access=gpu::probe(m_vk_instance,adapter.api_version,m_vk_get_instance_proc_addr,m_vk_physical_device);
    xr_vk::SimulatorSync sync;
    using Sync=xr_vk::SimulatorSync::Route;
    wchar_t cpu[2]{};
    const auto sync_route=sync.probe(m_headset.runtime.data(),
        GetEnvironmentVariableW(L"SIMXR_VK_NO_TIMELINE",cpu,2)==1 && cpu[0]==L'1',
        std::min(adapter.api_version,props.apiVersion),
        [&](uint32_t* count,VkExtensionProperties* data) {
            const auto list=vk_instance_proc<PFN_vkEnumerateDeviceExtensionProperties>(
                m_vk_get_instance_proc_addr,m_vk_instance,"vkEnumerateDeviceExtensionProperties");
            return list ? list(m_vk_physical_device,nullptr,count,data) : VK_ERROR_EXTENSION_NOT_PRESENT;
        },[&](VkPhysicalDeviceFeatures2* f) {
            const auto query=vk_instance_proc<PFN_vkGetPhysicalDeviceFeatures2>(
                m_vk_get_instance_proc_addr,m_vk_instance,"vkGetPhysicalDeviceFeatures2");
            if(query) query(m_vk_physical_device,f);
        });
    if(sync_route==Sync::Cpu) {
        // Process-local simulator opt-out, read by the runtime at xrCreateSession.
        if(!SetEnvironmentVariableW(L"SIMXR_VK_NO_TIMELINE",L"1")) return false;
        log::write(log::Level::Info,"Simulator fence: CPU fallback");
    } else if(sync_route!=Sync::Unchanged) {
        device_create_info.pNext=&sync.timeline;
        log::write(log::Level::Info,"Simulator fence: timeline feature requested");
    }
    std::vector<const char*> optional;
    const auto add_bridge=[&] {
        if(!m_xr_access.enabled && sync_route!=Sync::Extension) return;
        for(uint32_t i=0;i<device_create_info.enabledExtensionCount;++i)
            optional.push_back(device_create_info.ppEnabledExtensionNames[i]);
        const auto add=[&](const char* name) {
            if(std::none_of(optional.begin(),optional.end(),[&](auto e){return !std::strcmp(e,name);}))
                optional.push_back(name);
        };
        if(m_xr_access.enabled) for(auto name:gpu::required) add(name);
        if(sync_route==Sync::Extension) add(VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME);
        device_create_info.ppEnabledExtensionNames=optional.data();
        device_create_info.enabledExtensionCount=uint32_t(optional.size());
    };
    if(m_vulkan_enable2) {
        add_bridge();
        const auto result=m_create_vulkan_device(m_instance,&xr_device_info,&m_vk_device,&vk_result);
        if(XR_FAILED(result)) {
            log_xr_result("xrCreateVulkanDeviceKHR",result);
            return false;
        }
    } else {
        xr_vk::ExtensionList extensions;
        if(!extensions.read([&](uint32_t n,uint32_t* count,char* data){
                return m_device_extensions(m_instance,m_system_id,n,count,data);
            })) {
            log::write(log::Level::Error,"OpenXR legacy Vulkan device extension query failed.");
            return false;
        }
        extensions.apply(device_create_info);
        add_bridge();
        vk_result=m_vk_create_device(m_vk_physical_device,&device_create_info,nullptr,&m_vk_device);
    }
    if (vk_result != VK_SUCCESS || m_vk_device == VK_NULL_HANDLE) {
        log_vk_result("OpenXR vkCreateDevice",vk_result);
        return false;
    }

    m_vk_destroy_device = vk_device_proc<PFN_vkDestroyDevice>(m_vk_get_device_proc_addr, m_vk_device, "vkDestroyDevice");
    m_vk_get_device_queue = vk_device_proc<PFN_vkGetDeviceQueue>(m_vk_get_device_proc_addr, m_vk_device, "vkGetDeviceQueue");
    m_vk_create_command_pool = vk_device_proc<PFN_vkCreateCommandPool>(m_vk_get_device_proc_addr, m_vk_device, "vkCreateCommandPool");
    m_vk_destroy_command_pool = vk_device_proc<PFN_vkDestroyCommandPool>(m_vk_get_device_proc_addr, m_vk_device, "vkDestroyCommandPool");
    m_vk_allocate_command_buffers = vk_device_proc<PFN_vkAllocateCommandBuffers>(m_vk_get_device_proc_addr, m_vk_device, "vkAllocateCommandBuffers");
    m_vk_reset_command_buffer = vk_device_proc<PFN_vkResetCommandBuffer>(m_vk_get_device_proc_addr, m_vk_device, "vkResetCommandBuffer");
    m_vk_begin_command_buffer = vk_device_proc<PFN_vkBeginCommandBuffer>(m_vk_get_device_proc_addr, m_vk_device, "vkBeginCommandBuffer");
    m_vk_end_command_buffer = vk_device_proc<PFN_vkEndCommandBuffer>(m_vk_get_device_proc_addr, m_vk_device, "vkEndCommandBuffer");
    m_vk_cmd_pipeline_barrier = vk_device_proc<PFN_vkCmdPipelineBarrier>(m_vk_get_device_proc_addr, m_vk_device, "vkCmdPipelineBarrier");
    m_vk_cmd_clear_color_image = vk_device_proc<PFN_vkCmdClearColorImage>(m_vk_get_device_proc_addr, m_vk_device, "vkCmdClearColorImage");
    m_vk_cmd_copy_buffer_to_image = vk_device_proc<PFN_vkCmdCopyBufferToImage>(m_vk_get_device_proc_addr, m_vk_device, "vkCmdCopyBufferToImage");
    m_vk_cmd_blit_image = vk_device_proc<PFN_vkCmdBlitImage>(m_vk_get_device_proc_addr, m_vk_device, "vkCmdBlitImage");
    m_vk_queue_submit = vk_device_proc<PFN_vkQueueSubmit>(m_vk_get_device_proc_addr, m_vk_device, "vkQueueSubmit");
    m_vk_queue_wait_idle = vk_device_proc<PFN_vkQueueWaitIdle>(m_vk_get_device_proc_addr, m_vk_device, "vkQueueWaitIdle");
    m_vk_create_fence = vk_device_proc<PFN_vkCreateFence>(
        m_vk_get_device_proc_addr, m_vk_device, "vkCreateFence");
    m_vk_destroy_fence = vk_device_proc<PFN_vkDestroyFence>(
        m_vk_get_device_proc_addr, m_vk_device, "vkDestroyFence");
    m_vk_reset_fences = vk_device_proc<PFN_vkResetFences>(
        m_vk_get_device_proc_addr, m_vk_device, "vkResetFences");
    m_vk_wait_for_fences = vk_device_proc<PFN_vkWaitForFences>(
        m_vk_get_device_proc_addr, m_vk_device, "vkWaitForFences");
    m_vk_create_buffer = vk_device_proc<PFN_vkCreateBuffer>(m_vk_get_device_proc_addr, m_vk_device, "vkCreateBuffer");
    m_vk_destroy_buffer = vk_device_proc<PFN_vkDestroyBuffer>(m_vk_get_device_proc_addr, m_vk_device, "vkDestroyBuffer");
    m_vk_get_buffer_memory_requirements = vk_device_proc<PFN_vkGetBufferMemoryRequirements>(
        m_vk_get_device_proc_addr, m_vk_device, "vkGetBufferMemoryRequirements");
    m_vk_create_image = vk_device_proc<PFN_vkCreateImage>(m_vk_get_device_proc_addr, m_vk_device, "vkCreateImage");
    m_vk_destroy_image = vk_device_proc<PFN_vkDestroyImage>(m_vk_get_device_proc_addr, m_vk_device, "vkDestroyImage");
    m_vk_get_image_memory_requirements = vk_device_proc<PFN_vkGetImageMemoryRequirements>(
        m_vk_get_device_proc_addr, m_vk_device, "vkGetImageMemoryRequirements");
    m_vk_allocate_memory = vk_device_proc<PFN_vkAllocateMemory>(m_vk_get_device_proc_addr, m_vk_device, "vkAllocateMemory");
    m_vk_free_memory = vk_device_proc<PFN_vkFreeMemory>(m_vk_get_device_proc_addr, m_vk_device, "vkFreeMemory");
    m_vk_bind_buffer_memory = vk_device_proc<PFN_vkBindBufferMemory>(m_vk_get_device_proc_addr, m_vk_device, "vkBindBufferMemory");
    m_vk_bind_image_memory = vk_device_proc<PFN_vkBindImageMemory>(m_vk_get_device_proc_addr, m_vk_device, "vkBindImageMemory");
    m_vk_map_memory = vk_device_proc<PFN_vkMapMemory>(m_vk_get_device_proc_addr, m_vk_device, "vkMapMemory");
    m_vk_unmap_memory = vk_device_proc<PFN_vkUnmapMemory>(m_vk_get_device_proc_addr, m_vk_device, "vkUnmapMemory");
    if (m_vk_destroy_device == nullptr || m_vk_get_device_queue == nullptr || m_vk_create_command_pool == nullptr ||
        m_vk_destroy_command_pool == nullptr || m_vk_allocate_command_buffers == nullptr || m_vk_reset_command_buffer == nullptr ||
        m_vk_begin_command_buffer == nullptr || m_vk_end_command_buffer == nullptr || m_vk_cmd_pipeline_barrier == nullptr ||
        m_vk_cmd_clear_color_image == nullptr || m_vk_cmd_copy_buffer_to_image == nullptr || m_vk_cmd_blit_image == nullptr ||
        m_vk_queue_submit == nullptr || m_vk_queue_wait_idle == nullptr ||
        m_vk_create_fence == nullptr || m_vk_destroy_fence == nullptr ||
        m_vk_reset_fences == nullptr || m_vk_wait_for_fences == nullptr ||
        m_vk_create_buffer == nullptr ||
        m_vk_destroy_buffer == nullptr || m_vk_get_buffer_memory_requirements == nullptr || m_vk_create_image == nullptr ||
        m_vk_destroy_image == nullptr || m_vk_get_image_memory_requirements == nullptr || m_vk_allocate_memory == nullptr ||
        m_vk_free_memory == nullptr || m_vk_bind_buffer_memory == nullptr || m_vk_bind_image_memory == nullptr ||
        m_vk_map_memory == nullptr || m_vk_unmap_memory == nullptr) {
        log::write(log::Level::Warning, "OpenXR bridge could not resolve Vulkan device functions");
        return false;
    }
    m_vk_get_device_queue(m_vk_device, m_queue_family, 0, &m_vk_queue);
    if (m_vk_queue == VK_NULL_HANDLE) {
        log::write(log::Level::Warning, "OpenXR bridge could not acquire its graphics queue");
        return false;
    }
    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool_info.queueFamilyIndex = m_queue_family;
    const auto pool_result = m_vk_create_command_pool(m_vk_device, &pool_info, nullptr, &m_command_pool);
    if (pool_result != VK_SUCCESS) {
        log_vk_result("OpenXR bridge vkCreateCommandPool", pool_result);
        return false;
    }
    VkCommandBufferAllocateInfo command_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    command_info.commandPool = m_command_pool;
    command_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    command_info.commandBufferCount = 1;
    const auto command_result = m_vk_allocate_command_buffers(m_vk_device, &command_info, &m_command_buffer);
    if (command_result != VK_SUCCESS) {
        log_vk_result("OpenXR bridge vkAllocateCommandBuffers", command_result);
        return false;
    }
    VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    const auto fence_result =
        m_vk_create_fence(m_vk_device, &fence_info, nullptr, &m_submission_fence);
    if (fence_result != VK_SUCCESS) {
        log_vk_result("OpenXR bridge vkCreateFence", fence_result);
        return false;
    }
    if(m_compute_available && (GetEnvironmentVariableW(L"DETROITVR_STABLE_COLOR",nullptr,0) ||
        GetEnvironmentVariableW(L"DETROITVR_EXPAND_TILES",nullptr,0))) {
        if(!m_resolve.warm(m_vk_device,m_vk_get_device_proc_addr)) {
            m_resolve.release();
            log::write(log::Level::Warning,"OpenXR resolve warm-up unavailable; retry at scene allocation");
        }
    }
    return true;
}

bool OpenXRRuntime::create_session() {
    XrGraphicsBindingVulkan2KHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN2_KHR};
    binding.instance = m_vk_instance;
    binding.physicalDevice = m_vk_physical_device;
    binding.device = m_vk_device;
    binding.queueFamilyIndex = m_queue_family;
    binding.queueIndex = 0;
    XrSessionCreateInfo session_info{XR_TYPE_SESSION_CREATE_INFO};
    session_info.next = &binding;
    session_info.systemId = m_system_id;
    const auto session_result = m_create_session(m_instance, &session_info, &m_session);
    if (XR_FAILED(session_result)) {
        log_xr_result("xrCreateSession", session_result);
        m_session = XR_NULL_HANDLE;
        return false;
    }
    wchar_t motion[2]{};
    if(GetEnvironmentVariableW(L"DETROITVR_MOTION_MENU",motion,2)==1 && (motion[0]==L'1' || motion[0]==L'2')) {
        if(m_motion.setup(m_get_instance_proc_addr,m_instance,m_session,motion[0]==L'2',m_hp_controller,m_controller_profiles))
            log::write(log::Level::Info,m_motion.mode()==2 ?
                "OpenXR motion controls: settings, fresh game panels and opt-in foreground gameplay" :
                "OpenXR motion controls attached for DetroitVR settings only");
        else log::write(log::Level::Warning,"Motion controls unavailable; keyboard and gamepad unchanged");
    }
    PFN_xrGetDisplayRefreshRateFB read_rate{};
    float hz{};
    if(m_refresh_extension && resolve_xr(m_get_instance_proc_addr,m_instance,"xrGetDisplayRefreshRateFB",read_rate)
       && XR_SUCCEEDED(read_rate(m_session,&hz)) && hz>=1 && hz<=1000)
        m_refresh_hz.store(uint32_t(hz*10+0.5f),std::memory_order_relaxed);
    XrReferenceSpaceCreateInfo space_info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    space_info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    set_identity_pose(space_info.poseInReferenceSpace);
    const auto space_result = m_create_reference_space(m_session, &space_info, &m_local_space);
    if (XR_FAILED(space_result)) {
        log_xr_result("xrCreateReferenceSpace", space_result);
        return false;
    }
    space_info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    const auto view_space_result =
        m_create_reference_space(m_session, &space_info, &m_view_space);
    if (XR_FAILED(view_space_result)) {
        log_xr_result("xrCreateReferenceSpace(view)", view_space_result);
        return false;
    }
    {
        std::scoped_lock pose_lock{m_pose_mutex};
        ++m_private_session_epoch;
        ++m_private_space_epoch;
        m_private_camera_baselined = false;
        m_pose_display_time = 0;
        m_private_space_change_time = 0;
    }
    return true;
}

bool OpenXRRuntime::create_swapchains() {
    uint32_t view_count{};
    const auto count_result = m_enumerate_view_configuration_views(
        m_instance, m_system_id, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0, &view_count, nullptr);
    if (XR_FAILED(count_result) || view_count != m_swapchains.size()) {
        log_xr_result("xrEnumerateViewConfigurationViews", count_result);
        log::write(log::Level::Warning, "OpenXR bridge requires exactly two primary-stereo views");
        return false;
    }
    std::array<XrViewConfigurationView,2> views{};
    for (auto& view : views) view.type = XR_TYPE_VIEW_CONFIGURATION_VIEW;
    const auto views_result = m_enumerate_view_configuration_views(
        m_instance, m_system_id, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, view_count, &view_count, views.data());
    if (XR_FAILED(views_result) || view_count!=m_swapchains.size()) {
        log_xr_result("xrEnumerateViewConfigurationViews(list)", views_result);
        return false;
    }

    uint32_t format_count{};
    const auto format_count_result = m_enumerate_swapchain_formats(m_session, 0, &format_count, nullptr);
    if (XR_FAILED(format_count_result) || format_count == 0) {
        log_xr_result("xrEnumerateSwapchainFormats", format_count_result);
        return false;
    }
    std::vector<int64_t> formats(format_count);
    const auto formats_result = m_enumerate_swapchain_formats(m_session, format_count, &format_count, formats.data());
    if (XR_FAILED(formats_result) || !format_count || format_count>formats.size()) {
        log_xr_result("xrEnumerateSwapchainFormats(list)", formats_result);
        return false;
    }
    formats.resize(format_count);
#ifdef DETROITVR_TESTING
    if(m_test_legacy_rgba) std::erase_if(formats,[](int64_t f){
        return f!=VK_FORMAT_R8G8B8A8_SRGB && f!=VK_FORMAT_R8G8B8A8_UNORM;
    });
#endif
    m_color_format = xr_vk::color_format(formats);
    if (m_color_format == VK_FORMAT_UNDEFINED) {
        log::write(log::Level::Error, "OpenXR requires a primary stereo BGRA8 or RGBA8 UNORM/sRGB swapchain.");
        return false;
    }

    bool retry=false;
    if(create_eye_images(views,m_headset.scale,retry)) return true;
    if(!retry) return false;
    const auto format=m_color_format;
    destroy_swapchains();
    m_color_format=format;
    log::write(log::Level::Warning,"OpenXR: larger targets unavailable; retrying both eyes at 100%");
    return create_eye_images(views,100,retry);
}

bool OpenXRRuntime::create_eye_images(const std::array<XrViewConfigurationView,2>& views,unsigned scale,bool& retry) {
    for (uint32_t eye = 0; eye < m_swapchains.size(); ++eye) {
        auto& swapchain = m_swapchains[eye];
        swapchain.width = scaled_dimension(views[eye].recommendedImageRectWidth,
            std::min(m_limit_width,views[eye].maxImageRectWidth),scale);
        swapchain.height = scaled_dimension(views[eye].recommendedImageRectHeight,
            std::min(m_limit_height,views[eye].maxImageRectHeight),scale);
        if(!swapchain.width || !swapchain.height || swapchain.width>views[eye].maxImageRectWidth ||
           swapchain.height>views[eye].maxImageRectHeight) {
            log::write(log::Level::Error, "OpenXR reported invalid stereo view dimensions.");
            return false;
        }
        XrSwapchainCreateInfo create_info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        create_info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
        create_info.format = static_cast<int64_t>(m_color_format);
        // The bridge uploads with vkCmdBlitImage, whose source and destination
        // images must both be single-sampled. This matches hello_xr's Vulkan
        // backend rather than blindly using the runtime's render recommendation.
        create_info.sampleCount = 1;
        create_info.width = swapchain.width;
        create_info.height = swapchain.height;
        create_info.faceCount = 1;
        create_info.arraySize = 1;
        create_info.mipCount = 1;
        auto create_result = m_create_swapchain(m_session, &create_info, &swapchain.handle);
        if (XR_FAILED(create_result)) {
            swapchain.handle=XR_NULL_HANDLE;
            retry=scale>100 && (create_result==XR_ERROR_LIMIT_REACHED || create_result==XR_ERROR_OUT_OF_MEMORY);
            log_xr_result("xrCreateSwapchain(color+transfer)", create_result);
            return false;
        }
        uint32_t image_count{};
        auto image_count_result = m_enumerate_swapchain_images(swapchain.handle, 0, &image_count, nullptr);
        if (XR_FAILED(image_count_result) || image_count == 0) {
            log_xr_result("xrEnumerateSwapchainImages", image_count_result);
            return false;
        }
        swapchain.images.resize(image_count);
        for (auto& image : swapchain.images) image.type = XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR;
        const auto images_result = m_enumerate_swapchain_images(
            swapchain.handle,
            image_count,
            &image_count,
            reinterpret_cast<XrSwapchainImageBaseHeader*>(swapchain.images.data()));
        if (XR_FAILED(images_result) || !image_count || image_count>swapchain.images.size()) {
            log_xr_result("xrEnumerateSwapchainImages(list)", images_result);
            return false;
        }
        swapchain.images.resize(image_count);
    }
    {
        std::lock_guard lock{m_stats_mutex};
        m_headset.scale=uint8_t(scale);
        m_headset.enable2=m_vulkan_enable2;
        m_headset.rgba=m_color_format==VK_FORMAT_R8G8B8A8_UNORM || m_color_format==VK_FORMAT_R8G8B8A8_SRGB;
        for(size_t i=0;i<m_swapchains.size();++i) {
            m_headset.width[i]=m_swapchains[i].width;
            m_headset.height[i]=m_swapchains[i].height;
        }
    }
    std::ostringstream stream;
    stream << "OpenXR stereo swapchains created format=" << static_cast<int32_t>(m_color_format)
           << " size=" << m_swapchains[0].width << 'x' << m_swapchains[0].height
           << " right=" << m_swapchains[1].width << 'x' << m_swapchains[1].height << " requested=" << scale << '%';
    log::write(log::Level::Info, stream.str());
    return true;
}

bool OpenXRRuntime::initialize(uint8_t eye_scale) {
    if (ready()) {
        return true;
    }
    if (m_initialization_failed) {
        return false;
    }
    if(!valid_eye_scale(eye_scale)) return false;
    {
        std::lock_guard lock{m_stats_mutex};
        m_headset={};
        m_headset.scale=eye_scale;
    }
    const bool initialized = load_openxr_loader() && load_vulkan_loader() && create_instance() && create_vulkan_device() &&
        create_session() && create_swapchains();
    if (!initialized) {
        if (!m_failure_logged) {
            m_failure_logged = true;
            log::write(log::Level::Warning, "OpenXR bridge initialization failed; Detroit remains on its desktop path");
        }
        m_initialization_failed = true;
        shutdown();
    }
    return initialized;
}

bool OpenXRRuntime::poll_events() {
    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    for (;;) {
        const auto result = m_poll_event(m_instance, &event);
        if (result == XR_EVENT_UNAVAILABLE) {
            return true;
        }
        if (XR_FAILED(result)) {
            log_xr_result("xrPollEvent", result);
            m_motion.unfocus(m_session);
            revoke_private_eye_leases();
            return false;
        }
        if(m_refresh_extension && event.type==XR_TYPE_EVENT_DATA_DISPLAY_REFRESH_RATE_CHANGED_FB) {
            const auto hz=reinterpret_cast<const XrEventDataDisplayRefreshRateChangedFB*>(&event)->toDisplayRefreshRate;
            if(hz>=1 && hz<=1000) m_refresh_hz.store(uint32_t(hz*10+0.5f),std::memory_order_relaxed);
        }
        if(event.type==XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED &&
           reinterpret_cast<const XrEventDataInteractionProfileChanged*>(&event)->session==m_session)
            m_motion.profile_changed(m_session);
        if (event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
            const auto* changed = reinterpret_cast<const XrEventDataSessionStateChanged*>(&event);
            if (changed->session != m_session) {
                event = XrEventDataBuffer{XR_TYPE_EVENT_DATA_BUFFER};
                continue;
            }
            if(m_session_state!=changed->state) {
                std::ostringstream state;
                state<<"OpenXR session state "<<m_session_state<<" -> "<<changed->state
                     <<" visible="<<(changed->state==XR_SESSION_STATE_VISIBLE || changed->state==XR_SESSION_STATE_FOCUSED)
                     <<" focused="<<(changed->state==XR_SESSION_STATE_FOCUSED);
                log::write(log::Level::Info,state.str());
            }
            m_session_state = changed->state;
            if(m_session_state!=XR_SESSION_STATE_FOCUSED) {
                m_prediction.reset();
                m_motion.unfocus(m_session);
            }
            if(m_session_state==XR_SESSION_STATE_STOPPING || m_session_state==XR_SESSION_STATE_LOSS_PENDING ||
                m_session_state==XR_SESSION_STATE_EXITING || m_session_state==XR_SESSION_STATE_READY)
                m_display_clock={XR_TYPE_FRAME_STATE};
            if (m_session_state == XR_SESSION_STATE_READY && !m_session_running) {
                XrSessionBeginInfo begin_info{XR_TYPE_SESSION_BEGIN_INFO};
                begin_info.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                const auto begin_result = m_begin_session(m_session, &begin_info);
                if (XR_FAILED(begin_result)) {
                    log_xr_result("xrBeginSession", begin_result);
                    return false;
                }
                m_session_running = true;
                m_ui_anchor_valid = false;
                cancel_stock_ahead(true);
                reset_private_schedule();m_private_last_frame.reset();m_private_schedule_failed=false;
                m_presentation_ready.store(true, std::memory_order_release);
                log::write(log::Level::Info, "OpenXR session is running");
            } else if (m_session_state == XR_SESSION_STATE_STOPPING && m_session_running) {
                revoke_private_eye_leases();
                const auto end_result = m_end_session(m_session);
                if (XR_FAILED(end_result)) {
                    log_xr_result("xrEndSession", end_result);
                    return false;
                }
                m_session_running = false;
                m_ui_anchor_valid = false;
                cancel_stock_ahead(true);
                reset_private_schedule();m_private_last_frame.reset();
                m_presentation_ready.store(false, std::memory_order_release);
                clear_private_camera_frames();
                std::scoped_lock pose_lock{m_pose_mutex};
                ++m_private_space_epoch;
                m_pose_display_time = 0;
                m_private_camera_baselined = false;
            } else if (m_session_state == XR_SESSION_STATE_EXITING || m_session_state == XR_SESSION_STATE_LOSS_PENDING) {
                m_session_running = false;
                m_ui_anchor_valid = false;
                cancel_stock_ahead(true);
                reset_private_schedule();m_private_last_frame.reset();
                m_presentation_ready.store(false, std::memory_order_release);
                clear_private_camera_frames();
                return false;
            }
        } else if (event.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) {
            const auto* changed = reinterpret_cast<const XrEventDataReferenceSpaceChangePending*>(&event);
            if (changed->session == m_session && changed->referenceSpaceType == XR_REFERENCE_SPACE_TYPE_LOCAL) {
                cancel_stock_ahead();
                revoke_private_eye_leases();
                m_ui_anchor_valid = false;
                clear_private_camera_frames();
                std::scoped_lock pose_lock{m_pose_mutex};
                ++m_private_space_epoch;
                m_private_space_change_time = changed->changeTime;
                m_pose_display_time = 0;
                m_private_camera_baselined = false;
            }
        }
        event = XrEventDataBuffer{XR_TYPE_EVENT_DATA_BUFFER};
    }
}

bool OpenXRRuntime::wait_for_swapchain_image(
    XrSwapchain swapchain,
    const char* operation) {
    DVR_ZONE("XR wait swapchain");
    XrSwapchainImageWaitInfo wait_info{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
    wait_info.timeout = XR_INFINITE_DURATION;
    for (;;) {
        const auto result = stock_driver_wait(m_stock_ahead.has_value(),[&] {
            return m_wait_swapchain_image(swapchain, &wait_info);
        });
        if (result == XR_TIMEOUT_EXPIRED) {
            continue;
        }
        if (XR_SUCCEEDED(result)) {
            return true;
        }
        log_xr_result(operation, result);
        abort_session_after_swapchain_failure(operation);
        return false;
    }
}

void OpenXRRuntime::abort_session_after_swapchain_failure(
    const char* operation) {
    std::ostringstream stream;
    stream << operation
           << " cannot safely release an acquired swapchain image; "
              "tearing down the OpenXR session instead of risking invalid call order or incomplete GPU work";
    log::write(log::Level::Warning, stream.str());

    m_initialization_failed = true;
    m_presentation_ready.store(false, std::memory_order_release);
    if (m_vk_queue != VK_NULL_HANDLE && m_vk_queue_wait_idle != nullptr) {
        const auto result = m_vk_queue_wait_idle(m_vk_queue);
        if (result != VK_SUCCESS) {
            log_vk_result(
                "OpenXR swapchain-failure teardown vkQueueWaitIdle",
                result);
        }
    }
    destroy_session();
}

bool OpenXRRuntime::submit_openxr_commands_and_wait(
    const char* operation,const gpu::Handoff* handoff) {
    if (m_submission_fence == VK_NULL_HANDLE) {
        return false;
    }
    if (const auto result =
            m_vk_reset_fences(m_vk_device, 1, &m_submission_fence);
        result != VK_SUCCESS) {
        log_vk_result("OpenXR bridge vkResetFences", result);
        return false;
    }

    VkSubmitInfo submit_info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit_info.commandBufferCount = 1;
    submit_info.pCommandBuffers = &m_command_buffer;
    if(handoff) handoff->attach(submit_info);
    if (const auto result = stock_driver_wait(m_pair_pacing && m_stock_ahead.has_value(),[&] {
            return m_vk_queue_submit(m_vk_queue, 1, &submit_info, m_submission_fence);
        });
        result != VK_SUCCESS) {
        log_vk_result(operation, result);
        return false;
    }
    if (const auto result = stock_driver_wait(m_stock_ahead.has_value(),[&] {
            DVR_ZONE("XR upload fence");
            return m_vk_wait_for_fences(m_vk_device,1,&m_submission_fence,VK_TRUE,UINT64_MAX);
        });
        result != VK_SUCCESS) {
        log_vk_result(operation, result);
        return false;
    }
    return true;
}

bool OpenXRRuntime::clear_swapchain_image(VkImage image) {
    if (m_vk_reset_command_buffer(m_command_buffer, 0) != VK_SUCCESS) {
        return false;
    }
    VkCommandBufferBeginInfo begin_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (const auto result = m_vk_begin_command_buffer(m_command_buffer, &begin_info); result != VK_SUCCESS) {
        log_vk_result("OpenXR bridge vkBeginCommandBuffer", result);
        return false;
    }
    VkImageMemoryBarrier to_transfer{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    to_transfer.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    to_transfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    to_transfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_transfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_transfer.image = image;
    to_transfer.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    to_transfer.subresourceRange.baseMipLevel = 0;
    to_transfer.subresourceRange.levelCount = 1;
    to_transfer.subresourceRange.baseArrayLayer = 0;
    to_transfer.subresourceRange.layerCount = 1;
    m_vk_cmd_pipeline_barrier(
        m_command_buffer,
        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        0,
        0,
        nullptr,
        0,
        nullptr,
        1,
        &to_transfer);
    const VkClearColorValue color{{0.01f, 0.08f, 0.42f, 1.0f}};
    m_vk_cmd_clear_color_image(
        m_command_buffer, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &to_transfer.subresourceRange);
    VkImageMemoryBarrier to_color = to_transfer;
    to_color.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    to_color.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    m_vk_cmd_pipeline_barrier(
        m_command_buffer,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        0,
        0,
        nullptr,
        0,
        nullptr,
        1,
        &to_color);
    if (const auto result = m_vk_end_command_buffer(m_command_buffer); result != VK_SUCCESS) {
        log_vk_result("OpenXR bridge vkEndCommandBuffer", result);
        return false;
    }
    return submit_openxr_commands_and_wait(
        "OpenXR smoke clear submission");
}

void OpenXRRuntime::destroy_game_scene_capture(bool final_device_release) {
    clear_private_camera_frames();
    auto& capture = m_game_scene_capture;
    if (capture.queue != VK_NULL_HANDLE && capture.queue_wait_idle != nullptr) {
        capture.queue_wait_idle(capture.queue);
    }
    destroy_stock_readbacks(!final_device_release);
    if (capture.mapped != nullptr && capture.unmap_memory != nullptr && capture.device != VK_NULL_HANDLE &&
        capture.memory != VK_NULL_HANDLE) {
        capture.unmap_memory(capture.device, capture.memory);
    }
    if (capture.submission_fence != VK_NULL_HANDLE &&
        capture.destroy_fence != nullptr &&
        capture.device != VK_NULL_HANDLE) {
        capture.destroy_fence(
            capture.device, capture.submission_fence, nullptr);
    }
    if (capture.ready_semaphore != VK_NULL_HANDLE && capture.destroy_semaphore != nullptr && capture.device != VK_NULL_HANDLE) {
        capture.destroy_semaphore(capture.device, capture.ready_semaphore, nullptr);
    }
    if (capture.command_pool != VK_NULL_HANDLE && capture.destroy_command_pool != nullptr && capture.device != VK_NULL_HANDLE) {
        capture.destroy_command_pool(capture.device, capture.command_pool, nullptr);
    }
    if (capture.buffer != VK_NULL_HANDLE && capture.destroy_buffer != nullptr && capture.device != VK_NULL_HANDLE) {
        capture.destroy_buffer(capture.device, capture.buffer, nullptr);
    }
    if (capture.memory != VK_NULL_HANDLE && capture.free_memory != nullptr && capture.device != VK_NULL_HANDLE) {
        capture.free_memory(capture.device, capture.memory, nullptr);
    }
    capture = {};
    for (auto& bytes : m_sequential_scene_bytes) {
        bytes.clear();
    }
    for (auto& bytes : m_pending_sequential_scene_bytes) {
        bytes.clear();
    }
    m_sequential_scene_valid = {};
    m_pending_sequential_scene_valid = {};
    m_pending_sequential_projection_valid = false;
    m_sequential_projection_valid = false;
    m_sequential_pair_generation = 0;
    m_sequential_scene_logged = false;
    m_sequential_pair_metrics_logged = false;
    m_sequential_unproven_pair_logged = false;
    m_mono_aspect_fit_logged = false;
}

void OpenXRRuntime::destroy_scene_upload() {
    if (m_vk_queue != VK_NULL_HANDLE && m_vk_queue_wait_idle != nullptr) {
        m_vk_queue_wait_idle(m_vk_queue);
    }
    m_resolve.release_images();
    if (m_scene_upload.mapped != nullptr && m_vk_unmap_memory != nullptr && m_vk_device != VK_NULL_HANDLE &&
        m_scene_upload.buffer_memory != VK_NULL_HANDLE) {
        m_vk_unmap_memory(m_vk_device, m_scene_upload.buffer_memory);
    }
    if (m_scene_upload.image != VK_NULL_HANDLE && m_vk_destroy_image != nullptr && m_vk_device != VK_NULL_HANDLE) {
        m_vk_destroy_image(m_vk_device, m_scene_upload.image, nullptr);
    }
    if (m_scene_upload.image_memory != VK_NULL_HANDLE && m_vk_free_memory != nullptr && m_vk_device != VK_NULL_HANDLE) {
        m_vk_free_memory(m_vk_device, m_scene_upload.image_memory, nullptr);
    }
    if (m_scene_upload.buffer != VK_NULL_HANDLE && m_vk_destroy_buffer != nullptr && m_vk_device != VK_NULL_HANDLE) {
        m_vk_destroy_buffer(m_vk_device, m_scene_upload.buffer, nullptr);
    }
    if (m_scene_upload.buffer_memory != VK_NULL_HANDLE && m_vk_free_memory != nullptr && m_vk_device != VK_NULL_HANDLE) {
        m_vk_free_memory(m_vk_device, m_scene_upload.buffer_memory, nullptr);
    }
    m_scene_upload = {};
}

bool OpenXRRuntime::create_scene_upload(VkExtent2D extent, VkFormat format) {
    if (m_scene_upload.buffer != VK_NULL_HANDLE && m_scene_upload.image != VK_NULL_HANDLE && m_scene_upload.mapped != nullptr &&
        m_scene_upload.extent.width == extent.width && m_scene_upload.extent.height == extent.height &&
        m_scene_upload.format == format) {
        return true;
    }
    destroy_scene_upload();
    if (!supports_cpu_scene_copy(format) || !supports_cpu_scene_copy(m_color_format) || m_vk_device == VK_NULL_HANDLE || m_vk_physical_device == VK_NULL_HANDLE ||
        m_vk_get_memory_properties == nullptr) {
        return false;
    }

    const auto properties_for=vk_instance_proc<PFN_vkGetPhysicalDeviceFormatProperties>(
        m_vk_get_instance_proc_addr,m_vk_instance,"vkGetPhysicalDeviceFormatProperties");
    if(!properties_for) return false;
    const auto upload_format=xr_vk::transfer_format(format,m_color_format);
    VkFormatProperties src{}, dst{};
    properties_for(m_vk_physical_device,upload_format,&src);
    properties_for(m_vk_physical_device,m_color_format,&dst);
    constexpr VkFormatFeatureFlags required=VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    if((src.optimalTilingFeatures & required)!=required || !(dst.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT)) {
        log::write(log::Level::Error,"OpenXR GPU does not support the stereo color blit.");
        return false;
    }

    const auto byte_size = scene_byte_size(extent);
    if (byte_size == 0 || byte_size>SIZE_MAX/2) {
        return false;
    }
    VkPhysicalDeviceMemoryProperties properties{};
    m_vk_get_memory_properties(m_vk_physical_device, &properties);

    VkBufferCreateInfo buffer_info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    // One coherent staging slice per eye; one GPU submission per complete pair.
    buffer_info.size = 2*byte_size;
    buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    buffer_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (const auto result = m_vk_create_buffer(m_vk_device, &buffer_info, nullptr, &m_scene_upload.buffer); result != VK_SUCCESS) {
        log_vk_result("OpenXR scene upload vkCreateBuffer", result);
        destroy_scene_upload();
        return false;
    }
    VkMemoryRequirements buffer_requirements{};
    m_vk_get_buffer_memory_requirements(m_vk_device, m_scene_upload.buffer, &buffer_requirements);
    const auto host_memory_type = find_memory_type(
        buffer_requirements.memoryTypeBits,
        properties,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (host_memory_type == properties.memoryTypeCount) {
        log::write(log::Level::Warning, "OpenXR scene upload found no host-coherent Vulkan memory");
        destroy_scene_upload();
        return false;
    }
    VkMemoryAllocateInfo buffer_allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    buffer_allocation.allocationSize = buffer_requirements.size;
    buffer_allocation.memoryTypeIndex = host_memory_type;
    if (const auto result = m_vk_allocate_memory(m_vk_device, &buffer_allocation, nullptr, &m_scene_upload.buffer_memory); result != VK_SUCCESS ||
        m_vk_bind_buffer_memory(m_vk_device, m_scene_upload.buffer, m_scene_upload.buffer_memory, 0) != VK_SUCCESS ||
        m_vk_map_memory(m_vk_device, m_scene_upload.buffer_memory, 0, buffer_info.size, 0, &m_scene_upload.mapped) != VK_SUCCESS) {
        log::write(log::Level::Warning, "OpenXR scene upload could not allocate and map its staging buffer");
        destroy_scene_upload();
        return false;
    }

    VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = upload_format;
    wchar_t trial[2]{};
    const unsigned mode=GetEnvironmentVariableW(L"DETROITVR_RECONSTRUCTION",trial,2)==1 &&
        (trial[0]=='1' || trial[0]=='2') && atlas::single() ? unsigned(trial[0]-'0') : 0u;
    const auto target_width=std::min({extent.width,m_swapchains[0].width,m_swapchains[1].width});
    const auto target_height=mode ? std::max(extent.height,std::min({2u*extent.height,
        m_swapchains[0].height,m_swapchains[1].height})) : extent.height;
    image_info.extent = VkExtent3D{extent.width, target_height, 1};
    image_info.mipLevels = 1;
    image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
    image_info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (const auto result = m_vk_create_image(m_vk_device, &image_info, nullptr, &m_scene_upload.image); result != VK_SUCCESS) {
        log_vk_result("OpenXR scene upload vkCreateImage", result);
        destroy_scene_upload();
        return false;
    }
    VkMemoryRequirements image_requirements{};
    m_vk_get_image_memory_requirements(m_vk_device, m_scene_upload.image, &image_requirements);
    const auto device_memory_type = find_memory_type(
        image_requirements.memoryTypeBits, properties, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (device_memory_type == properties.memoryTypeCount) {
        log::write(log::Level::Warning, "OpenXR scene upload found no device-local Vulkan image memory");
        destroy_scene_upload();
        return false;
    }
    VkMemoryAllocateInfo image_allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    image_allocation.allocationSize = image_requirements.size;
    image_allocation.memoryTypeIndex = device_memory_type;
    if (const auto result = m_vk_allocate_memory(m_vk_device, &image_allocation, nullptr, &m_scene_upload.image_memory); result != VK_SUCCESS ||
        m_vk_bind_image_memory(m_vk_device, m_scene_upload.image, m_scene_upload.image_memory, 0) != VK_SUCCESS) {
        log::write(log::Level::Warning, "OpenXR scene upload could not allocate its transfer image");
        destroy_scene_upload();
        return false;
    }
    m_scene_upload.extent = extent;
    m_scene_upload.format = format;
    m_scene_upload.byte_size = byte_size;
    m_scene_upload.image_layout = VK_IMAGE_LAYOUT_UNDEFINED;
    const bool stable=GetEnvironmentVariableW(L"DETROITVR_STABLE_COLOR",nullptr,0)!=0;
    const bool expand=GetEnvironmentVariableW(L"DETROITVR_EXPAND_TILES",nullptr,0)!=0;
    if(m_compute_available && (stable || expand)) {
        const bool motion=stable && (mode==2 || GetEnvironmentVariableW(L"DETROITVR_REPROJECT",nullptr,0)!=0);
        const auto output_bytes=std::max<VkDeviceSize>(byte_size,4ull*target_width*target_height)+
            (mode==2 ? byte_size/2 : 0);
        bool prepared=m_resolve.prepare(m_vk_device,m_vk_get_device_proc_addr,properties,byte_size,motion,
                                        mode ? output_bytes : 0,
                                        mode==2 && GetEnvironmentVariableW(L"DETROITVR_FIDELITYFX",nullptr,0)!=0);
        if(mode && !prepared) {
            m_resolve.release_images();
            log::write(log::Level::Warning,"Native reconstruction unavailable; using legacy width filter");
            prepared=m_resolve.prepare(m_vk_device,m_vk_get_device_proc_addr,properties,byte_size,false);
        } else if(prepared) m_resolve.reconstruction_mode=mode;
        if(prepared) {
            m_resolve.temporal=stable;
            m_resolve.full_hud=GetEnvironmentVariableW(L"DETROITVR_FULL_HUD",nullptr,0)!=0;
            m_resolve.clarity=stable && GetEnvironmentVariableW(L"DETROITVR_CLARITY",nullptr,0)!=0;
            m_resolve.budget.adaptive=stable &&
                GetEnvironmentVariableW(L"DETROITVR_ADAPTIVE_COLOR",nullptr,0)!=0;
            m_resolve.expand=expand;
            auto profile=gpu::ResolveBudget::Profile::Auto;
            if(m_resolve.budget.adaptive) {
                wchar_t value[16]{};
                const auto length=GetEnvironmentVariableW(L"DETROITVR_PERF_PROFILE",value,16);
                if(length && length<16) {
                    const std::wstring_view setting(value,length);
                    if(setting==L"Quality") profile=gpu::ResolveBudget::Profile::Quality;
                    if(setting==L"Performance") profile=gpu::ResolveBudget::Profile::Performance;
                }
                wchar_t hz[5]{};
                const auto n=GetEnvironmentVariableW(L"DETROITVR_BUDGET_HZ",hz,5);
                if(n && n<5) for(unsigned rate : {45u,60u,72u,80u,90u,120u}) {
                    if(std::wstring_view(hz,n)==std::to_wstring(rate)) m_resolve.budget.reference_hz=rate;
                }
            }
            const bool wide=(extent.width==2688 && extent.height==1512) || (extent.width==3072 && extent.height==1728);
            m_resolve.budget.configure(profile,wide,m_resolve.reconstruction_mode==2,
                m_resolve.fx_requested && m_resolve.fidelity && target_width>extent.width/2);
            if(mode && m_resolve.reconstruction_mode) {
                std::ostringstream status;
                status<<"Native reconstruction: mode="<<mode<<" target="<<target_width<<'x'<<target_height
                      <<" outputBytes="<<m_resolve.output_bytes<<" history="<<bool(m_resolve.previous)
                      <<" wide="<<wide<<" profile="<<int(profile)<<" fullHud="<<m_resolve.full_hud
                      <<" fxRequested="<<m_resolve.fx_requested<<" fxReady="<<bool(m_resolve.fidelity);
                log::write(log::Level::Info,status.str());
            }
            if(motion && !mode) log::write(m_resolve.previous ? log::Level::Info : log::Level::Warning,m_resolve.previous ?
                "OpenXR Reproject: separate eye-local color histories enabled" :
                "OpenXR Reproject: no extra history allocation; using Adaptive instead");
            if(m_resolve.clarity)
                log::write(log::Level::Info,"OpenXR Clarity: eye-local detail filter enabled before temporal resolve");
            log::write(log::Level::Info,expand ?
                (stable ? "OpenXR stereo color resolve prepared: temporal + Native width" :
                          "OpenXR stereo color resolve prepared: Native width") :
                "OpenXR stereo color resolve prepared: temporal");
        } else {
            m_resolve.release();
            log::write(log::Level::Warning,"OpenXR stereo color resolve unavailable; keeping unfiltered output");
        }
    }
    return true;
}

bool OpenXRRuntime::prepare_scene_copy(const GameVulkanCopyContext& game, VkExtent2D extent, VkFormat format) {
    if (m_scene_copy_setup_failed || !supports_cpu_scene_copy(format) || game.physical_device == VK_NULL_HANDLE ||
        game.device == VK_NULL_HANDLE || game.queue == VK_NULL_HANDLE || game.get_device_proc_addr == nullptr ||
        game.get_memory_properties == nullptr || extent.width == 0 || extent.height == 0 || !create_scene_upload(extent, format)) {
        m_scene_copy_setup_failed = true;
        return false;
    }
    auto& capture = m_game_scene_capture;
    if (capture.buffer != VK_NULL_HANDLE && capture.mapped != nullptr && capture.device == game.device &&
        capture.extent.width == extent.width && capture.extent.height == extent.height && capture.format == format) {
        return true;
    }
    destroy_game_scene_capture();
    capture.device = game.device;
    capture.queue = game.queue;
    capture.queue_family = game.queue_family;
    capture.get_device_proc_addr = game.get_device_proc_addr;
    capture.create_buffer = vk_device_proc<PFN_vkCreateBuffer>(game.get_device_proc_addr, game.device, "vkCreateBuffer");
    capture.destroy_buffer = vk_device_proc<PFN_vkDestroyBuffer>(game.get_device_proc_addr, game.device, "vkDestroyBuffer");
    capture.get_buffer_memory_requirements = vk_device_proc<PFN_vkGetBufferMemoryRequirements>(
        game.get_device_proc_addr, game.device, "vkGetBufferMemoryRequirements");
    capture.allocate_memory = vk_device_proc<PFN_vkAllocateMemory>(game.get_device_proc_addr, game.device, "vkAllocateMemory");
    capture.free_memory = vk_device_proc<PFN_vkFreeMemory>(game.get_device_proc_addr, game.device, "vkFreeMemory");
    capture.bind_buffer_memory = vk_device_proc<PFN_vkBindBufferMemory>(game.get_device_proc_addr, game.device, "vkBindBufferMemory");
    capture.map_memory = vk_device_proc<PFN_vkMapMemory>(game.get_device_proc_addr, game.device, "vkMapMemory");
    capture.unmap_memory = vk_device_proc<PFN_vkUnmapMemory>(game.get_device_proc_addr, game.device, "vkUnmapMemory");
    capture.create_command_pool = vk_device_proc<PFN_vkCreateCommandPool>(game.get_device_proc_addr, game.device, "vkCreateCommandPool");
    capture.destroy_command_pool = vk_device_proc<PFN_vkDestroyCommandPool>(game.get_device_proc_addr, game.device, "vkDestroyCommandPool");
    capture.allocate_command_buffers = vk_device_proc<PFN_vkAllocateCommandBuffers>(game.get_device_proc_addr, game.device, "vkAllocateCommandBuffers");
    capture.reset_command_buffer = vk_device_proc<PFN_vkResetCommandBuffer>(game.get_device_proc_addr, game.device, "vkResetCommandBuffer");
    capture.begin_command_buffer = vk_device_proc<PFN_vkBeginCommandBuffer>(game.get_device_proc_addr, game.device, "vkBeginCommandBuffer");
    capture.end_command_buffer = vk_device_proc<PFN_vkEndCommandBuffer>(game.get_device_proc_addr, game.device, "vkEndCommandBuffer");
    capture.cmd_pipeline_barrier = vk_device_proc<PFN_vkCmdPipelineBarrier>(game.get_device_proc_addr, game.device, "vkCmdPipelineBarrier");
    capture.cmd_copy_image_to_buffer = vk_device_proc<PFN_vkCmdCopyImageToBuffer>(
        game.get_device_proc_addr, game.device, "vkCmdCopyImageToBuffer");
    capture.cmd_copy_buffer = vk_device_proc<PFN_vkCmdCopyBuffer>(
        game.get_device_proc_addr, game.device, "vkCmdCopyBuffer");
    capture.cmd_copy_buffer_to_image = vk_device_proc<PFN_vkCmdCopyBufferToImage>(
        game.get_device_proc_addr, game.device, "vkCmdCopyBufferToImage");
    capture.queue_submit = vk_device_proc<PFN_vkQueueSubmit>(game.get_device_proc_addr, game.device, "vkQueueSubmit");
    capture.queue_wait_idle = vk_device_proc<PFN_vkQueueWaitIdle>(game.get_device_proc_addr, game.device, "vkQueueWaitIdle");
    capture.create_fence = vk_device_proc<PFN_vkCreateFence>(
        game.get_device_proc_addr, game.device, "vkCreateFence");
    capture.destroy_fence = vk_device_proc<PFN_vkDestroyFence>(
        game.get_device_proc_addr, game.device, "vkDestroyFence");
    capture.reset_fences = vk_device_proc<PFN_vkResetFences>(
        game.get_device_proc_addr, game.device, "vkResetFences");
    capture.wait_for_fences = vk_device_proc<PFN_vkWaitForFences>(
        game.get_device_proc_addr, game.device, "vkWaitForFences");
    capture.get_fence_status = vk_device_proc<PFN_vkGetFenceStatus>(game.get_device_proc_addr,game.device,"vkGetFenceStatus");
    capture.free_command_buffers = vk_device_proc<PFN_vkFreeCommandBuffers>(game.get_device_proc_addr,game.device,"vkFreeCommandBuffers");
    capture.create_semaphore = vk_device_proc<PFN_vkCreateSemaphore>(game.get_device_proc_addr, game.device, "vkCreateSemaphore");
    capture.destroy_semaphore = vk_device_proc<PFN_vkDestroySemaphore>(game.get_device_proc_addr, game.device, "vkDestroySemaphore");
    if (capture.create_buffer == nullptr || capture.destroy_buffer == nullptr || capture.get_buffer_memory_requirements == nullptr ||
        capture.allocate_memory == nullptr || capture.free_memory == nullptr || capture.bind_buffer_memory == nullptr ||
        capture.map_memory == nullptr || capture.unmap_memory == nullptr || capture.create_command_pool == nullptr ||
        capture.destroy_command_pool == nullptr || capture.allocate_command_buffers == nullptr || capture.reset_command_buffer == nullptr ||
        capture.begin_command_buffer == nullptr || capture.end_command_buffer == nullptr || capture.cmd_pipeline_barrier == nullptr ||
        capture.cmd_copy_image_to_buffer == nullptr || capture.queue_submit == nullptr || capture.queue_wait_idle == nullptr ||
        capture.create_fence == nullptr || capture.destroy_fence == nullptr ||
        capture.reset_fences == nullptr || capture.wait_for_fences == nullptr ||
        capture.create_semaphore == nullptr || capture.destroy_semaphore == nullptr) {
        log::write(log::Level::Warning, "OpenXR scene copy could not resolve Detroit's required Vulkan functions");
        destroy_game_scene_capture();
        m_scene_copy_setup_failed = true;
        return false;
    }
    capture.byte_size = scene_byte_size(extent);
    VkBufferCreateInfo buffer_info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    buffer_info.size = capture.byte_size;
    buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    buffer_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (const auto result = capture.create_buffer(game.device, &buffer_info, nullptr, &capture.buffer); result != VK_SUCCESS) {
        log_vk_result("OpenXR game capture vkCreateBuffer", result);
        destroy_game_scene_capture();
        m_scene_copy_setup_failed = true;
        return false;
    }
    VkMemoryRequirements requirements{};
    capture.get_buffer_memory_requirements(game.device, capture.buffer, &requirements);
    VkPhysicalDeviceMemoryProperties properties{};
    game.get_memory_properties(game.physical_device, &properties);
    constexpr auto coherent_host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    // This buffer is read by the CPU, unlike the XR upload buffer.
    auto memory_type = find_memory_type(requirements.memoryTypeBits, properties, coherent_host | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    if (memory_type == properties.memoryTypeCount)
        memory_type = find_memory_type(requirements.memoryTypeBits, properties, coherent_host);
    if (memory_type == properties.memoryTypeCount) {
        log::write(log::Level::Warning, "OpenXR scene copy found no host-coherent Detroit Vulkan memory");
        destroy_game_scene_capture();
        m_scene_copy_setup_failed = true;
        return false;
    }
    VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = memory_type;
    if (capture.allocate_memory(game.device, &allocation, nullptr, &capture.memory) != VK_SUCCESS ||
        capture.bind_buffer_memory(game.device, capture.buffer, capture.memory, 0) != VK_SUCCESS ||
        capture.map_memory(game.device, capture.memory, 0, capture.byte_size, 0, &capture.mapped) != VK_SUCCESS) {
        log::write(log::Level::Warning, "OpenXR scene copy could not map its Detroit readback buffer");
        destroy_game_scene_capture();
        m_scene_copy_setup_failed = true;
        return false;
    }
    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool_info.queueFamilyIndex = capture.queue_family;
    VkCommandBufferAllocateInfo command_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    if (capture.create_command_pool(game.device, &pool_info, nullptr, &capture.command_pool) != VK_SUCCESS) {
        log::write(log::Level::Warning, "OpenXR scene copy could not create Detroit's command pool");
        destroy_game_scene_capture();
        m_scene_copy_setup_failed = true;
        return false;
    }
    command_info.commandPool = capture.command_pool;
    command_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    command_info.commandBufferCount = 1;
    VkSemaphoreCreateInfo semaphore_info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (capture.allocate_command_buffers(game.device, &command_info, &capture.command_buffer) != VK_SUCCESS ||
        capture.create_semaphore(game.device, &semaphore_info, nullptr, &capture.ready_semaphore) != VK_SUCCESS ||
        capture.create_fence(game.device, &fence_info, nullptr, &capture.submission_fence) != VK_SUCCESS) {
        log::write(log::Level::Warning, "OpenXR scene copy could not create Detroit's synchronization resources");
        destroy_game_scene_capture();
        m_scene_copy_setup_failed = true;
        return false;
    }
    capture.extent = extent;
    capture.format = format;
    std::ostringstream stream;
    stream << "OpenXR scene-copy staging is ready for Detroit " << extent.width << 'x' << extent.height
           << " format=" << static_cast<int32_t>(format)
           << " host_cached=" << ((properties.memoryTypes[memory_type].propertyFlags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) != 0)
           << "; desktop presentation remains synchronized";
    log::write(log::Level::Info, stream.str());
    return true;
}

bool OpenXRRuntime::capture_scene_from_game(
    VkImage source_image,
    uint32_t wait_count,
    const VkSemaphore* wait_semaphores,
    bool signal_present_ready) {
    return capture_scene_from_game_impl(source_image, wait_count, wait_semaphores, signal_present_ready, nullptr);
}

bool OpenXRRuntime::capture_scene_from_game_impl(VkImage source_image,
    uint32_t wait_count, const VkSemaphore* wait_semaphores,
    bool signal_present_ready, bool* submission_attempted,const StockReadback* async,MirrorCopy mirror) {
    if (submission_attempted) *submission_attempted = false;
    auto& capture = m_game_scene_capture;
    const auto command=async ? async->command : capture.command_buffer;
    const auto buffer=async ? async->buffer : capture.buffer;
    const auto mapped=async ? async->mapped : capture.mapped;
    const auto fence=async ? async->fence : capture.submission_fence;
    const auto ready=async ? async->ready : capture.ready_semaphore;
    const bool readback=mirror!=MirrorCopy::RestoreOnly;
    const bool save_left=mirror==MirrorCopy::SaveLeft;
    const bool restore=mirror==MirrorCopy::RestoreAfterRight || !readback;
    if(mirror!=MirrorCopy::None && (!async || !m_stock_spectator.bound || !capture.cmd_copy_buffer_to_image))
        return false;
    if (m_scene_copy_setup_failed ||
        source_image == VK_NULL_HANDLE || (readback && (buffer == VK_NULL_HANDLE || mapped == nullptr)) ||
        command == VK_NULL_HANDLE || (signal_present_ready && ready == VK_NULL_HANDLE) || fence == VK_NULL_HANDLE ||
        (wait_count != 0 && wait_semaphores == nullptr)) {
        return false;
    }
    if (capture.reset_command_buffer(command, 0) != VK_SUCCESS) {
        return false;
    }
    VkCommandBufferBeginInfo begin_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (capture.begin_command_buffer(command, &begin_info) != VK_SUCCESS) {
        return false;
    }
#ifdef DETROITVR_PROFILE
    if(async && readback) async->timing.begin(command,profile::connected());
#endif
    VkImageSubresourceRange range{};
    range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    range.levelCount = 1;
    range.layerCount = 1;
    VkImageMemoryBarrier source_to_copy{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    source_to_copy.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    source_to_copy.dstAccessMask = readback ? VK_ACCESS_TRANSFER_READ_BIT : VK_ACCESS_TRANSFER_WRITE_BIT;
    source_to_copy.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    source_to_copy.newLayout = readback ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    source_to_copy.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    source_to_copy.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    source_to_copy.image = source_image;
    source_to_copy.subresourceRange = range;
    // All spectator operations use this same graphics queue. Order reuse of
    // the device-local copy even when its previous reader was another slot.
    VkBufferMemoryBarrier spectator{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    spectator.srcAccessMask=VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_TRANSFER_WRITE_BIT;
    spectator.dstAccessMask=save_left ? VK_ACCESS_TRANSFER_WRITE_BIT : VK_ACCESS_TRANSFER_READ_BIT;
    spectator.srcQueueFamilyIndex=spectator.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    spectator.buffer=m_stock_spectator.buffer;
    spectator.size=capture.byte_size;
    capture.cmd_pipeline_barrier(
        command,
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        0,
        0,
        nullptr,
        mirror!=MirrorCopy::None ? 1u : 0u,
        &spectator,
        1,
        &source_to_copy);
    VkBufferImageCopy copy_region{};
    copy_region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    copy_region.imageSubresource.layerCount = 1;
    copy_region.imageExtent = VkExtent3D{capture.extent.width, capture.extent.height, 1};
    auto* lane=async && async->gpu_copy && readback ? async->lane.get() : nullptr;
    gpu::Regions probes;
    if(lane) {
        if(lane->phase==gpu::Lane::Phase::Returned)
            gpu::Lane::transfer(lane->game,capture.cmd_pipeline_barrier,command,true,VK_ACCESS_TRANSFER_WRITE_BIT);
        capture.cmd_copy_image_to_buffer(command,source_image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            lane->game.buffer,1,&copy_region);
        if(lane->guides && async->guides.depth) {
            const VkBufferCopy depthCopy{0,capture.byte_size,capture.byte_size};
            capture.cmd_copy_buffer(command,async->guides.depth->buffer,lane->game.buffer,1,&depthCopy);
            if(async->guides.velocity) {
                const VkBufferCopy motionCopy{0,2*capture.byte_size,capture.byte_size};
                capture.cmd_copy_buffer(command,async->guides.velocity->buffer,lane->game.buffer,1,&motionCopy);
            }
        }
        gpu::Lane::transfer(lane->game,capture.cmd_pipeline_barrier,command,false,VK_ACCESS_TRANSFER_WRITE_BIT);
    }
    if(lane && !async->export_atlas && probes.make(capture.extent,atlas::single()))
        capture.cmd_copy_image_to_buffer(command,source_image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            buffer,probes.count,probes.copies.data());
    else if(readback)
        capture.cmd_copy_image_to_buffer(command,source_image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            buffer,1,&copy_region);
    if(save_left)
        capture.cmd_copy_image_to_buffer(command,source_image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            spectator.buffer,1,&copy_region);
    if(restore) {
        // Read the *real* right eye into its own XR staging buffer first.
        // Only the image about to be shown on the monitor is replaced.
        if(readback) {
            auto to_write=source_to_copy;
            to_write.srcAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
            to_write.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
            to_write.oldLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            to_write.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            capture.cmd_pipeline_barrier(command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                0,0,nullptr,0,nullptr,1,&to_write);
        }
        capture.cmd_copy_buffer_to_image(command,spectator.buffer,source_image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            1,&copy_region);
    }
    VkImageMemoryBarrier source_to_present = source_to_copy;
    source_to_present.srcAccessMask = restore ? VK_ACCESS_TRANSFER_WRITE_BIT : VK_ACCESS_TRANSFER_READ_BIT;
    source_to_present.dstAccessMask = 0;
    source_to_present.oldLayout = restore ? VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    source_to_present.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    VkBufferMemoryBarrier buffer_to_host{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    buffer_to_host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    buffer_to_host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    buffer_to_host.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    buffer_to_host.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    buffer_to_host.buffer = buffer;
    buffer_to_host.size = capture.byte_size;
    capture.cmd_pipeline_barrier(
        command,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
        0,
        0,
        nullptr,
        readback ? 1u : 0u,
        &buffer_to_host,
        1,
        &source_to_present);
#ifdef DETROITVR_PROFILE
    if(async && readback) async->timing.end(command);
#endif
    if (capture.end_command_buffer(command) != VK_SUCCESS) {
        return false;
    }
    std::vector<VkPipelineStageFlags> wait_stages(wait_count, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    VkSubmitInfo submit_info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit_info.waitSemaphoreCount = wait_count;
    submit_info.pWaitSemaphores = wait_semaphores;
    submit_info.pWaitDstStageMask = wait_stages.empty() ? nullptr : wait_stages.data();
    submit_info.commandBufferCount = 1;
    submit_info.pCommandBuffers = &command;
    submit_info.signalSemaphoreCount = signal_present_ready ? 1U : 0U;
    submit_info.pSignalSemaphores =
        signal_present_ready ? &ready : nullptr;
    std::array<VkSemaphore,2> signals{ready};
    std::vector<VkSemaphore> deps;
    if(lane) {
        if(lane->phase==gpu::Lane::Phase::Returned) {
            deps.assign(wait_semaphores,wait_semaphores+wait_count);
            deps.push_back(lane->game.returned);
            wait_stages.push_back(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
            submit_info.pWaitDstStageMask=wait_stages.data();
            submit_info.pWaitSemaphores=deps.data();
            ++submit_info.waitSemaphoreCount;
        }
        signals[1]=lane->game.ready;
        submit_info.pSignalSemaphores=signals.data();
        submit_info.signalSemaphoreCount=2;
    }
    if (const auto result = capture.reset_fences(
            capture.device, 1, &fence);
        result != VK_SUCCESS) {
        log_vk_result("OpenXR game capture vkResetFences", result);
        m_scene_copy_setup_failed = true;
        return false;
    }
    if (submission_attempted) *submission_attempted = true;
    if (const auto result = capture.queue_submit(
            capture.queue, 1, &submit_info,
            fence);
        result != VK_SUCCESS) {
        log_vk_result("OpenXR game capture vkQueueSubmit", result);
        m_scene_copy_setup_failed = true;
        return false;
    }
    if(lane) lane->phase=gpu::Lane::Phase::Offered;
    if (async) return true;
    if (const auto result = capture.wait_for_fences(
            capture.device, 1, &fence,
            VK_TRUE, UINT64_MAX);
        result != VK_SUCCESS) {
        log_vk_result("OpenXR game capture vkWaitForFences", result);
        m_scene_copy_setup_failed = true;
        return false;
    }
    return true;
}

bool OpenXRRuntime::capture_scene_from_game_for_eye(
    VkImage source_image,
    uint32_t wait_count,
    const VkSemaphore* wait_semaphores,
    uint32_t eye,
    bool signal_present_ready) {
    if (eye >= m_sequential_scene_bytes.size() ||
        !capture_scene_from_game(
            source_image,
            wait_count,
            wait_semaphores,
            signal_present_ready)) {
        return false;
    }

    const auto byte_size = static_cast<size_t>(m_game_scene_capture.byte_size);
    if (byte_size == 0 || m_game_scene_capture.mapped == nullptr) {
        return false;
    }
    if (eye == 0) {
        // A left eye always starts a new generation. Keep the last completed
        // pair untouched until both pending eyes have been captured.
        m_pending_sequential_scene_valid = {};
        m_pending_sequential_projection_valid = false;
        {
            std::scoped_lock pose_lock{m_pose_mutex};
            const auto valid_pose =
                m_eye_view_sequence != 0 &&
                (m_eye_state_flags &
                    XR_VIEW_STATE_ORIENTATION_VALID_BIT) != 0 &&
                (m_eye_state_flags &
                    XR_VIEW_STATE_POSITION_VALID_BIT) != 0;
            if (valid_pose) {
                for (uint32_t projection_eye{}; projection_eye < 2;
                     ++projection_eye) {
                    auto& projection =
                        m_pending_sequential_projection_views[projection_eye];
                    projection = XrView{XR_TYPE_VIEW};
                    projection.pose = m_eye_poses[projection_eye];
                    projection.fov = m_eye_fovs[projection_eye];
                }
                m_pending_sequential_projection_valid = true;
            }
        }
    }

    auto& target = m_pending_sequential_scene_bytes[eye];
    target.resize(byte_size);
    std::memcpy(target.data(), m_game_scene_capture.mapped, byte_size);
    m_pending_sequential_scene_valid[eye] = true;

    if (m_pending_sequential_scene_valid[0] &&
        m_pending_sequential_scene_valid[1] &&
        m_pending_sequential_scene_bytes[0].size() ==
            m_pending_sequential_scene_bytes[1].size()) {
        // Never promote an API-level camera adjustment to stereo unless the
        // completed game images prove that the submitted world draw changed.
        const auto* left = reinterpret_cast<const uint8_t*>(
            m_pending_sequential_scene_bytes[0].data());
        const auto* right = reinterpret_cast<const uint8_t*>(
            m_pending_sequential_scene_bytes[1].data());
        constexpr size_t kSampleStrideBytes = 64;
        uint64_t changed_samples{};
        uint64_t sample_count{};
        uint64_t absolute_rgb_delta{};
        for (size_t offset{}; offset + 2 < byte_size; offset += kSampleStrideBytes) {
            const auto blue = std::abs(static_cast<int>(left[offset]) - static_cast<int>(right[offset]));
            const auto green = std::abs(static_cast<int>(left[offset + 1]) - static_cast<int>(right[offset + 1]));
            const auto red = std::abs(static_cast<int>(left[offset + 2]) - static_cast<int>(right[offset + 2]));
            absolute_rgb_delta += static_cast<uint64_t>(blue + green + red);
            changed_samples += blue != 0 || green != 0 || red != 0;
            ++sample_count;
        }
        // A real camera transform affects a meaningful portion of the completed
        // frame. Sparse differences are object/material mutations and become
        // severe flicker when alternated as an eye pair.
        constexpr uint64_t kMinimumChangedSamplePercent = 1;
        const auto pair_is_sparse =
            sample_count == 0 ||
            changed_samples * 100 < sample_count * kMinimumChangedSamplePercent;
        if (pair_is_sparse) {
            // Preserve the last coherent pair. Clearing it here made the
            // compositor alternate between a new single eye and mono fallback.
            m_pending_sequential_scene_valid = {};
            m_pending_sequential_projection_valid = false;
            if (!m_sequential_unproven_pair_logged) {
                std::ostringstream stream;
                stream << "OpenXR rejected an unproven Detroit eye pair; completed-frame differences were too sparse"
                       << " sampled=" << sample_count
                       << " changed=" << changed_samples
                       << " changed_percent="
                       << (sample_count != 0
                               ? static_cast<double>(changed_samples) * 100.0 / static_cast<double>(sample_count)
                               : 0.0)
                       << ". Preserving mono fallback to prevent object breakup and flicker";
                log::write(
                    log::Level::Warning,
                    stream.str());
                m_sequential_unproven_pair_logged = true;
            }
        } else {
            for (uint32_t completed_eye{}; completed_eye < 2;
                 ++completed_eye) {
                m_sequential_scene_bytes[completed_eye].swap(
                    m_pending_sequential_scene_bytes[completed_eye]);
            }
            m_sequential_scene_valid = {true, true};
            m_pending_sequential_scene_valid = {};
            m_sequential_projection_valid =
                m_pending_sequential_projection_valid;
            if (m_pending_sequential_projection_valid) {
                m_sequential_projection_views =
                    m_pending_sequential_projection_views;
            }
            m_pending_sequential_projection_valid = false;
            ++m_sequential_pair_generation;
            if (!m_sequential_pair_metrics_logged) {
                m_sequential_pair_metrics_logged = true;
                std::ostringstream stream;
                stream
                    << "OpenXR sequential completed-pair diagnostic generation="
                    << m_sequential_pair_generation
                    << " sampled=" << sample_count
                    << " changed=" << changed_samples
                    << " mean_rgb_delta="
                    << (sample_count != 0
                            ? static_cast<double>(absolute_rgb_delta) /
                                (static_cast<double>(sample_count) * 3.0)
                            : 0.0);
                log::write(log::Level::Info, stream.str());
            }
        }
    }
    return true;
}

VkSemaphore OpenXRRuntime::scene_copy_ready_semaphore() const {
    return m_game_scene_capture.ready_semaphore;
}

OpenXRRuntime::ScheduledCameraFrame* OpenXRRuntime::stock_owner(uint64_t schedule) noexcept {
    return const_cast<ScheduledCameraFrame*>(std::as_const(*this).stock_owner(schedule));
}

const OpenXRRuntime::ScheduledCameraFrame* OpenXRRuntime::stock_owner(uint64_t schedule) const noexcept {
    if(!schedule) return nullptr;
    if(m_private_schedule && m_private_schedule->pose.schedule==schedule) return &*m_private_schedule;
    if(m_stock_ahead && m_stock_ahead->pose.schedule==schedule) return &*m_stock_ahead;
    if(m_atlas_tail && m_atlas_tail->pose.schedule==schedule) return &*m_atlas_tail;
    return nullptr;
}

void OpenXRRuntime::cancel_atlas_tail(bool session_ended) noexcept {
    if(!m_atlas_tail) return;
    if(!session_ended) trace_stock_pair(*m_atlas_tail,'A',StockPairTiming::Clock::now());
    retire_stock_turn(m_atlas_tail->pose.schedule);
    for(const auto& lease:m_atlas_tail->leases)
        if(lease) lease->live.store(false,std::memory_order_release);
    m_atlas_tail.reset();
}

void OpenXRRuntime::cancel_stock_ahead(bool session_ended) noexcept {
    cancel_atlas_tail(session_ended);
    if(!m_stock_ahead) return;
    if(m_stock_ahead->delivery_paced && !session_ended)
        trace_stock_pair(*m_stock_ahead,'A',StockPairTiming::Clock::now());
    retire_stock_turn(m_stock_ahead->pose.schedule);
    for(const auto& lease:m_stock_ahead->leases)
        if(lease) lease->live.store(false,std::memory_order_release);
    // A successful Wait still owes a Begin even when a camera goes away.
    if(session_ended || m_stock_ahead->delivery_paced) m_stock_ahead.reset();
    else m_stock_ahead->stock_cancelled=true;
}

void OpenXRRuntime::revoke_private_eye_leases() noexcept {
    if(m_private_schedule) retire_stock_turn(m_private_schedule->pose.schedule);
    if(m_private_schedule) for(const auto& lease:m_private_schedule->leases)
        if(lease) lease->live.store(false,std::memory_order_release);
}

void OpenXRRuntime::reset_private_schedule() noexcept {
    if(m_private_schedule && m_private_schedule->stock_lead_wake)
        m_private_schedule->stock_lead_wake->notify_one();
    revoke_private_eye_leases();
    if(m_private_schedule && m_private_schedule->shared_stock() && m_private_schedule->key.engine_frame) {
        const auto& frame=*m_private_schedule;
        auto& o=m_stock_outcomes;
        const auto& right=frame.leases[1];
        if(frame.stock_lead_us && (right || stock_single_source())) {
            // A producer that is not actually ahead cannot benefit from
            // pacing. Back off after two failed attempts rather than stall it.
            if(!frame.captured) {
                ++o.lead_missed;
                if(++m_stock_slow_leads>=2) {
                    m_stock_lead_retry=std::chrono::steady_clock::now()+std::chrono::seconds(1);
                    m_stock_slow_leads=0;
                }
            } else m_stock_slow_leads=0;
        }
        if(stock_single_source()) {
            if(!frame.leases[0]) ++o.no_left_lease;
        } else if(!right) {
            ++o.no_right;
            if(!frame.leases[0]) ++o.no_left_lease;
            else if(frame.stock_right) ++o.right_unclaimed;
        }
        else {
            ++o.selected_right;
            o.select_us+=frame.claim_us[1];
            const auto start=std::chrono::duration_cast<std::chrono::microseconds>(
                frame.stock_sampled.time_since_epoch()).count();
            std::array<uint64_t*,4> missing{&o.before_apply,&o.before_upload,&o.before_draw,&o.before_present};
            bool blocked=false;
            for(size_t n=0;n<right->reached.size();++n) {
                const auto at=right->reached[n].load(std::memory_order_relaxed);
                if(at && at>=start) {
                    ++o.right_progress[n].count;
                    o.right_progress[n].total_us+=at-start;
                } else if(!blocked && !(frame.stock_queued_eyes&2)) {
                    ++*missing[n];
                    blocked=true;
                }
            }
            if(!blocked && !(frame.stock_queued_eyes&2)) ++o.before_copy;
        }
    }
    m_private_schedule.reset();
}

XrDuration OpenXRRuntime::stock_age_limit() const noexcept {
    // The longer measurement window is only enabled for the isolated simulator.
    return m_measure_simulator_latency ? 350'000'000 : maximum_projection_pair_age;
}

// xrEndFrame references the last released image of each swapchain. Keep the
// original rendered poses, not this frame's tracking sample, for reprojection.
// A value (even false) means this frame has already been ended.
std::optional<bool> OpenXRRuntime::repeat_stock_projection_locked(const XrFrameState& frame) {
    if(!m_released_stock_projection || !frame.shouldRender || !presentation_ready()) return {};
    const auto& saved=*m_released_stock_projection;
    if(saved.session_epoch!=m_private_session_epoch || saved.space_epoch!=m_private_space_epoch ||
        saved.space!=m_local_space || saved.display_time<m_private_space_change_time ||
        frame.predictedDisplayTime<saved.display_time ||
        frame.predictedDisplayTime-saved.display_time>stock_age_limit() ||
        std::chrono::steady_clock::now()>=saved.expiry ||
        saved.views[0].subImage.swapchain!=m_swapchains[0].handle ||
        saved.views[1].subImage.swapchain!=m_swapchains[1].handle) {
        m_released_stock_projection.reset();return {};
    }
    XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    projection.space=saved.space;projection.viewCount=2;projection.views=saved.views.data();
    const bool show_settings=saved.settings && m_uploaded_settings_only && m_ui_image_ready &&
        m_settings_anchor && m_stock_menu_requested.load(std::memory_order_relaxed) &&
        m_settings_anchor_serial==m_settings_open_serial.load(std::memory_order_relaxed) &&
        saved.settings->subImage.swapchain==m_ui_swapchain.handle;
    StockMonoUi ui;
    const bool projected=show_settings && m_mono_project_ui && saved.settings_optics &&
        ui.project(*saved.settings,*saved.settings_optics,m_local_space,m_view_space,m_ui_width,m_ui_height);
    const XrCompositionLayerBaseHeader* layers[5]{
        reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection),
        projected ? reinterpret_cast<const XrCompositionLayerBaseHeader*>(&ui.layer) :
        show_settings ? reinterpret_cast<const XrCompositionLayerBaseHeader*>(&*saved.settings) : nullptr};
    XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};
    end.displayTime=frame.predictedDisplayTime;end.environmentBlendMode=m_environment_blend_mode;
    end.layerCount=show_settings ? 2U : 1U;end.layers=layers;
    std::array<XrCompositionLayerQuad,4> extras{};
    const bool extra=extra_layers(projection,end,layers,extras,false);
    const auto result=m_end_frame(m_session,&end);
    if(result==XR_SUCCESS) {++m_stock_outcomes.repeats;return true;}
    m_released_stock_projection.reset();
    if(extra && StockMonoUi::rejected(result)) {
        if(layers[0]==reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection)) m_guide_rejected=true;
        else m_screen_anchor.rejected=true;
        log_xr_result("Optional XR layer declined; returning to projection",result);
        return false;
    }
    if(projected && StockMonoUi::rejected(result)) {
        m_mono_project_ui=false;
        log_xr_result("Mono settings projection rejected; reverting to runtime quad",result);
        return false;
    }
    if(XR_FAILED(result)) {m_private_schedule_failed=true;clear_private_camera_frames();}
    return false;
}

bool OpenXRRuntime::close_private_schedule_empty() {
    if (!m_private_schedule) return false;
    if(m_private_schedule->delivery_paced) {
        // No frame has been started on the runtime. A missing camera or a
        // real menu transition must not translate into a zero-layer frame.
        ++m_stock_outcomes.render_skips;
        // Only an empty close retires a pair here. reset_private_schedule
        // also runs on the success path *before* the XR upload and EndFrame.
        trace_stock_pair(*m_private_schedule,m_private_schedule->leases[1] ? 'C' : 'N',
            StockPairTiming::Clock::now());
        reset_private_schedule();
        return true;
    }
    const auto time=m_private_schedule->state.predictedDisplayTime;
    const auto display=m_private_schedule->state;
    const auto pose=m_private_schedule->pose;
    const auto panel_views=m_private_schedule->stock_unfitted_views.value_or(pose.views);
    const bool stock=m_private_schedule->shared_stock();
    const bool recent_panel=m_stock_display_serial && m_stock_display_kind!=StockFrameKind::World &&
        std::chrono::steady_clock::now()-m_stock_panel_time<=std::chrono::milliseconds(250);
    const bool panel=m_private_schedule->shared_stock() && recent_panel &&
        (m_stock_panel_pending || m_ui_image_ready) &&
        pose.session_epoch==m_private_session_epoch && pose.space_epoch==m_private_space_epoch &&
        pose.display_time>=m_private_space_change_time && valid_camera_render_pose(pose);
    reset_private_schedule();
    if (!m_session_running || !ready()) return false;
    if (time<=0 || !m_end_frame) {m_private_schedule_failed=true;return false;}
    if(stock && (!panel || m_stock_display_kind==StockFrameKind::Recovery))
        if(auto result=repeat_stock_projection_locked(display)) return *result;
    if(panel) {
        m_stock_panel_pending=false;
        return end_quad_frame_locked(display,&panel_views);
    }
    XrFrameEndInfo info{XR_TYPE_FRAME_END_INFO};
    info.displayTime=time;info.environmentBlendMode=m_environment_blend_mode;
    if(stock && display.shouldRender) ++m_stock_outcomes.empty;
    const auto result=m_end_frame(m_session,&info);
    if (XR_FAILED(result)) {
        log_xr_result("xrEndFrame(private empty)",result);
        m_private_schedule_failed=true;clear_private_camera_frames();return false;
    }
    return true;
}

bool OpenXRRuntime::begin_private_camera_frame(const CameraFrameKey& key,CameraRenderPose& output, CameraRenderCadence cadence) {
    return begin_camera_frame(key,output,cadence,false);
}

StockFraming OpenXRRuntime::cycle_stock_framing(bool backwards) noexcept {
    auto old=m_stock_camera.load();
    CameraRequest next;
    do {
        next=old;
        next.framing=next_stock_framing(old.framing,backwards);
    } while(!m_stock_camera.compare_exchange_weak(old,next));
    return next.framing;
}

bool OpenXRRuntime::ScheduledCameraFrame::apply_stock_framing(StockFraming requested) noexcept {
    // Start from freshly located optics. Pacing must never imply a reading window.
    stock_framing=StockFraming::Full;
    stock_unfitted_views=pose.views;
    if(requested!=StockFraming::Full) {
        const auto window=requested==StockFraming::Wide ? StockHudWindow::Wide :
            delivery_paced ? StockHudWindow::Fitted : StockHudWindow::Standard;
        if(!fit_stock_dialogue(pose,window)) return false;
        stock_framing=requested;
    }
    if(stock_mono()) {
        mono_projection=StockMonoProjection::prepare(pose);
        return mono_projection.has_value();
    }
    return true;
}

void OpenXRRuntime::retire_stock_turn(uint64_t schedule) noexcept {
    std::lock_guard lock{m_turn_mutex};
    if(!m_stock_turn || m_stock_turn->pose.schedule!=schedule) return;
    m_stock_turn->revoke();
    m_stock_turn.reset();
    m_expected_right_tick.store(0,std::memory_order_release);
    m_turn_pending.store(false,std::memory_order_release);
}

bool OpenXRRuntime::begin_reserved_right(const CameraFrameKey& key,CameraRenderPose& pose,StockFraming* framing) {
    std::unique_lock lock{m_turn_mutex,std::try_to_lock};
    // The XR worker can be moving this exact turn from the inbox into
    // the schedule. Give only its expected successor a bounded retry.
    // Do not block on XR or convert a revoked right into a new left.
    if(!lock && key.engine_frame==m_expected_right_tick.load(std::memory_order_acquire)) {
        using Clock=std::chrono::steady_clock;
        const auto end=Clock::now()+std::chrono::microseconds(100);
        for(unsigned i=0;i<1024 && Clock::now()<end;++i) {
            for(unsigned j=0;j<16;++j) YieldProcessor();
            if(lock.try_lock()) break;
        }
    }
    if(!lock || !m_stock_turn || !presentation_ready() || m_private_schedule_failed || m_recenter_requested.load()) return false;
    auto& t=*m_stock_turn;
    const auto& left=t.left;
    if(!t.target.pair || t.claimed || (t.right && *t.right!=key) || key.frontend!=left.frontend || key.backend!=left.backend ||
        key.lifetime!=left.lifetime || key.scope<=left.scope || key.engine_frame<=left.engine_frame ||
        key.engine_frame-left.engine_frame!=1 || std::chrono::steady_clock::now()>=t.expiry) return false;
    t.right=key;
    m_expected_right_tick.store(0,std::memory_order_release);
    pose=t.pose;
    if(framing) *framing=t.framing;
    m_turn_pending.store(true,std::memory_order_release);
    ++m_turn_begins;
    m_stock_wake.notify_one();
    return true;
}

std::optional<OpenXRRuntime::AlternateEye> OpenXRRuntime::claim_reserved_eye(const CameraFrameKey& key,
    const CameraRenderPose& pose,const ScheduledEyeTarget& target,uint64_t previous_acquire) {
    std::unique_lock lock{m_turn_mutex,std::try_to_lock};
    if(!lock || !m_stock_turn || !presentation_ready() || m_private_schedule_failed || m_recenter_requested.load() ||
        !previous_acquire || previous_acquire==UINT64_MAX) return {};
    auto& t=*m_stock_turn;
    const auto now=std::chrono::steady_clock::now();
    if(t.claimed || now>=t.expiry || !same_camera_render_pose(t.pose,pose) ||
        !target.pair || target.pair!=t.pose.schedule) return {};
    const auto& a=t.target;
    if(t.left==key) {
        if(a.pair || t.right || !target.owner || !target.generation || !target.cut ||
            (t.predecessor && !t.predecessor->permits_successor(target)) || !target.queue || !target.swapchain ||
            !target.swapchain_generation || !target.width || !target.height || !target.format) return {};
        t.detached_left=std::make_shared<CameraRenderLease::State>(key,pose,CameraRenderCadence::AlternateSimulation,
            0,CameraLeaseDomain::StockOpenXR);
        t.target=target;
        t.left_us=std::chrono::duration_cast<std::chrono::microseconds>(now-t.sampled).count();
        m_expected_right_tick.store(stock_single_source() ? 0 : key.engine_frame+1,std::memory_order_release);
        m_turn_pending.store(true,std::memory_order_release);
        ++m_turn_left_claims;
        m_stock_wake.notify_one();
        return AlternateEye{CameraRenderLease(t.detached_left),a.pair,0,0};
    }
    if(t.right!=key ||
        a.pair!=target.pair || a.owner!=target.owner || a.generation!=target.generation || a.cut!=target.cut ||
        a.queue!=target.queue || a.swapchain!=target.swapchain || a.swapchain_generation!=target.swapchain_generation ||
        a.width!=target.width || a.height!=target.height || a.format!=target.format) return {};
    t.claimed=std::make_shared<CameraRenderLease::State>(key,pose,CameraRenderCadence::AlternateSimulation,
        1,CameraLeaseDomain::StockOpenXR);
    t.claim_us=std::chrono::duration_cast<std::chrono::microseconds>(now-t.sampled).count();
    m_turn_pending.store(true,std::memory_order_release);
    ++m_turn_claims;
    m_stock_wake.notify_one();
    return AlternateEye{CameraRenderLease(t.claimed),a.pair,1,0};
}

void OpenXRRuntime::adopt_stock_turn_locked() noexcept {
    if(!m_turn_pending.load(std::memory_order_acquire)) return;
    std::lock_guard lock{m_turn_mutex};
    if(!m_turn_pending.exchange(false) || !m_stock_turn) return;
    auto& t=*m_stock_turn;
    auto* s=stock_owner(t.pose.schedule);
    if(!s || s->stock_cancelled || s->captured || s->leases[1] || s->key!=t.left ||
        (t.detached_left ? (s->leases[0] || s->target || (s->captured_eyes&1)) : !s->leases[0]) ||
        (s->stock_right && s->stock_right!=t.right) || !same_camera_render_pose(t.pose,s->pose) ||
        t.pose.space_epoch!=m_private_space_epoch || t.pose.session_epoch!=m_private_session_epoch ||
        !presentation_ready() || m_private_schedule_failed || m_recenter_requested.load() ||
        std::chrono::steady_clock::now()>=t.expiry) {
        t.revoke();
        m_expected_right_tick.store(0,std::memory_order_release);
        m_stock_turn.reset();
        return;
    }
    if(t.detached_left) {
        if(t.predecessor && t.target.cut!=t.predecessor->cut) ++m_stock_outcomes.cut_left;
        if(m_released_stock_projection && m_released_stock_projection->cut!=t.target.cut)
            m_released_stock_projection.reset();
        s->target=t.target;
        s->leases[0]=std::move(t.detached_left);
        s->claim_us[0]=t.left_us;
        if(stock_single_source()) {
            m_stock_turn.reset();
            return;
        }
    }
    if(!t.right) return;
    s->stock_right=t.right;
    m_private_last_frame=t.right;
    m_stock_pose_interest_until=std::chrono::steady_clock::now()+stock_tick_interest;
    if(t.claimed) {
        s->leases[1]=std::move(t.claimed);
        s->claim_us[1]=t.claim_us;
        m_stock_turn.reset();
    }
}

std::unique_lock<std::mutex> OpenXRRuntime::try_stock_admission() {
    std::unique_lock frame{m_frame_call_mutex,std::try_to_lock};
    if(frame) {adopt_stock_turn_locked();return frame;}
    std::unique_lock gate{m_stock_admission_mutex,std::try_to_lock};
    if(!gate || !m_stock_admission_open) return {};
    ++m_stock_outcomes.borrowed;
    adopt_stock_turn_locked();
    return gate;
}

std::unique_lock<std::mutex> OpenXRRuntime::retry_stock_admission(bool right_turn) {
    // Only bridge a short worker handoff. No blocking lock, driver call or
    // fence wait while retrying; callers must revalidate the original ticket.
    using Clock=std::chrono::steady_clock;
    const auto end=Clock::now()+std::chrono::microseconds(right_turn ? 300 : 100);
    for(unsigned i=0;i<(right_turn ? 3072u : 1024u) && Clock::now()<end;++i) {
        for(unsigned j=0;j<16;++j) YieldProcessor();
        if(auto lock=try_stock_admission()) return lock;
    }
    return {};
}

void OpenXRRuntime::note_stock_cut(StockCut reason) noexcept {
    if(reason==StockCut::Rotation || reason==StockCut::Translation || reason==StockCut::History) {
        const auto now=std::chrono::steady_clock::now();
        if(single_display(stock_display_launch.load(std::memory_order_acquire)))
            native_timing::transition.mark(now);
        if(m_experience.load().comfort==3)
            m_comfort.cut(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count());
    }
    if(reason>StockCut::None && reason<StockCut::Count)
        m_stock_cuts[static_cast<size_t>(reason)].fetch_add(1,std::memory_order_relaxed);
}

bool OpenXRRuntime::begin_stock_camera_frame(const CameraFrameKey& key,CameraRenderPose& output,StockFraming* framing,
    bool defer_left) {
    return begin_camera_frame(key,output,CameraRenderCadence::AlternateSimulation,true,framing,defer_left);
}

bool OpenXRRuntime::stock_left_staged(const ScheduledCameraFrame& frame) const noexcept {
    const auto& left=m_private_pair.pending_left();
    return m_private_schedule && &frame==&*m_private_schedule && frame.stock_queued_eyes==1 &&
        frame.captured_eyes==1 && frame.target && left && frame.target->matches(*left) &&
        same_camera_render_pose(left->pose,frame.pose) && m_scene_upload.stock[0].schedule==frame.pose.schedule &&
        m_scene_upload.stock[0].pair==frame.target->pair;
}

std::chrono::microseconds OpenXRRuntime::stock_lead_budget(const CameraFrameKey& key,
    std::chrono::steady_clock::time_point now) const noexcept {
    using namespace std::chrono;
    if(!m_pair_pacing || !m_private_schedule || !m_stock_ahead || now<m_stock_lead_retry ||
        !m_stock_submit_thread || m_stock_submit_thread==GetCurrentThreadId()) return {};
    const auto& prior=*m_private_schedule;
    const auto& next=*m_stock_ahead;
    if(single_display(stock_display_launch.load(std::memory_order_acquire))) {
        // Native submits the *entire pair* from lease zero. On a cluster of
        // pre-submit misses let the renderer catch up before locating a new
        // head pose. No extra delay for isolated hitches, menu or camera cuts.
        const auto& base=prior.key;
        if(!m_stock_backlog.clustered || !m_stock_backlog.nearby(base,now) ||
           !prior.delivery_paced || !next.delivery_paced || !stock_world_context(prior) ||
           prior.stock_cancelled || prior.stock_lead_wake || prior.stock_right || prior.leases[1] ||
           !prior.leases[0] || !prior.leases[0]->live.load(std::memory_order_acquire) ||
           !prior.leases[0]->reached[size_t(CameraRenderLease::Milestone::Applied)].load(std::memory_order_relaxed) ||
           prior.captured || prior.stock_queued_eyes || prior.captured_eyes || next.stock_cancelled ||
           next.key.engine_frame || next.stock_tick_gap || next.stock_deferred_ticks || m_atlas_tail ||
           !next.stock_predecessor || !prior.target || next.stock_predecessor->pair!=prior.target->pair ||
           key.frontend!=base.frontend || key.lifetime!=base.lifetime || key.backend!=base.backend ||
           key.scope<=base.scope || key.engine_frame<=base.engine_frame || key.engine_frame-base.engine_frame!=1)
            return {};
        const auto guard=m_stock_delivery_budget.guard(prior.state.predictedDisplayPeriod);
        return native_lead_window(now,prior.stock_sampled,prior.stock_expiry,next.stock_expiry,guard,
                                  m_delivery_monitor.late_queue(now));
    }
    if(!prior.delivery_paced || !next.delivery_paced || !stock_world_context(prior) ||
        prior.stock_cancelled || prior.stock_lead_wake || !prior.stock_right || !prior.leases[0] || !prior.leases[1] ||
        prior.captured || prior.stock_queued_eyes || prior.captured_eyes ||
        !prior.leases[0]->live.load(std::memory_order_acquire) ||
        !prior.leases[1]->live.load(std::memory_order_acquire) ||
        !prior.leases[1]->reached[size_t(CameraRenderLease::Milestone::Applied)].load(std::memory_order_relaxed) ||
        next.stock_cancelled || next.key.engine_frame || next.stock_tick_gap || next.stock_deferred_ticks ||
        !next.stock_predecessor || !prior.target || next.stock_predecessor->pair!=prior.target->pair)
        return {};
    const auto& right=*prior.stock_right;
    if(key.frontend!=right.frontend || key.lifetime!=right.lifetime || key.backend!=right.backend ||
        key.scope<=right.scope || key.engine_frame<=right.engine_frame || key.engine_frame-right.engine_frame!=1)
        return {};
    const auto age=duration_cast<microseconds>(now-prior.stock_sampled);
    const auto spacing=microseconds(prior.claim_us[1]-prior.claim_us[0]);
    const auto guard=m_stock_delivery_budget.guard(prior.state.predictedDisplayPeriod);
    // Once L has queued, delaying the next camera also delays Detroit's
    // right submit. Only a genuinely outstanding L indicates producer lead.
    const auto tail=std::max(16'000us,spacing)+guard+6ms;
    const auto slack=duration_cast<microseconds>(std::min(prior.stock_expiry-tail,next.stock_expiry-5ms)-now);
    // Two recent missed handoffs on this camera are a warning at slower
    // tick rates: by 52 ms there may no longer be a safe window to trim.
    // Pace only a still-unlocated successor, never an already sampled eye.
    const bool backlog=m_stock_backlog.clustered && m_stock_backlog.nearby(prior.key,now);
    const auto budget=backlog ? std::min({age-40ms,slack,6'000us}) : std::min({age-52ms,slack,8'000us});
    return budget>=2ms ? budget : 0us;
}

std::chrono::microseconds OpenXRRuntime::stock_tail_budget(const CameraFrameKey& key,
        std::chrono::steady_clock::time_point now) const noexcept {
    if(m_legacy_pacing || !m_pair_pacing || !m_private_schedule || !m_stock_ahead || m_atlas_tail ||
       now<m_tail_retry || !m_stock_submit_thread || m_stock_submit_thread==GetCurrentThreadId() ||
       !single_display(stock_display_launch.load(std::memory_order_acquire))) return {};
    const auto& first=*m_private_schedule;
    const auto& second=*m_stock_ahead;
    const bool backlog=m_delivery_monitor.late_queue(now) && m_stock_backlog.clustered &&
                       m_stock_backlog.nearby(second.key,now);
    if((first.stock_queued_eyes!=1 && !(backlog && !first.stock_queued_eyes)) ||
       second.stock_queued_eyes || first.stock_lead_wake ||
       !first.delivery_paced || !second.delivery_paced || first.captured || second.captured ||
       first.stock_cancelled || second.stock_cancelled || !first.target || !second.target ||
       !first.leases[0] || !second.leases[0] || !stock_world_active(first) ||
       !first.leases[0]->live.load() || !second.leases[0]->live.load() ||
       !second.stock_predecessor || second.stock_predecessor->pair!=first.target->pair ||
       second.target->cut!=first.target->cut || key.engine_frame<=second.key.engine_frame ||
       key.engine_frame-second.key.engine_frame!=1 || key.scope<=second.key.scope ||
       key.frontend!=second.key.frontend || key.lifetime!=second.key.lifetime ||
       key.backend!=second.key.backend) return {};
    if(backlog && !first.stock_queued_eyes) {
        // Yield before the third locate to let the older render submit.
        // This uses only the existing queue notification, never a device wait.
        return native_lead_window(now,first.stock_sampled,first.stock_expiry,second.stock_expiry,
                                  m_stock_delivery_budget.guard(first.state.predictedDisplayPeriod),true);
    }
    return m_delivery_monitor.tail_window(now,first.stock_sampled,first.queued_us[0],first.stock_expiry);
}

bool OpenXRRuntime::begin_camera_frame(const CameraFrameKey& key,CameraRenderPose& output,
    CameraRenderCadence cadence,bool stock,StockFraming* framing,bool defer_left) {
    const auto arrived=std::chrono::steady_clock::now();
    if (!key.frontend || !key.lifetime || !key.scope || !key.backend || !key.engine_frame) return false;
    if (cadence != CameraRenderCadence::SameSimulation && cadence != CameraRenderCadence::AlternateSimulation) return false;
    auto frame_lock=stock ? try_stock_admission() : std::unique_lock{m_frame_call_mutex,std::try_to_lock};
    // A worker can be publishing the next unclaimed pose at this boundary.
    // Bridge only a short handoff in a visible world, never delay an expected
    // right turn. Acquiring the lock does not grant a pose: validate below.
    if(stock && !frame_lock && m_stock_world_visible.load(std::memory_order_acquire) &&
        !m_expected_right_tick.load(std::memory_order_acquire)) {
        ++m_stock_begin_retries;
        frame_lock=retry_stock_admission(false);
        if(frame_lock) ++m_stock_begin_acquired;
    }
    if(stock && !defer_left && frame_lock && frame_lock.mutex()==&m_frame_call_mutex) {
        const auto start=std::chrono::steady_clock::now();
        const auto tail_budget=stock_tail_budget(key,start);
        if(tail_budget.count()) {
            // Use the retirement notification, not a device/fence wait. No
            // references to a schedule may survive the unlock. Normal claim
            // below re-evaluates promotion, cut, generation and deadlines.
            auto wake=std::make_shared<StockCopyWake>();
            m_private_schedule->stock_lead_wake=wake;
            frame_lock.unlock();
            const bool woke=wake->wait_until(start+tail_budget);
            frame_lock=try_stock_admission();
            if(!frame_lock) frame_lock=retry_stock_admission(false);
            if(!frame_lock) {++m_stock_busy_begin;return false;}
            const auto elapsed=std::chrono::steady_clock::now()-start;
            auto& o=m_stock_outcomes;
            ++o.tail_paced;
            o.tail_woke+=woke;
            o.tail_wait_us+=std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count();
            if((!woke && tail_budget<=std::chrono::milliseconds(2)) ||
               elapsed>tail_budget+std::chrono::milliseconds(2)) {
                ++o.tail_busy;
                m_tail_retry=start+std::chrono::seconds(1);
            }
            if(m_recenter_requested.load()) return false;
        } else if(const auto budget=stock_lead_budget(key,start);budget.count()) {
            DVR_ZONE("Trim CPU lead before pose");
            const auto ticket=m_stock_ahead->pose.schedule;
            auto wake=std::make_shared<StockCopyWake>();
            m_private_schedule->stock_lead_wake=wake;
            frame_lock.unlock();
            // The next queue event (or retirement) interrupts the delay.
            // No driver call, fence wait or outstanding lock.
            const bool notified=wake->wait_until(start+budget);
            frame_lock=try_stock_admission();
            if(!frame_lock) frame_lock=retry_stock_admission(false);
            if(!frame_lock) { ++m_stock_busy_begin; return false; }
            const auto elapsed=std::chrono::steady_clock::now()-start;
            const auto us=std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count();
            auto& o=m_stock_outcomes;
            ++o.lead_samples;
            o.lead_arrivals+=notified;
            o.lead_total_us+=us;
            o.lead_max_us=std::max<int64_t>(o.lead_max_us,us);
            if(elapsed>budget+std::chrono::milliseconds(4))
                m_stock_lead_retry=start+std::chrono::seconds(1);
            // A promotion is allowed, a replacement or cancelled ticket is not.
            auto* next=stock_owner(ticket);
            if(!next || next->key.engine_frame || next->stock_cancelled || !next->delivery_paced ||
                m_recenter_requested.load()) return false;
            next->stock_lead_us=std::min<int64_t>(us,budget.count());
        }
    }
    if(stock && !frame_lock.owns_lock()) {
        if(!stock_single_source() && begin_reserved_right(key,output,framing)) return true;
        ++m_stock_busy_begin;
        DVR_MISS("AFR busy begin");
        // Remember interest even when a panel upload currently owns the XR
        // worker. Never block culling on the compositor or claim an old pose.
        m_stock_pose_interest_pending.store(true,std::memory_order_release);
        return false;
    }
    if (!frame_lock.owns_lock() || !ready() || m_local_space==XR_NULL_HANDLE || !m_poll_event || !m_wait_frame || !m_begin_frame ||
        !m_end_frame || !m_locate_views || m_private_schedule_failed) return false;
    if(!stock && (!poll_events() || !m_session_running || !presentation_ready())) return false;
    if(stock) {
        const auto now=std::chrono::steady_clock::now();
        if(m_stock_world_visible && m_stock_last_tick_frame && key.engine_frame>m_stock_last_tick_frame) {
            if(frame_lock.mutex()==&m_frame_call_mutex && !defer_left) {
                if(renew_idle_stock_tick(now)) ++m_stock_outcomes.idle_renewals;
                else if(!m_private_schedule && cadence==CameraRenderCadence::AlternateSimulation &&
                        atlas::enabled() && (!m_private_last_frame || key.scope>m_private_last_frame->scope) &&
                        restart_stock_tick_locked(now)) ++m_stock_outcomes.cold_restarts;
            }
            const auto us=std::chrono::duration_cast<std::chrono::microseconds>(now-m_stock_last_tick).count();
            const auto entry=std::chrono::duration_cast<std::chrono::microseconds>(arrived-m_stock_last_entry).count();
            const auto admission=std::chrono::duration_cast<std::chrono::microseconds>(now-arrived).count();
            if(entry>0 && m_stock_last_entry.time_since_epoch().count())
                m_stock_outcomes.entry_gap_us=std::max(m_stock_outcomes.entry_gap_us,uint64_t(entry));
            m_stock_outcomes.admission_us=std::max(m_stock_outcomes.admission_us,uint64_t(admission));
            DVR_PLOT("Camera update gap us",us);
            if(us>250000) DVR_MISS("Camera gap > 250 ms");
            if(us>m_stock_outcomes.max_tick_us) {
                m_stock_outcomes.max_tick_us=us;
                m_stock_outcomes.max_tick_frames=key.engine_frame-m_stock_last_tick_frame;
            }
        }
        m_stock_last_entry=arrived;
        m_stock_last_tick=now;
        m_stock_last_tick_frame=key.engine_frame;
        m_stock_pose_interest_until=now+stock_tick_interest;
        m_stock_wake.notify_one();
        // Don't lose a whole game frame when the display worker hasn't had
        // a turn yet. Delivery-paced prefetch only reserves an identity; it
        // never calls xrWaitFrame on Detroit's camera thread.
        if(stock_single_source() && !m_stock_ahead && m_private_schedule && m_private_schedule->delivery_paced &&
           m_private_schedule->leases[0] && key.engine_frame>m_private_schedule->key.engine_frame)
            prefetch_stock_frame_locked();
    }
    // During upload the predecessor has already been detached. Its
    // successor still owns a distinct Wait, pose, cut and WSI slots.
    const bool ahead=stock && m_stock_ahead && (!m_private_schedule ||
        (stock_single_source() && m_private_schedule->leases[0] && key.engine_frame>m_private_schedule->key.engine_frame) ||
        (m_private_schedule->stock_right && key.engine_frame>m_private_schedule->stock_right->engine_frame));
    const bool tail=ahead && stock_single_source() && m_stock_ahead->key.engine_frame &&
        key.engine_frame>m_stock_ahead->key.engine_frame;
    if(tail) {
        reserve_atlas_tail(key);
        if(!m_atlas_tail) return false;
    }
    if (m_private_schedule || ahead) {
        auto& pending=tail ? *m_atlas_tail : ahead ? *m_stock_ahead : *m_private_schedule;
        if (pending.shared_stock()!=stock || pending.cadence!=cadence || !pending.pose.schedule || pending.captured ||
            pending.pose.session_epoch!=m_private_session_epoch || pending.pose.space_epoch!=m_private_space_epoch)
            return false;
        if(stock) {
            if(pending.stock_cancelled || !presentation_ready() ||
                std::chrono::steady_clock::now()>=pending.stock_expiry) return false;
            if(!pending.key.engine_frame) {
                if(m_private_last_frame && key.scope<=m_private_last_frame->scope) return false;
                if(pending.stock_tick_gap && !stock_world_context(pending)) {
                    pending.stock_cancelled=true;
                    return false;
                }
                if(defer_left && pending.stock_deferred_ticks<2 && !m_recenter_requested.load()) {
                    // No camera has been touched. Bound even the unclaimed
                    // wait from its original start, never from the deferral.
                    if(!pending.stock_tick_gap)
                        pending.stock_expiry=std::max(pending.stock_expiry,
                            pending.stock_sampled+std::chrono::milliseconds(75));
                    ++pending.stock_deferred_ticks;
                    ++m_stock_outcomes.deferred_left;
                    return false;
                }
                // Locate at the last unowned boundary, never between the two
                // camera placements. Only early schedules already own a Begin.
                // Charge the locate itself against the real render deadline.
                auto sample=std::chrono::steady_clock::now();
                const auto first_sample=sample;
                CameraRenderPose fresh;
                if(!locate_stock_claim(pending,fresh,sample) ||
                    fresh.sequence<=pending.pose.sequence || fresh.space_epoch!=pending.pose.space_epoch ||
                    fresh.session_epoch!=pending.pose.session_epoch ||
                    std::chrono::steady_clock::now()>=pending.stock_expiry) {
                    pending.stock_cancelled=true;
                    return false;
                }
                ++m_stock_outcomes.latched;
                if(pending.stock_tick_gap) {
                    pending.stock_tick_gap=false;
                    ++m_stock_outcomes.tick_resumes;
                }
                m_stock_outcomes.reserved_total_us+=std::chrono::duration_cast<std::chrono::microseconds>(
                    first_sample-pending.stock_sampled).count();
                m_stock_outcomes.locate_total_us+=std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now()-first_sample).count();
                fresh.schedule=pending.pose.schedule;
                pending.pose=fresh;
                const auto request=m_stock_camera.load();
                const bool framed=pending.apply_stock_framing(request.framing);
                const auto calibration=m_comfort.apply(request.camera(),m_experience.load().comfort,
                    std::chrono::duration_cast<std::chrono::milliseconds>(sample.time_since_epoch()).count(),
                    m_stock_rmb.load(std::memory_order_relaxed));
                const bool calibrated=calibrate_stock_pair(pending.pose,calibration);
                if(stock_mono() && (!framed || !calibrated)) {
                    pending.stock_cancelled=true;
                    if(!m_native_optics_warning) {
                        log::write(log::Level::Warning,"Mono rejected invalid optical coverage or camera calibration.");
                        m_native_optics_warning=true;
                    }
                    return false;
                }
                pending.stock_sampled=sample;
                pending.key=key;m_private_last_frame=key;
                if(ahead) ++m_stock_outcomes.overlapped;
                pending.stock_expiry=pending.stock_sampled+std::chrono::nanoseconds(stock_age_limit());
                std::lock_guard turn{m_turn_mutex};
                if(!m_stock_turn) {
                    m_stock_turn=StockEyeTurn{key,pending.pose,{},sample,pending.stock_expiry,
                        pending.stock_framing};
                    m_stock_turn->predecessor=pending.stock_predecessor;
                }
            }
            if(key!=pending.key && pending.stock_right!=key) {
                if(stock_single_source()) return false;
                const auto& left=pending.key;
                if(!pending.stock_right && key.frontend==left.frontend && key.backend==left.backend &&
                    key.lifetime==left.lifetime && key.scope>left.scope && key.engine_frame>left.engine_frame &&
                    key.engine_frame-left.engine_frame>1) {
                    // A speculative or reordered callback cannot retire
                    // the reservation. Only its owner may cancel it.
                    ++m_stock_outcomes.skipped_successor;
                    return false;
                }
                if(pending.stock_right || !pending.leases[0] || key.frontend!=left.frontend ||
                    key.lifetime!=left.lifetime || key.backend!=left.backend || key.scope<=left.scope ||
                    key.engine_frame<=left.engine_frame || key.engine_frame-left.engine_frame!=1) return false;
                std::lock_guard turn{m_turn_mutex};
                if(m_stock_turn && m_stock_turn->pose.schedule==pending.pose.schedule) {
                    if(m_stock_turn->right && *m_stock_turn->right!=key) return false;
                    m_stock_turn->right=key;
                    m_expected_right_tick.store(0,std::memory_order_release);
                }
                pending.stock_right=key;m_private_last_frame=key;
            }
        } else if(pending.key!=key) return false;
        if(framing) *framing=pending.stock_framing;
        output=pending.pose;return true;
    }
    if(stock) {
        // A native render callback must not wait for the runtime's cadence.
        // The next eligible engine tick claims the worker's unowned sample.
        if((!m_private_last_frame || key.scope>m_private_last_frame->scope) && start_stock_worker_locked())
            m_stock_pose_requested=true;
        return false;
    }
    if ((m_private_last_frame && key.scope<=m_private_last_frame->scope) ||
        m_private_schedule_sequence==UINT64_MAX) return false;
    if(!prepare_camera_schedule_locked(key,cadence,false)) return false;
    output=m_private_schedule->pose;return true;
}

bool OpenXRRuntime::locate_stock_claim(ScheduledCameraFrame& frame,CameraRenderPose& pose,
        StockPosePrediction::Clock::time_point& sample) {
    using namespace std::chrono;
    if(!frame.delivery_paced) return locate_camera_pose_locked(frame.state.predictedDisplayTime,pose);
    const auto period=m_display_clock.predictedDisplayPeriod;
    frame.state.predictedDisplayPeriod=period;
    for(unsigned attempt=0;attempt<2;++attempt) {
        const auto base=stock_tracking_time(sample);
        if(!base || sample>=frame.stock_expiry) return false;
        frame.prediction={base};
        if(!attempt && !m_fixed_prediction && stock_world_context(frame) && !frame.stock_tick_gap &&
           m_session_state==XR_SESSION_STATE_FOCUSED)
            frame.prediction=m_prediction.target(base,period,frame.pose.space_epoch,sample);
        if(!locate_camera_pose_locked(frame.prediction.time(),pose,&frame.prediction)) return false;
        const auto now=steady_clock::now();
        if(!StockPosePrediction::stale(now-sample,period)) {
            frame.state.predictedDisplayTime=frame.prediction.time();
            frame.raw_left=pose.views[0].pose;
            return true;
        }
        // No camera owns the pair yet. A runtime stall may have swallowed
        // several ticks. Retry once within the SAME reservation, never on R.
        ++m_stock_outcomes.prediction.stale;
        m_prediction.reset();
        if(attempt || now+2ms>=frame.stock_expiry || stock_tracking_time(now)<=pose.display_time ||
            m_recenter_requested.load()) return false;
        ++m_stock_outcomes.prediction.retries;
        sample=now;
    }
    return false;
}

bool OpenXRRuntime::locate_camera_pose_locked(XrTime display_time,CameraRenderPose& pose,
        StockPosePrediction::Target* target) {
    std::array<XrView,2> views{XrView{XR_TYPE_VIEW},XrView{XR_TYPE_VIEW}};
    XrViewLocateInfo locate{XR_TYPE_VIEW_LOCATE_INFO};
    locate.viewConfigurationType=XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    locate.displayTime=display_time;locate.space=m_local_space;
    XrViewState state{XR_TYPE_VIEW_STATE};uint32_t count{};
    auto result=m_locate_views(m_session,&locate,&state,2,&count,views.data());
    if(result==XR_ERROR_TIME_INVALID && target && target->advance>0) {
        ++m_stock_outcomes.prediction.invalid;
        m_prediction.reject(std::chrono::steady_clock::now());
        target->advance=0;
        display_time=locate.displayTime=target->base;
        result=m_locate_views(m_session,&locate,&state,2,&count,views.data());
    }
    if(XR_FAILED(result) || count!=2) {
        log_xr_result("xrLocateViews(private early)",result);
        return false;
    }
    update_head_pose(views,state.viewStateFlags,display_time);
    std::scoped_lock pose_lock{m_pose_mutex};
    return private_camera_pose_locked(pose);
}

void OpenXRRuntime::audit_stock_prediction(const ScheduledCameraFrame& frame,
        StockPosePrediction::Clock::time_point now) {
    using namespace std::chrono;
    if(now<m_next_pose_audit || m_session_state!=XR_SESSION_STATE_FOCUSED ||
       (m_simulator_stop_file.empty() && !m_performance_requested.load(std::memory_order_relaxed)) ||
       !m_locate_views || frame.pose.space_epoch!=m_private_space_epoch || m_recenter_requested.load()) return;
    // Optional, read-only and after EndFrame. Never update the pose cache,
    // even when the runtime supplies a more accurate historical pose.
    XrViewLocateInfo info{XR_TYPE_VIEW_LOCATE_INFO};
    info.viewConfigurationType=XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    info.displayTime=frame.pose.display_time;info.space=m_local_space;
    XrViewState state{XR_TYPE_VIEW_STATE};
    uint32_t count{};
    std::array<XrView,2> views{XrView{XR_TYPE_VIEW},XrView{XR_TYPE_VIEW}};
    const auto result=stock_driver_wait(m_stock_ahead.has_value(),[&] {
        return m_locate_views(m_session,&info,&state,2,&count,views.data());
    });
    auto& report=m_stock_outcomes.prediction;
    constexpr auto valid=XR_VIEW_STATE_ORIENTATION_VALID_BIT|XR_VIEW_STATE_POSITION_VALID_BIT;
    if(result==XR_SUCCESS && count==2 && (state.viewStateFlags&frame.pose.flags&valid)==valid &&
        report.compare(frame.raw_left,views[0].pose)) {
        m_next_pose_audit=now+500ms;
    } else {
        ++report.unavailable;
        m_next_pose_audit=now+5s;
    }
}

bool OpenXRRuntime::stock_retry_matches(const ScheduledCameraFrame& s) const noexcept {
    if(!s.shared_stock() || (s.stock_cancelled && !s.stock_right_conflict) || !s.target || !s.stock_right ||
        !s.leases[0] || !s.leases[1] || !(s.stock_queued_eyes&1) ||
        !m_released_stock_projection || m_measure_simulator_latency ||
        m_stock_display_kind==StockFrameKind::Panel || m_recenter_requested.load()) return false;
    const auto& saved=*m_released_stock_projection;
    // Bound the gap *before* the claim, not the pair budget twice. This
    // grants one discard, never permission to display the previous pixels.
    return s.target->cut==saved.cut && s.pose.session_epoch==m_private_session_epoch &&
        s.pose.space_epoch==m_private_space_epoch && saved.session_epoch==s.pose.session_epoch &&
        saved.space_epoch==s.pose.space_epoch && saved.space==m_local_space &&
        s.pose.display_time>saved.display_time &&
        s.stock_sampled<=saved.expiry+std::chrono::milliseconds(75);
}

bool OpenXRRuntime::stock_world_context(const ScheduledCameraFrame& frame) const noexcept {
    return frame.shared_stock() && frame.state.shouldRender && frame.pose.schedule &&
        frame.pose.session_epoch==m_private_session_epoch && frame.pose.space_epoch==m_private_space_epoch &&
        m_stock_world_visible && m_stock_display_kind==StockFrameKind::World && !m_stock_panel_pending &&
        !m_measure_simulator_latency && !m_recenter_requested.load() &&
        m_session_running && !m_private_schedule_failed && presentation_ready();
}

bool OpenXRRuntime::stock_world_active(const ScheduledCameraFrame& frame) const noexcept {
    return stock_world_context(frame) && std::chrono::steady_clock::now()<m_stock_pose_interest_until;
}

bool OpenXRRuntime::renew_idle_stock_tick(std::chrono::steady_clock::time_point now) noexcept {
    // A camera can resume between expiry of an empty reservation and the
    // worker's next deadline check. Retire the identity here, not the tick.
    // No Begin, pose, lease, cut, pending copy or image may be extended.
    using namespace std::chrono;
    if(!m_pair_pacing || !m_private_schedule || m_stock_ahead || m_atlas_tail || m_private_pair_active ||
       !m_stock_pose_interest_until.time_since_epoch().count()) return false;
    auto& s=*m_private_schedule;
    const bool parked=s.stock_tick_gap || now>=m_stock_pose_interest_until+unclaimed_tick_grace;
    if(parked && (!single_display(stock_display_launch.load()) || !m_private_scheduling ||
       !m_stock_worker_active || m_turn_pending.load() || m_expected_right_tick.load() ||
       now<m_display_observed || now-m_display_observed>seconds(5) || stop_requested_locked())) return false;
    if(!s.delivery_paced || !stock_world_context(s) || s.stock_cancelled ||
       s.key.engine_frame || s.pose.sequence || s.target || s.stock_right || s.leases[0] || s.leases[1] ||
       s.captured || s.captured_eyes || s.stock_queued_eyes || now+1ms<s.stock_expiry) return false;
    ScheduledCameraFrame fresh;
    if(!reserve_stock_render_locked(fresh)) return false;
    if(parked) {
        // The worker can still own an expired, parked ticket at the first
        // returning tick. Replace it before Locate; never extend a pose.
        fresh.stock_tick_gap=true;
        ++m_stock_outcomes.warm_returns;
    } else {
        fresh.stock_predecessor=s.stock_predecessor;
        fresh.stock_deferred_ticks=s.stock_deferred_ticks;
    }
    s=std::move(fresh);
    return true;
}

bool OpenXRRuntime::restart_stock_tick_locked(std::chrono::steady_clock::time_point now) noexcept {
    // The worker may have retired during a long streaming stall. Don't wait an
    // extra engine frame to request an empty ticket. The normal claim must
    // still locate both eyes, without extrapolating the pre-cut pose.
    using namespace std::chrono;
    if(!m_pair_pacing || !m_private_scheduling || m_private_schedule || m_stock_ahead || m_atlas_tail ||
       m_private_pair_active || m_turn_pending.load() || m_expected_right_tick.load() ||
       !m_stock_pose_interest_until.time_since_epoch().count() ||
       now<m_stock_pose_interest_until+(single_display(stock_display_launch.load()) ? 0ms : unclaimed_tick_grace) ||
       now<m_display_observed || now-m_display_observed>seconds(5) || stop_requested_locked()) return false;
    ScheduledCameraFrame fresh;
    if(!reserve_stock_render_locked(fresh) || !stock_world_context(fresh) || !start_stock_worker_locked()) return false;
    fresh.stock_tick_gap=true;
    m_stock_pose_requested=false;
    m_private_schedule=std::move(fresh);
    return true;
}

bool OpenXRRuntime::defer_stock_deadline_locked() {
    using namespace std::chrono;
    if(!m_private_schedule || !stock_world_context(*m_private_schedule)) return false;
    const auto now=steady_clock::now();
    const auto& s=*m_private_schedule;
    if(!s.stock_cancelled && now<s.stock_expiry) return false;
    if(now<m_stock_pose_interest_until) {
        if(s.delivery_paced || m_stock_pose_interest_until>m_stock_retry_interest) return false;
    } else {
        // Native camera gaps can exceed the 150 ms interest window. Never
        // park a claim, image or partially completed pair across a stall.
        if(m_stock_pose_interest_until==steady_clock::time_point{} ||
            now-m_stock_pose_interest_until>=unclaimed_tick_grace || m_stock_ahead ||
            s.key.engine_frame || s.target || s.stock_right || s.leases[0] || s.leases[1] ||
            s.captured || s.captured_eyes || s.stock_queued_eyes || m_private_pair_active) return false;
        if(s.delivery_paced && (s.stock_cancelled || s.pose.sequence || s.stock_tick_gap)) return false;
        if(!s.stock_tick_gap) {
            if(!m_poll_event || !poll_events() || !m_private_schedule ||
                !stock_world_context(*m_private_schedule)) return false;
            if(m_private_schedule->delivery_paced) {
                // The runtime owes no Begin. Give the first returning tick a new
                // identity, not an old pose. The idle cutoff is fixed to the
                // last real tick; the image deadline starts only at Locate.
                ScheduledCameraFrame idle;
                const auto cutoff=m_stock_pose_interest_until+unclaimed_tick_grace;
                if(!reserve_stock_render_locked(idle) || idle.stock_sampled>=cutoff) return false;
                idle.stock_expiry=cutoff;
                idle.stock_predecessor=m_private_schedule->stock_predecessor;
                idle.stock_deferred_ticks=m_private_schedule->stock_deferred_ticks;
                m_private_schedule=std::move(idle);
            }
            m_released_stock_projection.reset();
            m_private_schedule->stock_tick_gap=true;
            ++m_stock_outcomes.tick_gaps;
            if(m_private_schedule->delivery_paced) return true;
        }
    }
    if(!m_private_schedule->stock_cancelled) {
        revoke_private_eye_leases();
        clear_private_camera_frames();
        m_private_schedule->stock_cancelled=true;
    }
    return true;
}

bool OpenXRRuntime::live_stock_successor(const ScheduledCameraFrame& frame) const noexcept {
    // One native camera tick permits one replacement Begin, never a pixel replay.
    return stock_world_active(frame) && m_stock_pose_interest_until>m_stock_retry_interest;
}

void OpenXRRuntime::trace_stock_pair(const ScheduledCameraFrame& frame,char outcome,
        StockPairTiming::Clock::time_point now) noexcept {
    if(!frame.delivery_paced || !frame.key.engine_frame) return;
    auto r=frame.timing;
    r.sample=StockPairTiming::stamp(frame.stock_sampled);
    r.finish=StockPairTiming::stamp(now)-r.sample;
    r.outcome=outcome;
    r.schedule=frame.pose.schedule;
    r.left=frame.key.engine_frame;
    r.right=frame.stock_right ? frame.stock_right->engine_frame : 0;
    r.camera=frame.target ? frame.target->generation : 0;
    r.cut=frame.target ? frame.target->cut : 0;
    r.pose=frame.pose.sequence;
    r.claim=frame.claim_us;
    r.queue=frame.queued_us;
    if(const auto& right=frame.leases[1]) {
        for(size_t i=0;i<r.progress.size();++i) {
            const auto us=right->reached[i].load(std::memory_order_relaxed);
            if(us>=r.sample) r.progress[i]=us-r.sample;
        }
    }
    m_stock_burst.record(r);
}

void OpenXRRuntime::note_stock_guard(const ScheduledCameraFrame& frame) noexcept {
    using namespace std::chrono;
    auto& o=m_stock_outcomes;
    ++o.delivery_guard;
    const auto now=steady_clock::now();
    const auto age=duration_cast<microseconds>(now-frame.stock_sampled).count();
    if(stock_single_source()) {
        if(!frame.leases[0]) return;
        trace_stock_pair(frame,'G',now);
        m_delivery_monitor.record(frame.pose.schedule,'G',frame.claim_us[0],
            frame.stock_queued_eyes&1 ? frame.queued_us[0] : 0,age,now);
        if((!frame.stock_queued_eyes || m_delivery_monitor.late_queue(now)) && stock_world_context(frame))
            m_stock_backlog.missed(frame.key,now);
        return;
    }
    if(!frame.leases[1] || !frame.stock_right) return;
    trace_stock_pair(frame,'G',now);
    m_delivery_monitor.record(frame.pose.schedule,'G',frame.claim_us[1],
        frame.stock_queued_eyes&2 ? frame.queued_us[1] : 0,age,now);
    // No queue yet: charge all elapsed time after claim to the pre-queue
    // stage. Never infer rejected timing by subtracting unrelated frames.
    const auto queue=(frame.stock_queued_eyes&2) ? frame.queued_us[1] : age;
    if(frame.claim_us[1]<0 || frame.claim_us[1]>queue || queue>age) return;
    ++o.guard_samples;
    o.guard_claim_us+=frame.claim_us[1];
    o.guard_render_us+=queue-frame.claim_us[1];
    o.guard_tail_us+=age-queue;
    if(stock_world_context(frame)) m_stock_backlog.missed(frame.key,now);
}

void OpenXRRuntime::request_guard_successor_locked(const ScheduledCameraFrame& frame) noexcept {
    // A pre-Wait guard miss owes no compositor frame. Spend at most one
    // camera tick's credit on a new, pose-free reservation, never on a replay.
    if(!frame.delivery_paced || !m_pair_pacing || m_stock_ahead || m_stock_pose_requested ||
        !live_stock_successor(frame) || !stock_tracking_time(std::chrono::steady_clock::now())) return;
    m_stock_retry_interest=m_stock_pose_interest_until;
    m_stock_pose_requested=true;
    ++m_stock_outcomes.guard_retries;
}

bool OpenXRRuntime::replace_missed_stock_frame_locked() {
    // One missed deadline after a real world submission is not a menu
    // transition. OpenXR can discard the unfinished frame at the next Begin.
    // Never release or submit the expired pixels, or renew their leases.
    const auto now=std::chrono::steady_clock::now();
    if(!m_private_schedule || m_measure_simulator_latency ||
        m_stock_display_kind==StockFrameKind::Panel || now>=m_stock_pose_interest_until ||
        m_private_schedule_failed || !ready() || !presentation_ready() || !m_session_running ||
        !m_poll_event || !poll_events() || !m_session_running || !m_private_schedule ||
        m_recenter_requested.load()) return false;
    const auto& s=*m_private_schedule;
    if(s.delivery_paced) {
        if(s.captured || (!s.stock_cancelled && now<s.stock_expiry) ||
            (!m_stock_ahead && !live_stock_successor(s))) return false;
        clear_private_camera_frames();
        return prepare_stock_render_locked(true);
    }
    if(s.captured || (!s.stock_cancelled && now<s.stock_expiry) ||
        (!live_stock_successor(s) && (!stock_retry_matches(s) ||
            now>s.stock_expiry+std::chrono::milliseconds(25)))) return false;

    // Don't hold onto either swapchain image across a skipped frame.
    const bool tick_gap=s.stock_tick_gap;
    m_released_stock_projection.reset();
    revoke_private_eye_leases();
    clear_private_camera_frames();
    const bool prepared=prepare_camera_schedule_locked({},CameraRenderCadence::AlternateSimulation,true,true);
    if(tick_gap && prepared) ++m_stock_outcomes.tick_resumes;
    return prepared;
}

motion::Content OpenXRRuntime::controller_content() const noexcept {
    if(m_last_settings_visible.load()) return motion::Content::None;
    if(m_stock_world_visible && !m_stock_panel_pending && m_stock_display_kind==StockFrameKind::World)
        return motion::Content::World;
    // Serial also advances when a world eye is queued. A residual panel,
    // a 2D recovery frame or a settings-only upload must not own the mouse.
    if(!m_stock_world_visible && m_stock_display_kind==StockFrameKind::Panel &&
       m_ui_composed_menu && m_stock_display_serial && m_ui_capture_sequence==m_stock_display_serial &&
       !m_uploaded_settings_only && (!m_uploaded_menu || StockSettingsMenu::compact(m_uploaded_menu)) &&
       std::chrono::steady_clock::now()-m_stock_panel_time<=std::chrono::milliseconds(125))
        return motion::Content::Panel;
    return motion::Content::None;
}

void OpenXRRuntime::sample_controllers(const XrFrameState& frame) noexcept {
    if(!m_motion.mode()) return;
    const bool focused=m_session_running && m_session_state==XR_SESSION_STATE_FOCUSED &&
        frame.shouldRender && frame.predictedDisplayTime>0 && !m_recenter_requested.load();
    m_motion.sample(m_session,focused,frame.predictedDisplayTime,m_local_space,m_view_space,
        m_private_space_epoch,controller_content());
}

void OpenXRRuntime::controller_surface(bool world,XrTime time,const XrCompositionLayerQuad* quad) noexcept {
    if(!m_motion.mode()) return;
    motion::Surface surface;
    auto content=motion::Content::None;
    if(world && !m_last_settings_visible.load()) content=motion::Content::World;
    if(!world && controller_content()==motion::Content::Panel) content=motion::Content::Panel;
    if(quad && (quad->space==m_local_space || quad->space==m_view_space)) {
        if(m_uploaded_menu && !StockSettingsMenu::compact(m_uploaded_menu) && m_last_settings_visible.load()) {
            const auto rect=StockSettingsMenu::bounds({{},{m_ui_width,m_ui_height}});
            surface.page=StockSettingsMenu::page(m_uploaded_menu);
            surface.menu={{rect.offset.x,rect.offset.y},{int32_t(rect.extent.width),int32_t(rect.extent.height)}};
        }
        surface.panel=quad->subImage.imageRect;
        surface.pose=quad->pose;
        surface.size=quad->size;
        surface.view_locked=quad->space==m_view_space;
        surface.epoch=m_private_space_epoch;
    }
    m_motion.presented(content,time,surface,m_settings_open_serial.load(std::memory_order_relaxed),
        content==motion::Content::Panel ? m_ui_capture_sequence : 0);
}

void OpenXRRuntime::observe_display_clock(const XrFrameState& frame) noexcept {
    sample_controllers(frame);
    const auto ns=frame.predictedDisplayPeriod;
    m_predicted_hz.store(ns>=1'000'000 && ns<=1'000'000'000 ? uint32_t((10'000'000'000LL+ns/2)/ns) : 0,
        std::memory_order_relaxed);
    if(!m_pair_pacing) return;
    m_display_observed=std::chrono::steady_clock::now();
    const auto period=frame.predictedDisplayPeriod;
    const auto last=m_display_clock.predictedDisplayPeriod;
    if(!frame.shouldRender || period<=0 || last<=0 || std::abs(period-last)>last/20) {
        m_stock_delivery_budget={};
        m_prediction.reset();
    }
    m_display_clock=frame;
}

std::chrono::nanoseconds OpenXRRuntime::StockDeliveryBudget::guard(XrDuration period) const noexcept {
    using namespace std::chrono;
    const auto cold=nanoseconds(std::clamp<XrDuration>(period,minimum_guard.count(),12'000'000));
    if(!costs.back().count()) return cold;
    // Reclaim at most 4 ms, only after 32 observed transfers. Reserve the
    // slowest recent prepare plus jitter, never less than eight milliseconds.
    return std::clamp(std::ranges::max(costs)+4ms,minimum_guard,cold);
}

void OpenXRRuntime::StockDeliveryBudget::record(std::chrono::nanoseconds elapsed) noexcept {
    if(elapsed.count()<=0) return;
    costs[cursor]=std::min(elapsed,std::chrono::nanoseconds(12'000'000));
    cursor=(cursor+1)%costs.size();
}

XrTime OpenXRRuntime::stock_tracking_time(std::chrono::steady_clock::time_point now) const noexcept {
    // Target the first display tick at or after camera claim. Rounding down
    // made a fresh pair appear up to a period older at the delivery Wait.
    // Both eyes still use this exact Locate; never retime a rendered pose.
    const auto period=m_display_clock.predictedDisplayPeriod;
    const auto base=m_display_clock.predictedDisplayTime;
    if(!m_display_clock.shouldRender || period<=0 || base<=0 || now<m_display_observed) return 0;
    const auto elapsed=std::chrono::duration_cast<std::chrono::nanoseconds>(now-m_display_observed).count();
    const auto ticks=elapsed/period+(elapsed%period!=0);
    if(ticks>(INT64_MAX-base)/period) return 0;
    return base+ticks*period;
}

bool OpenXRRuntime::reserve_stock_render_locked(ScheduledCameraFrame& s) noexcept {
    const auto now=std::chrono::steady_clock::now();
    const auto target=stock_tracking_time(now);
    if(!target || m_private_schedule_sequence==UINT64_MAX) return false;
    s.delivery_paced=true;
    s.state=m_display_clock;
    s.state.predictedDisplayTime=target;
    s.pose.schedule=++m_private_schedule_sequence;
    s.pose.space_epoch=m_private_space_epoch;
    s.pose.session_epoch=m_private_session_epoch;
    s.stock_sampled=now;
    s.stock_expiry=now+std::chrono::milliseconds(75);
    return true;
}

bool OpenXRRuntime::prepare_stock_render_locked(bool discard) {
    if(discard) {
        if(!m_private_schedule || !m_private_schedule->delivery_paced) return false;
        if(!m_stock_ahead) m_stock_retry_interest=m_stock_pose_interest_until;
        close_private_schedule_empty();
    }
    if(m_private_schedule) return false;
    if(m_stock_ahead) {
        const auto& next=*m_stock_ahead;
        if(!next.delivery_paced) return false;
        if(next.stock_cancelled || next.pose.session_epoch!=m_private_session_epoch ||
            next.pose.space_epoch!=m_private_space_epoch || m_recenter_requested.load() ||
            std::chrono::steady_clock::now()>=next.stock_expiry) {
            cancel_stock_ahead();
            ++m_stock_outcomes.render_skips;
        } else {
            m_private_schedule=std::move(m_stock_ahead);
            m_stock_ahead=std::move(m_atlas_tail);
            m_atlas_tail.reset();
            if(m_private_schedule->key.engine_frame) ++m_stock_outcomes.promoted;
            // The preceding scan skipped ahead receipts and may have
            // consumed their Present wake. Rescan now, not after a 4 ms nap.
            if(m_private_schedule->stock_queued_eyes) m_stock_wake.notify_one();
            return true;
        }
    }
    if(!apply_pending_recenter_locked()) return false;
    ScheduledCameraFrame next;
    if(!reserve_stock_render_locked(next)) return false;
    if(!m_private_scheduling) clear_private_camera_frames();
    m_private_scheduling=true;
    m_private_schedule=std::move(next);
    return true;
}

void OpenXRRuntime::reserve_atlas_tail(const CameraFrameKey& key) {
    if(m_atlas_tail) {
        if(key.engine_frame>m_atlas_tail->key.engine_frame) ++m_stock_outcomes.atlas_full;
        return;
    }
    const auto& preceding=*m_stock_ahead;
    if(!preceding.delivery_paced || !stock_world_active(preceding) || !preceding.target ||
       !preceding.leases[0] || preceding.leases[1] || preceding.stock_cancelled || preceding.captured ||
       !preceding.leases[0]->live.load(std::memory_order_acquire) ||
       key.frontend!=preceding.key.frontend || key.backend!=preceding.key.backend ||
       key.lifetime!=preceding.key.lifetime || key.scope<=preceding.key.scope ||
       key.engine_frame-preceding.key.engine_frame!=1 || m_recenter_requested.load() ||
       std::chrono::steady_clock::now()>=preceding.stock_expiry) return;
    ScheduledCameraFrame next;
    next.stock_predecessor=preceding.target;
    if(reserve_stock_render_locked(next)) {
        m_atlas_tail=std::move(next);
        ++m_stock_outcomes.atlas_tail;
    }
}

void OpenXRRuntime::prefetch_stock_frame_locked() {
    using namespace std::chrono;
    if(!m_private_schedule || m_stock_ahead || m_private_schedule_failed ||
        m_measure_simulator_latency || !m_session_running || !presentation_ready() ||
        m_recenter_requested.load() ||
        m_private_schedule_sequence==UINT64_MAX || !m_wait_frame) return;
    const auto& current=*m_private_schedule;
    const auto now=steady_clock::now();
    // During continuous world rendering overlap the wait with the left
    // submit. Entry from a panel still requires an actual queued image.
    if(!current.shared_stock() || current.stock_cancelled || !current.leases[0] || (!stock_single_source() && !current.leases[1]) ||
        (!(current.stock_queued_eyes&1) && !stock_world_active(current)) || current.captured ||
        now>=m_stock_pose_interest_until || now>=current.stock_expiry ||
        (!(stock_single_source() && current.delivery_paced) &&
         now-current.stock_sampled<nanoseconds(current.state.predictedDisplayPeriod))) return;
    XrFrameWaitInfo wait{XR_TYPE_FRAME_WAIT_INFO};
    ScheduledCameraFrame next;
    next.stock_predecessor=current.target;
    if(current.delivery_paced) {
        if(reserve_stock_render_locked(next)) {
            m_stock_ahead=std::move(next);
            ++m_stock_outcomes.prefetched;
        }
        return;
    }
    if(m_pair_pacing) return; // bootstrap Wait must retire before switching clocks
    const auto result=stock_driver_wait(true,[&] {
        DVR_ZONE("XR prefetch wait");
        return m_wait_frame(m_session,&wait,&next.state);
    });
    if(XR_FAILED(result)) {
        log_xr_result("xrWaitFrame(stock pipeline)",result);
        m_private_schedule_failed=true;
        return;
    }
    ++m_stock_outcomes.prefetched;
    sample_controllers(next.state);
    next.stock_sampled=steady_clock::now();
    next.stock_expiry=next.stock_sampled+milliseconds(75);
    next.stock_cancelled=!next.state.shouldRender || next.state.predictedDisplayPeriod<=0 ||
        next.state.predictedDisplayTime<=current.state.predictedDisplayTime;
    if(!next.stock_cancelled) {
        // Reserve identity only. Locate at the camera boundary, not at Wait.
        next.pose.schedule=++m_private_schedule_sequence;
        next.pose.session_epoch=m_private_session_epoch;
        next.pose.space_epoch=m_private_space_epoch;
    }
    m_stock_ahead=std::move(next);
}

bool OpenXRRuntime::prepare_camera_schedule_locked(const CameraFrameKey& key,CameraRenderCadence cadence,bool stock,
    bool discard,bool* detached_consumed) {
    // Upload has already retired its camera leases but still owes an XR
    // frame. Tell the caller exactly when it must stop owning that frame.
    if(detached_consumed) *detached_consumed=false;
    if((detached_consumed && !discard) || m_private_schedule.has_value()!=(discard && !detached_consumed) ||
        (!m_stock_ahead && m_private_schedule_sequence==UINT64_MAX)) return false;
    const bool promote=m_stock_ahead.has_value();
    if(promote && !stock) return false;
    if(stock && !detached_consumed && (discard ? m_private_schedule->delivery_paced :
        (promote ? m_stock_ahead->delivery_paced : m_pair_pacing && stock_tracking_time(std::chrono::steady_clock::now()))))
        return prepare_stock_render_locked(discard);
    // Promoting a pre-waited frame is not another Wait. Don't spend the
    // new camera's retry on retiring its predecessor.
    if(stock && discard && !promote) m_stock_retry_interest=m_stock_pose_interest_until;
    if(!promote && !apply_pending_recenter_locked()) return false;
    XrFrameWaitInfo wait{XR_TYPE_FRAME_WAIT_INFO};
    ScheduledCameraFrame candidate;candidate.key=key;candidate.cadence=cadence;
    if(promote) {
        if(m_recenter_requested.load()) cancel_stock_ahead();
        candidate=std::move(*m_stock_ahead);
        m_stock_ahead.reset();
    }
    const auto waited=promote ? XR_SUCCESS : [&] {
        DVR_ZONE("XR schedule wait");
        return m_wait_frame(m_session,&wait,&candidate.state);
    }();
    if (XR_FAILED(waited)) {log_xr_result("xrWaitFrame(private early)",waited);return false;}
    if(stock && !promote) observe_display_clock(candidate.state);
    // A failed Wait leaves the old frame to be ended by the caller. After a
    // successful Wait, Begin takes ownership or the session must be retired.
    if(detached_consumed) *detached_consumed=true;
    else if(discard) reset_private_schedule();
    if (!m_private_scheduling) clear_private_camera_frames();
    else if (m_private_pair.complete() && (*m_private_pair.complete())[0].cadence != cadence)
        clear_private_camera_frames();
    m_private_scheduling=true;
    XrFrameBeginInfo begin{XR_TYPE_FRAME_BEGIN_INFO};
    const auto begun=m_begin_frame(m_session,&begin);
    if (XR_FAILED(begun)) {
        retire_stock_turn(candidate.pose.schedule);
        for(const auto& lease:candidate.leases)
            if(lease) lease->live.store(false,std::memory_order_release);
        // A wait succeeded but begin did not. Do not issue EndFrame or guess
        // that another wait can repair this runtime's call-order state.
        log_xr_result("xrBeginFrame(private early)",begun);
        m_private_schedule_failed=true;clear_private_camera_frames();return false;
    }
    if(discard && begun==XR_FRAME_DISCARDED) ++m_stock_outcomes.discarded;
    m_private_schedule=candidate;
    if(promote) {
        // The old pair can finish EndFrame *after* its successor latched a
        // cut. Its newly released images cannot be repeated on the new shot.
        if(candidate.target && m_released_stock_projection && m_released_stock_projection->cut!=candidate.target->cut)
            m_released_stock_projection.reset();
        if(candidate.stock_cancelled || candidate.pose.space_epoch!=m_private_space_epoch ||
            candidate.pose.session_epoch!=m_private_session_epoch ||
            (candidate.key.engine_frame && std::chrono::steady_clock::now()>=candidate.stock_expiry)) {
            // This Wait still needed its Begin. The worker can now discard
            // it at the next camera, without an intervening empty EndFrame.
            if(stock_world_active(candidate)) {
                revoke_private_eye_leases();
                m_private_schedule->stock_cancelled=true;
                return true;
            }
            close_private_schedule_empty();
            return false;
        }
        if(candidate.key.engine_frame) {
            ++m_stock_outcomes.promoted;
            return true;
        }
    }
    if(!stock) m_private_last_frame=key;
    m_pose_refresh_requested.store(false,std::memory_order_release);
    if (candidate.state.predictedDisplayTime<=0 || candidate.state.predictedDisplayPeriod<=0 ||
        candidate.state.shouldRender==XR_FALSE) {
        close_private_schedule_empty();return false;
    }
    CameraRenderPose pose;
    if(!locate_camera_pose_locked(candidate.state.predictedDisplayTime,pose)) {
        close_private_schedule_empty();return false;
    }
    pose.schedule=promote ? candidate.pose.schedule : ++m_private_schedule_sequence;
    m_private_schedule->pose=pose;
    if(stock) {
        // A slow engine can take several XR periods to reach the next camera.
        // Bound the unclaimed wait separately from the final tracking sample.
        XrDuration wait_ns=2*std::min<XrDuration>(candidate.state.predictedDisplayPeriod,
            maximum_projection_pair_age/2);
        // During active gameplay reserve for up to one 30 Hz engine tick
        // plus scheduling jitter. No eye or render pose has been claimed.
        if(m_stock_world_visible && m_stock_display_kind==StockFrameKind::World && !m_released_stock_projection)
            wait_ns=std::max<XrDuration>(wait_ns,75'000'000);
        else if(m_stock_display_kind!=StockFrameKind::Panel)
            wait_ns=std::max(wait_ns,4*std::min<XrDuration>(candidate.state.predictedDisplayPeriod,
                maximum_projection_pair_age/8));
        if(m_released_stock_projection && m_released_stock_projection->space_epoch==pose.space_epoch &&
            m_released_stock_projection->session_epoch==pose.session_epoch) {
            const auto spacing=std::clamp<int64_t>(m_released_stock_projection->eye_spacing_us,0,120000);
            wait_ns=std::max(wait_ns,std::min<XrDuration>((spacing+6000)*1000,
                std::min<XrDuration>(stock_age_limit(),75'000'000)));
        }
        m_private_schedule->stock_sampled=std::chrono::steady_clock::now();
        m_private_schedule->stock_expiry=m_private_schedule->stock_sampled+std::chrono::nanoseconds(wait_ns);
    }
    return true;
}

bool OpenXRRuntime::service_stock_pose_request_locked() {
    if(m_private_schedule || (!m_stock_pose_requested && !m_stock_ahead)) return false;
    m_stock_pose_requested=false;
    const bool prepared=ready() && m_local_space && m_poll_event && m_wait_frame && m_begin_frame && m_end_frame && m_locate_views &&
        poll_events() && m_session_running && presentation_ready() && !m_private_schedule_failed &&
        prepare_camera_schedule_locked({},CameraRenderCadence::AlternateSimulation,true);
    if(!prepared && m_stock_ahead && (!m_session_running || m_private_schedule_failed))
        cancel_stock_ahead(true);
    return prepared;
}

bool OpenXRRuntime::sample_private_camera_pose(CameraRenderPose& output) {
    (void)refresh_stereo_pose_for_render();
    std::scoped_lock frame_lock{m_frame_call_mutex};
    if (m_private_scheduling) {
        if (!m_private_schedule || !m_private_schedule->pose.schedule || m_private_schedule->captured ||
            m_private_schedule->stock_cancelled ||
            (m_private_schedule->delivery_paced && !m_private_schedule->key.engine_frame) ||
            m_private_schedule_failed || m_private_schedule->pose.session_epoch!=m_private_session_epoch ||
            m_private_schedule->pose.space_epoch!=m_private_space_epoch || !presentation_ready()) return false;
        output=m_private_schedule->pose;return true;
    }
    std::scoped_lock pose_lock{m_pose_mutex};
    return private_camera_pose_locked(output);
}

bool OpenXRRuntime::abandon_private_camera_frame(const CameraRenderPose& pose,uint64_t engine_frame,
    bool nonblocking,bool right_image_conflict) {
    auto frame_lock=nonblocking ? try_stock_admission() : std::unique_lock{m_frame_call_mutex};
    if(!frame_lock) {
        ++m_stock_busy_cancel;
        if(!pose.schedule || !engine_frame) return false;
        std::unique_lock inbox{m_stock_cancel_mutex,std::try_to_lock};
        if(!inbox) return false;
        for(auto& item:m_stock_cancellations) if(!item.frame) {
            item={pose,engine_frame,right_image_conflict};
            m_stock_wake.notify_one();
            break;
        }
        // Enqueueing is not proof of ownership; the worker verifies it.
        return false;
    }
    return cancel_camera_locked(pose,engine_frame,nonblocking,right_image_conflict);
}

void OpenXRRuntime::stock_missed_tick(const CameraFrameKey& key,bool eligible) noexcept {
    // Only called after *both* native frame owners have closed without a
    // reservation. A reordered begin alone is not retirement evidence.
    if(key.engine_frame!=m_expected_right_tick.load(std::memory_order_acquire)) return;
    if(!key.frontend || !key.lifetime || !key.backend || !key.scope || !key.engine_frame) return;
    std::unique_lock inbox{m_stock_cancel_mutex,std::try_to_lock};
    if(inbox) for(auto& tick:m_stock_missed_ticks) if(!tick.key.engine_frame) {
        tick={key,eligible};
        m_stock_wake.notify_one();
        return;
    }
    ++m_stock_tick_drops; // The original deadline still protects the owner.
}

void OpenXRRuntime::drain_stock_cancellations_locked() {
    adopt_stock_turn_locked();
    decltype(m_stock_cancellations) batch{};
    decltype(m_stock_missed_ticks) ticks{};
    {
        std::lock_guard inbox{m_stock_cancel_mutex};
        if(!m_stock_cancellations.front().frame && !m_stock_missed_ticks.front().key.engine_frame) return;
        batch.swap(m_stock_cancellations);
        ticks.swap(m_stock_missed_ticks);
    }
    for(const auto& item:batch) if(item.frame && stock_owner(item.pose.schedule))
        cancel_camera_locked(item.pose,item.frame,true,item.conflict);
    if(stock_single_source()) return; // There is no successor-eye obligation.
    for(const auto& tick:ticks) {
        const auto& end=tick.key;
        if(!end.engine_frame) break;
        for(auto* owner:{&m_private_schedule,&m_stock_ahead}) {
            if(!*owner) continue;
            const auto& s=**owner;
            const auto& left=s.key;
            if(!s.shared_stock() || !s.leases[0] || s.leases[1] || s.stock_right || s.stock_cancelled ||
                s.captured || !left.engine_frame || end.engine_frame<=left.engine_frame ||
                end.engine_frame-left.engine_frame!=1 || end.frontend!=left.frontend ||
                end.lifetime!=left.lifetime || end.backend!=left.backend || end.scope<=left.scope ||
                s.pose.session_epoch!=m_private_session_epoch || s.pose.space_epoch!=m_private_space_epoch) continue;
            if(tick.eligible) ++m_stock_outcomes.closed_without_right;
            else ++m_stock_outcomes.ineligible_right;
            DVR_MISS("AFR closed successor without reservation");
            cancel_camera_locked(s.pose,left.engine_frame,true,false);
            break;
        }
    }
}

bool OpenXRRuntime::cancel_camera_locked(const CameraRenderPose& pose,uint64_t engine_frame,
    bool nonblocking,bool right_image_conflict) {
    if(nonblocking) m_stock_wake.notify_one();
    if(m_atlas_tail && m_atlas_tail->owns(engine_frame) &&
        same_camera_render_pose(m_atlas_tail->pose,pose)) {
        cancel_atlas_tail();
        return true;
    }
    if(m_stock_ahead && m_stock_ahead->owns(engine_frame) &&
        same_camera_render_pose(m_stock_ahead->pose,pose)) {
        cancel_stock_ahead();
        return true;
    }
    if (!m_private_schedule || !pose.schedule || m_private_schedule_failed ||
        !m_private_schedule->owns(engine_frame) ||
        !same_camera_render_pose(pose,m_private_schedule->pose)) return false;
    if(std::ranges::any_of(m_private_schedule->leases,[](const auto& lease) {
        return lease && lease->domain==CameraLeaseDomain::StockOpenXR;
    })) try {
        static unsigned reports{};
        if(reports<6) {
            ++reports;
            log::write(log::Level::Info,"Stock AFR abandoned reservation frame="+std::to_string(engine_frame)+
                " schedule="+std::to_string(pose.schedule));
        }
    } catch(...) {}
    clear_private_camera_frames();
    if(nonblocking && m_private_schedule->shared_stock()) {
        // Only the exact successor of this queued left can consume the
        // one-shot discard early. Losing a viewport is not a menu switch.
        auto& pending=*m_private_schedule;
        if(right_image_conflict && !pending.stock_cancelled && pending.stock_right &&
            pending.stock_right->engine_frame==engine_frame && pending.stock_queued_eyes==1) {
            pending.stock_right_conflict=true;
            ++m_stock_outcomes.right_conflicts;
        }
        revoke_private_eye_leases();
        m_private_schedule->stock_cancelled=true;
        return true;
    }
    return close_private_schedule_empty();
}

std::optional<CameraRenderLease> OpenXRRuntime::claim_private_camera_eye(const CameraFrameKey& key,
    const CameraRenderPose& pose,CameraRenderCadence cadence,uint32_t eye) noexcept try {
    std::unique_lock lock{m_frame_call_mutex,std::try_to_lock};
    return lock.owns_lock() ? claim_private_camera_eye_locked(key,pose,cadence,eye) : std::nullopt;
} catch(...) {return {};}

std::optional<OpenXRRuntime::AlternateEye> OpenXRRuntime::restart_stock_left(ScheduledCameraFrame& old,
    const CameraFrameKey& key,const CameraRenderPose& pose,ScheduledEyeTarget target,CameraRenderPose& replacement) {
    // A cut on the right tick invalidates the half-pair, not the outstanding
    // xrWaitFrame. Nothing from this schedule may have reached an XR image.
    using Clock=std::chrono::steady_clock;
    if(!old.shared_stock() || old.stock_right!=key || old.stock_cancelled || old.captured ||
        old.stock_queued_eyes>1 || old.captured_eyes>1 || !old.leases[0] || old.leases[1] ||
        (!old.captured_eyes && !old.leases[0]->live.load(std::memory_order_acquire)) || !old.target ||
        old.pose.schedule!=m_private_schedule_sequence || m_private_schedule_sequence==UINT64_MAX ||
        target.cut<=old.target->cut || target.cut-old.target->cut!=1 ||
        !same_camera_render_pose(pose,old.pose) || old.pose.session_epoch!=m_private_session_epoch ||
        old.pose.space_epoch!=m_private_space_epoch || old.pose.display_time!=old.state.predictedDisplayTime ||
        old.pose.display_time<m_private_space_change_time || !old.state.shouldRender ||
        m_recenter_requested.load() || !m_session_running || !presentation_ready() || m_private_schedule_failed)
        return {};
    target.pair=m_private_schedule_sequence+1;
    if(!old.target->permits_successor(target)) return {};
    const bool staged=old.captured_eyes==1;
    if(staged && !stock_left_staged(old)) return {};
    ScheduledCameraFrame next;
    next.key=key;
    next.state=old.state;
    next.delivery_paced=old.delivery_paced;
    next.stock_sampled=Clock::now();
    next.stock_expiry=old.stock_expiry;
    if(next.delivery_paced) {
        // This is the first eye of a new shot; there is no outstanding XR
        // Begin tying its new camera sample to the old shot's display time.
        const auto time=stock_tracking_time(next.stock_sampled);
        if(time<old.pose.display_time || next.stock_sampled>=old.stock_expiry) return {};
        next.state.predictedDisplayTime=time;
        next.stock_expiry=next.stock_sampled+std::chrono::nanoseconds(stock_age_limit());
    }
    if(next.stock_sampled>=next.stock_expiry || !locate_camera_pose_locked(next.state.predictedDisplayTime,next.pose) ||
        next.pose.sequence<=old.pose.sequence || next.pose.session_epoch!=old.pose.session_epoch ||
        next.pose.space_epoch!=old.pose.space_epoch) return {};
    next.pose.schedule=target.pair;
    if(!next.apply_stock_framing(old.stock_framing) ||
       !calibrate_stock_pair(next.pose,old.pose.calibration)) return {};
    next.target=target;
    next.leases[0]=std::make_shared<CameraRenderLease::State>(key,next.pose,CameraRenderCadence::AlternateSimulation,
        0,CameraLeaseDomain::StockOpenXR,old.pose.schedule,next.delivery_paced);
    std::lock_guard turn{m_turn_mutex};
    const auto now=Clock::now();
    if(!m_stock_turn || m_stock_turn->right!=key || m_stock_turn->claimed ||
        m_stock_turn->pose.schedule!=old.pose.schedule || m_recenter_requested.load() || now>=next.stock_expiry)
        return {};
    // Do not free or reuse a pending Vulkan copy. Its immutable old receipt
    // will fail readback_receipt_current and retire on its own Present/fence.
    old.leases[0]->live.store(false,std::memory_order_release);
    if(staged) {
        clear_private_camera_frames();
        m_scene_upload.stock[0]={};
        ++m_stock_outcomes.cut_staged;
    }
    if(old.stock_queued_eyes) ++m_stock_outcomes.cut_queued;
    m_released_stock_projection.reset();
    next.claim_us[0]=std::chrono::duration_cast<std::chrono::microseconds>(now-next.stock_sampled).count();
    old=std::move(next);
    m_private_schedule_sequence=target.pair;
    m_stock_turn=StockEyeTurn{key,old.pose,target,old.stock_sampled,old.stock_expiry,old.stock_framing};
    m_turn_pending.store(false,std::memory_order_release);
    m_expected_right_tick.store(key.engine_frame+1,std::memory_order_release);
    ++m_stock_outcomes.cut_restart;
    replacement=old.pose;
    m_stock_wake.notify_one();
    return AlternateEye{CameraRenderLease(old.leases[0]),target.pair,0,0};
}

std::optional<OpenXRRuntime::AlternateEye> OpenXRRuntime::claim_private_alternate_eye(const CameraFrameKey& key,
    const CameraRenderPose& pose,uint64_t owner,uint64_t generation,uint64_t cut,VkQueue queue,VkSwapchainKHR swapchain,
    uint64_t swapchain_generation,uint32_t width,uint32_t height,uint32_t format,CameraLeaseDomain domain,
    uint64_t previous_acquire,CameraRenderPose* cut_restart) noexcept try {
    const bool stock=domain==CameraLeaseDomain::StockOpenXR;
    auto lock=stock ? try_stock_admission() : std::unique_lock{m_frame_call_mutex,std::try_to_lock};
    bool retry_cut=false;
    if(stock && !lock) {
        if(auto eye=claim_reserved_eye(key,pose,{pose.schedule,owner,generation,cut,reinterpret_cast<uintptr_t>(queue),
            reinterpret_cast<uintptr_t>(swapchain),swapchain_generation,width,height,format,0},previous_acquire)) return eye;
        // A reserved right cannot cross a shot change. Only the scheduler
        // can retire that left and locate a fresh pose for the new shot.
        if(cut_restart) {
            retry_cut=true;
            ++m_stock_cut_retries;
            lock=retry_stock_admission(true);
        }
        if(!lock) {++m_stock_busy_claim;DVR_MISS("AFR busy claim");}
    }
    if(!lock.owns_lock() || !owner || !generation || !cut || !queue || !swapchain || !swapchain_generation ||
        !width || !height || !format || !key.engine_frame || domain==CameraLeaseDomain::DesktopProbe) return {};
    const auto& left=m_private_pair.pending_left();
    constexpr auto cadence=CameraRenderCadence::AlternateSimulation;
    if(stock && (!previous_acquire || previous_acquire==UINT64_MAX)) return {};
    if(stock && ((m_private_schedule && m_private_schedule->shared_stock()) || m_stock_ahead)) {
        auto* owner_frame=stock_owner(pose.schedule);
        if(!owner_frame || owner_frame->stock_cancelled) return {};
        auto& s=*owner_frame;
        if(std::chrono::steady_clock::now()>=s.stock_expiry) return {};
        const uint32_t eye=s.key==key ? 0u : 1u;
        if(eye && stock_single_source()) return {};
        const ScheduledEyeTarget target{pose.schedule,owner,generation,cut,reinterpret_cast<uintptr_t>(queue),
            reinterpret_cast<uintptr_t>(swapchain),swapchain_generation,width,height,format,0};
        if(!eye && s.stock_predecessor && !s.stock_predecessor->permits_successor(target)) return {};
        if(eye && cut_restart && s.target && cut>s.target->cut) {
            auto restarted=restart_stock_left(s,key,pose,target,*cut_restart);
            if(restarted && retry_cut) ++m_stock_cut_recovered;
            return restarted;
        }
        if(retry_cut) return {};
        if(eye && (!s.target || s.target->owner!=target.owner || s.target->generation!=target.generation ||
            s.target->cut!=target.cut || s.target->queue!=target.queue || s.target->swapchain!=target.swapchain ||
            s.target->swapchain_generation!=target.swapchain_generation || s.target->width!=width ||
            s.target->height!=height || s.target->format!=format)) return {};
        // Serialize only the one-use turn, never wait here for the XR worker.
        std::unique_lock turn{m_turn_mutex};
        if(m_stock_turn && (m_stock_turn->pose.schedule!=pose.schedule || m_stock_turn->claimed ||
            m_stock_turn->detached_left || (!eye && m_stock_turn->target.pair))) return {};
        auto lease=claim_private_camera_eye_locked(key,pose,cadence,eye,domain);
        if(!lease) return {};
        s.claim_us[eye]=std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now()-s.stock_sampled).count();
        if(!eye) {
            if(s.stock_predecessor && s.stock_predecessor->cut!=cut) ++m_stock_outcomes.cut_left;
            if(m_released_stock_projection && m_released_stock_projection->cut!=cut)
                m_released_stock_projection.reset();
            s.target=target;
            if(stock_single_source()) {
                m_stock_turn.reset();
                m_expected_right_tick.store(0,std::memory_order_release);
            } else {
                m_stock_turn=StockEyeTurn{key,pose,target,s.stock_sampled,s.stock_expiry,s.stock_framing};
                m_expected_right_tick.store(key.engine_frame+1,std::memory_order_release);
            }
        } else {
            m_stock_turn.reset();
            m_expected_right_tick.store(0,std::memory_order_release);
            m_turn_pending.store(false,std::memory_order_release);
        }
        m_stock_wake.notify_one();
        return AlternateEye{std::move(*lease),target.pair,eye,0};
    }
    if(retry_cut) return {};
    uint64_t expected_acquire{};
    if(stock && left && key.engine_frame>left->engine_frame) {
        const auto gap=key.engine_frame-left->engine_frame;
        if(gap<=2 && left->acquire_sequence<=UINT64_MAX-gap) {
            const auto expected=left->acquire_sequence+gap;
            if(previous_acquire>=left->acquire_sequence && previous_acquire<expected &&
                stock_afr_can_follow(*left,pose,key.engine_frame,expected)) expected_acquire=expected;
        }
    }
    const bool next=left && left->cadence==cadence && left->stock_scene()==stock &&
        left->pose.session_epoch==pose.session_epoch &&
        left->pose.space_epoch==pose.space_epoch && left->pose.schedule < pose.schedule &&
        left->pose.sequence < pose.sequence && left->camera_owner==owner && left->camera_generation==generation &&
        left->camera_cut==cut && left->queue==reinterpret_cast<uintptr_t>(queue) &&
        left->swapchain==reinterpret_cast<uintptr_t>(swapchain) && left->swapchain_generation==swapchain_generation &&
        left->width==width && left->height==height && left->format==format &&
        (stock ? expected_acquire!=0 : left->engine_frame==key.engine_frame-1);
    if(left && !next && stock) try {
        static unsigned reports{};
        if(reports<6) {
            ++reports;
            log::write(log::Level::Info,"Stock AFR restarted pair: previous frame="+std::to_string(left->engine_frame)+
                " frame="+std::to_string(key.engine_frame)+" previous_cut="+std::to_string(left->camera_cut)+
                " cut="+std::to_string(cut)+" previous_acquire="+std::to_string(left->acquire_sequence)+
                " current_acquire="+std::to_string(previous_acquire)+
                " predicted_gap_ns="+std::to_string(pose.display_time-left->pose.display_time));
        }
    } catch(...) {}
    const uint32_t eye=next ? 1u : 0u;
    auto lease=claim_private_camera_eye_locked(key,pose,cadence,eye,domain);
    if(!lease) return {};
    const auto pair=next ? left->pair : pose.schedule;
    if(!next) expected_acquire=0;
    m_private_schedule->target=ScheduledEyeTarget{pair,owner,generation,cut,reinterpret_cast<uintptr_t>(queue),
        reinterpret_cast<uintptr_t>(swapchain),swapchain_generation,width,height,format,expected_acquire};
    return AlternateEye{std::move(*lease),pair,eye,expected_acquire};
} catch(...) {return {};}

std::optional<CameraRenderLease> OpenXRRuntime::claim_private_camera_eye_locked(const CameraFrameKey& key,
    const CameraRenderPose& pose,CameraRenderCadence cadence,uint32_t eye,CameraLeaseDomain domain) {
    if(eye>1 || (!m_private_schedule && !m_stock_ahead) || m_private_schedule_failed || !presentation_ready() ||
        !pose.schedule || pose.session_epoch!=m_private_session_epoch || pose.space_epoch!=m_private_space_epoch) return {};
    auto* reserved=stock_owner(pose.schedule);
    if(!reserved || reserved->stock_cancelled) return {};
    auto& frame=*reserved;
    const auto* owner=frame.owner(eye);
    if(!owner || *owner!=key || (frame.shared_stock() && domain!=CameraLeaseDomain::StockOpenXR) ||
        frame.cadence!=cadence || frame.captured || frame.leases[eye] ||
        (frame.captured_eyes&(1u<<eye)) || !same_camera_render_pose(frame.pose,pose) ||
        (!frame.shared_stock() && cadence==CameraRenderCadence::AlternateSimulation && frame.leases[1u-eye])) return {};
    frame.leases[eye]=std::make_shared<CameraRenderLease::State>(key,pose,cadence,eye,domain);
    return CameraRenderLease(frame.leases[eye]);
}

bool OpenXRRuntime::try_snapshot_private_camera_pose(CameraRenderPose& output) {
    std::unique_lock frame_lock{m_frame_call_mutex,std::try_to_lock};
    if (!frame_lock.owns_lock()) return false;
    std::unique_lock pose_lock{m_pose_mutex,std::try_to_lock};
    if (!pose_lock.owns_lock()) return false;
    return private_camera_pose_locked(output);
}

bool OpenXRRuntime::private_camera_pose_locked(CameraRenderPose& output) {
    if (!presentation_ready() || m_pose_display_time <= 0 ||
        m_pose_display_time < m_private_space_change_time) return false;
    std::array<XrView, 2> views{};
    for (size_t eye = 0; eye < 2; ++eye) {
        views[eye] = XrView{XR_TYPE_VIEW};
        views[eye].pose = m_eye_poses[eye];
        views[eye].fov = m_eye_fovs[eye];
    }
    if(atlas::single() && !atlas::parallel_render_views(views)) {
        if(!m_native_optics_warning) {
            log::write(log::Level::Warning,"Native rejected this eye geometry. If tracking is valid, try Synced or AFR.");
            m_native_optics_warning=true;
        }
        return false;
    }
    XrPosef baseline = m_private_camera_baseline;
    if (!m_private_camera_baselined && !camera_center_pose(views, baseline)) return false;
    CameraRenderPose prepared;
    if (!make_camera_render_pose(m_private_session_epoch, m_private_space_epoch,
        m_eye_view_sequence, m_pose_display_time, m_eye_state_flags, views, baseline, prepared)) return false;
    m_private_camera_baseline = baseline;
    m_private_camera_baselined = true;
    output = prepared;
    return true;
}

void OpenXRRuntime::clear_private_camera_frames() {
    if (m_private_pair_active) {
        m_pending_sequential_scene_valid = {};
        m_pending_sequential_projection_valid = false;
        m_sequential_scene_valid = {};
        m_sequential_projection_valid = false;
    }
    m_private_pair.reset();
    m_private_pair_active = false;
}

void OpenXRRuntime::request_recenter() noexcept {
    m_recenter_requested.store(true,std::memory_order_release);
}

bool OpenXRRuntime::apply_pending_recenter_locked() {
    if (m_private_schedule) return true; // Both eyes keep their original reserved pose.
    if (!m_recenter_requested.load(std::memory_order_acquire)) return true;
    if (m_private_space_epoch == UINT64_MAX) {
        m_private_schedule_failed = true;
        clear_private_camera_frames();
        return false;
    }
    if (!m_recenter_requested.exchange(false,std::memory_order_acq_rel)) return true;
    clear_private_camera_frames();
    // Retire legacy sequential pairs too, even when no private pair is active.
    m_pending_sequential_scene_valid = {};
    m_pending_sequential_projection_valid = false;
    m_sequential_scene_valid = {};
    m_sequential_projection_valid = false;
    m_pose_refresh_requested.store(false,std::memory_order_release);
    m_next_pose_display_time.store(0,std::memory_order_release);
    m_ui_anchor_valid = false;
    m_ui_fit_dirty = true;
    {
        std::scoped_lock pose_lock{m_pose_mutex};
        ++m_private_space_epoch;
        m_private_camera_baselined = false;
        m_pose_display_time = 0;
        m_eye_state_flags = 0;
        m_sequential_render_pose_valid = false;
        m_sequential_render_state_flags = 0;
        m_head_pose_valid = false;
        m_head_pose_baselined = false;
        m_director_pose_baselined = false;
        m_stereo_pose_baselined = false;
        m_consumed_head_pose_sequence = m_head_pose_sequence;
    }
    log::write(log::Level::Info,"OpenXR recenter applied at an unreserved frame boundary; awaiting valid tracking for the new camera/UI baseline");
    return true;
}

bool OpenXRRuntime::discard_private_camera_frames(bool preserve_schedule) {
    std::scoped_lock frame_lock{m_frame_call_mutex};
    if (preserve_schedule && m_private_scheduling) return true;
    clear_private_camera_frames();
    return false;
}

PrivateSceneCaptureResult OpenXRRuntime::capture_scene_from_game_for_render(VkImage image,
    uint32_t wait_count, const VkSemaphore* waits, const CameraRenderReceipt& receipt) {
    std::scoped_lock frame_lock{m_frame_call_mutex};
    const auto started=receipt.stock_scene() ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    double host_copy_ms{};
    const auto report_stock=[&](const char* stage) noexcept {
        if(!receipt.stock_scene()) return;
        static unsigned reports{};
        if(reports>=12) return;
        ++reports;
        try {
            std::ostringstream message;
            message<<"Stock AFR copy stage="<<stage<<" eye="<<receipt.eye<<" frame="<<receipt.engine_frame
                <<" cut="<<receipt.camera_cut<<" pair="<<receipt.pair<<" schedule="<<receipt.pose.schedule
                <<" acquire="<<receipt.acquire_sequence<<" copy_ms="<<std::chrono::duration<double,std::milli>(
                    std::chrono::steady_clock::now()-started).count()<<" host_copy_ms="<<host_copy_ms;
            if(const auto& left=m_private_pair.pending_left())
                message<<" pending_left="<<left->engine_frame<<':'<<left->pair<<':'<<left->acquire_sequence;
            log::write(log::Level::Info,message.str());
        } catch(...) {}
    };
    const auto reject=[&](const char* stage) {
        report_stock(stage);return PrivateSceneCaptureResult::RejectedBeforeSubmit;
    };
    if(receipt.stock_shared_pose) return reject("requires-deferred-copy");
    if (m_private_scheduling) {
        if (!m_private_schedule || m_private_schedule_failed || m_private_schedule->captured ||
            !receipt.camera_cut || !receipt.image_generation || !receipt.output_execution ||
            (!receipt.stock_scene() && !receipt.output_version) ||
            receipt.engine_frame!=m_private_schedule->key.engine_frame ||
            receipt.cadence!=m_private_schedule->cadence || receipt.eye>1 ||
            (m_private_schedule->captured_eyes & (1U<<receipt.eye)) ||
            !same_camera_render_pose(receipt.pose,m_private_schedule->pose)) return reject("reservation");
        const auto& leases=m_private_schedule->leases;
        if((leases[0] || leases[1]) && (!leases[receipt.eye] ||
            !leases[receipt.eye]->live.load(std::memory_order_acquire))) return reject("lease");
        if(receipt.stock_scene() != (leases[receipt.eye] &&
            leases[receipt.eye]->domain==CameraLeaseDomain::StockOpenXR)) return reject("domain");
        if(m_private_schedule->target && !m_private_schedule->target->matches(receipt))
            return reject("scheduled-target");
    } else if (receipt.pose.schedule || receipt.stock_scene()) return reject("no-reservation");
    {
        std::scoped_lock pose_lock{m_pose_mutex};
        if (!presentation_ready() || receipt.pose.session_epoch != m_private_session_epoch ||
            receipt.pose.space_epoch != m_private_space_epoch || receipt.pose.display_time < m_private_space_change_time ||
            receipt.pose.sequence > m_eye_view_sequence) return reject("session-pose");
    }
    if (receipt.image != reinterpret_cast<uintptr_t>(image) ||
        receipt.queue != reinterpret_cast<uintptr_t>(m_game_scene_capture.queue) ||
        receipt.width != m_game_scene_capture.extent.width || receipt.height != m_game_scene_capture.extent.height ||
        receipt.format != static_cast<uint32_t>(m_game_scene_capture.format)) return reject("copy-source");
    if (m_private_pair.retire_before_cut(receipt.camera_cut)) {
        m_pending_sequential_scene_valid = {};
        m_pending_sequential_projection_valid = false;
        m_sequential_scene_valid = {};
        m_sequential_projection_valid = false;
    }
    if (m_private_pair.inspect(receipt) == CameraPairResult::Rejected) return reject("pair-order");
    const auto byte_size = static_cast<size_t>(m_game_scene_capture.byte_size);
    if (!byte_size || !m_game_scene_capture.mapped) return reject("staging");
    auto& target = m_pending_sequential_scene_bytes[receipt.eye];
    try { target.resize(byte_size); } catch (...) { return PrivateSceneCaptureResult::RejectedBeforeSubmit; }
    // Validate and allocate before consuming ANY application semaphore. GPU
    // completion and durable image bytes precede metadata publication.
    bool attempted{};
    try {
        // The copy fence already covers the layout restored for Present.
        // Do not signal a semaphore whose later WSI wait we cannot retire.
        if (!capture_scene_from_game_impl(image, wait_count, waits, false, &attempted))
            return attempted ? PrivateSceneCaptureResult::SubmissionUncertain : reject("record-copy");
    } catch (...) {
        return attempted ? PrivateSceneCaptureResult::SubmissionUncertain : PrivateSceneCaptureResult::RejectedBeforeSubmit;
    }
    if (!m_private_pair_active) {
        m_pending_sequential_scene_valid = {};
        m_sequential_scene_valid = {};
        m_sequential_projection_valid = false;
        m_private_pair_active = true;
    }
    if (receipt.eye == 0) m_pending_sequential_scene_valid = {};
    const auto host_started=receipt.stock_scene() ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    std::memcpy(target.data(), m_game_scene_capture.mapped, byte_size);
    if (receipt.stock_scene())
        host_copy_ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-host_started).count();
    const auto committed = m_private_pair.commit(receipt);
    if (committed == CameraPairResult::Rejected) return PrivateSceneCaptureResult::SubmissionUncertain;
    report_stock(committed==CameraPairResult::Complete ? "right-copied" : "left-copied");
    if (m_private_schedule) {
        if(const auto& lease=m_private_schedule->leases[receipt.eye]) lease->live.store(false,std::memory_order_release);
        m_private_schedule->captured_eyes |= 1U<<receipt.eye;
        m_private_schedule->captured = m_private_schedule->cadence == CameraRenderCadence::AlternateSimulation ||
            m_private_schedule->captured_eyes == 3;
    }
    m_pending_sequential_scene_valid[receipt.eye] = true;
    if (committed == CameraPairResult::Complete) {
        for (size_t eye = 0; eye < 2; ++eye) {
            m_sequential_scene_bytes[eye].swap(m_pending_sequential_scene_bytes[eye]);
            const auto& rendered = (*m_private_pair.complete())[eye];
            m_sequential_projection_views[eye] = rendered.pose.views[eye];
            m_sequential_projection_views[eye].fov = rendered.rendered_fov;
        }
        m_pending_sequential_scene_valid = {};
        m_sequential_scene_valid = {true, true};
        m_sequential_projection_valid = true;
        ++m_sequential_pair_generation;
    }
    return PrivateSceneCaptureResult::Captured;
}

bool OpenXRRuntime::readback_receipt_current(const CameraRenderReceipt& r) const noexcept {
    if(!presentation_ready() || m_private_schedule_failed || !r.stock_scene() || r.eye>1 ||
        !r.image_generation || !r.output_execution || r.cadence!=CameraRenderCadence::AlternateSimulation) return false;
    const auto* owner=stock_owner(r.pose.schedule);
    if(!owner) return false;
    const auto& s=*owner;
    if(s.stock_cancelled) return false;
    const auto& lease=s.leases[r.eye];
    const auto* key=s.owner(r.eye);
    if(s.shared_stock() && !same_fov(r.rendered_fov,s.pose.views[r.eye].fov)) return false;
    return key && key->engine_frame==r.engine_frame && !s.captured && !(s.captured_eyes&(1u<<r.eye)) &&
        r.stock_shared_pose==s.shared_stock() && (!s.shared_stock() || std::chrono::steady_clock::now()<s.stock_expiry) &&
        r.pose.session_epoch==m_private_session_epoch && r.pose.space_epoch==m_private_space_epoch &&
        same_camera_render_pose(s.pose,r.pose) && lease && lease->domain==CameraLeaseDomain::StockOpenXR &&
        lease->live.load(std::memory_order_acquire) && s.target && s.target->matches(r);
}

bool OpenXRRuntime::prepare_stock_readback_locked(const GameVulkanCopyContext& game,const StockDisplayImage& r,
    StockReadback& slot) {
    const auto swapchain=r.swapchain;
    if(m_stock_copy_swapchain && (m_stock_copy_swapchain!=swapchain || m_stock_copy_generation!=r.generation))
        return false; // Wait for explicit retirement, not just a different image handle.
    if(m_retired_stock_signal_device && m_retired_stock_signal_device!=game.device) return false;
    if(!m_stock_copy_swapchain && m_retired_stock_signal_count+2*stock_copy_slots>m_retired_stock_signals.size()) return false;
    auto& c=m_game_scene_capture;
    if(m_stock_admission_open) {
        // Never resize a detached upload or re-create either device's
        // resources while the driver is using them.
        if(!c.mapped || c.device!=game.device || c.extent.width!=r.extent.width ||
            c.extent.height!=r.extent.height || c.format!=r.format) return false;
    } else if(!prepare_scene_copy(game,r.extent,r.format)) return false;
    if(!c.get_fence_status || !c.free_command_buffers || c.queue!=game.queue || slot.poisoned) return false;
    if(slot.ready) return true;
    if(slot.buffer || slot.memory || slot.command || slot.fence) return false;
    m_stock_copy_swapchain=swapchain;m_stock_copy_generation=r.generation;
    VkBufferCreateInfo buffer{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    buffer.size=c.byte_size;buffer.usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT;buffer.sharingMode=VK_SHARING_MODE_EXCLUSIVE;
    const auto failed=[&] {slot.poisoned=true;return false;};
    if(c.create_buffer(c.device,&buffer,nullptr,&slot.buffer)!=VK_SUCCESS) return failed();
    VkMemoryRequirements memory{};c.get_buffer_memory_requirements(c.device,slot.buffer,&memory);
    VkPhysicalDeviceMemoryProperties properties{};game.get_memory_properties(game.physical_device,&properties);
    constexpr auto host=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    auto type=find_memory_type(memory.memoryTypeBits,properties,host|VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    slot.uncached=type==properties.memoryTypeCount;
    if(type==properties.memoryTypeCount) type=find_memory_type(memory.memoryTypeBits,properties,host);
    if(type==properties.memoryTypeCount) return failed();
    const VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,nullptr,memory.size,type};
    const VkCommandBufferAllocateInfo cmd{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,nullptr,c.command_pool,
        VK_COMMAND_BUFFER_LEVEL_PRIMARY,1};
    const VkSemaphoreCreateInfo sem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    const VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if(c.allocate_memory(c.device,&allocation,nullptr,&slot.memory)!=VK_SUCCESS ||
        c.bind_buffer_memory(c.device,slot.buffer,slot.memory,0)!=VK_SUCCESS ||
        c.map_memory(c.device,slot.memory,0,c.byte_size,0,&slot.mapped)!=VK_SUCCESS ||
        c.allocate_command_buffers(c.device,&cmd,&slot.command)!=VK_SUCCESS ||
        c.create_fence(c.device,&fence,nullptr,&slot.fence)!=VK_SUCCESS ||
        c.create_semaphore(c.device,&sem,nullptr,&slot.ready)!=VK_SUCCESS) return failed();
    if(single_display(stock_display_launch.load()) && c.cmd_copy_buffer_to_image) {
        // Reserve only command resources here, never while trying to hide a
        // missed frame. The normal slot remains usable if this is unsupported.
        auto& monitor=m_monitor_slots[r.index];
        VkCommandBuffer command{};
        VkFence done{};
        VkSemaphore signal{};
        if(c.allocate_command_buffers(c.device,&cmd,&command)==VK_SUCCESS) {
            monitor.command=command;
            if(c.create_fence(c.device,&fence,nullptr,&done)==VK_SUCCESS) {
                monitor.fence=done;
                if(c.create_semaphore(c.device,&sem,nullptr,&signal)==VK_SUCCESS) monitor.ready=signal;
            }
        }
    }
    return true;
}

bool OpenXRRuntime::prepare_stock_spectator_locked(const GameVulkanCopyContext& game) {
    auto& s=m_stock_spectator;
    if(s.attempted) return s.bound;
    s.attempted=true;
    const auto& c=m_game_scene_capture;
    if(!c.cmd_copy_buffer_to_image || !c.create_buffer || !game.get_memory_properties) return false;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size=c.byte_size;
    info.usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    info.sharingMode=VK_SHARING_MODE_EXCLUSIVE;
    VkBuffer buffer{};
    if(c.create_buffer(c.device,&info,nullptr,&buffer)!=VK_SUCCESS) return false;
    s.buffer=buffer;
    VkMemoryRequirements req{};
    c.get_buffer_memory_requirements(c.device,s.buffer,&req);
    VkPhysicalDeviceMemoryProperties props{};
    game.get_memory_properties(game.physical_device,&props);
    const auto type=find_memory_type(req.memoryTypeBits,props,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if(type==props.memoryTypeCount) return false;
    const VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,nullptr,req.size,type};
    VkDeviceMemory memory{};
    if(c.allocate_memory(c.device,&allocation,nullptr,&memory)!=VK_SUCCESS) return false;
    s.memory=memory;
    if(c.bind_buffer_memory(c.device,s.buffer,s.memory,0)!=VK_SUCCESS) return false;
    s.bound=true;
    return true;
}

bool OpenXRRuntime::spectator_can_follow(const StockDisplayImage& t,uint64_t cut,uint64_t pair,bool world_gap) const {
    const auto& s=m_stock_spectator;
    if(s.last_index>=stock_copy_slots) return false;
    const auto& last=s.isolated ? m_monitor_slots[s.last_index] : m_stock_readbacks[s.last_index];
    const auto& status=s.isolated ? m_monitor_status[s.last_index] : m_stock_present_status[s.last_index];
    // A short engine stall can span 350 ms but only one acquisition. Cover
    // the first few returning desktop frames, never a panel, cut or XR eye.
    const bool bridge=!pair && world_gap && single_display(stock_display_launch.load()) &&
        t.acquisition-s.first_acquisition<=4;
    // A right must match this exact left. A verified, unpaired world
    // present may also keep the last left on the monitor. This consumes
    // the right slot for mirroring only; it is never an XR receipt.
    return cut && s.bound && s.cut==cut && s.pair &&
        (pair ? !s.restored && pair==s.pair : s.restored || world_gap) &&
        m_stock_copy_swapchain==t.swapchain && m_stock_copy_generation==t.generation &&
        t.acquisition>s.last_acquisition && t.acquisition-s.last_acquisition==1 &&
        // At 60 Hz even one missed reservation plus a clean drain can last
        // more than four acquires. Bound by time AND an unbroken WSI chain.
        t.acquisition-s.first_acquisition<=15 &&
        std::chrono::steady_clock::now()-s.saved<std::chrono::milliseconds(bridge ? 425 : 250) &&
        last.acquisition==s.last_acquisition && status.load(std::memory_order_acquire)==1;
}

bool OpenXRRuntime::spectator_can_recover(const StockDisplayImage& target,uint64_t cut) const {
    // Native saved the whole atlas. It never has a separate right present
    // to mark it restored. Require the same shot and uninterrupted WSI chain.
    return std::chrono::steady_clock::now()-m_stock_spectator.saved<std::chrono::milliseconds(250) &&
        spectator_can_follow(target,cut,0,single_display(stock_display_launch.load()));
}

void OpenXRRuntime::destroy_stock_readbacks(bool defer_present_signals) noexcept {
    m_scene_upload.stock={};
    m_gpu_unavailable=false;
    m_stock_world_visible=false;
    auto& c=m_game_scene_capture;
    if(c.device) for(auto* bank:{&m_stock_readbacks,&m_monitor_slots}) for(auto& s:*bank) {
#ifdef DETROITVR_PROFILE
        s.timing.release(c.device);
#endif
        if(s.command && c.free_command_buffers) c.free_command_buffers(c.device,c.command_pool,1,&s.command);
        if(s.fence) c.destroy_fence(c.device,s.fence,nullptr);
        if(s.ready) {
            // The copy fence does not retire the subsequent WSI wait. Keep
            // used semaphores across swapchain destruction/recreation.
            if(defer_present_signals && (s.acquisition || s.submission_uncertain)) {
                m_retired_stock_signal_device=c.device;m_retired_stock_signal_destroy=c.destroy_semaphore;
                m_retired_stock_signals[m_retired_stock_signal_count++]=s.ready;
            }
            else c.destroy_semaphore(c.device,s.ready,nullptr);
        }
        if(s.mapped) c.unmap_memory(c.device,s.memory);
        if(s.buffer) c.destroy_buffer(c.device,s.buffer,nullptr);
        if(s.memory) c.free_memory(c.device,s.memory,nullptr);
        s={};
    }
    if(c.device && m_stock_spectator.buffer) c.destroy_buffer(c.device,m_stock_spectator.buffer,nullptr);
    if(c.device && m_stock_spectator.memory) c.free_memory(c.device,m_stock_spectator.memory,nullptr);
    m_stock_spectator={};
    if(m_retired_stock_signal_device && !defer_present_signals) {
        while(m_retired_stock_signal_count)
            m_retired_stock_signal_destroy(m_retired_stock_signal_device,m_retired_stock_signals[--m_retired_stock_signal_count],nullptr);
        m_retired_stock_signal_device=VK_NULL_HANDLE;m_retired_stock_signal_destroy=nullptr;
    }
    m_stock_copy_swapchain=VK_NULL_HANDLE;m_stock_copy_generation=0;
    m_released_stock_projection.reset();
    m_stock_pose_interest_pending=false;
    m_stock_pose_requested=false;m_stock_pose_interest_until={};
    if(m_stock_display_serial) {
        m_stock_display_serial=0;m_stock_panel_pending=false;
        m_ui_rgba.clear();m_ui_image_ready=false;m_ui_upload_dirty=false;
        m_ui_logged=false;m_stock_panel_time={};
    }
}

void OpenXRRuntime::release_stock_swapchain(VkDevice device,VkSwapchainKHR swapchain) {
    std::scoped_lock lock{m_frame_call_mutex};
    std::scoped_lock transfers{m_stock_transfer_mutex};
    auto& c=m_game_scene_capture;
    if(!swapchain || swapchain!=m_stock_copy_swapchain || device!=c.device) return;
    cancel_stock_ahead();
    if(m_private_schedule && m_private_schedule->target &&
        m_private_schedule->target->swapchain==reinterpret_cast<uintptr_t>(swapchain)) close_private_schedule_empty();
    clear_private_camera_frames();
    const auto uncertain=[](const auto& s){return s.submission_uncertain || (s.poisoned && s.acquisition);};
    if(std::ranges::any_of(m_stock_readbacks,uncertain) || std::ranges::any_of(m_monitor_slots,uncertain))
        c.queue_wait_idle(c.queue);
    else for(auto* bank:{&m_stock_readbacks,&m_monitor_slots}) for(const auto& s:*bank) if(s.acquisition)
        c.wait_for_fences(c.device,1,&s.fence,VK_TRUE,UINT64_MAX);
    destroy_stock_readbacks(true);
}

namespace {
struct StockWorkerJob {OpenXRRuntime* runtime;HMODULE module;};

// Simulator control files may be on the same disk Detroit streams from.
// Never touch the filesystem on the eye-delivery worker. This callback
// owns no runtime pointer and cannot signal a later session.
struct SimulatorStopMonitor {
    std::wstring path;
    std::weak_ptr<std::atomic_bool> signal;
    HMODULE module{};

    static void CALLBACK run(PTP_CALLBACK_INSTANCE callback,void* context) noexcept {
        std::unique_ptr<SimulatorStopMonitor> job(static_cast<SimulatorStopMonitor*>(context));
        FreeLibraryWhenCallbackReturns(callback,job->module);
        (void)CallbackMayRunLong(callback);
        while(!job->signal.expired()) {
            const auto attrs=GetFileAttributesW(job->path.c_str());
            if(attrs!=INVALID_FILE_ATTRIBUTES && !(attrs&FILE_ATTRIBUTE_DIRECTORY)) {
                if(auto flag=job->signal.lock()) flag->store(true,std::memory_order_release);
                return;
            }
            Sleep(250);
        }
    }
};
}

bool OpenXRRuntime::start_simulator_stop_monitor() {
    if(m_simulator_stop_file.empty() || m_simulator_stop_signal) return false;
    auto signal=std::make_shared<std::atomic_bool>(false);
    auto job=std::make_unique<SimulatorStopMonitor>();
    job->path=m_simulator_stop_file;
    job->signal=signal;
    static int anchor{};
    if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
        reinterpret_cast<LPCWSTR>(&anchor),&job->module)) return false;
    auto* context=job.release();
    if(!TrySubmitThreadpoolCallback(SimulatorStopMonitor::run,context,nullptr)) {
        FreeLibrary(context->module);
        delete context;
        return false;
    }
    m_simulator_stop_signal=std::move(signal);
    return true;
}

bool OpenXRRuntime::start_stock_worker_locked() {
    if(m_stock_worker_active) return true;
    static int anchor{};
    HMODULE module{};
    if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,reinterpret_cast<LPCWSTR>(&anchor),&module)) return false;
    auto* job=new(std::nothrow) StockWorkerJob{this,module};
    if(job && TrySubmitThreadpoolCallback(complete_stock_on_worker,job,nullptr)) {
        m_stock_worker_active=true;return true;
    }
    delete job;FreeLibrary(module);return false;
}

OpenXRRuntime::StockCopySubmission OpenXRRuntime::queue_stock_eye_copy(const GameVulkanCopyContext& game,VkImage image,
    uint32_t wait_count,const VkSemaphore* waits,const CameraRenderReceipt& r,bool spectator_left) {
    DVR_ZONE("AFR eye copy");
    DVR_PAIR(r.pair);
    auto lock=try_stock_admission();
    // Losing admission for a right Present throws away both eyes. Allow
    // a short, bounded retry across worker handoffs, not a blocking lock.
    // The receipt and its original expiry are still checked after admission.
    if(!lock) lock=retry_stock_admission(r.eye==1 && r.stock_shared_pose);
    if(!lock) {++m_stock_busy_copy; DVR_MISS("AFR busy copy");return {};}
    if(!lock.owns_lock() || !readback_receipt_current(r) || r.image_index>=stock_copy_slots ||
        r.image!=reinterpret_cast<uintptr_t>(image) || r.queue!=reinterpret_cast<uintptr_t>(game.queue) ||
        !wait_count || wait_count>256 || !waits) return {};
    auto& schedule=*stock_owner(r.pose.schedule);
    if(schedule.stock_queued_eyes&(1u<<r.eye)) return {};
    if(schedule.shared_stock() && r.eye && (!schedule.stock_left_acquisition ||
        r.acquire_sequence<=schedule.stock_left_acquisition || r.acquire_sequence-schedule.stock_left_acquisition!=1)) {
        ++m_stock_outcomes.wrong_acquire;
        return {};
    }
    const StockDisplayImage target{reinterpret_cast<VkSwapchainKHR>(r.swapchain),r.swapchain_generation,
        r.acquire_sequence,r.image_index,image,{r.width,r.height},static_cast<VkFormat>(r.format)};
    // Even an instantaneous readback can't satisfy the worker's minimum
    // pre-Wait guard here. Leave the binary waits untouched for the caller's
    // normal missed-right / spectator-only path. Never predict a fence time.
    if(r.eye==1 && r.stock_shared_pose && schedule.delivery_paced &&
        std::chrono::steady_clock::now()+StockDeliveryBudget::minimum_guard>=schedule.stock_expiry) {
        note_stock_guard(schedule);
        ++m_stock_outcomes.skipped_queue_right;
        request_guard_successor_locked(schedule);
        return {};
    }
    std::unique_lock transfers{m_stock_transfer_mutex};
    auto result=queue_stock_copy_locked(game,target,wait_count,waits,StockFrameKind::World,&r,
        spectator_left && r.stock_shared_pose ? r.camera_cut : 0);
    if(!r.eye && schedule.stock_lead_wake) {
        auto wake=std::move(schedule.stock_lead_wake);
        transfers.unlock();
        lock.unlock();
        wake->notify_one();
    }
    return result;
}

OpenXRRuntime::StockCopySubmission OpenXRRuntime::queue_stock_spectator(const GameVulkanCopyContext& game,
    const StockDisplayImage& target,uint32_t count,const VkSemaphore* waits,uint64_t cut,uint64_t right_pair,bool world_gap,
    uint64_t dropped_left) {
    std::unique_lock transfers{m_stock_transfer_mutex,std::try_to_lock};
    StockCopySubmission result;
    if(!transfers) ++m_gap_busy;
    else {
        auto& s=m_stock_spectator;
        // If the *certified* next left missed XR admission, hold the
        // previously displayed left across that acquisition and its
        // exact right successor. Do not relabel the saved pixels.
        const bool following=right_pair && s.restored && right_pair==s.held_for;
        const auto restore_pair=following ? 0 : right_pair;
        if(!presentation_ready() || m_private_schedule_failed ||
            (dropped_left && (right_pair || !world_gap || dropped_left<=std::max(s.pair,s.held_for))) ||
            !spectator_can_follow(target,cut,restore_pair,world_gap)) {
            ++m_gap_identity;
            if(stock_single_source()) {
                static std::atomic_uint32_t misses{};
                if(++misses<=16 || misses%120==0) {
                    std::ostringstream line;
                    line<<"Native desktop hold declined: world="<<world_gap<<" cut="<<s.cut<<':'<<cut
                        <<" acquisition="<<s.last_acquisition<<':'<<target.acquisition
                        <<" savedPair="<<s.pair<<" dropped="<<dropped_left<<" held="<<s.held_for
                        <<" ageMs="<<std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now()-s.saved).count();
                    log::write(log::Level::Info,line.str());
                }
            }
        }
        else {
            result=queue_stock_copy_locked(game,target,count,waits,StockFrameKind::SpectatorOnly,nullptr,
                cut,restore_pair,world_gap);
            if(!result.present_status) ++m_gap_slot;
            else s.held_for=dropped_left;
        }
    }
    if(!result.present_status) ++m_stock_gap_missed;
    return result;
}

OpenXRRuntime::StockCopySubmission OpenXRRuntime::queue_stock_panel_copy(const GameVulkanCopyContext& game,
    const StockDisplayImage& target,uint32_t count,const VkSemaphore* waits,bool recovery,uint64_t spectator_cut) {
    std::unique_lock lock{m_frame_call_mutex,std::try_to_lock};
    if(!lock.owns_lock() || !ready() || m_private_schedule_failed || !m_ui_quad_enabled) return {};
    std::scoped_lock transfers{m_stock_transfer_mutex};
    return queue_stock_copy_locked(game,target,count,waits,
        recovery ? StockFrameKind::Recovery : StockFrameKind::Panel,nullptr,recovery ? spectator_cut : 0);
}

void OpenXRRuntime::select_stock_transfer(const GameVulkanCopyContext& game,StockReadback& slot) {
    if(m_gpu_unavailable || !game.gpu_access.enabled) return;
    if(!m_xr_access.matches(game.gpu_access)) {
        m_gpu_unavailable=true;
        log::write(log::Level::Info,"GPU copy: device/driver mismatch or XR capability absent; using host");
        return;
    }
    // The producer fence and Present for the previous acquisition have
    // retired. Its staged left can still be waiting for the right eye.
    if(!gpu::reserve(slot.lane,slot.spares)) return;
    if(!slot.lane) {
        VkPhysicalDeviceMemoryProperties g{},x{};
        game.get_memory_properties(game.physical_device,&g);
        m_vk_get_memory_properties(m_vk_physical_device,&x);
        const auto prepare=[&](bool storage,bool guides=false) -> std::shared_ptr<gpu::Lane> {
            auto lane=std::make_shared<gpu::Lane>();
            lane->game={game.device,game.queue_family,game.get_device_proc_addr};
            lane->xr={m_vk_device,m_queue_family,m_vk_get_device_proc_addr};
            if(!lane->build(m_game_scene_capture.byte_size*(guides?3:1),g,x,storage)) return {};
            lane->guides=guides;
            return lane;
        };
        // A combined storage/transfer allocation can fail even when the
        // driver advertised the feature. Retry the original transfer usage.
        std::shared_ptr<gpu::Lane> lane;
        if(m_xr_access.storage && game.gpu_access.storage) {
            if(m_resolve.reconstruction_mode==2 && m_resolve.previous && m_resolve.write_constants &&
               m_game_scene_capture.cmd_copy_buffer && reconstruction::guide_size(m_game_scene_capture.byte_size,
                   mv::ultraGuides.load() && m_resolve.fx_requested && m_resolve.fidelity ?
                       m_game_scene_capture.extent : VkExtent2D{}))
                lane=prepare(true,true);
            if(!lane) lane=prepare(true);
        }
        if(!lane) lane=prepare(false);
        if(!lane) {
            m_gpu_unavailable=true;
            log::write(log::Level::Warning,"GPU copy: Win32 buffer or semaphore import failed; using host");
            return;
        }
        slot.lane=std::move(lane);
    }
    slot.gpu_copy=true;
}

OpenXRRuntime::StockCopySubmission OpenXRRuntime::queue_stock_copy_locked(const GameVulkanCopyContext& game,
    const StockDisplayImage& target,uint32_t wait_count,const VkSemaphore* waits,StockFrameKind kind,
    const CameraRenderReceipt* eye,uint64_t spectator_cut,uint64_t spectator_right_pair,bool world_gap) {
    if(!target.image || !target.generation || !target.swapchain || !target.acquisition || target.index>=stock_copy_slots ||
        !target.extent.width || !target.extent.height || target.extent.width>16384 || target.extent.height>16384 ||
        !supports_cpu_scene_copy(target.format) || !wait_count || wait_count>256 || !waits ||
        m_stock_serial==UINT64_MAX || (kind==StockFrameKind::World)!=(eye!=nullptr)) return {};
    const bool gap=kind==StockFrameKind::SpectatorOnly;
    const bool isolated=gap && m_monitor_slots[target.index].ready && single_display(stock_display_launch.load());
    auto& slot=isolated ? m_monitor_slots[target.index] : m_stock_readbacks[target.index];
    auto& status=isolated ? m_monitor_status[target.index] : m_stock_present_status[target.index];
    // Reacquisition of this image orders its previous WSI wait. Do not use
    // the other bank to bypass an uncertain submit or failed presentation.
    const auto& other=isolated ? m_stock_readbacks[target.index] : m_monitor_slots[target.index];
    const auto& otherStatus=isolated ? m_stock_present_status[target.index] : m_monitor_status[target.index];
    if(other.submission_uncertain || other.poisoned || (other.acquisition &&
        (other.acquisition>=target.acquisition || otherStatus.load(std::memory_order_acquire)!=1))) return {};
    bool attempted{};
    try {
        if(gap) {
            // No XR lock here: never resize, allocate, start the worker or
            // touch the XR upload. Only use an existing, retired WSI slot.
            const auto& c=m_game_scene_capture;
            if(!slot.ready || slot.poisoned || !c.get_fence_status || c.device!=game.device || c.queue!=game.queue ||
                c.extent.width!=target.extent.width || c.extent.height!=target.extent.height || c.format!=target.format)
                return {};
        } else if(!prepare_stock_readback_locked(game,target,slot)) return {};
        // A cut can retire a schedule before the worker drains its receipt.
        // Only the frame-lock owner can reclaim it; a borrowed callback may
        // overlap a worker still reading the mapped image. Normal Present,
        // acquisition order and GPU completion checks still apply.
        const bool retired=eye && slot.serial && slot.receipt && !m_stock_admission_open &&
            slot.kind==StockFrameKind::World && slot.acquisition && !slot.submission_uncertain &&
            slot.receipt->pose.schedule && slot.receipt->pose.schedule<eye->pose.schedule &&
            !stock_owner(slot.receipt->pose.schedule) && slot.receipt->queue==eye->queue &&
            slot.receipt->swapchain==eye->swapchain && slot.receipt->swapchain_generation==eye->swapchain_generation &&
            slot.receipt->image_index==eye->image_index && slot.receipt->image==eye->image &&
            slot.receipt->acquire_sequence==slot.acquisition;
        if((slot.serial && !retired) ||
            (slot.acquisition && (slot.acquisition>=target.acquisition || status.load(std::memory_order_acquire)!=1 ||
                m_game_scene_capture.get_fence_status(game.device,slot.fence)!=VK_SUCCESS)) ||
            (!gap && !start_stock_worker_locked())) {
            if(eye) ++m_stock_outcomes.busy_slot;
            return {};
        }
        if(retired) {
            slot.receipt.reset();
            slot.serial=0;
            ++m_stock_outcomes.retired_slots;
        }
#ifdef DETROITVR_PROFILE
        if(!gap) {
            slot.timing.collect(game.device,true);
            DVR_EVENT(slot.timing.init(game.instance,game.get_instance_proc_addr,game.physical_device,
                game.queue_family,game.device,game.get_device_proc_addr));
        }
#endif
        if(eye && (!eye->stock_shared_pose || slot.uncached))
            m_pending_sequential_scene_bytes[eye->eye].resize(size_t(m_game_scene_capture.byte_size));
        MirrorCopy mirror=MirrorCopy::None;
        auto& s=m_stock_spectator;
        if(gap) {
            if(!spectator_can_follow(target,spectator_cut,spectator_right_pair,world_gap)) return {};
            mirror=MirrorCopy::RestoreOnly;
        } else if(kind==StockFrameKind::Recovery && spectator_can_recover(target,spectator_cut)) {
            // Recovery needs the clean authored frame, not the left snapshot.
            // Read back first, then restore only the WSI image.
            mirror=MirrorCopy::RestoreAfterRight;
        } else if(eye && spectator_cut) {
            if(!eye->eye && prepare_stock_spectator_locked(game)) mirror=MirrorCopy::SaveLeft;
            if(eye->eye && spectator_can_follow(target,spectator_cut,eye->pair)) mirror=MirrorCopy::RestoreAfterRight;
        }
        slot.gpu_copy=false;
        // Reuse here already proved the previous acquisition's fence.
        if(slot.acquisition) slot.producers.complete();
        slot.guides={};
        // A normal GPU transfer maps only sparse continuity probes on the
        // host. Request a complete host copy only for simulator exports,
        // and carry that decision with the exact submitted readback.
        slot.export_atlas=false;
        if(eye && !m_simulator_stop_file.empty() && atlas::enabled() &&
           (eye->pair==180 || eye->pair==630 || eye->pair==1080 || eye->pair==1800 || eye->pair==2880))
            slot.export_atlas=!atlas::single() || GetEnvironmentVariableW(L"DETROITVR_SAMPLE_ATLAS",nullptr,0);
        // Capture a short, bounded sample of the actual clipped lighting pass,
        // independent of the checkpoint's load time. Never arm this on a headset.
        if(eye && !m_simulator_stop_file.empty() && atlas::single() && m_clipped_samples<32 &&
           GetEnvironmentVariableW(L"DETROITVR_SAMPLE_ATLAS",nullptr,0)) {
            const auto f=atlas::Recorder::find(eye->pose.schedule,eye->pair,eye->camera_cut,eye->engine_frame);
            if(f && f->pairedIblClip && f->paired() && m_clipped_samples++%10==0) slot.export_atlas=true;
        }
        if(eye && eye->stock_shared_pose && !slot.uncached && settings_surface_available() &&
           (!atlas::enabled() || atlas::single())) select_stock_transfer(game,slot);
        if(eye && !eye->eye && slot.gpu_copy && slot.lane && slot.lane->guides &&
           eye->queue==reinterpret_cast<uintptr_t>(game.queue)) {
            auto f=atlas::Recorder::find(eye->pose.schedule,eye->pair,eye->camera_cut,eye->engine_frame);
            if(f && f->size.width==target.extent.width && f->size.height==target.extent.height) {
                auto guides=f->take_planes(eye->queue);
                if(guides.matches(m_game_scene_capture.byte_size)) slot.guides=std::move(guides);
            }
        }
        // The copy waits on the game's exact finished-image waits. For a
        // reused slot these follow reacquisition of this very WSI image.
        reconstruction::FenceBatch written;
        if(eye && m_resolve.reconstruction_mode==2 && game.queue==m_game_scene_capture.queue)
            written=reconstruction::producers.before_submit(reinterpret_cast<uintptr_t>(game.queue));
        if(!capture_scene_from_game_impl(target.image,wait_count,waits,true,&attempted,&slot,mirror)) {
#ifdef DETROITVR_PROFILE
            if(!attempted) slot.timing.pending=false;
#endif
            if(!attempted) return {};
            slot.poisoned=slot.submission_uncertain=true;
            return {PrivateSceneCaptureResult::SubmissionUncertain};
        }
        slot.producers=std::move(written);
        slot.serial=gap ? 0 : ++m_stock_serial;slot.kind=kind;
        slot.acquisition=target.acquisition;slot.queued=std::chrono::steady_clock::now();
        s.held_for=0;
        if(mirror==MirrorCopy::None) {
            s.pair=0;
            if(spectator_cut) ++m_stock_outcomes.spectator_missed;
        } else {
            if(mirror==MirrorCopy::SaveLeft) {
                s.cut=spectator_cut;s.pair=eye->pair;s.saved=slot.queued;s.first_acquisition=target.acquisition;
                ++m_stock_outcomes.spectator_saved;
            } else if(gap || kind==StockFrameKind::Recovery) ++m_stock_gap_count;
            else ++m_stock_outcomes.spectator_right;
            if(gap && !spectator_right_pair && !s.restored) ++m_gap_after_left;
            if(isolated) ++m_gap_isolated;
            if(gap && slot.queued-s.saved>=std::chrono::milliseconds(250)) ++m_gap_bridge;
            s.isolated=isolated;
            s.restored=mirror!=MirrorCopy::SaveLeft;
            s.last_acquisition=target.acquisition;s.last_index=target.index;
        }
        if(eye) {
            slot.receipt=*eye;
            slot.saw_present=slot.saw_fence=false;
            auto& schedule=*stock_owner(eye->pose.schedule);
            schedule.queued_us[eye->eye]=std::chrono::duration_cast<std::chrono::microseconds>(
                slot.queued-schedule.stock_sampled).count();
            if(eye->eye) {
                ++m_stock_outcomes.right_queued;
                m_stock_outcomes.queue_total_us+=schedule.queued_us[1]-schedule.claim_us[1];
            }
            if(eye->eye || stock_single_source())
                ++m_stock_outcomes.queue_ms[std::clamp<int64_t>((schedule.queued_us[eye->eye]+999)/1000,0,150)];
            schedule.stock_queued_eyes|=1u<<eye->eye;
            m_stock_submit_thread=GetCurrentThreadId();
            if(m_stock_rmb.load(std::memory_order_relaxed)) {
                schedule.stock_rmb_eyes|=1u<<eye->eye;
                if(eye->eye) ++m_stock_outcomes.rmb_right;
                else ++m_stock_outcomes.rmb_left;
            }
            if(!eye->eye) schedule.stock_left_acquisition=target.acquisition;
            m_stock_display_serial=slot.serial;
            // A queued left image is not a visible projection. Until the
            // second release succeeds a recent clean panel can still be used.
        }
        status.store(0,std::memory_order_release);
        if(!gap) m_stock_wake.notify_one();
        return {PrivateSceneCaptureResult::Captured,slot.ready,&status,gap ? nullptr : &m_stock_wake};
    } catch(...) {
        if(!attempted) return {};
        slot.poisoned=slot.submission_uncertain=true;
        return {PrivateSceneCaptureResult::SubmissionUncertain};
    }
}

bool OpenXRRuntime::publish_rendered_pixels(const CameraRenderReceipt& r,const StockReadback& slot,size_t bytes) {
    DVR_ZONE("AFR stage pixels");
    DVR_PAIR(r.pair);
    if(!m_private_schedule || !readback_receipt_current(r) || r.pose.schedule!=m_private_schedule->pose.schedule ||
        !slot.mapped || !bytes) return false;
    auto& pending=m_pending_sequential_scene_bytes[r.eye];
    if((!r.stock_shared_pose || slot.uncached) && pending.size()!=bytes) return false;
    if(m_private_pair.retire_before_cut(r.camera_cut) || !m_private_pair_active) {
        m_pending_sequential_scene_valid={};m_sequential_scene_valid={};m_sequential_projection_valid=false;
    }
    if(m_private_pair.inspect(r)==CameraPairResult::Rejected) return false;
    if(r.eye==0) m_pending_sequential_scene_valid={};
    const auto* pixels=static_cast<const std::byte*>(slot.mapped);
    if(!r.stock_shared_pose) {
        std::memcpy(pending.data(),pixels,bytes);
        pixels=pending.data();
    }
    if(r.stock_shared_pose) {
        // Both paths pin the diagnostic samples until lease revalidation.
        // Only the fallback copies full-frame pixels through the CPU.
        auto& upload=m_scene_upload;
        if(!upload.mapped || !upload.buffer || bytes!=upload.byte_size || bytes!=scene_byte_size(upload.extent) ||
            upload.extent.width!=r.width || upload.extent.height!=r.height ||
            uint32_t(upload.format)!=r.format || !r.pose.schedule || !r.pair) return false;
        SceneUpload::StagedEye eye,other;
        if(slot.gpu_copy) eye.lane=slot.lane;
        const bool single=stock_single_source(),mono=stock_mono();
        if(single && (r.eye || m_private_schedule->leases[1] || m_private_schedule->stock_right ||
           m_private_schedule->stock_queued_eyes!=1)) return false;
        // A camera cut can retire staged metadata while admission is open.
        // Take one snapshot of the left crop and menu before allowing it.
        const auto left_scene = upload.stock[0].scene;
        const bool host_menu=!eye.lane && (mono || !upload.stock[0].lane);
        const bool menu_frame=mono || (r.eye==1 && upload.stock[0].schedule==r.pose.schedule && upload.stock[0].pair==r.pair);
        const auto menu=menu_frame && !settings_surface_available() ? m_stock_menu.snapshot() : StockSettingsMenu::Snapshot{};
        stock_driver_wait(true,[&] {
            if(slot.uncached) {
                copy_mapped_input(pending.data(),pixels,bytes);
                pixels=pending.data();
            }
            if(!eye.lane) {
                DVR_ZONE("AFR copy to XR mapping");
                std::memcpy(static_cast<std::byte*>(upload.mapped)+r.eye*bytes,pixels,bytes);
            }
            // Inspect only the pinned source. The worker publishes the
            // resulting crop and samples *after* revalidating the lease.
            DVR_ZONE("AFR measure eye");
            eye.scene=stock_eye_rect(upload.extent,{pixels,bytes});
            atlas::Ticket light_frame;
            if(atlas::single() || (atlas::enabled() && !m_simulator_stop_file.empty())) {
                // Both runtimes need a submitted draw ticket. Only the simulator
                // reference comparison can export a shaded control image.
                auto f=atlas::Recorder::find(r.pose.schedule,r.pair,r.camera_cut,r.engine_frame);
                if(!r.eye) {
                    eye.paired_atlas=f && f->paired() && f->size.width==r.width && f->size.height==r.height &&
                        f->graphics==r.queue;
                    if(eye.paired_atlas) {
                        eye.world_depth=f->depthEye.read();
                        eye.world_color=f->colorEye.read();
                        eye.hud=f->screen_regions.read();
                        eye.clips=f->text_clips.read();
                        eye.dialogue=f->markers && m_dialogue_reader.load(std::memory_order_relaxed);
                        eye.mirror=f->reflection_regions.read();
                        eye.reactive=stock_regions::with_effects(eye.mirror,f->light_clips.read());
                        if(slot.guides.depth && eye.lane && eye.lane->guides && eye.world_depth.width*2==r.width &&
                           eye.world_depth.height==r.height && eye.world_color.width*2==r.width &&
                           eye.world_color.height==r.height) {
                            eye.guidance=slot.guides.velocity ? 2u : 1u;
                            eye.camera=slot.guides.camera;
                        }
                        eye.lighting={f->reflections>1,f->distinctIblImage,f->unknownIblImage,
                            f->pairedIblClip,f->unknownIblClip,f->projectedIbl};
                        light_frame=f;
                    }
                    const bool reconstruction=m_resolve.reconstruction_mode==2;
                    if(slot.export_atlas || r.pair<12 || r.pair%90==0 || (!eye.paired_atlas && r.pair%7==0) ||
                       (reconstruction && r.pair%900<6)) {
                        std::ostringstream msg;
                        msg<<"Native atlas base: pair="<<r.pair<<" tick="<<r.engine_frame
                           <<" ticket="<<bool(f)<<" split="<<eye.paired_atlas<<" area="<<eye.scene.offset.x
                           <<':'<<eye.scene.extent.width<<'x'<<eye.scene.extent.height;
                        if(f) msg<<" depth="<<f->depth<<" color="<<f->color<<" alpha="<<f->alpha
                            <<" direct="<<f->cloth<<" missed="<<f->missed<<" submitted="<<f->submitted
                            <<'/'<<f->recorded<<" hints="<<f->hud<<" markers="<<f->markers
                            <<" particles="<<f->billboards<<" halo="<<f->flares<<" sprites="<<f->sprites
                            <<" ibl="<<f->reflections<<" sameQueue="<<(f->graphics==r.queue)<<" conflict="<<f->conflict
                            <<" iblImage="<<f->firstIblImage<<" iblDistinct="<<f->distinctIblImage
                            <<" iblUnknown="<<f->unknownIblImage<<" iblClip="<<f->pairedIblClip
                            <<" iblProjected="<<f->projectedIbl
                            <<" iblUnverified="<<f->unknownIblClip
                            <<" portalMasks="<<f->portalMasks
                            <<" portalWorld="<<f->portalWorld<<" portalMatched="<<f->portalMatched
                            <<" rows="<<f->rows.x[0]<<':'<<f->rows.x[2]<<':'<<f->rows.x[3];
                        if(f) {
                            const auto z=f->depthEye.read(),rgb=f->colorEye.read();
                            msg<<" depthEye="<<z.width<<'x'<<z.height<<" colorEye="<<rgb.width<<'x'<<rgb.height;
                            if(f->mvPasses) msg<<" mvPasses="<<f->mvPasses<<" mvDepth="<<f->mvDepth<<" mvOpaque="<<f->mvOpaque;
                            if(reconstruction) msg<<" wsi="<<r.image_index<<" guides="<<eye.guidance
                                <<" planes="<<f->depthCopies<<':'<<f->velocityCopies<<" guideBusy="<<f->guideBusy
                                <<" lane="<<bool(eye.lane && eye.lane->guides)<<" velocityConflict="<<f->velocityConflict
                                <<" unsupportedGuide="<<f->guideUnsupported<<" sign="<<f->worldSign
                                <<" depthConflict="<<f->depthConflict;
                        }
                        log::write(log::Level::Info,msg.str());
                    }
                }
                if(slot.export_atlas && (!single || eye.paired_atlas)) try {
                    const auto file=std::filesystem::path(m_simulator_stop_file).parent_path()/
                        ("atlas-"+std::to_string(r.pair)+"-"+std::to_string(r.eye)+"-"+
                         std::to_string(r.width)+"x"+std::to_string(r.height)+".raw");
                    m_atlas_exports.enqueue(file,pixels,bytes);
                } catch(...) {} // Optional comparison data, never required for presentation.
            }
            eye.sampled=std::min(bytes,eye.sample.size());
            if(atlas::single() && eye.paired_atlas) {
                const auto& rect=eye.scene;
                const auto w=rect.extent.width/2, h=rect.extent.height;
                if(!w || !h || rect.offset.x<0 || rect.offset.y<0 ||
                   uint64_t(rect.offset.x)+rect.extent.width>r.width ||
                   uint64_t(rect.offset.y)+h>r.height) {eye.paired_atlas=false;return;}
                const auto* first=pixels+4*(size_t(rect.offset.y)*r.width+rect.offset.x);
                StockEyeContinuity::sample(eye.sample,first,w,h,r.width);
                const auto* second=first+4*(rect.extent.width-w);
                StockEyeContinuity::sample(other.sample,second,w,h,r.width);
                other.sampled=eye.sampled;
                // Read only the pinned rows for this exact paired ticket.
                // Check every candidate and clipped pass, plus periodic
                // controls so exposure changes can also be found independently.
                using Monitor=StockEyeContinuity;
                if(light_frame && eye.world_color.height &&
                   std::abs(float(w)/h-float(eye.world_color.width)/eye.world_color.height)<.005f &&
                   (eye.lighting.clipped || r.pair%60==0 ||
                    Monitor::broad_difference({Monitor::measure(eye.sample),Monitor::measure(other.sample)}))) {
                    DVR_ZONE("Native match lighting");
                    const auto& rows=light_frame->rows;
                    eye.lighting.match=StockLightMatch::measure<Monitor::side>(first,second,w,h,r.width,
                        rows.x,rows.y,light_frame->maxInvW);
                }
            } else if(bytes<eye.sample.size()) std::memcpy(eye.sample.data(),pixels,bytes);
            else StockEyeContinuity::sample(eye.sample,pixels,r.width,r.height);
            if(menu && host_menu)
                eye.menu_painted=mono ? StockSettingsMenu::paint(menu,
                    {static_cast<std::byte*>(upload.mapped),bytes},1,upload.format,upload.extent,eye.scene) :
                    paint_stock_menu(menu,left_scene,eye.scene);
        });
        if(!readback_receipt_current(r) || (atlas::enabled() && !r.eye && !eye.paired_atlas)) return false;
        eye.schedule=r.pose.schedule;
        eye.pair=r.pair;
        eye.shot={r.pose.session_epoch,r.pose.space_epoch,r.camera_owner,r.camera_generation,r.camera_cut,
            r.swapchain_generation,r.pose.schedule,r.engine_frame,r.engine_frame,r.pose.display_time,r.pose.calibration};
        for(unsigned i=0;i<2;++i) {
            const auto& f=r.pose.views[i].fov;
            eye.shot.fov[4*i]=f.angleLeft;eye.shot.fov[4*i+1]=f.angleRight;
            eye.shot.fov[4*i+2]=f.angleUp;eye.shot.fov[4*i+3]=f.angleDown;
            const auto& p=r.pose.relative_poses[i].position;
            const auto& q=r.pose.relative_poses[i].orientation;
            eye.shot.eyes[i]={{p.x,p.y,p.z},{q.x,q.y,q.z,q.w}};
        }
        eye.centered_mono=mono;
        upload.stock[r.eye]=eye;
        if(single) {
            // One source transaction: two tiles for Native, one full-width
            // picture for Mono. Never manufacture a second camera receipt.
            auto& frame=*m_private_schedule;
            if(mono) {
                if(!frame.mono_projection || !frame.mono_projection->matches(r.rendered_fov) ||
                   !eye.sampled || !eye.scene.extent.width || !eye.scene.extent.height || eye.paired_atlas) return false;
                other=eye;
            } else {
                if(!eye.paired_atlas || !other.sampled) return false;
                other.scene=eye.scene;
                other.schedule=eye.schedule;
                other.pair=eye.pair;
                other.paired_atlas=true;
                other.lane=eye.lane;
                other.shot=eye.shot;
            }
            if(!m_private_pair.retire_single_source(r)) return false;
            upload.stock[1]=other;
            frame.single_source=r;
            frame.captured_eyes=3;
            frame.captured=true;
            frame.leases[0]->live.store(false,std::memory_order_release);
            m_private_pair_active=true;
            m_sequential_projection_views=r.pose.views;
            m_sequential_projection_valid=true;
            m_sequential_scene_valid={};
            ++m_sequential_pair_generation;
            return true;
        }
    }
    const auto result=m_private_pair.commit(r);
    if(result==CameraPairResult::Rejected) return false;
    m_private_pair_active=true;
    m_private_schedule->leases[r.eye]->live.store(false,std::memory_order_release);
    m_private_schedule->captured_eyes|=1u<<r.eye;
    m_private_schedule->captured=!m_private_schedule->shared_stock() || m_private_schedule->captured_eyes==3;
    m_pending_sequential_scene_valid[r.eye]=!r.stock_shared_pose;
    if(result==CameraPairResult::Complete) {
        for(size_t eye{};eye<2;++eye) {
            if(!r.stock_shared_pose) m_sequential_scene_bytes[eye].swap(m_pending_sequential_scene_bytes[eye]);
            const auto& eye_receipt=(*m_private_pair.complete())[eye];
            m_sequential_projection_views[eye]=eye_receipt.pose.views[eye];
            m_sequential_projection_views[eye].fov=eye_receipt.rendered_fov;
        }
        m_pending_sequential_scene_valid={};m_sequential_scene_valid={!r.stock_shared_pose,!r.stock_shared_pose};
        m_sequential_projection_valid=true;++m_sequential_pair_generation;
    }
    return true;
}

void CALLBACK OpenXRRuntime::complete_stock_on_worker(PTP_CALLBACK_INSTANCE callback,void* context) noexcept {
    std::unique_ptr<StockWorkerJob> job(static_cast<StockWorkerJob*>(context));
    FreeLibraryWhenCallbackReturns(callback,job->module);
    (void)CallbackMayRunLong(callback);
    auto& runtime=*job->runtime;
    try {runtime.finish_stock_copies();}
    catch(...) {
        std::scoped_lock lock{runtime.m_frame_call_mutex};
        runtime.close_private_schedule_empty();runtime.clear_private_camera_frames();runtime.m_stock_worker_active=false;
    }
}

void OpenXRRuntime::stage_stock_panel_locked(const StockReadback& slot) {
    if(slot.kind==StockFrameKind::Recovery && hold_stock_world()) return;
    const auto& c=m_game_scene_capture;
    if(!slot.serial || slot.serial<=m_stock_display_serial || !slot.mapped || !m_ui_quad_enabled ||
        slot.kind==StockFrameKind::World || slot.receipt || !c.byte_size ||
        c.byte_size!=scene_byte_size(c.extent)) return;
    if(m_ui_width!=c.extent.width || m_ui_height!=c.extent.height) {
        m_ui_fit_dirty=true;
        m_ui_image_ready=false;
    }
    if(m_stock_display_kind!=slot.kind) m_ui_logged=false;
    m_ui_width=c.extent.width;m_ui_height=c.extent.height;
    m_ui_rgba.resize(size_t(c.byte_size));
    if(slot.uncached) copy_mapped_input(m_ui_rgba.data(),slot.mapped,m_ui_rgba.size());
    else std::memcpy(m_ui_rgba.data(),slot.mapped,m_ui_rgba.size());
    if(slot.kind==StockFrameKind::Recovery) ui::mark_recovery(m_ui_rgba,m_ui_width,m_ui_height);
    m_ui_composed_menu=true;m_ui_upload_dirty=true;m_ui_capture_sequence=slot.serial;
    m_stock_display_serial=slot.serial;m_stock_display_kind=slot.kind;
    m_stock_world_visible=false;
    m_released_stock_projection.reset();
    m_stock_panel_pending=true;m_stock_panel_time=slot.queued;
}

// Count completed xrEndFrame calls, not queued copies, predicted poses, or
// desktop presents. Sparse RGB checks diagnose black/duplicate images; they
// cannot distinguish temporal motion from stereo parallax.
// Snapshot text, not references to a mutable pair. File I/O takes the process
// log lock and can easily outlast the budget for the next Present callback.
struct OpenXRRuntime::WorkerReports {
    std::optional<StockBurst::Snapshot> burst;
    std::array<std::string,stock_copy_slots+4> lines;
    size_t count{};
    void add(std::string line) {
        if(count<lines.size()) lines[count++]=std::move(line);
    }
    void flush() noexcept {
        if(burst) {
            try { log::write(log::Level::Info,burst->line()); } catch(...) {}
            burst.reset();
        }
        for(size_t i=0;i<count;++i) try { log::write(log::Level::Info,lines[i]); } catch(...) {}
        count=0;
    }
    ~WorkerReports() { flush(); }
};

void OpenXRRuntime::record_stock_output(StockFrameKind kind,uint64_t pair,bool staged,WorkerReports* reports) noexcept try {
    auto& o=m_stock_outcomes;
    const auto now=std::chrono::steady_clock::now();
    if(o.start==std::chrono::steady_clock::time_point{}) o.start=now;
    if(kind==StockFrameKind::World) {
        if(!pair || pair==o.last_pair) return;
        o.last_pair=pair;++o.pairs;
        const auto samples=[&](size_t eye) -> std::span<const std::byte> {
            if(!staged) return m_sequential_scene_bytes[eye];
            const auto& data=m_scene_upload.stock[eye];
            return {data.sample.data(),data.sampled};
        };
        const auto l=samples(0),r=samples(1);
        bool left{},right{},different{};
        if(l.size()==r.size()) {
            const size_t step=staged ? 4 : 4*(1+l.size()/4096);
            for(size_t i{};i+3<l.size();i+=step) {
                for(size_t c{};c<3;++c) {
                    left|=l[i+c]>std::byte{8};
                    right|=r[i+c]>std::byte{8};
                    different|=l[i+c]!=r[i+c];
                }
                if(left && right && different) break;
            }
        }
        if(!left || !right) ++o.dark;
        if(!different) ++o.same_pixels;
    } else if(kind==StockFrameKind::Recovery) ++o.recoveries;
    else if(kind==StockFrameKind::Panel) {
        ++o.panels;
        o.last_timely={};
        m_stock_continuity={};
        m_stock_subtitles={};
        m_stock_backlog={};
        m_prediction.reset();
        m_delivery_monitor={};
        m_stock_burst.boundary();
        m_stock_last_tick_frame=0;
        m_stock_submit_thread=0;
        m_stock_slow_leads=0;
    }
    const auto ms=std::chrono::duration_cast<std::chrono::milliseconds>(now-o.start).count();
    if(ms<2000) return;
    if(o.last_timely!=std::chrono::steady_clock::time_point{})
        o.longest_gap_us=std::max<int64_t>(o.longest_gap_us,
            std::chrono::duration_cast<std::chrono::microseconds>(now-o.last_timely).count());
    const auto p95=[](const auto& bins) {
        uint64_t count{},acc{};
        for(auto n:bins) count+=n;
        for(size_t i{};i<bins.size();++i) {
            acc+=bins[i];
            if(acc*100>=95*count) return i;
        }
        return bins.size();
    };
    std::ostringstream out;
    out<<"Stock XR interval ms="<<ms<<" panels="<<o.panels<<" recovery="<<o.recoveries
       <<" prefetched="<<o.prefetched<<" overlap="<<o.overlapped<<" promoted="<<o.promoted
       <<" sameUpdate="<<o.same_update
       <<" atlasTail="<<o.atlas_tail<<" atlasFull="<<o.atlas_full
       <<" queueP95Ms="<<p95(o.queue_ms)<<" returnP95Ms="<<p95(o.return_ms)
       <<" longestGapUs="<<o.longest_gap_us
       <<" tileTriples="<<o.tiles.triples<<" reboundL="<<o.tiles.left<<" reboundR="<<o.tiles.right
       <<" reboundBoth="<<o.tiles.both<<" maxRebound="<<o.tiles.max_delta<<" cropChanges="<<o.tiles.crop_changes
       <<" flickerL="<<o.tiles.oscillating_left<<" flickerR="<<o.tiles.oscillating_right
       <<" flickerBoth="<<o.tiles.oscillating_both<<" exposureSplit="<<o.tiles.exposure_split
       <<" multiIblPairs="<<o.tiles.multiple_ibl<<" distinctIblPairs="<<o.tiles.distinct_ibl
       <<" unknownIblPairs="<<o.tiles.unknown_ibl<<" clippedIblPairs="<<o.tiles.clipped_ibl
       <<" unverifiedIblPairs="<<o.tiles.unverified_ibl<<" splitMultiIbl="<<o.tiles.split_multiple_ibl
       <<" splitClippedIbl="<<o.tiles.split_clipped_ibl
       <<" reprojectedIbl="<<o.tiles.reprojected_ibl<<" matchedChecks="<<o.tiles.matched_checks
       <<" matchedPoints="<<o.tiles.matched_points<<" matchedExposure="<<o.tiles.matched_exposure
       <<" unmatchedSplits="<<o.tiles.unmatched_splits
       <<" gapMiss="<<m_stock_gap_missed.exchange(0)<<" suppressedPanels="<<m_suppressed_stock_panels.exchange(0)
       <<" gapBusy="<<m_gap_busy.exchange(0)<<" gapIdentity="<<m_gap_identity.exchange(0)
       <<" gapSlot="<<m_gap_slot.exchange(0)<<" gapAfterLeft="<<m_gap_after_left.exchange(0)
       <<" newAfrPairs="<<(o.pairs-o.late_pairs)<<" matchedPairs=0 darkSample="<<o.dark
       <<" fittedPairs="<<o.fitted_pairs<<" widePairs="<<o.wide_pairs<<" rawPairs="<<o.raw_pairs
       <<" gradePairs="<<o.grade_pairs<<" gradeSplit="<<o.grade_split<<" immediateEyes="<<o.immediate_eyes
       <<" subtitlePairs="<<o.subtitle_pairs<<" subtitleOnlyL="<<o.subtitle_left<<" subtitleOnlyR="<<o.subtitle_right
       <<" subtitleEdges="<<o.subtitle_edges<<" subtitleHoles="<<o.subtitle_holes<<" subtitleOther="<<o.subtitle_other
       <<" equalRgbSample="<<o.same_pixels<<" expired="<<o.expired
       <<" latePairs="<<o.late_pairs<<" maxAgeUs="<<o.max_age_us<<" repeatedPairs="<<o.repeats
       <<" unclaimed="<<o.unclaimed<<" deferredLeft="<<o.deferred_left<<" rightConflict="<<o.right_conflicts
       <<" tickGaps="<<o.tick_gaps<<" tickResumes="<<o.tick_resumes
       <<" renderSkips="<<o.render_skips<<" deliveryBegins="<<o.delivery_begins
       <<" deliveryWaitUs="<<o.delivery_wait_us<<" deliveryBeginUs="<<o.delivery_begin_us
       <<" deliveryMaxWaitUs="<<o.delivery_max_wait_us
       <<" deliveryGuard="<<o.delivery_guard<<" deliveryMaxEndUs="<<o.delivery_max_end_us
       <<" firstDeferrals="<<o.first_deferrals<<" firstRoomUs="<<o.first_room_us
       <<" firstPrepareUs="<<o.first_prepare_us
       <<" guardSamples="<<o.guard_samples<<" guardClaimUs="<<o.guard_claim_us
       <<" guardRenderUs="<<o.guard_render_us<<" guardTailUs="<<o.guard_tail_us
       <<" deliveryTimed="<<o.delivery_timed<<" deliveryPastTarget="<<o.delivery_past_target
       <<" deliveryMaxPastUs="<<o.delivery_max_past_us
       <<" deliveryNoRender="<<o.delivery_no_render<<" deliveryBadClock="<<o.delivery_bad_clock
       <<" deliveryPoseOld="<<o.delivery_pose_old<<" deliveryPoseAhead="<<o.delivery_pose_ahead
       <<" deliveryWallExpired="<<o.delivery_wall_expired<<" deliveryRecovered="<<o.delivery_recovered
       <<" deliveryMaxPoseUs="<<o.delivery_max_pose_us<<" deliveryMaxPeriodUs="<<o.delivery_max_period_us
       <<" deliveryMaxPrepareUs="<<o.delivery_max_prepare_us
       <<" empty="<<o.empty<<" discarded="<<o.discarded
       <<" spectatorSaved="<<o.spectator_saved<<" spectatorRight="<<o.spectator_right
       <<" spectatorGap="<<m_stock_gap_count.exchange(0)<<" spectatorMiss="<<o.spectator_missed<<" cropped="<<o.cropped
       <<" claimTotalUs="<<o.claim_total_us<<" spacingTotalUs="<<o.spacing_total_us
       <<" rightRenderTotalUs="<<o.right_render_total_us<<" rightTailTotalUs="<<o.right_tail_total_us
       <<" borrowed="<<o.borrowed<<" skippedSuccessor="<<o.skipped_successor
       <<" closedNoR="<<o.closed_without_right<<" ineligibleR="<<o.ineligible_right
       <<" reservedBegin="<<m_turn_begins.exchange(0)<<" reservedClaim="<<m_turn_claims.exchange(0)
       <<" reservedLeft="<<m_turn_left_claims.exchange(0)
       <<" noLeftLease="<<o.no_left_lease<<" unclaimedR="<<o.right_unclaimed<<" tickDrops="<<m_stock_tick_drops.exchange(0)
       <<" cutLeft="<<o.cut_left<<" cutRestart="<<o.cut_restart<<" cutQueued="<<o.cut_queued<<" cutStaged="<<o.cut_staged
       <<" maxTickUs="<<o.max_tick_us<<" tickFrames="<<o.max_tick_frames
       <<" entryGapUs="<<o.entry_gap_us<<" admissionUs="<<o.admission_us<<" warmReturns="<<o.warm_returns
       <<" gameCompileUs="<<native_timing::game.take()<<" packedCompileUs="<<native_timing::packed.take()
       <<" mvCompileUs="<<native_timing::multiview.take()
       <<" workerCompileUs="<<native_timing::worker.take()<<" firstBindUs="<<native_timing::firstBind.take()
       <<" prepQueued="<<native_timing::queued.exchange(0)<<" prepShared="<<native_timing::coalesced.exchange(0)
       <<" prepDone="<<native_timing::completed.exchange(0)<<" prepFailed="<<native_timing::failed.exchange(0)
       <<" bindClaimed="<<native_timing::claimed.exchange(0)<<" bindJoined="<<native_timing::joined.exchange(0)
       <<" bindReady="<<native_timing::ready.exchange(0)<<" prepNoPass="<<native_timing::noPass.exchange(0)
       <<" prepNoLayout="<<native_timing::noLayout.exchange(0)<<" prepNoShader="<<native_timing::noModule.exchange(0)
       <<" prepSync="<<native_timing::otherSync.exchange(0)
       <<" prepHelpers="<<native_timing::helpers.exchange(0)<<" prepSlow="<<native_timing::slow.exchange(0)
       <<" cutHelpers="<<native_timing::cutHelpers.exchange(0)<<" cutPacked="<<native_timing::cutPacked.exchange(0)
       <<" cutFxHold="<<native_timing::cutHolds.exchange(0)
       <<" prepHit="<<native_timing::hits.exchange(0)<<" prepMiss="<<native_timing::misses.exchange(0)
       <<" prepFill="<<native_timing::fills.exchange(0)<<" prepBypass="<<native_timing::bypasses.exchange(0)
       <<" monitorIsolated="<<m_gap_isolated.exchange(0)<<" monitorBridge="<<m_gap_bridge.exchange(0)
       <<" busyBegin="<<m_stock_busy_begin.exchange(0)<<" busyClaim="<<m_stock_busy_claim.exchange(0)
       <<" beginRetry="<<m_stock_begin_retries.exchange(0)<<" beginAcquired="<<m_stock_begin_acquired.exchange(0)
       <<" cutRetry="<<m_stock_cut_retries.exchange(0)<<" cutRetryWon="<<m_stock_cut_recovered.exchange(0)
       <<" busyCopy="<<m_stock_busy_copy.exchange(0)<<" busyCancel="<<m_stock_busy_cancel.exchange(0)
       <<" busySlot="<<o.busy_slot<<" wrongAcquire="<<o.wrong_acquire
       <<" retiredSlots="<<o.retired_slots<<" guardRetries="<<o.guard_retries
       <<" latched="<<o.latched<<" reservedTotalUs="<<o.reserved_total_us<<" locateTotalUs="<<o.locate_total_us
       <<" lateBeforeRight="<<o.late_before_right<<" lateBeforeUpload="<<o.late_before_upload
       <<" lateAfterUpload="<<o.late_after_upload
       <<" queuedR="<<o.right_queued<<" renderUs="<<o.queue_total_us
       <<" presentsR="<<o.right_presents<<" presentUs="<<o.present_total_us
       <<" fencesR="<<o.right_fences<<" fenceUs="<<o.fence_total_us
       <<" stagedR="<<o.right_staged<<" stageUs="<<o.stage_total_us
       <<" fenceNaps="<<o.fence_naps<<" fenceHits="<<o.fence_hits
       <<" maxNapUs="<<o.max_nap_us<<" skippedStageR="<<o.skipped_staging<<" skippedStageL="<<o.skipped_left
       <<" skippedQueueR="<<o.skipped_queue_right<<" fenceDisabled="<<m_stock_fence_assist.disabled
       <<" maxScanUs="<<o.max_scan_us<<" maxWorkerLockUs="<<o.max_worker_lock_us<<" maxLateWakeUs="<<o.max_late_wake_us
       <<" maxFenceSeenUs="<<o.max_fence_seen_us<<" maxFencePendingUs="<<o.max_fence_pending_us;
    constexpr std::array cuts{"","Identity","History","Scale","Rotation","Translation"};
    static_assert(cuts.size()==static_cast<size_t>(StockCut::Count));
    for(size_t i=1;i<cuts.size();++i)
        out<<" cutBy"<<cuts[i]<<'='<<m_stock_cuts[i].exchange(0,std::memory_order_relaxed);
    out<<" travelL="<<m_stock_travel[0].exchange(0,std::memory_order_relaxed)
       <<" travelR="<<m_stock_travel[1].exchange(0,std::memory_order_relaxed)
       <<" translationGap="<<m_stock_cut_gap.exchange(0,std::memory_order_relaxed)
       <<" translationSeed="<<m_stock_cut_seed.exchange(0,std::memory_order_relaxed)
       <<" translationMotion="<<m_stock_cut_motion.exchange(0,std::memory_order_relaxed)
       <<" trimLeft="<<o.lead_samples<<" trimWake="<<o.lead_arrivals<<" trimUs="<<o.lead_total_us
       <<" trimMaxUs="<<o.lead_max_us<<" trimTimely="<<o.lead_timely<<" trimMiss="<<o.lead_missed
       <<" trimClaimUs="<<o.lead_claim_us<<" trimRenderUs="<<o.lead_render_us
       <<" rmbL="<<o.rmb_left<<" rmbR="<<o.rmb_right<<" rmbPairs="<<o.rmb_pairs<<" rmbEdges="<<o.rmb_edges
       <<" rmbBlueL="<<(o.rmb_pairs ? o.rmb_blue_left/int64_t(o.rmb_pairs) : 0)
       <<" rmbBlueR="<<(o.rmb_pairs ? o.rmb_blue_right/int64_t(o.rmb_pairs) : 0);
    out<<" menuOpens="<<m_stock_menu_opens.exchange(0,std::memory_order_relaxed)
       <<" menuRequested="<<m_stock_menu_requested.load(std::memory_order_relaxed)
       <<" menuPairs="<<o.menu_pairs<<" menuQuadUploads="<<o.menu_quad_uploads;
    if(m_motion.mode()) {
        const auto a=m_motion.take_activity();
        out<<" xrInput="<<a.sampled<<" xrTracked="<<a.tracked<<" xrStick="<<a.axes
           <<" xrSettingsRay="<<a.ray<<" xrSettingsSteps="<<a.nav
           <<" xrPanelInput="<<a.panels<<" xrGrip="<<a.grip<<" xrPanelRay="<<a.aimed
           <<" xrCursor="<<a.moves<<" xrClick="<<a.clicks
           <<" xrBack="<<a.backs<<" xrPlay="<<a.world<<" xrBlocked="<<a.blocked
           <<" xrBound="<<a.bound<<" xrPoses="<<a.poses<<" xrProfileChanges="<<a.profile_changes
           <<" xrRepairs="<<a.repairs<<" xrRepairFailures="<<a.repair_failures
           <<" xrRecovered="<<a.recoveries<<" xrSyncErrors="<<a.sync_errors;
    }
    out<<" selectedR="<<o.selected_right<<" selectUs="<<o.select_us
       <<" noR="<<o.no_right<<" noApplyR="<<o.before_apply<<" noUploadR="<<o.before_upload
       <<" noDrawR="<<o.before_draw<<" noPresentR="<<o.before_present<<" noCopyR="<<o.before_copy;
    constexpr std::array labels{"apply","upload","draw","wsi"};
    for(size_t i=0;i<labels.size();++i)
        out<<' '<<labels[i]<<"R="<<o.right_progress[i].count<<' '<<labels[i]<<"Us="<<o.right_progress[i].total_us;
    const auto gpu_us=uint32_t(o.gpu_upload_samples ? o.gpu_upload_us/o.gpu_upload_samples : 0);
    out<<" uploadGpuUs="<<gpu_us<<" gpuSources="<<o.gpu_sources<<" hostSources="<<o.host_sources
       <<" probeBytes="<<o.probe_bytes<<" resolvePairs="<<o.resolved<<" temporalPairs="<<o.blended
        <<" directResolves="<<o.direct_resolves<<" expandedTiles="<<o.wide_tiles<<" idleRenewals="<<o.idle_renewals
        <<" coldRestarts="<<o.cold_restarts
       <<" edge2D="<<o.edge_pairs<<" depthPairs="<<o.depth_pairs<<" velocityPairs="<<o.velocity_pairs
       <<" guidedPairs="<<o.guided_pairs<<" jitterPairs="<<o.jitter_pairs
       <<" fxPairs="<<o.fx_pairs<<" fxFallback="<<o.fx_fallback<<" fxRows="<<o.fx_rows
       <<" hudExcluded="<<o.hud_exclusions<<" hudComposite="<<o.hud_composites
       <<" hudPatches="<<o.hud_regions<<" dialogueHQ="<<o.dialogue_pairs
       <<" mirrorExcluded="<<o.mirror_exclusions
       <<" effectExcluded="<<o.effect_exclusions
       <<" balanceDispatch="<<o.balance_dispatches<<" detailDispatch="<<o.detail_dispatches
       <<" comfortPairs="<<o.comfort_pairs<<" documentFrames="<<o.document_frames
       <<" screenFrames="<<o.theater_frames<<" aimFrames="<<o.guide_frames
       <<" gpuNaps="<<o.gpu_naps<<" gpuHits="<<o.gpu_hits
       <<" gpuWaitUs="<<o.gpu_wait_us<<" gpuTimeouts="<<o.gpu_timeouts
       <<" tailDeferrals="<<o.tail_deferrals
       <<" motionPairs="<<o.motion_pairs<<" contrastPairs="<<o.contrast_pairs;
    // Approximate process usage, not free VRAM or the game's draw time.
    // Poll once per telemetry interval; no extra submission or fence wait.
    uint32_t localUse{},localBudget{};
    if(m_budget_query && m_vk_physical_device && o.pairs) {
        VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
        VkPhysicalDeviceMemoryProperties2 heaps{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2,&budget};
        m_budget_query(m_vk_physical_device,&heaps);
        for(uint32_t i=0;i<heaps.memoryProperties.memoryHeapCount;++i) {
            if(!(heaps.memoryProperties.memoryHeaps[i].flags&VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)) continue;
            localUse+=uint32_t(budget.heapUsage[i]>>20);
            localBudget+=uint32_t(budget.heapBudget[i]>>20);
        }
        if(localBudget) out<<" localUseMiB="<<localUse<<" localBudgetMiB="<<localBudget;
    }
    const auto missed=o.delivery_guard+o.expired+o.late_pairs;
    o.prediction.print(out);
    out<<" tailPaced="<<o.tail_paced<<" tailWoke="<<o.tail_woke<<" tailBusy="<<o.tail_busy
       <<" tailWaitUs="<<o.tail_wait_us<<" singlePresentN="<<o.single_presents
       <<" singlePresentUs="<<o.single_present_us<<" singleFenceN="<<o.single_fences
       <<" singleFenceUs="<<o.single_fence_us;
    if(!o.panels) m_delivery_monitor.report(out,now,o.longest_gap_us,missed);
    {
        std::lock_guard lock{m_stats_mutex};
        const auto previous=m_stats;
        m_stats={uint32_t((o.pairs-std::min(o.pairs,o.late_pairs))*10000/ms),uint32_t(p95(o.queue_ms)),
            StockDeliveryMonitor::ms(o.longest_gap_us),uint32_t(missed),gpu_us,!o.panels && o.pairs>0};
        m_stats.local_mib=localUse;
        m_stats.budget_mib=localBudget;
        m_stats.tick_us=uint32_t(std::min<uint64_t>(o.max_tick_us,UINT32_MAX));
        m_stats.append(previous);
    }
    if(reports) reports->add(out.str());
    else log::write(log::Level::Info,out.str());
    const auto last=o.last_pair;
    const auto last_timely=o.last_timely;
    o={};o.start=now;o.last_pair=last;o.last_timely=last_timely;
} catch(...) {}

bool OpenXRRuntime::stop_requested_locked() {
    return m_simulator_stop_signal && m_simulator_stop_signal->load(std::memory_order_acquire);
}

void OpenXRRuntime::retire_stock_simulator_locked() {
    // Detroit can exit without a final device callback. Drain the independent
    // XR session before process detach, never the game's queue from this worker.
    m_presentation_ready.store(false,std::memory_order_release);
    m_stock_pose_interest_pending=false;
    m_stock_pose_requested=false;
    m_stock_pose_interest_until={};
    m_stock_panel_pending=false;
    m_stock_display_serial=0;
    m_released_stock_projection.reset();
    close_private_schedule_empty();
    {
        // Game fences may still be pending. Drop only the independent XR
        // imports before the simulator destroys its own logical device.
        std::scoped_lock transfers{m_stock_transfer_mutex};
        if(m_vk_queue && m_vk_queue_wait_idle) m_vk_queue_wait_idle(m_vk_queue);
        for(auto& slot:m_stock_readbacks) {
            if(slot.lane) slot.lane->xr.release();
            for(auto& spare:slot.spares) if(spare) spare->xr.release();
        }
        m_scene_upload.stock={};
        m_xr_access={};
    }
    shutdown_runtime_locked();
    m_stock_worker_active=false;
    log::write(log::Level::Info,"Isolated simulator stopped; Detroit desktop remains active");
}

VkResult OpenXRRuntime::stock_copy_status_locked(const StockReadback& slot,int present_status,
    std::unique_lock<std::mutex>& transfers,std::chrono::steady_clock::time_point& poll_at) {
    using namespace std::chrono;
    const auto& c=m_game_scene_capture;
    const auto ready=c.get_fence_status(c.device,slot.fence);
    const bool single=slot.gpu_copy && stock_single_source();
    if(ready!=VK_NOT_READY || present_status!=1 || !slot.serial || slot.poisoned ||
        !slot.receipt || slot.receipt->eye!=(single ? 0 : 1) || !c.wait_for_fences ||
        !m_private_schedule || !m_private_schedule->delivery_paced || m_private_schedule->captured_eyes!=(single ? 0 : 1))
        return ready;

    // Replace the worker's normal 1 ms sleep with a wait that can wake
    // on the actual right copy. Never borrow from the delivery guard.
    const auto start=steady_clock::now();
    const auto slack=m_private_schedule->stock_expiry-start;
    // After a panel or video, rebuild the single-copy estimate from
    // non-blocking polls before risking a driver wait on a cold queue.
    if(single && !m_legacy_pacing && !m_delivery_monitor.fence_calibrated()) return ready;
    // A Native or Mono frame finishes on its only producer. A GPU lane no longer
    // needs to reserve time for the CPU's full image copy after that fence.
    auto tail=slot.gpu_copy && m_legacy_pacing ? 2500us : m_delivery_monitor.assist_start(start);
    if(single && !m_legacy_pacing) {
        const auto calibrated=m_delivery_monitor.single_assist(start,slack);
        if(start-slot.queued<calibrated &&
           m_stock_fence_assist.available(start,slot.queued,slot.serial,slack,tail,true))
            ++m_stock_outcomes.tail_deferrals;
        tail=calibrated;
    }
    const bool steady=single && !m_legacy_pacing && !m_delivery_monitor.pressure(start) &&
        !m_delivery_monitor.late_queue(start);
    if(!m_stock_fence_assist.available(start,slot.queued,slot.serial,slack,tail,slot.gpu_copy,steady) ||
        slack<=m_stock_delivery_budget.guard(m_private_schedule->state.predictedDisplayPeriod)+1ms ||
        !readback_receipt_current(*slot.receipt)) return ready;

    // Serial pins this slot and the frame lock protects device lifetime.
    // Let the next camera and other WSI slots progress. The caller rechecks
    // receipt ownership and the wall deadline before publishing anything.
    const auto fence=slot.fence;
    transfers.unlock();
    const auto result=stock_driver_wait(true,[&] {
        return c.wait_for_fences(c.device,1,&fence,VK_TRUE,1'000'000);
    });
    const auto elapsed=steady_clock::now()-start;
    transfers.lock();
    auto& o=m_stock_outcomes;
    ++o.fence_naps;
    if(slot.gpu_copy) {
        ++o.gpu_naps;o.gpu_hits+=result==VK_SUCCESS;
        o.gpu_timeouts+=result==VK_TIMEOUT;
        o.gpu_wait_us+=duration_cast<microseconds>(elapsed).count();
    }
    o.max_nap_us=std::max<uint64_t>(o.max_nap_us,duration_cast<microseconds>(elapsed).count());
    if(result==VK_SUCCESS) ++o.fence_hits;
    // Back off for slow wakes without turning the rest of the session
    // into a polling-only run unless the driver severely overslept.
    m_stock_fence_assist.record(start,elapsed,slot.serial);
    if(result==VK_TIMEOUT) poll_at=start+1ms;
    return result==VK_TIMEOUT ? VK_NOT_READY : result;
}

void OpenXRRuntime::finish_stock_copies() {
    using Clock=std::chrono::steady_clock;
    using Micros=std::chrono::microseconds;
    Clock::time_point previous_scan{},wake_deadline{};
    for(;;) {
        auto pause=std::chrono::milliseconds(1);
        auto poll_at=Clock::time_point::max();
        WorkerReports reports;
        {
            DVR_ZONE("AFR worker");
            const auto awake=Clock::now();
            std::scoped_lock lock{m_frame_call_mutex};
            drain_stock_cancellations_locked();
            if(stop_requested_locked()) {
                retire_stock_simulator_locked();
                return;
            }
            std::unique_lock transfers{m_stock_transfer_mutex};
            const auto now=Clock::now();
            if(previous_scan!=Clock::time_point{}) {
                auto& o=m_stock_outcomes;
                o.max_scan_us=std::max(o.max_scan_us,std::chrono::duration_cast<Micros>(now-previous_scan).count());
                o.max_worker_lock_us=std::max(o.max_worker_lock_us,std::chrono::duration_cast<Micros>(now-awake).count());
                o.max_late_wake_us=std::max(o.max_late_wake_us,std::chrono::duration_cast<Micros>(awake-wake_deadline).count());
            }
            previous_scan=now;
            bool pending{};
            StockReadback* newest{};
            for(size_t n{};n<m_stock_readbacks.size();++n) {
                auto& slot=m_stock_readbacks[n];
                if(!slot.serial || slot.receipt) continue;
                const auto status=m_stock_present_status[n].load(std::memory_order_acquire);
                const auto& c=m_game_scene_capture;
                const auto fence=c.get_fence_status(c.device,slot.fence);
                if(fence<0 || status<0) slot.poisoned=true;
                if(!slot.poisoned && (!status || fence==VK_NOT_READY) &&
                    now-slot.queued<std::chrono::milliseconds(250)) {pending=true;continue;}
                // Slot indices are not presentation order. A delayed fence must
                // never bring an earlier menu back after a scene transition.
                if(!slot.poisoned && status==1 && fence==VK_SUCCESS && slot.serial>m_stock_display_serial &&
                    (!newest || slot.serial>newest->serial)) {
                    if(newest) newest->serial=0;
                    newest=&slot;
                } else slot.serial=0;
            }
            if(newest) {
                // Frame lock prevents resize/teardown. The nonzero serial
                // excludes reuse of this slot while the desktop uses others.
                transfers.unlock();
                stage_stock_panel_locked(*newest);
                transfers.lock();
                newest->serial=0;
            }
            transfers.unlock();
            if(m_stock_panel_pending && now-m_stock_panel_time>std::chrono::milliseconds(250))
                m_stock_panel_pending=false;
            // A real pause/menu can arrive while a camera is only speculative.
            // Never let an unused reservation starve the panel or evict a
            // claimed eye. Recovery markers cannot interrupt a visible world.
            if(m_stock_panel_pending && m_stock_display_kind==StockFrameKind::Panel &&
                m_private_schedule && m_private_schedule->delivery_paced &&
                !m_private_schedule->key.engine_frame && !m_stock_ahead)
                close_private_schedule_empty();
            if(m_stock_pose_interest_pending.exchange(false,std::memory_order_acq_rel)) {
                m_stock_pose_interest_until=Clock::now()+stock_tick_interest;
                if(!m_private_schedule) m_stock_pose_requested=true;
            }
            if(m_private_schedule && m_private_schedule->shared_stock() &&
                (m_private_schedule->stock_cancelled || now>=m_private_schedule->stock_expiry)) {
                const bool unclaimed=!m_private_schedule->key.engine_frame && !m_private_schedule->stock_cancelled;
                if(unclaimed) ++m_stock_outcomes.unclaimed;
                if(!unclaimed && !m_private_schedule->stock_cancelled) {
                    const auto& s=*m_private_schedule;
                    trace_stock_pair(s,'X',now);
                    const unsigned last=stock_single_source() ? 0u : 1u;
                    const bool queued=(s.stock_queued_eyes&(1u<<last))!=0;
                    m_delivery_monitor.record(s.pose.schedule,'X',s.claim_us[last],
                        queued ? s.queued_us[last] : 0,
                        std::chrono::duration_cast<Micros>(now-s.stock_sampled).count(),now);
                    if((last || !queued || m_delivery_monitor.late_queue(now)) && stock_world_context(s))
                        m_stock_backlog.missed(s.key,now);
                    ++m_stock_outcomes.expired;
                    if(!queued) ++m_stock_outcomes.late_before_right;
                    else ++m_stock_outcomes.late_before_upload;
                }
                // Sample later stalls too, not just the first few misses after startup.
                if(!unclaimed && !m_private_schedule->stock_cancelled && m_stock_outcomes.expired<=2) {
                    const auto& s=*m_private_schedule;
                    reports.add("Stock AFR pair deadline frame="+std::to_string(s.key.engine_frame)+
                        " right="+std::to_string(s.stock_right ? s.stock_right->engine_frame : 0)+
                        " queued="+std::to_string(s.stock_queued_eyes)+" copied="+std::to_string(s.captured_eyes)+
                        " claimUs="+std::to_string(s.claim_us[0])+":"+std::to_string(s.claim_us[1])+
                        " queuedUs="+std::to_string(s.queued_us[0])+":"+std::to_string(s.queued_us[1]));
                }
                if(!defer_stock_deadline_locked() && !replace_missed_stock_frame_locked()) {
                    close_private_schedule_empty();clear_private_camera_frames();
                    if(unclaimed && now<m_stock_pose_interest_until) m_stock_pose_requested=true;
                }
            }
            transfers.lock();
            for(uint32_t eye{};eye<2;++eye) for(size_t n{};n<m_stock_readbacks.size();++n) {
                auto& slot=m_stock_readbacks[n];
                if(!slot.receipt || slot.receipt->eye!=eye) continue;
                // Pin next-pair receipts in their own WSI slots until their
                // matching Begin. They must not overwrite the active upload.
                if((m_stock_ahead && slot.receipt->pose.schedule==m_stock_ahead->pose.schedule) ||
                   (m_atlas_tail && slot.receipt->pose.schedule==m_atlas_tail->pose.schedule)) {
                    pending=true;
                    continue;
                }
                const auto& c=m_game_scene_capture;
                const auto state=m_stock_present_status[n].load(std::memory_order_acquire);
                const auto ready=stock_copy_status_locked(slot,state,transfers,poll_at);
                if(ready==VK_SUCCESS && m_private_schedule &&
                    slot.receipt->pose.schedule==m_private_schedule->pose.schedule &&
                    !m_private_schedule->timing.fence[eye])
                    m_private_schedule->timing.fence[eye]=std::chrono::duration_cast<Micros>(
                        Clock::now()-m_private_schedule->stock_sampled).count();
                if(ready<0) slot.poisoned=true;
                // Both clocks start at the game's copy submit. These are
                // overlapping first observations, including expired pairs.
                const bool single_copy=!eye && stock_single_source();
                if(single_copy && (!slot.saw_present || !slot.saw_fence)) {
                    const auto us=std::chrono::duration_cast<Micros>(Clock::now()-slot.queued).count();
                    auto& o=m_stock_outcomes;
                    if(state==1 && !slot.saw_present) {
                        slot.saw_present=true;++o.single_presents;o.single_present_us+=us;
                    }
                    if(ready==VK_SUCCESS && !slot.saw_fence) {
                        slot.saw_fence=true;++o.single_fences;o.single_fence_us+=us;
                        if(slot.gpu_copy && m_private_schedule &&
                           m_private_schedule->pose.schedule==slot.receipt->pose.schedule)
                            m_delivery_monitor.observe_fence(us);
                    }
                } else if(eye && (!slot.saw_present || !slot.saw_fence)) {
                    const auto us=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-slot.queued).count();
                    if(state==1 && !slot.saw_present) {
                        slot.saw_present=true;++m_stock_outcomes.right_presents;
                        m_stock_outcomes.present_total_us+=us;
                    }
                    if(ready==VK_SUCCESS && !slot.saw_fence) {
                        slot.saw_fence=true;++m_stock_outcomes.right_fences;
                        m_stock_outcomes.fence_total_us+=us;
                        m_delivery_monitor.observe_fence(us);
                        m_stock_outcomes.max_fence_seen_us=std::max(m_stock_outcomes.max_fence_seen_us,us);
                    } else if(ready==VK_NOT_READY) {
                        m_stock_outcomes.max_fence_pending_us=std::max(m_stock_outcomes.max_fence_pending_us,us);
                    }
                }
                const bool left_not_copied=eye && slot.receipt->stock_shared_pose && m_private_schedule &&
                    readback_receipt_current(*slot.receipt) && !(m_private_schedule->captured_eyes&1);
                if(state>=0 && (state==0 || ready==VK_NOT_READY || left_not_copied) && !slot.poisoned &&
                    now-slot.queued<std::chrono::nanoseconds(maximum_projection_pair_age)) {
                    pending=true;continue;
                }
                const auto r=*slot.receipt;
                // Do not hold the monitor's transfer lock over a full image
                // copy. Nonzero serial pins the slot through publication.
                transfers.unlock();
                // Don't spend another full image copy on a pair which already
                // fails the pre-Wait guard. The final check still runs after
                // staging for every admitted pair.
                const bool too_late=state==1 && ready==VK_SUCCESS && m_private_schedule &&
                    (eye || stock_single_source() || m_private_schedule->stock_queued_eyes==3) &&
                    m_private_schedule->delivery_paced && readback_receipt_current(r) &&
                    Clock::now()+m_stock_delivery_budget.guard(m_private_schedule->state.predictedDisplayPeriod)
                        >=m_private_schedule->stock_expiry;
                if(too_late) {
                    note_stock_guard(*m_private_schedule);
                    if(eye) ++m_stock_outcomes.skipped_staging;
                    else ++m_stock_outcomes.skipped_left;
                    request_guard_successor_locked(*m_private_schedule);
                }
                const bool published=!too_late && state==1 && ready==VK_SUCCESS &&
                    publish_rendered_pixels(r,slot,size_t(c.byte_size));
                transfers.lock();
                // The XR lane now owns copies. A retired WSI slot must not
                // pin the guide pool until the same image is acquired again.
                if(ready==VK_SUCCESS) {
                    slot.producers.complete();
                    slot.guides={};
                }
                slot.receipt.reset();slot.serial=0;
                if(published) {
                    m_private_schedule->timing.stage[eye]=std::chrono::duration_cast<Micros>(
                        Clock::now()-m_private_schedule->stock_sampled).count();
                    static unsigned copy_reports{};
                    if(copy_reports<12) {
                        ++copy_reports;
                        reports.add(std::string("Stock AFR deferred copy completed eye=")+
                        std::to_string(r.eye)+" frame="+std::to_string(r.engine_frame)+" acquire="+std::to_string(r.acquire_sequence));
                    }
                    if(m_private_schedule->captured) {
                        if(eye) {
                            ++m_stock_outcomes.right_staged;
                            m_stock_outcomes.stage_total_us+=std::chrono::duration_cast<std::chrono::microseconds>(
                                Clock::now()-slot.queued).count();
                        }
                        transfers.unlock();
                        if(submit_captured_scene_locked(true,true,&reports) && Clock::now()<m_stock_pose_interest_until)
                            m_stock_pose_requested=true;
                        transfers.lock();
                    }
                } else if(m_private_schedule && !m_private_schedule->stock_cancelled &&
                    m_private_schedule->owns(r.engine_frame) &&
                    same_camera_render_pose(m_private_schedule->pose,r.pose)) {
                    transfers.unlock();
                    if(state!=1 || ready!=VK_SUCCESS || Clock::now()<m_private_schedule->stock_expiry ||
                        !replace_missed_stock_frame_locked()) {
                        close_private_schedule_empty();clear_private_camera_frames();
                    }
                    transfers.lock();
                }
            }
            transfers.unlock();
            if(!m_private_schedule && !m_stock_ahead && m_stock_panel_pending &&
                (!m_stock_pose_requested || (m_pair_pacing && m_stock_display_kind==StockFrameKind::Panel))) {
                m_stock_panel_pending=false;
                submit_ui_only_frame_locked(true,&reports);
            }
            service_stock_pose_request_locked();
            prefetch_stock_frame_locked();
            // Flush failure-only windows too; this is not an XR submission.
            if(m_stock_outcomes.start!=Clock::time_point{} &&
                now-m_stock_outcomes.start>=std::chrono::seconds(2))
                record_stock_output(StockFrameKind::SpectatorOnly,0,false,&reports);
            m_stock_burst.drain(reports.burst, StockPairTiming::stamp(now));
            if(!pending && m_private_schedule && m_private_schedule->shared_stock()) {
                pending=true;
                const auto until=(m_private_schedule->stock_tick_gap ?
                    m_stock_pose_interest_until+unclaimed_tick_grace : m_private_schedule->stock_expiry)-Clock::now();
                pause=std::clamp(std::chrono::duration_cast<std::chrono::milliseconds>(until),
                    std::chrono::milliseconds(1),std::chrono::milliseconds(4));
            }
            if(!pending) {m_stock_worker_active=false;return;}
        }
        wake_deadline=std::min(poll_at,Clock::now()+pause);
        reports.flush();
        m_stock_wake.wait_until(wake_deadline);
    }
}

void OpenXRRuntime::release_game_device(VkDevice device) {
    std::scoped_lock lock{m_frame_call_mutex};
    std::scoped_lock transfers{m_stock_transfer_mutex};
    if (device != VK_NULL_HANDLE && (m_game_scene_capture.device == device || m_retired_stock_signal_device==device)) {
        close_private_schedule_empty();
        destroy_game_scene_capture(true);
    }
}

bool OpenXRRuntime::upload_scene_to_swapchains(const std::array<uint32_t, 2>& acquired) {
    if (m_scene_upload.mapped == nullptr || m_game_scene_capture.mapped == nullptr || m_scene_upload.image == VK_NULL_HANDLE ||
        m_scene_upload.buffer == VK_NULL_HANDLE) {
        return false;
    }
    std::memcpy(m_scene_upload.mapped, m_game_scene_capture.mapped, static_cast<size_t>(m_scene_upload.byte_size));
    if (m_vk_reset_command_buffer(m_command_buffer, 0) != VK_SUCCESS) {
        return false;
    }
    VkCommandBufferBeginInfo begin_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (m_vk_begin_command_buffer(m_command_buffer, &begin_info) != VK_SUCCESS) {
        return false;
    }
    VkBufferMemoryBarrier staging_to_copy{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    staging_to_copy.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
    staging_to_copy.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    staging_to_copy.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    staging_to_copy.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    staging_to_copy.buffer = m_scene_upload.buffer;
    staging_to_copy.size = m_scene_upload.byte_size;
    VkImageSubresourceRange range{};
    range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    range.levelCount = 1;
    range.layerCount = 1;
    VkImageMemoryBarrier upload_to_destination{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    upload_to_destination.srcAccessMask = m_scene_upload.image_layout == VK_IMAGE_LAYOUT_UNDEFINED ? 0 : VK_ACCESS_TRANSFER_READ_BIT;
    upload_to_destination.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    upload_to_destination.oldLayout = m_scene_upload.image_layout;
    upload_to_destination.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    upload_to_destination.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    upload_to_destination.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    upload_to_destination.image = m_scene_upload.image;
    upload_to_destination.subresourceRange = range;
    m_vk_cmd_pipeline_barrier(
        m_command_buffer,
        VK_PIPELINE_STAGE_HOST_BIT |
            (m_scene_upload.image_layout == VK_IMAGE_LAYOUT_UNDEFINED ? 0 : VK_PIPELINE_STAGE_TRANSFER_BIT),
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        0,
        0,
        nullptr,
        1,
        &staging_to_copy,
        1,
        &upload_to_destination);
    VkBufferImageCopy upload_region{};
    upload_region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    upload_region.imageSubresource.layerCount = 1;
    upload_region.imageExtent = VkExtent3D{m_scene_upload.extent.width, m_scene_upload.extent.height, 1};
    m_vk_cmd_copy_buffer_to_image(
        m_command_buffer,
        m_scene_upload.buffer,
        m_scene_upload.image,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        1,
        &upload_region);
    VkImageMemoryBarrier upload_to_source = upload_to_destination;
    upload_to_source.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    upload_to_source.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    upload_to_source.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    upload_to_source.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    std::array<VkImageMemoryBarrier, 2> eye_to_destination{};
    for (uint32_t eye = 0; eye < m_swapchains.size(); ++eye) {
        auto& barrier = eye_to_destination[eye];
        barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = m_swapchains[eye].images[acquired[eye]].image;
        barrier.subresourceRange = range;
    }
    std::array<VkImageMemoryBarrier, 3> before_blit{upload_to_source, eye_to_destination[0], eye_to_destination[1]};
    m_vk_cmd_pipeline_barrier(
        m_command_buffer,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        0,
        0,
        nullptr,
        0,
        nullptr,
        static_cast<uint32_t>(before_blit.size()),
        before_blit.data());
    const VkClearColorValue black{
        {0.0f, 0.0f, 0.0f, 1.0f}};
    for (uint32_t eye = 0; eye < m_swapchains.size(); ++eye) {
        auto fitted = ui::aspect_fit_rect(
            m_scene_upload.extent.width,
            m_scene_upload.extent.height,
            m_swapchains[eye].width,
            m_swapchains[eye].height);
        if (fitted.width == 0 || fitted.height == 0) {
            fitted = ui::PixelRect{
                0, 0, m_swapchains[eye].width,
                m_swapchains[eye].height};
        }
        // OpenXR runtimes can hide several percent of the nominal eye image
        // behind lens distortion. Keep mono menus inside a conservative safe
        // area while preserving their aspect ratio.
        const auto use_safe_area =
            m_mono_fallback_safe_area.load(std::memory_order_acquire);
        const uint32_t safe_numerator = use_safe_area ? 3U : 1U;
        const uint32_t safe_denominator = use_safe_area ? 5U : 1U;
        const auto safe_width =
            fitted.width * safe_numerator / safe_denominator;
        const auto safe_height =
            fitted.height * safe_numerator / safe_denominator;
        fitted.x += (fitted.width - safe_width) / 2U;
        fitted.y += (fitted.height - safe_height) / 2U;
        fitted.width = safe_width;
        fitted.height = safe_height;
        if (fitted.x || fitted.y || fitted.width != m_swapchains[eye].width ||
            fitted.height != m_swapchains[eye].height) {
            m_vk_cmd_clear_color_image(m_command_buffer, eye_to_destination[eye].image,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &range);
            auto cleared = eye_to_destination[eye];
            cleared.oldLayout = cleared.newLayout;
            cleared.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            m_vk_cmd_pipeline_barrier(m_command_buffer,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                0,0,nullptr,0,nullptr,1,&cleared);
        }
        VkImageBlit blit{};
        blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        blit.srcSubresource.layerCount = 1;
        blit.srcOffsets[1] = VkOffset3D{static_cast<int32_t>(m_scene_upload.extent.width), static_cast<int32_t>(m_scene_upload.extent.height), 1};
        blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        blit.dstSubresource.layerCount = 1;
        blit.dstOffsets[0] = VkOffset3D{
            static_cast<int32_t>(fitted.x),
            static_cast<int32_t>(fitted.y), 0};
        blit.dstOffsets[1] = VkOffset3D{
            static_cast<int32_t>(fitted.x + fitted.width),
            static_cast<int32_t>(fitted.y + fitted.height), 1};
        m_vk_cmd_blit_image(
            m_command_buffer,
            m_scene_upload.image,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            m_swapchains[eye].images[acquired[eye]].image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            1,
            &blit,
            VK_FILTER_LINEAR);
        if (eye == 0 && !m_mono_aspect_fit_logged) {
            std::ostringstream stream;
            stream
                << "OpenXR mono fallback aspect-fit source="
                << m_scene_upload.extent.width << 'x'
                << m_scene_upload.extent.height
                << " destination=" << m_swapchains[eye].width
                << 'x' << m_swapchains[eye].height
                << " rect=" << fitted.x << ',' << fitted.y
                << '+' << fitted.width << 'x'
                << fitted.height
                << "; uncovered pixels are letterboxed black";
            log::write(log::Level::Info, stream.str());
            m_mono_aspect_fit_logged = true;
        }
    }
    std::array<VkImageMemoryBarrier, 2> eye_to_color{};
    for (uint32_t eye = 0; eye < m_swapchains.size(); ++eye) {
        auto& barrier = eye_to_color[eye];
        barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = m_swapchains[eye].images[acquired[eye]].image;
        barrier.subresourceRange = range;
    }
    m_vk_cmd_pipeline_barrier(
        m_command_buffer,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        0,
        0,
        nullptr,
        0,
        nullptr,
        static_cast<uint32_t>(eye_to_color.size()),
        eye_to_color.data());
    if (m_vk_end_command_buffer(m_command_buffer) != VK_SUCCESS) {
        return false;
    }
    if (!submit_openxr_commands_and_wait(
            "OpenXR scene upload submission")) {
        log::write(log::Level::Warning, "OpenXR scene upload could not complete the stereo copy/blit submission");
        return false;
    }
    m_scene_upload.image_layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    return true;
}

bool OpenXRRuntime::upload_sequential_scene_to_swapchains(const std::array<uint32_t, 2>& acquired,bool stock,
    std::array<XrExtent2Di,2>& written) {
    DVR_ZONE("XR upload stereo");
    if (m_scene_upload.mapped == nullptr || m_scene_upload.image == VK_NULL_HANDLE ||
        m_scene_upload.buffer == VK_NULL_HANDLE ||
        m_scene_upload.byte_size == 0) {
        return false;
    }

    VkImageSubresourceRange range{};
    range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    range.levelCount = 1;
    range.layerCount = 1;

    VkRect2D scene{{},m_scene_upload.extent};
    if(stock)
        scene=stock_common_rect(m_scene_upload.extent,m_scene_upload.stock[0].scene,m_scene_upload.stock[1].scene);
    const bool paired_atlas=stock && atlas::enabled() && m_scene_upload.stock[0].paired_atlas &&
        m_scene_upload.stock[0].schedule==m_scene_upload.stock[1].schedule &&
        m_scene_upload.stock[0].pair==m_scene_upload.stock[1].pair;
    const bool mono=stock && stock_mono();
    const bool shared=paired_atlas || mono;
    if(shared) scene=m_scene_upload.stock[0].scene;
    const auto source=m_scene_upload.extent;
    if(!scene.extent.width || !scene.extent.height || scene.offset.x<0 || scene.offset.y<0 ||
        scene.extent.width>source.width || scene.extent.height>source.height ||
        uint32_t(scene.offset.x)>source.width-scene.extent.width ||
        uint32_t(scene.offset.y)>source.height-scene.extent.height ||
        m_scene_upload.byte_size!=scene_byte_size(source)) return false;
    const auto full_width=scene.extent.width;
    const auto max_width=std::min(m_swapchains[0].width,m_swapchains[1].width);
    auto shape=gpu::Shape::make(source,scene,paired_atlas,max_width,m_resolve.expand);
    if(paired_atlas && m_resolve.reconstruction_mode) {
        const auto max_height=std::min(m_swapchains[0].height,m_swapchains[1].height);
        shape.extend(max_height,m_resolve.output_bytes,m_resolve.reconstruction_mode==2);
    }
    const auto uncapped=shape;
    m_resolve.budget.limit(shape);
    gpu::HudPlan hud;
    // F6 is explicit. A prompt stencil can cover a whole eye: in that
    // case no guessed crop is safe. Use the current frame at the original
    // target, without temporal blending, while the reader is active.
    const auto experience=m_experience.load();
    const bool document=m_screen.load().mode==1;
    const bool reading=paired_atlas && shape.dst_height && (m_resolve.full_hud || document) &&
        !m_resolve.budget.paused && m_resolve.budget.step<3 && (m_scene_upload.stock[0].dialogue || document) &&
        !m_scene_upload.stock[0].menu_painted && !m_scene_upload.stock[1].menu_painted;
    if(reading) shape=uncapped;
    const auto detail=m_detail.load(std::memory_order_relaxed);
    const bool filtered=m_resolve.temporal && !m_resolve.budget.paused;
    const bool temporal=filtered && detail.stability!=1 && !reading;
    if(temporal && m_resolve.reconstruction_mode==2 && paired_atlas)
        shape.quality(experience.detail);
    constexpr uint32_t strength[]{0,0,2,1,3};
    if(filtered) shape.clarity=detail.sharp ? strength[detail.sharp] : uint32_t(m_resolve.clarity);
    shape.motion=temporal && m_resolve.previous;
    shape.weight=uint32_t(detail.stability);
    shape.native_light=paired_atlas && temporal;
    if(stock && (shape.dst_height || ((detail.contrast || shape.clarity || temporal) && m_resolve.temporal))) {
        const auto id=m_scene_upload.stock[0].pair;
        const auto& marks=m_stock_hud_marks[id%m_stock_hud_marks.size()];
        const auto strip=[&](unsigned eye)->uint32_t {
            if(!id || marks[eye].subtitle.load(std::memory_order_acquire)!=id) return 0;
            const auto stamp=marks[eye].band.load(std::memory_order_relaxed);
            return (stamp>>32)==uint32_t(id) ? uint32_t(stamp) : 0;
        };
        const auto left=strip(0);
        shape.subtitles(left,mono ? left : strip(1),uint32_t(detail.contrast));
    }
    const bool vignette=(m_resolve.temporal || shape.dst_height) && m_scene_upload.stock[0].shot.tuning.vignette;
    const bool resolve=stock && m_pair_pacing && m_resolve.pipeline && shape.width &&
        m_resolve.bytes==m_scene_upload.byte_size && !m_scene_upload.stock[1].menu_painted &&
        (shape.dst_height || temporal || shape.clarity || shape.contrast || vignette || shape.dst_width>shape.width);
    if(!resolve || !temporal) m_resolve.history={};
    if(paired_atlas) {
        if(full_width<2) return false;
        scene.extent.width=full_width/2;
    }
    // An RGBA-only headset needs the blit's channel conversion for Detroit's
    // BGRA pixels. Matching orders keep the existing direct-copy fast path.
    if(resolve && paired_atlas && shape.dst_height && !shape.left0 && shape.width*2==source.width &&
       shape.height==source.height && !m_scene_upload.stock[0].menu_painted) {
        shape.hud=m_scene_upload.stock[0].hud;
        shape.mirror=m_scene_upload.stock[0].reactive;
        const auto& clips=m_scene_upload.stock[0].clips;
        for(auto pair:clips) for(unsigned i=0;i<2;i++)
            shape.hud[i]=stock_regions::unite(shape.hud[i],pair[i]);
        const auto& l=m_swapchains[0];const auto& r=m_swapchains[1];
        if(m_resolve.full_hud && !m_resolve.budget.paused && m_resolve.budget.step<3 &&
           (reading || !m_resolve.budget.defer_hud) &&
           l.width==r.width && l.height==r.height &&
           xr_vk::transfer_format(m_scene_upload.format,m_color_format)==m_color_format)
            hud.make(shape,l.width,l.height,clips);
    }
    const bool direct=stock && m_pair_pacing && m_headset.scale==100 && !shape.full_width &&
        xr_vk::transfer_format(m_scene_upload.format,m_color_format)==m_color_format &&
        std::ranges::all_of(m_swapchains,[&](const auto& swap) {
        return (resolve ? shape.dst_width : scene.extent.width)<=swap.width &&
               (resolve ? shape.rows() : scene.extent.height)<=swap.height;
    });
    for (uint32_t eye = 0; eye < m_swapchains.size(); ++eye) {
        if(acquired[eye]>=m_swapchains[eye].images.size()) return false;
        if(stock) continue; // Both halves were staged and validated before acquire.
        const auto& pixels = m_sequential_scene_bytes[eye];
        if (!m_sequential_scene_valid[eye] || pixels.size() != static_cast<size_t>(m_scene_upload.byte_size)) {
            return false;
        }

        std::memcpy(static_cast<std::byte*>(m_scene_upload.mapped)+eye*pixels.size(),pixels.data(),pixels.size());
    }
    if(m_vk_reset_command_buffer(m_command_buffer,0)!=VK_SUCCESS) return false;
    VkCommandBufferBeginInfo begin_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin_info.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if(m_vk_begin_command_buffer(m_command_buffer,&begin_info)!=VK_SUCCESS) return false;
    // Sparse samples also make the post-run diagnosis usable without
    // displaying F9 continuously. No readback of scene pixels.
    bool measure=m_performance_requested.load(std::memory_order_relaxed) || m_resolve.budget.adaptive ||
        (stock && m_scene_upload.stock[0].pair && (m_scene_upload.stock[0].pair%32)==0);
#ifdef DETROITVR_PROFILE
    DVR_EVENT(measure=true);
#endif
    if(measure) m_upload_timing.init(m_vk_instance,m_vk_get_instance_proc_addr,m_vk_physical_device,
        m_queue_family,m_vk_device,m_vk_get_device_proc_addr);
    m_upload_timing.begin(m_command_buffer,measure);

    gpu::Handoff handoff;
    const auto& left_lane=m_scene_upload.stock[0].lane;
    const auto& right_lane=m_scene_upload.stock[1].lane;
    const bool direct_resolve=resolve && left_lane && right_lane && left_lane->storage && right_lane->storage;
    const auto xr_access=direct_resolve ? VK_ACCESS_SHADER_READ_BIT : VK_ACCESS_TRANSFER_READ_BIT;
    if(stock) {
        if(!handoff.add(m_scene_upload.stock[0].lane) ||
           (!shared && !handoff.add(m_scene_upload.stock[1].lane)) ||
           (shared && m_scene_upload.stock[0].lane!=m_scene_upload.stock[1].lane)) return false;
        for(uint32_t n=0;n<handoff.count;++n)
            gpu::Lane::transfer(handoff.pins[n]->xr,m_vk_cmd_pipeline_barrier,m_command_buffer,true,xr_access);
    }
    if(resolve) {
        auto shot=m_scene_upload.stock[0].shot;
        shot.last=m_scene_upload.stock[1].shot.last;
        shape.vignette=vignette ? uint32_t(shot.tuning.vignette) : 0;
        const auto& guide=m_scene_upload.stock[0];
        if(temporal && direct_resolve && paired_atlas && shape.dst_height && !vignette && !guide.menu_painted &&
           !shape.left0 && shape.width*2==source.width && shape.height==source.height &&
           left_lane->guides && m_resolve.previous && m_resolve.reconstruction_mode==2) {
            shape.guidance=guide.guidance;
            if(shape.guidance==2 && !m_resolve.budget.defer_detail) {
                shape.native_light|=uint32_t(experience.detail)<<1;
                shape.native_light|=uint32_t(experience.reflections)<<4;
            }
        }
        if(shape.dst_height && !shape.guidance) m_resolve.history={};
        else shape.reuse=temporal && m_resolve.history.begin(shot,shape,shape.guidance ? &guide.camera:nullptr,&shape);
        std::array<VkBuffer,2> inputs{};
        std::array<VkDeviceSize,2> offsets{};
        for(unsigned i=0;i<2;++i) {
            const auto& lane=m_scene_upload.stock[i].lane;
            inputs[i]=lane ? lane->xr.buffer : m_scene_upload.buffer;
            offsets[i]=lane || shared ? 0 : i*m_scene_upload.byte_size;
        }
        m_resolve.record(m_command_buffer,inputs,offsets,paired_atlas,shape,direct_resolve,mono,hud);
    }
    // The intermediate image is reused only after the previous eye's blit
    // has finished reading it. Both eye swapchains remain acquired throughout.
    auto layout=m_scene_upload.image_layout;
    for (uint32_t eye = 0; eye < m_swapchains.size(); ++eye) {
        VkBufferMemoryBarrier staging_to_copy{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        staging_to_copy.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
        staging_to_copy.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        staging_to_copy.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        staging_to_copy.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        staging_to_copy.buffer = m_scene_upload.buffer;
        staging_to_copy.offset = shared ? 0 : eye*m_scene_upload.byte_size;
        const auto* gpu_source=stock ? m_scene_upload.stock[eye].lane.get() : nullptr;
        if(gpu_source) {
            staging_to_copy.buffer=gpu_source->xr.buffer;
            staging_to_copy.offset=0;
        }
        if(paired_atlas && eye) scene.offset.x+=int32_t(full_width-scene.extent.width);
        staging_to_copy.size = m_scene_upload.byte_size;

        VkImageMemoryBarrier eye_to_destination{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        eye_to_destination.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        eye_to_destination.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        eye_to_destination.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        eye_to_destination.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        eye_to_destination.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        eye_to_destination.image = m_swapchains[eye].images[acquired[eye]].image;
        eye_to_destination.subresourceRange = range;

        auto destination=eye_to_destination;
        const bool reuse=!direct && layout!=VK_IMAGE_LAYOUT_UNDEFINED;
        if(!direct) {
            destination.image=m_scene_upload.image;
            destination.oldLayout=layout;
            if(reuse) destination.srcAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
        }
        m_vk_cmd_pipeline_barrier(m_command_buffer,
            VK_PIPELINE_STAGE_HOST_BIT | (reuse ? VK_PIPELINE_STAGE_TRANSFER_BIT : 0),
            VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,gpu_source || resolve ? 0u : 1u,&staging_to_copy,1,&destination);

        VkBufferImageCopy upload_region{};
        upload_region.bufferOffset=staging_to_copy.offset;
        upload_region.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
        upload_region.imageExtent={source.width,source.height,1};
        if(resolve) {
            staging_to_copy.buffer=m_resolve.result;
            upload_region.bufferOffset=mono ? 0 : 4ull*eye*shape.spacing();
            upload_region.imageExtent={shape.dst_width,shape.rows(),1};
            written[eye]={int32_t(shape.dst_width),int32_t(shape.rows())};
        } else if(direct) {
            // A center crop still has the original row pitch. Do not pack or
            // scale the CPU data; the compositor will map this exact rectangle.
            upload_region.bufferOffset+=4*(VkDeviceSize(scene.offset.y)*source.width+scene.offset.x);
            upload_region.bufferRowLength=source.width;
            upload_region.imageExtent={scene.extent.width,scene.extent.height,1};
            written[eye]={int32_t(scene.extent.width),int32_t(scene.extent.height)};
        }
        m_vk_cmd_copy_buffer_to_image(m_command_buffer,staging_to_copy.buffer,destination.image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&upload_region);

        if(!direct) {
            auto upload_to_source=destination;
            upload_to_source.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
            upload_to_source.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
            upload_to_source.oldLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            upload_to_source.newLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            std::array<VkImageMemoryBarrier,2> before_blit{upload_to_source,eye_to_destination};
            m_vk_cmd_pipeline_barrier(m_command_buffer,VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,uint32_t(before_blit.size()),before_blit.data());

            VkImageBlit blit{};
            blit.srcSubresource=upload_region.imageSubresource;
            blit.srcOffsets[0]={scene.offset.x,scene.offset.y,0};
            blit.srcOffsets[1]={scene.offset.x+int32_t(scene.extent.width),scene.offset.y+int32_t(scene.extent.height),1};
            if(resolve) {
                blit.srcOffsets[0]={0,0,0};
                blit.srcOffsets[1]={int32_t(shape.dst_width),int32_t(shape.rows()),1};
            }
            blit.dstSubresource=blit.srcSubresource;
            written[eye]={int32_t(m_swapchains[eye].width),int32_t(m_swapchains[eye].height)};
            blit.dstOffsets[1]={written[eye].width,written[eye].height,1};
            m_vk_cmd_blit_image(m_command_buffer,m_scene_upload.image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                eye_to_destination.image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&blit,VK_FILTER_LINEAR);
            layout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            if(shape.full_width) {
                // The world blit already contains the original HUD. Replace
                // that area, never alpha-blend the same text over itself.
                std::array<VkBufferImageCopy,4> overlays{};
                for(unsigned i=0;i<hud.count;i++) {
                    const auto rect=hud.patches[i].rects[eye];
                    auto& overlay=overlays[i];
                    overlay=upload_region;
                    overlay.bufferOffset+=4ull*hud.patches[i].offset;
                    overlay.imageOffset={rect.offset.x,rect.offset.y,0};
                    overlay.imageExtent={rect.extent.width,rect.extent.height,1};
                }
                auto after=eye_to_destination;
                after.oldLayout=after.newLayout;
                after.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
                m_vk_cmd_pipeline_barrier(m_command_buffer,VK_PIPELINE_STAGE_TRANSFER_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&after);
                m_vk_cmd_copy_buffer_to_image(m_command_buffer,m_resolve.result,after.image,after.newLayout,hud.count,overlays.data());
            }
        }

        VkImageMemoryBarrier eye_to_color = eye_to_destination;
        eye_to_color.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        eye_to_color.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT;
        eye_to_color.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        eye_to_color.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        m_vk_cmd_pipeline_barrier(
            m_command_buffer,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            0,
            0,
            nullptr,
            0,
            nullptr,
            1,
            &eye_to_color);
    }
    for(uint32_t n=0;n<handoff.count;++n)
        gpu::Lane::transfer(handoff.pins[n]->xr,m_vk_cmd_pipeline_barrier,m_command_buffer,false,xr_access);
    m_upload_timing.end(m_command_buffer);
    if(m_vk_end_command_buffer(m_command_buffer)!=VK_SUCCESS) return false;
    const bool ok=submit_openxr_commands_and_wait("OpenXR sequential scene upload submission",&handoff);
    handoff.finish(ok);
    if(!ok) return false;
    if(stock) {
        auto& stats=m_stock_outcomes;
        stats.gpu_sources+=handoff.count;
        stats.comfort_pairs+=m_scene_upload.stock[0].shot.tuning.cinema>0;
        if(resolve) {
            ++stats.resolved;
            stats.direct_resolves+=direct_resolve;
            stats.blended+=shape.reuse;
            stats.motion_pairs+=shape.motion && shape.reuse && !shape.dst_height;
            stats.contrast_pairs+=shape.contrast!=0;
            stats.wide_tiles+=shape.dst_width>shape.width;
            stats.edge_pairs+=shape.dst_height!=0;
            stats.hud_exclusions+=bool(shape.hud[0] || shape.strip[0]);
            stats.hud_composites+=shape.full_width!=0;
            stats.hud_regions+=hud.count;
            stats.dialogue_pairs+=reading;
            stats.mirror_exclusions+=shape.mirror[0] && m_scene_upload.stock[0].mirror[0];
            stats.effect_exclusions+=shape.mirror[0] && shape.mirror!=m_scene_upload.stock[0].mirror;
            stats.depth_pairs+=shape.guidance>0;
            stats.velocity_pairs+=shape.guidance==2;
            stats.guided_pairs+=shape.guidance && shape.reuse;
            stats.balance_dispatches+=shape.guidance==2 && shape.reuse && (shape.native_light>>4);
            stats.detail_dispatches+=shape.guidance==2 && shape.reuse && (shape.native_light&14);
            stats.fx_pairs+=m_resolve.fx_dispatched;
            stats.fx_rows+=m_resolve.fx_row;
            stats.fx_fallback+=m_resolve.fx_requested && !m_resolve.fx_dispatched;
            if(shape.guidance) {
                const auto& j=m_scene_upload.stock[0].camera.jitter;
                stats.jitter_pairs+=j[0]!=0 || j[1]!=0;
            }
        }
        stats.host_sources+=(shared ? 1 : 2)-handoff.count;
        gpu::Regions regions;
        stats.probe_bytes+=handoff.count*(regions.make(source,paired_atlas) ? regions.bytes : m_scene_upload.byte_size);
        for(auto& entry:m_scene_upload.stock) entry.lane.reset();
    }
    if(const auto sample=m_upload_timing.collect(m_vk_device,false)) {
        m_stock_outcomes.gpu_upload_us+=uint64_t(*sample*1000);
        ++m_stock_outcomes.gpu_upload_samples;
        if(stock && !m_scene_upload.stock[1].menu_painted && !reading) {
            auto& budget=m_resolve.budget;
            const bool before=budget.paused;
            const bool deferred=budget.defer_hud;
            const bool deferred_detail=budget.defer_detail;
            const auto step=budget.step;
            const bool half=budget.half_row;
            const auto& shift=m_scene_upload.stock[0].camera.jitter;
            const bool row=m_resolve.fidelity_row && shift[0]==0 && shift[1]==0 &&
                uncapped.dst_height>uncapped.height && uncapped.dst_width>=uncapped.width+4;
            // Camera cuts, menus and missed deliveries don't provide a
            // representative cost for restoring a more expensive filter.
            const auto inspected=std::chrono::steady_clock::now();
            const bool cutting=budget.horizontal_fx && native_timing::transition.active(inspected);
            if(cutting) ++native_timing::cutHolds;
            const bool unstable=budget.horizontal_fx && (cutting ||
                m_delivery_monitor.pressure(inspected) ||
                (budget.step==2 && !budget.paused && m_resolve.fx_requested && !m_resolve.fx_dispatched));
            budget.sample(*sample,m_predicted_hz.load(std::memory_order_relaxed),
                          shape.dst_height && m_resolve.reconstruction_mode==2,
                          shape.full_width && m_headset.scale==100 && !reading,row,unstable,
                          shape.reuse && shape.native_light>1 &&
                          (shape.dst_width>shape.width || shape.dst_height>shape.height));
            if(deferred_detail!=budget.defer_detail) {
                m_resolve.history={};
                log::write(log::Level::Info,budget.defer_detail ?
                    "Adaptive XR: retaining reconstruction before optional surface detail" :
                    "Adaptive XR: restored optional surface detail");
            }
            if(deferred!=budget.defer_hud) {
                log::write(log::Level::Info,budget.defer_hud ?
                    "Adaptive XR: retaining enlarged world with protected in-scene HUD" :
                    "Adaptive XR: restored full-size HUD pass");
            }
            if(step!=budget.step || half!=budget.half_row) {
                m_resolve.history={};
                auto next=uncapped;
                budget.limit(next);
                log::write(log::Level::Info,"Adaptive XR: reconstruction reduction step "+std::to_string(budget.step)+
                    " target="+std::to_string(next.dst_width)+"x"+std::to_string(next.rows())+
                    " costMs="+std::to_string(*sample)+" rebounds="+std::to_string(budget.rebounds)+
                    " halfRow="+std::to_string(budget.half_row));
            }
            if(before!=budget.paused) {
                m_resolve.history={};
                log::write(log::Level::Info,budget.paused ?
                    "Adaptive XR: temporal filter paused" : "Adaptive XR: temporal filter restored");
            }
        }
    }
    m_scene_upload.image_layout=layout;
    if(scene.offset.x || scene.offset.y) ++m_stock_outcomes.cropped;
    return true;
}

bool OpenXRRuntime::ensure_ui_swapchain() {
    if (!m_ui_quad_enabled || m_ui_width == 0 || m_ui_height == 0 ||
        m_session == XR_NULL_HANDLE ||
        !supports_cpu_scene_copy(m_color_format)) {
        return false;
    }
    if (m_ui_swapchain.handle != XR_NULL_HANDLE &&
        m_ui_swapchain.width == m_ui_width &&
        m_ui_swapchain.height == m_ui_height) {
        return true;
    }
    destroy_ui_swapchain();
    XrSwapchainCreateInfo create_info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    create_info.usageFlags =
        XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT |
        XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
    create_info.format = static_cast<int64_t>(m_color_format);
    create_info.sampleCount = 1;
    create_info.width = m_ui_width;
    create_info.height = m_ui_height;
    create_info.faceCount = 1;
    create_info.arraySize = 1;
    create_info.mipCount = 1;
    if (const auto result =
            m_create_swapchain(m_session, &create_info, &m_ui_swapchain.handle);
        XR_FAILED(result)) {
        log_xr_result("xrCreateSwapchain(UI)", result);
        m_ui_swapchain = {};
        return false;
    }
    m_ui_swapchain.width = m_ui_width;
    m_ui_swapchain.height = m_ui_height;
    uint32_t image_count{};
    if (const auto result = m_enumerate_swapchain_images(
            m_ui_swapchain.handle, 0, &image_count, nullptr);
        XR_FAILED(result) || image_count == 0) {
        log_xr_result("xrEnumerateSwapchainImages(UI)", result);
        destroy_ui_swapchain();
        return false;
    }
    m_ui_swapchain.images.resize(image_count);
    for (auto& image : m_ui_swapchain.images) {
        image.type = XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR;
    }
    if (const auto result = m_enumerate_swapchain_images(
            m_ui_swapchain.handle, image_count, &image_count,
            reinterpret_cast<XrSwapchainImageBaseHeader*>(
                m_ui_swapchain.images.data()));
        XR_FAILED(result)) {
        log_xr_result("xrEnumerateSwapchainImages(UI list)", result);
        destroy_ui_swapchain();
        return false;
    }
    return true;
}

bool OpenXRRuntime::ensure_ui_upload() {
    const auto byte_size =
        static_cast<VkDeviceSize>(m_ui_width) * m_ui_height * 4U;
    if (m_ui_upload.buffer != VK_NULL_HANDLE &&
        m_ui_upload.mapped != nullptr && m_ui_upload.byte_size == byte_size) {
        return true;
    }
    destroy_ui_upload();
    if (byte_size == 0 || m_vk_device == VK_NULL_HANDLE ||
        m_vk_create_buffer == nullptr ||
        m_vk_get_buffer_memory_requirements == nullptr ||
        m_vk_allocate_memory == nullptr || m_vk_bind_buffer_memory == nullptr ||
        m_vk_map_memory == nullptr || m_vk_get_memory_properties == nullptr) {
        return false;
    }
    VkBufferCreateInfo buffer_info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    buffer_info.size = byte_size;
    buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (m_vk_create_buffer(
            m_vk_device, &buffer_info, nullptr, &m_ui_upload.buffer) !=
        VK_SUCCESS) {
        destroy_ui_upload();
        return false;
    }
    VkMemoryRequirements requirements{};
    m_vk_get_buffer_memory_requirements(
        m_vk_device, m_ui_upload.buffer, &requirements);
    VkPhysicalDeviceMemoryProperties properties{};
    m_vk_get_memory_properties(m_vk_physical_device, &properties);
    const auto memory_type = find_memory_type(
        requirements.memoryTypeBits, properties,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (memory_type == properties.memoryTypeCount) {
        destroy_ui_upload();
        return false;
    }
    VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = memory_type;
    if (m_vk_allocate_memory(
            m_vk_device, &allocation, nullptr, &m_ui_upload.memory) !=
            VK_SUCCESS ||
        m_vk_bind_buffer_memory(
            m_vk_device, m_ui_upload.buffer, m_ui_upload.memory, 0) !=
            VK_SUCCESS ||
        m_vk_map_memory(
            m_vk_device, m_ui_upload.memory, 0, byte_size, 0,
            &m_ui_upload.mapped) != VK_SUCCESS) {
        destroy_ui_upload();
        return false;
    }
    m_ui_upload.byte_size = byte_size;
    return true;
}

bool OpenXRRuntime::paint_stock_menu(const StockSettingsMenu::Snapshot& menu, VkRect2D left, VkRect2D right) {
    auto& upload = m_scene_upload;
    const auto scene = stock_common_rect(upload.extent, left, right);
    return StockSettingsMenu::paint(menu, {static_cast<std::byte*>(upload.mapped), size_t(2*upload.byte_size)},
        2, upload.format, upload.extent, scene);
}

bool OpenXRRuntime::settings_surface_available() const noexcept {
    // Reuse only an existing panel surface; never recreate a swapchain on
    // the stereo deadline. Without one the in-eye control panel still works.
    return m_ui_quad_enabled && m_local_space && !m_ui_rgba.empty() && m_ui_swapchain.handle &&
        m_ui_swapchain.width==m_ui_width && m_ui_swapchain.height==m_ui_height &&
        StockSettingsMenu::bounds({{},{m_ui_width,m_ui_height}}).extent.width!=0;
}

bool OpenXRRuntime::make_settings_quad(const std::array<XrView,2>& views,XrCompositionLayerQuad& quad) {
    if(!settings_surface_available() || !m_ui_image_ready || !m_uploaded_settings_only || !m_uploaded_menu) return false;
    const auto serial=m_settings_open_serial.load(std::memory_order_relaxed);
    if(!m_settings_anchor || serial!=m_settings_anchor_serial || m_private_space_epoch!=m_settings_anchor_epoch) {
        XrPosef center{};
        if(!camera_center_pose(views,center)) return false;
        const auto& q=center.orientation;
        const auto offset=glm::quat{q.w,q.x,q.y,q.z}*glm::vec3{0,0,-1.5f};
        center.position.x+=offset.x;
        center.position.y+=offset.y;
        center.position.z+=offset.z;
        m_settings_anchor=center;
        m_settings_anchor_serial=serial;
        m_settings_anchor_epoch=m_private_space_epoch;
    }
    const bool compact=StockSettingsMenu::compact(m_uploaded_menu);
    const auto rect=StockSettingsMenu::bounds({{},{m_ui_width,m_ui_height}},compact);
    quad={XR_TYPE_COMPOSITION_LAYER_QUAD};
    quad.space=m_local_space;
    quad.eyeVisibility=XR_EYE_VISIBILITY_BOTH;
    quad.subImage.swapchain=m_ui_swapchain.handle;
    quad.subImage.imageRect={{rect.offset.x,rect.offset.y},{int32_t(rect.extent.width),int32_t(rect.extent.height)}};
    quad.pose=*m_settings_anchor;
    if(compact) {
        const auto& q=quad.pose.orientation;
        const auto up=glm::quat{q.w,q.x,q.y,q.z}*glm::vec3{0,.55f,0};
        quad.pose.position.x+=up.x;
        quad.pose.position.y+=up.y;
        quad.pose.position.z+=up.z;
    }
    quad.size={1.2f,1.2f*rect.extent.height/rect.extent.width};
    return true;
}

bool OpenXRRuntime::extra_layers(const XrCompositionLayerProjection& projection,XrFrameEndInfo& end,
    const XrCompositionLayerBaseHeader** layers,std::array<XrCompositionLayerQuad,4>& q,bool fresh) {
    if(end.layerCount!=1 || m_stock_menu_requested.load() || m_recenter_requested.load()) return false;
    const auto screen=m_screen.load();
    if(m_screen_anchor.compose(screen,projection,m_view_space,m_private_space_epoch,m_layer_limit,q,layers,end.layerCount))
        return true;
    if(screen.mode || m_guide_rejected || m_layer_limit<2) return false;
    const auto* frame=m_motion.guide_frame(end.displayTime,m_experience.load().aim);
    if(!frame || frame->epoch!=m_private_space_epoch) return false;
    if(!m_ui_image_ready || !m_uploaded_guide || m_ui_upload_dirty) {
        if(!fresh || !upload_ui_overlay({},true)) return false;
    }
    if(!m_ui_swapchain.handle) return false;
    auto put=[&](glm::vec3 center,glm::quat r,bool beam) {
        if(end.layerCount>=std::min(5u,m_layer_limit)) return;
        auto& layer=q[end.layerCount-1];
        layer={XR_TYPE_COMPOSITION_LAYER_QUAD};
        layer.space=m_local_space;
        layer.layerFlags=XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
        layer.eyeVisibility=XR_EYE_VISIBILITY_BOTH;
        layer.subImage.swapchain=m_ui_swapchain.handle;
        layer.subImage.imageRect=beam ? XrRect2Di{{64,0},{32,64}} : XrRect2Di{{0,0},{64,64}};
        layer.pose={{r.x,r.y,r.z,r.w},{center.x,center.y,center.z}};
        layer.size=beam ? XrExtent2Df{.005f,.46f} : XrExtent2Df{.021f,.021f};
        layers[end.layerCount++]=reinterpret_cast<const XrCompositionLayerBaseHeader*>(&layer);
    };
    // Markers first, optional beams second. A runtime with a low layer
    // budget never loses the underlying game projection.
    for(int beam=0;beam<=1;++beam) for(int i=1;i>=0;--i) {
        const auto& hand=frame->hands[i];
        if(!hand.aimed || !motion::finite_pose(hand.aim)) continue;
        const auto ray=motion::rotation(hand.aim)*glm::vec3{0,0,-1};
        const auto origin=motion::position(hand.aim);
        const auto tip=origin+ray*.60f;
        const auto toward=motion::position(frame->head)-tip;
        if(glm::length(toward)<.20f || glm::dot(toward,ray)>0) continue;
        if(!beam) put(tip,motion::rotation(frame->head),false);
        else {
            const auto side=glm::cross(ray,toward);
            if(glm::length(side)<.025f) continue;
            const auto right=glm::normalize(side);
            put(tip-ray*.25f,glm::normalize(glm::quat_cast(glm::mat3{right,ray,glm::cross(right,ray)})),true);
        }
    }
    return end.layerCount>1;
}

bool OpenXRRuntime::upload_ui_overlay(StockSettingsMenu::Snapshot settings_only,bool guide) {
    if (!m_ui_quad_enabled || m_ui_rgba.empty()) {
        return false;
    }
    const auto menu = guide ? StockSettingsMenu::Snapshot{} : settings_only ? settings_only : m_stock_menu.snapshot();
    motion::Reticle dot{};
    if(!guide && m_motion.mode()) {
        const bool settings=menu && !StockSettingsMenu::compact(menu) && m_last_settings_visible.load();
        if(settings || (!settings_only && controller_content()==motion::Content::Panel))
            dot=m_motion.reticle(settings ? StockSettingsMenu::page(menu) : LiveControls::Page::Count,
                m_private_space_epoch,m_settings_open_serial.load(std::memory_order_relaxed));
    }
    if (m_ui_image_ready && !m_ui_upload_dirty && guide==m_uploaded_guide && menu == m_uploaded_menu &&
        m_uploaded_settings_only==bool(settings_only) && dot==m_uploaded_reticle) {
        return true;
    }
    if (!ensure_ui_swapchain() || !ensure_ui_upload()) {
        return false;
    }
    auto* destination = static_cast<std::uint8_t*>(m_ui_upload.mapped);
    const auto source_format=m_stock_display_serial && m_stock_display_kind!=StockFrameKind::World ?
        m_game_scene_capture.format : VK_FORMAT_R8G8B8A8_UNORM;
    if(guide) {
        if(m_ui_width<96 || m_ui_height<64) return false;
        // Premultiplied ring and a tapered stripe. Both hands share one
        // static upload; subsequent frames change only XR quad poses.
        std::memset(destination,0,static_cast<size_t>(m_ui_upload.byte_size));
        for(int y=0;y<64;++y) for(int x=0;x<96;++x) {
            const float r=std::hypot(x-31.5f,y-31.5f);
            const uint8_t a=x>=64 ? (std::abs(x-79.5f)<(5.f+y*.08f) ? 145 : 0) :
                (r<7 || (r>21 && r<27)) ? 232 : (r<30 ? 96 : 0);
            auto* p=destination+4*(size_t(y)*m_ui_width+x);
            p[0]=p[1]=p[2]=(x>=64 || r<7 || (r>21 && r<27)) ? a : 0;p[3]=a;
        }
    } else if(settings_only) {
        std::memset(destination,0,static_cast<size_t>(m_ui_upload.byte_size));
    } else if (!ui::pack_display_pixels(m_ui_rgba,source_format,
            {destination, static_cast<size_t>(m_ui_upload.byte_size)}, m_color_format)) {
        return false;
    }
    bool painted{};
    if (menu) {
        const VkExtent2D extent{m_ui_width, m_ui_height};
        painted=StockSettingsMenu::paint(menu, {static_cast<std::byte*>(m_ui_upload.mapped),
            static_cast<size_t>(m_ui_upload.byte_size)}, 1, m_color_format, extent, {{},extent});
        if(settings_only && !painted) return false;
    }
    if(dot.radius && (!settings_only || painted))
        dot.paint({destination,static_cast<size_t>(m_ui_upload.byte_size)},m_ui_width,m_ui_height,
            m_color_format==VK_FORMAT_B8G8R8A8_UNORM || m_color_format==VK_FORMAT_B8G8R8A8_SRGB);

    uint32_t acquired{};
    XrSwapchainImageAcquireInfo acquire{
        XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
    const auto acquire_result = m_acquire_swapchain_image(
        m_ui_swapchain.handle, &acquire, &acquired);
    if (XR_FAILED(acquire_result)) {
        log_xr_result("xrAcquireSwapchainImage(UI)", acquire_result);
        return false;
    }
    if (acquired >= m_ui_swapchain.images.size()) {
        log::write(
            log::Level::Warning,
            "xrAcquireSwapchainImage(UI) returned an out-of-range image index");
        abort_session_after_swapchain_failure(
            "xrAcquireSwapchainImage(UI)");
        return false;
    }
    const auto release = [&]() {
        XrSwapchainImageReleaseInfo release_info{
            XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        const auto result = m_release_swapchain_image(
            m_ui_swapchain.handle, &release_info);
        if (XR_FAILED(result)) {
            log_xr_result("xrReleaseSwapchainImage(UI)", result);
            abort_session_after_swapchain_failure(
                "xrReleaseSwapchainImage(UI)");
            return false;
        }
        return true;
    };
    if (!wait_for_swapchain_image(
            m_ui_swapchain.handle,
            "xrWaitSwapchainImage(UI)")) {
        return false;
    }
    if (m_vk_reset_command_buffer(m_command_buffer, 0) != VK_SUCCESS) {
        abort_session_after_swapchain_failure("vkResetCommandBuffer(UI)");
        return false;
    }
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (m_vk_begin_command_buffer(m_command_buffer, &begin) != VK_SUCCESS) {
        abort_session_after_swapchain_failure("vkBeginCommandBuffer(UI)");
        return false;
    }
    VkBufferMemoryBarrier staging{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    staging.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
    staging.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    staging.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    staging.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    staging.buffer = m_ui_upload.buffer;
    staging.size = m_ui_upload.byte_size;
    VkImageMemoryBarrier image{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    image.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    image.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    image.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    image.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    image.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    image.image = m_ui_swapchain.images[acquired].image;
    image.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    image.subresourceRange.levelCount = 1;
    image.subresourceRange.layerCount = 1;
    m_vk_cmd_pipeline_barrier(
        m_command_buffer, VK_PIPELINE_STAGE_HOST_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 1, &staging, 1,
        &image);
    VkBufferImageCopy region{};
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount = 1;
    region.imageExtent =
        VkExtent3D{m_ui_width, m_ui_height, 1};
    m_vk_cmd_copy_buffer_to_image(
        m_command_buffer, m_ui_upload.buffer,
        m_ui_swapchain.images[acquired].image,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    image.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    image.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT;
    image.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    image.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    m_vk_cmd_pipeline_barrier(
        m_command_buffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, nullptr, 0,
        nullptr, 1, &image);
    if (m_vk_end_command_buffer(m_command_buffer) != VK_SUCCESS) {
        abort_session_after_swapchain_failure("vkEndCommandBuffer(UI)");
        return false;
    }
    if (!submit_openxr_commands_and_wait(
            "OpenXR UI upload submission")) {
        abort_session_after_swapchain_failure(
            "OpenXR UI upload submission");
        return false;
    }
    if (!release()) {
        return false;
    }
    m_ui_upload_dirty = false;
    m_ui_image_ready = true;
    m_uploaded_menu = menu;
    m_uploaded_reticle = dot;
    m_uploaded_settings_only=bool(settings_only);
    m_uploaded_guide=guide;
    if(painted) ++m_stock_outcomes.menu_quad_uploads;
    return true;
}

bool OpenXRRuntime::submit_captured_scene_impl(bool sequential, bool require_render_receipt) {
    std::scoped_lock frame_lock{m_frame_call_mutex};
    return submit_captured_scene_locked(sequential,require_render_receipt);
}

bool OpenXRRuntime::submit_captured_scene_locked(bool sequential,bool require_render_receipt,WorkerReports* reports) {
    if (!ready() || !poll_events() || !m_session_running || m_private_schedule_failed) {
        return false;
    }
    // A queued older Present can arrive after a newer CPU frame has reserved
    // XR. Only its matching capture (or explicit owner cancellation) may end it.
    if (m_private_scheduling && (!m_private_schedule || !m_private_schedule->captured)) return false;
    const bool staged=m_private_schedule && m_private_schedule->shared_stock();
    if(staged && (!sequential || !require_render_receipt)) return false;
    if (m_game_scene_capture.mapped == nullptr) {
        if (m_private_schedule) close_private_schedule_empty();
        return false;
    }
    auto scheduled=m_private_schedule;
    const bool delivery_paced=scheduled && scheduled->delivery_paced;
    // In early-scheduled mode Present is a completion boundary, not permission
    // to start an unrelated XR frame. An old/duplicate Present cannot relatch.
    if (m_private_scheduling && !scheduled) return false;
    if (!scheduled && !apply_pending_recenter_locked()) return false;
    reset_private_schedule();
    XrFrameState frame_state{XR_TYPE_FRAME_STATE};
    if (scheduled) frame_state=scheduled->state;
    else {
        XrFrameWaitInfo wait_info{XR_TYPE_FRAME_WAIT_INFO};
        if (const auto result = m_wait_frame(m_session, &wait_info, &frame_state); XR_FAILED(result)) {
            log_xr_result("xrWaitFrame(scene)", result);
            return false;
        }
        schedule_next_pose_refresh(frame_state);
        XrFrameBeginInfo begin_info{XR_TYPE_FRAME_BEGIN_INFO};
        if (const auto result = m_begin_frame(m_session, &begin_info); XR_FAILED(result)) {
            log_xr_result("xrBeginFrame(scene)", result);
            return false;
        }
    }
    bool frame_begun=!delivery_paced;
    const auto end_empty_frame = [&]() {
        if(!frame_begun) {
            ++m_stock_outcomes.render_skips;
            clear_private_camera_frames();
            return;
        }
        XrFrameEndInfo end_info{XR_TYPE_FRAME_END_INFO};
        end_info.displayTime = frame_state.predictedDisplayTime;
        end_info.environmentBlendMode = m_environment_blend_mode;
        if(scheduled && scheduled->shared_stock() && frame_state.shouldRender) ++m_stock_outcomes.empty;
        const auto result=m_end_frame(m_session,&end_info);
        if (scheduled && XR_FAILED(result)) {m_private_schedule_failed=true;clear_private_camera_frames();}
    };
    if (frame_state.shouldRender == XR_FALSE) {
        end_empty_frame();
        return false;
    }
    std::array<XrView, 2> views{};
    for (auto& view : views) view.type = XR_TYPE_VIEW;
    XrViewLocateInfo locate_info{XR_TYPE_VIEW_LOCATE_INFO};
    locate_info.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    locate_info.displayTime = frame_state.predictedDisplayTime;
    locate_info.space = m_local_space;
    XrViewState view_state{XR_TYPE_VIEW_STATE};
    uint32_t view_count{};
    if (scheduled) {
        if (!scheduled->pose.schedule || scheduled->pose.session_epoch!=m_private_session_epoch ||
            scheduled->pose.space_epoch!=m_private_space_epoch ||
            scheduled->pose.display_time<m_private_space_change_time) {
            clear_private_camera_frames();end_empty_frame();return false;
        }
        views=scheduled->pose.views;view_state.viewStateFlags=scheduled->pose.flags;
    } else {
        if (const auto result = m_locate_views(m_session, &locate_info, &view_state, static_cast<uint32_t>(views.size()), &view_count, views.data());
            XR_FAILED(result) || view_count != views.size()) {
            log_xr_result("xrLocateViews(scene)", result);
            end_empty_frame();
            return false;
        }
    }
    constexpr XrViewStateFlags required_view_state =
        XR_VIEW_STATE_ORIENTATION_VALID_BIT |
        XR_VIEW_STATE_POSITION_VALID_BIT;
    if ((view_state.viewStateFlags & required_view_state) !=
        required_view_state) {
        end_empty_frame();
        return false;
    }
    if (!scheduled) update_head_pose(views, view_state.viewStateFlags, locate_info.displayTime);
    const bool has_sequential_pair=sequential && m_scene_upload.byte_size && (staged ?
        scheduled->captured_eyes==3 && scheduled->target &&
            std::ranges::all_of(m_scene_upload.stock,[&](const auto& eye) {
                return eye.schedule==scheduled->pose.schedule && eye.pair==scheduled->target->pair;
            }) :
        m_sequential_scene_valid[0] && m_sequential_scene_valid[1] &&
            m_sequential_scene_bytes[0].size()==m_scene_upload.byte_size &&
            m_sequential_scene_bytes[1].size()==m_scene_upload.byte_size);
    const uint64_t display_batch=scheduled && scheduled->shared_stock() && scheduled->leases[1] ?
        scheduled->leases[1]->display_batch.load(std::memory_order_acquire) : 0;
    const auto* single_receipt=scheduled && scheduled->single_source ? &*scheduled->single_source : nullptr;
    const bool mono_world=require_render_receipt && stock_mono();
    if(require_render_receipt && stock_single_source()) {
        if(!single_receipt || !staged || !has_sequential_pair || !m_sequential_projection_valid ||
           !m_private_pair_active || !std::ranges::all_of(m_scene_upload.stock,[&](const auto& eye) {
               return eye.centered_mono==mono_world && eye.paired_atlas!=mono_world;
           }) || (mono_world && (!scheduled->mono_projection ||
               !scheduled->mono_projection->matches(single_receipt->rendered_fov))) ||
           !scheduled->captured || !scheduled->leases[0] || scheduled->leases[1] || scheduled->stock_right ||
           scheduled->stock_queued_eyes!=1 || scheduled->stock_left_acquisition!=single_receipt->acquire_sequence ||
           scheduled->key.engine_frame!=single_receipt->engine_frame || !scheduled->target->matches(*single_receipt) ||
           !same_camera_render_pose(single_receipt->pose,scheduled->pose) ||
           single_receipt->pose.session_epoch!=m_private_session_epoch || single_receipt->pose.space_epoch!=m_private_space_epoch ||
           frame_state.predictedDisplayTime<single_receipt->pose.display_time ||
           frame_state.predictedDisplayTime-single_receipt->pose.display_time>maximum_projection_pair_age ||
           std::chrono::steady_clock::now()>=scheduled->stock_expiry) {
            end_empty_frame();return false;
        }
    } else if (require_render_receipt) {
        const auto& pair = m_private_pair.complete();
        // Do not silently show the latest mono image or fabricate a pose for a
        // missing eye. A bounded stale pair is also not a new rendered frame.
        const bool valid_pair = has_sequential_pair && m_private_pair_active && pair && m_sequential_projection_valid &&
            (!(*pair)[0].stock_scene() || !StockDisplayRepeat::required.load(std::memory_order_acquire) ||
             (display_batch && scheduled && scheduled->leases[0] &&
              scheduled->leases[0]->key.engine_frame==(*pair)[0].engine_frame &&
              scheduled->leases[1]->key.engine_frame==(*pair)[1].engine_frame &&
              scheduled->leases[1]->pose.schedule==(*pair)[0].pose.schedule &&
              (*pair)[1].engine_frame==(*pair)[0].engine_frame+1)) &&
            (!staged || ((*pair)[0].pair==scheduled->target->pair && (*pair)[1].pair==scheduled->target->pair)) &&
            (!scheduled || scheduled->captured) &&
            (!scheduled || !scheduled->shared_stock() || std::chrono::steady_clock::now()<scheduled->stock_expiry) &&
            (*pair)[0].pose.session_epoch == m_private_session_epoch &&
            (*pair)[0].pose.space_epoch == m_private_space_epoch &&
            frame_state.predictedDisplayTime >= (*pair)[0].pose.display_time &&
            frame_state.predictedDisplayTime >= (*pair)[1].pose.display_time &&
            frame_state.predictedDisplayTime - (*pair)[0].pose.display_time <= maximum_projection_pair_age;
        if (!valid_pair) {
            if(pair && (*pair)[0].stock_scene()) try {
                static unsigned held_reports{};
                if(held_reports<4) {
                    ++held_reports;
                    std::ostringstream out;
                    out<<"Stock AFR projection held: pair="<<(*pair)[0].pair
                        <<" left_age_ns="<<frame_state.predictedDisplayTime-(*pair)[0].pose.display_time
                        <<" right_age_ns="<<frame_state.predictedDisplayTime-(*pair)[1].pose.display_time
                        <<" staging="<<m_scene_upload.byte_size<<" images="<<m_sequential_scene_bytes[0].size()
                        <<':'<<m_sequential_scene_bytes[1].size();
                    if(reports) reports->add(out.str());
                    else log::write(log::Level::Info,out.str());
                }
            } catch(...) {}
            end_empty_frame(); return false;
        }
    }
    std::chrono::steady_clock::time_point delivery_start{};
    XrTime actual_display{};
    bool used_headroom{};
    if(delivery_paced) {
        // The engine can miss a camera tick or cut between eyes. Until both
        // receipts pass validation it owns no compositor frame to discard.
        // Wait on this worker, allowing the next independent camera/copy to
        // progress. Keep the two original render poses, not newly located ones.
        using namespace std::chrono;
        XrFrameWaitInfo wait{XR_TYPE_FRAME_WAIT_INFO};
        XrFrameState display{XR_TYPE_FRAME_STATE};
        delivery_start=steady_clock::now();
        // Reject marginal pairs *before* a Wait obligates us to Begin/End.
        const auto guard=m_stock_delivery_budget.guard(frame_state.predictedDisplayPeriod);
        const bool marginal=delivery_start+guard>=scheduled->stock_expiry;
        const bool startup=!marginal && !m_stock_world_visible && m_ui_image_ready &&
            !m_uploaded_settings_only && m_stock_first_projection.defer(delivery_start,scheduled->stock_expiry);
        if(marginal || startup) {
            if(startup) ++m_stock_outcomes.first_deferrals;
            note_stock_guard(*scheduled);
            request_guard_successor_locked(*scheduled);
            end_empty_frame();
            return false;
        }
        used_headroom=delivery_start+nanoseconds(std::min<XrDuration>(frame_state.predictedDisplayPeriod,12'000'000))>=
            scheduled->stock_expiry;
        const auto waited=stock_driver_wait(m_stock_ahead.has_value(),[&] {
            DVR_ZONE("XR pair wait");
            return m_wait_frame(m_session,&wait,&display);
        });
        if(XR_FAILED(waited)) {
            log_xr_result("xrWaitFrame(stock delivery)",waited);
            clear_private_camera_frames();
            m_private_schedule_failed=true;
            return false;
        }
        observe_display_clock(display);
        const auto wait_us=duration_cast<microseconds>(m_display_observed-delivery_start).count();
        scheduled->timing.wait=StockPairTiming::stamp(delivery_start)-StockPairTiming::stamp(scheduled->stock_sampled);
        scheduled->timing.waited=scheduled->timing.wait+wait_us;
        auto& o=m_stock_outcomes;
        o.delivery_wait_us+=wait_us;
        o.delivery_max_wait_us=std::max<uint64_t>(o.delivery_max_wait_us,wait_us);
        XrFrameBeginInfo begin{XR_TYPE_FRAME_BEGIN_INFO};
        const auto begun=stock_driver_wait(m_stock_ahead.has_value(),[&] {
            DVR_ZONE("XR pair begin");
            return m_begin_frame(m_session,&begin);
        });
        if(XR_FAILED(begun)) {
            log_xr_result("xrBeginFrame(stock delivery)",begun);
            clear_private_camera_frames();
            m_private_schedule_failed=true;
            return false;
        }
        frame_begun=true;
        ++o.delivery_begins;
        const auto began=steady_clock::now();
        scheduled->timing.begun=StockPairTiming::stamp(began)-StockPairTiming::stamp(scheduled->stock_sampled);
        o.delivery_begin_us+=duration_cast<microseconds>(began-m_display_observed).count();
        if(begun==XR_FRAME_DISCARDED) ++o.discarded;
        frame_state=display;
        bool admissible=false;
        if(!display.shouldRender) ++o.delivery_no_render;
        else if(display.predictedDisplayPeriod<=0 || display.predictedDisplayTime<=0 ||
                scheduled->pose.display_time<=0) ++o.delivery_bad_clock;
        else {
            const auto age=display.predictedDisplayTime-scheduled->pose.display_time;
            o.delivery_max_period_us=std::max<uint64_t>(o.delivery_max_period_us,display.predictedDisplayPeriod/1000);
            if(age>0) o.delivery_max_pose_us=std::max<uint64_t>(o.delivery_max_pose_us,age/1000);
            if(steady_clock::now()>=scheduled->stock_expiry) {
                ++o.delivery_wall_expired;
                m_stock_delivery_budget={};
            } else if(age>maximum_projection_pair_age-scheduled->prediction.advance) ++o.delivery_pose_old;
            else if(age < -display.predictedDisplayPeriod) ++o.delivery_pose_ahead;
            else admissible=true;
        }
        if(!admissible) {
            m_prediction.reject(steady_clock::now());
            clear_private_camera_frames();
            end_empty_frame();
            return false;
        }
        actual_display=display.predictedDisplayTime;
        // The predictor adjusts Locate, not the compositor's delivery clock.
        frame_state.predictedDisplayTime=std::max(display.predictedDisplayTime,
            scheduled->pose.display_time-scheduled->prediction.advance);
    }
    // From the first acquire onward even a failed upload can change one of
    // the two last-released images. Never repeat a mixed generation.
    const bool discard_credit=staged && !delivery_paced && (stock_retry_matches(*scheduled) || live_stock_successor(*scheduled));
    m_released_stock_projection.reset();
    std::array<uint32_t, 2> acquired{};
    std::array<bool, 2> acquired_valid{};
    const auto release_acquired = [&]() {
        bool released_all = true;
        for (uint32_t eye = 0; eye < m_swapchains.size(); ++eye) {
            if (acquired_valid[eye]) {
                XrSwapchainImageReleaseInfo release_info{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
                const auto result = m_release_swapchain_image(
                    m_swapchains[eye].handle, &release_info);
                if (XR_FAILED(result)) {
                    log_xr_result(
                        "xrReleaseSwapchainImage(scene cleanup)",
                        result);
                    released_all = false;
                }
                acquired_valid[eye] = false;
            }
        }
        return released_all;
    };
    for (uint32_t eye = 0; eye < m_swapchains.size(); ++eye) {
        XrSwapchainImageAcquireInfo acquire_info{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
        const auto result = stock_driver_wait(delivery_paced && m_stock_ahead.has_value(),[&] {
            return m_acquire_swapchain_image(m_swapchains[eye].handle,&acquire_info,&acquired[eye]);
        });
        if (XR_FAILED(result)) {
            log_xr_result("xrAcquireSwapchainImage(scene)", result);
            if (!release_acquired()) {
                abort_session_after_swapchain_failure(
                    "xrReleaseSwapchainImage(scene cleanup)");
                return false;
            }
            end_empty_frame();
            return false;
        }
        if (acquired[eye] >= m_swapchains[eye].images.size()) {
            log::write(
                log::Level::Warning,
                "xrAcquireSwapchainImage(scene) returned an out-of-range image index");
            abort_session_after_swapchain_failure(
                "xrAcquireSwapchainImage(scene)");
            return false;
        }
        acquired_valid[eye] = true;
        if (!wait_for_swapchain_image(
                m_swapchains[eye].handle,
                "xrWaitSwapchainImage(scene)")) {
            return false;
        }
    }
    std::array<XrExtent2Di,2> written{};
    if(!has_sequential_pair) for(size_t i{};i<written.size();++i)
        written[i]={int32_t(m_swapchains[i].width),int32_t(m_swapchains[i].height)};
    const auto uploaded = has_sequential_pair
        ? upload_sequential_scene_to_swapchains(acquired,staged,written)
        : upload_scene_to_swapchains(acquired);
    if (!uploaded) {
        abort_session_after_swapchain_failure(
            has_sequential_pair
                ? "OpenXR sequential scene upload"
                : "OpenXR scene upload");
        return false;
    }
    XrView mono_view{XR_TYPE_VIEW};
    if (!has_sequential_pair) {
        mono_view.pose.position = XrVector3f{
            (views[0].pose.position.x + views[1].pose.position.x) * 0.5f,
            (views[0].pose.position.y + views[1].pose.position.y) * 0.5f,
            (views[0].pose.position.z + views[1].pose.position.z) * 0.5f,
        };
        const auto& left_orientation = views[0].pose.orientation;
        auto right_orientation = views[1].pose.orientation;
        const auto orientation_dot =
            left_orientation.x * right_orientation.x +
            left_orientation.y * right_orientation.y +
            left_orientation.z * right_orientation.z +
            left_orientation.w * right_orientation.w;
        if (orientation_dot < 0.0f) {
            right_orientation.x = -right_orientation.x;
            right_orientation.y = -right_orientation.y;
            right_orientation.z = -right_orientation.z;
            right_orientation.w = -right_orientation.w;
        }
        mono_view.pose.orientation = normalized_quaternion(
            XrQuaternionf{
                left_orientation.x + right_orientation.x,
                left_orientation.y + right_orientation.y,
                left_orientation.z + right_orientation.z,
                left_orientation.w + right_orientation.w,
            });
        const auto horizontal_half_angle = std::max({
            -views[0].fov.angleLeft, views[0].fov.angleRight,
            -views[1].fov.angleLeft, views[1].fov.angleRight});
        const auto vertical_half_angle = std::max({
            -views[0].fov.angleDown, views[0].fov.angleUp,
            -views[1].fov.angleDown, views[1].fov.angleUp});
        mono_view.fov = XrFovf{
            -horizontal_half_angle, horizontal_half_angle,
            vertical_half_angle, -vertical_half_angle};
    }
    std::array<XrCompositionLayerProjectionView, 2> projection_views{};
    bool valid_crops=true;
    for (uint32_t eye = 0; eye < m_swapchains.size(); ++eye) {
        XrSwapchainImageReleaseInfo release_info{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        const auto release_result = stock_driver_wait(delivery_paced && m_stock_ahead.has_value(),[&] {
            return m_release_swapchain_image(m_swapchains[eye].handle, &release_info);
        });
        acquired_valid[eye] = false;
        if (XR_FAILED(release_result)) {
            log_xr_result("xrReleaseSwapchainImage(scene)", release_result);
            abort_session_after_swapchain_failure(
                "xrReleaseSwapchainImage(scene)");
            return false;
        }
        auto& projection = projection_views[eye];
        projection.type = XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW;
        const auto& submitted_view = has_sequential_pair
            ? (m_sequential_projection_valid
                    ? m_sequential_projection_views[eye]
                    : views[eye])
            : mono_view;
        projection.pose = submitted_view.pose;
        projection.fov = submitted_view.fov;
        projection.subImage.swapchain = m_swapchains[eye].handle;
        projection.subImage.imageRect.offset = XrOffset2Di{0, 0};
        projection.subImage.imageRect.extent = written[eye];
        if(mono_world && !scheduled->mono_projection->crop(eye,written[eye],projection.subImage.imageRect,projection.fov))
            valid_crops=false;
    }
    if(!valid_crops) { end_empty_frame(); return false; }
    XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    projection.space = m_local_space;
    projection.viewCount = static_cast<uint32_t>(projection_views.size());
    projection.views = projection_views.data();
    XrCompositionLayerQuad ui_quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
    const bool stock_pair=require_render_receipt && (single_receipt || (m_private_pair.complete() &&
        (*m_private_pair.complete())[0].stock_scene()));
    // Never overlay the retained pause/menu frame on stereo. Only the
    // settings pixels may be sent as a second layer on a stock pair.
    const auto settings=stock_pair && staged && !m_scene_upload.stock[1].menu_painted &&
        settings_surface_available() ? m_stock_menu.snapshot() : StockSettingsMenu::Snapshot{};
    if(!settings) m_settings_anchor.reset();
    const auto ui_uploaded=settings ? upload_ui_overlay(settings) :
        !stock_pair && !m_ui_composed_menu && upload_ui_overlay();
    if (!ready() || !m_session_running) {
        return false;
    }
    const bool ui_ready=ui_uploaded && (settings ?
        make_settings_quad(scheduled->stock_unfitted_views.value_or(views),ui_quad) : make_ui_quad(views,ui_quad));
    StockMonoUi ui;
    const bool projected=mono_world && ui_ready && m_mono_project_ui && scheduled->stock_unfitted_views &&
        ui.project(ui_quad,*scheduled->stock_unfitted_views,m_local_space,m_view_space,m_ui_width,m_ui_height);
    std::array<const XrCompositionLayerBaseHeader*, 5> layers{
        reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection),
        projected ? reinterpret_cast<const XrCompositionLayerBaseHeader*>(&ui.layer) : ui_ready
            ? reinterpret_cast<const XrCompositionLayerBaseHeader*>(&ui_quad)
            : nullptr,
    };
    XrFrameEndInfo end_info{XR_TYPE_FRAME_END_INFO};
    end_info.displayTime = frame_state.predictedDisplayTime;
    end_info.environmentBlendMode = m_environment_blend_mode;
    end_info.layerCount = ui_ready ? 2U : 1U;
    end_info.layers = layers.data();
    std::array<XrCompositionLayerQuad,4> extras{};
    const bool extra=stock_pair && extra_layers(projection,end_info,layers.data(),extras,true);
    if(!ready() || !m_session_running) return false;
    auto upload_finished=std::chrono::steady_clock::now();
#ifdef DETROITVR_TESTING
    if(m_test_upload_finish.time_since_epoch().count()) upload_finished=m_test_upload_finish;
#endif
    if(delivery_paced) {
        scheduled->timing.prepared=StockPairTiming::stamp(upload_finished)-StockPairTiming::stamp(scheduled->stock_sampled);
        const auto elapsed=std::chrono::duration_cast<std::chrono::nanoseconds>(upload_finished-delivery_start);
        auto& o=m_stock_outcomes;
        o.delivery_max_prepare_us=std::max<uint64_t>(o.delivery_max_prepare_us,elapsed.count()/1000);
        if(!m_stock_first_projection.uploaded) {
            m_stock_first_projection.uploaded=true;
            o.first_room_us=std::chrono::duration_cast<std::chrono::microseconds>(
                scheduled->stock_expiry-delivery_start).count();
            o.first_prepare_us=elapsed.count()/1000;
        }
        if(upload_finished>=scheduled->stock_expiry) m_stock_delivery_budget={};
        else m_stock_delivery_budget.record(elapsed);
    }
    if(staged && upload_finished>=scheduled->stock_expiry) {
        trace_stock_pair(*scheduled,'U',upload_finished);
        ++m_stock_outcomes.late_after_upload;
        clear_private_camera_frames();
        bool consumed{};
        if(discard_credit && (live_stock_successor(*scheduled) ||
            upload_finished<=scheduled->stock_expiry+std::chrono::milliseconds(25)) &&
            upload_finished<m_stock_pose_interest_until && !m_recenter_requested.load() &&
            presentation_ready() && !m_private_schedule_failed) {
            prepare_camera_schedule_locked({},CameraRenderCadence::AlternateSimulation,true,true,&consumed);
        }
        if(!consumed) end_empty_frame();
        return false;
    }
    LARGE_INTEGER end_counter{};
    bool timed{};
    const auto end_result=stock_driver_wait(staged && m_stock_ahead.has_value(),[&] {
        DVR_ZONE("XR end frame");
        if(scheduled) DVR_PAIR(scheduled->pose.schedule);
        timed=delivery_paced && m_counter_to_time && QueryPerformanceCounter(&end_counter);
        return m_end_frame(m_session,&end_info);
    });
    if(delivery_paced) {
        const auto end_us=std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now()-upload_finished).count();
        m_stock_outcomes.delivery_max_end_us=std::max<uint64_t>(m_stock_outcomes.delivery_max_end_us,end_us);
        // Convert after submission. This measures a late handoff, not whether
        // the compositor scanned out the image or how it reprojected it.
        XrTime entry{};
        if(timed && end_result==XR_SUCCESS && XR_SUCCEEDED(m_counter_to_time(m_instance,&end_counter,&entry)) && entry>0) {
            auto& o=m_stock_outcomes;
            ++o.delivery_timed;
            if(entry>end_info.displayTime) {
                ++o.delivery_past_target;
                o.delivery_max_past_us=std::max<uint64_t>(o.delivery_max_past_us,(entry-end_info.displayTime)/1000);
            }
        }
    }
    if (end_result != XR_SUCCESS) {
        log_xr_result("xrEndFrame(scene)", end_result);
        if(extra && StockMonoUi::rejected(end_result)) {
            if(layers[0]==reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection)) m_guide_rejected=true;
            else m_screen_anchor.rejected=true;
            clear_private_camera_frames();
            return false;
        }
        if(projected && StockMonoUi::rejected(end_result)) {
            m_mono_project_ui=false;
            clear_private_camera_frames();
            log::write(log::Level::Warning,"Mono: settings projection rejected; using runtime quads next frame");
            return false;
        }
        if (scheduled && XR_FAILED(end_result)) {m_private_schedule_failed=true;clear_private_camera_frames();}
        return false;
    }
    if(extra) {
        if(layers[0]==reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection)) ++m_stock_outcomes.guide_frames;
        else if(end_info.layerCount==1) ++m_stock_outcomes.document_frames;
        else ++m_stock_outcomes.theater_frames;
    }
    if(mono_world && ui_ready && !m_mono_settings_logged) {
        m_mono_settings_logged=true;
        log::write(log::Level::Info,projected ? "Mono settings accepted: per-eye projection" :
            "Mono settings accepted: runtime quad");
    }
    if(require_render_receipt && has_sequential_pair && (single_receipt || m_private_pair.complete())) {
        // Native and Mono have one source transaction. Do not count two render
        // passes or attribute the second tile to a nonexistent next tick.
        const auto pair=single_receipt ? std::span<const CameraRenderReceipt>(single_receipt,1) :
            std::span<const CameraRenderReceipt>(*m_private_pair.complete());
        const std::array<uint64_t,3> key{m_private_session_epoch,m_private_space_epoch,pair[0].camera_cut};
        const auto* right=scheduled ? scheduled->owner(single_receipt ? 0 : 1) : nullptr;
        const bool current_output=(!scheduled || (right && right->engine_frame==pair.back().engine_frame &&
            same_camera_render_pose(scheduled->pose,pair.back().pose))) &&
            std::ranges::all_of(pair,[](const auto& r) {
                return r.camera_cut && r.image_generation && r.output_execution &&
                    (r.stock_scene() || (r.output_version && r.projection_path.complete()));
            });
        const bool resumed=pair[0].stock_scene() && !m_stock_world_visible.load(std::memory_order_acquire);
        const bool new_cut=m_last_private_projection_log!=key;
        if(current_output && pair[0].stock_scene()) {
            if(scheduled && scheduled->shared_stock()) {
                controller_surface(true,end_info.displayTime,ui_ready && settings ? &ui_quad : nullptr);
                m_stock_display_kind=StockFrameKind::World;
                m_stock_outcomes.same_update+=display_batch!=0 || single_receipt;
                if(display_batch && stock_display_launch.load(std::memory_order_relaxed)!=StockDisplayLaunch::Headset &&
                   StockPairedViewport::sample(pair[0].pair)) try {
                    const auto key_for=[&](unsigned eye) {
                        return StockPairedViewport::Key{scheduled->pose.schedule,pair[eye].pair,
                            pair[eye].camera_cut,scheduled->leases[eye]->key};
                    };
                    StockPairedViewport::Packed rows{};
                    if(StockPairedViewport::recorder().take(key_for(0),key_for(1),rows)) {
                        if(stock_display_launch.load(std::memory_order_relaxed)==StockDisplayLaunch::Geometry) {
                            const char* miss{};
                            const auto result=StockSingleViewport::recorder().check(key_for(0),rows,&miss);
                            std::ostringstream proof;
                            proof<<"Native B28 control pair="<<pair[0].pair<<" tick="<<key_for(0).frame.engine_frame
                                <<" status="<<(!result ? "unavailable" : *result ? "matched" : "mismatch");
                            if(miss) proof<<" reason="<<miss;
                            log::write(log::Level::Info,proof.str());
                        }
                        constexpr char hex[]="0123456789abcdef";
                        std::ostringstream line;
                        line<<"Stereo B28 sample pair="<<pair[0].pair<<" batch="<<display_batch
                            <<" ticks="<<pair[0].engine_frame<<":"<<pair[1].engine_frame<<" rows=";
                        for(auto v:rows) {
                            const auto n=std::to_integer<unsigned>(v);
                            line<<hex[n>>4]<<hex[n&15];
                        }
                        log::write(log::Level::Info,line.str());
                    }
                } catch(...) {} // Losing an optional sample must not cost a submitted frame.
                m_stock_world_visible=true;
                m_stock_panel_pending=false;
                if(!delivery_paced) m_released_stock_projection=ReleasedStockProjection{projection_views,m_local_space,
                    m_private_session_epoch,m_private_space_epoch,pair[0].camera_cut,
                    frame_state.predictedDisplayTime,scheduled->stock_expiry,
                    single_receipt ? 0 : scheduled->claim_us[1]-scheduled->claim_us[0],
                    settings && ui_ready ? std::optional{ui_quad} : std::nullopt,
                    projected ? scheduled->stock_unfitted_views : std::nullopt};
            }
            if(scheduled && scheduled->shared_stock() && m_stock_outcomes.last_pair!=pair[0].pair && pair[0].pair) {
                const auto delivered=std::chrono::steady_clock::now();
                const auto age=delivered-scheduled->stock_sampled;
                const auto us=std::chrono::duration_cast<std::chrono::microseconds>(age).count();
                const char outcome=age>std::chrono::nanoseconds(maximum_projection_pair_age) ? 'L' : 'T';
                m_resolve.history.delivered(pair[0].pose.schedule,pair[0].engine_frame,staged && outcome=='T');
                trace_stock_pair(*scheduled,outcome,delivered);
                const auto tail=single_receipt ? 0 : 1;
                m_delivery_monitor.record(scheduled->pose.schedule,outcome,
                    scheduled->claim_us[tail],scheduled->queued_us[tail],us,delivered);
                if(age>std::chrono::nanoseconds(maximum_projection_pair_age)) {
                    ++m_stock_outcomes.late_pairs;
                    m_stock_subtitles={};
                }
                else {
                    DVR_MARK("Fresh stereo");
                    auto& o=m_stock_outcomes;
                    if(scheduled->stock_framing==StockFraming::Fitted || scheduled->stock_framing==StockFraming::Wide)
                        m_stock_subtitles={};
                    if(scheduled->stock_framing==StockFraming::Fitted) ++o.fitted_pairs;
                    else if(scheduled->stock_framing==StockFraming::Wide) ++o.wide_pairs;
                    else {
                        ++o.raw_pairs;
                        const auto id=pair[0].pair;
                        const auto& marks=m_stock_hud_marks[id%m_stock_hud_marks.size()];
                        const bool gl=marks[0].grade.load(std::memory_order_relaxed)==id;
                        const bool gr=single_receipt ? gl : marks[1].grade.load(std::memory_order_relaxed)==id;
                        const bool sl=marks[0].subtitle.load(std::memory_order_relaxed)==id;
                        const bool sr=mono_world ? sl : marks[1].subtitle.load(std::memory_order_relaxed)==id;
                        o.grade_pairs+=gl && gr;
                        o.grade_split+=gl!=gr;
                        for(const auto& mark:marks) o.immediate_eyes+=mark.immediate.load(std::memory_order_relaxed)==id;
                        o.subtitle_pairs+=sl && sr;
                        o.subtitle_left+=sl && !sr;
                        o.subtitle_right+=sr && !sl;
                        using Event=StockSubtitleContinuity::Event;
                        const auto event=m_stock_subtitles.observe(pair[0].engine_frame,pair.back().engine_frame,
                            pair[0].camera_cut,gl && gr ? uint8_t(unsigned(sl)+2u*unsigned(sr)) : uint8_t(4),
                            single_receipt!=nullptr);
                        o.subtitle_edges+=event==Event::Edge;
                        o.subtitle_holes+=event==Event::Hole;
                        o.subtitle_other+=event==Event::Other;
                    }
                    if(used_headroom) ++o.delivery_recovered;
                    if(scheduled->stock_lead_us) {
                        ++o.lead_timely;
                        o.lead_claim_us+=scheduled->claim_us[tail];
                        o.lead_render_us+=scheduled->queued_us[tail]-scheduled->claim_us[tail];
                    }
                    const auto& eyes=m_scene_upload.stock;
                    if(staged && (eyes[1].menu_painted || (settings && ui_ready))) ++o.menu_pairs;
                    if(staged && eyes[0].sampled==eyes[0].sample.size() && eyes[1].sampled==eyes[1].sample.size()) {
                        if(scheduled->stock_rmb_eyes==(single_receipt ? 1u : 3u)) {
                            const auto format=m_scene_upload.format;
                            const bool bgra=format==VK_FORMAT_B8G8R8A8_SRGB || format==VK_FORMAT_B8G8R8A8_UNORM;
                            ++o.rmb_pairs;
                            o.rmb_blue_left+=StockEyeContinuity::blue_bias(eyes[0].sample,bgra);
                            o.rmb_blue_right+=StockEyeContinuity::blue_bias(eyes[1].sample,bgra);
                        } else if(scheduled->stock_rmb_eyes) ++o.rmb_edges;
                        const auto rect=stock_common_rect(m_scene_upload.extent,eyes[0].scene,eyes[1].scene);
                        m_stock_continuity.observe({pair[0].camera_cut,pair[0].engine_frame,pair[0].width,pair[0].height,
                            rect.extent.width,rect.extent.height,rect.offset.x,rect.offset.y,single_receipt ? 1u : 2u,
                            single_receipt && !mono_world && eyes[0].paired_atlas ?
                                eyes[0].lighting : StockEyeContinuity::Lighting{}},
                            eyes[0].sample,eyes[1].sample,o.tiles);
                    }
                    if(o.last_timely!=std::chrono::steady_clock::time_point{})
                        o.longest_gap_us=std::max<int64_t>(o.longest_gap_us,
                            std::chrono::duration_cast<std::chrono::microseconds>(delivered-o.last_timely).count());
                    o.last_timely=delivered;
                }
                ++m_stock_outcomes.return_ms[std::clamp<int64_t>((us+999)/1000,0,150)];
                m_stock_outcomes.max_age_us=std::max<int64_t>(us,m_stock_outcomes.max_age_us);
                // Disjoint stages, summed over fresh accepted pairs only. The
                // last includes the present fence, upload and xrEndFrame.
                m_stock_outcomes.claim_total_us+=scheduled->claim_us[0];
                m_stock_outcomes.spacing_total_us+=scheduled->claim_us[tail]-scheduled->claim_us[0];
                m_stock_outcomes.right_render_total_us+=scheduled->queued_us[tail]-scheduled->claim_us[tail];
                m_stock_outcomes.right_tail_total_us+=us-scheduled->queued_us[tail];
                if(actual_display && scheduled->prediction.base) {
                    const auto t=scheduled->prediction;
                    m_stock_outcomes.prediction.delivered(t,actual_display);
                    if(outcome=='T' && current_output && !m_fixed_prediction &&
                       m_session_state==XR_SESSION_STATE_FOCUSED && !m_recenter_requested.load())
                        m_prediction.observe(actual_display-t.base,frame_state.predictedDisplayPeriod,
                            scheduled->pose.space_epoch,pair[0].camera_cut,delivered);
                    else m_prediction.reset();
                    if(current_output && outcome=='T') audit_stock_prediction(*scheduled,delivered);
                }
                DVR_PLOT("AFR sampled to end (ms)",us/1000.);
                DVR_PLOT("Final camera to queue (ms)",(scheduled->queued_us[tail]-scheduled->claim_us[tail])/1000.);
            }
            record_stock_output(StockFrameKind::World,pair[0].pair,staged,reports);
        }
        // Report one successful pair end-to-end. A desktop size request,
        // an intermediate raster or an upscaled XR texture alone is not proof.
        if(current_output && single_receipt && (resumed || new_cut || single_receipt->pair%90==0)) try {
            const auto& eye=m_scene_upload.stock[0];
            const auto& l=projection_views[0].subImage.imageRect.extent;
            const auto& r=projection_views[1].subImage.imageRect.extent;
            if(mono_world) {
                std::ostringstream msg;
                msg<<"Mono delivered: pair="<<eye.pair<<" source="<<eye.scene.extent.width<<'x'<<eye.scene.extent.height
                   <<" xrLeft="<<l.width<<'x'<<l.height<<" xrRight="<<r.width<<'x'<<r.height
                   <<" centered=1 uiFit="<<single_receipt->pose.mono_hud_fit;
                log::write(log::Level::Info,msg.str());
            } else if(eye.paired_atlas && eye.pair==single_receipt->pair && eye.schedule==single_receipt->pose.schedule) {
                std::ostringstream msg;
                msg<<"Native delivered: pair="<<eye.pair<<" depthEye="<<eye.world_depth.width<<'x'<<eye.world_depth.height
                    <<" colorEye="<<eye.world_color.width<<'x'<<eye.world_color.height
                    <<" tile="<<eye.scene.extent.width/2<<'x'<<eye.scene.extent.height
                    <<" xrLeft="<<l.width<<'x'<<l.height<<" xrRight="<<r.width<<'x'<<r.height;
                log::write(log::Level::Info,msg.str());
            }
        } catch(...) {}
        if(current_output && (resumed || new_cut || (!m_logged_followup_pair && pair[0].pair!=m_first_logged_pair))) try {
            std::ostringstream out;
            out<<"OpenXR accepted "<<(mono_world ? "tracked mono" : single_receipt ? "native atlas" : display_batch ? "stock sync" : pair[0].stock_scene() ? "stock AFR" : "private")
               <<" projection pair="<<pair[0].pair<<" cut="<<pair[0].camera_cut;
            if(mono_world) out<<" route=mono tick="<<single_receipt->engine_frame<<" sourceImages=1 scenes=1 views=2";
            else if(single_receipt) out<<" route=single-frame tick="<<single_receipt->engine_frame<<" sourceImages=1"
                <<" tiles="<<m_scene_upload.stock[0].scene.extent.width/2<<'x'<<m_scene_upload.stock[0].scene.extent.height
                <<" secondSwapchain="<<m_swapchains[1].handle<<" secondImageIndex="<<acquired[1];
            if(display_batch) out<<" route=synced-sequential batch="<<display_batch
                <<" ticks="<<pair[0].engine_frame<<":"<<pair[1].engine_frame;
            if(scheduled && scheduled->shared_stock()) {
                out<<" claimUs="<<scheduled->claim_us[0]<<":"<<scheduled->claim_us[1]
                   <<" queuedUs="<<scheduled->queued_us[0]<<":"<<scheduled->queued_us[1]
                   <<" endUs="<<std::chrono::duration_cast<std::chrono::microseconds>(
                       std::chrono::steady_clock::now()-scheduled->stock_sampled).count();
                // The request flag may have changed since left-eye placement.
                // Report the pair that actually succeeded, including after pause.
                const auto& fov=projection_views[0].fov;
                out<<" framing="<<(scheduled->stock_framing==StockFraming::Fitted ? "fitted" :
                        scheduled->stock_framing==StockFraming::Wide ? "wide" : "raw")
                   <<" resumed="<<resumed<<" leftFov="<<fov.angleLeft<<':'<<fov.angleRight<<':'
                   <<fov.angleUp<<':'<<fov.angleDown;
                const auto& right_fov=projection_views[1].fov;
                out<<" rightFov="<<right_fov.angleLeft<<':'<<right_fov.angleRight<<':'
                   <<right_fov.angleUp<<':'<<right_fov.angleDown;
                if(const auto& located=scheduled->stock_unfitted_views) {
                    out<<" lensFovMatch="<<(same_fov(fov,(*located)[0].fov) &&
                        same_fov(right_fov,(*located)[1].fov));
                }
                if(scheduled->delivery_paced) {
                    const auto& optics=scheduled->stock_unfitted_views ?
                        *scheduled->stock_unfitted_views : scheduled->pose.views;
                    const auto& l=optics[0].pose;
                    const auto& r=optics[1].pose;
                    const auto rotation=[](const XrQuaternionf& q) {
                        return glm::normalize(glm::quat{q.w,q.x,q.y,q.z});
                    };
                    XrPosef middle{};
                    if(camera_center_pose(optics,middle)) {
                        const auto baseline=glm::conjugate(rotation(middle.orientation))*
                            glm::vec3{r.position.x-l.position.x,r.position.y-l.position.y,r.position.z-l.position.z};
                        out<<" eyeDeltaMm="<<1000*baseline.x<<':'<<1000*baseline.y<<':'<<1000*baseline.z
                           <<" lensDot="<<std::abs(glm::dot(rotation(l.orientation),rotation(r.orientation)));
                    }
                }
            }
            for(size_t i=0;i<pair.size();++i) {
                const auto& r=pair[i];
                out<<" eye["<<i<<"] transaction="<<r.recording_transaction<<" pose="<<r.pose.sequence
                   <<" gameFrame="<<r.engine_frame<<" submit="<<r.submit_sequence<<" image="<<r.image
                   <<" imageGeneration="<<r.image_generation<<" version="<<r.output_version
                   <<" execution="<<r.output_execution<<" xrSwapchain="<<m_swapchains[i].handle
                   <<" xrImageIndex="<<acquired[i];
                const auto& path=r.projection_path;
                const auto point=[&](const char* label,const PrivateProjectionPath::Point& p) {
                    out<<" "<<label<<"="<<p.queue<<":"<<p.submit<<":"<<p.execution;
                };
                if(r.stock_scene()) {
                    point("matrixWriter",r.stock_matrix_writer);
                    point("worldDraw",r.stock_world_draw);
                } else {
                    point("coarseProbe",path.coarse_probe);point("fineProbe",path.fine_probe);
                    point("reflectionDraw",path.reflection_draw);point("ssrRay",path.ssr_ray);
                    out<<" reflectionStore="<<path.reflection_store;
                }
            }
            if(reports) reports->add(out.str());
            else log::write(log::Level::Info,out.str());
            if(new_cut) m_first_logged_pair=pair[0].pair;
            m_logged_followup_pair=!new_cut;
            m_last_private_projection_log=key;
        } catch(...) {} // An optional log cannot undo a completed xrEndFrame.
    }
    if (has_sequential_pair && !m_sequential_scene_logged) {
        m_sequential_scene_logged = true;
        log::write(
            log::Level::Info,
            mono_world ? "OpenXR is presenting one tracked centered Detroit view with calibrated Mono crops" :
            single_receipt ? "OpenXR is presenting a single rendered Detroit image with independently rasterized left/right tiles" :
            require_render_receipt && m_private_pair.complete() &&
                (*m_private_pair.complete())[0].cadence==CameraRenderCadence::AlternateSimulation
                ? "OpenXR is presenting a receipt-backed alternating-engine-frame (AFR) pair; simulation is not synchronized between eyes"
                : "OpenXR is presenting a retained left/right Detroit frame pair from the sequential bridge");
    } else if (!has_sequential_pair && !m_scene_logged) {
        m_scene_logged = true;
        log::write(
            log::Level::Info,
            "OpenXR is presenting Detroit's CPU-staged scene with one centered symmetric projection for both eyes; this is intentionally mono fallback");
    }
    if (ui_ready && !m_ui_logged) {
        m_ui_logged = true;
        log::write(
            log::Level::Info,
            m_ui_quad_head_locked
                ? "OpenXR Detroit UI overlay is active in head-locked VIEW space"
                : "OpenXR Detroit UI overlay is active as a world-stable LOCAL-space quad");
    }
    return true;
}

bool OpenXRRuntime::submit_captured_scene() {
    return submit_captured_scene_impl(false);
}

bool OpenXRRuntime::submit_captured_sequential_scene() {
    return submit_captured_scene_impl(true);
}

bool OpenXRRuntime::submit_captured_private_scene() {
    return submit_captured_scene_impl(true, true);
}

bool OpenXRRuntime::submit_ui_only_frame(bool nonblocking_without_ui) {
    std::unique_lock frame_lock{m_frame_call_mutex,std::defer_lock};
    if(nonblocking_without_ui) {if(!frame_lock.try_lock()) return false;}
    else frame_lock.lock();
    return submit_ui_only_frame_locked(nonblocking_without_ui);
}

bool OpenXRRuntime::submit_ui_only_frame_locked(bool nonblocking_without_ui,WorkerReports* reports) {
    if (!ready() || !poll_events() || !m_session_running || m_private_schedule_failed ||
        m_private_schedule || m_stock_ahead || !m_wait_frame || !m_begin_frame || !m_end_frame || !m_locate_views) return false;
    if(nonblocking_without_ui && m_ui_rgba.empty()) return false;
    if (!apply_pending_recenter_locked()) return false;
    XrFrameWaitInfo wait{XR_TYPE_FRAME_WAIT_INFO};
    XrFrameState frame{XR_TYPE_FRAME_STATE};
    if (XR_FAILED(m_wait_frame(m_session, &wait, &frame))) return false;
    observe_display_clock(frame);
    XrFrameBeginInfo begin{XR_TYPE_FRAME_BEGIN_INFO};
    if (XR_FAILED(m_begin_frame(m_session, &begin))) { m_private_schedule_failed = true; return false; }
    if (frame.shouldRender && frame.predictedDisplayTime > 0 &&
        frame.predictedDisplayTime >= m_private_space_change_time) {
        std::array<XrView, 2> views{XrView{XR_TYPE_VIEW}, XrView{XR_TYPE_VIEW}};
        XrViewLocateInfo locate{XR_TYPE_VIEW_LOCATE_INFO};
        locate.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        locate.displayTime = frame.predictedDisplayTime;
        locate.space = m_local_space;
        XrViewState state{XR_TYPE_VIEW_STATE};
        uint32_t count{};
        constexpr auto valid = XR_VIEW_STATE_ORIENTATION_VALID_BIT | XR_VIEW_STATE_POSITION_VALID_BIT;
        if (XR_SUCCEEDED(m_locate_views(m_session, &locate, &state, 2, &count, views.data())) &&
            count == 2 && (state.viewStateFlags & valid) == valid) {
            update_head_pose(views, state.viewStateFlags, frame.predictedDisplayTime);
            return end_quad_frame_locked(frame,&views,reports);
        }
    }
    return end_quad_frame_locked(frame,nullptr,reports);
}

bool OpenXRRuntime::end_quad_frame_locked(const XrFrameState& frame,const std::array<XrView,2>* views,WorkerReports* reports) {
    if(views && m_stock_display_kind==StockFrameKind::Recovery)
        if(auto result=repeat_stock_projection_locked(frame)) return *result;
    m_released_stock_projection.reset();
    XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
    const bool have_ui=views && upload_ui_overlay() && make_ui_quad(*views,quad);
    if (!ready() || !m_session_running) return false;
    StockMonoUi ui;
    const bool projected=have_ui && m_mono_project_ui &&
        ui.project(quad,*views,m_local_space,m_view_space,m_ui_width,m_ui_height);
    const XrCompositionLayerBaseHeader* layer=projected ?
        reinterpret_cast<const XrCompositionLayerBaseHeader*>(&ui.layer) :
        reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quad);
    XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};
    end.displayTime = frame.predictedDisplayTime;
    end.environmentBlendMode = m_environment_blend_mode;
    end.layerCount = have_ui ? 1U : 0U;
    end.layers = have_ui ? &layer : nullptr;
    if(!have_ui && frame.shouldRender && m_stock_display_serial) ++m_stock_outcomes.empty;
    const auto result = m_end_frame(m_session, &end);
    if(projected && StockMonoUi::rejected(result)) {
        m_mono_project_ui=false;
        log_xr_result("Mono panel projection rejected; reverting to runtime quad",result);
        return false;
    }
    if (XR_FAILED(result)) { m_private_schedule_failed = true; return false; }
    if (result!=XR_SUCCESS || !have_ui) return false;
    controller_surface(false,frame.predictedDisplayTime,&quad);
    if(m_stock_display_serial && m_stock_display_kind!=StockFrameKind::World) {
        if(m_stock_display_kind==StockFrameKind::Panel) {
            m_comfort.reset();
            if(m_screen.load().mode) {m_dismiss_screen=true;m_screen_anchor.mode=0;}
        }
        // Sample only the copy already on the CPU, after successful submission.
        // This diagnoses source darkness, not the physical display.
        if(m_stock_display_kind==StockFrameKind::Panel && m_ui_width && m_ui_height &&
           m_ui_rgba.size()==size_t(m_ui_width)*m_ui_height*4 && m_panel_samples++%120==0) {
            unsigned lit=0,peak=0;
            for(unsigned y=1;y<18;y+=2) for(unsigned x=1;x<32;x+=2) {
                const size_t p=(size_t(y*m_ui_height/18)*m_ui_width+x*m_ui_width/32)*4;
                const unsigned value=std::max({m_ui_rgba[p],m_ui_rgba[p+1],m_ui_rgba[p+2]});
                lit+=value>12;peak=std::max(peak,value);
            }
            std::ostringstream line;
            line<<"Accepted panel source: lit="<<lit<<"/144 peak="<<peak
                <<" widthM="<<quad.size.width<<" frame="<<m_ui_capture_sequence
                <<" state="<<m_session_state<<" periodUs="<<frame.predictedDisplayPeriod/1000;
            if(reports) reports->add(line.str());
            else log::write(log::Level::Info,line.str());
        }
        if(!m_stock_first_projection.uploaded) m_stock_first_projection.panel=m_stock_panel_time;
        record_stock_output(m_stock_display_kind,0,false,reports);
    }
    if (!m_ui_logged) {
        m_ui_logged=true;
        std::ostringstream receipt;
        receipt<<"OpenXR accepted Detroit's UI-only "<<(projected ? "per-eye projection" : "quad")
               <<" in "<<(m_ui_quad_head_locked ? "VIEW" : "LOCAL")
               <<" space; xrEndFrame=XR_SUCCESS layers=1 sequence="<<m_ui_capture_sequence
               <<" extent="<<quad.subImage.imageRect.extent.width<<'x'<<quad.subImage.imageRect.extent.height
               <<" content="<<(m_stock_display_serial ? (m_stock_display_kind==StockFrameKind::Recovery ?
                   "2D-recovery" : "complete-present") : (m_ui_composed_menu ? "composed-menu" : "controls-only"));
        log::write(log::Level::Info,receipt.str());
    }
    return true;
}

bool OpenXRRuntime::make_ui_quad(const std::array<XrView, 2>& views, XrCompositionLayerQuad& quad) {
    if (!m_ui_width || !m_ui_height || !m_ui_swapchain.handle || !m_local_space) return false;
    XrPosef center;
    if (!camera_center_pose(views, center)) return false;
    const auto matrix = [](const XrPosef& p) {
        return glm::translate(glm::mat4{1}, glm::vec3{p.position.x, p.position.y, p.position.z}) *
            glm::mat4_cast(glm::quat{p.orientation.w, p.orientation.x, p.orientation.y, p.orientation.z});
    };
    const auto aspect = float(m_ui_width) / float(m_ui_height);
    XrPosef pose{{0, 0, 0, 1}, {0, m_ui_quad_vertical_offset, -m_ui_quad_distance}};
    std::array<XrView, 2> fitting_views = views;
    glm::mat4 quad_world;
    if (m_ui_quad_head_locked) {
        quad_world = matrix(center) * matrix(pose);
    } else {
        // A runtime can supply valid views while the user is still in its
        // shell. Replace that provisional baseline once at first focus,
        // not on subsequent dashboard visits or ordinary head movement.
        const bool focused=m_session_state==XR_SESSION_STATE_FOCUSED;
        if (!m_ui_anchor_valid || (m_ui_anchor_provisional && focused)) {
            if(m_ui_anchor_valid)
                log::write(log::Level::Info,"OpenXR panel: replacing pre-focus anchor");
            const auto& q = center.orientation;
            const float yaw = std::atan2(2.f*(q.w*q.y+q.x*q.z), 1.f-2.f*(q.y*q.y+q.x*q.x));
            m_ui_anchor = {{0, std::sin(yaw*.5f), 0, std::cos(yaw*.5f)}, center.position};
            m_ui_anchor_views = views;
            m_ui_anchor_valid = true;
            m_ui_anchor_provisional=!focused;
            m_ui_fit_dirty = true;
        }
        quad_world = matrix(m_ui_anchor) * matrix(pose);
        fitting_views = m_ui_anchor_views;
        const auto rotation = glm::quat_cast(quad_world);
        pose = {{rotation.x, rotation.y, rotation.z, rotation.w},
            {quad_world[3].x, quad_world[3].y, quad_world[3].z}};
    }
    if (m_ui_quad_head_locked || m_ui_fit_dirty) {
        std::array<ui::QuadEye, 2> eyes;
        for (size_t eye{}; eye < eyes.size(); ++eye) {
            const auto& v = fitting_views[eye];
            const auto transform = glm::inverse(matrix(v.pose)) * quad_world;
            std::copy_n(glm::value_ptr(transform), 16, eyes[eye].quad_to_eye.begin());
            eyes[eye].bounds = {std::tan(-v.fov.angleLeft), std::tan(v.fov.angleRight),
                std::tan(-v.fov.angleDown), std::tan(v.fov.angleUp)};
        }
        m_ui_fitted_width = ui::fit_stereo_quad_width(m_ui_quad_width, aspect, m_ui_quad_safe_fraction, eyes);
        m_ui_fit_dirty = false;
    }
    if (!(m_ui_fitted_width > 0) || !std::isfinite(m_ui_fitted_width)) return false;
    quad = {XR_TYPE_COMPOSITION_LAYER_QUAD};
    quad.layerFlags = m_ui_composed_menu ? 0 :
        XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT | XR_COMPOSITION_LAYER_UNPREMULTIPLIED_ALPHA_BIT;
    quad.space = m_ui_quad_head_locked ? m_view_space : m_local_space;
    if (!quad.space) return false;
    quad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
    quad.subImage.swapchain = m_ui_swapchain.handle;
    quad.subImage.imageRect = {{0, 0}, {static_cast<int32_t>(m_ui_swapchain.width), static_cast<int32_t>(m_ui_swapchain.height)}};
    quad.pose = pose;
    quad.size = {m_ui_fitted_width, m_ui_fitted_width / aspect};
    return true;
}

void OpenXRRuntime::set_mono_fallback_safe_area(bool enabled) noexcept {
    const auto previous = m_mono_fallback_safe_area.exchange(
        enabled, std::memory_order_acq_rel);
    if (previous != enabled) {
        m_mono_aspect_fit_logged = false;
    }
}

void OpenXRRuntime::configure_ui_quad(
    bool enabled,
    bool head_locked,
    float safe_fraction,
    float distance,
    float width,
    float vertical_offset,bool nonblocking) {
    std::unique_lock frame_lock{m_frame_call_mutex,std::defer_lock};
    if(nonblocking) {if(!frame_lock.try_lock()) return;}
    else frame_lock.lock();
    const auto finite_or = [](float value, float fallback) { return std::isfinite(value) ? value : fallback; };
    safe_fraction = std::clamp(finite_or(safe_fraction, .82f), .5f, .95f);
    distance = std::clamp(finite_or(distance, 2.f), .25f, 10.f);
    width = std::clamp(finite_or(width, 2.f), .25f, 10.f);
    vertical_offset = std::clamp(finite_or(vertical_offset, 0.f), -5.f, 5.f);
    if (enabled != m_ui_quad_enabled || head_locked != m_ui_quad_head_locked) m_ui_anchor_valid = false;
    if (safe_fraction != m_ui_quad_safe_fraction || distance != m_ui_quad_distance ||
        width != m_ui_quad_width || vertical_offset != m_ui_quad_vertical_offset) m_ui_fit_dirty = true;
    m_ui_quad_enabled = enabled;
    m_ui_quad_head_locked = head_locked;
    m_ui_quad_safe_fraction =
        std::clamp(safe_fraction, 0.5f, 0.95f);
    m_ui_quad_distance = std::clamp(distance, 0.25f, 10.0f);
    m_ui_quad_width = std::clamp(width, 0.25f, 10.0f);
    m_ui_quad_vertical_offset = std::clamp(vertical_offset, -5.0f, 5.0f);
    if (!enabled) {
        m_ui_rgba.clear();
        m_ui_upload_dirty = false;
        m_ui_image_ready = false;
    }
}

void OpenXRRuntime::update_ui_overlay(
    uint32_t width,
    uint32_t height,
    std::vector<std::uint8_t> rgba, uint64_t capture_sequence,bool composed_menu) {
    std::scoped_lock frame_lock{m_frame_call_mutex};
    if (!m_ui_quad_enabled || width == 0 || height == 0 || width > 16384 || height > 16384 ||
        rgba.size() != static_cast<std::size_t>(width) * height * 4U) {
        return;
    }
    if (capture_sequence && capture_sequence <= m_ui_capture_sequence) return;
    if (capture_sequence) m_ui_capture_sequence = capture_sequence;
    if(m_ui_composed_menu!=composed_menu) m_ui_logged=false;
    m_ui_composed_menu=composed_menu;
    if (m_ui_width != width || m_ui_height != height) {
        m_ui_fit_dirty = true;
        destroy_ui_swapchain();
        destroy_ui_upload();
    }
    m_ui_width = width;
    m_ui_height = height;
    if (m_ui_rgba == rgba) {
        return;
    }
    m_ui_rgba = std::move(rgba);
    m_ui_upload_dirty = true;
}

void OpenXRRuntime::clear_ui_overlay(uint64_t capture_sequence) {
    std::scoped_lock frame_lock{m_frame_call_mutex};
    if (capture_sequence && capture_sequence <= m_ui_capture_sequence) return;
    m_ui_capture_sequence = capture_sequence;
    m_ui_composed_menu=false;m_ui_logged=false;
    m_ui_rgba.clear();
    m_ui_upload_dirty = false;
    m_ui_image_ready = false;
    m_ui_anchor_valid = false;
}

void OpenXRRuntime::update_head_pose(
    const std::array<XrView, 2>& views,
    XrViewStateFlags state_flags, XrTime display_time) {
    if ((state_flags & XR_VIEW_STATE_ORIENTATION_VALID_BIT) == 0) {
        std::scoped_lock lock{m_pose_mutex};
        m_eye_state_flags = state_flags;
        m_pose_display_time = 0;
        return;
    }
    std::scoped_lock lock{m_pose_mutex};
    m_head_orientation = views[0].pose.orientation;
    for (std::size_t eye{}; eye < views.size(); ++eye) {
        m_eye_poses[eye] = views[eye].pose;
        m_eye_fovs[eye] = views[eye].fov;
    }
    m_eye_state_flags = state_flags;
    m_pose_display_time = display_time;
    ++m_eye_view_sequence;
    ++m_head_pose_sequence;
    m_head_pose_valid = true;
}

void OpenXRRuntime::schedule_next_pose_refresh(
    const XrFrameState& frame_state) {
    if (frame_state.predictedDisplayTime <= 0 ||
        frame_state.predictedDisplayPeriod <= 0 ||
        frame_state.predictedDisplayTime >
            std::numeric_limits<XrTime>::max() -
                frame_state.predictedDisplayPeriod) {
        return;
    }
    m_next_pose_display_time.store(
        frame_state.predictedDisplayTime + frame_state.predictedDisplayPeriod,
        std::memory_order_release);
    m_pose_refresh_requested.store(true, std::memory_order_release);
}

bool OpenXRRuntime::refresh_stereo_pose_for_render() {
    if (!presentation_ready() ||
        !m_pose_refresh_requested.exchange(false, std::memory_order_acq_rel)) {
        return false;
    }

    std::scoped_lock frame_lock{m_frame_call_mutex};
    if (m_private_scheduling) return false;
    const auto display_time =
        m_next_pose_display_time.load(std::memory_order_acquire);
    if (!presentation_ready() || display_time <= 0 ||
        m_locate_views == nullptr || m_local_space == XR_NULL_HANDLE) {
        return false;
    }

    std::array<XrView, 2> views{};
    for (auto& view : views) {
        view.type = XR_TYPE_VIEW;
    }
    XrViewLocateInfo locate_info{XR_TYPE_VIEW_LOCATE_INFO};
    locate_info.viewConfigurationType =
        XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    locate_info.displayTime = display_time;
    locate_info.space = m_local_space;
    XrViewState view_state{XR_TYPE_VIEW_STATE};
    uint32_t view_count{};
    const auto result = m_locate_views(
        m_session, &locate_info, &view_state,
        static_cast<uint32_t>(views.size()), &view_count, views.data());
    if (XR_FAILED(result) || view_count != views.size()) {
        log_xr_result("xrLocateViews(render refresh)", result);
        m_pose_refresh_requested.store(true, std::memory_order_release);
        return false;
    }
    update_head_pose(views, view_state.viewStateFlags, locate_info.displayTime);
    if (!m_pose_refresh_logged) {
        m_pose_refresh_logged = true;
        log::write(
            log::Level::Info,
            "OpenXR stereo pose is refreshed for the next predicted display time before Detroit submits its world camera");
    }
    return true;
}

bool OpenXRRuntime::consume_head_rotation_delta(float& yaw_radians, float& pitch_radians) {
    std::scoped_lock lock{m_pose_mutex};
    if (!m_head_pose_valid || m_consumed_head_pose_sequence == m_head_pose_sequence) {
        return false;
    }
    m_consumed_head_pose_sequence = m_head_pose_sequence;

    const auto& orientation = m_head_orientation;
    const auto yaw = std::atan2(
        2.0f * (orientation.w * orientation.y + orientation.x * orientation.z),
        1.0f - 2.0f * (orientation.y * orientation.y + orientation.z * orientation.z));
    const auto pitch = std::asin(std::clamp(
        2.0f * (orientation.w * orientation.x - orientation.y * orientation.z), -1.0f, 1.0f));
    if (!m_head_pose_baselined) {
        m_head_pose_baselined = true;
        m_last_head_yaw = yaw;
        m_last_head_pitch = pitch;
        log::write(log::Level::Info, "OpenXR head-pose bridge acquired its first valid orientation");
        return false;
    }

    const auto normalize_angle = [](float value) {
        constexpr float pi = 3.14159265358979323846f;
        while (value > pi) value -= 2.0f * pi;
        while (value < -pi) value += 2.0f * pi;
        return value;
    };
    yaw_radians = normalize_angle(yaw - m_last_head_yaw);
    pitch_radians = normalize_angle(pitch - m_last_head_pitch);
    m_last_head_yaw = yaw;
    m_last_head_pitch = pitch;

    constexpr float maximum_delta = 0.20f;
    if (std::abs(yaw_radians) > maximum_delta || std::abs(pitch_radians) > maximum_delta) {
        return false;
    }
    return true;
}

bool OpenXRRuntime::head_rotation_relative(float& yaw_radians, float& pitch_radians) {
    std::scoped_lock lock{m_pose_mutex};
    if (!m_head_pose_valid) {
        return false;
    }

    const auto& orientation = m_head_orientation;
    const auto yaw = std::atan2(
        2.0f * (orientation.w * orientation.y + orientation.x * orientation.z),
        1.0f - 2.0f * (orientation.y * orientation.y + orientation.z * orientation.z));
    const auto pitch = std::asin(std::clamp(
        2.0f * (orientation.w * orientation.x - orientation.y * orientation.z), -1.0f, 1.0f));
    if (!m_director_pose_baselined) {
        m_director_pose_baselined = true;
        m_director_base_yaw = yaw;
        m_director_base_pitch = pitch;
        log::write(log::Level::Info, "OpenXR director bridge acquired its first valid head orientation");
    }

    const auto normalize_angle = [](float value) {
        constexpr float pi = 3.14159265358979323846f;
        while (value > pi) value -= 2.0f * pi;
        while (value < -pi) value += 2.0f * pi;
        return value;
    };
    yaw_radians = normalize_angle(yaw - m_director_base_yaw);
    pitch_radians = normalize_angle(pitch - m_director_base_pitch);
    return std::isfinite(yaw_radians) && std::isfinite(pitch_radians) &&
        std::abs(yaw_radians) <= 1.5f && std::abs(pitch_radians) <= 1.25f;
}

bool OpenXRRuntime::stereo_view(
    uint32_t eye,
    OpenXRStereoView& view,
    bool latch_sequential_pair) {
    std::scoped_lock lock{m_pose_mutex};
    if (eye >= m_eye_poses.size()) {
        return false;
    }
    if (latch_sequential_pair && eye == 0) {
        if (m_eye_view_sequence == 0 ||
            (m_eye_state_flags &
                XR_VIEW_STATE_ORIENTATION_VALID_BIT) == 0) {
            return false;
        }
        m_sequential_render_eye_poses = m_eye_poses;
        m_sequential_render_eye_fovs = m_eye_fovs;
        m_sequential_render_state_flags = m_eye_state_flags;
        m_sequential_render_view_sequence = m_eye_view_sequence;
        m_sequential_render_pose_valid = true;
    }
    if (latch_sequential_pair && !m_sequential_render_pose_valid) {
        return false;
    }
    const auto& eye_poses =
        latch_sequential_pair && m_sequential_render_pose_valid
        ? m_sequential_render_eye_poses
        : m_eye_poses;
    const auto& eye_fovs =
        latch_sequential_pair && m_sequential_render_pose_valid
        ? m_sequential_render_eye_fovs
        : m_eye_fovs;
    const auto state_flags =
        latch_sequential_pair && m_sequential_render_pose_valid
        ? m_sequential_render_state_flags
        : m_eye_state_flags;
    const auto view_sequence =
        latch_sequential_pair && m_sequential_render_pose_valid
        ? m_sequential_render_view_sequence
        : m_eye_view_sequence;
    if (view_sequence == 0 ||
        (state_flags & XR_VIEW_STATE_ORIENTATION_VALID_BIT) == 0) {
        return false;
    }
    const auto center_position = XrVector3f{
        (eye_poses[0].position.x + eye_poses[1].position.x) * 0.5f,
        (eye_poses[0].position.y + eye_poses[1].position.y) * 0.5f,
        (eye_poses[0].position.z + eye_poses[1].position.z) * 0.5f,
    };
    if (!m_stereo_pose_baselined) {
        m_stereo_pose_baselined = true;
        m_stereo_base_orientation =
            normalized_quaternion(m_eye_poses[0].orientation);
        m_stereo_base_position = center_position;
        log::write(
            log::Level::Info,
            "OpenXR stereo camera bridge acquired its baseline eye pose");
    }

    const auto inverse_base = XrQuaternionf{
        -m_stereo_base_orientation.x,
        -m_stereo_base_orientation.y,
        -m_stereo_base_orientation.z,
        m_stereo_base_orientation.w,
    };
    view.pose.orientation = multiply_quaternions(
        inverse_base, normalized_quaternion(eye_poses[eye].orientation));
    const auto head_delta = XrVector3f{
        center_position.x - m_stereo_base_position.x,
        center_position.y - m_stereo_base_position.y,
        center_position.z - m_stereo_base_position.z,
    };
    const auto eye_offset = XrVector3f{
        eye_poses[eye].position.x - center_position.x,
        eye_poses[eye].position.y - center_position.y,
        eye_poses[eye].position.z - center_position.z,
    };
    view.head_position = rotate_vector(inverse_base, head_delta);
    view.eye_offset = rotate_vector(inverse_base, eye_offset);
    const auto eye_delta = XrVector3f{
        eye_poses[eye].position.x - m_stereo_base_position.x,
        eye_poses[eye].position.y - m_stereo_base_position.y,
        eye_poses[eye].position.z - m_stereo_base_position.z,
    };
    view.pose.position = rotate_vector(inverse_base, eye_delta);
    view.fov = eye_fovs[eye];
    view.state_flags = state_flags;
    view.sequence = view_sequence;
    return true;
}

bool OpenXRRuntime::submit_smoke() {
    std::scoped_lock frame_lock{m_frame_call_mutex};
    if (m_private_scheduling) return false;
    if (!ready() || !poll_events() || !m_session_running) {
        return false;
    }
    if (!apply_pending_recenter_locked()) return false;
    XrFrameWaitInfo wait_info{XR_TYPE_FRAME_WAIT_INFO};
    XrFrameState frame_state{XR_TYPE_FRAME_STATE};
    const auto wait_result = m_wait_frame(m_session, &wait_info, &frame_state);
    if (XR_FAILED(wait_result)) {
        log_xr_result("xrWaitFrame", wait_result);
        return false;
    }
    schedule_next_pose_refresh(frame_state);
    XrFrameBeginInfo begin_info{XR_TYPE_FRAME_BEGIN_INFO};
    const auto begin_result = m_begin_frame(m_session, &begin_info);
    if (XR_FAILED(begin_result)) {
        log_xr_result("xrBeginFrame", begin_result);
        return false;
    }
    const auto end_empty_frame = [&]() {
        XrFrameEndInfo end_info{XR_TYPE_FRAME_END_INFO};
        end_info.displayTime = frame_state.predictedDisplayTime;
        end_info.environmentBlendMode = m_environment_blend_mode;
        m_end_frame(m_session, &end_info);
    };
    if (frame_state.shouldRender == XR_FALSE) {
        end_empty_frame();
        return false;
    }

    std::array<XrView, 2> views{};
    for (auto& view : views) view.type = XR_TYPE_VIEW;
    XrViewLocateInfo locate_info{XR_TYPE_VIEW_LOCATE_INFO};
    locate_info.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    locate_info.displayTime = frame_state.predictedDisplayTime;
    locate_info.space = m_local_space;
    XrViewState view_state{XR_TYPE_VIEW_STATE};
    uint32_t view_count{};
    const auto locate_result = m_locate_views(
        m_session, &locate_info, &view_state, static_cast<uint32_t>(views.size()), &view_count, views.data());
    if (XR_FAILED(locate_result) || view_count != views.size()) {
        log_xr_result("xrLocateViews", locate_result);
        end_empty_frame();
        return false;
    }
    constexpr XrViewStateFlags required_view_state =
        XR_VIEW_STATE_ORIENTATION_VALID_BIT |
        XR_VIEW_STATE_POSITION_VALID_BIT;
    if ((view_state.viewStateFlags & required_view_state) !=
        required_view_state) {
        end_empty_frame();
        return false;
    }
    update_head_pose(views, view_state.viewStateFlags, locate_info.displayTime);

    std::array<XrCompositionLayerProjectionView, 2> projection_views{};
    std::array<uint32_t, 2> acquired{};
    std::array<bool, 2> acquired_valid{};
    for (uint32_t eye = 0; eye < m_swapchains.size(); ++eye) {
        auto& swapchain = m_swapchains[eye];
        XrSwapchainImageAcquireInfo acquire_info{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
        auto acquire_result = m_acquire_swapchain_image(swapchain.handle, &acquire_info, &acquired[eye]);
        if (XR_FAILED(acquire_result)) {
            log_xr_result("xrAcquireSwapchainImage", acquire_result);
            end_empty_frame();
            return false;
        }
        if (acquired[eye] >= swapchain.images.size()) {
            log::write(
                log::Level::Warning,
                "xrAcquireSwapchainImage returned an out-of-range image index");
            abort_session_after_swapchain_failure(
                "xrAcquireSwapchainImage(smoke)");
            return false;
        }
        acquired_valid[eye] = true;
        if (!wait_for_swapchain_image(
                swapchain.handle,
                "xrWaitSwapchainImage(smoke)")) {
            return false;
        }
        if (!clear_swapchain_image(
                swapchain.images[acquired[eye]].image)) {
            abort_session_after_swapchain_failure(
                "OpenXR smoke clear submission");
            return false;
        }
        XrSwapchainImageReleaseInfo release_info{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        const auto release_result = m_release_swapchain_image(swapchain.handle, &release_info);
        acquired_valid[eye] = false;
        if (XR_FAILED(release_result)) {
            log_xr_result("xrReleaseSwapchainImage", release_result);
            abort_session_after_swapchain_failure(
                "xrReleaseSwapchainImage(smoke)");
            return false;
        }
        auto& projection = projection_views[eye];
        projection.type = XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW;
        projection.pose = views[eye].pose;
        projection.fov = views[eye].fov;
        projection.subImage.swapchain = swapchain.handle;
        projection.subImage.imageRect.offset = XrOffset2Di{0, 0};
        projection.subImage.imageRect.extent = XrExtent2Di{static_cast<int32_t>(swapchain.width), static_cast<int32_t>(swapchain.height)};
        projection.subImage.imageArrayIndex = 0;
    }
    for (uint32_t eye = 0; eye < acquired_valid.size(); ++eye) {
        if (acquired_valid[eye]) {
            XrSwapchainImageReleaseInfo release_info{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
            m_release_swapchain_image(m_swapchains[eye].handle, &release_info);
        }
    }
    XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    projection.space = m_local_space;
    projection.viewCount = static_cast<uint32_t>(projection_views.size());
    projection.views = projection_views.data();
    const XrCompositionLayerBaseHeader* layers[] = {reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection)};
    XrFrameEndInfo end_info{XR_TYPE_FRAME_END_INFO};
    end_info.displayTime = frame_state.predictedDisplayTime;
    end_info.environmentBlendMode = m_environment_blend_mode;
    end_info.layerCount = static_cast<uint32_t>(std::size(layers));
    end_info.layers = layers;
    const auto end_result = m_end_frame(m_session, &end_info);
    if (end_result != XR_SUCCESS) {
        log_xr_result("xrEndFrame", end_result);
        return false;
    }
    if (!m_smoke_logged) {
        m_smoke_logged = true;
        log::write(log::Level::Info, "OpenXR Vulkan smoke image submitted");
    }
    return true;
}

void OpenXRRuntime::destroy_swapchains() {
    destroy_ui_swapchain();
    for (auto& swapchain : m_swapchains) {
        if (swapchain.handle != XR_NULL_HANDLE && m_destroy_swapchain != nullptr) {
            m_destroy_swapchain(swapchain.handle);
        }
        swapchain = {};
    }
    m_color_format = VK_FORMAT_UNDEFINED;
}

void OpenXRRuntime::destroy_ui_swapchain() {
    if (m_ui_swapchain.handle != XR_NULL_HANDLE &&
        m_destroy_swapchain != nullptr) {
        m_destroy_swapchain(m_ui_swapchain.handle);
    }
    m_ui_swapchain = {};
    m_ui_image_ready = false;
    m_ui_upload_dirty = !m_ui_rgba.empty();
    m_uploaded_menu.reset();
    m_uploaded_settings_only=false;
    m_settings_anchor.reset();
}

void OpenXRRuntime::destroy_ui_upload() {
    if (m_ui_upload.mapped != nullptr && m_vk_unmap_memory != nullptr &&
        m_vk_device != VK_NULL_HANDLE &&
        m_ui_upload.memory != VK_NULL_HANDLE) {
        m_vk_unmap_memory(m_vk_device, m_ui_upload.memory);
    }
    if (m_ui_upload.buffer != VK_NULL_HANDLE &&
        m_vk_destroy_buffer != nullptr && m_vk_device != VK_NULL_HANDLE) {
        m_vk_destroy_buffer(m_vk_device, m_ui_upload.buffer, nullptr);
    }
    if (m_ui_upload.memory != VK_NULL_HANDLE && m_vk_free_memory != nullptr &&
        m_vk_device != VK_NULL_HANDLE) {
        m_vk_free_memory(m_vk_device, m_ui_upload.memory, nullptr);
    }
    m_ui_upload = {};
}

void OpenXRRuntime::destroy_session() {
    m_motion.detach(m_session);
    m_stock_world_visible=false;
    cancel_stock_ahead(true);
    m_ui_anchor_valid = false;
    m_presentation_ready.store(false, std::memory_order_release);
    reset_private_schedule();m_private_last_frame.reset();
    m_private_scheduling=false;m_private_schedule_failed=false;
    clear_private_camera_frames();
    {
        std::scoped_lock pose_lock{m_pose_mutex};
        m_pose_display_time = 0;
        m_private_camera_baselined = false;
    }
    if (m_session != XR_NULL_HANDLE &&
        m_session_running &&
        m_session_state == XR_SESSION_STATE_STOPPING &&
        m_end_session != nullptr) {
        const auto result = m_end_session(m_session);
        if (XR_FAILED(result)) {
            log_xr_result("xrEndSession(shutdown)", result);
        }
    }
    m_session_running = false;
    destroy_swapchains();
    if (m_view_space != XR_NULL_HANDLE && m_destroy_space != nullptr) {
        m_destroy_space(m_view_space);
    }
    m_view_space = XR_NULL_HANDLE;
    if (m_local_space != XR_NULL_HANDLE && m_destroy_space != nullptr) {
        m_destroy_space(m_local_space);
    }
    m_local_space = XR_NULL_HANDLE;
    if (m_session != XR_NULL_HANDLE && m_destroy_session != nullptr) {
        m_destroy_session(m_session);
    }
    m_session = XR_NULL_HANDLE;
    m_motion.release();
    m_session_state = XR_SESSION_STATE_UNKNOWN;
}

void OpenXRRuntime::destroy_vulkan_device() {
    if (m_vk_queue != VK_NULL_HANDLE && m_vk_queue_wait_idle != nullptr) {
        m_vk_queue_wait_idle(m_vk_queue);
    }
    m_upload_timing.release(m_vk_device);
    destroy_scene_upload();
    m_resolve.release();
    destroy_ui_upload();
    if (m_submission_fence != VK_NULL_HANDLE &&
        m_vk_destroy_fence != nullptr &&
        m_vk_device != VK_NULL_HANDLE) {
        m_vk_destroy_fence(
            m_vk_device, m_submission_fence, nullptr);
    }
    m_submission_fence = VK_NULL_HANDLE;
    if (m_command_pool != VK_NULL_HANDLE && m_vk_destroy_command_pool != nullptr && m_vk_device != VK_NULL_HANDLE) {
        m_vk_destroy_command_pool(m_vk_device, m_command_pool, nullptr);
    }
    m_command_buffer = VK_NULL_HANDLE;
    m_command_pool = VK_NULL_HANDLE;
    if (m_vk_device != VK_NULL_HANDLE && m_vk_destroy_device != nullptr) {
        m_vk_destroy_device(m_vk_device, nullptr);
    }
    m_vk_device = VK_NULL_HANDLE;
    m_vk_queue = VK_NULL_HANDLE;
    m_vk_physical_device = VK_NULL_HANDLE;
    m_budget_query=nullptr;
    m_panel_samples=0;
    if (m_vk_instance != VK_NULL_HANDLE && m_vk_destroy_instance != nullptr) {
        m_vk_destroy_instance(m_vk_instance, nullptr);
    }
    m_vk_instance = VK_NULL_HANDLE;
}

void OpenXRRuntime::destroy_instance() {
    if (m_instance != XR_NULL_HANDLE && m_destroy_instance != nullptr) {
        m_destroy_instance(m_instance);
    }
    m_instance = XR_NULL_HANDLE;
    m_system_id = XR_NULL_SYSTEM_ID;
    m_environment_blend_mode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
}

void OpenXRRuntime::shutdown() {
    std::scoped_lock frame_lock{m_frame_call_mutex};
    m_stock_pose_requested=false;
    m_stock_pose_interest_until={};
    m_stock_outcomes={};
    m_prediction={};
    m_next_pose_audit={};
    m_tail_retry={};
    m_stock_submit_thread=0;
    m_stock_slow_leads=0;
    m_stock_lead_retry={};
    m_stock_backlog={};
    m_stock_subtitles={};
    m_stock_rmb=false;
    m_stock_menu_requested=false;
    m_stock_camera.store(CameraRequest{});
    m_detail.store(StockDetail{});
    m_stock_hud_tuning.store(StockHudTuning{});
    m_screen_anchor={};m_comfort.reset();m_uploaded_guide=m_guide_rejected=false;
    m_screen.store({});m_experience.store({});m_dismiss_screen=false;
    m_performance_requested=false;
    m_last_settings_visible=false;
    m_delivery_monitor={};
    m_stock_burst={};
    { std::lock_guard lock{m_stats_mutex}; m_stats={}; }
    m_stock_menu_opens=0;
    for(auto& cut:m_stock_cuts) cut=0;
    for(auto& travel:m_stock_travel) travel=0;
    m_stock_cut_gap=0;m_stock_cut_seed=0;m_stock_cut_motion=0;
    for(auto& pair:m_stock_hud_marks) for(auto& mark:pair) {
        mark.grade=0;mark.immediate=0;mark.subtitle=0;mark.band=0;
    }
    m_stock_continuity={};
    {
        std::lock_guard inbox{m_stock_cancel_mutex};
        m_stock_missed_ticks={};m_stock_cancellations={};m_stock_tick_drops=0;
    }
    m_stock_retry_interest={};
    m_presentation_ready.store(false, std::memory_order_release);
    {
        std::scoped_lock transfers{m_stock_transfer_mutex};
        destroy_game_scene_capture(true);
        m_stock_gap_count=0;
        m_stock_gap_missed=0;
        m_gap_busy=0;m_gap_identity=0;m_gap_slot=0;m_gap_after_left=0;
        m_suppressed_stock_panels=0;
    }
    shutdown_runtime_locked();
}

void OpenXRRuntime::shutdown_runtime_locked() {
    m_predicted_hz.store(0,std::memory_order_relaxed);
    m_refresh_hz.store(0,std::memory_order_relaxed);
    m_refresh_extension=false;
    m_stock_first_projection={};
    m_measure_simulator_latency=false;
    m_pair_pacing=false;
    m_stock_fence_assist={};
    m_display_clock={XR_TYPE_FRAME_STATE};
    m_stock_delivery_budget={};
    m_display_observed={};
    const auto exports=m_atlas_exports.close();
    if(exports.saved || exports.failed || exports.skipped)
        log::write(log::Level::Info,"Simulator atlas exports: saved="+std::to_string(exports.saved)+
            " failed="+std::to_string(exports.failed)+" skipped="+std::to_string(exports.skipped));
    m_simulator_stop_file.clear();
    m_clipped_samples=0;
    m_simulator_stop_signal.reset();
    destroy_session();
    destroy_vulkan_device();
    destroy_instance();
    if (m_vulkan_loader != nullptr) {
        FreeLibrary(m_vulkan_loader);
        m_vulkan_loader = nullptr;
    }
    if (m_openxr_loader != nullptr) {
        FreeLibrary(m_openxr_loader);
        m_openxr_loader = nullptr;
    }
    m_get_instance_proc_addr = nullptr;
    m_counter_to_time = nullptr;
    m_vulkan_enable2=false;
    m_native_optics_warning=false;
    m_next_pose_display_time.store(0, std::memory_order_release);
    m_pose_refresh_requested.store(false, std::memory_order_release);
    m_pose_refresh_logged = false;
    m_ui_rgba.clear();
    m_ui_width = 0;
    m_ui_height = 0;
    m_ui_capture_sequence = 0;
    m_ui_composed_menu=false;
    m_ui_logged = false;
    std::scoped_lock lock{m_pose_mutex};
    m_head_pose_valid = false;
    m_head_pose_baselined = false;
    m_director_pose_baselined = false;
    m_stereo_pose_baselined = false;
    m_sequential_render_pose_valid = false;
    m_sequential_render_view_sequence = 0;
    m_stereo_base_orientation = {};
    m_stereo_base_position = {};
    m_head_pose_sequence = 0;
    m_consumed_head_pose_sequence = 0;
    m_eye_state_flags = 0;
    m_eye_view_sequence = 0;
}

void OpenXRRuntime::log_xr_result(const char* operation, XrResult result) const {
    if (result == XR_SUCCESS) return;
    std::ostringstream stream;
    stream << operation << " failed with XrResult=" << static_cast<int32_t>(result);
    log::write(log::Level::Warning, stream.str());
}

void OpenXRRuntime::log_vk_result(const char* operation, VkResult result) const {
    if (result == VK_SUCCESS) return;
    std::ostringstream stream;
    stream << operation << " failed with VkResult=" << static_cast<int32_t>(result);
    log::write(log::Level::Warning, stream.str());
}

} // namespace detroitvr
