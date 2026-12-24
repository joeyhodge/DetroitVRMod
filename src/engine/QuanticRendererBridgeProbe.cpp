#include "engine/QuanticRendererBridgeProbe.hpp"

#include "common/Log.hpp"
#include "runtime/OpenXRRuntime.hpp"

#include <Windows.h>

#include <safetyhook.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <optional>
#include <sstream>

namespace detroitvr {
namespace {

constexpr std::uintptr_t kRendererSnapshotCopyRva = 0x2CB250;
constexpr std::uintptr_t kExpectedImageSize = 0x38C1000;
constexpr std::uintptr_t kViewSourceOffset = 0xD0;
constexpr std::uintptr_t kRendererSnapshotOffset = 0x20690;
constexpr std::uintptr_t kCamera3DOffset = 0x1350;
constexpr std::uintptr_t kCameraParentOffset = 0x0;
constexpr std::uintptr_t kCameraAngleXOffset = 0x08;
constexpr std::uintptr_t kCameraAngleYOffset = 0x0C;
constexpr std::uintptr_t kCameraPositionXOffset = 0x14;
constexpr std::uintptr_t kCameraPositionYOffset = 0x18;
constexpr std::uintptr_t kCameraPositionZOffset = 0x1C;
constexpr std::uintptr_t kCameraAtXOffset = 0x2C;
constexpr std::uintptr_t kCameraAtYOffset = 0x30;
constexpr std::uintptr_t kCameraAtZOffset = 0x34;
constexpr std::uintptr_t kCameraFocalAngleVOffset = 0x38;
constexpr std::uintptr_t kViewFingerprintSearchBytes = 0x1800;
constexpr std::uintptr_t kFocalAngleFromAngleOffset = 0x30;
constexpr std::uintptr_t kRendererMatrixCatalogBegin = 0x100;
constexpr std::uintptr_t kRendererMatrixCatalogEnd = 0x900;

// Prologue through the source-object capture. This binds the hook to the
// retail renderer snapshot path without depending on call-displacement bytes.
constexpr std::array<uint8_t, 36> kRendererSnapshotCopySignature{
    0x48, 0x89, 0x5C, 0x24, 0x08,
    0x48, 0x89, 0x6C, 0x24, 0x10,
    0x48, 0x89, 0x74, 0x24, 0x18,
    0x57,
    0x48, 0x83, 0xEC, 0x20,
    0x48, 0x8B, 0xF1,
    0x49, 0x8B, 0xE8,
    0x48, 0x81, 0xC1, 0x90, 0x06, 0x02, 0x00,
    0x48, 0x8B, 0xDA,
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

bool add_offset(std::uintptr_t base, std::uintptr_t offset, std::uintptr_t& result) noexcept {
    if (base == 0 || base > UINTPTR_MAX - offset) {
        return false;
    }
    result = base + offset;
    return true;
}

std::uintptr_t find_embedded_pointer(
    std::uintptr_t source,
    std::uintptr_t target) noexcept {
    if (source == 0 || target == 0) {
        return UINTPTR_MAX;
    }

    MEMORY_BASIC_INFORMATION region{};
    if (VirtualQuery(reinterpret_cast<const void*>(source), &region, sizeof(region)) != sizeof(region) ||
        region.State != MEM_COMMIT || (region.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) {
        return UINTPTR_MAX;
    }

    const auto region_start = reinterpret_cast<std::uintptr_t>(region.BaseAddress);
    const auto region_end = region_start + region.RegionSize;
    const auto bounded_end = source > UINTPTR_MAX - 0x4000ULL ? UINTPTR_MAX : source + 0x4000ULL;
    const auto scan_end = std::min(region_end, bounded_end);
    for (auto address = source; address + sizeof(std::uintptr_t) <= scan_end; address += sizeof(std::uintptr_t)) {
        std::uintptr_t value{};
        if (guarded_read(address, value) && value == target) {
            return address - source;
        }
    }
    return UINTPTR_MAX;
}

bool target_matches_retail(std::uintptr_t module) noexcept {
    __try {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
        if (dos == nullptr || dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) {
            return false;
        }
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(module + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.SizeOfImage != kExpectedImageSize ||
            kRendererSnapshotCopyRva + kRendererSnapshotCopySignature.size() > nt->OptionalHeader.SizeOfImage) {
            return false;
        }
        return std::memcmp(
                   reinterpret_cast<const void*>(module + kRendererSnapshotCopyRva),
                   kRendererSnapshotCopySignature.data(),
                   kRendererSnapshotCopySignature.size()) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

struct CameraSnapshot {
    uint32_t angle_x{};
    uint32_t angle_y{};
    uint32_t angle_z{};
    uint32_t position_x{};
    uint32_t position_y{};
    uint32_t position_z{};
    uint32_t at_x{};
    uint32_t at_y{};
    uint32_t at_z{};
    uint32_t focal_angle_v{};
};

bool read_camera_snapshot(std::uintptr_t camera_system, CameraSnapshot& snapshot, std::uintptr_t& parent) noexcept {
    std::uintptr_t camera{};
    if (!add_offset(camera_system, kCamera3DOffset, camera) ||
        !guarded_read(camera + kCameraParentOffset, parent)) {
        return false;
    }
    return guarded_read(camera + kCameraAngleXOffset, snapshot.angle_x) &&
        guarded_read(camera + kCameraAngleYOffset, snapshot.angle_y) &&
        guarded_read(camera + 0x10, snapshot.angle_z) &&
        guarded_read(camera + kCameraPositionXOffset, snapshot.position_x) &&
        guarded_read(camera + kCameraPositionYOffset, snapshot.position_y) &&
        guarded_read(camera + kCameraPositionZOffset, snapshot.position_z) &&
        guarded_read(camera + kCameraAtXOffset, snapshot.at_x) &&
        guarded_read(camera + kCameraAtYOffset, snapshot.at_y) &&
        guarded_read(camera + kCameraAtZOffset, snapshot.at_z) &&
        guarded_read(camera + kCameraFocalAngleVOffset, snapshot.focal_angle_v);
}

float as_float(uint32_t bits) noexcept {
    return std::bit_cast<float>(bits);
}

bool nearly_equal(float left, float right) noexcept {
    if (!std::isfinite(left) || !std::isfinite(right)) {
        return false;
    }
    return std::abs(left - right) <= 0.001f * (1.0f + std::max(std::abs(left), std::abs(right)));
}

bool matrix_near(const std::array<float, 16>& left, const std::array<float, 16>& right) noexcept {
    for (std::size_t index{}; index < left.size(); ++index) {
        if (!nearly_equal(left[index], right[index])) {
            return false;
        }
    }
    return true;
}

struct Vec3 {
    float x{};
    float y{};
    float z{};
};

float dot(Vec3 left, Vec3 right) noexcept {
    return left.x * right.x + left.y * right.y + left.z * right.z;
}

float length(Vec3 value) noexcept {
    return std::sqrt(dot(value, value));
}

std::optional<Vec3> normalized(Vec3 value) noexcept {
    const auto magnitude = length(value);
    if (!std::isfinite(magnitude) || magnitude < 0.5f || magnitude > 1.5f) {
        return std::nullopt;
    }
    return Vec3{value.x / magnitude, value.y / magnitude, value.z / magnitude};
}

Vec3 add(Vec3 left, Vec3 right) noexcept {
    return {left.x + right.x, left.y + right.y, left.z + right.z};
}

Vec3 scale(Vec3 value, float scalar) noexcept {
    return {value.x * scalar, value.y * scalar, value.z * scalar};
}

bool finite(Vec3 value) noexcept {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

Vec3 matrix_column(const std::array<float, 16>& matrix, std::size_t column) noexcept {
    const auto offset = column * 4;
    return {matrix[offset], matrix[offset + 1], matrix[offset + 2]};
}

void set_matrix_column(std::array<float, 16>& matrix, std::size_t column, Vec3 value) noexcept {
    const auto offset = column * 4;
    matrix[offset] = value.x;
    matrix[offset + 1] = value.y;
    matrix[offset + 2] = value.z;
}

bool valid_affine_camera_matrix(const std::array<float, 16>& matrix) noexcept {
    for (const auto value : matrix) {
        if (!std::isfinite(value) || std::abs(value) > 100000.0f) {
            return false;
        }
    }
    if (!nearly_equal(matrix[3], 0.0f) || !nearly_equal(matrix[7], 0.0f) ||
        !nearly_equal(matrix[11], 0.0f) || !nearly_equal(matrix[15], 1.0f)) {
        return false;
    }
    const auto right = normalized(matrix_column(matrix, 0));
    const auto up = normalized(matrix_column(matrix, 1));
    const auto forward = normalized(matrix_column(matrix, 2));
    const auto position = matrix_column(matrix, 3);
    return right && up && forward && finite(position) &&
        std::abs(dot(*right, *up)) < 0.15f &&
        std::abs(dot(*right, *forward)) < 0.15f &&
        std::abs(dot(*up, *forward)) < 0.15f;
}

bool valid_copied_matrix_slot(const std::array<float, 16>& matrix) noexcept {
    uint32_t non_zero_values{};
    for (const auto value : matrix) {
        if (!std::isfinite(value) || std::abs(value) > 100000.0f) {
            return false;
        }
        if (std::abs(value) >= 0.0001f) {
            ++non_zero_values;
        }
    }
    // This intentionally accepts unusual renderer math as well as classic
    // view/projection forms. Exact byte-for-byte source/destination copying
    // and later exact Vulkan matching keep it diagnostic-only and specific.
    return non_zero_values >= 4;
}

bool add_snapshot_matrix(
    std::array<std::array<float, 16>, kRendererSnapshotMatrixCount>& matrices,
    std::array<uint32_t, kRendererSnapshotMatrixCount>& offsets,
    uint32_t& count,
    const std::array<float, 16>& matrix,
    std::uintptr_t offset) noexcept {
    if (count >= matrices.size() || offset > UINT32_MAX) {
        return false;
    }
    for (uint32_t index{}; index < count; ++index) {
        if (matrix_near(matrices[index], matrix)) {
            return false;
        }
    }
    matrices[count] = matrix;
    offsets[count] = static_cast<uint32_t>(offset);
    ++count;
    return true;
}

void collect_renderer_snapshot_matrices(
    std::uintptr_t view_source,
    std::uintptr_t destination_snapshot,
    std::uintptr_t primary_offset,
    const std::array<float, 16>& primary_matrix,
    std::array<std::array<float, 16>, kRendererSnapshotMatrixCount>& matrices,
    std::array<uint32_t, kRendererSnapshotMatrixCount>& offsets,
    uint32_t& count) noexcept {
    count = 0;
    (void)add_snapshot_matrix(matrices, offsets, count, primary_matrix, primary_offset);

    // The verified snapshot-copy routine moves this contiguous renderer block
    // verbatim. It contains both the active view and pre-composed transforms
    // that may be the actual GPU-facing camera payload.
    for (std::uintptr_t offset = kRendererMatrixCatalogBegin;
         offset + sizeof(float) * 16 <= kRendererMatrixCatalogEnd && count < matrices.size();
         offset += sizeof(float) * 16) {
        std::array<float, 16> source_matrix{};
        std::array<float, 16> copied_matrix{};
        if (!guarded_read(view_source + offset, source_matrix) ||
            !guarded_read(destination_snapshot + offset, copied_matrix) ||
            !matrix_near(source_matrix, copied_matrix) || !valid_copied_matrix_slot(copied_matrix)) {
            continue;
        }
        (void)add_snapshot_matrix(matrices, offsets, count, copied_matrix, offset);
    }
}

std::array<float, 16> inverse_rigid_column_matrix(const std::array<float, 16>& matrix) noexcept {
    std::array<float, 16> inverse{};
    inverse[0] = matrix[0];
    inverse[1] = matrix[4];
    inverse[2] = matrix[8];
    inverse[4] = matrix[1];
    inverse[5] = matrix[5];
    inverse[6] = matrix[9];
    inverse[8] = matrix[2];
    inverse[9] = matrix[6];
    inverse[10] = matrix[10];
    inverse[12] = -(matrix[12] * matrix[0] + matrix[13] * matrix[4] + matrix[14] * matrix[8]);
    inverse[13] = -(matrix[12] * matrix[1] + matrix[13] * matrix[5] + matrix[14] * matrix[9]);
    inverse[14] = -(matrix[12] * matrix[2] + matrix[13] * matrix[6] + matrix[14] * matrix[10]);
    inverse[15] = 1.0f;
    return inverse;
}

bool apply_direct_eye_pose(std::array<float, 16>& pose, float head_yaw, float head_pitch, float signed_ipd) noexcept {
    const auto original_right = normalized(matrix_column(pose, 0));
    const auto original_up = normalized(matrix_column(pose, 1));
    const auto original_forward = normalized(matrix_column(pose, 2));
    if (!original_right || !original_up || !original_forward) {
        return false;
    }

    const auto yaw_cosine = std::cos(head_yaw);
    const auto yaw_sine = std::sin(head_yaw);
    const auto pitch_cosine = std::cos(head_pitch);
    const auto pitch_sine = std::sin(head_pitch);
    const auto yaw_right = normalized(add(scale(*original_right, yaw_cosine), scale(*original_forward, yaw_sine)));
    const auto yaw_forward = normalized(add(scale(*original_forward, yaw_cosine), scale(*original_right, -yaw_sine)));
    if (!yaw_right || !yaw_forward) {
        return false;
    }
    const auto adjusted_forward = normalized(add(scale(*yaw_forward, pitch_cosine), scale(*original_up, pitch_sine)));
    const auto adjusted_up = normalized(add(scale(*original_up, pitch_cosine), scale(*yaw_forward, -pitch_sine)));
    if (!adjusted_forward || !adjusted_up) {
        return false;
    }

    const auto position = add(matrix_column(pose, 3), scale(*yaw_right, signed_ipd));
    if (!finite(position)) {
        return false;
    }
    set_matrix_column(pose, 0, *yaw_right);
    set_matrix_column(pose, 1, *adjusted_up);
    set_matrix_column(pose, 2, *adjusted_forward);
    set_matrix_column(pose, 3, position);
    return valid_affine_camera_matrix(pose);
}

bool apply_openxr_eye_pose(
    std::array<float, 16>& pose,
    const OpenXRStereoView& view,
    float fallback_signed_ipd,
    float world_units_per_meter,
    float ipd_multiplier,
    float head_translation_scale) noexcept {
    const auto original_right = normalized(matrix_column(pose, 0));
    const auto original_up = normalized(matrix_column(pose, 1));
    const auto original_forward = normalized(matrix_column(pose, 2));
    if (!original_right || !original_up || !original_forward) {
        return false;
    }

    auto orientation = view.pose.orientation;
    const auto magnitude = std::sqrt(
        orientation.x * orientation.x + orientation.y * orientation.y +
        orientation.z * orientation.z + orientation.w * orientation.w);
    if (!std::isfinite(magnitude) || magnitude < 0.9f || magnitude > 1.1f) {
        return false;
    }
    const auto inverse_magnitude = 1.0f / magnitude;
    orientation.x *= inverse_magnitude;
    orientation.y *= inverse_magnitude;
    orientation.z *= inverse_magnitude;
    orientation.w *= inverse_magnitude;

    const auto cross = [](Vec3 left, Vec3 right) {
        return Vec3{
            left.y * right.z - left.z * right.y,
            left.z * right.x - left.x * right.z,
            left.x * right.y - left.y * right.x,
        };
    };
    const auto rotate = [&orientation, &cross](Vec3 value) {
        const Vec3 q{orientation.x, orientation.y, orientation.z};
        const auto first = cross(q, value);
        const auto second = cross(q, first);
        return add(value, scale(add(scale(first, orientation.w), second), 2.0f));
    };
    const auto map_openxr_axis = [&](Vec3 value) {
        return add(
            add(scale(*original_right, value.x), scale(*original_up, value.y)),
            scale(*original_forward, -value.z));
    };

    const auto adjusted_right =
        normalized(map_openxr_axis(rotate(Vec3{1.0f, 0.0f, 0.0f})));
    const auto adjusted_up =
        normalized(map_openxr_axis(rotate(Vec3{0.0f, 1.0f, 0.0f})));
    const auto adjusted_forward =
        normalized(map_openxr_axis(rotate(Vec3{0.0f, 0.0f, -1.0f})));
    if (!adjusted_right || !adjusted_up || !adjusted_forward) {
        return false;
    }

    Vec3 translation{};
    if ((view.state_flags & XR_VIEW_STATE_POSITION_VALID_BIT) != 0) {
        const auto& head = view.head_position;
        const auto& eye = view.eye_offset;
        if (!std::isfinite(head.x) || !std::isfinite(head.y) ||
            !std::isfinite(head.z) || !std::isfinite(eye.x) ||
            !std::isfinite(eye.y) || !std::isfinite(eye.z) ||
            std::abs(head.x) > 5.0f || std::abs(head.y) > 5.0f ||
            std::abs(head.z) > 5.0f || std::abs(eye.x) > 0.2f ||
            std::abs(eye.y) > 0.2f || std::abs(eye.z) > 0.2f) {
            return false;
        }
        translation = map_openxr_axis(Vec3{
            head.x * world_units_per_meter * head_translation_scale +
                eye.x * world_units_per_meter * ipd_multiplier,
            head.y * world_units_per_meter * head_translation_scale +
                eye.y * world_units_per_meter * ipd_multiplier,
            head.z * world_units_per_meter * head_translation_scale +
                eye.z * world_units_per_meter * ipd_multiplier,
        });
    } else {
        translation = scale(*adjusted_right, fallback_signed_ipd);
    }

    const auto position = add(matrix_column(pose, 3), translation);
    if (!finite(position)) {
        return false;
    }
    set_matrix_column(pose, 0, *adjusted_right);
    set_matrix_column(pose, 1, *adjusted_up);
    set_matrix_column(pose, 2, *adjusted_forward);
    set_matrix_column(pose, 3, position);
    return valid_affine_camera_matrix(pose);
}

bool apply_inverse_eye_pose(
    std::array<float, 16>& inverse_view,
    float head_yaw,
    float head_pitch,
    float signed_ipd) noexcept {
    if (!valid_affine_camera_matrix(inverse_view)) {
        return false;
    }
    auto pose = inverse_rigid_column_matrix(inverse_view);
    if (!apply_direct_eye_pose(pose, head_yaw, head_pitch, signed_ipd)) {
        return false;
    }
    inverse_view = inverse_rigid_column_matrix(pose);
    return valid_affine_camera_matrix(inverse_view);
}

bool find_camera_fingerprint(
    std::uintptr_t view_source,
    const CameraSnapshot& camera,
    std::uintptr_t& angle_offset) noexcept {
    for (std::uintptr_t offset{};
         offset + kFocalAngleFromAngleOffset + sizeof(float) <= kViewFingerprintSearchBytes;
         offset += sizeof(float)) {
        float angle_x{};
        float angle_y{};
        float angle_z{};
        float position_x{};
        float position_y{};
        float position_z{};
        float focal_angle_v{};
        if (!guarded_read(view_source + offset, angle_x) ||
            !guarded_read(view_source + offset + 0x04, angle_y) ||
            !guarded_read(view_source + offset + 0x08, angle_z) ||
            !guarded_read(view_source + offset + 0x0C, position_x) ||
            !guarded_read(view_source + offset + 0x10, position_y) ||
            !guarded_read(view_source + offset + 0x14, position_z) ||
            !guarded_read(view_source + offset + kFocalAngleFromAngleOffset, focal_angle_v)) {
            continue;
        }
        if (nearly_equal(angle_x, as_float(camera.angle_x)) &&
            nearly_equal(angle_y, as_float(camera.angle_y)) &&
            nearly_equal(angle_z, as_float(camera.angle_z)) &&
            nearly_equal(position_x, as_float(camera.position_x)) &&
            nearly_equal(position_y, as_float(camera.position_y)) &&
            nearly_equal(position_z, as_float(camera.position_z)) &&
            nearly_equal(focal_angle_v, as_float(camera.focal_angle_v))) {
            angle_offset = offset;
            return true;
        }
    }
    return false;
}

bool vector_near(float x, float y, float z, float target_x, float target_y, float target_z) noexcept {
    const auto scale = 0.04f * (1.0f + std::max({std::abs(target_x), std::abs(target_y), std::abs(target_z)}));
    const auto dx = x - target_x;
    const auto dy = y - target_y;
    const auto dz = z - target_z;
    return std::isfinite(dx) && std::isfinite(dy) && std::isfinite(dz) && dx * dx + dy * dy + dz * dz <= scale * scale;
}

bool matrix_has_camera_direction(const std::array<float, 16>& matrix, const CameraSnapshot& camera) noexcept {
    const auto at_x = as_float(camera.at_x);
    const auto at_y = as_float(camera.at_y);
    const auto at_z = as_float(camera.at_z);
    const std::array<std::array<float, 3>, 6> axes{{
        {{matrix[0], matrix[1], matrix[2]}},
        {{matrix[4], matrix[5], matrix[6]}},
        {{matrix[8], matrix[9], matrix[10]}},
        {{matrix[0], matrix[4], matrix[8]}},
        {{matrix[1], matrix[5], matrix[9]}},
        {{matrix[2], matrix[6], matrix[10]}},
    }};
    for (const auto& axis : axes) {
        const auto length = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
        if (!std::isfinite(length) || length < 0.5f || length > 2.0f) {
            continue;
        }
        const auto alignment = std::abs((axis[0] * at_x + axis[1] * at_y + axis[2] * at_z) / length);
        if (std::isfinite(alignment) && alignment >= 0.85f) {
            return true;
        }
    }
    return false;
}

bool matrix_matches_column_inverse(const std::array<float, 16>& matrix, const CameraSnapshot& camera) noexcept {
    if (!valid_affine_camera_matrix(matrix) || !matrix_has_camera_direction(matrix, camera)) {
        return false;
    }
    const auto inverse_x = -(matrix[0] * matrix[12] + matrix[1] * matrix[13] + matrix[2] * matrix[14]);
    const auto inverse_y = -(matrix[4] * matrix[12] + matrix[5] * matrix[13] + matrix[6] * matrix[14]);
    const auto inverse_z = -(matrix[8] * matrix[12] + matrix[9] * matrix[13] + matrix[10] * matrix[14]);
    return vector_near(
        inverse_x,
        inverse_y,
        inverse_z,
        as_float(camera.position_x),
        as_float(camera.position_y),
        as_float(camera.position_z));
}

bool matrix_matches_column_direct(const std::array<float, 16>& matrix, const CameraSnapshot& camera) noexcept {
    return valid_affine_camera_matrix(matrix) &&
        matrix_has_camera_direction(matrix, camera) &&
        vector_near(
            matrix[12],
            matrix[13],
            matrix[14],
            as_float(camera.position_x),
            as_float(camera.position_y),
            as_float(camera.position_z));
}

enum class ViewFingerprintKind : uint32_t {
    CameraFields = 1,
    MatrixColumnDirect = 2,
    MatrixColumnInverse = 3,
    MatrixRowDirect = 4,
    MatrixRowInverse = 5,
};

bool find_camera_matrix(
    std::uintptr_t view_source,
    const CameraSnapshot& camera,
    std::uintptr_t& matrix_offset,
    ViewFingerprintKind& kind) noexcept {
    const auto position_x = as_float(camera.position_x);
    const auto position_y = as_float(camera.position_y);
    const auto position_z = as_float(camera.position_z);
    for (std::uintptr_t offset{}; offset + sizeof(float) * 16 <= kViewFingerprintSearchBytes; offset += sizeof(float) * 4) {
        std::array<float, 16> matrix{};
        bool valid = true;
        for (std::size_t index{}; index < matrix.size(); ++index) {
            valid = guarded_read(view_source + offset + index * sizeof(float), matrix[index]);
            if (!valid || !std::isfinite(matrix[index]) || std::abs(matrix[index]) > 100000.0f) {
                break;
            }
        }
        if (!valid || !matrix_has_camera_direction(matrix, camera) || !nearly_equal(matrix[15], 1.0f)) {
            continue;
        }

        const auto column_affine = nearly_equal(matrix[3], 0.0f) && nearly_equal(matrix[7], 0.0f) && nearly_equal(matrix[11], 0.0f);
        if (column_affine) {
            if (vector_near(matrix[12], matrix[13], matrix[14], position_x, position_y, position_z)) {
                matrix_offset = offset;
                kind = ViewFingerprintKind::MatrixColumnDirect;
                return true;
            }
            const auto inverse_x = -(matrix[0] * matrix[12] + matrix[1] * matrix[13] + matrix[2] * matrix[14]);
            const auto inverse_y = -(matrix[4] * matrix[12] + matrix[5] * matrix[13] + matrix[6] * matrix[14]);
            const auto inverse_z = -(matrix[8] * matrix[12] + matrix[9] * matrix[13] + matrix[10] * matrix[14]);
            if (vector_near(inverse_x, inverse_y, inverse_z, position_x, position_y, position_z)) {
                matrix_offset = offset;
                kind = ViewFingerprintKind::MatrixColumnInverse;
                return true;
            }
        }

        const auto row_affine = nearly_equal(matrix[12], 0.0f) && nearly_equal(matrix[13], 0.0f) && nearly_equal(matrix[14], 0.0f);
        if (row_affine) {
            if (vector_near(matrix[3], matrix[7], matrix[11], position_x, position_y, position_z)) {
                matrix_offset = offset;
                kind = ViewFingerprintKind::MatrixRowDirect;
                return true;
            }
            const auto inverse_x = -(matrix[3] * matrix[0] + matrix[7] * matrix[1] + matrix[11] * matrix[2]);
            const auto inverse_y = -(matrix[3] * matrix[4] + matrix[7] * matrix[5] + matrix[11] * matrix[6]);
            const auto inverse_z = -(matrix[3] * matrix[8] + matrix[7] * matrix[9] + matrix[11] * matrix[10]);
            if (vector_near(inverse_x, inverse_y, inverse_z, position_x, position_y, position_z)) {
                matrix_offset = offset;
                kind = ViewFingerprintKind::MatrixRowInverse;
                return true;
            }
        }
    }
    return false;
}

const char* fingerprint_kind_name(ViewFingerprintKind kind) noexcept {
    switch (kind) {
    case ViewFingerprintKind::CameraFields: return "camera_fields";
    case ViewFingerprintKind::MatrixColumnDirect: return "matrix_column_direct";
    case ViewFingerprintKind::MatrixColumnInverse: return "matrix_column_inverse";
    case ViewFingerprintKind::MatrixRowDirect: return "matrix_row_direct";
    case ViewFingerprintKind::MatrixRowInverse: return "matrix_row_inverse";
    }
    return "unknown";
}

} // namespace

class QuanticRendererBridgeProbe::Impl {
public:
    using SnapshotCopy = void(__fastcall*)(void* renderer, void* source, void* view_parameters);

    static void __fastcall snapshot_copy_hook(void* renderer, void* source, void* view_parameters) noexcept {
        auto* instance = s_active.load(std::memory_order_acquire);
        if (instance == nullptr) {
            return;
        }
        instance->invoke(renderer, source, view_parameters);
    }

    void invoke(void* renderer, void* source, void* view_parameters) noexcept {
        m_call_count.fetch_add(1, std::memory_order_relaxed);

        const auto source_address = reinterpret_cast<std::uintptr_t>(source);
        const auto renderer_address = reinterpret_cast<std::uintptr_t>(renderer);
        const auto active_camera = m_active_camera_system.load(std::memory_order_acquire);
        std::uintptr_t view_source{};
        std::uintptr_t view_source_vtable{};
        (void)add_offset(source_address, kViewSourceOffset, view_source);

        std::uintptr_t source_object_vtable{};
        (void)guarded_read(source_address, source_object_vtable);
        (void)guarded_read(view_source, view_source_vtable);

        const auto scanned_source = m_last_scanned_source.load(std::memory_order_relaxed);
        const auto scanned_active_camera = m_last_scanned_active_camera.load(std::memory_order_relaxed);
        if (active_camera != 0 && source_address != 0 &&
            (source_address != scanned_source || active_camera != scanned_active_camera)) {
            m_last_scanned_source.store(source_address, std::memory_order_relaxed);
            m_last_scanned_active_camera.store(active_camera, std::memory_order_relaxed);
            m_last_active_pointer_offset.store(
                find_embedded_pointer(source_address, active_camera),
                std::memory_order_relaxed);
        }
        m_last_source.store(source_address, std::memory_order_relaxed);
        m_last_renderer.store(renderer_address, std::memory_order_relaxed);
        m_last_view_parameters.store(reinterpret_cast<std::uintptr_t>(view_parameters), std::memory_order_relaxed);
        m_last_active_camera.store(active_camera, std::memory_order_relaxed);
        m_last_source_vtable.store(source_object_vtable, std::memory_order_relaxed);
        m_last_source_camera_vtable.store(view_source_vtable, std::memory_order_relaxed);

        CameraSnapshot active_snapshot{};
        std::uintptr_t active_parent{};
        const bool active_snapshot_valid = active_camera != 0 &&
            read_camera_snapshot(active_camera, active_snapshot, active_parent) && active_parent == active_camera;
        std::uintptr_t matched_view_offset{};
        ViewFingerprintKind fingerprint_kind{ViewFingerprintKind::CameraFields};
        bool fingerprint_match{};

        // Once a full active-camera match has been proven, revalidate only
        // that exact direct or inverse matrix on later calls. This keeps the
        // producer available every frame without repeating a broad scan.
        const auto cached_view_source = m_source_camera.load(std::memory_order_relaxed);
        const auto cached_offset = m_destination_parent.load(std::memory_order_relaxed);
        const auto cached_kind = static_cast<ViewFingerprintKind>(m_fingerprint_kind.load(std::memory_order_relaxed));
        if (active_snapshot_valid && view_source == cached_view_source &&
            (cached_kind == ViewFingerprintKind::MatrixColumnDirect ||
                cached_kind == ViewFingerprintKind::MatrixColumnInverse)) {
            std::array<float, 16> cached_matrix{};
            if (guarded_read(view_source + cached_offset, cached_matrix) &&
                (cached_kind == ViewFingerprintKind::MatrixColumnDirect
                        ? matrix_matches_column_direct(cached_matrix, active_snapshot)
                        : matrix_matches_column_inverse(cached_matrix, active_snapshot))) {
                matched_view_offset = cached_offset;
                fingerprint_kind = cached_kind;
                fingerprint_match = true;
            }
        }

        const auto now = GetTickCount64();
        auto last_scan = m_last_fingerprint_scan_tick.load(std::memory_order_relaxed);
        if (!fingerprint_match && active_snapshot_valid && view_source != 0 && now - last_scan >= 250 &&
            m_last_fingerprint_scan_tick.compare_exchange_strong(last_scan, now, std::memory_order_relaxed)) {
            fingerprint_match = find_camera_fingerprint(view_source, active_snapshot, matched_view_offset);
            if (!fingerprint_match) {
                fingerprint_match = find_camera_matrix(view_source, active_snapshot, matched_view_offset, fingerprint_kind);
            }
        }

        // This hook is observational: it always executes the original once
        // with the exact original arguments before reading the copied state.
        m_hook->unsafe_fastcall<void>(renderer, source, view_parameters);

        if (!fingerprint_match) {
            return;
        }

        std::uintptr_t destination_snapshot{};
        float source_marker{};
        float copied_marker{};
        (void)guarded_read(view_source + matched_view_offset, source_marker);
        const bool destination_valid = add_offset(renderer_address, kRendererSnapshotOffset, destination_snapshot) &&
            guarded_read(destination_snapshot + matched_view_offset, copied_marker) &&
            nearly_equal(source_marker, copied_marker);

        // Capture the untouched renderer-owned world view before the legacy
        // experimental write path can alter it. Detroit may hand this snapshot
        // to the renderer in direct or inverse column-major form by scene.
        std::array<float, 16> source_view_matrix{};
        std::array<float, 16> copied_view_matrix{};
        std::array<std::array<float, 16>, kRendererSnapshotMatrixCount> copied_matrices{};
        std::array<uint32_t, kRendererSnapshotMatrixCount> copied_matrix_offsets{};
        uint32_t copied_matrix_count{};
        const bool copied_view_valid = destination_valid &&
            (fingerprint_kind == ViewFingerprintKind::MatrixColumnDirect ||
                fingerprint_kind == ViewFingerprintKind::MatrixColumnInverse) &&
            guarded_read(view_source + matched_view_offset, source_view_matrix) &&
            guarded_read(destination_snapshot + matched_view_offset, copied_view_matrix) &&
            valid_affine_camera_matrix(copied_view_matrix) &&
            matrix_near(source_view_matrix, copied_view_matrix);

        if (copied_view_valid) {
            collect_renderer_snapshot_matrices(
                view_source,
                destination_snapshot,
                matched_view_offset,
                copied_view_matrix,
                copied_matrices,
                copied_matrix_offsets,
                copied_matrix_count);
        }

        m_source_container.store(source_address, std::memory_order_relaxed);
        m_source_camera.store(view_source, std::memory_order_relaxed);
        m_destination_camera.store(destination_snapshot, std::memory_order_relaxed);
        m_destination_parent.store(matched_view_offset, std::memory_order_relaxed);
        store_snapshot(m_source_snapshot, active_snapshot);
        if (destination_valid) {
            m_destination_snapshot[5].store(std::bit_cast<uint32_t>(copied_marker), std::memory_order_relaxed);
        }
        if (copied_view_valid) {
            store_renderer_view(
                copied_view_matrix,
                fingerprint_kind == ViewFingerprintKind::MatrixColumnDirect
                    ? RendererViewRepresentation::ColumnDirect
                    : RendererViewRepresentation::ColumnInverse,
                copied_matrices,
                copied_matrix_offsets,
                copied_matrix_count);
        }
        m_fingerprint_kind.store(static_cast<uint32_t>(fingerprint_kind), std::memory_order_relaxed);
        m_destination_valid.store(destination_valid, std::memory_order_relaxed);
        m_match_count.fetch_add(1, std::memory_order_relaxed);
        m_sample_sequence.fetch_add(1, std::memory_order_release);

        if (destination_valid &&
            (fingerprint_kind == ViewFingerprintKind::MatrixColumnDirect ||
                fingerprint_kind == ViewFingerprintKind::MatrixColumnInverse)) {
            apply_stereo_to_destination(
                destination_snapshot,
                matched_view_offset,
                fingerprint_kind,
                active_snapshot);
        }
    }

    void apply_stereo_to_destination(
        std::uintptr_t destination_snapshot,
        std::uintptr_t matrix_offset,
        ViewFingerprintKind representation,
        const CameraSnapshot& active_camera) noexcept {
        if (!m_synchronized_stereo.load(std::memory_order_acquire) ||
            destination_snapshot == 0 || destination_snapshot > UINTPTR_MAX - matrix_offset) {
            return;
        }

        std::array<float, 16> camera_matrix{};
        const auto matrix_address = destination_snapshot + matrix_offset;
        if (!guarded_read(matrix_address, camera_matrix) ||
            (representation == ViewFingerprintKind::MatrixColumnDirect
                    ? !matrix_matches_column_direct(camera_matrix, active_camera)
                    : !matrix_matches_column_inverse(camera_matrix, active_camera))) {
            return;
        }

        const auto openxr = m_openxr.load(std::memory_order_acquire);
        if (openxr == nullptr) {
            return;
        }
        (void)openxr->refresh_stereo_pose_for_render();

        const auto eye = m_next_eye.load(std::memory_order_acquire) & 1U;
        const auto signed_ipd = eye == 0
            ? -m_half_ipd_units.load(std::memory_order_acquire)
            : m_half_ipd_units.load(std::memory_order_acquire);
        OpenXRStereoView stereo_view{};
        const auto has_stereo_view = openxr->stereo_view(eye, stereo_view);
        float head_yaw{};
        float head_pitch{};
        const auto has_legacy_rotation =
            !has_stereo_view &&
            openxr->head_rotation_relative(head_yaw, head_pitch);
        if (!has_stereo_view && !has_legacy_rotation) {
            return;
        }

        bool pose_applied{};
        if (representation == ViewFingerprintKind::MatrixColumnDirect) {
            pose_applied = has_stereo_view
                ? apply_openxr_eye_pose(
                    camera_matrix,
                    stereo_view,
                    signed_ipd,
                    m_world_units_per_meter.load(std::memory_order_acquire),
                    m_ipd_multiplier.load(std::memory_order_acquire),
                    m_head_translation_scale.load(std::memory_order_acquire))
                : apply_direct_eye_pose(camera_matrix, head_yaw, head_pitch, signed_ipd);
        } else {
            auto direct_pose = inverse_rigid_column_matrix(camera_matrix);
            pose_applied = has_stereo_view
                ? apply_openxr_eye_pose(
                    direct_pose,
                    stereo_view,
                    signed_ipd,
                    m_world_units_per_meter.load(std::memory_order_acquire),
                    m_ipd_multiplier.load(std::memory_order_acquire),
                    m_head_translation_scale.load(std::memory_order_acquire))
                : apply_direct_eye_pose(direct_pose, head_yaw, head_pitch, signed_ipd);
            if (pose_applied) {
                camera_matrix = inverse_rigid_column_matrix(direct_pose);
                pose_applied = valid_affine_camera_matrix(camera_matrix);
            }
        }
        if (!pose_applied) {
            if (!m_logged_stereo_reject.exchange(true, std::memory_order_acq_rel)) {
                log::write(log::Level::Warning,
                    "Detroit renderer snapshot stereo bridge rejected an invalid verified camera matrix; renderer state remains untouched");
            }
            return;
        }
        if (!guarded_write(matrix_address, camera_matrix)) {
            if (!m_logged_stereo_write_failure.exchange(true, std::memory_order_acq_rel)) {
                log::write(log::Level::Warning,
                    "Detroit renderer snapshot stereo bridge could not write the verified renderer-owned view snapshot");
            }
            return;
        }

        m_adjusted_eye.store(eye, std::memory_order_release);
        m_adjustment_sequence.fetch_add(1, std::memory_order_release);
        if (!m_logged_stereo_active.exchange(true, std::memory_order_acq_rel)) {
            std::ostringstream stream;
            stream << std::fixed << std::setprecision(5)
                   << "Detroit renderer snapshot stereo bridge patched the verified "
                   << (representation == ViewFingerprintKind::MatrixColumnDirect ? "direct camera pose" : "inverse world-view")
                   << " destination=0x" << std::hex << destination_snapshot << std::dec
                   << " offset=0x" << std::hex << matrix_offset << std::dec
                   << " eye=" << eye
                   << " openxr_full_pose=" << has_stereo_view
                   << " half_ipd=" << m_half_ipd_units.load(std::memory_order_relaxed);
            log::write(log::Level::Info, stream.str());
        }
    }

    std::optional<uint32_t> rendered_eye_pending() const noexcept {
        if (!m_synchronized_stereo.load(std::memory_order_acquire)) {
            return std::nullopt;
        }
        const auto sequence = m_adjustment_sequence.load(std::memory_order_acquire);
        if (sequence == 0 || sequence == m_captured_sequence.load(std::memory_order_acquire)) {
            return std::nullopt;
        }
        return m_adjusted_eye.load(std::memory_order_acquire) & 1U;
    }

    std::optional<RendererViewFingerprint> active_view() const noexcept {
        const auto before = m_renderer_view_sequence.load(std::memory_order_acquire);
        if (before == 0 || (before & 1U) != 0) {
            return std::nullopt;
        }

        RendererViewFingerprint fingerprint{};
        fingerprint.sequence = before;
        for (std::size_t index{}; index < fingerprint.view_matrix.size(); ++index) {
            fingerprint.view_matrix[index] = std::bit_cast<float>(
                m_renderer_view_matrix[index].load(std::memory_order_relaxed));
        }
        fingerprint.matrix_count = std::min<uint32_t>(
            m_renderer_view_matrix_count.load(std::memory_order_relaxed),
            static_cast<uint32_t>(kRendererSnapshotMatrixCount));
        for (uint32_t matrix_index{}; matrix_index < fingerprint.matrix_count; ++matrix_index) {
            fingerprint.matrix_offsets[matrix_index] =
                m_renderer_view_matrix_offsets[matrix_index].load(std::memory_order_relaxed);
            for (std::size_t element{}; element < fingerprint.matrices[matrix_index].size(); ++element) {
                fingerprint.matrices[matrix_index][element] = std::bit_cast<float>(
                    m_renderer_view_matrices[matrix_index][element].load(std::memory_order_relaxed));
            }
        }
        fingerprint.representation = static_cast<RendererViewRepresentation>(
            m_renderer_view_representation.load(std::memory_order_relaxed));
        const auto after = m_renderer_view_sequence.load(std::memory_order_acquire);
        if (before != after || (after & 1U) != 0 ||
            fingerprint.matrix_count == 0 ||
            !valid_affine_camera_matrix(fingerprint.view_matrix) ||
            (fingerprint.representation != RendererViewRepresentation::ColumnDirect &&
                fingerprint.representation != RendererViewRepresentation::ColumnInverse)) {
            return std::nullopt;
        }
        return fingerprint;
    }

    void confirm_eye_captured(uint32_t eye) noexcept {
        const auto sequence = m_adjustment_sequence.load(std::memory_order_acquire);
        if (sequence == 0 || (m_adjusted_eye.load(std::memory_order_acquire) & 1U) != (eye & 1U)) {
            return;
        }
        m_captured_sequence.store(sequence, std::memory_order_release);
        m_next_eye.store((eye ^ 1U) & 1U, std::memory_order_release);
    }

    std::optional<safetyhook::InlineHook> m_hook{};
    std::atomic_uint64_t m_call_count{};
    std::atomic_uint64_t m_match_count{};
    std::atomic_uint64_t m_sample_sequence{};
    std::atomic_uint64_t m_last_fingerprint_scan_tick{};
    std::atomic_uintptr_t m_source_container{};
    std::atomic_uintptr_t m_source_camera{};
    std::atomic_uintptr_t m_destination_camera{};
    std::atomic_uintptr_t m_destination_parent{};
    std::atomic_bool m_destination_valid{};
    std::atomic_uint32_t m_fingerprint_kind{};
    std::atomic_uintptr_t m_active_camera_system{};
    std::atomic_uintptr_t m_last_scanned_source{};
    std::atomic_uintptr_t m_last_scanned_active_camera{};
    std::atomic_uintptr_t m_last_active_pointer_offset{UINTPTR_MAX};
    std::atomic_uintptr_t m_last_source{};
    std::atomic_uintptr_t m_last_renderer{};
    std::atomic_uintptr_t m_last_view_parameters{};
    std::atomic_uintptr_t m_last_active_camera{};
    std::atomic_uintptr_t m_last_source_vtable{};
    std::atomic_uintptr_t m_last_source_camera_vtable{};
    std::array<std::atomic_uint32_t, 6> m_source_snapshot{};
    std::array<std::atomic_uint32_t, 6> m_destination_snapshot{};
    std::array<std::atomic_uint32_t, 16> m_renderer_view_matrix{};
    std::array<std::array<std::atomic_uint32_t, 16>, kRendererSnapshotMatrixCount> m_renderer_view_matrices{};
    std::array<std::atomic_uint32_t, kRendererSnapshotMatrixCount> m_renderer_view_matrix_offsets{};
    std::atomic_uint32_t m_renderer_view_matrix_count{};
    std::atomic_uint32_t m_renderer_view_representation{
        static_cast<uint32_t>(RendererViewRepresentation::ColumnInverse)};
    std::atomic_uint64_t m_renderer_view_sequence{};
    std::atomic_bool m_synchronized_stereo{};
    std::atomic<OpenXRRuntime*> m_openxr{};
    std::atomic<float> m_half_ipd_units{0.032f};
    std::atomic<float> m_world_units_per_meter{1.0f};
    std::atomic<float> m_ipd_multiplier{1.0f};
    std::atomic<float> m_head_translation_scale{1.0f};
    std::atomic_uint32_t m_next_eye{};
    std::atomic_uint32_t m_adjusted_eye{};
    std::atomic_uint64_t m_adjustment_sequence{};
    std::atomic_uint64_t m_captured_sequence{};
    std::atomic_bool m_logged_stereo_active{};
    std::atomic_bool m_logged_stereo_reject{};
    std::atomic_bool m_logged_stereo_write_failure{};

    static std::atomic<Impl*> s_active;

private:
    void store_renderer_view(
        const std::array<float, 16>& matrix,
        RendererViewRepresentation representation,
        const std::array<std::array<float, 16>, kRendererSnapshotMatrixCount>& matrices,
        const std::array<uint32_t, kRendererSnapshotMatrixCount>& offsets,
        uint32_t matrix_count) noexcept {
        // Publish a stable snapshot across the render and Vulkan-observer
        // threads. Odd sequence values mean the catalog is being replaced.
        m_renderer_view_sequence.fetch_add(1, std::memory_order_acq_rel);
        for (std::size_t index{}; index < matrix.size(); ++index) {
            m_renderer_view_matrix[index].store(std::bit_cast<uint32_t>(matrix[index]), std::memory_order_relaxed);
        }
        const auto bounded_count = std::min<uint32_t>(matrix_count, static_cast<uint32_t>(kRendererSnapshotMatrixCount));
        for (uint32_t matrix_index{}; matrix_index < bounded_count; ++matrix_index) {
            for (std::size_t element{}; element < matrices[matrix_index].size(); ++element) {
                m_renderer_view_matrices[matrix_index][element].store(
                    std::bit_cast<uint32_t>(matrices[matrix_index][element]), std::memory_order_relaxed);
            }
            m_renderer_view_matrix_offsets[matrix_index].store(offsets[matrix_index], std::memory_order_relaxed);
        }
        m_renderer_view_matrix_count.store(bounded_count, std::memory_order_relaxed);
        m_renderer_view_representation.store(static_cast<uint32_t>(representation), std::memory_order_relaxed);
        m_renderer_view_sequence.fetch_add(1, std::memory_order_release);
    }

    static void store_snapshot(std::array<std::atomic_uint32_t, 6>& target, const CameraSnapshot& snapshot) noexcept {
        target[0].store(snapshot.angle_x, std::memory_order_relaxed);
        target[1].store(snapshot.angle_y, std::memory_order_relaxed);
        target[2].store(snapshot.position_x, std::memory_order_relaxed);
        target[3].store(snapshot.position_y, std::memory_order_relaxed);
        target[4].store(snapshot.position_z, std::memory_order_relaxed);
        target[5].store(snapshot.focal_angle_v, std::memory_order_relaxed);
    }
};

std::atomic<QuanticRendererBridgeProbe::Impl*> QuanticRendererBridgeProbe::Impl::s_active{};

void QuanticRendererBridgeProbe::configure(
    bool enabled,
    bool synchronized_stereo,
    float ipd_multiplier,
    float world_scale,
    float head_translation_scale,
    std::uintptr_t active_camera_system,
    OpenXRRuntime* openxr) {
    if (!enabled) {
        if (m_impl != nullptr) {
            m_impl->m_synchronized_stereo.store(false, std::memory_order_release);
        }
        return;
    }

    if (!m_attempted.exchange(true, std::memory_order_acq_rel)) {
        const auto module = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
        if (module == 0 || !target_matches_retail(module)) {
            log::write(log::Level::Warning,
                "Detroit renderer bridge probe stayed disabled: the executable did not match the validated snapshot-copy signature");
            return;
        }

        auto* candidate = new Impl{};
        auto hook = safetyhook::InlineHook::create(
            reinterpret_cast<void*>(module + kRendererSnapshotCopyRva),
            reinterpret_cast<void*>(&Impl::snapshot_copy_hook),
            safetyhook::InlineHook::StartDisabled);
        if (!hook) {
            std::ostringstream stream;
            stream << "Detroit renderer bridge probe could not create its guarded hook (SafetyHook error="
                   << static_cast<unsigned>(hook.error().type) << ')';
            log::write(log::Level::Warning, stream.str());
            delete candidate;
            return;
        }

        candidate->m_hook.emplace(std::move(*hook));
        Impl::s_active.store(candidate, std::memory_order_release);
        const auto enabled_hook = candidate->m_hook->enable();
        if (!enabled_hook) {
            Impl::s_active.store(nullptr, std::memory_order_release);
            std::ostringstream stream;
            stream << "Detroit renderer bridge probe could not enable its guarded hook (SafetyHook error="
                   << static_cast<unsigned>(enabled_hook.error().type) << ')';
            log::write(log::Level::Warning, stream.str());
            delete candidate;
            return;
        }

        // The layer is process-lifetime. Keep hook storage process-lifetime
        // too: unhooking during CRT teardown can race a render thread.
        m_impl = candidate;
        log::write(log::Level::Info,
            "Detroit renderer snapshot bridge installed at the validated final view copy; stereo remains disabled until explicitly configured");
    }

    if (m_impl == nullptr) {
        return;
    }

    m_impl->m_active_camera_system.store(active_camera_system, std::memory_order_release);
    m_impl->m_openxr.store(openxr, std::memory_order_release);
    const auto multiplier = std::clamp(ipd_multiplier, 0.25f, 4.0f);
    const auto scale = std::clamp(world_scale, 0.05f, 10.0f);
    m_impl->m_half_ipd_units.store(0.032f * multiplier * scale, std::memory_order_release);
    m_impl->m_world_units_per_meter.store(scale, std::memory_order_release);
    m_impl->m_ipd_multiplier.store(multiplier, std::memory_order_release);
    m_impl->m_head_translation_scale.store(
        std::clamp(head_translation_scale, 0.0f, 4.0f),
        std::memory_order_release);
    m_impl->m_synchronized_stereo.store(synchronized_stereo, std::memory_order_release);

    const auto sequence = m_impl->m_sample_sequence.load(std::memory_order_acquire);
    if (sequence != 0 && sequence != m_last_sample_sequence && !m_logged_snapshot) {
        m_last_sample_sequence = sequence;
        m_logged_snapshot = true;
        const auto source_camera = m_impl->m_source_camera.load(std::memory_order_relaxed);
        const auto destination_camera = m_impl->m_destination_camera.load(std::memory_order_relaxed);
        const auto camera_angle_offset = m_impl->m_destination_parent.load(std::memory_order_relaxed);
        const auto source_position_x = as_float(m_impl->m_source_snapshot[2].load(std::memory_order_relaxed));
        const auto source_position_y = as_float(m_impl->m_source_snapshot[3].load(std::memory_order_relaxed));
        const auto source_position_z = as_float(m_impl->m_source_snapshot[4].load(std::memory_order_relaxed));
        const auto source_focal = as_float(m_impl->m_source_snapshot[5].load(std::memory_order_relaxed));
        const auto copied_marker = as_float(m_impl->m_destination_snapshot[5].load(std::memory_order_relaxed));
        const auto fingerprint_kind = static_cast<ViewFingerprintKind>(m_impl->m_fingerprint_kind.load(std::memory_order_relaxed));
        const auto catalog_count = std::min<uint32_t>(
            m_impl->m_renderer_view_matrix_count.load(std::memory_order_relaxed),
            static_cast<uint32_t>(kRendererSnapshotMatrixCount));

        std::ostringstream stream;
        stream << std::fixed << std::setprecision(3)
               << "Detroit renderer bridge verified CameraSystem snapshot source=0x" << std::hex << source_camera
               << " destination=0x" << destination_camera
               << " view_match_offset=0x" << camera_angle_offset << std::dec
               << " fingerprint=" << fingerprint_kind_name(fingerprint_kind)
               << " source_position=(" << source_position_x << ',' << source_position_y << ',' << source_position_z << ')'
               << " focal_v=" << source_focal
               << " matrix_catalog=" << catalog_count;
        if (catalog_count != 0) {
            stream << " matrix_offsets=[";
            for (uint32_t index{}; index < catalog_count; ++index) {
                if (index != 0) {
                    stream << ',';
                }
                stream << "0x" << std::hex
                       << m_impl->m_renderer_view_matrix_offsets[index].load(std::memory_order_relaxed)
                       << std::dec;
            }
            stream << ']';
        }
        if (m_impl->m_destination_valid.load(std::memory_order_relaxed)) {
            stream << " copied_marker=" << copied_marker;
        } else {
            stream << " copied_snapshot=unreadable";
        }
        log::write(log::Level::Info, stream.str());
        return;
    }
    m_last_sample_sequence = sequence;

    const auto now = GetTickCount64();
    const auto calls = m_impl->m_call_count.load(std::memory_order_relaxed);
    if (calls != 0 && m_impl->m_match_count.load(std::memory_order_relaxed) == 0 &&
        now - m_last_no_match_log_tick >= 3000) {
        m_last_no_match_log_tick = now;
        std::ostringstream stream;
        const auto source = m_impl->m_last_source.load(std::memory_order_relaxed);
        const auto renderer = m_impl->m_last_renderer.load(std::memory_order_relaxed);
        const auto view_parameters = m_impl->m_last_view_parameters.load(std::memory_order_relaxed);
        const auto active_camera = m_impl->m_last_active_camera.load(std::memory_order_relaxed);
        const auto source_vtable = m_impl->m_last_source_vtable.load(std::memory_order_relaxed);
        const auto source_camera_vtable = m_impl->m_last_source_camera_vtable.load(std::memory_order_relaxed);
        const auto active_offset = m_impl->m_last_active_pointer_offset.load(std::memory_order_relaxed);
        stream << "Detroit renderer bridge observed " << calls
               << " snapshot-copy calls but has not yet seen the active CameraSystem; last source=0x" << std::hex << source
               << " renderer=0x" << renderer
               << " view=0x" << view_parameters
               << " source_vtable=0x" << source_vtable
               << " source_plus_d0_vtable=0x" << source_camera_vtable
               << " active_camera=0x" << active_camera
               << " active_pointer_offset=";
        if (active_offset == UINTPTR_MAX) {
            stream << "none";
        } else {
            stream << "0x" << active_offset;
        }
        stream << std::dec << "; renderer remains untouched";
        log::write(log::Level::Info, stream.str());
    }
}

std::optional<RendererViewFingerprint> QuanticRendererBridgeProbe::active_view() const noexcept {
    return m_impl != nullptr ? m_impl->active_view() : std::nullopt;
}

std::optional<uint32_t> QuanticRendererBridgeProbe::rendered_eye_pending() const noexcept {
    return m_impl != nullptr ? m_impl->rendered_eye_pending() : std::nullopt;
}

void QuanticRendererBridgeProbe::confirm_eye_captured(uint32_t eye) noexcept {
    if (m_impl != nullptr) {
        m_impl->confirm_eye_captured(eye);
    }
}

} // namespace detroitvr
