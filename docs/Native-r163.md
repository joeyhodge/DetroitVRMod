# r163 Steam Native test guide

Keep r148 and r158 in separate folders. This candidate is not a reason to
overwrite a working headset configuration. The new shot guard is opt-in.

## What changed

- **r159:** Release per-recording references on successful command-buffer
  and pool reset, free, destroy and implicit begin. Track live pipeline
  counts, retired recordings, clone times and counts over 10 ms. Release
  unpublished alternates if pipeline indexing fails. This is defensive:
  the old Jericho access violation did not identify the cause of the invalid
  read in Detroit's renderer. There is no change to Detroit's allocator.
- **r160:** On the captured view-space billboard pair, preserve vertical
  position instead of feeding zero into the Y dot product. Restore both
  optical centres after the game strips them. Keep the soft-depth lookup
  in its own atlas half. This does not classify every translucent effect
  as a billboard or apply a second head rotation.
- **r161:** Match the captured 3D prompt shader families by fingerprint and
  exact varying interface. This includes non-indexed six-vertex shapes.
  Keep depth sampling at the original projected point even under zoom.
  Unverified 2D draws and active stencil writers are not doubled. The
  generated table is committed: building does not require captures.
- **r162:** Expand the verified stencil silhouette's bounds using both
  clip transforms, not just the right-eye lens difference. Expand matching
  lighting only when the same frame identifies the same depth attachment.
  Unverified, unbounded and ambiguous cases retain the prior clip logic.
  A projected stencil is not evidence of a complete planar mirror texture.
- **r163:** Rig > Shot guard > Depth requests a soft limit with a tighter
  bound near foreground geometry. It never changes IPD, yaw or pitch.
  Camera movement is bounded, not raycast through the game's physics scene.
  Off keeps the original behaviour. Anchor is a stronger manual option.

## Local checks

Start with Native, Ultra 1440, Game filtering, Balanced resolve and
multiview off. Use Chapters > Do Not Save. Compare the same checkpoint
and camera, not different chapters with different effects.

1. Jericho: check the outdoor particles while turning and moving. A
   particle count is not proof that the visible dust used that program.
   For a crash keep the log, time, chapter, action and new dump locally.
2. On the Run > Morning in Motel: turn left and right at the sink. Compare
   both eyes. Note the time of any black mirror or reflection drift. Check
   a controller glyph against its outline at 100% and 140% prompts.
3. Try Depth in a tight space, then return to Off. Look for
   `Native depth guard:`, `usable=1` and increasing `accepted`. Unsupported
   attachments, stale samples or other renderers use the Soft limit.
4. Simulator only: `-SimulatorSeconds 480` requests a drain after eight
   minutes. It does **not** exit the game. Return to the desktop through
   Detroit and verify the launcher finishes. The switch is rejected for
   real headsets.

## Depth copy regression check

On a supported Vulkan device, run `DetroitVRStockGpuTransferTests --depth`.
It uses the production barrier and copy on a depth/stencil render pass
with an implicit final-layout transition. The 18 patches have distinct
values, including both eyes and three recordings of the same command
buffer. Prefix and suffix canaries check the slot boundaries. The fence
wait is in the test only.

For a developer check, enable `VK_LAYER_KHRONOS_validation` with
`VK_LAYER_VALIDATE_SYNC=1` in the test process only. Run
`ctest -C Release -R DetroitVRStockDepthGpu --output-on-failure` from
the build tree. Check that validation actually loaded. A successful pixel
comparison alone cannot rule out a read after a layout transition.

Do not treat these as headset pass criteria without actually testing the
headset. A simulator cannot confirm binocular comfort or controller input.

## Steam simulator observations

Native 2560x1440, two 1280x1440 tiles, game filtering, Depth enabled.
Rates are fresh pairs per second over logged intervals with fresh pairs,
not headset refresh or guaranteed continuous delivery.

- Jericho, Ferndale station: 3,515 fresh pairs over 98.1 seconds of such
  intervals. Shift was in its outline in both eyes. The guard accepted 887
  of 901 samples. No pipeline clone failed. One 905 ms gap, one dark sample
  and two both-eye brightness oscillations occurred at different times.
  The final 50 seconds had no missed gaps, expirations or render skips,
  but still one oscillation. This was before the final depth barrier fix.
  No reproduction of the original crash; no proof of a cure. Outdoor
  dust, as distinct from the captured billboard math, still needs checking.
- On the Run, parking lot: Move Away icon and text together in both
  views at 140%. A post-barrier replay produced 1,534 fresh pairs and
  82 reprojected lighting pairs. The desktop mouse pointer is separate
  from the in-world arrow and its outline.
- On the Run, Morning in Motel: date/time, objectives and Stand Up
  appeared in both views at 140% prompt size. During the opening, the
  log recorded 340 reprojected lighting pairs and matched stencil and
  reflection depth (`linkedMask=1`). Across 224.15 seconds there were
  12,106 fresh pairs, ten gap misses, one expiration and five render
  skips. The worst gap was 285 ms in the opening. There were no sampled
  black frames, brightness oscillation flags or exposure splits. In a
  steady Stand Up window (intervals ending at 13:28:07-13:28:55), 2,831
  fresh pairs arrived in 50.04 seconds, with no missed gaps or skips.
  The last guard report accepted 3,890 of 3,901 samples. These are not
  measurements of the motel office or sink. The remote mouse moved but
  Detroit did not accept the upward gesture. Retest with a real controller.

All simulator tests were shut down, followed by normal game exit through
the confirmation dialog. No new dump was created. No WMR session was run.
