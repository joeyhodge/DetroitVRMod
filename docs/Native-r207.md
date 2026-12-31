# r207: OpenXR multiview

Native 2.3 can now be requested on any supported Windows PC OpenXR route.
This is a Vulkan geometry optimization, not a new headset driver or a
different stereo mode. It does not run on a standalone headset without a PC.
Keep the r206 folder intact and extract r207 to a separate folder.

1. Start with **Native**, multiview off, in a repeatable 3D scene.
2. Use **System OpenXR** for the current PC runtime (including Meta
   Quest Link or Virtual Desktop with VDXR when active), **SteamVR / OpenXR**
   for a SteamVR session, or **Windows Mixed Reality** for the dedicated
   WMR path. Neither portable route changes the Windows default.
3. Under **Graphics**, select Desktop, Quality (2304 x 1296) or Ultra
   (2560 x 1440), Game scene scale, **Auto** transfer and **Balanced**
   color resolve. Set Detroit's own scale to 100%. These are packed sizes,
   not headset swapchain or per-eye resolutions.
4. Check **Native 2.3 / Vulkan multiview (test)** and launch. Repeat the
   same camera movement and watch for hitching, missing geometry, incorrect
   eye alignment and lighting changes. Exit and relaunch unchecked to revert.
   The request is never saved in a profile.

The graphical launcher and the native session helper use the same policy:

~~~text
DetroitVRSession.exe -Mode OpenXR -Stereo Native -NativeOutput 1440 -Transfer Auto -Resolve Balanced -Multiview On
DetroitVRSession.exe -Mode SteamVR -Stereo Native -Transfer Auto -Resolve Balanced -Multiview On
~~~

Append -CheckOnly for a file and settings check, not a GPU test. A
successful headset probe can only report the runtime adapter's capabilities.
The layer separately checks Detroit's device, including enabled features,
queue families and the exact target extent. Desktop is limited to even widths
up to 1920 x 1080. If a Quality/Ultra target does not match, the batch
uses normal packed stereo. See the [render pass design](Native-r145.md).

## How to verify

Open the headset's Rendering page (F7) or check launcher Diagnostics.
Armed means device setup succeeded. Recorded means a batch was recorded,
not proof of presentation. GPU confirmed means a completed indirect
batch passed its GPU guard during this device session. Direct-only devices
can record work without indirect confirmation. Ineligible batches still use
ordinary Native; the guard counters are cumulative, not a frame rate or
a promise that all passes use multiview. Check the log for accepted Native
projection pairs as a separate confirmation of OpenXR delivery.

The simulator's Audit option is not a headset option. Synced, AFR, Mono,
larger headset targets and FidelityFX are unchanged. No physical headset
compatibility or performance gain is implied by the capability check.
