#pragma once

#include "NativeCameraWorkerDrain.hpp"
#include "NativeCameraPreparation.hpp"
#include "NativeCullingScratch.hpp"
#include "runtime/CameraRenderIdentity.hpp"
#include "common/QuanticGraphicsLayout.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <span>

namespace detroitvr {

// One normal primary-camera traversal, on the original frontend thread. The
// private bytes are only a synchronous copy SOURCE, never a native list or
// worker record. Detroit retains its own destination and delayed scratch.
class NativeLateEyeFrustum {
public:
    using Frustum = stereo::QuanticCullingFrustum;
    static_assert(sizeof(Frustum)==0xf0);
    static constexpr uint64_t viewport_offset=0x13a0, workspace_offset=0x460;
    static constexpr uint64_t scratch_offset=0x50, scratch_stride=0x3c60;
    static constexpr uint32_t prepare_rva=0x286090;
    static constexpr uint32_t alternate_stock_prepare_rva=0x2822a0;
    static constexpr uint32_t derived_stock_prepare_rva=0x26a710;
    static constexpr uint32_t derived_stock_vtable_rva=0x1db9338;
    static constexpr uint64_t packet_offset=0xd0;
    static constexpr size_t max_active_lists=8; // Original 2D7460 scratch capacity.
    static constexpr uint32_t stock_dispatch_return=0x276ac5, stock_reprepare_return=0x2747d8,
        stock_list_return=0x2d74e1, stock_consumer_return=0x2748b2;
    enum class StockCaller { Other, Dispatch, Reprepare };
    static constexpr StockCaller stock_caller(uint64_t image, uint64_t returned, bool epic=false) noexcept {
        if(returned<image) return StockCaller::Other;
        constexpr stock_layout::Site dispatch(stock_dispatch_return),reprepare(stock_reprepare_return);
        if(returned-image==(epic ? dispatch.epic : dispatch.steam)) return StockCaller::Dispatch;
        if(returned-image==(epic ? reprepare.epic : reprepare.steam)) return StockCaller::Reprepare;
        return StockCaller::Other;
    }
    struct Key {
        NativeCameraWorkerDrain::Owner owner;
        uint64_t preparation{}, options{}, pose_sequence{}, schedule{};
        uint32_t eye{};
        bool operator==(const Key&) const = default;
    };
    struct List {
        uint64_t object{}, workspace{};
        uint32_t prepare{prepare_rva};
        bool operator==(const List&) const = default;
    };
    using Lists=std::array<List,2>;
    class AppliedEye {
    public:
        const Key& key() const noexcept {return m_key;}
        const NativeCameraPreparations::Snapshot& preparation() const noexcept {return m_preparation;}
        const std::array<stereo::Matrix4,2>& render_projections() const noexcept {return m_render_projections;}
    private:
        friend class NativeLateEyeFrustum;
        AppliedEye(Key key,NativeCameraPreparations::Snapshot preparation,std::array<stereo::Matrix4,2> projections)
            :m_key(key),m_preparation(std::move(preparation)),m_render_projections(projections) {}
        Key m_key;
        NativeCameraPreparations::Snapshot m_preparation;
        std::array<stereo::Matrix4,2> m_render_projections;
    };

    NativeLateEyeFrustum() = default;
    NativeLateEyeFrustum(const NativeLateEyeFrustum&) = delete;
    NativeLateEyeFrustum& operator=(const NativeLateEyeFrustum&) = delete;

    bool begin(const Key& key, std::span<const List> lists, const NativeCullingScratch& scratch) noexcept {
        return begin_checked(key,lists,scratch,false,false);
    }
    bool begin_stock(const Key& key,std::span<const List> lists,const NativeCullingScratch& scratch) noexcept {
        return begin_checked(key,lists,scratch,false,true);
    }
    // Only for a previously verified world with a resident, fully scanned
    // table. Still require the normal primary append and outer worker drain.
    bool begin_inactive_stock(const Key& key,const NativeCullingScratch& scratch) noexcept {
        return begin_checked(key,{},scratch,true,true);
    }
private:
    bool begin_checked(const Key& key,std::span<const List> lists,const NativeCullingScratch& scratch,
        bool inactive,bool stock) noexcept {
        const auto* eye=scratch.result();
        if(m_phase!=Phase::Empty || !key.owner.valid() || key.owner.fast || !key.preparation || !key.options ||
            !key.pose_sequence || !key.schedule || key.eye>1 || !eye ||
            !range(key.owner.viewport,viewport_offset,sizeof(Frustum)) ||
            lists.empty()!=inactive || lists.size()>max_active_lists ||
            !range(key.owner.frontend,scratch_offset,max_active_lists*scratch_stride) ||
            !std::all_of(eye->primary_frustum.values.begin(),eye->primary_frustum.values.end(),
                [](float v){return std::isfinite(v);})) return reject();
        for(size_t i=0;i<lists.size();++i) {
            const auto& list=lists[i];
            const bool derived=stock && list.prepare==derived_stock_prepare_rva;
            if(!range(list.object,0x258,8) || !range(list.workspace,workspace_offset,sizeof(Frustum)) ||
                (!derived && list.prepare!=prepare_rva && list.prepare!=alternate_stock_prepare_rva)) return reject();
            if(derived && (!range(list.object,0x524,4) || !range(key.owner.viewport,0x1958,4))) return reject();
            const auto source=key.owner.viewport+viewport_offset, target=list.workspace+workspace_offset;
            if(overlap(source,target,sizeof(Frustum))) return reject();
            const auto records=key.owner.frontend+scratch_offset;
            if(target<records+max_active_lists*scratch_stride && records<target+sizeof(Frustum)) return reject();
            for(size_t j=0;j<i;++j) if(list.object==lists[j].object ||
                overlap(target,lists[j].workspace+workspace_offset,sizeof(Frustum))) return reject();
        }
        m_key=key;std::copy(lists.begin(),lists.end(),m_lists.begin());m_count=lists.size();m_eye=eye->primary_frustum;
        m_clip=scratch.viewport_clip();
        m_view=eye->view;m_projection=eye->projection;m_phase=inactive ? Phase::Append : Phase::Copy;
        return true;
    }
public:
    const Frustum* copy_source(const Key& key, List list, uint64_t source, uint64_t target) noexcept {
        if(list.prepare==derived_stock_prepare_rva || m_phase!=Phase::Copy || m_next>=m_count || key!=m_key || list!=m_lists[m_next] ||
            source!=m_key.owner.viewport+viewport_offset || target!=list.workspace+workspace_offset) {
            reject();return nullptr;
        }
        m_phase=Phase::Publish;
        return &m_eye;
    }
    bool published(const Key& key, List list, uint64_t record, const Frustum& bytes) noexcept {
        if(list.prepare==derived_stock_prepare_rva || !same_frustum(bytes)) return reject();
        return publish_record(key,list,record);
    }
    bool appended(const Key& key) noexcept {
        if(m_phase!=Phase::Append || key!=m_key) return reject();
        m_phase=m_count ? Phase::Consume : Phase::Drain;
        return true;
    }
    bool selected(uint64_t object) const noexcept {return list_index(object)!=m_count;}
    bool stock_reprepared(const Key& key, const List& list, uint64_t source, uint64_t destination,
        uint64_t record, const Frustum& bytes) noexcept {
        if(list.prepare==derived_stock_prepare_rva || source!=m_key.owner.viewport+viewport_offset ||
            destination!=list.workspace+workspace_offset ||
            !same_frustum(bytes)) return reject();
        return reprepare_record(key,list,record);
    }
    bool consumed(const Key& key, List list, uint64_t record, const Frustum& bytes, bool stock=false) noexcept {
        if(list.prepare==derived_stock_prepare_rva || !same_frustum(bytes)) return reject();
        return consume_record(key,list,record,stock);
    }

    // 26A710 computes its own volumes. It never promises the primary frustum at
    // workspace+460. Witness the exact camera used for both native calls instead.
    template<class Read>
    bool derived_prepared(const Key& key,List list,StockCaller caller,uint64_t packet,
        uint64_t projection,uint64_t record,Read read) noexcept {
        if(packet!=m_key.owner.viewport+packet_offset || projection!=packet+0x1660 ||
            !derived_camera(key,list,read)) return reject();
        if(caller==StockCaller::Reprepare) return reprepare_record(key,list,record);
        if(caller!=StockCaller::Dispatch || m_phase!=Phase::Copy || m_next>=m_count ||
            list!=m_lists[m_next] || record) return reject();
        m_phase=Phase::Publish;
        return true;
    }
    template<class Read>
    bool derived_published(const Key& key,List list,uint64_t record,Read read) noexcept {
        if(!derived_camera(key,list,read)) return reject();
        return publish_record(key,list,record);
    }
    template<class Read>
    bool derived_consumed(const Key& key,List list,uint64_t record,Read read) noexcept {
        if(!derived_camera(key,list,read)) return reject();
        return consume_record(key,list,record,true);
    }
private:
    template<class Read>
    bool derived_camera(const Key& key,const List& list,Read read) const noexcept {
        const size_t index=list_index(list.object);
        if(key!=m_key || index==m_count || list!=m_lists[index] || list.prepare!=derived_stock_prepare_rva)
            return false;
        const auto vp=m_key.owner.viewport;
        stereo::Matrix4 view,projection,cached;
        std::array<float,2> clip,limits;
        return read(vp+0x16f0,view.data(),sizeof(view)) && view==m_view &&
            read(vp+0x1730,projection.data(),sizeof(projection)) && projection==m_projection &&
            read(vp+0x1950,&clip[0],4) && read(vp+0x1958,&clip[1],4) && clip==m_clip &&
            read(list.object+0x4e0,cached.data(),sizeof(cached)) && cached==projection &&
            read(list.object+0x520,limits.data(),sizeof(limits)) && limits==clip;
    }
    bool publish_record(const Key& key,List list,uint64_t record) noexcept {
        if(m_phase!=Phase::Publish || m_next>=m_count || key!=m_key || list!=m_lists[m_next] ||
            record!=scratch(m_next)) return reject();
        if(++m_next==m_count) m_phase=Phase::Append;
        else m_phase=Phase::Copy;
        return true;
    }
    bool reprepare_record(const Key& key,List list,uint64_t record) noexcept {
        const size_t i=list_index(list.object);
        if(key!=m_key || i==m_count || list!=m_lists[i] ||
            record!=scratch(i) || (m_read_mask&(1u<<i)) || (m_reprepare_mask&(1u<<i))) return reject();
        if(m_phase==Phase::Append) {
            // Valid engine-owned scratch, but no matching primary publication.
            // This is terminal for this eye, not a substitute for appended().
            m_phase=Phase::MissingAppend;
            return false;
        }
        if(m_phase!=Phase::Consume) return reject();
        m_reprepare_mask|=1u<<i;
        return true;
    }
    bool consume_record(const Key& key,List list,uint64_t record,bool stock) noexcept {
        if(m_phase!=Phase::Consume || key!=m_key) return reject();
        const size_t index=list_index(list.object);
        if(index==m_count || list!=m_lists[index] || record!=scratch(index) || (m_read_mask&(1u<<index)) ||
            (stock && !(m_reprepare_mask&(1u<<index)))) return reject();
        m_read_mask|=1u<<index;
        if(m_read_mask==(1u<<m_count)-1) m_phase=Phase::Drain;
        return true;
    }
public:
    bool finish(const Key& key, bool original_worker_drained) noexcept {
        if(m_phase!=Phase::Drain || key!=m_key || !original_worker_drained) return reject();
        m_phase=Phase::Closed;
        return true;
    }
    // Issued once, after every selected consumer and the original outer worker drain.
    // This is native culling evidence, not a GPU render/history lease.
    std::optional<AppliedEye> issue(const NativeCameraWorkerDrain& drain,
        const NativeCameraPreparations::Snapshot& preparation) noexcept {
        if(m_phase!=Phase::Closed || m_issued || !drain.drained() || drain.owner()!=m_key.owner ||
            !preparation || !preparation->pose) return {};
        const auto& p=*preparation;
        const auto& owner=m_key.owner;
        if(p.sequence!=m_key.preparation || p.thread!=owner.thread || p.source.frontend!=owner.frontend ||
            p.source.camera!=owner.viewport || p.source.frame_scope!=owner.frame_scope ||
            p.source.camera_lifetime!=owner.camera_lifetime || p.source.cpu_frame!=owner.cpu_frame ||
            p.state.component!=owner.component || !p.state.early_culling_input || !p.state.display_camera ||
            p.state.applied_placement_eye!=m_key.eye || !p.state.applied_render_projections ||
            p.pose->sequence!=m_key.pose_sequence ||
            p.pose->schedule!=m_key.schedule || !valid_camera_render_pose(*p.pose) ||
            p.state.native_view!=m_view || p.state.native_projection!=m_projection ||
            p.state.primary_frustum!=m_eye.values) return {};
        m_issued=true;
        return AppliedEye(m_key,preparation,*p.state.applied_render_projections);
    }
    const Key* active_key() const noexcept {
        return m_phase==Phase::Empty || m_phase==Phase::Rejected || m_phase==Phase::Closed ||
            m_phase==Phase::MissingAppend ? nullptr : &m_key;
    }
    const Key* missing_append() const noexcept {return m_phase==Phase::MissingAppend ? &m_key : nullptr;}
    // A resident world with zero active lists never re-prepares scratch.
    // Its primary return is the last place to notice missing attribution.
    // This is a terminal cancellation, never evidence of publication.
    bool missed_inactive_append() noexcept {
        if(m_phase!=Phase::Append || m_count!=0) return false;
        m_phase=Phase::MissingAppend;
        return true;
    }
    bool untouched() const noexcept {return m_phase==Phase::Empty;}
    const char* pending_step() const noexcept {
        switch(m_phase) {
        case Phase::Copy: return "prepare copy";
        case Phase::Publish: return "scratch publication";
        case Phase::Append: return "primary append";
        case Phase::Consume: return "scratch consumption";
        case Phase::Drain: return "worker drain";
        default: return "inactive";
        }
    }
    bool reject() noexcept {m_phase=Phase::Rejected;return false;}

private:
    static bool range(uint64_t base,uint64_t offset,uint64_t n) noexcept {
        return base && !(base&15) && base<=UINT64_MAX-offset-n;
    }
    static bool overlap(uint64_t a,uint64_t b,uint64_t bytes) noexcept {
        return a<=b ? b-a<bytes : a-b<bytes;
    }
    size_t list_index(uint64_t object) const noexcept {
        for(size_t i{};i<m_count;++i) if(m_lists[i].object==object) return i;
        return m_count;
    }
    uint64_t scratch(size_t i) const noexcept {return m_key.owner.frontend+scratch_offset+i*scratch_stride;}
    bool same_frustum(const Frustum& bytes) const noexcept {
        return std::memcmp(bytes.values.data(),m_eye.values.data(),sizeof(m_eye.values))==0;
    }
    enum class Phase {Empty,Copy,Publish,Append,Consume,Drain,Closed,MissingAppend,Rejected};
    Phase m_phase{Phase::Empty};
    Key m_key;
    std::array<List,max_active_lists> m_lists;
    alignas(16) Frustum m_eye;
    stereo::Matrix4 m_view{},m_projection{};
    std::array<float,2> m_clip{};
    size_t m_count{},m_next{};
    unsigned m_read_mask{},m_reprepare_mask{};
    bool m_issued{};
};

} // namespace detroitvr
