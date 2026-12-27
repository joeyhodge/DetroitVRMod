#pragma once
#include "common/StockTextureQuality.hpp"

#include "common/Config.hpp"
#include "engine/PrivateCameraDisplayRoute.hpp"
#include "engine/QuanticCameraProbe.hpp"
#include "engine/QuanticCoherentStereoBridge.hpp"
#include "engine/HeadTrackingMouseBridge.hpp"
#include "engine/QuanticRendererBridgeProbe.hpp"
#include "engine/QuanticSequentialStereoBridge.hpp"
#include "engine/QuanticVrMode.hpp"
#include "engine/PrivateCameraRecordingOwner.hpp"
#include "engine/PrivateCameraResources.hpp"
#include "engine/PrivateCameraConsumers.hpp"
#include "engine/PrivateCameraLiveStream.hpp"
#include "engine/PrivateCameraPackedSubmit.hpp"
#include "engine/PrivateNativeRecorder.hpp"
#include "engine/PrivateNativeRouteEvidence.hpp"
#include "engine/StockNativeEyeProbe.hpp"
#include "engine/StockAfrCamera.hpp"
#include "engine/PrivatePackedWriterCache.hpp"
#include "engine/PrivateCameraImageDependencies.hpp"
#include "engine/VulkanCameraBindingProbe.hpp"
#include "engine/VulkanDepthProbe.hpp"
#include "engine/VulkanQuanticOutputProbe.hpp"
#include "engine/VulkanSameFrameStereoBridge.hpp"
#include "engine/VulkanUiOverlayProbe.hpp"
#include "runtime/OpenXRRuntime.hpp"
#include "runtime/DeferredRuntimeStartup.hpp"
#include "runtime/LiveControls.hpp"
#include "runtime/StereoFrameCoordinator.hpp"
#include "runtime/CameraSwapchainIdentity.hpp"
#include "runtime/OpenVRRuntime.hpp"

#include <vulkan/vk_layer.h>

#include <memory>
#include <mutex>
#include <atomic>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace detroitvr {

struct PrivateNativeEyeRequest;

struct InstanceState {
    VkInstance instance{};
    PFN_vkGetInstanceProcAddr next_get_instance_proc_addr{};
    uint32_t api_version{};
    unsigned output_height{};
};

struct DeviceState {
    VkInstance instance{};
    VkDevice device{};
    VkPhysicalDevice physical_device{};
    VkPhysicalDeviceMemoryProperties memory_properties{};
    gpu::Access gpu_access{};
    std::vector<VkQueueFamilyProperties> stock_sync_families;
    bool precise_coverage_enabled{};
    bool independent_blend_enabled{};
    PFN_vkGetDeviceProcAddr next_get_device_proc_addr{};
    PFN_vkSetDeviceLoaderData set_loader_data{};
    PFN_vkDestroyDevice destroy_device{};
    PFN_vkGetDeviceQueue get_device_queue{};
    PFN_vkGetDeviceQueue2 get_device_queue2{};
    PFN_vkCreateSwapchainKHR create_swapchain{};
    PFN_vkDestroySwapchainKHR destroy_swapchain{};
    PFN_vkGetSwapchainImagesKHR get_swapchain_images{};
    PFN_vkAcquireNextImageKHR acquire_next_image{};
    PFN_vkQueuePresentKHR queue_present{};
    bool output_scaling{};
    unsigned output_height{};
    StockTextureQuality textures{};
};

struct QueueState {
    VkDevice device{};
    uint32_t family{};
    uint32_t index{};
};

struct SwapchainState {
    VkDevice device{};
    VkExtent2D extent{};
    VkFormat format{VK_FORMAT_UNDEFINED};
    VkSurfaceKHR surface{};
    VkImageUsageFlags usage{};
    std::vector<VkImage> images{};
    CameraSwapchainIdentity camera_identity;
};

class LayerState {
public:
    static LayerState& instance();
    ~LayerState();

    const Config& config();
    bool stock_center_depth() const noexcept {return m_stock_center_depth;}
    OpenVRRuntime& openvr();
    bool ensure_openvr();
    OpenXRRuntime* openxr_if_started() noexcept;
    StereoRuntime* stereo_if_started() noexcept { return openxr_if_started(); }
    void request_openxr_startup_after_present() noexcept;
    void apply_openxr_live_controls();
    void apply_quantic_coherent_stereo();
    void apply_engine_vr_mode();
    void apply_openxr_head_tracking();
    void apply_camera_system_probe();
    void apply_renderer_bridge_probe();
    void apply_synchronized_sequential_stereo();
    void apply_vulkan_camera_binding_probe();
    void apply_ui_overlay_probe();
    QuanticCoherentStereoBridge& quantic_coherent_stereo();
    QuanticRendererBridgeProbe& renderer_bridge_probe();
    QuanticSequentialStereoBridge& synchronized_sequential_stereo();
    VulkanCameraBindingProbe& camera_binding_probe();
    PrivateCameraRecordingOwner& private_camera_recordings() { return m_private_camera_recordings; }
    PrivateCameraResources& private_camera_resources() { return m_private_camera_resources; }
    PrivateCameraConsumers& private_camera_consumers() { return m_private_camera_consumers; }
    PrivateCameraLiveStream& private_camera_live_stream() { return m_private_camera_live_stream; }
    StereoFrameCoordinator& stereo_frames() { return m_stereo_frames; }
    void prepare_private_camera_command(VkCommandBuffer command, VkPipelineBindPoint point) noexcept;
    void capture_private_packed_writer(VkDevice device,VkPipeline pipeline,const VkGraphicsPipelineCreateInfo&) noexcept;
    PrivatePackedWriterCache& private_packed_writers() noexcept {return m_private_packed_writers;}
    bool dispatch_private_camera_compute(VkCommandBuffer command,std::array<uint32_t,3> groups,
        PrivateCameraResources::HostReader read) noexcept;
    bool install_private_native_route(PrivateNativeRecorder::Route route,PrivateCameraPackedSubmit::Source source);
    std::optional<PrivateCameraPackedSubmit::Request> select_private_packed_submit(
        const PrivateCameraResources::Submission& pending,const PrivateCameraImageLineage::Camera& camera,
        PrivateCameraResources::HostReader read) noexcept;
    bool defer_private_packed_world(VkCommandBuffer command) noexcept;
    bool defer_private_reflection_tail(VkCommandBuffer command) noexcept;
    bool admit_private_native_eye(const PrivateNativeEyeRequest& request,const NativeLateEyeFrustum::AppliedEye& native) noexcept;
    void cancel_private_native_history(const CameraRenderReceipt& camera) noexcept {
        m_private_native_recorder.cancel(camera.engine_frame,camera.pose);
    }
    void cancel_rejected_private_camera_frame() noexcept;
    void observe_private_image_dependencies() noexcept;
    void record_stock_matrix_sync(VkCommandBuffer command,PrivateCameraResources::HostReader read,
        PFN_vkCmdPipelineBarrier barrier) noexcept;
    void retire_private_alpha_image(VkImage image) noexcept;
    void reset_private_image_dependencies() noexcept;
    PrivateCameraImageDependencies::Report private_image_dependencies_report();
    std::optional<PrivateCameraCopySource> observe_private_display_present(VkQueue queue,
        const PrivateCameraResources::Submission::Acquisition& target, std::span<const VkSemaphore> waits,
        bool private_requested,bool exact_boundary,std::optional<PrivateNativeRouteEvidence::Prediction>& prediction,
        const std::optional<StockAfrCamera::Target>& stock_target,
        std::optional<StockAfrCamera::Ready>& stock_result) noexcept;
    StockAfrCamera& stock_afr_camera() noexcept {return m_stock_afr_camera;}
    uint64_t begin_private_native_present() noexcept {return m_private_present_ticket.fetch_add(1)+1;}
    void finish_private_native_present(uint64_t ticket,std::optional<PrivateNativeRouteEvidence::Prediction> prediction,VkResult result) noexcept;
    void note_stock_probe_present(const CameraSwapchainAcquisition& image, VkSwapchainKHR swapchain,
        uint32_t waits, VkResult result) noexcept;
    VulkanSameFrameStereoBridge& same_frame_stereo();
    VulkanUiOverlayProbe& ui_overlay_probe();
    VulkanDepthProbe& depth_probe();
    VulkanQuanticOutputProbe& quantic_output_probe();

    void add_instance(InstanceState state, bool primary);
    std::shared_ptr<InstanceState> get_instance(VkInstance instance);
    VkInstance latest_instance();
    bool has_observed_instance();
    void remove_instance(VkInstance instance);

    void add_device(DeviceState state, bool primary);
    std::shared_ptr<DeviceState> get_device(VkDevice device);
    uint64_t device_dispatch_generation() const noexcept {
        return m_device_dispatch_generation.load(std::memory_order_acquire);
    }
    VkDevice device_for_dispatchable(const void* handle);
    bool has_primary_device();
    bool is_primary_device(VkDevice device);
    VkDevice primary_device();
    void remove_device(VkDevice device);

    void add_queue(VkQueue queue, QueueState state);
    std::shared_ptr<QueueState> get_queue(VkQueue queue);
    std::optional<std::pair<VkQueue, QueueState>>
        primary_queue_for_device(VkDevice device);

    void add_swapchain(VkSwapchainKHR swapchain, SwapchainState state);
    std::shared_ptr<const SwapchainState> get_swapchain(VkSwapchainKHR swapchain);
    void set_swapchain_images(VkSwapchainKHR swapchain, std::span<const VkImage> images, VkResult result);
    void acquired_swapchain_image(VkSwapchainKHR swapchain, uint32_t index, VkResult result);
    void snapshot_private_acquisitions(VkDevice device, PrivateCameraResources::Submission& submission) noexcept;
    void begin_swapchain_present(VkSwapchainKHR swapchain, uint32_t index);
    void note_scene_zone_present() noexcept;
    bool recorder_profiling_requested() const noexcept;
    bool scene_zone_tracing() const noexcept;
    void remove_swapchain(VkSwapchainKHR swapchain);

    void enter_openvr_runtime_call();
    void leave_openvr_runtime_call();
    bool is_auxiliary_runtime_call() const;

private:
    static void CALLBACK initialize_openxr_on_worker(PTP_CALLBACK_INSTANCE, void*) noexcept;
    static void CALLBACK poll_gamepads_on_worker(PTP_CALLBACK_INSTANCE, void*) noexcept;
    void queue_preferences_locked() noexcept;
    static void CALLBACK write_preferences(PTP_CALLBACK_INSTANCE, void*) noexcept;
    uint32_t take_gamepad_actions_locked(bool focused) noexcept;
    bool load_private_camera_dispatch(VkDevice device);
    Config m_config{};
    PrivateCameraRecordingOwner m_private_camera_recordings{};
    PrivateCameraResources m_private_camera_resources{};
    PrivateCameraConsumers m_private_camera_consumers{};
    PrivateCameraLiveStream m_private_camera_live_stream{};
    PrivateNativeRecorder m_private_native_recorder{};
    StockNativeEyeProbe m_stock_eye_probe{};
    StockAfrCamera m_stock_afr_camera{};
    struct StockEyeObservation {
        std::optional<PrivateNativeRouteEvidence::StockWitness> witness;
        std::optional<CameraRenderLease> lease;
        PrivateNativeRouteEvidence evidence;
        bool matrix_sync{};
        StockHudLens hud{};
        bool hud_claimed{};
        bool live() const noexcept {return witness && lease && lease->current();}
        void reset() {witness.reset();lease.reset();evidence.reset();matrix_sync=false;hud={};hud_claimed=false;}
    };
    std::array<StockEyeObservation,4> m_stock_eye_observations; // Two pairs; indexed by exact preparation under resource lock.
    std::optional<PrivateNativeRouteEvidence::StockWitness> m_stock_gpu_witness; // Resource lock.
    unsigned m_stock_gpu_presents{};
    unsigned m_stock_taa_windows{};
    bool m_stock_matrix_sync_recorded{};
    std::atomic_uint64_t m_stock_eye_trigger_poll{};
    std::atomic_bool m_stock_eye_triggered{};
    PrivateNativeRouteEvidence m_private_route_evidence;
    std::atomic<uint64_t> m_private_present_ticket{};
    std::optional<PrivateNativeRouteEvidence::Prediction> m_private_prediction;
    uint64_t m_private_route_cut{};
    std::shared_ptr<PrivateCameraPackedZone> m_private_route_zone;
    std::optional<PrivateCameraPackedZone::Eye> m_private_zone_eye;
    bool m_private_route_shader_checked{};
    std::shared_ptr<const std::vector<uint32_t>> m_private_route_shader;
    std::optional<PrivateCameraPackedSubmit::Request> private_zone_request(const PrivateCameraResources&,
        const PrivateCameraResources::Submission&,const PrivateCameraImageLineage::Camera&);
    std::shared_ptr<const PrivateCameraPackedSubmit::Source> m_private_packed_source;
    PrivateCameraGpuDispatch m_private_camera_dispatch{};
    PrivatePackedWriterCache m_private_packed_writers{};
    PrivateCameraImageDependencies m_private_image_dependencies{};
    PrivateCameraImageDependencies::Report m_private_image_dependency_report{};
    PrivateCameraImageDependencies::Report m_private_preceding_color{};
    bool m_logged_walking_draw{};
    bool m_logged_density_dispatch{};
    uint64_t m_private_display_samples{};
    std::array<PrivateNativeRouteEvidence::SubmitRejection,24> m_private_world_rejections{};
    size_t m_private_world_rejection_count{};
    uint64_t m_private_depth_diagnostics_seen{};
    int m_private_display_status{-1};
    std::string_view m_private_display_stage;
    OpenVRRuntime m_openvr{};
    OpenXRRuntime m_openxr{};
    DeferredRuntimeStartup m_openxr_startup{};
    std::atomic<uint64_t> m_openxr_startup_tick{};
    std::atomic_bool m_openxr_pending_logged{};
    LiveControls m_live_controls{};
    bool m_stock_center_depth{};
    uint8_t m_eye_scale{100};
    std::filesystem::path m_preference_path;
    std::optional<StockPreferences> m_pending_preferences;
    bool m_preference_writer{};
    std::mutex m_live_controls_mutex{};
    uint64_t m_pad_focus_until{}, m_pad_next_probe{};
    uint32_t m_pad_actions{};
    uint64_t m_lb_until{};
    bool m_pad_polling{}, m_pad_reset{};
    StereoFrameCoordinator m_stereo_frames{};
    HeadTrackingMouseBridge m_head_tracking_mouse_bridge{};
    QuanticCameraProbe m_quantic_camera_probe{};
    QuanticCoherentStereoBridge m_quantic_coherent_stereo{};
    QuanticRendererBridgeProbe m_renderer_bridge_probe{};
    QuanticSequentialStereoBridge m_synchronized_sequential_stereo{};
    VulkanCameraBindingProbe m_vulkan_camera_binding_probe{};
    VulkanSameFrameStereoBridge m_vulkan_same_frame_stereo{};
    VulkanUiOverlayProbe m_vulkan_ui_overlay_probe{};
    VulkanDepthProbe m_vulkan_depth_probe{};
    VulkanQuanticOutputProbe m_vulkan_quantic_output_probe{};
    QuanticVrMode m_quantic_vr_mode{};
    std::atomic<bool> m_config_loaded{};
    std::mutex m_mutex{};
    std::unordered_map<VkInstance, std::shared_ptr<InstanceState>> m_instances{};
    VkInstance m_primary_instance{};
    std::unordered_map<VkDevice, std::shared_ptr<DeviceState>> m_devices{};
    std::atomic_uint64_t m_device_dispatch_generation{1};
    std::atomic<VkDevice> m_primary_device{};
    std::unordered_map<VkQueue, std::shared_ptr<QueueState>> m_queues{};
    std::unordered_map<VkSwapchainKHR, std::shared_ptr<SwapchainState>> m_swapchains{};
    uint64_t m_swapchain_generation{}, m_acquire_sequence{};
    std::atomic_uint32_t m_openvr_runtime_call_depth{};
};

VkLayerInstanceCreateInfo* find_instance_link_info(const VkInstanceCreateInfo* create_info);
VkLayerDeviceCreateInfo* find_device_layer_info(const VkDeviceCreateInfo* create_info, VkLayerFunction function);
std::vector<const char*> merge_extensions(uint32_t count, const char* const* existing, const std::vector<std::string>& required);

} // namespace detroitvr
