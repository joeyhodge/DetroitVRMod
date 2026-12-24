#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace detroitvr {

struct Config {
    // OpenVR remains available for direct SteamVR devices. The OpenXR path is
    // used with WMR plus the Vulkan-to-D3D12 API layer.
    std::string runtime{"openvr"};
    // An implicit layer may be registered briefly so Steam can launch the
    // real game process. Stay inert in every non-Detroit process by default.
    bool enabled{false};
    bool verbose_logging{true};
    bool monoscopic_preview{false};
    bool external_scene_copy{false};
    // A guarded CPU staging proof for OpenXR/WMR. This is intentionally
    // separate from the legacy OpenVR external-memory experiment.
    bool openxr_scene_copy{false};
    // Public modes: mono, afr, same_state. Requested stereo is never permission
    // to enable a retired renderer path. "quantic_native" is currently read-only
    // attribution: the engine's unsafe VR activation stays quarantined. The former
    // "sequential_verified" route is parsed only so stale configs can be
    // rejected safely at load time.
    std::string render_mode{"mono"};
    bool render_mode_explicit{};
    bool rejected_verified_sequential_requested{};
    bool rejected_legacy_stereo_requested{};
    bool stereo_validation{true};
    bool stereo_require_compute_coherence{true};
    // 0 leaves the dormant Quantic VR state untouched. 4 is the guarded
    // engine-side VR branch probe discovered through SetVrMode.
    uint32_t engine_vr_mode{};
    // Optional diagnostic bridge. It maps OpenXR head yaw/pitch to Detroit's
    // existing mouse camera input without writing Quantic camera memory.
    bool head_tracking_mouse_bridge{};
    // Foreground-only Ctrl+Alt shortcuts. No input injection or Vulkan overlay.
    bool live_hotkeys{true};
    bool gamepad_shortcuts{true};
    bool stock_settings_menu{true};
    float head_tracking_mouse_sensitivity{750.0f};
    // Read-only, Detroit-build-validated camera-system discovery. It is a
    // diagnostic only: it never invokes or writes Quantic camera code.
    bool camera_system_probe{};
    // Signature-gated hook at the verified Quantic CameraSystem-to-renderer
    // snapshot copy. It remains read-only unless the renderer-snapshot
    // sequential mode below is explicitly enabled.
    bool renderer_bridge_probe{};
    // Detroit-retail-only synchronized sequential path at the verified
    // CameraSystem-to-renderer snapshot producer. This runs before Detroit
    // derives its GPU camera payload and retains alternating OpenXR eyes.
    bool renderer_snapshot_sequential_stereo{};
    // Read-only Vulkan render-pass discovery for the synthetic stereo path.
    // It only records candidate depth attachments and is disabled by default.
    bool vulkan_depth_probe{};
    // More focused than the old resource IAT experiment: intercept only the
    // imported vkCmdBeginRenderPass entry point to map final pass ordering.
    // It is a pre-injection diagnostic and remains off by default.
    bool vulkan_renderpass_iat_probe{};
    // Tracks only image views and framebuffers, then tags render passes which
    // write a desktop swapchain image. It is read-only and disabled by
    // default; unlike the retired broad probe, it never hooks allocation.
    bool vulkan_attachment_iat_probe{};
    // Read-only descriptor/command correlation for Detroit's direct-import
    // Vulkan renderer. It identifies final-pass uniform-buffer bindings but
    // never maps, copies, or modifies a game buffer.
    bool vulkan_camera_binding_probe{};
    // Narrow follow-up to the binding probe. It observes only normal buffer
    // allocation/binding/map/flush/copy metadata for buffers already selected
    // by the binding probe, then read-only scans the mapped upload range.
    bool vulkan_camera_upload_probe{};
    // Launch-time, read-only lifetime observer for private stereo admission.
    // Does not enable camera mutation, stereo, UI extraction or mapped scans.
    bool private_camera_resource_tracking{};
    bool private_camera_native_tracking{};
    // Separate default-off timing connector, not stereo activation. Requires
    // both observers, OpenXR and the quarantined quantic_native selector.
    bool private_camera_frame_scheduling{};
    // Desktop-only synthetic camera pose test ("control" or "yaw").
    std::string stock_eye_probe{"off"};
    bool stock_eye_gpu_audit{};
    bool stock_eye_matrix_sync{};
    bool stock_hud_safe_area{};
    bool stock_spectator_left{};
    bool stock_disable_dof{true};
    bool stock_taa_current_color{}; // Opt-in AFR comparison, not a general AA switch.
    std::filesystem::path private_camera_zone_shader_pack{};
    // Retained for config compatibility only. Runtime evidence proved that
    // this producer transforms object/skin data rather than the final camera.
    bool vulkan_synchronized_sequential_stereo{};
    // Experimental synchronized-sequential stereo. Detroit renders one
    // verified translated eye per engine frame; the OpenXR bridge retains the
    // latest left/right frames and submits them as a stereo projection layer.
    // It is opt-in and leaves the mono scene-copy path unchanged when off.
    bool synchronized_sequential_stereo{};
    // Higher-risk Detroit-only mode. The first eye uses Detroit's normal
    // frame, then a guarded replay of that completed command stream renders
    // the second eye in the same engine frame.
    bool vulkan_native_same_frame_stereo{};
    // Extracts Detroit's capture-verified HDR UI pass and submits it as a
    // separate OpenXR quad. It is independent and default-off.
    bool openxr_ui_quad{};
    bool openxr_ui_quad_head_locked{};
    std::string openxr_ui_mode{"off"};
    bool openxr_ui_mode_explicit{};
    float openxr_ui_safe_fraction{0.82f};
    float openxr_ui_quad_distance{2.0f};
    float openxr_ui_quad_width{2.0f};
    float openxr_ui_quad_vertical_offset{};
    float world_scale{1.0f};
    float ipd_multiplier{1.0f};
    float head_translation_scale{1.0f};
    bool comfort_camera_cuts{true};
    std::vector<std::string> openvr_instance_extensions{};
    std::vector<std::string> openvr_device_extensions{};
    std::string openvr_output_device_uuid{};
    std::string openvr_output_device_name{};
    std::filesystem::path source_path{};

    bool uses_openxr() const { return runtime == "openxr"; }
    bool uses_verified_sequential() const {
        return render_mode == "sequential_verified";
    }
    bool uses_quantic_native() const {
        return render_mode == "quantic_native";
    }
    bool uses_private_stereo() const {
        return render_mode == "afr" || render_mode == "same_state";
    }
    bool uses_stock_stereo() const { return render_mode == "stock_afr"; }
    bool tracks_openxr_ui() const {
        // Stock panels use the finished WSI image, not an intermediate Scaleform pass.
        return enabled && uses_openxr() && needs_openxr_presentation() && openxr_scene_copy && openxr_ui_quad &&
            !uses_stock_stereo();
    }
    bool needs_openxr_presentation() const {
        return monoscopic_preview || uses_private_stereo() || uses_stock_stereo();
    }
};

Config load_config_from_environment();
std::filesystem::path default_config_path();

} // namespace detroitvr
