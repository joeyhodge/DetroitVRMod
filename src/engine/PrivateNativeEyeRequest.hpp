#pragma once

#include "NativeCameraCullingPlan.hpp"
#include "NativeLateEyeFrustum.hpp"

namespace detroitvr {

inline bool uses_stock_native_render(CameraLeaseDomain domain) noexcept {
    return domain==CameraLeaseDomain::DesktopProbe || domain==CameraLeaseDomain::StockOpenXR;
}

// The one request selected before native placement. Later worker boundaries
// may validate it, not select another pose, eye, or independently built lens.
struct PrivateNativeEyeRequest {
    std::shared_ptr<const NativeCameraCullingPlan> plan;
    std::optional<CameraRenderLease> lease;
    uint32_t eye{};
    CameraLeaseDomain domain{CameraLeaseDomain::OpenXR};
    std::optional<StockRenderBank> stock_bank;

    static CameraFrameKey frame_key(const NativeCameraOwnership::Identity& source) noexcept {
        return {source.frontend,source.allocation,source.frame_scope,source.backend,source.cpu_frame};
    }
    bool identifies_placement(const NativeCameraCullingInput& input) const noexcept {
        return eye<2 && bool(input.stock_render_view)==uses_stock_native_render(domain) &&
            (!input.stock_render_view || (input.stock_render_view->eye==eye &&
                (input.stock_render_view->units_per_meter==0)==(domain==CameraLeaseDomain::DesktopProbe))) &&
            input.pose && lease &&
            lease->identifies(frame_key(input.source),*input.pose,CameraRenderCadence::AlternateSimulation,eye,domain) &&
            plan && plan->matches(input);
    }
    bool matches(const NativeCameraCullingInput& input) const noexcept {
        return lease && lease->current() && identifies_placement(input);
    }
    bool may_observe_late(const NativeCameraCullingInput& input,uint32_t placed_eye) const noexcept {
        return eye==placed_eye && lease && (domain==CameraLeaseDomain::StockOpenXR || lease->current()) &&
            identifies_placement(input);
    }
    // A change before late dispatch can cancel a verified placement, never
    // authorize a late copy or an eye. Missing reads are not a changed publication.
    enum class Unarmed { None, Inactive, PublicationChanged, Contended };
    static Unarmed late_publication(const NativeCameraWorkerDrain::Owner& expected,
        const std::optional<NativeCameraWorkerDrain::Owner>& observed,bool matches) noexcept {
        if(!observed || !expected.valid() || expected.fast) return Unarmed::None;
        if(observed->busy_to_idle(expected)) return Unarmed::Contended;
        return *observed==expected && !matches ? Unarmed::PublicationChanged : Unarmed::None;
    }
    bool can_drop_unarmed_stock(Unarmed reason,const NativeCameraPreparation& p,
        const NativeCameraWorkerDrain& drain,const NativeLateEyeFrustum& late) const noexcept {
        return reason!=Unarmed::None && late.untouched() && drain.drained() &&
            identifies_stock_worker(p,drain.owner());
    }
    bool discard_busy_late_stock(const NativeCameraPreparation& p,NativeCameraWorkerDrain& drain,
        const NativeCameraWorkerDrain::Owner& actual,const NativeLateEyeFrustum& late) const noexcept {
        return late.untouched() && identifies_stock_worker(p,actual) && drain.discard_busy_late(actual);
    }
    bool discard_unmatched_stock(const NativeCameraPreparation& p,NativeCameraWorkerDrain& drain,
        const NativeCameraWorkerDrain::Owner& actual,const NativeLateEyeFrustum& late) const noexcept {
        const auto* key=late.missing_append();
        return key && key->owner==actual && key->preparation==p.sequence && key->options==p.state.settings &&
            key->eye==eye && p.pose && key->pose_sequence==p.pose->sequence && key->schedule==p.pose->schedule &&
            identifies_stock_worker(p,actual) && drain.discard_unmatched_append(actual);
    }
    bool identifies_stock_worker(const NativeCameraPreparation& p,const NativeCameraWorkerDrain::Owner& owner) const noexcept {
        const auto& state=p.state;
        return domain==CameraLeaseDomain::StockOpenXR &&
            !owner.fast && owner.thread==p.thread && owner.frontend==p.source.frontend &&
            owner.viewport==p.source.camera && owner.component==state.component &&
            owner.frame_scope==p.source.frame_scope && owner.camera_lifetime==p.source.camera_lifetime &&
            owner.cpu_frame==p.source.cpu_frame && stock_bank && state.stock_bank &&
            state.packet_sources==stock_bank->after && state.render_sources_before_culling==stock_bank->before &&
            state.rendering_sources_verified() && state.culling_matrices_published() &&
            state.early_culling_input && state.display_camera==state.early_culling_input->display &&
            identifies_placement(*state.early_culling_input) && plan->matches_applied_render(p,eye);
    }
    bool identifies_placement(const NativeLateEyeFrustum::AppliedEye& native) const noexcept {
        const auto& p=native.preparation();
        if(domain==CameraLeaseDomain::StockOpenXR &&
            (!p || !stock_bank || !p->state.stock_bank || p->state.packet_sources!=stock_bank->after ||
                !p->state.rendering_sources_verified())) return false;
        return p && p->state.early_culling_input && identifies_placement(*p->state.early_culling_input) &&
            eye==native.key().eye && plan->matches_applied_render(*p,eye) &&
            p->state.applied_render_projections==native.render_projections();
    }
    bool matches(const NativeLateEyeFrustum::AppliedEye& native) const noexcept {
        return lease && lease->current() && identifies_placement(native);
    }
};

} // namespace detroitvr
