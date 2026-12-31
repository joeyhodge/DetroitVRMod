#pragma once

#include "runtime/StockMotionKeys.hpp"
#include "runtime/StockMotionOutput.hpp"
#include "runtime/StockMotionPanel.hpp"
#include <atomic>
#include <cstdio>
#include <type_traits>

namespace detroitvr {

// The shipped instance requests OpenXR 1.0 for WMR compatibility. Use the
// extension paths (not the renamed 1.1 profiles) only after negotiation.
struct ExtraControllerProfiles {
    bool touch_plus{},touch_pro{},frame{};
    static constexpr const char* plus_name="XR_META_touch_controller_plus";
    static constexpr const char* pro_name="XR_FB_touch_controller_pro";
    static constexpr const char* frame_name="XR_VALVE_frame_controller_interaction";
};

// Only the session owner calls OpenXR. Present consumes one coherent menu
// sample, never a click from one controller frame and a ray from another.
template<class Output>
class SessionActions {
#ifdef DETROITVR_TESTING
    friend struct OpenXRRuntimeTestHarness;
#endif
    using C=LiveControls;
    using Clock=std::chrono::steady_clock;
    using Content=motion::Content;
    struct Packet {uint32_t keys{}; C::Pointer pointer{}; uint8_t mode{};};
    static_assert(sizeof(Packet)==8);
    struct Settings {
        StockMotionOptions options{};
        bool menu{},foreground{};
        uint64_t serial{};
        Clock::time_point seen{};
        C::Page page{};
    };
    struct HandPaths {
        XrPath path{};
        XrSpace aim{},grip{};
    } hands[2]{};
    struct Actions {
        XrAction menu{},center{},navigate{},select{},back{},pulse{},walk{},grasp{},aim{},grip{};
        std::array<XrAction,4> face{};
        std::array<XrAction,5> aux{};
        bool split_xy{};
    } a;
    XrActionSet group{};
    PFN_xrDestroyActionSet destroy{};
    PFN_xrSyncActions sync{};
    PFN_xrGetActionStateBoolean boolean{};
    PFN_xrGetActionStateFloat scalar{};
    PFN_xrGetActionStateVector2f vector{};
    PFN_xrGetActionStatePose pose{};
    PFN_xrCreateActionSpace createSpace{};
    PFN_xrGetCurrentInteractionProfile currentProfile{};
    PFN_xrLocateSpace locate{};
    PFN_xrDestroySpace destroySpace{};
    PFN_xrApplyHapticFeedback vibrate{};
    PFN_xrStopHapticFeedback stop{};
    bool attached{},spatial{},playing{},menu_was_open{};
    uint32_t active{},previous{};
    uint32_t press{};
    C::Pointer pressed_target{};
    bool stick_navigation{};
    StockMotionKeys input{};
    std::atomic<Packet> mail{};
    std::mutex config_lock;
    Settings settings{};
    motion::Surface surface{};
    motion::Frame guide{};
    bool inspecting{};
    uint64_t surface_serial{};
    motion::Driver driver;
    motion::PanelDriver panel;
    motion::RayFilter settings_ray;
    motion::Reticle dot{};
    Content accepted{Content::None};
    uint64_t last_panel{};
    Output output;
    XrTime last_pulse[2]{}, last_time{},accepted_time{},surface_time{};
    uint64_t last_epoch{};
    int last_pointer{-1};
    bool want_play{},can_track{},refresh_profiles{};
    XrPath profiles[2]{};
    XrTime last_profile_read{},last_retry{},missing_since[2]{};
    unsigned attempts[2]{},lost{};

    // The action set stays attached. Create replacement spaces as a unit:
    // never mix a previous grip and a new aim, even if allocation fails.
    bool rebuild(XrSession session,unsigned mask) noexcept {
        HandPaths next[2]{};
        auto dispose=[&] {
            for(auto& h:next) for(auto space:{h.aim,h.grip}) if(space) destroySpace(space);
        };
        for(unsigned i=0;i<2;i++) if(mask&(1u<<i)) {
            auto make=[&](XrAction action,XrSpace& out) {
                XrActionSpaceCreateInfo ci{XR_TYPE_ACTION_SPACE_CREATE_INFO};
                ci.poseInActionSpace.orientation.w=1;
                ci.action=action;ci.subactionPath=hands[i].path;
                XrSpace space{};
                if(createSpace(session,&ci,&space)!=XR_SUCCESS || !space) return false;
                out=space;
                return true;
            };
            if(!make(a.aim,next[i].aim) || !make(a.grip,next[i].grip)) {dispose();return false;}
        }
        for(unsigned i=0;i<2;i++) if(mask&(1u<<i)) {
            std::swap(next[i].aim,hands[i].aim);
            std::swap(next[i].grip,hands[i].grip);
        }
        dispose();
        return true;
    }

    void clear() noexcept {
        guide={};inspecting=false;
        input.reset();active=previous=press=0;
        pressed_target={};stick_navigation=false;
        driver.cancel();panel.cancel();settings_ray.clear();dot={};
        if(playing) output.post({},nullptr);
        mail.store({0,{},mode()},std::memory_order_release);
    }
    void silence(XrSession session) noexcept {
        for(unsigned i=0;i<2;i++) {
            if(session && stop && last_pulse[i]) {
                XrHapticActionInfo hi{XR_TYPE_HAPTIC_ACTION_INFO};
                hi.action=a.pulse;hi.subactionPath=hands[i].path;
                stop(session,&hi);
            }
            last_pulse[i]=0;
        }
    }
    void buzz(XrSession session,XrTime now,int level,unsigned mask,float strength) noexcept {
        if(!vibrate || !level || now<=0) return;
        for(unsigned i=0;i<2;++i) {
            if(!(mask&(1u<<i)) || (last_pulse[i] && now-last_pulse[i]<55'000'000)) continue;
            XrHapticActionInfo hi{XR_TYPE_HAPTIC_ACTION_INFO};
            hi.action=a.pulse;hi.subactionPath=hands[i].path;
            XrHapticVibration vibration{XR_TYPE_HAPTIC_VIBRATION};
            vibration.duration=18'000'000;
            vibration.amplitude=level*.25f*strength;
            vibration.frequency=XR_FREQUENCY_UNSPECIFIED;
            if(vibrate(session,&hi,reinterpret_cast<const XrHapticBaseHeader*>(&vibration))==XR_SUCCESS)
                last_pulse[i]=now;
        }
    }
public:
    // Frame-owner only. Log interval counts, never button sequences or positions.
    struct Activity {
        unsigned sampled{},axes{},tracked{},ray{},nav{},panels{},grip{},aimed{},moves{},clicks{},backs{},world{},blocked{};
        unsigned profile_changes{},repairs{},repair_failures{},recoveries{},sync_errors{},bound{},poses{};
    };
    Activity take_activity() noexcept {return std::exchange(activity,Activity{});}
    motion::Reticle reticle(C::Page page,uint64_t epoch,uint64_t serial) const noexcept {
        return surface_serial==serial && epoch==surface.epoch && page==surface.page ?
            dot : motion::Reticle{};
    }
private:
    Activity activity{};
public:
    uint8_t mode() const noexcept {return playing ? 2 : attached ? 1 : 0;}
    const motion::Frame* guide_frame(XrTime now,unsigned setting) const noexcept {
        if(!setting || setting>2 || (setting==1 && !inspecting) || !playing || !guide.head_valid ||
           !guide.time || now<guide.time || now-guide.time>70'000'000 || accepted!=Content::World) return nullptr;
        return &guide;
    }
    uint32_t controls() const noexcept {return mail.load().keys;}
    void read(C::Input& in) const noexcept {
        const auto value=mail.load(std::memory_order_acquire);
        in.keys|=value.keys;
        in.pointer=value.pointer;
        in.controllers=value.mode&3u;
        in.tracking=value.mode>>2;
    }
    void configure(const C::Update& state,uint64_t serial) noexcept {
        if(!mail.load(std::memory_order_relaxed).mode || !state.motion.valid()) return;
        std::lock_guard lock(config_lock);
        settings={state.motion,state.menu_open,state.foreground,serial,Clock::now(),state.page};
    }
    // Called only after xrEndFrame accepted the corresponding output.
    void presented(Content content,XrTime time,motion::Surface next={},uint64_t serial=0,
                   uint64_t panel_id=0) noexcept {
        // Re-submitting a retained quad does not renew permission to control
        // the game. Its ray can still operate the mod's own settings.
        if(content==Content::Panel && !panel_id) content=Content::None;
        if(content!=Content::Panel || panel_id!=last_panel)
            accepted_time=content==Content::None ? 0 : time;
        else if(accepted!=Content::Panel) accepted_time=0;
        if(content==Content::Panel) last_panel=panel_id;
        accepted=content;
        surface=next;surface_time=time;
        surface_serial=serial;
    }
    void unfocus(XrSession session) noexcept {
        if(!attached) return;
        silence(session);
        last_time=accepted_time=0;
        accepted=Content::None;
        surface={};
        missing_since[0]=missing_since[1]=0;
        refresh_profiles=true;
        clear();
    }
    void profile_changed(XrSession session) noexcept {
        if(!attached) return;
        ++activity.profile_changes;
        attempts[0]=attempts[1]=0;
        unfocus(session);
    }
    void detach(XrSession session) noexcept {
        unfocus(session);
        output.stop();
        for(auto& hand:hands) for(auto* space:{&hand.aim,&hand.grip}) {
            if(*space && destroySpace) destroySpace(*space);
            *space=XR_NULL_HANDLE;
        }
        attached=spatial=playing=menu_was_open=false;
        want_play=can_track=refresh_profiles=false;
        last_profile_read=last_retry=0;lost=0;
        for(int i=0;i<2;i++) {profiles[i]=XR_NULL_PATH;attempts[i]=0;}
        last_panel=0;activity={};
        last_pointer=-1;
        clear();
    }
    // Destroy the group only after its session and dependent spaces.
    void release() noexcept {
        detach(XR_NULL_HANDLE);
        if(group && destroy) destroy(group);
        group=XR_NULL_HANDLE;
        a={};
        std::lock_guard lock(config_lock);
        settings={};
    }
    bool setup(PFN_xrGetInstanceProcAddr proc,XrInstance instance,XrSession session,
               bool play=false,bool hp=false,ExtraControllerProfiles extra={}) noexcept {
        if(!proc || !instance || !session || group) return false;
        auto resolve=[&](const char* name,auto& entry) {
            PFN_xrVoidFunction p{};
            entry=nullptr;
            if(XR_FAILED(proc(instance,name,&p)) || !p) return false;
            entry=reinterpret_cast<std::remove_reference_t<decltype(entry)>>(p);
            return true;
        };
        PFN_xrCreateActionSet createSet{};
        PFN_xrCreateAction createAction{};
        PFN_xrStringToPath path{};
        PFN_xrSuggestInteractionProfileBindings suggest{};
        PFN_xrAttachSessionActionSets attach{};
        resolve("xrGetCurrentInteractionProfile",currentProfile);
        if(!resolve("xrCreateActionSet",createSet) || !resolve("xrDestroyActionSet",destroy) ||
           !resolve("xrCreateAction",createAction) || !resolve("xrStringToPath",path) ||
           !resolve("xrSuggestInteractionProfileBindings",suggest) ||
           !resolve("xrAttachSessionActionSets",attach) || !resolve("xrSyncActions",sync) ||
           !resolve("xrGetActionStateBoolean",boolean) || !resolve("xrGetActionStateFloat",scalar) ||
           !resolve("xrGetActionStateVector2f",vector)) return false;
        spatial=resolve("xrCreateActionSpace",createSpace) && resolve("xrDestroySpace",destroySpace) &&
            resolve("xrGetActionStatePose",pose) && resolve("xrLocateSpace",locate);
        resolve("xrApplyHapticFeedback",vibrate);
        resolve("xrStopHapticFeedback",stop);
        XrActionSetCreateInfo info{XR_TYPE_ACTION_SET_CREATE_INFO};
        std::snprintf(info.actionSetName,sizeof info.actionSetName,"detroitvr");
        std::snprintf(info.localizedActionSetName,sizeof info.localizedActionSetName,"DetroitVR");
        XrActionSet created{};
        if(XR_FAILED(createSet(instance,&info,&created))) return false;
        group=created;

        XrPath sides[2]{};
        for(unsigned i=0;i<2;++i) {
            if(XR_FAILED(path(instance,i ? "/user/hand/right" : "/user/hand/left",&sides[i]))) return false;
            hands[i].path=sides[i];
        }
        auto create=[&](XrAction& action,XrActionType type,const char* id,const char* label,bool both=false) {
            XrActionCreateInfo ci{XR_TYPE_ACTION_CREATE_INFO};
            ci.actionType=type;
            if(both) {ci.countSubactionPaths=2;ci.subactionPaths=sides;}
            std::snprintf(ci.actionName,sizeof ci.actionName,"%s",id);
            std::snprintf(ci.localizedActionName,sizeof ci.localizedActionName,"%s",label);
            XrAction result{};
            if(XR_FAILED(createAction(group,&ci,&result))) return false;
            action=result;
            return true;
        };
        if(!create(a.menu,XR_ACTION_TYPE_BOOLEAN_INPUT,"menu","Settings") ||
           !create(a.center,XR_ACTION_TYPE_BOOLEAN_INPUT,"center","Recenter") ||
           !create(a.navigate,XR_ACTION_TYPE_VECTOR2F_INPUT,"navigate","Right stick") ||
           !create(a.select,XR_ACTION_TYPE_FLOAT_INPUT,"select","Right trigger") ||
           !create(a.back,XR_ACTION_TYPE_FLOAT_INPUT,"back","Left trigger")) return false;
        if(vibrate && !create(a.pulse,XR_ACTION_TYPE_VIBRATION_OUTPUT,"pulse","Controller feedback",true))
            vibrate=nullptr;
        if(spatial) {
            spatial=create(a.aim,XR_ACTION_TYPE_POSE_INPUT,"aim","Pointer",true) &&
                    create(a.grip,XR_ACTION_TYPE_POSE_INPUT,"grip","Palm",true);
            if(spatial && play) play=create(a.walk,XR_ACTION_TYPE_VECTOR2F_INPUT,"walk","Left stick") &&
                create(a.grasp,XR_ACTION_TYPE_BOOLEAN_INPUT,"grasp","Squeeze",true);
        }
        if(play && spatial) {
            constexpr const char* ids[]{"choice_x","choice_y","choice_a","choice_b"};
            constexpr const char* names[]{"Choice X / left A","Choice Y / left B","Choice A","Choice B"};
            a.split_xy=extra.frame;
            for(unsigned i=0;i<4;++i)
                if(!create(a.face[i],XR_ACTION_TYPE_BOOLEAN_INPUT,ids[i],names[i],a.split_xy && i<2)) {
                    a.face={}; break;
                }
            if(extra.frame && a.face[0]) {
                constexpr const char* aux_ids[]{"action_q","action_e","context","action_space","exit_context"};
                constexpr const char* aux_names[]{"Action Q","Action E","Context F","Action Space","Exit context Tab"};
                for(unsigned i=0;i<a.aux.size();++i)
                    if(!create(a.aux[i],XR_ACTION_TYPE_BOOLEAN_INPUT,aux_ids[i],aux_names[i])) {a.aux={}; break;}
            }
        }
        enum class Faces { None, Touch, Index, Frame };
        struct Profile {const char* name;bool squeeze_value{},pad{},simple{}; bool enabled{true};Faces face{};};
        const Profile profiles[]{
            {"/interaction_profiles/microsoft/motion_controller"},
            {"/interaction_profiles/oculus/touch_controller",true,false,false,true,Faces::Touch},
            {"/interaction_profiles/valve/index_controller",true,false,false,true,Faces::Index},
            {"/interaction_profiles/htc/vive_controller",false,true},
            {"/interaction_profiles/khr/simple_controller",false,false,true},
            {"/interaction_profiles/hp/mixed_reality_controller",true,false,false,hp,Faces::Touch},
            {"/interaction_profiles/meta/touch_controller_plus",true,false,false,extra.touch_plus,Faces::Touch},
            {"/interaction_profiles/facebook/touch_controller_pro",true,false,false,extra.touch_pro,Faces::Touch},
            {"/interaction_profiles/valve/frame_controller_valve",false,false,false,extra.frame,Faces::Frame}
        };
        bool accepted{};
        for(const auto& p:profiles) {
            if(!p.enabled || (!spatial && (p.simple || p.pad))) continue;
            XrInteractionProfileSuggestedBinding profile{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
            if(XR_FAILED(path(instance,p.name,&profile.interactionProfile))) continue;
            XrActionSuggestedBinding bindings[14+4+5]{};
            bool valid=true;
            for(unsigned i=0;i<2;++i) {
                auto bind=[&](XrAction action,const char* component) {
                    if(!action) return;
                    char name[96]{};
                    std::snprintf(name,sizeof name,"/user/hand/%s/%s",i ? "right" : "left",component);
                    XrPath binding{};
                    if(XR_FAILED(path(instance,name,&binding))) {valid=false;return;}
                    bindings[profile.countSuggestedBindings++]={action,binding};
                };
                bind(i ? a.menu : a.center,p.simple || p.pad ? "input/menu/click" : "input/thumbstick/click");
                bind(i ? a.select : a.back,p.simple ? "input/select/click" : "input/trigger/value");
                if(!p.simple) {
                    bind(i ? a.navigate : a.walk,p.pad ? "input/trackpad" : "input/thumbstick");
                    bind(a.grasp,p.squeeze_value ? "input/squeeze/value" : "input/squeeze/click");
                }
                if(spatial) {
                    bind(a.aim,"input/aim/pose");
                    bind(a.grip,"input/grip/pose");
                }
                bind(a.pulse,"output/haptic");
            }
            profile.suggestedBindings=bindings;
            if(!valid) continue;
            const auto standard=profile.countSuggestedBindings;
            if(p.face!=Faces::None && a.face[0]) {
                const char* paths[]{
                    p.face==Faces::Frame ? "/user/hand/right/input/x/click" :
                        p.face==Faces::Touch ? "/user/hand/left/input/x/click" : "/user/hand/left/input/a/click",
                    p.face==Faces::Frame ? "/user/hand/right/input/y/click" :
                        p.face==Faces::Touch ? "/user/hand/left/input/y/click" : "/user/hand/left/input/b/click",
                    "/user/hand/right/input/a/click","/user/hand/right/input/b/click"};
                for(unsigned i=0;i<4;++i) {
                    XrPath key{};
                    if(XR_FAILED(path(instance,paths[i],&key))) break;
                    bindings[profile.countSuggestedBindings++]={a.face[i],key};
                }
                // Retry without auxiliary controls if a runtime rejects them.
                // Never install a partly populated face button bank.
                if(profile.countSuggestedBindings==standard+4 && p.face==Faces::Frame && a.aux[0]) {
                    constexpr const char* extras[]{"/user/hand/left/input/dpad_left/click",
                        "/user/hand/left/input/dpad_right/click","/user/hand/left/input/dpad_up/click",
                        "/user/hand/left/input/dpad_down/click","/user/hand/left/input/view/click"};
                    for(unsigned i=0;i<a.aux.size();++i) {
                        XrPath key{};
                        if(XR_FAILED(path(instance,extras[i],&key))) break;
                        bindings[profile.countSuggestedBindings++]={a.aux[i],key};
                    }
                    if(profile.countSuggestedBindings==standard+4+a.aux.size() &&
                       XR_SUCCEEDED(suggest(instance,&profile))) {accepted=true;continue;}
                    profile.countSuggestedBindings=standard+4;
                }
                if(profile.countSuggestedBindings==standard+4 && XR_SUCCEEDED(suggest(instance,&profile))) {
                    accepted=true;
                    continue;
                }
                profile.countSuggestedBindings=standard;
            }
            if(XR_SUCCEEDED(suggest(instance,&profile))) accepted=true;
        }
        if(!accepted) return false;
        XrSessionActionSetsAttachInfo ai{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
        ai.countActionSets=1; ai.actionSets=&group;
        if(XR_FAILED(attach(session,&ai))) return false;
        attached=true;
        can_track=spatial;
        want_play=play && can_track;
        refresh_profiles=true;
        spatial=can_track && rebuild(session,3);
        playing=want_play && spatial && output.start();
        clear();
        return true;
    }

    void sample(XrSession session,bool focused,XrTime time=0,XrSpace local={},XrSpace view={},
                uint64_t epoch=0,Content current=Content::None) noexcept {
        if(!attached) return;
        if(!focused) {unfocus(session);return;}
        Settings config;
        {
            std::lock_guard lock(config_lock);
            config=settings;
        }
        if(time && (!config.foreground || Clock::now()-config.seen>std::chrono::milliseconds(150))) {
            unfocus(session);return;
        }
        XrActiveActionSet enabled{group,XR_NULL_PATH};
        XrActionsSyncInfo si{XR_TYPE_ACTIONS_SYNC_INFO};
        si.countActiveActionSets=1; si.activeActionSets=&enabled;
        if(sync(session,&si)!=XR_SUCCESS) {++activity.sync_errors;unfocus(session);return;}
        // A controller waking from sleep can switch interaction profiles
        // without a session focus change. Poll slowly as a missed-event fallback.
        constexpr XrTime second=1'000'000'000;
        if(currentProfile && (refresh_profiles || time-last_profile_read>=second)) {
            bool changed=false;
            for(unsigned i=0;i<2;++i) {
                XrInteractionProfileState state{XR_TYPE_INTERACTION_PROFILE_STATE};
                if(currentProfile(session,hands[i].path,&state)==XR_SUCCESS &&
                   profiles[i]!=state.interactionProfile) {
                    profiles[i]=state.interactionProfile;changed=true;
                }
            }
            if(changed && !refresh_profiles) profile_changed(session);
            refresh_profiles=false;last_profile_read=time;
        }
        for(unsigned i=0;i<2;++i) if(profiles[i]) activity.bound|=1u<<i;
        if(can_track && !spatial && time>0 && (!last_retry || time-last_retry>=2*second)) {
            last_retry=time;
            if((spatial=rebuild(session,3))) {
                ++activity.repairs;
                playing=want_play && output.start();
                clear();
            } else ++activity.repair_failures;
        }
        const auto& opt=config.options;
        if(last_epoch!=epoch || (last_time && (time<=last_time || time-last_time>150'000'000)) ||
           menu_was_open!=config.menu || opt.pointer!=last_pointer) {
            clear();
            last_epoch=epoch;
            menu_was_open=config.menu;
            last_pointer=opt.pointer;
        }
        last_time=time;
        if(!opt.haptics) silence(session);

        motion::Frame frame{};
        frame.time=time;
        frame.epoch=epoch;
        uint32_t available{};
        const auto state=[&](auto fn,XrAction action,auto& value,uint32_t mask,XrPath sub=XR_NULL_PATH) {
            XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
            gi.action=action; gi.subactionPath=sub;
            if(fn(session,&gi,&value)!=XR_SUCCESS) return false;
            if(value.isActive) available|=mask;
            else value.currentState={};
            return true;
        };
        const auto location=[&](XrSpace space,XrPosef& dst) {
            XrSpaceLocation value{XR_TYPE_SPACE_LOCATION};
            if(!space || !local || time<=0 || locate(space,local,time,&value)!=XR_SUCCESS ||
               !motion::tracked(value)) return false;
            dst=value.pose;
            return true;
        };
        if(spatial && (playing || (config.menu && surface.view_locked)))
            frame.head_valid=location(view,frame.head);
        unsigned pose_active=0,repair=0,tracked=0;
        for(unsigned i=0;i<2;++i) {
            auto& h=frame.hands[i];
            XrActionStateBoolean click{XR_TYPE_ACTION_STATE_BOOLEAN},squeeze{XR_TYPE_ACTION_STATE_BOOLEAN};
            XrActionStateFloat trigger{XR_TYPE_ACTION_STATE_FLOAT};
            XrActionStateVector2f stick{XR_TYPE_ACTION_STATE_VECTOR2F};
            if(!state(boolean,i ? a.menu : a.center,click,1u<<i) ||
               !state(scalar,i ? a.select : a.back,trigger,4u<<i) ||
               ((i || playing) && !state(vector,i ? a.navigate : a.walk,stick,16u<<i)) ||
               (playing && !state(boolean,a.grasp,squeeze,64u<<i,hands[i].path))) {
                clear();return;
            }
            h.click=click.currentState!=0;
            h.trigger=trigger.currentState;
            h.squeeze=squeeze.currentState!=0;
            if(playing && a.face[0]) for(unsigned b=0;b<4;++b) {
                const bool split=b<2 && a.split_xy;
                if(!split && b/2!=i) continue;
                XrActionStateBoolean button{XR_TYPE_ACTION_STATE_BOOLEAN};
                if(!state(boolean,a.face[b],button,256u<<(4*i+b),split ? hands[i].path : XR_NULL_PATH)) {
                    clear();return;
                }
                h.face[b]=button.currentState!=0;
            }
            h.stick=stick.currentState;
            if(spatial) {
                auto read_pose=[&](XrAction action,XrSpace space,XrPosef& dst) {
                    XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
                    gi.action=action;gi.subactionPath=hands[i].path;
                    XrActionStatePose value{XR_TYPE_ACTION_STATE_POSE};
                    if(pose(session,&gi,&value)!=XR_SUCCESS || !value.isActive) return false;
                    pose_active|=1u<<i;
                    return location(space,dst);
                };
                h.aimed=read_pose(a.aim,hands[i].aim,h.aim);
                h.held=read_pose(a.grip,hands[i].grip,h.grip);
                const unsigned bit=1u<<i;
                if(h.aimed && h.held) {
                    tracked|=bit;
                    if(lost&bit) {++activity.recoveries;lost&=~bit;}
                    missing_since[i]=0;attempts[i]=0;
                } else {
                    lost|=bit;
                    if(!(pose_active&bit) || !local || time<=0) missing_since[i]=0;
                    else if(!missing_since[i]) missing_since[i]=time;
                    else if(attempts[i]<2 && time-missing_since[i]>=2*second) {
                        repair|=bit;++attempts[i];missing_since[i]=time;
                    }
                }
            }
        }
        activity.poses|=pose_active;
        if(repair) {
            silence(session);clear();
            if(rebuild(session,repair)) ++activity.repairs; else ++activity.repair_failures;
            return;
        }
        if(playing && a.aux[0]) for(unsigned i=0;i<a.aux.size();++i) {
            XrActionStateBoolean button{XR_TYPE_ACTION_STATE_BOOLEAN};
            if(!state(boolean,a.aux[i],button,65536u<<i)) {clear();return;}
            frame.auxiliaries[i]=button.currentState!=0;
        }
        if(active!=available) {clear();active=available;}
        const auto& left=frame.hands[0];
        const auto& right=frame.hands[1];
        const unsigned aim=opt.pointer==2 ? 0u : 1u;
        ++activity.sampled;
        const auto magnitude=[](XrVector2f v) {return std::max(std::abs(v.x),std::abs(v.y));};
        const auto nav_stick=config.menu && magnitude(left.stick)>magnitude(right.stick) ? left.stick : right.stick;
        activity.axes+=std::max(magnitude(left.stick),magnitude(right.stick))>.3f;
        const auto raw=input.sample(right.click,left.click,nav_stick.x,nav_stick.y,
            frame.hands[aim].trigger,frame.hands[1-aim].trigger);
        const auto edges=raw&~previous;
        previous=raw;
        auto next=raw&(C::Menu|C::MotionCenter);
        C::Pointer hit{};
        dot={};
        if(edges&C::Menu) buzz(session,time,opt.haptics,2,.50f);
        if(edges&C::MotionCenter) buzz(session,time,opt.haptics,1,.45f);
        if(config.menu) {
            next=raw&~C::Select;
            const bool pointer=opt.pointer && spatial;
            motion::Point point;
            if(pointer && surface.page==config.page && surface_serial==config.serial &&
               time>=surface_time && time-surface_time<=150'000'000 && surface.size.height>0) {
                point=settings_ray.sample(surface.project(frame,aim),time,surface.size.width/surface.size.height);
                hit=surface.target(point);
            } else settings_ray.clear();
            constexpr auto nav=C::Left|C::Right|C::Up|C::Down;
            if(raw&nav) stick_navigation=true;
            else if(frame.hands[aim].squeeze && point.valid()) stick_navigation=false;
            activity.nav+=bool(edges&nav);
            // Freeze the target AND the kind of click until release. A ray
            // leaving the quad must not turn a held click into Enter.
            if(!(raw&C::Select)) press=0;
            if(edges&C::Select) {
                press=(!pointer || stick_navigation) ? C::Select : hit.row>=0 ? C::PointClick : 0u;
                pressed_target=hit;
                stick_navigation=false;
                if(press) buzz(session,time,opt.haptics,1u<<aim,.38f);
            }
            if(stick_navigation || press==C::Select) hit={};
            else if(point.valid()) {
                dot=motion::Reticle::at(point,surface.panel,press==C::PointClick);
                ++activity.ray;
            }
            if(press==C::PointClick) hit=pressed_target;
            next|=press;
            if(edges&C::Back) buzz(session,time,opt.haptics,1u<<(1-aim),.30f);
            if(edges&(C::Left|C::Right|C::Up|C::Down)) buzz(session,time,opt.haptics,2,.18f);
        }
        guide={};inspecting=false;
        if(playing) {
            const bool recent=current!=Content::None && current==accepted && accepted_time &&
                time>accepted_time && time-accepted_time<=125'000'000;
            const HWND window=recent && !config.menu && !left.click && !right.click ?
                Output::foreground() : nullptr;
            motion::Command command{};
            if(window && current==Content::Panel && surface_serial==config.serial) {
                driver.cancel();
                ++activity.panels;
                command=panel.sample(frame,opt,surface);
                dot=motion::Reticle::at(panel.visible(),surface.panel,panel.dragging());
                if(opt.pointer && frame.hands[aim].squeeze) {
                    ++activity.grip;
                    activity.aimed+=dot.radius>0;
                }
                activity.moves+=command.client.valid();
                activity.clicks+=command.feedback && command.down==motion::Primary;
                activity.backs+=command.feedback && command.down==motion::MenuBack;
            } else {
                panel.cancel();
                command=driver.sample(frame,opt,window && current==Content::World);
                activity.world+=command.active();
            }
            if(!output.post(command,window)) {
                driver.cancel();panel.cancel();dot={};++activity.blocked;
            }
            else {
                if(command.feedback) buzz(session,time,opt.haptics,command.feedback,.50f);
                if(window && current==Content::World && tracked==3 && frame.head_valid) {
                    guide=frame;
                    inspecting=(command.down&motion::Secondary)!=0;
                }
            }
        }
        activity.tracked+=tracked==3;
        const unsigned status=tracked ? tracked : can_track && !spatial ? 4u : !pose_active ? 5u : 0u;
        mail.store({next,hit,uint8_t(mode()|(status<<2))},std::memory_order_release);
    }
};

using StockXrActions=SessionActions<motion::Output>;

} // namespace detroitvr
