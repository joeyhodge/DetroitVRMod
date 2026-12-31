#pragma once

#include "runtime/StereoRuntime.hpp"
#include "runtime/StockEyeContinuity.hpp"
#include "runtime/StockEyeResolve.hpp"
#include "runtime/StockFraming.hpp"
#include "runtime/StockPresentation.hpp"
#include "runtime/StockMono.hpp"
#include "runtime/StockPosePrediction.hpp"
#include "runtime/StockSettingsMenu.hpp"

#ifndef XR_USE_PLATFORM_WIN32
#define XR_USE_PLATFORM_WIN32
#endif
#ifndef XR_USE_GRAPHICS_API_VULKAN
#define XR_USE_GRAPHICS_API_VULKAN
#endif

#include <Windows.h>
#include "runtime/StockAtlasExport.hpp"
#include <unknwn.h>
#include <vulkan/vulkan.h>
#include "runtime/StockGpuTiming.hpp"

#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include "runtime/StockXrActions.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace detroitvr {
namespace gpu { struct Lane; struct Handoff; }

struct OpenXRStereoView {
    XrPosef pose{};
    XrVector3f head_position{};
    XrVector3f eye_offset{};
    XrFovf fov{};
    XrViewStateFlags state_flags{};
    uint64_t sequence{};
};

// Owns an OpenXR session independent of Detroit's renderer. On WMR, the
// OpenXR-Vk-D3D12 API layer supplies the Vulkan-to-D3D12 graphics bridge.
class OpenXRRuntime final : public StereoRuntime {
public:
    bool initialize(uint8_t eye_scale=100);
    void shutdown();
    bool submit_smoke();
    // This deliberately slow staging path proves that Detroit's real scene
    // reaches WMR before we introduce cross-device external-memory sharing.
    bool prepare_scene_copy(const GameVulkanCopyContext& game, VkExtent2D extent, VkFormat format);
    bool capture_scene_from_game(
        VkImage source_image,
        uint32_t wait_count,
        const VkSemaphore* wait_semaphores,
        bool signal_present_ready = true);
    bool capture_scene_from_game_for_eye(
        VkImage source_image,
        uint32_t wait_count,
        const VkSemaphore* wait_semaphores,
        uint32_t eye,
        bool signal_present_ready = true);
    VkSemaphore scene_copy_ready_semaphore() const;
    bool submit_captured_scene();
    bool submit_captured_sequential_scene();
    bool submit_captured_private_scene();
    // UI/loading presentation without requiring a captured world. Never
    // consumes Detroit waits or ends another native frame's XR reservation.
    bool submit_ui_only_frame(bool nonblocking_without_ui=false);
    // Snapshot both eyes together BEFORE camera recording. Captured images
    // later carry this value, never whatever pose is newest at Present.
    bool sample_private_camera_pose(CameraRenderPose& output);
    // Explicit early scheduling opt-in. Must run before native camera/culling
    // without game/resource locks. It can throttle in xrWaitFrame, but never
    // waits behind the present/GPU-copy lock. One outstanding reservation;
    // repeated matching keys reuse it, other keys cannot steal it.
    // Does not initialize a runtime, select a main camera or enable stereo.
    bool begin_private_camera_frame(const CameraFrameKey& key, CameraRenderPose& output,
        CameraRenderCadence cadence = CameraRenderCadence::AlternateSimulation);
    bool begin_stock_camera_frame(const CameraFrameKey& key,CameraRenderPose& output,StockFraming* framing=nullptr,
        bool defer_left=false) override;
    void stock_missed_tick(const CameraFrameKey& key,bool eligible) noexcept override;
    void note_stock_cut(StockCut reason) noexcept override {
        if(m_experience.load().comfort==3 &&
           (reason==StockCut::Rotation || reason==StockCut::Translation || reason==StockCut::History))
            m_comfort.cut(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
        if(reason>StockCut::None && reason<StockCut::Count)
            m_stock_cuts[static_cast<size_t>(reason)].fetch_add(1,std::memory_order_relaxed);
    }
    void note_stock_travel(uint32_t eye) noexcept override {
        if(eye<2) m_stock_travel[eye].fetch_add(1,std::memory_order_relaxed);
    }
    void note_stock_translation_cut(bool adjacent,bool reference) noexcept override {
        // Missing adjacent samples and a failed motion fit need different
        // fixes. Never infer camera travel from the distance alone.
        auto& counter=!adjacent ? m_stock_cut_gap : !reference ? m_stock_cut_seed : m_stock_cut_motion;
        counter.fetch_add(1,std::memory_order_relaxed);
    }
    // Diagnostics only: join the recorded draws to timely submitted pairs,
    // not to every attempted eye (which would include expired leases).
    void note_stock_grade(uint64_t pair,uint32_t eye,bool immediate) noexcept override {
        if(!pair || eye>1) return;
        auto& mark=m_stock_hud_marks[pair%m_stock_hud_marks.size()][eye];
        mark.grade.store(pair,std::memory_order_relaxed);
        if(immediate) mark.immediate.store(pair,std::memory_order_relaxed);
    }
    void note_stock_subtitle(uint64_t pair,uint32_t eye,uint32_t band=0) noexcept override {
        if(!pair || eye>1) return;
        auto& mark=m_stock_hud_marks[pair%m_stock_hud_marks.size()][eye];
        mark.band.store((pair<<32)|band,std::memory_order_relaxed);
        mark.subtitle.store(pair,std::memory_order_release);
    }
    // The held input never selects a camera or a layer.
    void stock_motion_input(LiveControls::Input& input) const noexcept override {
        m_motion.read(input);
        input.game_panel=m_dismiss_screen.exchange(false);
    }
    void stock_inspection_input(bool held) noexcept override {
        m_stock_rmb.store(held,std::memory_order_relaxed);
    }
    StockFraming cycle_stock_framing(bool backwards=false) noexcept override;
    StockHudTuning stock_hud_tuning() const noexcept override {
        return m_stock_hud_tuning.load(std::memory_order_relaxed);
    }
    void update_stock_menu(const LiveControls::Update& input) noexcept override {
        // One camera sample per pair, even if a profile switches both lens and scale.
        auto old=m_stock_camera.load();
        CameraRequest requested;
        do {
            requested=old;
            if(input.restore_framing && input.framing<=StockFraming::Wide) requested.framing=input.framing;
            requested.set(input.camera);
        } while(requested!=old && !m_stock_camera.compare_exchange_weak(old,requested));
        if(input.hud_controls)
            m_stock_hud_tuning.store(input.effective_hud(),std::memory_order_relaxed);
        m_dialogue_reader.store(input.reader && !input.inspect,std::memory_order_relaxed);
        if(input.experience.valid() && input.hud_controls) {
            auto x=input.experience;
            if(input.manual_comfort) x.comfort=0;
            if(m_experience.load().comfort!=x.comfort) m_comfort.reset();
            m_experience.store(x);
            m_screen.store(StockScreen{int8_t(input.document ? 1 : input.theater ? 2 : 0),
                x.zoom,x.distance,x.height,x.follow,input.pan_x,input.pan_y});
        }
        if(input.detail.valid()) m_detail.store(input.detail,std::memory_order_relaxed);
        const bool visible=input.menu_open || input.performance;
        const bool diagnostics=input.menu_open && input.page==LiveControls::Page::Headset;
        const auto measure=input.performance || diagnostics;
        const bool changed=m_performance_requested.exchange(measure,std::memory_order_relaxed)!=measure;
        const bool opened=!m_stock_menu_requested.exchange(visible,std::memory_order_relaxed) && visible;
        const bool switched=m_last_settings_visible.exchange(input.menu_open)!=input.menu_open;
        if(visible && (opened || changed || switched)) {
            if(input.menu_open) m_stock_menu_opens.fetch_add(1,std::memory_order_relaxed);
            m_settings_open_serial.fetch_add(1,std::memory_order_relaxed);
        }
        m_motion.configure(input,m_settings_open_serial.load(std::memory_order_relaxed));
        StockPerformance values{};
        HeadsetInfo device{};
        if(measure || (input.menu_open && input.page==LiveControls::Page::Rendering)) {
            std::unique_lock lock{m_stats_mutex,std::try_to_lock};
            if(!lock) return;
            values=m_stats;
            if(diagnostics) {
                device=m_headset;
                device.predicted_hz_x10=m_predicted_hz.load(std::memory_order_relaxed);
                device.refresh_hz_x10=m_refresh_hz.load(std::memory_order_relaxed);
            }
        }
        m_stock_menu.update(input,requested.framing,values,device);
    }
    // Cancel only this reservation. A delayed/uncorrelated Present cannot end
    // a newer native frame merely because it has no accepted scene receipt.
    bool abandon_private_camera_frame(const CameraRenderPose& pose, uint64_t engine_frame,bool nonblocking=false,
        bool right_image_conflict=false) override;
    std::optional<CameraRenderLease> claim_private_camera_eye(const CameraFrameKey& key,const CameraRenderPose& pose,
        CameraRenderCadence cadence,uint32_t eye) noexcept;
    // Advance to the right eye only if the previous left image was actually
    // copied by this runtime, in the same camera/cut and a verified frame interval.
    std::optional<AlternateEye> claim_private_alternate_eye(const CameraFrameKey& key,const CameraRenderPose& pose,
        uint64_t owner,uint64_t generation,uint64_t cut,VkQueue queue,VkSwapchainKHR swapchain,
        uint64_t swapchain_generation,uint32_t width,uint32_t height,uint32_t format,
        CameraLeaseDomain domain = CameraLeaseDomain::OpenXR, uint64_t previous_acquire = 0,
        CameraRenderPose* cut_restart = nullptr) noexcept override;
    // CPU preparation must not wait behind frame submission/GPU completion.
    // Copies an existing atomic LocateViews result; never starts/advances XR.
    bool try_snapshot_private_camera_pose(CameraRenderPose& output);
    // Input threads only queue. The next unreserved XR frame retires old poses/
    // eye images and establishes a baseline from fresh, valid tracking.
    void request_recenter() noexcept override;
    PrivateSceneCaptureResult capture_scene_from_game_for_render(VkImage source_image,
        uint32_t wait_count, const VkSemaphore* wait_semaphores,
        const CameraRenderReceipt& receipt);
    StockCopySubmission queue_stock_eye_copy(const GameVulkanCopyContext& game,VkImage source_image,
        uint32_t wait_count,const VkSemaphore* waits,const CameraRenderReceipt& receipt,bool spectator_left=false) override;
    enum class StockFrameKind { Panel, Recovery, World, SpectatorOnly };
    StockCopySubmission queue_stock_panel_copy(const GameVulkanCopyContext&,const StockDisplayImage&,
        uint32_t wait_count,const VkSemaphore* waits,bool recovery,uint64_t spectator_cut=0) override;
    StockCopySubmission queue_stock_spectator(const GameVulkanCopyContext&,const StockDisplayImage&,
        uint32_t wait_count,const VkSemaphore* waits,uint64_t cut,uint64_t right_pair=0,bool world_gap=false,
        uint64_t dropped_left=0) override;
    void release_stock_swapchain(VkDevice device,VkSwapchainKHR swapchain) override;
    bool hold_stock_world() noexcept override {
        if(!m_stock_world_visible.load(std::memory_order_acquire)) return false;
        ++m_suppressed_stock_panels;
        return true;
    }
    // Return true when an uncorrelated Present was kept away from the owned
    // schedule. Explicit resource/session invalidation uses the default false.
    bool discard_private_camera_frames(bool preserve_schedule = false);
    void set_mono_fallback_safe_area(bool enabled) noexcept;
    void configure_ui_quad(
        bool enabled,
        bool head_locked,
        float safe_fraction,
        float distance,
        float width,
        float vertical_offset,bool nonblocking=false) override;
    void update_ui_overlay(
        uint32_t width,
        uint32_t height,
        std::vector<std::uint8_t> rgba,
        uint64_t capture_sequence = 0,bool composed_menu=false);
    void clear_ui_overlay(uint64_t capture_sequence = 0);
    void release_game_device(VkDevice device);
    bool consume_head_rotation_delta(float& yaw_radians, float& pitch_radians);
    // Returns the current head rotation relative to a stable OpenXR baseline.
    // Unlike the mouse diagnostic, this is safe to query from Detroit's camera
    // tick because it does not consume pose updates.
    bool head_rotation_relative(float& yaw_radians, float& pitch_radians);
    bool stereo_view(
        uint32_t eye,
        OpenXRStereoView& view,
        bool latch_sequential_pair = false);
    bool refresh_stereo_pose_for_render();

    bool ready() const { return m_session != XR_NULL_HANDLE; }
    bool presentation_ready() const {
        return m_presentation_ready.load(std::memory_order_acquire);
    }

private:
#ifdef DETROITVR_TESTING
    friend struct OpenXRRuntimeTestHarness;
    bool m_test_legacy_rgba{};
    std::chrono::steady_clock::time_point m_test_upload_finish{};
#endif
    struct EyeSwapchain {
        XrSwapchain handle{XR_NULL_HANDLE};
        uint32_t width{};
        uint32_t height{};
        std::vector<XrSwapchainImageVulkan2KHR> images{};
    };
    struct StockReadback {
        reconstruction::Inputs guides;
        reconstruction::FenceBatch producers;
        std::shared_ptr<gpu::Lane> lane;
        std::array<std::shared_ptr<gpu::Lane>,2> spares;
        bool gpu_copy{},export_atlas{};
#ifdef DETROITVR_PROFILE
        mutable profile::StockGpuTiming timing;
#endif
        VkBuffer buffer{};
        VkDeviceMemory memory{};
        void* mapped{};
        VkCommandBuffer command{};
        VkFence fence{};
        VkSemaphore ready{};
        uint64_t acquisition{};
        std::optional<CameraRenderReceipt> receipt;
        StockFrameKind kind{StockFrameKind::Panel};
        uint64_t serial{};
        std::chrono::steady_clock::time_point queued{};
        bool saw_present{},saw_fence{};
        bool poisoned{}, submission_uncertain{}, uncached{};
    };
    bool prepare_stock_readback_locked(const GameVulkanCopyContext&,const StockDisplayImage&,StockReadback&);
    bool prepare_stock_spectator_locked(const GameVulkanCopyContext&);
    bool spectator_can_follow(const StockDisplayImage&,uint64_t cut,uint64_t pair,bool world_gap=false) const;
    bool spectator_can_recover(const StockDisplayImage&,uint64_t cut) const;
    StockCopySubmission queue_stock_copy_locked(const GameVulkanCopyContext&,const StockDisplayImage&,
        uint32_t,const VkSemaphore*,StockFrameKind,const CameraRenderReceipt*,uint64_t spectator_cut=0,
        uint64_t spectator_right_pair=0,bool world_gap=false);
    void stage_stock_panel_locked(const StockReadback&);
    struct WorkerReports;
    bool submit_ui_only_frame_locked(bool nonblocking_without_ui,WorkerReports* reports=nullptr);
    bool end_quad_frame_locked(const XrFrameState&,const std::array<XrView,2>*,WorkerReports* reports=nullptr);
    bool start_stock_worker_locked();
    bool start_simulator_stop_monitor();
    bool stop_requested_locked();
    void retire_stock_simulator_locked();
    void shutdown_runtime_locked();
    static void CALLBACK complete_stock_on_worker(PTP_CALLBACK_INSTANCE,void*) noexcept;
    void finish_stock_copies();
    VkResult stock_copy_status_locked(const StockReadback&,int present_status,
        std::unique_lock<std::mutex>& transfers,std::chrono::steady_clock::time_point& poll_at);
    bool readback_receipt_current(const CameraRenderReceipt&) const noexcept;
    bool publish_rendered_pixels(const CameraRenderReceipt&,const StockReadback&,size_t bytes);
    bool paint_stock_menu(const StockSettingsMenu::Snapshot&, VkRect2D left, VkRect2D right);
    bool begin_camera_frame(const CameraFrameKey&,CameraRenderPose&,CameraRenderCadence,bool stock,
        StockFraming* framing=nullptr,bool defer_left=false);
    bool prepare_camera_schedule_locked(const CameraFrameKey&,CameraRenderCadence,bool stock,
        bool discard=false,bool* detached_consumed=nullptr);
    bool replace_missed_stock_frame_locked();
    bool service_stock_pose_request_locked();
    bool locate_camera_pose_locked(XrTime display_time,CameraRenderPose& pose,
        StockPosePrediction::Target* target=nullptr);

    bool load_openxr_loader();
    bool load_vulkan_loader();
    bool create_instance();
    bool select_environment_blend_mode();
    bool create_vulkan_device();
    bool create_session();
    bool create_swapchains();
    bool create_eye_images(const std::array<XrViewConfigurationView,2>& views, unsigned scale, bool& retry);
    bool poll_events();
    bool wait_for_swapchain_image(
        XrSwapchain swapchain,
        const char* operation);
    void abort_session_after_swapchain_failure(const char* operation);
    bool submit_openxr_commands_and_wait(const char* operation,const gpu::Handoff* handoff=nullptr);
    bool clear_swapchain_image(VkImage image);
    bool create_scene_upload(VkExtent2D extent, VkFormat format);
    bool upload_scene_to_swapchains(const std::array<uint32_t, 2>& acquired);
    bool upload_sequential_scene_to_swapchains(const std::array<uint32_t, 2>& acquired,bool stock,
        std::array<XrExtent2Di,2>& written);
    bool ensure_ui_swapchain();
    bool ensure_ui_upload();
    bool upload_ui_overlay(StockSettingsMenu::Snapshot settings_only={},bool guide=false);
    bool extra_layers(const XrCompositionLayerProjection&,XrFrameEndInfo&,
        const XrCompositionLayerBaseHeader**,std::array<XrCompositionLayerQuad,4>&,bool);
    bool settings_surface_available() const noexcept;
    bool make_settings_quad(const std::array<XrView,2>& views,XrCompositionLayerQuad& quad);
    bool make_ui_quad(const std::array<XrView, 2>& views, XrCompositionLayerQuad& output);
    bool submit_captured_scene_impl(bool sequential, bool require_render_receipt = false);
    bool submit_captured_scene_locked(bool sequential,bool require_render_receipt,WorkerReports* reports=nullptr);
    enum class MirrorCopy { None, SaveLeft, RestoreAfterRight, RestoreOnly };
    bool capture_scene_from_game_impl(VkImage source_image, uint32_t wait_count,
        const VkSemaphore* wait_semaphores, bool signal_present_ready, bool* submission_attempted,
        const StockReadback* async=nullptr, MirrorCopy mirror=MirrorCopy::None);
    void clear_private_camera_frames(); // Frame-call lock or stopped runtime.
    std::optional<CameraRenderLease> claim_private_camera_eye_locked(const CameraFrameKey& key,const CameraRenderPose& pose,
        CameraRenderCadence cadence,uint32_t eye,CameraLeaseDomain domain = CameraLeaseDomain::OpenXR);
    bool apply_pending_recenter_locked(); // Frame-call lock held; no owned frame.
    bool private_camera_pose_locked(CameraRenderPose& output); // Frame-call AND pose locks held.
    bool close_private_schedule_empty(); // Frame-call lock held; one end, no retry.
    void update_head_pose(
        const std::array<XrView, 2>& views,
        XrViewStateFlags state_flags, XrTime display_time);
    void schedule_next_pose_refresh(const XrFrameState& frame_state);
    void destroy_game_scene_capture(bool final_device_release=false);
    void destroy_scene_upload();
    bool resolve_openxr_function(const char* name, PFN_xrVoidFunction* function) const;
    void destroy_swapchains();
    void destroy_ui_swapchain();
    void destroy_ui_upload();
    void destroy_session();
    void destroy_vulkan_device();
    void destroy_instance();
    void log_xr_result(const char* operation, XrResult result) const;
    void log_vk_result(const char* operation, VkResult result) const;

    HMODULE m_openxr_loader{};
    HMODULE m_vulkan_loader{};

    PFN_xrGetInstanceProcAddr m_get_instance_proc_addr{};
    PFN_xrEnumerateInstanceExtensionProperties m_enumerate_instance_extensions{};
    PFN_xrCreateInstance m_create_instance{};
    PFN_xrDestroyInstance m_destroy_instance{};
    PFN_xrGetSystem m_get_system{};
    PFN_xrEnumerateEnvironmentBlendModes m_enumerate_environment_blend_modes{};
    PFN_xrCreateSession m_create_session{};
    PFN_xrDestroySession m_destroy_session{};
    PFN_xrPollEvent m_poll_event{};
    PFN_xrBeginSession m_begin_session{};
    PFN_xrEndSession m_end_session{};
    PFN_xrWaitFrame m_wait_frame{};
    PFN_xrBeginFrame m_begin_frame{};
    PFN_xrEndFrame m_end_frame{};
    PFN_xrConvertWin32PerformanceCounterToTimeKHR m_counter_to_time{};
    PFN_xrCreateReferenceSpace m_create_reference_space{};
    PFN_xrDestroySpace m_destroy_space{};
    PFN_xrLocateViews m_locate_views{};
    PFN_xrEnumerateViewConfigurationViews m_enumerate_view_configuration_views{};
    PFN_xrEnumerateSwapchainFormats m_enumerate_swapchain_formats{};
    PFN_xrCreateSwapchain m_create_swapchain{};
    PFN_xrDestroySwapchain m_destroy_swapchain{};
    PFN_xrEnumerateSwapchainImages m_enumerate_swapchain_images{};
    PFN_xrAcquireSwapchainImage m_acquire_swapchain_image{};
    PFN_xrWaitSwapchainImage m_wait_swapchain_image{};
    PFN_xrReleaseSwapchainImage m_release_swapchain_image{};
    PFN_xrCreateVulkanDeviceKHR m_create_vulkan_device{};
    PFN_xrGetVulkanDeviceExtensionsKHR m_device_extensions{};

    PFN_vkGetInstanceProcAddr m_vk_get_instance_proc_addr{};
    PFN_vkDestroyInstance m_vk_destroy_instance{};
    PFN_vkGetPhysicalDeviceQueueFamilyProperties m_vk_get_queue_family_properties{};
    PFN_vkGetPhysicalDeviceMemoryProperties m_vk_get_memory_properties{};
    PFN_vkGetPhysicalDeviceMemoryProperties2 m_budget_query{};
    PFN_vkCreateDevice m_vk_create_device{};
    PFN_vkGetDeviceProcAddr m_vk_get_device_proc_addr{};
    PFN_vkDestroyDevice m_vk_destroy_device{};
    PFN_vkGetDeviceQueue m_vk_get_device_queue{};
    PFN_vkCreateCommandPool m_vk_create_command_pool{};
    PFN_vkDestroyCommandPool m_vk_destroy_command_pool{};
    PFN_vkAllocateCommandBuffers m_vk_allocate_command_buffers{};
    PFN_vkResetCommandBuffer m_vk_reset_command_buffer{};
    PFN_vkBeginCommandBuffer m_vk_begin_command_buffer{};
    PFN_vkEndCommandBuffer m_vk_end_command_buffer{};
    PFN_vkCmdPipelineBarrier m_vk_cmd_pipeline_barrier{};
    PFN_vkCmdClearColorImage m_vk_cmd_clear_color_image{};
    PFN_vkCmdCopyBufferToImage m_vk_cmd_copy_buffer_to_image{};
    PFN_vkCmdBlitImage m_vk_cmd_blit_image{};
    PFN_vkQueueSubmit m_vk_queue_submit{};
    PFN_vkQueueWaitIdle m_vk_queue_wait_idle{};
    PFN_vkCreateFence m_vk_create_fence{};
    PFN_vkDestroyFence m_vk_destroy_fence{};
    PFN_vkResetFences m_vk_reset_fences{};
    PFN_vkWaitForFences m_vk_wait_for_fences{};
    PFN_vkCreateBuffer m_vk_create_buffer{};
    PFN_vkDestroyBuffer m_vk_destroy_buffer{};
    PFN_vkGetBufferMemoryRequirements m_vk_get_buffer_memory_requirements{};
    PFN_vkCreateImage m_vk_create_image{};
    PFN_vkDestroyImage m_vk_destroy_image{};
    PFN_vkGetImageMemoryRequirements m_vk_get_image_memory_requirements{};
    PFN_vkAllocateMemory m_vk_allocate_memory{};
    PFN_vkFreeMemory m_vk_free_memory{};
    PFN_vkBindBufferMemory m_vk_bind_buffer_memory{};
    PFN_vkBindImageMemory m_vk_bind_image_memory{};
    PFN_vkMapMemory m_vk_map_memory{};
    PFN_vkUnmapMemory m_vk_unmap_memory{};

    XrInstance m_instance{XR_NULL_HANDLE};
    XrSystemId m_system_id{XR_NULL_SYSTEM_ID};
    XrSession m_session{XR_NULL_HANDLE};
    XrSpace m_local_space{XR_NULL_HANDLE};
    XrSpace m_view_space{XR_NULL_HANDLE};
#ifdef DETROITVR_TESTING
    // Exercise controller routing in the isolated simulator without ever
    // handing a keyboard/mouse event to the actual desktop.
    struct TestOutput {
        static HWND foreground() noexcept {return HWND_MESSAGE;}
        bool start() noexcept {return true;}
        void stop() noexcept {}
        bool post(motion::Command cmd,HWND target) noexcept {return !cmd.active() || target==foreground();}
    };
    SessionActions<TestOutput> m_motion{};
#else
    StockXrActions m_motion{};
#endif
    bool m_hp_controller{};
    ExtraControllerProfiles m_controller_profiles{};
    void sample_controllers(const XrFrameState&) noexcept;
    motion::Content controller_content() const noexcept;
    void controller_surface(bool world,XrTime time,const XrCompositionLayerQuad* quad) noexcept;
    XrSessionState m_session_state{XR_SESSION_STATE_UNKNOWN};
    XrEnvironmentBlendMode m_environment_blend_mode{
        XR_ENVIRONMENT_BLEND_MODE_OPAQUE};
    bool m_session_running{};
    std::atomic_bool m_presentation_ready{};
    bool m_vulkan_enable2{};
    bool m_native_optics_warning{};
    bool m_mono_project_ui{},m_mono_settings_logged{};
    bool m_failure_logged{};
    bool m_initialization_failed{};
    bool m_smoke_logged{};
    bool m_scene_logged{};
    bool m_mono_aspect_fit_logged{};
    std::atomic_bool m_mono_fallback_safe_area{true};
    bool m_scene_copy_setup_failed{};
    std::mutex m_frame_call_mutex{};
    // The worker keeps the lifecycle lock while in the driver. Only the
    // stock callbacks can borrow schedule access during an explicit wait.
    std::mutex m_stock_admission_mutex;
    bool m_stock_admission_open{};
    std::unique_lock<std::mutex> try_stock_admission();
    std::unique_lock<std::mutex> retry_stock_admission(bool right_turn);
    template<class F> auto stock_driver_wait(bool allow, F call) {
        if(!allow) return call();
        {
            std::lock_guard gate{m_stock_admission_mutex};
            m_stock_admission_open=true;
        }
        struct Close {
            OpenXRRuntime& owner;
            ~Close() {
                std::lock_guard gate{owner.m_stock_admission_mutex};
                owner.m_stock_admission_open=false;
            }
        } close{*this};
        return call();
    }
    StockCopyWake m_stock_wake;
    std::atomic_uint64_t m_stock_busy_begin{},m_stock_busy_claim{},m_stock_busy_copy{},m_stock_busy_cancel{};
    std::atomic_uint64_t m_stock_begin_retries{},m_stock_begin_acquired{};
    std::atomic_uint64_t m_stock_cut_retries{},m_stock_cut_recovered{};
    struct StockCancellation {
        CameraRenderPose pose;
        uint64_t frame{};
        bool conflict{};
    };
    std::mutex m_stock_cancel_mutex;
    std::array<StockCancellation,4> m_stock_cancellations{};
    struct MissedTick { CameraFrameKey key{}; bool eligible{}; };
    std::array<MissedTick,4> m_stock_missed_ticks{};
    std::atomic_uint64_t m_stock_tick_drops{};
    bool cancel_camera_locked(const CameraRenderPose&,uint64_t,bool,bool);
    void drain_stock_cancellations_locked();
    std::atomic_bool m_recenter_requested{};
    std::atomic<XrTime> m_next_pose_display_time{};
    std::atomic_bool m_pose_refresh_requested{};
    bool m_pose_refresh_logged{};

    std::mutex m_pose_mutex{};
    XrQuaternionf m_head_orientation{};
    std::array<XrPosef, 2> m_eye_poses{};
    std::array<XrFovf, 2> m_eye_fovs{};
    XrViewStateFlags m_eye_state_flags{};
    uint64_t m_eye_view_sequence{};
    std::array<XrPosef, 2> m_sequential_render_eye_poses{};
    std::array<XrFovf, 2> m_sequential_render_eye_fovs{};
    XrViewStateFlags m_sequential_render_state_flags{};
    uint64_t m_sequential_render_view_sequence{};
    bool m_sequential_render_pose_valid{};
    uint64_t m_private_session_epoch{};
    uint64_t m_private_space_epoch{};
    XrTime m_pose_display_time{};
    XrTime m_private_space_change_time{};
    XrPosef m_private_camera_baseline{};
    bool m_private_camera_baselined{};
    CameraRenderPair m_private_pair{};
    bool m_private_pair_active{};
    struct ScheduledEyeTarget {
        uint64_t pair{},owner{},generation{},cut{},queue{},swapchain{},swapchain_generation{};
        uint32_t width{},height{},format{};
        uint64_t expected_acquire{};
        bool permits_successor(const ScheduledEyeTarget& next) const noexcept {
            return next.pair>pair && next.cut>=cut &&
                (next.cut!=cut || (next.owner==owner && next.generation==generation)) &&
                next.queue==queue && next.swapchain==swapchain && next.swapchain_generation==swapchain_generation &&
                next.width==width && next.height==height && next.format==format;
        }
        bool matches(const CameraRenderReceipt& r) const noexcept {
            return r.pair==pair && r.camera_owner==owner && r.camera_generation==generation && r.camera_cut==cut &&
                r.queue==queue && r.swapchain==swapchain && r.swapchain_generation==swapchain_generation &&
                r.width==width && r.height==height && r.format==format &&
                (!expected_acquire || r.acquire_sequence==expected_acquire);
        }
    };
    // Between latching the pose and leasing either eye the worker may
    // re-enter the driver. A ticket never owns XR or Vulkan objects.
    // Lock order: frame/admission -> turn. The native fallback takes only turn.
    struct StockEyeTurn {
        CameraFrameKey left{};
        CameraRenderPose pose{};
        ScheduledEyeTarget target{};
        std::chrono::steady_clock::time_point sampled{},expiry{};
        StockFraming framing{StockFraming::Full};
        std::optional<CameraFrameKey> right;
        std::shared_ptr<CameraRenderLease::State> claimed;
        int64_t claim_us{};
        std::optional<ScheduledEyeTarget> predecessor;
        std::shared_ptr<CameraRenderLease::State> detached_left;
        int64_t left_us{};
        void revoke() noexcept {
            if(detached_left) detached_left->live.store(false,std::memory_order_release);
            if(claimed) claimed->live.store(false,std::memory_order_release);
        }
    };
    std::mutex m_turn_mutex;
    std::optional<StockEyeTurn> m_stock_turn;
    std::atomic_bool m_turn_pending{};
    std::atomic_uint64_t m_expected_right_tick{};
    std::atomic_uint64_t m_turn_begins{},m_turn_claims{},m_turn_left_claims{};
    void retire_stock_turn(uint64_t schedule) noexcept;
    void adopt_stock_turn_locked() noexcept;
    bool begin_reserved_right(const CameraFrameKey&,CameraRenderPose&,StockFraming*);
    std::optional<AlternateEye> claim_reserved_eye(const CameraFrameKey&,const CameraRenderPose&,
        const ScheduledEyeTarget&,uint64_t previous_acquire);
    struct ScheduledCameraFrame {
        CameraFrameKey key;
        XrFrameState state{XR_TYPE_FRAME_STATE};
        CameraRenderPose pose;
        bool captured{};
        CameraRenderCadence cadence{CameraRenderCadence::AlternateSimulation};
        uint32_t captured_eyes{};
        std::array<std::shared_ptr<CameraRenderLease::State>,2> leases;
        std::optional<ScheduledEyeTarget> target;
        std::optional<CameraFrameKey> stock_right;
        // A packed render owns one camera transaction, not two AFR receipts.
        std::optional<CameraRenderReceipt> single_source;
        std::optional<StockMonoProjection> mono_projection;
        std::chrono::steady_clock::time_point stock_sampled{};
        std::chrono::steady_clock::time_point stock_expiry{};
        std::array<int64_t,2> claim_us{},queued_us{};
        StockPairTiming timing;
        StockPosePrediction::Target prediction{};
        XrPosef raw_left{};
        uint64_t stock_left_acquisition{};
        std::optional<ScheduledEyeTarget> stock_predecessor;
        uint32_t stock_queued_eyes{};
        uint32_t stock_rmb_eyes{};
        std::shared_ptr<StockCopyWake> stock_lead_wake;
        int64_t stock_lead_us{};
        bool stock_cancelled{};
        bool stock_tick_gap{};
        // Camera reservation only. No xrWaitFrame or xrBeginFrame is owed.
        bool delivery_paced{};
        bool stock_right_conflict{};
        uint32_t stock_deferred_ticks{};
        std::optional<std::array<XrView,2>> stock_unfitted_views;
        // The right eye and any cut restart inherit the left eye's choice.
        StockFraming stock_framing{StockFraming::Full};
        bool apply_stock_framing(StockFraming requested) noexcept;
        bool shared_stock() const noexcept {return stock_expiry!=std::chrono::steady_clock::time_point{};}
        const CameraFrameKey* owner(uint32_t eye) const noexcept {
            if(eye>1) return nullptr;
            if(!shared_stock() || !eye) return &key;
            return stock_right ? &*stock_right : nullptr;
        }
        bool owns(uint64_t frame) const noexcept {
            return key.engine_frame==frame || (stock_right && stock_right->engine_frame==frame);
        }
    };
    void reset_private_schedule() noexcept;
    bool locate_stock_claim(ScheduledCameraFrame&,CameraRenderPose&,StockPosePrediction::Clock::time_point&);
    void audit_stock_prediction(const ScheduledCameraFrame&,StockPosePrediction::Clock::time_point);
    bool stock_retry_matches(const ScheduledCameraFrame&) const noexcept;
    std::optional<AlternateEye> restart_stock_left(ScheduledCameraFrame&,const CameraFrameKey&,
        const CameraRenderPose&,ScheduledEyeTarget,CameraRenderPose&);
    bool stock_world_context(const ScheduledCameraFrame&) const noexcept;
    bool stock_left_staged(const ScheduledCameraFrame&) const noexcept;
    bool stock_world_active(const ScheduledCameraFrame&) const noexcept;
    bool defer_stock_deadline_locked();
    bool renew_idle_stock_tick(std::chrono::steady_clock::time_point now) noexcept;
    bool restart_stock_tick_locked(std::chrono::steady_clock::time_point now) noexcept;
    void observe_display_clock(const XrFrameState&) noexcept;
    XrTime stock_tracking_time(std::chrono::steady_clock::time_point) const noexcept;
    bool reserve_stock_render_locked(ScheduledCameraFrame&) noexcept;
    bool prepare_stock_render_locked(bool discard);
    bool live_stock_successor(const ScheduledCameraFrame&) const noexcept;
    void request_guard_successor_locked(const ScheduledCameraFrame&) noexcept;
    void note_stock_guard(const ScheduledCameraFrame&) noexcept;
    void trace_stock_pair(const ScheduledCameraFrame&,char,StockPairTiming::Clock::time_point) noexcept;
    void revoke_private_eye_leases() noexcept;
    std::optional<ScheduledCameraFrame> m_private_schedule;
    // One pipelined Wait. Only the begun frame may use the XR upload.
    std::optional<ScheduledCameraFrame> m_stock_ahead;
    // Detroit's camera can be two display images ahead of GPU completion.
    // Native-only: a camera lease, never an additional OpenXR Wait/Begin.
    std::optional<ScheduledCameraFrame> m_atlas_tail;
    void cancel_atlas_tail(bool session_ended=false) noexcept;
    void reserve_atlas_tail(const CameraFrameKey& key);
    void prefetch_stock_frame_locked();
    void cancel_stock_ahead(bool session_ended=false) noexcept;
    ScheduledCameraFrame* stock_owner(uint64_t schedule) noexcept;
    const ScheduledCameraFrame* stock_owner(uint64_t schedule) const noexcept;
    std::optional<CameraFrameKey> m_private_last_frame;
    uint64_t m_private_schedule_sequence{};
    bool m_private_scheduling{};
    std::atomic_bool m_private_schedule_failed{};
    bool m_stock_pose_requested{};
    using CameraRequest=StockCameraRequest;
    static_assert(std::atomic<CameraRequest>::is_always_lock_free);
    static_assert(std::atomic<StockHudTuning>::is_always_lock_free);
    std::atomic<CameraRequest> m_stock_camera{};
    std::atomic<StockDetail> m_detail{};
    std::atomic<StockHudTuning> m_stock_hud_tuning{};
    std::atomic_bool m_dialogue_reader{};
    std::atomic<StockExperience> m_experience{};
    std::atomic<StockScreen> m_screen{};
    mutable std::atomic_bool m_dismiss_screen{};
    StockComfort m_comfort{};
    StockScreenAnchor m_screen_anchor{};
    uint32_t m_layer_limit{1};
    bool m_uploaded_guide{},m_guide_rejected{};
    std::atomic_bool m_stock_rmb{};
    std::atomic_bool m_stock_menu_requested{};
    std::atomic_bool m_performance_requested{},m_last_settings_visible{};
    std::mutex m_stats_mutex;
    StockPerformance m_stats{};
    HeadsetInfo m_headset{};
    uint32_t m_limit_width{},m_limit_height{};
    std::atomic_uint32_t m_predicted_hz{},m_refresh_hz{};
    bool m_refresh_extension{};
    StockDeliveryMonitor m_delivery_monitor;
    bool m_legacy_pacing{};
    std::chrono::steady_clock::time_point m_tail_retry{};
    StockPosePrediction m_prediction;
    StockPosePrediction::Clock::time_point m_next_pose_audit{};
    bool m_fixed_prediction{};
    StockBurst m_stock_burst;
    StockFirstProjection m_stock_first_projection;
    std::atomic_uint32_t m_stock_menu_opens{};
    std::array<std::atomic_uint32_t,static_cast<size_t>(StockCut::Count)> m_stock_cuts{};
    std::array<std::atomic_uint32_t,2> m_stock_travel{};
    std::atomic_uint32_t m_stock_cut_gap{},m_stock_cut_seed{},m_stock_cut_motion{};
    struct StockHudMarks {std::atomic_uint64_t grade{},immediate{},subtitle{},band{};};
    std::array<std::array<StockHudMarks,2>,8> m_stock_hud_marks{};
    DWORD m_stock_submit_thread{};
    uint32_t m_stock_slow_leads{};
    std::chrono::steady_clock::time_point m_stock_lead_retry{};
    struct StockBacklog {
        using Clock=std::chrono::steady_clock;
        CameraFrameKey key{};
        Clock::time_point last{};
        bool clustered{};
        bool nearby(const CameraFrameKey& current,Clock::time_point now) const noexcept {
            return key.engine_frame && current.engine_frame>key.engine_frame &&
                current.engine_frame-key.engine_frame<=6 && key.frontend==current.frontend &&
                key.lifetime==current.lifetime && key.backend==current.backend &&
                now>=last && now-last<=std::chrono::milliseconds(220);
        }
        void missed(const CameraFrameKey& current,Clock::time_point now) noexcept {
            if(key==current) return;
            clustered=nearby(current,now);
            key=current;
            last=now;
        }
    } m_stock_backlog;
    std::chrono::microseconds stock_lead_budget(const CameraFrameKey& key,
        std::chrono::steady_clock::time_point now) const noexcept;
    std::chrono::microseconds stock_tail_budget(const CameraFrameKey& key,
        std::chrono::steady_clock::time_point now) const noexcept;
    StockSettingsMenu m_stock_menu;
    StockSettingsMenu::Snapshot m_uploaded_menu;
    motion::Reticle m_uploaded_reticle{};
    bool m_uploaded_settings_only{};
    std::atomic_uint64_t m_settings_open_serial{};
    uint64_t m_settings_anchor_serial{},m_settings_anchor_epoch{};
    std::optional<XrPosef> m_settings_anchor;
    std::atomic_bool m_stock_pose_interest_pending{};
    bool m_measure_simulator_latency{};
    bool m_pair_pacing{};
    XrFrameState m_display_clock{XR_TYPE_FRAME_STATE};
    std::chrono::steady_clock::time_point m_display_observed{};
    // Worker-only time from starting Wait to both released images. EndFrame
    // may itself throttle after handoff and must not inflate this estimate.
    struct StockDeliveryBudget {
        static constexpr std::chrono::nanoseconds minimum_guard{8'000'000};
        std::array<std::chrono::nanoseconds,32> costs{};
        size_t cursor{};
        std::chrono::nanoseconds guard(XrDuration period) const noexcept;
        void record(std::chrono::nanoseconds elapsed) noexcept;
    } m_stock_delivery_budget;
    std::wstring m_simulator_stop_file;
    StockAtlasExport m_atlas_exports;
    unsigned m_clipped_samples{};
    std::shared_ptr<std::atomic_bool> m_simulator_stop_signal;
    std::chrono::steady_clock::time_point m_stock_pose_interest_until{};
    std::chrono::steady_clock::time_point m_stock_retry_interest{};
    std::chrono::steady_clock::time_point m_stock_last_tick{};
    std::chrono::steady_clock::time_point m_stock_last_entry{};
    uint64_t m_stock_last_tick_frame{};
    uint64_t m_head_pose_sequence{};
    uint64_t m_consumed_head_pose_sequence{};
    bool m_head_pose_valid{};
    bool m_head_pose_baselined{};
    float m_last_head_yaw{};
    float m_last_head_pitch{};
    bool m_director_pose_baselined{};
    float m_director_base_yaw{};
    float m_director_base_pitch{};
    bool m_stereo_pose_baselined{};
    XrQuaternionf m_stereo_base_orientation{};
    XrVector3f m_stereo_base_position{};

    VkInstance m_vk_instance{VK_NULL_HANDLE};
    VkPhysicalDevice m_vk_physical_device{VK_NULL_HANDLE};
    profile::StockGpuTiming m_upload_timing;
    VkDevice m_vk_device{VK_NULL_HANDLE};
    VkQueue m_vk_queue{VK_NULL_HANDLE};
    uint32_t m_queue_family{};
    VkCommandPool m_command_pool{VK_NULL_HANDLE};
    VkCommandBuffer m_command_buffer{VK_NULL_HANDLE};
    VkFence m_submission_fence{VK_NULL_HANDLE};
    VkFormat m_color_format{VK_FORMAT_UNDEFINED};
    std::array<EyeSwapchain, 2> m_swapchains{};
    EyeSwapchain m_ui_swapchain{};

    struct GameSceneCapture {
        VkDevice device{};
        VkQueue queue{};
        uint32_t queue_family{};
        PFN_vkGetDeviceProcAddr get_device_proc_addr{};
        PFN_vkCreateBuffer create_buffer{};
        PFN_vkDestroyBuffer destroy_buffer{};
        PFN_vkGetBufferMemoryRequirements get_buffer_memory_requirements{};
        PFN_vkAllocateMemory allocate_memory{};
        PFN_vkFreeMemory free_memory{};
        PFN_vkBindBufferMemory bind_buffer_memory{};
        PFN_vkMapMemory map_memory{};
        PFN_vkUnmapMemory unmap_memory{};
        PFN_vkCreateCommandPool create_command_pool{};
        PFN_vkDestroyCommandPool destroy_command_pool{};
        PFN_vkAllocateCommandBuffers allocate_command_buffers{};
        PFN_vkResetCommandBuffer reset_command_buffer{};
        PFN_vkBeginCommandBuffer begin_command_buffer{};
        PFN_vkEndCommandBuffer end_command_buffer{};
        PFN_vkCmdPipelineBarrier cmd_pipeline_barrier{};
        PFN_vkCmdCopyImageToBuffer cmd_copy_image_to_buffer{};
        PFN_vkCmdCopyBuffer cmd_copy_buffer{};
        PFN_vkCmdCopyBufferToImage cmd_copy_buffer_to_image{};
        PFN_vkQueueSubmit queue_submit{};
        PFN_vkQueueWaitIdle queue_wait_idle{};
        PFN_vkCreateFence create_fence{};
        PFN_vkDestroyFence destroy_fence{};
        PFN_vkResetFences reset_fences{};
        PFN_vkWaitForFences wait_for_fences{};
        PFN_vkGetFenceStatus get_fence_status{};
        PFN_vkFreeCommandBuffers free_command_buffers{};
        PFN_vkCreateSemaphore create_semaphore{};
        PFN_vkDestroySemaphore destroy_semaphore{};
        VkBuffer buffer{};
        VkDeviceMemory memory{};
        void* mapped{};
        VkCommandPool command_pool{};
        VkCommandBuffer command_buffer{};
        VkFence submission_fence{};
        VkSemaphore ready_semaphore{};
        VkExtent2D extent{};
        VkFormat format{VK_FORMAT_UNDEFINED};
        VkDeviceSize byte_size{};
    };
    GameSceneCapture m_game_scene_capture{};
    // Lock order: XR frame, then game transfers. A spectator-only present
    // needs only the latter and must not contend with the XR compositor.
    std::mutex m_stock_transfer_mutex;
    std::atomic_uint64_t m_stock_gap_count{};
    std::atomic_uint64_t m_stock_gap_missed{};
    std::atomic_uint64_t m_gap_busy{},m_gap_identity{},m_gap_slot{},m_gap_after_left{};
    std::atomic_uint64_t m_gap_isolated{},m_gap_bridge{};
    std::atomic_bool m_stock_world_visible{};
    std::atomic_uint64_t m_suppressed_stock_panels{};
    struct StockSpectator {
        VkBuffer buffer{};
        VkDeviceMemory memory{};
        bool attempted{},bound{},restored{},isolated{};
        uint32_t last_index{};
        uint64_t cut{},pair{},first_acquisition{},last_acquisition{},held_for{};
        std::chrono::steady_clock::time_point saved{};
    } m_stock_spectator;
    static constexpr size_t stock_copy_slots=8;
    std::array<StockReadback,stock_copy_slots> m_stock_readbacks{};
    // Command, fence and binary WSI signal only. No pixel allocation or XR
    // receipt: an eye upload can still own the corresponding readback.
    std::array<StockReadback,stock_copy_slots> m_monitor_slots{};
    std::array<std::atomic<int>,stock_copy_slots> m_monitor_status{};
    gpu::Access m_xr_access{};
    gpu::Resolve m_resolve{};
    bool m_compute_available{};
    bool m_gpu_unavailable{};
    void select_stock_transfer(const GameVulkanCopyContext&,StockReadback&);
    std::array<std::atomic<int>,stock_copy_slots> m_stock_present_status{};
    std::array<VkSemaphore,8*stock_copy_slots> m_retired_stock_signals{};
    size_t m_retired_stock_signal_count{};
    VkDevice m_retired_stock_signal_device{};
    PFN_vkDestroySemaphore m_retired_stock_signal_destroy{};
    VkSwapchainKHR m_stock_copy_swapchain{};
    uint64_t m_stock_copy_generation{};
    bool m_stock_worker_active{};
    struct StockFenceAssist {
        using Clock=std::chrono::steady_clock;
        Clock::time_point retry{};
        uint64_t last_serial{};
        unsigned attempts{};
        bool disabled{};
        bool available(Clock::time_point now,Clock::time_point queued,uint64_t serial,
            Clock::duration slack,Clock::duration assist_start=std::chrono::milliseconds(5),bool gpu_tail=false,
            bool steady_single=false) const noexcept {
            using namespace std::chrono;
            if(disabled || now<retry || now<queued || (!gpu_tail && slack>45ms)) return false;
            if(gpu_tail && serial==last_serial && attempts>=(steady_single && slack>24ms ? 1u : 2u)) return false;
            // Imminent deadline: keep the original fast wake on drivers
            // with no slow waits. Otherwise cover only the measured copy
            // tail, not every poll during a long GPU frame.
            if(slack<=24ms && retry==Clock::time_point{}) return true;
            return (serial!=last_serial || attempts<2) && now-queued>=assist_start;
        }
        void record(Clock::time_point start,Clock::duration elapsed,uint64_t serial) noexcept {
            using namespace std::chrono;
            attempts=last_serial==serial ? attempts+1 : 1;
            last_serial=serial;
            if(elapsed<2ms) return;
            attempts=2;
            if(elapsed>=4ms) {
                disabled=true;
                return;
            }
            // Two isolated scheduler spikes minutes apart aren't evidence of
            // a stuck driver. Retain the per-image cap after recovery.
            const bool clustered=retry!=Clock::time_point{} && start<retry+30s;
            retry=start+(clustered ? 30s : 2s);
        }
    } m_stock_fence_assist;
    uint64_t m_stock_serial{},m_stock_display_serial{};
    StockFrameKind m_stock_display_kind{StockFrameKind::Panel};
    bool m_stock_panel_pending{};
    std::chrono::steady_clock::time_point m_stock_panel_time{};
    struct ReleasedStockProjection {
        std::array<XrCompositionLayerProjectionView,2> views{};
        XrSpace space{};
        uint64_t session_epoch{},space_epoch{},cut{};
        XrTime display_time{};
        std::chrono::steady_clock::time_point expiry{};
        int64_t eye_spacing_us{};
        std::optional<XrCompositionLayerQuad> settings;
        std::optional<std::array<XrView,2>> settings_optics;
    };
    std::optional<ReleasedStockProjection> m_released_stock_projection;
    XrDuration stock_age_limit() const noexcept;
    std::optional<bool> repeat_stock_projection_locked(const XrFrameState& frame);
    StockEyeContinuity m_stock_continuity;
    // AFR can start or end a line between the left and right game ticks.
    // Require both adjacent pairs before calling a split an edge or a hole.
    struct StockSubtitleContinuity {
        enum class Event { None, Edge, Hole, Other };
        uint64_t last_right{},cut{};
        uint8_t before{4},previous{4};
        Event observe(uint64_t left,uint64_t right,uint64_t shot,uint8_t mask,bool packed=false) noexcept {
            if(!left || !shot || (packed ? right!=left : right<=left || right-left!=1) || mask>3) {
                *this={};
                return Event::None;
            }
            if(shot!=cut || left<=last_right || left-last_right!=1) *this={};
            Event result=Event::None;
            if(before<4 && (previous==1 || previous==2)) {
                if(!packed && ((before==0 && previous==2 && mask==3) || (before==3 && previous==1 && !mask)))
                    result=Event::Edge;
                else if(before==3 && mask==3) result=Event::Hole;
                else result=Event::Other;
            }
            before=previous;
            previous=mask;
            last_right=right;
            cut=shot;
            return result;
        }
    } m_stock_subtitles;
    struct StockOutcomes {
        StockPoseReport prediction;
        unsigned tail_paced{},tail_woke{},tail_busy{},single_fences{},single_presents{};
        int64_t tail_wait_us{},single_fence_us{},single_present_us{};
        StockEyeContinuity::Stats tiles;
        uint64_t panels{},recoveries{},pairs{},dark{},same_pixels{},expired{},last_pair{},late_pairs{},repeats{};
        uint64_t fitted_pairs{},wide_pairs{},raw_pairs{};
        uint64_t unclaimed{},empty{},discarded{};
        uint64_t tick_gaps{},tick_resumes{};
        uint64_t render_skips{},delivery_begins{},delivery_wait_us{},delivery_begin_us{},delivery_max_wait_us{};
        uint64_t delivery_guard{},delivery_max_end_us{};
        uint64_t first_deferrals{},first_room_us{},first_prepare_us{};
        uint64_t gpu_upload_us{},gpu_upload_samples{};
        uint64_t gpu_sources{},host_sources{},probe_bytes{};
        uint64_t edge_pairs{},depth_pairs{},velocity_pairs{},guided_pairs{},jitter_pairs{},fx_pairs{},fx_fallback{},fx_rows{};
        uint64_t hud_exclusions{},hud_composites{},hud_regions{},dialogue_pairs{},mirror_exclusions{},effect_exclusions{};
        uint64_t balance_dispatches{},detail_dispatches{},comfort_pairs{},document_frames{},theater_frames{},guide_frames{};
        uint64_t resolved{},blended{},wide_tiles{},direct_resolves{},motion_pairs{},contrast_pairs{};
        uint64_t idle_renewals{},cold_restarts{},gpu_naps{},gpu_hits{};
        uint64_t tail_deferrals{},gpu_wait_us{},gpu_timeouts{};
        uint64_t entry_gap_us{},admission_us{},warm_returns{};
        uint64_t guard_samples{},guard_claim_us{},guard_render_us{},guard_tail_us{};
        uint64_t delivery_timed{},delivery_past_target{},delivery_max_past_us{};
        uint64_t delivery_no_render{},delivery_bad_clock{},delivery_pose_old{},delivery_pose_ahead{},delivery_wall_expired{};
        uint64_t delivery_max_pose_us{},delivery_max_period_us{},delivery_max_prepare_us{},delivery_recovered{};
        uint64_t latched{},deferred_left{},right_conflicts{},late_before_right{},late_before_upload{},late_after_upload{};
        uint64_t right_queued{},right_presents{},right_fences{},right_staged{};
        uint64_t fence_naps{},fence_hits{},max_nap_us{},skipped_staging{},skipped_left{},skipped_queue_right{};
        int64_t max_scan_us{},max_worker_lock_us{},max_late_wake_us{},max_fence_seen_us{},max_fence_pending_us{};
        uint64_t atlas_tail{},atlas_full{};
        uint64_t selected_right{},no_right{},before_apply{},before_upload{},before_draw{},before_present{},before_copy{};
        int64_t select_us{};
        struct Boundary {uint64_t count{};int64_t total_us{};};
        std::array<Boundary,static_cast<size_t>(CameraRenderLease::Milestone::Count)> right_progress{};
        int64_t queue_total_us{},present_total_us{},fence_total_us{},stage_total_us{};
        int64_t reserved_total_us{},locate_total_us{};
        uint64_t spectator_saved{},spectator_right{},spectator_missed{};
        uint64_t prefetched{},overlapped{},promoted{},same_update{};
        uint64_t borrowed{},skipped_successor{},busy_slot{},retired_slots{},guard_retries{},wrong_acquire{};
        uint64_t closed_without_right{},ineligible_right{},no_left_lease{},right_unclaimed{};
        uint64_t cut_left{},cut_restart{},cut_queued{},cut_staged{};
        uint64_t rmb_left{},rmb_right{},rmb_pairs{},rmb_edges{};
        uint64_t grade_pairs{},grade_split{},immediate_eyes{},subtitle_pairs{},subtitle_left{},subtitle_right{};
        uint64_t subtitle_edges{},subtitle_holes{},subtitle_other{};
        uint64_t menu_pairs{},menu_quad_uploads{};
        int64_t rmb_blue_left{},rmb_blue_right{};
        uint64_t lead_samples{},lead_arrivals{},lead_timely{},lead_missed{};
        int64_t lead_claim_us{},lead_render_us{};
        int64_t lead_total_us{},lead_max_us{};
        int64_t max_tick_us{};
        uint64_t max_tick_frames{};
        std::array<uint32_t,151> queue_ms{},return_ms{};
        uint64_t cropped{};
        int64_t max_age_us{};
        int64_t longest_gap_us{};
        std::chrono::steady_clock::time_point last_timely{};
        int64_t claim_total_us{}, spacing_total_us{}, right_render_total_us{}, right_tail_total_us{};
        std::chrono::steady_clock::time_point start{};
    } m_stock_outcomes;
    void record_stock_output(StockFrameKind kind,uint64_t pair=0,bool staged=false,WorkerReports* reports=nullptr) noexcept;
    void destroy_stock_readbacks(bool defer_present_signals) noexcept;

    struct SceneUpload {
        VkBuffer buffer{};
        VkDeviceMemory buffer_memory{};
        void* mapped{};
        VkImage image{};
        VkDeviceMemory image_memory{};
        VkExtent2D extent{};
        VkFormat format{VK_FORMAT_UNDEFINED};
        VkDeviceSize byte_size{};
        VkImageLayout image_layout{VK_IMAGE_LAYOUT_UNDEFINED};
        // These stamps belong to the allocation, not just an image index.
        // A resize or a different XR reservation must invalidate either eye.
        struct StagedEye {
            reconstruction::Camera camera{};
            uint32_t guidance{};
            std::shared_ptr<gpu::Lane> lane;
            gpu::Shot shot{};
            uint64_t schedule{}, pair{};
            VkRect2D scene{};
            VkExtent2D world_depth{},world_color{};
            StockEyeContinuity::Lighting lighting{};
            stock_regions::Pair hud{},mirror{},reactive{};
            stock_regions::Clips clips{};
            bool dialogue{};
            StockEyeContinuity::Grid sample{};
            size_t sampled{};
            bool menu_painted{};
            bool paired_atlas{};
            bool centered_mono{};
        };
        std::array<StagedEye,2> stock{};
    };
    SceneUpload m_scene_upload{};
    struct UiUpload {
        VkBuffer buffer{};
        VkDeviceMemory memory{};
        void* mapped{};
        VkDeviceSize byte_size{};
    };
    UiUpload m_ui_upload{};
    bool m_ui_quad_enabled{};
    bool m_ui_quad_head_locked{};
    float m_ui_quad_safe_fraction{0.82f};
    float m_ui_quad_distance{2.0f};
    float m_ui_quad_width{2.0f};
    float m_ui_quad_vertical_offset{};
    uint32_t m_ui_width{};
    uint32_t m_ui_height{};
    std::vector<std::uint8_t> m_ui_rgba{};
    bool m_ui_logged{};
    bool m_ui_upload_dirty{};
    bool m_ui_image_ready{};
    bool m_ui_anchor_valid{};
    bool m_ui_anchor_provisional{};
    uint32_t m_panel_samples{};
    bool m_ui_fit_dirty{true};
    XrPosef m_ui_anchor{};
    std::array<XrView, 2> m_ui_anchor_views{};
    float m_ui_fitted_width{};
    uint64_t m_ui_capture_sequence{};
    bool m_ui_composed_menu{};
    // Sequential capture is double-buffered: pending eyes are never mixed
    // with the last complete pair submitted to OpenXR.
    std::array<std::vector<std::byte>, 2> m_sequential_scene_bytes{};
    std::array<bool, 2> m_sequential_scene_valid{};
    std::array<std::vector<std::byte>, 2> m_pending_sequential_scene_bytes{};
    std::array<bool, 2> m_pending_sequential_scene_valid{};
    std::array<XrView, 2> m_pending_sequential_projection_views{};
    std::array<XrView, 2> m_sequential_projection_views{};
    bool m_pending_sequential_projection_valid{};
    bool m_sequential_projection_valid{};
    uint64_t m_sequential_pair_generation{};
    std::optional<std::array<uint64_t,3>> m_last_private_projection_log;
    uint64_t m_first_logged_pair{};
    bool m_logged_followup_pair{};
    bool m_sequential_scene_logged{};
    bool m_sequential_pair_metrics_logged{};
    bool m_sequential_unproven_pair_logged{};
};

} // namespace detroitvr
