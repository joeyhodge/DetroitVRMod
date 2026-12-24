#pragma once

#include "NativeCameraPreparation.hpp"
#include "NativeCameraWorkerDrain.hpp"

#include <algorithm>
#include <cmath>

namespace detroitvr {

struct NativeCullingSnapshot {
    enum class Path { PreVisibility, MainVisibility };
    NativeCameraOwnership::Identity selection;
    uint64_t sequence{};
    Path path{Path::MainVisibility};
    uint64_t component{}, settings{}, preceding_previsibility{};
    uint8_t fast_path{};
    uint32_t previsibility_render_pv{}; // 2CEF8F branches on a DWORD, not just its low byte.
    uint8_t history_reset_signal{};
    uint8_t culling_enabled{}, native_stereo{};
    bool alternate_culling_path{};
    std::array<float,60> component_frustum{}, primary_frustum{};
    std::array<float,16> native_view{}, native_projection{};
    std::shared_ptr<const NativeCameraPreparation> preparation;
};

// Original native call completion attached to the actual queued packet. The
// packet is built between previsibility and main visibility: "pending" must
// survive that handoff, not become a guessed most-recent-camera receipt.
// This does NOT grant an applied-private-culling, native-object, worker, GPU
// history or image lease. Those remain separate prerequisites for admission.
class NativeCameraVisibility {
public:
    using Snapshot=std::shared_ptr<const NativeCullingSnapshot>;
    static std::shared_ptr<NativeCameraVisibility> begin(NativeCullingSnapshot pre,
        std::shared_ptr<const NativeCameraWorkerDrain> workers = {}) {
        if(pre.path!=NativeCullingSnapshot::Path::PreVisibility || pre.preceding_previsibility || !valid(pre)) return {};
        if (workers) {
            const auto& a=workers->owner();const auto& s=pre.selection;
            if(!a.valid() || a.frontend!=s.frontend || a.viewport!=s.camera || a.component!=pre.component ||
                a.frame_scope!=s.frame_scope || a.cpu_frame!=s.cpu_frame || a.camera_lifetime!=s.camera_lifetime ||
                a.thread!=pre.preparation->thread || a.fast!=(pre.fast_path!=0)) return {};
        }
        return std::shared_ptr<NativeCameraVisibility>(new NativeCameraVisibility(std::move(pre),std::move(workers)));
    }
    bool finish(NativeCullingSnapshot main) {
        std::scoped_lock lock(m_mutex);
        if(m_failed || m_completed || m_pre->fast_path || main.path!=NativeCullingSnapshot::Path::MainVisibility ||
            !valid(main) || main.selection!=m_pre->selection || main.sequence<=m_pre->sequence ||
            main.preceding_previsibility!=m_pre->sequence || main.fast_path!=m_pre->fast_path ||
            main.previsibility_render_pv!=m_pre->previsibility_render_pv ||
            main.culling_enabled!=m_pre->culling_enabled || main.alternate_culling_path!=m_pre->alternate_culling_path ||
            main.preparation!=m_pre->preparation) {
            m_failed=true;m_completed.reset();return false;
        }
        m_completed=std::make_shared<const NativeCullingSnapshot>(std::move(main));return true;
    }
    void reject() {
        std::scoped_lock lock(m_mutex);m_failed=true;m_completed.reset();
    }
    Snapshot completed() const {
        std::scoped_lock lock(m_mutex);return m_failed ? Snapshot{} : m_completed;
    }
    bool original_workers_drained() const {
        std::scoped_lock lock(m_mutex);
        return !m_failed && m_completed && m_workers && m_workers->drained();
    }
    bool owns(const NativeCameraOwnership::Identity& identity,
        const NativeCameraPreparations::Snapshot& preparation,std::span<const std::byte> packet) const {
        std::scoped_lock lock(m_mutex);
        return !m_failed && m_pre && identity==m_pre->selection && preparation==m_pre->preparation &&
            preparation && preparation->matches(identity,packet);
    }
    bool matches(const NativeCameraOwnership::Identity& identity,
        const NativeCameraPreparations::Snapshot& preparation,std::span<const std::byte> packet) const {
        std::scoped_lock lock(m_mutex);
        return !m_failed && m_completed && identity==m_completed->selection && preparation==m_completed->preparation &&
            preparation && preparation->matches(identity,packet);
    }
private:
    explicit NativeCameraVisibility(NativeCullingSnapshot pre,std::shared_ptr<const NativeCameraWorkerDrain> workers)
        :m_pre(std::make_shared<const NativeCullingSnapshot>(std::move(pre))),m_workers(std::move(workers)) {
        if(m_pre->fast_path)m_completed=m_pre;
    }
    static bool valid(const NativeCullingSnapshot& s) {
        const auto& p=s.preparation;
        const auto finite=[](const auto& a){return std::all_of(a.begin(),a.end(),[](float x){return std::isfinite(x);});};
        return s.sequence && s.selection.selection && s.selection.cpu_frame && s.component && s.settings && p && p->sequence && p->thread &&
            NativeCameraOwnership::same_camera_frame(s.selection,p->source) && !p->source.selection &&
            s.component==p->state.component && s.settings==p->state.settings && !s.native_stereo &&
            s.native_stereo==p->state.native_stereo && s.history_reset_signal==p->state.history_reset &&
            s.native_view==p->state.native_view && s.native_projection==p->state.native_projection &&
            s.component_frustum==p->state.component_frustum && s.primary_frustum==p->state.primary_frustum &&
            finite(s.native_view) && finite(s.native_projection) && finite(s.component_frustum) && finite(s.primary_frustum);
    }
    mutable std::mutex m_mutex;
    Snapshot m_pre,m_completed;
    std::shared_ptr<const NativeCameraWorkerDrain> m_workers;
    bool m_failed{};
};

} // namespace detroitvr
