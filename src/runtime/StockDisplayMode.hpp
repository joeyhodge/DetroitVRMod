#pragma once

#include <atomic>

namespace detroitvr {
// Set once, before the camera hook is armed. Never change routes while
// the renderer or the compositor can still own a pair.
inline std::atomic_bool stock_synced_sequential{};
}
