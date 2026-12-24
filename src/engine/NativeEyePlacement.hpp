#pragma once

#include "NativeCullingScratch.hpp"
#include "NativeCameraPreparation.hpp"

#include <cstring>

namespace detroitvr {

// The original camera is still the engine's resource owner. Supply only the
// changed culling outputs, verified stock matrices and two world operands. Never substitute
// an engine component, settings object, node, or scene/resource pointer.
class NativeEyePlacement {
public:
    struct Key {
        uint64_t camera{}, component{}, settings{}, thread{}, preparation{}, pose{}, schedule{};
        uint32_t frame{}, eye{};
        bool operator==(const Key&) const = default;
    };

    template<class Read, class Write>
    bool publish(Key key, const NativeCullingScratch& scratch, Read read, Write write,
        const StockRenderBank* bank=nullptr) noexcept {
        const auto* data=scratch.result();
        if(m_phase!=Phase::Empty || !data || !key.camera || !key.component || !key.settings || !key.thread ||
            !key.preparation || !key.pose || !key.schedule || !key.frame || key.eye>1 ||
            key.camera>UINT64_MAX-0x1490 || key.component>UINT64_MAX-0x560)
            return reject();
        float scale{};
        if(!read(key.component+0x1a8,&scale,sizeof(scale)) || scale!=1.f) return reject();
        // The original suffix publishes +300/+340 onto the viewport.
        struct Patch {
            uint64_t address;
            const void* value;
            size_t size;
            std::array<std::byte,sizeof(stereo::QuanticCullingFrustum)> saved{};
        };
        std::array<Patch,12> edits{
            Patch{key.component+0x19c,&data->vertical_fov,sizeof(float)},
            Patch{key.component+0x1a4,&data->aspect,sizeof(float)},
            Patch{key.component+0x300,data->projection.data(),sizeof(data->projection)},
            Patch{key.component+0x340,data->view.data(),sizeof(data->view)},
            Patch{key.component+0x410,data->alternate_projection.data(),sizeof(data->alternate_projection)},
            Patch{key.component+0x470,data->component_frustum.values.data(),sizeof(data->component_frustum)},
            Patch{key.camera+0x13a0,data->primary_frustum.values.data(),sizeof(data->primary_frustum)},
        };
        size_t count=7;
        for(size_t n{};n<count;++n)
            if(!read(edits[n].address,edits[n].saved.data(),edits[n].size)) return reject();
        if(bank) {
            if(bank->eye!=key.eye || bank->before[4]!=bank->after[4]) return reject();
            // All six sources must still be the exact bank observed at entry.
            // Do not write the view twice. Never touch lane 1 or a mesh UBO.
            for(size_t n{};n<bank->before.size();++n) {
                const auto address=key.camera+NativeCameraPreparedState::camera_offsets[n];
                stereo::Matrix4 current{};
                if(!read(address,current.data(),sizeof(current)) || current!=bank->before[n]) return reject();
                if(n==4 || current==bank->after[n]) continue;
                auto& e=edits[count++];
                e={address,bank->after[n].data(),sizeof(current)};
                std::memcpy(e.saved.data(),current.data(),sizeof(current));
            }
        }
        // A partial fault is unwound before the original consumer resumes.
        // Once consumed these are native outputs, not bytes to restore early.
        for(size_t i{};i<count;++i) {
            const auto& e=edits[i];
            std::array<std::byte,sizeof(stereo::QuanticCullingFrustum)> confirmed{};
            if(!write(e.address,e.value,e.size) || !read(e.address,confirmed.data(),e.size) ||
                std::memcmp(confirmed.data(),e.value,e.size)!=0) {
                for(size_t undo=i+1;undo;--undo) {
                    const auto& old=edits[undo-1];
                    if(!write(old.address,old.saved.data(),old.size)) m_restore_failed=true;
                }
                return reject();
            }
        }
        m_key=key;m_world=*scratch.eye_world();m_phase=Phase::Published;
        return true;
    }

    template<class Read, class Write>
    bool bounds(Key key, uint64_t stack, uint64_t returned, Read read, Write write) noexcept {
        if(m_phase!=Phase::Published || key!=m_key || !stack || stack>UINT64_MAX-0xa0 ||
            (stack&15) || returned!=stack+0x60) return reject();
        stereo::Matrix4 original{},checked{};
        if(!read(returned,original.data(),sizeof(original))) return reject();
        if(!write(returned,m_world.data(),sizeof(m_world)) || !read(returned,checked.data(),sizeof(checked)) ||
            std::memcmp(checked.data(),m_world.data(),sizeof(checked))!=0) {
            if(!write(returned,original.data(),sizeof(original))) m_restore_failed=true;
            return reject();
        }
        m_phase=Phase::Bounds;
        return true;
    }

    // The original next instruction reads only world[3]. Redirect its
    // private scratch result (RAX), not the real component in RSI.
    const stereo::Matrix4* cell(Key key,uint64_t stack,uint64_t returned) noexcept {
        if(m_phase!=Phase::Bounds || key!=m_key || !stack || stack>UINT64_MAX-0x70 ||
            (stack&15) || returned!=stack+0x30) {reject();return nullptr;}
        m_phase=Phase::Complete;
        return &m_world;
    }
    const Key* active() const noexcept {
        return m_phase==Phase::Empty || m_phase==Phase::Rejected ? nullptr : &m_key;
    }
    bool complete() const noexcept {return m_phase==Phase::Complete;}
    bool restoration_failed() const noexcept {return m_restore_failed;}
    bool reject() noexcept {m_phase=Phase::Rejected;return false;}
private:
    enum class Phase {Empty, Published, Bounds, Complete, Rejected};
    Key m_key;
    alignas(16) stereo::Matrix4 m_world{};
    Phase m_phase{Phase::Empty};
    bool m_restore_failed{};
};

} // namespace detroitvr
