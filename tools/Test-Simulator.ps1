# Standalone synthetic transport test. Never starts Detroit or changes the active runtime.
[CmdletBinding()]
param(
    [string]$Build='build',
    [string]$Manifest=$env:DETROITVR_SIMULATOR_MANIFEST,
    [string]$SdkBin="$env:VULKAN_SDK\Bin",
    [switch]$CpuSync,
    [switch]$Clarity,
    [switch]$Reproject
)
$ErrorActionPreference='Stop'
if (!$Manifest -or (Split-Path $Manifest -Leaf) -ine 'openxr_simulator.json') {
    throw 'Pass the portable openxr_simulator.json path, not a headset manifest.'
}
$runtime=(Get-Item -LiteralPath $Manifest).FullName
$exe=Get-Item -LiteralPath "$Build\Release\DetroitVROpenXRTransportSmoke.exe"
$layer=Get-Item -LiteralPath "$SdkBin\VkLayer_khronos_validation.json"
$root=New-Item -ItemType Directory -Path (Join-Path $Build ('xr-check-'+[Guid]::NewGuid().ToString('N')))
Write-Host "Simulator validation logs: $($root.FullName)"
foreach ($binding in 'current','legacy') {
    foreach ($mode in 'Native','Synced','AFR','Mono') {
        $dir=New-Item -ItemType Directory -Path (Join-Path $root.FullName "$binding-$mode")
        $start=[Diagnostics.ProcessStartInfo]::new($exe.FullName)
        $start.WorkingDirectory=$exe.DirectoryName
        $start.UseShellExecute=$false
        $start.CreateNoWindow=$true
        $start.RedirectStandardOutput=$true
        $start.RedirectStandardError=$true
        $start.Arguments='"'+$runtime+'"'
        if ($binding -eq 'legacy') {$start.Arguments+=' --legacy-rgba'}
        $start.Arguments+=" --stock-resolve $mode"
        $vars=$start.EnvironmentVariables
        foreach ($name in @($vars.Keys)) {
            if ($name -like 'DETROITVR_*' -or $name -like 'SIMXR_*' -or $name -like 'VK_LAYER*' -or
                $name -like 'VK_LOADER_*' -or $name -in 'XR_ENABLE_API_LAYERS','XR_API_LAYER_PATH','VK_ADD_LAYER_PATH') {
                $vars.Remove($name)
            }
        }
        $vars['XR_RUNTIME_JSON']=$runtime
        $vars['SIMXR_DATA_DIR']=$dir.FullName
        $vars['SIMXR_AUTOMATION_ONLY']='1'
        if ($CpuSync) {$vars['SIMXR_VK_NO_TIMELINE']='1'}
        if ($Clarity -or $Reproject) {$vars['DETROITVR_CLARITY']='1'}
        if ($Reproject) {$vars['DETROITVR_REPROJECT']='1'}
        $vars['VK_INSTANCE_LAYERS']='VK_LAYER_KHRONOS_validation'
        $vars['VK_LAYER_PATH']=$layer.DirectoryName
        $vars['VK_LAYER_VALIDATE_SYNC']='1'
        $vars['VK_LOADER_DEBUG']='layer'
        $p=[Diagnostics.Process]::Start($start)
        try {
            $out=$p.StandardOutput.ReadToEndAsync()
            $err=$p.StandardError.ReadToEndAsync()
            if (!$p.WaitForExit(45000)) {
                $p.Kill()
                throw "Timed out: $binding $mode"
            }
            if (!$out.Wait(3000) -or !$err.Wait(3000)) {throw "Output not closed: $binding $mode"}
            $text=$out.Result+[Environment]::NewLine+$err.Result
            [IO.File]::WriteAllText("$($dir.FullName)\transport.log",$text)
            if ($p.ExitCode -or $text -notmatch 'Inserted device layer "VK_LAYER_KHRONOS_validation"' -or
                $text -match 'VUID-|SYNC-HAZARD|Validation Error' -or
                $text -notmatch "Simulator stock: $mode accepted=60 " -or
                ($CpuSync -and $text -notmatch 'Simulator fence: CPU fallback')) {
                throw "Transport or validation failed: $($dir.FullName)\transport.log"
            }
            Write-Host "$binding $mode : 60 accepted frames; $([regex]::Match($text,'Simulator fence: [^\r\n]+').Value)"
        } finally {$p.Dispose()}
    }
}
