#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include "runtime/HeadsetIdentity.hpp"
#include "runtime/OpenXRVulkan.hpp"
#include "common/NativeOutput.hpp"
#include "common/MultiviewSupport.hpp"

#define XR_USE_GRAPHICS_API_VULKAN
#include "runtime/OpenXRVulkanAdapter.hpp"
#include <cstdio>

namespace {
struct Instance {
    XrInstance handle{XR_NULL_HANDLE};
    ~Instance() { if(handle) xrDestroyInstance(handle); }
};

int failure(const char* step,XrResult result) {
    std::fprintf(stderr,"OpenXR preflight: %s failed (%d). Check the PC runtime and connected headset.\n",
        step,int(result));
    return 1;
}
}

// Query the model before Detroit creates its pipelines: spectator and depth
// settings have to be known before the game's first Vulkan device is created.
// No logical devices, sessions, rendered frames or preferences are created.
int main(int argc,char** argv) {
    if(argc==2 && std::string_view(argv[1])=="--check-native-output") {
        // Query outside vkCreateInstance; do not re-enter the loader from a layer.
        const auto module=LoadLibraryExW(L"vulkan-1.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
        if(!module) return 1;
        const auto enumerate=reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(
            GetProcAddress(module,"vkEnumerateInstanceExtensionProperties"));
        uint32_t count{};
        if(!enumerate || enumerate(nullptr,&count,nullptr)!=VK_SUCCESS || !count || count>4096) return 1;
        std::vector<VkExtensionProperties> names(count);
        if(enumerate(nullptr,&count,names.data())!=VK_SUCCESS) return 1;
        for(auto e:detroitvr::output::instance_extensions)
            if(std::none_of(names.begin(),names.begin()+count,[&](const auto& n){
                return std::string_view(n.extensionName)==e;
            })) return 1;
        std::puts("Vulkan desktop presentation scaling: instance extensions available.");
        return 0;
    }
    const bool steam=argc==2 && std::string_view(argv[1])=="--steamvr";
    if(argc!=1 && !steam) return 2;
    uint32_t count{};
    auto result=xrEnumerateInstanceExtensionProperties(nullptr,0,&count,nullptr);
    if(XR_FAILED(result)) return failure("loader",result);
    std::vector<XrExtensionProperties> extensions(count,{XR_TYPE_EXTENSION_PROPERTIES});
    result=xrEnumerateInstanceExtensionProperties(nullptr,count,&count,extensions.data());
    if(XR_FAILED(result) || count>extensions.size()) return failure("extensions",result);
    const auto has=[&](std::string_view name){
        for(uint32_t i=0;i<count;++i) if(extensions[i].extensionName==name) return true;
        return false;
    };
    const auto vk=detroitvr::xr_vk::binding(has(XR_KHR_VULKAN_ENABLE_EXTENSION_NAME),
                                           has(XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME));
    if(vk==detroitvr::xr_vk::Binding::None) {
        std::fputs("No Vulkan binding available. Select a Vulkan-capable PC OpenXR runtime.\n",stderr);
        return 1;
    }
    const char* binding=vk==detroitvr::xr_vk::Binding::Enable2 ?
        XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME : XR_KHR_VULKAN_ENABLE_EXTENSION_NAME;
    XrInstanceCreateInfo info{XR_TYPE_INSTANCE_CREATE_INFO};
    std::memcpy(info.applicationInfo.applicationName,"DetroitVR",sizeof("DetroitVR"));
    std::memcpy(info.applicationInfo.engineName,"DetroitVR",sizeof("DetroitVR"));
    info.applicationInfo.apiVersion=XR_MAKE_VERSION(1,0,0);
    info.enabledExtensionCount=1;
    info.enabledExtensionNames=&binding;
    // Keep the loader resident through both vkDestroyInstance and xrDestroyInstance.
    struct Library {
        HMODULE handle=LoadLibraryExW(L"vulkan-1.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
        ~Library(){ if(handle) FreeLibrary(handle); }
    } vulkan;
    const auto proc=vulkan.handle ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        GetProcAddress(vulkan.handle,"vkGetInstanceProcAddr")) : nullptr;
    if(!proc) {
        std::fputs("Cannot load the system Vulkan loader. Check the GPU driver.\n",stderr);
        return 1;
    }
    Instance xr;
    result=xrCreateInstance(&info,&xr.handle);
    if(XR_FAILED(result)) return failure("xrCreateInstance",result);
    XrInstanceProperties runtime{XR_TYPE_INSTANCE_PROPERTIES};
    result=xrGetInstanceProperties(xr.handle,&runtime);
    if(XR_FAILED(result)) return failure("xrGetInstanceProperties",result);
    if(steam && !detroitvr::is_steamvr(runtime.runtimeName)) {
        std::fputs("SteamVR requested, but a different runtime answered. No game launched.\n",stderr);
        return 1;
    }
    XrSystemId system{};
    XrSystemGetInfo request{XR_TYPE_SYSTEM_GET_INFO};
    request.formFactor=XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    result=xrGetSystem(xr.handle,&request,&system);
    if(XR_FAILED(result)) return failure("xrGetSystem",result);
    XrSystemProperties props{XR_TYPE_SYSTEM_PROPERTIES};
    result=xrGetSystemProperties(xr.handle,system,&props);
    if(XR_FAILED(result)) return failure("xrGetSystemProperties",result);
    XrViewConfigurationView views[2]{{XR_TYPE_VIEW_CONFIGURATION_VIEW},{XR_TYPE_VIEW_CONFIGURATION_VIEW}};
    result=xrEnumerateViewConfigurationViews(xr.handle,system,XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,2,&count,views);
    if(XR_FAILED(result) || count!=2) return failure("primary stereo views",result);
    detroitvr::xr_vk::Adapter adapter;
    if(!adapter.select(xr.handle,system,vk==detroitvr::xr_vk::Binding::Enable2,xrGetInstanceProcAddr,proc)) {
        std::fprintf(stderr,"OpenXR GPU check: %s\n",adapter.error.c_str());
        return 1;
    }
    const auto properties=reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
        proc(adapter.instance,"vkGetPhysicalDeviceProperties"));
    if(!properties) return 1;
    VkPhysicalDeviceProperties device{};
    properties(adapter.physical,&device);
    const auto id=detroitvr::headset_id(runtime.runtimeName,props.vendorId,props.systemName);
    if(id.empty()) return 1;
    detroitvr::HeadsetInfo names{};
    names.label(names.model,props.systemName);
    names.label(names.runtime,runtime.runtimeName);
    std::printf("OpenXR: %s | %s | %s | L %ux%u R %ux%u recommended\n",names.runtime.data(),
        names.model.data(),binding,views[0].recommendedImageRectWidth,views[0].recommendedImageRectHeight,
        views[1].recommendedImageRectWidth,views[1].recommendedImageRectHeight);
    std::array<char,128> gpu{};
    names.label(gpu,device.deviceName);
    std::printf("OpenXR GPU: %s\n",gpu.data());
    detroitvr::mv::Support mv;
    if(const auto reason=detroitvr::mv::probe(adapter.instance,proc,adapter.physical,adapter.api_version,mv))
        std::printf("Multiview GPU: Not confirmed (%s). Regular Native available.\n",reason);
    else
        std::printf("Multiview GPU: Candidate (%u views, %u viewports). Game device checked at launch.\n",
                    mv.views,mv.viewports);
    std::printf("DVR_PROFILE=%s\n",id.c_str());
    return 0;
}
