# Native quality and the next stereo experiment

## What to try

Start with **Native / Ultra (1440p) / AF16 / Reproject**, 100% game
resolution scaling and a fixed XR target scale. This is a comparison
profile, not a change to saved defaults. Use **Clarity** to compare the
existing resolve, or turn off history on the headset's Detail page to
isolate trails. AF16 only raises filtering for eligible mipmapped textures
on a device with anisotropy enabled. It cannot change asset draw distance.
See the [controls and limits](DetroitVRStockProfiles.md#native-output).

**Caution:** the PC locked up after exiting the Ultra+ session and had to
be restarted. Windows logged an NVIDIA driver error after the last Detroit
log entry. Timing alone does not identify the cause. The subsequent Ultra
session exited normally. Neither a successful replay nor the launcher's
startup memory check rules out another lockup. Do not treat Ultra+ as
validated for a headset.

## Same scene, different render sizes

Two no-save OpenXR simulator runs on an RTX 2080 Super, *Shades of Color*
park opening. Both requested AF16 and Reproject. Compare 15 consecutive
intervals starting about 50 seconds into each world segment, stationary
and without screenshots. The counters measure delivery, not headset Hz.

| Measured in the selected interval | Ultra | Ultra+ |
| --- | ---: | ---: |
| Time | 30.02 s | 30.03 s |
| Per-eye scene depth, color and delivered tile | 1280x1440 | 1600x1800 |
| Submitted XR image rectangle per eye | 1280x1400 | 1280x1400 |
| Fresh same-update pairs | 1135 | 1060 |
| Fresh pairs/s | 37.81 | 35.30 |
| Direct GPU resolves | 1135 | 1060 |
| Temporal pairs | 1120 | 1050 |
| Expired | 0 | 1 |
| Mean upload | 0.62 ms | 1.02 ms |
| Longest gap | 122 ms | 98 ms |

Ultra+ shaded 56.25% more source pixels and delivered about 6.6% fewer
fresh pairs per second in this sample. Both eyes kept their larger tiles
through the final scene pass. The simulator still received the same size
rectangles, so this does not measure whether distant detail improves in WMR.
Neither window logged empty output, dark samples or split exposure. One
Ultra interval flagged a brightness oscillation in both eyes.

Including transitions, there were six expirations in Ultra and five in
Ultra+. The worst gaps were 1038 ms and 283 ms respectively. Ultra's longest
gap overlapped a screenshot and a 928 ms post-upload XR handoff; that is a
correlation, not a diagnosis. Compare fresh pairs, longest gap and handoff
alongside upload time, not just the mean FPS.

## Native 2.0 is not a launch mode

The current [draw path](../src/layer/StockAtlas.hpp) records supported
world draws for two side-by-side viewports on one game update. The
[atlas code](../src/layer/StockAtlas.cpp) selects per-eye clip data and
restores the game's raster state. Both simulator sessions reported
`multiviewEnabled=0` at device creation. That describes the game device,
not whether the adapter supports the feature.

The 12 sampled atlas records in the Ultra window each had 2143-2303
submitted source draws, with no recorded misses or conflicting queues.
These are draw records, not queue submissions. Most eligible geometry
currently requires two draw calls. This makes CPU command recording worth
measuring, but it does not show how much time multiview would save.

Separate two questions in a future **simulator-only** prototype:

1. **Can one draw replace the pair?** Query features and limits before
   device creation and keep the stock path if unsupported. Test a private
   two-layer color and depth pass with view mask 3 and view-indexed camera
   data at the same 1280x1440 per eye. Start with opaque geometry and one
   instance per original instance, not a second draw per eye. Compare each layer with the current
   atlas, including depth and projection, and compare CPU recording and GPU
   time separately. Do not change Detroit's existing render-pass masks.
2. **Can we spend more pixels on width?** Independently test 1600x1440 per
   eye offscreen, preserving the lens projection and desktop aspect. This
   would use 25% more source pixels than Ultra but 20% fewer than Ultra+.
   It is not a supported surface preset. Extra pixels are not free, and
   multiview alone does not produce extra detail.

Before presentation, verify per-view deformation, hair, alpha, lighting,
reflections, previous-frame inputs and HUD placement. Reject mixed-eye
results at cuts and on resize. Keep the current OpenXR submission and
compare submitted images at a fixed XR target; do not apply a second
lens-distortion pass. Retain the existing Native path as fallback.

References: [multiview render pass and layered attachments](https://github.com/SaschaWillems/Vulkan/blob/master/examples/multiview/multiview.cpp),
[view-indexed transforms](https://github.com/SaschaWillems/Vulkan/blob/master/shaders/glsl/multiview/multiview.vert),
[Vulkan multiview features](https://docs.vulkan.org/refpages/latest/refpages/source/VkPhysicalDeviceMultiviewFeatures.html).
