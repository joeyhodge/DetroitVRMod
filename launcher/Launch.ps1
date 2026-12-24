# Windows x64, Steam build 1222140. All overrides apply only to Detroit.
[CmdletBinding()]
param(
    [ValidateSet('OpenXR','WMR','Simulator')][string]$Mode='OpenXR',
    [ValidateSet('Ask','Native','Synced','AFR')][string]$Stereo='Ask',
    [string]$GameDir=$env:DETROITVR_GAME_DIR,
    [string]$SimulatorManifest=$env:DETROITVR_SIMULATOR_MANIFEST,
    [switch]$CheckOnly
)
$ErrorActionPreference='Stop'
$Mode=@{openxr='OpenXR';wmr='WMR';simulator='Simulator'}[$Mode]
$sim=$Mode -eq 'Simulator'
if (![Environment]::Is64BitProcess) { throw 'Start from 64-bit Windows Explorer.' }
$principal=[Security.Principal.WindowsPrincipal]::new([Security.Principal.WindowsIdentity]::GetCurrent())
if ($principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw 'Run normally, not as administrator.' }

function Find-Detroit {
    if ($GameDir) {
        return (Get-Item -LiteralPath (Join-Path $GameDir 'DetroitBecomeHuman.exe')).FullName
    }
    $roots=@(
        (Get-ItemProperty 'HKCU:\Software\Valve\Steam' -Name SteamPath -ErrorAction SilentlyContinue).SteamPath
        (Get-ItemProperty 'HKLM:\SOFTWARE\WOW6432Node\Valve\Steam' -Name InstallPath -ErrorAction SilentlyContinue).InstallPath
        (Join-Path ${env:ProgramFiles(x86)} 'Steam')
    ) | Where-Object { $_ } | Select-Object -Unique
    foreach ($root in $roots) {
        $vdf=Join-Path $root 'steamapps\libraryfolders.vdf'
        $libraries=@($root)
        if (Test-Path -LiteralPath $vdf -PathType Leaf) {
            foreach ($line in (Get-Content -LiteralPath $vdf -Encoding UTF8)) {
                if ($line -match '^\s*"(?:path|\d+)"\s+"([^"]+)"') {
                    $libraries+=$Matches[1].Replace('\\','\')
                }
            }
        }
        foreach ($library in $libraries) {
            $apps=Join-Path $library 'steamapps'
            $acf=Join-Path $apps 'appmanifest_1222140.acf'
            if (!(Test-Path -LiteralPath $acf -PathType Leaf)) {continue}
            $metadata=Get-Content -LiteralPath $acf -Encoding UTF8 -Raw
            if ($metadata -match '(?im)^\s*"installdir"\s+"([^"\\/]+)"') {
                $file=Join-Path $apps ('common\'+$Matches[1]+'\DetroitBecomeHuman.exe')
                if (Test-Path -LiteralPath $file -PathType Leaf) {return (Get-Item -LiteralPath $file).FullName}
            }
        }
    }
    throw 'Steam game not located. Set DETROITVR_GAME_DIR to the folder containing DetroitBecomeHuman.exe.'
}

function Get-Sha256([string]$Path) {
    $stream=[IO.File]::OpenRead($Path)
    try {
        $algorithm=[Security.Cryptography.SHA256]::Create()
        try { return [BitConverter]::ToString($algorithm.ComputeHash($stream)).Replace('-','') }
        finally { $algorithm.Dispose() }
    } finally { $stream.Dispose() }
}

$exe=Find-Detroit
$expected='ECF52321921387E683904E089082D76B973326FC093AF14E524056715519C1CF'
if ((Get-Sha256 $exe) -ne $expected) {
    throw "Unsupported executable at $exe. Only the verified Steam build is supported. No game started."
}
$bin=Join-Path $PSScriptRoot 'layers'
$profilePath=Join-Path $PSScriptRoot 'detroitvr.toml'
$layer=(Get-Content -Raw -Encoding UTF8 -LiteralPath "$bin\DetroitVRLayer.json" | ConvertFrom-Json).layer
if ($layer.name -cne 'VK_LAYER_DETROIT_VR' -or $layer.library_path -cne './DetroitVRLayer.dll') {
    throw 'Invalid DetroitVR layer manifest. Rebuild from source.'
}
foreach ($file in @($profilePath,"$bin\DetroitVRLayer.dll","$bin\openxr_loader.dll")) {
    if (!(Test-Path -LiteralPath $file -PathType Leaf)) { throw "Missing $file. Build the layer first." }
}
if ((Get-Sha256 $profilePath) -ne '@DETROITVR_PROFILE_SHA256@') {
    throw 'Unexpected base profile. Reconfigure this build to restore it. Use the in-game settings for preferences.'
}
if ($sim) {
    if (!$SimulatorManifest) {throw 'Set DETROITVR_SIMULATOR_MANIFEST to openxr_simulator.json first.'}
    $runtime=(Get-Item -LiteralPath $SimulatorManifest).FullName
    if ((Split-Path -Leaf $runtime) -cne 'openxr_simulator.json') {throw 'Expected the isolated simulator manifest.'}
} else {
    $runtime=Get-ItemPropertyValue 'HKLM:\SOFTWARE\Khronos\OpenXR\1' ActiveRuntime -ErrorAction SilentlyContinue
    if (!$runtime -or !(Test-Path -LiteralPath $runtime -PathType Leaf)) {
        throw 'No active 64-bit PC OpenXR runtime. Select one in your VR software first.'
    }
    if ((Split-Path -Leaf $runtime) -eq 'openxr_simulator.json') {throw 'Use Start-Simulator for a simulator.'}
    if ($Mode -eq 'WMR' -and $runtime -ne "$env:SystemRoot\System32\MixedRealityRuntime.json") {
        throw 'WMR is not active. Use Start-OpenXR for another runtime. Nothing was changed.'
    }
}
$library=(Get-Content -LiteralPath $runtime -Encoding UTF8 -Raw |ConvertFrom-Json).runtime.library_path
if (!$library) {throw 'The OpenXR manifest has no runtime library.'}
if (![IO.Path]::IsPathRooted($library)) {$library=Join-Path (Split-Path -Parent $runtime) $library}
if (!(Test-Path -LiteralPath $library -PathType Leaf)) {throw "Missing runtime: $library"}
Write-Host "Steam: $exe"
Write-Host "OpenXR: $runtime"
if (!$CheckOnly -and $Stereo -eq 'Ask') {
    Write-Host '1  Native (experimental)   Two tiles in one frame'
    Write-Host '2  Synced Sequential       Two render passes on one game update'
    Write-Host '3  AFR                     Eyes on consecutive game updates'
    while ($Stereo -eq 'Ask') {
        $answer=Read-Host 'Choose 1, 2 or 3 and press Enter (Q cancels)'
        if ($null -eq $answer -or ([Console]::IsInputRedirected -and !$answer)) {return}
        switch ($answer.Trim()) {
            '1' {$Stereo='Native'}
            '2' {$Stereo='Synced'}
            '3' {$Stereo='AFR'}
            'Q' {return}
        }
    }
}

function New-DetroitLaunch([string]$render) {
    $run=Join-Path $PSScriptRoot ("runs\{0}-{1}-{2}-{3}" -f $Mode,$render,(Get-Date -Format 'yyyyMMdd-HHmmss-fff'),$PID)
    $start=[Diagnostics.ProcessStartInfo]::new($exe)
    $start.WorkingDirectory=Split-Path -Parent $exe
    $start.UseShellExecute=$false
    $vars=$start.EnvironmentVariables
    foreach ($key in @($vars.Keys)) {
        if ($key -like 'DETROITVR_*' -or $key -like 'SIMXR_*' -or
            $key -in 'XR_RUNTIME_JSON','XR_ENABLE_API_LAYERS','XR_API_LAYER_PATH','VK_ADD_LAYER_PATH','VK_LOADER_LAYERS_ALLOW','VK_DRIVER_FILES','VK_ICD_FILENAMES') {
            $vars.Remove($key)
        }
    }
    $vars['SteamAppId']='1222140'
    $vars['SteamGameId']='1222140'
    $vars['DETROITVR_CONFIG']=$profilePath
    $vars['DETROITVR_LOG_PATH']=Join-Path $run 'detroitvr.log'
    $vars['DETROITVR_PREFERENCES']=Join-Path $PSScriptRoot "Preferences-$Mode.ini"
    $vars['VK_LAYER_PATH']=$bin
    $vars['VK_INSTANCE_LAYERS']=$layer.name
    $vars['VK_LOADER_LAYERS_DISABLE']='~implicit~'
    $vars['VK_LOADER_LAYERS_ENABLE']=$layer.name
    if ($sim) {
        $vars['XR_RUNTIME_JSON']=$runtime
        $vars['SIMXR_DATA_DIR']=Join-Path $run 'OpenXR-Simulator'
        $vars['SIMXR_AUTOMATION_ONLY']='1'
        $vars['DETROITVR_SIMULATOR_STOP']='1'
        $vars['DETROITVR_SIMULATE_WMR_PACING']='1'
        if ($render -eq 'Native') {
            $vars['DETROITVR_SIMULATOR_TARGETS']='atlas'
            $vars['DETROITVR_SIMULATOR_REPEAT']='single'
        } elseif ($render -eq 'Synced') {$vars['DETROITVR_SIMULATOR_REPEAT']='locked'}
    } elseif ($Mode -eq 'WMR') {
        if ($render -eq 'Native') {$vars['DETROITVR_WMR_NATIVE']='1'}
        if ($render -eq 'Synced') {$vars['DETROITVR_WMR_SYNC']='1'}
    } else {
        $vars['DETROITVR_OPENXR_MODE']=$render
    }
    return $start
}

# Canonical case matters to the layer even when PowerShell accepted lowercase.
$renderers=@{Native='native atlas'; Synced='stock sync'; AFR='stock AFR'}
foreach ($render in 'Native','Synced','AFR') {
    if ($Stereo -ne 'Ask' -and $Stereo -ne $render) { continue }
    $start=New-DetroitLaunch $render
    Write-Host "DetroitVR / $Mode / $render"
}
if ($CheckOnly) { Write-Host 'Files and launch setup checked. No headset session or game started.'; return }
$vars=$start.EnvironmentVariables
$log=$vars['DETROITVR_LOG_PATH']
$run=Split-Path -Parent $log
$data=$vars['SIMXR_DATA_DIR']
$native=$Stereo -eq 'Native'
$accepted='OpenXR accepted '+$renderers[$Stereo]+' projection pair='
Write-Host 'Insert: settings. F7: rendering. F8: framing. Ctrl+Alt+R: recenter. Exit Detroit to switch renderers.'
if (!$sim) {Write-Host 'Check the runtime preview before wearing the headset. Stop for flashing or persistent frame warnings.'}

# Called for complete log lines in the launcher. Do not infer lens brightness
# from a successful EndFrame or treat a user pause as a missing eye.
# Check every line even after a one-shot frame warning. A dark transition
# must not hide the subsequent loss of camera or recorder coverage.
function Get-DetroitStockTerminalIssue([string]$Line) {
    if ($Line -match 'Stock AFR recorder stopped:') {
        return 'Vulkan recorder stopped; the panel cannot return to stereo this session'
    }
    if ($Line -match 'Private native camera ownership: .*\bquarantined=1\b|Stock eye: .*quarantined|Stock eye probe: (original visibility drained without an applied-eye receipt|fast visibility drained, but that branch has no late-eye receipt)') {
        return 'camera placement disabled; a working panel is not stereo'
    }
}

function Get-DetroitStockDeliveryIssue([string]$Line) {
    $terminal = Get-DetroitStockTerminalIssue $Line
    if ($terminal) { return $terminal }
    if ($Line -match 'Stock log overflow:') {
        return 'log coverage lost'
    }
    if ($Line -notmatch 'Stock XR interval ms=') { return }
    $bad = @($Line -split ' ' | Where-Object {
        $_ -match '^(empty|discarded|darkSample|lateAfterUpload|deliveryBadClock|deliveryPoseOld|deliveryPoseAhead|deliveryWallExpired)=[1-9]\d*$'
    })
    if ($bad.Count) { return ($bad -join ', ') }
    if ($Line -notmatch ' panels=0\b') { return }

    # An interval can start with good pairs and still end in a long stall.
    if ($Line -match ' longestGapUs=([1-9]\d{6,})\b') {
        return ('fresh stereo gap {0} ms' -f [Math]::Round([double]$Matches[1] / 1000))
    }
    if ($Line -notmatch ' newAfrPairs=0\b') { return }
    if ($Line -match ' recovery=[1-9]\d*\b' -and $Line -match ' selectedR=[1-9]\d*\b' -and
        $Line -match ' (noUploadR|gapIdentity)=[1-9]\d*\b') {
        return 'recovery without a new stereo pair after eye selection'
    }
    if ($Line -match ' recovery=0\b' -and $Line -match ' (deliveryGuard|expired)=[1-9]\d*\b') {
        return 'stereo stalled before delivery'
    }
}

# Supplemental launcher output. Do not consume the one-shot stop warning
# for a short hitch, and do not call a menu request a rendered panel.
function Get-DetroitStockObservations([string]$Line, [hashtable]$State) {
    if ($Line -notmatch 'Stock XR interval ms=') { return }
    if ($Line -match ' menuOpens=(\d+) menuRequested=([01]) menuPairs=(\d+) menuQuadUploads=(\d+)\b') {
        $opened = [long]$Matches[1] -gt 0
        $requested = $Matches[2] -eq '1'
        $pairs = [long]$Matches[3]
        $uploads = [long]$Matches[4]
        if ($opened) { $State.MenuPaint = '' }
        if ($opened -or $requested -or $State.MenuWasOpen) {
            if ($pairs -and $State.MenuPaint -ne 'pair') {
                $State.MenuPaint = 'pair'
                'Quick settings: drawn on a timely stereo pair (XR only).'
            } elseif (!$pairs -and $uploads -and $State.MenuPaint -ne 'panel') {
                $State.MenuPaint = 'panel'
                'Quick settings: uploaded to the XR panel.'
            } elseif ($opened -and $requested -and !$pairs -and !$uploads) {
                'Quick settings: input received, waiting for XR output.'
            }
            if (!$requested) {
                $State.MenuPaint = ''
                'Quick settings: no longer requested.'
            }
        }
        $State.MenuWasOpen = $requested
    }
    if ($Line -notmatch ' panels=0 recovery=0\b') { return }
    if ($Line -match ' rmbPairs=(\d+)\b') {
        $count = [long]$Matches[1]
        if ($count -and !$State.ButtonPairs) {
            'Right-click sampled on both copies of a timely stereo pair. Confirm the blue view visually.'
        }
        $State.ButtonPairs = [long]$State.ButtonPairs + $count
    }
    if ($Line -match ' cutByTranslation=(\d+)\b') {
        $cuts = [int]$Matches[1]
        if ($cuts -ge 3 -and !$State.CutBurst) {
            $State.CutBurst = $true
            "Repeated camera translation resets ($cuts in this interval). Keep the log."
        }
    }
    if ($Line -match ' longestGapUs=(\d+)\b') {
        $gap = [long]$Matches[1]
        if ($gap -gt 100000 -and $gap -lt 1000000 -and !$State.ShortGap) {
            $State.ShortGap = $true
            'Stereo timing: {0} ms without a fresh pair, above the 100 ms target. Check the runtime preview first.' -f [Math]::Round($gap / 1000, 1)
        }
    }
}

if (Get-Process DetroitBecomeHuman -ErrorAction SilentlyContinue) {throw 'Close the existing Detroit session first.'}
if (!(Get-Process steam -ErrorAction SilentlyContinue)) {throw 'Start Steam normally first.'}
if ($sim) { [IO.Directory]::CreateDirectory($data) | Out-Null }
else { [IO.Directory]::CreateDirectory($run) | Out-Null }
Write-Host "Log: $log"
if ($sim) { Write-Host 'To finish: press S in THIS console. Wait for the stopped message, then quit Detroit.' }
$game=[Diagnostics.Process]::Start($start)
try {
    $seen=$false; $pair=$false; $taa=$false; $eyes=0; $paced=$false; $notice=$false; $checked=$false; $warnFrame=$false; $offset=0L; $partial=""; $stopping=$false; $stopped=$false; $warned=$false
    $deliveryState=@{}; $terminalStereoLoss=$false; $litPair=$false; $framing=""; $watch=[Diagnostics.Stopwatch]::StartNew()
    while (!$game.WaitForExit(750)) {
        if ($sim -and !$stopping -and ![Console]::IsInputRedirected -and [Console]::KeyAvailable -and [Console]::ReadKey($true).Key -eq 'S') {
            New-Item -ItemType File -Path "$data\stop-stock-xr.request" | Out-Null
            $stopping=$true
            Write-Host 'Requested simulator stop. Waiting for DetroitVR...'
        }
        if (!$seen -and !$warned -and $watch.Elapsed.TotalSeconds -gt 90) {
            Write-Warning 'No runtime confirmation yet. Do not launch a second copy.'
            $warned=$true
        }
        if ($stopped) {continue}
        # Keep watching after the first scene. Read only appended bytes and don't
        # hold an open handle while waiting for the game.
        try {
            $info=[IO.FileInfo]::new($log)
            if (!$info.Exists -or $info.Length -eq $offset) {continue}
            if ($info.Length -lt $offset) {$deliveryState=@{}; $offset=0L; $partial=''}
            $fs=[IO.File]::Open($log,'Open','Read',([IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete))
            try {
                $fs.Position=$offset
                $reader=[IO.StreamReader]::new($fs,[Text.Encoding]::UTF8,$true,4096,$true)
                try {$text=$partial+$reader.ReadToEnd(); $offset=$fs.Position}
                finally {$reader.Dispose()}
            } finally {$fs.Dispose()}
        } catch [IO.IOException] {continue}
        $parts=$text -split '\r?\n'
        $partial=$parts[-1]
        if ($parts.Count -lt 2) {continue}
        $lines=@($parts[0..($parts.Count-2)])
        foreach ($entry in $lines) {
            if ($entry -match 'OpenXR requires XR_KHR_|OpenXR refused:|OpenXR bridge initialization failed|Native rejected this eye geometry|OpenXR HMD binding:|No compatible OpenXR|Missing or incompatible openxr_loader') {
                Write-Host $entry
            }
            if ($entry -match 'Stock XR interval ms=') {
                if ($native -and !$litPair -and $entry -match ' sameUpdate=[1-9]\d* ' -and
                    $entry -match ' darkSample=0 ' -and $entry -match ' equalRgbSample=0 ') {
                    $litPair=$true
                    Write-Host ($entry.Substring(11,8)+' Both tiles have visible, distinct samples. Check the image before wearing the headset.')
                    # A black opening shot must not consume the next warning.
                    if (!$terminalStereoLoss) { $warnFrame=$false }
                }
                foreach ($observation in (Get-DetroitStockObservations $entry $deliveryState)) {
                    Write-Host ($entry.Substring(11,8)+' '+$observation)
                }
            }
            if ($entry -match '(Next Full lens pair: subtitleLift=-?\d+ hudScalePct=\d+)') {
                Write-Host ($entry.Substring(11,8)+' '+$Matches[1])
            } elseif ($entry -match 'Stock eye: (?:busy late entry cancelled .*lateLocked=1\b|locked main return cancelled after idle append and outer returns\.)') {
                Write-Host ($entry.Substring(11,8)+' Camera worker was locked. Discarded that placement after two idle returns.')
            }
            if (!$terminalStereoLoss) {
                $why = Get-DetroitStockTerminalIssue $entry
                if ($why) {
                    $terminalStereoLoss = $true
                    $warnFrame = $true
                    Write-Warning ($entry.Substring(11,8)+' Stereo stopped: '+$why+'. Close Detroit and keep the log.')
                }
            }
            if ($entry -match 'Stock (dialogue|wide|full-field) framing requested|OpenXR recenter requested by ') {
                Write-Host ($entry.Substring(11,8)+' '+$entry.Substring(27))
            } elseif ($entry -match ($accepted+'\d+ .* framing=(fitted|wide|raw) resumed=(\d)')) {
                if ($framing -ne $Matches[1] -or $Matches[2] -eq '1') {
                    $framing=$Matches[1]
                    Write-Host ($entry.Substring(11,8)+" Stereo accepted: $framing")
                    if ($framing -eq "raw") {
                        if ($entry -match ' lensFovMatch=1\b') {
                            Write-Host 'Full lens: both submitted FOVs match the headset.'
                        } else {
                            Write-Warning 'Could not confirm the headset angles for both eyes. Keep this log.'
                        }
                    } else {
                        Write-Host 'Reading view: F8 cycles back to Full lens.'
                    }
                }
            }
        }
        if (!$warnFrame) {
            foreach ($entry in $lines) {
                $why=Get-DetroitStockDeliveryIssue $entry
                if (!$why) {continue}
                $warnFrame=$true
                Write-Warning ("$Mode delivery warning at "+$entry.Substring(11,8)+": $why. Stop the test, leave the headset off, and keep the log.")
                break
            }
        }
        if (!$seen -and (($lines -join [Environment]::NewLine) -match 'OpenXR runtime selected: ([^\r\n]+)')) {
            $actual=$Matches[1];$seen=$true
            Write-Host "Runtime reported: $actual"
            if (($sim -and $actual -notmatch 'Simulator') -or ($Mode -eq 'WMR' -and $actual.Trim() -ne 'Windows Mixed Reality Runtime') -or (!$sim -and $actual -match 'Simulator')) {Write-Warning 'Unexpected runtime. Quit Detroit.'}
        }
        if (!$pair -and ($lines -match $accepted)) {
            $pair=$true;Write-Host 'First stereo pair accepted. This does not confirm visual stability.'
        }
        if (!$paced -and ($lines -match 'Stock XR delivery pacing: reserve camera first')) {
            $paced=$true; Write-Host 'Complete-pair pacing active.'
        }
        if (!$taa) {
            if ($lines -match 'Stock AFR TAA submitted window=\d+ eye=0 current=[1-9]\d* native=0\b') {$eyes=$eyes -bor 1}
            if ($lines -match 'Stock AFR TAA submitted window=\d+ eye=1 current=[1-9]\d* native=0\b') {$eyes=$eyes -bor 2}
            if (!$native -and $eyes -eq 3) {$taa=$true;Write-Host 'Current-color dispatch confirmed for both eyes.'}
            if ($native -and $eyes -eq 1) {$taa=$true;Write-Host 'Current-color dispatch confirmed for the packed image.'}
        }
        if ($pair -and !$checked) {
            $world=@($lines -match 'Stock XR interval .* newAfrPairs=[1-9]\d*\b')
            if ($sim -and !$warnFrame -and ($world -match ' (empty|discarded|darkSample|lateAfterUpload)=[1-9]\d*\b')) {
                $warnFrame=$true;Write-Warning 'World frame issue recorded. Stop the test and check the log before wearing the headset.'
            }
            if ($world.Length) {
                $checked=$true
                if (!$paced -or !($world -match ' deliveryBegins=[1-9]\d*\b')) {
                    Write-Warning 'Paced stereo handoff not confirmed. Stop and check the log.'
                } else {Write-Host 'Paced world frames logged. This cannot detect a flash inside the headset.'}
            }
        }
        if (!$taa -and !$notice -and ($lines -match 'Stock AFR TAA submitted window=(4|600) .* current=0 ')) {
            $notice=$true;Write-Warning 'No current-color dispatch confirmed yet. Do not assume the comparison is active.'
        }
        if ($stopping -and ($lines -match 'Isolated simulator stopped')) {
            $stopped=$true;Write-Host 'Simulator stopped. Quit Detroit normally.'
        }
    }
    if (!$seen) { throw "Detroit exited before a runtime was confirmed. Check $log" }
} finally { $game.Dispose() }
