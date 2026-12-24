#include "FakePrivateCameraGpu.hpp"
#include "engine/PrivateCameraTransaction.hpp"

#include <cmath>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

using namespace camera_gpu_test;
using namespace detroitvr::stereo;
namespace {
Matrix4 save(const glm::mat4& m) {
    Matrix4 result; std::memcpy(result.data(), glm::value_ptr(m), 64); return result;
}
void put(std::vector<std::byte>& bytes, size_t at, const glm::mat4& m) {
    std::memcpy(bytes.data() + at, glm::value_ptr(m), 64);
}
glm::mat4 get(const std::vector<std::byte>& bytes, size_t at) {
    Matrix4 m; std::memcpy(m.data(), bytes.data() + at, 64); return glm::make_mat4(m.data());
}
bool near(const glm::mat4& a, const glm::mat4& b) {
    for (int c = 0; c < 4; ++c) for (int r = 0; r < 4; ++r)
        if (!std::isfinite(a[c][r]) || std::abs(a[c][r] - b[c][r]) > .0003f) return false;
    return true;
}
CameraRenderReceipt receipt() {
    CameraRenderReceipt r;
    r.pose.session_epoch = r.pose.space_epoch = r.pose.sequence = 1;
    r.pose.flags = XR_VIEW_STATE_ORIENTATION_VALID_BIT | XR_VIEW_STATE_POSITION_VALID_BIT;
    r.pose.display_time = 1'000'000'000;
    for (unsigned eye = 0; eye < 2; ++eye) {
        r.pose.views[eye] = XrView{XR_TYPE_VIEW};
        r.pose.views[eye].pose = {{0, std::sin(.05f), 0, std::cos(.05f)}, {eye ? .032f : -.032f, 0, .1f}};
        r.pose.views[eye].fov = {-.8f, .8f, .8f, -.8f};
        r.pose.relative_poses[eye] = r.pose.views[eye].pose;
    }
    r.pair = r.engine_frame = r.camera_generation = r.camera_owner = 1;
    r.swapchain = 50; r.swapchain_generation = r.acquire_sequence = 1;
    r.image = 51; r.width = 1920; r.height = 1080; r.format = VK_FORMAT_B8G8R8A8_UNORM;
    r.rendered_fov = r.pose.views[0].fov;
    return r;
}
struct Validation { unsigned calls{}, fail_at{}; };
bool validate(void* context, const PrivateCameraDescriptorPlan&) {
    auto& v = *static_cast<Validation*>(context); return ++v.calls != v.fail_at;
}
struct Bound { VkDescriptorSet set{}; uint32_t index{}; std::vector<uint32_t> offsets; } bound;
VKAPI_ATTR void VKAPI_CALL bind(VkCommandBuffer, VkPipelineBindPoint, VkPipelineLayout,
    uint32_t index, uint32_t count, const VkDescriptorSet* sets, uint32_t n, const uint32_t* offsets) {
    require(count == 1, "only the verified set is redirected");
    bound = {sets[0], index, std::vector<uint32_t>(offsets, offsets + n)};
}
}

int main() {
    const auto v = glm::inverse(glm::translate(glm::mat4{1}, {11.7f, 1.5f, .5f}) *
        glm::rotate(glm::mat4{1}, .4f, glm::vec3{0, 1, 0}));
    glm::mat4 p{0}; p[0][0] = 1.428f; p[1][1] = 2.539f; p[2][3] = -1; p[3][2] = .1f;
    auto jp = p; jp[2][0] = -.0004f; jp[2][1] = -.0007f;
    std::vector<std::byte> pass(4096, std::byte{0xCD}), viewport(47 * 400, std::byte{0xCD});
    for (const auto [at, value] : std::array<std::pair<size_t, glm::mat4>, 9>{{
        {0,jp*v}, {64,p*v}, {128,v}, {192,glm::inverse(v)}, {256,jp}, {448,glm::mat4{0}},
        {1280,jp}, {1408,p}, {1536,glm::inverse(jp*v)}}}) put(pass, at, value);
    auto iv = glm::inverse(v); auto direction = iv[2]; direction.w = 0;
    std::memcpy(pass.data() + 1664, glm::value_ptr(direction), 16);
    std::memcpy(pass.data() + 1696, glm::value_ptr(iv[3]), 16);
    for (auto at : {0U, 400U}) { put(viewport, at, jp*v); put(viewport, at+256, v); put(viewport, at+320, glm::mat4{0}); }
    const auto original_viewport = viewport, original_pass = pass;
    const std::array<uint32_t, 2> records{0, 1};
    const std::array<std::span<const std::byte>, 2> passes{pass, pass};
    auto r = receipt();
    PreparedQuanticFrame frame;
    std::array<XrFovf, 2> fovs{};
    const auto prepare = [&](const Matrix4& basis, float scale, CameraHistoryPolicy history) {
        return prepare_private_camera_from_pose(r.pose, basis, scale, 1, 1, viewport, records, passes,
            CameraProjectionPolicy::PreserveAuthored, history, nullptr, frame, fovs);
    };
    require(prepare(save(glm::mat4{1}), 1, CameraHistoryPolicy::PreserveCaptured) == CameraBlockResult::Prepared,
        "one atomic pose prepares all viewport and S_PASS routes");
    for (unsigned eye = 0; eye < 2; ++eye) {
        const auto& pose = r.pose.relative_poses[eye];
        const auto local = glm::translate(glm::mat4{1}, {pose.position.x, pose.position.y, pose.position.z}) *
            glm::rotate(glm::mat4{1}, .1f, glm::vec3{0,1,0});
        require(near(get(frame.eyes[eye].passes[0],128), glm::inverse(local)*v), "RH head translation and yaw applied to camera, not model");
        require(near(get(frame.eyes[eye].viewport,256), get(frame.eyes[eye].passes[0],128)), "direct and generated routes share camera");
    }
    require(std::abs(fovs[0].angleRight - std::atan(1/1.428f)) < .00001f && fovs[0].angleUp < .4f,
        "submission describes authored image FOV, not the newer/wider runtime FOV");
    require(viewport == original_viewport && pass == original_pass, "originals unchanged");
    const auto saved = frame;
    require(prepare(save(glm::mat4{1}), 1, CameraHistoryPolicy::SuppliedEyeHistory) == CameraBlockResult::MissingHistory &&
        frame.eyes[0].passes == saved.eyes[0].passes, "live history cannot silently use frozen capture history");
    require(prepare(save(glm::scale(glm::mat4{1}, {2,1,1})), 1, CameraHistoryPolicy::PreserveCaptured) == CameraBlockResult::InvalidPose,
        "non-orthogonal basis rejected");
    require(prepare(save(glm::mat4{1}), 0, CameraHistoryPolicy::PreserveCaptured) == CameraBlockResult::InvalidPose, "zero scale rejected");
    auto reflection = glm::scale(glm::mat4{1}, {1,1,-1});
    require(prepare(save(reflection), 1, CameraHistoryPolicy::PreserveCaptured) == CameraBlockResult::Prepared &&
        !near(get(frame.eyes[0].viewport,256), get(saved.eyes[0].viewport,256)), "handedness conversion is explicit, not a hidden Z flip");
    frame = saved; r.rendered_fov = fovs[0];

    const std::array<VkDescriptorSetLayoutBinding, 2> vl{{
        {28,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
        {52,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr}}};
    const std::array<VkDescriptorSetLayoutBinding, 1> pl{{{53,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,1,VK_SHADER_STAGE_VERTEX_BIT,nullptr}}};
    const std::array<CameraDescriptorElements, 2> ve{{{28,0,1},{52,0,1}}};
    const std::array<CameraDescriptorElements, 1> pe{{{53,0,1}}};
    const std::array<uint32_t, 1> vo{256}, po{512};
    std::array<PrivateCameraDescriptorPlan, 3> plans{};
    for (size_t i = 0; i < plans.size(); ++i) {
        auto& a = plans[i]; a.generation = {1,2,3,4,5}; a.source_set = handle<VkDescriptorSet>(10+i);
        a.source_offset = 512; a.source_range = i ? pass.size() : viewport.size(); a.source_buffer_size = a.source_offset+a.source_range;
        a.layout = handle<VkDescriptorSetLayout>(20+i); a.pipeline_layout = handle<VkPipelineLayout>(30+i);
        a.set_index = i ? 2 : 0; a.binding = i ? 53 : 28; a.viewport = i == 0; a.pass_index = i ? i-1 : 0;
        a.layout_bindings = i ? std::span<const VkDescriptorSetLayoutBinding>(pl) : std::span<const VkDescriptorSetLayoutBinding>(vl);
        a.initialized_elements = i ? std::span<const CameraDescriptorElements>(pe) : std::span<const CameraDescriptorElements>(ve);
        a.dynamic_offsets = i ? std::span<const uint32_t>(po) : std::span<const uint32_t>(vo);
    }
    for (unsigned failure = 0; failure < 7; ++failure) {
        PrivateCameraRecordingOwner owner; PreparedPrivateCameraTransaction t; Validation check;
        auto changed = plans;
        if (failure == 0) check.fail_at = 1;
        if (failure == 1) check.fail_at = 4;
        if (failure == 2) changed[2].pass_index = 0;
        if (failure == 3) changed[1].generation.allocation = 0;
        if (failure == 4) { changed[1].source_set = changed[0].source_set; changed[1].pipeline_layout = changed[0].pipeline_layout; changed[1].set_index = 0; }
        if (failure == 5) changed[1].source_range = 1728;
        if (failure == 6) changed[1].source_buffer_size = 1024;
        require(prepare_private_camera_transaction(dispatch(true), owner, frame, r, changed, validate, &check, t) != VK_SUCCESS,
            "missing family, stale generation and conflicting one-binding plans rejected");
        require(!t.transaction && owner.retained_batches() == 0 && fake.buffers.empty() && fake.memories.empty(), "failure leaves no partial camera redirect");
    }
    for (unsigned stale = 0; stale < 2; ++stale) {
        PrivateCameraRecordingOwner owner; PreparedPrivateCameraTransaction t; Validation check;
        require(prepare_private_camera_transaction(dispatch(true), owner, frame, r, plans, validate, &check, t) == VK_SUCCESS &&
            t.bindings.size() == 3 && check.calls == 6, "all clones and double generation validation before exposure");
        const auto cb = handle<VkCommandBuffer>(60);
        owner.allocated(handle<VkCommandPool>(61), VK_COMMAND_BUFFER_LEVEL_PRIMARY, std::span(&cb,1)); owner.began(cb,0,VK_SUCCESS);
        for (unsigned i = 0; i < 3; ++i) {
            auto generation = plans[i].generation; if (stale && i == 1) ++generation.contents;
            if (stale && i == 1) { require(!t.bind(owner,i,generation,cb,VK_PIPELINE_BIND_POINT_GRAPHICS,bind), "changed source contents reject bind"); break; }
            {
                PrivateCameraBindingScope scope(t,owner,i,generation,cb,
                    i ? VK_PIPELINE_BIND_POINT_GRAPHICS : VK_PIPELINE_BIND_POINT_COMPUTE,bind);
                require(bool(scope), "private descriptor bound");
                require(bound.set == t.bindings[i].descriptor.set && bound.index == plans[i].set_index &&
                    bound.offsets[0] == (i ? 0 : 256), "camera rebased, unrelated dynamic offsets unchanged");
                if (i == 0) require(!owner.take_receipt(t.transaction,handle<VkQueue>(9),50,1,1,51,0), "binding alone not scene evidence");
                require(scope.recorded(), "original draw/dispatch consumed descriptor");
                require(!scope.recorded(), "one scope cannot assert two original commands");
            }
            require(bound.set == plans[i].source_set && bound.offsets[0] == (i ? 512 : 256),
                "scope restores original descriptor and full dynamic offsets");
        }
        if (!stale) require(owner.scene_output(cb,t.transaction), "adapter supplies proven final image boundary");
        owner.ended(cb,VK_SUCCESS); owner.submitted(handle<VkQueue>(9),std::span(&cb,1),VK_SUCCESS);
        require(owner.take_receipt(t.transaction,handle<VkQueue>(9),50,1,1,51,0).has_value() == !stale, "only complete generation reaches image handoff");
        signal_all(); owner.finish_device_shutdown(VK_SUCCESS);
        require(fake.buffers.empty() && fake.memories.empty() && fake.fences.empty(), "transaction cleanup");
    }
    for (unsigned unwinding = 0; unwinding < 2; ++unwinding) {
        PrivateCameraRecordingOwner owner; PreparedPrivateCameraTransaction t; Validation check;
        require(prepare_private_camera_transaction(dispatch(true), owner, frame, r, plans, validate, &check, t) == VK_SUCCESS,
            "scope failure fixture");
        const auto cb = handle<VkCommandBuffer>(60);
        owner.allocated(handle<VkCommandPool>(61),VK_COMMAND_BUFFER_LEVEL_PRIMARY,std::span(&cb,1)); owner.began(cb,0,VK_SUCCESS);
        try {
            PrivateCameraBindingScope scope(t,owner,1,plans[1].generation,cb,VK_PIPELINE_BIND_POINT_GRAPHICS,bind);
            require(bool(scope), "scope owns descriptor before any original command");
            if (unwinding) throw 42;
        } catch (int) {}
        require(bound.set == plans[1].source_set && bound.offsets[0] == 512,
            "early return and unwind restore full original state");
        owner.collect();
        require(owner.retained_batches() == 1 && !fake.buffers.empty(), "restored binding remains a recorded lifetime reference");
        owner.ended(cb,VK_SUCCESS); owner.submitted(handle<VkQueue>(9),std::span(&cb,1),VK_SUCCESS);
        require(!owner.take_receipt(t.transaction,handle<VkQueue>(9),50,1,1,51,0), "incomplete scope cannot certify stereo");
        owner.reset(cb); signal_all(); owner.collect();
        require(owner.retained_batches() == 0 && fake.buffers.empty(), "early-return descriptor retires safely");
        owner.finish_device_shutdown(VK_SUCCESS);
    }
    for (unsigned stale{}; stale < 3; ++stale) {
        fake = {};
        PrivateCameraRecordingOwner owner; Validation check;
        auto camera = r;
        camera.swapchain = camera.swapchain_generation = camera.acquire_sequence = camera.image = 0;
        const auto tx = owner.begin_stream(camera);
        require(tx != 0, "stream camera is latched before its future passes exist");
        auto early = frame;
        for (auto& eye : early.eyes) eye.passes.clear();
        PreparedPrivateCameraTransaction viewport, late;
        require(append_private_camera_member(dispatch(true), owner, tx, 28, early, plans[0], validate, &check, viewport) == VK_SUCCESS,
            "viewport clone does not need future pass snapshots");
        const auto cb = handle<VkCommandBuffer>(60), pass_cb = handle<VkCommandBuffer>(62);
        owner.allocated(handle<VkCommandPool>(61), VK_COMMAND_BUFFER_LEVEL_PRIMARY, std::span(&cb,1));
        owner.began(cb,0,VK_SUCCESS);
        {
            PrivateCameraBindingScope scope(viewport,owner,0,plans[0].generation,cb,VK_PIPELINE_BIND_POINT_COMPUTE,bind);
            require(bool(scope) && scope.recorded(), "stream member 28 is not confused with local vector index zero");
        }
        require(bound.set == plans[0].source_set, "compute source restored");
        owner.ended(cb,VK_SUCCESS); owner.submitted(handle<VkQueue>(9),std::span(&cb,1),VK_SUCCESS);
        auto later_frame = frame;
        if (stale == 1) ++later_frame.identity.pose_sequence;
        if (stale == 2) check.fail_at = check.calls + 2;
        const auto added = append_private_camera_member(dispatch(true), owner, tx, 53, later_frame, plans[1], validate, &check, late);
        require((added == VK_SUCCESS) == !stale, "later frame/descriptor changes abandon the partial stream");
        if (!stale) {
            owner.allocated(handle<VkCommandPool>(61), VK_COMMAND_BUFFER_LEVEL_PRIMARY, std::span(&pass_cb,1));
            owner.began(pass_cb,0,VK_SUCCESS);
            {
                PrivateCameraBindingScope scope(late,owner,0,plans[1].generation,pass_cb,VK_PIPELINE_BIND_POINT_GRAPHICS,bind);
                require(bool(scope) && scope.recorded(), "actual late direct pass redirected and recorded");
            }
            require(bound.set == plans[1].source_set && bound.offsets[0] == 512, "late direct pass restores dynamic offsets");
            const std::array<uint32_t,2> complete{28,53};
            require(owner.finish_stream(tx,r,complete) && owner.scene_output(pass_cb,tx), "actual renderer output seals both routes");
            owner.ended(pass_cb,VK_SUCCESS); owner.submitted(handle<VkQueue>(9),std::span(&pass_cb,1),VK_SUCCESS);
            require(owner.take_receipt(tx,handle<VkQueue>(9),50,1,1,51,0).has_value(), "complete stream yields final image receipt");
        } else require(!owner.stream_camera(tx), "failed stream cannot accept later retries");
        signal_all(); owner.finish_device_shutdown(VK_SUCCESS);
        require(fake.buffers.empty() && fake.fences.empty(), "streamed descriptor lifetime cleanup");
    }
    std::cout << "Pose-to-Quantic-to-descriptor transaction tests passed\n";
}
