# Exercise the replay gates without a runtime, headset or installed game.
$ErrorActionPreference='Stop'
$check=Join-Path $PSScriptRoot '..\tools\Test-NativeReplay.ps1'
$path=[IO.Path]::GetTempFileName()
function Inspect([string[]]$rows,[string]$expected='') {
    [IO.File]::WriteAllLines($path,$rows)
    try {
        $report=& $check -Log $path -RequireCacheReuse -CheckEyeBalance -Seconds 1
    } catch {
        if (!$expected -or $_.Exception.Message -notlike $expected) {throw}
        return
    }
    if ($expected) {throw "Unexpected pass: $expected"}
    return $report
}
try {
    $frame='Native delivered: pair=8 depthEye=1344x1512 colorEye=1344x1512 tile=1344x1512 xrLeft=1626x1512'
    $batch='Native MV batch: depth gpuOk=4 cacheErrors=0 cap=24 frameHits=3'
    $base=@($frame,$batch)
    $left='Stock XR interval ms=2000 panels=0 newAfrPairs=106 flickerL=1 flickerR=0'
    $right=$left.Replace('flickerL=1 flickerR=0','flickerL=0 flickerR=3')
    $four=@($right)*4
    $budget=Inspect ($base+($left+' localUseMiB=4000 localBudgetMiB=7000')+($right+' localUseMiB=2400 localBudgetMiB=5100'))
    if ($budget.MinLocalMarginMiB -ne 2700 -or $budget.PeakLocalUseMiB -ne 4000 -or $budget.MinLocalBudgetMiB -ne 5100) {
        throw 'Compare usage and budget from the same interval'
    }
    $ok=Inspect ($base+$four+$left+$four)
    if ($null -ne $ok.MinLocalMarginMiB) {throw 'Missing VRAM telemetry is not a zero budget'}
    if ($ok.LongestBrightnessBiasMs -ne 8000 -or $ok.CacheLimit -ne 24 -or $ok.FrameHits -ne 3) {
        throw 'Alternating eye brightness or benign cache pressure misclassified'
    }
    Inspect ($base+$four+$right) 'Persistent one-eye*'
    Inspect ($base+@($left)*5) 'Persistent one-eye*'
    Inspect ($base+$left+$left.Replace('Pairs=106','Pairs=0')) 'One-second delivery*'
    Inspect ($base+$right.Replace('flickerR','unused')) 'Missing per-eye*'
    Inspect @($frame,$batch.Replace('frameHits=3','frameHits=0'),$left) 'No complete multiview*'
    Inspect @($frame,$batch.Replace('cacheErrors=0','cacheErrors=1'),$left) 'Missing GPU guard*'
} finally {
    Remove-Item -LiteralPath $path
}
