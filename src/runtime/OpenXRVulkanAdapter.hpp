#pragma once

#include "runtime/OpenXRVulkan.hpp"

#include <openxr/openxr_platform.h>
#include <string>
#include <type_traits>
#include <utility>

namespace detroitvr::xr_vk {

// Probe and real renderer must select the same way. An enumerated headset
// alone doesn't imply the compositor can provide its Vulkan adapter yet.
struct Adapter {
    VkInstance instance{};
    VkPhysicalDevice physical{};
    uint32_t api_version{};
    PFN_vkDestroyInstance destroy{};
    std::string error;

    Adapter() = default;
    Adapter(const Adapter&)=delete;
    Adapter& operator=(const Adapter&)=delete;
    ~Adapter() { if(instance && destroy) destroy(instance,nullptr); }

    bool select(XrInstance xr,XrSystemId system,bool enable2,PFN_xrGetInstanceProcAddr xr_proc,
                PFN_vkGetInstanceProcAddr vk_proc) {
        auto fail=[&](std::string message) { error=std::move(message); return false; };
        if(!xr_proc || !vk_proc || instance) return fail("Invalid OpenXR/Vulkan initialization");
        auto resolve=[&](const char* name,auto& fn) {
            PFN_xrVoidFunction ptr{};
            if(XR_FAILED(xr_proc(xr,name,&ptr)) || !ptr) return fail(std::string("Missing ")+name);
            fn=reinterpret_cast<std::remove_reference_t<decltype(fn)>>(ptr);
            return true;
        };
        PFN_xrGetVulkanGraphicsRequirementsKHR requirements{};
        const char* query=enable2 ? "xrGetVulkanGraphicsRequirements2KHR" : "xrGetVulkanGraphicsRequirementsKHR";
        if(!resolve(query,requirements)) return false;
        XrGraphicsRequirementsVulkanKHR range{XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN_KHR};
        auto result=requirements(xr,system,&range);
        if(XR_FAILED(result)) return fail(std::string(query)+" failed: "+std::to_string(result));

        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.pApplicationName="DetroitVR OpenXR Bridge";
        app.applicationVersion=1;
        app.pEngineName="DetroitVR";
        app.engineVersion=1;
        uint32_t loader=VK_API_VERSION_1_0;
        auto version=reinterpret_cast<PFN_vkEnumerateInstanceVersion>(vk_proc(nullptr,"vkEnumerateInstanceVersion"));
        if(version && version(&loader)!=VK_SUCCESS) return fail("vkEnumerateInstanceVersion failed");
        app.apiVersion=instance_version(range.minApiVersionSupported,range.maxApiVersionSupported,loader);
        api_version=app.apiVersion;
        if(!app.apiVersion) return fail("OpenXR runtime and Vulkan loader have no compatible API version");
        VkInstanceCreateInfo vk_info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        vk_info.pApplicationInfo=&app;
        VkResult vk_result=VK_SUCCESS;
        VkInstance created{};
        if(enable2) {
            PFN_xrCreateVulkanInstanceKHR create{};
            if(!resolve("xrCreateVulkanInstanceKHR",create)) return false;
            XrVulkanInstanceCreateInfoKHR info{XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR};
            info.systemId=system;
            info.pfnGetInstanceProcAddr=vk_proc;
            info.vulkanCreateInfo=&vk_info;
            result=create(xr,&info,&created,&vk_result);
            if(XR_FAILED(result)) return fail("xrCreateVulkanInstanceKHR failed: "+std::to_string(result));
        } else {
            PFN_xrGetVulkanInstanceExtensionsKHR list{};
            if(!resolve("xrGetVulkanInstanceExtensionsKHR",list)) return false;
            auto create=reinterpret_cast<PFN_vkCreateInstance>(vk_proc(nullptr,"vkCreateInstance"));
            ExtensionList extensions;
            if(!create || !extensions.read([&](uint32_t n,uint32_t* count,char* data) {
                return list(xr,system,n,count,data);
            })) return fail("OpenXR legacy Vulkan instance extension query failed");
            extensions.apply(vk_info);
            vk_result=create(&vk_info,nullptr,&created);
        }
        if(vk_result!=VK_SUCCESS || !created) return fail("OpenXR vkCreateInstance failed: "+std::to_string(vk_result));
        instance=created;
        destroy=reinterpret_cast<PFN_vkDestroyInstance>(vk_proc(instance,"vkDestroyInstance"));
        if(!destroy) return fail("Missing vkDestroyInstance");

        if(enable2) {
            PFN_xrGetVulkanGraphicsDevice2KHR select_device{};
            if(!resolve("xrGetVulkanGraphicsDevice2KHR",select_device)) return false;
            XrVulkanGraphicsDeviceGetInfoKHR info{XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR};
            info.systemId=system;
            info.vulkanInstance=instance;
            result=select_device(xr,&info,&physical);
        } else {
            PFN_xrGetVulkanGraphicsDeviceKHR select_device{};
            if(!resolve("xrGetVulkanGraphicsDeviceKHR",select_device)) return false;
            result=select_device(xr,system,instance,&physical);
        }
        if(XR_FAILED(result) || !physical)
            return fail(std::string(enable2 ? "xrGetVulkanGraphicsDevice2KHR" : "xrGetVulkanGraphicsDeviceKHR")+
                " failed: "+std::to_string(result)+". Wait for the headset and compositor to be ready, then retry.");
        return true;
    }
};
} // namespace detroitvr::xr_vk
