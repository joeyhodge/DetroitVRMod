# Test the configured PowerShell functions without executing the launcher body.
param([Parameter(Mandatory=$true)][string]$Launcher)
$ErrorActionPreference='Stop'
$errors=$null
$ast=[Management.Automation.Language.Parser]::ParseFile($Launcher,[ref]$null,[ref]$errors)
if ($errors) {throw $errors[0]}
foreach ($name in 'New-DetroitLaunch','Test-DetroitMultiview','Get-DetroitStockTerminalIssue','Get-DetroitStockDeliveryIssue','Get-DetroitStockVisibility','Get-DetroitStockObservations',
         'Read-DetroitSceneScale','Write-DetroitSceneScale','Start-DetroitSceneScale','Restore-DetroitSceneScale') {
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
$env:DETROITVR_MONO_UI='1'
$env:DETROITVR_STEAMVR='1'
$env:DETROITVR_OPENXR_MODE='Native'
$env:DETROITVR_PROFILE_ID='old'
$env:SIMXR_AUTOMATION_ONLY='1'
$env:DETROITVR_MULTIVIEW='2'
$env:DETROITVR_WMR_MULTIVIEW='1'
$Multiview='Off'
foreach ($Mode in 'SteamVR','OpenXR','WMR','Simulator') {
    $sim=$Mode -eq 'Simulator'
    if ($sim) {$runtime=Join-Path $PSScriptRoot 'openxr_simulator.json'}
    foreach ($renderer in 'Native','Synced','AFR','Mono') {
        $MonoUI='Quad'
        $start=New-DetroitLaunch $renderer
        $v=$start.EnvironmentVariables
        if ($v['DETROITVR_MULTIVIEW'] -or $v['DETROITVR_WMR_MULTIVIEW']) {throw 'Inherited experimental multiview'}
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
        if ($start.UseShellExecute -or $v['DETROITVR_PROFILE_ID'] -or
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
foreach($NativeOutput in 'Desktop','1296','1440','1620','1800','2160') {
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
                   @{Multiview='Off'},@{NativeOutput='1296'},@{SceneScale='110'},@{Resolve='Reproject'},@{Transfer='Host'})) {
    & {
        foreach ($key in $bad.Keys) {Set-Variable -Name $key -Value $bad[$key]}
        if (Test-DetroitMultiview Native) {throw "Unexpected WMR scope: $key"}
        $rejected=(New-DetroitLaunch Native).EnvironmentVariables
        if ($rejected['DETROITVR_WMR_MULTIVIEW'] -or $rejected['DETROITVR_MULTIVIEW']) {throw "Bad child environment: $key"}
    }
}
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
    if ((Start-DetroitSceneScale $path Game $tmp) -or [IO.File]::Exists($backup)) {throw 'Default changed graphics'}
    $change=Start-DetroitSceneScale $path 120 $tmp
    if ((Read-DetroitSceneScale $path).Scale -ne 1.2 -or
        [Convert]::ToBase64String([IO.File]::ReadAllBytes($backup)) -cne $bytes) {throw 'Invalid scale or backup'}
    if (Start-DetroitSceneScale $path 120 $tmp) {throw 'Redundant setting write'}
    Restore-DetroitSceneScale $change
    if ([Convert]::ToBase64String([IO.File]::ReadAllBytes($path)) -cne $bytes) {throw 'Round-trip changed unrelated bytes'}
    $newText=$text.Replace('false','true')
    [IO.File]::WriteAllText($path,$newText.Replace(': 1.000',': 1.200'))
    Restore-DetroitSceneScale $change
    if ([IO.File]::ReadAllText($path) -cne $newText) {throw 'Lost unrelated graphics change'}
    [IO.File]::WriteAllText($path,$text.Replace('1.000','1.4'))
    Restore-DetroitSceneScale $change
    if ((Read-DetroitSceneScale $path).Scale -ne 1.4) {throw 'Overrode a game-side scale adjustment'}
    foreach ($bad in @('{}','{"RESOLUTION_SCALING":1}', $text.Replace('1.000','2.5'),
                       $text.Replace('1.000','"1.2"'), $text.Replace('OTHER','RESOLUTION_SCALING'))) {
        [IO.File]::WriteAllText($path,$bad)
        $refused=$false
        try {Read-DetroitSceneScale $path|Out-Null} catch {$refused=$true}
        if (!$refused) {throw "Accepted invalid graphics settings: $bad"}
    }
} finally {
    foreach($file in $backup,$path) {if([IO.File]::Exists($file)){Remove-Item -LiteralPath $file}}
    [IO.Directory]::Delete($tmp)
}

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
$mono=$true
$one=$fade.Replace('darkSample=59','darkSample=0')
if ((Get-DetroitStockVisibility $one @{}) -notlike 'Centered source*') {throw 'Expected equal Mono samples'}
$stats=$one.Replace('panels=0','panels=0 recovery=0')+' longestGapUs=170000 menuOpens=1 menuRequested=1 menuPairs=57 menuQuadUploads=0 rmbPairs=4'
$out=(Get-DetroitStockObservations $stats @{}) -join ' '
if ($out -notmatch 'Quick settings.*centered' -or $out -notmatch 'Right-click sampled' -or
    $out -notmatch '170 ms' -or $out -match 'stereo') {throw "Wrong Mono diagnostics: $out"}
if (!(Get-DetroitStockTerminalIssue 'OpenXR refused: runtime or headset changed after preflight')) {throw 'Lost startup failure'}
