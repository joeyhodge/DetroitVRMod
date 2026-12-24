#pragma once

#include <array>
#include <cstddef>
#include <vector>

namespace detroitvr {

struct PrivateClusterInputs {
    std::array<std::byte,320> grid{}, fill{};
    std::vector<std::byte> probes;
    bool operator==(const PrivateClusterInputs&) const = default;
};

} // namespace detroitvr
