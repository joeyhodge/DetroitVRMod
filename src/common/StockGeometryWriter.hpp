#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace detroitvr::log {

// Owned CPU data only. The writer must never retain a GPU mapping, a frame
// lease, or a reference into the Vulkan submit ledger.
bool queue_geometry(uint64_t pair, std::vector<uint32_t> pixels, std::string receipt);

}
