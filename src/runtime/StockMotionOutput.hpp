#pragma once

#include "runtime/StockMotionDriver.hpp"
#include <Windows.h>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <utility>

namespace detroitvr::motion {

// Only release keys whose down event we actually delivered. If a user is
// already holding one of the controls, wait for another neutral sample.
struct OutputState {
    uint32_t owned{};
    template<class Sink>
    bool apply(Command command,Sink& sink) noexcept {
        bool ok=true;
        for(uint32_t k=1;k<=LastKey;k<<=1)
            if((owned&k) && !(command.down&k)) {
                if(sink.key(k,false)) owned&=~k;
                else ok=false;
            }
        if(!ok || !command.active()) return ok;
        if(!sink.allowed(owned)) return false;
        if(command.client.valid() && ((command.down&~Primary) || command.x || command.y ||
            (!(owned&Primary) && sink.busy(Primary)) || sink.busy(Secondary) ||
            !sink.point(command.client,command.down==Primary && !(owned&Primary)))) return false;
        for(uint32_t k=1;k<=LastKey;k<<=1)
            if((command.down&k) && !(owned&k)) {
                if(sink.busy(k) || !sink.key(k,true)) return false;
                owned|=k;
            }
        return !(command.x || command.y) || sink.move(command.x,command.y);
    }
};

struct GameWindow {
    HWND window{};
    static HWND foreground() noexcept {
        DWORD pid{};
        const auto w=GetForegroundWindow();
        return w && GetWindowThreadProcessId(w,&pid) && pid==GetCurrentProcessId() ? w : nullptr;
    }
    static int vk(uint32_t bit) noexcept {
        switch(bit) {
        case Forward:return 'W'; case Reverse:return 'S';
        case Left:return 'A'; case Right:return 'D';
        case Camera:return VK_CONTROL; case Focus:return VK_SHIFT; case Space:return VK_SPACE;
        case Primary:return VK_LBUTTON; case Secondary:return VK_RBUTTON;
        case MenuBack:return VK_ESCAPE;
        case Digit1:return '1'; case Digit2:return '2'; case Digit3:return '3'; case Digit4:return '4';
        case KeyQ:return 'Q'; case KeyE:return 'E';
        case KeyF:return 'F'; case KeyTab:return VK_TAB;
        default:return 0;
        }
    }
    static bool pressed(int code) noexcept {return (GetAsyncKeyState(code)&0x8000)!=0;}
    bool busy(uint32_t bit) const noexcept {return pressed(vk(bit));}
    bool allowed(uint32_t owned) const noexcept {
        return window && foreground()==window && !pressed(VK_MENU) && !pressed(VK_LWIN) && !pressed(VK_RWIN) &&
            ((owned&Camera) || !pressed(VK_CONTROL)) && ((owned&Focus) || !pressed(VK_SHIFT));
    }
    bool key(uint32_t bit,bool down) const noexcept {
        INPUT event{};
        if(bit==Primary || bit==Secondary) {
            event.type=INPUT_MOUSE;
            event.mi.dwFlags=bit==Primary ? (down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP) :
                                             (down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP);
        } else {
            event.type=INPUT_KEYBOARD;
            event.ki.wScan=WORD(MapVirtualKeyW(vk(bit),MAPVK_VK_TO_VSC));
            if(!event.ki.wScan) return false;
            event.ki.dwFlags=KEYEVENTF_SCANCODE|(down ? 0 : KEYEVENTF_KEYUP);
        }
        if(down && (!window || foreground()!=window)) return false;
        return SendInput(1,&event,sizeof(event))==1;
    }
    bool move(int x,int y) const noexcept {
        INPUT event{};
        event.type=INPUT_MOUSE;
        event.mi.dwFlags=MOUSEEVENTF_MOVE;
        event.mi.dx=x;
        event.mi.dy=y;
        return window && foreground()==window && SendInput(1,&event,sizeof(event))==1;
    }
    // Work in Detroit's client pixels, not in eye-texture or desktop
    // coordinates. Reject covered/off-screen points instead of clamping a
    // click onto another window. Check the real OS result before pressing.
    bool point(Point p,bool pressing) const noexcept {
        RECT client{};
        if(!p.valid() || !window || foreground()!=window || IsIconic(window) ||
           !GetClientRect(window,&client) || client.right<=1 || client.bottom<=1) return false;
        POINT dst{LONG(p.u*client.right),LONG(p.v*client.bottom)};
        if(!PtInRect(&client,dst) || !ClientToScreen(window,&dst) ||
           WindowFromPoint(dst)!=window || foreground()!=window) return false;
        POINT pos{};
        if(!GetCursorPos(&pos)) return false;
        if(pos.x!=dst.x || pos.y!=dst.y) {
            const int w=GetSystemMetrics(SM_CXVIRTUALSCREEN),h=GetSystemMetrics(SM_CYVIRTUALSCREEN);
            const int x=dst.x-GetSystemMetrics(SM_XVIRTUALSCREEN),y=dst.y-GetSystemMetrics(SM_YVIRTUALSCREEN);
            if(x<0 || y<0 || x>=w || y>=h) return false;
            INPUT event{};
            event.type=INPUT_MOUSE;
            event.mi.dwFlags=MOUSEEVENTF_MOVE|MOUSEEVENTF_ABSOLUTE|MOUSEEVENTF_VIRTUALDESK;
            event.mi.dx=LONG((65536LL*x+32768)/w);
            event.mi.dy=LONG((65536LL*y+32768)/h);
            if(foreground()!=window || SendInput(1,&event,sizeof(event))!=1) return false;
            // Hover can be asynchronous. A new click cannot: if Windows
            // hasn't placed the cursor yet, disarm rather than click blind.
            if(!pressing) return true;
            if(!GetCursorPos(&pos)) return false;
        }
        return foreground()==window && WindowFromPoint(pos)==window &&
            std::abs(pos.x-dst.x)<=1 && std::abs(pos.y-dst.y)<=1;
    }
};

// Never block the frame loop on the desktop's input queue. No references
// to a runtime/session escape to this worker. It owns its releases even if
// Detroit stops presenting or the session is torn down while walking.
class Output {
    using Clock=std::chrono::steady_clock;
    struct Job {
        std::mutex lock;
        std::condition_variable wake;
        Command next{};
        HWND target{};
        Clock::time_point deadline{};
        bool changed{},exit{},blocked{};
    };
    struct Start {std::shared_ptr<Job> job; HMODULE module;};
    std::shared_ptr<Job> job;

    static void CALLBACK run(PTP_CALLBACK_INSTANCE instance,void* arg) noexcept {
        using namespace std::chrono_literals;
        std::unique_ptr<Start> start{static_cast<Start*>(arg)};
        FreeLibraryWhenCallbackReturns(instance,start->module);
        (void)CallbackMayRunLong(instance);
        auto& j=*start->job;
        OutputState state;
        GameWindow game;
        std::unique_lock lock(j.lock);
        for(;;) {
            auto ready=[&]{return j.changed || j.exit;};
            if(state.owned) j.wake.wait_for(lock,8ms,ready);
            else j.wake.wait(lock,ready);
            const bool stop=j.exit;
            const bool stale=Clock::now()>=j.deadline;
            const auto window=j.target;
            const bool interrupted=state.owned && (stale || window!=game.window);
            auto command=stop || stale || interrupted ? Command{} : j.next;
            j.next.x=j.next.y=0;
            j.next.client={};
            j.changed=false;
            lock.unlock();
            if(!state.owned) game.window=window;
            const bool sent=state.apply(command,game);
            if(!sent || stop) {
                for(unsigned retry=0;state.owned && retry<3;++retry)
                    if(!state.apply({},game)) Sleep(1);
            }
            lock.lock();
            if(stop) return;
            if(!sent || interrupted || (stale && j.next.active())) {
                j.blocked=true;
                j.next={};
            }
        }
    }
public:
    ~Output(){stop();}
    static HWND foreground() noexcept {return GameWindow::foreground();}
    bool start() noexcept try {
        if(job) return false;
        auto start=std::make_unique<Start>();
        start->job=std::make_shared<Job>();
        static const int address{};
        if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,reinterpret_cast<LPCWSTR>(&address),&start->module))
            return false;
        job=start->job;
        auto* arg=start.release();
        if(TrySubmitThreadpoolCallback(run,arg,nullptr)) return true;
        FreeLibrary(arg->module);
        delete arg;
        job.reset();
        return false;
    } catch(...) {return false;}
    bool post(Command cmd,HWND target) noexcept {
        if(!job) return false;
        auto& j=*job;
        std::lock_guard lock(j.lock);
        if(std::exchange(j.blocked,false)) return false;
        if(!cmd.active() && !j.next.active()) return true;
        if(cmd.active() && !target) return false;
        if(j.changed && cmd.active() && j.target==target && j.next.down==cmd.down) {
            cmd.x=std::clamp(j.next.x+cmd.x,-160,160);
            cmd.y=std::clamp(j.next.y+cmd.y,-160,160);
        }
        j.next=cmd;
        if(target) j.target=target;
        j.deadline=Clock::now()+std::chrono::milliseconds(125);
        j.changed=true;
        j.wake.notify_one();
        return true;
    }
    void stop() noexcept {
        auto old=std::move(job);
        if(old) {
            std::lock_guard lock(old->lock);
            old->exit=true;
            old->wake.notify_one();
        }
    }
};

} // namespace detroitvr::motion
