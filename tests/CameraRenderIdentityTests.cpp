#include "runtime/CameraRenderIdentity.hpp"
#include "runtime/StockAtlasViews.hpp"

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>

using namespace detroitvr;
namespace {
void require(bool value, const char* message) {
    if (!value) { std::cerr << "FAILED: " << message << '\n'; std::exit(1); }
}
CameraRenderPose sample(uint64_t sequence = 1) {
    std::array<XrView, 2> views{};
    for (unsigned eye = 0; eye < 2; ++eye) {
        views[eye] = XrView{XR_TYPE_VIEW};
        views[eye].pose.orientation.w = 1.0f;
        views[eye].pose.position = {eye ? .032f : -.032f, 1.6f, 2.0f};
        views[eye].fov = {-.8f, .7f, .9f, -.6f};
    }
    XrPosef baseline{};
    require(camera_center_pose(views, baseline), "center baseline");
    CameraRenderPose p;
    require(make_camera_render_pose(1, 1, sequence, 1'000'000'000 + sequence * 10'000'000,
        XR_VIEW_STATE_ORIENTATION_VALID_BIT | XR_VIEW_STATE_POSITION_VALID_BIT, views, baseline, p), "atomic sample");
    return p;
}
CameraRenderReceipt receipt(uint32_t eye = 0) {
    CameraRenderReceipt r;
    r.pose = sample(1 + eye); r.eye = eye; r.rendered_fov = r.pose.views[eye].fov;
    r.pair = 1; r.engine_frame = 100 + eye; r.camera_owner = 123; r.camera_generation = 4;
    r.recording_transaction = 10 + eye; r.queue = 9; r.submit_sequence = 20 + eye;
    r.swapchain = 30; r.swapchain_generation = 1; r.acquire_sequence = 4 + eye;
    r.image = 40 + eye; r.image_index = eye; r.width = 1920; r.height = 1080; r.format = 44;
    return r;
}
}
int main() {
    const auto p = sample();
    {
        // G2 optical poses: sub-millimetre vertical/longitudinal offsets,
        // non-identical orientation and asymmetric lens angles.
        auto rig=p.views;
        rig[0].fov={-.858143f,.78226f,.811794f,-.81283f};
        rig[1].fov={-.78205f,.861411f,.815369f,-.808761f};
        const auto head=glm::angleAxis(1.4f,glm::normalize(glm::vec3(.1f,1.f,.3f)));
        for(int i=0;i<2;++i) {
            auto q=head*glm::angleAxis(i ? .0035f : -.0035f,glm::vec3(0,1,0));
            if(i) q=-q;
            const auto pos=glm::vec3(.25f,1.6f,1.f)+head*
                glm::vec3(.0679997f,.000115291f,.0000965521f)*(i ? .5f : -.5f);
            rig[i].pose={{q.x,q.y,q.z,q.w},{pos.x,pos.y,pos.z}};
        }
        const auto original=rig;
        require(atlas::parallel_render_views(rig),"native shared optical axis");
        for(int i=0;i<2;++i) {
            const auto& a=original[i]; const auto& b=rig[i];
            require(a.pose.position.x==b.pose.position.x && a.pose.position.y==b.pose.position.y &&
                a.pose.position.z==b.pose.position.z && a.fov.angleLeft==b.fov.angleLeft &&
                a.fov.angleRight==b.fov.angleRight && a.fov.angleUp==b.fov.angleUp &&
                a.fov.angleDown==b.fov.angleDown,"preserve lens positions and asymmetric frusta");
        }
        XrPosef base{};
        CameraRenderPose render;
        require(camera_center_pose(rig,base) &&
            make_camera_render_pose(1,1,1,100,p.flags,rig,base,render),"native tracked pose");
        const auto& a=render.relative_poses[0]; const auto& b=render.relative_poses[1];
        require(std::abs(b.position.x-a.position.x-.068f)<1.e-6f &&
            std::abs(b.position.z-a.position.z)<1.e-6f && std::abs(b.position.y-a.position.y)<1.e-6f &&
            std::abs(a.orientation.w-1)<1.e-6f && std::abs(b.orientation.w-1)<1.e-6f,
            "right-eye translation is lateral in the actual rendered basis");
        std::swap(rig[0],rig[1]);
        require(!atlas::parallel_render_views(rig),"reject reversed baselines");
        rig=p.views;
        rig[1].pose.position=rig[0].pose.position;
        require(!atlas::parallel_render_views(rig),"reject coincident eyes");
        rig=p.views;
        rig[1].pose.orientation={0,.1f,0,std::sqrt(.99f)};
        require(!atlas::parallel_render_views(rig) && rig[0].pose.orientation.y==0 &&
            rig[1].pose.orientation.y==.1f,"do not silently flatten a strongly canted headset");
    }
    require(std::abs(p.relative_poses[0].position.x + .032f) < 1e-6 &&
        std::abs(p.relative_poses[1].position.x - .032f) < 1e-6 &&
        std::abs(p.relative_poses[1].position.z) < 1e-6, "recenter preserves IPD, not duplicated center pose");
    auto changed = p;
    changed.views[0].pose.orientation.w = -1;
    XrPosef center;
    require(camera_center_pose(changed.views, center) && std::abs(center.orientation.w) == 1,
        "quaternion hemispheres do not cancel");
    changed.views[0].pose.position.x = std::numeric_limits<float>::quiet_NaN();
    require(!valid_camera_render_pose(changed), "invalid position");
    changed = p; changed.flags = XR_VIEW_STATE_ORIENTATION_VALID_BIT;
    require(!valid_camera_render_pose(changed), "position validity required");
    changed = p; changed.views[0].fov.angleUp = 1.9f;
    require(!valid_camera_render_pose(changed), "FOV outside pinhole domain");
    changed = p; changed.views[0].next = &changed;
    require(!valid_camera_render_pose(changed), "no borrowed pose extension chain");
    CameraRenderPose unchanged = p;
    auto invalid = p.views; invalid[1].pose.orientation.w = 0;
    require(!make_camera_render_pose(1, 1, 2, 5, p.flags, invalid, {{0,0,0,1},{0,0,0}}, unchanged) &&
        unchanged.sequence == p.sequence, "failed paired sample leaves destination unchanged");

    CameraRenderPair pair;
    const auto left = receipt(), right = receipt(1);
    require(pair.commit(right) == CameraPairResult::Rejected, "right cannot start pair");
    require(pair.inspect(left) == CameraPairResult::PendingLeft && !pair.complete(), "inspect never publishes");
    require(pair.commit(left) == CameraPairResult::PendingLeft && !pair.complete(), "one eye not stereo");
    require(pair.commit(left) == CameraPairResult::Rejected, "no duplicate eye");
    require(pair.commit(right) == CameraPairResult::Complete, "matched AFR pair");
    require((*pair.complete())[0].pose.sequence == 1 && (*pair.complete())[1].pose.sequence == 2,
        "each eye retains its own actual render sample, not latest pose");
    require(pair.commit(right) == CameraPairResult::Rejected, "no replayed capture");

    for (unsigned failure = 0; failure < 13; ++failure) {
        pair.reset(); require(pair.commit(left) == CameraPairResult::PendingLeft, "failure setup");
        auto bad = right;
        switch (failure) {
        case 0: ++bad.pose.session_epoch; break;
        case 1: ++bad.pose.space_epoch; break;
        case 2: ++bad.camera_owner; break;
        case 3: ++bad.camera_generation; break;
        case 4: ++bad.swapchain_generation; break;
        case 5: ++bad.queue; break;
        case 6: bad.acquire_sequence = left.acquire_sequence; break;
        case 7: bad.submit_sequence = left.submit_sequence; break;
        case 8: bad.recording_transaction = left.recording_transaction; break;
        case 9: ++bad.engine_frame; break;
        case 10: ++bad.width; break;
        case 11: bad.pose.display_time = left.pose.display_time - 1; break;
        case 12: bad.pair = left.pair + 1; break;
        }
        require(pair.commit(bad) == CameraPairResult::Rejected && !pair.complete(), "mismatched eye fails closed");
        require(pair.commit(right) == CameraPairResult::Complete, "rejection does not publish or corrupt pending image metadata");
    }
    pair.reset();
    auto superseding = left; superseding.pair = 2; superseding.engine_frame += 2;
    superseding.submit_sequence += 2; superseding.acquire_sequence += 2;
    require(pair.commit(left) == CameraPairResult::PendingLeft && pair.commit(superseding) == CameraPairResult::PendingLeft,
        "new left replaces an incomplete generation");
    require(pair.commit(right) == CameraPairResult::Rejected, "old right cannot complete new left");
    auto sync_left = left, sync_right = right;
    sync_left.cadence = sync_right.cadence = CameraRenderCadence::SameSimulation;
    sync_right.engine_frame = sync_left.engine_frame; sync_right.pose = sync_left.pose;
    pair.reset();
    require(pair.commit(sync_left) == CameraPairResult::PendingLeft && pair.commit(sync_right) == CameraPairResult::Complete,
        "same-simulation pair explicitly distinguished from AFR");
    auto shared_left=sync_left,shared_right=sync_right;
    shared_right.acquire_sequence=shared_left.acquire_sequence;
    shared_right.image=shared_left.image;shared_right.image_index=shared_left.image_index;
    shared_right.submit_sequence=shared_left.submit_sequence;
    shared_left.image_generation=shared_right.image_generation=99;
    shared_left.output_version=1;shared_right.output_version=2;
    shared_left.output_execution=10;shared_right.output_execution=20;
    pair.reset();pair.commit(shared_left);
    require(pair.commit(shared_right)==CameraPairResult::Complete,
        "same-state captures can share one acquired image with distinct ordered final-image versions");
    for(unsigned invalid{};invalid<7;++invalid) {
        auto bad=shared_right;
        if(invalid==0)bad.image_generation=0;
        if(invalid==1)++bad.image_generation;
        if(invalid==2)bad.output_version=0;
        if(invalid==3)bad.output_execution=shared_left.output_execution;
        if(invalid==4)++bad.image;
        if(invalid==5)++bad.image_index;
        if(invalid==6)bad.cadence=CameraRenderCadence::AlternateSimulation;
        pair.reset();pair.commit(shared_left);
        require(pair.commit(bad)==CameraPairResult::Rejected,
            "shared acquisition is not a bypass for missing lineage, reordered output or AFR");
    }
    for (unsigned field = 0; field < 3; ++field) {
        auto forged = sync_right;
        if (field == 0) forged.pose.views[0].pose.position.x += 1;
        if (field == 1) forged.pose.relative_poses[1].position.z += 1;
        if (field == 2) forged.pose.views[1].fov.angleUp -= .01f;
        pair.reset(); pair.commit(sync_left);
        require(pair.commit(forged) == CameraPairResult::Rejected, "same sample ID cannot describe different pose/FOV content");
    }
    auto scheduled_left=left,scheduled_right=right;
    scheduled_left.pose.schedule=10;scheduled_right.pose.schedule=11;
    for (auto ticket:{uint64_t{0},uint64_t{9},uint64_t{10}}) {
        pair.reset();pair.commit(scheduled_left);
        auto bad=scheduled_right;bad.pose.schedule=ticket;
        require(pair.commit(bad)==CameraPairResult::Rejected,
            "AFR cannot mix cached/scheduled poses or reuse an earlier frame reservation");
        require(pair.commit(scheduled_right)==CameraPairResult::Complete,"valid successive reservations complete the pair");
    }
    pair.reset();pair.commit(left);
    require(pair.commit(scheduled_right)==CameraPairResult::Rejected,"cached left cannot pair with scheduled right");
    auto stock_left=scheduled_left,stock_right=scheduled_right;
    stock_left.stock_matrix_writer={9,17,1};stock_left.stock_world_draw={9,18,3};
    stock_right.stock_matrix_writer={9,20,1};stock_right.stock_world_draw={9,20,3};
    auto packed=stock_left;
    packed.stock_shared_pose=true;packed.image_generation=1;packed.output_execution=4;
    for(unsigned fault=0;fault<7;++fault) {
        auto invalid=packed;
        if(fault==0) invalid.eye=1;
        if(fault==1) invalid.stock_shared_pose=false;
        if(fault==2) invalid.stock_world_draw={};
        if(fault==3) invalid.stock_world_draw.queue++;
        if(fault==4) invalid.image_generation=0;
        if(fault==5) invalid.output_execution=0;
        if(fault==6) invalid.camera_cut++;
        pair.reset();
        require(!pair.retire_single_source(invalid),"packed source rejects incomplete or mismatched display evidence");
        require(pair.retire_single_source(packed),"one acquired image retires both regions without a second receipt");
        require(!pair.retire_single_source(packed),"cannot resubmit one packed display");
        auto next=packed;
        ++next.pair;
        require(!pair.retire_single_source(next),"later pair cannot reuse a previous acquisition");
        ++next.acquire_sequence;++next.engine_frame;
        require(pair.retire_single_source(next),"next packed source can follow immediately");
    }
    pair.reset();
    require(pair.commit(stock_left)==CameraPairResult::PendingLeft,"stock left retains a complete matrix witness");
    require(!pair.retire_single_source(packed),"packed retirement cannot displace a pending normal pair");
    require(pair.commit(scheduled_right)==CameraPairResult::Rejected,"stock left never pairs with a private right");
    auto missing_writer=stock_right;missing_writer.stock_matrix_writer={};
    require(pair.commit(missing_writer)==CameraPairResult::Rejected,"partial stock witness never pairs");
    auto unordered=stock_right;unordered.stock_world_draw.execution=1;
    require(pair.commit(unordered)==CameraPairResult::Rejected,"stock reader follows its writer");
    require(pair.commit(stock_right)==CameraPairResult::Complete,"two same-epoch stock eyes can pair");
    auto pipelined_right=stock_right;
    ++pipelined_right.engine_frame;
    ++pipelined_right.acquire_sequence;
    for(unsigned failure=0;failure<5;++failure) {
        pair.reset();pair.commit(stock_left);
        auto bad=pipelined_right;
        if(failure==0) --bad.acquire_sequence;
        if(failure==1) { ++bad.engine_frame; ++bad.acquire_sequence; }
        if(failure==2) ++bad.pose.schedule;
        if(failure==3) bad.pose.display_time=stock_left.pose.display_time+maximum_projection_pair_age+1;
        if(failure==4) ++bad.camera_cut;
        require(pair.commit(bad)==CameraPairResult::Rejected,
            "stock pipeline gap requires matched acquisition, timing reservation, freshness and camera cut");
        require(pair.commit(pipelined_right)==CameraPairResult::Complete,
            "one intervening unowned Detroit frame may precede a separately rendered right eye");
    }
    pair.reset();
    auto front_left=left,front_right=right;
    front_left.camera_cut=front_right.camera_cut=7;
    require(pair.retire_before_cut(7) && pair.commit(front_left)==CameraPairResult::PendingLeft &&
        pair.commit(front_right)==CameraPairResult::Complete,"both images match the original camera selection");
    auto behind_left=front_left,behind_right=front_right;
    behind_left.camera_cut=behind_right.camera_cut=8;
    ++behind_left.pair;++behind_right.pair;
    behind_left.engine_frame+=2;behind_right.engine_frame+=2;
    behind_left.submit_sequence+=2;behind_right.submit_sequence+=2;
    behind_left.acquire_sequence+=2;behind_right.acquire_sequence+=2;
    require(pair.retire_before_cut(8) && !pair.complete() && !pair.retire_before_cut(7) &&
        pair.commit(front_right)==CameraPairResult::Rejected &&
        pair.commit(behind_right)==CameraPairResult::Rejected,"a cut retires the old presentation and cannot begin with a right eye");
    auto stale=behind_left;stale.acquire_sequence=front_right.acquire_sequence;
    require(pair.commit(stale)==CameraPairResult::Rejected && pair.commit(behind_left)==CameraPairResult::PendingLeft,
        "a cut does not make an old WSI acquisition reusable");
    require(pair.retire_before_cut(9) && pair.commit(behind_right)==CameraPairResult::Rejected && !pair.complete(),
        "a newer camera cut also retires a half-pair");
    std::cout << "Atomic render pose and exact eye/image identity tests passed\n";
}
