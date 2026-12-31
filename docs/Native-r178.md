# Native reconstruction and OpenXR controls (r174-r178)

Use the launcher from the new directory. Older packages are independent;
do not unpack the new files over r173. Start at **Native > Ultra (1440p)**,
**Auto** transfer, **Game** scene scale and textures, 100% XR scale.
Keep Detroit HDR off. Use a fixed viewpoint to compare the options in
**Graphics > Color resolve**. No global runtime, headset or game setting
is changed by these filters.

- **Balanced** is still the default and comparison. At 2560x1440 the game
  produces two 1280x1440 tiles, not two 2560-wide images.
- **Edge** filters each eye independently in both dimensions. A bounded
  neighborhood and diagonal edge estimate limit ringing. No history or
  motion data is needed. Try this first for distant foliage and signs.
- **Reconstruct** adds same-eye, depth-checked reprojection on compatible
  direct GPU paths. This is experimental. It needs the final camera and
  a matching, full-resolution depth input. Motion vectors reject
  disagreement; they cannot move a sample across eyes. The original
  motion pass and all desktop targets remain Detroit's. There is no
  learned model, optical flow, frame generation or added raster jitter.
  It cannot restore missing texture mips, geometry or detail from a
  different time. Leave the in-headset stability setting enabled.
- On unsupported adapters, a host transfer, unmatched viewport, unavailable
  guides or an interrupted history, expect spatial color instead of a stale
  reprojected image. If the larger compute pipeline or buffers cannot be
  created, check the log for fallback to the width filter or plain copy.
  Ultra+ and higher source sizes can exceed the guide limit. Do not
  increase resolution to force the history filter.
- **Multiview** is still a launch-only experiment. The simulator can try
  combinations up to Ultra. WMR multiview retains its Auto/Balanced
  restrictions. Keep multiview off to compare Edge and Reconstruct in WMR.
  A private render pass can replace a verified batch, not all drawing. The
  renderer checks attachment locations separately from image indices.
  Read-only, loaded attachments stay packed when no draw can write them.
  Repeated cache pressure keeps the affected color pass in regular Native
  at that size, not a different stereo method.

## Simulator comparison

```powershell
.\DetroitVRSession.exe -Mode Simulator -Stereo Native -NativeOutput 1440 -Transfer Auto -SimulatorG2 -Resolve Edge
.\DetroitVRSession.exe -Mode Simulator -Stereo Native -NativeOutput 1440 -Transfer Auto -SimulatorG2 -Resolve Reconstruct
```

Run one at a time. The optional **SimulatorG2** switch requests **2472x2416**
per eye in that run's isolated simulator settings, for comparison with
the recorded WMR output. It is not a G2 lens, controller or runtime emulation.
Compare actual tile, resolve and XR dimensions. When upload times are high,
Reconstruct reduces expansion above tile size to half, a quarter, then zero
before suspending history. Recovery requires at least 360 light samples;
returning to overload within 1,800 samples increases the next recovery window
up to 1,440. The allocated headset image dimensions stay fixed.
Stop the simulator from the launch console and wait for the
stopped message **before** exiting Detroit normally.

## What the counters mean

The launcher diagnostics and `Stock XR interval` log summarize submitted work:

- `edge2D`: pairs using two-axis spatial reconstruction.
- `depthPairs` / `velocityPairs`: accepted depth / velocity for that update.
- `guidedPairs`: history-enabled dispatches, not pixels known to have blended.
  Each pixel still rejects out-of-frame motion, depth changes, disocclusions,
  alpha changes and large color steps. Recognized subtitle bands bypass blending.
- `jitterPairs`: nonzero camera sample offsets observed, not new samples added
  by the filter. Zero is normal when the game's jitter is suppressed.
- `guideBusy`, `unsupportedGuide`, `depthConflict` and `velocityConflict`
  on sampled atlas records distinguish pressure, unsupported usage and
  ambiguous data. `stablePacked` counts bypasses of a capacity-limited
  multiview color pass, not missing eyes.
- `flickerL/R/Both` look for alternating brightness on a sparse grid
  **before** reconstruction. They can also react to real scene motion.
  They cannot certify what was visible in a headset. With matching depth
  and velocity, Reconstruct damps small neutral pulses on locally flat,
  near-stationary surfaces without extending the color limits at edges.

For the new controller actions, see the [controller guide](DetroitVRStockProfiles.md#tracked-controllers).
The runtime negotiates [Touch Plus and Touch Pro](https://github.com/KhronosGroup/OpenXR-SDK/blob/main/specification/registry/xr.xml)
and [Steam Frame](https://partner.steamgames.com/doc/steamhardware/steamframe/input?l=english)
individually. A passing simulator or synthetic input test does not prove
physical controller availability or visual comfort.

## Release candidate observations

The Steam simulator replay used The Hostage, Native Ultra, SimulatorG2,
multiview and Reconstruct. The reported intervals covered 33.65 seconds
including the opening fade. Of 1,556 same-update pairs, 1,526 had both
guides and 1,466 used history. The sparse input checks flagged three
left-only and five right-only brightness changes, none simultaneous.
Those are not measurements of the final light reaching either eye.

**Not cleared for headset use as a combination.** At the hallway camera
change the fresh-frame gap reached 3.36 seconds. Two consecutive camera
updates were 3.28 seconds apart. The mean GPU upload in the warning
interval was 1.46 ms; it does not measure the entire render or explain
the stall. Both eyes resumed, with 162 fresh pairs in the next two
intervals. The launcher correctly warned to stop. Use Balanced with
multiview off as the control. Before expanding headset support, compare
the same transition with and without multiview and capture camera,
queue and present timings across the cut.
