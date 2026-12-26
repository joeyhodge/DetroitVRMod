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
    foreach ($pattern in '*.cmd','*.ps1','*.md','*.toml','*.exe','layers\*.txt','layers\*.json','layers\*.exe','layers\*.dll','licenses\*.txt') {
        $parent=Split-Path -Parent $pattern
        Copy-Item -Path (Join-Path $Bin $pattern) -Destination (Join-Path $copy $parent)
    }
    foreach ($name in 'Preferences-WMR.ini','Desktop.ini','detroitvr.log','layers\other.dll','licenses\other.txt') {
        Set-Content -LiteralPath (Join-Path $copy $name) -Value 'not for distribution'
    }
    $revision='1234567890abcdef'*4
    & $Tool -Bin $copy -OutDir $work -Revision $revision
    $zip=(Get-Item -Path "$work\*.zip").FullName
    $hash=(Test-Hash $zip)
    if ((Get-Content -LiteralPath "$zip.sha256") -notlike "$hash  *") {throw 'Digest mismatch'}
    $archive=[IO.Compression.ZipFile]::OpenRead($zip)
    try {
        if (!$archive.GetEntry('Build.json') -or !$archive.GetEntry('DetroitVRLauncher.exe') -or
            !$archive.GetEntry('Start-Mono.cmd')) {throw 'Missing metadata, GUI or Mono entry point'}
        if ($archive.Entries.FullName -match 'other\.|\.ini$|\.log$|\.pdb$|runs/') {throw 'Local file leaked'}
    } finally {$archive.Dispose()}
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
