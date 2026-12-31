# Native 2.4: multiview with higher outputs and FidelityFX

This is an optional optimization for selected geometry passes. It is not
a different OpenXR runtime. The output is still a Native stereo pair.
The checkbox is off by default, applies to one launch and does not change
ordinary Native, Synced, AFR or Mono into multiview renderers.

## Compare on a headset

1. Start with regular **Native**. Choose **Game setting** for scene scale,
   100% in-game resolution scaling, **Auto** transfer and **Balanced**.
   Leave XR scale unchanged. Use Desktop or Ultra first.
2. Replay the same scene with **Graphics > Native 2.4 / Vulkan multiview
   (test)** checked last. System OpenXR, SteamVR / OpenXR, WMR and Simulator
   use the same geometry path. Detection only checks the runtime adapter.
3. To compare FidelityFX, select it instead of Balanced for both runs.
   Leave the comfort vignette off. Check the per-session diagnostics below.
   Compare motion, lighting, text, and both eyes during a camera turn.
4. If the result looks worse or takes longer, restart without checking
   multiview. Keep the same output for the comparison. To lower the cost
   of the world render itself, select a smaller output.

| Output | Packed source | Samples per eye before reconstruction |
| --- | --- | --- |
| Desktop | Up to 1920 x 1080, even width | Half the packed width |
| Quality | 2304 x 1296 | 1152 x 1296 |
| Ultra | 2560 x 1440 | 1280 x 1440 |
| Wide | 2688 x 1512 | 1344 x 1512 |
| Detail | 2880 x 1620 | 1440 x 1620 |
| Wide+ | 3072 x 1728 | 1536 x 1728 |
| Ultra+ | 3200 x 1800 | 1600 x 1800 |

4K uses regular Native only. A requested output does not override the
[native resolution budget](DetroitVRStockProfiles.md). If the selected
tier was reduced at device creation, the higher multiview trial does not
silently arm for a different tier. An incompatible pass, attachment
layout or indirect draw stays on the original packed route for both eyes.

## What to look for

- Rendering (F7) and Diagnostics distinguish armed, recorded and GPU
  confirmed. In the log, `Native MV: packed target=` reports the trial.
  `gpuOk` counts successful indirect guards, not presented frames.
  `gpuFallback` counts rejected guards. Direct-only hardware can record
  batches without indirect verdicts.
- `qualityGuard=1` means the higher-resolution or FidelityFX memory
  checks apply. `ultraGuides=1` permits 3200 x 1800 depth and motion
  snapshots. It does not mean a matching pair was actually found.
- For FidelityFX, look at `fxReady` and the interval counters
  `guidedPairs`, `fxPairs` and `fxFallback`. Missing guides, a reset,
  insufficient output width or a non-storage transfer can prevent
  reconstruction. Verify new OpenXR pairs independently of these counters.
- `Native MV: using regular Native:` gives the reason for a session
  fallback. Pending batches can still retire; they cannot rearm the trial.

## Resource limits

The new profiles require VK_EXT_memory_budget and one identifiable local
heap suitable for the cache. The check runs at device creation and at
most once per second during eligible work. It leaves 512 MiB free plus
the unused part of the base 288 MiB cache. Ultra+ with FidelityFX leaves
1024 MiB plus that unused amount and checks the storage buffer range for
three packed planes. Budget reports are estimates, not reservations.
The 320 and 384 MiB cache tiers still require measured pressure and space.
Loss of the reserve or a scratch allocation error stops new multiview
work until restart. Only idle resources can be reclaimed.

The 128 MiB snapshot pool is unchanged. The normal limit is 3072 x 1728;
only a budget-approved Ultra+ FidelityFX trial can request the exact
3200 x 1800 format. A busy pool does not wait for the GPU. At the larger
profiles a depth-only pass is also subject to the copy cost check.
An image-to-image transfer uses one region per eye for combined depth
and stencil when both are needed. One-aspect operations stay separate.
The pipeline job index keeps live entries at its 16,384-key limit instead
of clearing the entire index. It does not own the pipelines.

## Developer check

On a suitable GPU, build Release with testing and hardware tests enabled.
The regular CTest case uses a small image. The large sweep is opt-in:

~~~powershell
$env:DETROITVR_TEST_MV_LARGE = '1'
try {
    ctest --test-dir build -C Release -R DetroitVRMultiviewQualityGpu -V
} finally {
    Remove-Item Env:DETROITVR_TEST_MV_LARGE
}
~~~

The sweep compares a packed two-draw reference, guarded multiview and the
old split-copy control on the same images. It checks color, depth and
stencil, then compares every output pixel in both eyes after three
history-backed FidelityFX frames with stationary motion. It also checks
guard rejection, and at Ultra+ checks snapshot pinning, budget and reuse.

RTX 2080 Super sample, validation off, median of three GPU timestamps
after warm-up (milliseconds):

| Packed source | Regular Native | Previous multiview | Combined copies |
| --- | ---: | ---: | ---: |
| 2560 x 1440 | 0.038 | 5.967 | 0.592 |
| 3072 x 1728 | 0.047 | 9.039 | 0.829 |
| 3200 x 1800 | 0.053 | 9.760 | 0.903 |

These times include the clear and test geometry, with the guard and
attachment transfers on the multiview routes. They exclude reconstruction,
readback and presentation. The synthetic scene has very little geometry,
so regular Native wins here. This is a check on copy cost and pixel parity,
not a game frame-rate, physical headset or moving-scene quality result.
