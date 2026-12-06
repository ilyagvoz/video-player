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

  Old releases are pruned upstream, so by default the newest one is used.
  Pin a specific package with -Asset or the MPV_DEV_ASSET environment
  variable (it must still be among the recent releases).

  Result in -Dest:  include\mpv\*.h  libmpv-2.dll  mpv.lib  (and the rest)

.EXAMPLE
  # from a "Developer PowerShell for VS 2022" (lib.exe and dumpbin on PATH)
  pwsh scripts/ci/get-libmpv-windows.ps1 -Dest deps/mpv

.EXAMPLE
  # print which package would be used, download nothing
  pwsh scripts/ci/get-libmpv-windows.ps1 -ResolveOnly
#>
param(
    [string]$Dest = 'deps/mpv',
    [string]$Asset = $env:MPV_DEV_ASSET,
    [switch]$ResolveOnly
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'   # Invoke-WebRequest is slow with it

$repo = 'shinchiro/mpv-winbuild-cmake'
$pattern = '^mpv-dev-x86_64-\d{8}-git-[0-9a-f]+\.7z$'   # baseline x86-64, not -v3
$headers = @{ 'Accept' = 'application/vnd.github+json'; 'User-Agent' = 'video-player-build' }
if ($env:GITHUB_TOKEN) { $headers['Authorization'] = "Bearer $($env:GITHUB_TOKEN)" }

function Find-Asset {
    if ($Asset) {
        $releases = Invoke-RestMethod -Headers $headers "https://api.github.com/repos/$repo/releases?per_page=30"
        foreach ($rel in $releases) {
            $hit = $rel.assets | Where-Object { $_.name -eq $Asset } | Select-Object -First 1
            if ($hit) { return $hit }
        }
        throw "Pinned package '$Asset' is not among the recent releases of $repo."
    }
    $latest = Invoke-RestMethod -Headers $headers "https://api.github.com/repos/$repo/releases/latest"
    $hit = $latest.assets | Where-Object { $_.name -match $pattern } | Select-Object -First 1
    if (-not $hit) { throw "Release $($latest.tag_name) of $repo has no asset matching $pattern." }
    return $hit
}

$found = Find-Asset
Write-Host "libmpv package: $($found.name)"
if ($env:GITHUB_OUTPUT) { "asset=$($found.name)" | Out-File -Append -Encoding utf8 $env:GITHUB_OUTPUT }
if ($ResolveOnly) { return }

$tmp = Join-Path ([System.IO.Path]::GetTempPath()) ("mpv-dev-" + [guid]::NewGuid())
New-Item -ItemType Directory -Force $tmp | Out-Null
$archive = Join-Path $tmp $found.name
Write-Host "Downloading $($found.browser_download_url)"
Invoke-WebRequest -Uri $found.browser_download_url -OutFile $archive -Headers @{ 'User-Agent' = 'video-player-build' }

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
