# Epic Games and storefront checks (r148)

Steam and Epic use separate executable profiles and the same Vulkan rendering
and OpenXR presentation code. Both offer Synced, Native, AFR and tracked Mono
on WMR, system OpenXR, SteamVR through OpenXR and the isolated simulator.
The launcher does not change the Windows OpenXR runtime. Starting SteamVR
for an Epic game does not select the Steam copy of Detroit.

## First Epic test

1. Complete installation and run Detroit flat once from Epic. Wait for shader
   compilation, set resolution scaling to 100% for the initial test, then quit Detroit.
   Keep Epic Games Launcher open as your normal Windows user.
2. Start Mixed Reality Portal. In **DetroitVRLauncher.exe** choose **Epic Games /
   Automatic**. If discovery fails, **Browse** to the original
   `DetroitBecomeHuman.exe`. The file hash selects the edition. A manually
   selected directory need not be in the client index, but an unfinished
   update/removal in the Epic journal still blocks a launch.
3. Select **Windows Mixed Reality**, **Native**, then **Check files**.
   Start with Desktop output, Auto transfer and Balanced resolve. After
   checking regular Native, compare other renderers or change one graphics
   option at a time. WMR multiview is an opt-in Native experiment with the
   same Desktop, Game scale, Balanced and Auto limits as Steam.
4. Select **Launch VR**. Check the preview first. The menu is a panel;
   the opening scene should switch to two views. Stop for sustained flashing,
   missing geometry or discomfort. Quit via the game menu.

From the package directory, these commands are alternatives to the GUI:

~~~powershell
.\DetroitVRSession.exe -Store Epic -Mode WMR -Stereo Native -CheckOnly
.\Start-WMR.cmd --epic
~~~

For a manual path, append `-GameDir 'D:\Games\DetroitBecomeHuman'` to the
PowerShell command above. Remove `-CheckOnly` only when ready to launch.
For the simulator choose **OpenXR Simulator** and its portable manifest, or
set `DETROITVR_SIMULATOR_MANIFEST` for the current shell and run
`.\Start-Simulator.cmd --epic`. The WMR and simulator shortcuts both ask
for a renderer (1 Native, 2 Synced, 3 AFR or 4 Mono). For System OpenXR or
SteamVR use **Detect headset** to load that device's profile before editing.

The graphical launcher stores its selection in `Installation.ini`. It keeps
Epic launch settings in `Desktop-Epic.ini`, in-game settings in
`Preferences-Epic-WMR.ini`, `Preferences-Epic-Simulator.ini` or
`Preferences-Epic-XR-<model ID>.ini` and logs in
`runs\Epic-*`. Switching to **Steam / Automatic** returns to the separate
Steam settings. Shortcuts without `--epic` continue to target Steam. The
graphical launcher's `--check` validates the saved installation and runtime.
`--check-epic` remains a separate file inventory regardless of selection.

## In the launcher

**Diagnostics > Epic inventory** checks for a registered game folder,
nonempty core files and the executable SHA-256. It ignores a Steam directory
override. It never starts a game, changes a launch preference, or needs a
headset. A successful check is not proof of compatibility. For the same
check without opening a window, run from the package folder:

~~~powershell
.\DetroitVRLauncher.exe --check-epic | Out-Host
~~~

The eight Start-*.cmd shortcuts also accept **--check-epic** on its own.
The check is identical regardless of the runtime or renderer in the filename.

If more than one Epic copy is registered, specify the exact installation root
with `.\DetroitVRSession.exe -Store Epic -CheckOnly -GameDir 'D:\Games\DetroitBecomeHuman'`.
**Check installation** and **Detect headset**
are independent. Headset detection can start your OpenXR runtime but does
not require either game installation or send Steam game IDs to the probe.

## In the source tree

Use Python 3.10+ on Windows. The developer script uses the standard library, outputs
JSON to stdout, and never starts a process, attaches to a game, unpacks game
assets to disk, or changes any registry, save, cache, or graphics settings.
It does not belong in a release package. Use the **same source revision** for
both reports; the checked identities come from the source.

## Compare before the first Epic launch

Wait for both clients to finish installing or updating. Close the game.
Use the actual folders, not a download staging directory. From the source
root in PowerShell:

~~~powershell
$steam = 'D:\Steam\steamapps\common\Detroit Become Human'
$epic  = 'D:\Games\DetroitBecomeHuman'
$out   = '.\artifacts\storefront'
New-Item -ItemType Directory -Force -Path $out | Out-Null

function Snapshot($store, $root, $name) {
    $json = python -B tools\StorefrontCheck.py snapshot $store $root --registered --modules
    if ($LASTEXITCODE) { throw "No usable snapshot: $name" }
    $json | Set-Content -Encoding UTF8 "$out\$name.json"
}
Snapshot steam $steam steam
Snapshot epic $epic epic-before
python -B tools\StorefrontCheck.py compare "$out\steam.json" "$out\epic-before.json"
~~~

- The optional **--registered** check looks for the exact client install
  directory in the Steam 1222140 manifest or Epic's local install records.
  The launcher and script check **%LOCALAPPDATA%\com.epicgames.eglv2\installations.jsonl**
  first. For each Detroit installation ID, only the last record counts; it
  must show a completed Windows install of DetroitBecomeHuman.exe. With no
  Detroit records there, the check falls back to **LauncherInstalled.dat**
  in **%ProgramData%\Epic\UnrealEngineLauncher**. Do not edit these files.
  Registration is not proof of a supported build. Without the flag the store is a label.
  The presence of an .egstore folder alone is not a readiness signal.
- **--modules** also reads the game's packaged QDIF/SPIR-V and checks
  embedded SPIR-V candidates in .rdata and .rsrc. In the reference Steam
  install the HUD identifiers are in the executable, not ShaderCode.bin.
  The scan retains only identities and counts. It does not validate SPIR-V,
  prove that a particular pipeline was created, or prove visual equivalence.
- Missing required files, zero-byte package files, changes during a scan,
  malformed PE tables, and unrecognized records in a module scan stop the
  check. A stable snapshot cannot prove a download is complete. If the
  shader format differs, retry both snapshots without **--modules** to
  compare file hashes only. A null comparison means **not measured**.
- **same_bytes** compares SHA-256 of the named files. The large .dat and
  .dNN archives are compared only by filename and length. Equal sizes do
  not prove equal contents. The module summaries ignore compression and
  record order, but not duplicate counts. Groups can overlap.
- **steam_region_checks_on_disk** compares existing renderer reference
  checks at their original locations only. File layout, timestamps and
  code regions can differ between builds. Do not reuse offsets based on
  these results. The launcher and the live observer still require their
  own full identity and in-memory checks.

## First flat launch

Before switching stores, back up saves separately and don't assume they use
different folders. Don't copy shader caches or settings between stores.
Start the optional observer in the same terminal first, then launch normally
from Epic with no mod or capture layers. It polls file sizes and modification
timestamps every two seconds, not the GPU or the contents of active files:

~~~powershell
python -B tools\StorefrontCheck.py watch $epic --seconds 1200 |
    Set-Content -Encoding UTF8 "$out\first-flat.jsonl"
~~~

The observer prints an initial sample, then changes only, for up to the
specified number of seconds. Each file has a size in bytes and modification
time in nanoseconds since the Unix epoch, or null if absent. A quiet
interval is not evidence of a freeze. Let compilation finish, reach the menu
and exit normally. After the game closes:

~~~powershell
Snapshot epic $epic epic-after
python -B tools\StorefrontCheck.py compare "$out\epic-before.json" "$out\epic-after.json"
~~~

Inspect **compilation_stats** in the later snapshot if the game wrote
ShaderPipelineCreationStats.txt. Its pipeline count is not a count of unique
shader programs. Treat VkPipelineCache changes as runtime metadata, not build
identity. A fresh GPU trace is only warranted for a specific live rendering
difference.

## Observed release pair

The r148 offline comparison covered Steam build **12158144** and Epic
**International_RETAIL_20230908_**. These results describe only the two
executables tested; the version label is not a launch allowlist.

| Check | Result |
|---|---|
| First Epic flat launch | 99,453 pipelines created, same count as the Steam report; cache and backup written |
| Packaged shader records | 81,649 records, 27,611 distinct; identical decoded hashes including repetitions |
| Embedded shader candidates | 1,283 records, 1,130 distinct; identical hashes including repetitions |
| Original Steam code checks on disk | Steam 97/97; Epic 0/97 at the Steam locations |
| Epic profile in the game | 104 code blocks and eight method slots verified before camera activation |

The executable, pipeline-state files and shader container are byte-different
between stores. Epic's first flat launch did not change these files.
The supported Epic executable SHA-256 is
`DD8ACE120DBFEC2481097C7CE553162B9D34A05BC0FE92F9509CCB144116BEC1`.
Matching shaders alone cannot identify the camera or authorize launch.

## Simulator evidence and remaining checks

In the first Epic Native simulator run, the menu reached the local quad
and the opening and hallway delivered 10,123 fresh pairs using GPU transfer.
Both eyes showed the character, scene and tutorial. The steady hallway
portion contained 8,516 pairs with zero dark samples or panel switches.
The opening included fades and late frames; these figures are not a claim
of uninterrupted delivery. Desktop holds only restore the monitor and
cannot authorize an expired pair for the headset.

A second Native run delivered 10,425 pairs. In a 100-second stationary
hallway sample, 6,065 were fresh with no repeats, expirations or dark
samples. Outside that window some pairs expired during transitions.

Synced delivered 1,866 pairs from 3,732 GPU sources in the Epic aquarium
scene. Each pair used one game update, with no expired pairs or dark
samples. The first interval included a switch from the panel, gap misses
and brightness warnings. Subsequent intervals were stable.

To reproduce, use **Continue** at the same opening checkpoint. Compare
`Stock XR interval` records in the run's `detroitvr.log`. Keep the first
transition separate from stationary gameplay. Check `newAfrPairs` (the
counter is shared between modes), `sameUpdate`, `gpuSources`, `expired`,
`darkSample` and `gapMiss` against the visible simulator output. Brightness
flags alone cannot distinguish motion or a fade from flicker.

The WMR check validates files and the active runtime, not physical headset
comfort or presentation. Verify head motion, both eyes, prompts, camera
cuts and pause/resume on hardware. Keep the r147 Steam package available.

## Tests

~~~powershell
python -B -m unittest discover -s tests -p test_storefronts.py
~~~

Tests use synthetic temporary files and the repository's reference tables;
no game, network, GPU or headset is required.
