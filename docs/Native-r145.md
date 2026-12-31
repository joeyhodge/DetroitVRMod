# Native 2.0: opt-in Vulkan multiview (r145)

This Steam build replaces eligible **geometry** passes, not the whole frame.
Native without the option keeps the packed stereo path from [r144](Native-r144.md).
Synced, AFR and Mono do not use multiview. This is an experiment, not a
resolution upgrade or a claim of a speedup.

## Try it

Use a separate build directory. In the launcher select **Native** and one of:

- **Windows Mixed Reality**: start Mixed Reality Portal with WMR already active
  as your OpenXR runtime. In **Graphics**, set Native output to **Balanced /
  Desktop**, scene scale to **Game setting**, transfer to **Auto**, and color
  resolve to **Balanced**. Detroit's resolution scale must be 100%; the
  launcher checks it without changing it. For the closest comparison keep
  distance detail at **Game filters**. Only packed targets up to 1920x1080
  qualify. Larger targets keep regular Native even after a resize.
- **OpenXR Simulator**: use your existing simulator manifest. Start with the
  same Desktop settings. Simulator also allows Quality and Ultra output,
  up to 2560x1440 packed. It does not allow Ultra+ or launcher supersampling.

Under **Graphics**, check **Native 2.0 / Vulkan multiview (test)**, then
launch. The checkbox starts off, is not saved, and clears after one launch,
on a runtime change or if the settings become incompatible. System OpenXR and
SteamVR cannot opt in, even with WMR as the system default. No runtime is
switched by the launcher. Exit Detroit and relaunch unchecked to compare.

Equivalent PowerShell commands from a built package (choose one):

```powershell
.\DetroitVRSession.exe -Mode WMR -Stereo Native -NativeOutput Desktop -Transfer Auto -Resolve Balanced -Multiview On
.\DetroitVRSession.exe -Mode Simulator -Stereo Native -NativeOutput Desktop -Resolve Balanced -Multiview On
```

Append `-CheckOnly` to verify the files and launch options without starting
Detroit or a headset session. Simulator-only `-Multiview Audit` records
capabilities and attachment shapes without enabling the feature or replacing draws.

## What runs

- A private [two-layer pass](https://docs.vulkan.org/refpages/latest/refpages/source/VkRenderPassMultiviewCreateInfo.html)
  uses view mask 3. The vertex shader uses the view index to select the
  original left or right clip transform and viewport. Both layers keep
  packed-width pixel coordinates for Detroit's fragment shaders. The
  occupied half of each layer is copied back to the original targets
  before later lighting, reflection, overlay and OpenXR processing.
- Only a fully recorded, compatible batch is eligible. The normal Native
  secondary commands stay available. Unsupported state, blended passes,
  missing bindings, small batches and unsafe resource lifetimes use them
  unchanged. This is not a second submission of the same game frame.
- For [indexed indirect](https://docs.vulkan.org/refpages/latest/refpages/source/vkCmdDrawIndexedIndirect.html)
  commands, a GPU check reads private copies of the current argument records.
  If any instance range exceeds the device limit, the GPU selects the
  **entire** normal Native batch instead. No CPU readback controls a draw.
  Indirect batches stay on the normal path without transfer source usage,
  a graphics queue capable of compute, and [inherited conditional rendering](https://docs.vulkan.org/refpages/latest/refpages/source/VkCommandBufferInheritanceConditionalRenderingInfoEXT.html).
- On compatible graphics pipelines the driver gets the Native and
  multiview variants in one [creation call](https://docs.vulkan.org/spec/latest/chapters/pipelines.html#pipelines-multiple).
  Keep a successful Native pipeline even when the companion fails. If
  only the companion succeeds, discard it and retry Native alone, except
  on device loss. No shared driver pipeline cache or game cache edits.

## Lifetime and limits

The scratch-image budget is **288 MiB** for this device. This limits
private image allocations, not total VRAM, pipeline objects or guard buffers.
Images may serve several ordered passes within a primary recording. Other
recordings cannot reuse them until that command buffer is re-recorded,
[reset](https://docs.vulkan.org/refpages/latest/refpages/source/vkResetCommandBuffer.html)
or freed, including a [pool reset](https://docs.vulkan.org/refpages/latest/refpages/source/vkResetCommandPool.html).
Submitting, presenting or changing camera does **not** release a recording.
Simultaneous-use primaries are excluded.

The cache preflights the full set of attachments, reuses matching images
and evicts only idle entries, oldest first. It destroys dependent framebuffers
before their views. Budget pressure skips just that batch. A real Vulkan
allocation failure rolls back the new resources and backs off for one second.
At most 64 scratch images, 64 framebuffer combinations and 32 guard owners
are held. The separate 4,096 command-buffer tracking limit counts live
allocations, not cumulative allocations across chapters. Untracked buffers
cannot opt into replacement.

## Verification

In the session's `detroitvr.log`, look for:

- `Native MV: paired geometry armed` and, for the indirect path,
  `Native MV: indirect GPU guard ready`. Audit alone does not enable them.
- `Native atlas base:` reports recorded `mvPasses`, `mvDepth` and `mvOpaque`.
  These are not presentation counts. A nonzero `refused` is normal: most
  game passes are outside this experiment.
- `Native MV batch:` reports cumulative scratch `hits`, `allocations`,
  `evictions`, `cap` (pressure), `poolCap` (tracking), and `cacheErrors`.
  `gpuOk` and `gpuFallback` count completed GPU guard decisions on recording
  retirement, not individual draws. They can lag recording.
- `Stock XR interval`: compare fresh `sameUpdate` pairs and
  `longestGapUs` across matching scenes. Check the simulator preview too.

The synthetic GPU test compares both layers' packed pixels, depth and
stencil at four different offsets. It covers direct and indirect draws,
including an out-of-range second record that must select the original
batch. Validation also covered 3,531 rewritten vertex modules from the
walking capture. Shader validation does not prove full material parity.


## What the simulator showed

The Hostage, no-save replay, Desktop / Balanced, RTX 2080 Super. The final
run reported a scene raster of 925x1041 per eye. The opening and hallway
comparisons use fixed windows of 15 and 20 consecutive log intervals,
respectively. These are fresh stereo pairs, not headset refresh rates.

| Multiview iteration | Opening pairs/s | Longest opening gap | Hallway pairs/s | Longest hallway gap |
| --- | ---: | ---: | ---: | ---: |
| Before scratch reuse fix | 55.69 | 168 ms | 58.47 | 83 ms |
| Reuse with driver cache experiment | 53.81 | 473 ms | 58.77 | 44 ms |
| Final: reuse and batched pipeline creation | 55.38 | 254 ms | 59.00 | 40 ms |

The final log recorded 10,778 completed guard passes, zero guard fallbacks,
16,342 scratch hits, nine allocations and a peak of 244 MiB. Neither cache
limit was hit. The first version had reached a limit. No matched r144 control
was recorded, so these comparisons cannot establish a speedup over r144.

Across the full hallway sample (4,006 fresh pairs), no dark samples, missing
submissions, large brightness reversals or broad eye-to-eye brightness differences
were reported. Seven localized alternating-brightness events were recorded
(six left, one right). The opening included a dark fade, five intervals
with gaps above 100 ms and 35 broad eye differences coinciding with a second
clipped reflection draw. Similar differences occurred in the earlier runs.
This is a correlation, not proof of a reflection bug or a multiview regression.

The console flags the first brightness event of each kind. **Diagnostics**
shows the latest logged GPU guard counts and summarizes the 3D intervals
in the chart. A reversal is a brief brightness step followed by a return;
alternation checks four adjacent samples of the same tile. Camera motion
can trigger either. These checks use the existing pre-overlay grid, not the
headset compositor, and can miss flashes. The WMR launch settings passed
preflight; actual WMR output has not been tested. Check the preview first
and stop the test if the view flashes or becomes uncomfortable.
