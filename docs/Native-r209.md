# Native 2.4: recovering from streaming pressure

This builds on [r208](Native-r208.md). It does not change the render mode,
game settings, source resolution or OpenXR runtime. Multiview is still an
optional optimization for some geometry. **Regular Native is stereo too.**

## Compare on a headset

1. Use the same runtime, checkpoint and graphics options in each run.
   Start with Native, Ultra (2560 x 1440), Game scene scale, 100% in-game
   scaling, Auto transfer and FidelityFX. Use the Auto performance profile.
2. Check **Native 2.4 / Vulkan multiview (test)** last. Watch the Rendering
   page (F7) or Diagnostics while loading a chapter and turning the camera.
   A VRAM pause is not a black frame or a switch to Mono. It may take more
   than a few seconds for multiview to return. No manual toggle is needed.
3. Check both eyes, HUD text and lighting across a cut. To isolate the
   optimization, run the same checkpoint without the multiview checkbox.
   A lower output reduces the actual world-render cost. Do not intentionally
   exhaust VRAM to test this feature.

## Memory decisions

FidelityFX or output above Ultra requires a trustworthy device-local heap
and sufficient budget at startup. During eligible world passes DetroitVR
checks that heap at most once a second. The reserve is 512 MiB, or 1024 MiB
for Ultra+ with FidelityFX. These are process budget readings, not the
amount of physically unused memory on the card.

- Under pressure the normal 288 MiB scratch limit can shrink to 192 or
  96 MiB, or go directly to zero. Only idle targets are evicted. Commands
  already deferred still finish, and their targets stay pinned through
  command buffer or pool retirement. Limits do not preallocate memory.
- With the cache paused the layer still tracks resource lifetimes. Resuming
  requires no outstanding scratch, plus four healthy samples with at least
  the reserve + 544 MiB available. A long sampling gap or pressure resets
  that count. A repeat pause within 30 seconds of recovery increases the
  requirement to eight, then sixteen samples.
- Start again at 96 MiB. Each three healthy samples can raise the cap one
  tier to 192 then 288 MiB. Larger limits still require real demand and
  sufficient budget. The 320/384 MiB tiers cannot consume the guide reserve.
- No automatic retry after a failed startup check, lost or ambiguous heap
  report, or scratch allocation failure. Stay in regular Native for that run.
  Pipelines created without a paired variant still use their packed draws.

## Cuts and reconstruction

For 100 ms after a Native history, rotation or translation cut, or a first
bind taking at least 35 ms, reuse intact multiview targets and guards only.
Otherwise the pass uses the existing packed stereo draw. An idle second
compiler worker may help with a smaller backlog when Detroit isn't compiling
its own pipelines. The cap is still two. Required pipeline creation, GPU
completion and pose deadlines are never skipped.

Auto FidelityFX requires 144 light uploads to increase horizontal detail
and 240 to try two-dimensional reconstruction again. A moderate miss costs
four votes; a cut, delivery pressure or over-budget upload clears the run.
The stricter 2D cost threshold and longer backoff after a failed promotion
remain. A sustained heavy scene can legitimately stay on a smaller target.

## Reading the log

- `Native MV: VRAM pause` and `paired geometry resumed` mark the interval.
  `epochOk` counts newly retired successful GPU guards since resuming.
  Increasing `epochAccepted` alone only means batches were recorded.
  `gpuOk` is the lifetime total and cannot confirm a recovery.
- `cutPacked` counts cold passes left on packed Native. `cutHelpers` counts
  extra worker starts at the smaller backlog and `cutFxHold` counts uploads
  during transition holds. These are not dropped-frame counts.
- `Adaptive XR` logs actual resolution changes. Compare `firstBindUs` and
  delivery gaps separately; a driver compile and a gap can overlap.

## Validation and limits

- The budget test replays the r208 WMR dip to 414 MiB free with 120 MiB
  pinned. It covers an interrupted recovery, repeated pressure and a change
  of heap. A small Vulkan test drives a synthetic budget dip, resets the
  old recordings, rebinds fresh targets and checks both the guarded pair
  and the original draw. It does not exhaust VRAM on the test PC.
- On the RTX 2080 Super, the Vulkan validation runs matched the packed
  reference in 48 full and clipped cases and eight FidelityFX sizes.
  The transport smoke test accepted 960 synthetic frames across four modes,
  two bindings and two synchronization paths.
- Steam, The Hostage, Do Not Save: simulator at 2472 x 2416 per eye,
  Native Ultra, FidelityFX Auto and multiview. The complete log intervals
  contained 7,638 fresh pairs. The stationary 66-second hallway sample
  delivered 3,852 (58.3/s), with no dark or both-eye flicker samples in
  that window. There were 11 short GPU timeouts and three single-eye
  brightness flags per eye in that window. These are not headset results.
- Over the run, 6,913 GPU guards passed, with four capacity misses handled
  by packed stereo and no cache errors. The peak scratch was 360 MiB.
  This scene did not trigger a live VRAM pause. The game kept the
  1876 x 1440 horizontal resolve: about 1.3 ms per upload was above the
  1.032 ms promotion threshold at 90 Hz. Do not infer full resolution or
  a speedup from the number of multiview passes.
- There were 14 history cuts, 73 reconstruction holds and 13 transition
  helper starts. The longest opening gap was 332 ms; the two camera
  entries were 330 ms apart. The largest measured first-bind wait was
  7.35 ms. That does not explain the entire gap. This change does not
  synthesize a missing game frame or remove all streaming hitches.
