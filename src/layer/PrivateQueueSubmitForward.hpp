#pragma once

#include <vulkan/vulkan.h>

namespace detroitvr {

// The imported entry owns the recorder transaction. It may or may not call
// back through the Vulkan layer. Only the device-side call may substitute a
// private command buffer: it was allocated below the application's layers.
class PrivateQueueSubmitForward {
public:
    struct Args {
        VkQueue queue;
        uint32_t count;
        const VkSubmitInfo* submits;
        VkFence fence;
        bool operator==(const Args&) const = default;
        VkResult send(PFN_vkQueueSubmit fn) const {
            return fn ? fn(queue,count,submits,fence) : VK_ERROR_INITIALIZATION_FAILED;
        }
    };
    struct Outcome {
        VkResult application, execution;
        bool consistent;
    };

    template<class DeviceCall>
    static Outcome submit(const Args& args, PFN_vkQueueSubmit app, PFN_vkQueueSubmit next, DeviceCall& device_call) {
        if (!app) {
            const auto result=device_call(next);
            return {result,result,true};
        }
        PrivateQueueSubmitForward scope{args,&device_call,[](void* p,PFN_vkQueueSubmit fn) {
            return (*static_cast<DeviceCall*>(p))(fn);
        }};
        const auto result=args.send(app);
        return {result,scope.seen ? scope.executed : result,
            !scope.ambiguous && (!scope.seen || result==scope.executed)};
    }

    static bool active() {return current!=nullptr;}
    static VkResult downstream(const Args& args,PFN_vkQueueSubmit next) {
        auto& scope=*current;
        if (!next || scope.seen || scope.ambiguous || !(args==scope.args)) {
            // An overlay may insert work or unwrap handles. Preserve that call
            // verbatim but do not certify that it was our recorded submission.
            scope.ambiguous=true;
            return args.send(next);
        }
        scope.seen=true;
        scope.executed=scope.invoke(scope.context,next);
        return scope.executed;
    }
private:
    using Invoke=VkResult(*)(void*,PFN_vkQueueSubmit);
    PrivateQueueSubmitForward(Args a,void* ctx,Invoke f) : args(a), context(ctx), invoke(f), previous(current) {current=this;}
    ~PrivateQueueSubmitForward() {current=previous;}
    PrivateQueueSubmitForward(const PrivateQueueSubmitForward&)=delete;
    Args args;
    void* context;
    Invoke invoke;
    PrivateQueueSubmitForward* previous;
    VkResult executed{VK_ERROR_INITIALIZATION_FAILED};
    bool seen{},ambiguous{};
    inline static thread_local PrivateQueueSubmitForward* current{};
};
}
