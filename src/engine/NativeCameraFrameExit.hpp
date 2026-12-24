#pragma once

namespace detroitvr {

// Abandon only mod-owned frame bookkeeping if the original call unwinds or
// exits before its normal finalization. No allocation or engine rollback.
class NativeCameraFrameExit {
public:
    using Abort=void (*)(void*) noexcept;
    NativeCameraFrameExit(void* context,Abort abort) noexcept : m_context(context),m_abort(abort) {}
    ~NativeCameraFrameExit() {if(m_abort) m_abort(m_context);}
    NativeCameraFrameExit(const NativeCameraFrameExit&)=delete;
    NativeCameraFrameExit& operator=(const NativeCameraFrameExit&)=delete;
    bool dismiss() noexcept {
        if(!m_abort) return false;
        m_abort=nullptr;return true;
    }
private:
    void* m_context{};
    Abort m_abort{};
};

} // namespace detroitvr
