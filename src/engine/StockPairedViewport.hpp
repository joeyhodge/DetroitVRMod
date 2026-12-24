#pragma once

#include "common/QuanticCameraPacket.hpp"
#include "runtime/CameraRenderIdentity.hpp"

#include <array>
#include <cstring>
#include <mutex>
#include <optional>
#include <span>

namespace detroitvr {

// Simulator experiment. The upload observer has checked both B28 rows against
// their camera packet and the actual mapped write. Keep only active matrices,
// never padding, pointers or unpopulated second lanes. The original rendering
// and its admission to XR do not depend on this sample.
class StockPairedViewport {
public:
    static constexpr size_t stride=stereo::kQuanticViewportStride;
    static_assert(stride==400);
    using Packed=std::array<std::byte,stride*2>;
    struct Key {
        uint64_t schedule{},pair{},cut{};
        CameraFrameKey frame{};
        bool operator==(const Key&) const = default;
    };
    static bool sample(uint64_t pair) noexcept {
        return pair && pair<=3600 && pair%360==0;
    }
    void observe(unsigned eye,Key key,std::span<const std::byte> data) {
        if(eye>1 || !key.schedule || !key.cut || !sample(key.pair) || data.size()!=2*stride) return;
        std::scoped_lock lock(m_mutex);
        if(!eye) {
            m_left=key;
            m_right={};
            m_rows={};
        } else if(m_left.schedule!=key.schedule || m_left.cut!=key.cut || m_left.pair!=key.pair ||
            m_left.frame.frontend!=key.frame.frontend || m_left.frame.backend!=key.frame.backend ||
            m_left.frame.lifetime!=key.frame.lifetime || m_left.frame.scope>=key.frame.scope ||
            m_left.frame.engine_frame+1!=key.frame.engine_frame || m_right.schedule) {
            m_left={};
            return;
        }
        for(size_t offset:{size_t(0),stride}) {
            // Native compute has one reset word for the two lanes.
            const auto shift=data[offset+384];
            if(eye && m_rows[offset+384]!=shift) { m_left={};return; }
            m_rows[offset+384]=shift;
            for(size_t field:{0,128,256})
                std::memcpy(m_rows.data()+offset+field+eye*64,data.data()+offset+field,64);
        }
        if(eye) m_right=key;
    }
    bool take(const Key& left,const Key& right,Packed& rows) {
        std::scoped_lock lock(m_mutex);
        if(!left.schedule || !right.schedule || m_left!=left || m_right!=right) return false;
        rows=m_rows;
        m_left=m_right={};
        return true;
    }
    static StockPairedViewport& recorder() {
        static StockPairedViewport capture;
        return capture;
    }
private:
    std::mutex m_mutex;
    Key m_left{},m_right{};
    Packed m_rows{};
};

} // namespace detroitvr
