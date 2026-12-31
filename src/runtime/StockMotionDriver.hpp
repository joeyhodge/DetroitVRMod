#pragma once

#include "runtime/LiveControls.hpp"
#include <openxr/openxr.h>
#include <glm/gtc/quaternion.hpp>
#include <array>
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace detroitvr::motion {

inline glm::quat rotation(const XrPosef& p) noexcept {
    const auto& q=p.orientation;
    return glm::normalize(glm::quat{q.w,q.x,q.y,q.z});
}
inline glm::vec3 position(const XrPosef& p) noexcept {
    return {p.position.x,p.position.y,p.position.z};
}
inline bool finite_pose(const XrPosef& p) noexcept {
    const auto& q=p.orientation;
    const float n=q.w*q.w+q.x*q.x+q.y*q.y+q.z*q.z;
    return n>.98f && n<1.02f && glm::length(position(p))<10000.f;
}
inline bool tracked(const XrSpaceLocation& location) noexcept {
    constexpr auto needed=XR_SPACE_LOCATION_POSITION_VALID_BIT|XR_SPACE_LOCATION_ORIENTATION_VALID_BIT|
        XR_SPACE_LOCATION_POSITION_TRACKED_BIT|XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT;
    return (location.locationFlags&needed)==needed && finite_pose(location.pose);
}

struct Hand {
    XrPosef aim{}, grip{};
    bool aimed{}, held{};
    XrVector2f stick{};
    float trigger{};
    bool squeeze{}, click{};
    // Logical X/Y/A/B. Frame has all four on the right; Touch splits them.
    std::array<bool,4> face{};
};

struct Frame {
    Hand hands[2]{};
    XrPosef head{};
    XrTime time{};
    uint64_t epoch{};
    bool head_valid{};
    std::array<bool,5> auxiliaries{}; // Frame left D-pad and View
};

enum class Content { None, Panel, World };

// Normalized coordinates relative to the displayed quad, not to the desktop.
struct Point {
    float u{-1},v{-1};
    bool valid() const noexcept {return u>=0 && u<1 && v>=0 && v<1;}
    bool operator==(const Point&) const = default;
};

// Origin and extent describe the submitted layer, not the desktop window.
// A pause panel has the menu inside it; an independent settings layer is
// already cropped. The two use the same logical ImGui coordinates.
struct Surface {
    LiveControls::Page page{LiveControls::Page::Count};
    XrPosef pose{};
    XrExtent2Df size{};
    XrRect2Di panel{},menu{};
    bool view_locked{};
    uint64_t epoch{};
    Point project(const Frame& frame,unsigned hand) const noexcept {
        if(epoch!=frame.epoch || hand>1 ||
            !(size.width>0 && size.height>0) || !finite_pose(pose) ||
            panel.extent.width<=0 || panel.extent.height<=0) return {};
        const auto& pointer=frame.hands[hand];
        if(!pointer.aimed || !finite_pose(pointer.aim)) return {};
        auto origin=position(pointer.aim);
        auto ray=rotation(pointer.aim)*glm::vec3{0,0,-1};
        if(view_locked) {
            if(!frame.head_valid) return {};
            const auto local=glm::conjugate(rotation(frame.head));
            origin=local*(origin-position(frame.head));
            ray=local*ray;
        }
        const auto inverse=glm::conjugate(rotation(pose));
        origin=inverse*(origin-position(pose));
        ray=inverse*ray;
        if(ray.z>=-.01f || origin.z<=0.f) return {};
        const auto hit=origin-ray*(origin.z/ray.z);
        const Point point{.5f+hit.x/size.width,.5f-hit.y/size.height};
        return point.valid() ? point : Point{};
    }
    LiveControls::Pointer target(Point point) const noexcept {
        if(!point.valid() || menu.extent.width<=0 || menu.extent.height<=0) return {};
        const float x=point.u*panel.extent.width+panel.offset.x;
        const float y=point.v*panel.extent.height+panel.offset.y;
        return LiveControls::target(page,(x-menu.offset.x)/menu.extent.width,(y-menu.offset.y)/menu.extent.height);
    }
    LiveControls::Pointer intersect(const Frame& frame,unsigned hand) const noexcept {
        return target(project(frame,hand));
    }
};

enum Key : uint32_t {
    Forward=1, Reverse=2, Left=4, Right=8, Camera=16, Focus=32, Space=64, Primary=128, Secondary=256,
    MenuBack=512, Digit1=1024, Digit2=2048, Digit3=4096, Digit4=8192,
    KeyQ=16384, KeyE=32768, KeyF=65536, KeyTab=131072, LastKey=KeyTab
};
struct Command {
    uint32_t down{};
    int x{},y{};
    uint8_t feedback{};
    Point client{};
    bool active() const noexcept {return down || x || y || client.valid();}
};

// Pure controller-to-game mapping. No Win32 calls or headset I/O. Discard
// discontinuities instead of turning a recenter into a long mouse swipe.
class Driver {
    using Options=StockMotionOptions;
    Options options{};
    uint64_t epoch{};
    XrTime time{};
    uint32_t held{}, buttons{};
    bool armed{};
    bool choiceMode{},neutralLook{},turnLatched{};
    int direction{-1};
    // Aliases (e.g. S and walking backwards) share one physical key.
    static uint32_t choice_key(int8_t binding) noexcept {
        switch(binding) {
        case Options::One:return Digit1;
        case Options::Two:return Digit2;
        case Options::Three:return Digit3;
        case Options::Four:return Digit4;
        case Options::Q:return KeyQ;
        case Options::E:return KeyE;
        case Options::S:return Reverse;
        case Options::W:return Forward;
        case Options::A:return Left;
        case Options::D:return Right;
        case Options::F:return KeyF;
        case Options::Tab:return KeyTab;
        case Options::Space:return Space;
        default:return 0;
        }
    }
    glm::vec2 remainder{};
    struct Gesture {
        int owner{-1};
        glm::quat basis{1,0,0,0};
        glm::vec3 start{},last{};
        glm::vec2 sent{};
        bool engaged{};
    } use,inspect;

    static bool valid(const Hand& h) noexcept {
        return h.aimed && h.held && finite_pose(h.aim) && finite_pose(h.grip) &&
            std::abs(h.stick.x)<=1 && std::abs(h.stick.y)<=1 && h.trigger>=0 && h.trigger<=1;
    }

    static bool gesture(Gesture& g,int hand,const Frame& frame,int gain,bool pointing,
                        glm::vec2& pixels,uint8_t& feedback) noexcept {
        if(hand<0 || !gain) {g={};return true;}
        const auto& h=frame.hands[hand];
        const auto v=pointing ? rotation(h.aim)*glm::vec3{0,0,-1} : position(h.grip);
        if(g.owner!=hand) {
            g={};
            g.owner=hand;
            g.basis=glm::conjugate(rotation(frame.head));
            g.start=g.last=v;
            return true;
        }
        if(glm::distance(v,g.last)>(pointing ? .70f : .24f)) return false;
        g.last=v;
        const auto shift=g.basis*(v-g.start);
        const auto mapped=glm::vec2{shift.x,-shift.y};
        const float minimum=pointing ? .009f : .008f;
        if(!g.engaged && glm::length(mapped)<minimum) return true;
        if(!g.engaged) {
            g.engaged=true;
            feedback|=uint8_t(1<<hand);
        }
        const auto delta=mapped-g.sent;
        if(glm::length(delta)>(pointing ? .0012f : .0008f)) {
            pixels+=delta*float(gain)*(pointing ? 530.f : 1600.f);
            g.sent=mapped;
        }
        return true;
    }
public:
    void cancel() noexcept {*this={};}
    Command sample(const Frame& frame,const Options& opt,bool enabled) noexcept {
        if(!enabled || !opt.valid() || !frame.head_valid || !finite_pose(frame.head) || frame.time<=0 ||
           !valid(frame.hands[0]) || !valid(frame.hands[1])) {cancel();return {};}
        if(options!=opt || epoch!=frame.epoch || frame.time<=time || frame.time-time>125'000'000) cancel();
        const float dt=std::min(.05f,float(frame.time-time)*1.e-9f);
        epoch=frame.epoch;
        time=frame.time;
        options=opt;
        const float dead=.1f*opt.deadzone;
        if(!armed) {
            if(std::find(frame.auxiliaries.begin(),frame.auxiliaries.end(),true)!=frame.auxiliaries.end()) return {};
            for(auto& h:frame.hands)
                if(h.click || h.squeeze || std::find(h.face.begin(),h.face.end(),true)!=h.face.end() || h.trigger>.28f ||
                   std::hypot(h.stick.x,h.stick.y)>dead) return {};
            armed=true;
            return {};
        }
        Command cmd;
        int grab=-1,point=-1;
        bool choices=false;
        uint32_t next{};
        for(unsigned i=0;i<4;++i) {
            const auto& h=frame.hands[i%2];
            const auto bit=1u<<i;
            if(h.click) {cancel();return {};}
            if(i<2 ? h.trigger<((buttons&bit) ? .35f : .72f) : !h.squeeze) continue;
            next|=bit;
            if(opt.bindings[i]!=Options::Disabled && !(buttons&bit)) cmd.feedback|=uint8_t(1<<(i%2));
            switch(opt.bindings[i]) {
            case Options::Use: cmd.down|=Primary;grab=int(i%2);break;
            case Options::Inspect: cmd.down|=Secondary;point=int(i%2);break;
            case Options::Switch: cmd.down|=Camera;break;
            case Options::Focus: cmd.down|=Focus;break;
            case Options::Choices: choices=true;break;
            default: cmd.down|=choice_key(opt.bindings[i]); break;
            }
        }
        auto walk=frame.hands[opt.swap_sticks].stick;
        if(opt.relative) {
            const auto aim=glm::conjugate(rotation(frame.head))*rotation(frame.hands[opt.swap_sticks].aim)*glm::vec3{0,0,-1};
            const float len=std::hypot(aim.x,aim.z);
            // An almost vertical controller has no stable yaw. Never turn a
            // small wrist wobble into a reverse movement.
            if(len<.25f) walk={};
            else walk={(-walk.x*aim.z+walk.y*aim.x)/len,(-walk.x*aim.x-walk.y*aim.z)/len};
        }
        const auto look=frame.hands[1-opt.swap_sticks].stick;
        // Controllers without X/Y/A/B can use a configurable modifier and
        // the look stick. Latch the first direction until it returns to centre.
        const float excursion=std::max(std::abs(look.x),std::abs(look.y));
        if(std::abs(look.x)<.30f) turnLatched=false;
        else if(choices || grab>=0 || point>=0 || neutralLook) turnLatched=true;
        if(choices!=choiceMode) {
            choiceMode=choices;
            neutralLook=true;
            direction=-1;
            remainder={};
        }
        if(excursion<.30f) {neutralLook=false;direction=-1;}
        if(choices && !neutralLook && direction<0 && excursion>.72f)
            direction=std::abs(look.x)>std::abs(look.y) ? (look.x<0 ? 0 : 3) : (look.y>0 ? 1 : 2);
        for(int i=0;i<4;++i) {
            const bool right=frame.hands[1].face[i];
            if(!right && !frame.hands[0].face[i] && i!=direction) continue;
            const auto key=choice_key(opt.face[i]);
            const auto bit=16u<<i;
            next|=bit;
            cmd.down|=key;
            if(key && !(buttons&bit)) cmd.feedback|=uint8_t(1u<<(direction==i ? 1-opt.swap_sticks : int(right)));
        }
        constexpr Key aux[]{KeyQ,KeyE,KeyF,Space,KeyTab};
        for(unsigned i=0;i<std::size(aux);++i) if(frame.auxiliaries[i]) {
            cmd.down|=aux[i];
            next|=256u<<i;
            if(!(buttons&(256u<<i))) cmd.feedback|=1;
        }
        // Do not turn the camera modifier into an application shortcut.
        if(cmd.down&Camera) cmd.down&=~(KeyTab|KeyF);
        buttons=next;
        const auto step=[&](float value,Key key) {
            if(value>dead*((held&key) ? .77f : 1.f)) cmd.down|=key;
        };
        step(walk.y,Forward); step(-walk.y,Reverse);
        step(walk.x,Right); step(-walk.x,Left);
        glm::vec2 delta{};
        // While dragging, don't add a simultaneous investigation or stick
        // delta. Re-anchor the inspection ray when the trigger is released.
        if(!gesture(use,grab,frame,opt.drag,false,delta,cmd.feedback) ||
           !gesture(inspect,grab>=0 ? -1 : point,frame,opt.pointing,true,delta,cmd.feedback)) {
            cancel();return {};
        }
        if(!choices && !neutralLook && (grab<0 || !opt.drag) && (point<0 || !opt.pointing)) {
            const float n=std::hypot(look.x,look.y);
            if(n>dead && opt.turn) {
                const float speed=(std::min(1.f,n)-dead)/(1.f-dead);
                delta=glm::vec2{look.x,opt.invert ? look.y : -look.y}*(dt*450.f*opt.turn*speed*speed/n);
                if(opt.snap) {
                    delta.x=0;
                    if(!turnLatched && std::abs(look.x)>.75f && std::abs(look.x)>std::abs(look.y)) {
                        turnLatched=true;
                        delta.x=std::copysign(float(opt.snap*48),look.x);
                        cmd.feedback|=uint8_t(1u<<(1-opt.swap_sticks));
                    }
                }
            }
        }
        const auto amount=glm::clamp(delta+remainder,glm::vec2{-160.f},glm::vec2{160.f});
        cmd.x=int(std::round(amount.x));
        cmd.y=int(std::round(amount.y));
        remainder=amount-glm::vec2{float(cmd.x),float(cmd.y)};
        held=cmd.down;
        return cmd;
    }
};

} // namespace detroitvr::motion
