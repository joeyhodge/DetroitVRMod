# r166: tracking, delivery and Native checks

Use a separate folder. The simulator comparison uses the Steam game, Native,
Ultra 1440, Balanced resolve, Game filtering and multiview off. Depth shot
guard and 140% prompts are test settings, not forced on startup. Keep r163
and its preferences intact for comparison. No service or runtime change is
required.

## Timing

- **r164:** Predict the two eyes together when the camera is claimed. Learn
  the difference between that base target and the subsequent OpenXR frame
  target, not the time spent on the CPU. After twelve good samples for one
  shot and reference space, subtract 2 ms from the shortest interval and
  apply at most half a refresh period or 6 ms, whichever is smaller. Increase
  in 0.5 ms steps; reduce immediately. A slow lookup can be retried once
  before either eye owns the frame. A rejected future time falls back to
  the original target. There is no second pose applied to rendered pixels.
- **r165:** Observe the actual single-copy lane in Native. After a panel,
  collect eight usable fence observations without a blocking driver wait.
  Before sampling a third Native frame, if the first is about to retire,
  allow a 0.6-2 ms interruptible wait for its completion signal. The camera
  thread does not wait on a Vulkan fence or hold the frame lock while asleep.
  Missed or slow wakes cause backoff. A driver wait of 4 ms or more still
  disables further fence assists for the session.
- Use Diagnostics or the exported interval CSV. The base and adjusted target
  gaps are in OpenXR time, **not** measured physical motion-to-photon latency.
  The optional same-time pose audit is read-only, at most twice a second
  in the simulator or when requesting performance diagnostics. It compares
  poses, not headset images.
- For a launch-only comparison, set `DETROITVR_FIXED_PREDICTION=1` to
  disable adaptive lead or `DETROITVR_LEGACY_PACING=1` to disable the
  new pacing policy in the process that starts the launcher. Unset them
  for ordinary use. Neither switch restores r163's rendering code.

## Native rendering

- **Jericho:** Compare the symbol prompt in both eyes, then walk outdoors
  and turn near dust. Four simple and four soft-depth particle vertex
  variants use the per-eye lens mapping. This is not a blanket change to
  every screen-space effect.
- **Prompts:** Match the recognized 3D Scaleform shader families on the
  graded scene, including batched, offset and instanced draws. The narrow
  stencil exception is for a six-index mask and matching texture, solid
  and glyph programs on a zero-cleared disposable stencil only. Colourless
  writers can have blending disabled. The ink requires the mask to have
  been split successfully in the same recording and pass. A later stencil
  clear retires that mask. Keep the game's stencil ops and draw arguments.
  The five recognized fragment programs keep the original depth sample.
  For those programs only, a nonzero depth fade below 72% is lifted to
  72%. This is a multiplier on authored alpha, not a minimum pixel
  opacity. A zero fade, hidden option or empty texel stays invisible.
- **On the Run, Morning in Motel:** Look toward the bathroom sink, turn
  both ways, then check controller symbols inside their outlines at 100%
  and 140%. A reflection can share the expanded per-eye mask bounds only
  with matching depth, stencil bits, viewport, source rectangle and frame.
  Retain the authored rectangle in both tiles, along with the projected
  aperture, even when they do not overlap. For a depth-tested geometry
  draw to reuse a mask, both faces must also perform a read-only equality
  test. The Native atlas log's `portalWorld` counts candidate draws and
  `portalMatched` counts those linked to a recorded mask. A match does
  not prove a complete reflected scene or supply a missing game texture.
- **Rig > Shot guard > Depth:** Use coherent near-centre samples from both
  eyes. Allow up to 30 mm extra margin for a surface approaching between
  adjacent observations, not after a cut or skipped pair. This limits head
  translation; it cannot change the underlying scripted camera path.

## Checks and remaining headset work

Steam, simulator, no-save chapter replays. Rates below count new pairs
in the intervals containing pairs. They are not a display refresh rate
or a frame-rate comparison against another build.

| Check | Jericho, station to outdoors | On the Run, Morning in Motel |
| --- | ---: | ---: |
| New pairs / world intervals | 9,388 / 274.22 s | 13,563 / 306.24 s |
| New pairs per second | 34.24 | 44.29 |
| Median of per-interval target gaps, base to adjusted | 46 to 42 ms | 35 to 30 ms |
| Late pairs / expirations | 1 / 17 | 0 / 5 |
| Gaps above 100 ms / longest | 18 / 321 ms | 14 / 234 ms |
| Both-eye brightness oscillation flags / dark samples | 23 / 2 | 0 / 0 |

The Jericho run included a transition to a panel and back to the world.
The flags during motion and cuts are not a measurement of visible flashes.
After this run the worker was changed to collect fresh timings after a
panel before using short fence assists. At the motel's stationary Stand Up
prompt, 1,334 fresh pairs over 24.02 s had no gaps over 100 ms. The last
50 seconds at the sink averaged 40.28 pairs/s. No new crash dump appeared
after stopping the simulator, then exiting Detroit, in either chapter.

The motel replay **reproduced** the dim choices and the missing reflection.
The corrections for both were made **after** that replay. At the sink the
projected right clip ended at x=1811, while an uncorrected half-width draw
would start at x=1859. The regression test checks both limits, rejects the
wrong depth, viewport and stencil, and prevents crossing the eye boundary.

Offline checks using local captures (no captured assets needed to build):

- Validated eight particle variants and the reflection pair with
  `spirv-val --target-env vulkan1.1`. The 219-module UI set produced
  48 transformed vertex and five fragment programs, all validated.
- `DetroitVRPrivateCameraResourcesTests --stock-hud <grade> <hud> <gfx> <prompts>`
  accepts an optional prompt directory with the two original mask modules
  named by their SHA-256 prefixes, `61907940ec5a83b2.spv` and
  `65b097fbf02c5a5d.spv`. It checks the graded pass and pipeline gates,
  wrong-pair rejection, mask recording, ink and stencil retirement.
- A local offscreen Vulkan check with the original mask and glyph programs
  compared 60 images with swapped per-eye depth, multiple fades and glyph
  coverages. A second check exercised the two captured portal programs
  over 64 stereo cases, including head turns and occlusion. These tests
  check raster coverage, **not** what Detroit paints inside the mirror.

Next visual check: Morning in Motel, options over the bed and at the sink.
Look for readable choices in each eye and button symbols inside their
outlines, then turn at the mirror. If the reflection remains black, capture
the sink scene with the mirror visible; mask coverage alone cannot tell
which draw supplied the missing colour. No WMR result is claimed.
