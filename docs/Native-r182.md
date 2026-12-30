# Native rendering: r179 to r182

Start with **Native / Ultra / Auto transfer / Reconstruct / Auto GPU
budget**, game filters, 100% game scale and multiview **off**. Compare
one change at a time using the same checkpoint. Use Balanced to turn off
depth-guided reconstruction. Nothing here changes the default desktop
window, the runtime registration, the FOV or the headset refresh rate.

## HUD and overlays (r179)

Native Reconstruct records per-eye screen scissors and recognized subtitle
bands from the same submitted camera ticket. It excludes both the current
and reprojected screen regions from history. This is region separation,
not a second rendering of the game's Scaleform assets. World-space markers
keep their existing projection. The spectator and menu panel are untouched.

**Full-resolution HUD regions** (`-FullHud`, off by default) is for a
world resolve that has stepped down. The second compute pass samples
the original eye tile directly, not the reduced world, for matching
screen/text rectangles. A transfer barrier orders replacement after the
world blit. No alpha doubling, new readback or CPU wait. It costs GPU
time and cannot create glyph detail absent from the original tile.

The extra pass requires equal-sized, channel-compatible XR images,
an uncropped pair, space before each eye's depth history and a region
of at most one quarter of each output. If the union is too large, only
the subtitle band is eligible. No proven pair, full-size world, exhausted
budget, or format mismatch: keep the normal resolved image. The log's
`hudExcluded` counts protected pairs; `hudComposite` counts extra passes.

## Native Wide (r180)

The side-by-side surface is still 16:9. Wide (2688x1512) and Wide+
(3072x1728) have more source columns than Ultra. At reduced two-axis
resolve levels they spend more of the same pixel budget on horizontal
samples. This does not stretch the world or alter physical eye separation.
See the [memory limits and per-eye sizes](DetroitVRStockProfiles.md#native-output).
Neither tier enables multiview. Use the normal Desktop through Ultra
tiers and Auto/Balanced for the separate WMR multiview experiment.
The 128 MiB snapshot pool can hold up to four complete 1512p recordings
or three at 1728p, depending on device memory requirements. Above
3072x1728 the current path does not capture full guides. A spatial
resolve without history is not a successful temporal test.

## Reflections and lighting (r181)

The history filter rejects linked mirror apertures, translucent coverage,
bright edges and mismatched reprojection. The previous eye's corresponding
mask protects against dragging a departing reflection. Small neutral
brightness pulses still get the stationary-surface correction outside the
exclusions. `mirrorExcluded` counts matched masks, not all shiny materials.
This does not render a new reflected camera or recover missing game assets.

## Adaptive profiles (r182)

In Graphics, **GPU budget** sets the allowed fraction of a display
period for measured XR upload work, not the entire game frame:

| -PerformanceProfile | Fraction | At 90 Hz |
| --- | --- | --- |
| Auto (default) | 18% | 2.00 ms |
| Quality | 23% | 2.56 ms |
| Performance | 14% | 1.56 ms |

Use Adaptive, Reproject or Reconstruct. Performance starts Reconstruct
at the first reduced step. Repeated over-budget bursts count even if
interleaved with a few quick samples. An isolated long frame counts once.
Recovery still requires sustained headroom. `-BudgetHz` overrides only the
reference rate. If GPU timings are missing there is no automatic retuning.

## Transitions and fallback

A returning Native camera can reserve a fresh ticket after an idle gap
without waiting an extra game update. No old eye, pose, pending image or
XR frame is extended. A panel, recenter, expired display clock, conflicting
owner or stopped session prevents this path. `coldRestarts` counts fresh
reservations, not interpolated frames. It cannot make Detroit emit camera
updates while the engine is blocked.

One-time depth/motion writers are released on command reset or completion
of a later copy fence on the same game queue. Each queued reader keeps a
separate reference. No queue-idle call is added. Watch `velocityPairs`,
`guidedPairs`, `guideBusy` and `longestGapUs` across cuts. The launcher
can still warn about a prolonged gap; stop if either eye flashes or sticks.

Use a separate release folder for rollback. Launcher settings are local
to that folder; the new launcher reads older settings, not vice versa.

## Simulator observations

The Hostage, Steam, Do Not Save, elevator through movement tutorial,
2472x2416 per eye, Reconstruct, game texture filtering. Counts are from
logged intervals containing same-update pairs, including the first partial
interval. These are not physical headset results.

| Profile | Pairs with both guides / delivered | History enabled | Longest delivery gap | Expired |
| --- | ---: | ---: | ---: | ---: |
| Ultra, multiview, Auto, Tracy | 3012 / 3012 | 2979 | 193 ms | 0 |
| Wide, regular Native, Quality, Tracy | 3074 / 3074 | 3051 | 212 ms | 3 |
| Wide, regular Native, Auto, release | 3095 / 3095 | 3065 | 274 ms | 1 |

Quality stayed at full target size with 1535 pairs containing HUD
exclusions; a second HUD pass would have duplicated that work. The last
20 seconds had 1164 pairs with history, no expired pairs and no sparse
brightness flags. One simultaneous input brightness flag occurred earlier.
The rows change more than one setting: do not infer a speed advantage.

The release run with Auto and Full-resolution HUD regions reduced the
world resolve to 2049x1828 and composed 1561 pairs at 2472x2416 with
HUD replacement. The tutorial appeared in both eyes. A 281 ms camera
interval triggered one cold restart. The two-second interval covering it
reported one tick resume, 103 fresh pairs, no panel, no expired pair
and no empty submission. The one expiration was in the next interval.
The last 20 seconds had 1172 fresh pairs and no expirations.
Wide+ was checked offline only. Do not infer headset comfort or performance
from these short simulator runs.

The earlier 3.36 s stall included a 3.28 s gap between two consecutive
game camera updates. The regression test injects that idle interval and
checks for fresh, pose-free admission on return, including panel exclusion.
It does not simulate disk streaming. Tracy found shorter gaps both with
and without pipeline compilation. A separate private pipeline cache trial
increased the count of builds over 10 ms and is not in this version.
Keep the original long-gap warning enabled: non-recurrence in a short
replay does not establish that the underlying engine stall is gone.
