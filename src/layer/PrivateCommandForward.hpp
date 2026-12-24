#pragma once

#include <tuple>
#include <type_traits>
#include <vulkan/vulkan.h>

namespace detroitvr {
// Track the application's call once even if its import re-enters our device
// layer. State belongs to one thread and one Vulkan command, not its typedef.
template<auto Command> struct PrivateCommandForward;
template<class R,class... A,R(VKAPI_PTR *Command)(A...)>
struct PrivateCommandForward<Command> {
    using Fn=decltype(Command);
    using Args=std::tuple<A...>;
    struct Call {
        Args args;
        Fn resolved_next{};
        bool seen{},ambiguous{},outer_records{};
        VkResult result{VK_SUCCESS};
        Call* previous;
        explicit Call(Args a) : args(a),previous(active) {active=this;}
        ~Call() {active=previous;}
        Call(const Call&)=delete;
    };
    inline static thread_local Call* active{};
    // Metadata fallback for an import without a known downstream device entry.
    static R VKAPI_CALL already_forwarded(A...) {
        if constexpr(!std::is_void_v<R>) return active->result;
    }
    template<class Body,class Reject>
    static R observe_import(Fn original,Body body,Reject reject,A... args) {
        Call frame{Args{args...}};
        if constexpr(std::is_void_v<R>) {
            original(args...);
            if(frame.ambiguous) reject();
            else if(!frame.seen) body(&already_forwarded,true);
        } else {
            const R result=original(args...);
            if(frame.ambiguous || (frame.seen && frame.result!=result)) reject();
            else if(!frame.seen) {frame.result=result;body(&already_forwarded,true);}
            return result;
        }
    }
    template<class Body,class Reject>
    static R observe_callback(Fn next,Body body,Reject reject,A... args) {
        auto& frame=*active;
        if(frame.outer_records) return downstream(next,args...);
        if(frame.seen || frame.args!=Args{args...} || !next) {
            frame.ambiguous=true;
            reject();
            return downstream(next,args...);
        }
        frame.seen=true;
        if constexpr(std::is_void_v<R>) body(next,false);
        else return frame.result=body(next,false);
    }
    struct Outer {
        Fn app, next;
        Outer* previous;
        bool ambiguous{};
        Outer(Fn fn,Fn lower):app(fn),next(lower),previous(outer) {outer=this;}
        ~Outer() {outer=previous;}
    };
    inline static thread_local Outer* outer{};
    static R VKAPI_CALL emit(A... args) {
        auto& owner=*outer;
        Call frame{Args{args...}};
        frame.outer_records=true;
        frame.resolved_next=owner.next;
        if constexpr(std::is_void_v<R>) {
            owner.app(args...);
            owner.ambiguous|=frame.ambiguous;
        } else {
            const auto result=owner.app(args...);
            owner.ambiguous|=frame.ambiguous || (frame.seen && frame.result!=result);
            return result;
        }
    }
    // Record around the real call, never after the draw. Compare re-entry
    // against the arguments actually emitted (e.g. the redirected UI pass).
    template<class Body,class Reject>
    static R record_import(Fn original,Body body,Reject reject,Fn resolved_next=nullptr) {
        Outer frame(original,resolved_next);
        if constexpr(std::is_void_v<R>) {
            body(&emit,false);
            if(frame.ambiguous) reject();
        } else {
            const auto result=body(&emit,false);
            if(frame.ambiguous) reject();
            return result;
        }
    }
    static R downstream(Fn next,A... args) {
        auto& frame=*active;
        frame.ambiguous|=frame.seen || frame.args!=Args{args...} || !next;
        frame.seen=true;
        if constexpr(std::is_void_v<R>) { if(next) next(args...); }
        else return frame.result=next ? next(args...) : VK_ERROR_INITIALIZATION_FAILED;
    }
    template<class Reject>
    static R imported(Fn original,Reject reject,A... args,Fn resolved_next=nullptr) {
        Call frame{Args{args...}};
        frame.resolved_next=resolved_next;
        if constexpr(std::is_void_v<R>) {
            original(args...);
            if(frame.ambiguous) reject();
        } else {
            const auto result=original(args...);
            if(frame.ambiguous || (frame.seen && frame.result!=result)) reject();
            return result;
        }
    }
};
}
