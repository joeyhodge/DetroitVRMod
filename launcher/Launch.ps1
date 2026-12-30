# Windows x64. Steam 1222140 and the verified Epic retail build.
[CmdletBinding()]
param(
    [ValidateSet('OpenXR','SteamVR','WMR','Simulator')][string]$Mode='OpenXR',
    [ValidateSet('Ask','Native','Synced','AFR','Mono')][string]$Stereo='Ask',
    [ValidateSet('Quad','Projection')][string]$MonoUI='Quad',
    [ValidateSet('Auto','Host')][string]$Transfer='Auto',
    [ValidateSet('Balanced','Spatial','Temporal','Off','Adaptive','Clarity','Reproject','Edge','Reconstruct','FidelityFX')][string]$Resolve='Balanced',
    [switch]$SimulatorG2,
    [ValidateSet('Game','AF8','AF16','Fine','FinePlus')][string]$Textures='Game',
    [ValidateSet('Auto','45','60','72','80','90','120')][string]$BudgetHz='Auto',
    [ValidateSet('Auto','Quality','Performance')][string]$PerformanceProfile='Auto',
    [switch]$FullHud,
    [ValidateSet('Game','110','120','125','150')][string]$SceneScale='Game',
    [switch]$TemporarySdr,
    [ValidateSet('Desktop','1296','1440','1620','1800','2160','1512','1728')][string]$NativeOutput='Desktop',
    [ValidatePattern('^[A-F0-9]{16}$')][string]$ExpectedProfile,
    [string]$GameDir=$env:DETROITVR_GAME_DIR,
    [string]$SimulatorManifest=$env:DETROITVR_SIMULATOR_MANIFEST,
    [ValidateRange(0,7200)][int]$SimulatorSeconds=0,
    [switch]$SampleAtlas,
    [ValidateSet('Off','Audit','On')][string]$Multiview='Off',
    [switch]$CheckOnly,
    [switch]$ProbeOnly,
    [switch]$IdentifyOnly,
    [switch]$FindGames,
    [switch]$StartClient,
    [switch]$MotionMenu,
    [switch]$MotionPlay,
    [switch]$InventoryOnly,
    [switch]$FlatOnly,
    [ValidateSet('Steam','Epic')][string]$Store='Steam'
)
$ErrorActionPreference='Stop'
$Mode=@{openxr='OpenXR';steamvr='SteamVR';wmr='WMR';simulator='Simulator'}[$Mode]
$sim=$Mode -eq 'Simulator'
if ($SimulatorG2 -and (!$sim -or $FlatOnly)) {throw 'SimulatorG2 needs the isolated simulator.'}
if ($Resolve -in 'Edge','Reconstruct','FidelityFX' -and $Stereo -ne 'Native') {throw 'Edge, Reconstruct and FidelityFX require Native.'}
if ($FullHud -and $Resolve -notin 'Reconstruct','FidelityFX') {throw 'FullHud requires Native Reconstruct or FidelityFX.'}
if ($PerformanceProfile -ne 'Auto' -and $Resolve -notin 'Adaptive','Reproject','Reconstruct','FidelityFX') {throw 'Select an adaptive resolve for performance profiles.'}
if ($SimulatorSeconds -and (!$sim -or $FlatOnly -or $SimulatorSeconds -lt 60)) {
    throw 'SimulatorSeconds requires a simulator session and at least 60 seconds.'
}
function Test-DetroitMultiview {
    param([string]$render)
    if ($ProbeOnly -or $render -ne 'Native' -or $SceneScale -ne 'Game') {return $false}
    if ($sim) {
        return ($Mode -eq 'Simulator' -and $Multiview -in 'On','Audit' -and $NativeOutput -in 'Desktop','1296','1440','1512','1728')
    }
    return ($Mode -eq 'WMR' -and $Multiview -eq 'On' -and $NativeOutput -in 'Desktop','1296','1440' -and
        $Resolve -eq 'Balanced' -and $Transfer -eq 'Auto')
}
if ($MonoUI -ne 'Quad' -and $Stereo -ne 'Mono') {throw 'Per-eye UI projection needs -Stereo Mono.'}
if ($SampleAtlas -and (!$sim -or $Stereo -ne 'Native')) {throw 'Use -SampleAtlas only with -Mode Simulator -Stereo Native.'}
if ($Multiview -ne 'Off' -and !(Test-DetroitMultiview $Stereo)) {
    throw 'Multiview needs Native through Ultra and Game scene scale. Simulator also accepts Wide. WMR requires On, Auto transfer and Balanced resolve.'
}
if ($NativeOutput -ne 'Desktop' -and ($Stereo -ne 'Native' -or $SceneScale -ne 'Game')) {
    throw 'High resolution Native output needs Native stereo and Scene scale = Game setting.'
}
$portable=$Mode -in 'OpenXR','SteamVR'
if ($ExpectedProfile -and !$portable) {throw 'Only OpenXR and SteamVR have a hardware profile ID.'}
if ($ProbeOnly -and ($CheckOnly -or !$portable)) {throw 'Use -ProbeOnly by itself with OpenXR or SteamVR.'}
if ($IdentifyOnly -and ($CheckOnly -or $ProbeOnly -or !$PSBoundParameters.ContainsKey('GameDir') -or !$GameDir)) {
    throw 'Use -IdentifyOnly with an explicit -GameDir. No game started.'
}
if ($InventoryOnly -and ($Store -ne 'Epic' -or !$CheckOnly)) {
    throw 'Use -InventoryOnly with -Store Epic -CheckOnly.'
}
if ($FlatOnly -and ($Store -ne 'Epic' -or $CheckOnly -or $IdentifyOnly -or $ProbeOnly -or
    $PSBoundParameters.ContainsKey('Mode') -or $PSBoundParameters.ContainsKey('Stereo'))) {
    throw 'Use -FlatOnly with -Store Epic and no runtime or renderer.'
}
$inventory=$InventoryOnly -or ($Store -eq 'Epic' -and $CheckOnly -and
    !$PSBoundParameters.ContainsKey('Mode') -and !$PSBoundParameters.ContainsKey('Stereo'))
if (![Environment]::Is64BitProcess) { throw 'Start from 64-bit Windows Explorer.' }
$principal=[Security.Principal.WindowsPrincipal]::new([Security.Principal.WindowsIdentity]::GetCurrent())
if ($principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw 'Run normally, not as administrator.' }

function Find-Detroit {
    if ($GameDir) {
        if (Test-Path -LiteralPath (Join-Path $GameDir '.egstore') -PathType Container) {
            throw 'The Steam override points to an Epic installation. Select Epic in the launcher. No game started.'
        }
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

function Find-SteamXR {
    # Valve remembers the actual runtime install, including secondary Steam libraries.
    $registration=Join-Path $env:LOCALAPPDATA 'openvr\openvrpaths.vrpath'
    $roots=@()
    if (Test-Path -LiteralPath $registration -PathType Leaf) {
        $roots+=@((Get-Content -LiteralPath $registration -Raw -Encoding UTF8 | ConvertFrom-Json).runtime)
    }
    $root=(Get-ItemProperty 'HKCU:\Software\Valve\Steam' -Name SteamPath -ErrorAction SilentlyContinue).SteamPath
    if ($root) {$roots+=Join-Path $root 'steamapps\common\SteamVR'}
    foreach ($dir in $roots) {
        if (!$dir -or ![IO.Path]::IsPathRooted($dir)) {continue}
        $manifest=Join-Path $dir 'steamxr_win64.json'
        if (!(Test-Path -LiteralPath $manifest -PathType Leaf)) {continue}
        $provider=(Get-Content -LiteralPath $manifest -Raw -Encoding UTF8 | ConvertFrom-Json).runtime
        if ($provider.VALVE_runtime_is_steamvr -eq $true -and $provider.library_path -eq 'bin\vrclient_x64.dll') {
            return (Get-Item -LiteralPath $manifest).FullName
        }
    }
    throw 'SteamVR OpenXR manifest not found. Install and start SteamVR once. No Windows runtime change is needed.'
}

function Get-Sha256 {
    param([string]$Path)
    $stream=[IO.File]::OpenRead($Path)
    try {
        $algorithm=[Security.Cryptography.SHA256]::Create()
        try { return [BitConverter]::ToString($algorithm.ComputeHash($stream)).Replace('-','') }
        finally { $algorithm.Dispose() }
    } finally { $stream.Dispose() }
}

function Get-DetroitEpicLocations {
    param([string]$Index,[string]$Journal,[string]$Manual)
    if ($Journal -and (Test-Path -LiteralPath $Journal -PathType Leaf)) {
        # EGL v2 appends state changes. A pending update or removal must
        # supersede both older rows and any stale legacy registration.
        $latest=@{}
        $seen=$false
        $listed=$false
        try {
            foreach ($line in [IO.File]::ReadAllLines($Journal)) {
                if ([string]::IsNullOrWhiteSpace($line)) {continue}
                $row=ConvertFrom-Json -InputObject $line -ErrorAction Stop
                if ($row -isnot [pscustomobject]) {throw 'Invalid record'}
                if ($row.launchExecutable -is [string] -and $row.launchExecutable -eq 'DetroitBecomeHuman.exe') {
                    $seen=$true
                    if ($Manual -and $row.dir -is [string] -and
                        [IO.Path]::GetFullPath($row.dir).TrimEnd('\') -eq $Manual) {$listed=$true}
                    if ($row.installationId -isnot [string] -or !$row.installationId) {throw 'Missing installation ID'}
                    $latest[$row.installationId]=$row
                } elseif ($row.installationId -is [string]) {
                    $latest.Remove($row.installationId)
                }
            }
        } catch {throw 'Epic installation journal is unreadable. Let the Epic Games Launcher finish and retry.'}
        # A selected directory can be absent from the client index, but a
        # known pending update or removal must not be bypassed by Browse.
        if ($Manual -and !$listed) {return $Manual}
        if ($seen) {
            foreach ($row in $latest.Values) {
                if ($row.complete -is [bool] -and $row.complete -and
                    $row.platform -is [string] -and $row.platform -eq 'Windows' -and $row.dir -is [string]) {
                    $row.dir
                }
            }
            return
        }
    }
    if ($Manual) {return $Manual}
    if (!(Test-Path -LiteralPath $Index -PathType Leaf)) {
        throw 'Epic installation list not found. Finish installing Detroit in the Epic Games Launcher.'
    }
    try {$entries=(Get-Content -LiteralPath $Index -Raw -Encoding UTF8 | ConvertFrom-Json).InstallationList}
    catch {throw 'Epic installation list is unreadable. Let the Epic Games Launcher finish and retry.'}
    foreach ($entry in $entries) {
        if ($entry.InstallLocation -is [string]) {$entry.InstallLocation}
    }
}

function Get-DetroitEpicInventory {
    param([string]$Index,[string]$Requested,[string]$Journal,[switch]$Details,[switch]$Manual)
    $selected=if ($Manual) {
        if (!$Requested -or $Requested -notmatch '^[A-Za-z]:[\\/]') {throw 'Select a local Detroit folder.'}
        [IO.Path]::GetFullPath($Requested).TrimEnd('\')
    }
    $roots=@(foreach ($path in (Get-DetroitEpicLocations $Index $Journal $selected)) {
        if ($path -isnot [string] -or $path -notmatch '^[A-Za-z]:[\\/]') {continue}
        try {$path=[IO.Path]::GetFullPath($path).TrimEnd('\')} catch {continue}
        if ($path.Length -le 2) {continue}
        if ($Requested -and [IO.Path]::GetFullPath($Requested).TrimEnd('\') -ne $path) {continue}
        if ([IO.DriveInfo]::new($path.Substring(0,1)).DriveType -notin 'Fixed','Removable') {continue}
        if ([IO.File]::Exists([IO.Path]::Combine($path,'DetroitBecomeHuman.exe'))) {$path}
    })
    if (!$roots.Count) {throw 'No registered Epic copy of Detroit found. Wait for installation to finish.'}
    if ($roots.Count -ne 1) {throw 'Ambiguous Epic installation. Select DetroitBecomeHuman.exe with Browse.'}
    $root=$roots[0]
    if ((Get-Item -LiteralPath $root).Attributes -band [IO.FileAttributes]::ReparsePoint) {
        throw 'The Epic game directory is a link. Check the local installation path.'
    }
    foreach ($name in 'DetroitBecomeHuman.exe','BigFile_PC.dat','BigFile_PC.idx') {
        $file=Get-Item -LiteralPath (Join-Path $root $name) -ErrorAction SilentlyContinue
        if (!$file -or $file.PSIsContainer -or !$file.Length -or
            ($file.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "Missing or incomplete Epic file: $name. Let the installer finish."
        }
    }
    foreach ($pack in Get-ChildItem -LiteralPath $root -File -Filter 'BigFile_PC.d*') {
        if ($pack.Name -match '^BigFile_PC\.d(\d\d|ep)$' -and !$pack.Length) {
            throw 'Epic files are still being installed. Retry after the download finishes.'
        }
    }
    $path=Join-Path $root 'DetroitBecomeHuman.exe'
    $digest=Get-Sha256 $path
    if ($Details) {return [pscustomobject]@{Path=$path;Digest=$digest}}
    return $digest
}

# Detroit reads these fields before creating its world attachments. Keep the
# original text and source offsets instead of serializing the entire JSON.
function Read-DetroitGraphics {
    param([string]$path)
    $file=Get-Item -LiteralPath $path
    if ($file.PSIsContainer -or $file.Length -gt 65536 -or
        ($file.Attributes -band [IO.FileAttributes]::ReparsePoint)) {throw "Unexpected settings file: $path"}
    $utf8=[Text.UTF8Encoding]::new($false,$true)
    $text=$utf8.GetString([IO.File]::ReadAllBytes($file.FullName))
    $settings=ConvertFrom-Json -InputObject $text.TrimStart([char]0xfeff)
    $video=$settings.GRAPHIC_OPTIONS.VIDEO_OPTIONS
    if ($video -isnot [pscustomobject]) {throw "Missing VIDEO_OPTIONS in $path"}
    $tokens=@{}
    # A non-standard scale must not prevent an independent HDR restore.
    $scale=$null
    $value=$video.RESOLUTION_SCALING
    $hits=[regex]::Matches($text,'(?i)"RESOLUTION_SCALING"\s*:\s*(\d+(?:\.\d+)?)\s*(?=[,}])')
    if ($hits.Count -eq 1 -and $value -is [ValueType] -and $value -isnot [bool] -and
        [regex]::Matches($text,'(?i)"RESOLUTION_SCALING"\s*:').Count -eq 1 -and
        $value -ge 0.7 -and $value -le 2.0 -and
        [double]::Parse($hits[0].Groups[1].Value,[Globalization.CultureInfo]::InvariantCulture) -eq $value) {
        $tokens.Scale=$hits[0].Groups[1]
        $scale=[double]$value
    }
    $keys=[regex]::Matches($text,'(?i)"HDR"\s*:')
    if ($keys.Count -or $video.PSObject.Properties['HDR']) {
        $hdr=[regex]::Match($text,'(?i)"HDR"\s*:\s*(true|false)\s*(?=[,}])')
        if ($keys.Count -ne 1 -or $video.HDR -isnot [bool] -or !$hdr.Success -or
            ($hdr.Groups[1].Value -eq 'true') -ne $video.HDR) {
            throw "Cannot identify one boolean VIDEO_OPTIONS.HDR in $path. Set HDR in Detroit first."
        }
        $tokens.Hdr=$hdr.Groups[1]
    }
    return @{Path=$file.FullName;Text=$text;Tokens=$tokens;Scale=$scale;Hdr=$video.HDR;ReadOnly=$file.IsReadOnly}
}

function Get-DetroitGraphicsPlan {
    param([string]$path,[string]$choice,[switch]$TemporarySdr)
    if ($choice -notin 'Game','110','120','125','150') {throw 'Unsupported scene scale'}
    $plan=@{Edits=@{};Blocked=$false}
    if (![IO.File]::Exists($path)) {
        if ($TemporarySdr -or $choice -ne 'Game') {throw "Run Detroit flat and save graphics settings first: $path"}
        return $plan
    }
    $source=Read-DetroitGraphics $path
    $plan.Source=$source
    if ($TemporarySdr -and !$source.Tokens.Hdr) {throw "No HDR field in $path. Set HDR in Detroit first."}
    if ($source.Hdr) {
        if (!$TemporarySdr) {$plan.Blocked=$true;return $plan}
        $plan.Edits.Hdr='false'
    }
    if ($choice -ne 'Game') {
        if (!$source.Tokens.Scale) {throw "Cannot identify one valid scene scale in $path"}
        $requested=[double]$choice/100
        if ($source.Scale -ne $requested) {
            $plan.Edits.Scale=$requested.ToString('0.00',[Globalization.CultureInfo]::InvariantCulture)
        }
    }
    if ($plan.Edits.Count -and $source.ReadOnly) {throw "Cannot apply temporary settings to read-only $path"}
    return $plan
}

function Write-DetroitGraphics {
    param($source,[hashtable]$edits)
    $path=$source.Path
    $text=$source.Text
    # Work backwards: changing a token's length must not shift the other edit.
    foreach ($key in ($edits.Keys | Sort-Object {$source.Tokens[$_].Index} -Descending)) {
        $token=$source.Tokens[$key]
        $text=$text.Remove($token.Index,$token.Length).Insert($token.Index,$edits[$key])
    }
    $temp="$path.$([Guid]::NewGuid().ToString('N')).tmp"
    try {
        [IO.File]::WriteAllText($temp,$text,[Text.UTF8Encoding]::new($false,$true))
        $staged=Read-DetroitGraphics $temp
        foreach ($key in $edits.Keys) {
            if ($staged.Tokens[$key].Value -cne $edits[$key]) {throw "Could not verify $key in staged graphics"}
        }
        if (![string]::Equals((Read-DetroitGraphics $path).Text,$source.Text,[StringComparison]::Ordinal)) {
            throw "Settings changed while preparing $path"
        }
        [IO.File]::Replace($temp,$path,[Management.Automation.Language.NullString]::Value)
    } finally {
        if ([IO.File]::Exists($temp)) {Remove-Item -LiteralPath $temp}
    }
}

function Start-DetroitGraphics {
    param($plan,[string]$directory)
    if ($plan.Blocked) {throw 'Detroit HDR is on. Use -TemporarySdr or turn HDR off in the game.'}
    if (!$plan.Edits.Count) {return}
    $source=$plan.Source
    $backup=Join-Path $directory 'GraphicOptions.before.json'
    [IO.File]::Copy($source.Path,$backup,$false)
    Write-Host "Temporary graphics settings. Keep the console open until Detroit exits. Backup: $backup"
    Write-DetroitGraphics $source $plan.Edits
    return @{Source=$source;Edits=$plan.Edits;Backup=$backup}
}

function Restore-DetroitGraphics {
    param($change)
    if (!$change) {return}
    $current=Read-DetroitGraphics $change.Source.Path
    $restore=@{}
    if ($change.Edits.Scale) {
        $requested=[double]::Parse($change.Edits.Scale,[Globalization.CultureInfo]::InvariantCulture)
        if ($current.Scale -eq $requested) {$restore.Scale=$change.Source.Tokens.Scale.Value}
        else {Write-Warning "Scene scale changed during play. Keeping it. Original: $($change.Backup)"}
    }
    if ($change.Edits.Hdr -and $current.Hdr -is [bool] -and !$current.Hdr) {
        $restore.Hdr=$change.Source.Tokens.Hdr.Value
    }
    if ($restore.Count) {
        Write-DetroitGraphics $current $restore
        Write-Host "Restored Detroit settings: $($restore.Keys -join ', ')"
    }
    if ($change.Edits.Hdr -and !$current.Tokens.Hdr) {throw 'HDR field disappeared during play. Not recreating it.'}
}

function New-DetroitChild {
    param([string]$Path)
    $start=[Diagnostics.ProcessStartInfo]::new($Path)
    $start.WorkingDirectory=Split-Path -Parent $Path
    $start.UseShellExecute=$false
    $vars=$start.EnvironmentVariables
    foreach ($key in @($vars.Keys)) {
        if ($key -like 'DETROITVR_*' -or $key -like 'SIMXR_*' -or
            $key -in 'XR_RUNTIME_JSON','XR_ENABLE_API_LAYERS','XR_API_LAYER_PATH','VK_ADD_LAYER_PATH',
                'VK_LOADER_LAYERS_ALLOW','VK_DRIVER_FILES','VK_ICD_FILENAMES','VK_LAYER_PATH','VK_INSTANCE_LAYERS',
                'VK_LOADER_LAYERS_ENABLE','VK_LOADER_LAYERS_DISABLE','SteamAppId','SteamGameId') {
            $vars.Remove($key)
        }
    }
    if ($Mode -eq 'SteamVR') {$vars['XR_RUNTIME_JSON']=$runtime}
    return $start
}

$expected='ECF52321921387E683904E089082D76B973326FC093AF14E524056715519C1CF'
$expectedEpic='DD8ACE120DBFEC2481097C7CE553162B9D34A05BC0FE92F9509CCB144116BEC1'
if ($FindGames) {
    $found=0
    try {if ((Get-Sha256 (Find-Detroit)) -ceq $expected) {$found+=1}} catch {}
    try {
        $idx=Join-Path $env:ProgramData 'Epic\UnrealEngineLauncher\LauncherInstalled.dat'
        $journal=Join-Path $env:LOCALAPPDATA 'com.epicgames.eglv2\installations.jsonl'
        if ((Get-DetroitEpicInventory $idx $null $journal -Details).Digest -ceq $expectedEpic) {$found+=2}
    } catch {}
    Write-Output "DVR_INSTALLS=$found"
    return
}
function Confirm-DetroitClient {
    $process=if($Store -eq 'Epic'){'EpicGamesLauncher'}else{'steam'}
    if(Get-Process -Name $process -ErrorAction SilentlyContinue){return}
    if($StartClient) {
        $uri=if($Store -eq 'Epic'){'com.epicgames.launcher://'}else{'steam://open/main'}
        Write-Host "Starting $Store. Complete sign-in in the client if needed."
        $request=[Diagnostics.ProcessStartInfo]::new($uri)
        $request.UseShellExecute=$true
        try {$null=[Diagnostics.Process]::Start($request)} catch {throw "Could not open $Store. Start the client manually and retry."}
        for($i=0;$i -lt 30;++$i) {
            Start-Sleep -Seconds 1
            if(Get-Process DetroitBecomeHuman -ErrorAction SilentlyContinue){throw 'Detroit already started. No second launch.'}
            if($i -ge 4 -and (Get-Process $process -ErrorAction SilentlyContinue)){return}
        }
    }
    throw "Start the $Store client, sign in, and retry."
}
if ($IdentifyOnly) {
    if ($GameDir -notmatch '^[A-Za-z]:[\\/]' -or
        [IO.DriveInfo]::new($GameDir.Substring(0,1)).DriveType -notin 'Fixed','Removable') {
        throw 'Select a local Detroit installation.'
    }
    $file=Get-Item -LiteralPath (Join-Path $GameDir 'DetroitBecomeHuman.exe')
    if ($file.PSIsContainer -or $file.Length -gt 128MB -or ($file.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw 'Select the original DetroitBecomeHuman.exe.'
    }
    $digest=Get-Sha256 $file.FullName
    if ($digest -ceq $expectedEpic) {'DVR_STORE=Epic'}
    elseif ($digest -ceq $expected) {'DVR_STORE=Steam'}
    else {throw 'Unrecognized Detroit executable. The selection was not accepted.'}
    return
}
if ($Store -eq 'Epic' -and !$ProbeOnly) {
    # Never reuse the Steam override, select the other client, or pass
    # executable paths or launch arguments from a client manifest to a child.
    $requested=if ($PSBoundParameters.ContainsKey('GameDir')) {$GameDir}
    $index=Join-Path $env:ProgramData 'Epic\UnrealEngineLauncher\LauncherInstalled.dat'
    $journal=Join-Path $env:LOCALAPPDATA 'com.epicgames.eglv2\installations.jsonl'
    $epicInstall=Get-DetroitEpicInventory $index $requested $journal -Details -Manual:([bool]$requested)
    $digest=$epicInstall.Digest
    if ($inventory) {
        Write-Host "Epic game files found. Executable SHA-256: $digest"
        Write-Host "Matches Steam executable bytes: $($digest -eq $expected)"
        Write-Host "Matches Epic rendering profile: $($digest -eq $expectedEpic)"
        Write-Host 'File inventory only. No game or headset started.'
        return
    }
    if ($digest -cne $expectedEpic) {throw 'No matching Epic rendering profile. No game started.'}
    $exe=$epicInstall.Path
    Write-Host "Epic: $exe"
} elseif (!$ProbeOnly) {
    $exe=Find-Detroit
    if ((Get-Sha256 $exe) -ne $expected) {
        throw "Unsupported executable at $exe. Only the verified Steam build is supported. No game started."
    }
    Write-Host "Steam: $exe"
}
if (!$ProbeOnly) {
    $graphics=Join-Path (Split-Path -Parent $exe) 'GraphicOptions.JSON'
    if ($Store -eq 'Epic') {
        if (!$FlatOnly -and !(Test-Path -LiteralPath $graphics -PathType Leaf)) {
            throw 'Run the Epic game flat first. Wait for shader compilation, set the graphics options and exit.'
        }
        # A manual install may have no client inventory. Check the same
        # packages in either case before accepting an otherwise valid EXE.
        foreach ($part in @('dep') + @(1..26 | ForEach-Object {'d{0:00}' -f $_})) {
            $name="BigFile_PC.$part"
            $file=Get-Item -LiteralPath (Join-Path (Split-Path -Parent $exe) $name) -ErrorAction SilentlyContinue
            if (!$file -or $file.PSIsContainer -or !$file.Length -or ($file.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
                throw "Missing or incomplete Epic package: $name. Verify the game in Epic Games Launcher."
            }
        }
    }
}
if ($FlatOnly) {
    if (Get-Process DetroitBecomeHuman -ErrorAction SilentlyContinue) {throw 'Close the existing Detroit session first.'}
    Confirm-DetroitClient
    if ((Get-Sha256 $exe) -cne $expectedEpic) {throw 'Epic executable changed. No game started.'}
    $flat=New-DetroitChild $exe
    $game=[Diagnostics.Process]::Start($flat)
    $game.Dispose()
    return
}
if (!$ProbeOnly) {
    # This is also the GUI's read-only preflight. Block before the headset
    # probe or storefront startup, and never silently change a player's file.
    $plan=Get-DetroitGraphicsPlan $graphics $SceneScale -TemporarySdr:$TemporarySdr
    if ($plan.Blocked) {
        Write-Warning 'Detroit HDR is on. 10-bit game output can leave the headset black. Turn HDR off in Detroit or select Graphics > Use SDR for this launch (-TemporarySdr). No settings changed.'
        exit 42
    }
    if ($plan.Edits.Hdr) {Write-Host 'Detroit HDR: on -> off for one launch. Keep the console open for restoration.'}
    elseif ($plan.Source.Tokens.Hdr) {Write-Host 'Detroit HDR: off.'}
    else {Write-Warning 'No saved Detroit HDR setting. Verify HDR is off in the game before playing in VR.'}
}
$bin=Join-Path $PSScriptRoot 'layers'
$profilePath=Join-Path $PSScriptRoot 'detroitvr.toml'
$layer=(Get-Content -Raw -Encoding UTF8 -LiteralPath "$bin\DetroitVRLayer.json" | ConvertFrom-Json).layer
if ($layer.name -cne 'VK_LAYER_DETROIT_VR' -or $layer.library_path -cne '.\DetroitVRLayer.dll') {
    throw 'Invalid DetroitVR layer manifest. Rebuild from source.'
}
foreach ($file in @($profilePath,"$bin\DetroitVRLayer.dll","$bin\openxr_loader.dll")) {
    if (!(Test-Path -LiteralPath $file -PathType Leaf)) { throw "Missing $file. Build the layer first." }
}
if ((Get-Sha256 $profilePath) -ne '@DETROITVR_PROFILE_SHA256@') {
    throw 'Unexpected base profile. Reconfigure this build to restore it. Use the in-game settings for preferences.'
}
if ($portable -and !(Test-Path -LiteralPath "$bin\DetroitVRHeadset.exe" -PathType Leaf)) {
    throw 'Missing DetroitVRHeadset.exe. Rebuild the complete package.'
}
if ($sim) {
    if (!$SimulatorManifest) {throw 'Set DETROITVR_SIMULATOR_MANIFEST to openxr_simulator.json first.'}
    $runtime=(Get-Item -LiteralPath $SimulatorManifest).FullName
    if ((Split-Path -Leaf $runtime) -cne 'openxr_simulator.json') {throw 'Expected the isolated simulator manifest.'}
} elseif ($Mode -eq 'SteamVR') {
    $runtime=Find-SteamXR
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
Write-Host "OpenXR: $runtime"
if (!$ProbeOnly -and $SceneScale -ne 'Game') {
    Write-Host "Scene scale: $($plan.Source.Scale) -> $SceneScale% at launch only"
}
if (!$CheckOnly -and !$ProbeOnly -and $Stereo -eq 'Ask') {
    Write-Host '1  Native (experimental)   Two tiles in one frame'
    Write-Host '2  Synced Sequential       Two render passes on one game update'
    Write-Host '3  AFR                     Eyes on consecutive game updates'
    Write-Host '4  Mono (experimental)     One tracked view, no binocular scene depth'
    while ($Stereo -eq 'Ask') {
        $answer=Read-Host 'Choose 1, 2, 3 or 4 and press Enter (Q cancels)'
        if ($null -eq $answer -or ([Console]::IsInputRedirected -and !$answer)) {return}
        switch ($answer.Trim()) {
            '1' {$Stereo='Native'}
            '2' {$Stereo='Synced'}
            '3' {$Stereo='AFR'}
            '4' {$Stereo='Mono'}
            'Q' {return}
        }
    }
}

function New-DetroitLaunch {
    param([string]$render)
    $isEpic=$Store -eq 'Epic'
    if ($isEpic -and ($Mode -cnotin 'Simulator','WMR','OpenXR','SteamVR' -or
        $sim -ne ($Mode -ceq 'Simulator') -or $render -cnotin 'Native','Synced','AFR','Mono' -or
        !$epicInstall -or !$expectedEpic -or
        $epicInstall.Digest -cne $expectedEpic -or $epicInstall.Path -ne $exe)) {
        throw 'No Epic VR launch profile is available for this request.'
    }
    $label=if ($isEpic) {"Epic-$Mode"} else {$Mode}
    $run=Join-Path $PSScriptRoot ("runs\{0}-{1}-{2}-{3}" -f $label,$render,(Get-Date -Format 'yyyyMMdd-HHmmss-fff'),$PID)
    $start=New-DetroitChild $exe
    $vars=$start.EnvironmentVariables
    if ($isEpic) {
        if ($sim) {$vars['DETROITVR_EPIC_SIMULATOR']=$render}
        elseif ($Mode -eq 'WMR') {$vars['DETROITVR_EPIC_WMR']=$render}
        else {$vars['DETROITVR_EPIC_OPENXR']=$render}
    } else {
        $vars['SteamAppId']='1222140'
        $vars['SteamGameId']='1222140'
    }
    $vars['DETROITVR_CONFIG']=$profilePath
    if (!$ProbeOnly -and ($MotionMenu -or $MotionPlay)) {
        $vars['DETROITVR_MOTION_MENU']=if ($MotionPlay) {'2'} else {'1'}
    }
    if (Test-DetroitMultiview $render) {
        if ($sim) {$vars['DETROITVR_MULTIVIEW']=if($Multiview -eq 'On'){'2'}else{'1'}}
        else {
            $vars['DETROITVR_WMR_MULTIVIEW']=switch ($NativeOutput) {
                '1296' {'Q'} '1440' {'U'} default {'1'}
            }
        }
    }
    if ($render -eq 'Mono' -and $MonoUI -eq 'Projection') {$vars['DETROITVR_MONO_UI']='1'}
    if ($SceneScale -and $SceneScale -ne 'Game' -and !$ProbeOnly) {$vars['DETROITVR_SCENE_PERCENT']=$SceneScale}
    if ($NativeOutput -and $NativeOutput -ne 'Desktop' -and $render -eq 'Native' -and !$ProbeOnly) {
        $vars['DETROITVR_NATIVE_OUTPUT']=$NativeOutput
    }
    if ($Transfer -eq 'Auto') {$vars['DETROITVR_GPU_COPY']='1'}
    if (!$ProbeOnly -and $Textures -and $Textures -ne 'Game') {
        $vars['DETROITVR_TEXTURES']=@{AF8='1';AF16='2';Fine='3';FinePlus='4'}[$Textures]
    }
    if ($Resolve -in 'Adaptive','Reproject','Reconstruct','FidelityFX') {
        $vars['DETROITVR_ADAPTIVE_COLOR']='1'
        if ($BudgetHz -and $BudgetHz -ne 'Auto') {$vars['DETROITVR_BUDGET_HZ']=$BudgetHz}
        if (!$ProbeOnly -and $PerformanceProfile -and $PerformanceProfile -ne 'Auto') {
            $vars['DETROITVR_PERF_PROFILE']=$PerformanceProfile
        }
    }
    if ($Resolve -eq 'Reproject') {$vars['DETROITVR_REPROJECT']='1'}
    if ($render -eq 'Native' -and $Resolve -in 'Edge','Reconstruct','FidelityFX') {
        $vars['DETROITVR_EXPAND_TILES']='1'
        $vars['DETROITVR_RECONSTRUCTION']=if ($Resolve -eq 'Edge') {'1'} else {'2'}
        if ($Resolve -ne 'Edge') {$vars['DETROITVR_STABLE_COLOR']='1'}
        if (!$ProbeOnly -and $Resolve -eq 'FidelityFX') {$vars['DETROITVR_FIDELITYFX']='1'}
        if (!$ProbeOnly -and $Resolve -ne 'Edge' -and $FullHud) {$vars['DETROITVR_FULL_HUD']='1'}
    }
    if ($Resolve -in 'Clarity','Reproject') {$vars['DETROITVR_CLARITY']='1'}
    if ($Resolve -in 'Balanced','Adaptive','Clarity','Temporal','Reproject') {$vars['DETROITVR_STABLE_COLOR']='1'}
    if ($Resolve -in 'Balanced','Adaptive','Clarity','Spatial','Reproject' -and $render -eq 'Native') {$vars['DETROITVR_EXPAND_TILES']='1'}
    $vars['DETROITVR_LOG_PATH']=Join-Path $run 'detroitvr.log'
    $vars['DETROITVR_PREFERENCES']=Join-Path $PSScriptRoot "Preferences-$label.ini"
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
            if ($SampleAtlas) {$vars['DETROITVR_SAMPLE_ATLAS']='1'}
            $vars['DETROITVR_SIMULATOR_TARGETS']='atlas'
            $vars['DETROITVR_SIMULATOR_REPEAT']='single'
        } elseif ($render -eq 'Synced') {$vars['DETROITVR_SIMULATOR_REPEAT']='locked'}
        elseif ($render -eq 'Mono') {$vars['DETROITVR_SIMULATOR_REPEAT']='mono'}
    } elseif ($Mode -eq 'WMR') {
        if ($render -eq 'Native') {$vars['DETROITVR_WMR_NATIVE']='1'}
        if ($render -eq 'Synced') {$vars['DETROITVR_WMR_SYNC']='1'}
        if ($render -eq 'Mono') {$vars['DETROITVR_WMR_MONO']='1'}
    } else {
        $vars['DETROITVR_OPENXR_MODE']=$render
        if ($Mode -eq 'SteamVR') {$vars['DETROITVR_STEAMVR']='1'}
    }
    return $start
}

function New-DetroitHeadsetProbe {
    $info=New-DetroitChild "$bin\DetroitVRHeadset.exe"
    $info.CreateNoWindow=$true
    $info.RedirectStandardOutput=$true
    $info.RedirectStandardError=$true
    if ($Mode -eq 'SteamVR') {$info.Arguments='--steamvr'}
    return $info
}

function Get-HeadsetProfile {
    $info=New-DetroitHeadsetProbe
    $probe=[Diagnostics.Process]::Start($info)
    try {
        $out=$probe.StandardOutput.ReadToEndAsync()
        $err=$probe.StandardError.ReadToEndAsync()
        if (!$probe.WaitForExit(45000)) {
            $probe.Kill()
            throw 'Headset probe timed out. Start your PC VR software, check the headset and retry. Detroit was not launched.'
        }
        if (!$out.Wait(3000) -or !$err.Wait(3000)) {throw 'OpenXR preflight did not close its output. Detroit was not launched.'}
        if ($probe.ExitCode -ne 0 -or $out.Result -cnotmatch '(?m)^DVR_PROFILE=([0-9A-F]{16})\r?$') {
            throw ("OpenXR preflight failed. Detroit was not launched. "+$err.Result.Trim())
        }
        $profileId=$Matches[1]
        Write-Host ($out.Result.Trim())
        if ($ExpectedProfile -and $ExpectedProfile -cne $profileId) {
            throw 'Headset or runtime changed. Detect the headset again before launching.'
        }
        return $profileId
    } finally { $probe.Dispose() }
}

if ($ProbeOnly) {
    $null=Get-HeadsetProfile
    Write-Host 'Headset detected. No game installation checked or headset session started.'
    return
}

# Canonical case matters to the layer even when PowerShell accepted lowercase.
$renderers=@{Native='native atlas'; Synced='stock sync'; AFR='stock AFR'; Mono='tracked mono'}
foreach ($render in 'Native','Synced','AFR','Mono') {
    if ($Stereo -ne 'Ask' -and $Stereo -ne $render) { continue }
    $start=New-DetroitLaunch $render
    Write-Host "DetroitVR / $Mode / $render"
}
if ($NativeOutput -ne 'Desktop' -and !$ProbeOnly) {
    if ($plan.Source.Scale -ne 1) {throw 'For high resolution Native output, set the game resolution scaling to 100% first.'}
    & "$bin\DetroitVRHeadset.exe" --check-native-output
    if ($LASTEXITCODE) {throw 'Vulkan desktop scaling is unavailable. Select Desktop output.'}
    Write-Host "Native render output requested: ${NativeOutput}p. Desktop window and XR targets unchanged."
}
if ($Mode -eq 'WMR' -and $Multiview -eq 'On') {
    if ($plan.Source.Scale -ne 1) {
        throw 'WMR multiview needs 100% resolution scaling in Detroit. Uncheck multiview to keep your current settings.'
    }
    Write-Host "WMR multiview test: $NativeOutput. Ineligible passes keep regular Native."
}
if ($CheckOnly) { Write-Host 'Files and launch setup checked. No headset session or game started.'; return }
$vars=$start.EnvironmentVariables
if ($portable) {
    try {$id=Get-HeadsetProfile} catch {
        [Console]::Error.WriteLine($_.Exception.Message)
        exit 1
    }
    $vars['DETROITVR_PROFILE_ID']=$id
    $prefix=if ($Store -eq 'Epic') {'Preferences-Epic-XR'} else {'Preferences-XR'}
    $vars['DETROITVR_PREFERENCES']=Join-Path $PSScriptRoot "$prefix-$id.ini"
    Write-Host "Headset preferences: $($vars['DETROITVR_PREFERENCES'])"
}
$log=$vars['DETROITVR_LOG_PATH']
$run=Split-Path -Parent $log
$data=$vars['SIMXR_DATA_DIR']
$native=$Stereo -eq 'Native'
$mono=$Stereo -eq 'Mono'
$accepted='OpenXR accepted '+$renderers[$Stereo]+' projection pair='
Write-Host 'Insert: settings. F7 then F10: headset. F8: framing. Ctrl+Alt+R: recenter. Exit Detroit to switch renderers.'
if (!$sim) {Write-Host 'Check the runtime preview before wearing the headset. Stop for flashing or persistent frame warnings.'}

# Called for complete log lines in the launcher. Do not infer lens brightness
# from a successful EndFrame or treat a user pause as a missing eye.
# Check every line even after a one-shot frame warning. A dark transition
# must not hide the subsequent loss of camera or recorder coverage.
function Get-DetroitExitIssue {
    param([int]$Code,[string]$Directory,[datetime]$Started,[bool]$TerminalLoss)
    if ($Code -ne 0) {return ('Detroit exited with code 0x{0:X8}.' -f $Code)}
    # Crash handlers can return success. Inspect names and times only, not dump contents.
    $dump=Get-ChildItem -LiteralPath $Directory -File -Filter '*.dmp' -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -match '^[0-9a-f]{8}-(?:[0-9a-f]{4}-){3}[0-9a-f]{12}\.dmp$' -and
            $_.LastWriteTimeUtc -ge $Started } | Select-Object -First 1
    if ($dump) {return 'A new game dump appeared during this run. Previous working settings retained.'}
    if ($TerminalLoss) {return 'Tracked rendering stopped during this session.'}
}

function Get-DetroitStockTerminalIssue {
    param([string]$Line)
    if ($Line -match 'OpenXR (refused:|bridge initialization failed|startup worker failed|could not schedule its startup worker)') {
        return 'OpenXR startup failed; close Detroit and check the runtime, headset and GPU before retrying'
    }
    if ($Line -match 'Stock AFR recorder stopped:') {
        return 'Vulkan recorder stopped; the panel cannot return to the tracked world this session'
    }
    if ($Line -match 'Private native camera ownership: .*\bquarantined=1\b|Stock eye: .*quarantined|Stock eye probe: (original visibility drained without an applied-eye receipt|fast visibility drained, but that branch has no late-eye receipt)') {
        return 'camera placement disabled; a working panel does not confirm a tracked view'
    }
}

function Get-DetroitOutputWarning {
    param([string]$Line,[hashtable]$State)
    if ($Line -notmatch 'Observed Vulkan swapchain \d+x\d+ format=(\d+)(?:\s|$)') {return}
    # Only the game format matters, not the format of the OpenXR eye images.
    # A later swapchain can recover, so this isn't a terminal recorder error.
    $packed=$Matches[1] -in '58','64'
    if ($packed -and !$State.PackedOutput) {
        '10-bit game output cannot be copied to OpenXR. Exit Detroit and turn off game HDR or use -TemporarySdr.'
    }
    $State.PackedOutput=$packed
}

function Get-DetroitStockDeliveryIssue {
    param([string]$Line)
    $terminal = Get-DetroitStockTerminalIssue $Line
    if ($terminal) { return $terminal }
    if ($Line -match 'Stock log overflow:') {
        return 'log coverage lost'
    }
    if ($Line -notmatch 'Stock XR interval ms=') { return }
    $bad = @($Line -split ' ' | Where-Object {
        $_ -match '^(empty|discarded|lateAfterUpload|deliveryBadClock|deliveryPoseOld|deliveryPoseAhead|deliveryWallExpired)=[1-9]\d*$'
    })
    if ($bad.Count) { return ($bad -join ', ') }
    if ($Line -notmatch ' panels=0\b') { return }

    # An interval can start with good pairs and still end in a long stall.
    if ($Line -match ' longestGapUs=([1-9]\d{6,})\b') {
        $reason='fresh world frame gap {0} ms' -f [Math]::Round([double]$Matches[1] / 1000)
        if ($Line -match ' deliveryMaxEndUs=([1-9]\d{5,})\b') {
            $reason+='; max post-upload XR handoff in this interval {0} ms' -f [Math]::Round([double]$Matches[1] / 1000)
        }
        return $reason
    }
    if ($Line -notmatch ' newAfrPairs=0\b') { return }
    if ($Line -match ' recovery=[1-9]\d*\b' -and $Line -match ' selectedR=[1-9]\d*\b' -and
        $Line -match ' (noUploadR|gapIdentity)=[1-9]\d*\b') {
        return 'recovery without a new world frame after eye selection'
    }
    if ($Line -match ' recovery=0\b' -and $Line -match ' (deliveryGuard|expired)=[1-9]\d*\b') {
        return 'world frame stalled before delivery'
    }
}

# Sample brightness is not an xrEndFrame result. A title fade can contain
# several seconds of accepted, equally dark pairs in any rendering mode.
# Never use it to arm, consume or clear the independent delivery warning.
function Get-DetroitStockVisibility {
    param([string]$Line, [hashtable]$State)
    if ($Line -notmatch 'Stock XR interval ms=(\d+)\b.* newAfrPairs=([1-9]\d*)\b.* darkSample=(\d+)\b.* equalRgbSample=(\d+)\b') {return}
    $ms=[long]$Matches[1]
    $fresh=[long]$Matches[2]
    $dark=[long]$Matches[3]
    $equal=[long]$Matches[4]
    if ($dark) {
        $State.DarkMs=[long]$State.DarkMs + $ms
        if ($State.DarkStop) {return}
        if ($State.Lit -or !$equal -or $State.DarkMs -ge 7500) {
            $State.DarkStop=$true
            return 'Dark eye samples. Stop the test, leave the headset off, and check the preview and log.'
        }
        if ($State.DarkMs -eq $ms) {
            return 'Dark opening samples. Keep the headset off and check the preview. A fade can trigger this; stop if unexpected or persistent.'
        }
    } elseif (!$equal -or $mono) {
        if (!$State.Lit -or $State.DarkMs) {
            $State.Lit=$true
            $State.DarkMs=0
            $State.DarkStop=$false
            if ($mono) {return "Centered source has visible samples ($fresh fresh frames). Verify both views in the preview."}
            return "Both eyes have visible, distinct samples ($fresh fresh pairs). Verify the image in the preview."
        }
    }
}

# Supplemental launcher output. Do not consume the one-shot stop warning
# for a short hitch, and do not call a menu request a rendered panel.
function Get-DetroitStockObservations {
    param([string]$Line, [hashtable]$State)
    if ($Line -match 'Native MV: (paired geometry armed|audit only; .+|indirect GPU guard ready|direct only)') {
        "Multiview: $($Matches[1])"
        return
    }
    if ($Line -match 'Native MV batch:') {
        if (!$State.GuardSeen -and $Line -match ' gpuOk=([1-9]\d*)\b') {
            $State.GuardSeen=$true
            "Multiview: GPU confirmed $($Matches[1]) guarded batches. See Diagnostics for later totals."
        }
        # A busy recording can hit the cap with zero allocation failures.
        # Report limits once without suppressing a subsequent actual error.
        if (!$State.CacheNotice -and $Line -match ' cap=([1-9]\d*)\b') {
            $State.CacheNotice=$true
            "Multiview: cache capacity reached ($($Matches[1]) batches). Affected batches keep regular Native stereo."
        }
        if (!$State.PoolNotice -and $Line -match ' poolCap=([1-9]\d*)\b') {
            $State.PoolNotice=$true
            "Multiview: command tracking limit reached ($($Matches[1])). Untracked commands keep regular Native stereo."
        }
        if (!$State.AllocationNotice -and $Line -match ' cacheErrors=([1-9]\d*)\b') {
            $State.AllocationNotice=$true
            "Multiview: cache allocation failed ($($Matches[1])). Affected batches keep regular Native stereo."
        }
        return
    }
    if ($Line -notmatch 'Stock XR interval ms=') { return }
    # These are pre-overlay samples. Motion can trigger them; never treat
    # them as an OpenXR failure or interrupt the renderer.
    if (!$State.ReboundSeen -and $Line -match ' reboundL=(\d+) reboundR=(\d+) reboundBoth=(\d+) maxRebound=(\d+)\b' -and
        ([long]$Matches[1] + [long]$Matches[2] + [long]$Matches[3] -gt 0)) {
        $State.ReboundSeen=$true
        "Brightness: short reversal (left $($Matches[1]), right $($Matches[2]), both $($Matches[3]), max step $($Matches[4])). Check for flashes."
    }
    if (!$State.FlickerSeen -and $Line -match ' flickerL=(\d+) flickerR=(\d+) flickerBoth=(\d+)\b' -and
        ([long]$Matches[1] + [long]$Matches[2] + [long]$Matches[3] -gt 0)) {
        $State.FlickerSeen=$true
        "Brightness: alternating tiles (left $($Matches[1]), right $($Matches[2]), both $($Matches[3])). Motion can also cause this."
    }
    if (!$State.MatchedSplitSeen -and $Line -match ' matchedExposure=([1-9]\d*)\b') {
        $State.MatchedSplitSeen=$true
        "Brightness: corresponding scene details differ across eyes on $($Matches[1]) samples. Check the lighting."
    }
    if (!$State.SplitSeen -and ($Line -match ' unmatchedSplits=([1-9]\d*)\b' -or
        ($Line -notmatch ' unmatchedSplits=' -and $Line -match ' exposureSplit=([1-9]\d*)\b'))) {
        $State.SplitSeen=$true
        "Brightness: broad screen difference on $($Matches[1]) samples without reliable scene matches. Parallax is possible."
    }
    if ($Line -match ' menuOpens=(\d+) menuRequested=([01]) menuPairs=(\d+) menuQuadUploads=(\d+)\b') {
        $opened = [long]$Matches[1] -gt 0
        $requested = $Matches[2] -eq '1'
        $pairs = [long]$Matches[3]
        $uploads = [long]$Matches[4]
        if ($opened) { $State.MenuPaint = '' }
        if ($opened -or $requested -or $State.MenuWasOpen) {
            if ($pairs -and $State.MenuPaint -ne 'pair') {
                $State.MenuPaint = 'pair'
                if ($mono) {'Quick settings: drawn over the centered world (XR only).'}
                else {'Quick settings: drawn on a timely stereo pair (XR only).'}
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
            if ($mono) {'Right-click sampled on a centered world frame. Confirm the blue view visually.'}
            else {'Right-click sampled on both copies of a timely stereo pair. Confirm the blue view visually.'}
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
            'World timing: {0} ms without a fresh frame, above the 100 ms target. Check the runtime preview first.' -f [Math]::Round($gap / 1000, 1)
        }
    }
}

if (Get-Process DetroitBecomeHuman -ErrorAction SilentlyContinue) {throw 'Close the existing Detroit session first.'}
Confirm-DetroitClient
if ($Store -eq 'Epic') {
    if ((Get-Sha256 $exe) -cne $expectedEpic) {throw 'Epic executable changed. No game started.'}
} elseif ((Get-Sha256 $exe) -cne $expected) {throw 'Steam executable changed. No game started.'}
if ($sim) {
    [IO.Directory]::CreateDirectory($data) | Out-Null
    if ($SimulatorG2) {
        # Only this launch's simulator data directory. This is a raster test,
        # not a request to switch OpenXR runtime or emulate WMR optics.
        $settings=Join-Path $data 'settings.json'
        if (Test-Path -LiteralPath $settings) {throw 'Expected a new simulator directory.'}
        [IO.File]::WriteAllText($settings,'{"render_width":2472,"render_height":2416}',[Text.Encoding]::ASCII)
        Write-Host 'Simulator: G2 comparison, requesting 2472x2416 per eye.'
    }
}
else { [IO.Directory]::CreateDirectory($run) | Out-Null }
Write-Host "Log: $log"
if ($sim) { Write-Host 'To finish: press S in THIS console. Wait for the stopped message, then quit Detroit.' }
$game=$null
$change=$null
$restoreFailed=$false
$sessionError=$null
# Do not let another launcher adopt the temporary values as its baseline
# while the first game is starting or the previous one is restoring them.
$created=$false
$guard=[Threading.Mutex]::new($false,'Local\DetroitVR-GraphicsSession',[ref]$created)
if (!$created) {$guard.Dispose();throw 'Another DetroitVR session is active. Wait for its console to close.'}
try {
    if (Get-Process DetroitBecomeHuman -ErrorAction SilentlyContinue) {throw 'Detroit already started. No second launch.'}
    $fresh=Get-DetroitGraphicsPlan $graphics $SceneScale -TemporarySdr:$TemporarySdr
    if ($fresh.Blocked) {Write-Warning 'Detroit HDR was enabled during setup. Check your graphics settings.';exit 42}
    if (![string]::Equals($plan.Source.Text,$fresh.Source.Text,[StringComparison]::Ordinal)) {
        throw 'Detroit graphics changed during setup. Check the installation again.'
    }
    if ($SceneScale -eq 'Game' -and $native -and $fresh.Source.Scale -gt 1) {
        $vars['DETROITVR_SCENE_PERCENT']=[string][Math]::Round(100*$fresh.Source.Scale)
    }
    $change=Start-DetroitGraphics $fresh $run
    $startedUtc=[datetime]::UtcNow
    $game=[Diagnostics.Process]::Start($start)
    $seen=$false; $pair=$false; $taa=$false; $eyes=0; $paced=$false; $notice=$false; $checked=$false; $warnFrame=$false; $offset=0L; $partial=""; $stopping=$false; $stopped=$false; $warned=$false
    $deliveryState=@{}; $terminalStereoLoss=$false; $framing=""; $watch=[Diagnostics.Stopwatch]::StartNew()
    while (!$game.WaitForExit(750)) {
        # A finite simulator session can drain even without an interactive console.
        # Never close a game, touch saves or affect a physical runtime on timeout.
        if ($sim -and !$stopping -and (
            ($SimulatorSeconds -and $watch.Elapsed.TotalSeconds -ge $SimulatorSeconds) -or
            (Test-Path -LiteralPath "$data\stop-stock-xr.request") -or
            (![Console]::IsInputRedirected -and [Console]::KeyAvailable -and [Console]::ReadKey($true).Key -eq 'S'))) {
            [IO.File]::WriteAllText("$data\stop-stock-xr.request",'')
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
            if ($entry -match 'Observed Vulkan swapchain ') {
                $warning=Get-DetroitOutputWarning $entry $deliveryState
                if ($warning) {Write-Warning $warning}
            }
            if ($entry -match 'Native budget: requested=(\d+) selected=(\d+) heapMiB=(\d+) availableMiB=(\d+)') {
                $budget='Native startup: {0}p requested, {1}p selected, {2} MiB available.' -f $Matches[1],$Matches[2],$Matches[4]
                if ($Matches[1] -ne $Matches[2]) {Write-Warning $budget} else {Write-Host $budget}
            } elseif ($entry -match 'Texture filter: .* applied=([\d.]+) bias=([-\d.]+)') {
                if (!$deliveryState.FilterSeen) {
                    Write-Host ("Eligible texture sampler created: {0}x, mip bias {1}." -f $Matches[1],$Matches[2])
                    $deliveryState.FilterSeen=$true
                }
            } elseif ($entry -match '(Texture filter: .*using stock.*|OpenXR Reproject: no extra history allocation.*)') {
                Write-Warning $Matches[1]
            } elseif ($entry -match 'Native output: (.+using desktop resolution)') {
                Write-Warning $Matches[1]
            } elseif ($entry -match 'Native delivered: pair=\d+ depthEye=([1-9]\d*x[1-9]\d*) colorEye=\1 tile=([1-9]\d*x[1-9]\d*) xrLeft=(\d+x\d+) xrRight=(\d+x\d+)') {
                $observed="Native per eye: $($Matches[1]) rendered, $($Matches[2]) before XR resolve. XR L/R: $($Matches[3]) / $($Matches[4])."
                if ($observed -ne $deliveryState.NativeSize) {
                    Write-Host $observed
                    $deliveryState.NativeSize=$observed
                }
            }
            if ($entry -match 'OpenXR requires XR_KHR_|OpenXR refused:|OpenXR bridge initialization failed|Mono rejected|Mono.*rejected;|Mono settings accepted:|Native rejected this eye geometry|OpenXR HMD binding:|No compatible OpenXR|Missing or incompatible openxr_loader') {
                Write-Host $entry
            }
            if ($entry -match 'Stock XR interval ms=') {
                $visibility=Get-DetroitStockVisibility $entry $deliveryState
                if ($visibility -and !$terminalStereoLoss) {
                    $message=$entry.Substring(11,8)+' '+$visibility
                    if ($deliveryState.DarkMs) {Write-Warning $message} else {Write-Host $message}
                }
            }
            if ($entry -match 'Stock XR interval ms=|Native MV(?: batch)?:') {
                foreach ($observation in (Get-DetroitStockObservations $entry $deliveryState)) {
                    $message=$entry.Substring(11,8)+' '+$observation
                    if ($observation -match '^Brightness:|^Multiview: (cache|command tracking limit)') {Write-Warning $message}
                    else {Write-Host $message}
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
                    Write-Warning ($entry.Substring(11,8)+' Tracked view stopped: '+$why+'. Close Detroit and keep the log.')
                }
            }
            if ($entry -match 'Stock (dialogue|wide|full-field) framing requested|OpenXR recenter requested by ') {
                Write-Host ($entry.Substring(11,8)+' '+$entry.Substring(27))
            } elseif ($entry -match ($accepted+'\d+ .* framing=(fitted|wide|raw) resumed=(\d)')) {
                if ($framing -ne $Matches[1] -or $Matches[2] -eq '1') {
                    $framing=$Matches[1]
                    Write-Host ($entry.Substring(11,8)+" $Stereo accepted: $framing")
                    if ($mono) {
                        Write-Host 'Mono: two calibrated crops of one tracked view. No binocular scene depth.'
                    } elseif ($framing -eq "raw") {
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
            if (($sim -and $actual -notmatch 'Simulator') -or ($Mode -eq 'WMR' -and $actual.Trim() -ne 'Windows Mixed Reality Runtime') -or
                ($Mode -eq 'SteamVR' -and $actual.Trim() -notmatch '^SteamVR([/ ]|$)') -or
                (!$sim -and $actual -match 'Simulator')) {Write-Warning 'Unexpected runtime. Quit Detroit.'}
        }
        if (!$pair -and ($lines -match $accepted)) {
            $pair=$true;Write-Host "First $Stereo frame accepted. This does not confirm visual stability."
        }
        if (!$paced -and ($lines -match 'Stock XR delivery pacing: reserve camera first')) {
            $paced=$true; Write-Host 'World frame pacing active.'
        }
        if (!$taa) {
            if ($lines -match 'Stock AFR TAA submitted window=\d+ eye=0 current=[1-9]\d* native=0\b') {$eyes=$eyes -bor 1}
            if ($lines -match 'Stock AFR TAA submitted window=\d+ eye=1 current=[1-9]\d* native=0\b') {$eyes=$eyes -bor 2}
            if ($mono -and $eyes -eq 1) {$taa=$true;Write-Host 'Current-color dispatch confirmed for the centered source.'}
            if (!$mono -and !$native -and $eyes -eq 3) {$taa=$true;Write-Host 'Current-color dispatch confirmed for both eyes.'}
            if ($native -and $eyes -eq 1) {$taa=$true;Write-Host 'Current-color dispatch confirmed for the packed image.'}
        }
        if ($pair -and !$checked) {
            $world=@($lines -match 'Stock XR interval .* newAfrPairs=[1-9]\d*\b')
            if ($world.Length) {
                $checked=$true
                if (!$paced -or !($world -match ' deliveryBegins=[1-9]\d*\b')) {
                    Write-Warning 'Paced world frame handoff not confirmed. Stop and check the log.'
                } else {Write-Host 'Paced world frames logged. This cannot detect a flash inside the headset.'}
            }
        }
        if (!$taa -and !$notice -and ($lines -match 'Stock AFR TAA submitted window=(4|600) .* current=0 ')) {
            $notice=$true;Write-Warning 'No current-color dispatch confirmed yet. Do not assume the comparison is active.'
        }
        if ($sim -and ($lines -match 'Isolated simulator stopped')) {
            $stopping=$true
            $stopped=$true;Write-Host 'Simulator stopped. Quit Detroit normally.'
        }
    }
    if (!$seen -and $Store -eq 'Epic') {
        throw 'No OpenXR confirmation from the Epic game. The client may have launched a different process. Do not start a second copy.'
    }
    if (!$seen) { throw "Detroit exited before a runtime was confirmed. Check $log" }
    $failure=Get-DetroitExitIssue $game.ExitCode ([IO.Path]::GetDirectoryName($exe)) $startedUtc $terminalStereoLoss
    if ($failure) { throw "$failure Check $log" }
} catch {
    $sessionError=$_
} finally {
    try {
        if ($change) {
            if (($game -and !$game.HasExited) -or (Get-Process DetroitBecomeHuman -ErrorAction SilentlyContinue)) {
                throw 'Detroit is still running. Check settings after closing it.'
            }
            Restore-DetroitGraphics $change
        }
    } catch {
        $restoreFailed=$true
        Write-Warning "Could not restore temporary graphics: $_ Original: $($change.Backup)"
    } finally {
        if ($game) {$game.Dispose()}
        $guard.Dispose()
    }
}
if ($restoreFailed) {
    if ($sessionError) {Write-Warning $sessionError.Exception.Message}
    exit 43
}
if ($sessionError) {throw $sessionError}
