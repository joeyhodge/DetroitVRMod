#include "runtime/StockXrActions.hpp"
#include "runtime/StockPreferencesFile.hpp"
#include "runtime/StockPresentation.hpp"
#include <cstdlib>
#include <iostream>
#include <limits>
#include <map>
#include <string>
#include <vector>

namespace {
using namespace detroitvr;
using namespace detroitvr::motion;
using C=LiveControls;
#define CHECK(x) do { if(!(x)) {std::cerr<<"Line "<<__LINE__<<": "<<#x<<"\n";std::exit(1);} } while(false)

XrPosef identity() {return {{0,0,0,1},{}};}
Frame frame() {
    Frame f{};
    f.head_valid=true;
    f.head=identity();
    for(auto& h:f.hands) {
        h.held=h.aimed=true;
        h.grip=h.aim=identity();
    }
    return f;
}

Surface panel() {
    Surface s;
    s.page=C::Page::Quick;
    s.pose=identity();
    s.pose.position.z=-1.5f;
    s.size={1.2f,.9f};
    s.panel=s.menu={{42,30},{768,576}};
    return s;
}

void pointers() {
    auto s=panel();
    auto f=frame();
    auto& hand=f.hands[1];
    // Row 4: panel size. Right-hand ray in actual cropped layer.
    auto p=s.intersect(f,1);
    CHECK(p.row==4 && p.side==0 && p.page==0);
    hand.aim.position.x=.40f;
    CHECK(s.intersect(f,1).side==1 && s.intersect(f,0).side==0);
    hand.aim.position.x=-.40f;
    CHECK(s.intersect(f,1).side==-1);
    auto q=glm::angleAxis(.6f,glm::vec3{0,1,0});
    const auto rotate=[&](XrPosef& pose) {
        auto p=q*position(pose);
        pose={{q.x,q.y,q.z,q.w},{p.x,p.y,p.z}};
    };
    rotate(hand.aim);rotate(s.pose);
    CHECK(s.intersect(f,1).side==-1 && s.intersect(f,1).row==4);
    s.view_locked=true;
    s.pose=panel().pose;
    rotate(f.head);
    CHECK(s.intersect(f,1).side==-1);
    f.head_valid=false;
    CHECK(s.intersect(f,1).row<0);
    f=frame();
    s=panel();
    s.panel={{0,0},{1920,1080}}; s.menu={{576,252},{768,576}};
    CHECK(s.intersect(f,0).row==4);
    f.hands[0].aim.position.x=.28f;
    CHECK(s.intersect(f,0).row<0);
    f.hands[0].aim.position.x=0;
    f.hands[0].aim.position.z=-2;
    CHECK(s.intersect(f,0).row<0);
    f.hands[1].aim.orientation={0,1,0,0};
    CHECK(s.intersect(f,1).row<0);
    f=frame();
    ++f.epoch;
    CHECK(s.intersect(f,0).row<0);
    CHECK(C::target(C::Page::Headset,.5f,.72f).row<0);
    CHECK(C::target(C::Page::Quick,.5f,122.f/576).row<0);
    CHECK(C::target(C::Page::Quick,std::numeric_limits<float>::quiet_NaN(),.3f).row<0);

    C menu;
    menu.configure({},true);menu.enable_render_page(false,true);
    C::Input in{true};
    menu.poll(in,true);
    in.keys=C::Menu;
    CHECK(menu.poll(in,true).menu_open);
    in.keys=0;in.pointer={0,4,1};
    const auto before=menu.poll(in,true);
    CHECK(before.row==C::Row::Size);
    in.keys=C::PointClick;
    auto after=menu.poll(in,true);
    CHECK(after.layout.width>before.layout.width && after.save_requested);
    CHECK(!menu.poll(in,true).save_requested);
    in.keys=0;
    menu.poll(in,true);
    in.keys=C::PointClick;
    in.pointer={0,0,-1};
    CHECK(menu.poll(in,true).page==C::Page::Advanced);
    in.keys=0;
    menu.poll(in,true);
    in.keys=C::PointClick;
    CHECK(menu.poll(in,true).page==C::Page::Advanced); // late ray from previous page
    in.pointer={int8_t(C::Page::Advanced),0,-1};
    in.keys=0;menu.poll(in,true);in.keys=C::PointClick;
    CHECK(menu.poll(in,true).page==C::Page::Documents);
    in.pointer={int8_t(C::Page::Documents),0,-1};
    in.keys=0;menu.poll(in,true);in.keys=C::PointClick;
    CHECK(menu.poll(in,true).page==C::Page::Choices);
    in.pointer={int8_t(C::Page::Choices),1,1};
    in.keys=0;menu.poll(in,true);
    in.keys=C::PointClick;
    CHECK(menu.poll(in,true).motion.face[0]==StockMotionOptions::Two);
    in.pointer={int8_t(C::Page::Choices),0,-1};
    in.keys=0;menu.poll(in,true);
    in.keys=C::PointClick;
    CHECK(menu.poll(in,true).page==C::Page::Bindings);
    in.pointer={int8_t(C::Page::Bindings),1,1};
    in.keys=0;
    menu.poll(in,true);
    in.keys=C::PointClick;
    CHECK(menu.poll(in,true).motion.bindings[0]==StockMotionOptions::Focus);
}

void reticles() {
    const auto s=panel();
    const auto hit=s.project(frame(),1);
    const auto dot=Reticle::at(hit,s.panel,false);
    CHECK(hit.u==.5f && hit.v==.5f && dot.x==426 && dot.y==318);
    CHECK(!Reticle::at({},s.panel,false).radius);
    auto off=frame();
    off.hands[1].aim.position.y=.6f;
    CHECK(!s.project(off,1).valid());
    RayFilter filter;
    CHECK(filter.sample(hit,1,.75f)==hit);
    CHECK(filter.sample({.501f,.5f},16'000'000,.75f)==hit);
    const auto fine=filter.sample({.525f,.5f},32'000'000,.75f);
    CHECK(fine.u>.5f && fine.u<.525f);
    CHECK(!filter.sample({},48'000'000,.75f).valid());
    CHECK(filter.sample(hit,64'000'000,.75f)==hit);
    for(bool bgra:{false,true}) for(bool down:{false,true}) {
        std::vector<uint8_t> pixels(4*32*24+8,111);
        const auto buffer=std::span{pixels}.subspan(4,4*32*24);
        auto d=Reticle::at({0,0},{{},{32,24}},down);
        d.paint(buffer,32,24,bgra);
        CHECK(buffer[0]==255 && buffer[3]==255);
        CHECK(buffer[4*6+(bgra?2:0)]==(down?255:40));
        CHECK(buffer[4*6+(bgra?0:2)]==(down?35:255));
        CHECK(buffer[4*31]==111 && buffer[4*23*32]==111);
        d=Reticle::at({.999f,.999f},{{},{32,24}},down);
        d.paint(buffer,32,24,bgra);
        CHECK(buffer.back()==255 && pixels.front()==111 && pixels.back()==111);
        d.x=d.y=12;
        d.paint(buffer,31,24,bgra);
        CHECK(buffer[4*(32*12+12)]==111);
    }
}

void experience() {
    StockPreferences p;
    p.shortcuts.tap=StickAction::Document;
    p.motion.snap=2;p.motion.relative=1;
    p.experience={12,7,-6,1,3,4,2,1};
    auto serialized=preferences::encode(p);
    CHECK(serialized.starts_with("DetroitVR-13 ") && preferences::decode(serialized)==p);
    auto bad=serialized;bad.replace(bad.find("experience 12"),13,"experience 13");
    CHECK(!preferences::decode(bad));
    CHECK(!preferences::decode(serialized+"extra"));
    C menu;menu.configure({},true);menu.restore(p);menu.enable_render_page(true,true);
    C::Input in{};in.foreground=true;
    menu.poll(in,true);
    CHECK(menu.poll(in,true,C::Dialogue).document);
    auto key=[&](uint32_t k) {
        in.keys=0;menu.poll(in,true);in.keys=k;return menu.poll(in,true);
    };
    CHECK(key(C::ZoomOut).experience.zoom==11);
    const auto screen=key(C::Theater);
    CHECK(screen.theater && !screen.document);
    CHECK(key(C::CinemaToggle).manual_comfort);
    CHECK(key(C::Document).document);
    in.foreground=false;
    CHECK(!menu.poll(in,true).document);
    in.foreground=true;in.keys=0;menu.poll(in,true);
    in.alt=true;in.keys=C::Document;
    CHECK(!menu.poll(in,true).document);

    StockComfort comfort;
    StockCameraTuning untouched{};untouched.height=3;
    comfort.cut(50);comfort.cut(100);
    CHECK(comfort.apply(untouched,3,120,false)==untouched);
    comfort.cut(1100);
    auto c=comfort.apply(untouched,3,1300,false);
    CHECK(c.cinema==2 && c.guard==3 && c.height==3 && c.valid());
    CHECK(comfort.apply(untouched,3,1300,true)==untouched);
    CHECK(comfort.apply(untouched,3,6100,false)==c); // No mid-shot change in pitch.
    comfort.cut(6500);
    CHECK(comfort.apply(untouched,3,6510,false)==untouched);
    CHECK(comfort.apply(untouched,1,6900,false).cinema==1);
    comfort.reset();
    CHECK(comfort.apply(untouched,3,1500,false)==untouched);

    StockScreenAnchor anchor;
    StockScreen opt{1,4,12,0,0,-10,10};
    std::array<XrCompositionLayerProjectionView,2> views{};
    const auto local=reinterpret_cast<XrSpace>(1),view=reinterpret_cast<XrSpace>(2);
    for(int i=0;i<2;++i) {
        auto& e=views[i];e.pose=identity();
        e.fov={i ? -.70f:-.86f,i ? .86f:.70f,.75f,-.75f};
        e.subImage.swapchain=reinterpret_cast<XrSwapchain>(uintptr_t(i+3));
        e.subImage.imageRect={{17,34},{1280,1440}};
    }
    XrCompositionLayerProjection layer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    layer.views=views.data();layer.space=local;layer.viewCount=2;
    const XrCompositionLayerBaseHeader* layers[5]{};
    std::array<XrCompositionLayerQuad,4> quads{};
    auto show=[&](unsigned epoch,unsigned limit=2u) {
        uint32_t n=1;
        bool ok=anchor.compose(opt,layer,view,epoch,limit,quads,layers,n);
        CHECK(n==uint32_t(ok ? opt.mode : 1));
        return ok;
    };
    CHECK(show(1));
    auto& rect=quads[0].subImage.imageRect;
    CHECK(rect.offset.x==17 && rect.offset.y+rect.extent.height==1474);
    CHECK(quads[0].space==local && quads[0].eyeVisibility==XR_EYE_VISIBILITY_BOTH);
    for(auto& e:views) e.pose.position.x=1;
    CHECK(show(1) && quads[0].pose.position.x==0);
    CHECK(show(2) && quads[0].pose.position.x==1);
    opt.follow=1;
    CHECK(show(2) && quads[0].space==view && quads[0].pose.position.x==0);
    opt.mode=2;
    CHECK(!show(2,1) && show(2));
    CHECK(quads[0].eyeVisibility==XR_EYE_VISIBILITY_LEFT && quads[1].eyeVisibility==XR_EYE_VISIBILITY_RIGHT);
    CHECK(quads[0].subImage.swapchain!=quads[1].subImage.swapchain && quads[1].space==local);
    CHECK(quads[0].subImage.imageRect.offset.x>quads[1].subImage.imageRect.offset.x);
    views[1].subImage.swapchain={};
    CHECK(!show(2));

    Driver d;auto f=frame();
    auto step=[&] {f.time+=16'666'666;return d.sample(f,p.motion,true);};
    CHECK(!step().active());
    f.hands[1].stick.x=.9f;
    CHECK(step().x==96 && step().x==0);
    f.hands[1].stick.x=-.85f;CHECK(!step().x);
    f.hands[1].stick.x=0;step();f.hands[1].stick.x=-1;
    CHECK(step().x==-96);
    f.hands[0].aim.orientation={0,-.70710678f,0,.70710678f};
    f.hands[0].stick.y=1;
    CHECK(step().down==Right);
    f.hands[0].held=false;
    CHECK(!step().active());
    f.hands[0].held=true;
    CHECK(!step().active());
}

void play() {
    Driver d;
    auto f=frame();
    auto& l=f.hands[0];auto& r=f.hands[1];
    StockMotionOptions opt;
    auto tick=[&](bool focus=true) {
        f.time+=16'666'666;
        return d.sample(f,opt,focus);
    };
    l.stick.y=.8f;
    CHECK(!tick().active() && !tick().active());
    l.stick.y=0;tick();
    l.stick={-.5f,.8f}; r.stick={.6f,-.6f};
    auto c=tick();
    CHECK(c.down==(Left|Forward) && c.x>0 && c.y>0);
    CHECK(!tick(false).active() && !tick().active());
    l.stick={};r.stick={};tick();
    r.trigger=.9f;
    c=tick();
    CHECK(c.down==Primary && c.feedback==2 && !c.x);
    r.grip.position.x=.002f;
    CHECK(tick().x==0);
    r.grip.position.x=.03f;
    r.grip.position.y=.02f;
    c=tick();
    CHECK(c.x==96 && c.y==-64 && c.feedback==2);
    CHECK(!tick().feedback);
    r.grip.position.x=1.f;
    CHECK(!tick().active() && !tick().active());
    r.trigger=0; tick();
    r.squeeze=true;
    CHECK(tick().down==Secondary);
    r.aim.orientation={0,.05f,0,std::sqrt(.9975f)};
    c=tick();
    CHECK(c.down==Secondary && c.x<0 && c.feedback==2);
    r.aimed=false;
    CHECK(!tick().active());
    r.aimed=true;
    CHECK(!tick().active());
    r.squeeze=false;tick();
    l.squeeze=true;
    CHECK(tick().down==Focus);
    ++f.epoch;
    CHECK(!tick().active() && !tick().active());
    l.squeeze=false;
    opt.bindings[0]=StockMotionOptions::Space;
    opt.bindings[1]=StockMotionOptions::Disabled;
    opt.swap_sticks=1;opt.invert=1; tick();
    r.stick.x=.8f;
    l.stick.y=.75f;
    r.trigger=l.trigger=1;
    c=tick();
    CHECK(c.down==(Right|Space) && c.y>0 && c.feedback==1);
    f.time+=200'000'000;
    CHECK(!tick().active());
    f=frame();tick();
    l.trigger=.9f;
    CHECK(tick().down==Space);
    r.click=true;
    CHECK(!tick().active());
    r.click=false;
    CHECK(!tick().active());
    f=frame();tick();
    r.stick.y=std::numeric_limits<float>::infinity();
    CHECK(!tick().active());
    f=frame();tick();
    l.stick.x=1;
    f.head.orientation.w=0;
    CHECK(!tick().active());
}

void release_keys() {
    struct Sink {
        bool focus{true};
        uint32_t sent{},busy_keys{},failed{};
        int pixels{};
        bool busy(uint32_t k) {return k&busy_keys;}
        bool allowed(uint32_t) {return focus;}
        bool allow_point{};
        Point last{};
        bool point(Point p,bool pressing) {last=p;return allow_point && pressing;}
        bool move(int x,int) {pixels+=x;return true;}
        bool key(uint32_t k,bool down) {
            if(failed&k) return false;
            if(down) sent|=k;
            else {CHECK(sent&k);sent&=~k;}
            return true;
        }
    } sink;
    OutputState state;
    CHECK(GameWindow::vk(KeyQ)=='Q' && GameWindow::vk(Reverse)=='S' &&
          GameWindow::vk(Digit1)=='1' && GameWindow::vk(Digit2)=='2' &&
          GameWindow::vk(Digit3)=='3' && GameWindow::vk(Digit4)=='4');
    CHECK(state.apply({KeyQ|Reverse},sink) && sink.sent==(KeyQ|Reverse));
    CHECK(state.apply({Digit1|KeyE},sink) && sink.sent==(Digit1|KeyE));
    CHECK(state.apply({},sink) && !sink.sent && !state.owned);
    CHECK(state.apply({Forward|Primary,3,0},sink));
    CHECK(sink.sent==(Forward|Primary) && sink.pixels==3);
    sink.focus=false;
    CHECK(!state.apply({Forward|Primary,6,0},sink));
    CHECK(state.apply({},sink) && !sink.sent && sink.pixels==3);
    sink.focus=true;
    sink.busy_keys=Primary;
    CHECK(!state.apply({Reverse|Primary,6,0},sink));
    CHECK(sink.sent==Reverse && state.owned==Reverse);
    sink.failed=Reverse;
    CHECK(!state.apply({},sink) && state.owned==Reverse);
    sink.failed=0;
    CHECK(state.apply({},sink) && !state.owned);
    sink.busy_keys=0;
    Command click{Primary,0,0,0,{.3f,.7f}};
    CHECK(!state.apply(click,sink) && !sink.sent && !state.owned && sink.last==click.client);
    sink.allow_point=true;
    CHECK(state.apply(click,sink) && sink.sent==Primary);
    CHECK(state.apply({MenuBack},sink) && sink.sent==MenuBack);
    sink.focus=false;
    CHECK(!state.apply(click,sink) && !sink.sent);
}

void profiles() {
    StockPreferences p;
    p.motion={2,1,6,5,1,4,3,0,{4,3,1,0}};
    p.saved[2].camera.cinema=3;
    p.current.camera.pitch=-6;
    auto data=preferences::encode(p);
    CHECK(data.starts_with("DetroitVR-10 ") && preferences::decode(data)==p);
    auto pos=data.find("hands 2");
    CHECK(pos!=data.npos);
    auto bad=data;
    bad.replace(pos,7,"hands 257");
    CHECK(!preferences::decode(bad));
    bad=data;
    bad.replace(pos,7,"hands -1");
    CHECK(!preferences::decode(bad));
    CHECK(!preferences::decode(data+" 1"));
    auto keys=p;
    keys.motion.face[1]=StockMotionOptions::S;
    keys.motion.bindings[3]=StockMotionOptions::Choices;
    const auto saved=preferences::encode(keys);
    CHECK(saved.starts_with("DetroitVR-12 ") && preferences::decode(saved)==keys);
    auto invalid=saved;
    invalid.replace(saved.find("face ")+5,1,"1");
    CHECK(!preferences::decode(invalid));
    for(int pitch=-6;pitch<=6;++pitch) for(int mode=0;mode<4;++mode)
        for(int h=-10;h<=10;++h) for(int z=-10;z<=10;++z) {
            StockCameraTuning v{};
            v.pitch=int8_t(pitch);v.cinema=int8_t(mode);v.height=int8_t(h);v.forward=int8_t(z);
            StockCameraRequest request;request.set(v);
            CHECK(request.camera()==v);
        }
    C controls;controls.configure({},true);controls.restore(p);
    controls.poll({true},true);
    auto shot=controls.poll({true,false,false,C::CinemaToggle},true);
    CHECK(shot.camera.cinema==2 && shot.camera.pitch==-6 && shot.save_requested);
    controls.poll({true},true);
    CHECK(!controls.poll({true,false,false,C::CinemaToggle},true).camera.cinema);
}

// Exercise the real ABI and session owner with an inert OpenXR implementation.
// No loader, window, input device, OS events or real game are used here.
template<class T> T handle(uintptr_t n) {return reinterpret_cast<T>(n);}
struct Fake {
    static inline std::map<std::string,XrPath> names;
    static inline std::map<std::string,XrAction> actions;
    static inline unsigned profiles{},created{},destroyed{},located{},pulses{},stops{};
    static inline bool tracking=true,fail_space{};
    static inline XrPath current=1;
    static inline XrTime now{};
    static inline float trigger{},back{},amplitude{},offset{};
    static inline XrVector2f sticks[2]{};
    static inline unsigned grips{},clicks{},faces{},faceProfiles{};
    static inline unsigned aux{};
    static inline bool rightXY{},rejectAux{};
    static constexpr const char* choiceKeys[]{"choice_x","choice_y","choice_a","choice_b"};
    static constexpr const char* auxKeys[]{"action_q","action_e","context","action_space","exit_context"};
    static inline XrPath output{};
    static XrResult XRAPI_PTR get(XrInstance,const char* name,PFN_xrVoidFunction* out) {
        const std::string_view id{name};
        auto bind=[&](auto fn) { *out=reinterpret_cast<PFN_xrVoidFunction>(fn);return XR_SUCCESS;};
        if(id=="xrStringToPath") return bind(PFN_xrStringToPath{
            [](XrInstance,const char* key,XrPath* path) {
                *path=names.try_emplace(key,names.size()+1).first->second;return XR_SUCCESS;
            }});
        if(id=="xrCreateActionSet") return bind(PFN_xrCreateActionSet{
            [](XrInstance,const XrActionSetCreateInfo*,XrActionSet* set) {
                *set=handle<XrActionSet>(1);return XR_SUCCESS;
            }});
        if(id=="xrDestroyActionSet") return bind(PFN_xrDestroyActionSet{
            [](XrActionSet) {CHECK(destroyed==created);return XR_SUCCESS;}});
        if(id=="xrCreateAction") return bind(PFN_xrCreateAction{
            [](XrActionSet,const XrActionCreateInfo* ci,XrAction* action) {
                if(ci->actionType==XR_ACTION_TYPE_POSE_INPUT || ci->actionType==XR_ACTION_TYPE_VIBRATION_OUTPUT)
                    CHECK(ci->countSubactionPaths==2 && ci->subactionPaths[0]!=ci->subactionPaths[1]);
                *action=handle<XrAction>(10+actions.size());actions[ci->actionName]=*action;
                return XR_SUCCESS;
            }});
        if(id=="xrSuggestInteractionProfileBindings") return bind(PFN_xrSuggestInteractionProfileBindings{
            [](XrInstance,const XrInteractionProfileSuggestedBinding* info) {
                CHECK(info->countSuggestedBindings>=10 && info->countSuggestedBindings<=23);
                if(info->countSuggestedBindings>=18) {
                    auto is=[&](const char* profile){
                        auto i=names.find(profile);
                        return i!=names.end() && info->interactionProfile==i->second;
                    };
                    const auto index=is("/interaction_profiles/valve/index_controller");
                    const auto frame=is("/interaction_profiles/valve/frame_controller_valve");
                    auto b=info->suggestedBindings+14;
                    CHECK(b[0].action==actions.at("choice_x") && b[0].binding==names.at(frame ?
                        "/user/hand/right/input/x/click" : index ?
                        "/user/hand/left/input/a/click" : "/user/hand/left/input/x/click"));
                    CHECK(b[1].action==actions.at("choice_y") && b[1].binding==names.at(frame ?
                        "/user/hand/right/input/y/click" : index ?
                        "/user/hand/left/input/b/click" : "/user/hand/left/input/y/click"));
                    CHECK(b[2].action==actions.at("choice_a") && b[2].binding==names.at("/user/hand/right/input/a/click"));
                    CHECK(b[3].action==actions.at("choice_b") && b[3].binding==names.at("/user/hand/right/input/b/click"));
                    if(frame && info->countSuggestedBindings==23) {
                        constexpr const char* keys[]{"dpad_left","dpad_right","dpad_up","dpad_down","view"};
                        for(unsigned i=0;i<5;++i) {
                            CHECK(b[4+i].action==actions.at(auxKeys[i]));
                            CHECK(b[4+i].binding==names.at(std::string("/user/hand/left/input/")+keys[i]+"/click"));
                        }
                        if(rejectAux) return XR_ERROR_PATH_UNSUPPORTED;
                    } else CHECK(info->countSuggestedBindings==18 && (!frame || rejectAux));
                    ++faceProfiles;
                }
                unsigned poses{},pulse{};
                for(unsigned n=0;n<info->countSuggestedBindings;++n) {
                    auto b=info->suggestedBindings[n];
                    CHECK(b.action && b.binding);
                    if(b.action==actions.at("aim") || b.action==actions.at("grip")) ++poses;
                    if(b.action==actions.at("pulse")) ++pulse;
                }
                CHECK(poses==4 && pulse==2);
                ++profiles;
                return XR_SUCCESS;
            }});
        if(id=="xrAttachSessionActionSets") return bind(PFN_xrAttachSessionActionSets{
            [](XrSession,const XrSessionActionSetsAttachInfo* i) {CHECK(i->countActionSets==1);return XR_SUCCESS;}});
        if(id=="xrCreateActionSpace") return bind(PFN_xrCreateActionSpace{
            [](XrSession,const XrActionSpaceCreateInfo* i,XrSpace* out) {
                CHECK(i->subactionPath && i->poseInActionSpace.orientation.w==1);
                if(fail_space && created==2) return XR_ERROR_RUNTIME_FAILURE;
                *out=handle<XrSpace>(100+created++);return XR_SUCCESS;
            }});
        if(id=="xrDestroySpace") return bind(PFN_xrDestroySpace{
            [](XrSpace space) {CHECK(space!=XR_NULL_HANDLE);++destroyed;return XR_SUCCESS;}});
        if(id=="xrSyncActions") return bind(PFN_xrSyncActions{
            [](XrSession,const XrActionsSyncInfo*) {return XR_SUCCESS;}});
        if(id=="xrGetCurrentInteractionProfile") return bind(PFN_xrGetCurrentInteractionProfile{
            [](XrSession,XrPath path,XrInteractionProfileState* s) {
                CHECK(path && s->type==XR_TYPE_INTERACTION_PROFILE_STATE);
                s->interactionProfile=current;
                return XR_SUCCESS;
            }});
        if(id=="xrGetActionStateBoolean") return bind(PFN_xrGetActionStateBoolean{
            [](XrSession,const XrActionStateGetInfo* i,XrActionStateBoolean* b) {
                if(i->action==actions.at("menu")) b->currentState=bool(clicks&2);
                else if(i->action==actions.at("center")) b->currentState=bool(clicks&1);
                else if(i->action==actions.at("grasp"))
                    b->currentState=bool(grips&(i->subactionPath==names.at("/user/hand/right") ? 2 : 1));
                else {
                    for(unsigned n=0;n<4;++n) if(actions.at(choiceKeys[n])==i->action) {
                        if(i->subactionPath && i->subactionPath!=names.at(rightXY ? "/user/hand/right":"/user/hand/left"))
                            return XR_SUCCESS;
                        b->currentState=bool(faces&(1u<<n));
                    }
                    for(unsigned n=0;n<5;++n) if(actions.contains(auxKeys[n]) && actions.at(auxKeys[n])==i->action)
                        b->currentState=bool(aux&(1u<<n));
                }
                b->isActive=true;return XR_SUCCESS;
            }});
        if(id=="xrGetActionStateVector2f") return bind(PFN_xrGetActionStateVector2f{
            [](XrSession,const XrActionStateGetInfo* i,XrActionStateVector2f* v) {
                v->currentState=sticks[i->action==actions.at("navigate") ? 1 : 0];
                v->isActive=true;return XR_SUCCESS;
            }});
        if(id=="xrGetActionStateFloat") return bind(PFN_xrGetActionStateFloat{
            [](XrSession,const XrActionStateGetInfo* i,XrActionStateFloat* f) {
                f->isActive=true;
                if(i->action==actions.at("select")) f->currentState=trigger;
                else f->currentState=back;
                return XR_SUCCESS;
            }});
        if(id=="xrGetActionStatePose") return bind(PFN_xrGetActionStatePose{
            [](XrSession,const XrActionStateGetInfo* i,XrActionStatePose* p) {
                CHECK(i->subactionPath!=XR_NULL_PATH);p->isActive=true;return XR_SUCCESS;
            }});
        if(id=="xrLocateSpace") return bind(PFN_xrLocateSpace{
            [](XrSpace space,XrSpace local,XrTime time,XrSpaceLocation* v) {
                CHECK(space && local==handle<XrSpace>(22) && time==now);
                ++located;v->pose=identity();
                v->pose.position.x=offset;
                v->locationFlags=XR_SPACE_LOCATION_POSITION_VALID_BIT|XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
                if(tracking) v->locationFlags|=XR_SPACE_LOCATION_POSITION_TRACKED_BIT|XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT;
                return XR_SUCCESS;
            }});
        if(id=="xrApplyHapticFeedback") return bind(PFN_xrApplyHapticFeedback{
            [](XrSession,const XrHapticActionInfo* i,const XrHapticBaseHeader* b) {
                CHECK(b->type==XR_TYPE_HAPTIC_VIBRATION && i->action==actions.at("pulse"));
                auto* v=reinterpret_cast<const XrHapticVibration*>(b);
                CHECK(v->duration>0 && v->duration<=25'000'000);
                amplitude=v->amplitude;output=i->subactionPath;++pulses;return XR_SUCCESS;
            }});
        if(id=="xrStopHapticFeedback") return bind(PFN_xrStopHapticFeedback{
            [](XrSession,const XrHapticActionInfo*) {++stops;return XR_SUCCESS;}});
        return XR_ERROR_FUNCTION_UNSUPPORTED;
    }
};

void xr() {
    StockXrActions actions;
    auto instance=handle<XrInstance>(1);
    auto session=handle<XrSession>(2);
    CHECK(actions.setup(Fake::get,instance,session,false,true));
    CHECK(Fake::profiles==6 && Fake::created==4 && actions.mode()==1);
    C::Update u;
    u.menu_open=u.foreground=true;
    const auto sample=[&](bool focus=true) {
        Fake::now+=11'000'000;
        actions.configure(u,9);
        actions.presented(Content::World,Fake::now-11'000'000,panel(),9);
        actions.sample(session,focus,Fake::now,handle<XrSpace>(22));
        C::Input in{};actions.read(in);return in;
    };
    CHECK(!sample().keys && Fake::located==4);
    Fake::trigger=1;
    auto first=sample();
    CHECK(first.keys==C::PointClick && first.pointer.row==4 && first.controllers==1);
    CHECK(actions.reticle(C::Page::Quick,0,9).pressed && !actions.reticle(C::Page::Quick,0,10).radius);
    CHECK(!actions.reticle(C::Page::Quick,1,9).radius && !actions.reticle(C::Page::Camera,0,9).radius);
    CHECK(Fake::pulses==1 && Fake::amplitude>0 && Fake::amplitude<.5f &&
          Fake::output==Fake::names.at("/user/hand/right"));
    Fake::offset=1;
    CHECK(sample().keys==C::PointClick && sample().pointer==first.pointer);
    CHECK(!actions.reticle(C::Page::Quick,0,9).radius);
    Fake::trigger=0;
    CHECK(!sample().keys);
    Fake::trigger=1;
    CHECK(!sample().keys); // no Enter on a missed ray
    Fake::offset=0;
    CHECK(!sample().keys && Fake::pulses==1);
    CHECK(!sample(false).keys && Fake::stops==1);
    CHECK(!sample().keys); // held at focus return
    Fake::trigger=0;
    Fake::tracking=false;
    CHECK(sample().pointer.row<0);
    Fake::trigger=1;
    CHECK(!sample().keys);
    Fake::tracking=true;
    Fake::trigger=0;
    u.motion.haptics=0;
    sample();
    Fake::trigger=1;
    CHECK(sample().keys==C::PointClick && Fake::pulses==1);
    Fake::trigger=0;
    Fake::sticks[1].y=-1;
    CHECK(sample().keys==C::Down && !actions.reticle(C::Page::Quick,0,9).radius);
    Fake::sticks[1]={};sample();
    Fake::trigger=1;
    CHECK(sample().keys==C::Select);
    Fake::trigger=0;
    actions.detach(session);
    CHECK(Fake::destroyed==4 && !actions.mode());
    actions.release();
    Fake::created=Fake::destroyed=0;
    Fake::actions.clear();
    Fake::fail_space=true;
    CHECK(actions.setup(Fake::get,instance,session,true) && actions.mode()==1);
    actions.detach(session);
    actions.release();
    CHECK(Fake::destroyed==2);
}

struct Recorder {
    static inline Command command{};
    static inline bool focused=true;
    static inline bool accept=true;
    static HWND foreground(){return focused ? handle<HWND>(99) : nullptr;}
    bool post(Command value,HWND target) {
        CHECK(!value.active() || target==handle<HWND>(99));
        if(!accept) {command={};return false;}
        command=value;
        return true;
    }
    bool start(){return true;}
    void stop(){command={};}
};

void reconnect() {
    Fake::actions.clear();
    Fake::created=Fake::destroyed=0;
    Fake::fail_space=true;
    Fake::trigger=Fake::offset=0;
    auto session=handle<XrSession>(2);
    SessionActions<Recorder> actions;
    CHECK(actions.setup(Fake::get,handle<XrInstance>(1),session,true,true));
    CHECK(actions.mode()==1 && Fake::destroyed==2);
    C::Update u;
    u.menu_open=u.foreground=true;
    const auto tick=[&](int ms=12) {
        Fake::now+=ms*1'000'000LL;
        actions.configure(u,9);
        actions.presented(Content::World,Fake::now-11'000'000,panel(),9);
        actions.sample(session,true,Fake::now,handle<XrSpace>(22));
        C::Input in{};actions.read(in);return in;
    };
    CHECK(tick().tracking==4);
    Fake::fail_space=false;
    CHECK(tick().controllers==1 && tick(2010).controllers==2);
    CHECK(tick().tracking==3);
    Fake::trigger=1;
    CHECK(tick().keys==C::PointClick);
    actions.profile_changed(session);
    CHECK(!tick().keys && !tick().keys && !Recorder::command.active());
    Fake::trigger=0;tick();
    Fake::trigger=1;
    CHECK(tick().keys==C::PointClick);
    Fake::current=2; // profile change without a notification
    CHECK(!tick(1010).keys && !tick().keys);
    Fake::trigger=0;Fake::tracking=false;
    for(int i=0;i<60;i++) tick(110);
    auto activity=actions.take_activity();
    CHECK(activity.profile_changes==2 && activity.repairs==3 && activity.repair_failures==1);
    CHECK(activity.bound==3 && activity.poses==3);
    Fake::tracking=true;
    CHECK(tick().tracking==3 && actions.take_activity().recoveries==2);
    actions.detach(session);actions.release();
    CHECK(Fake::destroyed==Fake::created);
}

void panel_session() {
    Fake::actions.clear();
    Fake::faceProfiles=0;
    Fake::fail_space=false;
    Fake::trigger=Fake::back=Fake::offset=0;
    Fake::created=Fake::destroyed=0;
    auto session=handle<XrSession>(2);
    SessionActions<Recorder> actions;
    CHECK(actions.setup(Fake::get,handle<XrInstance>(1),session,true,true));
    CHECK(Fake::faceProfiles==3);
    C::Update update;
    update.foreground=true;
    uint64_t serial{},epoch=1;
    auto tick=[&](Content delivered=Content::Panel,bool advance=true,bool focused=true) {
        Fake::now+=16'000'000;
        actions.configure(update,4);
        Surface view=panel();
        view.epoch=epoch;
        view.page=update.menu_open ? C::Page::Quick : C::Page::Count;
        if(advance) ++serial;
        actions.presented(delivered,Fake::now-16'000'000,view,4,serial);
        actions.sample(session,focused,Fake::now,handle<XrSpace>(22),handle<XrSpace>(23),epoch,delivered);
        return Recorder::command;
    };
    const auto dot=[&] {return actions.reticle(C::Page::Count,epoch,4);};
    CHECK(!tick().active() && !dot().radius);
    Fake::sticks[0]={.2f,0};
    CHECK(!tick().active());
    Fake::sticks[0]={.8f,0};
    const auto right=tick();
    CHECK(right.client.u>.5f && right.client.v==.5f && !right.down && !right.x && dot().x>426);
    Fake::sticks[0]={};
    Fake::sticks[1]={0,1};
    CHECK(tick().client.v<.5f && dot().y<318);
    Fake::sticks[1]={};
    tick();
    Fake::trigger=1;
    auto cmd=tick();
    CHECK(cmd.down==Primary && cmd.client.valid() && dot().pressed && cmd.feedback==2);
    Fake::sticks[1]={-1,0};
    const auto drag=tick();
    CHECK(drag.down==Primary && !drag.feedback && drag.client.u<cmd.client.u);
    // The same submitted quad, even at a new display time, must not renew input.
    for(int i=0;i<9;++i) tick(Content::Panel,false);
    CHECK(!Recorder::command.active() && !dot().radius && !tick().active());
    Fake::trigger=0;Fake::sticks[1]={};tick();
    Fake::back=1;
    CHECK(tick().down==MenuBack && !dot().radius);
    CHECK(!tick(Content::World).active() && !tick(Content::World).active());
    Fake::back=0;tick(Content::World);
    Fake::sticks[0].y=1;
    CHECK(tick(Content::World).down==Forward);
    CHECK(!tick().active() && !tick().active()); // held walk cannot become pointer input
    Fake::sticks[0]={};tick();

    Fake::grips=2;
    Fake::offset=.3f;
    CHECK(std::abs(tick().client.u-.75f)<.001f && dot().radius);
    Fake::trigger=1;
    CHECK(tick().down==Primary);
    Fake::tracking=false;
    CHECK(!tick().active() && !dot().radius);
    Fake::tracking=true;
    CHECK(!tick().active());
    Fake::trigger=0;Fake::grips=0;tick();
    Fake::grips=2;Fake::offset=2.f;
    CHECK(!tick().active() && !dot().radius);
    Fake::trigger=1;
    CHECK(!tick().active());
    Fake::offset=0;
    CHECK(!tick().active()); // no click on re-entry
    Fake::grips=0;Fake::trigger=0;tick();
    update.menu_open=true;
    CHECK(!tick().active());
    Fake::sticks[0].y=-1;
    CHECK(!tick().active() && actions.controls()==C::Down);
    Fake::sticks[0]={};tick();
    Fake::trigger=1;
    CHECK(!tick().active() && actions.controls()==C::Select);
    update.menu_open=false;
    CHECK(!tick().active() && !dot().radius);
    Fake::trigger=0;tick();

    update.motion.pointer=2;tick();
    Fake::grips=1;
    CHECK(tick().client.valid());
    Fake::back=1;
    CHECK(tick().down==Primary);
    CHECK(!tick(Content::Panel,true,false).active() && !tick().active());
    Fake::grips=0;Fake::back=0;tick();
    update.motion.pointer=0;tick();
    Fake::grips=2;
    CHECK(!tick().active());
    Fake::grips=0;
    Fake::tracking=false; // no ray required for an active stick
    Fake::sticks[1].x=1;
    CHECK(tick().client.valid());
    Fake::tracking=true;
    ++epoch;
    CHECK(!tick().active() && !dot().radius);
    Fake::sticks[1]={};tick();
    Fake::sticks[1].x=1;
    CHECK(!tick(Content::None).active() && !tick().active());
    Fake::sticks[1]={};tick();
    Fake::sticks[1].x=1;
    Recorder::accept=false;
    CHECK(!tick().active() && !dot().radius);
    Recorder::accept=true;
    CHECK(!tick().active());
    Fake::sticks[1]={};tick();
    Fake::clicks=2;
    CHECK(!tick().active() && actions.controls()==C::Menu);
    Fake::clicks=0;
    const auto metrics=actions.take_activity();
    CHECK(metrics.clicks==3 && metrics.backs==1 && metrics.moves && metrics.nav && metrics.blocked==1);
    CHECK(!actions.take_activity().sampled);
    actions.detach(session);actions.release();
}

void game_session(bool frame) {
    // Run the complete XR -> permission -> gesture path without ever
    // constructing a Win32 input sender.
    Fake::actions.clear();
    Fake::fail_space=false; Fake::trigger=0;
    Fake::created=Fake::destroyed=0;
    SessionActions<Recorder> actions;
    auto session=handle<XrSession>(2);
    Fake::names.clear();Fake::faceProfiles=0;
    Fake::rightXY=frame;
    Fake::rejectAux=!frame;
    CHECK(actions.setup(Fake::get,handle<XrInstance>(1),session,true,false,{true,true,true}) && actions.mode()==2);
    CHECK(Fake::faceProfiles==5);
    CHECK(Fake::names.contains("/interaction_profiles/meta/touch_controller_plus"));
    CHECK(Fake::names.contains("/interaction_profiles/facebook/touch_controller_pro"));
    CHECK(Fake::names.contains("/interaction_profiles/valve/frame_controller_valve"));
    C::Update update;
    update.foreground=true;
    uint64_t epoch=1;
    auto tick=[&](bool accepted=true,bool visible=true) {
        Fake::now+=16'000'000;
        actions.configure(update,1);
        const auto content=visible ? Content::World : Content::None;
        if(accepted) actions.presented(content,Fake::now-16'000'000);
        actions.sample(session,true,Fake::now,handle<XrSpace>(22),handle<XrSpace>(23),epoch,content);
        return Recorder::command;
    };
    CHECK(!tick().active());
    CHECK(!actions.guide_frame(Fake::now,0) && !actions.guide_frame(Fake::now,1));
    CHECK(actions.guide_frame(Fake::now,2) && !actions.guide_frame(Fake::now+71'000'000,2));
    constexpr uint32_t choices[]{Digit1,Digit2,Digit4,Digit3};
    for(unsigned i=0;i<4;++i) {
        Fake::faces=1u<<i;
        const auto cmd=tick();
        CHECK(cmd.down==choices[i] && cmd.feedback==((i>=2 || frame) ? 2 : 1));
        const auto repeat=tick();
        CHECK(repeat.down==choices[i] && !repeat.feedback);
        Fake::faces=0;
        CHECK(!tick().active());
    }
    if(frame) {
        constexpr uint32_t keys[]{KeyQ,KeyE,KeyF,Space,KeyTab};
        for(unsigned i=0;i<5;++i) {
            Fake::aux=1u<<i;
            const auto cmd=tick();
            CHECK(cmd.down==keys[i] && cmd.feedback==1);
            Fake::aux=0;
            CHECK(!tick().active());
        }
        Fake::aux=16;
        CHECK(tick().down==KeyTab);
        Fake::tracking=false;
        CHECK(!tick().active());
        CHECK(!actions.guide_frame(Fake::now,2));
        Fake::tracking=true;
        CHECK(!tick().active());
        Fake::aux=0;tick();
    }
    update.motion.face[0]=StockMotionOptions::Q;
    update.motion.face[2]=StockMotionOptions::S;
    CHECK(!tick().active());
    Fake::faces=5;
    CHECK(tick().down==(KeyQ|Reverse));
    update.menu_open=true;
    CHECK(!tick().active());
    update.menu_open=false;
    CHECK(!tick().active());
    Fake::faces=0;
    update.motion={};
    update.motion.bindings[2]=StockMotionOptions::Choices;
    tick();
    Fake::grips=1;
    CHECK(!tick().active());
    Fake::sticks[1].y=1;
    CHECK(tick().down==Digit2);
    Fake::sticks[1]={1,0};
    CHECK(tick().down==Digit2);
    Fake::grips=0;
    CHECK(!tick().active());
    Fake::sticks[1]={};
    update.motion={};
    tick();
    Fake::trigger=1;
    CHECK(tick().down==Primary);
    update.menu_open=true;
    CHECK(!tick().active());
    update.menu_open=false;
    CHECK(!tick().active());
    Fake::trigger=0;
    tick();
    Fake::trigger=1;
    CHECK(tick().down==Primary);
    for(int i=0;i<10;++i) tick(false);
    CHECK(!Recorder::command.active() && !tick().active());
    Fake::trigger=0; tick();
    Fake::trigger=1;
    CHECK(tick().down==Primary);
    CHECK(!tick(true,false).active() && !tick().active());
    Fake::trigger=0; tick();
    Fake::trigger=1;
    CHECK(tick().down==Primary);
    ++epoch;
    CHECK(!tick().active());
    Fake::trigger=0; tick();
    Fake::trigger=1;
    CHECK(tick().down==Primary);
    Recorder::focused=false;
    CHECK(!tick().active());
    Recorder::focused=true;
    CHECK(!tick().active());
    Fake::trigger=0; tick();
    Fake::trigger=1;
    CHECK(tick().down==Primary);
    actions.detach(session);
    CHECK(!Recorder::command.active());
    actions.release();
}
}

int main() {
    experience();
    pointers();reticles();play();release_keys();profiles();xr();reconnect();panel_session();game_session(false);game_session(true);
}
