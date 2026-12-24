#include "runtime/CameraSwapchainIdentity.hpp"

#include <cstdlib>
#include <iostream>

using namespace detroitvr;
namespace {
VkImage image(uintptr_t n) { return reinterpret_cast<VkImage>(n); }
void require(bool value, const char* message) {
    if (!value) { std::cerr << "FAILED: " << message << '\n'; std::exit(1); }
}
}

int main() {
    CameraSwapchainIdentity state;
    const std::array images{image(11), image(12), image(13)};
    require(!state.images(images, VK_SUCCESS), "creation epoch required");
    state.created(1);
    require(!state.images(std::span{images}.first(2), VK_INCOMPLETE), "partial enumeration is not admitted");
    require(!state.lookup(0), "no image without successful acquisition");
    require(state.images(images, VK_SUCCESS), "complete image inventory");
    require(!state.acquired(0, 1, VK_TIMEOUT) && !state.acquired(0, 1, VK_NOT_READY), "failed acquisition creates no ticket");
    require(state.acquired(0, 1, VK_SUCCESS) && state.acquired(2, 2, VK_SUBOPTIMAL_KHR), "multiple queued acquisitions");
    const auto first = *state.lookup(0), third = *state.lookup(2);
    require(first.acquire_sequence == 1 && third.acquire_sequence == 2, "independent per-image acquisitions");
    require(camera_present_image(images, 0) == first.image && first.image != third.image,
        "present index selects the synchronized image, not most recent acquisition");
    require(camera_present_image(images, 3) == VK_NULL_HANDLE && camera_present_image({}, 0) == VK_NULL_HANDLE,
        "bounds checked present lookup");
    require(state.images(images, VK_SUCCESS) && state.lookup(0) == first, "re-enumeration preserves live tickets");
    require(!state.images(std::span{images}.first(1), VK_INCOMPLETE) && state.lookup(2) == third,
        "later incomplete enumeration does not shrink the inventory");
    state.begin_present(0);
    require(!state.lookup(0) && state.lookup(2) == third, "present consumes only its own image ticket");
    require(state.acquired(0, 3, VK_SUCCESS) && state.lookup(0)->acquire_sequence != first.acquire_sequence,
        "reacquired image cannot reuse stale eye receipt");
    const auto new_first = *state.lookup(0);
    state.created(2);
    require(!state.lookup(0), "handle reuse has a new creation epoch");
    require(state.images(images, VK_SUCCESS) && state.acquired(0, 4, VK_SUCCESS), "new swapchain lifetime");
    require(state.lookup(0)->swapchain_generation != new_first.swapchain_generation, "stale generation cannot match");
    require(!state.acquired(0, 5, VK_SUCCESS) && !state.lookup(0), "duplicate live acquire invalidates receipt admission");
    state.created(3); require(state.images(images, VK_SUCCESS), "fresh test epoch");
    require(state.acquired(0, 6, VK_SUCCESS), "fresh ticket");
    const std::array different{image(21), image(22), image(23)};
    require(!state.images(different, VK_SUCCESS) && !state.lookup(0), "image handles cannot mutate within one epoch");
    state.created(4);
    const std::array duplicate{image(1), image(1)};
    require(!state.images(duplicate, VK_SUCCESS), "ambiguous image inventory rejected");
    state.created(5); require(state.images(images, VK_SUCCESS) && state.acquired(1, 20, VK_SUCCESS), "sequence test epoch");
    require(!state.acquired(2, 19, VK_SUCCESS) && !state.lookup(1), "nonmonotonic acquire token invalidates provenance");
    state.created(6);
    require(!state.images({}, VK_SUCCESS), "empty complete enumeration is unsupported");
    state.created(7); require(state.images(images, VK_SUCCESS), "bounds test epoch");
    require(!state.acquired(3, 30, VK_SUCCESS), "out of range acquire rejected");
    std::cout << "Swapchain image, acquisition order and lifetime tests passed\n";
}
