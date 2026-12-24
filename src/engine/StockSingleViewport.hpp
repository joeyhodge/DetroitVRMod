#pragma once

#include "engine/StockPairedViewport.hpp"

#include <cmath>

namespace detroitvr {

// Build both lanes at the first camera's publication. The next render tick
// is a comparison oracle only, never an input to this GPU packet.
class StockSingleViewport {
    using Matrix=stereo::Matrix4;
    using Pair=StockPairedViewport;
    using Packed=Pair::Packed;
    using Key=Pair::Key;
public:
    struct Sample {
        Key key{};
        Packed rows{};
        bool continued{};
        std::array<Matrix,2> projection{};
    };
    static StockSingleViewport& recorder() {
        static StockSingleViewport recorder;
        return recorder;
    }
    static bool close(const Packed& a,const Packed& b) {
        for(size_t i:{size_t{},Pair::stride}) {
            if(std::memcmp(a.data()+i+384,b.data()+i+384,4)) return false;
            for(size_t offset=0;offset<384;offset+=64)
                if(!match(a.data()+i+offset,b.data()+i+offset)) return false;
        }
        return true;
    }
    bool publish(Key key,const stereo::PrivateCameraFamily& family,bool reset,const Packed& records) {
        std::scoped_lock lock(m_mutex);
        const auto& now=key.frame;
        const auto& prev=m_key.frame;
        const bool sampled=Pair::sample(key.pair);
        const auto at=(key.pair/360)%m_slots.size();
        // Never reuse a previous successful publication if a rescheduled
        // copy of this sample was rejected before it reached the GPU.
        if(sampled) m_slots[at].reset();
        const auto reject=[&](const char* reason) {
            if(sampled) m_misses[at]={key,reason};
            return false;
        };
        if(!key.pair || !key.cut || !key.schedule || !now.frontend || !now.lifetime ||
           !now.backend || !now.scope || !now.engine_frame) return reject("identity");
        const bool contiguous=!reset && m_key.cut==key.cut && m_key.schedule<key.schedule &&
            m_key.pair<key.pair && prev.frontend==now.frontend && prev.lifetime==now.lifetime &&
            prev.backend==now.backend && prev.scope<now.scope && now.engine_frame>prev.engine_frame &&
            now.engine_frame-prev.engine_frame==2;
        Packed packet{};
        for(size_t i:{size_t{},Pair::stride}) {
            // Viewports::records is the CPU table, not the B28 upload.
            // 3427B0 zero-extends one byte at +384 and ignores the other
            // 15 bytes. Match quantic_viewport_upload_matches exactly.
            const auto shift=records[i+384];
            if(shift>std::byte{1}) return reject("reset-byte");
            packet[i+384]=shift;
            for(size_t e=0;e<2;++e) {
                const auto& eye=family.eyes[e];
                const auto& vp=i ? eye.unjittered_view_projection : eye.view_projection;
                auto out=packet.data()+i+64*e;
                std::memcpy(out,vp.data(),64);
                std::memcpy(out+128,contiguous ? m_rows.data()+i+64*e : out,64);
                std::memcpy(out+256,eye.view.data(),64);
                if(!match(out,out) || !match(out+256,out+256)) return reject("nonfinite");
            }
            // An independent paired culling plan must reproduce the actual
            // desktop lane before the candidate can borrow a model table.
            if(!match(packet.data()+i,records.data()+i)) return reject(i ? "clean-vp" : "jitter-vp");
            if(!match(packet.data()+i+256,records.data()+i+256)) return reject("view");
        }
        m_key=key;
        m_rows=packet;
        if(!sampled) return true;
        for(size_t i:{size_t{},Pair::stride})
            if(!match(packet.data()+i+128,records.data()+i+128))
                return reject(contiguous ? "previous-vp" : (reset ? "cut-history" : "noncontiguous-history"));
        m_misses[at]={};
        m_slots[at]=Sample{key,packet,contiguous,{family.eyes[0].projection,family.eyes[1].projection}};
        return true;
    }
    std::optional<Sample> find(CameraFrameKey frame) {
        std::scoped_lock lock(m_mutex);
        for(const auto& entry:m_slots) if(entry && entry->key.frame==frame) return entry;
        return {};
    }
    std::optional<bool> check(Key key,const Packed& reference,const char** miss=nullptr) {
        std::scoped_lock lock(m_mutex);
        if(miss) *miss=nullptr;
        for(auto& entry:m_slots) if(entry && entry->key==key) {
            const bool matched=close(entry->rows,reference);
            entry.reset();
            return matched;
        }
        if(miss) {
            *miss="no-publication";
            for(const auto& m:m_misses) if(m.reason && m.key==key) *miss=m.reason;
        }
        return {};
    }
private:
    static bool match(const std::byte* actual,const std::byte* expected) {
        Matrix a,b;
        static_assert(sizeof(Matrix)==64);
        std::memcpy(a.data(),actual,64);
        std::memcpy(b.data(),expected,64);
        for(size_t i=0;i<a.size();++i)
            if(!std::isfinite(a[i]) || !std::isfinite(b[i]) ||
               std::abs(a[i]-b[i])>0.00003f+0.000003f*std::abs(b[i])) return false;
        return true;
    }
    std::mutex m_mutex;
    Key m_key{};
    Packed m_rows{};
    std::array<std::optional<Sample>,2> m_slots;
    struct Miss { Key key{}; const char* reason{}; };
    std::array<Miss,2> m_misses;
};

} // namespace detroitvr
