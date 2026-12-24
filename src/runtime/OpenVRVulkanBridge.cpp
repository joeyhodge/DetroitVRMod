#include "runtime/OpenVRVulkanBridge.hpp"

#include "common/Log.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <iomanip>
#include <iterator>
#include <sstream>

namespace detroitvr {
namespace {

std::vector<std::string> parse_extension_list(const std::string& extensions) {
    std::vector<std::string> result;
    std::istringstream stream{extensions};
    for (std::string extension; stream >> extension;) {
        result.push_back(std::move(extension));
    }
    return result;
}

std::vector<std::string> get_device_extensions(vr::IVRCompositor* compositor, VkPhysicalDevice physical_device) {
    if (compositor == nullptr || physical_device == VK_NULL_HANDLE) {
        return {};
    }
    const auto count = compositor->GetVulkanDeviceExtensionsRequired(
        reinterpret_cast<VkPhysicalDevice_T*>(physical_device), nullptr, 0);
    if (count == 0) {
        return {};
    }
    std::string extensions(count, '\0');
    compositor->GetVulkanDeviceExtensionsRequired(
        reinterpret_cast<VkPhysicalDevice_T*>(physical_device), extensions.data(), static_cast<uint32_t>(extensions.size()));
    return parse_extension_list(extensions);
}

std::vector<VkExtensionProperties> enumerate_device_extensions(
    PFN_vkGetInstanceProcAddr get_instance_proc_addr,
    VkInstance instance,
    VkPhysicalDevice physical_device) {
    const auto enumerate = get_instance_proc_addr != nullptr
        ? reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
            get_instance_proc_addr(instance, "vkEnumerateDeviceExtensionProperties"))
        : nullptr;
    if (enumerate == nullptr || physical_device == VK_NULL_HANDLE) {
        return {};
    }
    uint32_t count{};
    if (enumerate(physical_device, nullptr, &count, nullptr) != VK_SUCCESS || count == 0) {
        return {};
    }
    std::vector<VkExtensionProperties> extensions(count);
    if (enumerate(physical_device, nullptr, &count, extensions.data()) != VK_SUCCESS) {
        return {};
    }
    extensions.resize(count);
    return extensions;
}

std::vector<VkExtensionProperties> enumerate_instance_extensions(PFN_vkGetInstanceProcAddr get_instance_proc_addr) {
    const auto enumerate = get_instance_proc_addr != nullptr
        ? reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(
            get_instance_proc_addr(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties"))
        : nullptr;
    if (enumerate == nullptr) {
        return {};
    }
    uint32_t count{};
    if (enumerate(nullptr, &count, nullptr) != VK_SUCCESS || count == 0) {
        return {};
    }
    std::vector<VkExtensionProperties> extensions(count);
    if (enumerate(nullptr, &count, extensions.data()) != VK_SUCCESS) {
        return {};
    }
    extensions.resize(count);
    return extensions;
}

bool append_supported_extension(
    std::vector<std::string>& requested,
    const std::vector<VkExtensionProperties>& available,
    const char* name) {
    const bool supported = std::any_of(available.begin(), available.end(), [name](const auto& extension) {
        return std::strcmp(extension.extensionName, name) == 0;
    });
    if (supported && std::find(requested.begin(), requested.end(), name) == requested.end()) {
        requested.emplace_back(name);
    }
    return supported;
}

template <typename Function>
Function instance_proc(PFN_vkGetInstanceProcAddr get_instance_proc_addr, VkInstance instance, const char* name) {
    return get_instance_proc_addr != nullptr
        ? reinterpret_cast<Function>(get_instance_proc_addr(instance, name))
        : nullptr;
}

template <typename Function>
Function device_proc(PFN_vkGetDeviceProcAddr get_device_proc_addr, VkDevice device, const char* name) {
    return get_device_proc_addr != nullptr
        ? reinterpret_cast<Function>(get_device_proc_addr(device, name))
        : nullptr;
}

void log_result(const char* operation, VkResult result) {
    std::ostringstream stream;
    stream << operation << " failed with VkResult=" << result;
    log::write(log::Level::Warning, stream.str());
}

const char* external_handle_type_name(VkExternalMemoryHandleTypeFlagBits handle_type) {
    switch (handle_type) {
    case VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT:
        return "OPAQUE_WIN32";
    case VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT:
        return "OPAQUE_WIN32_KMT";
    default:
        return "UNKNOWN";
    }
}

bool is_nt_handle_type(VkExternalMemoryHandleTypeFlagBits handle_type) {
    return handle_type == VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
}

std::string normalize_uuid(std::string value) {
    value.erase(std::remove_if(value.begin(), value.end(), [](unsigned char character) {
        return std::isxdigit(character) == 0;
    }), value.end());
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char character) {
        return static_cast<char>(std::tolower(character));
    });
    return value;
}

std::string physical_device_uuid(PFN_vkGetPhysicalDeviceProperties2 get_properties2, VkPhysicalDevice physical_device) {
    if (get_properties2 == nullptr || physical_device == VK_NULL_HANDLE) {
        return {};
    }
    VkPhysicalDeviceIDProperties id_properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    properties.pNext = &id_properties;
    get_properties2(physical_device, &properties);
    std::ostringstream output;
    output << std::hex << std::setfill('0');
    for (const auto byte : id_properties.deviceUUID) {
        output << std::setw(2) << static_cast<unsigned int>(byte);
    }
    return output.str();
}

uint32_t choose_memory_type(
    uint32_t memory_type_bits,
    const VkPhysicalDeviceMemoryProperties& memory_properties,
    bool prefer_device_local) {
    if (prefer_device_local) {
        for (uint32_t index = 0; index < memory_properties.memoryTypeCount; ++index) {
            if ((memory_type_bits & (1u << index)) != 0 &&
                (memory_properties.memoryTypes[index].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0) {
                return index;
            }
        }
    }
    for (uint32_t index = 0; index < memory_properties.memoryTypeCount; ++index) {
        if ((memory_type_bits & (1u << index)) != 0) {
            return index;
        }
    }
    return memory_properties.memoryTypeCount;
}

} // namespace

bool OpenVRVulkanBridge::load_vulkan_loader() {
    if (m_loader != nullptr) {
        return true;
    }
    m_loader = LoadLibraryW(L"vulkan-1.dll");
    if (m_loader == nullptr) {
        log::write(log::Level::Warning, "OpenVR Vulkan bridge could not load vulkan-1.dll");
        return false;
    }
    m_get_instance_proc_addr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(m_loader, "vkGetInstanceProcAddr"));
    m_create_instance = reinterpret_cast<PFN_vkCreateInstance>(GetProcAddress(m_loader, "vkCreateInstance"));
    if (m_get_instance_proc_addr == nullptr || m_create_instance == nullptr) {
        log::write(log::Level::Warning, "OpenVR Vulkan bridge found an incomplete Vulkan loader");
        FreeLibrary(m_loader);
        m_loader = nullptr;
        return false;
    }
    return true;
}

bool OpenVRVulkanBridge::initialize_device(
    vr::IVRSystem* system,
    vr::IVRCompositor* compositor,
    const std::vector<std::string>& instance_extensions,
    const std::string& expected_output_uuid) {
    if (m_device != VK_NULL_HANDLE) {
        return true;
    }
    if (system == nullptr || compositor == nullptr || !load_vulkan_loader()) {
        return false;
    }

    auto bridge_instance_extensions = instance_extensions;
    const auto available_instance_extensions = enumerate_instance_extensions(m_get_instance_proc_addr);
    append_supported_extension(
        bridge_instance_extensions, available_instance_extensions, VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
    append_supported_extension(
        bridge_instance_extensions, available_instance_extensions, VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME);
    std::vector<const char*> extension_names;
    extension_names.reserve(bridge_instance_extensions.size());
    for (const auto& extension : bridge_instance_extensions) {
        extension_names.push_back(extension.c_str());
    }
    VkApplicationInfo application_info{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application_info.pApplicationName = "DetroitVR OpenVR Bridge";
    application_info.applicationVersion = 1;
    application_info.pEngineName = "DetroitVR";
    application_info.engineVersion = 1;
    application_info.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo instance_info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    instance_info.pApplicationInfo = &application_info;
    instance_info.enabledExtensionCount = static_cast<uint32_t>(extension_names.size());
    instance_info.ppEnabledExtensionNames = extension_names.data();
    const auto instance_result = m_create_instance(&instance_info, nullptr, &m_instance);
    if (instance_result != VK_SUCCESS) {
        log_result("OpenVR Vulkan bridge vkCreateInstance", instance_result);
        m_instance = VK_NULL_HANDLE;
        return false;
    }

    m_destroy_instance = instance_proc<PFN_vkDestroyInstance>(m_get_instance_proc_addr, m_instance, "vkDestroyInstance");
    m_enumerate_physical_devices = instance_proc<PFN_vkEnumeratePhysicalDevices>(m_get_instance_proc_addr, m_instance, "vkEnumeratePhysicalDevices");
    m_get_queue_family_properties = instance_proc<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(m_get_instance_proc_addr, m_instance, "vkGetPhysicalDeviceQueueFamilyProperties");
    m_get_memory_properties = instance_proc<PFN_vkGetPhysicalDeviceMemoryProperties>(m_get_instance_proc_addr, m_instance, "vkGetPhysicalDeviceMemoryProperties");
    m_get_properties2 = instance_proc<PFN_vkGetPhysicalDeviceProperties2>(m_get_instance_proc_addr, m_instance, "vkGetPhysicalDeviceProperties2");
    m_get_image_format_properties2 = instance_proc<PFN_vkGetPhysicalDeviceImageFormatProperties2>(
        m_get_instance_proc_addr, m_instance, "vkGetPhysicalDeviceImageFormatProperties2");
    m_create_device = instance_proc<PFN_vkCreateDevice>(m_get_instance_proc_addr, m_instance, "vkCreateDevice");
    m_get_device_proc_addr = instance_proc<PFN_vkGetDeviceProcAddr>(m_get_instance_proc_addr, m_instance, "vkGetDeviceProcAddr");
    if (m_destroy_instance == nullptr || m_enumerate_physical_devices == nullptr || m_get_queue_family_properties == nullptr ||
        m_get_memory_properties == nullptr || m_get_image_format_properties2 == nullptr || m_create_device == nullptr ||
        m_get_device_proc_addr == nullptr) {
        log::write(log::Level::Warning, "OpenVR Vulkan bridge could not resolve required instance functions");
        destroy_device();
        return false;
    }

    uint32_t device_count{};
    if (const auto enumerate_result = m_enumerate_physical_devices(m_instance, &device_count, nullptr); enumerate_result != VK_SUCCESS || device_count == 0) {
        log_result("OpenVR Vulkan bridge vkEnumeratePhysicalDevices", enumerate_result);
        destroy_device();
        return false;
    }
    std::vector<VkPhysicalDevice> devices(device_count);
    if (const auto enumerate_result = m_enumerate_physical_devices(m_instance, &device_count, devices.data());
        enumerate_result != VK_SUCCESS && enumerate_result != VK_INCOMPLETE) {
        log_result("OpenVR Vulkan bridge vkEnumeratePhysicalDevices", enumerate_result);
        destroy_device();
        return false;
    }
    uint64_t output_device{};
    system->GetOutputDevice(&output_device, vr::TextureType_Vulkan, reinterpret_cast<VkInstance_T*>(m_instance));
    const auto reported_output_device = reinterpret_cast<VkPhysicalDevice>(output_device);
    const auto end = devices.begin() + device_count;
    const auto output_in_bridge_instance = std::find(devices.begin(), end, reported_output_device);
    if (output_in_bridge_instance != end) {
        m_physical_device = *output_in_bridge_instance;
        log::write(log::Level::Info, "SteamVR returned a Vulkan output-device handle owned by the bridge instance");
    } else {
        const auto expected_uuid = normalize_uuid(expected_output_uuid);
        if (expected_uuid.empty() || m_get_properties2 == nullptr) {
            log::write(log::Level::Warning, "SteamVR output handle belongs to another VkInstance and no cached UUID mapping is available");
            destroy_device();
            return false;
        }
        const auto selected = std::find_if(devices.begin(), end, [&](VkPhysicalDevice device) {
            return physical_device_uuid(m_get_properties2, device) == expected_uuid;
        });
        if (selected == end) {
            log::write(log::Level::Warning, "SteamVR output handle could not be mapped to the bridge VkInstance by GPU UUID");
            destroy_device();
            return false;
        }
        m_physical_device = *selected;
        log::write(log::Level::Info, "SteamVR output GPU was mapped to the bridge VkInstance by the cached GPU UUID");
    }
    if (m_physical_device == VK_NULL_HANDLE) {
        log::write(log::Level::Warning, "SteamVR did not provide a usable bridge Vulkan physical device");
        destroy_device();
        return false;
    }

    uint32_t family_count{};
    m_get_queue_family_properties(m_physical_device, &family_count, nullptr);
    if (family_count == 0) {
        log::write(log::Level::Warning, "SteamVR bridge physical device exposed no queue families");
        destroy_device();
        return false;
    }
    std::vector<VkQueueFamilyProperties> families(family_count);
    m_get_queue_family_properties(m_physical_device, &family_count, families.data());
    const auto family = std::find_if(families.begin(), families.end(), [](const auto& properties) {
        return (properties.queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0;
    });
    if (family == families.end()) {
        log::write(log::Level::Warning, "SteamVR bridge physical device exposed no graphics queue");
        destroy_device();
        return false;
    }
    m_queue_family = static_cast<uint32_t>(std::distance(families.begin(), family));

    auto device_extensions = get_device_extensions(compositor, m_physical_device);
    const auto available_device_extensions = enumerate_device_extensions(
        m_get_instance_proc_addr, m_instance, m_physical_device);
    const bool external_memory = append_supported_extension(
        device_extensions, available_device_extensions, VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME);
    const bool external_memory_win32 = append_supported_extension(
        device_extensions, available_device_extensions, VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME);
    if (!external_memory || !external_memory_win32) {
        log::write(
            log::Level::Warning,
            "OpenVR bridge Vulkan device does not expose the optional external-memory extensions required for scene copying");
    }
    std::vector<const char*> device_extension_names;
    device_extension_names.reserve(device_extensions.size());
    for (const auto& extension : device_extensions) {
        device_extension_names.push_back(extension.c_str());
    }
    constexpr float queue_priority = 1.0F;
    VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_info.queueFamilyIndex = m_queue_family;
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &queue_priority;
    VkDeviceCreateInfo device_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
    device_info.enabledExtensionCount = static_cast<uint32_t>(device_extension_names.size());
    device_info.ppEnabledExtensionNames = device_extension_names.data();
    const auto device_result = m_create_device(m_physical_device, &device_info, nullptr, &m_device);
    if (device_result != VK_SUCCESS) {
        log_result("OpenVR Vulkan bridge vkCreateDevice", device_result);
        m_device = VK_NULL_HANDLE;
        destroy_device();
        return false;
    }

    m_destroy_device = device_proc<PFN_vkDestroyDevice>(m_get_device_proc_addr, m_device, "vkDestroyDevice");
    m_get_device_queue = device_proc<PFN_vkGetDeviceQueue>(m_get_device_proc_addr, m_device, "vkGetDeviceQueue");
    m_create_image = device_proc<PFN_vkCreateImage>(m_get_device_proc_addr, m_device, "vkCreateImage");
    m_destroy_image = device_proc<PFN_vkDestroyImage>(m_get_device_proc_addr, m_device, "vkDestroyImage");
    m_get_image_memory_requirements = device_proc<PFN_vkGetImageMemoryRequirements>(m_get_device_proc_addr, m_device, "vkGetImageMemoryRequirements");
    m_allocate_memory = device_proc<PFN_vkAllocateMemory>(m_get_device_proc_addr, m_device, "vkAllocateMemory");
    m_free_memory = device_proc<PFN_vkFreeMemory>(m_get_device_proc_addr, m_device, "vkFreeMemory");
    m_bind_image_memory = device_proc<PFN_vkBindImageMemory>(m_get_device_proc_addr, m_device, "vkBindImageMemory");
    m_create_command_pool = device_proc<PFN_vkCreateCommandPool>(m_get_device_proc_addr, m_device, "vkCreateCommandPool");
    m_destroy_command_pool = device_proc<PFN_vkDestroyCommandPool>(m_get_device_proc_addr, m_device, "vkDestroyCommandPool");
    m_allocate_command_buffers = device_proc<PFN_vkAllocateCommandBuffers>(m_get_device_proc_addr, m_device, "vkAllocateCommandBuffers");
    m_begin_command_buffer = device_proc<PFN_vkBeginCommandBuffer>(m_get_device_proc_addr, m_device, "vkBeginCommandBuffer");
    m_end_command_buffer = device_proc<PFN_vkEndCommandBuffer>(m_get_device_proc_addr, m_device, "vkEndCommandBuffer");
    m_cmd_pipeline_barrier = device_proc<PFN_vkCmdPipelineBarrier>(m_get_device_proc_addr, m_device, "vkCmdPipelineBarrier");
    m_cmd_clear_color_image = device_proc<PFN_vkCmdClearColorImage>(m_get_device_proc_addr, m_device, "vkCmdClearColorImage");
    m_queue_submit = device_proc<PFN_vkQueueSubmit>(m_get_device_proc_addr, m_device, "vkQueueSubmit");
    m_queue_wait_idle = device_proc<PFN_vkQueueWaitIdle>(m_get_device_proc_addr, m_device, "vkQueueWaitIdle");
    m_device_wait_idle = device_proc<PFN_vkDeviceWaitIdle>(m_get_device_proc_addr, m_device, "vkDeviceWaitIdle");
    m_get_memory_win32_handle = device_proc<PFN_vkGetMemoryWin32HandleKHR>(m_get_device_proc_addr, m_device, "vkGetMemoryWin32HandleKHR");
    m_get_memory_win32_handle_properties = device_proc<PFN_vkGetMemoryWin32HandlePropertiesKHR>(
        m_get_device_proc_addr, m_device, "vkGetMemoryWin32HandlePropertiesKHR");
    if (m_destroy_device == nullptr || m_get_device_queue == nullptr || m_create_image == nullptr || m_destroy_image == nullptr ||
        m_get_image_memory_requirements == nullptr || m_allocate_memory == nullptr || m_free_memory == nullptr ||
        m_bind_image_memory == nullptr || m_create_command_pool == nullptr || m_destroy_command_pool == nullptr ||
        m_allocate_command_buffers == nullptr || m_begin_command_buffer == nullptr || m_end_command_buffer == nullptr ||
        m_cmd_pipeline_barrier == nullptr || m_cmd_clear_color_image == nullptr || m_queue_submit == nullptr ||
        m_queue_wait_idle == nullptr || m_device_wait_idle == nullptr || m_get_memory_win32_handle == nullptr ||
        m_get_memory_win32_handle_properties == nullptr) {
        log::write(log::Level::Warning, "OpenVR Vulkan bridge could not resolve required device functions");
        destroy_device();
        return false;
    }
    m_get_device_queue(m_device, m_queue_family, 0, &m_queue);
    if (m_queue == VK_NULL_HANDLE) {
        log::write(log::Level::Warning, "OpenVR Vulkan bridge did not receive its graphics queue");
        destroy_device();
        return false;
    }

    log::write(log::Level::Info, "OpenVR Vulkan bridge created a SteamVR-selected Vulkan device");
    return true;
}

bool OpenVRVulkanBridge::create_smoke_image(VkExtent2D extent, VkFormat format) {
    if (extent.width == 0 || extent.height == 0 || format == VK_FORMAT_UNDEFINED) {
        return false;
    }
    if (m_image != VK_NULL_HANDLE && m_extent.width == extent.width && m_extent.height == extent.height && m_format == format) {
        return true;
    }
    destroy_smoke_image();

    VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = format;
    image_info.extent = VkExtent3D{extent.width, extent.height, 1};
    image_info.mipLevels = 1;
    image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
    image_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkExternalMemoryImageCreateInfo external_image_info{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
    external_image_info.handleTypes = m_external_handle_type;
    image_info.pNext = &external_image_info;
    if (const auto result = m_create_image(m_device, &image_info, nullptr, &m_image); result != VK_SUCCESS) {
        log_result("OpenVR Vulkan bridge vkCreateImage", result);
        m_image = VK_NULL_HANDLE;
        return false;
    }

    VkMemoryRequirements requirements{};
    m_get_image_memory_requirements(m_device, m_image, &requirements);
    VkPhysicalDeviceMemoryProperties memory_properties{};
    m_get_memory_properties(m_physical_device, &memory_properties);
    uint32_t memory_type = memory_properties.memoryTypeCount;
    for (uint32_t index = 0; index < memory_properties.memoryTypeCount; ++index) {
        const bool compatible = (requirements.memoryTypeBits & (1u << index)) != 0;
        const bool device_local = (memory_properties.memoryTypes[index].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0;
        if (compatible && device_local) {
            memory_type = index;
            break;
        }
    }
    if (memory_type == memory_properties.memoryTypeCount) {
        for (uint32_t index = 0; index < memory_properties.memoryTypeCount; ++index) {
            if ((requirements.memoryTypeBits & (1u << index)) != 0) {
                memory_type = index;
                break;
            }
        }
    }
    if (memory_type == memory_properties.memoryTypeCount) {
        log::write(log::Level::Warning, "OpenVR Vulkan bridge found no compatible smoke-image memory type");
        destroy_smoke_image();
        return false;
    }
    VkMemoryAllocateInfo allocation_info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocation_info.allocationSize = requirements.size;
    allocation_info.memoryTypeIndex = memory_type;
    VkMemoryDedicatedAllocateInfo dedicated_info{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
    dedicated_info.image = m_image;
    VkExportMemoryAllocateInfo export_info{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO};
    export_info.handleTypes = m_external_handle_type;
    // The Win32 export metadata is only legal for an NT handle. KMT handles
    // are process-global share values and are not CloseHandle-compatible.
    VkExportMemoryWin32HandleInfoKHR win32_export_info{VK_STRUCTURE_TYPE_EXPORT_MEMORY_WIN32_HANDLE_INFO_KHR};
    if (is_nt_handle_type(m_external_handle_type)) {
        win32_export_info.pNext = &dedicated_info;
        win32_export_info.dwAccess = GENERIC_ALL;
        export_info.pNext = &win32_export_info;
    } else {
        export_info.pNext = &dedicated_info;
    }
    allocation_info.pNext = &export_info;
    if (const auto result = m_allocate_memory(m_device, &allocation_info, nullptr, &m_memory); result != VK_SUCCESS) {
        log_result("OpenVR Vulkan bridge vkAllocateMemory", result);
        m_memory = VK_NULL_HANDLE;
        destroy_smoke_image();
        return false;
    }
    if (const auto result = m_bind_image_memory(m_device, m_image, m_memory, 0); result != VK_SUCCESS) {
        log_result("OpenVR Vulkan bridge vkBindImageMemory", result);
        destroy_smoke_image();
        return false;
    }

    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    pool_info.queueFamilyIndex = m_queue_family;
    if (const auto result = m_create_command_pool(m_device, &pool_info, nullptr, &m_command_pool); result != VK_SUCCESS) {
        log_result("OpenVR Vulkan bridge vkCreateCommandPool", result);
        destroy_smoke_image();
        return false;
    }
    VkCommandBufferAllocateInfo command_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    command_info.commandPool = m_command_pool;
    command_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    command_info.commandBufferCount = 1;
    if (const auto result = m_allocate_command_buffers(m_device, &command_info, &m_command_buffer); result != VK_SUCCESS) {
        log_result("OpenVR Vulkan bridge vkAllocateCommandBuffers", result);
        destroy_smoke_image();
        return false;
    }

    VkCommandBufferBeginInfo begin_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (const auto result = m_begin_command_buffer(m_command_buffer, &begin_info); result != VK_SUCCESS) {
        log_result("OpenVR Vulkan bridge vkBeginCommandBuffer", result);
        destroy_smoke_image();
        return false;
    }
    VkImageSubresourceRange range{};
    range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    range.baseMipLevel = 0;
    range.levelCount = 1;
    range.baseArrayLayer = 0;
    range.layerCount = 1;
    VkImageMemoryBarrier begin_barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    begin_barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    begin_barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    begin_barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    begin_barrier.image = m_image;
    begin_barrier.subresourceRange = range;
    m_cmd_pipeline_barrier(
        m_command_buffer,
        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        0,
        0,
        nullptr,
        0,
        nullptr,
        1,
        &begin_barrier);
    VkClearColorValue color{};
    color.float32[0] = 0.02F;
    color.float32[1] = 0.35F;
    color.float32[2] = 0.95F;
    color.float32[3] = 1.0F;
    m_cmd_clear_color_image(m_command_buffer, m_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &range);
    VkImageMemoryBarrier end_barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    end_barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    end_barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    end_barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    end_barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    end_barrier.srcQueueFamilyIndex = m_queue_family;
    end_barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
    end_barrier.image = m_image;
    end_barrier.subresourceRange = range;
    m_cmd_pipeline_barrier(
        m_command_buffer,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        0,
        0,
        nullptr,
        0,
        nullptr,
        1,
        &end_barrier);
    if (const auto result = m_end_command_buffer(m_command_buffer); result != VK_SUCCESS) {
        log_result("OpenVR Vulkan bridge vkEndCommandBuffer", result);
        destroy_smoke_image();
        return false;
    }
    VkSubmitInfo submit_info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit_info.commandBufferCount = 1;
    submit_info.pCommandBuffers = &m_command_buffer;
    if (const auto result = m_queue_submit(m_queue, 1, &submit_info, VK_NULL_HANDLE); result != VK_SUCCESS) {
        log_result("OpenVR Vulkan bridge vkQueueSubmit", result);
        destroy_smoke_image();
        return false;
    }
    if (const auto result = m_queue_wait_idle(m_queue); result != VK_SUCCESS) {
        log_result("OpenVR Vulkan bridge vkQueueWaitIdle", result);
        destroy_smoke_image();
        return false;
    }

    m_extent = extent;
    m_format = format;
    log::write(log::Level::Info, "OpenVR Vulkan bridge created its solid-blue owned-image smoke test");
    return true;
}

bool OpenVRVulkanBridge::ensure_smoke_image(
    vr::IVRSystem* system,
    vr::IVRCompositor* compositor,
    const std::vector<std::string>& instance_extensions,
    const std::string& expected_output_uuid,
    VkExtent2D extent,
    VkFormat format) {
    return initialize_device(system, compositor, instance_extensions, expected_output_uuid) && create_smoke_image(extent, format);
}

bool OpenVRVulkanBridge::check_external_image_support(
    VkFormat format,
    VkExternalMemoryHandleTypeFlagBits handle_type) {
    if (m_external_support_checked && m_external_support_format == format &&
        m_external_support_handle_type == handle_type) {
        return m_external_support_available;
    }

    m_external_support_checked = true;
    m_external_support_available = false;
    m_external_support_format = format;
    m_external_support_handle_type = handle_type;
    if (m_get_image_format_properties2 == nullptr || m_physical_device == VK_NULL_HANDLE || format == VK_FORMAT_UNDEFINED) {
        log::write(log::Level::Warning, "OpenVR external scene-copy capability query is unavailable on this Vulkan device");
        return false;
    }

    VkPhysicalDeviceExternalImageFormatInfo external_info{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO};
    external_info.handleType = handle_type;
    VkPhysicalDeviceImageFormatInfo2 image_info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2};
    image_info.pNext = &external_info;
    image_info.format = format;
    image_info.type = VK_IMAGE_TYPE_2D;
    image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
    image_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    image_info.flags = 0;
    VkExternalImageFormatProperties external_properties{VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
    VkImageFormatProperties2 format_properties{VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2};
    format_properties.pNext = &external_properties;
    const auto result = m_get_image_format_properties2(m_physical_device, &image_info, &format_properties);
    if (result != VK_SUCCESS) {
        log_result("OpenVR Vulkan bridge external-image support query", result);
        return false;
    }

    const auto& memory_properties = external_properties.externalMemoryProperties;
    const bool exportable = (memory_properties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT) != 0;
    const bool importable = (memory_properties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT) != 0;
    const bool compatible = (memory_properties.compatibleHandleTypes & handle_type) != 0;
    m_external_support_available = exportable && importable && compatible;
    std::ostringstream stream;
    stream << "OpenVR external image support format=" << format
           << " handleType=" << external_handle_type_name(handle_type)
           << " exportable=" << (exportable ? "true" : "false")
           << " importable=" << (importable ? "true" : "false")
           << " compatible=" << (compatible ? "true" : "false");
    log::write(m_external_support_available ? log::Level::Info : log::Level::Warning, stream.str());
    return m_external_support_available;
}

void OpenVRVulkanBridge::close_external_handle(HANDLE handle) const {
    if (is_nt_handle_type(m_external_handle_type) && handle != nullptr && handle != INVALID_HANDLE_VALUE) {
        CloseHandle(handle);
    }
}

bool OpenVRVulkanBridge::validate_smoke_export_handle() const {
    if (m_device == VK_NULL_HANDLE || m_memory == VK_NULL_HANDLE || m_get_memory_win32_handle == nullptr ||
        m_get_memory_win32_handle_properties == nullptr) {
        return false;
    }

    VkMemoryGetWin32HandleInfoKHR handle_info{VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR};
    handle_info.memory = m_memory;
    handle_info.handleType = m_external_handle_type;
    HANDLE handle{};
    const auto export_result = m_get_memory_win32_handle(m_device, &handle_info, &handle);
    if (export_result != VK_SUCCESS || handle == nullptr || handle == INVALID_HANDLE_VALUE) {
        log_result("OpenVR Vulkan bridge self-check vkGetMemoryWin32HandleKHR", export_result);
        return false;
    }

    VkMemoryWin32HandlePropertiesKHR properties{VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR};
    const auto properties_result = m_get_memory_win32_handle_properties(
        m_device, m_external_handle_type, handle, &properties);
    if (properties_result != VK_SUCCESS) {
        log_result("OpenVR Vulkan bridge self-check vkGetMemoryWin32HandlePropertiesKHR", properties_result);
        close_external_handle(handle);
        return false;
    }

    std::ostringstream stream;
    stream << "OpenVR Vulkan bridge self-check passed handleType="
           << external_handle_type_name(m_external_handle_type)
           << " memoryTypeBits=0x" << std::hex << properties.memoryTypeBits;
    log::write(log::Level::Info, stream.str());
    close_external_handle(handle);
    return true;
}

bool OpenVRVulkanBridge::ensure_external_handle_type(VkExtent2D extent, VkFormat format) {
    constexpr std::array candidates{
        VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT,
        VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT,
    };

    for (const auto candidate : candidates) {
        if (!check_external_image_support(format, candidate)) {
            continue;
        }

        if (m_external_handle_type != candidate || m_image == VK_NULL_HANDLE || m_extent.width != extent.width ||
            m_extent.height != extent.height || m_format != format) {
            m_external_handle_type = candidate;
            destroy_smoke_image();
            if (!create_smoke_image(extent, format)) {
                continue;
            }
        }

        if (validate_smoke_export_handle()) {
            std::ostringstream stream;
            stream << "OpenVR scene-copy selected external handle type "
                   << external_handle_type_name(candidate);
            log::write(log::Level::Info, stream.str());
            return true;
        }
    }

    // Restore the known-good compositor smoke image even though it cannot be
    // exported. Scene delivery stays disabled rather than perturbing desktop
    // rendering or the already-proven OpenVR fallback.
    m_external_handle_type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
    destroy_smoke_image();
    if (!create_smoke_image(extent, format)) {
        log::write(log::Level::Warning, "OpenVR scene-copy could not restore its Vulkan smoke fallback");
    }
    log::write(log::Level::Warning, "OpenVR scene-copy found no self-validating external Win32 memory handle type");
    return false;
}

void OpenVRVulkanBridge::destroy_imported_scene() {
    if (m_device != VK_NULL_HANDLE && m_device_wait_idle != nullptr) {
        m_device_wait_idle(m_device);
    }
    if (m_imported_scene_image != VK_NULL_HANDLE && m_destroy_image != nullptr) {
        m_destroy_image(m_device, m_imported_scene_image, nullptr);
    }
    if (m_imported_scene_memory != VK_NULL_HANDLE && m_free_memory != nullptr) {
        m_free_memory(m_device, m_imported_scene_memory, nullptr);
    }
    m_imported_scene_image = VK_NULL_HANDLE;
    m_imported_scene_memory = VK_NULL_HANDLE;
    m_imported_scene_extent = {};
    m_imported_scene_format = VK_FORMAT_UNDEFINED;
}

void OpenVRVulkanBridge::destroy_game_copy() {
    if (m_game_copy.device == VK_NULL_HANDLE) {
        destroy_imported_scene();
        m_game_copy = {};
        return;
    }
    if (m_game_copy.queue != VK_NULL_HANDLE && m_game_copy.queue_wait_idle != nullptr) {
        m_game_copy.queue_wait_idle(m_game_copy.queue);
    }
    // The bridge import references the game allocation. Let both queues go
    // idle before releasing either side of the shared image.
    destroy_imported_scene();
    if (m_game_copy.ready_semaphore != VK_NULL_HANDLE && m_game_copy.destroy_semaphore != nullptr) {
        m_game_copy.destroy_semaphore(m_game_copy.device, m_game_copy.ready_semaphore, nullptr);
    }
    if (m_game_copy.command_pool != VK_NULL_HANDLE && m_game_copy.destroy_command_pool != nullptr) {
        m_game_copy.destroy_command_pool(m_game_copy.device, m_game_copy.command_pool, nullptr);
    }
    if (m_game_copy.image != VK_NULL_HANDLE && m_game_copy.destroy_image != nullptr) {
        m_game_copy.destroy_image(m_game_copy.device, m_game_copy.image, nullptr);
    }
    if (m_game_copy.memory != VK_NULL_HANDLE && m_game_copy.free_memory != nullptr) {
        m_game_copy.free_memory(m_game_copy.device, m_game_copy.memory, nullptr);
    }
    m_game_copy = {};
}

bool OpenVRVulkanBridge::export_game_memory_handle(HANDLE& handle) const {
    handle = nullptr;
    if (m_game_copy.device == VK_NULL_HANDLE || m_game_copy.memory == VK_NULL_HANDLE ||
        m_game_copy.get_memory_win32_handle == nullptr) {
        return false;
    }
    VkMemoryGetWin32HandleInfoKHR handle_info{VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR};
    handle_info.memory = m_game_copy.memory;
    handle_info.handleType = m_external_handle_type;
    const auto result = m_game_copy.get_memory_win32_handle(m_game_copy.device, &handle_info, &handle);
    if (result != VK_SUCCESS || handle == nullptr || handle == INVALID_HANDLE_VALUE) {
        log_result("Detroit scene-copy vkGetMemoryWin32HandleKHR", result);
        handle = nullptr;
        return false;
    }
    return true;
}

bool OpenVRVulkanBridge::create_bridge_import(HANDLE& handle, VkExtent2D extent, VkFormat format) {
    if (handle == nullptr || handle == INVALID_HANDLE_VALUE || m_device == VK_NULL_HANDLE || m_physical_device == VK_NULL_HANDLE ||
        extent.width == 0 || extent.height == 0 || format == VK_FORMAT_UNDEFINED) {
        return false;
    }

    destroy_imported_scene();
    VkExternalMemoryImageCreateInfo external_image_info{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
    external_image_info.handleTypes = m_external_handle_type;
    VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image_info.pNext = &external_image_info;
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = format;
    image_info.extent = VkExtent3D{extent.width, extent.height, 1};
    image_info.mipLevels = 1;
    image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
    image_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (const auto result = m_create_image(m_device, &image_info, nullptr, &m_imported_scene_image); result != VK_SUCCESS) {
        log_result("OpenVR scene-copy import vkCreateImage", result);
        m_imported_scene_image = VK_NULL_HANDLE;
        return false;
    }

    VkMemoryRequirements requirements{};
    m_get_image_memory_requirements(m_device, m_imported_scene_image, &requirements);
    VkMemoryWin32HandlePropertiesKHR handle_properties{VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR};
    if (const auto result = m_get_memory_win32_handle_properties(
            m_device, m_external_handle_type, handle, &handle_properties); result != VK_SUCCESS) {
        log_result("OpenVR scene-copy import vkGetMemoryWin32HandlePropertiesKHR", result);
        destroy_imported_scene();
        return false;
    }

    VkPhysicalDeviceMemoryProperties memory_properties{};
    m_get_memory_properties(m_physical_device, &memory_properties);
    const auto memory_type = choose_memory_type(requirements.memoryTypeBits & handle_properties.memoryTypeBits, memory_properties, true);
    if (memory_type == memory_properties.memoryTypeCount) {
        log::write(log::Level::Warning, "OpenVR scene-copy import found no compatible memory type for Detroit's exported image");
        destroy_imported_scene();
        return false;
    }

    VkMemoryDedicatedAllocateInfo dedicated_info{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
    dedicated_info.image = m_imported_scene_image;
    VkImportMemoryWin32HandleInfoKHR import_info{VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR};
    import_info.pNext = &dedicated_info;
    import_info.handleType = m_external_handle_type;
    import_info.handle = handle;
    VkMemoryAllocateInfo allocation_info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocation_info.pNext = &import_info;
    allocation_info.allocationSize = requirements.size;
    allocation_info.memoryTypeIndex = memory_type;
    if (const auto result = m_allocate_memory(m_device, &allocation_info, nullptr, &m_imported_scene_memory); result != VK_SUCCESS) {
        log_result("OpenVR scene-copy import vkAllocateMemory", result);
        destroy_imported_scene();
        return false;
    }
    // Windows-handle import keeps ownership with us. NT handles must be
    // released explicitly; KMT share handles are not CloseHandle-compatible.
    close_external_handle(handle);
    handle = nullptr;
    if (const auto result = m_bind_image_memory(m_device, m_imported_scene_image, m_imported_scene_memory, 0); result != VK_SUCCESS) {
        log_result("OpenVR scene-copy import vkBindImageMemory", result);
        destroy_imported_scene();
        return false;
    }

    m_imported_scene_extent = extent;
    m_imported_scene_format = format;
    log::write(log::Level::Info, "Detroit scene-copy bridge imported Detroit-owned memory into the OpenVR Vulkan device");
    return true;
}

bool OpenVRVulkanBridge::create_game_export(const GameVulkanCopyContext& game, VkExtent2D extent, VkFormat format) {
    if (m_scene_copy_setup_failed) {
        return false;
    }
    if (game.physical_device == VK_NULL_HANDLE || game.device == VK_NULL_HANDLE || game.queue == VK_NULL_HANDLE ||
        game.get_device_proc_addr == nullptr || game.get_memory_properties == nullptr || extent.width == 0 ||
        extent.height == 0 || format == VK_FORMAT_UNDEFINED || !ensure_external_handle_type(extent, format)) {
        m_scene_copy_setup_failed = true;
        return false;
    }
    if (m_game_copy.image != VK_NULL_HANDLE && m_imported_scene_image != VK_NULL_HANDLE &&
        m_game_copy.device == game.device && m_game_copy.extent.width == extent.width &&
        m_game_copy.extent.height == extent.height && m_game_copy.format == format) {
        return true;
    }
    destroy_game_copy();

    m_game_copy.device = game.device;
    m_game_copy.queue = game.queue;
    m_game_copy.queue_family = game.queue_family;
    m_game_copy.get_device_proc_addr = game.get_device_proc_addr;
    m_game_copy.create_image = device_proc<PFN_vkCreateImage>(game.get_device_proc_addr, game.device, "vkCreateImage");
    m_game_copy.destroy_image = device_proc<PFN_vkDestroyImage>(game.get_device_proc_addr, game.device, "vkDestroyImage");
    m_game_copy.get_image_memory_requirements = device_proc<PFN_vkGetImageMemoryRequirements>(game.get_device_proc_addr, game.device, "vkGetImageMemoryRequirements");
    m_game_copy.allocate_memory = device_proc<PFN_vkAllocateMemory>(game.get_device_proc_addr, game.device, "vkAllocateMemory");
    m_game_copy.free_memory = device_proc<PFN_vkFreeMemory>(game.get_device_proc_addr, game.device, "vkFreeMemory");
    m_game_copy.bind_image_memory = device_proc<PFN_vkBindImageMemory>(game.get_device_proc_addr, game.device, "vkBindImageMemory");
    m_game_copy.get_memory_win32_handle = device_proc<PFN_vkGetMemoryWin32HandleKHR>(game.get_device_proc_addr, game.device, "vkGetMemoryWin32HandleKHR");
    m_game_copy.get_memory_win32_handle_properties = device_proc<PFN_vkGetMemoryWin32HandlePropertiesKHR>(
        game.get_device_proc_addr, game.device, "vkGetMemoryWin32HandlePropertiesKHR");
    m_game_copy.create_command_pool = device_proc<PFN_vkCreateCommandPool>(game.get_device_proc_addr, game.device, "vkCreateCommandPool");
    m_game_copy.destroy_command_pool = device_proc<PFN_vkDestroyCommandPool>(game.get_device_proc_addr, game.device, "vkDestroyCommandPool");
    m_game_copy.allocate_command_buffers = device_proc<PFN_vkAllocateCommandBuffers>(game.get_device_proc_addr, game.device, "vkAllocateCommandBuffers");
    m_game_copy.reset_command_buffer = device_proc<PFN_vkResetCommandBuffer>(game.get_device_proc_addr, game.device, "vkResetCommandBuffer");
    m_game_copy.begin_command_buffer = device_proc<PFN_vkBeginCommandBuffer>(game.get_device_proc_addr, game.device, "vkBeginCommandBuffer");
    m_game_copy.end_command_buffer = device_proc<PFN_vkEndCommandBuffer>(game.get_device_proc_addr, game.device, "vkEndCommandBuffer");
    m_game_copy.cmd_pipeline_barrier = device_proc<PFN_vkCmdPipelineBarrier>(game.get_device_proc_addr, game.device, "vkCmdPipelineBarrier");
    m_game_copy.cmd_copy_image = device_proc<PFN_vkCmdCopyImage>(game.get_device_proc_addr, game.device, "vkCmdCopyImage");
    m_game_copy.queue_submit = device_proc<PFN_vkQueueSubmit>(game.get_device_proc_addr, game.device, "vkQueueSubmit");
    m_game_copy.queue_wait_idle = device_proc<PFN_vkQueueWaitIdle>(game.get_device_proc_addr, game.device, "vkQueueWaitIdle");
    m_game_copy.create_semaphore = device_proc<PFN_vkCreateSemaphore>(game.get_device_proc_addr, game.device, "vkCreateSemaphore");
    m_game_copy.destroy_semaphore = device_proc<PFN_vkDestroySemaphore>(game.get_device_proc_addr, game.device, "vkDestroySemaphore");
    if (m_game_copy.create_image == nullptr || m_game_copy.destroy_image == nullptr ||
        m_game_copy.get_image_memory_requirements == nullptr || m_game_copy.allocate_memory == nullptr ||
        m_game_copy.free_memory == nullptr || m_game_copy.bind_image_memory == nullptr ||
        m_game_copy.get_memory_win32_handle == nullptr || m_game_copy.get_memory_win32_handle_properties == nullptr ||
        m_game_copy.create_command_pool == nullptr ||
        m_game_copy.destroy_command_pool == nullptr || m_game_copy.allocate_command_buffers == nullptr ||
        m_game_copy.reset_command_buffer == nullptr || m_game_copy.begin_command_buffer == nullptr ||
        m_game_copy.end_command_buffer == nullptr || m_game_copy.cmd_pipeline_barrier == nullptr ||
        m_game_copy.cmd_copy_image == nullptr || m_game_copy.queue_submit == nullptr ||
        m_game_copy.queue_wait_idle == nullptr || m_game_copy.create_semaphore == nullptr ||
        m_game_copy.destroy_semaphore == nullptr) {
        log::write(log::Level::Warning, "Detroit scene-copy bridge could not resolve the required game Vulkan functions");
        destroy_game_copy();
        m_scene_copy_setup_failed = true;
        return false;
    }

    VkExternalMemoryImageCreateInfo external_image_info{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
    external_image_info.handleTypes = m_external_handle_type;
    VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image_info.pNext = &external_image_info;
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = format;
    image_info.extent = VkExtent3D{extent.width, extent.height, 1};
    image_info.mipLevels = 1;
    image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
    image_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (const auto result = m_game_copy.create_image(game.device, &image_info, nullptr, &m_game_copy.image); result != VK_SUCCESS) {
        log_result("Detroit scene-copy export vkCreateImage", result);
        destroy_game_copy();
        m_scene_copy_setup_failed = true;
        return false;
    }

    VkMemoryRequirements requirements{};
    m_game_copy.get_image_memory_requirements(game.device, m_game_copy.image, &requirements);
    VkPhysicalDeviceMemoryProperties game_memory_properties{};
    game.get_memory_properties(game.physical_device, &game_memory_properties);
    const auto memory_type = choose_memory_type(requirements.memoryTypeBits, game_memory_properties, true);
    if (memory_type == game_memory_properties.memoryTypeCount) {
        log::write(log::Level::Warning, "Detroit scene-copy export found no compatible game memory type");
        destroy_game_copy();
        m_scene_copy_setup_failed = true;
        return false;
    }
    VkMemoryDedicatedAllocateInfo dedicated_info{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
    dedicated_info.image = m_game_copy.image;
    VkExportMemoryAllocateInfo export_info{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO};
    export_info.handleTypes = m_external_handle_type;
    VkExportMemoryWin32HandleInfoKHR win32_export_info{VK_STRUCTURE_TYPE_EXPORT_MEMORY_WIN32_HANDLE_INFO_KHR};
    if (is_nt_handle_type(m_external_handle_type)) {
        win32_export_info.pNext = &dedicated_info;
        win32_export_info.dwAccess = GENERIC_ALL;
        export_info.pNext = &win32_export_info;
    } else {
        export_info.pNext = &dedicated_info;
    }
    VkMemoryAllocateInfo allocation_info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocation_info.pNext = &export_info;
    allocation_info.allocationSize = requirements.size;
    allocation_info.memoryTypeIndex = memory_type;
    if (const auto result = m_game_copy.allocate_memory(game.device, &allocation_info, nullptr, &m_game_copy.memory); result != VK_SUCCESS) {
        log_result("Detroit scene-copy export vkAllocateMemory", result);
        destroy_game_copy();
        m_scene_copy_setup_failed = true;
        return false;
    }
    if (const auto result = m_game_copy.bind_image_memory(game.device, m_game_copy.image, m_game_copy.memory, 0); result != VK_SUCCESS) {
        log_result("Detroit scene-copy export vkBindImageMemory", result);
        destroy_game_copy();
        m_scene_copy_setup_failed = true;
        return false;
    }

    HANDLE handle{};
    if (!export_game_memory_handle(handle)) {
        destroy_game_copy();
        m_scene_copy_setup_failed = true;
        return false;
    }
    VkMemoryWin32HandlePropertiesKHR game_handle_properties{VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR};
    if (const auto result = m_game_copy.get_memory_win32_handle_properties(
            game.device, m_external_handle_type, handle, &game_handle_properties); result != VK_SUCCESS) {
        log_result("Detroit scene-copy exported-handle self-check vkGetMemoryWin32HandlePropertiesKHR", result);
        close_external_handle(handle);
        destroy_game_copy();
        m_scene_copy_setup_failed = true;
        return false;
    }
    {
        std::ostringstream stream;
        stream << "Detroit scene-copy exported-handle self-check passed (memoryTypeBits=0x"
               << std::hex << game_handle_properties.memoryTypeBits << ')';
        log::write(log::Level::Info, stream.str());
    }
    if (!create_bridge_import(handle, extent, format)) {
        close_external_handle(handle);
        destroy_game_copy();
        m_scene_copy_setup_failed = true;
        return false;
    }

    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool_info.queueFamilyIndex = game.queue_family;
    if (const auto result = m_game_copy.create_command_pool(game.device, &pool_info, nullptr, &m_game_copy.command_pool); result != VK_SUCCESS) {
        log_result("Detroit scene-copy vkCreateCommandPool", result);
        destroy_game_copy();
        m_scene_copy_setup_failed = true;
        return false;
    }
    VkCommandBufferAllocateInfo command_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    command_info.commandPool = m_game_copy.command_pool;
    command_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    command_info.commandBufferCount = 1;
    if (const auto result = m_game_copy.allocate_command_buffers(game.device, &command_info, &m_game_copy.command_buffer); result != VK_SUCCESS) {
        log_result("Detroit scene-copy vkAllocateCommandBuffers", result);
        destroy_game_copy();
        m_scene_copy_setup_failed = true;
        return false;
    }
    VkSemaphoreCreateInfo semaphore_info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    if (const auto result = m_game_copy.create_semaphore(game.device, &semaphore_info, nullptr, &m_game_copy.ready_semaphore); result != VK_SUCCESS) {
        log_result("Detroit scene-copy vkCreateSemaphore", result);
        destroy_game_copy();
        m_scene_copy_setup_failed = true;
        return false;
    }

    m_game_copy.extent = extent;
    m_game_copy.format = format;
    m_game_copy.layout = VK_IMAGE_LAYOUT_UNDEFINED;
    log::write(log::Level::Info, "Detroit scene-copy bridge exported a Detroit-owned image and imported it into the OpenVR device");
    return true;
}
bool OpenVRVulkanBridge::prepare_scene_copy(const GameVulkanCopyContext& game, VkExtent2D extent, VkFormat format) {
    return create_game_export(game, extent, format);
}

bool OpenVRVulkanBridge::copy_scene_from_game(VkImage source_image, uint32_t wait_count, const VkSemaphore* wait_semaphores) {
    if (source_image == VK_NULL_HANDLE || m_game_copy.image == VK_NULL_HANDLE || m_game_copy.command_buffer == VK_NULL_HANDLE ||
        m_game_copy.ready_semaphore == VK_NULL_HANDLE || (wait_count != 0 && wait_semaphores == nullptr)) {
        return false;
    }
    if (const auto result = m_game_copy.reset_command_buffer(m_game_copy.command_buffer, 0); result != VK_SUCCESS) {
        log_result("Detroit scene-copy vkResetCommandBuffer", result);
        return false;
    }
    VkCommandBufferBeginInfo begin_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (const auto result = m_game_copy.begin_command_buffer(m_game_copy.command_buffer, &begin_info); result != VK_SUCCESS) {
        log_result("Detroit scene-copy vkBeginCommandBuffer", result);
        return false;
    }
    VkImageSubresourceRange range{};
    range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    range.levelCount = 1;
    range.layerCount = 1;
    VkImageMemoryBarrier source_to_copy{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    source_to_copy.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT;
    source_to_copy.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    source_to_copy.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    source_to_copy.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    source_to_copy.image = source_image;
    source_to_copy.subresourceRange = range;
    VkImageMemoryBarrier destination_to_copy{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    destination_to_copy.srcAccessMask = m_game_copy.layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL ? VK_ACCESS_TRANSFER_READ_BIT : 0;
    destination_to_copy.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    destination_to_copy.oldLayout = m_game_copy.layout;
    destination_to_copy.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    if (m_game_copy.layout == VK_IMAGE_LAYOUT_UNDEFINED) {
        destination_to_copy.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        destination_to_copy.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    } else {
        destination_to_copy.srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
        destination_to_copy.dstQueueFamilyIndex = m_game_copy.queue_family;
    }
    destination_to_copy.image = m_game_copy.image;
    destination_to_copy.subresourceRange = range;
    const VkImageMemoryBarrier begin_barriers[] = {source_to_copy, destination_to_copy};
    m_game_copy.cmd_pipeline_barrier(
        m_game_copy.command_buffer,
        VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        0,
        0,
        nullptr,
        0,
        nullptr,
        static_cast<uint32_t>(std::size(begin_barriers)),
        begin_barriers);
    VkImageCopy region{};
    region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.srcSubresource.layerCount = 1;
    region.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.dstSubresource.layerCount = 1;
    region.extent = VkExtent3D{m_game_copy.extent.width, m_game_copy.extent.height, 1};
    m_game_copy.cmd_copy_image(
        m_game_copy.command_buffer,
        source_image,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        m_game_copy.image,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        1,
        &region);
    VkImageMemoryBarrier source_to_present{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    source_to_present.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    source_to_present.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
    source_to_present.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    source_to_present.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    source_to_present.image = source_image;
    source_to_present.subresourceRange = range;
    VkImageMemoryBarrier destination_release{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    destination_release.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    destination_release.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    destination_release.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    destination_release.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    destination_release.srcQueueFamilyIndex = m_game_copy.queue_family;
    destination_release.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
    destination_release.image = m_game_copy.image;
    destination_release.subresourceRange = range;
    const VkImageMemoryBarrier end_barriers[] = {source_to_present, destination_release};
    m_game_copy.cmd_pipeline_barrier(
        m_game_copy.command_buffer,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
        0,
        0,
        nullptr,
        0,
        nullptr,
        static_cast<uint32_t>(std::size(end_barriers)),
        end_barriers);
    if (const auto result = m_game_copy.end_command_buffer(m_game_copy.command_buffer); result != VK_SUCCESS) {
        log_result("Detroit scene-copy vkEndCommandBuffer", result);
        return false;
    }
    std::vector<VkPipelineStageFlags> wait_stages(wait_count, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkSubmitInfo submit_info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit_info.waitSemaphoreCount = wait_count;
    submit_info.pWaitSemaphores = wait_semaphores;
    submit_info.pWaitDstStageMask = wait_stages.empty() ? nullptr : wait_stages.data();
    submit_info.commandBufferCount = 1;
    submit_info.pCommandBuffers = &m_game_copy.command_buffer;
    submit_info.signalSemaphoreCount = 1;
    submit_info.pSignalSemaphores = &m_game_copy.ready_semaphore;
    if (const auto result = m_game_copy.queue_submit(m_game_copy.queue, 1, &submit_info, VK_NULL_HANDLE); result != VK_SUCCESS) {
        log_result("Detroit scene-copy vkQueueSubmit", result);
        return false;
    }
    m_game_copy.layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    return true;
}

VkSemaphore OpenVRVulkanBridge::scene_copy_ready_semaphore() const {
    return m_game_copy.ready_semaphore;
}

bool OpenVRVulkanBridge::wait_for_scene_copy() const {
    return m_game_copy.queue != VK_NULL_HANDLE && m_game_copy.queue_wait_idle != nullptr &&
        m_game_copy.queue_wait_idle(m_game_copy.queue) == VK_SUCCESS;
}

bool OpenVRVulkanBridge::submit_image(
    vr::IVRCompositor* compositor,
    VkImage image,
    VkExtent2D extent,
    VkFormat format) const {
    if (compositor == nullptr || image == VK_NULL_HANDLE || extent.width == 0 || extent.height == 0 ||
        format == VK_FORMAT_UNDEFINED || m_instance == VK_NULL_HANDLE ||
        m_physical_device == VK_NULL_HANDLE || m_device == VK_NULL_HANDLE || m_queue == VK_NULL_HANDLE) {
        return false;
    }
    vr::VRVulkanTextureData_t data{};
    data.m_nImage = reinterpret_cast<uint64_t>(image);
    data.m_pDevice = reinterpret_cast<VkDevice_T*>(m_device);
    data.m_pPhysicalDevice = reinterpret_cast<VkPhysicalDevice_T*>(m_physical_device);
    data.m_pInstance = reinterpret_cast<VkInstance_T*>(m_instance);
    data.m_pQueue = reinterpret_cast<VkQueue_T*>(m_queue);
    data.m_nQueueFamilyIndex = m_queue_family;
    data.m_nWidth = extent.width;
    data.m_nHeight = extent.height;
    data.m_nFormat = static_cast<uint32_t>(format);
    data.m_nSampleCount = 1;
    vr::Texture_t texture{&data, vr::TextureType_Vulkan, vr::ColorSpace_Auto};
    constexpr vr::VRTextureBounds_t bounds{0.0F, 0.0F, 1.0F, 1.0F};
    const auto left = compositor->Submit(vr::Eye_Left, &texture, &bounds);
    const auto right = compositor->Submit(vr::Eye_Right, &texture, &bounds);
    if (left != vr::VRCompositorError_None || right != vr::VRCompositorError_None) {
        std::ostringstream stream;
        stream << "OpenVR Vulkan image submit failed left=" << left << " right=" << right;
        log::write(log::Level::Warning, stream.str());
        return false;
    }
    compositor->PostPresentHandoff();
    return true;
}

bool OpenVRVulkanBridge::submit_smoke(vr::IVRCompositor* compositor) const {
    return submit_image(compositor, m_image, m_extent, m_format);
}

bool OpenVRVulkanBridge::submit_copied_scene(vr::IVRCompositor* compositor) const {
    return submit_image(compositor, m_imported_scene_image, m_imported_scene_extent, m_imported_scene_format);
}

void OpenVRVulkanBridge::destroy_smoke_image() {
    if (m_device != VK_NULL_HANDLE && m_device_wait_idle != nullptr) {
        m_device_wait_idle(m_device);
    }
    if (m_command_pool != VK_NULL_HANDLE && m_destroy_command_pool != nullptr) {
        m_destroy_command_pool(m_device, m_command_pool, nullptr);
    }
    if (m_image != VK_NULL_HANDLE && m_destroy_image != nullptr) {
        m_destroy_image(m_device, m_image, nullptr);
    }
    if (m_memory != VK_NULL_HANDLE && m_free_memory != nullptr) {
        m_free_memory(m_device, m_memory, nullptr);
    }
    m_command_buffer = VK_NULL_HANDLE;
    m_command_pool = VK_NULL_HANDLE;
    m_image = VK_NULL_HANDLE;
    m_memory = VK_NULL_HANDLE;
    m_extent = {};
    m_format = VK_FORMAT_UNDEFINED;
    m_export_validation_logged = false;
}

void OpenVRVulkanBridge::destroy_device() {
    destroy_game_copy();
    destroy_smoke_image();
    if (m_device != VK_NULL_HANDLE && m_destroy_device != nullptr) {
        m_destroy_device(m_device, nullptr);
    }
    if (m_instance != VK_NULL_HANDLE && m_destroy_instance != nullptr) {
        m_destroy_instance(m_instance, nullptr);
    }
    m_instance = VK_NULL_HANDLE;
    m_physical_device = VK_NULL_HANDLE;
    m_device = VK_NULL_HANDLE;
    m_queue = VK_NULL_HANDLE;
    m_queue_family = 0;
    m_destroy_instance = nullptr;
    m_enumerate_physical_devices = nullptr;
    m_get_queue_family_properties = nullptr;
    m_get_memory_properties = nullptr;
    m_get_properties2 = nullptr;
    m_get_image_format_properties2 = nullptr;
    m_create_device = nullptr;
    m_get_device_proc_addr = nullptr;
    m_destroy_device = nullptr;
    m_get_device_queue = nullptr;
    m_create_image = nullptr;
    m_destroy_image = nullptr;
    m_get_image_memory_requirements = nullptr;
    m_allocate_memory = nullptr;
    m_free_memory = nullptr;
    m_bind_image_memory = nullptr;
    m_create_command_pool = nullptr;
    m_destroy_command_pool = nullptr;
    m_allocate_command_buffers = nullptr;
    m_begin_command_buffer = nullptr;
    m_end_command_buffer = nullptr;
    m_cmd_pipeline_barrier = nullptr;
    m_cmd_clear_color_image = nullptr;
    m_queue_submit = nullptr;
    m_queue_wait_idle = nullptr;
    m_device_wait_idle = nullptr;
    m_get_memory_win32_handle = nullptr;
    m_get_memory_win32_handle_properties = nullptr;
    m_external_support_format = VK_FORMAT_UNDEFINED;
    m_external_support_handle_type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
    m_external_support_checked = false;
    m_external_support_available = false;
    m_external_handle_type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
}

void OpenVRVulkanBridge::shutdown() {
    destroy_device();
    if (m_loader != nullptr) {
        FreeLibrary(m_loader);
        m_loader = nullptr;
    }
    m_get_instance_proc_addr = nullptr;
    m_create_instance = nullptr;
    m_failure_logged = false;
    m_scene_copy_setup_failed = false;
    m_export_validation_logged = false;
    m_external_support_format = VK_FORMAT_UNDEFINED;
    m_external_support_handle_type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
    m_external_support_checked = false;
    m_external_support_available = false;
    m_external_handle_type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
}

} // namespace detroitvr
