# Native lighting and reflections (r146)

Use the same [Native / Native 2.0 settings](Native-r145.md) as r145.
The fixes apply with multiview both off and on. There is no new global
brightness correction and no increase in the scene resolution.

## Why the previous warning was misleading

In The Hostage's opening, the two simulated lenses place the same distant
feature about 224 pixels apart within each 925-pixel-wide view. Sampling
identical screen coordinates therefore compared different parts of the
shot. A second, small reflection pass occurred during the same shot,
including with multiview disabled.

There were two separate issues:

- **Reflection bounds.** The two halves inherited the same local scissor.
  For the captured 1850x1041 target the left clip started at x=388 and
  the right at x=1313, exactly 925 pixels apart. This ignored the difference
  between lenses. The right scissor now follows the live pair's
  horizontal and vertical projection and bounds the possible depth shift
  from the actual near plane. The projected rectangle is conservative;
  Detroit's [stencil test](https://docs.vulkan.org/spec/latest/chapters/fragops.html)
  still decides which pixels receive lighting. Only the recognized portal
  geometry and a matching read-only lighting test that rejects background
  qualify. A full-frame pass keeps its original viewport and ray mapping.
  Unknown stencil state does not authorize expansion.
- **Brightness diagnostics.** Pre-resolve comparisons use the exact
  submitted camera ticket and the scanlines that were already sampled.
  Mean-subtracted patches must match in both directions. The signed
  brightness difference is kept for voting. Low texture, occlusion,
  ambiguous matches and unsupported vertical offsets do not count as
  evidence that exposure matches. These measurements do not change pixels.

## Per-eye stabilization

The Native temporal resolve uses the same eye's history for small,
approximately neutral changes on low-gradient surfaces. It applies a
bounded luminance correction, not a spatial blur or an average between
eyes. Current neighbors veto the extra correction at edges. A large
change or color shift keeps the original rejection rules. A changed
alpha, a verified subtitle band, or invalid history (including a cut)
blocks reuse. This is not motion-vector reconstruction. Turning temporal
stability off bypasses the new correction without disabling the scissor fix.

The hardware regression sends a controlled alternating signal through the
resolve. With default stability, the 8-bit swing went from 16 levels to 8
in **each** eye, with both Balanced and Reproject. Tests also cover edges,
chroma, text with contrast disabled, alpha and camera cuts. This is a test
of the filter, **not** a measured 50% improvement in Detroit.

## Simulator results and limits

Steam, RTX 2080 Super, Desktop / Auto / Balanced, 925x1041 scene pixels
per eye. The control used the previous regular Native rendering path plus
capture instrumentation. All three were separate no-save runs with samples
enabled. Counting only log intervals with fresh same-update pairs, compare
intervals 2-16 (opening, about 30 seconds) and 21-40 (stationary hallway,
about 40 seconds). These are not headset refresh rates.

| Path | Opening pairs/s | Max gap | Hallway pairs/s | Max gap | Projected / clipped pairs |
| --- | ---: | ---: | ---: | ---: | ---: |
| Native control | 56.66 | 230 ms | 59.03 | 81 ms | 0 / 38 |
| r146 Native | 55.66 | 539 ms | 59.20 | 70 ms | 35 / 35 |
| r146 Native + multiview | 56.09 | 173 ms | 58.70 | 84 ms | 32 / 32 |

- Across the first 40 intervals of both updated runs, all **67** raw
  differences coincided with clipped reflections. None lacked
  reliable matches. There were **0 broad exposure differences in 212
  reliable checks** including controls. The projected right bound moved
  to x=925 with width 181, clipped to its own tile. The original raw
  difference persists: the fix is not forcing both eyes to the same mean.
  Rechecking four captured control pairs offline also found no broad
  exposure mismatch. The original warnings do not establish that
  multiview caused an exposure step.
- Both updated hallway windows had zero dark samples, empty submissions,
  expired pairs or large reversals. Local alternating tiles still occurred:
  one left in regular Native, three left and one right in multiview.
  A later interval outside that window also flagged alternation in both
  eyes with a maximum returning step of 18/255. These input samples cannot
  establish whether an oscillation was visible after the resolve.
- The opening included the dark fade, gaps in both modes and one large
  left-eye reversal in regular Native. The 539 ms gap was at a later
  camera cut (14 to 15), not during the clipped reflections. The two
  delivered poses were sampled 549 ms apart. The new pair finished 25 ms
  after its sample. This does not identify the upstream cause. Sample
  exports also affect timings. These runs do not prove a speedup or rule
  out visible flicker.
- Multiview reported 12,239 completed guarded passes, zero guard fallbacks,
  no cache errors or limit hits, nine scratch allocations and a peak of
  244 MiB. Ineligible draws still use regular Native by design.

After these runs, an additional bottom-only mask edge case was corrected.
CPU and Vulkan tests verify upright and inverted viewports. In the GPU
case the left clip stays 800 rows tall and the right reaches 832, with
full-frame texture coordinates intact. That synthetic case was not observed in
the replay. Both WMR launch options passed file and settings checks;
no physical headset was tested. Compare regular Native first, then the
one-launch multiview option. Stop if the view flashes or is uncomfortable.

## How to read a repeat test

In `detroitvr.log`, compare the following fields in the same
`Stock XR interval`, not a nearby pipeline creation or draw message.

- `clippedIblPairs` and `reprojectedIbl`: paired frames containing
  clipped image-based lighting (IBL) and frames with at least one
  projected scissor. They are frame counts, not shaded pixel counts.
  `Native reflection:` gives the actual bounds for the first few draws.
- `exposureSplit`: the original same-coordinate screen difference.
  `matchedChecks` counts reliable checks, with at least 8 distinct
  patches across at least 4 rows and 2 horizontal regions. `matchedPoints`
  counts candidate matches accumulated during the interval.
- `matchedExposure`: at least 75% of the matched patches in a reliable
  check differ by 8 or more brightness levels in the same direction.
  `unmatchedSplits`: broad differences without enough matching detail,
  **not** passes. Checks run on clipped lighting, broad differences and
  periodic controls, not all frames.
- `flickerL/R/Both`, `reboundL/R/Both` and `darkSample` are still
  pre-resolve. Motion, shot changes or a deliberate fade can trigger them.
  They do not measure headset output, local highlights or every flash.

For the same no-save comparison use Chapters > The Hostage > Mission Start >
Do Not Save. Leave Connor at the first movement prompt for at least a minute.
Use two separate launches with the same options, changing only multiview.
For example, from the package directory:

```powershell
.\DetroitVRSession.exe -Mode Simulator -Stereo Native -NativeOutput Desktop -Transfer Auto -Resolve Balanced -Multiview Off -SampleAtlas
.\DetroitVRSession.exe -Mode Simulator -Stereo Native -NativeOutput Desktop -Transfer Auto -Resolve Balanced -Multiview On -SampleAtlas
```

`-SampleAtlas` is only for simulator analysis. It adds up to four
raw samples around clipped reflections to the usual fixed samples.
Omit it for ordinary play and performance tests. Exit each simulator
through the launcher stop action before quitting Detroit from the title.
