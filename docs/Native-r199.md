# r199: native Windows launcher

## For players

Extract the compiled ZIP into a **new writable folder** and open
`DetroitVRLauncher.exe` normally. Keep `DetroitVRSession.exe` beside it,
along with `detroitvr.toml` and the complete `layers` folder. No administrator
prompt, PowerShell installation, policy change or script unblocking step
is part of the launch flow. If you see an error mentioning `Launch.ps1`,
check the target of your old shortcut and open the new launcher directly.

1. Play Detroit flat once through the correct store. Let shaders finish.
   Turn game HDR off, exit Detroit, and keep the store client signed in.
2. In the launcher, choose Steam or Epic and the runtime. **Check files**
   verifies the installation and manifests, not the headset. **Detect
   headset** queries the device for System OpenXR or SteamVR. Neither
   action starts the game.
3. Launch from the GUI. Keep the session console open until Detroit exits.
   If you opted into temporary SDR or scene scaling, the console restores
   those fields after exit. Other in-game edits are preserved.
4. If the PC or the session helper stops unexpectedly, exit Detroit first.
   Compare the game's `GraphicOptions.JSON` with the matching run's
   `GraphicOptions.before.json` before restoring any fields by hand.
   A backup is only created if there are temporary changes.
5. For rollback, close Detroit and the launcher, then reopen the **r198
   folder**. Do not mix its scripts, binaries or profile with r199. Import
   preferences separately if needed.

The optional Start shortcuts call the same native program. A terminal is
not required. For a read-only check from a terminal in the extracted folder:

```bat
DetroitVRSession.exe --version
DetroitVRSession.exe -FindGames
DetroitVRSession.exe -Store Steam -Mode WMR -Stereo Native -CheckOnly
DetroitVRSession.exe -Store Epic -CheckOnly -InventoryOnly
```

Use `--help` for the switches. Without a check switch the console can
**launch the game**. The [controls guide](DetroitVRStockProfiles.md) covers
renderer restrictions and the isolated simulator stop request.

## What changed

The desktop application starts a separate C++ session owner with an absolute
path and Unicode arguments. A separate process keeps the console, log reader
and rollback alive if the GUI exits. Only the child gets the selected
renderer, Vulkan layer, runtime overrides and session paths. The helper checks
the store identity against the same executable hashes as the renderer. It
does not change the registered OpenXR runtime or Windows security policy.

The packaged runtime contains no PowerShell scripts. Build, CI and packaging
tests still use developer tools, including PowerShell. The native tests use
an inert executable in a temporary folder, not a store client or the game.
They cover the argument and environment contracts, headsets with different
profile IDs, Steam library discovery, Epic installations and update records,
temporary graphics rollback and interrupted starts. The package test also
runs the optional shortcuts against an inert fixture.

## Optional release signing

This version does not require an Authenticode certificate. Unsigned builds
can still be warned about or blocked by Windows or organizational policy.
Signing helps identify a publisher; it does not guarantee no warnings.
[Microsoft: SmartScreen reputation](https://learn.microsoft.com/en-us/windows/apps/package-and-deploy/smartscreen-reputation)

For private playtests, distribute the ZIP and share its SHA-256 over a
trusted channel. A checksum alone does not prove who published it. Do not
ask players to install a personal root certificate or change security policy.

Before using a public-trust signing service, check its identity rules.
Microsoft's individual option uses a verified name and displays location
(city, state/province and country/region). Review the certificate subject
preview before publishing; leave optional address fields off. An eligible
organization can use its verified business identity instead. A repository
nickname is not a substitute for a verified publisher.
[Microsoft: Artifact Signing setup](https://learn.microsoft.com/en-us/azure/artifact-signing/quickstart)

If enabling signing later, restrict it to reviewed release builds. Use a
separate protected signing identity, not a private key in the repository.
After building and testing, sign and timestamp the launcher, session helper,
headset probe, layer and locally built loader. Verify each signature, then
assemble the ZIP and compute its final digest. Never sign arbitrary pull
request outputs. [Microsoft: SignTool](https://learn.microsoft.com/en-us/windows/win32/seccrypto/using-signtool-to-sign-a-file)

Build from a neutral path for distribution. C++ diagnostic strings can
contain source file paths even in a Release DLL without debug symbols.
Review package contents and redact personal paths in any logs before sharing.
