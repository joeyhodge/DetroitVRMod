# Package only the public runtime surface. Never recurse through a used build tree.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Bin,
    [Parameter(Mandatory)][string]$OutDir,
    [ValidatePattern('^([0-9a-f]{40}|[0-9a-f]{64})$')][string]$Revision,
    [ValidatePattern('^[0-9]+(\.[0-9]+){2,3}$')][string]$SdkVersion
)
$ErrorActionPreference='Stop'
function Get-PackageHash([string]$File) {
    $sha=[Security.Cryptography.SHA256]::Create()
    try {
        $inputFile=[IO.File]::OpenRead($File)
        try {return [BitConverter]::ToString($sha.ComputeHash($inputFile)).Replace('-','')}
        finally {$inputFile.Dispose()}
    } finally {$sha.Dispose()}
}
function Get-OfflineGuide {
    # Use the GitHub guide as the single source. Embed only the reviewed screenshots.
    $docs=Join-Path $PSScriptRoot '..\docs'
    $page=Get-Content -LiteralPath "$docs\QuickStart.html.in" -Raw -Encoding UTF8
    $body=Get-Content -LiteralPath "$docs\QuickStart.md" -Raw -Encoding UTF8
    $body=$body.Replace('href="DetroitVRStockProfiles.md"','href="Controls.md"')
    $screenshots=@(
        'desktop-launcher.png','desktop-graphics.png','quick-settings.png','the-hostage-native.jpg'
        'motion-bindings.png','advanced-settings.png'
    )
    foreach ($shot in $screenshots) {
        $ref='src="screenshots/'+$shot+'"'
        $image=Get-Item -LiteralPath "$docs\screenshots\$shot"
        if (!$body.Contains($ref) -or !$image.Length -or ($image.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "Invalid quick start screenshot: $shot"
        }
        $type=if ($image.Extension -eq '.jpg') {'jpeg'} else {'png'}
        $data=[Convert]::ToBase64String([IO.File]::ReadAllBytes($image.FullName))
        $body=$body.Replace($ref,'src="data:image/'+$type+';base64,'+$data+'"')
    }
    if (!$page.Contains('@GUIDE@') -or $body.Contains('src="screenshots/')) {throw 'Incomplete offline guide'}
    return $page.Replace('@GUIDE@',$body)
}
if (!$Revision) {
    $Revision = git -C $PSScriptRoot rev-parse HEAD
    if ($LASTEXITCODE -or $Revision -notmatch '^([0-9a-f]{40}|[0-9a-f]{64})$') {throw 'Supply a source revision.'}
}
$root=(Get-Item -LiteralPath $Bin).FullName
$files=@(
    'DetroitVRLauncher.exe','DetroitVRSession.exe','detroitvr.toml','Controls.md','THIRD_PARTY_NOTICES.md'
    'layers/DetroitVRLayer.dll','layers/DetroitVRLayer.json','layers/openxr_loader.dll'
    'layers/DetroitVRHeadset.exe','layers/ImGui-LICENSE.txt','layers/OpenXR-LICENSE.txt'
)
foreach ($mode in 'OpenXR','SteamVR','WMR','Simulator','Native','Synced','AFR','Mono') {$files+="Start-$mode.cmd"}
foreach ($name in 'DetroitVR','OpenVR','SafetyHook','SPIRV-Reflect','Vulkan-Headers','GLM','VMA','FidelityFX','Zycore','Zydis','JsonCpp') {
    $files+="licenses/$name.txt"
}
if (Test-Path -LiteralPath "$root\licenses\Tracy.txt") {$files+='licenses/Tracy.txt'}
foreach ($file in $files) {
    $entry=Get-Item -LiteralPath (Join-Path $root $file)
    if (!$entry.Length -or ($entry.Attributes -band [IO.FileAttributes]::ReparsePoint)) {throw "Invalid package input: $file"}
}
$manifest=(Get-Content -LiteralPath "$root\layers\DetroitVRLayer.json" -Raw | ConvertFrom-Json).layer
if ($manifest.name -cne 'VK_LAYER_DETROIT_VR' -or $manifest.library_path -cne '.\DetroitVRLayer.dll') {throw 'Invalid layer manifest'}
$profile=Get-PackageHash "$root\detroitvr.toml"
$series=(Get-Content -LiteralPath "$root\Series.txt" -Raw).Trim()
if ($series -cnotmatch '^r[1-9][0-9]{2,4}$') {throw 'Invalid build series. Reconfigure the project.'}
# Inspect the embedded pin without executing a binary from the input directory.
$session=[Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes("$root\DetroitVRSession.exe"))
if (!$session.Contains($profile.ToLowerInvariant())) {throw 'Base profile does not match launcher'}
foreach ($app in $files -like '*.exe') {
    $info=[Diagnostics.FileVersionInfo]::GetVersionInfo((Join-Path $root $app))
    if ($info.ProductVersion -cne $series -or $info.OriginalFilename -cne [IO.Path]::GetFileName($app)) {
        throw "Mismatched launcher series or component: $app"
    }
}
# MSVC source_location can retain an absolute build path even without a PDB.
foreach ($file in $files -match '\.(exe|dll)$') {
    $raw=[IO.File]::ReadAllBytes((Join-Path $root $file))
    if ([Text.Encoding]::ASCII.GetString($raw) -match '[a-z]:[\\/]Users[\\/]' -or
        [Text.Encoding]::Unicode.GetString($raw) -match '[a-z]:[\\/]Users[\\/]') {
        Write-Warning "$file contains a Windows user directory. Rebuild from a neutral path before sharing."
    }
}
foreach ($shortcut in $files -like '*.cmd') {
    $body=[IO.File]::ReadAllText((Join-Path $root $shortcut))
    if (!$body.Contains('"%~dp0DetroitVRSession.exe"') -or $body -match '(powershell|pwsh|\.ps1)') {
        throw "Expected native session shortcut: $shortcut"
    }
}
Add-Type -AssemblyName System.IO.Compression.FileSystem
$dest=[IO.Directory]::CreateDirectory($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutDir)).FullName
$name="DetroitVR-$series-win64-"+$Revision.Substring(0,12)+'.zip'
$target=Join-Path $dest $name
$temp="$target.$([Guid]::NewGuid().ToString('N')).tmp"
$metadata=[ordered]@{series=$series;revision=$Revision;platform='windows-x64';configuration='Release';vulkanSDK=$SdkVersion;profileSHA256=$profile}
$generated=[ordered]@{'Build.json'=($metadata | ConvertTo-Json);'QuickStart.html'=(Get-OfflineGuide)}
try {
    $zip=[IO.Compression.ZipFile]::Open($temp,'Create')
    try {
        foreach ($file in $files) {
            $member=$zip.CreateEntry($file)
            $member.LastWriteTime=[DateTimeOffset]::Parse('2000-01-01T00:00:00Z')
            $stream=$member.Open()
            try {
                $source=[IO.File]::OpenRead((Join-Path $root $file))
                try {$source.CopyTo($stream)} finally {$source.Dispose()}
            } finally {$stream.Dispose()}
        }
        foreach ($doc in $generated.GetEnumerator()) {
            $member=$zip.CreateEntry($doc.Key)
            $member.LastWriteTime=[DateTimeOffset]::Parse('2000-01-01T00:00:00Z')
            $writer=[IO.StreamWriter]::new($member.Open())
            try {$writer.Write($doc.Value)} finally {$writer.Dispose()}
        }
    } finally {$zip.Dispose()}
    $zip=[IO.Compression.ZipFile]::OpenRead($temp)
    try {
        if ($zip.Entries.Count -ne $files.Count+$generated.Count) {throw 'Unexpected archive contents'}
        foreach ($doc in $generated.GetEnumerator()) {
            if ($zip.GetEntry($doc.Key).Length -ne [Text.Encoding]::UTF8.GetByteCount($doc.Value)) {
                throw "Incomplete entry $($doc.Key)"
            }
        }
        foreach ($file in $files) {
            $member=$zip.GetEntry($file)
            if (!$member -or $member.Length -ne (Get-Item -LiteralPath (Join-Path $root $file)).Length) {throw "Incomplete entry $file"}
        }
    } finally {$zip.Dispose()}
    Move-Item -LiteralPath $temp -Destination $target -Force
    $digest=(Get-PackageHash $target).ToLowerInvariant()
    [IO.File]::WriteAllText("$target.sha256","$digest  $name"+[Environment]::NewLine,[Text.Encoding]::ASCII)
    Write-Output "$target  SHA256 $digest"
} finally {if (Test-Path -LiteralPath $temp) {Remove-Item -LiteralPath $temp}}
