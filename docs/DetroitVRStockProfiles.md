# DetroitVR: settings and test controls

We recommend Steam and a standard gamepad. The same Windows x64 package
supports the tested Steam and Epic releases. Epic support is experimental.
Both target your active PC OpenXR headset, SteamVR through OpenXR,
a WMR-only launch, or an isolated simulator. Exit Detroit before switching.
Leave the headset off if the launcher reports delivery problems.

## Starting DetroitVR

Open **DetroitVRLauncher.exe** as a normal user. It runs **DetroitVRSession.exe**
directly, as do the optional Start shortcuts. Both executables must remain
in the same folder. No PowerShell, administrator access or policy change is
needed. The session console records the launch and waits for Detroit to exit.
Leave it open, especially if you chose temporary SDR or a scene scale override.

## Epic Games

Run the game flat once to finish compiling shaders, then exit. Leave Epic
Games Launcher running. Choose **Epic Games / Automatic**, or **Browse**
to the original DetroitBecomeHuman.exe. The file identifies its edition.
For the first WMR test start Mixed Reality Portal and choose **Windows Mixed
Reality > Native > Check files > Launch VR**. Start with Desktop output,
100% game scaling and multiview off. From a terminal use
**.\Start-WMR.cmd --epic** and choose 1. No Steam client required for WMR.

Epic offers the same controls as Steam, including optional Native output
presets and the restricted one-launch multiview experiment. Availability
does not imply every runtime or headset has been tested. **Launch flat (Epic)**
starts the verified Epic executable without DetroitVR. All eight shortcuts
take **--epic**; without it they select Steam regardless of the GUI selection.

## Choose a renderer

**Native 2.4 / Vulkan multiview (test)** is an optional single-launch
optimization. It is available on System OpenXR, SteamVR via OpenXR,
the WMR shortcut in the launcher and the simulator. Choose Native in
DetroitVRLauncher.exe, then Graphics. For a headset choose any Native output
except 4K; use 100% in-game resolution scaling, Game scene scale, Auto
transfer and Balanced or FidelityFX resolve. Start with Desktop or Ultra
and Balanced. Select the checkbox last. To compare
regular Native, restart without checking it. Start-*.cmd files are optional
shortcuts and do not inherit the graphical launcher settings.

Detect headset reports the runtime GPU as a candidate, not proof. Detroit's
device and each geometry pass are checked again. In the Rendering page
(F7), Armed means ready, Recorded means commands were built, and GPU
confirmed means a guarded batch ran since the last activation. FidelityFX
and outputs above Ultra require a reported local memory budget. A VRAM pause
keeps regular Native stereo. When the old recordings have retired and usable
memory stays high, multiview restarts with a smaller cache. Check for a new
GPU confirmation in Diagnostics. Native fallback after a failed startup check,
missing or changed budget heap, or failed scratch allocation lasts until
restart. Unsupported individual passes always keep regular Native.

Start the corresponding game client normally. Open **DetroitVRLauncher.exe**,
choose the installation, runtime and renderer, then **Launch VR**. A new Epic
profile starts on WMR Native; Steam defaults to OpenXR Synced. **Check files only**
does not open a headset. **Detect headset** runs the OpenXR or SteamVR probe
without launching Detroit and selects the profile to edit. A different
device at launch requires another detection. WMR and Simulator use separate
fixed profiles. For Simulator, choose the portable `openxr_simulator.json`
in this launcher session or set `DETROITVR_SIMULATOR_MANIFEST` beforehand.

Alternatively, double-click **Start-OpenXR.cmd** for your active
PC runtime, **Start-SteamVR.cmd** to use SteamVR for this run without
changing the Windows default, **Start-WMR.cmd** to require Windows Mixed Reality, or
**Start-Simulator.cmd** for the optional isolated simulator. Pick a number
and press Enter, or enter Q to cancel. Do not run two copies.

1. **Native** (experimental): both eyes rendered side by side in one engine
   frame. This uses one game update, but each eye gets half the horizontal
   samples. Seeing both eye tiles on the desktop is expected. Balanced
   reconstructs each tile separately on the XR GPU, never across the seam.
   This increases output width but not rendered scene detail.
2. **Synced Sequential**: two passes on the same update. Try this when
   comparing small text and fine detail with Native.
3. **AFR**: renders the eyes on consecutive updates. Motion between updates
   can produce differences between the eyes.
4. **Mono** (experimental): one head-tracked view, no binocular scene
   depth. For two distinct world perspectives use one of the first three.

One DLL and one verified base configuration serve all four choices. Do
not edit `render_mode` in the TOML or change Steam launch options. The base
profile name `stock_afr` selects the shared camera path, not the final mode.
The renderer is selected at launch, not in a scene. Exit Detroit and run the
same launcher again to switch. F7 shows the current mode in the page header.
To skip the prompt use `Start-Native.cmd`, `Start-Synced.cmd`,
`Start-AFR.cmd` or `Start-Mono.cmd` (active PC OpenXR runtime). From a terminal you can also
run `.\DetroitVRSession.exe -Mode WMR -Stereo Native` (or use `Synced`, `AFR` or `Mono`).

For SteamVR, connect the headset and wait until SteamVR reports it ready.
Try `Start-SteamVR.cmd --probe` in a terminal to check which runtime, GPU
and headset respond without starting Detroit. Pick 2 (Synced) first.
To skip the picker, run `.\Start-SteamVR.cmd Synced` or pass `Native`, `AFR` or `Mono`.
All four renderers share presets within each headset profile. Native's Desktop hold keeps a
previous packed frame on the monitor during short gaps. It does not submit
that frame as a new eye pair. Per-run logs include the runtime and mode.

## GPU presentation

The default is `-Transfer Auto -Resolve Balanced`. To compare the original
host transfer and raw pixels, run `.\DetroitVRSession.exe -Mode WMR -Stereo Native -Transfer Host -Resolve Off`
from the package folder. The options are independent of the renderer and
don't change stored preferences. Other resolve presets are `Spatial`
(Native reconstruction only) and `Temporal` (same-eye color stability only).
Color stabilization filters small variations in the final image, not
individual materials. Use Off if text or motion looks softer than you want.

`Clarity` adds a contrast-limited detail filter to Balanced before temporal
blending. It uses only this eye's part of the current image. Choose it in
the desktop launcher before starting the game, or use `-Resolve Clarity`.
It requires compute resolve, not a particular headset or a higher XR scale.
It does not create additional geometry samples. If foliage shimmers more,
switch back to Balanced.

`Adaptive` starts with Balanced. With GPU timing available, it pauses
temporal filtering after eight consecutive measured uploads exceed 18% of
one display period (2 ms at 90 Hz). If uploads remain over budget for another
24 samples, Native halves the extra reconstruction width, then removes
the expansion after another 24. Recovery starts at one step per 180 consecutive
samples below 62% of the limit. Repeated overload after recovery extends
the interval to 360, then 720 samples to avoid rapid switching.
Each switch drops the old history. It never reduces Detroit's source
resolution or changes FOV. Without timestamps it stays at Balanced behavior.
The budget covers the XR upload, not the whole game. `-BudgetHz Auto`
uses runtime timing. A fixed reference (45, 60, 72, 80, 90 or 120) changes
only this threshold, not the actual headset refresh rate or game frame cap.

`Reproject` is an experimental Adaptive variant. It starts with Clarity
and allocates a second private color buffer. It estimates subpixel movement
along image gradients within each eye and rejects larger changes before
blending. This is not engine velocity/depth, spacewarp or interpolation.
It cannot replace missing geometry. Cuts, pose jumps and misses still reset
both eyes. If extra history allocation fails it uses the single-buffer
path. Disable history on the Detail page if you see trails.

For **Native** with Auto transfer, **Edge** uses a two-axis spatial
filter independently inside each eye tile. **Reconstruct** also uses
the same eye's previous frame when the camera, depth and GPU transfer
match. Detroit's velocity pass can veto a history sample. A cut, missing
depth or incompatible guide drops history; the spatial pass does not
need a previous frame. These modes do not add render samples or raise
Detroit's source resolution. Try Ultra (1440p), Game scene scale and
100% XR scale with multiview off. Compare Edge first, then Reconstruct.
If moving objects leave trails, use Edge. Return to Balanced if the
extra GPU work affects delivery. Headset multiview supports Balanced or
FidelityFX, not Edge or Reconstruct.
Reconstruct slows recovery after a sustained GPU overrun. It can reduce
the expansion above tile size to half, then a quarter, then zero before
pausing history. This does not resize the game or change your field of view.

For simulator comparisons only, `-SimulatorG2` requests 2472x2416 per
eye in the isolated simulator settings. It does not emulate WMR optics,
head tracking or controller hardware. Check the actual resolved size
and `guidedPairs` in the session log rather than assuming every pair
used history.

**Distance detail** defaults to `Game`. `-Textures AF8` and `AF16` raise
anisotropy up to the supported limit for repeating, linearly filtered
mip chains that already use at least 2x anisotropy and have a bounded
maximum LOD of 7 through 16. They do not lower an existing filter. `Fine` and
`FinePlus` request up to 16x with -0.25 or -0.50 mip bias; these can make
foliage shimmer. Start with Game, especially for a first headset run.
If you see a black panel, exit normally and return to Game. Comparison, clamped and nonstandard
samplers are left alone. If Detroit did not enable anisotropy on its
device, the game filter stays in use. This affects texture sampling, not
mesh or streaming distance. Check the session log for `Texture filter:`.

Auto can read shared buffers directly in the resolve shader when both
devices and both inputs support storage reads. Otherwise it uses the
previous copy path. Check `directResolves` in a 3D interval to distinguish
these paths. Auto is still a GPU transfer, not a promise of zero copies.

## Tracked Mono

Select **Mono** before launch. This uses one camera at the midpoint of
the tracked eyes. Rotation, translation, recentering and camera cuts still
apply. The world is rendered once at game width, not as two narrow tiles.
Each OpenXR view gets its own calibrated region of that image. The regions
may differ on asymmetric lenses, but both describe the same perspective.
This is not a flat theater screen, simulated depth, or a fallback when
another renderer misses a frame. Leave Native output at its default.

- **Graphics > Mono UI > Runtime quads** (default): let the runtime place
  the menu and ImGui panels. Try this first.
- **Per-eye projection (test)**: present those same panels using the actual
  eye positions and a separate off-axis projection for each lens. Invalid
  placements use a quad. If the runtime rejects the layer configuration,
  subsequent submissions return to quads. This does not move the world.
- Detroit paints subtitles and prompts into the scene. Mono frames them
  inside the shared lens area and disables stereo marker offsets without
  overwriting the stereo presets. They are not reconstructed in depth.

Console example: `.\DetroitVRSession.exe -Mode OpenXR -Stereo Mono -MonoUI Projection`.
Omit `-MonoUI Projection` to use quads. In a 3D chapter, look for
`OpenXR accepted tracked mono` and `sourceImages=1 scenes=1 views=2` in the
run log. Seeing a menu alone does not verify the tracked camera.

## Native output

With **Native** selected, use **Graphics > Native output** before launch.
The higher presets keep the larger side-by-side image through the game's
final color pass. Only desktop presentation scales it to the window. This
does not enlarge the desktop, change FOV, move the HUD or set the OpenXR
swapchain resolution. Native still divides the width between two eyes.

| Preset | `-NativeOutput` | Combined surface | Each eye before XR resolve |
| --- | --- | --- | --- |
| Balanced (default) | `Desktop` | Desktop client size | Half the active scene width |
| Quality | `1296` | 2304x1296 | 1152x1296 |
| Ultra | `1440` | 2560x1440 | 1280x1440 |
| Wide | `1512` | 2688x1512 | 1344x1512 |
| Detail | `1620` | 2880x1620 | 1440x1620 |
| Wide+ | `1728` | 3072x1728 | 1536x1728 |
| Ultra+ | `1800` | 3200x1800 | 1600x1800 |
| 4K test | `2160` | 3840x2160 | 1920x2160 |

Start with 100% in-game resolution scaling and a 16:9 scene in a
window at 1080p or below. For example, from the release folder:

```bat
.\DetroitVRSession.exe -Mode OpenXR -Stereo Native -Resolve Clarity -NativeOutput 1440
```

All non-desktop tiers require **Scene scale = Game setting** and do not
write the game settings file. The launcher disables the scene-scale
override for these presets and remembers the previous choice for Balanced,
Synced and AFR. Do not change resolution scaling during a session.
For a 1920x1080 source, Quality shades about 44% more pixels and Ultra
about 78% more. The cost depends on the scene and hardware. Step down if
motion is less smooth. Keep headset scale fixed for comparisons.

Detail, Ultra+ and 4K require device-local capacity / available budget of
at least 6 GiB / 3840 MiB, 7 GiB / 4864 MiB or 10 GiB / 6656 MiB,
respectively. DetroitVR selects a tier once at device creation. Check
`Native budget:` for the result. Missing budget data caps these requests
at Ultra. This is headroom, not protection against later streaming loads.
Ultra+ processes 56% more scene pixels than Ultra. Try Detail if camera
motion or frame delivery suffers. Textures and resolve are independent.

Wide requires 6 GiB / 3456 MiB; Wide+ requires 7 GiB / 4608 MiB.
These two follow a separate ladder (Wide+ to Wide to Ultra), not the
Ultra+ ladder. They preserve the aspect ratio and lens projection. With
Reconstruct or FidelityFX, Wide keeps extra horizontal samples when the GPU
budget requires reducing the resolved image. The normal depth and velocity
capture limit is Wide+ (3072x1728). Only an admitted Ultra+ multiview trial
with FidelityFX can also use 3200x1800 guides. If the memory reserve,
matching depth or motion is missing, don't assume temporal history is active.
4K has neither multiview nor these guides.

**GPU budget** is the share of a display period targeted for XR upload,
not a limit on total game frame time. Start with Auto (18%). Quality
(23%) spends more time on the resolve, and Performance (14%) starts
Reconstruct or FidelityFX at a reduced size. These profiles require Adaptive,
Reproject, Reconstruct or FidelityFX.

**FidelityFX** is an experimental Native color resolve. Compare with
Reconstruct first. Keep Auto transfer and disable the comfort vignette.
It uses AMD FSR2 upsampling and accumulation with DetroitVR depth,
velocity checks and per-eye history. It is not the full FSR2 SDK pipeline.
See `fxPairs` for dispatched pairs and `fxFallback` for regular resolves
when the inputs, budget or history are unsuitable. Camera cuts, moving
edges and transparent effects can reject history. This is not frame generation.

**Full-resolution HUD regions** is optional with Native Reconstruct or
FidelityFX. It can replace up to four separate paired regions from the
original eye tiles when the world resolve steps down. F6 reader mode
prioritizes current-frame resolution during recognized marker draws
if the GPU budget permits. Look for `hudComposite`, `hudPatches` and
`dialogueHQ` in the log;
zero is normal if already at full resolution or out of budget. This
does not increase the source font resolution. To compare on WMR:

```bat
.\DetroitVRSession.exe -Mode WMR -Stereo Native -NativeOutput 1512 -Textures Game -Resolve Reconstruct -PerformanceProfile Auto -FullHud
```

The launcher checks for Vulkan surface scaling support. If preflight
fails, use Balanced. The feature also depends on the verified game
renderer, device, present modes and client size. It does not shrink
larger windows. Unsupported configurations can stay at desktop resolution.
Check **Diagnostics** during 3D gameplay or look for `Native delivered:`
in the session log. On Ultra, `depthEye=1280x1440 colorEye=1280x1440
tile=1280x1440` confirms both the world passes and the tile used for
an accepted projection. `xrLeft` and `xrRight` are the submitted image
rectangles, not necessarily the whole swapchain images. A request or a
larger scene viewport alone is not proof.

Start at Ultra 1440p for the comparison. On one RTX 2080 Super, exiting
after an Ultra+ simulator run was followed by a full PC freeze and a
driver error. Cause unknown; don't treat the budget check as a guarantee.
The launcher chart includes up to 90 world intervals, not menus or pauses.
Max XR handoff includes time spent handing the frame to the runtime after
upload, not just GPU copy time.

## Game HDR

Use SDR in Detroit for Native, Synced, AFR and Mono. A detected headset
and even a working desktop do not mean the game image can be copied.
The VR path currently reads four 8-bit channels. Packed 10-bit game
output (Vulkan format 58 or 64) is unsupported, even on an HDR monitor.
**Diagnostics** shows the last observed game format and, on new logs,
its color space separately. This is not the OpenXR eye format.

**Check installation** and VR launch read the selected installation's
`GRAPHIC_OPTIONS.VIDEO_OPTIONS.HDR` in `GraphicOptions.JSON`. If it is on,
the launcher stops before starting Detroit. Turn HDR off in Detroit and
save, or check **Graphics > Use SDR for this launch** and launch again.
From a terminal, for example:

```bat
.\DetroitVRSession.exe -Mode SteamVR -Stereo Synced -TemporarySdr -CheckOnly
.\DetroitVRSession.exe -Mode SteamVR -Stereo Synced -TemporarySdr
```

The checkbox is not saved. It changes only the game's HDR flag, only if
on, and only for that run. It does not change Windows HDR, the driver or
the headset, or convert HDR pixels. Check-only, detection and flat launch
do not apply the override. If the flag is missing, save the game's graphics
options in a flat run first. **Keep the console open until the game exits.**
See restoration below, including recovery after a forced close.

## Scene scale

Choose **Graphics > Scene scale** before launch or pass `-SceneScale` to
`DetroitVRSession.exe`. **Game setting** (`Game`, the default) leaves the scale
alone. The optional values are `110`, `120`, `125` and `150` (percent per
axis). They apply to the next launch, not to a headset profile. The desktop
launcher remembers the choice across renderers. Use **Game setting** to
stop overriding it. The command-line shortcuts ignore `Desktop.ini`.

This is source supersampling, not extra XR pixels or a change to lens FOV.
Detroit renders the scene at the higher resolution and reduces it to the
usual output size. On the recognized downsample pass the mod averages this
frame's covered texels instead of mixing the previous frame's RGB. Clarity
and same-eye stabilization run later. Native still shares the width of one
frame between two eyes. Use Synced if you prefer full-width eyes to higher
pair rates. Keep marker and subtitle size controls independent of this test.

Try 110% first if GPU time is tight. 120% shades roughly 1.44 times as
many pixels, 150% about 2.25 times. Compare the same view and motion with
the same renderer. In **Diagnostics**, refresh after playing. Native's
reported scene size is the last matched depth and color viewport per eye,
not a requested size, measured acuity, or a guarantee about every pass.
In the log, compare `depthEye` and `colorEye` on `Native atlas base` lines.
A positive `areaColor` in a submitted TAA window means the current-frame
area program was submitted; shader creation alone is not sufficient.

**Restoration:** Temporary SDR and scene scale share one backup in
`runs/<session>/GraphicOptions.before.json`. Only the requested
`HDR` and/or `RESOLUTION_SCALING` values under `GRAPHIC_OPTIONS.VIDEO_OPTIONS`
are replaced. The console restores them after the game exits or if startup
fails. It preserves unrelated changes and does not overwrite a scale you
changed during play. A forced console close, power loss or unreadable
settings file can prevent cleanup. Close Detroit, compare the backup with
`GraphicOptions.JSON` in the selected game folder and restore just the
affected settings, not the whole file.

For local comparisons only, `-Mode Simulator -Stereo Native -SampleAtlas`
requests up to five raw packed image samples in the run's simulator
directory. These show the game output before XR resolve, not the headset
view. Sampling can affect timing and saves local gameplay images. Do not
use it for normal play. The switch is rejected on real headsets.

## Shortcuts

Focus the Detroit window. Hold keyboard shortcuts briefly, then release.
The XR settings are not painted over the spectator. Controller buttons still reach
the game, so adjust settings somewhere safe, such as the pause screen.

| Action | Default |
| --- | --- |
| Open or close settings | Insert / tap both sticks together |
| Stereo screen / return to full VR | F3 |
| Read a document / return to full VR | F4 |
| Document zoom when open, settings closed | + / - |
| Toggle authored-camera leveling | F5 |
| Toggle dialogue size for supported world prompts | F6 |
| Open Rendering directly, or close it | F7 |
| Open Headset from Rendering | F10 |
| Recenter at next safe pair boundary | Ctrl+Alt+R / hold both sticks for 0.8 seconds |
| Cycle Full lens, Fitted and Wide | F8 |
| Toggle delivery strip | F9 |
| Next page | F10, or right on the first row; left goes back |
| Navigate / adjust | Up and down / left and right, or D-pad |
| Activate, or reset the selected numeric camera/reading control | Enter / A |
| Close | Backspace / B |

Both stick **buttons** should start released. Press within 150 ms of one
another without a trigger or another button. Release both before the next action.
A long hold never also counts as a tap. Insert and Ctrl+Alt+R remain available
even if you disable both stick shortcuts.

**Dialogue size** is also a stick shortcut choice. F6 toggles a separate
size (160% initially) on the Detail page. It affects all recognized prompt
parts, not just text, until toggled off or Detroit loses focus. It does not
recognize the start/end of a conversation. Inspection takes priority.

## Tracked controllers

Motion controller support is experimental. Both permissions are off by
default and apply to one launch only. To start, open
**Graphics** and check **OpenXR controllers for settings** (`-MotionMenu`).
Leave **Also control Detroit** off to test just the menu. Connect and wake
the controllers and release all buttons. Click the right stick to open
or close DetroitVR settings; click the left stick to recenter.

**Controllers on but not tracking?** Pause with the gamepad, release all
inputs and refocus Detroit. Wake both controllers and give the OpenXR
runtime a few seconds. Hands shows missing controllers or inactive poses.
DetroitVR retries missing aim/grip spaces and clears pending controls on
profile changes. If tracking is still missing, turn both controllers off
and on once while Detroit stays open. Wait for PC VR tracking, refocus
Detroit, then click the right stick to test settings. Keep a gamepad
available. Check both opt-ins again next launch.

Aim at a row on the settings quad. The dot marks the end of the ray.
The orange underline indicates the
target. On the left or right end of a row, pull the trigger to decrease or
increase; in the middle, pull to activate or reset. Use the first row ends
to change pages. The other trigger goes back. Use the right stick to move
or edit, even if the menu ray is unavailable. **Hands > Menu ray** selects
right (default), left, or stick only. With stick only, right trigger selects.
The pointer targets the DetroitVR settings layer, not desktop windows.
If settings are drawn directly on a scene with no quad, use stick navigation.

**Also control Detroit** (`-MotionPlay`, includes settings) enables
experimental keyboard/mouse input while Detroit is in the foreground.
With DetroitVR settings closed, use these controls on Detroit's own
main, Chapters and pause panels:

- Move **either stick** to show and steer the cursor. Small tilts give
  fine control. After five seconds of inactivity, move again before clicking.
- Or hold the **right grip** and point at the panel. The dot tracks the
  aiming direction; off-panel rays cannot click. Release to resume sticks.
- **Right trigger** clicks at the dot. Hold and move to drag. **Left
  trigger** sends Back (Esc). The dot turns orange during a click.
- These are the defaults. **Hands > Menu ray > Left** swaps the pointing
  grip and the two menu triggers. **Stick only** disables grip aiming.
  Gameplay bindings do not change menu bindings.

Keep the game window visible and unobstructed. Release controls when
switching between menus and gameplay, after a recenter or when returning
to the game. The dot is drawn on the XR panel, not added to the monitor.
Some loading screens and videos also use a panel; avoid pressing triggers
there unless you intend to send a click or Esc. Keep the keyboard or
gamepad handy. Avoid using the same control on two devices at once.

Live **3D gameplay** requires both tracked controllers and the game's
standard keyboard/mouse bindings.

| Physical control | Default in a live 3D scene |
| --- | --- |
| Left stick | Walk using eight WASD directions |
| Right stick | Look using relative mouse movement |
| Left trigger | Switch camera (Ctrl) |
| Right trigger | Hold left mouse; move the hand in the direction of the prompt, then release |
| Left grip | Shift |
| Right grip | Hold right mouse to investigate. Rotate the controller from the starting direction to move the cursor |
| X / Y / B / A | Dialogue 1 / 2 / 3 / 4 respectively (top keyboard number row) |
| Frame left D-pad left / right / up / down | Q / E / F / Space, with the Valve Frame profile |
| Frame left View | Tab (exit context), with the Valve Frame profile |

For **Quest Touch, Touch Plus and Touch Pro**, X/Y are on the left and
A/B are on the right. **Steam Frame** has all four on the right. Index
uses left A/B in place of X/Y. These are OpenXR suggested bindings, not
gamepad emulation. The game shows keyboard prompts. If SteamVR is using
a compatibility profile, check its controller layout. Profiles that do
not expose spare buttons can use the stick option below.

Open **Choices** in the headset settings to remap X/Y/A/B independently
to a number, Q/E, WASD, F, Tab, Space or Off. **S** is also left stick
back with the default walking hand. For a Q + S prompt, for example,
assign Q to a grip and pull the walk stick back while holding that grip.
To keep all four dialogue numbers without face buttons, assign **Choices**
to a grip or trigger on **Bindings**. Hold it with the look stick centred,
then tilt left/up/right/down for X/Y/B/A. Centre the stick before changing
choices or looking again. A held choice sends one key down until release,
not a stream of taps. The mapping is shared with the face buttons.

An investigation movement is **relative**, not an absolute hit test against
game objects. While holding the right grip, pull the trigger to use/drag.
Releasing the trigger re-anchors the pointing direction. The game decides
whether the interaction succeeded. No virtual gamepad, visible in-world
hands, automatic QTEs or changes to game files are involved.

On **Hands**, change the walking hand, deadzone, look speed, vertical
inversion and vibration. On **Bindings**, each trigger and grip can be
Off, Use/drag, Inspect, Camera, Shift, a keyboard binding or Choices.
Setting a gesture gain to
zero leaves its button active. Feedback marks menu actions, button presses
and crossing the gesture threshold, **not** an in-game success report.
Zero vibration disables it. Choices persist per profile without turning
on controller permissions at the next launch. Keep older packages separate:
custom bindings and cinematic adjustments use a newer profile format.

If a hand loses tracking, Detroit loses focus, settings open, or fresh
game images stop arriving, release both hands' controls before resuming.
If controllers are not available, keyboard and gamepad shortcuts still work.
Suggested profiles include Microsoft motion controllers, HP when the runtime
offers the extension, Oculus Touch, optional Touch Plus, Touch Pro and
Valve Frame when advertised by the PC OpenXR runtime, Index, Vive wands (menu and trackpad)
and Khronos Simple (menu and select only). Availability and haptics depend
on the active PC runtime. These are tracked controller poses, not optical
finger tracking.

## Pages

- **Quick settings:** Recenter, 3D framing, subtitle lift, HUD size, 2D
  panel size, height and distance. Full lens is the original headset FOV.
  The two reading-window modes deliberately show more of the desktop frame
  within a smaller angular area. Reset 2D panel affects only panel geometry.
- **Reading:** With Full lens, raise the hints independently of subtitles.
  **Choices + prompts** sizes recognized depth-tested labels in 20% steps
  (100-200%). Try 140-160% for small dialogue. It magnifies the group about
  the viewing direction, so reduce it if peripheral labels move too far or
  clip. It does not change click targets, game camera or subtitle placement.
  **Marker depth** adjusts horizontal separation only. Start at Original;
  try one step Near or Far and undo it if the label is harder to fuse.
  **Sync / AFR marker input** defaults to Per eye. Try Shared if a prompt is
  doubled but looks clear through either eye alone. It places identical input
  on a common two-metre plane. Switch back to Per eye if the game is already
  supplying different positions. **Native prompts** is independent. It
  defaults to World depth; HUD plane uses the reading distance under Detail
  for binocular placement while retaining the two original depth lookups.
  Enter / A restores a row's default.
  LB or right mouse boost adds 10% or 20% to recognized screen HUD size only
  while held (120% total cap). It does not activate investigation for you or
  enlarge arbitrary scene geometry. Reset reading / text also resets the two
  Quick text settings. Relief and boost default off.
- **Camera:** World scale 80-125%, head translation 50-120%, height and
  forward offset -10 to +10 cm relative to the game camera. Translation
  changes travel of the eye midpoint, not eye spacing. World scale affects
  both. These are virtual camera adjustments, not a runtime IPD setting.
  Start at 100%, 100%, 0, 0 and change one value at a time. Reset camera
  does not move the physical tracking origin.
- **Profiles:** Choose 1, 2 or 3. Save stores the current panel, HUD, camera
  and framing. Replace overwrites the selected preset on Enter/A. Load is
  explicit; changing slots alone does not apply one. Tap and hold can each
  select Menu, Recenter, Framing, Stats or Off. Hold time is 0.5-1.5 seconds.
  Shortcuts and stats are shared between the three slots, not between runtimes.
- **Rendering:** Hold F7 briefly with Detroit
  focused. Or from Quick settings press F10
  four times. The Route status row lets you inspect AFR, synchronized
  sequential and native status. It does **not** change rendering method.
  Desktop (in AFR: left eye or alternating engine
  frames), depth of field (sharp or original), and the simulator's depth
  option for current-color TAA take effect after exiting and relaunching.
  An asterisk marks a pending change. Reset rendering restores launch defaults.
  These options are shared by all three slots in the profile. Pair stats changes immediately.
  This page requires the stock AFR profile with safe defaults and a writable
  preference path. A preference cannot enable an unavailable shader option.
- **Headset:** From Rendering press F10.
  Shows runtime, headset, Vulkan binding, channel order, allocated targets
  and profile. Display Hz comes from the runtime if available; otherwise XR
  cadence uses the predicted display period. Neither is the game's frame rate.
  Pair, queue and GPU upload statistics need an interval of active 3D play.
  The XR target scale ranges from 60% to 120% per dimension (Enter resets to
  100%). Restart Detroit after changing it. This scales the XR targets, not
  Detroit's render resolution or menus. A non-default setting uses an extra
  blit, so smaller is not necessarily faster. The runtime's maximum sizes
  still apply. Try 100% first.
- **Motion / inset:** From Headset press F10. Start with all controls off.
  Horizon assist reduces small authored
  banks about the chosen up axis (Y or Z); leave it off if the shot tilts the
  wrong way. Damping reduces small game-camera movements, tapering out by
  6 cm or 3 degrees. It does not smooth your tracked head pose. Vignette
  dims the edges with Balanced, Clarity, Adaptive, Reproject, Temporal,
  Edge, Reconstruct or FidelityFX. Leave it off for guided history. In Full lens,
  try one step of HUD or subtitle inset if the outer edges are hard to see.
  Each step shrinks that screen-space group by 5% of its starting width;
  it does not move world markers or affect the game controls.
- **Detail:** From Motion press F10. Choose per-profile sharpening and history
  strength on a temporal preset, or leave both at Preset. Subtitle contrast
  darkens the band behind bright text only when the text scissor is matched
  in both views. Extra inspection zoom increases recognized prompts while
  holding LB or right-click, capped at 200% including the reading zoom.
  HUD plane adjusts the Full lens reading plane from 180 to 300 cm.
- **Rig:** From Detail press F10. Side and
  dolly offsets add to the normal camera controls. These can clip into
  scenery or the player model; they are not a first-person head attachment.
  Yaw assist adds or subtracts a small angle near center. The bump filter
  softens small authored translations, not physical head motion. Start at
  zero. **Shot guard** defaults to Off. Soft allows the first 2.5 cm of
  translation and rolls off toward a 6 cm limit on the camera midpoint.
  Anchor holds that midpoint at Detroit's authored position. Depth (Native)
  starts with the Soft limit and tightens it near foreground geometry when
  the renderer has a readable scene depth attachment. It uses recent
  completed samples, not collision meshes. If both eyes repeatedly see
  the same horizontal plane at the lower near edge, Depth also raises
  the shared viewpoint by at most 3.5 cm to clear it. Other modes or
  missing depth use the Soft limit. None can correct a camera already inside geometry
  or guarantee clearance for each eye. All modes keep head rotation and
  eye separation. Set Off to restore unrestricted lean. The limits also
  apply to manual position offsets.
- **Cinema:** F5 toggles leveling (starts at 2/3). The effect reduces
  game-camera roll and pitch and softens brief pans. Steep overhead views
  fade out of leveling. It operates on the authored rig, not the physical
  head pose. It does not detect cutscenes; toggle it off when the shot ends.
  Pitch trim is independent (+ looks up, 2 degrees per step). The height,
  side, forward and guard controls edit the same values as Camera and Rig.
  These offsets apply to all 3D scenes until reset; try 1 cm at a time.
  Reset these controls does not change Dolly, Horizon assist or world scale.
- **Hands / Bindings / Choices:** From Cinema press F10 once, twice or three
  times. See [Tracked controllers](#tracked-controllers). F10 from Choices opens
  Documents, then Advanced, then Quick. From Quick, go left on the title
  once for Advanced or twice for Documents.
- **Documents:** Open the magazine in Detroit first. Press F4, or assign
  Document viewer to a two-stick shortcut. Change zoom (100-400%), distance
  (0.7-3 m), lift, crop position and anchor in Documents. A single magnified
  crop of the current left-eye view is shown to both eyes to avoid double
  text. This isn't OCR or an extracted page. Keep using Detroit's normal
  page controls. Press F4 again before walking away. The viewer does not
  guess whether a pickup is a magazine. Opening a game panel or losing
  focus dismisses it. Crop position and open state are not saved.
- **Advanced:** F3 presents a stereo pair on a fixed cinema screen; F3
  returns to the immersive projection. It is never activated by a cut.
  Settings and the F9 strip take priority over both optional screens.
  Steady and Comfort use the authored camera only; Automatic temporarily
  applies Comfort after closely spaced shot changes, ending on an isolated
  cut or a game panel, not a timer mid-shot. This is a heuristic, not a
  cutscene flag. F5 or changing Cinema leveling overrides this for
  the session. Re-select a shot preset to return to automatic control.
  Inspect input suspends the extra comfort settings.
- **Advanced / temporal detail:** For Native Reconstruct or FidelityFX,
  Performance, Balanced, Quality and Ultra quality progressively increase
  the expansion ceiling, still subject to the upload budget. Native AA keeps
  the original per-eye tile size; it is not desktop resolution per eye.
  The higher modes also apply motion- and depth-gated texture contrast when
  both guides and history are available. Try Quality first. "As launched"
  keeps the original filter. Reflection balance is optional: Water limits
  small neutral brightness differences on matched, opaque surfaces outside
  reflection and FX exclusions. Reflect + FX also allows matching inside
  paired masks. Neither setting synthesizes missing mirror geometry.
  Under sustained GPU pressure the adaptive budget can set aside these
  optional surface checks before dropping the last upsampling step. It
  restores them only after sustained headroom.
- **Advanced / hands:** With gameplay control enabled, use Smooth or a
  small, medium or large stick turn step. Return to center between steps.
  Actual angles depend on Detroit's mouse sensitivity. Controller-relative
  walking uses the walking controller's yaw relative to the headset. Aim guide
  shows tracked rays while investigating or throughout gameplay. These are
  directional guides, not collision tests or avatar hands. All three controls
  start in their original modes (smooth, game-relative, guide hidden).

## Desktop profiles

**Camera** includes Seated, Standing, Cinema and Close-up starting points.
These change the camera without resetting your framing or text adjustments.
Cinema uses damping and a light vignette. Close-up moves forward
10 cm; it does not follow a character's head. Apply presets manually, not
automatically at a cut. **HUD & text** previews a reference lens, not an
exact reproduction of your headset optics.

Save before switching runtimes. **Profiles** can export an `.ini` backup and
import one for review. Save or launch to apply it. Quit the game before editing.
The launcher refuses to replace changed or unreadable headset preferences.
`Desktop.ini` (Steam) and `Desktop-Epic.ini` store launch choices only.
`Installation.ini` stores the edition and optional manual path. The shortcuts
ignore those files. Keep the previous build and preferences together.
The new reader, scene and controller options use version 13 when changed.
Keep these in the r206 folder; r199 cannot read version 13.
Custom face buttons and extended bindings use version 12. r178 can read
older preferences; do not copy version 12 preferences back to r173.
r163 reads prior headset preferences. It writes version 9 for Shot guard,
8 for a custom dialogue size or dialogue shortcut, and 7 for Native HUD
plane prompts, including saved slots. Keep newer preferences in this
build's folder: r148 does not understand version 8 or 9. r158 does not
recognize the Depth option. Do not share modified files with either fallback.

## Checking interactions

For a prompt such as TAKE, leave Marker depth at Original and start at
100% prompt size. If the prompt is single with either eye closed but
double with both open, try **Reading > Native prompts > HUD plane**.
The desktop equivalent is **HUD & text > Native prompts on HUD plane**.
World depth remains the default. The plane option changes the separation
of recognized labels, not the scene, game cursor, hit tests or occlusion
samples. It can move a label away from the depth of the object. For
Synced or AFR try Shared instead; the two settings are independent.

Once a label is single, try **Choices + prompts** at 120% and then 140%.
This scales around the viewing direction. If a peripheral prompt moves
off screen, return to 100%. HUD scale changes screen-space hints, not
world markers. The LB / right-click boost only acts while held.

If a label appears twice in a single eye, or an analysis counter never
appears, do not try to compensate with marker depth. Record the chapter,
checkpoint, rendering mode and approximate time. Distinguish the unmodded
flat game from the live desktop mirror. The per-session `detroitvr.log`
includes sampled `Native graded HUD:` records for program, mask, indexed
subrange and whether the draw was paired. This is not a pixel capture;
it cannot prove a particular word was visible in both eyes.

## Persistence and diagnostics

**3D starts in Full lens.** F8, in-game framing changes and loading a
slot in VR affect only that session. Saving a slot still captures the live
view. To start letterboxed intentionally, select **HUD & text > Startup
3D framing** in the desktop launcher, or load a saved slot there. The
Launch page offers **Use Full lens** to switch back. Older profiles
start Full lens regardless of their last F8 state; their slots are kept.
This does not change panels for menus or prerecorded video.

The launchers opt in through `DETROITVR_PREFERENCES`. Other persistent
settings are automatically saved even without saving a preset. Look beside `DetroitVRSession.exe`
for `Preferences-XR-<model ID>.ini`, `Preferences-WMR.ini` or `Preferences-Simulator.ini`.
Epic uses `Preferences-Epic-` instead of `Preferences-` and logs in `runs\Epic-*`.
The model ID groups runtime name, vendor and model, not hardware serial numbers.
OpenXR and SteamVR launchers share a profile if they reach the same runtime
and model. A new profile can inherit the old `Preferences-OpenXR.ini` on first use.
`Start-WMR` and `Start-Simulator` keep their existing files and skip the headset probe.
These are separate, versioned files, not overrides of `detroitvr.toml` or game
settings. A malformed file is ignored and not overwritten. To reset everything
for one profile, exit Detroit and rename just its preferences file.

F9 reports fresh stereo pairs/s (centered frames/s for Mono), pose-to-queue p95, misses, longest gap and
XR upload GPU time over the last report interval. Upload timing is not total
game GPU time. The strip is off by default. At one game render per eye the
ideal fresh pair rate cannot exceed half the PC game frame rate; neither
compositor refreshes nor repeats count as new pairs. The Headset page shows
a rolling delivery graph. Desktop Diagnostics reads recent world intervals
from the latest local session, not the game's menu frame rate.

### Earlier baseline (not a benchmark of this package)

Measurement	                    Current result

Native stereo	                 58.54 pairs/sec

Synced Sequential               29.56 pairs/sec

AFR	                          29.64 pairs/sec

Synced delivery latency	        7.14 ms

Worst Native transition gap	  215 ms

Worst AFR transition gap	     520 ms
