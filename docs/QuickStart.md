<h1>DetroitVR quick start</h1>

<p><strong>Recommended: Steam + a standard gamepad.</strong> Keyboard and mouse also work. The Epic Games edition and OpenXR motion controllers are experimental. This mod runs on a Windows x64 PC, not directly on a standalone headset.</p>

<h2>1. Play flat first</h2>

<ol>
<li>Start <strong>Detroit: Become Human</strong> from Steam or Epic without DetroitVR. Wait for shader compilation to finish and the main menu to appear. This can take several minutes.</li>
<li>In Detroit's video settings, turn <strong>HDR off</strong>. For a first test, try a 1920 &times; 1080 window at 100% resolution scaling.</li>
<li>Quit Detroit through its menu. Leave the store client open and signed in. Remove any old capture or simulator commands you added to the game's launch options.</li>
<li>Extract the <strong>compiled DetroitVR ZIP</strong> to a new writable folder. Keep both launcher executables, the base profile and <code>layers</code> folder together. Don't copy anything into the game folder. GitHub's source ZIP does not contain the launcher.</li>
</ol>

<h2>2. Connect your headset</h2>

<p>Start your PC VR software and connect the headset. Open <strong>DetroitVRLauncher.exe</strong>. Choose <strong>Steam / Automatic</strong> or <strong>Epic Games / Automatic</strong>. If the game isn't found, use <strong>Browse...</strong> to select the original <code>DetroitBecomeHuman.exe</code>.</p>

<p><img src="screenshots/desktop-launcher.png" alt="Launch page with Steam, System OpenXR and Synced selected. Detect headset is beside the runtime. Launch VR is at bottom right."></p>

<p>The store and headset are separate choices. Pick the runtime that drives your headset:</p>

<ul>
<li><strong>System OpenXR:</strong> use the active PC OpenXR runtime. Select <strong>Detect headset</strong>.</li>
<li><strong>SteamVR / OpenXR:</strong> use this if the headset is connected through SteamVR, including Steam Link. Wait for SteamVR to show it as ready, then select <strong>Detect headset</strong>.</li>
<li><strong>Windows Mixed Reality:</strong> on a working WMR setup with OpenXR-Vk-D3D12, start Mixed Reality Portal first. Select <strong>Check files</strong>. This checks the installation, not tracking.</li>
</ul>

<h2>3. Launch in stereo</h2>

<p>Start with <strong>Synced</strong>, <strong>Auto</strong> transfer, <strong>Balanced</strong> resolve and <strong>100% XR scale</strong>. For Epic with WMR, try <strong>Native</strong> with <strong>Desktop</strong> output instead. Leave multiview off.</p>

<p>Click <strong>Launch VR</strong>. Keep Detroit in focus and the launcher console open until the game exits. When you're finished, quit through Detroit's menu.</p>

<p>Menus and videos appear on a flat panel by design. Once you reach playable 3D, turn your head gently. The world should stay in place. If the view flashes or feels uncomfortable, take off the headset and stop the test.</p>

<p><img src="screenshots/the-hostage-native.jpg" alt="The Hostage in the simulator, with the elevator and movement prompt visible in both eye images."></p>

<p><em>The simulator shows the two views side by side. In the headset each eye sees one.</em></p>

<p>Quit Detroit before switching modes. <strong>Native</strong> fits both eyes into one frame at half the source width each. <strong>AFR</strong> alternates eyes. <strong>Mono</strong> tracks your head without stereo depth.</p>

<h2>4. Fit the view</h2>

<p>Pause somewhere safe first. The settings appear in the headset, not on the desktop mirror.</p>

<ul>
<li><strong>Settings:</strong> tap both stick buttons together (L3 + R3) or press <kbd>Insert</kbd>. Use the D-pad or arrow keys to adjust, A or Enter to select, B or Backspace to close.</li>
<li><strong>Recenter:</strong> face forward and hold L3 + R3 for 0.8 seconds, or press <kbd>Ctrl+Alt+R</kbd>.</li>
<li><strong>Text and framing:</strong> raise subtitles or resize the HUD in Quick settings. <kbd>F6</kbd> enlarges supported dialogue prompts. <kbd>F8</kbd> cycles Full lens, Fitted and Wide.</li>
<li><strong>Reading:</strong> open a magazine in Detroit, press <kbd>F4</kbd> and use <kbd>+</kbd> or <kbd>-</kbd> for zoom. Use Documents in settings for placement. Press <kbd>F4</kbd> again before you walk away.</li>
<li><strong>Comfort:</strong> <kbd>F3</kbd> toggles a stationary cinema screen. For less camera movement without switching to a screen, try Automatic shot comfort in Advanced. From the Quick settings title, go left once to Advanced or twice to Documents.</li>
</ul>

<p><img src="screenshots/quick-settings.png" width="640" alt="Quick settings with recenter, 3D framing, subtitle lift, HUD size and panel adjustments."></p>

<h2>Optional: motion controllers (experimental)</h2>

<p>Keep your gamepad nearby. Wake both controllers. Before each launch, open <strong>Graphics</strong> and check <strong>OpenXR controllers for settings</strong>. This enables only the mod's menu. To play, also check <strong>Also control Detroit (experimental)</strong> when it appears.</p>

<p><img src="screenshots/desktop-graphics.png" alt="Graphics page. The unchecked OpenXR controllers for settings option is directly below Scene scale."></p>

<p><strong>Already on but not tracking?</strong> Pause, release the controls, wake both controllers and refocus Detroit. Give automatic recovery a few seconds. Check <strong>Hands</strong> in the headset settings for a missing side or inactive poses. If PC VR tracking has not returned, turn both controllers off and back on once with Detroit still open. Refocus the game and click the right stick to test. Keep a gamepad available.</p>

<ul>
<li><strong>Settings:</strong> click the right stick to open or close. Click the left stick to recenter.</li>
<li><strong>Advanced:</strong> try step turning, controller-relative walking, or the aim guide. The guide indicates controller direction, not a confirmed in-game target.</li>
<li><strong>Detroit menus:</strong> close settings. Move either stick or hold right grip to aim. Right trigger selects or drags; left trigger goes back.</li>
<li><strong>Gameplay:</strong> both controllers must track. Left stick walks, right stick looks. Hold right trigger, move your hand along the prompt, then release. Right grip investigates. X/Y/B/A send 1/2/3/4 on supported controllers. These simulate keyboard and mouse input, not virtual hands.</li>
</ul>

<h2>If something goes wrong</h2>

<p>Start <strong>DetroitVRLauncher.exe</strong> normally, not as administrator. Keep <code>DetroitVRSession.exe</code> beside it. No PowerShell or policy changes are needed. If an older shortcut asks about a script, open the launcher from the newly extracted folder instead. Use only a verified package.</p>

<p>For a black headset, check Detroit's HDR setting and try <strong>Game filters</strong> under Graphics &gt; Distance detail. For help, include the chapter, headset, runtime, renderer and latest <code>runs\...\detroitvr.log</code> from the launcher folder. See <a href="DetroitVRStockProfiles.md">Controls and settings</a> for more options.</p>
