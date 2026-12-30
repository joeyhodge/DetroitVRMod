# Native r196-r198: delivery during scene changes

Install in a separate folder. Keep r195 intact; never combine a DLL and
launcher from different releases. No change to Steam, Detroit's shader cache,
the active OpenXR runtime or global graphics settings is required.

For a repeat of the r195 Reverb G2 playtest, start DetroitVRLauncher.exe,
use System OpenXR, Native, Ultra (1440p), 100% scale, Auto transfer,
FidelityFX and Auto performance. Leave multiview off. Use Game filtering
to start, or AF16 for comparison with a previous AF16 session. Leave both
motion-controller switches off when using a regular gamepad.

## What changed

- **r198** prepares eligible packed and multiview geometry pipelines on a
  bounded queue. The first worker starts immediately. A helper starts
  at eight pending recipes, or 32 if Detroit is still inside another
  pipeline creation call. A draw uses the ready result, claims its exact
  recipe or joins its in-progress compilation outside the atlas lock.
  It never has to drain the queue first. Driver calls can still contend.
  The game creates its own original pipelines on its own schedule.
- **r197** targets the measured tail of the last eight or more usable
  single-source copy fences instead of spending two early waits on a GPU
  taking more than 8 ms. One short optional wait per steady image; pressure
  or an imminent deadline preserves the second chance. Normal polling,
  image ownership checks, delivery deadlines and required waits before
  swapchain release remain in place.
- **r196** reuses the three matching packed colors already read for cubic
  interpolation in the zero-jitter horizontal FidelityFX path. It also
  reuses the validated center motion and depth in the guide footprint.
  No lower resolution, shared eye history, or change to the HUD, disocclusion
  and reflection exclusions is needed.

## Pipeline safeguards and diagnostics

All deferred state is copied before returning to the game. A recipe uses
private shader data, a private layout created while the descriptor set
layouts are valid, and a private compatible render pass. Sharing checks
full recipe bytes and module/layout generations, not just raw Vulkan
handles. Original descriptor bindings, material specialization and the
multiview/pass decision remain per pipeline. The queue is bounded at
4,096 pending jobs, fragment source retention at 96 MiB and the private
single-pass pool at 96 distinct shapes. Unsupported or over-budget inputs
use the existing synchronous path. Shutdown drains active jobs before
either the device cache or multiview passes are destroyed.

Only a background worker can refill a warm probe miss. A partial hit
retains the successful handle and builds only the missing sibling. The
new cache uses `%LOCALAPPDATA%\DetroitVR\Cache\native-v2.cache`; a compatible
v1 seed can be read but is never overwritten. No pipeline handle, recipe
or raw shader gets saved to the cache file by DetroitVR. To diagnose the
workers separately, set `DETROITVR_PIPELINE_WORKERS=0` only in the process
launching DetroitVR and exit that shell after the comparison.

`tools/Test-NativeReplay.ps1 -Log <log> -RequirePrewarm` checks for queued
work, completions and first binds that found ready pipelines. Counts for
queued work, cache probes and failures include loading panels. First-bind
statistics, GPU waits and gap measurements cover panel-free gameplay.
An original game call, queued compile and first bind can overlap:
do not add their peaks. Only first-bind timing includes sub-10 ms peaks.
The old atlas pipeline totals are periodic synchronous snapshots. Use
`CacheReady`, `CacheMiss` and `CacheBypass` for the new path. Hits and
misses count pipeline handles, whereas bypass counts calls (a call can
build two handles). A missing or older counter does not imply a zero
cost. A worker finishing during a later interval is counted there.

With simulator-only `-SampleAtlas`, a full sample is copied into owned CPU
memory before handing the slot back. Two bounded writer slots drain on
simulator stop; busy slots skip optional exports rather than blocking
the next XR frame. Check the final `Simulator atlas exports` line. This
option is for diagnostics, not headset play.

From a source checkout, for a single checkpoint:

```powershell
./tools/Test-NativeReplay.ps1 -Log $log -Seconds 60 -FirstIntervals 35 `
    -RequirePrewarm -RequireFidelityFX -CheckEyeBalance
```

For Wide with full HUD and multiview, also pass `-RequireMultiview`,
`-RequireCacheReuse` and `-RequireHud`. Do not use those three flags
for an ordinary Ultra profile. Review expired pairs separately, even
if the checker passed; it rejects a one-second gap or empty submission
but does not impose a frame-rate target.

## Steam simulator results

The Hostage, Do Not Save, opening into the hallway. Each row is one
run's first 35 complete panel-free intervals (about 70 seconds), including
the fade in. The simulator requested 2472x2416 per eye with Auto and
FidelityFX. Only the Wide runs are a matched comparison: 1344x1512 per
eye, full HUD, multiview and diagnostic samples. Ultra used 1280x1440 per
eye, AF16, ordinary Native and no sample export.

| Run | Fresh pairs/s | Longest gap | Expired | Empty | FidelityFX |
| --- | ---: | ---: | ---: | ---: | ---: |
| r195 Wide (recorded baseline) | 49.04 | 247.02 ms | 1 | 0 | 94.47% |
| r198 Wide | 49.53 | 177.40 ms | 1 | 0 | 94.58% |
| r198 Ultra | 57.75 | 258.01 ms | 0 | 0 | 99.48% |

Both r198 runs built all 5,018 queued jobs without errors. In Wide,
998 of 1,005 first binds were already prepared, with a maximum first
bind of 6.44 ms. One worker job took 188.65 ms. Ultra had 991 of 998
ready and a maximum first bind of 2.94 ms. A delayed-worker experiment
was rejected after a 128.86 ms first bind and a separate 1.34 s gap.
The final Wide run used 48 optional GPU waits vs 60 in r195. All nine
Wide diagnostic exports completed. The GPU transfer fixture yielded
byte-identical output for r195 and r198 across 93,696 RGBA pixels.

The Wide expiration was in the opening dark interval. Before the
measurement window there were also two expirations in a mixed panel
interval in Ultra and one in Wide. Neither measured run had dark samples
after the fade, cold restarts or sustained one-eye brightness warnings
of 10 seconds. Brief brightness flags still occurred. These are simulator
observations, not headset results or proof that all camera stalls are
gone. In particular the longest Ultra gap coincided with 272.72 ms
between camera entries, not a long first bind. Both runs exceeded the
100 ms transition target.
