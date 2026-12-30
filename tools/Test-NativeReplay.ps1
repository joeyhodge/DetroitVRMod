# Check one no-save, single-checkpoint log. No GPU access or game launch.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Log,
    [switch]$RequireFidelityFX,
    [switch]$RequireMultiview,
    [switch]$RequireCacheReuse,
    [switch]$CheckEyeBalance,
    [switch]$RequireHud,
    [ValidateRange(0,100000)][int]$FirstIntervals=0,
    [ValidateRange(1,600)][int]$Seconds=20
)
$ErrorActionPreference='Stop'
function Fields([string]$line) {
    $v=@{}
    foreach ($part in [regex]::Matches($line,' (\w+)=(\d+)\b')) {
        $v[$part.Groups[1].Value]=[long]$part.Groups[2].Value
    }
    return $v
}

$sum=@{}
$intervals=0
$invalid=0; $delivered=0; $maxGap=0; $worstTick=0; $worstUpload=0; $mv=@{}
$noFresh=0; $lastStep=0
$entry=0L; $admission=0L; $promotions=0; $reductions=0
$gameCompile=0L; $packedCompile=0L; $mvCompile=0L
$live=$false; $afterLight=0; $confirmed=$false
$deferCount=0; $restoreCount=0
$pipeline=@{}; $driver=@{}; $guard=@{}; $halfRow=0; $rowReductions=0; $rowPromotions=0
$imbalance=0; $longestImbalance=0; $side=0; $eyeSamples=0
$peakUse=$null; $minBudget=$null; $minMargin=$null
# A still-running launcher can open the log for append between reads.
$share=[IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete
$stream=[IO.File]::Open((Get-Item -LiteralPath $Log).FullName,'Open','Read',$share)
try {
  $reader=[IO.StreamReader]::new($stream)
  while ($null -ne ($line=$reader.ReadLine())) {
    if ($line -match 'Native pipeline cache:') {$driver=Fields $line; continue}
    if ($line -match 'Native atlas pipelines:') {$pipeline=Fields $line; continue}
    if ($line -match 'Native depth guard:') {$guard=Fields $line; continue}
    if ($line -match 'Adaptive XR: retaining enlarged world') {++$deferCount; continue}
    if ($line -match 'Adaptive XR: restored full-size HUD') {++$restoreCount; continue}
    if ($line -match 'Adaptive XR: reconstruction reduction step (\d+)') {
        $step=[int]$Matches[1]
        $half=[int](Fields $line).halfRow
        if ($step -lt $lastStep) {++$promotions}
        if ($step -gt $lastStep) {++$reductions}
        if ($step -eq 2 -and $lastStep -eq 2) {
            if ($half -lt $halfRow) {++$rowReductions}
            if ($half -gt $halfRow) {++$rowPromotions}
        }
        $lastStep=$step; $halfRow=$half
        continue
    }
    if ($line -match 'Native delivered: pair=') {
        if ($line -notmatch ' depthEye=(\d+)x(\d+) colorEye=\1x\2 tile=\1x\2 ' -or
            [long]$Matches[1] -lt 1 -or [long]$Matches[1] -gt 8192 -or
            [long]$Matches[2] -lt 1 -or [long]$Matches[2] -gt 16384) {
            ++$invalid
        } else {++$delivered}
        continue
    }
    if ($line -match 'Native MV batch:') {
        $mv=Fields $line
        continue
    }
    if ($line -notmatch 'Stock XR interval ms=') {continue}
    $v=Fields $line
    if ($v.panels) {$live=$false; $confirmed=$false; $noFresh=0; $imbalance=0; continue}
    if ($v.newAfrPairs) {$live=$true}
    if (!$live) {continue}
    # The driver budget can change mid-run. Compare concurrent pairs of
    # measurements, not the peak usage from one interval with another's budget.
    if ($v.localBudgetMiB -and $v.ContainsKey('localUseMiB')) {
        $margin=$v.localBudgetMiB-$v.localUseMiB
        if ($null -eq $minMargin -or $margin -lt $minMargin) {$minMargin=$margin}
        if ($null -eq $peakUse -or $v.localUseMiB -gt $peakUse) {$peakUse=$v.localUseMiB}
        if ($null -eq $minBudget -or $v.localBudgetMiB -lt $minBudget) {$minBudget=$v.localBudgetMiB}
    }
    # The rejected viewport experiment passed guard and dark checks, but
    # oscillations kept recurring in one eye after the camera settled.
    if ($v.ContainsKey('flickerL') -and $v.ContainsKey('flickerR')) {++$eyeSamples}
    $bias=[long]$v.flickerL-[long]$v.flickerR
    if (!$v.newAfrPairs -or !$bias) {$imbalance=0}
    else {
        if ($side -ne [Math]::Sign($bias)) {$imbalance=0}
        $side=[Math]::Sign($bias)
        $imbalance+=$v.ms
        $longestImbalance=[Math]::Max([long]$longestImbalance,[long]$imbalance)
    }
    # Include intervals without a single fresh pair: discarding these hides
    # exactly the stalled-delivery failure this check is meant to catch.
    foreach ($key in 'ms','newAfrPairs','darkSample','expired','empty','gapMiss','spectatorGap',
        'flickerL','flickerR','flickerBoth','reboundBoth','coldRestarts','warmReturns','monitorIsolated','monitorBridge',
        'gapIdentity','gapSlot','gapBusy','spectatorMiss','mirrorExcluded','effectExcluded',
        'guidedPairs','velocityPairs','fxPairs','fxRows','fxFallback','hudComposite','hudPatches','dialogueHQ') {
        $sum[$key]+=[long]$v[$key]
    }
    if (!$v.newAfrPairs) {$noFresh+=$v.ms}
    # A stalled camera can end the run without ever logging a new gap.
    $maxGap=[Math]::Max([long]$maxGap,[long]$noFresh*1000)
    if ($v.newAfrPairs) {$noFresh=0}
    $maxGap=[Math]::Max([long]$maxGap,[long]$v.longestGapUs)
    $worstTick=[Math]::Max([long]$worstTick,[long]$v.maxTickUs)
    $entry=[Math]::Max($entry,[long]$v.entryGapUs)
    $admission=[Math]::Max($admission,[long]$v.admissionUs)
    $gameCompile=[Math]::Max($gameCompile,[long]$v.gameCompileUs)
    $packedCompile=[Math]::Max($packedCompile,[long]$v.packedCompileUs)
    $mvCompile=[Math]::Max($mvCompile,[long]$v.mvCompileUs)
    $worstUpload=[Math]::Max([long]$worstUpload,[long]$v.uploadGpuUs)
    if ($confirmed) {$afterLight+=$v.darkSample}
    if ($v.newAfrPairs -gt $v.darkSample) {$confirmed=$true}
    ++$intervals
    if ($FirstIntervals -and $intervals -ge $FirstIntervals) {break}
  }
} finally {
    if ($reader) {$reader.Dispose()}
    $stream.Dispose()
}
if (!$sum.ms -or $intervals -lt $FirstIntervals) {throw 'Not enough complete, panel-free Native playback intervals.'}
[pscustomobject]@{
    Seconds=[Math]::Round($sum.ms/1000,2); Fresh=$sum.newAfrPairs
    PairsPerSecond=[Math]::Round($sum.newAfrPairs*1000/$sum.ms,2)
    MaxGapMs=$maxGap/1000; MaxIntervalUploadMs=$worstUpload/1000
    MaxCameraTickMs=$worstTick/1000; ColdRestarts=$sum.coldRestarts
    MaxEntryGapMs=$entry/1000; MaxAdmissionMs=$admission/1000; WarmReturns=$sum.warmReturns
    MaxGameCompileMs=$gameCompile/1000; MaxPackedCompileMs=$packedCompile/1000; MaxMvCompileMs=$mvCompile/1000
    PrewarmBytes=$driver.prewarmBytes; PrivateCalls=$pipeline.privateCalls; DriverCalls=$pipeline.defaultCalls
    WarmReady=$pipeline.warmReady; NeedsCompile=$pipeline.needsCompile; WarmPauses=$pipeline.warmPauses
    MirrorProtected=$sum.mirrorExcluded; EffectsProtected=$sum.effectExcluded
    CompileBackoff=$pipeline.privateBackoff; SlowCompiles=$pipeline.over10ms; GuardDepthAccepted=$guard.accepted
    FloorSamples=$guard.floorSamples; FloorConfirmed=$guard.floorConfirmed; FloorLifts=$guard.floorLifts
    BrightnessFlagsLeft=$sum.flickerL; BrightnessFlagsRight=$sum.flickerR
    BrightnessFlagsBoth=$sum.flickerBoth; ReboundsBoth=$sum.reboundBoth
    LongestBrightnessBiasMs=$longestImbalance
    Expired=$sum.expired; Empty=$sum.empty; DarkAfterOpening=$afterLight
    SpectatorHolds=$sum.spectatorGap; MissedHolds=$sum.gapMiss
    MonitorIsolated=$sum.monitorIsolated; MonitorBridge=$sum.monitorBridge
    IdentityMiss=$sum.gapIdentity; SlotMiss=$sum.gapSlot; BusyMiss=$sum.gapBusy; SpectatorMiss=$sum.spectatorMiss
    DeliveredSamples=$delivered; InvalidSizes=$invalid; Guided=$sum.guidedPairs
    Velocity=$sum.velocityPairs; FidelityFX=$sum.fxPairs; FidelityRows=$sum.fxRows; Fallback=$sum.fxFallback
    FidelityFXPercent=[Math]::Round(100.0*$sum.fxPairs/$sum.newAfrPairs,2)
    LastReductionStep=$lastStep; Promotions=$promotions; Reductions=$reductions
    HalfRow=$halfRow; RowPromotions=$rowPromotions; RowReductions=$rowReductions
    HudPairs=$sum.hudComposite; Patches=$sum.hudPatches; Reader=$sum.dialogueHQ
    Guarded=$mv.gpuOk; GuardFallback=$mv.gpuFallback; CacheErrors=$mv.cacheErrors
    CacheLimit=$mv.cap; MultiSource=$mv.multiSource; Repacked=$mv.repacked
    HudDeferrals=$deferCount; HudRestores=$restoreCount
    FrameHits=$mv.frameHits; Clipped=$mv.clipped; CopyBypass=$mv.copyBypass
    EstimatedBypassMiB=$mv.bypassMiB; DepthBatches=$mv.depthBatches; ColorBatches=$mv.opaqueBatches
    PeakCacheMiB=$mv.peakMiB; StablePacked=$mv.stablePacked
    CacheLimitMiB=$mv.limitMiB; CacheCeilingMiB=$mv.ceilingMiB; CacheGrows=$mv.grow; CacheTrims=$mv.trim
    CompactOpaque=$mv.compact; CompactMiB=$mv.compactMiB; CompactHeld=$mv.compactHeld
    CacheAllocations=$mv.allocations; CacheEvictions=$mv.evictions; TrackingLimit=$mv.poolCap
    PeakLocalUseMiB=$peakUse; MinLocalBudgetMiB=$minBudget; MinLocalMarginMiB=$minMargin
}
if ($invalid -or !$delivered) {throw 'Missing or inconsistent Native depth, color and eye tile dimensions.'}
if ($sum.ms -lt $Seconds*1000 -or $sum.newAfrPairs -le $sum.darkSample) {throw 'Too little visible playback.'}
if ($maxGap -ge 1000000 -or $sum.empty) {throw 'One-second delivery gap or empty submission.'}
if ($RequireFidelityFX -and (!$sum.fxPairs -or !$sum.velocityPairs)) {throw 'No guided FidelityFX pairs.'}
if ($RequireHud -and (!$sum.hudComposite -or !$sum.hudPatches)) {throw 'No full-resolution HUD replacement.'}
if (($RequireMultiview -or $RequireCacheReuse) -and (!$mv.gpuOk -or $mv.cacheErrors)) {throw 'Missing GPU guard confirmations or cache error.'}
if ($RequireCacheReuse -and !$mv.frameHits) {throw 'No complete multiview framebuffers reused.'}
if ($CheckEyeBalance -and $eyeSamples -ne $intervals) {throw 'Missing per-eye brightness counters.'}
if ($CheckEyeBalance -and $longestImbalance -ge 10000) {throw 'Persistent one-eye brightness imbalance. Inspect both eye images.'}
