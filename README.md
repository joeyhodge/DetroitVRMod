# DetroitVRMod

Play **Detroit: Become Human** in head-tracked stereo on Windows x64.
**Steam and a gamepad are recommended.** [Epic Games](docs/StorefrontCheck.md)
and OpenXR motion controllers are experimental. The same Vulkan and OpenXR
build lets you choose **Native**, **Synced
Sequential**, **AFR** or experimental **[tracked Mono](docs/DetroitVRStockProfiles.md#tracked-mono)** at launch. Mono follows your head without binocular scene depth.

**[Illustrated quick start](docs/QuickStart.md)** &middot;
[Gamepad](docs/QuickStart.md#gamepad) &middot;
[Motion controllers](docs/QuickStart.md#motion) &middot;
[VR shortcuts](docs/QuickStart.md#shortcuts) &middot;
[Troubleshooting](docs/QuickStart.md#help)

**Playing from the compiled ZIP?** Extract it into a fresh folder and open
`QuickStart.html` offline. Run Detroit without VR once, wait for shader
compilation to finish and quit at the main menu. Double-click
`DetroitVRLauncher.exe` as a normal user. No PowerShell, admin access,
or build tools are required. For motion gameplay, check **Graphics >
OpenXR controllers for settings** and **Also control Detroit (experimental)**
before **each** launch. Leave both off for a gamepad.

[Build on a new PC](#restore-on-a-new-pc) &middot; [Launch modes](#launch-modes) &middot;
[In-headset controls](#in-headset-controls) &middot; [Headset support](#which-headset) &middot;
[Private CI and packages](docs/WindowsBuild.md) &middot;
[Epic setup and build comparison](docs/StorefrontCheck.md)

[![Connor among flowering trees and white bridges in the Zen Garden, seen through both eyes](docs/screenshots/zen-garden.jpg)](docs/screenshots/zen-garden.jpg)

*The Zen Garden, captured in the OpenXR Simulator. The two views are the left
and right eyes. Select any screenshot to open it at full resolution.*

## Screenshots

<table>
  <tr>
    <td width="50%">
      <a href="docs/screenshots/the-hostage-native.jpg"><img src="docs/screenshots/the-hostage-native.jpg" alt="Both eyes looking past Connor as the simulated headset turns in the elevator"></a>
      <br><strong>The Hostage</strong> &middot; A head turn in Native stereo
    </td>
    <td width="50%">
      <a href="docs/screenshots/the-painter.jpg"><img src="docs/screenshots/the-painter.jpg" alt="Markus in a sunlit foyer with the objective prompt visible in both eyes"></a>
      <br><strong>The Painter</strong> &middot; Objective prompt in both eyes
    </td>
  </tr>
  <tr>
    <td width="50%">
      <a href="docs/screenshots/fugitives-imgui.png"><img src="docs/screenshots/fugitives-imgui.png" alt="An earlier ImGui Quick Settings panel above the subtitles in both views of the bus scene"></a>
      <br><strong>Fugitives</strong> &middot; ImGui and subtitles in an earlier build
    </td>
    <td width="50%">
      <a href="docs/screenshots/fugitives-desktop.jpg"><img src="docs/screenshots/fugitives-desktop.jpg" alt="Street lights reflected in the rain at the bus terminal, with the scene time visible"></a>
      <br><strong>Fugitives</strong> &middot; Desktop view during a WMR session
    </td>
  </tr>
</table>

## Restore on a new PC

**Building from source only.** This source backup includes the renderer, UI, launchers, default profile,
tests and documentation screenshots. It does not include the game, asset
files, GPU traces, personal profiles or prebuilt binaries. You don't need
the original developer workspace to compile it.

1. Install current Git for Windows (this repository uses SHA-256 Git objects),
   Visual Studio 2022 with **Desktop development with C++**, recent MSVC v143
   with C++23 support, Windows SDK and **C++ CMake tools for Windows** (CMake
   3.24 or newer). Install the [Windows Vulkan SDK](https://vulkan.lunarg.com/sdk/home)
   with `glslangValidator` and `spirv-val`. Reopen the terminal after installation.
2. Authenticate Git with the account that can read this private repository.
   In a terminal, in a short, writable local folder:

   ```powershell
   git clone https://github.com/joeyhodge/DetroitVRMod.git
   cd DetroitVRMod
   .\Build.cmd
   ```

   The first configure needs internet for pinned source dependencies. For a
   custom SDK path use `.\Build.cmd "D:\VulkanSDK\1.4.350.0\Bin"` instead.
   This builds **one** Release package in `build\bin`, including the Khronos
   loader, graphical launcher, session companion and headset probe. Keep that directory together. Do not launch the source templates
   inside `launcher`. No separate OpenXR SDK install is needed.
3. For Epic, follow [the Epic steps](docs/StorefrontCheck.md) instead of steps 3-4.
   For Steam, install Detroit (App ID 1222140). Run it flat once to compile
   the game's shaders, then close it. Keep Steam open as your normal user.
   Select your PC runtime as described below. Clear old capture or simulator
   overrides in Steam's launch options if you set any.
4. From the project root run `.\build\bin\Start-OpenXR.cmd --check` to check
   game identity, package files and active runtime manifest **without starting
   Detroit or a headset session**. Then open `.\build\bin\DetroitVRLauncher.exe`.
   Run it as a **normal user**. You do not need an administrator terminal,
   a PowerShell execution-policy change, or a system-wide mod install.

The graphical launcher starts its native C++ companion,
`DetroitVRSession.exe`, directly. Keep both executables, the profile and
the layers folder together. Extract each update into a **new** writable
folder, not over an older build. If a script prompt appears, check which
folder or shortcut you opened. See [native launcher and release signing](docs/Native-r199.md).

Choose **Steam / Automatic** or **Epic Games / Automatic**. If discovery
fails, select **Browse** and choose the original `DetroitBecomeHuman.exe`.
The executable identifies the store, not the folder name. Check files
before launching. To override a Steam library from a terminal, set
`$env:DETROITVR_GAME_DIR = 'D:\SteamLibrary\steamapps\common\Detroit Become Human'`
in the same PowerShell session. It still requires the tested Steam executable
SHA-256 `ECF52321921387E683904E089082D76B973326FC093AF14E524056715519C1CF`.
The camera and renderer depend on this build. **Do not change the hash to
force a different build.** A game update needs a new verification.

**Epic owners:** keep Epic Games Launcher open. For the first WMR test
start Mixed Reality Portal, then choose **Epic Games / Automatic > Windows
Mixed Reality > Native**. Start with Desktop output and multiview off.
Select **Check files**, then **Launch VR**. The same rendering options are
available for both editions; this is not a hardware certification.
See [what was tested and what remains](docs/StorefrontCheck.md).

## Launch modes

Start the headset and PC VR software. Open **DetroitVRLauncher.exe** in
`build\bin`. Choose the runtime, then **Synced**, **Native**, **AFR** or **Mono**.
Start with Synced, Auto transfer, Balanced resolve and 100% scale. Select
**Detect headset** on OpenXR or SteamVR to edit that headset's settings,
then **Launch VR**. Quit Detroit before switching renderers.

**Keep HDR off in Detroit.** The game can switch to a 10-bit image even
after a successful headset check. If HDR is on, the launcher stops before
starting Detroit. Either turn it off in the game, or select **Graphics >
Use SDR for this launch** and leave the console open until Detroit exits.
This one-launch override temporarily edits only the game's setting, not
Windows HDR. See [HDR and recovery](docs/DetroitVRStockProfiles.md#game-hdr).

[![DetroitVR desktop launcher with OpenXR and Synced selected](docs/screenshots/desktop-launcher.png)](docs/screenshots/desktop-launcher.png)

The launcher remembers the runtime, renderer, transfer, resolve, scene scale and the Native output or Mono UI setting in
`Desktop.ini` (Steam) or `Desktop-Epic.ini` (Epic). `Installation.ini` stores the
local selection on Save or launch. **Profiles** can export and import
headset settings, including the three preset slots. **Diagnostics** reads
the latest local session log. No launcher service or account is required.
The command-line shortcuts ignore the GUI selection. All eight use Steam
by default; append `--epic` to select Epic. Both editions use the same DLL
but keep their launch settings, headset profiles and logs separate.

| Launcher | What it does |
| --- | --- |
| `Start-SteamVR.cmd` | SteamVR via OpenXR for this run only; the same picker. No Windows default change. |
| `Start-OpenXR.cmd` | Active PC OpenXR runtime; pick 1 Native, 2 Synced, 3 AFR, 4 Mono or Q to cancel. |
| `Start-Native.cmd` | Side-by-side render in one frame, half horizontal samples per eye. Uses regular Native, without experimental multiview. |
| `Start-Synced.cmd` | Sequential eye renders of the same update. Recommended starting point for an unfamiliar HMD. |
| `Start-AFR.cmd` | Left and right on consecutive updates; moving objects can differ between the eyes. |
| `Start-Mono.cmd` | One centered, head-tracked world view. No artificial depth or stereo fallback. |
| `Start-WMR.cmd` | WMR renderer picker. Use `Start-WMR.cmd --epic` and pick 1 for Epic Native. |
| `Start-Simulator.cmd` | Isolated simulator. Append `--epic` for the Epic edition. See Testing. |

The four direct shortcuts use **the active PC runtime**, including WMR.
To pin SteamVR instead, start SteamVR, connect the headset, and wait for the
compositor to be ready. From the package directory:

```powershell
.\Start-SteamVR.cmd --check    # package and Steam install only
.\Start-SteamVR.cmd --probe    # headset and GPU, no game or XR session
.\Start-SteamVR.cmd            # choose 2 (Synced) first
```

To skip the picker, use `.\Start-SteamVR.cmd Synced` (or `AFR`, `Native` or `Mono`).
This is the OpenXR stereo renderer, not the old
OpenVR mono preview. The launcher locates Valve's x64 runtime and sets
`XR_RUNTIME_JSON` in its child processes only. The layer also checks the
runtime and model after startup. If the GPU query fails, make sure SteamVR
is running and reports the headset ready, then retry the probe. Do not
force an adapter, change WMR settings, or launch a second copy of Detroit.

## In-headset controls

Press **Insert** or tap **L3 + R3** together to open or close ImGui.
The panel appears in the headset, not on the desktop mirror. The current
**Quick settings** panel lets you raise subtitles and resize the HUD in
**Full lens** mode without shrinking the scene.

<p align="center">
  <a href="docs/screenshots/quick-settings.png"><img width="640" src="docs/screenshots/quick-settings.png" alt="Current Quick Settings preview showing recenter, framing, subtitle lift, HUD size and 2D panel controls"></a>
</p>

- **Ctrl+Alt+R** or hold **L3 + R3** for 0.8 seconds to recenter.
- **F4** magnifies an open magazine or document for both eyes. Adjust
  zoom with **+** and **-**. Press **F4** again before moving.
- **F3** toggles a stationary cinema screen. For automatic shot comfort
  instead of a screen, set **Advanced > Shot comfort** to **Automatic**.
- **F5** toggles cinematic leveling. Use **Cinema** to trim the angle,
  adjust offsets, or limit lean. It never turns off physical head tracking.
- **Graphics > OpenXR controllers for settings** enables the menu ray for
  one launch. **Also control Detroit** is a separate, experimental opt-in
  for the game's menus and 3D play. In a game menu, move either stick or
  hold right grip to aim. Right trigger clicks; left trigger goes back.
  In a 3D scene, X/Y/B/A send dialogue 1/2/3/4. Remap these in **Choices**.
  If controllers were already on but aren't tracking, pause and try turning
  both off and back on once with Detroit still running.
  [Controls, bindings and gesture guide](docs/DetroitVRStockProfiles.md#tracked-controllers).
- **F6** toggles dialogue magnification for recognized prompts. Change the size
  in **Detail**. For cramped shots, try **Rig > Shot guard > Soft 6 cm**.
  In Native, **Depth** adds an opt-in near-plane and floor guard.
- **F8** cycles through Full lens, Fitted and Wide for this session.
  3D gameplay starts in **Full lens** unless you explicitly choose another
  view in **HUD & text > Startup 3D framing**. Menus and videos stay on a panel.
- **F7** opens Rendering. Press **F10** there for the headset model, timing,
  per-eye targets and next-launch scale. Press **F10** again for comfort
  controls and separate HUD and subtitle insets.

See [controls, profiles and performance](docs/DetroitVRStockProfiles.md),
[r158 baseline](docs/Native-r158.md), [r163 test notes](docs/Native-r163.md)
and [r166 tracking, delivery and Native checks](docs/Native-r166.md).
For the Ultra and Ultra+ comparison, see [Native rendering notes](docs/Native-r144.md).

[Native 2.4 multiview](docs/Native-r208.md) is a one-launch experiment for
**System OpenXR**, **SteamVR / OpenXR**, **Windows Mixed Reality** and the
simulator. Select **Native** and open **Graphics**. Start with Desktop or
Ultra, **Game setting**, 100% in-game scale, **Auto** transfer and **Balanced**
resolve. Check **Native 2.4 / Vulkan multiview (test)** last. FidelityFX and
larger presets through Ultra+ are optional and require extra GPU memory.
4K stays on regular Native. Unsupported devices and passes keep regular
Native. Detection alone does not confirm GPU use: check the
Rendering page in the headset or Diagnostics after the run. This optimization
does not increase resolution. Leave it unchecked for the regular Native path.
In [r209](docs/Native-r209.md), a temporary VRAM shortage can pause multiview
without disabling stereo. If the memory budget recovers, check for a **new**
GPU confirmation. Native also avoids cold multiview allocations during camera
cuts and restores Auto FidelityFX detail sooner after a sustained light load.
See [r190-r195 comparison and limitations](docs/Native-r195.md) for the cache,
pipeline prewarming, FidelityFX filter, Depth guard and lighting exclusions.
The [r196-r198 delivery notes](docs/Native-r198.md) cover the Native
compiler worker, first-bind checks, resolution filter and GPU waits.
The [r201-r206 guide](docs/Native-r206.md) covers reading, reflection
balance, multiview, temporal detail, comfort and motion controls.

Both paths use [r146 lighting stabilization](docs/Native-r146.md) to correct
the scissor bounds of supported reflection passes and smooth small brightness changes on low-detail
surfaces. The Diagnostics panel reports raw screen differences separately
from brightness differences on matching scene details.

Settings are local: back up your `Preferences-*.ini` separately if desired.
Do not edit `detroitvr.toml` in the package to change renderers.

## Transfer and image options

The renderer picker selects Native, Synced, AFR or Mono. The optional native console also
accepts two independent, process-local switches, for example:

```powershell
.\DetroitVRSession.exe -Mode SteamVR -Stereo Native -Transfer Auto -Resolve Balanced
.\DetroitVRSession.exe -Mode WMR -Stereo Synced -Transfer Host -Resolve Off
```

- `-Transfer Auto` tries Windows shared GPU buffers on matching Vulkan 1.1+
  devices and drivers. Where both support storage reads, the resolve shader
  reads the shared buffers directly, skipping a staging copy. Otherwise
  the XR device copies them first. This is not end-to-end zero-copy. The game
  keeps the desktop image; crop borders and sample rows still go to the CPU.
  Panels, incompatible adapters and unavailable lanes use the host path.
  `-Transfer Host` disables the shared-memory and semaphore extensions.
- `-Resolve Balanced` enables same-eye color stabilization and Native tile
  reconstruction. `Spatial` enables only the Native width pass, `Temporal`
  only color stabilization, and `Off` disables both. The filter rejects
  large color changes and resets on camera cuts, head motion over 5 mm
  or 0.5 degrees per pair, missed deadlines and continuity changes. This is
  not engine motion-vector TAA, a reflection fix, or a replacement for
  separate engine simulation histories. These resolve presets alone
  do not change in-game graphics settings. Optional
  `Adaptive` starts like Balanced, pauses temporal filtering and can
  reduce reconstruction when XR uploads consistently take too long.
  `Reproject` adds local image-motion estimation and Clarity to that
  budget. This experimental filter does not generate intermediate frames.
- Native only: `-Resolve Edge` reconstructs both axes per eye. `-Resolve Reconstruct`
  adds budgeted history with depth and motion checks on supported GPU transfers.
  Both are opt-in. See [r178 setup and limitations](docs/Native-r178.md).
- **Native Wide** and **Wide+** prioritize horizontal detail without changing
  the camera. With Reconstruct, try the optional full-resolution HUD regions
  and the Auto, Quality or Performance GPU budget. See [r182 comparisons,
  restrictions and counters](docs/Native-r182.md).
- **FidelityFX** is an opt-in Native experiment using AMD FSR2 shader kernels
  with DetroitVR's existing eye histories, not a drop-in FSR2 SDK backend.
  Select Auto transfer, Game filters and leave multiview off for a headset
  comparison. See [r186 controls, fallbacks and validation](docs/Native-r186.md).
  [r189 test notes](docs/Native-r189.md) cover the horizontal-only recovery
  step, spectator continuity and multiview framebuffer reuse.
- **Graphics > Distance detail** or `-Textures AF16` requests up to 16x
  anisotropy on eligible repeating materials. Try this without a negative
  mip bias first. It cannot move mesh LOD transitions or change draw distance.
- `-Resolve Clarity` adds mild, eye-local sharpening to Balanced. It cannot
  restore detail that the game never rendered. For tiny dialogue, use
  **Reading > Choices + prompts** in the headset instead of raising XR scale.
  This enlarges recognized prompts before rasterization, independently of
  subtitles and the camera. See [marker adjustments](docs/DetroitVRStockProfiles.md#pages).
- If a Native prompt looks single through either eye but double with both,
  try **Reading > Native prompts > HUD plane** with Marker depth at Original.
  This is opt-in. It is separate from Shared input in Synced and AFR.
  See [testing a missing or doubled prompt](docs/DetroitVRStockProfiles.md#checking-interactions).
- **Native only: Graphics > Native output** keeps more rendered detail
  through the handoff to OpenXR without resizing the desktop window.
  With Detroit at 100% resolution scaling, try **Quality** (1152x1296
  per eye) or **Ultra** (1280x1440 per eye). **Balanced** retains
  desktop-sized output. The optional **Detail**, **Ultra+** and **4K test**
  tiers request up to 1440x1620, 1600x1800 and 1920x2160 per eye with a
  startup memory check. These are source tiles, not headset resolutions.
  See [Native output](docs/DetroitVRStockProfiles.md#native-output) for
  requirements, cost, CLI flags and how to confirm delivery.
- **Graphics > Scene scale** (default **Game setting**) controls how much
  detail Detroit renders *before* the final image is resized. Try
  `-SceneScale 120` for distant edges: 20% more samples per axis, about 44%
  more pixels for resolution-dependent passes. This can cost frame rate.
  Unlike XR scale, it temporarily edits `GraphicOptions.JSON`. Keep the
  launch console open until Detroit exits. See [restoration and diagnostics](docs/DetroitVRStockProfiles.md#scene-scale).
- Native reconstructs up to twice the tile width, bounded by the smaller
  eye swapchain. There are still two half-width geometry renders; use Synced
  if preserving the original horizontal detail matters more than cadence.
  The resolve requires a compute-capable XR graphics queue and two small
  device allocations (about 29 MiB total at 1904x1008); otherwise it is skipped.
- In a world interval, `gpuSources` and `hostSources` count transferred
  images, not eyes: one packed Native image or two ordinary images per pair.
  `probeBytes` counts diagnostic GPU readback payload, not total bandwidth.
  `resolvePairs`, `expandedTiles` and `temporalPairs` count processed pairs.
  `directResolves` counts resolves that read shared buffers directly.
  Only `newAfrPairs` counts fresh accepted pairs for all four modes.

## Which headset?

The headset is the display for the **Windows PC** game. This is not an
Android, SteamOS or standalone headset port. Detroit's gamepad or keyboard
and mouse are still the default. Keep them nearby for menus and prompts
not covered by the optional motion bindings.

- **Original WMR / Reverb G2:** keep the working Mixed Reality Portal and
  [OpenXR-Vk-D3D12 interop layer](https://github.com/mbucchia/OpenXR-Vk-D3D12)
  on a Windows installation that supports them. Choose `Start-WMR.cmd` to
  keep WMR-only preferences. Do not install this layer just for SteamVR.
- **Quest:** one PC route to try is [Steam Link](https://help.steampowered.com/en/faqs/view/0E2C-406B-9135-38A4)
  connected to SteamVR, then `Start-SteamVR.cmd`. A Link/Air Link PC runtime
  can also be tried with `Start-OpenXR.cmd` if it exposes a Vulkan binding.
- **[Steam Frame](https://store.steampowered.com/hardware/steamframe):**
  use PC streaming with SteamVR, then start `Start-SteamVR.cmd` on the
  Windows host. A tester reported Mono working with Detroit's HDR off.
  Do not copy the Windows mod to the headset.
- **Other PC headsets:** select the connected HMD's 64-bit runtime in the
  vendor application. The launcher follows that choice and does not write
  the Windows OpenXR registry or change your default runtime.

Results on Quest and Steam Frame can vary by runtime and renderer.
OpenXR alone does not guarantee Vulkan support. The bridge uses the runtime's
GPU, stereo view sizes, poses and FOVs and requires a two-view primary
stereo HMD, LOCAL and VIEW spaces, and single-sample RGBA8 or BGRA8
UNORM/sRGB color swapchains with transfer-destination support. It prefers
[XR_KHR_vulkan_enable2](https://github.com/KhronosGroup/OpenXR-Docs/blob/main/specification/sources/chapters/extensions/khr/khr_vulkan_enable2.adoc)
and supports [XR_KHR_vulkan_enable](https://github.com/KhronosGroup/OpenXR-Docs/blob/main/specification/sources/chapters/extensions/khr/khr_vulkan_enable.adoc).
If the active runtime lacks both, use a Vulkan-capable PC runtime. If Native
rejects the headset's eye geometry, try Synced or AFR.

## Diagnostics and testing

- Run any launcher with `--check` to inspect files and paths. This cannot
  confirm tracking, runtime extension support, or visual stability.
- Use **--check-epic** alone for an Epic file inventory. It neither selects
  a runtime nor enables Epic VR. Unknown shortcut options are rejected.
- `Start-SteamVR.cmd --probe` and `Start-OpenXR.cmd --probe` check an actual
  OpenXR instance, model, primary stereo views and Vulkan adapter. This may
  start your runtime. **Detect headset** no longer needs a game installation.
  A detected headset does not mean your game build is supported. Launching
  VR still verifies the selected game separately. Each runtime/vendor/model combination gets a local
  settings file shared by all four modes. No headset serial is used.
  The WMR-only and simulator launchers bypass this step and keep their own
  settings. Keep the previous known-good package separate as a fallback.
- Per-run logs are in `build\bin\runs\...\detroitvr.log`. Check for
  `OpenXR runtime selected:`, `OpenXR HMD binding:` and the first accepted
  stereo pair in a 3D shot. A menu panel is not stereo evidence. Opening
  fades can produce dark samples even when SteamVR accepts both views.
  Check the preview for two lit views first. Stop on persistent darkness,
  flashing or a delivery failure. A sample is not a test of the lenses.
- For standalone tests, run these in a VS 2022 Developer PowerShell with
  CMake on PATH. The test build does not need Detroit, WMR or a headset:

  ```powershell
  cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DBUILD_TESTING=ON
  cmake --build build --config Release --parallel 4
  ctest --test-dir build -C Release --output-on-failure
  ```

- With the SDK's Vulkan import library, CTest includes
  `DetroitVRStockGpuTransfer`. It checks two logical devices on one GPU,
  alternating raw and resolved eye transfers, and checks history rejection
  and Native seam isolation. A skipped test means the transfer was not
  verified on that machine.
- Optional: set `DETROITVR_SIMULATOR_MANIFEST` to the absolute path of the
  portable [OpenXR Simulator](https://github.com/elliotttate/OpenXR-Simulator)
  `openxr_simulator.json` before running `Start-Simulator.cmd`. Only that
  child process is redirected; it is not a headset launch. For a synthetic
  test without the game, build target `DetroitVROpenXRTransportSmoke` with
  tests enabled, then run `.\build\Release\DetroitVROpenXRTransportSmoke.exe $env:DETROITVR_SIMULATOR_MANIFEST`.
  Add `--legacy-rgba` to test a simulator offering only the older Vulkan
  binding and RGBA swapchains. To exercise the stock uploader and shader
  on both Vulkan bindings, run the following from the same shell. It uses
  synthetic surfaces and checks separate eye targets, offsets, direct or
  converted copies, history and the result of each OpenXR submission. It
  does not test Detroit's live camera or the headset optics.

  ```powershell
  cmake --build build --config Release --target DetroitVROpenXRTransportSmoke
  $env:SIMXR_DATA_DIR = Join-Path (Resolve-Path build) "test-simulator"
  New-Item -ItemType Directory -Force $env:SIMXR_DATA_DIR | Out-Null
  $smoke = ".\build\Release\DetroitVROpenXRTransportSmoke.exe"
  foreach ($mode in 'Native','Synced','AFR','Mono') {
      & $smoke $env:DETROITVR_SIMULATOR_MANIFEST --stock-resolve $mode
      if ($LASTEXITCODE) { throw "$mode stock upload failed" }
      & $smoke $env:DETROITVR_SIMULATOR_MANIFEST --legacy-rgba --stock-resolve $mode
      if ($LASTEXITCODE) { throw "$mode converted upload failed" }
  }
  ```

See [credits](CREDITS.md), [third-party notices](THIRD_PARTY_NOTICES.md) and
the [license](LICENSE).


  Copyright (c) 2026 DetroitVR (@joeyhodge)
  DetroitVR Community License 1.0

  Free to use, modify, and redistribute with attribution.
  Sale and paid access require prior written permission.
 
https://github.com/joeyhodge
 See LICENSE.md for complete terms.

