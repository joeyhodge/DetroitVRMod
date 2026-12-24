#include "engine/HeadTrackingMouseBridge.hpp"

#include "common/Log.hpp"
#include "runtime/OpenXRRuntime.hpp"

#include <Windows.h>

#include <cmath>

namespace detroitvr {

void HeadTrackingMouseBridge::apply(OpenXRRuntime& runtime, float sensitivity) {
    DWORD foreground_process{};
    const auto foreground = GetForegroundWindow();
    if (foreground == nullptr || GetWindowThreadProcessId(foreground, &foreground_process) == 0 ||
        foreground_process != GetCurrentProcessId()) {
        reset();
        return;
    }

    float yaw{};
    float pitch{};
    if (!runtime.consume_head_rotation_delta(yaw, pitch)) {
        return;
    }

    const auto dx = static_cast<LONG>(std::lround(-yaw * sensitivity));
    const auto dy = static_cast<LONG>(std::lround(-pitch * sensitivity));
    if (dx == 0 && dy == 0) {
        return;
    }

    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = MOUSEEVENTF_MOVE;
    input.mi.dx = dx;
    input.mi.dy = dy;
    if (SendInput(1, &input, sizeof(input)) != 1) {
        return;
    }

    if (!m_logged) {
        m_logged = true;
        log::write(log::Level::Info, "DetroitVR is routing the OpenXR head-pose diagnostic through Detroit mouse camera input");
    }
}

void HeadTrackingMouseBridge::reset() {
    m_logged = false;
}

} // namespace detroitvr
