#pragma once

namespace detroitvr {

class OpenXRRuntime;

class HeadTrackingMouseBridge {
public:
    void apply(OpenXRRuntime& runtime, float sensitivity);
    void reset();

private:
    bool m_logged{};
};

} // namespace detroitvr
