#pragma once

#include "runtime/OpenVRVulkanBridge.hpp"

#include <vulkan/vulkan.h>

#include <openvr.h>

#include <array>
#include <string>
#include <vector>

namespace detroitvr {

class OpenVRRuntime {
public:
    bool initialize();
    void shutdown();
    VkPhysicalDevice output_physical_device(VkInstance application_instance) const;

    bool ready() const { return m_ready; }
    std::vector<std::string> required_instance_extensions() const;
    std::vector<std::string> required_device_extensions(VkPhysicalDevice physical_device) const;

    void bind_vulkan(
        VkInstance instance,
        VkPhysicalDevice physical_device,
        VkDevice device,
        VkQueue queue,
        uint32_t queue_family,
        PFN_vkGetPhysicalDeviceProperties2 get_physical_device_properties2);
    bool physical_device_matches_hmd(VkPhysicalDevice physical_device) const;
    bool wait_get_poses();
    bool submit_monoscopic_preview(VkImage image, VkExtent2D extent, VkFormat format);
    bool submit_owned_vulkan_smoke(VkExtent2D extent, VkFormat format, const std::string& expected_output_uuid);
    bool prepare_scene_copy(
        const GameVulkanCopyContext& game,
        VkExtent2D extent,
        VkFormat format,
        const std::string& expected_output_uuid);
    bool copy_scene_from_game(VkImage source_image, uint32_t wait_count, const VkSemaphore* wait_semaphores);
    VkSemaphore scene_copy_ready_semaphore() const;
    bool wait_for_scene_copy() const;
    bool submit_copied_scene();
    const vr::TrackedDevicePose_t& hmd_pose() const;

private:
    using InitInternalFn = uint32_t(VR_CALLTYPE*)(vr::EVRInitError*, vr::EVRApplicationType, const char*);
    using ShutdownInternalFn = void(VR_CALLTYPE*)();
    using GetGenericInterfaceFn = void*(VR_CALLTYPE*)(const char*, vr::EVRInitError*);

    bool load_api();
    std::vector<std::string> parse_extension_list(const std::string& extensions) const;

    HMODULE m_module{};
    InitInternalFn m_init_internal{};
    ShutdownInternalFn m_shutdown_internal{};
    GetGenericInterfaceFn m_get_generic_interface{};
    vr::IVRSystem* m_system{};
    vr::IVRCompositor* m_compositor{};
    std::array<vr::TrackedDevicePose_t, vr::k_unMaxTrackedDeviceCount> m_render_poses{};
    std::array<vr::TrackedDevicePose_t, vr::k_unMaxTrackedDeviceCount> m_game_poses{};
    VkInstance m_instance{};
    VkPhysicalDevice m_physical_device{};
    VkDevice m_device{};
    VkQueue m_queue{};
    uint32_t m_queue_family{};
    PFN_vkGetPhysicalDeviceProperties2 m_get_physical_device_properties2{};
    bool m_device_match_checked{};
    bool m_device_matches_hmd{};
    bool m_preview_validation_logged{};
    bool m_preview_failure_logged{};
    bool m_owned_smoke_logged{};
    OpenVRVulkanBridge m_owned_vulkan_bridge{};
    bool m_ready{};
};

} // namespace detroitvr
