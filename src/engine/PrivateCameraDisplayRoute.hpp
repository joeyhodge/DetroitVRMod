#pragma once

#include "PrivateCameraImageDependencies.hpp"
#include "runtime/CameraRenderIdentity.hpp"

namespace detroitvr {

// Terminal WSI color store, independent of the shaders and render mode.
// It says nothing about front-end state, eye ownership or pixel contents.
struct PrivatePresentedColor {
    PrivateCameraResources::Submission::Acquisition target;
    PrivateCameraResources::ImageSlice image;
    PrivateCameraImageLineage::Operation store, layout_ready;
    VkImageLayout layout{VK_IMAGE_LAYOUT_UNDEFINED};
};
bool private_present_color_ready(const PrivatePresentedColor& color,
    const PrivateCameraResources::Submission& submission,std::span<const VkSemaphore> present_waits);

// Exact submitted final-display endpoint, not a stereo receipt. In particular,
// shader identity + Draw(4,1,0,0) alone do not establish vertex/raster coverage.
// The independent coverage fields below still do not establish upstream world
// provenance, GPU completion, or visibility to the OpenXR copy.
struct PrivateCameraDisplayRoute {
    PrivateCameraResources::Submission::Acquisition target;
    PrivateCameraResources::ImageSlice input, output;
    PrivateCameraImageLineage::Operation draw, store;
    VkPipeline pipeline{};
    uint64_t pipeline_generation{};
    // Zero if the independent synchronization resolver could not establish
    // visibility of the source contents at the display draw.
    uint64_t input_version{}, input_dependency{};
    PrivateCameraImageLineage::Operation input_writer;
    std::optional<PrivateCameraImageDependencies::Read> display_sample;
    // The oldest demonstrated color operand of this backward walk. Its
    // operation, version, image generation and encoding are kept together.
    std::optional<PrivateCameraImageDependencies::Write> color_root;
    VkImageLayout final_layout{VK_IMAGE_LAYOUT_UNDEFINED};
    PrivateCameraImageLineage::Operation layout_ready;
    // Full viewport/scissor and no raster discard, depth rejection, blend or
    // channel masking. Vertex-buffer coverage and source semantics are separate.
    bool raster_extent_matches{};
    bool vertex_coverage_matches{};
    bool covers_output() const { return raster_extent_matches && vertex_coverage_matches; }
    // Backward path from the display sample through proven scalar color
    // operands. Nonempty is partial ancestry, not camera/world admission.
    std::vector<PrivateCameraImageDependencies::Report::SceneColorEdge> upstream_color;
    std::vector<PrivateCameraImageDependencies::Report::AttachmentColorEdge> upstream_attachments;
};

// Only the last ORIGINAL successful submission on the actual present queue is
// eligible. No most-recent-image inference, scan by dimensions, or previous
// acquire reuse. Call under the resource observer's lock.
std::optional<PrivateCameraDisplayRoute> private_camera_display_route(
    const PrivateCameraResources::Submission& submission, VkQueue present_queue,
    const PrivateCameraResources::Submission::Acquisition& presented,
    const PrivateCameraImageDependencies::Report* dependencies = nullptr,
    const PrivateCameraImageDependencies::Report* preceding_color = nullptr,
    std::optional<PrivatePresentedColor>* presented_color = nullptr);

// Compare the exact original color version, not just the image handle or the
// submit index. This does not assert that every pixel descends from the root.
bool private_camera_display_carries_color(const PrivateCameraDisplayRoute& route,
    const PrivateCameraImageDependencies::Write& color);
bool private_camera_display_matches_output(const PrivateCameraDisplayRoute& route,
    const PrivateCameraImageLineage::Link& output);
bool private_camera_display_owns_samples(const PrivateCameraDisplayRoute& route,
    const PrivateCameraImageLineage::Link& output);

// Stock warm-up can identify the display target without proving a fullscreen
// overwrite. This is not permission to copy its pixels or to submit an eye.
bool private_camera_display_target_ready(const PrivateCameraDisplayRoute& route,
    const PrivateCameraResources::Submission& submission,std::span<const VkSemaphore> present_waits);

// Last-mile handoff only. Independently requires a complete world receipt;
// this proves which actual present waits may be bridged to the OpenXR copy.
struct PrivateCameraCopySource {
    PrivateCameraResources::Submission::Acquisition target;
    PrivateCameraResources::ImageSlice image;
    PrivateCameraImageLineage::Operation store;
    // Populated only by the successful private world/image graph issue.
    uint64_t expected_transaction{}, expected_output_version{};
    uint64_t expected_pose{};
    uint32_t expected_eye{};
    uint64_t expected_cut{};
    bool matches(const CameraRenderReceipt& receipt) const noexcept;
};
std::optional<PrivateCameraCopySource> private_camera_copy_source(
    const PrivateCameraDisplayRoute& route, const PrivateCameraResources::Submission& submission,
    std::span<const VkSemaphore> present_waits);

} // namespace detroitvr
