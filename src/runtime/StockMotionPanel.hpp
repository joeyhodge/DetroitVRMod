#pragma once

#include "runtime/StockMotionDriver.hpp"
#include <span>

namespace detroitvr::motion {

// Filter in the plane of the submitted layer. Never extrapolate a missed
// ray or ease from an old menu to a different target after a tracking gap.
class RayFilter {
    Point last{};
    XrTime time{};
public:
    void clear() noexcept {*this={};}
    Point sample(Point p,XrTime now,float aspect) noexcept {
        if(!p.valid() || !(aspect>0)) {clear();return {};}
        if(last.valid() && now>time && now-time<100'000'000) {
            const float dx=p.u-last.u,dy=p.v-last.v;
            const float distance=std::hypot(dx*aspect,dy);
            const float dt=float(now-time)*1.e-9f;
            const float weight=distance<.0025f ? 0.f :
                distance>.08f ? 1.f : dt/(dt+.035f);
            p={last.u+dx*weight,last.v+dy*weight};
        }
        time=now;
        return last=p;
    }
};

// Write only to the HMD upload, never to the spectator or source pixels.
// The dot is separate from ImGui's cached image, so moving it doesn't
// require re-rasterizing the settings menu.
struct Reticle {
    int x{-1},y{-1},radius{};
    bool pressed{};
    bool operator==(const Reticle&) const = default;

    static Reticle at(Point point,XrRect2Di rect,bool down) noexcept {
        if(!point.valid() || rect.offset.x<0 || rect.offset.y<0 ||
           rect.extent.width<=0 || rect.extent.height<=0 ||
           rect.extent.width>INT32_MAX-rect.offset.x || rect.extent.height>INT32_MAX-rect.offset.y) return {};
        return {rect.offset.x+int(point.u*rect.extent.width),
                rect.offset.y+int(point.v*rect.extent.height),
                std::clamp(rect.extent.height/56,9,32),down};
    }

    void paint(std::span<uint8_t> rgba,uint32_t width,uint32_t height,bool bgra) const noexcept {
        if(radius<2 || radius>32 || x<0 || y<0 || uint32_t(x)>=width || uint32_t(y)>=height ||
           width>INT32_MAX-32 || height>INT32_MAX-32 || rgba.size()!=size_t(width)*height*4) return;
        for(int dy=-radius;dy<=radius;++dy) for(int dx=-radius;dx<=radius;++dx) {
            const int d=dx*dx+dy*dy;
            if(uint32_t(x+dx)>=width || uint32_t(y+dy)>=height || d>radius*radius) continue;
            const int r=radius;
            const bool center=16*d<=r*r;
            if(!center && 9*d>r*r && 4*d<r*r) continue;
            const bool ring=25*d>=9*r*r && 25*d<=16*r*r;
            auto* dest=rgba.data()+(size_t(y+dy)*width+x+dx)*4;
            dest[bgra ? 2 : 0]=center ? 255 : ring ? (pressed ? 255 : 40) : 8;
            dest[1]=center ? 255 : ring ? (pressed ? 160 : 235) : 12;
            dest[bgra ? 0 : 2]=center ? 255 : ring ? (pressed ? 35 : 255) : 18;
            dest[3]=255;
        }
    }
};

// Detroit's own panel is a mouse surface, not the ImGui row selector.
// Require deliberate input before moving the OS cursor. Hand motion alone
// never takes over the game until the selected grip is held.
class PanelDriver {
    XrTime time{},last_use{};
    bool armed{},aiming{};
    uint32_t held{};
    Point cursor{.5f,.5f};
    RayFilter ray{};
public:
    void cancel() noexcept {*this={};}
    Point visible() const noexcept {return last_use ? cursor : Point{};}
    bool dragging() const noexcept {return held==Primary;}

    Command sample(const Frame& frame,const StockMotionOptions& opt,const Surface& surface) noexcept {
        const auto now=frame.time;
        if(now<=0 || !opt.valid() || surface.epoch!=frame.epoch ||
           surface.page!=LiveControls::Page::Count ||
           !(surface.size.width>0 && surface.size.height>0) ||
           surface.panel.extent.width<=0 || surface.panel.extent.height<=0) {
            cancel();return {};
        }
        if(now<=time || now-time>125'000'000) cancel();
        const float dt=std::min(.05f,float(now-time)*1.e-9f);
        time=now;
        const float dead=.1f*opt.deadzone;
        const unsigned aim=opt.pointer==2 ? 0u : 1u;
        const auto& hand=frame.hands[aim];
        const auto& other=frame.hands[1-aim];
        const bool point=opt.pointer && hand.squeeze;
        XrVector2f stick{};
        float tilt{};
        for(const auto& h:frame.hands) {
            if(h.click || !(std::abs(h.stick.x)<=1 && std::abs(h.stick.y)<=1 &&
               h.trigger>=0 && h.trigger<=1)) {cancel();return {};}
            const float n=std::hypot(h.stick.x,h.stick.y);
            if(n>tilt) {tilt=n;stick=h.stick;}
        }
        if(!armed) {
            armed=tilt<=dead && !point && hand.trigger<.28f && other.trigger<.28f;
            return {};
        }
        if((hand.trigger>.3f && other.trigger>.3f) || (point!=aiming && held)) {
            cancel();return {};
        }
        if(!point) ray.clear();
        if(!point && !held && now-last_use>5'000'000'000) last_use=0;
        const bool shown=last_use && point==aiming;
        aiming=point;
        const float aspect=surface.size.width/surface.size.height;
        const Point before=cursor;
        if(point) {
            const auto hit=ray.sample(surface.project(frame,aim),now,aspect);
            if(!hit.valid()) {
                last_use=0;
                if(held || hand.trigger>.3f) cancel();
                return {};
            }
            cursor=hit;
        } else if(tilt>dead) {
            const float t=(std::min(tilt,1.f)-dead)/(1.f-dead);
            const float distance=dt*(.20f*t+1.05f*t*t)/tilt;
            cursor.u=std::clamp(cursor.u+stick.x*distance/aspect,.002f,.998f);
            cursor.v=std::clamp(cursor.v-stick.y*distance,.002f,.998f);
        }
        const bool use=hand.trigger>(held==Primary ? .35f : .72f);
        const bool back=other.trigger>(held==MenuBack ? .35f : .72f);
        if(use && !shown) {cancel();return {};} // never click an invisible or just-acquired point
        Command cmd;
        cmd.down=back ? MenuBack : use ? Primary : 0u;
        if(cmd.down && !held) cmd.feedback=uint8_t(1u<<(back ? 1-aim : aim));
        if(use && !held) cursor=before; // select the point shown before the squeeze
        if(!back && (point || tilt>dead || use)) {
            last_use=now;
            if(!shown || cursor!=before || use) cmd.client=cursor;
        }
        held=cmd.down;
        return cmd;
    }
};

} // namespace detroitvr
