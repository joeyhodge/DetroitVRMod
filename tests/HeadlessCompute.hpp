#pragma once

#include <vulkan/vulkan.h>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace detroitvr::test_gpu {
inline void require(bool value, const char* why) { if (!value) throw std::runtime_error(why); }
inline void check(VkResult result, const char* why) {
    if (result != VK_SUCCESS) throw std::runtime_error(std::string(why) + ": " + std::to_string(result));
}
template<class T> std::vector<T> read(std::ifstream& stream, size_t count) {
    std::vector<T> out(count);
    require(bool(stream.read(reinterpret_cast<char*>(out.data()), std::streamsize(count * sizeof(T)))), "truncated fixture");
    return out;
}
struct Context {
    VkInstance instance{}; VkDebugUtilsMessengerEXT debug{}; VkPhysicalDevice physical{};
    VkDevice device{}; VkQueue queue{}; uint32_t family{}, subgroup{};
    VkPhysicalDeviceMemoryProperties memory{};
    std::atomic_uint errors{};
    bool validation{}, synchronization{};
};
inline VKAPI_ATTR VkBool32 VKAPI_CALL message(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* data, void* user) {
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) ++static_cast<Context*>(user)->errors;
    std::cerr << "validation: " << data->pMessage << '\n';
    return VK_FALSE;
}
inline bool extension(const char* wanted, const char* layer = nullptr) {
    uint32_t count{};
    if (vkEnumerateInstanceExtensionProperties(layer, &count, nullptr) != VK_SUCCESS) return false;
    std::vector<VkExtensionProperties> all(count);
    check(vkEnumerateInstanceExtensionProperties(layer, &count, all.data()), "instance extensions");
    return std::any_of(all.begin(), all.end(), [&](const auto& p) { return std::string(p.extensionName) == wanted; });
}
// Only the captured Detroit vertex reader needs a graphics queue, a runtime
// array of storage buffers and the KHR ballot instruction at vertex stage.
inline void initialize(Context& c, bool vertex_reader=false) {
    uint32_t count{}; check(vkEnumerateInstanceLayerProperties(&count, nullptr), "layer count");
    std::vector<VkLayerProperties> layers(count);
    check(vkEnumerateInstanceLayerProperties(&count, layers.data()), "layers");
    const char* validation = "VK_LAYER_KHRONOS_validation";
    c.validation = std::any_of(layers.begin(), layers.end(), [&](const auto& p) { return std::string(p.layerName) == validation; });
    std::vector<const char*> extensions;
    const bool debug = extension(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    if (debug) extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    c.synchronization = c.validation && extension(VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME, validation);
    if (c.synchronization) extensions.push_back(VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME);
    const VkValidationFeatureEnableEXT sync = VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT;
    VkValidationFeaturesEXT features{VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT};
    features.enabledValidationFeatureCount = 1; features.pEnabledValidationFeatures = &sync;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO}; app.pApplicationName = "PrivateTemporalResetHeadless";
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; info.pApplicationInfo = &app;
    info.enabledLayerCount = c.validation ? 1u : 0u; info.ppEnabledLayerNames = &validation;
    info.enabledExtensionCount = uint32_t(extensions.size()); info.ppEnabledExtensionNames = extensions.data();
    info.pNext = c.synchronization ? &features : nullptr;
    check(vkCreateInstance(&info, nullptr, &c.instance), "instance");
    if (debug) {
        VkDebugUtilsMessengerCreateInfoEXT di{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
        di.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
        di.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
            VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        di.pfnUserCallback = message; di.pUserData = &c;
        const auto create = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(c.instance, "vkCreateDebugUtilsMessengerEXT"));
        require(create != nullptr, "debug messenger function"); check(create(c.instance, &di, nullptr, &c.debug), "debug messenger");
    }
    check(vkEnumeratePhysicalDevices(c.instance, &count, nullptr), "device count");
    std::vector<VkPhysicalDevice> devices(count); check(vkEnumeratePhysicalDevices(c.instance, &count, devices.data()), "devices");
    const char* reader_extensions[]{VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME,VK_EXT_SHADER_SUBGROUP_BALLOT_EXTENSION_NAME,
        VK_EXT_SHADER_VIEWPORT_INDEX_LAYER_EXTENSION_NAME};
    VkPhysicalDeviceShaderDrawParametersFeatures draw{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES};
    VkPhysicalDeviceDescriptorIndexingFeatures indexing{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES};
    VkPhysicalDeviceMultiviewFeatures multi{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES};
    draw.pNext=&multi;multi.pNext=&indexing;
    for (auto physical : devices) {
        VkPhysicalDeviceSubgroupProperties sg{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
        VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2}; props.pNext = &sg;
        vkGetPhysicalDeviceProperties2(physical, &props);
        VkPhysicalDeviceFeatures supported{}; vkGetPhysicalDeviceFeatures(physical, &supported);
        // Subgroup properties are reported only; shared contours require no
        // subgroup feature, subgroup size or lane-to-pixel assignment.
        if (props.properties.apiVersion < VK_API_VERSION_1_1 || !supported.shaderStorageImageExtendedFormats ||
            props.properties.limits.maxComputeSharedMemorySize < 64 * sizeof(uint32_t)) continue;
        if(vertex_reader) {
            check(vkEnumerateDeviceExtensionProperties(physical,nullptr,&count,nullptr),"device extensions");
            std::vector<VkExtensionProperties> exts(count);
            check(vkEnumerateDeviceExtensionProperties(physical,nullptr,&count,exts.data()),"device extensions");
            if(!std::ranges::all_of(reader_extensions,[&](const char* name){
                return std::ranges::any_of(exts,[&](const auto& x){return std::string(x.extensionName)==name;});
            })) continue;
            VkPhysicalDeviceFeatures2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
            query.pNext=&draw;
            vkGetPhysicalDeviceFeatures2(physical,&query);
            if(!indexing.runtimeDescriptorArray || !draw.shaderDrawParameters || !multi.multiview ||
               !supported.multiDrawIndirect || props.properties.limits.maxDrawIndirectCount<32 ||
               !supported.shaderClipDistance || !supported.shaderStorageBufferArrayDynamicIndexing || !supported.geometryShader ||
               !(sg.supportedStages & VK_SHADER_STAGE_VERTEX_BIT) ||
               !(sg.supportedOperations & VK_SUBGROUP_FEATURE_BALLOT_BIT)) continue;
        }
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
        std::vector<VkQueueFamilyProperties> queues(count); vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, queues.data());
        for (uint32_t n{}; n < count; ++n) if (queues[n].queueCount && (queues[n].queueFlags & VK_QUEUE_COMPUTE_BIT) &&
            (!vertex_reader || (queues[n].queueFlags & VK_QUEUE_GRAPHICS_BIT))) {
            c.physical = physical; c.family = n; c.subgroup = sg.subgroupSize;
            std::cout << "device=" << props.properties.deviceName << " subgroup=" << c.subgroup
                << " validation=" << c.validation << " synchronization_validation=" << c.synchronization << '\n';
            break;
        }
        if (c.physical) break;
    }
    require(c.physical != VK_NULL_HANDLE, vertex_reader ? "no compatible graphics/compute queue for Detroit VS 241" :
        "no device supports reset storage formats and 256-byte workgroup storage");
    const float priority = 1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}; qi.queueFamilyIndex = c.family;
    qi.queueCount = 1; qi.pQueuePriorities = &priority;
    VkPhysicalDeviceFeatures enabled{}; enabled.shaderStorageImageExtendedFormats = VK_TRUE;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO}; di.queueCreateInfoCount = 1;
    di.pQueueCreateInfos = &qi; di.pEnabledFeatures = &enabled;
    if(vertex_reader) {
        enabled.geometryShader=VK_TRUE; // Layer input to the test fragment program
        enabled.multiDrawIndirect=VK_TRUE;
        enabled.shaderClipDistance=enabled.shaderStorageBufferArrayDynamicIndexing=VK_TRUE;
        multi.multiviewTessellationShader=multi.multiviewGeometryShader=VK_FALSE;
        indexing={VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES};
        indexing.runtimeDescriptorArray=VK_TRUE;
        di.pNext=&draw;
        di.enabledExtensionCount=uint32_t(std::size(reader_extensions));
        di.ppEnabledExtensionNames=reader_extensions;
    }
    check(vkCreateDevice(c.physical, &di, nullptr, &c.device), "device");
    vkGetDeviceQueue(c.device, c.family, 0, &c.queue); vkGetPhysicalDeviceMemoryProperties(c.physical, &c.memory);
}
inline uint32_t memory_type(Context& c, uint32_t bits, VkMemoryPropertyFlags need, VkMemoryPropertyFlags prefer) {
    uint32_t fallback = UINT32_MAX;
    for (uint32_t n{}; n < c.memory.memoryTypeCount; ++n) if ((bits & (1u << n)) &&
        (c.memory.memoryTypes[n].propertyFlags & need) == need) {
        if ((c.memory.memoryTypes[n].propertyFlags & prefer) == prefer) return n;
        fallback = n;
    }
    require(fallback != UINT32_MAX, "memory type"); return fallback;
}
struct Buffer { VkBuffer handle{}; VkDeviceMemory memory{}; void* mapped{}; bool coherent{}; };
inline Buffer buffer(Context& c, VkDeviceSize bytes, VkBufferUsageFlags usage) {
    Buffer b; VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; bi.size = bytes; bi.usage = usage;
    check(vkCreateBuffer(c.device, &bi, nullptr, &b.handle), "buffer");
    VkMemoryRequirements req{}; vkGetBufferMemoryRequirements(c.device, b.handle, &req);
    const auto type = memory_type(c, req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    b.coherent = (c.memory.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ai.allocationSize = req.size; ai.memoryTypeIndex = type;
    check(vkAllocateMemory(c.device, &ai, nullptr, &b.memory), "buffer memory");
    check(vkBindBufferMemory(c.device, b.handle, b.memory, 0), "bind buffer");
    check(vkMapMemory(c.device, b.memory, 0, VK_WHOLE_SIZE, 0, &b.mapped), "map buffer"); return b;
}
inline void host_visibility(Context& c, const Buffer& b, bool invalidate) {
    if (b.coherent) return;
    VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE}; range.memory = b.memory; range.size = VK_WHOLE_SIZE;
    check(invalidate ? vkInvalidateMappedMemoryRanges(c.device, 1, &range) : vkFlushMappedMemoryRanges(c.device, 1, &range), "host visibility");
}
inline void destroy(Context& c, Buffer& b) {
    vkUnmapMemory(c.device, b.memory); vkDestroyBuffer(c.device, b.handle, nullptr); vkFreeMemory(c.device, b.memory, nullptr);
}
struct Image { VkImage handle{}; VkImageView view{}; VkDeviceMemory memory{}; VkImageAspectFlags aspect{}, barrier_aspect{};
    uint32_t width{}, height{}; };
inline Image image(Context& c, uint32_t width, uint32_t height, VkFormat physical, VkFormat sampled, bool output,
                   uint32_t attachment_layers=0) {
    Image out; out.width = width; out.height = height;
    const bool stencil=physical==VK_FORMAT_D32_SFLOAT_S8_UINT;
    const bool depth=stencil || physical==VK_FORMAT_D32_SFLOAT;
    out.aspect=depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    out.barrier_aspect=stencil ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : out.aspect;
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO}; ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = physical; ii.extent = {width, height, 1}; ii.mipLevels = ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT; ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | (output ? VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT : VK_IMAGE_USAGE_SAMPLED_BIT);
    ii.arrayLayers=attachment_layers ? attachment_layers : 1;
    if(attachment_layers) ii.usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
        (depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    ii.flags = physical != sampled ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0;
    VkImageFormatProperties properties{};
    check(vkGetPhysicalDeviceImageFormatProperties(c.physical, physical, ii.imageType, ii.tiling, ii.usage, ii.flags, &properties), "image format");
    VkFormatProperties sampled_properties{}; vkGetPhysicalDeviceFormatProperties(c.physical, sampled, &sampled_properties);
    const auto required=attachment_layers ? (depth ? VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)
        : (output ? VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT : VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT);
    require((sampled_properties.optimalTilingFeatures & required)!=0,"view format features");
    check(vkCreateImage(c.device, &ii, nullptr, &out.handle), "image");
    VkMemoryRequirements req{}; vkGetImageMemoryRequirements(c.device, out.handle, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ai.allocationSize = req.size;
    ai.memoryTypeIndex = memory_type(c, req.memoryTypeBits, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    check(vkAllocateMemory(c.device, &ai, nullptr, &out.memory), "image memory");
    check(vkBindImageMemory(c.device, out.handle, out.memory, 0), "bind image");
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO}; vi.image = out.handle;
    vi.viewType = ii.arrayLayers>1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    vi.format = sampled; vi.subresourceRange = {out.aspect, 0, 1, 0, ii.arrayLayers};
    check(vkCreateImageView(c.device, &vi, nullptr, &out.view), "view"); return out;
}
inline void destroy(Context& c, Image& i) {
    vkDestroyImageView(c.device, i.view, nullptr); vkDestroyImage(c.device, i.handle, nullptr); vkFreeMemory(c.device, i.memory, nullptr);
}
inline VkImageMemoryBarrier barrier(const Image& i, VkImageLayout from, VkImageLayout to, VkAccessFlags src, VkAccessFlags dst) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}; b.image = i.handle;
    b.oldLayout = from; b.newLayout = to; b.srcAccessMask = src; b.dstAccessMask = dst;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.subresourceRange = {i.barrier_aspect, 0, 1, 0, 1}; return b;
}
inline VkBufferImageCopy region(const Image& i, VkDeviceSize offset) {
    VkBufferImageCopy r{}; r.bufferOffset = offset; r.imageSubresource = {i.aspect, 0, 0, 1};
    r.imageExtent = {i.width, i.height, 1}; return r;
}
} // namespace detroitvr::test_gpu
