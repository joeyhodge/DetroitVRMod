# Check one no-save, single-checkpoint log. No GPU access or game launch.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Log,
    [switch]$RequireFidelityFX,
    [switch]$RequireMultiview,
    [switch]$RequireHud,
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
$invalid=0; $delivered=0; $maxGap=0; $worstTick=0; $worstUpload=0; $mv=@{}
$noFresh=0; $lastStep=0
$live=$false; $afterLight=0; $confirmed=$false
# A still-running launcher can open the log for append between reads.
$share=[IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete
$stream=[IO.File]::Open((Get-Item -LiteralPath $Log).FullName,'Open','Read',$share)
try {
  $reader=[IO.StreamReader]::new($stream)
  while ($null -ne ($line=$reader.ReadLine())) {
    if ($line -match 'Adaptive XR: reconstruction reduction step (\d+)') {
        $lastStep=[int]$Matches[1]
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
    if ($v.panels) {$live=$false; $confirmed=$false; $noFresh=0; continue}
    if ($v.newAfrPairs) {$live=$true}
    if (!$live) {continue}
    # Include intervals without a single fresh pair: discarding these hides
    # exactly the stalled-delivery failure this check is meant to catch.
    foreach ($key in 'ms','newAfrPairs','darkSample','expired','empty','gapMiss','spectatorGap',
        'flickerBoth','reboundBoth','coldRestarts',
        'guidedPairs','velocityPairs','fxPairs','fxFallback','hudComposite','hudPatches','dialogueHQ') {
        $sum[$key]+=[long]$v[$key]
    }
    if (!$v.newAfrPairs) {$noFresh+=$v.ms}
    # A stalled camera can end the run without ever logging a new gap.
    $maxGap=[Math]::Max([long]$maxGap,[long]$noFresh*1000)
    if ($v.newAfrPairs) {$noFresh=0}
    $maxGap=[Math]::Max([long]$maxGap,[long]$v.longestGapUs)
    $worstTick=[Math]::Max([long]$worstTick,[long]$v.maxTickUs)
    $worstUpload=[Math]::Max([long]$worstUpload,[long]$v.uploadGpuUs)
    if ($confirmed) {$afterLight+=$v.darkSample}
    if ($v.newAfrPairs -gt $v.darkSample) {$confirmed=$true}
  }
} finally {
    if ($reader) {$reader.Dispose()}
    $stream.Dispose()
}
if (!$sum.ms) {throw 'No complete, panel-free Native playback intervals.'}
[pscustomobject]@{
    Seconds=[Math]::Round($sum.ms/1000,2); Fresh=$sum.newAfrPairs
    PairsPerSecond=[Math]::Round($sum.newAfrPairs*1000/$sum.ms,2)
    MaxGapMs=$maxGap/1000; MaxIntervalUploadMs=$worstUpload/1000
    MaxCameraTickMs=$worstTick/1000; ColdRestarts=$sum.coldRestarts
    BrightnessFlagsBoth=$sum.flickerBoth; ReboundsBoth=$sum.reboundBoth
    Expired=$sum.expired; Empty=$sum.empty; DarkAfterOpening=$afterLight
    SpectatorHolds=$sum.spectatorGap; MissedHolds=$sum.gapMiss
    DeliveredSamples=$delivered; InvalidSizes=$invalid; Guided=$sum.guidedPairs
    Velocity=$sum.velocityPairs; FidelityFX=$sum.fxPairs; Fallback=$sum.fxFallback
    FidelityFXPercent=[Math]::Round(100.0*$sum.fxPairs/$sum.newAfrPairs,2)
    LastReductionStep=$lastStep
    HudPairs=$sum.hudComposite; Patches=$sum.hudPatches; Reader=$sum.dialogueHQ
    Guarded=$mv.gpuOk; GuardFallback=$mv.gpuFallback; CacheErrors=$mv.cacheErrors
    CacheLimit=$mv.cap; MultiSource=$mv.multiSource; Repacked=$mv.repacked
}
if ($invalid -or !$delivered) {throw 'Missing or inconsistent Native depth, color and eye tile dimensions.'}
if ($sum.ms -lt $Seconds*1000 -or $sum.newAfrPairs -le $sum.darkSample) {throw 'Too little visible playback.'}
if ($maxGap -ge 1000000 -or $sum.empty) {throw 'One-second delivery gap or empty submission.'}
if ($RequireFidelityFX -and (!$sum.fxPairs -or !$sum.velocityPairs)) {throw 'No guided FidelityFX pairs.'}
if ($RequireHud -and (!$sum.hudComposite -or !$sum.hudPatches)) {throw 'No full-resolution HUD replacement.'}
if ($RequireMultiview -and (!$mv.gpuOk -or $mv.cacheErrors)) {throw 'Missing GPU guard confirmations or cache error.'}
