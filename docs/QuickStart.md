<h1>DetroitVR quick start</h1>

<p><strong>First time? Use Steam and a gamepad.</strong> Run Detroit once without VR, then start <code>DetroitVRLauncher.exe</code> as a normal user. No PowerShell, administrator access, execution-policy change or build tools required.</p>

<p class="jump"><a href="#setup">First run</a> <a href="#launch">Launcher</a> <a href="#gamepad">Gamepad</a> <a href="#motion">Motion controllers</a> <a href="#shortcuts">VR shortcuts</a> <a href="#help">Troubleshooting</a></p>

<p>You need a Windows x64 PC, a supported PC copy of <em>Detroit: Become Human</em> and a headset connected to PC OpenXR. This is not a standalone headset app. Epic Games and motion controllers are experimental.</p>

<h2><a name="setup"></a>1. Prepare Detroit once</h2>

<ol>
<li><strong>Play flat first.</strong> Open Detroit normally from Steam or Epic. Let shader compilation finish, even if it takes several minutes. Wait for the main menu.</li>
<li><strong>Turn off HDR in Detroit.</strong> Start with a 1920 &times; 1080 window and 100% resolution scaling. Quit through the game menu. Leave the store client open and signed in.</li>
<li><strong>Extract the compiled DetroitVR ZIP</strong> to a new writable folder outside the game directory. Keep <code>DetroitVRLauncher.exe</code>, <code>DetroitVRSession.exe</code>, <code>detroitvr.toml</code> and <code>layers</code> together. If you see another ZIP and a checksum, extract that inner ZIP too. GitHub's source ZIP does not include the launcher.</li>
</ol>

<p class="note"><strong>Updating?</strong> Keep the previous folder as a fallback. Remove any old capture or simulator commands you added to Detroit's launch options. Use the EXE in the new folder, not an old shortcut. The launcher starts the session helper for you.</p>

<h2><a name="launch"></a>2. Choose your headset and launch</h2>

<p>Connect the headset and start your PC VR software. Open <strong>DetroitVRLauncher.exe</strong>. Under <strong>Game installation</strong> select <strong>Steam / Automatic</strong> or <strong>Epic Games / Automatic</strong>. If detection fails, use <strong>Browse...</strong> to select the original <code>DetroitBecomeHuman.exe</code>.</p>

<p><img src="screenshots/desktop-launcher.png" alt="Launch page: game installation and Browse at top, headset detection beside the runtime, Synced selected and Launch VR at bottom right."></p>

<p><strong>The store and the headset are separate choices.</strong> Choose the software connecting your headset to the PC, not the store where you bought Detroit.</p>

<table>
<thead><tr><th scope="col">Your connection</th><th scope="col">OpenXR runtime</th><th scope="col">Before launch</th></tr></thead>
<tbody>
<tr><td>Active PC runtime, e.g. Meta Quest Link</td><td>System OpenXR</td><td>Connect to PC VR, then click <strong>Detect headset</strong>.</td></tr>
<tr><td>SteamVR, including Steam Link</td><td>SteamVR / OpenXR</td><td>Wait for SteamVR to show the headset ready, then <strong>Detect headset</strong>.</td></tr>
<tr><td>Original WMR / Reverb G2</td><td>Windows Mixed Reality</td><td>Start Mixed Reality Portal on your working OpenXR-Vk-D3D12 setup. <strong>Check files</strong> verifies files, not tracking.</td></tr>
</tbody>
</table>

<ol>
<li><strong>Start with Synced.</strong> Leave Eye transfer on Auto, Color resolve on Balanced, Distance detail on Game filters and XR target scale at 100%. For Epic with WMR, start with Native and Desktop output. Leave multiview off.</li>
<li><strong>Choose your controls before clicking Launch VR.</strong> For a gamepad or keyboard, leave both OpenXR controller boxes off. For tracked controllers, <a href="#motion">enable both switches in Graphics</a> first.</li>
<li>Click <strong>Launch VR</strong>. The launcher minimizes. Leave the session console open and bring Detroit to the foreground. At the end, quit through Detroit's menu and let the session finish.</li>
</ol>

<p class="note"><strong>What should I see?</strong> Menus and videos appear on a panel. In a playable 3D scene, turn your head gently: the world should stay in place. If the image flashes or feels uncomfortable, remove the headset and stop the test.</p>

<p><img src="screenshots/the-hostage-native.jpg" alt="The Hostage in the simulator: the elevator, character and movement prompt are present in both eye views."></p>

<p class="caption">The simulator shows the eyes side by side. In the headset you see one view per eye.</p>

<details>
<summary><strong>Which renderer should I try next?</strong></summary>
<ul>
<li><strong>Synced:</strong> renders both eyes from the same game update. Recommended first test.</li>
<li><strong>Native:</strong> renders two views in one frame, each using half the source width. For more detail try Ultra with 100% in-game scaling. Increase one setting at a time.</li>
<li><strong>AFR:</strong> alternates eyes between updates. Moving objects can look different between eyes.</li>
<li><strong>Mono:</strong> a centered, head-tracked view without binocular depth.</li>
</ul>
<p><strong>Optional Native 2.4 test:</strong> After regular Native works, choose Native and open Graphics. Start with Desktop or Ultra, Game scene scale, 100% in-game scaling, Auto transfer and Balanced resolve. Check <strong>Native 2.4 / Vulkan multiview (test)</strong> last. It applies to one launch on any PC OpenXR route. Check the Rendering page (F7) or Diagnostics for actual use. Leave it off on the next launch to compare.</p>
<p>Try FidelityFX or a higher output separately. All Native outputs except 4K can request multiview. A <strong>VRAM pause</strong> keeps regular Native stereo while the game uses more GPU memory. Multiview can return automatically; look for a new GPU confirmation in Diagnostics. If motion becomes less smooth, use a lower output and leave the checkbox off next launch.</p>
<p>Quit Detroit before switching renderers. The GUI starts <code>DetroitVRSession.exe</code> directly. Keep both executables. The optional <code>Start-*.cmd</code> shortcuts do not use your graphical launcher selections.</p>
</details>

<h2><a name="gamepad"></a>Gamepad and keyboard</h2>

<p><strong>Play with the game's normal controls.</strong> Move with the left stick. Use the right stick to look or follow an interaction arrow. For dialogue, press the face button shown beside the choice. If a prompt shows a bumper or trigger, follow the on-screen hold or tap cue. DetroitVR adds the shortcuts below without remapping the game's controls.</p>

<p>Pause first. The DetroitVR settings appear <strong>in the headset</strong>, not on the spectator screen. They do not pause Detroit or block gamepad input to the game.</p>

<table>
<thead><tr><th scope="col">DetroitVR action</th><th scope="col">Gamepad (XInput)</th><th scope="col">Keyboard</th></tr></thead>
<tbody>
<tr><td>Open / close VR settings</td><td>Tap <kbd>L3</kbd> + <kbd>R3</kbd> together</td><td><kbd>Insert</kbd></td></tr>
<tr><td>Recenter looking forward</td><td>Hold <kbd>L3</kbd> + <kbd>R3</kbd> for 0.8 s</td><td><kbd>Ctrl</kbd> + <kbd>Alt</kbd> + <kbd>R</kbd></td></tr>
<tr><td>Move between rows</td><td>D-pad up / down</td><td>Up / down</td></tr>
<tr><td>Adjust value</td><td>D-pad left / right</td><td>Left / right</td></tr>
<tr><td>Change page</td><td>Left / right on the top row</td><td>Same, or <kbd>F10</kbd> for next</td></tr>
<tr><td>Select or reset a value</td><td><kbd>A</kbd></td><td><kbd>Enter</kbd></td></tr>
<tr><td>Close settings</td><td><kbd>B</kbd></td><td><kbd>Backspace</kbd></td></tr>
</tbody>
</table>

<p class="note"><strong>L3 and R3 mean click the sticks down, not tilt them.</strong> Start with both released, click within 150 ms of each other without pressing other buttons or triggers, then release both. If the pad works in Detroit but not in VR settings, try <kbd>Insert</kbd>.</p>

<p>On the launcher's <strong>Profiles</strong> page, change <strong>Tap</strong> or <strong>Hold</strong> to Framing, Dialogue size or Document viewer if you prefer. This replaces that shortcut. Keep <kbd>Insert</kbd> and <kbd>Ctrl</kbd> + <kbd>Alt</kbd> + <kbd>R</kbd> in mind as backups.</p>

<p><img src="screenshots/quick-settings.png" width="640" alt="Quick settings showing recenter, full lens framing, subtitle lift, HUD size and 2D panel controls."></p>

<p class="caption">To raise subtitles, change Full lens: subtitle lift. To resize a menu panel, change 2D panel width or distance, not 3D framing.</p>

<h2><a name="motion"></a>Motion controllers <small>(experimental)</small></h2>

<p><strong>Before every launch:</strong> wake both controllers, release the sticks and triggers, then open <strong>Graphics</strong> in the launcher. Keep a regular gamepad nearby for pause and recovery.</p>

<ol>
<li>Check <strong>OpenXR controllers for settings</strong>. This enables the VR settings panel and recentering only.</li>
<li>Check <strong>Also control Detroit (experimental)</strong> when it appears below the first box. This enables Detroit's menus and gameplay.</li>
<li>Click <strong>Launch VR</strong>. Keep Detroit focused and use the game's default keyboard and mouse bindings. Both switches reset after launch, even if you saved your profile.</li>
</ol>

<p><img src="screenshots/desktop-graphics.png" alt="Graphics page with both OpenXR controllers for settings and Also control Detroit (experimental) checked under Scene scale."></p>

<p class="note"><strong>Quick test:</strong> click the right stick to open VR settings. Click it again to close. In Detroit's main menu, move either stick. If only settings work, check the second box before your next launch.</p>

<h3>Two menus, different controls</h3>

<table>
<thead><tr><th scope="col">Where you are</th><th scope="col">Default motion controls</th></tr></thead>
<tbody>
<tr><td><strong>DetroitVR settings</strong></td><td>Click the right stick to open or close. Aim at a row and pull the right trigger at the left end, center or right end to decrease, select or increase. Use the right stick if the dot is unavailable. Left trigger goes back. Click the left stick to recenter.</td></tr>
<tr><td><strong>Detroit's main menu, Chapters or pause</strong></td><td>Close VR settings. Move either stick to steer the dot, or hold the right grip to point. Right trigger clicks or drags. Left trigger goes back. Move the stick again if the dot times out.</td></tr>
</tbody>
</table>

<h3>During gameplay</h3>

<p>Expect keyboard prompts: the controllers send keyboard and mouse input. They do not add virtual hands. Both controllers must be tracked.</p>

<table>
<thead><tr><th scope="col">Motion input</th><th scope="col">Default action</th></tr></thead>
<tbody>
<tr><td>Left stick</td><td>Walk in eight directions (WASD).</td></tr>
<tr><td>Right stick</td><td>Move the camera.</td></tr>
<tr><td>Left trigger</td><td>Switch camera where available (Ctrl).</td></tr>
<tr><td>Right trigger</td><td>Use or drag. Hold, move your hand along the prompt, then release.</td></tr>
<tr><td>Left grip</td><td>Send Shift for the current game action.</td></tr>
<tr><td>Right grip</td><td>Hold to investigate. Rotate your wrist relative to its starting direction. Pull the right trigger to interact.</td></tr>
<tr><td>X / Y / B / A</td><td>Dialogue choices 1 / 2 / 3 / 4, respectively. Remap under <strong>Choices</strong>.</td></tr>
</tbody>
</table>

<p><strong>Try a pickup:</strong> approach the photo in The Hostage until the Take prompt appears. Keep the look stick centered. Hold the right trigger, move your hand upward for an up arrow, then release. Move the hand itself for a drag; rotate the wrist for investigation.</p>

<p><strong>No X/Y buttons?</strong> In <strong>Bindings</strong>, assign <strong>Choices</strong> to a grip or trigger you can spare. Hold it with the look stick centered, then tilt left / up / right / down for 1 / 2 / 3 / 4. Return to center before the next choice. This replaces that control's previous action.</p>

<details>
<summary><strong>Quest, HP, WMR, Index and Steam Frame button layouts</strong></summary>
<ul>
<li><strong>Quest Touch and HP mixed reality profile:</strong> left X/Y, right A/B. On WMR profiles without face buttons use the Choices modifier above.</li>
<li><strong>Valve Index:</strong> left A/B act as X/Y. Right A/B remain A/B.</li>
<li><strong>Steam Frame:</strong> all four face buttons are on the right. With the Frame profile, left D-pad left / right / up / down send Q / E / F / Space; left View sends Tab.</li>
</ul>
<p>These are suggested OpenXR bindings. Your runtime may use a compatibility layout. For a Q + S prompt, assign Q to a grip and hold it while pulling the default walking stick back.</p>
</details>

<h3>Tune the controls in the headset</h3>

<p>Open settings with a right stick click. On the first row, move left from Quick settings to reach <strong>Advanced</strong>. Keep moving left through Documents, Choices, Bindings and Hands.</p>

<ul>
<li><strong>Hands:</strong> change Menu ray, walking hand, deadzone, look speed, vertical inversion and vibration.</li>
<li><strong>Bindings:</strong> change triggers and grips. Lower <strong>Inspect ray gain</strong> if pointing feels too sensitive. Raise <strong>Hand drag gain</strong> if gestures fall short.</li>
<li><strong>Advanced:</strong> choose smooth or stepped turning, game- or controller-relative walking, and <strong>Aim guide</strong>. It starts hidden. Choose <strong>Inspect</strong> for investigation only or <strong>Tracked</strong> to show the markers during gameplay. The guide shows direction, not a confirmed hit.</li>
</ul>

<p><img src="screenshots/motion-bindings.png" width="640" alt="Bindings example showing camera and drag triggers, Shift and Inspect grips, and separate hand drag and inspect ray gains."></p>

<p class="caption">The status line under the controls reports tracking. If it stays on Waiting, see <a href="#help">controller recovery</a>.</p>

<h2><a name="shortcuts"></a>Reading, comfort and shortcuts</h2>

<p>From the top row of Quick settings, go left once for <strong>Advanced</strong> or twice for <strong>Documents</strong>. These settings are separate from the game's Options menu.</p>

<table>
<thead><tr><th scope="col">Key</th><th scope="col">What it does</th></tr></thead>
<tbody>
<tr><td><kbd>F3</kbd></td><td>Toggle a stationary cinema screen. Press again to return to immersive VR.</td></tr>
<tr><td><kbd>F4</kbd></td><td>After opening a magazine or document in Detroit, magnify the same view for both eyes. Close settings and use <kbd>+</kbd> / <kbd>-</kbd> to zoom. Use Detroit's normal page controls. Press F4 again before walking.</td></tr>
<tr><td><kbd>F5</kbd></td><td>Toggle cinematic leveling. For automatic leveling during rapid shot changes, select Advanced &gt; Shot comfort &gt; Automatic instead.</td></tr>
<tr><td><kbd>F6</kbd></td><td>Toggle larger supported dialogue prompts.</td></tr>
<tr><td><kbd>F7</kbd></td><td>Open Rendering. Press <kbd>F10</kbd> for Headset.</td></tr>
<tr><td><kbd>F8</kbd></td><td>Cycle Full lens, Fitted and Wide. Choose Full lens if the scene looks letterboxed.</td></tr>
<tr><td><kbd>F9</kbd></td><td>Toggle the performance strip.</td></tr>
</tbody>
</table>

<p><img src="screenshots/advanced-settings.png" width="640" alt="Advanced example: automatic shot comfort, stereo screen off, temporal detail, reflection balance, stick turn, walking reference and tracked aim guide."></p>

<p class="caption">Example settings, not defaults. Start with smooth turning and change one setting at a time.</p>

<h2><a name="help"></a>Troubleshooting</h2>

<p><strong>Already on but not tracking?</strong> Pause with the gamepad, release all controls, wake both controllers and bring Detroit to the foreground. Check <strong>Hands</strong> and give tracking a few seconds. If needed, switch both controllers off and on once <em>while Detroit stays open</em>. When PC VR tracking returns, refocus Detroit and click the right stick.</p>

<ul>
<li><strong>Settings work, but I cannot walk.</strong> Both controllers must track. Release all inputs, close VR settings and focus Detroit. If you enabled only the first checkbox, exit Detroit and relaunch with both checked.</li>
<li><strong>PowerShell or script-signing error.</strong> Check for an old launcher or shortcut. Extract the current compiled ZIP into a fresh folder and run <code>DetroitVRLauncher.exe</code> there. Do not change Windows execution policy.</li>
<li><strong>Game not found.</strong> Start the correct store client, sign in, select the original game EXE with Browse and use <strong>Check files only</strong>. An unsupported game build needs a compatible mod release.</li>
<li><strong>Desktop works but headset stays black.</strong> Stop the session. Confirm the correct runtime. Turn off HDR in Detroit or check <strong>Graphics &gt; Use SDR for this launch</strong>. Retry with <strong>Game filters</strong>, Auto transfer, Balanced resolve and multiview off.</li>
<li><strong>Need help?</strong> Open <strong>Diagnostics</strong> and report the chapter, headset, runtime, renderer, control type and what each eye showed. The session log is <code>runs\...\detroitvr.log</code> under the launcher folder. Review it for personal paths before sharing.</li>
</ul>

<p><a href="#setup">Back to first run</a> &middot; <a href="DetroitVRStockProfiles.md">Full controls and settings</a></p>
