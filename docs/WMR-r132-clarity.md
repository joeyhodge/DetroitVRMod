# WMR clarity check - r132 to r133

Steam, WMR (system OpenXR), Full lens, 68 mm IPD, Balanced, 100% XR scale.
Local times, 2026-12-26. Log counters describe submissions, not optical quality.
The desktop window was 1920x1017. The game scene was 1808x1017, not the
2472x2416 maximum per-eye swapchain. Native packed two 904x1017 views
into that same source. Both runs reported sharp DoF and the accepted
sharp finish. The game's DEPTH_OF_FIELD and MOTION_BLUR settings were 0.
Do not assume changing those again will restore missing distance detail.

## Synced (00:16:32)

- Zen Garden: the objective was clear through either eye alone but difficult
  to fuse with both. Increasing depth relief may have made it worse.
- Marker draws were observed for both eyes, at approximately -4.29/+4.27 px
  at strength 1, -8.57/+8.54 at 2 and -12.86/+12.82 at 3. These were viewport
  adjustments, not measurements of the final glyph disparity. The control
  could shift the two images apart but could not reverse that correction.
- Distant objects blurred until approached. No evidence of missing eye uploads
  during the marker report. 8,446 fresh pairs via direct GPU resolve, no empty
  or discarded submissions, 29.81 pairs/s in continuous 3D. Eight 3D reporting
  windows had a longest gap above 100 ms; the worst was 358 ms at 00:18:55.
  Timing gaps and simultaneous binocular misalignment are separate findings.

## Native (00:26:48)

- The objective was easier to fuse at the original placement. Distance
  softness remained. Preserve Native's existing per-eye projection.
- Dialogue options were reported very small and blurry. At 00:32:12-15
  (pairs 11160, 11250 and 11340) the atlas sampled 32 markers, 0 hints
  and 0 missed draws. The 00:32:15 interval reported 118 fresh pairs,
  0 subtitle pairs, 0 empty submissions. Pause switched to panels at
  00:32:16 and stereo resumed. This implicates the depth-tested prompt
  path, not a reason to resize or relocate subtitles. Counts alone cannot
  identify the text of a particular button.
- 15,114 fresh direct pairs, 58.80 pairs/s in continuous 3D. Five 3D
  reporting windows had a maximum gap over 100 ms, the longest 867 ms.
  Different durations and interactions make this an observation, not a
  controlled benchmark against Synced.

## What the screenshot establishes

The supplied 1920x1017 packed image has a 56-pixel border on each side.
The green interaction icon beside TALK is around (531,543) and (1361,539).
The right image of the label is about four pixels **higher**; the nearby
world features are about four pixels **lower**. The label itself is only
about eight pixels tall. Sharpness alone cannot fix either discrepancy.

The marker shader exports a position after the game's Y negation. The
Native transform was negating the vertical lens offset again at that point.
Using the same orientation as the world predicts +3.91 pixels in the final
image for these lenses. This is not a hard-coded four-pixel offset.

## r133 checks

- The GPU marker test draws a 20x8 rectangle at the measured location. It
  checks both the raster footprint and interpolated depth lookup coordinates
  against independent lens geometry at 0.8, 2, 8 and 100 metres. At 100%,
  160% and 200%, enlarging the Native label does not multiply the separation
  from eye translation. The test also runs both separate views with the same
  input on a common plane. It passed with the synthetic vertex stage and
  separately with captured vertex program 249421, using a diagnostic fragment
  stage. Neither the user's image nor the captured shader is distributed.
- The captured pipeline test covers matching and non-matching attachments,
  both eyes, and marker adjustment with depth relief off. Four marker vertex
  and three coverage variants validated for Vulkan 1.1.
- Vulkan checks compare Clarity with the unchanged filter on soft edges,
  cropped inputs and adjacent tiles. The OpenXR simulator accepted 60
  synthetic pairs per renderer and binding in each of three runs: Clarity,
  Clarity with CPU synchronization, and Balanced. These are transport
  checks, not a live playthrough or a WMR comfort measurement.

## Next headset comparison

1. Start Native, Full lens, Clarity, 160% choices, Original marker depth.
   At TALK, compare text size and position with 100%. Check a prompt
   near the edge too. Subtitle lift and the world camera should not move.
2. For Synced or AFR, compare Shared with Per eye on the same objective,
   keeping depth at Original. Shared is only appropriate for identical
   marker input. The packed screenshot cannot prove which kind of input
   those separate passes contain. Native ignores this setting.
3. Compare distant leaves against Balanced on the same shot if necessary.
   Neither preset increases Detroit's source resolution. Do not change
   world scale or IPD to compensate for a marker-only problem.
