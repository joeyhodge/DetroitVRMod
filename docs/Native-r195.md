# Native r190-r195: adaptive resources and camera delivery

Use a separate directory. Do not replace an r189 DLL or copy an old
launcher into this build. Multiview is off by default; the game still
renders both eyes in packed Native when it is off.

## What to try

- For the previous Reverb G2 test choose **System OpenXR**, **Native**,
  **Ultra**, **Auto** transfer, **FidelityFX**, **Auto** performance,
  and leave multiview off. Use the same 100% scene and headset scales.
  Both motion-controller switches can stay off for a regular gamepad.
- For a separate multiview check choose the dedicated **Windows Mixed
  Reality** preset, **Native**, **Game setting** scene scale (100%),
  **Auto** transfer and **Balanced** resolve. Use Desktop first. Select
  **Native 2.2 / Vulkan multiview (test)** under Graphics. A disabled
  checkbox is not a silent request for another runtime. Never compare
  this to a different resolution *and* a different resolve as an A/B test.
- The optional **Rig > Shot guard > Depth** mode samples the actual
  stored Native depth buffer. Off retains the authored camera. Switch
  back to Off for comparisons. No game or global OpenXR settings need
  changing to reset the guard.

The r189 black start was a menu-only session. A successful OpenXR submit
and a lit CPU source do not prove physical headset output. Native's
in-world reconstruction is not the panel renderer. The r195 log records
session visibility, focus, and display period with panel submissions.
If the runtime supplies views before focus, the first focused panel
replaces that provisional position once. An established LOCAL-space menu
stays put across head movement and later dashboard visits.
Keep both startup logs if this recurs; do not assume that a filter
change, rather than the restart, fixed it.

## Implementation

**r190.** The old 288 MiB cap is the starting point, not a reservation.
Two consecutive budget reports allow 320 MiB at 1216 MiB free and
384 MiB at 1792 MiB free. The corresponding retreat thresholds are
896 and 1408 MiB. The layer only grows on a real capacity miss. It
does not add the budget of a small device-local BAR to the main heap.
On absent or ambiguous budget information use 288. Recorded framebuffers
remain pinned until the parent recording is retired, even if the cap falls.
A capacity miss chooses packed stereo and is not a dropped eye.

**r191.** Private atlas pipelines can reuse a versioned, bounded Vulkan
driver cache in `%LOCALAPPDATA%\DetroitVR\Cache\native-v1.cache`.
The loader checks the header, length, checksum, driver version, device
and pipeline UUID. A missing or rejected seed is not fatal. The game
cache is not changed. Concurrent compilers never wait behind the private
compiler or its snapshot. Expensive cache population backs off to the
normal driver route. When supported, the layer uses
[pipeline creation cache control](https://docs.vulkan.org/refpages/latest/refpages/source/VK_EXT_pipeline_creation_cache_control.html)
to try the loaded seed without compiling. An available packed or multiview
pipeline is kept when the other still needs compilation. Misses go to
the ordinary driver; Detroit's own creation flags do not change.
When warm, a cluster of slow lookups or 64 consecutive misses suspends
the check for two seconds. Fast calls pay down isolated spikes. Population
of a cold file still stops after four costly calls for the session.
`privateCalls` measures calls, `warmReady` counts ready **pipelines**
including possible implicit driver hits, and `needsCompile` counts the
other requested elements. None is a count of guaranteed disk hits.
The optional file can be removed with Detroit closed.

For two nearby late submissions, the producer can wait **before**
sampling the next pose, with a 12 ms ceiling and a deadline margin.
There is no new GPU idle, no longer maximum pose age and no re-labelling
of a stale frame as a new one.

**r192.** The zero-jitter FidelityFX row path can keep half the requested
horizontal enlargement with the original row count before going to
quarter width expansion. Both eyes move together. History resets when
the extent changes. Auto can spend 2.4 ms at 90 Hz instead of 2 ms on
this row only while delivery is healthy. Explicit budgets and Performance
do not receive extra time. Sustained overload can still select source
resolution. The full HUD is independently protected.

**r193.** The additional opaque route requires a validated single
RG16F attachment with preserved contents, compatible depth and stencil,
at least 16 recorded draws, verified coverage and bounded transfer cost.
At most one such additional batch per schedule. Other materials, including
unsupported transparency, retain packed stereo. The geometry tests check
both layers, color masks, depth, stencil and reuse.

**r194.** Depth guard reads 15 small patches per eye every third pair,
only on retired recordings. It estimates the lower near-frustum corner
in world space for both eyes, not a fixed cropping rectangle. Two
downward rows, both eyes and two adjacent samples must agree on a
horizontal plane. Only then may a shared camera lift (up to 35 mm)
enter the same view used for rendering and culling. No eye separation
or projection coefficient changes. Cuts and stale data invalidate the
estimate. The guard cannot infer a completely absent or fully clipped
floor, or correct arbitrary geometry intersections.
`floorSamples` counts matching depth patches across the two views,
`floorConfirmed` requires an adjacent agreeing pair of samples, and
`floorLifts` counts applied positive corrections, not generic depth reads.

**r195.** A pair of small, verified scissor rectangles from an identified
blended flare, sprite or billboard can extend the temporal rejection region
in each eye. The existing linked mirror takes priority. Discard both
rectangles if the increase would exceed 1/16 of either eye. The current
and previous regions prevent movement of an effect into the next frame.
Full-screen particles are not inferred from draw counts. At an alpha
transition the neighborhood stays on current color even when the center is
opaque. This does not replace the game's mirror renderer or invent depth
for unclassified transparent effects.

## Replay

Use the opening of The Hostage with **Do Not Save**. Compare the first
35 complete panel-free intervals, not the time spent at the main menu.
Stop the simulator before exiting Detroit.

```powershell
& .\tools\Test-NativeReplay.ps1 -Log $log -Seconds 60 -FirstIntervals 35 -RequireFidelityFX -RequireMultiview -RequireCacheReuse -CheckEyeBalance -RequireHud
```

This tests both eye deliveries, not the physical WMR compositor. A
short replay cannot establish thermal or long-session performance.

## What prompted the changes

In the r189 WMR Native Ultra / FidelityFX run, counting only panel-free
gameplay windows gave 13,069 new pairs in 390.31 s, 244 expirations,
two empty submissions and a 1,926 ms longest gap. The minimum measured
local budget margin was 522 MiB. Some late pairs had already been
queued, and delivery recovered before exit. These timings do not
establish a memory leak or constant degradation. Multiview was **off**;
increasing its cache alone cannot fix that run.

On the RTX 2080 Super the application sees an additional small,
device-local BAR. The cache policy ignores it as a source of extra
budget and checks the memory type of each new allocation. The
controlled cache test holds 4, 5, and 6 simultaneous 63 MiB depth
allocations at 288, 320, and 384 MiB respectively. This is capacity,
not an FPS benchmark at three fixed settings.

## Simulator results on the RTX 2080 Super

Steam, The Hostage, Do Not Save. Native Wide 1344x1512 per eye, simulated
2472x2416 output, multiview, FidelityFX Auto, full HUD requested. The
final r195 run additionally used **Depth**. The reference is a recorded
r189 replay, not a new run. These are first-35-interval comparisons
(about 70 s), not an isolated benchmark of a single change.

| Measurement | r189 | r195 |
| --- | ---: | ---: |
| New stereo pairs | 3,687 | 3,434 |
| New pairs/s | 52.64 | 49.04 |
| FidelityFX pairs | 2,415 (65.50%) | 3,244 (94.47%) |
| Expired pairs | 5 | 1 |
| Empty submissions / dark samples after opening | 0 / 0 | 0 / 0 |
| Longest delivery gap (ms) | 253.923 | 247.022 |
| Peak target cache (MiB) | 252 | 378 |
| Capacity fallbacks to packed stereo | 24 | 4 |
| Private pipeline calls above 10 ms | 112 | 113 |

This is a quality/cadence tradeoff, **not a measured overall speedup**.
The final run stepped down twice, then narrowed the horizontal expansion
once to 1626x1512 per eye. No resolution promotion or repeated switch back
to full resolution was observed. The cold prototype serialized expensive
compiles and is not the implementation shipped here. On the final warm
run, 14,008,536 bytes were loaded, 655 individual pipelines from probed
requests were ready, and 15 short cooldowns let contending workers take
the normal route. The 247 ms transition hitch remains. The longest game
pipeline call was 149.8 ms; the replay does not establish that it alone
caused the gap.

The replay counted 224 compact opaque batches, no GPU guard fallbacks,
59 confirmed floor samples and 170 positive camera corrections. The
simulator showed both views in the low shot and both tutorial prompts
in the hallway. There were 26 mirror exclusion events, no eligible small
effect rectangles, and no simultaneous two-eye brightness flags. This
does not verify the motel mirror or the Jericho particles in a headset.

Extending the same run through 90 intervals gave 8,619 new pairs in
180.11 s, one expiry total, and no empty submissions or dark samples
after the opening. At 60, 120 and 180 s the cumulative peak local use
was 4,072 MiB, with nine multiview target allocations and three evictions
at each checkpoint. The stationary second and third minutes delivered
47.6 and 46.8 pairs/s respectively. This is not a stress test of
streaming through several chapters under WMR memory pressure.

The Release suite passed 68 checks, including six hardware checks.
The physical headset still needs a separate startup and gameplay check.
