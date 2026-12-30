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
    $prepared=Inspect ($base+@('Native atlas pipelines: warmReady=4 needsCompile=0 over10ms=1',
        'Stock XR interval ms=2000 panels=1 prepQueued=9 prepDone=8 prepShared=3 prepHit=8 prepMiss=2 prepSlow=1',
        "$left bindReady=3 bindJoined=2 bindClaimed=1 prepDone=1 workerCompileUs=72000 firstBindUs=11300 gpuWaitUs=7050 gpuHits=2 gpuNaps=8 prepHit=3 prepHelpers=1 prepSlow=2"))
    if ($prepared.MaxWorkerMs -ne 72 -or $prepared.MaxFirstBindMs -ne 11.3 -or
        $prepared.FirstReady -ne 3 -or $prepared.Built -ne 9 -or $prepared.Duplicates -ne 3 -or
        $prepared.WarmReady -ne 11 -or $prepared.NeedsCompile -ne 2 -or $prepared.SlowCompiles -ne 4 -or
        $prepared.HelperStarts -ne 1 -or $prepared.GpuWaitMs -ne 7.05) {throw 'Pipeline wait accounting failed.'}
    Inspect ($base+@('Stock XR interval ms=2000 panels=1 prepFailed=1',$left)) '*background pipeline*'
    $warm=Inspect ($base+@('Native pipeline cache: ready=1 prewarmBytes=32768',
        'Native atlas pipelines: privateCalls=52 defaultCalls=347 privateBackoff=1 over10ms=4 warmReady=32 needsCompile=26',
        'Native depth guard: samples=204 accepted=201 floorSamples=8 floorConfirmed=5 floorLifts=4',
        'Adaptive XR: reconstruction reduction step 2 target=1908x1512 halfRow=1',
        'Adaptive XR: reconstruction reduction step 2 target=1626x1512 halfRow=0',
        ($left+' fxPairs=96 fxRows=87 mirrorExcluded=3 effectExcluded=5')))
    if ($warm.PrewarmBytes -ne 32768 -or $warm.CompileBackoff -ne 1 -or $warm.DriverCalls -ne 347 -or
        $warm.MirrorProtected -ne 3 -or $warm.EffectsProtected -ne 5 -or $warm.FloorSamples -ne 8 -or
        $warm.WarmReady -ne 32 -or $warm.NeedsCompile -ne 26 -or $warm.FloorConfirmed -ne 5 -or $warm.FloorLifts -ne 4 -or
        $warm.GuardDepthAccepted -ne 201 -or $warm.FidelityRows -ne 87 -or $warm.RowReductions -ne 1 -or
        $warm.LastReductionStep -ne 2 -or $warm.RowPromotions -or $warm.HalfRow) {throw 'Wrong cache or row diagnostics'}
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
