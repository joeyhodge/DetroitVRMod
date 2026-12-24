#include "common/Config.hpp"

#include <Windows.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cwctype>
#include <fstream>
#include <string>
#include <string_view>

namespace detroitvr {
namespace {

std::string trim(std::string value) {
    const auto is_space = [](unsigned char c) { return std::isspace(c) != 0; };
    value.erase(value.begin(), std::find_if_not(value.begin(), value.end(), is_space));
    value.erase(std::find_if_not(value.rbegin(), value.rend(), is_space).base(), value.end());
    return value;
}

bool parse_bool(const std::string& value, bool fallback) {
    if (value == "true" || value == "1") {
        return true;
    }
    if (value == "false" || value == "0") {
        return false;
    }
    return fallback;
}

std::vector<std::string> parse_extensions(const std::string& value) {
    std::vector<std::string> result;
    for (std::size_t begin = 0; begin < value.size();) {
        const auto end = value.find_first_of(" ;\t", begin);
        const auto extension = value.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
        if (!extension.empty()) {
            result.push_back(extension);
        }
        if (end == std::string::npos) {
            break;
        }
        begin = end + 1;
    }
    return result;
}

std::filesystem::path executable_path() {
    wchar_t module_path[MAX_PATH]{};
    const auto length = GetModuleFileNameW(nullptr, module_path, MAX_PATH);
    return length > 0 && length < MAX_PATH ? std::filesystem::path{module_path} : std::filesystem::path{};
}

bool is_detroit_process() {
    const auto filename = executable_path().filename().wstring();
    return _wcsicmp(filename.c_str(), L"DetroitBecomeHuman.exe") == 0;
}

std::filesystem::path runtime_config_path() {
    wchar_t local_app_data[MAX_PATH]{};
    const auto length = GetEnvironmentVariableW(L"LOCALAPPDATA", local_app_data, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        return {};
    }
    return std::filesystem::path{local_app_data} / L"DetroitVR" / L"detroitvr.toml";
}

void apply_value(Config& config, const std::string& key, const std::string& value) {
    try {
        if (key == "enabled") {
            config.enabled = parse_bool(value, config.enabled);
        } else if (key == "runtime") {
            auto normalized = value;
            std::transform(normalized.begin(), normalized.end(), normalized.begin(), [](unsigned char character) {
                return static_cast<char>(std::tolower(character));
            });
            if (normalized == "openvr" || normalized == "openxr") {
                config.runtime = std::move(normalized);
            }
        } else if (key == "verbose_logging") {
            config.verbose_logging = parse_bool(value, config.verbose_logging);
        } else if (key == "monoscopic_preview") {
            config.monoscopic_preview = parse_bool(value, config.monoscopic_preview);
        } else if (key == "external_scene_copy") {
            config.external_scene_copy = parse_bool(value, config.external_scene_copy);
        } else if (key == "openxr_scene_copy") {
            config.openxr_scene_copy = parse_bool(value, config.openxr_scene_copy);
        } else if (key == "render_mode") {
            auto normalized = value;
            std::transform(
                normalized.begin(), normalized.end(), normalized.begin(),
                [](unsigned char character) {
                    return static_cast<char>(std::tolower(character));
                });
            if (normalized == "mono" ||
                normalized == "afr" ||
                normalized == "stock_afr" ||
                normalized == "same_state" ||
                normalized == "quantic_native" ||
                normalized == "sequential_verified") {
                config.render_mode = std::move(normalized);
                config.render_mode_explicit = true;
            }
        } else if (key == "stereo_validation") {
            config.stereo_validation =
                parse_bool(value, config.stereo_validation);
        } else if (key == "stereo_require_compute_coherence") {
            config.stereo_require_compute_coherence =
                parse_bool(
                    value,
                    config.stereo_require_compute_coherence);
        } else if (key == "engine_vr_mode") {
            config.engine_vr_mode = static_cast<uint32_t>(std::stoul(value));
        } else if (key == "live_hotkeys") {
            config.live_hotkeys = parse_bool(value, config.live_hotkeys);
        } else if (key == "gamepad_shortcuts") {
            config.gamepad_shortcuts = parse_bool(value, config.gamepad_shortcuts);
        } else if (key == "stock_settings_menu") {
            config.stock_settings_menu = parse_bool(value, config.stock_settings_menu);
        } else if (key == "head_tracking_mouse_bridge") {
            config.head_tracking_mouse_bridge = parse_bool(value, config.head_tracking_mouse_bridge);
        } else if (key == "head_tracking_mouse_sensitivity") {
            config.head_tracking_mouse_sensitivity = std::clamp(std::stof(value), 1.0f, 5000.0f);
        } else if (key == "camera_system_probe") {
            config.camera_system_probe = parse_bool(value, config.camera_system_probe);
        } else if (key == "renderer_bridge_probe") {
            config.renderer_bridge_probe = parse_bool(value, config.renderer_bridge_probe);
        } else if (key == "renderer_snapshot_sequential_stereo") {
            config.renderer_snapshot_sequential_stereo =
                parse_bool(value, config.renderer_snapshot_sequential_stereo);
        } else if (key == "vulkan_depth_probe") {
            config.vulkan_depth_probe = parse_bool(value, config.vulkan_depth_probe);
        } else if (key == "vulkan_renderpass_iat_probe") {
            config.vulkan_renderpass_iat_probe = parse_bool(value, config.vulkan_renderpass_iat_probe);
        } else if (key == "vulkan_attachment_iat_probe") {
            config.vulkan_attachment_iat_probe = parse_bool(value, config.vulkan_attachment_iat_probe);
        } else if (key == "vulkan_camera_binding_probe") {
            config.vulkan_camera_binding_probe = parse_bool(value, config.vulkan_camera_binding_probe);
        } else if (key == "vulkan_camera_upload_probe") {
            config.vulkan_camera_upload_probe = parse_bool(value, config.vulkan_camera_upload_probe);
        } else if (key == "private_camera_resource_tracking") {
            config.private_camera_resource_tracking = parse_bool(value, config.private_camera_resource_tracking);
        } else if (key == "private_camera_native_tracking") {
            config.private_camera_native_tracking = parse_bool(value, config.private_camera_native_tracking);
        } else if (key == "private_camera_frame_scheduling") {
            config.private_camera_frame_scheduling = parse_bool(value, config.private_camera_frame_scheduling);
        } else if (key == "stock_eye_probe") {
            config.stock_eye_probe = value;
        } else if (key == "stock_eye_gpu_audit") {
            config.stock_eye_gpu_audit = parse_bool(value, config.stock_eye_gpu_audit);
        } else if (key == "stock_eye_matrix_sync") {
            config.stock_eye_matrix_sync = parse_bool(value, config.stock_eye_matrix_sync);
        } else if (key == "stock_hud_safe_area") {
            config.stock_hud_safe_area = parse_bool(value, config.stock_hud_safe_area);
        } else if (key == "stock_spectator_left") {
            config.stock_spectator_left = parse_bool(value, config.stock_spectator_left);
        } else if (key == "stock_disable_dof") {
            config.stock_disable_dof = parse_bool(value, config.stock_disable_dof);
        } else if (key == "stock_taa_current_color") {
            config.stock_taa_current_color = parse_bool(value, config.stock_taa_current_color);
        } else if (key == "private_camera_zone_shader_pack") {
            const auto path=std::filesystem::u8path(value);
            config.private_camera_zone_shader_pack=path.is_absolute() ? path : std::filesystem::path{};
        } else if (key == "vulkan_synchronized_sequential_stereo") {
            config.vulkan_synchronized_sequential_stereo = parse_bool(value, config.vulkan_synchronized_sequential_stereo);
        } else if (key == "synchronized_sequential_stereo") {
            config.synchronized_sequential_stereo = parse_bool(value, config.synchronized_sequential_stereo);
        } else if (key == "vulkan_native_same_frame_stereo") {
            config.vulkan_native_same_frame_stereo = parse_bool(
                value, config.vulkan_native_same_frame_stereo);
        } else if (key == "openxr_ui_quad") {
            config.openxr_ui_quad = parse_bool(value, config.openxr_ui_quad);
        } else if (key == "openxr_ui_quad_head_locked") {
            config.openxr_ui_quad_head_locked =
                parse_bool(value, config.openxr_ui_quad_head_locked);
        } else if (key == "openxr_ui_mode") {
            auto normalized = value;
            std::transform(
                normalized.begin(), normalized.end(),
                normalized.begin(),
                [](unsigned char character) {
                    return static_cast<char>(
                        std::tolower(character));
                });
            if (normalized == "off" ||
                normalized == "world_stable" ||
                normalized == "head_locked_safe") {
                config.openxr_ui_mode = std::move(normalized);
                config.openxr_ui_mode_explicit = true;
            }
        } else if (key == "openxr_ui_safe_fraction") {
            config.openxr_ui_safe_fraction =
                std::clamp(std::stof(value), 0.5f, 0.95f);
        } else if (key == "openxr_ui_quad_distance") {
            config.openxr_ui_quad_distance =
                std::clamp(std::stof(value), 0.25f, 10.0f);
        } else if (key == "openxr_ui_quad_width") {
            config.openxr_ui_quad_width =
                std::clamp(std::stof(value), 0.25f, 10.0f);
        } else if (key == "openxr_ui_quad_vertical_offset") {
            config.openxr_ui_quad_vertical_offset =
                std::clamp(std::stof(value), -5.0f, 5.0f);
        } else if (key == "world_scale") {
            config.world_scale = std::stof(value);
        } else if (key == "ipd_multiplier") {
            config.ipd_multiplier = std::stof(value);
        } else if (key == "head_translation_scale") {
            config.head_translation_scale = std::stof(value);
        } else if (key == "comfort_camera_cuts") {
            config.comfort_camera_cuts = parse_bool(value, config.comfort_camera_cuts);
        } else if (key == "openvr_instance_extensions") {
            config.openvr_instance_extensions = parse_extensions(value);
        } else if (key == "openvr_device_extensions") {
            config.openvr_device_extensions = parse_extensions(value);
        } else if (key == "openvr_output_device_uuid") {
            config.openvr_output_device_uuid = value;
        } else if (key == "openvr_output_device_name") {
            config.openvr_output_device_name = value;
        }
    } catch (...) {
        // A malformed optional value must never prevent the game from starting.
    }
}

} // namespace

std::filesystem::path default_config_path() {
    const auto process_path = executable_path();
    return process_path.empty() ? std::filesystem::path{} : process_path.parent_path() / L"detroitvr.toml";
}

Config load_config_from_environment() {
    Config config{};
    const auto* enabled = std::getenv("DETROITVR_ENABLE");
    config.enabled = enabled != nullptr && (std::string_view{enabled} == "1" || std::string_view{enabled} == "true");
    if (const auto* configured_path = std::getenv("DETROITVR_CONFIG"); configured_path != nullptr && configured_path[0] != '\0') {
        config.source_path = configured_path;
    } else if (is_detroit_process() && std::filesystem::exists(runtime_config_path())) {
        config.source_path = runtime_config_path();
    } else {
        config.source_path = default_config_path();
    }

    std::ifstream file{config.source_path};
    if (!file) {
        return config;
    }

    for (std::string line; std::getline(file, line);) {
        const auto comment = line.find('#');
        if (comment != std::string::npos) {
            line.erase(comment);
        }
        const auto delimiter = line.find('=');
        if (delimiter == std::string::npos) {
            continue;
        }
        auto key = trim(line.substr(0, delimiter));
        auto value = trim(line.substr(delimiter + 1));
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
            value = value.substr(1, value.size() - 2);
        }
        apply_value(config, key, value);
    }
    const auto rejected_verified_mode =
        config.uses_verified_sequential() ||
        (!config.render_mode_explicit &&
            config.vulkan_synchronized_sequential_stereo);
    config.rejected_legacy_stereo_requested = config.renderer_snapshot_sequential_stereo ||
        config.vulkan_synchronized_sequential_stereo || config.synchronized_sequential_stereo ||
        config.vulkan_native_same_frame_stereo;
    if (rejected_verified_mode) {
        // The 2026-09-03 retail runtime test deformed skinned meshes while the
        // static world remained mono. Never reactivate this route from either
        // the public selector or its legacy boolean alias.
        config.rejected_verified_sequential_requested = true;
        config.render_mode = "mono";
        config.vulkan_synchronized_sequential_stereo = false;
        config.renderer_snapshot_sequential_stereo = false;
        config.vulkan_native_same_frame_stereo = false;
        config.synchronized_sequential_stereo = false;
    } else if (config.uses_quantic_native() || config.uses_private_stereo() || config.uses_stock_stereo()) {
        // Native activation is quarantined. Keep this selector read-only;
        // never combine its observer with a raw SetVrMode request or any
        // retired matrix/descriptor/replay experiment.
        config.engine_vr_mode = 0;
        config.head_tracking_mouse_bridge = false;
        config.renderer_snapshot_sequential_stereo = false;
        config.vulkan_synchronized_sequential_stereo = false;
        config.synchronized_sequential_stereo = false;
        config.vulkan_native_same_frame_stereo = false;
    } else if (config.render_mode_explicit) {
        config.vulkan_synchronized_sequential_stereo = false;
    }
    // Old booleans are diagnostic history, not additional rendering modes.
    // In particular an explicit mono selector cannot accidentally start replay.
    config.renderer_snapshot_sequential_stereo = false;
    config.vulkan_synchronized_sequential_stereo = false;
    config.synchronized_sequential_stereo = false;
    config.vulkan_native_same_frame_stereo = false;
    config.private_camera_frame_scheduling = config.private_camera_frame_scheduling && config.enabled &&
        config.uses_openxr() && config.uses_quantic_native() &&
        config.private_camera_resource_tracking && config.private_camera_native_tracking;
    if (config.uses_private_stereo()) {
        // A requested mode is not a native-camera lease. Observe the real
        // source, but do not start early XR reservations without its adapter.
        const bool observe = config.enabled && config.uses_openxr();
        config.private_camera_resource_tracking = observe;
        config.private_camera_native_tracking = observe;
        config.private_camera_frame_scheduling = false;
        config.openxr_scene_copy = observe;
    }
    if(config.uses_stock_stereo()) {
        const bool observe=config.enabled && config.uses_openxr();
        config.private_camera_resource_tracking=observe;
        config.private_camera_native_tracking=observe;
        config.openxr_scene_copy=observe;
        config.stock_eye_matrix_sync=observe;
        config.openxr_ui_quad=observe;
        config.openxr_ui_quad_head_locked=false;
        config.monoscopic_preview=false;
        config.external_scene_copy=false;
    }
    if(!config.enabled || !config.uses_openxr() || config.render_mode!="afr") config.private_camera_zone_shader_pack.clear();
    if(!config.enabled || (config.stock_eye_probe!="control" && config.stock_eye_probe!="yaw"))
        config.stock_eye_probe="off";
    config.stock_eye_gpu_audit = config.stock_eye_gpu_audit && config.stock_eye_probe!="off";
    config.stock_eye_matrix_sync = config.stock_eye_matrix_sync &&
        (config.stock_eye_gpu_audit || config.uses_stock_stereo());
    if(config.stock_eye_probe!="off") {
        config.render_mode="mono";
        config.monoscopic_preview=false;
        config.openxr_scene_copy=false;
        config.external_scene_copy=false;
        config.openxr_ui_mode="off";
        config.openxr_ui_mode_explicit=true;
        config.private_camera_native_tracking=true;
        config.private_camera_resource_tracking=config.stock_eye_gpu_audit;
        config.private_camera_frame_scheduling=false;
        config.private_camera_zone_shader_pack.clear();
        config.engine_vr_mode=0;
        config.head_tracking_mouse_bridge=false;
        config.live_hotkeys=false;
    }
    if (config.openxr_ui_mode_explicit) {
        config.openxr_ui_quad = config.openxr_ui_mode != "off";
        config.openxr_ui_quad_head_locked =
            config.openxr_ui_mode == "head_locked_safe";
    } else if (config.openxr_ui_quad) {
        config.openxr_ui_mode =
            config.openxr_ui_quad_head_locked
            ? "head_locked_safe"
            : "world_stable";
    }
    return config;
}

} // namespace detroitvr
