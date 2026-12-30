#include "engine/StockNativeEyeProbe.hpp"
#include "fixtures/NativeCullingInputFixture.hpp"

#include <cstdlib>
#include <iostream>

using namespace detroitvr;
using namespace detroitvr::testfixtures;
#define CHECK(x) do {if(!(x)){std::cerr<<"FAILED "<<__LINE__<<": " #x "\n";std::exit(1);}}while(0)

int main() {
    using Mode=StockNativeEyeProbe::Mode;
    CHECK(StockNativeEyeProbe::parse("off")==Mode::Off);
    CHECK(StockNativeEyeProbe::parse("yaw")==Mode::Yaw);
    CHECK(StockNativeEyeProbe::parse("control")==Mode::Control);
    auto input=native_culling_fixture().input;
    auto frame=input.source;frame.camera=0;frame.camera_lifetime=0;
    StockNativeEyeProbe baseline;
    CameraRenderPose center;
    CHECK(!baseline.begin(Mode::Off,frame,center));
    CHECK(baseline.begin(Mode::Control,frame,center));
    input.pose=std::make_shared<const CameraRenderPose>(center);
    auto control_view=StockNativeRenderView::yaw(input.renderer_sources[4],center);
    CHECK(control_view && control_view->authored==control_view->applied);
    CHECK(!baseline.claim(input).lease);
    CHECK(baseline.reserve_renderer(input.source,center,*control_view));
    CHECK(!baseline.reserve_renderer(input.source,center,*control_view));
    input.stock_render_view=control_view;
    const auto control=baseline.claim(input);
    CHECK(control.matches(input));
    CHECK(control.lease && !control.lease->matches(PrivateNativeEyeRequest::frame_key(frame),center,
        CameraRenderCadence::AlternateSimulation,0));
    CHECK(!baseline.claim(input).lease);
    auto stale=std::make_shared<const NativeCameraPreparation>();
    CHECK(baseline.uploaded({},&stale)==StockNativeEyeProbe::Upload::None && !baseline.take_upload_frame() && !stale);

    StockNativeEyeProbe probe;
    CameraRenderPose pose;
    CHECK(probe.begin(Mode::Yaw,frame,pose));
    CHECK(!probe.claim(input).lease); // A different pose, despite the same frame key.
    auto turned=StockNativeRenderView::yaw(input.renderer_sources[4],pose);
    CHECK(turned && turned->authored!=turned->applied);
    const auto center_before=glm::inverse(glm::make_mat4(turned->authored.data()))[3];
    const auto center_after=glm::inverse(glm::make_mat4(turned->applied.data()))[3];
    CHECK(glm::length(center_before-center_after)<0.0001f);
    auto translation=pose;
    translation.relative_poses[0].position.x=0.01f;
    CHECK(!StockNativeRenderView::yaw(input.renderer_sources[4],translation));
    auto tracked=pose;
    tracked.relative_poses[0].position={-.032f,.04f,.12f};
    tracked.relative_poses[1].position={.032f,.04f,.12f};
    const auto left=StockNativeRenderView::tracked(input.renderer_sources[4],tracked,0,1.f);
    const auto right=StockNativeRenderView::tracked(input.renderer_sources[4],tracked,1,1.f);
    CHECK(left && right && left->matches(tracked) && right->matches(tracked) && left->applied!=right->applied);
    const auto world=[](const auto& view) {return glm::inverse(glm::make_mat4(view.data()));};
    CHECK(std::abs(glm::length(glm::vec3(world(right->applied)[3]-world(left->applied)[3]))-.064f)<1e-5f);
    CHECK(glm::length(glm::vec3(world(left->applied)[3]-world(left->authored)[3]))>.1f);
    CHECK(!left->matches(pose) && !StockNativeRenderView::tracked(input.renderer_sources[4],tracked,2,1.f));
    auto right_input=input;
    right_input.pose=std::make_shared<const CameraRenderPose>(tracked);
    right_input.stock_render_view=right;
    NativeCameraCullingPlan stock_plan;
    const PrivateCameraMapping stock_mapping{{1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1},1.f,
        stereo::CameraProjectionPolicy::PreserveAuthored};
    CHECK(stock_plan.prepare(right_input,stock_mapping));
    {
        auto guarded=tracked;
        const float minimum=world(left->applied)[3].y+.022f;
        CHECK(!StockNativeRenderView::tracked(left->authored,guarded,0,1.f,{},{},{},minimum));
        guarded.calibration.guard=3;
        auto a=StockNativeRenderView::tracked(left->authored,guarded,0,1.f,{},{},{},minimum);
        auto b=StockNativeRenderView::tracked(right->authored,guarded,1,1.f,{},{},{},minimum);
        CHECK(a && b && a->comfort_origin && a->comfort_origin==b->comfort_origin && a->matches(guarded));
        CHECK(a->floor_lift==b->floor_lift && std::abs(a->floor_lift-.022f)<.0001f);
        CHECK(std::abs(world(a->applied)[3].y-minimum)<.0001f);
        CHECK(std::abs(glm::length(glm::vec3(world(a->applied)[3]-world(b->applied)[3]))-.064f)<.0001f);
        auto sample=right_input;
        sample.stock_render_view=a;
        sample.pose=std::make_shared<const CameraRenderPose>(guarded);
        NativeCameraCullingPlan plan;
        CHECK(plan.prepare(sample,stock_mapping));
        CHECK(plan.family()->eyes[0].view==a->applied && plan.family()->eyes[1].view==b->applied);
        a->minimum_y.reset();
        CHECK(!a->matches(guarded));
    }
    auto bumped=input.renderer_sources[4];
    bumped[12]+=.08f;
    const auto locked=StockNativeRenderView::tracked(bumped,tracked,1,1.f,left->authored);
    CHECK(locked && locked->matches(tracked) && locked->authored==bumped && locked->applied==right->applied);
    CHECK(!StockNativeRenderView::tracked(bumped,tracked,0,1.f,left->authored));
    right_input.stock_render_view=locked;
    CHECK(!stock_plan.prepare(right_input,stock_mapping)); // Wrong native source for rollback.
    right_input.renderer_sources[4]=bumped;
    CHECK(stock_plan.prepare(right_input,stock_mapping));
    CHECK(stock_plan.family()->authored.view==left->authored);
    {
        auto comfort=tracked;
        comfort.calibration.damping=3;
        auto prior=left->authored;
        prior[12]+=.01f;
        auto l=StockNativeRenderView::tracked(left->authored,comfort,0,1.f,{},{},prior);
        auto r=StockNativeRenderView::tracked(bumped,comfort,1,1.f,left->authored,{},prior);
        CHECK(l && r && l->matches(comfort) && r->matches(comfort) && l->comfort_origin==r->comfort_origin);
        CHECK(l->comfort_origin && *l->comfort_origin!=left->authored);
        CHECK(std::abs(glm::length(glm::vec3(world(r->applied)[3]-world(l->applied)[3]))-.064f)<1e-5f);
        auto checked=right_input;
        checked.pose=std::make_shared<const CameraRenderPose>(comfort);
        checked.stock_render_view=r;
        NativeCameraCullingPlan adjusted;
        CHECK(adjusted.prepare(checked,stock_mapping));
        CHECK(adjusted.family()->authored.view==*r->comfort_origin);
        prior[12]+=2.f;
        CHECK(!StockNativeRenderView::tracked(left->authored,comfort,0,1.f,{},{},prior));
        comfort.calibration.horizon=1;
        const auto tilt=glm::rotate(glm::mat4(1.f),.10f,glm::vec3{0,0,1});
        const auto level=StockNativeRenderView::steady_rig(tilt,comfort.calibration,1.f,{});
        CHECK(std::abs(level[1][0])<1e-5f);
        const auto bank=glm::rotate(glm::mat4(1.f),.25f,glm::vec3{0,0,1});
        CHECK(std::abs(StockNativeRenderView::steady_rig(bank,comfort.calibration,1.f,{})[1][0])>.15f);
        comfort.calibration.horizon=3;
        CHECK(std::abs(StockNativeRenderView::steady_rig(bank,comfort.calibration,1.f,{})[1][0])<1.e-5f);
        const auto overhead=glm::rotate(glm::mat4(1.f),1.5f,glm::vec3{1,0,0});
        CHECK(StockNativeRenderView::steady_rig(overhead,comfort.calibration,1.f,{})==overhead);
        comfort.calibration.horizon=0;
        comfort.calibration.cinema=3;
        CHECK(StockNativeRenderView::steady_rig(overhead,comfort.calibration,1.f,{})==overhead);
        const auto pitched=tilt*glm::rotate(glm::mat4(1.f),.19f,glm::vec3{1,0,0});
        const auto flat=StockNativeRenderView::steady_rig(pitched,comfort.calibration,1.f,{});
        CHECK(std::abs(flat[1].x)<1e-5f && std::abs(flat[1].z)<1e-5f);
        const auto pan=glm::rotate(glm::mat4(1.f),.060f,glm::vec3{0,1,0});
        const auto old=matrix(glm::mat4{1.f});
        auto smooth=StockNativeRenderView::steady_rig(pan,comfort.calibration,1.f,old);
        CHECK(smooth[2].x>.03f && smooth[2].x<.05f);
        const auto changed=matrix(glm::rotate(glm::mat4(1.f),1.8f,glm::vec3{0,1,0}));
        CHECK(!StockNativeRenderView::tracked(changed,comfort,0,1.f,{},{},old));
        comfort.calibration.pitch=5;
        const auto trimmed=StockNativeRenderView::steady_rig(pitched,comfort.calibration,1.f,{});
        CHECK(std::abs(trimmed[1].z+std::sin(glm::radians(10.f)))<1e-5f);
        const auto eyes=comfort.relative_poses;
        l=StockNativeRenderView::tracked(left->authored,comfort,0,1.f);
        r=StockNativeRenderView::tracked(bumped,comfort,1,1.f,left->authored);
        CHECK(l && r && l->comfort_origin && l->comfort_origin==r->comfort_origin);
        CHECK(std::abs(glm::length(glm::vec3(world(r->applied)[3]-world(l->applied)[3]))-.064f)<1e-5f);
        CHECK(std::memcmp(eyes.data(),comfort.relative_poses.data(),sizeof(eyes))==0);
        checked.pose=std::make_shared<const CameraRenderPose>(comfort);
        checked.stock_render_view=r;
        NativeCameraCullingPlan cinema;
        CHECK(cinema.prepare(checked,stock_mapping) && cinema.family()->authored.view==*r->comfort_origin);
    }
    // A three-metre orbit can move over half a metre per game tick.
    // The renderer must still use exactly one centre for both eyes.
    const auto orbit=[](float degrees,float radius=3.f) {
        return matrix(glm::translate(glm::mat4(1.f),glm::vec3{0,0,-radius})*
            glm::rotate(glm::mat4(1.f),glm::radians(degrees),glm::vec3{0,1,0}));
    };
    const auto prior=orbit(0),start=orbit(10),end=orbit(21);
    using View=StockNativeRenderView;
    CHECK(!View::tracked(end,tracked,1,1.f,start));
    const auto arc=View::tracked(end,tracked,1,1.f,start,prior);
    const auto fixed=View::tracked(start,tracked,1,1.f);
    CHECK(arc && fixed && arc->matches(tracked) && arc->authored==end && arc->applied==fixed->applied);
    auto altered=*arc;
    altered.motion_reference=end;
    CHECK(!altered.matches(tracked));
    CHECK(!View::tracked(end,tracked,0,1.f,start,prior));
    CHECK(!View::tracked(end,tracked,1,1.f,{},prior));
    CHECK(!View::tracked(orbit(0),tracked,1,1.f,start,prior)); // reversal
    CHECK(!View::tracked(orbit(36),tracked,1,1.f,start,prior)); // rotation limit
    CHECK(!View::tracked(orbit(20,4),tracked,1,1.f,start,prior)); // pivot jump
    CHECK(!View::tracked(orbit(20,10),tracked,1,1.f,orbit(10,10),orbit(0,10)));
    CHECK(!View::tracked(end,tracked,1,1.f,start,orbit(-140)));
    CHECK(View::tracked(orbit(21,300),tracked,1,100.f,orbit(10,300),orbit(0,300)));
    // Exercise a sustained sweep (38 over-threshold steps), not just
    // the first two frames. The older sample must never move either eye.
    auto first=orbit(-5),second=orbit(0);
    float degrees=0;
    for(int i=0;i<38;++i) {
        degrees+=i%2 ? 11.f : 8.f;
        const auto current=orbit(degrees);
        CHECK(View::step(second,current,1.f)==View::Step::Translation);
        CHECK(View::step(second,current,1.f,first)==View::Step::Travel);
        if(i%2) {
            const auto l=View::tracked(second,tracked,0,1.f);
            const auto r=View::tracked(current,tracked,1,1.f,second,first);
            CHECK(l && r && l->matches(tracked) && r->matches(tracked));
            CHECK(std::abs(glm::length(glm::vec3(world(r->applied)[3]-world(l->applied)[3]))-.064f)<1e-5f);
        }
        first=second;second=current;
    }
    CHECK(View::step(second,first,1.f,first)==View::Step::Translation);
    auto straight=prior;
    straight[12]=.5f;
    auto farther=straight;
    farther[12]=1.f;
    CHECK(View::tracked(farther,tracked,1,1.f,straight,prior));
    CHECK(!View::tracked(farther,tracked,1,1.f,straight,farther));
    farther[12]=1.3f;
    CHECK(!View::tracked(farther,tracked,1,1.f,straight,prior));
    bumped[12]+=2.f;
    CHECK(!StockNativeRenderView::tracked(bumped,tracked,1,1.f,left->authored));
    const auto reverse=glm::rotate(glm::mat4(1.f),3.14159f,glm::vec3(0,1,0))*glm::make_mat4(left->authored.data());
    std::memcpy(bumped.data(),glm::value_ptr(reverse),sizeof(bumped));
    CHECK(!StockNativeRenderView::tracked(bumped,tracked,1,1.f,left->authored));
    CHECK(glm::length(glm::vec4(glm::make_mat4(stock_plan.family()->eyes[1].view.data())[3]-
        glm::make_mat4(right->applied.data())[3]))<0.0001f);
    CHECK(!probe.reserve_renderer(input.source,pose,*control_view));
    CHECK(probe.reserve_renderer(input.source,pose,*turned));
    CHECK(!probe.claim(input).lease);
    input.pose=std::make_shared<const CameraRenderPose>(pose);
    CHECK(!probe.claim(input).lease); // Same pose, but no matching render publication.
    input.stock_render_view=turned;
    ++input.source.frame_scope;
    CHECK(!probe.claim(input).lease);
    --input.source.frame_scope;
    input.history_reset_before=1;
    CHECK(!probe.claim(input).lease);
    input.history_reset_before=0;
    const auto requested=probe.claim(input);
    CHECK(requested.matches(input));
    CHECK(requested.plan->family()->eyes[0].view==turned->applied);
    CHECK(requested.plan->family()->eyes[0].view!=control.plan->family()->eyes[0].view);
    CHECK(requested.plan->family()->eyes[0].projection==control.plan->family()->eyes[0].projection);
    CHECK(!probe.finish(frame,center));
    CHECK(requested.lease->current());
    CHECK(probe.finish(frame,pose));
    CHECK(!requested.lease->current() && !requested.matches(input));
    ++frame.frame_scope;
    CHECK(!probe.begin(Mode::Yaw,frame,pose)); // One actual native-write attempt per process.
    CHECK(!probe.take_upload_frame());
    CHECK(baseline.finish(input.source,center));
}
