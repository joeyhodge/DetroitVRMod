#include "common/StockAtlasFrame.hpp"

namespace detroitvr::atlas {
// Out of line so no consumer can silently instantiate a private mailbox
// for an old layout. The layer and its standalone tests use the same store.
template<> std::atomic<Ticket> FrameRecorder<sizeof(Frame),alignof(Frame)>::active{};
template<> std::mutex FrameRecorder<sizeof(Frame),alignof(Frame)>::lock{};
template<> Ticket FrameRecorder<sizeof(Frame),alignof(Frame)>::slots[8]{};
template<> std::atomic_bool FrameRecorder<sizeof(Frame),alignof(Frame)>::probing{};
} // namespace detroitvr::atlas
