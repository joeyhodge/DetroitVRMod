#include "engine/QuanticVrMode.hpp"

#include "common/Log.hpp"

#include <Windows.h>

#include <array>
#include <cstring>
#include <sstream>

namespace detroitvr {
namespace {

constexpr std::uintptr_t kSetVrModeRva = 0x156520;
constexpr std::array<uint8_t, 16> kSetVrModeSignature{
    0x4c, 0x8b, 0x05, 0xf1, 0x0c, 0x8c, 0x02, 0x44,
    0x8b, 0xc9, 0x41, 0x8b, 0x90, 0x38, 0x42, 0x00,
};

bool has_expected_signature(uintptr_t module_base) {
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module_base);
    if (dos == nullptr || dos->e_magic != IMAGE_DOS_SIGNATURE) {
        return false;
    }
    const auto* headers = reinterpret_cast<const IMAGE_NT_HEADERS64*>(module_base + dos->e_lfanew);
    if (headers == nullptr || headers->Signature != IMAGE_NT_SIGNATURE ||
        headers->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        kSetVrModeRva + kSetVrModeSignature.size() > headers->OptionalHeader.SizeOfImage) {
        return false;
    }
    return std::memcmp(
               reinterpret_cast<const void*>(module_base + kSetVrModeRva),
               kSetVrModeSignature.data(),
               kSetVrModeSignature.size()) == 0;
}

} // namespace

void QuanticVrMode::apply_once(uint32_t mode) {
    if (m_attempted || mode == 0) {
        return;
    }
    m_attempted = true;
    if (mode > 4) {
        log::write(log::Level::Warning, "DetroitVR ignored an unsupported engine_vr_mode; valid values are 0 through 4");
        return;
    }
    const auto module_base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    if (module_base == 0 || !has_expected_signature(module_base)) {
        log::write(log::Level::Warning, "DetroitVR did not enable Quantic SetVrMode because the executable signature did not match");
        return;
    }
    using SetVrMode = void(__fastcall*)(int);
    const auto set_vr_mode = reinterpret_cast<SetVrMode>(module_base + kSetVrModeRva);
    set_vr_mode(static_cast<int>(mode));
    m_applied = true;
    std::ostringstream stream;
    stream << "DetroitVR enabled the validated Quantic SetVrMode(" << mode
           << ") state probe; stereo-camera output is still independently verified";
    log::write(log::Level::Info, stream.str());
}

} // namespace detroitvr
