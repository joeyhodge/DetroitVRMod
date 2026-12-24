#include "engine/QuanticCameraProbe.hpp"

#include "common/Log.hpp"

#include <Windows.h>

#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <limits>
#include <sstream>
#include <thread>

namespace detroitvr {
namespace {

constexpr std::uintptr_t kCameraSystemVtableRva = 0x1E55D60;
constexpr std::uintptr_t kCapabilityOwnerVtableRva = 0x1DF80E0;
constexpr std::uintptr_t kCapabilityOwnerGlobalRva = 0x2A17218;
constexpr std::uintptr_t kCapabilityFlagsOffset = 0x4238;
constexpr std::uintptr_t kDisplayManagerVtableRva = 0x1DA7198;
constexpr std::uintptr_t kDisplayManagerGlobalRva = 0x2A10158;
constexpr std::uintptr_t kDisplayManagerPublishPendingOffset = 0x1551;
constexpr std::uintptr_t kDisplayManagerCameraStateOffset = 0x30;
constexpr std::uintptr_t kCameraStateStereoModeOffset = 0x1208;
constexpr std::uintptr_t kRendererVtableRva = 0x1DFD348;
constexpr std::uintptr_t kRendererGlobalRva = 0x2A17300;
constexpr std::uintptr_t kRendererRequestedVrModeOffset = 0x18;
constexpr std::uintptr_t kRendererActiveVrModeOffset = 0x1C;
constexpr std::uintptr_t kRequestedVrModeRva = 0x2A1014C;
constexpr std::uintptr_t kCamera3DOffset = 0x1350;
constexpr std::uintptr_t kCamera3DParentOffset = 0x0;
constexpr std::uintptr_t kCameraAngleXOffset = 0x08;
constexpr std::uintptr_t kCameraAngleYOffset = 0x0C;
constexpr std::uintptr_t kCameraAngleZOffset = 0x10;
constexpr std::uintptr_t kCameraPositionXOffset = 0x14;
constexpr std::uintptr_t kCameraPositionYOffset = 0x18;
constexpr std::uintptr_t kCameraPositionZOffset = 0x1C;
constexpr std::uintptr_t kCameraCenterXOffset = 0x20;
constexpr std::uintptr_t kCameraCenterYOffset = 0x24;
constexpr std::uintptr_t kCameraCenterZOffset = 0x28;
constexpr std::uintptr_t kCameraAtXOffset = 0x2C;
constexpr std::uintptr_t kCameraAtYOffset = 0x30;
constexpr std::uintptr_t kCameraAtZOffset = 0x34;
constexpr std::uintptr_t kCameraFocalAngleVOffset = 0x38;
constexpr std::uintptr_t kCameraSystemLayoutRva = 0xB2A8F0;
constexpr std::uintptr_t kExpectedImageSize = 0x38C1000;
constexpr std::uintptr_t kCameraSystemProbeSize =
    kCamera3DOffset + kCameraFocalAngleVOffset + sizeof(float);
constexpr uint32_t kDormantSamplesBeforeRescan = 10;
constexpr uint64_t kProbeScanBudgetMs = 1200;

constexpr std::array<uint8_t, 16> kCameraSystemLayoutSignature{
    0x48, 0x8B, 0xC4, 0x55, 0x41, 0x56, 0x41, 0x57,
    0x48, 0x8D, 0x68, 0xA1, 0x48, 0x81, 0xEC, 0x90,
};

bool readable_page(DWORD protection) {
    if ((protection & (PAGE_GUARD | PAGE_NOACCESS)) != 0) {
        return false;
    }
    switch (protection & 0xFF) {
    case PAGE_READONLY:
    case PAGE_READWRITE:
    case PAGE_WRITECOPY:
    case PAGE_EXECUTE_READ:
    case PAGE_EXECUTE_READWRITE:
    case PAGE_EXECUTE_WRITECOPY:
        return true;
    default:
        return false;
    }
}

template <typename T>
bool guarded_read(std::uintptr_t address, T& value) {
    __try {
        std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(value));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool finite_camera_value(float value) {
    return std::isfinite(value) && std::abs(value) < 1000000.0f;
}

} // namespace

void QuanticCameraProbe::observe(bool enabled) {
    if (!enabled) {
        return;
    }

    start_worker();
    if (m_binary_validated.load(std::memory_order_acquire)) {
        observe_display_manager();
    }

    const auto address = m_camera_system.load(std::memory_order_acquire);
    if (address == 0) {
        m_rescan_requested.store(true, std::memory_order_release);
        return;
    }

    const auto now = GetTickCount64();
    auto previous = m_last_log_tick.load(std::memory_order_relaxed);
    if (now - previous < 500) {
        return;
    }
    if (!m_last_log_tick.compare_exchange_strong(previous, now, std::memory_order_relaxed)) {
        return;
    }

    Snapshot snapshot{};
    if (!read_snapshot(address, snapshot)) {
        log::write(log::Level::Warning,
            "Detroit CameraSystem probe lost its validated instance; scheduling a read-only rescan");
        m_camera_system.store(0, std::memory_order_release);
        m_rescan_requested.store(true, std::memory_order_release);
        return;
    }

    // The menu creates a zeroed placeholder before the active scene camera.
    // Do not treat a readable-but-never-initialized object as a final result;
    // request a worker-side rescan after a short, rate-limited observation
    // window. This remains entirely read-only.
    if (dormant_snapshot(snapshot)) {
        const auto samples = m_dormant_camera_samples.fetch_add(1, std::memory_order_relaxed) + 1;
        if (samples >= kDormantSamplesBeforeRescan) {
            m_dormant_camera_samples.store(0, std::memory_order_relaxed);
            m_rescan_requested.store(true, std::memory_order_release);
            log::write(log::Level::Info,
                "Detroit CameraSystem probe observed only a dormant placeholder; scheduling a read-only rescan");
        }
    } else {
        m_dormant_camera_samples.store(0, std::memory_order_relaxed);
    }

    std::ostringstream stream;
    stream << std::fixed << std::setprecision(3)
           << "Detroit CameraSystem sample ptr=0x" << std::hex << address << std::dec
           << " angle=(" << snapshot.angle_x << ',' << snapshot.angle_y << ',' << snapshot.angle_z << ')'
           << " position=(" << snapshot.position_x << ',' << snapshot.position_y << ',' << snapshot.position_z << ')'
           << " at=(" << snapshot.at_x << ',' << snapshot.at_y << ',' << snapshot.at_z << ')'
           << " center=(" << snapshot.center_x << ',' << snapshot.center_y << ',' << snapshot.center_z << ')'
           << " focal_v=" << snapshot.focal_angle_v;
    log::write(log::Level::Info, stream.str());
}

std::uintptr_t QuanticCameraProbe::active_camera_system() const noexcept {
    return m_camera_system.load(std::memory_order_acquire);
}

void QuanticCameraProbe::start_worker() {
    bool expected = false;
    if (!m_worker_started.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;
    }

    std::thread([this] { worker(); }).detach();
}

void QuanticCameraProbe::worker() {
    if (!validate_target_binary()) {
        log::write(log::Level::Warning,
            "Detroit CameraSystem probe is disabled: this executable did not match the validated camera layout");
        return;
    }
    m_binary_validated.store(true, std::memory_order_release);

    // Instances can be rebuilt while the menu hands control to a scene. Keep
    // expensive scans off the render thread and run them only after startup
    // or a validated target has gone stale.
    for (;;) {
        if (!m_rescan_requested.exchange(false, std::memory_order_acq_rel)) {
            std::this_thread::sleep_for(std::chrono::milliseconds{250});
            continue;
        }

        bool found_camera{};
        for (uint32_t attempt = 0; attempt != 4; ++attempt) {
            const auto targets = find_targets();
            if (targets.camera_system != 0) {
                const auto previous = m_camera_system.exchange(targets.camera_system, std::memory_order_acq_rel);
                found_camera = true;
                if (previous != targets.camera_system) {
                    std::ostringstream stream;
                    stream << "Detroit CameraSystem probe " << (previous == 0 ? "found" : "reacquired")
                           << " a validated read-only instance at 0x" << std::hex << targets.camera_system;
                    log::write(log::Level::Info, stream.str());
                }
            }
            if (found_camera) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds{750});
        }

        if (!found_camera) {
            log::write(log::Level::Warning,
                "Detroit CameraSystem probe did not find an initialized validated target; the renderer remains untouched");
        }
    }
}

void QuanticCameraProbe::observe_display_manager() {
    const auto module = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    if (module == 0) {
        return;
    }

    std::uintptr_t capability_owner{};
    std::uintptr_t display_manager{};
    std::uintptr_t renderer{};
    std::uintptr_t capability_vtable{};
    std::uintptr_t display_vtable{};
    std::uintptr_t renderer_vtable{};
    uint32_t capability_flags{};
    uint32_t requested_mode{};
    uint32_t renderer_requested_mode{};
    uint32_t renderer_active_mode{};
    uint32_t camera_stereo_mode{};
    uint8_t publish_pending{};
    if (!guarded_read(module + kCapabilityOwnerGlobalRva, capability_owner) || capability_owner == 0 ||
        !guarded_read(capability_owner, capability_vtable) ||
        capability_vtable != module + kCapabilityOwnerVtableRva ||
        !guarded_read(capability_owner + kCapabilityFlagsOffset, capability_flags) ||
        !guarded_read(module + kDisplayManagerGlobalRva, display_manager) || display_manager == 0 ||
        !guarded_read(display_manager, display_vtable) || display_vtable != module + kDisplayManagerVtableRva ||
        !guarded_read(display_manager + kDisplayManagerPublishPendingOffset, publish_pending) ||
        !guarded_read(module + kRendererGlobalRva, renderer) || renderer == 0 ||
        !guarded_read(renderer, renderer_vtable) || renderer_vtable != module + kRendererVtableRva ||
        !guarded_read(renderer + kRendererRequestedVrModeOffset, renderer_requested_mode) ||
        !guarded_read(renderer + kRendererActiveVrModeOffset, renderer_active_mode) ||
        !guarded_read(display_manager + kDisplayManagerCameraStateOffset + kCameraStateStereoModeOffset,
            camera_stereo_mode) ||
        !guarded_read(module + kRequestedVrModeRva, requested_mode)) {
        return;
    }

    uint64_t state = 1469598103934665603ULL;
    const auto mix_state = [&state](uint64_t value) {
        state ^= value;
        state *= 1099511628211ULL;
    };
    mix_state(capability_owner);
    mix_state(display_manager);
    mix_state(renderer);
    mix_state(capability_flags);
    mix_state(requested_mode);
    mix_state(renderer_requested_mode);
    mix_state(renderer_active_mode);
    mix_state(camera_stereo_mode);
    mix_state(publish_pending);
    auto previous = m_last_display_state.load(std::memory_order_relaxed);
    if (previous == state || !m_last_display_state.compare_exchange_strong(previous, state, std::memory_order_relaxed)) {
        return;
    }

    // Mode 3/4 publication requires all three capability bits in 0xe0. The
    // public SetVrMode helper only owns bits 6 and 8, so bit 5/7 readiness must
    // be reported independently from the requested mode.
    constexpr uint32_t kVrEnabledBit = 1U << 6;
    constexpr uint32_t kVrModeFourBit = 1U << 8;
    const auto expected_vr_bits =
        (requested_mode >= 3 ? kVrEnabledBit : 0U) |
        (requested_mode == 4 ? kVrModeFourBit : 0U);
    const auto observed_vr_bits = capability_flags & (kVrEnabledBit | kVrModeFourBit);
    const auto capability_gate_ready = requested_mode < 3 || (capability_flags & 0xE0U) == 0xE0U;

    const char* transition = "coherent";
    if (requested_mode != renderer_requested_mode || publish_pending != 0) {
        transition = "waiting-publish";
    } else if (renderer_requested_mode != renderer_active_mode) {
        transition = "waiting-activate";
    } else if (renderer_active_mode != camera_stereo_mode) {
        transition = "waiting-camera-apply";
    }

    std::ostringstream stream;
    stream << "Detroit engine VR state capability_owner=0x" << std::hex << capability_owner
           << " capability_flags=0x" << capability_flags
           << " display_manager=0x" << display_manager
           << " renderer=0x" << renderer << std::dec
           << " requested_global=" << requested_mode
           << " renderer_requested=" << renderer_requested_mode
           << " renderer_active=" << renderer_active_mode
           << " camera_stereo=" << camera_stereo_mode
           << " publish_pending=" << static_cast<uint32_t>(publish_pending)
           << " engine_vr_bits=0x" << std::hex << observed_vr_bits
           << " expected_engine_vr_bits=0x" << expected_vr_bits << std::dec
           << " set_mode_bits="
           << (observed_vr_bits == expected_vr_bits ? "consistent" : "inconsistent")
           << " capability_gate=" << (capability_gate_ready ? "ready" : "blocked")
           << " transition=" << transition;
    log::write(log::Level::Info, stream.str());
}

QuanticCameraProbe::Targets QuanticCameraProbe::find_targets() const {
    Targets targets{};
    std::uintptr_t dormant_camera{};
    const auto module = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    if (module == 0) {
        return targets;
    }
    const auto expected_vtable = module + kCameraSystemVtableRva;

    SYSTEM_INFO system_info{};
    GetSystemInfo(&system_info);
    auto cursor = reinterpret_cast<std::uintptr_t>(system_info.lpMinimumApplicationAddress);
    const auto maximum = reinterpret_cast<std::uintptr_t>(system_info.lpMaximumApplicationAddress);
    const auto deadline = GetTickCount64() + kProbeScanBudgetMs;

    while (cursor < maximum && GetTickCount64() < deadline) {
        MEMORY_BASIC_INFORMATION region{};
        if (VirtualQuery(reinterpret_cast<const void*>(cursor), &region, sizeof(region)) != sizeof(region)) {
            break;
        }
        const auto region_start = reinterpret_cast<std::uintptr_t>(region.BaseAddress);
        const auto region_end = region_start + region.RegionSize;
        if (region_end <= cursor) {
            break;
        }

        if (region.State == MEM_COMMIT && region.Type == MEM_PRIVATE && readable_page(region.Protect) &&
            region.RegionSize >= kCameraSystemProbeSize) {
            auto address = (region_start + alignof(std::uintptr_t) - 1) & ~(alignof(std::uintptr_t) - 1);
            const auto last_address = region_end - kCameraSystemProbeSize;
            while (address <= last_address && GetTickCount64() < deadline) {
                std::uintptr_t vtable{};
                if (!guarded_read(address, vtable)) {
                    break;
                }
                if (targets.camera_system == 0 && vtable == expected_vtable) {
                    std::uintptr_t parent{};
                    if (guarded_read(address + kCamera3DOffset + kCamera3DParentOffset, parent) && parent == address) {
                        Snapshot snapshot{};
                        if (read_snapshot(address, snapshot)) {
                            // Prefer an initialized camera immediately. A zeroed
                            // object is retained only as a bounded fallback for
                            // early process startup, when no scene exists yet.
                            if (!dormant_snapshot(snapshot)) {
                                targets.camera_system = address;
                            } else if (dormant_camera == 0) {
                                dormant_camera = address;
                            }
                        }
                    }
                }
                if (targets.camera_system != 0) {
                    return targets;
                }
                address += alignof(std::uintptr_t);
            }
        }
        cursor = region_end;
    }
    if (targets.camera_system == 0) {
        targets.camera_system = dormant_camera;
    }
    return targets;
}

bool QuanticCameraProbe::read_snapshot(std::uintptr_t address, Snapshot& snapshot) const {
    std::uintptr_t parent{};
    if (!guarded_read(address + kCamera3DOffset + kCamera3DParentOffset, parent) || parent != address) {
        return false;
    }

    const auto camera = address + kCamera3DOffset;
    return guarded_read(camera + kCameraAngleXOffset, snapshot.angle_x) &&
        guarded_read(camera + kCameraAngleYOffset, snapshot.angle_y) &&
        guarded_read(camera + kCameraAngleZOffset, snapshot.angle_z) &&
        guarded_read(camera + kCameraPositionXOffset, snapshot.position_x) &&
        guarded_read(camera + kCameraPositionYOffset, snapshot.position_y) &&
        guarded_read(camera + kCameraPositionZOffset, snapshot.position_z) &&
        guarded_read(camera + kCameraCenterXOffset, snapshot.center_x) &&
        guarded_read(camera + kCameraCenterYOffset, snapshot.center_y) &&
        guarded_read(camera + kCameraCenterZOffset, snapshot.center_z) &&
        guarded_read(camera + kCameraAtXOffset, snapshot.at_x) &&
        guarded_read(camera + kCameraAtYOffset, snapshot.at_y) &&
        guarded_read(camera + kCameraAtZOffset, snapshot.at_z) &&
        guarded_read(camera + kCameraFocalAngleVOffset, snapshot.focal_angle_v) &&
        plausible_snapshot(snapshot);
}

bool QuanticCameraProbe::plausible_snapshot(const Snapshot& snapshot) {
    const std::array values{
        snapshot.angle_x, snapshot.angle_y, snapshot.angle_z,
        snapshot.position_x, snapshot.position_y, snapshot.position_z,
        snapshot.center_x, snapshot.center_y, snapshot.center_z,
        snapshot.at_x, snapshot.at_y, snapshot.at_z,
        snapshot.focal_angle_v,
    };
    for (const auto value : values) {
        if (!finite_camera_value(value)) {
            return false;
        }
    }
    // Loading screens can temporarily leave the focal angle at zero. Once it
    // is initialized, a normal camera FOV must be inside this broad range.
    return snapshot.focal_angle_v == 0.0f ||
        (snapshot.focal_angle_v >= 1.0f && snapshot.focal_angle_v <= 179.0f);
}

bool QuanticCameraProbe::dormant_snapshot(const Snapshot& snapshot) {
    constexpr float epsilon = 0.0001f;
    return snapshot.focal_angle_v == 0.0f &&
        std::abs(snapshot.angle_x) <= epsilon &&
        std::abs(snapshot.angle_y) <= epsilon &&
        std::abs(snapshot.angle_z) <= epsilon &&
        std::abs(snapshot.position_x) <= epsilon &&
        std::abs(snapshot.position_y) <= epsilon &&
        std::abs(snapshot.position_z) <= epsilon &&
        std::abs(snapshot.center_x) <= epsilon &&
        std::abs(snapshot.center_y) <= epsilon &&
        std::abs(snapshot.center_z) <= epsilon &&
        std::abs(snapshot.at_x) <= epsilon &&
        std::abs(snapshot.at_y) <= epsilon &&
        std::abs(snapshot.at_z) <= epsilon;
}

bool QuanticCameraProbe::validate_target_binary() const {
    const auto module = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    if (module == nullptr) {
        return false;
    }

    __try {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) {
            return false;
        }
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(module + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.SizeOfImage != kExpectedImageSize) {
            return false;
        }
        return std::memcmp(module + kCameraSystemLayoutRva, kCameraSystemLayoutSignature.data(),
                   kCameraSystemLayoutSignature.size()) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

} // namespace detroitvr
