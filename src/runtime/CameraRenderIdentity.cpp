#include "CameraRenderIdentity.hpp"

#include <cmath>
#include <limits>

#include <glm/gtc/quaternion.hpp>

namespace detroitvr {
namespace {
bool valid_pose(const XrPosef& pose) noexcept {
    const auto& q = pose.orientation;
    const double length = double(q.x)*q.x + double(q.y)*q.y + double(q.z)*q.z + double(q.w)*q.w;
    return std::isfinite(length) && std::abs(length - 1.0) <= 0.001 &&
        std::isfinite(pose.position.x) && std::isfinite(pose.position.y) && std::isfinite(pose.position.z);
}
bool valid_fov(const XrFovf& f) noexcept {
    constexpr float limit = 1.5707f;
    return std::isfinite(f.angleLeft) && std::isfinite(f.angleRight) &&
        std::isfinite(f.angleUp) && std::isfinite(f.angleDown) &&
        f.angleLeft > -limit && f.angleRight < limit &&
        f.angleDown > -limit && f.angleUp < limit &&
        f.angleRight - f.angleLeft > 0.01f && f.angleUp - f.angleDown > 0.01f;
}
glm::quat quaternion(const XrQuaternionf& q) noexcept { return {q.w, q.x, q.y, q.z}; }
glm::vec3 vector(const XrVector3f& v) noexcept { return {v.x, v.y, v.z}; }
bool valid_receipt(const CameraRenderReceipt& r) noexcept {
    if(r.stock_matrix_writer.present()!=r.stock_world_draw.present()) return false;
    if(r.stock_shared_pose && !r.stock_scene()) return false;
    if(r.stock_scene() && (!r.pose.schedule || r.cadence!=CameraRenderCadence::AlternateSimulation ||
        r.projection_path.complete() || r.stock_matrix_writer.queue!=r.queue || r.stock_world_draw.queue!=r.queue ||
        r.stock_matrix_writer.submit>r.stock_world_draw.submit || r.stock_world_draw.submit>r.submit_sequence ||
        (r.stock_matrix_writer.submit==r.stock_world_draw.submit &&
         r.stock_matrix_writer.execution>=r.stock_world_draw.execution))) return false;
    return valid_camera_render_pose(r.pose) && valid_fov(r.rendered_fov) &&
        (r.cadence == CameraRenderCadence::SameSimulation || r.cadence == CameraRenderCadence::AlternateSimulation) &&
        r.eye < 2 && r.pair && r.engine_frame && r.camera_owner && r.camera_generation &&
        r.recording_transaction && r.queue && r.submit_sequence && r.swapchain &&
        r.swapchain_generation && r.acquire_sequence && r.image && r.format &&
        r.width && r.height && r.width <= 16384 && r.height <= 16384;
}
bool same_epoch(const CameraRenderReceipt& a, const CameraRenderReceipt& b) noexcept {
    return a.pose.session_epoch == b.pose.session_epoch && a.pose.space_epoch == b.pose.space_epoch &&
        a.camera_owner == b.camera_owner && a.camera_generation == b.camera_generation &&
        a.queue == b.queue && a.swapchain == b.swapchain &&
        a.swapchain_generation == b.swapchain_generation && a.width == b.width && a.height == b.height &&
        a.format == b.format && a.cadence == b.cadence && a.stock_scene() == b.stock_scene() &&
        a.stock_shared_pose==b.stock_shared_pose &&
        (a.pose.schedule != 0) == (b.pose.schedule != 0);
}
} // namespace

bool same_camera_render_pose(const CameraRenderPose& a, const CameraRenderPose& b) noexcept {
    const auto same_pose = [](const XrPosef& x, const XrPosef& y) {
        return x.position.x == y.position.x && x.position.y == y.position.y && x.position.z == y.position.z &&
            x.orientation.x == y.orientation.x && x.orientation.y == y.orientation.y &&
            x.orientation.z == y.orientation.z && x.orientation.w == y.orientation.w;
    };
    if (a.mono_hud_fit!=b.mono_hud_fit || a.calibration!=b.calibration || a.session_epoch != b.session_epoch || a.space_epoch != b.space_epoch || a.schedule != b.schedule ||
        a.sequence != b.sequence || a.display_time != b.display_time || a.flags != b.flags) return false;
    for (size_t eye = 0; eye < 2; ++eye) {
        const auto& x = a.views[eye].fov; const auto& y = b.views[eye].fov;
        if (!same_pose(a.views[eye].pose, b.views[eye].pose) ||
            !same_pose(a.relative_poses[eye], b.relative_poses[eye]) || x.angleLeft != y.angleLeft ||
            x.angleRight != y.angleRight || x.angleUp != y.angleUp || x.angleDown != y.angleDown) return false;
    }
    return true;
}

bool valid_camera_render_pose(const CameraRenderPose& p) noexcept {
    if(!p.calibration.valid() || !(p.mono_hud_fit>0 && p.mono_hud_fit<=1)) return false;
    constexpr auto required = XR_VIEW_STATE_ORIENTATION_VALID_BIT | XR_VIEW_STATE_POSITION_VALID_BIT;
    if (!p.session_epoch || !p.space_epoch || !p.sequence || p.display_time <= 0 || (p.flags & required) != required) return false;
    for (uint32_t eye = 0; eye < 2; ++eye) {
        if (p.views[eye].type != XR_TYPE_VIEW || p.views[eye].next ||
            !valid_pose(p.views[eye].pose) || !valid_pose(p.relative_poses[eye]) || !valid_fov(p.views[eye].fov)) return false;
    }
    return true;
}

bool camera_center_pose(const std::array<XrView, 2>& views, XrPosef& output) noexcept {
    if (!valid_pose(views[0].pose) || !valid_pose(views[1].pose)) return false;
    auto left = quaternion(views[0].pose.orientation);
    auto right = quaternion(views[1].pose.orientation);
    if (glm::dot(left, right) < 0.0f) right = -right;
    const auto rotation = glm::normalize(left + right);
    const auto position = (vector(views[0].pose.position) + vector(views[1].pose.position)) * 0.5f;
    const XrPosef result{{rotation.x, rotation.y, rotation.z, rotation.w}, {position.x, position.y, position.z}};
    if (!valid_pose(result)) return false;
    output = result;
    return true;
}

bool make_camera_render_pose(uint64_t session, uint64_t space, uint64_t sequence,
    XrTime time, XrViewStateFlags flags, const std::array<XrView, 2>& views,
    const XrPosef& baseline, CameraRenderPose& output) noexcept {
    if (!valid_pose(baseline)) return false;
    CameraRenderPose result{session, space, sequence, time, flags, views};
    const auto inverse = glm::conjugate(quaternion(baseline.orientation));
    for (uint32_t eye = 0; eye < 2; ++eye) {
        if (!valid_pose(views[eye].pose)) return false;
        const auto q = inverse * quaternion(views[eye].pose.orientation);
        const auto p = inverse * (vector(views[eye].pose.position) - vector(baseline.position));
        result.relative_poses[eye] = {{q.x, q.y, q.z, q.w}, {p.x, p.y, p.z}};
    }
    if (!valid_camera_render_pose(result)) return false;
    output = result;
    return true;
}

bool stock_afr_can_follow(const CameraRenderReceipt& left, const CameraRenderPose& right_pose,
    uint64_t right_frame, uint64_t right_acquire) noexcept {
    if(!left.stock_scene() || left.eye!=0 || !left.pose.schedule || right_pose.schedule<=left.pose.schedule ||
        right_pose.schedule-left.pose.schedule!=1 || right_pose.sequence<=left.pose.sequence ||
        right_pose.session_epoch!=left.pose.session_epoch || right_pose.space_epoch!=left.pose.space_epoch ||
        left.pose.display_time<=0 || right_pose.display_time<left.pose.display_time ||
        right_pose.display_time-left.pose.display_time>maximum_projection_pair_age ||
        right_frame<=left.engine_frame || right_acquire<=left.acquire_sequence) return false;
    // Detroit can prepare the next camera while the previous eye is still
    // presenting. One intervening unowned frame is permitted, not a stale eye.
    const auto delta=right_frame-left.engine_frame;
    return delta<=2 && right_acquire-left.acquire_sequence==delta;
}

CameraPairResult CameraRenderPair::inspect(const CameraRenderReceipt& r) const noexcept {
    if (!valid_receipt(r) || r.camera_cut != m_cut || r.pair < m_last_pair) return CameraPairResult::Rejected;
    const auto* previous = m_left ? &*m_left : (m_complete ? &(*m_complete)[1] : nullptr);
    if (!previous && r.acquire_sequence <= m_last_acquire) return CameraPairResult::Rejected;
    const bool shared_acquisition = previous && m_left && r.eye == 1 && r.pair == m_left->pair &&
        r.cadence == CameraRenderCadence::SameSimulation &&
        r.acquire_sequence == m_last_acquire && r.image == previous->image && r.image_index == previous->image_index &&
        r.image_generation && r.image_generation == previous->image_generation &&
        r.output_version && previous->output_version && r.output_execution && previous->output_execution;
    const bool later_output = previous && (r.submit_sequence > previous->submit_sequence ||
        (shared_acquisition && r.submit_sequence == previous->submit_sequence &&
            r.output_execution > previous->output_execution));
    if (previous && (!same_epoch(r, *previous) ||
        (r.acquire_sequence <= m_last_acquire && !shared_acquisition) ||
        !later_output || r.pose.display_time < previous->pose.display_time ||
        r.pose.sequence < previous->pose.sequence ||
        (r.pose.schedule && (r.pose.schedule < previous->pose.schedule ||
            (r.pose.sequence > previous->pose.sequence && r.pose.schedule == previous->pose.schedule))) ||
        (r.pose.sequence == previous->pose.sequence && !same_camera_render_pose(r.pose, previous->pose)))) return CameraPairResult::Rejected;
    if (r.eye == 0) {
        if (r.pair <= m_last_pair || (previous && r.engine_frame <= previous->engine_frame)) return CameraPairResult::Rejected;
        return CameraPairResult::PendingLeft;
    }
    if (!m_left || r.pair != m_left->pair || !same_epoch(r, *m_left) ||
        r.recording_transaction == m_left->recording_transaction) return CameraPairResult::Rejected;
    if (r.cadence == CameraRenderCadence::SameSimulation) {
        if (r.engine_frame != m_left->engine_frame || r.pose.sequence != m_left->pose.sequence ||
            r.pose.display_time != m_left->pose.display_time) return CameraPairResult::Rejected;
    } else if (r.stock_scene()) {
        if(r.stock_shared_pose) {
            if(r.engine_frame<=m_left->engine_frame || r.engine_frame-m_left->engine_frame!=1 ||
                r.acquire_sequence<=m_left->acquire_sequence || r.acquire_sequence-m_left->acquire_sequence!=1 ||
                !same_camera_render_pose(r.pose,m_left->pose)) return CameraPairResult::Rejected;
        } else if(!stock_afr_can_follow(*m_left,r.pose,r.engine_frame,r.acquire_sequence)) return CameraPairResult::Rejected;
    } else if (m_left->engine_frame == std::numeric_limits<uint64_t>::max() ||
        r.engine_frame != m_left->engine_frame + 1) return CameraPairResult::Rejected;
    return CameraPairResult::Complete;
}

CameraPairResult CameraRenderPair::commit(const CameraRenderReceipt& r) noexcept {
    const auto result = inspect(r);
    if (result == CameraPairResult::Rejected) return result;
    m_last_pair = r.pair;
    m_last_acquire = r.acquire_sequence;
    if (result == CameraPairResult::PendingLeft) m_left = r;
    else { m_complete = std::array<CameraRenderReceipt, 2>{*m_left, r}; m_left.reset(); }
    return result;
}

bool CameraRenderPair::retire_single_source(const CameraRenderReceipt& r) noexcept {
    if(!r.stock_shared_pose || !r.image_generation || !r.output_execution || m_left || m_complete ||
       inspect(r)!=CameraPairResult::PendingLeft) return false;
    m_last_pair=r.pair;
    m_last_acquire=r.acquire_sequence;
    return true;
}

bool CameraRenderPair::retire_before_cut(uint64_t cut) noexcept {
    if (cut <= m_cut) return false;
    m_cut = cut;
    m_left.reset();
    m_complete.reset();
    return true;
}

void CameraRenderPair::reset() noexcept {
    m_left.reset(); m_complete.reset(); m_last_pair = 0; m_last_acquire = 0; m_cut = 0;
}
} // namespace detroitvr
