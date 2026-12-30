# Native r189: playback and validation

For a normal headset run start with Native, Ultra, Reconstruct, Auto, Game
filters and multiview off. The [r186 setup](Native-r186.md) still applies.
FidelityFX and Native 2.1 multiview remain separate opt-ins. The simulator
can test Wide with multiview; the WMR checkbox retains its narrower limits.
To compare builds, exit Detroit and use the other build's launcher. Do
not mix layer, launcher or shader files from different builds.

## Camera and spectator (r187)

- The returning Native camera can replace an expired, **unclaimed**
  reservation before asking OpenXR for a pose. No pose, image, active
  lease or half-pair is recycled across a cut. A real pause still uses
  the panel. This does not create 3D frames while Detroit is loading.
- A Native desktop hold can use a separate command buffer, fence and
  present semaphore for the reacquired swapchain image. It does not take
  over a pending headset readback or allocate another frame of pixels.
  It uses the same queue, checks the previous present and requires a
  continuous acquisition chain on the same swapchain generation and shot.
- A verified world gap can bridge up to four acquisitions within 425 ms
  of the saved image. Other holds keep the old 250 ms limit. A spectator
  hold is **not** a new headset frame. A failed or uncertain submission,
  a cut, or an interrupted chain invalidates reuse.
- Compare `entryGapUs` (time between camera entries), `admissionUs`
  (entry to admission), and `longestGapUs` (delivery) within a log interval.
  `gameCompileUs`, `packedCompileUs` and `mvCompileUs` report peaks of
  graphics pipeline work taking at least 10 ms, separately for Detroit,
  packed replacements and paired creation. They can overlap on different
  threads. Do not sum them or assume that coincidence proves causation.

## Adaptive FidelityFX (r188)

When the FidelityFX pipeline is available and both axes can expand,
Auto can keep the input height and reconstruct just a quarter of the
missing horizontal pixels at step 2. A 1344x1512 eye targeting 2472x2416
then resolves to 1626x1512. At step 3 there is no upscale. A sustained
low-cost period can retry step 2 without requiring every single upload
to be fast. Moderate spikes subtract votes, a severe overrun or bad
measurement clears them, and repeated failed promotions lengthen the wait.
World size changes invalidate history. Current and prior HUD, mirror, depth, motion,
camera and display acceptance checks still apply. The flat-area lighting
correction bypasses unnecessary FSR work; it does not widen the history
window for highlights, glyphs or fast motion. At step 2, only when both
current and previous jitter are zero, a specialized horizontal pipeline
uses three samples on the source row with AMD's weights, rectification
and accumulation. Nonzero jitter retains the full kernel. Late HUD
patches use the spatial pipeline, not the temporal shader.

When even a small late HUD patch requires a full-frame blit, Auto and
Performance try keeping the enlarged, protected in-scene HUD before
giving up the enlarged world. This only applies to guided FidelityFX at
step 2, 100% scale and matching channel order. It requires sustained
overload and restores the extra HUD pass with sustained headroom.
Quality skips that intermediate tradeoff. F6 retains its existing
full-target reader path.

## Multiview cache (r189)

Both private layers retain the original atlas dimensions and viewport
coordinates. An experimental narrower right-eye viewport passed the
synthetic tests but produced real right-eye artifacts. It is not shipped.

- Reuse a complete framebuffer only when all its views match the pass,
  size and formats and are idle or already owned by this recording.
  The 288 MiB allocation limit and busy-recording checks still apply.
- For eligible LOAD/STORE batches, transfer the union of the recorded
  scissors per eye. Skip loading color attachments that cannot be written.
  Keep depth and stencil reads, including read-only depth tests.
- Leave expensive color batches on the original packed stereo path
  before allocating private attachments. The cutoff is 1 MiB of estimated
  copies per recorded draw. This is a policy, not measured GPU bandwidth.
  Depth-only batches are not subject to that cutoff.

## Repeat the comparison

Use **The Hostage > Mission Start > Do Not Save** and let the hallway
play for at least a minute. Use the same simulator configuration as
[r186](Native-r186.md). Before exiting the game, stop the simulator.

```powershell
& .\tools\Test-NativeReplay.ps1 -Log $log -Seconds 60 -RequireFidelityFX -RequireHud -RequireCacheReuse -CheckEyeBalance
```

Use `-FirstIntervals 35` for matched windows of about 70 s. The count
includes intervals without fresh pairs during 3D playback. The cache
check requires complete framebuffer reuse and a successful
GPU guard in the run. The guard counts are session-wide, not proof
that each recorded draw was executed. A single FidelityFX dispatch
is not sustained use; compare its percentage, reductions, promotions,
missed holds, empty submissions and camera gaps too.

For the stationary comparison, `-CheckEyeBalance` flags a run where one
eye has more brightness oscillations than the other for ten consecutive
seconds of reporting intervals. The rejected viewport test reached 18 s;
the r186 control reached 4 s. This is a screening check for this scene,
not a general equivalence test. Inspect both eyes on the jacket, floor
and right wall too; a valid indirect draw does not prove correct pixels.

## Steam simulator comparison

The first 35 panel-free intervals of The Hostage, Mission Start, including
the elevator, opening camera changes and movement prompt. RTX 2080 Super,
Native Wide 1512p (1344x1512 per eye), 2472x2416 requested per eye, Game
filters, Auto transfer and budget, FidelityFX, Full HUD and multiview on.
These are short individual replays, not a physical headset benchmark.

| Measurement | r186 | r189 |
| --- | ---: | ---: |
| Elapsed | 70.03 s | 70.05 s |
| Fresh stereo pairs | 3828 | 3687 |
| Fresh pairs/s | 54.66 | 52.64 |
| Longest delivery gap | 380 ms | 254 ms |
| Expired | 6 | 5 |
| Missed spectator holds | 12 | 1 |
| FidelityFX dispatches / fresh pairs | 1.31% | 65.50% |
| Full-resolution HUD composites | 52 | 733 |
| Peak multiview allocation | 283 MiB | 252 MiB |
| Cache capacity events / allocation failures | 26 / 0 | 24 / 0 |

The camera-entry interval peaked at 225.5 ms, compared with 3.8 ms
from entry to admission. A cut prevented one desktop hold. All 124
successful holds used independent commands. No extended hold was
needed. The longest gap remains above the 100 ms target.

The GPU confirmed 2489 guarded batches without an indirect fallback.
There were 2487 complete framebuffer hits, 25 clipped transfers and
no evictions. The accepted multiview batches in this scene were depth
only. The copy budget kept 2944 batches on packed Native stereo; this
does not validate multiview color in other scenes. The separate GPU
fixture checks full and clipped color, depth and stencil with direct,
guarded indirect and alternate draws.

Auto reached the source-size fallback again after two promotions. The
frame rate was lower despite fewer long interruptions. There were no
empty submissions or dark samples after opening in the measured window.
Both eyes showed the tutorial and the right-eye jacket and floor damage
was absent. Some brightness flags remained (9 left, 11 right; none
simultaneous). A strip at the bottom of the very low floor shot appeared
in fresh images from both eyes in r186 and r189. It is not fixed by these
changes. No global crop or extra camera offset is applied.

## Interpreting the cache notice

`cap` counts rejected multiview batch allocations, not failed headset
frames. The affected commands stay on the packed stereo path. Check
`cacheErrors` for creation or allocation failures and `poolCap` for
command tracking limits. The launcher reports those separately.

The [r145 lifetime rules](Native-r145.md) protect command buffers that
can be resubmitted. Count the simultaneous leases, not just swapchain
images. The cache charges the image size returned by
[Vulkan](https://docs.vulkan.org/refpages/latest/refpages/source/vkGetImageMemoryRequirements.html).
Four depth images took 252 MiB in the r189 window. Another at the same
size would require about 315 MiB total, over 288 MiB. The log does not
record the size of every rejected request. A fifth image is an estimate.

Peak reported use was 3946 MiB and the lowest observed budget was
7264 MiB. `MinLocalMarginMiB` compares simultaneous readings (3318 MiB
here). This [driver estimate](https://docs.vulkan.org/refpages/latest/refpages/source/VkPhysicalDeviceMemoryBudgetPropertiesEXT.html)
is not reserved or guaranteed free memory. Missing readings are blank.
Before increasing the limit, compare 288 vs 320 MiB on the same scenes,
including a heavier chapter. Check delivery gaps, fresh pairs/s,
evictions and memory margin. Fewer bypasses alone are not a win.
