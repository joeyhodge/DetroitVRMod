param([string]$Bin,[string]$Tool)
$ErrorActionPreference='Stop'
function Test-Hash([string]$Path) {
    $sha=[Security.Cryptography.SHA256]::Create()
    try {return [BitConverter]::ToString($sha.ComputeHash([IO.File]::ReadAllBytes($Path))).Replace('-','')}
    finally {$sha.Dispose()}
}
$work=Join-Path ([IO.Path]::GetTempPath()) ('DetroitVR-pack-'+[Guid]::NewGuid().ToString('N'))
$temp=New-Item -ItemType Directory -Path $work
try {
    # A fresh, disposable directory also exercises a package path containing spaces.
    $copy=Join-Path $work 'bin test'
    New-Item -ItemType Directory -Path $copy | Out-Null
    foreach ($sub in 'layers','licenses') {New-Item -ItemType Directory -Path "$copy\$sub" | Out-Null}
    foreach ($pattern in '*.cmd','*.ps1','*.md','*.toml','*.exe','Series.txt','layers\*.txt','layers\*.json','layers\*.exe','layers\*.dll','licenses\*.txt') {
        $parent=Split-Path -Parent $pattern
        Copy-Item -Path (Join-Path $Bin $pattern) -Destination (Join-Path $copy $parent)
    }
    foreach ($name in 'Preferences-WMR.ini','Desktop.ini','detroitvr.log','layers\other.dll','licenses\other.txt') {
        Set-Content -LiteralPath (Join-Path $copy $name) -Value 'not for distribution'
    }
    $revision='1234567890abcdef'*4
    & $Tool -Bin $copy -OutDir $work -Revision $revision
    $zip=(Get-Item -Path "$work\*.zip").FullName
    $series=(Get-Content -LiteralPath "$copy\Series.txt" -Raw).Trim()
    if ((Split-Path $zip -Leaf) -cne "DetroitVR-$series-win64-$($revision.Substring(0,12)).zip") {throw 'Wrong release name'}
    $hash=(Test-Hash $zip)
    if ((Get-Content -LiteralPath "$zip.sha256") -notlike "$hash  *") {throw 'Digest mismatch'}
    $archive=[IO.Compression.ZipFile]::OpenRead($zip)
    try {
        if (!$archive.GetEntry('Build.json') -or !$archive.GetEntry('DetroitVRLauncher.exe') -or
            !$archive.GetEntry('Start-Mono.cmd')) {throw 'Missing metadata, GUI or Mono entry point'}
        $reader=[IO.StreamReader]::new($archive.GetEntry('Build.json').Open())
        try {$meta=$reader.ReadToEnd() | ConvertFrom-Json} finally {$reader.Dispose()}
        if ($meta.series -cne $series -or $meta.revision -cne $revision) {throw 'Wrong release metadata'}
        if ($archive.Entries.FullName -match 'other\.|\.ini$|\.log$|\.pdb$|runs/') {throw 'Local file leaked'}
    } finally {$archive.Dispose()}
    Set-Content -LiteralPath "$copy\Series.txt" -Value 'r144-invalid'
    $failed=$false
    try {& $Tool -Bin $copy -OutDir $work -Revision $revision} catch {$failed=$_.Exception.Message -match 'series'}
    if (!$failed -or (Test-Hash $zip) -ne $hash) {throw 'Invalid series accepted or changed good archive'}
    Set-Content -LiteralPath "$copy\Series.txt" -Value $series
    Add-Content -LiteralPath "$copy\detroitvr.toml" -Value 'changed'
    $failed=$false
    try {& $Tool -Bin $copy -OutDir $work -Revision $revision} catch {$failed=$_.Exception.Message -match 'profile'}
    if (!$failed -or (Test-Hash $zip) -ne $hash) {throw 'Accepted invalid profile or changed good archive'}
} finally {
    $resolved=(Resolve-Path -LiteralPath $temp.FullName).Path
    if ($resolved -eq $work -and (Split-Path $resolved -Leaf) -match '^DetroitVR-pack-[a-f0-9]{32}$') {
        Remove-Item -LiteralPath $resolved -Force -Recurse
    }
}
