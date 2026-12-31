# Windows builds and private CI

For a packaged install use the [illustrated quick start](QuickStart.md).
To compile the mod, follow [Restore on a new PC](../README.md#restore-on-a-new-pc).
To try a branch before it reaches main, check out that branch *before*
running Build.cmd. Keep a separate build directory for each version you
intend to keep. No game, headset or GPU driver is needed for a CPU-only test.

## GitHub Actions

Open **Actions > DetroitVR Windows** and choose the run for your commit.
The [workflow](../.github/workflows/windows.yml) runs in a private repository
on branch pushes, pull requests and manual dispatch. Manual dispatch in
the GitHub UI requires the workflow to be on the default branch.

- On Windows x64 the build job uses read-only repository access. It downloads
  the pinned LunarG SDK installer, verifies its SHA-256 before execution,
  installs only the files, builds Release and runs CTest excluding the
  `hardware` label. The workflow does not need Steam, a headset, a personal
  token, access to this PC or a self-hosted runner.
- `windows-tests` contains the JUnit report for seven days if one was produced.
  A successful build provides `windows-release` for fourteen days. Extract
  that artifact first to get the inner DetroitVR ZIP and its `.sha256` file.
  The package contains the desktop launcher, native session helper, shortcuts, Vulkan layer, loader,
  probe, base settings, controls guide, licenses and build identity.
  It omits game binaries, logs, personal settings, captures, PDBs and test
  executables. Open `QuickStart.html` after extraction. It embeds the launch,
  controller and headset screenshots and links to the bundled `Controls.md`.
- An ordinary push does **not** publish a release. Only pushing an explicit
  stable tag of the form `vMAJOR.MINOR.PATCH` can run the release step.
  This separate job checks the artifact checksum and publishes the same
  ZIP and checksum to the private repository. Only this job requests
  `contents: write`. Restrict release tag creation to trusted maintainers.

Check that the revision in `Build.json` matches the intended commit. A
checksum beside the archive detects damage, not an untrusted source.
Use a trusted run and a new writable directory for every upgrade. The following
terminal steps are optional checks for maintainers, not player launch steps:

```powershell
$zip = @(Get-ChildItem -File DetroitVR-r*-win64-*.zip)
if ($zip.Count -ne 1) { throw 'Choose a directory containing just one build' }
$zip = $zip[0]
$actual = (Get-FileHash $zip.FullName -Algorithm SHA256).Hash
if ((Get-Content ($zip.FullName + '.sha256') -Raw).Trim() -ne "$actual  $($zip.Name)") {
    throw 'Checksum mismatch'
}
$dest = Join-Path $PWD $zip.BaseName
if (Test-Path $dest) { throw 'Use a fresh directory' }
Expand-Archive -LiteralPath $zip.FullName -DestinationPath $dest
Get-Content "$dest\Build.json"
& "$dest\Start-OpenXR.cmd" --check
```

Open `DetroitVRLauncher.exe` in the extracted folder. Import a backed-up
headset profile if desired; do not overwrite a working installation. To
roll back, close Detroit and the launcher, then use the previous folder.
The desktop settings and per-headset profiles live beside each launcher.

## Build and package locally

Use a VS 2022 Developer PowerShell at a clean checkout with the SDK on
PATH. Use the actual installed SDK version for the metadata field.

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DBUILD_TESTING=ON
if ($LASTEXITCODE) { throw 'Configure failed' }
cmake --build build --config Release --parallel 4
if ($LASTEXITCODE) { throw 'Build failed' }
ctest --test-dir build -C Release --output-on-failure --no-tests=error
if ($LASTEXITCODE) { throw 'Tests failed' }
.\tools\Package.ps1 -Bin build/bin -OutDir dist -SdkVersion 1.4.350.0
```

Packaging uses an explicit file list; do not substitute a recursive ZIP of
a used build directory. For a CI-equivalent test on a machine without a
Vulkan GPU, add `-LE hardware` to CTest. To list excluded tests, use
`ctest --test-dir build -C Release -N -L hardware`.

## What still needs local verification

1. Run `DetroitVRStockGpuTransfer` on a GPU. A skip is not a pass. Compare
   Auto and Host using the same scene. Check `gpuSources`, `directResolves`,
   `probeBytes`, fresh pairs and delivery gaps, not just desktop FPS.
2. Run the [simulator matrix](../README.md#diagnostics-and-testing).
   For a validation run with the portable OpenXR Simulator 1.7.1 and the
   Vulkan SDK validation layer, set `DETROITVR_SIMULATOR_MANIFEST` to the
   full `openxr_simulator.json` path and use:

   ```powershell
   cmake --build build --config Release --target DetroitVROpenXRTransportSmoke
   .\tools\Test-Simulator.ps1 -Build build -SdkBin "$env:VULKAN_SDK\Bin"
   ```

   This runs all eight synthetic mode/binding combinations with synchronization
   validation and saves per-case output in `build\xr-check-...`. Add `-CpuSync`
   to exercise the simulator's slower compatibility path instead of its shared
   timeline fence. These switches are local to the test processes. This tests
   transport and presentation, not game input or camera tracking. Check
   pause/resume, camera cuts, subtitles and both-eye prompts in a no-save replay
   before relying on a new game build.
3. Run the actual headset at stock settings first. Confirm that tracking,
   scale and eye alignment are comfortable before trying optional effects.
   Record the renderer, runtime, `Build.json` revision and relevant interval
   from `runs`. Stop if either eye flashes, stays dark or loses alignment.

### Optional scene-scale regression

With the November walking capture shader index available locally, set
`$shaders` to its `shaders` directory. The capture is not required for a
build. Neither input nor output modules belong in a source backup or package.

```powershell
$src = Join-Path $shaders 'VkShaderModule_uid_497.spv'
$dst = 'build/area-color.spv'
& .\build\Release\DetroitVRQuanticShaderContractTests.exe --stock-taa-area $src $dst
if ($LASTEXITCODE) { throw 'Unrecognized shader or changed binding contract' }
spirv-val --target-env vulkan1.1 $dst
if ($LASTEXITCODE) { throw 'Invalid downsample module' }
& .\build\Release\DetroitVRPrivateCameraResourcesTests.exe --stock-taa-window $src
if ($LASTEXITCODE) { throw 'Dispatch accounting failed' }
```

For a game comparison, run the same no-save checkpoint with Game setting
(100%) and 120%, keeping renderer, resolve, window bounds and camera still.
Use the [scene-scale checks](DetroitVRStockProfiles.md#scene-scale) and
verify the settings file after exit. For image comparisons use the optional
simulator samples. For timing, disable sampling and compare world-only
intervals after loading. A reduction in isolated pixels isn't by itself
proof of better detail; also check distant edges, contrast, motion and text.
