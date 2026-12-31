#pragma once

#include <array>
#include <string_view>

namespace detroitvr {

// Full-file identities, not a section-hash fallback. Native hook regions must
// still match in loaded memory before any observer is installed.
inline constexpr std::string_view kQuanticVerifiedSteamHash=
    "ecf52321921387e683904e089082d76b973326fc093af14e524056715519c1cf";
inline constexpr std::array<std::string_view, 2> kQuanticExecutableHashes{
    "39c81abd6b4e241e940f191e723e90f214c78499cafb3746e04375ca0fcf722c",
    kQuanticVerifiedSteamHash,
};

constexpr bool known_quantic_executable_hash(std::string_view digest) noexcept {
    for (const auto accepted : kQuanticExecutableHashes)
        if (digest == accepted) return true;
    return false;
}

} // namespace detroitvr
