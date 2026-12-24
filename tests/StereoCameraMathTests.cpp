#include "common/Config.hpp"
#include "common/StereoCameraMath.hpp"
#include "common/UiQuadLayout.hpp"
#include "engine/QuanticStereoProof.hpp"

#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>

namespace {

using detroitvr::stereo::EyePose;
using detroitvr::stereo::Matrix4;
using detroitvr::stereo::PatchSettings;
using detroitvr::stereo::PatchedCamera;

constexpr Matrix4 kIdentity{
    1.0f, 0.0f, 0.0f, 0.0f,
    0.0f, 1.0f, 0.0f, 0.0f,
    0.0f, 0.0f, 1.0f, 0.0f,
    0.0f, 0.0f, 0.0f, 1.0f,
};

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

bool near(float left, float right, float tolerance = 0.0001f) {
    return std::abs(left - right) <= tolerance;
}

EyePose identity_eye() {
    EyePose eye{};
    eye.orientation_valid = true;
    eye.position_valid = true;
    eye.fov = {
        -0.785398163f,
        0.785398163f,
        -0.785398163f,
        0.785398163f,
    };
    return eye;
}

} // namespace

int main() {
    PatchedCamera patched{};
    auto eye = identity_eye();
    require(
        detroitvr::stereo::patch_camera(
            kIdentity, kIdentity, eye, PatchSettings{}, patched),
        "identity camera should patch");
    require(near(patched.view[15], 1.0f), "view remains affine");
    require(near(patched.projection[0], 1.0f), "symmetric horizontal FOV");
    require(near(patched.projection[5], 1.0f), "symmetric vertical FOV");

    eye.eye_offset.x = 0.032f;
    require(
        detroitvr::stereo::patch_camera(
            kIdentity, kIdentity, eye, PatchSettings{}, patched),
        "translated eye should patch");
    require(
        near(patched.view[12], -0.032f),
        "positive OpenXR eye X becomes inverse view translation");

    eye = identity_eye();
    eye.orientation = {0.0f, 0.382683432f, 0.0f, 0.923879533f};
    require(
        detroitvr::stereo::patch_camera(
            kIdentity, kIdentity, eye, PatchSettings{}, patched),
        "yaw eye should patch");
    require(
        std::abs(patched.view[2]) > 0.5f &&
            std::abs(patched.view[8]) > 0.5f,
        "yaw changes the view basis");

    Matrix4 reversed_z = kIdentity;
    reversed_z[10] = 0.0001f;
    reversed_z[14] = 0.1f;
    eye = identity_eye();
    require(
        detroitvr::stereo::patch_camera(
            reversed_z, kIdentity, eye, PatchSettings{}, patched),
        "reversed-Z projection should patch");
    require(
        near(patched.projection[10], reversed_z[10]) &&
            near(patched.projection[14], reversed_z[14]),
        "OpenXR FOV update preserves Detroit depth terms");

    eye.orientation_valid = false;
    require(
        !detroitvr::stereo::patch_camera(
            kIdentity, kIdentity, eye, PatchSettings{}, patched),
        "invalid orientation must fail closed");

    const detroitvr::ui::AngularBounds wide_bounds{
        1.0f, 1.0f, 1.0f, 1.0f};
    require(
        near(
            detroitvr::ui::fit_head_locked_width(
                2.0f, 2.0f, 16.0f / 9.0f, 0.82f,
                wide_bounds),
            2.0f),
        "safe UI fit preserves an already-visible panel");
    const detroitvr::ui::AngularBounds narrow_vertical{
        1.0f, 1.0f, 0.2f, 0.2f};
    const auto fitted_width =
        detroitvr::ui::fit_head_locked_width(
            3.0f, 2.0f, 16.0f / 9.0f, 0.82f,
            narrow_vertical);
    require(
        fitted_width < 1.2f && fitted_width > 1.1f,
        "safe UI fit letterboxes against the vertical FOV");

    const auto portrait_fit = detroitvr::ui::aspect_fit_rect(
        1920, 1080, 2472, 2416);
    require(
        portrait_fit.x == 0 && portrait_fit.y == 512 &&
            portrait_fit.width == 2472 &&
            portrait_fit.height == 1391,
        "mono fallback preserves the complete 16:9 image with vertical letterboxing");
    const auto landscape_fit = detroitvr::ui::aspect_fit_rect(
        1080, 1920, 2400, 1200);
    require(
        landscape_fit.x == 862 && landscape_fit.y == 0 &&
            landscape_fit.width == 675 &&
            landscape_fit.height == 1200,
        "aspect fit centers portrait content with horizontal letterboxing");
    require(
        detroitvr::ui::aspect_fit_rect(0, 1080, 2472, 2416).width == 0,
        "aspect fit fails closed for an invalid extent");

    std::array<float, 16> left_matrix = kIdentity;
    std::array<float, 16> right_matrix = kIdentity;
    require(
        !detroitvr::valid_quantic_eye_matrix_pair(
            left_matrix, right_matrix),
        "identical engine eye matrices must be rejected");
    right_matrix[12] = 0.064f;
    float eye_delta{};
    require(
        detroitvr::valid_quantic_eye_matrix_pair(
            left_matrix, right_matrix, &eye_delta) &&
            near(eye_delta, 0.064f),
        "finite distinct engine eye matrices should be accepted");

    const auto config_path =
        std::filesystem::temp_directory_path() /
        "detroitvr-quantic-native-test.toml";
    {
        std::ofstream config_file{config_path};
        config_file
            << "render_mode = \"quantic_native\"\n"
            << "engine_vr_mode = 4\n"
            << "head_tracking_mouse_bridge = true\n"
            << "renderer_snapshot_sequential_stereo = true\n"
            << "vulkan_synchronized_sequential_stereo = true\n"
            << "synchronized_sequential_stereo = true\n"
            << "vulkan_native_same_frame_stereo = true\n";
    }
    _putenv_s("DETROITVR_ENABLE", "1");
    _putenv_s("DETROITVR_CONFIG", config_path.string().c_str());
    const auto quantic_config = detroitvr::load_config_from_environment();
    std::error_code remove_error{};
    std::filesystem::remove(config_path, remove_error);
    require(
        quantic_config.uses_quantic_native() &&
            quantic_config.engine_vr_mode == 0 &&
            !quantic_config.head_tracking_mouse_bridge &&
            !quantic_config.renderer_snapshot_sequential_stereo &&
            !quantic_config.vulkan_synchronized_sequential_stereo &&
            !quantic_config.synchronized_sequential_stereo &&
            !quantic_config.vulkan_native_same_frame_stereo,
        "quantic-native config must isolate every retired stereo path");
    require(quantic_config.live_hotkeys,"live hotkeys have a usable default without editing the user's config");
    require(quantic_config.gamepad_shortcuts,"gamepad shortcuts are available without an edit");
    require(quantic_config.stock_settings_menu,"stock settings menu defaults on");
    {
        std::ofstream config_file{config_path};
        config_file << "gamepad_shortcuts = false\n";
        config_file << "stock_settings_menu = false\n";
    }
    const auto keyboard_only=detroitvr::load_config_from_environment();
    require(!keyboard_only.gamepad_shortcuts && keyboard_only.live_hotkeys,"controller opt-out preserves keyboard controls");
    require(!keyboard_only.stock_settings_menu,"settings menu opt-out");
    {
        std::ofstream config_file{config_path};
        config_file << "live_hotkeys = false\n";
    }
    require(!detroitvr::load_config_from_environment().live_hotkeys,"live hotkeys can be disabled explicitly");
    std::filesystem::remove(config_path,remove_error);

    require(!quantic_config.private_camera_frame_scheduling,
        "early frame scheduling stays off unless separately requested");
    for (unsigned missing = 0; missing < 6; ++missing) {
        {
            std::ofstream config_file{config_path};
            config_file << "runtime = \"" << (missing == 1 ? "openvr" : "openxr") << "\"\n"
                << "render_mode = \"" << (missing == 2 ? "mono" : "quantic_native") << "\"\n"
                << "private_camera_frame_scheduling = true\n"
                << "private_camera_resource_tracking = " << (missing == 3 ? "false" : "true") << '\n'
                << "private_camera_native_tracking = " << (missing == 4 ? "false" : "true") << '\n';
        }
        _putenv_s("DETROITVR_ENABLE", missing == 0 ? "0" : "1");
        const auto configured = detroitvr::load_config_from_environment();
        require(configured.private_camera_frame_scheduling == (missing == 5),
            "early scheduling requires enabled OpenXR, native selector and both observers");
        require(!configured.vulkan_synchronized_sequential_stereo && !configured.vulkan_native_same_frame_stereo,
            "timing opt-in never reactivates retired stereo experiments");
    }
    for (const auto* mode : {"afr", "same_state"}) for (unsigned disabled{}; disabled < 3; ++disabled) {
        {
            std::ofstream config_file{config_path};
            config_file << "runtime = \"" << (disabled == 2 ? "openvr" : "openxr") << "\"\n"
                << "render_mode = \"" << mode << "\"\n"
                << "monoscopic_preview = false\nengine_vr_mode = 4\n"
                << "openxr_ui_mode = \"world_stable\"\n"
                << "head_tracking_mouse_bridge = true\nprivate_camera_frame_scheduling = true\n"
                << "renderer_snapshot_sequential_stereo = true\nsynchronized_sequential_stereo = true\n"
                << "vulkan_synchronized_sequential_stereo = true\nvulkan_native_same_frame_stereo = true\n";
        }
        _putenv_s("DETROITVR_ENABLE", disabled == 1 ? "0" : "1");
        const auto configured = detroitvr::load_config_from_environment();
        require(configured.render_mode == mode && configured.uses_private_stereo() &&
            configured.needs_openxr_presentation() && !configured.monoscopic_preview,
            "explicit geometry mode never silently becomes mono or depends on preview");
        require(!configured.engine_vr_mode && !configured.head_tracking_mouse_bridge &&
            !configured.renderer_snapshot_sequential_stereo && !configured.synchronized_sequential_stereo &&
            !configured.vulkan_synchronized_sequential_stereo && !configured.vulkan_native_same_frame_stereo &&
            !configured.private_camera_frame_scheduling,
            "new modes cannot enable quarantined mutation/replay or unowned early reservations");
        require(configured.private_camera_native_tracking == (disabled == 0) &&
            configured.private_camera_resource_tracking == (disabled == 0) &&
            configured.openxr_scene_copy == (disabled == 0),
            "only enabled OpenXR modes arm the private observation surface");
        require(configured.tracks_openxr_ui() == (disabled == 0) && !configured.openxr_ui_quad_head_locked,
            "verified UI stays armed through present without a mono preview");
    }
    for (unsigned mode{};mode<3;++mode) {
        {
            std::ofstream config_file{config_path};
            config_file << "runtime = \"openxr\"\nrender_mode = \"afr\"\n"
                << "stock_eye_probe = \"" << (mode==0 ? "off" : "yaw") << "\"\n"
                << "stock_eye_gpu_audit = " << (mode==1 ? "false" : "true") << '\n'
                << "stock_eye_matrix_sync = true\n";
        }
        _putenv_s("DETROITVR_ENABLE", "1");
        const auto configured=detroitvr::load_config_from_environment();
        require(configured.stock_eye_gpu_audit==(mode==2),"GPU audit is opt-in only within the stock-eye probe");
        require(configured.stock_eye_matrix_sync==(mode==2),"matrix dependency is scoped to the stock-eye GPU audit");
        if(mode) require(configured.private_camera_resource_tracking==(mode==2) && !configured.needs_openxr_presentation() &&
            !configured.openxr_scene_copy && !configured.private_camera_frame_scheduling,
            "stock GPU observation must not activate an XR runtime or the replacement renderer");
    }
    std::filesystem::remove(config_path, remove_error);
    _putenv_s("DETROITVR_ENABLE", "");
    _putenv_s("DETROITVR_CONFIG", "");

    std::cout << "StereoCameraMath tests passed\n";
    return EXIT_SUCCESS;
}
