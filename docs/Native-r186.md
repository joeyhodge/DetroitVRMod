# Native reconstruction and controller recovery

Start with **Native**, **Ultra**, **Auto** transfer, **Game** filters,
100% game/XR scale, **Reconstruct** and multiview off. Change one setting
at a time at the same checkpoint. Do not use a simulator result to infer
headset comfort, actual controller tracking, or GPU headroom in another scene.

## Motion controllers (r182.1)

Steam and a gamepad remain the recommended controls. Motion controls are
opt-in per launch. During a focused session, interaction profile changes
cancel held controls, clear the pointer and rearm input. DetroitVR also
polls the active profiles once a second if the runtime supports it. The
action set stays attached. A failed initial space allocation can now be
retried without restarting Detroit. An active pose that stops locating
prompts up to two repair attempts per affected hand, two seconds apart.
The previous spaces stay valid until both replacements succeed.

Pause and release all buttons when a controller wakes. Check **Hands** in
the headset menu. If the runtime still reports no poses, wake or restart
both controllers and refocus Detroit. Check `xrBound` and `xrPoses`
(hand masks: left 1, right 2), `xrTracked` (both hands), `xrProfileChanges`,
`xrRepairs`, `xrRepairFailures`, `xrRecovered` and `xrSyncErrors` per log
interval. A repair only means that the runtime created new spaces.

## Per-eye filtering (r183 and r184)

**FidelityFX** (`-Resolve FidelityFX`) is an experimental Native option.
It uses pinned [AMD FSR2 shader kernels](https://github.com/GPUOpen-Effects/FidelityFX-FSR2/tree/1680d1edd5c034f88ebbbb793d8b88f8842cf804)
for upsampling, history clipping and accumulation in DetroitVR's packed
buffer pipeline. It does not run the full SDK, synthesize frames, require
an AMD GPU, or download anything at launch. The game supplies SDR color,
not a pre-exposure buffer or a verified reactive mask.

Look for `fxRequested=1 fxReady=1` at allocation and nonzero `fxPairs`
during 3D playback. A pair requires a larger output, direct GPU input,
matching depth and velocity, valid current and previous cameras,
bounded sample offsets and accepted history. Missing inputs, a cut,
a vignette or a dropped pair can select the ordinary resolve
(`fxFallback`). A dispatch is not evidence that every pixel used history.

Both guided options reject previous samples across depth discontinuities.
At textured edges, inconsistent velocities or depth in the current footprint
also reject history. A still surface can retain more detail; highlights,
transparent pixels, HUD areas and mirror regions favor the current image.
Each tile only reads its own color, motion, depth and history. There is no
new CPU readback.

## HUD and dialogue (r185)

Enable **Full-resolution HUD regions** (`-FullHud`) with Reconstruct or
FidelityFX. If the world is being resolved below XR resolution, up to
four non-overlapping regions per eye can be replaced from the original
tile after the world blit. The subtitle band takes priority, followed by
paired scissors. A region must fit both eyes and the available scratch
space before the depth history. The combined patch budget is a quarter
of the output. Mismatched formats, crops, pressure or a full-size world
can mean no extra pass. These are pixel patches, not new vector glyphs.

**F6** toggles the supported dialogue reader. When a marker is present,
the reader can use the uncapped current image without temporal blending
instead of guessing a crop. Extreme load still overrides this preference.
Check `hudComposite` (pairs), `hudPatches` (patches per eye) and
`dialogueHQ` (reader pairs). Menus and the spectator are not redrawn
from these patches.

## Guarded multiview (r186)

The **Native 2.1** checkbox is experimental and resets after launch.
The simulator additionally accepts Wide (2688x1512) and Wide+
(3072x1728). WMR retains its Desktop, Quality and Ultra restrictions,
with Game scene scale, Balanced resolve and Auto transfer. Other runtimes
use regular Native. Both paths still have the same source resolution.

Indirect draws can be compacted in original order from up to 32 runs
of readable source buffers, with aligned strides and checked ranges.
The 4096-command guard and cache budget have not increased. A failed
instance check selects the entire original stereo batch. `multiSource`
and `repacked` count recorded opportunities, not GPU verdicts. Check
`gpuOk`, `gpuFallback`, `cap`, `poolCap` and `cacheErrors` separately.

## Repeating a comparison

Build in an empty directory after changing shared data structures. Do
not edit shared headers during compilation. From the source directory:

```powershell
& .\build\bin\DetroitVRSession.exe -Mode Simulator -Stereo Native -NativeOutput 1512 -SimulatorG2 -Resolve FidelityFX -FullHud -PerformanceProfile Auto -Multiview On -SimulatorManifest $env:DETROITVR_SIMULATOR_MANIFEST
```

Use Chapters > The Hostage > Mission Start > Do Not Save. Check the
elevator, first camera cuts and stationary movement tutorial in both
eyes. Stop the simulator before exiting the game normally. Check the log
from that run (not an appended log containing several sessions):

```powershell
& .\tools\Test-NativeReplay.ps1 -Log $log -RequireMultiview -RequireFidelityFX
```

Use `-RequireHud` only when the GPU budget reduced the world and text
was visible. The checker includes zero-delivery intervals after the first
3D sample, skips panels, checks sampled eye sizes and flags empty
submissions or a gap of at least a second. It cannot see an individual
flash or measure physical headset latency.

## What the Steam replay verified

The clean Release build passed 66 tests including six hardware tests.
The simulator also accepted 60 synthetic frames for each combination of
Native, Synced, AFR and Mono with the current and legacy Vulkan bindings.
Only Native was tested in the game for this comparison.

For the no-save opening of The Hostage, the simulator requested 2472x2416
per eye. The spectator and both simulated eyes showed the hallway and
movement tutorial. Measurements below include the opening shots and cuts,
not loading panels. These runs have different durations and settings;
they do not isolate the performance cost of any one feature.

| Wide, Auto budget, full HUD | Time | Fresh pairs/s | Max gap | Expired | Missed spectator holds |
| --- | ---: | ---: | ---: | ---: | ---: |
| r182 Reconstruct, regular Native | 54.05 s | 57.26 | 274 ms | 1 | 7 |
| r186 FidelityFX, multiview | 70.03 s | 54.66 | 380 ms | 6 | 12 |

- The r186 replay delivered 3828 fresh pairs, all with depth and motion.
  All 57 sampled depth, color and tile sizes agreed. No empty submissions
  or dark samples after the opening fade were recorded. The largest gap
  coincided with a 366 ms camera tick and a simultaneous brightness flag.
  The last 30 seconds had 1674 fresh pairs, no expirations, no missed
  spectator holds and no simultaneous brightness flags.
- Auto reduced the post-render work to step 3 (1344x1512 source per eye)
  early in the replay. Only 50 pairs (1.31%) used FidelityFX. The other
  3778 used the regular resolve. The HUD replacement ran on 52 pairs.
  This checks fallback behavior, **not** sustained upscaling quality.
  Keep Reconstruct as a control and do not infer a headset speedup.
- The GPU accepted 3267 guarded batches, with 26 cache limit events and
  no guard fallbacks or cache errors. Multi-source repacking, the F6 reader,
  Wide+, physical controller reconnection and WMR were not exercised live.

An earlier incremental test build mixed two frame layouts, 48 bytes apart.
It produced invalid depth dimensions and long gaps on the spectator and
simulator. The shared frame recorder now links through the size and
alignment of its frame type. A deliberately mismatched consumer failed
to link. This does not catch a layout change with identical size and
alignment; keep using a clean release build.
