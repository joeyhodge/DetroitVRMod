# r201-r206: reading, Native rendering, comfort and tracked controls

Use a new folder for r206. The r199 launcher, layer and profiles work
together; do not replace one of those files with the corresponding r206
file. Older preferences can be imported into r206. Changing the new options
can produce a version 13 profile that r199 cannot read.

Start with a working Native gamepad configuration. The new visual and
controller settings are opt-in, not automatic changes to Detroit's graphics
settings. To change one while playing, press Insert. From the top row of
Quick settings go left once for Advanced ("Scene and controls") or twice
for the document viewer. The launcher also has defaults under Profiles.

## Reading (r201)

1. Open a magazine in Detroit normally. Press F4 to see a magnified crop.
2. Use + or - for 25% steps, or change zoom, distance, lift and pan in
   Documents. Placement can be stationary or follow the headset.
3. Use the game's own page-turn controls. Press F4 again to return to 3D.
   A game panel or loss of input focus also dismisses it.

This reuses the current left eye as a single OpenXR quad for both eyes.
It removes binocular text disparity but cannot reveal letters that Detroit
did not render. It neither guesses the item type nor reads game text.
F6 remains the separate dialogue prompt control. The two-stick shortcut can
be assigned to Document viewer; leave a way to reopen the settings.

## Rendering (r202-r204)

- **Reflection balance:** For guided Native frames, Water compares matched
  surfaces outside excluded effects. Reflect + FX also allows matching
  inside corresponding reactive regions. The names describe intended use,
  not material identification. The filter projects into the sibling eye,
  checks depth, movement, coverage, color and HUD exclusions, and caps
  the change to 0.018 per channel on the normalized color scale. It never
  copies an eye image or reconstructs a missing planar reflection.
  Transparent edges are protected rather than treated as opaque.
- **Native 2.3 / Vulkan multiview:** A new pipeline no longer forces a
  redundant rebind of unchanged vertex/index buffers or descriptor sets
  with identical layouts and dynamic offsets. Dynamic raster state stays
  conservative. Eligible compact passes can share a 72 MiB copy allowance
  (two at most per schedule); short passes have a 24 MiB cap. This does
  not enlarge the resident cache. Incompatible passes stay on packed
  Native. The existing launch restrictions still apply, including Balanced
  resolve for WMR multiview. Do not enable multiview to test FidelityFX on WMR.
- **Temporal detail:** On regular Native with Reconstruct or FidelityFX,
  try Quality, then compare with As launched. Performance, Balanced, Quality
  and Ultra quality change how much of the available upscaling budget to
  use. Native AA does not enlarge the source tile. The higher levels can
  enhance stable detail where the current frame has valid depth, motion
  and same-eye history. Expansion is not supersampling. Neither this filter
  nor the optional light correction increases the engine's draw distance.

A sustained GPU overrun can cost the last horizontal upscaling step.
The adaptive budget first tries a cheaper pass without optional detail
and sibling checks, keeping depth and motion rejection. It can still
reduce to source resolution if needed. The log identifies this as
"retaining reconstruction before optional surface detail". A dispatch
counter reports that a filter ran, not how many pixels qualified.

## Comfort and controls (r205-r206)

- F3 switches between a stationary cinema screen and the full projection.
  The screen uses separate left and right crops aligned to the common
  lens coverage. It preserves the input mode: Mono does not become stereo.
  The settings panel and performance strip take precedence.
- Automatic shot comfort reacts to a burst of authored shot changes, not
  head turns. It does not trigger F3 or make a live 3D shot flat. It uses
  rig leveling and the existing guarded camera, retains the setting during
  a long shot, and releases on an isolated cut or game panel. It is not an
  engine cutscene flag. Investigation suspends the extra adjustment. F5
  overrides the preset until it is selected again or the session ends.
- Enable both OpenXR controller options in Graphics before launch to
  control Detroit. Smooth turning and game-relative movement remain the
  defaults. A step emits one relative mouse move per stick deflection;
  center the stick before the next one. It is not a calibrated angle.
  Controller-relative walking uses the walking hand's yaw. An almost
  vertical aim suppresses walking rather than guessing a direction.
- The optional aim guide shows a marker and, where layer capacity allows,
  a short beam. Choose Inspect or Tracked. It needs recent valid poses
  from both controllers in gameplay. A marker is a direction indicator,
  not proof of a target hit or a virtual hand. Release the sticks and
  triggers when recovering tracking.

## Verification and limits

Two Steam no-save replays of The Hostage used the isolated OpenXR simulator,
a 2472 x 2416 per-eye target, Native Ultra (1280 x 1440 source per eye),
multiview, FidelityFX, Quality detail and Reflect + FX. These tests used
an RTX 2080 Super. The first 35 panel-free intervals cover the opening
through the stationary hallway. The comparison isolates the budget change
within r206, not a comparison with r199 or physical headset FPS.

| Measure | Before prioritizing reconstruction | After |
| --- | ---: | ---: |
| Seconds | 70.06 | 70.05 |
| Fresh stereo pairs | 3946 | 3938 |
| Pairs/second | 56.32 | 56.22 |
| FidelityFX pairs | 1996 (50.58%) | 3899 (99.01%) |
| Longest gap, ms | 256.568 | 244.355 |
| Empty intervals / dark samples after opening | 0 / 0 | 0 / 0 |

The second replay settled at 1578 x 1440 per eye with optional surface
work deferred. It still had two expiry events and several per-eye
brightness warnings. No failed pipeline builds or multiview guard
fallbacks were reported. The smaller second compact pass was covered by
tests, not observed in this scene. These measurements predate the final
change to release automatic leveling on a cut instead of a timer.

A third no-save replay used the final build with **regular Native Ultra**
(multiview off), FidelityFX, full-resolution HUD patches, Quality detail,
Reflect + FX and Automatic shot comfort. Using the same 35-interval window:

- 3989 fresh stereo pairs in 70.07 seconds (56.93 pairs/s), of which 3948
  used FidelityFX (98.97%). All 5018 queued pipeline builds succeeded.
- The log recorded 3948 paired detail and balance dispatches and 957
  pairs using camera leveling. The simulator showed the elevator, subtitles
  and the movement tutorial in both eyes.
- Both eyes started dark in the opening. After the first visible scene
  there were no dark samples or empty submissions. The longest gap was
  268.452 ms, with two expiries. Brightness warnings remained (eight left,
  nine right, none on both at once). This is not a hitch-free result.

For the first headset check use **WMR / Native / Ultra / FidelityFX**,
multiview off. Choose Quality under Temporal detail, and test Water and
Reflect + FX separately in the same shot. Compare with As launched before
changing other settings. For a separate WMR multiview run use **Balanced**
resolve and automatic transfer instead. The simulator's multiview plus
FidelityFX combination is not enabled for WMR.

Use the GPU transfer tests for mismatched depth/velocity and protected
text. The portable simulator accepted 960 synthetic frames across Native,
Synced, AFR and Mono with the current and legacy Vulkan bindings and both
timeline and CPU fallback synchronization. The Native checks included the
two optional screens and generated controller poses, separate from the
live replays. Physical controller tracking, magazine text,
the Jericho water difference, and headset comfort require hardware and
scene-specific checks. The fact that the simulator accepts a layer does
not establish its legibility on a particular headset.
