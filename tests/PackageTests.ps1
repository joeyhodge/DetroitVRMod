param([string]$Bin,[string]$Tool,[string]$Fixture)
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
    foreach ($pattern in '*.cmd','*.md','*.toml','*.exe','Series.txt','layers\*.txt','layers\*.json','layers\*.exe','layers\*.dll','licenses\*.txt') {
        $parent=Split-Path -Parent $pattern
        Copy-Item -Path (Join-Path $Bin $pattern) -Destination (Join-Path $copy $parent)
    }
    foreach ($name in 'Preferences-WMR.ini','Preferences-Epic-WMR.ini','Desktop.ini','Desktop-Epic.ini','Installation.ini','detroitvr.log','layers\other.dll','licenses\other.txt') {
        Set-Content -LiteralPath (Join-Path $copy $name) -Value 'not for distribution'
    }
    Set-Content -LiteralPath "$copy\Launch.ps1" -Value 'throw "Stale script ran"'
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
            !$archive.GetEntry('Start-Mono.cmd') -or !$archive.GetEntry('DetroitVRSession.exe')) {throw 'Missing native entry point'}
        if ($archive.Entries.FullName -match '\.ps1$|Fixture\.exe$') {throw 'Development files packaged'}
        $reader=[IO.StreamReader]::new($archive.GetEntry('Build.json').Open())
        try {$meta=$reader.ReadToEnd() | ConvertFrom-Json} finally {$reader.Dispose()}
        if ($meta.series -cne $series -or $meta.revision -cne $revision) {throw 'Wrong release metadata'}
        $reader=[IO.StreamReader]::new($archive.GetEntry('QuickStart.html').Open())
        try {$guide=$reader.ReadToEnd()} finally {$reader.Dispose()}
        if (!$guide.Contains('href="Controls.md"') -or !$archive.GetEntry('Controls.md') -or
            $guide -match '@GUIDE@|<script|src="(?!data:image/)|https?://' -or
            $guide -notmatch 'shader compilation' -or $guide -notmatch 'Already on but not tracking') {
            throw 'Quick start has a missing step, broken link or external dependency'
        }
        $images=[regex]::Matches($guide,'<img src="data:image/(png|jpeg);base64,([^"]+)"[^>]* alt="[^"]+"')
        if ($images.Count -ne 6) {throw 'Expected six illustrated steps with alt text'}
        foreach ($step in 'DetroitVRLauncher.exe','DetroitVRSession.exe','No PowerShell',
            'OpenXR controllers for settings','Also control Detroit (experimental)',
            'L3','R3','0.8 s','Hand drag gain','Inspect ray gain','Aim guide') {
            if (!$guide.Contains($step)) {throw "Missing quick start instruction: $step"}
        }
        foreach ($link in [regex]::Matches($guide,'href="#([^"]+)"')) {
            $anchor='name="'+$link.Groups[1].Value+'"'
            if (!$guide.Contains($anchor)) {throw "Broken quick start link: $anchor"}
        }
        foreach ($image in $images) {
            $bytes=[Convert]::FromBase64String($image.Groups[2].Value)
            $magic=if ($image.Groups[1].Value -eq 'png') {'89-50-4E-47'} else {'FF-D8-FF'}
            if (![BitConverter]::ToString($bytes,0,4).StartsWith($magic)) {throw 'Invalid guide screenshot'}
        }
        if ($archive.Entries.FullName -match 'other\.|\.ini$|\.log$|\.pdb$|runs/') {throw 'Local file leaked'}
    } finally {$archive.Dispose()}
    Set-Content -LiteralPath "$copy\Series.txt" -Value 'r144-invalid'
    $failed=$false
    try {& $Tool -Bin $copy -OutDir $work -Revision $revision} catch {$failed=$_.Exception.Message -match 'series'}
    if (!$failed -or (Test-Hash $zip) -ne $hash) {throw 'Invalid series accepted or changed good archive'}
    Set-Content -LiteralPath "$copy\Series.txt" -Value 'r99999'
    $failed=$false
    try {& $Tool -Bin $copy -OutDir $work -Revision $revision} catch {$failed=$_.Exception.Message -match 'Mismatched launcher'}
    if (!$failed -or (Test-Hash $zip) -ne $hash) {throw 'Accepted mixed launcher releases'}
    Set-Content -LiteralPath "$copy\Series.txt" -Value $series
    Add-Content -LiteralPath "$copy\detroitvr.toml" -Value 'changed'
    $failed=$false
    try {& $Tool -Bin $copy -OutDir $work -Revision $revision} catch {$failed=$_.Exception.Message -match 'profile'}
    if (!$failed -or (Test-Hash $zip) -ne $hash) {throw 'Accepted invalid profile or changed good archive'}

    # Only exercise the shortcut parser. The disposable copy cannot start
    # Detroit or initialize a runtime, even if a shortcut drops --check-epic.
    Copy-Item -LiteralPath $Fixture -Destination "$copy\DetroitVRSession.exe" -Force
    $shortcuts=@(Get-ChildItem -LiteralPath $copy -File -Filter 'Start-*.cmd')
    if ($shortcuts.Count -lt 8) {throw 'Missing packaged shortcuts'}
    foreach ($shortcut in $shortcuts) {
        $message=& $shortcut.FullName --check-epic
        if ($LASTEXITCODE -ne 0 -or "$message" -ne 'inventory') {throw "Wrong Epic check: $shortcut"}
        $message=& $shortcut.FullName --epic
        $route=$shortcut.BaseName.Substring(6)
        $expected=if ($route -in 'Native','Synced','AFR','Mono') {"OpenXR/$route"} else {"$route/Ask"}
        if ($LASTEXITCODE -ne 0 -or "$message" -cne $expected) {throw "Wrong Epic route: $shortcut -> $message"}
        $message=& $shortcut.FullName --check
        if ($LASTEXITCODE -ne 0 -or "$message" -ne 'steam-check') {throw "Wrong Steam check: $shortcut"}
        $null=& $shortcut.FullName --check-epci
        if ($LASTEXITCODE -ne 2) {throw "Ignored unknown argument: $shortcut"}
        $null=& $shortcut.FullName --check --check-epic
        if ($LASTEXITCODE -ne 2) {throw "Accepted multiple check options: $shortcut"}
    }
} finally {
    $resolved=(Resolve-Path -LiteralPath $temp.FullName).Path
    if ($resolved -eq $work -and (Split-Path $resolved -Leaf) -match '^DetroitVR-pack-[a-f0-9]{32}$') {
        Remove-Item -LiteralPath $resolved -Force -Recurse
    }
}
