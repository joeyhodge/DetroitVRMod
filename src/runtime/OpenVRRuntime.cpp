#include "runtime/OpenVRRuntime.hpp"

#include "common/Log.hpp"

#include <Windows.h>

#include <algorithm>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <sstream>

namespace detroitvr {
namespace {

std::filesystem::path find_openvr_dll() {
    if (const auto* configured = std::getenv("DETROITVR_OPENVR_DLL"); configured != nullptr && configured[0] != '\0') {
        return configured;
    }

    wchar_t steam_path[MAX_PATH]{};
    DWORD size = sizeof(steam_path);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, nullptr, steam_path, &size) == ERROR_SUCCESS) {
        const auto candidate = std::filesystem::path{steam_path} / L"steamapps" / L"common" / L"SteamVR" / L"bin" / L"win64" / L"openvr_api.dll";
        if (std::filesystem::exists(candidate)) {
            return candidate;
        }
    }

    return L"openvr_api.dll";
}

} // namespace

bool OpenVRRuntime::load_api() {
    if (m_module != nullptr) {
        return true;
    }

    const auto path = find_openvr_dll();
    m_module = LoadLibraryW(path.c_str());
    if (m_module == nullptr) {
        log::write(log::Level::Warning, "OpenVR loader was not found; continuing in Vulkan pass-through mode");
        return false;
    }

    m_init_internal = reinterpret_cast<InitInternalFn>(GetProcAddress(m_module, "VR_InitInternal2"));
    m_shutdown_internal = reinterpret_cast<ShutdownInternalFn>(GetProcAddress(m_module, "VR_ShutdownInternal"));
    m_get_generic_interface = reinterpret_cast<GetGenericInterfaceFn>(GetProcAddress(m_module, "VR_GetGenericInterface"));
    if (m_init_internal == nullptr || m_shutdown_internal == nullptr || m_get_generic_interface == nullptr) {
        log::write(log::Level::Error, "openvr_api.dll is missing a required public entry point");
        FreeLibrary(m_module);
        m_module = nullptr;
        return false;
    }
    return true;
}

bool OpenVRRuntime::initialize() {
    if (m_ready) {
        return true;
    }
    if (!load_api()) {
        return false;
    }

    vr::EVRInitError error = vr::VRInitError_None;
    m_init_internal(&error, vr::VRApplication_Scene, nullptr);
    if (error != vr::VRInitError_None) {
        log::write(log::Level::Warning, "SteamVR rejected DetroitVR scene initialization; continuing in pass-through mode");
        return false;
    }

    m_system = static_cast<vr::IVRSystem*>(m_get_generic_interface(vr::IVRSystem_Version, &error));
    if (error != vr::VRInitError_None || m_system == nullptr) {
        log::write(log::Level::Error, "SteamVR did not expose IVRSystem");
        shutdown();
        return false;
    }
    m_compositor = static_cast<vr::IVRCompositor*>(m_get_generic_interface(vr::IVRCompositor_Version, &error));
    if (error != vr::VRInitError_None || m_compositor == nullptr) {
        log::write(log::Level::Error, "SteamVR did not expose IVRCompositor");
        shutdown();
        return false;
    }

    m_compositor->SetTrackingSpace(vr::TrackingUniverseStanding);
    m_ready = true;
    log::write(log::Level::Info, "OpenVR scene runtime initialized; Vulkan requirements will be merged into Detroit device creation");
    return true;
}

VkPhysicalDevice OpenVRRuntime::output_physical_device(VkInstance application_instance) const {
    if (!m_ready || m_system == nullptr || application_instance == VK_NULL_HANDLE) {
        return VK_NULL_HANDLE;
    }
    uint64_t device_value{};
    m_system->GetOutputDevice(&device_value, vr::TextureType_Vulkan, reinterpret_cast<VkInstance_T*>(application_instance));
    return reinterpret_cast<VkPhysicalDevice>(device_value);
}

void OpenVRRuntime::shutdown() {
    m_owned_vulkan_bridge.shutdown();
    if (m_ready && m_shutdown_internal != nullptr) {
        m_shutdown_internal();
    }
    m_ready = false;
    m_system = nullptr;
    m_compositor = nullptr;
    m_instance = VK_NULL_HANDLE;
    m_physical_device = VK_NULL_HANDLE;
    m_device = VK_NULL_HANDLE;
    m_queue = VK_NULL_HANDLE;
    m_device_match_checked = false;
    m_device_matches_hmd = false;
    m_preview_validation_logged = false;
    m_preview_failure_logged = false;
    m_owned_smoke_logged = false;
    if (m_module != nullptr) {
        FreeLibrary(m_module);
        m_module = nullptr;
    }
}

std::vector<std::string> OpenVRRuntime::parse_extension_list(const std::string& extensions) const {
    std::istringstream stream{extensions};
    std::vector<std::string> result;
    for (std::string extension; stream >> extension;) {
        result.push_back(std::move(extension));
    }
    return result;
}

std::vector<std::string> OpenVRRuntime::required_instance_extensions() const {
    if (!m_ready) {
        return {};
    }
    const auto count = m_compositor->GetVulkanInstanceExtensionsRequired(nullptr, 0);
    if (count == 0) {
        return {};
    }
    std::string extensions(count, '\0');
    m_compositor->GetVulkanInstanceExtensionsRequired(extensions.data(), static_cast<uint32_t>(extensions.size()));
    return parse_extension_list(extensions);
}

std::vector<std::string> OpenVRRuntime::required_device_extensions(VkPhysicalDevice physical_device) const {
    if (!m_ready) {
        return {};
    }
    const auto count = m_compositor->GetVulkanDeviceExtensionsRequired(reinterpret_cast<VkPhysicalDevice_T*>(physical_device), nullptr, 0);
    if (count == 0) {
        return {};
    }
    std::string extensions(count, '\0');
    m_compositor->GetVulkanDeviceExtensionsRequired(reinterpret_cast<VkPhysicalDevice_T*>(physical_device), extensions.data(), static_cast<uint32_t>(extensions.size()));
    return parse_extension_list(extensions);
}

void OpenVRRuntime::bind_vulkan(
    VkInstance instance,
    VkPhysicalDevice physical_device,
    VkDevice device,
    VkQueue queue,
    uint32_t queue_family,
    PFN_vkGetPhysicalDeviceProperties2 get_physical_device_properties2) {
    const bool changed = m_instance != instance || m_physical_device != physical_device ||
                         m_device != device || m_queue != queue || m_queue_family != queue_family ||
                         m_get_physical_device_properties2 != get_physical_device_properties2;
    m_instance = instance;
    m_physical_device = physical_device;
    m_device = device;
    m_queue = queue;
    m_queue_family = queue_family;
    m_get_physical_device_properties2 = get_physical_device_properties2;
    if (changed) {
        m_device_match_checked = false;
        m_preview_failure_logged = false;
        m_preview_validation_logged = false;
    }
}

bool OpenVRRuntime::physical_device_matches_hmd(VkPhysicalDevice physical_device) const {
    if (!m_ready || physical_device == VK_NULL_HANDLE) {
        return false;
    }
    // WMR's SteamVR driver can hang while answering GetOutputDevice from an
    // already-running Vulkan game. This preview is explicitly opt-in and has
    // the required Vulkan extensions, so let IVRCompositor::Submit perform
    // the authoritative validation instead of triggering that bad query path.
    return true;
}

bool OpenVRRuntime::wait_get_poses() {
    if (!m_ready || m_compositor == nullptr) {
        return false;
    }
    return m_compositor->WaitGetPoses(m_render_poses.data(), static_cast<uint32_t>(m_render_poses.size()), m_game_poses.data(), static_cast<uint32_t>(m_game_poses.size())) == vr::VRCompositorError_None;
}

bool OpenVRRuntime::submit_monoscopic_preview(VkImage image, VkExtent2D extent, VkFormat format) {
    if (!m_ready || m_compositor == nullptr || image == VK_NULL_HANDLE || m_instance == VK_NULL_HANDLE ||
        m_physical_device == VK_NULL_HANDLE || m_device == VK_NULL_HANDLE || m_queue == VK_NULL_HANDLE) {
        return false;
    }

    if (!m_device_match_checked) {
        m_device_matches_hmd = physical_device_matches_hmd(m_physical_device);
        m_device_match_checked = true;
        if (!m_preview_validation_logged) {
            log::write(m_device_matches_hmd ? log::Level::Info : log::Level::Warning,
                m_device_matches_hmd
                    ? "OpenVR preview will let IVRCompositor validate Detroit's Vulkan device"
                    : "OpenVR preview has no usable Detroit Vulkan device");
            m_preview_validation_logged = true;
        }
    }
    if (!m_device_matches_hmd) {
        return false;
    }

    // OpenVR consumes the game-owned VkImage directly. This is explicitly a
    // smoke-test presentation path, so both eyes receive the same image and
    // Detroit's desktop swapchain remains completely untouched.
    vr::VRVulkanTextureData_t vulkan_texture{};
    vulkan_texture.m_nImage = reinterpret_cast<uint64_t>(image);
    vulkan_texture.m_pDevice = reinterpret_cast<VkDevice_T*>(m_device);
    vulkan_texture.m_pPhysicalDevice = reinterpret_cast<VkPhysicalDevice_T*>(m_physical_device);
    vulkan_texture.m_pInstance = reinterpret_cast<VkInstance_T*>(m_instance);
    vulkan_texture.m_pQueue = reinterpret_cast<VkQueue_T*>(m_queue);
    vulkan_texture.m_nQueueFamilyIndex = m_queue_family;
    vulkan_texture.m_nWidth = extent.width;
    vulkan_texture.m_nHeight = extent.height;
    vulkan_texture.m_nFormat = static_cast<uint32_t>(format);
    vulkan_texture.m_nSampleCount = 1;

    vr::Texture_t texture{&vulkan_texture, vr::TextureType_Vulkan, vr::ColorSpace_Auto};
    constexpr vr::VRTextureBounds_t bounds{0.0F, 0.0F, 1.0F, 1.0F};
    if (!wait_get_poses()) {
        if (!m_preview_failure_logged) {
            log::write(log::Level::Warning, "OpenVR monoscopic preview could not acquire poses; preview submission is waiting for SteamVR");
            m_preview_failure_logged = true;
        }
        return false;
    }

    const auto left = m_compositor->Submit(vr::Eye_Left, &texture, &bounds);
    const auto right = m_compositor->Submit(vr::Eye_Right, &texture, &bounds);
    if (left != vr::VRCompositorError_None || right != vr::VRCompositorError_None) {
        if (m_preview_failure_logged) {
            return false;
        }
        std::ostringstream stream;
        stream << "OpenVR monoscopic preview submit failed left=" << left << " right=" << right;
        log::write(log::Level::Warning, stream.str());
        m_preview_failure_logged = true;
        return false;
    }
    m_compositor->PostPresentHandoff();
    return true;
}

bool OpenVRRuntime::submit_owned_vulkan_smoke(VkExtent2D extent, VkFormat format, const std::string& expected_output_uuid) {
    if (!m_ready || m_system == nullptr || m_compositor == nullptr) {
        return false;
    }
    if (!m_owned_vulkan_bridge.ensure_smoke_image(
            m_system, m_compositor, required_instance_extensions(), expected_output_uuid, extent, format)) {
        return false;
    }
    if (!wait_get_poses()) {
        if (!m_preview_failure_logged) {
            log::write(log::Level::Warning, "OpenVR owned-image smoke test could not acquire poses");
            m_preview_failure_logged = true;
        }
        return false;
    }
    const auto submitted = m_owned_vulkan_bridge.submit_smoke(m_compositor);
    if (submitted && !m_owned_smoke_logged) {
        log::write(log::Level::Info,
            "OpenVR-owned Vulkan smoke image is submitting to both eyes; this validates the SteamVR device path before shared-image copying");
        m_owned_smoke_logged = true;
    }
    return submitted;
}

bool OpenVRRuntime::prepare_scene_copy(
    const GameVulkanCopyContext& game,
    VkExtent2D extent,
    VkFormat format,
    const std::string& expected_output_uuid) {
    return m_ready && m_system != nullptr && m_compositor != nullptr &&
        m_owned_vulkan_bridge.ensure_smoke_image(
            m_system, m_compositor, required_instance_extensions(), expected_output_uuid, extent, format) &&
        m_owned_vulkan_bridge.prepare_scene_copy(game, extent, format);
}

bool OpenVRRuntime::copy_scene_from_game(VkImage source_image, uint32_t wait_count, const VkSemaphore* wait_semaphores) {
    return m_owned_vulkan_bridge.copy_scene_from_game(source_image, wait_count, wait_semaphores);
}

VkSemaphore OpenVRRuntime::scene_copy_ready_semaphore() const {
    return m_owned_vulkan_bridge.scene_copy_ready_semaphore();
}

bool OpenVRRuntime::wait_for_scene_copy() const {
    return m_owned_vulkan_bridge.wait_for_scene_copy();
}

bool OpenVRRuntime::submit_copied_scene() {
    return m_ready && m_compositor != nullptr && wait_get_poses() && m_owned_vulkan_bridge.submit_copied_scene(m_compositor);
}

const vr::TrackedDevicePose_t& OpenVRRuntime::hmd_pose() const {
    return m_render_poses[vr::k_unTrackedDeviceIndex_Hmd];
}

} // namespace detroitvr
