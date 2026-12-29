#include "runtime/StockXrActions.hpp"
#include "runtime/StockPreferencesFile.hpp"
#include <cstdlib>
#include <iostream>
#include <limits>
#include <map>
#include <string>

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
    CHECK(menu.poll(in,true).page==C::Page::Bindings);
    in.keys=0;
    menu.poll(in,true);
    in.keys=C::PointClick;
    CHECK(menu.poll(in,true).page==C::Page::Bindings); // late ray from previous page
    in.pointer={int8_t(C::Page::Bindings),1,1};
    in.keys=0;
    menu.poll(in,true);
    in.keys=C::PointClick;
    CHECK(menu.poll(in,true).motion.bindings[0]==StockMotionOptions::Focus);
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
        bool move(int x,int) {pixels+=x;return true;}
        bool key(uint32_t k,bool down) {
            if(failed&k) return false;
            if(down) sent|=k;
            else {CHECK(sent&k);sent&=~k;}
            return true;
        }
    } sink;
    OutputState state;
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
    static inline XrTime now{};
    static inline float trigger{},amplitude{},offset{};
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
                CHECK(info->countSuggestedBindings>=10 && info->countSuggestedBindings<=14);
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
        if(id=="xrGetActionStateBoolean") return bind(PFN_xrGetActionStateBoolean{
            [](XrSession,const XrActionStateGetInfo*,XrActionStateBoolean* b) {
                b->isActive=true;return XR_SUCCESS;
            }});
        if(id=="xrGetActionStateVector2f") return bind(PFN_xrGetActionStateVector2f{
            [](XrSession,const XrActionStateGetInfo*,XrActionStateVector2f* v) {
                v->isActive=true;return XR_SUCCESS;
            }});
        if(id=="xrGetActionStateFloat") return bind(PFN_xrGetActionStateFloat{
            [](XrSession,const XrActionStateGetInfo* i,XrActionStateFloat* f) {
                f->isActive=true;
                if(i->action==actions.at("select")) f->currentState=trigger;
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
        actions.presented(true,Fake::now-11'000'000,panel(),9);
        actions.sample(session,focus,Fake::now,handle<XrSpace>(22));
        C::Input in{};actions.read(in);return in;
    };
    CHECK(!sample().keys && Fake::located==4);
    Fake::trigger=1;
    auto first=sample();
    CHECK(first.keys==C::PointClick && first.pointer.row==4 && first.controllers==1);
    CHECK(Fake::pulses==1 && Fake::amplitude>0 && Fake::amplitude<.5f &&
          Fake::output==Fake::names.at("/user/hand/right"));
    Fake::offset=1;
    CHECK(sample().keys==C::PointClick && sample().pointer==first.pointer);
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
    static HWND foreground(){return focused ? handle<HWND>(99) : nullptr;}
    bool post(Command value,HWND target) {
        CHECK(!value.active() || target==handle<HWND>(99));
        command=value;
        return true;
    }
    bool start(){return true;}
    void stop(){command={};}
};

void game_session() {
    // Run the complete XR -> permission -> gesture path without ever
    // constructing a Win32 input sender.
    Fake::actions.clear();
    Fake::fail_space=false; Fake::trigger=0;
    Fake::created=Fake::destroyed=0;
    SessionActions<Recorder> actions;
    auto session=handle<XrSession>(2);
    CHECK(actions.setup(Fake::get,handle<XrInstance>(1),session,true) && actions.mode()==2);
    C::Update update;
    update.foreground=true;
    uint64_t epoch=1;
    auto tick=[&](bool accepted=true,bool visible=true) {
        Fake::now+=16'000'000;
        actions.configure(update,1);
        if(accepted) actions.presented(visible,Fake::now-16'000'000);
        actions.sample(session,true,Fake::now,handle<XrSpace>(22),handle<XrSpace>(23),epoch,visible);
        return Recorder::command;
    };
    CHECK(!tick().active());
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
    pointers();play();release_keys();profiles();xr();game_session();
}
