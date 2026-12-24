#include "engine/QuanticSequentialStereoBridge.hpp"

#include "common/Log.hpp"
#include "runtime/OpenXRRuntime.hpp"

#include <Windows.h>

#include <safetyhook.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <limits>
#include <optional>
#include <sstream>

namespace detroitvr {
namespace {

// The Camera3D copy identifies the active CameraSystem. The renderer source
// consumer below immediately copies that system's 4x4 transform into its
// render-owned state, making it the narrowest safe place to substitute an eye.
constexpr std::uintptr_t kCameraSyncRva = 0xB2AED0;
constexpr std::uintptr_t kRendererSourceConsumerRva = 0x9C3CE0;
constexpr std::uintptr_t kCameraDirectorVtableRva = 0x1E55D60;
constexpr std::uintptr_t kExpectedImageSize = 0x38C1000;
constexpr std::uintptr_t kCameraSourceTransformOffset = 0x4E0;
constexpr float kDefaultHalfIpd = 0.032f;

constexpr std::array<uint8_t, 32> kCameraSyncSignature{
    0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x74,
    0x24, 0x18, 0x57, 0x48, 0x83, 0xEC, 0x70, 0x48,
    0x8B, 0xDA, 0x4C, 0x8D, 0x49, 0x10, 0x48, 0x8D,
    0x51, 0x0C, 0x48, 0x8B, 0xF9, 0x4C, 0x8D, 0x41,
};

constexpr std::array<uint8_t, 32> kRendererSourceConsumerSignature{
    0x48, 0x8B, 0xC4, 0x57, 0x41, 0x56, 0x41, 0x57,
    0x48, 0x81, 0xEC, 0xE0, 0x00, 0x00, 0x00, 0x48,
    0xC7, 0x44, 0x24, 0x30, 0xFE, 0xFF, 0xFF, 0xFF,
    0x48, 0x89, 0x58, 0x08, 0x48, 0x89, 0x68, 0x10,
};

template <typename T>
bool guarded_read(std::uintptr_t address, T& value) noexcept {
    __try {
        std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(value));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

template <typename T>
bool guarded_write(std::uintptr_t address, const T& value) noexcept {
    __try {
        std::memcpy(reinterpret_cast<void*>(address), &value, sizeof(value));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool address_has_signature(
    std::uintptr_t module,
    std::uintptr_t rva,
    const uint8_t* signature,
    std::size_t signature_size,
    std::size_t image_size) noexcept {
    return rva <= image_size && signature_size <= image_size - rva &&
        std::memcmp(reinterpret_cast<const void*>(module + rva), signature, signature_size) == 0;
}

bool target_matches_retail(std::uintptr_t module) noexcept {
    __try {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
        if (dos == nullptr || dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) {
            return false;
        }
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(module + dos->e_lfanew);
        return nt->Signature == IMAGE_NT_SIGNATURE &&
            nt->OptionalHeader.SizeOfImage == kExpectedImageSize &&
            address_has_signature(module, kCameraSyncRva, kCameraSyncSignature.data(), kCameraSyncSignature.size(), nt->OptionalHeader.SizeOfImage) &&
            address_has_signature(module, kRendererSourceConsumerRva, kRendererSourceConsumerSignature.data(), kRendererSourceConsumerSignature.size(), nt->OptionalHeader.SizeOfImage);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

struct Vec3 {
    float x{};
    float y{};
    float z{};
};

struct CameraState {
    float pitch{};
    float yaw{};
    float roll{};
    float position_x{};
    float position_y{};
    float position_z{};
    float at_x{};
    float at_y{};
    float at_z{};
    float focal_angle{};
};

// The Quantic source contains an affine camera-to-world matrix followed by
// a focal angle in radians. The renderer snapshot builder copies the matrix.
struct SourceTransform {
    std::array<float, 16> matrix{};
    float focal_angle_radians{};
};

bool finite(float value) noexcept {
    return std::isfinite(value) && std::abs(value) < 1000000.0f;
}

bool finite(const Vec3& value) noexcept {
    return finite(value.x) && finite(value.y) && finite(value.z);
}

float dot(const Vec3& left, const Vec3& right) noexcept {
    return left.x * right.x + left.y * right.y + left.z * right.z;
}

float length(const Vec3& value) noexcept {
    return std::sqrt(dot(value, value));
}

Vec3 scale(const Vec3& value, float scalar) noexcept {
    return {value.x * scalar, value.y * scalar, value.z * scalar};
}

Vec3 add(const Vec3& left, const Vec3& right) noexcept {
    return {left.x + right.x, left.y + right.y, left.z + right.z};
}

std::optional<Vec3> normalized(const Vec3& value) noexcept {
    const auto magnitude = length(value);
    if (!finite(magnitude) || magnitude < 0.5f || magnitude > 1.5f) {
        return std::nullopt;
    }
    return scale(value, 1.0f / magnitude);
}

Vec3 matrix_row(const SourceTransform& transform, std::size_t row) noexcept {
    const auto offset = row * 4;
    return {transform.matrix[offset], transform.matrix[offset + 1], transform.matrix[offset + 2]};
}

void set_matrix_row(SourceTransform& transform, std::size_t row, const Vec3& value) noexcept {
    const auto offset = row * 4;
    transform.matrix[offset] = value.x;
    transform.matrix[offset + 1] = value.y;
    transform.matrix[offset + 2] = value.z;
}

bool valid_camera(std::uintptr_t camera, CameraState& state) noexcept {
    if (camera == 0) {
        return false;
    }
    if (!guarded_read(camera + 0x08, state.pitch) ||
        !guarded_read(camera + 0x0C, state.yaw) ||
        !guarded_read(camera + 0x10, state.roll) ||
        !guarded_read(camera + 0x14, state.position_x) ||
        !guarded_read(camera + 0x18, state.position_y) ||
        !guarded_read(camera + 0x1C, state.position_z) ||
        !guarded_read(camera + 0x2C, state.at_x) ||
        !guarded_read(camera + 0x30, state.at_y) ||
        !guarded_read(camera + 0x34, state.at_z) ||
        !guarded_read(camera + 0x38, state.focal_angle)) {
        return false;
    }
    const std::array values{
        state.pitch, state.yaw, state.roll,
        state.position_x, state.position_y, state.position_z,
        state.at_x, state.at_y, state.at_z, state.focal_angle,
    };
    if (!std::ranges::all_of(values, [](float value) { return finite(value); }) ||
        state.focal_angle < 1.0f || state.focal_angle > 179.0f) {
        return false;
    }
    const auto at_length = length({state.at_x, state.at_y, state.at_z});
    return at_length >= 0.8f && at_length <= 1.2f;
}

bool read_source_transform(std::uintptr_t source, SourceTransform& transform) noexcept {
    return source != 0 && guarded_read(source, transform.matrix) &&
        guarded_read(source + sizeof(transform.matrix), transform.focal_angle_radians);
}

bool valid_source_transform(const SourceTransform& transform) noexcept {
    if (!std::ranges::all_of(transform.matrix, [](float value) { return finite(value); }) ||
        !finite(transform.focal_angle_radians) || transform.focal_angle_radians < 0.1f || transform.focal_angle_radians > 3.13f) {
        return false;
    }

    const auto right = normalized(matrix_row(transform, 0));
    const auto up = normalized(matrix_row(transform, 1));
    const auto forward = normalized(matrix_row(transform, 2));
    if (!right.has_value() || !up.has_value() || !forward.has_value() || !finite(matrix_row(transform, 3))) {
        return false;
    }
    return std::abs(dot(*right, *up)) < 0.15f &&
        std::abs(dot(*right, *forward)) < 0.15f &&
        std::abs(dot(*up, *forward)) < 0.15f;
}

bool source_matches_camera(const SourceTransform& transform, const CameraState& camera) noexcept {
    const auto source_forward = matrix_row(transform, 2);
    const auto source_position = matrix_row(transform, 3);
    const Vec3 camera_forward{camera.at_x, camera.at_y, camera.at_z};
    const Vec3 camera_position{camera.position_x, camera.position_y, camera.position_z};
    const auto forward_delta = length(add(source_forward, scale(camera_forward, -1.0f)));
    const auto position_delta = length(add(source_position, scale(camera_position, -1.0f)));
    return finite(forward_delta) && finite(position_delta) && forward_delta < 0.01f && position_delta < 0.01f;
}

bool write_source_transform(std::uintptr_t source, const SourceTransform& transform) noexcept {
    // The focal angle is authored game state; only the renderer-copied affine
    // matrix receives a temporary per-eye override.
    return guarded_write(source, transform.matrix);
}

bool apply_eye_pose(
    SourceTransform& transform,
    float head_yaw,
    float head_pitch,
    float signed_ipd) noexcept {
    const auto original_right = normalized(matrix_row(transform, 0));
    const auto original_up = normalized(matrix_row(transform, 1));
    const auto original_forward = normalized(matrix_row(transform, 2));
    if (!original_right.has_value() || !original_up.has_value() || !original_forward.has_value()) {
        return false;
    }

    const auto yaw_cosine = std::cos(head_yaw);
    const auto yaw_sine = std::sin(head_yaw);
    const auto pitch_cosine = std::cos(head_pitch);
    const auto pitch_sine = std::sin(head_pitch);

    // Compose the OpenXR yaw/pitch in the authored camera's local basis so
    // cinematic roll remains intact instead of rebuilding a world-up camera.
    const auto yaw_right = normalized(add(scale(*original_right, yaw_cosine), scale(*original_forward, yaw_sine)));
    const auto yaw_forward = normalized(add(scale(*original_forward, yaw_cosine), scale(*original_right, -yaw_sine)));
    if (!yaw_right.has_value() || !yaw_forward.has_value()) {
        return false;
    }
    const auto adjusted_forward = normalized(add(scale(*yaw_forward, pitch_cosine), scale(*original_up, pitch_sine)));
    const auto adjusted_up = normalized(add(scale(*original_up, pitch_cosine), scale(*yaw_forward, -pitch_sine)));
    if (!adjusted_forward.has_value() || !adjusted_up.has_value()) {
        return false;
    }

    auto position = matrix_row(transform, 3);
    position = add(position, scale(*yaw_right, signed_ipd));
    if (!finite(position)) {
        return false;
    }

    set_matrix_row(transform, 0, *yaw_right);
    set_matrix_row(transform, 1, *adjusted_up);
    set_matrix_row(transform, 2, *adjusted_forward);
    set_matrix_row(transform, 3, position);
    return valid_source_transform(transform);
}

} // namespace

class QuanticSequentialStereoBridge::Impl {
public:
    static __declspec(noinline) void __fastcall camera_sync_hook(void* camera, void* source) noexcept {
        if (auto* instance = s_active.load(std::memory_order_acquire); instance != nullptr) {
            instance->observe_camera_sync(camera, source);
        }
    }

    static __declspec(noinline) void __fastcall renderer_source_consumer_hook(
        void* renderer,
        void* source,
        float frame_delta,
        bool force_update) noexcept {
        if (auto* instance = s_active.load(std::memory_order_acquire); instance != nullptr) {
            instance->override_renderer_source_consumer(renderer, source, frame_delta, force_update);
        }
    }

    void observe_camera_sync(void* camera, void* source) noexcept {
        if (!m_camera_sync_hook.has_value()) {
            return;
        }

        m_camera_sync_hook->unsafe_fastcall<void>(camera, source);
        if (!m_enabled.load(std::memory_order_acquire) || !is_target_camera(reinterpret_cast<std::uintptr_t>(camera))) {
            return;
        }

        CameraState copied_camera{};
        SourceTransform authored_source{};
        const auto source_address = reinterpret_cast<std::uintptr_t>(source);
        if (!valid_camera(reinterpret_cast<std::uintptr_t>(camera), copied_camera) ||
            !read_source_transform(source_address, authored_source) ||
            !valid_source_transform(authored_source) ||
            !source_matches_camera(authored_source, copied_camera)) {
            return;
        }

        m_active_source.store(source_address, std::memory_order_release);
        m_active_camera.store(reinterpret_cast<std::uintptr_t>(camera), std::memory_order_release);
        if (!m_logged_source.exchange(true, std::memory_order_acq_rel)) {
            std::ostringstream stream;
            stream << "Detroit Camera3D observer validated renderer-source transform at 0x" << std::hex << source_address << std::dec
                   << "; the per-eye override is deferred to the renderer snapshot copy";
            log::write(log::Level::Info, stream.str());
        }
    }

    void override_renderer_source_consumer(
        void* renderer,
        void* source,
        float frame_delta,
        bool force_update) noexcept {
        if (!m_renderer_source_consumer_hook.has_value()) {
            return;
        }

        const auto call_original = [&] {
            m_renderer_source_consumer_hook->unsafe_fastcall<void>(renderer, source, frame_delta, force_update);
        };
        if (!m_enabled.load(std::memory_order_acquire)) {
            call_original();
            return;
        }

        const auto source_address = reinterpret_cast<std::uintptr_t>(source);
        const auto active_camera = m_active_camera.load(std::memory_order_acquire);
        if (renderer == nullptr || source_address == 0 || active_camera == 0 ||
            source_address != m_active_source.load(std::memory_order_acquire)) {
            call_original();
            return;
        }

        CameraState authored_camera{};
        SourceTransform authored_source{};
        if (!valid_camera(active_camera, authored_camera) ||
            !read_source_transform(source_address, authored_source) ||
            !valid_source_transform(authored_source) ||
            !source_matches_camera(authored_source, authored_camera)) {
            call_original();
            return;
        }

        float head_yaw{};
        float head_pitch{};
        if (auto* const openxr = m_openxr.load(std::memory_order_acquire); openxr != nullptr) {
            (void)openxr->head_rotation_relative(head_yaw, head_pitch);
        }
        if (!finite(head_yaw) || !finite(head_pitch) || std::abs(head_yaw) > 1.5f || std::abs(head_pitch) > 1.25f) {
            call_original();
            return;
        }

        const auto eye = m_next_eye.load(std::memory_order_acquire) & 1U;
        const auto half_ipd = m_half_ipd_units.load(std::memory_order_acquire);
        const auto signed_ipd = eye == 0 ? -half_ipd : half_ipd;
        auto eye_source = authored_source;
        if (!apply_eye_pose(eye_source, head_yaw, head_pitch, signed_ipd) ||
            !write_source_transform(source_address, eye_source)) {
            call_original();
            return;
        }

        // 9C3CE0 copies this matrix into its render-owned state before it
        // returns. Restore immediately so gameplay and the next authored tick
        // never inherit a left/right eye transform.
        m_adjusted_eye.store(eye, std::memory_order_release);
        m_adjustment_sequence.fetch_add(1, std::memory_order_release);
        if (!m_logged_active.exchange(true, std::memory_order_acq_rel)) {
            std::ostringstream stream;
            stream << std::fixed << std::setprecision(5)
                   << "Detroit renderer source-consumer bridge is active at source=0x" << std::hex << source_address << std::dec
                   << "; it temporarily overrides the matrix at the verified render-owned copy boundary"
                   << " half_ipd=" << half_ipd;
            log::write(log::Level::Info, stream.str());
        }

        call_original();
        if (!write_source_transform(source_address, authored_source)) {
            log::write(log::Level::Warning,
                "Detroit renderer source-consumer bridge could not restore the authored source matrix; disabling the sequential override");
            m_enabled.store(false, std::memory_order_release);
        }
    }

    std::optional<uint32_t> rendered_eye_pending() const noexcept {
        if (!m_enabled.load(std::memory_order_acquire)) {
            return std::nullopt;
        }
        const auto sequence = m_adjustment_sequence.load(std::memory_order_acquire);
        if (sequence == 0 || sequence == m_captured_sequence.load(std::memory_order_acquire)) {
            return std::nullopt;
        }
        return m_adjusted_eye.load(std::memory_order_acquire) & 1U;
    }

    void confirm_eye_captured(uint32_t eye) noexcept {
        const auto sequence = m_adjustment_sequence.load(std::memory_order_acquire);
        if (sequence == 0 || (m_adjusted_eye.load(std::memory_order_acquire) & 1U) != (eye & 1U)) {
            return;
        }
        m_captured_sequence.store(sequence, std::memory_order_release);
        m_next_eye.store((eye ^ 1U) & 1U, std::memory_order_release);
        if (eye == 1 && !m_logged_pair.exchange(true, std::memory_order_acq_rel)) {
            log::write(log::Level::Info,
                "Detroit renderer snapshot bridge captured its first left/right renderer-frame pair");
        }
    }

    bool is_target_camera(std::uintptr_t camera) const noexcept {
        std::uintptr_t director{};
        std::uintptr_t vtable{};
        const auto module = m_module.load(std::memory_order_acquire);
        return module != 0 && guarded_read(camera, director) && director != 0 &&
            guarded_read(director, vtable) && vtable == module + kCameraDirectorVtableRva;
    }

    std::optional<safetyhook::InlineHook> m_camera_sync_hook{};
    std::optional<safetyhook::InlineHook> m_renderer_source_consumer_hook{};
    std::atomic_bool m_enabled{};
    std::atomic_uintptr_t m_module{};
    std::atomic_uintptr_t m_active_source{};
    std::atomic_uintptr_t m_active_camera{};
    std::atomic<OpenXRRuntime*> m_openxr{};
    std::atomic<float> m_half_ipd_units{kDefaultHalfIpd};
    std::atomic_uint32_t m_next_eye{};
    std::atomic_uint32_t m_adjusted_eye{};
    std::atomic_uint64_t m_adjustment_sequence{};
    std::atomic_uint64_t m_captured_sequence{};
    std::atomic_bool m_logged_source{};
    std::atomic_bool m_logged_active{};
    std::atomic_bool m_logged_pair{};

    static std::atomic<Impl*> s_active;
};

std::atomic<QuanticSequentialStereoBridge::Impl*> QuanticSequentialStereoBridge::Impl::s_active{};

void QuanticSequentialStereoBridge::configure(
    bool enabled,
    float ipd_multiplier,
    float world_scale,
    OpenXRRuntime* openxr) {
    if (!enabled) {
        if (m_impl != nullptr) {
            m_impl->m_enabled.store(false, std::memory_order_release);
        }
        return;
    }

    if (!m_attempted) {
        m_attempted = true;
        const auto module = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
        if (module == 0 || !target_matches_retail(module)) {
            log::write(log::Level::Warning,
                "Detroit renderer source-consumer bridge stayed disabled: executable did not match the validated retail camera and renderer signatures");
            return;
        }

        auto* candidate = new Impl{};
        candidate->m_module.store(module, std::memory_order_release);
        auto camera_hook = safetyhook::InlineHook::create(
            reinterpret_cast<void*>(module + kCameraSyncRva),
            reinterpret_cast<void*>(&Impl::camera_sync_hook),
            safetyhook::InlineHook::StartDisabled);
        auto source_consumer_hook = safetyhook::InlineHook::create(
            reinterpret_cast<void*>(module + kRendererSourceConsumerRva),
            reinterpret_cast<void*>(&Impl::renderer_source_consumer_hook),
            safetyhook::InlineHook::StartDisabled);
        if (!camera_hook || !source_consumer_hook) {
            std::ostringstream stream;
            stream << "Detroit renderer source-consumer bridge could not create its guarded hooks (camera="
                   << (camera_hook ? "ok" : "failed") << ", consumer=" << (source_consumer_hook ? "ok" : "failed") << ')';
            log::write(log::Level::Warning, stream.str());
            delete candidate;
            return;
        }

        candidate->m_camera_sync_hook = std::move(*camera_hook);
        candidate->m_renderer_source_consumer_hook = std::move(*source_consumer_hook);
        Impl::s_active.store(candidate, std::memory_order_release);
        (void)candidate->m_camera_sync_hook->enable();
        (void)candidate->m_renderer_source_consumer_hook->enable();
        m_impl = candidate;
        log::write(log::Level::Info,
            "Detroit renderer source-consumer bridge installed: Camera3D remains observation-only and the verified renderer copy boundary owns the opt-in eye override");
    }

    if (m_impl == nullptr) {
        return;
    }
    const auto multiplier = std::clamp(ipd_multiplier, 0.25f, 4.0f);
    const auto scale = std::clamp(world_scale, 0.05f, 10.0f);
    m_impl->m_openxr.store(openxr, std::memory_order_release);
    m_impl->m_half_ipd_units.store(kDefaultHalfIpd * multiplier * scale, std::memory_order_release);
    m_impl->m_enabled.store(true, std::memory_order_release);
}

std::optional<uint32_t> QuanticSequentialStereoBridge::rendered_eye_pending() const noexcept {
    return m_impl != nullptr ? m_impl->rendered_eye_pending() : std::nullopt;
}

void QuanticSequentialStereoBridge::confirm_eye_captured(uint32_t eye) noexcept {
    if (m_impl != nullptr) {
        m_impl->confirm_eye_captured(eye);
    }
}

} // namespace detroitvr
