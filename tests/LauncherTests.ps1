# Test the configured PowerShell functions without executing the launcher body.
param([Parameter(Mandatory=$true)][string]$Launcher)
$ErrorActionPreference='Stop'
$errors=$null
$ast=[Management.Automation.Language.Parser]::ParseFile($Launcher,[ref]$null,[ref]$errors)
if ($errors) {throw $errors[0]}
foreach ($name in 'New-DetroitChild','New-DetroitHeadsetProbe','Get-DetroitEpicLocations','Get-DetroitEpicInventory','Get-Sha256','Find-Detroit',
         'New-DetroitLaunch','Test-DetroitMultiview','Get-DetroitStockTerminalIssue','Get-DetroitStockDeliveryIssue','Get-DetroitStockVisibility','Get-DetroitStockObservations',
         'Get-DetroitExitIssue','Get-DetroitOutputWarning','Read-DetroitGraphics','Get-DetroitGraphicsPlan','Write-DetroitGraphics',
         'Start-DetroitGraphics','Restore-DetroitGraphics') {
    $fn=$ast.Find({param($n) $n -is [Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq $name},$false)
    if (!$fn) {throw "Missing launcher function: $name"}
    Set-Item -Path "Function:$name" -Value ($fn.Body.GetScriptBlock())
}

# Inherited launch options should affect neither the selected runtime nor
# the chosen renderer. No processes are started and no registry is needed.
$exe=Join-Path $PSScriptRoot 'fake.exe'
$bin=Join-Path $PSScriptRoot 'layers'
$profilePath=Join-Path $PSScriptRoot 'base.toml'
$layer=@{name='VK_LAYER_DETROIT_VR'}
$runtime=Join-Path $PSScriptRoot 'steamxr_win64.json'
$env:XR_RUNTIME_JSON='old.json'
$env:DETROITVR_WMR_SYNC='1'
$env:DETROITVR_WMR_MONO='1'
$env:DETROITVR_EPIC_SIMULATOR='Native'
$env:DETROITVR_EPIC_WMR='Native'
$env:DETROITVR_EPIC_OPENXR='Mono'
$env:DETROITVR_MONO_UI='1'
$env:DETROITVR_STEAMVR='1'
$env:DETROITVR_OPENXR_MODE='Native'
$env:DETROITVR_PROFILE_ID='old'
$env:SIMXR_AUTOMATION_ONLY='1'
$env:DETROITVR_MULTIVIEW='2'
$env:DETROITVR_WMR_MULTIVIEW='1'
$env:SteamAppId='foreign'
$env:SteamGameId='foreign'
$env:VK_INSTANCE_LAYERS='foreign'
$env:VK_LOADER_LAYERS_ENABLE='foreign'
$env:VK_LOADER_LAYERS_DISABLE='foreign'
$env:VK_LAYER_PATH='foreign'
$Store='Epic'
foreach ($Mode in 'OpenXR','SteamVR') {
    $probe=New-DetroitHeadsetProbe
    $probeVars=$probe.EnvironmentVariables
    if ($probe.FileName -ne "$bin\DetroitVRHeadset.exe" -or $probe.WorkingDirectory -ne $bin -or
        $probe.UseShellExecute -or !$probe.RedirectStandardOutput -or !$probe.RedirectStandardError -or
        ($probe.Arguments -eq '--steamvr') -ne ($Mode -eq 'SteamVR') -or
        ($probeVars['XR_RUNTIME_JSON'] -eq $runtime) -ne ($Mode -eq 'SteamVR') -or
        ($Mode -eq 'OpenXR' -and $probeVars['XR_RUNTIME_JSON'])) {throw "Wrong OpenXR probe route: $Mode"}
    foreach ($key in $probeVars.Keys) {
        if ($key -like 'DETROITVR_*' -or $key -like 'SIMXR_*' -or
            $key -in 'SteamAppId','SteamGameId','VK_INSTANCE_LAYERS','VK_LOADER_LAYERS_ENABLE',
                'VK_LOADER_LAYERS_DISABLE','VK_LAYER_PATH') {throw "Probe inherited $key"}
    }
}
try {
    $null=New-DetroitLaunch Native
    throw 'Unexpected Epic launch request'
} catch { if ($_.Exception.Message -notlike 'No Epic VR launch profile*') {throw} }
$Store='Steam'
if ($env:SteamAppId -ne 'foreign' -or $env:VK_INSTANCE_LAYERS -ne 'foreign') {
    throw 'Probe changed parent environment'
}
$fixture=Join-Path ([IO.Path]::GetTempPath()) ("DetroitVR Epic "+[guid]::NewGuid().ToString('N'))
$index=Join-Path $fixture 'LauncherInstalled.dat'
$journal=Join-Path $fixture 'installations.jsonl'
$fake=Join-Path $fixture 'DetroitBecomeHuman.exe'
$dat=Join-Path $fixture 'BigFile_PC.dat'
$idx=Join-Path $fixture 'BigFile_PC.idx'
$pending=Join-Path $fixture 'BigFile_PC.d13'
$marker=Join-Path $fixture '.egstore'
function Assert-EpicRejected([string]$path,[string]$why) {
    try {$null=Get-DetroitEpicInventory $index $path $journal} catch {
        if ($_.Exception.Message -notlike $why) {throw}
        return
    }
    throw "Expected Epic inventory failure: $why"
}
[IO.Directory]::CreateDirectory($fixture) | Out-Null
try {
    $entry=@{InstallLocation=$fixture;LaunchCommand='not used';AppName='not reported'}
    $data=@{InstallationList=@($entry)}
    $data | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $index -Encoding UTF8
    Assert-EpicRejected '' 'No registered*'
    foreach ($file in $fake,$dat,$idx) {[IO.File]::WriteAllText($file,'test')}
    [IO.Directory]::CreateDirectory($marker) | Out-Null
    $GameDir=$fixture
    try {
        $null=Find-Detroit
        throw 'Epic installation incorrectly selected for Steam'
    } catch {if ($_.Exception.Message -notlike 'The Steam override points*') {throw}}
    [IO.File]::WriteAllText($pending,'')
    Assert-EpicRejected '' 'Epic files are still*'
    [IO.File]::WriteAllText($pending,'finished')
    Assert-EpicRejected "$fixture-other" 'No registered*'
    if ((Get-DetroitEpicInventory $index '') -cne (Get-Sha256 $fake)) {throw 'Wrong Epic identity'}
    $data.InstallationList+=@($entry)
    $data | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $index -Encoding UTF8
    Assert-EpicRejected $fixture 'Ambiguous*'

    $record=@{installationId='test';platform='Windows';dir=$fixture;launchExecutable='DetroitBecomeHuman.exe';
              launchCommand='not used';complete=$false}
    $header='{"version":1,"entries":1}'
    $installing=$record|ConvertTo-Json -Compress
    $record.complete=$true
    $complete=$record|ConvertTo-Json -Compress
    @($header,$installing) | Set-Content -LiteralPath $journal -Encoding UTF8
    Assert-EpicRejected '' 'No registered*'
    Add-Content -LiteralPath $journal -Encoding UTF8 -Value $complete
    if ((Get-DetroitEpicInventory $index '' $journal) -cne (Get-Sha256 $fake)) {throw 'Wrong EGL v2 identity'}
    Assert-EpicRejected "$fixture-other" 'No registered*'
    foreach ($last in $installing,'{"installationId":"test"}',($complete.Replace('true','"false"'))) {
        @($header,$complete,$last) | Set-Content -LiteralPath $journal -Encoding UTF8
        Assert-EpicRejected '' 'No registered*'
        try {
            $null=Get-DetroitEpicInventory $index $fixture $journal -Manual
            throw 'Manual path ignored update/removal'
        } catch {if ($_.Exception.Message -notlike 'No registered*') {throw}}
    }
    [IO.File]::Delete($index)
    @($header) | Set-Content -LiteralPath $journal -Encoding UTF8
    if ((Get-DetroitEpicInventory $index $fixture $journal -Manual) -cne (Get-Sha256 $fake)) {throw 'Explicit folder not found'}
    if ((Get-DetroitEpicInventory $index $fixture '' -Manual) -cne (Get-Sha256 $fake)) {throw 'Explicit folder without client index not found'}
    @($header,$installing,$complete) | Set-Content -LiteralPath $journal -Encoding UTF8
    if ((Get-DetroitEpicInventory $index $fixture $journal) -cne (Get-Sha256 $fake)) {throw 'Missing EGL v2 only install'}
    $details=Get-DetroitEpicInventory $index $fixture $journal -Details
    if ($details.Path -ne $fake -or $details.Digest -ne (Get-Sha256 $fake)) {throw 'Wrong executable selected'}
    Add-Content -LiteralPath $journal -Encoding UTF8 -Value '{"incomplete":'
    Assert-EpicRejected '' 'Epic installation journal is unreadable*'
    $start=[DateTime]::UtcNow.AddSeconds(-5)
    if ((Get-DetroitExitIssue -1073741819 $fixture $start $false) -notlike '*0xC0000005*') {throw 'Missing exception status'}
    if (!(Get-DetroitExitIssue 0 $fixture $start $true)) {throw 'Recorder failure marked successful'}
    $report=Join-Path $fixture '01234567-890a-bcde-1234-0123456789ab.dmp'
    try {
        [IO.File]::WriteAllText($report,'test')
        if ((Get-DetroitExitIssue 0 $fixture $start $false) -notlike '*dump*') {throw 'Missed new dump'}
        if (Get-DetroitExitIssue 0 $fixture $start.AddMinutes(1) $false) {throw 'Old dump blocked launch'}
    } finally {[IO.File]::Delete($report)}
} finally {
    foreach ($file in $fake,$dat,$idx,$index,$journal,$pending) {[IO.File]::Delete($file)}
    if ([IO.Directory]::Exists($marker)) {[IO.Directory]::Delete($marker)}
    [IO.Directory]::Delete($fixture)
}
$Multiview='Off'
$Store='Epic'
$Mode='Simulator'
$sim=$true
$runtime=Join-Path $PSScriptRoot 'openxr_simulator.json'
$expectedEpic='test-only'
$epicInstall=[pscustomobject]@{Path=$exe;Digest=$expectedEpic}
foreach ($renderer in 'Native','Synced','AFR','Mono') {
    $start=New-DetroitLaunch $renderer
    $v=$start.EnvironmentVariables
    if ($v['SteamAppId'] -or $v['SteamGameId'] -or $v['DETROITVR_OPENXR_MODE'] -or $v['DETROITVR_EPIC_WMR'] -or
        $v['DETROITVR_EPIC_SIMULATOR'] -cne $renderer -or $v['XR_RUNTIME_JSON'] -ne $runtime -or
        $v['SIMXR_AUTOMATION_ONLY'] -ne '1' -or $v['VK_INSTANCE_LAYERS'] -ne $layer.name -or
        $v['DETROITVR_PREFERENCES'] -notlike '*\Preferences-Epic-Simulator.ini' -or
        $v['DETROITVR_LOG_PATH'] -notlike "*\runs\Epic-Simulator-$renderer-*\detroitvr.log" -or
        $start.FileName -ne $exe -or $start.Arguments) {throw "Wrong Epic simulator profile: $renderer"}
}
$Mode='WMR'
$sim=$false
$start=New-DetroitLaunch Native
$v=$start.EnvironmentVariables
if ($v['SteamAppId'] -or $v['SteamGameId'] -or $v['DETROITVR_OPENXR_MODE'] -or
    $v['DETROITVR_EPIC_SIMULATOR'] -or $v['SIMXR_AUTOMATION_ONLY'] -or $v['XR_RUNTIME_JSON'] -or
    $v['DETROITVR_WMR_NATIVE'] -ne '1' -or $v['DETROITVR_EPIC_WMR'] -cne 'Native' -or
    $v['DETROITVR_PREFERENCES'] -notlike '*\Preferences-Epic-WMR.ini' -or
    $v['DETROITVR_LOG_PATH'] -notlike '*\runs\Epic-WMR-Native-*\detroitvr.log' -or
    $start.FileName -ne $exe -or $start.Arguments) {throw 'Epic WMR isolation'}
foreach ($Mode in 'WMR','OpenXR','SteamVR') {
    $runtime=Join-Path $PSScriptRoot 'steamxr_win64.json'
    foreach ($renderer in 'Native','Synced','AFR','Mono') {
        $v=(New-DetroitLaunch $renderer).EnvironmentVariables
        if ($v['SteamAppId'] -or $v['SteamGameId'] -or $v['DETROITVR_EPIC_SIMULATOR'] -or
            $v['SIMXR_AUTOMATION_ONLY'] -or $v['DETROITVR_PROFILE_ID'] -or
            $v['DETROITVR_LOG_PATH'] -notlike "*\runs\Epic-$Mode-$renderer-*\detroitvr.log" -or
            ($v['XR_RUNTIME_JSON'] -eq $runtime) -ne ($Mode -eq 'SteamVR') -or
            ($v['DETROITVR_STEAMVR'] -eq '1') -ne ($Mode -eq 'SteamVR') -or
            ($v['DETROITVR_WMR_NATIVE'] -eq '1') -ne ($Mode -eq 'WMR' -and $renderer -eq 'Native') -or
            ($v['DETROITVR_WMR_SYNC'] -eq '1') -ne ($Mode -eq 'WMR' -and $renderer -eq 'Synced') -or
            ($v['DETROITVR_WMR_MONO'] -eq '1') -ne ($Mode -eq 'WMR' -and $renderer -eq 'Mono')) {
            throw "Wrong Epic routing: $Mode / $renderer"
        }
        if ($Mode -eq 'WMR') {
            if ($v['DETROITVR_OPENXR_MODE'] -or $v['DETROITVR_EPIC_OPENXR'] -or
                $v['DETROITVR_EPIC_WMR'] -cne $renderer) {throw "Invalid Epic WMR mode: $renderer"}
        } elseif ($v['DETROITVR_OPENXR_MODE'] -cne $renderer -or
            $v['DETROITVR_EPIC_OPENXR'] -cne $renderer -or $v['DETROITVR_EPIC_WMR']) {
            throw "Invalid Epic portable mode: $renderer"
        }
    }
}
$Mode='WMR'
$flat=(New-DetroitChild $exe).EnvironmentVariables
if ($flat.Keys -match '^(DETROITVR_|SIMXR_|VK_INSTANCE_LAYERS|SteamAppId|SteamGameId|XR_RUNTIME_JSON)') {
    throw 'Flat child inherited store or VR settings'
}
$NativeOutput='1440'
if ((New-DetroitLaunch Native).EnvironmentVariables['DETROITVR_NATIVE_OUTPUT'] -ne '1440') {throw 'Epic high resolution'}
$NativeOutput='Desktop'
$SceneScale='Game'
$Resolve='Balanced'
$Transfer='Auto'
$Multiview='On'
if ((New-DetroitLaunch Native).EnvironmentVariables['DETROITVR_WMR_MULTIVIEW'] -ne '1') {throw 'Epic WMR multiview'}
$Multiview='Off'
$epicInstall.Digest='changed'
try {
    $null=New-DetroitLaunch Native
    throw 'Unexpected Epic launch after file change'
} catch { if ($_.Exception.Message -notlike 'No Epic VR launch profile*') {throw} }
$Store='Steam'
foreach ($Mode in 'SteamVR','OpenXR','WMR','Simulator') {
    $sim=$Mode -eq 'Simulator'
    if ($sim) {$runtime=Join-Path $PSScriptRoot 'openxr_simulator.json'}
    foreach ($renderer in 'Native','Synced','AFR','Mono') {
        $MonoUI='Quad'
        $start=New-DetroitLaunch $renderer
        $v=$start.EnvironmentVariables
        if ($v['DETROITVR_MULTIVIEW'] -or $v['DETROITVR_WMR_MULTIVIEW']) {throw 'Inherited experimental multiview'}
        if ($v['DETROITVR_EPIC_WMR'] -or $v['DETROITVR_EPIC_SIMULATOR'] -or $v['DETROITVR_EPIC_OPENXR']) {throw 'Inherited Epic profile'}
        $MonoUI='Projection'
        $alternate=New-DetroitLaunch $renderer
        if ($v['DETROITVR_MONO_UI'] -or
            ($alternate.EnvironmentVariables['DETROITVR_MONO_UI'] -eq '1') -ne ($renderer -eq 'Mono') -or
            ($v['DETROITVR_WMR_MONO'] -eq '1') -ne ($Mode -eq 'WMR' -and $renderer -eq 'Mono') -or
            ($v['DETROITVR_SIMULATOR_REPEAT'] -eq 'mono') -ne ($sim -and $renderer -eq 'Mono')) {
            throw "Mono UI or runtime isolation: $Mode / $renderer"
        }
        $pinned=$Mode -eq 'SteamVR'
        $generic=$pinned -or $Mode -eq 'OpenXR'
        if ($start.UseShellExecute -or $v['DETROITVR_PROFILE_ID'] -or $v['DETROITVR_EPIC_SIMULATOR'] -or
            $v['SteamAppId'] -ne '1222140' -or $v['SteamGameId'] -ne '1222140' -or
            $v['VK_LAYER_PATH'] -ne $bin -or $v['VK_INSTANCE_LAYERS'] -ne $layer.name -or
            ($v['DETROITVR_STEAMVR'] -eq '1') -ne $pinned -or
            ($v['SIMXR_AUTOMATION_ONLY'] -eq '1') -ne $sim -or
            ($v['DETROITVR_WMR_SYNC'] -eq '1') -ne ($Mode -eq 'WMR' -and $renderer -eq 'Synced') -or
            ($v['DETROITVR_WMR_NATIVE'] -eq '1') -ne ($Mode -eq 'WMR' -and $renderer -eq 'Native')) {
            throw "Mixed runtime routes: $Mode / $renderer"
        }
        if ($pinned -or $sim) {
            if ($v['XR_RUNTIME_JSON'] -ne $runtime) {throw "Wrong manifest: $Mode"}
        } elseif ($v['XR_RUNTIME_JSON']) {throw "Leaked manifest: $Mode"}
        if ($generic) {
            if ($v['DETROITVR_OPENXR_MODE'] -cne $renderer) {throw "Wrong renderer: $renderer"}
        } elseif ($v['DETROITVR_OPENXR_MODE']) {throw "Leaked renderer: $Mode"}
    }
}
$env:DETROITVR_CLARITY='1'
$env:DETROITVR_REPROJECT='1'
$env:DETROITVR_TEXTURES='4'
$env:DETROITVR_BUDGET_HZ='60'
$BudgetHz='90'
foreach ($filter in 'Game','AF8','AF16','Fine','FinePlus') {
    $Textures=$filter
    $e=(New-DetroitLaunch Native).EnvironmentVariables
    if ([string]$e['DETROITVR_TEXTURES'] -ne @{Game='';AF8='1';AF16='2';Fine='3';FinePlus='4'}[$filter]) {
        throw "Incorrect texture preset: $filter"
    }
}
$Textures='Game'
foreach($Resolve in 'Edge','Reconstruct','FidelityFX') {
    $e=(New-DetroitLaunch 'Native').EnvironmentVariables
    $useHistory=$Resolve -ne 'Edge'
    if (($e['DETROITVR_FIDELITYFX'] -eq '1') -ne ($Resolve -eq 'FidelityFX')) {throw 'FidelityFX opt-in'}
    if ($e['DETROITVR_RECONSTRUCTION'] -ne $(if ($useHistory) {'2'} else {'1'}) -or
        $e['DETROITVR_EXPAND_TILES'] -ne '1' -or ($e['DETROITVR_STABLE_COLOR'] -eq '1') -ne $useHistory -or
        ($e['DETROITVR_ADAPTIVE_COLOR'] -eq '1') -ne $useHistory) { throw "Invalid Native preset: $Resolve" }
}
foreach($Resolve in 'Balanced','Temporal','Spatial','Off','Adaptive','Clarity','Reproject') {
    foreach($renderer in 'Native','Synced','AFR','Mono') {
        $e=(New-DetroitLaunch $renderer).EnvironmentVariables
        if (($e['DETROITVR_ADAPTIVE_COLOR'] -eq '1') -ne ($Resolve -in 'Adaptive','Reproject') -or
            ($e['DETROITVR_REPROJECT'] -eq '1') -ne ($Resolve -eq 'Reproject') -or
            [string]$e['DETROITVR_BUDGET_HZ'] -ne $(if ($Resolve -in 'Adaptive','Reproject') {'90'} else {''}) -or
            ($e['DETROITVR_CLARITY'] -eq '1') -ne ($Resolve -in 'Clarity','Reproject') -or
            ($e['DETROITVR_STABLE_COLOR'] -eq '1') -ne ($Resolve -in 'Adaptive','Balanced','Clarity','Temporal','Reproject') -or
            ($e['DETROITVR_EXPAND_TILES'] -eq '1') -ne ($renderer -eq 'Native' -and $Resolve -in 'Adaptive','Balanced','Clarity','Spatial','Reproject')) {
            throw "Incorrect color profile: $Resolve / $renderer"
        }
    }
}
if ($env:XR_RUNTIME_JSON -ne 'old.json') {throw 'Launcher changed its parent runtime'}

$env:DETROITVR_SCENE_PERCENT='180'
foreach ($SceneScale in 'Game','110','120','125','150') {
    foreach ($renderer in 'Native','Synced','AFR','Mono') {
        $e=(New-DetroitLaunch $renderer).EnvironmentVariables
        if ($SceneScale -eq 'Game') {
            if ($e['DETROITVR_SCENE_PERCENT']) {throw 'Inherited scene scale'}
        } elseif ($e['DETROITVR_SCENE_PERCENT'] -ne $SceneScale) {throw 'Missing scene scale'}
    }
}
$ProbeOnly=$true
if ((New-DetroitLaunch Native).EnvironmentVariables['DETROITVR_SCENE_PERCENT']) {throw 'Probe inherited scene scale'}
$ProbeOnly=$false
$SceneScale='Game'
$env:DETROITVR_NATIVE_OUTPUT='1440'
foreach($NativeOutput in 'Desktop','1296','1440','1620','1800','2160','1512','1728') {
    foreach($renderer in 'Native','Synced','AFR','Mono') {
        $e=(New-DetroitLaunch $renderer).EnvironmentVariables
        if ($renderer -eq 'Native' -and $NativeOutput -ne 'Desktop') {
            if ($e['DETROITVR_NATIVE_OUTPUT'] -ne $NativeOutput -or $e['DETROITVR_SCENE_PERCENT']) {
                throw 'Incorrect Native output selection'
            }
        } elseif($e['DETROITVR_NATIVE_OUTPUT']) {throw 'Inherited Native output'}
    }
}
$ProbeOnly=$true
if ((New-DetroitLaunch Native).EnvironmentVariables['DETROITVR_NATIVE_OUTPUT']) {throw 'Probe inherited Native output'}
$savedResolve=$Resolve
$Resolve='Reconstruct'
$FullHud=$true
$env:DETROITVR_FULL_HUD='1'
$env:DETROITVR_PERF_PROFILE='Performance'
foreach ($PerformanceProfile in 'Quality','Performance') {
    $ProbeOnly=$true
    $e=(New-DetroitLaunch Native).EnvironmentVariables
    if ($e['DETROITVR_FULL_HUD'] -or $e['DETROITVR_PERF_PROFILE']) {throw 'Probe inherited filter options'}
    $ProbeOnly=$false
    $e=(New-DetroitLaunch Native).EnvironmentVariables
    if ($e['DETROITVR_FULL_HUD'] -ne '1' -or $e['DETROITVR_PERF_PROFILE'] -ne $PerformanceProfile) {throw 'Missing filter options'}
}
$FullHud=$false
$PerformanceProfile='Auto'
$e=(New-DetroitLaunch Native).EnvironmentVariables
if ($e['DETROITVR_FULL_HUD'] -or $e['DETROITVR_PERF_PROFILE']) {throw 'Inherited filter options'}
$Resolve=$savedResolve
$NativeOutput='Desktop'
$ProbeOnly=$false
$SceneScale='Game'
foreach ($Multiview in 'On','Audit') {
    $expected=if ($Multiview -eq 'On') {'2'} else {'1'}
    $e=(New-DetroitLaunch Native).EnvironmentVariables
    if ($e['DETROITVR_MULTIVIEW'] -ne $expected -or $e['DETROITVR_WMR_MULTIVIEW']) {throw 'Incorrect simulator multiview scope'}
    if ((New-DetroitLaunch Synced).EnvironmentVariables['DETROITVR_MULTIVIEW']) {throw 'Multiview leaked to Synced'}
    $sim=$false
    if ((New-DetroitLaunch Native).EnvironmentVariables['DETROITVR_MULTIVIEW']) {throw 'Multiview leaked to headset'}
    $sim=$true
    $ProbeOnly=$true
    if ((New-DetroitLaunch Native).EnvironmentVariables['DETROITVR_MULTIVIEW']) {throw 'Multiview leaked to probe'}
    $ProbeOnly=$false
    $NativeOutput='1800'
    if ((New-DetroitLaunch Native).EnvironmentVariables['DETROITVR_MULTIVIEW']) {throw 'Multiview leaked to Ultra+'}
    foreach ($NativeOutput in '1512','1728') {
        if ((New-DetroitLaunch Native).EnvironmentVariables['DETROITVR_MULTIVIEW'] -ne $expected) {throw 'Simulator Wide not armed'}
    }
    $NativeOutput='Desktop'
}
$Mode='WMR'; $sim=$false; $Resolve='Balanced'; $Transfer='Auto'; $Multiview='On'
$e=(New-DetroitLaunch Native).EnvironmentVariables
if ($e['DETROITVR_WMR_MULTIVIEW'] -ne '1' -or $e['DETROITVR_MULTIVIEW'] -or $e['XR_RUNTIME_JSON'] -or
    $e['DETROITVR_WMR_NATIVE'] -ne '1' -or $e['DETROITVR_NATIVE_OUTPUT'] -or $e['DETROITVR_SCENE_PERCENT'] -or
    $e['DETROITVR_GPU_COPY'] -ne '1' -or $e['DETROITVR_STABLE_COLOR'] -ne '1' -or $e['DETROITVR_EXPAND_TILES'] -ne '1') {
    throw 'Incorrect WMR Desktop scope'
}
foreach ($renderer in 'Ask','Synced','Mono','AFR') {
    if (Test-DetroitMultiview $renderer) {throw "Experimental WMR accepted $renderer"}
}
foreach ($bad in @(@{Mode='OpenXR'},@{Mode='SteamVR'},@{ProbeOnly=$true},@{Multiview='Audit'},
                   @{Multiview='Off'},@{NativeOutput='1620'},@{SceneScale='110'},@{Resolve='Reproject'},@{Transfer='Host'})) {
    & {
        foreach ($key in $bad.Keys) {Set-Variable -Name $key -Value $bad[$key]}
        if (Test-DetroitMultiview Native) {throw "Unexpected WMR scope: $key"}
        $rejected=(New-DetroitLaunch Native).EnvironmentVariables
        if ($rejected['DETROITVR_WMR_MULTIVIEW'] -or $rejected['DETROITVR_MULTIVIEW']) {throw "Bad child environment: $key"}
    }
}
foreach ($NativeOutput in '1296','1440') {
    $e=(New-DetroitLaunch Native).EnvironmentVariables
    $expected=if($NativeOutput -eq '1296'){'Q'}else{'U'}
    if ($e['DETROITVR_WMR_MULTIVIEW'] -ne $expected -or $e['DETROITVR_NATIVE_OUTPUT'] -ne $NativeOutput) {
        throw 'Missing matched WMR output scope'
    }
}
$NativeOutput='Desktop'
$Mode='Simulator';$sim=$true;$Multiview='Off'
$SampleAtlas=$true
if ((New-DetroitLaunch Native).EnvironmentVariables['DETROITVR_SAMPLE_ATLAS'] -ne '1' -or
    (New-DetroitLaunch Synced).EnvironmentVariables['DETROITVR_SAMPLE_ATLAS']) {throw 'Incorrect simulator sample scope'}
$sim=$false
if ((New-DetroitLaunch Native).EnvironmentVariables['DETROITVR_SAMPLE_ATLAS']) {throw 'Leaked atlas samples into a headset run'}
$SampleAtlas=$false
$tmp=Join-Path ([IO.Path]::GetTempPath()) ("DetroitVR-scale-"+[guid]::NewGuid().ToString('N'))
[IO.Directory]::CreateDirectory($tmp)|Out-Null
$path=Join-Path $tmp 'GraphicOptions.JSON'
$backup=Join-Path $tmp 'GraphicOptions.before.json'
try {
    $text='{"GRAPHIC_OPTIONS":{"VIDEO_OPTIONS":{ "RESOLUTION_SCALING": 1.000, "VSYNC":false},"OTHER":1.000}}'+[Environment]::NewLine
    $bom=[Text.UTF8Encoding]::new($true)
    [IO.File]::WriteAllText($path,$text,$bom)
    $bytes=[Convert]::ToBase64String([IO.File]::ReadAllBytes($path))
    if ((Start-DetroitGraphics (Get-DetroitGraphicsPlan $path Game) $tmp) -or [IO.File]::Exists($backup)) {throw 'Default changed graphics'}
    $change=Start-DetroitGraphics (Get-DetroitGraphicsPlan $path 120) $tmp
    if ((Read-DetroitGraphics $path).Scale -ne 1.2 -or
        [Convert]::ToBase64String([IO.File]::ReadAllBytes($backup)) -cne $bytes) {throw 'Invalid scale or backup'}
    if (Start-DetroitGraphics (Get-DetroitGraphicsPlan $path 120) $tmp) {throw 'Redundant setting write'}
    Restore-DetroitGraphics $change
    if ([Convert]::ToBase64String([IO.File]::ReadAllBytes($path)) -cne $bytes) {throw 'Round-trip changed unrelated bytes'}
    $newText=$text.Replace('false','true')
    [IO.File]::WriteAllText($path,$newText.Replace(': 1.000',': 1.200'))
    Restore-DetroitGraphics $change
    if ([IO.File]::ReadAllText($path) -cne $newText) {throw 'Lost unrelated graphics change'}
    [IO.File]::WriteAllText($path,$text.Replace('1.000','1.4'))
    Restore-DetroitGraphics $change
    if ((Read-DetroitGraphics $path).Scale -ne 1.4) {throw 'Overrode a game-side scale adjustment'}
    foreach ($bad in @('{}','{"RESOLUTION_SCALING":1}', $text.Replace('1.000','2.5'),
                       $text.Replace('1.000','"1.2"'), $text.Replace('OTHER','RESOLUTION_SCALING'))) {
        [IO.File]::WriteAllText($path,$bad)
        $refused=$false
        try {Get-DetroitGraphicsPlan $path 120|Out-Null} catch {$refused=$true}
        if (!$refused) {throw "Accepted invalid graphics settings: $bad"}
    }
    [IO.File]::Delete($backup)
    $early=$text.Replace('"RESOLUTION_SCALING"','"HDR":true, "RESOLUTION_SCALING"')
    $late=$text.Replace('"VSYNC"','"HDR":true, "VSYNC"')
    foreach ($source in $early,$late) {
        [IO.File]::WriteAllText($path,$source,$bom)
        $bytes=[Convert]::ToBase64String([IO.File]::ReadAllBytes($path))
        $blocked=Get-DetroitGraphicsPlan $path 120
        if (!$blocked.Blocked -or $blocked.Edits.Count) {throw 'HDR allowed without consent'}
        $refused=$false
        try {Start-DetroitGraphics $blocked $tmp} catch {$refused=$true}
        $plan=Get-DetroitGraphicsPlan $path 120 -TemporarySdr
        if (!$refused -or $plan.Blocked -or $plan.Edits.Count -ne 2 -or [IO.File]::Exists($backup) -or
            [Convert]::ToBase64String([IO.File]::ReadAllBytes($path)) -cne $bytes) {throw 'Preflight changed HDR'}
        $change=Start-DetroitGraphics $plan $tmp
        $live=$source.Replace('true','false').Replace(': 1.000',': 1.20')
        if ([IO.File]::ReadAllText($path) -cne $live -or
            [Convert]::ToBase64String([IO.File]::ReadAllBytes($backup)) -cne $bytes) {throw 'Combined edit corrupted file'}
        Restore-DetroitGraphics $change
        if ([Convert]::ToBase64String([IO.File]::ReadAllBytes($path)) -cne $bytes) {throw 'Combined restore not byte exact'}
        # Simulate Detroit reformatting and editing a different option during play.
        [IO.File]::WriteAllText($path,$live.Replace('1.20','1.2000').Replace('"VSYNC":false','"VSYNC":true'))
        Restore-DetroitGraphics $change
        if ([IO.File]::ReadAllText($path) -cne $source.Replace('"VSYNC":false','"VSYNC":true')) {throw 'Lost user vsync'}
        [IO.File]::WriteAllText($path,$live.Replace('1.20','1.50'))
        Restore-DetroitGraphics $change
        if (!(Read-DetroitGraphics $path).Hdr -or (Read-DetroitGraphics $path).Scale -ne 1.5) {throw 'Scale edit blocked HDR restore'}
        [IO.File]::Delete($backup)
    }
    [IO.File]::WriteAllText($path,$late)
    $change=Start-DetroitGraphics (Get-DetroitGraphicsPlan $path Game -TemporarySdr) $tmp
    if ([IO.File]::ReadAllText($path) -cne $late.Replace('true','false')) {throw 'Temporary SDR changed another key'}
    [IO.File]::Delete($backup)
    if ((Start-DetroitGraphics (Get-DetroitGraphicsPlan $path Game -TemporarySdr) $tmp) -or
        [IO.File]::Exists($backup)) {throw 'Already SDR should do nothing'}
    Restore-DetroitGraphics $change
    if ([IO.File]::ReadAllText($path) -cne $late) {throw 'Did not restore HDR'}
    $nonstandard=$late.Replace('1.000','0.60')
    [IO.File]::WriteAllText($path,$nonstandard)
    $change=Start-DetroitGraphics (Get-DetroitGraphicsPlan $path Game -TemporarySdr) $tmp
    Restore-DetroitGraphics $change
    if ([IO.File]::ReadAllText($path) -cne $nonstandard) {throw 'SDR disturbed an unrecognized scene scale'}
    [IO.File]::Delete($backup)
    [IO.File]::WriteAllText($path,$late)
    $stale=Get-DetroitGraphicsPlan $path Game -TemporarySdr
    [IO.File]::WriteAllText($path,$early)
    $refused=$false
    try {Start-DetroitGraphics $stale $tmp} catch {$refused=$true}
    if (!$refused -or [IO.File]::ReadAllText($path) -cne $early) {throw 'Replaced externally changed file'}
    foreach ($bad in @($text,$late.Replace('true','"true"'),$late.Replace('true','1'),$late.Replace('true','null'),
                       $late.Replace('VSYNC','HDR'),$text.Replace('OTHER','HDR').Replace('"HDR":1.000','"HDR":true'))) {
        [IO.File]::WriteAllText($path,$bad)
        $refused=$false
        try {Get-DetroitGraphicsPlan $path Game -TemporarySdr|Out-Null} catch {$refused=$true}
        if (!$refused) {throw 'Accepted missing, ambiguous or malformed HDR setting'}
    }
} finally {
    foreach($file in $backup,$path) {if([IO.File]::Exists($file)){Remove-Item -LiteralPath $file}}
    [IO.Directory]::Delete($tmp)
}

$display=@{}
$gameOutput='Observed Vulkan swapchain 2560x1440 format='
if ((Get-DetroitOutputWarning ($gameOutput+'44 usage=23') $display) -or
    !(Get-DetroitOutputWarning ($gameOutput+'64 usage=23') $display) -or
    (Get-DetroitOutputWarning 'OpenXR stereo swapchains created format=50' $display) -or
    (Get-DetroitOutputWarning ($gameOutput+'64 usage=23') $display) -or
    (Get-DetroitOutputWarning ($gameOutput+'44 usage=23') $display) -or
    !(Get-DetroitOutputWarning ($gameOutput+'58 usage=23 colorSpace=0') $display)) {throw 'Incorrect game output warning'}

$state=@{}
$mono=$false
$fade='Stock XR interval ms=2001 panels=0 newAfrPairs=59 matchedPairs=0 darkSample=59 equalRgbSample=59 empty=0'
$lit=$fade.Replace('Sample=59','Sample=0')
if (Get-DetroitStockDeliveryIssue $fade) {throw 'Brightness is not delivery failure'}
if ((Get-DetroitStockVisibility $fade $state) -notlike 'Dark opening*') {throw 'Missing opening notice'}
if (Get-DetroitStockVisibility $fade $state) {throw 'Repeated opening notice'}
if (!(Get-DetroitStockDeliveryIssue ($fade.Replace('empty=0','empty=1')))) {throw 'Hidden empty submission'}
$stall=$lit+' longestGapUs=1037547 deliveryMaxEndUs=928363'
if ((Get-DetroitStockDeliveryIssue $stall) -notlike '*1038 ms*handoff*928 ms') {throw 'Missing runtime handoff timing'}
if ((Get-DetroitStockDeliveryIssue ($lit+' longestGapUs=1037547 deliveryMaxEndUs=2500')) -like '*handoff*') {throw 'Misattributed frame gap'}
if ((Get-DetroitStockVisibility $lit $state) -notlike 'Both eyes*') {throw 'Missing lit sample'}
if ((Get-DetroitStockVisibility $fade $state) -notlike 'Dark eye samples*') {throw 'Hidden subsequent dark samples'}
$state=@{}
1..4 | ForEach-Object {$notice=Get-DetroitStockVisibility $fade $state}
if ($notice -notlike 'Dark eye samples*') {throw 'Persistent darkness missed'}
$state=@{}
$quiet='Stock XR interval ms=2000 panels=0 recovery=0 tileTriples=20 reboundL=0 reboundR=0 reboundBoth=0 maxRebound=28 flickerL=0 flickerR=0 flickerBoth=0 exposureSplit=0'
if (Get-DetroitStockObservations $quiet $state) {throw 'Unexpected visual alert'}
$lights=$quiet.Replace('reboundR=0','reboundR=1').Replace('flickerBoth=0','flickerBoth=2').Replace('exposureSplit=0','exposureSplit=10')
$alerts=@(Get-DetroitStockObservations $lights $state)
if ($alerts.Count -ne 3 -or $alerts[0] -notlike '*right 1*' -or $alerts[1] -notlike '*both 2*' -or
    $alerts[2] -notlike '*10 samples*' -or (Get-DetroitStockObservations $lights $state)) {throw 'Incorrect visual alerts'}
$raw=$quiet.Replace('exposureSplit=0','exposureSplit=10')
if (Get-DetroitStockObservations "$raw matchedExposure=0 unmatchedSplits=0" @{}) {throw 'Parallax reported as exposure'}
$checks=@{}
if ((Get-DetroitStockObservations "$raw matchedExposure=0 unmatchedSplits=3" $checks) -notlike '*3 samples without*') {
    throw 'Uncertain matches need a separate warning'
}
if ((Get-DetroitStockObservations "$quiet matchedExposure=2 unmatchedSplits=0" $checks) -notlike '*scene details*2 samples*') {
    throw 'Matched alert hidden by an earlier inconclusive sample'
}
$guard='Native MV batch: opaque cap=0 cacheErrors=0 gpuOk=28 gpuFallback=0 poolCap=1'
if (@(Get-DetroitStockObservations $guard $state).Count -ne 2 -or (Get-DetroitStockObservations $guard $state)) {
    throw 'Missing or duplicate guard/cache notice'
}
$limited=$guard.Replace(' cap=0',' cap=24')
if ((Get-DetroitStockObservations $limited $state) -notlike '*cache capacity reached*24*Native stereo*') {
    throw 'Cache capacity must be distinct from tracking and allocation failures'
}
$failure=$limited.Replace('cacheErrors=0','cacheErrors=1')
if ((Get-DetroitStockObservations $failure $state) -notlike '*allocation failed*' -or
    (Get-DetroitStockObservations $failure $state)) {
    throw 'Capacity suppressed a later allocation failure or the failure was repeated'
}
$mono=$true
$one=$fade.Replace('darkSample=59','darkSample=0')
if ((Get-DetroitStockVisibility $one @{}) -notlike 'Centered source*') {throw 'Expected equal Mono samples'}
$stats=$one.Replace('panels=0','panels=0 recovery=0')+' longestGapUs=170000 menuOpens=1 menuRequested=1 menuPairs=57 menuQuadUploads=0 rmbPairs=4'
$out=(Get-DetroitStockObservations $stats @{}) -join ' '
if ($out -notmatch 'Quick settings.*centered' -or $out -notmatch 'Right-click sampled' -or
    $out -notmatch '170 ms' -or $out -match 'stereo') {throw "Wrong Mono diagnostics: $out"}
if (!(Get-DetroitStockTerminalIssue 'OpenXR refused: runtime or headset changed after preflight')) {throw 'Lost startup failure'}
