#include "runtime/StockMonoUi.hpp"
#include "runtime/StockHudFraming.hpp"
#include <cstdio>
#include <cstdlib>
#include <limits>

using namespace detroitvr;
#define CHECK(x) do { if(!(x)) {std::fprintf(stderr,"line %d: %s\n",__LINE__,#x);std::abort();} } while(0)

static XrQuaternionf as_xr(glm::quat q) { return {q.x,q.y,q.z,q.w}; }

static CameraRenderPose sample(float cant=0,float heading=.32f) {
    std::array<XrView,2> views{{{XR_TYPE_VIEW},{XR_TYPE_VIEW}}};
    const auto yaw=glm::angleAxis(heading,glm::vec3{0,1,0});
    for(unsigned i=0;i<2;++i) {
        float side=i ? 1.f : -1.f;
        const auto p=yaw*glm::vec3{.032f*side,0,0};
        views[i].pose={as_xr(yaw*glm::angleAxis(-side*cant,glm::normalize(glm::vec3{.2f,1,.1f}))),
                       {.25f+p.x,1.6f,p.z}};
        views[i].fov={i ? -.70f : -.88f,i ? .87f : .71f,.80f,-.85f};
    }
    auto& q=views[1].pose.orientation;
    q={-q.x,-q.y,-q.z,-q.w};
    CameraRenderPose p{};
    CHECK(make_camera_render_pose(12,34,56,1234,XR_VIEW_STATE_ORIENTATION_VALID_BIT|
        XR_VIEW_STATE_POSITION_VALID_BIT,views,{{0,0,0,1},{0,1.6f,0}},p));
    p.schedule=321;
    return p;
}

static void optical(float cant) {
    auto pose=sample(cant);
    const auto before=pose;
    auto mono=StockMonoProjection::prepare(pose);
    CHECK(mono && mono->matches(pose.views[0].fov) && mono->matches(pose.views[1].fov));
    CHECK(pose.schedule==before.schedule && !same_camera_render_pose(pose,before));
    CHECK(std::abs(pose.relative_poses[0].position.x-.25f)<1.e-6f);
    CHECK(std::abs(pose.relative_poses[1].position.y)<1.e-6f);
    CHECK(pose.views[0].pose.position.x==pose.views[1].pose.position.x);
    CHECK(pose.views[0].pose.orientation.y==pose.views[1].pose.orientation.y);
    CHECK(pose.mono_hud_fit>0 && pose.mono_hud_fit<=1);
    const auto lens=stock_hud_lens(pose,1,0);
    CHECK(lens.pair && lens.ipd==0 && lens.fit<=pose.mono_hud_fit);
    const VkRect2D area{{0,0},{1920,1080}};
    const VkViewport viewport{0,0,1920,1080,0,1};
    for(auto kind:{StockHudKind::Strip,StockHudKind::Screen}) {
        auto d=stock_hud_draw(lens,kind,area,viewport,area);
        CHECK(d && d->adjusted.width<1920 && d->adjusted.height<1080);
    }
    for(unsigned i=0;i<2;++i) {
        XrRect2Di r{}; XrFovf f{};
        CHECK(mono->crop(i,{1903,1041},r,f));
        CHECK(r.offset.x>=0 && r.offset.x+r.extent.width<=1903);
        CHECK(r.offset.y>=0 && r.offset.y+r.extent.height<=1041);
        CHECK(r.extent.width>0 && r.extent.height>0);
        const auto& v=before.views[i];
        const auto transform=glm::conjugate(StockMonoProjection::rotation(pose.views[i].pose))*
            StockMonoProjection::rotation(v.pose);
        for(float x:{v.fov.angleLeft,v.fov.angleRight}) for(float y:{v.fov.angleUp,v.fov.angleDown}) {
            auto ray=transform*glm::vec3{std::tan(x),std::tan(y),-1};
            CHECK(-ray.x/ray.z>=std::tan(f.angleLeft)-1.e-5f && -ray.x/ray.z<=std::tan(f.angleRight)+1.e-5f);
            CHECK(-ray.y/ray.z>=std::tan(f.angleDown)-1.e-5f && -ray.y/ray.z<=std::tan(f.angleUp)+1.e-5f);
        }
        const float axis=r.offset.x+r.extent.width*(-std::tan(f.angleLeft)/(std::tan(f.angleRight)-std::tan(f.angleLeft)));
        CHECK(std::abs(axis-951.5f)<.002f);
        CHECK(!mono->crop(2,{1903,1041},r,f) && !mono->crop(0,{0,1},r,f));
    }
}

int main() {
    optical(0);
    optical(.0035f);
    optical(.09f);
    // Turning a fixed headset must not reset the exact-FOV history key.
    for(const float cant:{0.f,.0035f,.09f}) {
        auto pose=sample(cant);
        auto first=StockMonoProjection::prepare(pose);
        CHECK(first);
        for(int j=-50;j<=50;++j) {
            auto turn=sample(cant,j*.062f);
            auto next=StockMonoProjection::prepare(turn);
            CHECK(next && first->matches(next->rendered));
        }
    }
    for(auto window:{StockHudWindow::Fitted,StockHudWindow::Wide}) {
        auto p=sample(.0035f);
        CHECK(fit_stock_dialogue(p,window));
        CHECK(StockMonoProjection::prepare(p));
        StockCameraTuning tuning{};
        tuning.height=2;
        CHECK(calibrate_stock_pair(p,tuning));
        CHECK(p.relative_poses[0].position.y==p.relative_poses[1].position.y);
    }
    auto failed=sample(1.f);
    auto original=failed;
    CHECK(!StockMonoProjection::prepare(failed) && same_camera_render_pose(failed,original));
    failed.views[0].fov.angleUp=std::numeric_limits<float>::quiet_NaN();
    CHECK(!StockMonoProjection::prepare(failed));
    const auto local=reinterpret_cast<XrSpace>(1),view=reinterpret_cast<XrSpace>(2);
    const auto views=sample(.004f).views;
    XrCompositionLayerQuad q{XR_TYPE_COMPOSITION_LAYER_QUAD};
    q.eyeVisibility=XR_EYE_VISIBILITY_BOTH;
    q.space=view;
    q.subImage.swapchain=reinterpret_cast<XrSwapchain>(3);
    q.subImage.imageRect={{6,8},{560,280}};
    q.size={1.2f,.6f};
    q.pose={{0,0,0,1},{0,.2f,-1.5f}};
    StockMonoUi ui;
    for(auto flags:{XrCompositionLayerFlags{0},XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
          XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT|XR_COMPOSITION_LAYER_UNPREMULTIPLIED_ALPHA_BIT}) {
        q.layerFlags=flags;
        CHECK(ui.project(q,views,local,view,640,360));
        CHECK(ui.layer.layerFlags==flags && ui.layer.viewCount==2 && ui.layer.views==ui.views.data());
        for(unsigned i=0;i<2;++i) {
            const auto& v=ui.views[i];
            CHECK(v.subImage.swapchain==q.subImage.swapchain && v.subImage.imageRect.offset.x==6);
            CHECK(std::abs(v.pose.position.x+(i ? -.032f : .032f))<.00001f);
            CHECK(std::abs(v.pose.position.x+1.5f*std::tan(v.fov.angleRight)-.6f)<.00001f);
            CHECK(std::abs(v.pose.position.y+1.5f*std::tan(v.fov.angleUp)-.5f)<.00001f);
        }
    }
    q.space=local;
    q.pose.position={.25f,1.6f,-2};
    CHECK(ui.project(q,views,local,view,640,360));
    CHECK(ui.views[0].pose.position.y==views[0].pose.position.y);
    CHECK(!ui.project(q,views,local,view,500,360));
    q.eyeVisibility=XR_EYE_VISIBILITY_RIGHT;
    CHECK(!ui.project(q,views,local,view,640,360));
    q.eyeVisibility=XR_EYE_VISIBILITY_BOTH;
    q.pose.position.z=.5f;
    CHECK(!ui.project(q,views,local,view,640,360));
    CHECK(StockMonoUi::rejected(XR_ERROR_LAYER_INVALID) && !StockMonoUi::rejected(XR_ERROR_SESSION_LOST));
    std::puts("Tracked Mono: centered pose, calibrated ray coverage, HUD, panel projection and fallback passed");
}
