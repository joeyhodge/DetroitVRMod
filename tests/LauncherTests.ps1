# Test the configured PowerShell functions without executing the launcher body.
param([Parameter(Mandatory=$true)][string]$Launcher)
$ErrorActionPreference='Stop'
$errors=$null
$ast=[Management.Automation.Language.Parser]::ParseFile($Launcher,[ref]$null,[ref]$errors)
if ($errors) {throw $errors[0]}
foreach ($name in 'New-DetroitLaunch','Get-DetroitStockTerminalIssue','Get-DetroitStockDeliveryIssue','Get-DetroitStockVisibility') {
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
$env:DETROITVR_STEAMVR='1'
$env:DETROITVR_OPENXR_MODE='Native'
$env:DETROITVR_PROFILE_ID='old'
$env:SIMXR_AUTOMATION_ONLY='1'
foreach ($Mode in 'SteamVR','OpenXR','WMR','Simulator') {
    $sim=$Mode -eq 'Simulator'
    if ($sim) {$runtime=Join-Path $PSScriptRoot 'openxr_simulator.json'}
    foreach ($renderer in 'Native','Synced','AFR') {
        $start=New-DetroitLaunch $renderer
        $v=$start.EnvironmentVariables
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
foreach($Resolve in 'Balanced','Temporal','Spatial','Off','Adaptive','Clarity') {
    foreach($renderer in 'Native','Synced','AFR') {
        $e=(New-DetroitLaunch $renderer).EnvironmentVariables
        if (($e['DETROITVR_ADAPTIVE_COLOR'] -eq '1') -ne ($Resolve -eq 'Adaptive') -or
            ($e['DETROITVR_CLARITY'] -eq '1') -ne ($Resolve -eq 'Clarity') -or
            ($e['DETROITVR_STABLE_COLOR'] -eq '1') -ne ($Resolve -in 'Adaptive','Balanced','Clarity','Temporal') -or
            ($e['DETROITVR_EXPAND_TILES'] -eq '1') -ne ($renderer -eq 'Native' -and $Resolve -in 'Adaptive','Balanced','Clarity','Spatial')) {
            throw "Incorrect color profile: $Resolve / $renderer"
        }
    }
}
if ($env:XR_RUNTIME_JSON -ne 'old.json') {throw 'Launcher changed its parent runtime'}

$state=@{}
$fade='Stock XR interval ms=2001 panels=0 newAfrPairs=59 matchedPairs=0 darkSample=59 equalRgbSample=59 empty=0'
$lit=$fade.Replace('Sample=59','Sample=0')
if (Get-DetroitStockDeliveryIssue $fade) {throw 'Brightness is not delivery failure'}
if ((Get-DetroitStockVisibility $fade $state) -notlike 'Dark opening*') {throw 'Missing opening notice'}
if (Get-DetroitStockVisibility $fade $state) {throw 'Repeated opening notice'}
if (!(Get-DetroitStockDeliveryIssue ($fade.Replace('empty=0','empty=1')))) {throw 'Hidden empty submission'}
if ((Get-DetroitStockVisibility $lit $state) -notlike 'Both eyes*') {throw 'Missing lit sample'}
if ((Get-DetroitStockVisibility $fade $state) -notlike 'Dark eye samples*') {throw 'Hidden subsequent dark samples'}
$state=@{}
1..4 | ForEach-Object {$notice=Get-DetroitStockVisibility $fade $state}
if ($notice -notlike 'Dark eye samples*') {throw 'Persistent darkness missed'}
if (!(Get-DetroitStockTerminalIssue 'OpenXR refused: runtime or headset changed after preflight')) {throw 'Lost startup failure'}
