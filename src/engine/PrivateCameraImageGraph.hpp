#pragma once

#include "PrivateCameraDisplayRoute.hpp"
#include "NativeLateEyeFrustum.hpp"
#include <functional>

namespace detroitvr {

// Builds one eye's pixel ancestry from executed content operations. Memory
// visibility is supplied by the original-submit resolver, not inferred here.
class PrivateCameraImageGraph {
public:
    using L=PrivateCameraImageLineage;
    using D=PrivateCameraImageDependencies;
    using Submission=PrivateCameraResources::Submission;
    struct WorldStore {
        struct GeometryInput {
            L::Resource buffer;
            L::Producer producer;
            L::Operation dependency, reader;
            uint64_t visibility{};
        };
        // This must come from an audited world pass: preserved LOAD contents,
        // contributing operations and all inputs, not a list of bound draws.
        L::Camera camera;
        D::Write output;
        std::vector<D::Read> inputs;
        std::vector<L::Producer> contributors;
        // An actual generated-buffer read into one of the above draws.
        // The shader's descriptor ABI cannot issue this certificate.
        std::vector<GeometryInput> geometry;
    };
    enum class Rejection { None, MissingEndpoint, MissingWrite, MissingWorld, Dependency, WrongEye, Incomplete };
    struct Result { std::optional<L::Link> link; Rejection rejection{}; bool packed_color{},current_only_ssr{}; };

    using VerifyWorldDraw=std::function<bool(const L::Operation&,const PrivateCameraResources::RecordedCameraCommand&,
        std::optional<WorldStore::GeometryInput>&)>;
    // Builds roots for fully journaled depth passes with no shader image
    // operands. The caller must independently prove each draw's eye inputs.
    static std::vector<WorldStore> original_depth_worlds(const L::Camera& camera,const Submission& submission,
        const D::Report& report,std::span<const L::Producer> submitted,const VerifyWorldDraw& verify);
    // Reconstruct color/velocity stores from the submitted render scope, not
    // a profile's draw inventory. observe() still checks every input's
    // visibility/ancestry before a store can reach the acquired image.
    static std::vector<WorldStore> original_color_worlds(const L::Camera& camera,const Submission& submission,
        const D::Report& report,std::span<const L::Producer> submitted,const VerifyWorldDraw& verify);
    void reset();
    bool observe(uint64_t transaction, const Submission& submission, const D::Report& report,
        std::span<const WorldStore> certified_world = {});
    // Join an actual compute receipt to the already observed graphics depth
    // ancestry. This does not certify the AO outputs or admit a foreign queue
    // to the final image graph. Call before attempting the compute-side join.
    Rejection ao_depth_owner(const L::Camera& camera,std::span<const L::Producer> submitted,
        const D::Report::OcclusionChain& chain,const Submission& compute,
        std::span<const float,16> applied_projection,float inverse_far) const;
    Rejection hbao_depth_ancestry(const L::Camera& camera,std::span<const L::Producer> submitted,
        const D::HbaoDepthInputs& inputs,std::span<const float,16> applied_projection,float inverse_far) const;
    // Match the prepared upload to the exact execution that read this eye's
    // depth. Still not evidence of a private dispatch or of final XR pixels.
    Rejection ao_eye_uniform(const L::Camera& camera,std::span<const L::Producer> submitted,
        const D::Report::OcclusionChain& chain,const Submission& compute,
        const NativeLateEyeFrustum::AppliedEye& native,
        const PrivateCameraResources::HbaoUniform& recorded,
        stereo::QuanticProjectionBranch branch,std::span<const float,16> authored_projection,
        const PrivateHbaoProjection::Constants& uploaded) const;
    Rejection observe_hbao(const L::Camera& camera,std::span<const L::Producer> submitted,
        const Submission& compute,const D::Report& report,const NativeLateEyeFrustum::AppliedEye& native,
        stereo::QuanticProjectionBranch branch,std::span<const float,16> authored,
        const D::HbaoDepthInputs* recorded_depth=nullptr);
    // Match the exact B2/B5/B6/B7 samples reaching the base mip to the eye.
    // This does not certify the other 1507 inputs or publish 696 outputs.
    Rejection ssr_input_owner(const L::Camera& camera,std::span<const L::Producer> submitted,
        const D::Report::SsrRayExecution& ray,const stereo::Matrix4& inverse_view,
        const stereo::Matrix4* jittered_projection=nullptr) const;
    Result issue(const L::Camera& camera, std::span<const L::Member> members,
        std::span<const L::Producer> submitted, const PrivateCameraDisplayRoute& route,
        const Submission& submission, std::span<const VkSemaphore> waits, bool require_generated_ancestry=false,
        const D::Write* expected_taa=nullptr,bool require_current_only_ssr=false,
        const D::Report::SsrRayExecution* expected_ray=nullptr,
        const stereo::Matrix4* inverse_view=nullptr,const stereo::Matrix4* jittered_projection=nullptr) const;
private:
    enum class Kind { Clear, Copy, DepthCopy, Composite, Reset, World };
    struct Input { D::Read read; bool needs_eye{}; };
    struct Node {
        D::Write output;
        Kind kind{};
        std::vector<Input> inputs;
        std::vector<L::Producer> contributors;
        std::optional<L::Camera> camera;
        std::vector<WorldStore::GeometryInput> geometry;
        std::vector<L::OcclusionUse> occlusion;
        QuanticSceneColorShader color_program{};
        uint64_t ssr_transaction{};
    };
    struct AoOutput {
        L::Camera camera;
        std::shared_ptr<const D::Report::OcclusionChain> chain;
        std::vector<std::vector<VkSemaphore>> signals;
        uint32_t family{}, minimum_batch{};
    };
    VkQueue m_queue{};
    uint64_t m_transaction{}, m_last_submit{};
    bool m_valid{};
    std::map<uint64_t,Node> m_nodes;
    std::map<uint64_t,D::Report::SsrFogStore> m_ssr_fog;
    std::map<uint64_t,D::Report::SssSnapshotRead> m_sss_snapshots;
    size_t m_ao_evidence{};
    std::optional<AoOutput> m_ao_output;
    bool m_packed_expected{};
    struct Reflection {
        L::Camera camera;
        D::Write color;
        std::array<std::optional<D::Read>,5> screen;
        std::optional<D::Read> retained, stencil;
        std::shared_ptr<const PrivateReflectionLens> lens;
        PrivateReflectionCoverage coverage;
        std::optional<D::Report::ReflectionClusters> clusters;
    };
    // Image views and offsets can be reused by unrelated passes in one frame.
    std::map<uint64_t,Reflection> m_reflections;
    const Reflection* reflection_for(const D::Write&,const L::Camera&) const;
};

} // namespace detroitvr
