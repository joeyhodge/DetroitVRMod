#pragma once

#include <Windows.h>

#include <openvr.h>
#include <vulkan/vulkan.h>

#include <string>
#include <vector>

namespace detroitvr {

struct GameVulkanCopyContext {
    VkPhysicalDevice physical_device{};
    VkDevice device{};
    VkQueue queue{};
    uint32_t queue_family{};
    PFN_vkGetDeviceProcAddr get_device_proc_addr{};
    PFN_vkGetPhysicalDeviceMemoryProperties get_memory_properties{};
#ifdef DETROITVR_PROFILE
    VkInstance instance{};
    PFN_vkGetInstanceProcAddr get_instance_proc_addr{};
#endif
};

// Owns a small Vulkan device that SteamVR explicitly selected. The initial
// smoke image proves OpenVR device ownership before we attempt shared memory
// or copy Detroit's real swapchain image into it.
class OpenVRVulkanBridge {
public:
    bool ensure_smoke_image(
        vr::IVRSystem* system,
        vr::IVRCompositor* compositor,
        const std::vector<std::string>& instance_extensions,
        const std::string& expected_output_uuid,
        VkExtent2D extent,
        VkFormat format);
    bool prepare_scene_copy(const GameVulkanCopyContext& game, VkExtent2D extent, VkFormat format);
    bool copy_scene_from_game(VkImage source_image, uint32_t wait_count, const VkSemaphore* wait_semaphores);
    VkSemaphore scene_copy_ready_semaphore() const;
    bool wait_for_scene_copy() const;
    bool submit_smoke(vr::IVRCompositor* compositor) const;
    bool submit_copied_scene(vr::IVRCompositor* compositor) const;
    void shutdown();

    bool ready() const { return m_image != VK_NULL_HANDLE; }

private:
    bool initialize_device(
        vr::IVRSystem* system,
        vr::IVRCompositor* compositor,
        const std::vector<std::string>& instance_extensions,
        const std::string& expected_output_uuid);
    bool create_smoke_image(VkExtent2D extent, VkFormat format);
    bool create_game_export(const GameVulkanCopyContext& game, VkExtent2D extent, VkFormat format);
    bool create_bridge_import(HANDLE& handle, VkExtent2D extent, VkFormat format);
    bool ensure_external_handle_type(VkExtent2D extent, VkFormat format);
    bool check_external_image_support(VkFormat format, VkExternalMemoryHandleTypeFlagBits handle_type);
    bool validate_smoke_export_handle() const;
    bool export_game_memory_handle(HANDLE& handle) const;
    void close_external_handle(HANDLE handle) const;
    bool submit_image(vr::IVRCompositor* compositor, VkImage image, VkExtent2D extent, VkFormat format) const;
    void destroy_smoke_image();
    void destroy_imported_scene();
    void destroy_game_copy();
    void destroy_device();
    bool load_vulkan_loader();

    HMODULE m_loader{};
    PFN_vkGetInstanceProcAddr m_get_instance_proc_addr{};
    PFN_vkCreateInstance m_create_instance{};
    PFN_vkDestroyInstance m_destroy_instance{};
    PFN_vkEnumeratePhysicalDevices m_enumerate_physical_devices{};
    PFN_vkGetPhysicalDeviceQueueFamilyProperties m_get_queue_family_properties{};
    PFN_vkGetPhysicalDeviceMemoryProperties m_get_memory_properties{};
    PFN_vkGetPhysicalDeviceProperties2 m_get_properties2{};
    PFN_vkGetPhysicalDeviceImageFormatProperties2 m_get_image_format_properties2{};
    PFN_vkCreateDevice m_create_device{};
    PFN_vkGetDeviceProcAddr m_get_device_proc_addr{};
    PFN_vkDestroyDevice m_destroy_device{};
    PFN_vkGetDeviceQueue m_get_device_queue{};
    PFN_vkCreateImage m_create_image{};
    PFN_vkDestroyImage m_destroy_image{};
    PFN_vkGetImageMemoryRequirements m_get_image_memory_requirements{};
    PFN_vkAllocateMemory m_allocate_memory{};
    PFN_vkFreeMemory m_free_memory{};
    PFN_vkBindImageMemory m_bind_image_memory{};
    PFN_vkCreateCommandPool m_create_command_pool{};
    PFN_vkDestroyCommandPool m_destroy_command_pool{};
    PFN_vkAllocateCommandBuffers m_allocate_command_buffers{};
    PFN_vkBeginCommandBuffer m_begin_command_buffer{};
    PFN_vkEndCommandBuffer m_end_command_buffer{};
    PFN_vkCmdPipelineBarrier m_cmd_pipeline_barrier{};
    PFN_vkCmdClearColorImage m_cmd_clear_color_image{};
    PFN_vkQueueSubmit m_queue_submit{};
    PFN_vkQueueWaitIdle m_queue_wait_idle{};
    PFN_vkDeviceWaitIdle m_device_wait_idle{};
    PFN_vkGetMemoryWin32HandleKHR m_get_memory_win32_handle{};
    PFN_vkGetMemoryWin32HandlePropertiesKHR m_get_memory_win32_handle_properties{};

    VkInstance m_instance{};
    VkPhysicalDevice m_physical_device{};
    VkDevice m_device{};
    VkQueue m_queue{};
    uint32_t m_queue_family{};
    VkImage m_image{};
    VkDeviceMemory m_memory{};
    VkCommandPool m_command_pool{};
    VkCommandBuffer m_command_buffer{};
    VkExtent2D m_extent{};
    VkFormat m_format{VK_FORMAT_UNDEFINED};
    VkImage m_imported_scene_image{};
    VkDeviceMemory m_imported_scene_memory{};
    VkExtent2D m_imported_scene_extent{};
    VkFormat m_imported_scene_format{VK_FORMAT_UNDEFINED};
    bool m_failure_logged{};
    bool m_scene_copy_setup_failed{};
    bool m_export_validation_logged{};
    VkFormat m_external_support_format{VK_FORMAT_UNDEFINED};
    VkExternalMemoryHandleTypeFlagBits m_external_support_handle_type{VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT};
    bool m_external_support_checked{};
    bool m_external_support_available{};
    VkExternalMemoryHandleTypeFlagBits m_external_handle_type{VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT};

    struct GameCopy {
        VkDevice device{};
        VkQueue queue{};
        uint32_t queue_family{};
        PFN_vkGetDeviceProcAddr get_device_proc_addr{};
        PFN_vkCreateImage create_image{};
        PFN_vkDestroyImage destroy_image{};
        PFN_vkGetImageMemoryRequirements get_image_memory_requirements{};
        PFN_vkAllocateMemory allocate_memory{};
        PFN_vkFreeMemory free_memory{};
        PFN_vkBindImageMemory bind_image_memory{};
        PFN_vkGetMemoryWin32HandleKHR get_memory_win32_handle{};
        PFN_vkGetMemoryWin32HandlePropertiesKHR get_memory_win32_handle_properties{};
        PFN_vkCreateCommandPool create_command_pool{};
        PFN_vkDestroyCommandPool destroy_command_pool{};
        PFN_vkAllocateCommandBuffers allocate_command_buffers{};
        PFN_vkResetCommandBuffer reset_command_buffer{};
        PFN_vkBeginCommandBuffer begin_command_buffer{};
        PFN_vkEndCommandBuffer end_command_buffer{};
        PFN_vkCmdPipelineBarrier cmd_pipeline_barrier{};
        PFN_vkCmdCopyImage cmd_copy_image{};
        PFN_vkQueueSubmit queue_submit{};
        PFN_vkQueueWaitIdle queue_wait_idle{};
        PFN_vkCreateSemaphore create_semaphore{};
        PFN_vkDestroySemaphore destroy_semaphore{};
        VkImage image{};
        VkDeviceMemory memory{};
        VkCommandPool command_pool{};
        VkCommandBuffer command_buffer{};
        VkSemaphore ready_semaphore{};
        VkExtent2D extent{};
        VkFormat format{VK_FORMAT_UNDEFINED};
        VkImageLayout layout{VK_IMAGE_LAYOUT_UNDEFINED};
    };
    GameCopy m_game_copy{};
};

} // namespace detroitvr
