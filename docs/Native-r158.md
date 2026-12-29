# r158 Steam candidate: what to check

Use a fresh folder, not an in-place upgrade. Keep r148 with its settings.
For the first comparison use the same runtime and headset, Native, Ultra
(2560x1440 combined), Game texture filtering, 100% scene scale, Auto transfer,
Balanced resolve and multiview off. Close the game normally before switching.
Do not change every option together.

## Changes since r148

- **Filtering and startup:** The older AF16 run changed six sampler classes,
  starting with a 1x, effectively unbounded LOD range before OpenXR startup.
  It had panel submissions but that says nothing about their pixels. The
  revised filter only raises bounded, already-anisotropic trilinear repeat
  samplers. Observed at startup: just one 4x / max LOD 9 class promoted to
  16x. This is a narrower eligibility policy, not proof that the 1x sampler
  alone caused black output. A periodic `Accepted panel source` line now
  measures a sparse grid in the existing CPU-side panel copy. It cannot
  detect a compositor or physical headset failure.
- **Prompts:** Native pairs two more exact depth-sampling program pairs on
  the graded pass. One is batched color, the other a solid quad. Verify both
  eyes at 100% and 140% with a controller and move your head. Test the icon
  and the outline, not just the label. F6 temporarily switches all recognized
  world prompts to the Detail page's dialogue size. Inspection takes priority.
  The settings control does not automatically identify dialogue.
- **Frame delivery:** Native accounts for both eyes on its single lease.
  With a cluster of late frames and spare time, the scheduler can wait up to
  5 ms before sampling the next pose. It does not extend the old pose deadline.
  Adaptive resolve now takes longer to recover after repeated overload.
  The resolve excludes matched subtitle bands from detail and history
  filtering and rejects motion estimates outside the available samples.
- **Native 2.0:** Quality and Ultra can opt into multiview with the existing
  pass checks and regular Native path for unsupported work. The launcher
  checks are not a visual test of either tier. Keep it off at first.
- **Camera:** Rig > Shot guard > Soft 6 cm limits the midpoint, not the
  distance between the eyes. Try Anchor if leaning or a camera offset puts
  you behind nearby geometry. It keeps the authored camera origin and head
  rotation but removes head translation. Neither mode detects walls.
  Cinema Y horizon correction applies to authored motion only.
- **Spectator:** A short, same-swapchain recovery can reuse the previous
  desktop image. The actual panel is copied before the desktop correction.
  This does not replace headset pixels or bypass the stereo checks.
- **Launcher:** Find installed games, choose whether to start the client,
  restore Last successful graphics and copy timing CSV from Diagnostics.
  A nonzero game exit, terminal rendering loss or new game crash dump
  prevents a bad run replacing the saved settings. Local memory usage and
  budget appear only when the adapter exposes the budget query.
- **OpenXR controllers:** The optional settings bindings are per launch,
  not Detroit gameplay controls. A failed attachment does not remove keyboard
  or gamepad support. See [controls](DetroitVRStockProfiles.md).

## Evidence and remaining checks

The development build was driven through Steam > On the Run > Morning in Motel
in no-save mode with Native Ultra, AF16 and the simulator. The panel and
background were visible. The stationary Stand Up mouse prompt stayed together
in both eyes. In the 36 two-second world intervals at that prompt there were
4,051 fresh pairs (56.2/s), no expired pairs or sampled black images, and a
43.5 ms maximum gap. The 20 preceding world intervals included two expirations,
12 gap misses and two spectator misses. That is not a motel-office benchmark.
The final prompt additions and shot guard were made after this replay.

The two additional marker pairs came from unpaired Native records in the
headset session. The vertex programs write clip position and their matching
fragment programs use it for depth. The offscreen tests exercise indexed
quads and a nonzero transform index, checking the raster footprint and depth
lookup independently at 100%, 140%, 160% and 200%. The stock vertex programs
were also run locally with synthetic inputs and a diagnostic fragment shader.
The tests in source use original synthetic fixtures. No game shaders go in
the repository or release. A passing test cannot identify the texture of an
individual button, or prove the live HUD pipeline passed all stencil checks.

For the next headset test, note the time if a symbol separates or a mirror
goes black. `Native graded HUD` includes indexed draw counts, pairing outcome
and rejected raster flags. `Native reflection` records the IBL clip and
aperture decision. A clipped lighting pass is not proof of the bathroom
mirror's source. The sink reflection and controller symbols still require
an in-room check. Compare the office's fresh pairs, queue latency, expirations
and gaps to the bedroom, not to a menu or paused interval.

The earlier r148 crash was a read access violation in the game's renderer
during pipeline preparation. A failing instruction in Detroit does not
identify what invalidated that data. No game allocator or executable patch
is part of this change. Keep any new dump and matching log local.
