<#
.SYNOPSIS
  Fetches a libmpv development package for Windows x64 and makes it usable
  from MSVC.

.DESCRIPTION
  Source: shinchiro/mpv-winbuild-cmake on GitHub, the Windows builds that
  mpv.io links to. Its "mpv-dev-x86_64-<date>-git-<hash>.7z" package holds one
  self-contained libmpv-2.dll (FFmpeg and every codec linked in), the C
  headers, and a MinGW import library. MSVC needs a .lib, so this script
  generates mpv.lib from mpv.def when the package has one, or else from the
  DLL's export table.

  The package is pinned: $PinnedAsset below names one release, and the
  download must match $PinnedSha256, or the script stops. That keeps builds
  reproducible and makes sure the DLL that ships in the installer is the one
  that was checked. BUILDING.md says how to move the pin to a newer build.

  Result in -Dest:  include\mpv\*.h  libmpv-2.dll  mpv.lib  (and the rest)

.EXAMPLE
  # from a "Developer PowerShell for VS 2022" (lib.exe and dumpbin on PATH)
  pwsh scripts/ci/get-libmpv-windows.ps1 -Dest deps/mpv

.EXAMPLE
  # print which package and checksum would be used, download nothing
  pwsh scripts/ci/get-libmpv-windows.ps1 -ResolveOnly

.EXAMPLE
  # to bump the pin: fetch the newest upstream build and print its SHA-256
  pwsh scripts/ci/get-libmpv-windows.ps1 -Latest -Dest deps/mpv-new
#>
param(
    [string]$Dest = 'deps/mpv',
    [string]$Asset = $env:MPV_DEV_ASSET,     # another package; needs -Sha256 too
    [string]$Sha256 = $env:MPV_DEV_SHA256,
    [switch]$Latest,                         # newest upstream build, for bumping the pin
    [switch]$ResolveOnly
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'   # Invoke-WebRequest is slow with it

# The pinned package. Change both lines together (see BUILDING.md).
$PinnedAsset  = 'mpv-dev-x86_64-20261204-git-97f1d50712.7z'
$PinnedSha256 = 'eab23d8f7ccdc68e09c12372338a23fee8e279e6f74ddccc5b449cf2919ad201'

$repo = 'shinchiro/mpv-winbuild-cmake'
$pattern = '^mpv-dev-x86_64-(\d{8})-git-[0-9a-f]+\.7z$'   # baseline x86-64, not -v3

function Find-Asset {
    if ($Latest) {
        $headers = @{ 'Accept' = 'application/vnd.github+json'; 'User-Agent' = 'video-player-build' }
        if ($env:GITHUB_TOKEN) { $headers['Authorization'] = "Bearer $($env:GITHUB_TOKEN)" }
        $rel = Invoke-RestMethod -UseBasicParsing -Headers $headers "https://api.github.com/repos/$repo/releases/latest"
        $hit = $rel.assets | Where-Object { $_.name -match $pattern } | Select-Object -First 1
        if (-not $hit) { throw "Release $($rel.tag_name) of $repo has no asset matching $pattern." }
        return @{ name = $hit.name; url = $hit.browser_download_url; sha = $Sha256 }
    }
    $name = if ($Asset) { $Asset } else { $PinnedAsset }
    $sha = if ($Sha256) { $Sha256 } elseif ($name -eq $PinnedAsset) { $PinnedSha256 } else { $null }
    if (-not $sha) { throw "Package '$name' is not the pinned one: give its SHA-256 with -Sha256 or MPV_DEV_SHA256." }
    if ($name -notmatch $pattern) { throw "'$name' does not look like a $repo mpv-dev package." }
    $tag = $Matches[1]   # upstream tags each release with its date
    return @{ name = $name; url = "https://github.com/$repo/releases/download/$tag/$name"; sha = $sha.ToLowerInvariant() }
}

$found = Find-Asset
Write-Host "libmpv package: $($found.name)  SHA-256: $(if ($found.sha) { $found.sha } else { '(not checked: -Latest)' })"
if ($env:GITHUB_OUTPUT) {
    "asset=$($found.name)" | Out-File -Append -Encoding utf8 $env:GITHUB_OUTPUT
    "sha256=$($found.sha)" | Out-File -Append -Encoding utf8 $env:GITHUB_OUTPUT
}
if ($ResolveOnly) { return }

$tmp = Join-Path ([System.IO.Path]::GetTempPath()) ("mpv-dev-" + [guid]::NewGuid())
New-Item -ItemType Directory -Force $tmp | Out-Null
$archive = Join-Path $tmp $found.name
Write-Host "Downloading $($found.url)"
# -UseBasicParsing: without it, Windows PowerShell 5.1 (with updates from
# December 2025 on) can stop at a "Script Execution Risk" question whose
# default answer cancels the download. PowerShell 7 ignores the switch.
Invoke-WebRequest -UseBasicParsing -Uri $found.url -OutFile $archive -Headers @{ 'User-Agent' = 'video-player-build' }

$actual = (Get-FileHash -Algorithm SHA256 -Path $archive).Hash.ToLowerInvariant()
Write-Host "Downloaded SHA-256: $actual"
if ($found.sha) {
    if ($actual -ne $found.sha) {
        throw "Checksum mismatch for $($found.name): expected $($found.sha), got $actual. Not using it."
    }
    Write-Host "Checksum matches the pin."
} else {
    Write-Host "Not checked (-Latest). To pin this build, set PinnedAsset = '$($found.name)' and PinnedSha256 = '$actual'."
}

$unpacked = Join-Path $tmp 'x'
& 7z x $archive "-o$unpacked" -y | Out-Null
if ($LASTEXITCODE -ne 0) { throw "7z failed to extract $archive" }

# The package root is the folder holding include\mpv\client.h.
$clientH = Get-ChildItem -Recurse -Path $unpacked -Filter client.h |
    Where-Object { $_.FullName -match '[\\/]include[\\/]mpv[\\/]client\.h$' } | Select-Object -First 1
if (-not $clientH) { throw "No include\mpv\client.h in $($found.name)" }
$root = $clientH.Directory.Parent.Parent.FullName

if (Test-Path $Dest) { Remove-Item -Recurse -Force $Dest }
New-Item -ItemType Directory -Force $Dest | Out-Null
Get-ChildItem -Path $root | Copy-Item -Recurse -Destination $Dest
$Dest = (Resolve-Path $Dest).Path

Write-Host "Package contents:"
Get-ChildItem -Recurse $Dest | ForEach-Object { Write-Host "  $($_.FullName.Substring($Dest.Length + 1))" }

$dll = Get-ChildItem -Path $Dest -Filter 'libmpv*.dll' | Select-Object -First 1
if (-not $dll) { throw "No libmpv*.dll in $($found.name)" }

# MSVC import library.
$def = Get-ChildItem -Path $Dest -Filter '*.def' | Select-Object -First 1
if ($def) {
    $defPath = $def.FullName
} else {
    $defPath = Join-Path $Dest 'mpv.def'
    $names = & dumpbin /nologo /exports $dll.FullName | ForEach-Object {
        if ($_ -match '^\s+\d+\s+[0-9A-Fa-f]+\s+[0-9A-Fa-f]{8}\s+(\S+)') { $Matches[1] }
    }
    if (-not $names) { throw "dumpbin found no exports in $($dll.Name) (is the MSVC environment set up?)" }
    (@('EXPORTS') + $names) | Set-Content -Encoding ascii $defPath
    Write-Host "Generated $defPath from $($names.Count) exports"
}
& lib /nologo "/def:$defPath" "/name:$($dll.Name)" "/out:$(Join-Path $Dest 'mpv.lib')" /machine:x64
if ($LASTEXITCODE -ne 0) { throw "lib.exe failed to create mpv.lib" }

Remove-Item -Recurse -Force $tmp
Write-Host "libmpv ready in $Dest ($($dll.Name) + mpv.lib)"
