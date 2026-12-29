#pragma once

#include "runtime/StockMotionKeys.hpp"
#include <openxr/openxr.h>
#include <atomic>
#include <cstdio>
#include <type_traits>

namespace detroitvr {

// Session owner performs every OpenXR call. The input polling thread only
// reads the mailbox. This is optional: even attach failure must leave the
// keyboard/gamepad, view spaces and the rest of session startup untouched.
class StockXrActions {
    XrActionSet group{};
    XrAction menu{},center{},navigate{},select{},back{},pulse{};
    PFN_xrDestroyActionSet destroy{};
    PFN_xrSyncActions sync{};
    PFN_xrGetActionStateBoolean boolean{};
    PFN_xrGetActionStateFloat scalar{};
    PFN_xrGetActionStateVector2f vector{};
    PFN_xrApplyHapticFeedback vibrate{};
    bool attached{};
    uint32_t active{}, previous{};
    StockMotionKeys input{};
    std::atomic_uint32_t keys{};

    void clear() noexcept {
        input.reset(); active=previous=0; keys.store(0,std::memory_order_release);
    }
public:
    uint32_t controls() const noexcept { return keys.load(std::memory_order_acquire); }
    // Group (including its actions) outlives the session it is attached to.
    void release() noexcept {
        if(group && destroy) destroy(group);
        group=XR_NULL_HANDLE;
        attached=false;
        clear();
    }

    bool setup(PFN_xrGetInstanceProcAddr proc,XrInstance instance,XrSession session) noexcept {
        if(!proc || !instance || !session || group) return false;
        auto resolve=[&](const char* name,auto& entry) {
            PFN_xrVoidFunction p{};
            if(XR_FAILED(proc(instance,name,&p)) || !p) return false;
            entry=reinterpret_cast<std::remove_reference_t<decltype(entry)>>(p);
            return true;
        };
        PFN_xrCreateActionSet createSet{};
        PFN_xrCreateAction createAction{};
        PFN_xrStringToPath path{};
        PFN_xrSuggestInteractionProfileBindings suggest{};
        PFN_xrAttachSessionActionSets attach{};
        if(!resolve("xrCreateActionSet",createSet) || !resolve("xrDestroyActionSet",destroy) ||
           !resolve("xrCreateAction",createAction) || !resolve("xrStringToPath",path) ||
           !resolve("xrSuggestInteractionProfileBindings",suggest) ||
           !resolve("xrAttachSessionActionSets",attach) || !resolve("xrSyncActions",sync) ||
           !resolve("xrGetActionStateBoolean",boolean) || !resolve("xrGetActionStateFloat",scalar) ||
           !resolve("xrGetActionStateVector2f",vector)) return false;
        vibrate=nullptr;
        resolve("xrApplyHapticFeedback",vibrate);
        XrActionSetCreateInfo info{XR_TYPE_ACTION_SET_CREATE_INFO};
        std::snprintf(info.actionSetName,sizeof info.actionSetName,"detroitvr");
        std::snprintf(info.localizedActionSetName,sizeof info.localizedActionSetName,"DetroitVR settings");
        XrActionSet created{};
        if(XR_FAILED(createSet(instance,&info,&created))) return false;
        group=created;
        XrActionSuggestedBinding bindings[6]{};
        uint32_t count{};
        auto bind=[&](XrAction& action,XrActionType type,const char* id,const char* label,const char* component) {
            XrActionCreateInfo ci{XR_TYPE_ACTION_CREATE_INFO};
            ci.actionType=type;
            std::snprintf(ci.actionName,sizeof ci.actionName,"%s",id);
            std::snprintf(ci.localizedActionName,sizeof ci.localizedActionName,"%s",label);
            XrPath binding{};
            if(XR_FAILED(path(instance,component,&binding)) || XR_FAILED(createAction(group,&ci,&action))) return false;
            bindings[count++]={action,binding};
            return true;
        };
        if(!bind(menu,XR_ACTION_TYPE_BOOLEAN_INPUT,"menu","Settings","/user/hand/right/input/thumbstick/click") ||
           !bind(center,XR_ACTION_TYPE_BOOLEAN_INPUT,"center","Recenter","/user/hand/left/input/thumbstick/click") ||
           !bind(navigate,XR_ACTION_TYPE_VECTOR2F_INPUT,"navigate","Navigate","/user/hand/right/input/thumbstick") ||
           !bind(select,XR_ACTION_TYPE_FLOAT_INPUT,"select","Select","/user/hand/right/input/trigger/value") ||
           !bind(back,XR_ACTION_TYPE_FLOAT_INPUT,"back","Back","/user/hand/left/input/trigger/value")) return false;
        if(vibrate && !bind(pulse,XR_ACTION_TYPE_VIBRATION_OUTPUT,"pulse","Settings feedback","/user/hand/right/output/haptic"))
            vibrate=nullptr;
        bool accepted{};
        for(const char* name : {"/interaction_profiles/microsoft/motion_controller",
                                "/interaction_profiles/oculus/touch_controller",
                                "/interaction_profiles/valve/index_controller"}) {
            XrInteractionProfileSuggestedBinding profile{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
            if(XR_FAILED(path(instance,name,&profile.interactionProfile))) continue;
            profile.countSuggestedBindings=count;
            profile.suggestedBindings=bindings;
            if(XR_SUCCEEDED(suggest(instance,&profile))) accepted=true;
        }
        if(!accepted) return false;
        XrSessionActionSetsAttachInfo ai{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
        ai.countActionSets=1; ai.actionSets=&group;
        attached=XR_SUCCEEDED(attach(session,&ai));
        return attached;
    }

    void sample(XrSession session,bool focused) noexcept {
        if(!attached) return;
        XrActiveActionSet enabled{group,XR_NULL_PATH};
        XrActionsSyncInfo si{XR_TYPE_ACTIONS_SYNC_INFO};
        si.countActiveActionSets=1; si.activeActionSets=&enabled;
        if(!focused || sync(session,&si)!=XR_SUCCESS) {clear();return;}
        XrActionStateBoolean open{XR_TYPE_ACTION_STATE_BOOLEAN},home{XR_TYPE_ACTION_STATE_BOOLEAN};
        XrActionStateFloat enter{XR_TYPE_ACTION_STATE_FLOAT},cancel{XR_TYPE_ACTION_STATE_FLOAT};
        XrActionStateVector2f axis{XR_TYPE_ACTION_STATE_VECTOR2F};
        uint32_t available{};
        auto get=[&](auto fn,XrAction action,auto& value,uint32_t mask) {
            XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
            gi.action=action;
            if(fn(session,&gi,&value)!=XR_SUCCESS) return false;
            if(value.isActive) available|=mask;
            else value.currentState={};
            return true;
        };
        if(!get(boolean,menu,open,1) || !get(boolean,center,home,2) ||
           !get(scalar,select,enter,4) || !get(scalar,back,cancel,8) ||
           !get(vector,navigate,axis,16)) {clear();return;}
        if(active!=available) {clear();active=available;}
        const uint32_t next=input.sample(open.currentState!=0,home.currentState!=0,
            axis.currentState.x,axis.currentState.y,enter.currentState,cancel.currentState);
        if(vibrate && ((next&~previous)&LiveControls::Menu)) {
            XrHapticActionInfo hi{XR_TYPE_HAPTIC_ACTION_INFO};
            hi.action=pulse;
            XrHapticVibration vibration{XR_TYPE_HAPTIC_VIBRATION};
            vibration.duration=15000000; vibration.amplitude=.2f;
            vibration.frequency=XR_FREQUENCY_UNSPECIFIED;
            vibrate(session,&hi,reinterpret_cast<const XrHapticBaseHeader*>(&vibration));
        }
        previous=next;
        keys.store(next,std::memory_order_release);
    }
};

} // namespace detroitvr
