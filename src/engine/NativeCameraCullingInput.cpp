#include "common/QuanticGraphicsLayout.hpp"
#include "NativeCameraCullingInput.hpp"
#include "runtime/CameraRenderIdentity.hpp"

#include <cmath>
#include <cstring>

namespace detroitvr {
bool valid_native_culling_input(const NativeCameraCullingInput& input) noexcept {
    const auto& s=input.source;
    if (!s.frontend || !s.allocation || !s.frame_scope || !s.backend || !s.cpu_frame ||
        !s.camera || !s.camera_lifetime || s.selection || !input.preparation || !input.thread ||
        !input.component || !input.settings || s.camera>UINT64_MAX-0x13a0 ||
        input.primary_frustum!=s.camera+0x13a0 || input.native_stereo || input.alternate ||
        !input.display.matches(s.frontend,s.camera,s.cpu_frame) || input.display.component!=input.component ||
        !input.environment.valid() ||
        input.culling_return!=input.environment.module+stock_layout::rva(0x16b829) ||
        input.environment.display!=input.display.display ||
        input.environment.component_far_override!=input.component_far_override || !input.pose || !input.pose->schedule ||
        !valid_camera_render_pose(*input.pose) || !std::isfinite(input.original_aspect) || input.original_aspect<=0 ||
        !std::isfinite(input.original_vertical_fov) || input.original_vertical_fov<=0 || input.original_vertical_fov>=3.14f ||
        input.component_bytes[0x450]!=std::byte{} || input.settings_bytes[0x83]!=std::byte{} ||
        std::to_integer<uint8_t>(input.component_bytes[0x192])>1) return false;
    if(input.stock_render_view && (input.renderer_sources[4]!=input.stock_render_view->authored ||
        !input.stock_render_view->matches(*input.pose))) return false;
    float near=0.1f,far=10000;
    if (input.component_bytes[0x192]==std::byte{1}) {
        std::memcpy(&near,input.component_bytes.data()+0x194,4);
        std::memcpy(&far,input.component_bytes.data()+0x198,4);
    }
    const auto component_far=input.component_far_override.value_or(far);
    if (!std::isfinite(near) || !std::isfinite(far) || !std::isfinite(component_far) ||
        near<=0 || far<=near || component_far<=near) return false;
    stereo::QuanticPacketSource decoded;
    return stereo::decode_quantic_renderer_sources(input.renderer_sources,s.cpu_frame,decoded)==stereo::QuanticPacketResult::Matched;
}
} // namespace detroitvr
