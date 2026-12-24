#pragma once

#include "PrivateCameraHistory.hpp"
#include "PrivateCameraLiveStream.hpp"
#include "PrivateNativeEyeRequest.hpp"
#include "runtime/OpenXRRuntime.hpp"

namespace detroitvr {

// Connect the live native worker receipt to the GPU recorder. No route is
// installed by selecting a TOML mode or by an archived capture.
class PrivateNativeRecorder {
public:
    struct Target {
        uint64_t cut{}, swapchain_generation{};
        VkQueue queue{};
        VkSwapchainKHR swapchain{};
        uint32_t width{},height{},format{};
        VkQueue ao_queue{};
        bool operator==(const Target&) const = default;
        bool valid() const noexcept {
            return cut && queue && swapchain && swapchain_generation && width && height && format && ao_queue!=queue;
        }
    };
    struct Route {
        PrivateCameraMapping mapping;
        uint64_t projection_revision{},model_layout_revision{};
        // The executing renderer selects its primary target before native
        // writes. Selection must not wait on the GPU or call into OpenXR.
        std::function<std::optional<Target>(const NativeCameraCullingInput&)> select;
        std::shared_ptr<const std::vector<uint32_t>> hbao_program;
    };
    bool install(Route route);
    void retire() noexcept;
    void retire_target(VkSwapchainKHR swapchain) noexcept;
    bool ready() const noexcept;
    PrivateNativeEyeRequest claim(const NativeCameraCullingInput& input,OpenXRRuntime& runtime) noexcept;
    std::optional<PrivateCameraLiveStream::Admission> admit(const PrivateNativeEyeRequest& request,
        const NativeLateEyeFrustum::AppliedEye& native) noexcept;
    void cancel(uint64_t engine_frame,const CameraRenderPose& pose) noexcept;

private:
    struct Epoch {
        Target target;
        uint64_t session{},space{},frontend{},allocation{},backend{},camera{},lifetime{};
        bool operator==(const Epoch&) const = default;
    };
    struct Pending {
        PrivateNativeEyeRequest request;
        Target target;
        uint64_t cut{},pair{},eye_sequence{};
        std::atomic_bool alive{true};
        bool admitted{};
    };
    void reset_locked() noexcept;
    mutable std::mutex m_mutex;
    std::shared_ptr<const Route> m_route;
    std::shared_ptr<Pending> m_pending;
    std::optional<Epoch> m_epoch;
    PrivateCameraHistory m_history;
    std::array<uint64_t,2> m_eye_sequences{};
    uint64_t m_cut{};
    uint64_t m_target_revision{};
};

} // namespace detroitvr
