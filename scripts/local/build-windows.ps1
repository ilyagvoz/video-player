<#
.SYNOPSIS
  One command on your own Windows PC: builds Video Player, makes the
  installer (.exe), installs it, plays sample files with the installed copy,
  runs the window-size test on this PC's desktop, and prints PASS or FAIL.

.DESCRIPTION
  Runs the same steps, tools and pins as the Windows job that GitHub Actions
  ran before this repository's checks became Linux-only (the owner's rule:
  no macOS or Windows runners; see docs\ci.md and packaging\README.md):

    1. Check the tools this needs (see BUILDING-ON-YOUR-COMPUTER.md).
    2. Set up the MSVC compiler (x64), like ilammy/msvc-dev-cmd.
    3. A private Python environment in deps\venv with pinned aqtinstall,
       CMake and Ninja (and Pillow for the format test).
    4. Qt 6.10.1 for MSVC 2022 x64 into deps\Qt, like install-qt-action.
    5. libmpv: the package pinned by name and SHA-256 in
       scripts\ci\get-libmpv-windows.ps1, into deps\mpv.
    6. Configure (with the window tests), build, run the tests (ctest). A
       failure listed in tests\known-failures-windows.txt (plain main has
       it on the owner's PC too) is named but not counted.
    7. cmake --install into stage\, check the files the installer needs.
    8. Inno Setup: dist\VideoPlayer-<version>-windows-x64-setup.exe.
    9. packaging\windows\smoke-test.ps1: installs it for the current user,
       silently, into a temporary folder, checks the notices and the
       "Open with" entries, plays four sample files to the end (one is MIDI music), uninstalls.
       If Video Player is already installed for you and you let this build
       replace it, the smoke test instead installs this build over your
       copy, in its folder (an upgrade: your settings and "Open with"
       entries stay), runs the same checks and leaves it installed.
       Installing over your copy would close a Video Player that is open
       (the installer closes the apps that use its files), so it never
       does while one is: it looks first, and if one is open, the other
       checks run first and it looks again at the end, every 5 seconds for
       up to 2 minutes. Still open then: your copy stays as it was, and
       the summary says so. Setup is also told not to close one
       (/NOCLOSEAPPLICATIONS): a Video Player opened just as Setup starts
       makes it stop, with your copy as it was, and the summary says that
       too. One running from the build's own folders or a test install
       isn't yours and isn't waited for; the summary notes it.
   10. The window-size test (when the code has it) in real windows on this
       PC's desktop.
   11. 4K decoding (when the code has it and FFmpeg is installed): makes a
       4K HEVC 10-bit and a 4K AV1 clip (once), plays each for 20 s with the
       app's settings and again with hardware decoding off, and reports the
       decoder mpv used, the processor time and the dropped frames of each
       (tests\formats\measure_decoding.py). Then the two heaviest videos
       for drawing, 4K at 60 frames a second (HEVC 10-bit) and 1080p at 120
       (H.264), 10 s each, played once with the app's settings: their
       dropped frames out of all their frames, and the decoding path.
   11b. VR flat view: speed (when the code has it): makes an 8K VR180 clip
       of the project's own (once, a few minutes) with FFmpeg, or, where
       FFmpeg isn't installed, with the app's own libmpv (its encoding mode,
       nothing installed), plays it in the app with the flat VR view on,
       and reports the layout
       the app found, the decoder, the frames drawn a second of the clip's
       60, the dropped frames, and how long a turn of the view (J, L, I, K)
       takes, paused and while playing (tests\formats\measure_vr.py).
   12. The format test (when the code has it and FFmpeg is installed): makes
       ~100 short clips in many video and audio formats and plays each one
       in the app. The clips need an FFmpeg with every encoder they ask for
       (among them libvorbis, libtheora and libspeex): the script uses the
       first such FFmpeg of $env:VP_FFMPEG (if set, only that one), each
       ffmpeg on the PATH, and winget's Gyan.FFmpeg, and fails this step
       with the command that fixes it when none has them all, before any
       clip is made. -CheckTools says the same on its FFmpeg line.

  Steps 9 to 12 are checks: one failing doesn't stop the others. Steps 3 to
  5 are skipped on later runs when nothing they depend on has changed, so a
  second run is much shorter.

  While it runs it asks Windows not to sleep or turn the screen off (the
  window tests need the desktop); that ends with the script. Tools that
  winget installed after this window opened are found without opening a new
  window: the script reads the PATH from the registry.

  Everything it downloads or builds stays in this folder (deps\, build\,
  stage\, work\, dist\). The log is saved to dist\local-build-log.txt and
  the summary, to paste into a message, to dist\local-build-summary.txt.
  Under the test steps, "not tested:" lines name each test that didn't run
  on this PC, and why (a step can pass with some not run: those were not
  tested), and "note:" lines say how a test measured or pressed keys.

.PARAMETER Branch
  Build that branch of the GitHub repository (for example main, or a pull
  request's branch) in work\<name>, instead of the code in this folder. This
  script, its pins and, where the branch lacks them, its helper scripts and
  test clips come from this folder.

.PARAMETER Clean
  Delete the build, stage and dist folders first (deps\ is kept: Qt, libmpv).

.PARAMETER SkipFormats
  Don't run the format test.

.PARAMETER Install
  At the end, also install the new build for you (current user, with the
  "Open with" entries), so it is in the Start menu. Not while a Video
  Player is open: it waits up to 2 minutes for it to close, then leaves
  the install out, and the summary says so.

.PARAMETER Engine
  Which libmpv (the playback engine) to build with: shinchiro, the
  ready-made package pinned in scripts\ci\get-libmpv-windows.ps1 (the
  default), or own, Video Player's own build with its FFmpeg fixes
  (packaging\windows\LIBMPV.md). Until the own engine is published as a
  download, own needs -EngineArchive and -EngineSha256.

.PARAMETER EngineArchive
  With -Engine own: the package on this PC (libmpv-windows-x64-....7z), from
  packaging/windows/build-libmpv.sh.

.PARAMETER EngineSha256
  With -EngineArchive: its SHA-256 (the .7z.sha256 file beside it). The
  package must match it, or the build stops.

.PARAMETER CheckTools
  Only check this PC and the tools, change nothing, and print one line for
  each: OK, MISSING with the exact winget command that installs it (for
  FFmpeg: also when the one here lacks an encoder the format test needs
  and winget can fix that), OPTIONAL (FFmpeg not installed, or lacking
  with no winget fix), YOU (a step for you, said in words) or STOP (this
  PC can't run the build: an ARM or 32-bit Windows, too little disk space). Also says
  whether Video Player is already installed for you. The last line is
  "Result: READY", "Result: INSTALL" or "Result: STOP"; the exit code is 0,
  1 or 2 to match.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File scripts\local\build-windows.ps1

.EXAMPLE
  powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File scripts/local/build-windows.ps1 -CheckTools

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File scripts\local\build-windows.ps1 -Branch BRANCH-NAME

  Builds a pull request's branch (its name in place of BRANCH-NAME) in
  work\BRANCH-NAME.
#>
param(
    [string]$Branch = '',
    [switch]$Clean,
    [switch]$SkipFormats,
    [switch]$Install,
    [switch]$CheckTools,
    [ValidateSet('shinchiro', 'own')]
    [string]$Engine = 'shinchiro',
    [string]$EngineArchive = '',
    [string]$EngineSha256 = ''
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
# Windows PowerShell 5.1 may offer only TLS 1.0 by default; GitHub, where
# libmpv comes from, needs TLS 1.2. (Process-wide: the helper scripts get it.)
[Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
# And no "Script Execution Risk" question from Invoke-WebRequest in 5.1 (the
# helper scripts pass -UseBasicParsing too).
$PSDefaultParameterValues['Invoke-WebRequest:UseBasicParsing'] = $true
$PSDefaultParameterValues['Invoke-RestMethod:UseBasicParsing'] = $true

# Each environment variable once, whatever the case of its name. A program
# that starts this script may hand it both Path and PATH (some agent shells
# and Node-based tools do). Windows PowerShell 5.1's Start-Process then stops
# with "Item has already been added. Key in dictionary: 'Path'" whenever it
# redirects a program's output or uses -NoNewWindow (the smoke test does),
# and vcvars64.bat's PATH could be lost to the other copy, which would fail a
# good build. Path's entries are merged; for any other name, the value Windows
# itself gives programs is kept. Nothing changes when every name is single.
function Merge-DuplicateEnvironmentNames {
    try {
        $groups = @{}
        foreach ($name in @([Environment]::GetEnvironmentVariables().Keys)) {
            $key = "$name".ToUpperInvariant()
            if (-not $groups.ContainsKey($key)) { $groups[$key] = @() }
            $groups[$key] += "$name"
        }
        foreach ($key in @($groups.Keys)) {
            $names = @($groups[$key])
            if ($names.Count -lt 2) { continue }
            $all = [Environment]::GetEnvironmentVariables()
            $orig = [Environment]::GetEnvironmentVariable($names[0])   # what Windows gives programs now
            $keep = $orig
            if ($key -eq 'PATH') {
                $entries = New-Object System.Collections.ArrayList
                # The copy Windows gives programs comes first, so the first folder on
                # PATH stays the same; then any folder only the other copies have.
                $values = @("$orig") + @($names | ForEach-Object { "$($all[$_])" })
                foreach ($v in $values) {
                    foreach ($e in ($v -split ';')) {
                        if ($e -and -not ($entries -contains $e)) { [void]$entries.Add($e) }
                    }
                }
                $merged = $entries -join ';'
                if ($merged.Length -lt 32767) { $keep = $merged }   # Windows' limit for one value
            }
            # Windows matches a name whatever its case, and each call removes one.
            for ($i = 0; $i -le $names.Count -and $null -ne [Environment]::GetEnvironmentVariable($names[0]); $i++) {
                [Environment]::SetEnvironmentVariable($names[0], $null)
            }
            $final = $(if ($key -eq 'PATH') { 'Path' } else { $names[0] })
            try { [Environment]::SetEnvironmentVariable($final, $keep) }
            catch { [Environment]::SetEnvironmentVariable($final, $orig) }
            $left = @([Environment]::GetEnvironmentVariables().Keys | Where-Object { "$_".ToUpperInvariant() -eq $key }).Count
            if ($left -eq 1) {
                Write-Host "Note: the environment held both $($names -join ' and '); kept one $final$(if ($key -eq 'PATH') { ', with the entries of both' })."
            } else {
                Write-Host "Note: the environment holds $left variables named $final in different cases; programs this script starts may fail to start." -ForegroundColor Yellow
            }
        }
    } catch {
        Write-Host "Note: could not tidy the environment's names ($($_.Exception.Message))" -ForegroundColor Yellow
    }
}
Merge-DuplicateEnvironmentNames

# --- pins (the values the former Windows CI job used) ------------------------
$QtVersion   = '6.10.1'               # the installers' Qt (BUILDING.md)
$QtArch      = 'win64_msvc2022_64'    # Qt for MSVC 2022, 64-bit
$PipPackages = @('aqtinstall==3.3.0', 'cmake==3.31.10', 'ninja==1.13.2', 'pillow==12.1.1')
$SmokeMedia  = @('tests\data\clip_160x90.mp4', 'tests\data\tone.opus', 'tests\data\rotated_90.mp4', 'tests\data\tune.mid')
$AppId       = '{6E0D2B3A-4F1C-4C8E-9B57-2A7D9C51E0F4}'   # packaging\windows\VideoPlayer.iss.in

$Root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path   # this script's checkout
Set-Location $Root
$Deps = Join-Path $Root 'deps'
$Dist = Join-Path $Root 'dist'
$Src  = if ($Branch) { Join-Path $Root ('work\' + ($Branch -replace '[\\/]', '-')) } else { $Root }   # the code that is built
$Build = Join-Path $Src 'build'
$Stage = Join-Path $Src 'stage'
$UninstallKey = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\${AppId}_is1"
# Test installs: the smoke test's (vp-smoke-...) and the ready-made check
# kit's (vp-check-...), both in the temporary folder. Never the person's own.
$TestCopyPattern = 'vp-(smoke|check)-'

function Find-First([string[]]$paths) {
    foreach ($p in $paths) { if ($p -and (Test-Path $p)) { return (Resolve-Path $p).Path } }
    return $null
}

# Tools that winget installed after this window (or Claude Code) started are
# on the PATH in the registry, not yet in this process's: add them, so no
# new window is needed.
function Update-PathFromRegistry {
    $have = @($env:PATH -split ';' | Where-Object { $_ } | ForEach-Object { $_.TrimEnd('\') })
    $add = @()
    foreach ($scope in 'Machine', 'User') {
        $p = [Environment]::GetEnvironmentVariable('Path', $scope)
        if (-not $p) { continue }
        foreach ($e in ([Environment]::ExpandEnvironmentVariables($p) -split ';')) {
            if ($e -and ($have -notcontains $e.TrimEnd('\')) -and ($add -notcontains $e)) { $add += $e }
        }
    }
    if ($add) { $env:PATH = $env:PATH.TrimEnd(';') + ';' + ($add -join ';') }
}

# The Video Players open now, one line each: "process <id>, <its program>"
# (the program where Windows tells it). The build's own runs of the app have
# all ended by the time it looks. Any open one counts, wherever it runs from
# (another account's too, whose program Windows doesn't tell): when unsure,
# the install waits rather than close someone's player. Except one run from
# this build's own folders (build\, stage\) or from a test install
# (vp-smoke-..., vp-check-... in the temporary folder): that is not your
# copy, Setup can't close it (it uses none of your copy's files), and it is
# most likely a leftover of the build's own tests. It doesn't hold up the
# install, but it isn't passed over in silence either: it is said on screen
# and under the step $For in the summary.
function Get-OpenPlayers([string]$For) {
    $lines = @()
    $ours = @($Build, $Stage | Where-Object { $_ } | ForEach-Object { $_.TrimEnd('\', '/') })
    foreach ($p in @(Get-Process -Name 'VideoPlayer' -ErrorAction SilentlyContinue)) {
        $exe = $null
        try { $exe = $p.Path } catch { }
        $line = $(if ($exe) { "process $($p.Id), $exe" } else { "process $($p.Id)" })
        $own = $exe -and (($exe -match "[\\/]$TestCopyPattern") -or
            @($ours | Where-Object { $exe.StartsWith($_ + '\', 'OrdinalIgnoreCase') -or $exe.StartsWith($_ + '/', 'OrdinalIgnoreCase') }).Count -gt 0)
        if (-not $own) { $lines += $line; continue }
        if (-not $script:LeftoverPlayers.ContainsKey($p.Id)) {
            $script:LeftoverPlayers[$p.Id] = $line
            $say = "a Video Player is running from this build's own folders or a test install ($line): not your copy, so Setup can't close it and the install doesn't wait for it; if the build's tests left it running, that is a fault in the tests"
            Write-Host "Note: $say." -ForegroundColor Yellow
            if ($For) { $script:Notes[$For] = @($script:Notes[$For]) + @("note: $say") }
        }
    }
    return $lines
}
$script:LeftoverPlayers = @{}

# The Video Players open now, as Get-OpenPlayers; if one is, it looks again
# every 5 seconds, for up to $Seconds, saying so on screen, so there is time
# to close it at the end of a run without running it all again. Returns the
# ones still open then (none: go ahead).
function Wait-PlayersClosed([string]$For, [int]$Seconds = 120) {
    $open = @(Get-OpenPlayers $For)
    if ($open.Count -eq 0) { return @() }
    Write-Host ''
    Write-Host "Video Player is open ($($open -join '; '))." -ForegroundColor Yellow
    Write-Host "Installing this build would close it. Close Video Player now to have it installed: this looks again every 5 seconds, for up to $([int]($Seconds / 60)) minutes." -ForegroundColor Yellow
    for ($waited = 0; $waited -lt $Seconds -and $open.Count -gt 0; $waited += 5) {
        Start-Sleep -Seconds 5
        $open = @(Get-OpenPlayers $For)
    }
    if ($open.Count -eq 0) { Write-Host 'Video Player is closed now.' }
    return $open
}

# Your own installed Video Player's folder, or $null (none, or a test copy).
function Get-InstalledPlayer {
    if (-not (Test-Path $UninstallKey)) { return $null }
    $loc = (Get-ItemProperty $UninstallKey -ErrorAction SilentlyContinue).InstallLocation
    if (-not $loc -or $loc -match $TestCopyPattern) { return $null }
    return $loc
}

# --- the tools, and this PC -----------------------------------------------------
# One check, for -CheckTools and for step 1 of a build, so what a guide tells
# you to install is exactly what the build looks for. Each row: State (OK,
# MISSING, OPTIONAL, YOU, STOP, INFO), Kind (pc, tool, info), Tool, Text, Fix
# (the command that installs it).
$WingetFlags = '--exact --source winget --disable-interactivity'
$VsInstall = "winget install --id Microsoft.VisualStudio.2022.BuildTools $WingetFlags " +
             '--override "--wait --passive --norestart --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"'

# --- FFmpeg for the sample clips --------------------------------------------------
# The format test's clips ask for about 47 encoders by name, among them
# libvorbis, libtheora and libspeex, which some FFmpeg builds leave out. With
# such an FFmpeg several clips can't be made and the format test fails. So the
# format test and the 4K check use the first FFmpeg that has every encoder
# (tests\formats\generate_clips.py --check-encoders says which are missing:
# the same check, and the same one list, as the Mac script's), of:
#   1. $env:VP_FFMPEG, when it is set (then that one only);
#   2. each ffmpeg on the PATH, in PATH order;
#   3. winget's FFmpeg (Gyan.FFmpeg): its link, then its package folder, for
#      you or for all users, so it is found even when an older or smaller
#      FFmpeg comes earlier on the PATH.
function Get-FfmpegCandidates {
    if ($env:VP_FFMPEG) { return @($env:VP_FFMPEG) }
    $list = New-Object System.Collections.ArrayList
    foreach ($c in @(Get-Command ffmpeg -All -CommandType Application -ErrorAction SilentlyContinue)) { [void]$list.Add($c.Source) }
    $pf64 = if ($env:ProgramW6432) { $env:ProgramW6432 } else { $env:ProgramFiles }
    foreach ($base in @((Join-Path $env:LOCALAPPDATA 'Microsoft\WinGet'), (Join-Path $pf64 'WinGet'))) {
        [void]$list.Add((Join-Path $base 'Links\ffmpeg.exe'))
        foreach ($pkg in @(Get-ChildItem -Path (Join-Path $base 'Packages') -Directory -Filter 'Gyan.FFmpeg*' -ErrorAction SilentlyContinue)) {
            # e.g. ...\Gyan.FFmpeg_Microsoft.Winget.Source_8wekyb3d8bbwe\ffmpeg-9.1-full_build\bin\ffmpeg.exe; newest first
            foreach ($d in @(Get-ChildItem -Path $pkg.FullName -Directory -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending)) {
                [void]$list.Add((Join-Path $d.FullName 'bin\ffmpeg.exe'))
            }
        }
    }
    $seen = @()
    $out = @()
    foreach ($p in $list) {
        if (-not $p -or -not (Test-Path -LiteralPath $p -PathType Leaf)) { continue }
        $k = $p.ToLowerInvariant()
        if ($seen -contains $k) { continue }
        $seen += $k
        $out += $p
    }
    return $out
}

# '' when this FFmpeg has every encoder the clips need, else why not (one line).
function Test-ClipEncoders([string[]]$py, [string]$check, [string]$ffmpeg) {
    # In this function only: a program's error output is text, not an
    # exception (Windows PowerShell 5.1 turns it into one under 'Stop').
    $ErrorActionPreference = 'Continue'
    $pyArgs = @($py | Select-Object -Skip 1) + @($check, '--check-encoders', '--ffmpeg', $ffmpeg)
    $out = @()
    try { $out = @(& $py[0] @pyArgs 2>&1 | ForEach-Object { "$_" }) }
    catch { return "the check could not run: $($_.Exception.Message)" }
    if ($LASTEXITCODE -eq 0) { return '' }
    # (5.1 shows an empty error line as the text System.Management.Automation.RemoteException)
    $why = @($out | Where-Object { "$_".Trim() -and "$_" -notmatch 'RemoteException$' } | Select-Object -Last 1)
    if (-not $why) { return "the check failed (exit code $LASTEXITCODE)" }
    return "$($why[0])".Trim()
}

# Path: the FFmpeg to use, or $null. Tried: each one turned down, with why.
function Find-ClipFfmpeg([string[]]$py, [string]$check) {
    $tried = @()
    foreach ($c in @(Get-FfmpegCandidates)) {
        $why = Test-ClipEncoders $py $check $c
        if (-not $why) { return [pscustomobject]@{ Path = $c; Tried = $tried } }
        $tried += "$c ($why)"
    }
    return [pscustomobject]@{ Path = $null; Tried = $tried }
}

# The winget command that fixes it when no FFmpeg has every encoder, or $null
# when winget can't: with $env:VP_FFMPEG (only that one is tried), or when the
# check itself failed rather than finding encoders missing.
function Get-ClipFfmpegFix($found) {
    if ($env:VP_FFMPEG) { return $null }
    if (@($found.Tried | Where-Object { $_ -match '\(missing encoders: ' }).Count -eq 0) { return $null }
    # winget's full build is installed but turned down (an old version): upgrade it.
    if (@($found.Tried | Where-Object { $_ -match '\\Packages\\Gyan\.FFmpeg_' }).Count -gt 0) {
        return "winget upgrade --id Gyan.FFmpeg $WingetFlags"
    }
    return "winget install --id Gyan.FFmpeg $WingetFlags"
}

# One line on what to do, for the tool check and the format test.
function Get-ClipFfmpegAdvice($found) {
    $fix = Get-ClipFfmpegFix $found
    if ($fix) { return "run  $fix  then run this again (winget's full FFmpeg is used even if another FFmpeg comes first on the PATH)" }
    if ($env:VP_FFMPEG) { return 'VP_FFMPEG is set, so only that FFmpeg is tried: point it at a full FFmpeg (such as winget''s Gyan.FFmpeg), or remove it' }
    return 'the encoder check could not run on any FFmpeg here (the reasons are above); fix that, or run with -SkipFormats'
}

# Does this Python script take this option? (A branch from before it doesn't.)
function Test-ScriptOption([string]$file, [string]$option) {
    return [bool]((Test-Path $file) -and (Select-String -Path $file -Pattern $option -SimpleMatch -Quiet))
}

# The clip maker that the check runs: the built code's, if it has the check,
# else this checkout's (a branch from before the check).
function Get-ClipChecker([string]$genDir) {
    foreach ($dir in $genDir, $Root) {
        $gen = Join-Path $dir 'tests\formats\generate_clips.py'
        if (Test-ScriptOption $gen '--check-encoders') { return $gen }
    }
    return $null
}

function Get-ToolReport {
    Update-PathFromRegistry
    $rows = New-Object System.Collections.ArrayList
    $row = { param($state, $kind, $tool, $text, $fix) [void]$rows.Add([pscustomobject]@{
                State = $state; Kind = $kind; Tool = $tool; Text = $text; Fix = $fix }) }
    $pf86 = if (${env:ProgramFiles(x86)}) { ${env:ProgramFiles(x86)} } else { $env:ProgramFiles }
    $pf64 = if ($env:ProgramW6432) { $env:ProgramW6432 } else { $env:ProgramFiles }   # also from a 32-bit PowerShell

    # This PC: 64-bit Intel or AMD (the build makes the x64 installer with x64 tools).
    $arch = $null
    try { $arch = (Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager\Environment' -ErrorAction Stop).PROCESSOR_ARCHITECTURE } catch { }
    if (-not $arch) { $arch = if ($env:PROCESSOR_ARCHITEW6432) { $env:PROCESSOR_ARCHITEW6432 } else { $env:PROCESSOR_ARCHITECTURE } }
    if ($arch -eq 'AMD64') { & $row 'OK' 'pc' 'Windows' '64-bit, Intel or AMD (x64)' }
    else { & $row 'STOP' 'pc' 'Windows' "this PC's processor type is $arch; this build is made for 64-bit Intel or AMD (x64) Windows and has not been tried on others" }

    # Visual Studio 2022's C++ compiler (Qt for MSVC 2022 needs
    # that toolset). vswhere is in the same place on every PC.
    $script:VsPath = $null
    $vsUnfinished = $null
    $vsNoCpp = $null
    $vswhere = Join-Path $pf86 'Microsoft Visual Studio\Installer\vswhere.exe'
    $vc = 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64'
    if (Test-Path $vswhere) {
        $script:VsPath = & $vswhere -latest -products * -version '[17.0,18.0)' -requires $vc -property installationPath | Select-Object -First 1
        if (-not $script:VsPath) {
            # With -all, vswhere also lists installs that aren't finished: one
            # waiting for a restart, still running, or stopped half-way.
            $vsUnfinished = & $vswhere -all -products * -version '[17.0,18.0)' -requires $vc -property installationPath | Select-Object -First 1
            if (-not $vsUnfinished) { $vsNoCpp = & $vswhere -all -products * -version '[17.0,18.0)' -property installationPath | Select-Object -First 1 }
        }
    }
    if ($script:VsPath) { & $row 'OK' 'tool' 'Visual Studio C++' $script:VsPath }
    elseif ($vsUnfinished) {
        # winget would only answer "already installed".
        & $row 'YOU' 'tool' 'Visual Studio C++' ("Visual Studio's C++ compiler in $vsUnfinished isn't finished installing. " +
            'If its install is still running, wait for it to end. Otherwise restart Windows, then run this again; if this line is still here, ' +
            'open Visual Studio Installer from the Start menu and click Continue (or More, Repair) beside it.')
    } elseif ($vsNoCpp) {
        # winget would only answer "already installed": the C++ part is added in Visual Studio Installer.
        & $row 'YOU' 'tool' 'Visual Studio C++' ("Visual Studio is installed in $vsNoCpp, but without its C++ compiler, and winget can't add that. " +
            'Open Visual Studio Installer from the Start menu, click Modify beside it, tick "Desktop development with C++", and click Modify ' +
            '(about 7 GB, 20-40 minutes; Windows may ask to allow changes). Then run this again.')
    } else {
        & $row 'MISSING' 'tool' 'Visual Studio C++' "Microsoft's C++ compiler (Build Tools 2022): 20-40 minutes, about 7 GB on $env:SystemDrive, needs an administrator's Yes" $VsInstall
    }

    # Python: 3.12 is the tested one, and the one looked for first. A build by
    # hand also takes 3.10 or newer (every pinned package needs 3.10).
    $script:Python = $null
    $pyFound = $null    # the first Python seen, whatever its version
    $pyChosen = $null   # the version the build would use
    $cands = @(
        @{ Exe = 'py'; Args = @('-3.12') },
        @{ Exe = (Join-Path $env:LOCALAPPDATA 'Programs\Python\Python312\python.exe'); Args = @() },
        @{ Exe = (Join-Path $pf64 'Python312\python.exe'); Args = @() },
        @{ Exe = 'py'; Args = @('-3') },
        @{ Exe = 'python'; Args = @() }
    )
    foreach ($c in $cands) {
        $exe = $null
        if ($c.Exe -match '\\') { if (Test-Path $c.Exe) { $exe = $c.Exe } }
        else { $g = Get-Command $c.Exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1; if ($g) { $exe = $g.Source } }
        if (-not $exe) { continue }
        $pyArgs = @($c.Args)
        # (Windows PowerShell turns a program's error output into an exception
        # under 'Stop'; the Microsoft Store's python.exe placeholder writes some.)
        $v = $null
        try { $v = & $exe @pyArgs -c 'import sys; print(*sys.version_info[:2], sep=chr(46))' 2>$null } catch { continue }
        if ($LASTEXITCODE -ne 0 -or "$v" -notmatch '^3\.(\d+)$') { continue }
        if (-not $pyFound) { $pyFound = "$v" }
        if ([int]$Matches[1] -lt 10) { continue }
        if ("$v" -eq '3.12') { $script:Python = @($exe) + $pyArgs; $pyChosen = '3.12'; break }
        if (-not $script:Python) { $script:Python = @($exe) + $pyArgs; $pyChosen = "$v" }
    }
    $pyLine = "winget install --id Python.Python.3.12 $WingetFlags"
    if ($pyChosen -eq '3.12') { & $row 'OK' 'tool' 'Python' "3.12: $($script:Python -join ' ')" }
    elseif ($pyChosen) { & $row 'MISSING' 'tool' 'Python' "Python $pyChosen is here, but the build is tested with 3.12, which installs beside it" $pyLine }
    elseif ($pyFound) { & $row 'MISSING' 'tool' 'Python' "Python $pyFound is here, but too old (3.12 is needed; it installs beside it)" $pyLine }
    else { & $row 'MISSING' 'tool' 'Python' 'Python 3.12' $pyLine }

    # Git
    if (-not (Get-Command git -ErrorAction SilentlyContinue)) {
        $gp = Find-First @((Join-Path $pf64 'Git\cmd\git.exe'), (Join-Path $env:LOCALAPPDATA 'Programs\Git\cmd\git.exe'))
        if ($gp) { $env:PATH = (Split-Path $gp) + ';' + $env:PATH }
    }
    $g = Get-Command git -ErrorAction SilentlyContinue
    if ($g) { & $row 'OK' 'tool' 'Git' $g.Source } else { & $row 'MISSING' 'tool' 'Git' 'Git' "winget install --id Git.Git $WingetFlags" }

    # 7-Zip (not on PATH by itself: found by its folder)
    if (-not (Get-Command 7z -ErrorAction SilentlyContinue)) {
        $sz = Find-First @((Join-Path $pf64 '7-Zip\7z.exe'), (Join-Path $pf86 '7-Zip\7z.exe'))
        if ($sz) { $env:PATH = (Split-Path $sz) + ';' + $env:PATH }
    }
    $sz = Get-Command 7z -ErrorAction SilentlyContinue
    if ($sz) { & $row 'OK' 'tool' '7-Zip' $sz.Source } else { & $row 'MISSING' 'tool' '7-Zip' '7-Zip' "winget install --id 7zip.7zip $WingetFlags" }

    # Inno Setup 6 (found by its folder). Inno Setup 7 is a separate program
    # that the installer script hasn't been made or tested with; 6 installs beside it.
    $innoDirs = { param($n) @((Join-Path $pf86 "Inno Setup $n\ISCC.exe"), (Join-Path $pf64 "Inno Setup $n\ISCC.exe"),
                              (Join-Path $env:LOCALAPPDATA "Programs\Inno Setup $n\ISCC.exe")) }
    $script:Iscc = Find-First (& $innoDirs 6)
    if (-not $script:Iscc) {
        $c = Get-Command iscc -ErrorAction SilentlyContinue
        if ($c -and $c.Source -notmatch 'Inno Setup [7-9]') { $script:Iscc = $c.Source }
    }
    $innoLine = "winget install --id JRSoftware.InnoSetup $WingetFlags"
    if ($script:Iscc) { & $row 'OK' 'tool' 'Inno Setup 6' $script:Iscc }
    else {
        $i7 = Find-First (& $innoDirs 7)
        $t = if ($i7) { "Inno Setup 7 is here ($i7), but the installer is made with Inno Setup 6, which installs beside it" } else { 'Inno Setup 6' }
        & $row 'MISSING' 'tool' 'Inno Setup 6' $t $innoLine
    }

    # FFmpeg: only the format test and the 4K check need it, and the format
    # test needs one with every encoder its clips ask for (see Find-ClipFfmpeg).
    $ffInstall = "winget install --id Gyan.FFmpeg $WingetFlags"
    $checker = Get-ClipChecker $Root
    if ($script:Python -and $checker) {
        $found = Find-ClipFfmpeg $script:Python $checker
        if ($found.Path) {
            $t = "$($found.Path), with every encoder the format test needs"
            if ($found.Tried) { $t += " (not used: $($found.Tried -join '; '))" }
            & $row 'OK' 'tool' 'FFmpeg' $t
        } elseif ($found.Tried) {
            # FFmpeg is here but would make the format test fail. When winget
            # can fix that, it is MISSING, so it is fixed before the long build
            # (the build itself still runs without it: see 'Check the tools').
            $fix = Get-ClipFfmpegFix $found
            $t = "no FFmpeg here can make every sample clip, so the format test would fail: $($found.Tried -join '; ')"
            if ($fix) { & $row 'MISSING' 'tool' 'FFmpeg' $t $fix }
            else { & $row 'OPTIONAL' 'tool' 'FFmpeg' "$t. Fix: $(Get-ClipFfmpegAdvice $found)" }
        } else {
            & $row 'OPTIONAL' 'tool' 'FFmpeg' 'not installed: without it the format test and the 4K check are skipped' $ffInstall
        }
    } else {
        # No Python yet to run the check: the build checks the encoders itself.
        $f = @(Get-FfmpegCandidates | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf }) | Select-Object -First 1
        if ($f) { & $row 'OK' 'tool' 'FFmpeg' "$f (its encoders are checked when the build runs)" }
        else { & $row 'OPTIONAL' 'tool' 'FFmpeg' 'not installed: without it the format test and the 4K check are skipped' $ffInstall }
    }

    # winget, which installs whatever is missing
    $missing = @($rows | Where-Object { $_.State -in 'MISSING', 'OPTIONAL' })
    if ($missing -and -not (Get-Command winget -ErrorAction SilentlyContinue)) {
        $state = if (@($missing | Where-Object { $_.State -eq 'MISSING' -and $_.Tool -ne 'FFmpeg' })) { 'STOP' } else { 'INFO' }
        & $row $state 'pc' 'winget' ("winget, Windows' own installer, isn't on this PC (for example Windows 10 LTSC, or an older Windows 10 " +
            'without "App Installer" from the Microsoft Store), so the tools above can''t be installed with these commands')
    }

    # Free disk space: Qt, libmpv, the build and the test clips in this
    # folder; Visual Studio on the Windows drive.
    $need = @{}
    $rootDrive = [System.IO.Path]::GetPathRoot($Root)
    $need[$rootDrive] = [int64]$(if (Test-Path (Join-Path $Deps 'Qt')) { 2GB } else { 5GB })
    if (-not $script:VsPath) {
        $sysDrive = [System.IO.Path]::GetPathRoot($env:SystemRoot)
        $need[$sysDrive] = [int64]$need[$sysDrive] + 7GB
    }
    foreach ($d in $need.Keys) {
        $free = $null
        try { $free = (New-Object System.IO.DriveInfo $d).AvailableFreeSpace } catch { }
        if ($null -eq $free) { & $row 'INFO' 'pc' "Disk $d" 'free space unknown'; continue }
        $t = '{0:N1} GB free, about {1:N0} GB needed' -f ($free / 1GB), ($need[$d] / 1GB)
        if ($free -ge $need[$d]) { & $row 'OK' 'pc' "Disk $d" $t } else { & $row 'STOP' 'pc' "Disk $d" "only $t" }
    }

    # Your own Video Player (the installer test has to uninstall it)
    $mine = Get-InstalledPlayer
    if ($mine) { & $row 'INFO' 'info' 'Your Video Player' "installed for you in $mine" }
    elseif (Test-Path $UninstallKey) { & $row 'INFO' 'info' 'Your Video Player' 'only a test copy left by an earlier run (the build removes it)' }
    else { & $row 'INFO' 'info' 'Your Video Player' 'not installed for you' }

    return $rows
}

function Write-ToolReport($rows) {
    foreach ($r in $rows) {
        $color = switch ($r.State) { 'OK' { 'Green' } 'INFO' { 'Gray' } 'MISSING' { 'Yellow' } 'OPTIONAL' { 'Yellow' } default { 'Red' } }
        Write-Host ('  {0,-8} {1}: {2}' -f $r.State, $r.Tool, $r.Text) -ForegroundColor $color
        if ($r.Fix) { Write-Host "           install with:  $($r.Fix)" -ForegroundColor $color }
    }
}

if ($CheckTools) {
    Write-Host 'Video Player build: checking this PC and its tools (nothing is changed)'
    try { $rows = @(Get-ToolReport) }
    catch {
        Write-Host "Result: STOP (the check itself failed: $($_.Exception.Message))" -ForegroundColor Red
        exit 2
    }
    Write-ToolReport $rows
    $states = @($rows | ForEach-Object { $_.State })
    if ($states -contains 'STOP' -or $states -contains 'YOU') {
        Write-Host 'Result: STOP (see the STOP or YOU lines above: those are for you, not for an install command)' -ForegroundColor Red
        exit 2
    }
    if ($states -contains 'MISSING') {
        Write-Host 'Result: INSTALL (run each "install with" command above, one at a time, then run this check again)' -ForegroundColor Yellow
        exit 1
    }
    Write-Host 'Result: READY' -ForegroundColor Green
    exit 0
}

if ($Clean) {
    foreach ($d in $Build, $Stage, $Dist) { if (Test-Path $d) { Remove-Item -Recurse -Force $d } }
}
New-Item -ItemType Directory -Force $Dist, $Deps | Out-Null
# Results of an earlier run must not show up as this run's.
Remove-Item -Recurse -Force (Join-Path $Dist 'format-results') -ErrorAction SilentlyContinue
Get-ChildItem $Dist -Filter 'VideoPlayer-*-windows-x64-setup.exe' -ErrorAction SilentlyContinue | Remove-Item -Force
Remove-Item (Join-Path $Dist 'local-build-summary.txt') -Force -ErrorAction SilentlyContinue   # written again at the end
$LogFile = Join-Path $Dist 'local-build-log.txt'
try { Start-Transcript -Path $LogFile -Force | Out-Null } catch { }

# --- keep the PC awake ----------------------------------------------------------
# A laptop on battery, or a short sleep or screen-off time, would sleep or
# blank the screen during the long first run and its window tests. Windows
# is asked to stay awake, screen on, for as long as this script runs (the
# request ends with it). A lock forced by an organisation's policy may still
# lock the screen.
$script:Awake = $false
$script:EngineEnvWas = @{}   # the engine's environment before this run (step 5)
try {
    if (-not ('VideoPlayerBuild.Power' -as [type])) {
        Add-Type -Namespace VideoPlayerBuild -Name Power -MemberDefinition `
            '[DllImport("kernel32.dll")] public static extern uint SetThreadExecutionState(uint esFlags);'
    }
    # ES_CONTINUOUS (0x80000000) + ES_SYSTEM_REQUIRED (1) + ES_DISPLAY_REQUIRED (2),
    # written in decimal: Windows PowerShell reads 0x80000000 as a negative Int32.
    $script:Awake = ([VideoPlayerBuild.Power]::SetThreadExecutionState([uint32]2147483651) -ne 0)
} catch { }
if ($script:Awake) { Write-Host 'Keeping the PC and its screen awake while this runs.' }
else { Write-Host 'Note: could not ask Windows to stay awake: keep the PC plugged in and awake.' -ForegroundColor Yellow }

$Results = [ordered]@{}
$Causes = @{}   # each failed step's "why:" lines for the summary, by the step's name
$Notes = @{}    # a test step's "not tested:" and "note:" lines, by the step's name (Get-TestNotes)

# --- an existing install of the player --------------------------------------------
# The smoke test installs the new build for this user with the same app id,
# then uninstalls it; if Video Player is already installed for this user,
# that would take its Start menu entry and "Open with" entries with it, and
# leave no player installed if the test then failed. So ask first, now,
# before the long build: either the smoke test installs this build over the
# installed copy, in its folder, as an upgrade (the settings and "Open with"
# entries stay), checks it there and leaves it installed, or the smoke test
# is skipped and the installed copy stays as it is. (-Install means yes.)
$SmokeName = 'Smoke test (install for this user, play 3 files, uninstall)'
$script:PreviousDir = Get-InstalledPlayer   # not a test copy left by a failed run or check
$script:KeepInstalled = $false
if ($script:PreviousDir -and -not $Install) {
    Write-Host ''
    Write-Host "Video Player is already installed for you, in $script:PreviousDir." -ForegroundColor Yellow
    Write-Host 'The smoke test can install this new build over it, in its folder, as an upgrade: your settings and "Open with" entries stay, and this build stays installed (even if a later check fails).' -ForegroundColor Yellow
    $answer = ''
    try { $answer = Read-Host 'Replace your installed Video Player with this build? Type y and Enter for yes; just Enter keeps it and skips the smoke test' } catch { }
    # As a string: with no input at all (a shell that gives the script none,
    # as Claude Code's), Windows PowerShell 5.1's Read-Host gives an empty
    # result, not '', and -notmatch on that gives nothing, so no answer
    # replaced the installed copy (the PC's 0.5.0 check).
    if ("$answer" -notmatch '^\s*(y|yes)\s*$') {
        $script:KeepInstalled = $true
        Write-Host 'Keeping your installed copy; the smoke test will be skipped.'
    }
}
if ($script:PreviousDir -and -not $script:KeepInstalled) {
    $SmokeName = 'Smoke test (install over your copy, play 3 files, keep it)'
    Write-Host 'Please keep Video Player closed while this runs: this build is not installed over your copy while Video Player is open.' -ForegroundColor Yellow
}

$Failed = $false    # any step or check failed: the verdict is FAIL
$Blocked = $false   # a build step failed: later steps can't run
$StartedAll = Get-Date

function Banner($text) { Write-Host ''; Write-Host "=== $text" -ForegroundColor Cyan }

# --- why a step failed -----------------------------------------------------------
# Under each FAIL line the summary says why, so the summary alone is enough:
# the step's own message (what it threw), then up to two lines of what its
# programs printed (Native keeps them while the step runs), chosen by the
# rules in failure-causes.txt beside this script. build-macos.sh reads the
# same file; tests/packaging/failure_causes_test.py checks it on Linux.
$script:StepOutput = $null   # a step's first program lines (Add-StepOutput)
$script:StepTail = $null     # and its last ones
$script:CauseRules = @()
$causeFile = Join-Path $PSScriptRoot 'failure-causes.txt'
if (Test-Path -LiteralPath $causeFile) {
    foreach ($l in @(Get-Content -LiteralPath $causeFile)) {
        if ($l -match '^#' -or $l -notmatch '\S') { continue }
        if ($l -match '^(\S+)\s+(.+)$') { $script:CauseRules += [pscustomobject]@{ Kind = $Matches[1]; Re = $Matches[2] } }
    }
}

# A line tidied as the rules expect: no colour codes, single spaces, no
# "<n>: " test number of ctest -V in front, the home folder written as ~.
function Format-CauseLine([string]$s) {
    if (-not $s) { return '' }
    $s = $s -replace ([string][char]27 + '\[[0-9;?]*[A-Za-z]'), ''
    $s = ($s -replace '\s+', ' ').Trim()   # a message's line breaks too
    $s = $s -replace '^[0-9]+: ', ''   # ctest -V's test number
    if ($env:USERPROFILE) {
        $s = $s -replace ([regex]::Escape($env:USERPROFILE + '\')), '~\'
        $s = $s -replace ([regex]::Escape(($env:USERPROFILE -replace '\\', '/') + '/')), '~/'   # as CMake and Qt write it
    }
    return $s
}
# A line longer than $limit is cut to fit with '...'. .NET counts a string in
# UTF-16 units, and a letter outside the BMP (an emoji, say, in a file or
# user name) takes two of them: the cut steps back one so that it never
# leaves the first half of such a pair alone, a broken character on the
# owner's screen (tests/packaging/failure_causes_test.py checks it).
function Limit-CauseLine([string]$s, [int]$limit = 200) {
    if ($s.Length -le $limit) { return $s }
    $n = $limit - 3
    if ($n -gt 0 -and [char]::IsHighSurrogate($s, $n - 1)) { $n-- }
    return $s.Substring(0, $n) + '...'
}

# Get-StepCause <message> <lines> [max]: the step's message, then up to <max>
# lines of its output that say why it failed (failure-causes.txt: its own
# reason first, else a crash or a tool's error, else plain words of failure;
# more than fit: the first ones and the last, with "[+N more ...]"; none: its
# last lines). A failed test's Actual and Expected lines, and the line under
# CMake's "CMake Error at ...:" heading, are joined onto the line they belong
# to; such a line is cut at 300 characters, any other at 200. Step's marker
# where it left out the middle of a long step ("[... <n> lines left out
# here: ...]") is no cause and ends any join or list, so nothing joins across
# the cut; "[+N more ...]" then also says how many lines were not read.
function Get-StepCause([string]$message, $lines, [int]$max = 2) {
    $cands = New-Object System.Collections.Generic.List[object]
    $seen = New-Object 'System.Collections.Generic.HashSet[string]'
    $inList = $null
    $itemOf = $null     # the line that a following Actual/Expected line joins
    $joinNext = $null   # the heading that the next line joins (kind 2+)
    $prev = ''
    $last = ''
    $unread = 0         # lines left out at Step's cut marker
    foreach ($raw in @($lines)) {
        $s = Format-CauseLine ([string]$raw)
        if (-not $s) { continue }
        if ($s -cmatch '^\[\.\.\. ([0-9]+) lines left out here') {
            $unread += [long]$Matches[1]
            $joinNext = $null; $inList = $null; $itemOf = $null
            continue
        }
        $prev = $last
        $last = $s
        if ($joinNext) {
            $joinNext.Text = $joinNext.Text + ' ' + $s
            $joinNext.Joined = $true
            $joinNext = $null
            continue
        }
        if ($inList) {
            if ($s -cmatch '^([0-9]+ )?- ') {
                $sep = if ($inList.Items -gt 0) { '; ' } else { ' ' }
                $inList.Items = $inList.Items + 1
                $inList.Text = $inList.Text + $sep + ($s -creplace '^([0-9]+ )?- ', '')
                $inList.Joined = $true
                continue
            }
            $inList = $null
        }
        if ($itemOf) {
            $isItem = $false
            foreach ($r in $script:CauseRules) { if ($r.Kind -eq 'item' -and $s -cmatch $r.Re) { $isItem = $true; break } }
            if ($isItem) {
                $itemOf.Text = $itemOf.Text + '; ' + $s
                $itemOf.Joined = $true
                continue
            }
            $itemOf = $null
        }
        $kind = ''
        $lower = $s.ToLowerInvariant()
        foreach ($r in $script:CauseRules) {
            if ($r.Kind -eq 'item') { continue }
            if ($r.Kind -eq '3') {
                if ($lower -cmatch $r.Re) { $kind = '3'; break }
            } elseif ($s -cmatch $r.Re) {
                $kind = $r.Kind; break
            }
        }
        if (-not $kind -or $kind -eq 'skip') { continue }
        if ($s.Length -gt 15 -and $message -and $message.Contains($s)) { continue }   # the message says it already
        if (-not $seen.Add($s)) { continue }
        $tier = if ($kind -eq 'list') { 1 } else { [int]($kind.TrimEnd('+')) }
        $c = [pscustomobject]@{ Index = $cands.Count; Text = $s; Tier = $tier; Items = 0; Joined = $false }
        $cands.Add($c)
        if ($kind -eq 'list') { $inList = $c } else { $itemOf = $c }
        if ($kind.EndsWith('+')) { $joinNext = $c }
    }
    $t1 = @($cands | Where-Object { $_.Tier -eq 1 })
    $t2 = @($cands | Where-Object { $_.Tier -eq 2 })
    $t3 = @($cands | Where-Object { $_.Tier -eq 3 })
    $pick = New-Object 'System.Collections.Generic.HashSet[int]'
    $more = 0
    $from = if ($t1.Count -gt 0) { $t1 } elseif ($t2.Count -gt 0) { $t2 } else { $t3 }
    if ($from.Count -le $max) {
        foreach ($c in $from) { [void]$pick.Add($c.Index) }
    } else {
        for ($i = 0; $i -lt ($max - 1); $i++) { [void]$pick.Add($from[$i].Index) }
        [void]$pick.Add($from[$from.Count - 1].Index)
        $more = $from.Count - $max
    }
    if ($t1.Count -gt 0) {
        foreach ($c in $t2) { if ($pick.Count -ge $max) { break }; [void]$pick.Add($c.Index) }
    }
    $out = @()
    if ($message) { $out += Limit-CauseLine (Format-CauseLine $message) }
    $shown = @($cands | Where-Object { $pick.Contains($_.Index) })
    for ($i = 0; $i -lt $shown.Count; $i++) {
        $line = Limit-CauseLine $shown[$i].Text $(if ($shown[$i].Joined) { 300 } else { 200 })
        if ($i -eq ($shown.Count - 1) -and $more -gt 0) {
            $note = if ($unread -gt 0) { " [+$more more like these, and $unread lines unread, in the log]" } else { " [+$more more like these in the log]" }
            $line += $note
        }
        $out += $line
    }
    if ($shown.Count -eq 0) {
        if ($prev) { $out += Limit-CauseLine $prev }
        if ($last) { $out += Limit-CauseLine $last }
    }
    return ,$out
}

# Runs one step. A failed step blocks every later one; a failed check (-Check)
# is recorded and the other checks still run.
function Step($name, [scriptblock]$body, [switch]$Check) {
    if ($script:Blocked) { $script:Results[$name] = 'NOT RUN'; return }
    Banner $name
    $t = Get-Date
    $script:CurrentStep = $name   # for a run that stops in this step (the summary)
    $script:StepStart = $t
    $script:StepOutput = New-Object System.Collections.Generic.List[string]
    $script:StepTail = New-Object 'System.Collections.Generic.Queue[string]'
    $script:StepDropped = 0
    try {
        & $body
        $script:Results[$name] = 'PASS ({0:N0} s)' -f ((Get-Date) - $t).TotalSeconds
    } catch {
        $msg = $_.Exception.Message
        Write-Host "FAILED: $msg" -ForegroundColor Red
        $script:Results[$name] = 'FAIL'
        try {
            # A marker where Add-StepOutput left lines out, so that no join
            # or list in Get-StepCause reaches across the cut.
            $cut = @(if ($script:StepDropped -gt 0) { "[... $($script:StepDropped) lines left out here: the log has them ...]" })
            $script:Causes[$name] = Get-StepCause $msg (@($script:StepOutput) + $cut + @($script:StepTail))
        } catch { $script:Causes[$name] = @($msg) }
        $script:Failed = $true
        if (-not $Check) { $script:Blocked = $true }
    } finally {
        $script:StepOutput = $null
        $script:StepTail = $null
    }
    $script:CurrentStep = ''
}
function Skip($name, $why) {
    $script:Results[$name] = if ($script:Blocked) { 'NOT RUN' } else { "SKIPPED ($why)" }
}

# A step that runs Setup over a copy that Video Player may be open from.
# Setup is told not to close any app (/NOCLOSEAPPLICATIONS): a player opened
# in the seconds between the last look and Setup's own check then makes
# Setup stop, before it changes a file (the installer replaces
# VideoPlayer.exe first), and leaves the copy as it was. The step's body
# sets $script:StoppedByPlayer to the reason when that is why it failed:
# then the step is SKIPPED with that reason, not a failure of the build, as
# when the player was open at the last look.
function Step-Install($name, [scriptblock]$body) {
    $failedBefore = $script:Failed
    $script:StoppedByPlayer = ''
    Step $name -Check $body
    if ($script:StoppedByPlayer -and "$($script:Results[$name])" -eq 'FAIL') {
        $script:Failed = $failedBefore
        $script:Causes.Remove($name)
        $script:Results[$name] = "SKIPPED ($script:StoppedByPlayer)"
    }
}

function Exec($what) {   # throw if the last native command failed
    if ($LASTEXITCODE -ne 0) { throw "$what failed (exit code $LASTEXITCODE)" }
}

# A step's program lines, kept for its why: lines: its first 5000 and its
# last 15000, so the end of a long step, where it failed, is always there;
# StepDropped counts the lines left out between them.
$script:StepHeadMax = 5000
$script:StepTailMax = 15000
$script:StepDropped = 0
function Add-StepOutput([string]$line) {
    if ($null -eq $script:StepOutput) { return }
    if ($script:StepOutput.Count -lt $script:StepHeadMax) { $script:StepOutput.Add($line); return }
    $script:StepTail.Enqueue($line)
    if ($script:StepTail.Count -gt $script:StepTailMax) { [void]$script:StepTail.Dequeue(); $script:StepDropped++ }
}

# Runs a program with its output also in the log (Windows PowerShell's
# transcript misses output that bypasses the pipeline), then checks its exit
# code. Its error output comes along as text (a tool's error, as "CMake Error"
# or git's "fatal:", is often only there). Inside a step, its lines are kept
# too, for the summary's "why:" lines (Get-StepCause).
function Native($what, [scriptblock]$cmd) {
    # In this function only: under 'Stop', Windows PowerShell 5.1 turns a
    # program's first error line into an exception. Any other error (a
    # program not found, a cmdlet's error) is still thrown, after the output.
    $ErrorActionPreference = 'Continue'
    $other = $null
    & $cmd 2>&1 | ForEach-Object {
        $line = $_
        if ($_ -is [System.Management.Automation.ErrorRecord]) {
            if ($_.FullyQualifiedErrorId -notlike 'NativeCommandError*') {
                if ($null -eq $other) { $other = $_ }
                return
            }
            # (5.1 shows an empty error line as the text System.Management.Automation.RemoteException)
            $line = "$_"
            if ($line -match 'RemoteException$') { $line = '' }
        }
        Add-StepOutput ([string]$line)
        $line
    } | Out-Host
    if ($null -ne $other) { throw $other }
    Exec $what
}

# A file of the code being built, else this checkout's copy.
function From-Src($rel) {
    $p = Join-Path $Src $rel
    if (Test-Path $p) { return $p }
    return (Join-Path $Root $rel)
}

# --- the steps, in one try block -----------------------------------------------
# From here to the summary, the script runs in one try block, left
# unindented: its finally block, the summary, also runs when the run stops
# early (Ctrl+C, or an error outside a step's own checks), so that what the
# run has is still saved beside the log and copied, and says that it stopped.
$script:CurrentStep = ''   # the step running now (Step)
$script:StepStart = $null
$script:RunStopped = 'interrupted (Ctrl+C)'   # cleared once the steps have run
try {

# --- 0. the code -----------------------------------------------------------------
if ($Branch) {
    Step "Get branch $Branch" {
        Update-PathFromRegistry
        if (-not (Get-Command git -ErrorAction SilentlyContinue)) { throw "Git is missing:  winget install --id Git.Git $WingetFlags" }
        Native 'git fetch' { & git -C $Root fetch origin "+refs/heads/${Branch}:refs/remotes/origin/$Branch" }
        if (Test-Path (Join-Path $Src '.git')) {
            Native 'git checkout' { & git -C $Src checkout --quiet --detach "origin/$Branch" }
        } else {
            New-Item -ItemType Directory -Force (Join-Path $Root 'work') | Out-Null
            Native 'git worktree add' { & git -C $Root worktree add --quiet --detach $Src "origin/$Branch" }
        }
        Native 'git log' { & git -C $Src log -1 --format='%h %s' }
    }
}

# --- 1. tools ------------------------------------------------------------------
$script:Python = $null
$script:Iscc = $null
$script:VsPath = $null

Step 'Check the tools' {
    $rows = @(Get-ToolReport)
    Write-ToolReport $rows
    # Tools only: a build by hand also runs with another Python 3.10+, and
    # this PC's own lines (processor, disk) are warnings here.
    # FFmpeg only matters to the format test, which says what is wrong itself.
    $bad = @($rows | Where-Object { $_.Kind -eq 'tool' -and $_.State -in 'MISSING', 'YOU' -and
                                    -not ($_.Tool -eq 'Python' -and $script:Python) -and $_.Tool -ne 'FFmpeg' })
    if ($bad) {
        Write-Host ''
        Write-Host 'Install these first (each command in a PowerShell window), then run this again (no new window needed):' -ForegroundColor Yellow
        $bad | ForEach-Object { Write-Host "  - $($_.Tool): $(if ($_.Fix) { $_.Fix } else { $_.Text })" -ForegroundColor Yellow }
        throw "$($bad.Count) tool(s) missing: $(@($bad | ForEach-Object { $_.Tool }) -join ', ')"
    }
}

# --- 2. MSVC environment --------------------------------------------------------
Step 'Set up the C++ compiler (MSVC x64)' {
    if ((Get-Command cl -ErrorAction SilentlyContinue) -and $env:VSCMD_ARG_TGT_ARCH -eq 'x64') {
        Write-Host 'Already in an x64 developer environment.'
    } else {
        $vcvars = Join-Path $script:VsPath 'VC\Auxiliary\Build\vcvars64.bat'
        if (-not (Test-Path $vcvars)) { throw "no $vcvars" }
        # The environment comes back through a file in UTF-16 (a cmd /u that
        # runs only the set), not through cmd's output: that is in the
        # console's code page, which would turn the letters of a user name
        # outside it into '?' in TEMP, USERPROFILE and PATH for the rest of
        # the build.
        $envFile = Join-Path ([System.IO.Path]::GetTempPath()) ('vp-vcvars-' + [guid]::NewGuid() + '.txt')
        try {
            & cmd.exe /d /c "`"$vcvars`" >nul 2>&1 && cmd /d /u /c set >`"$envFile`""
            Exec 'vcvars64.bat'
            $envLines = @(Get-Content -LiteralPath $envFile -Encoding Unicode)
        } finally {
            Remove-Item -LiteralPath $envFile -Force -ErrorAction SilentlyContinue
        }
        foreach ($line in $envLines) {
            if ($line -match '^([^=]+)=(.*)$') { Set-Item -Path "env:$($Matches[1])" -Value $Matches[2] }
        }
    }
    foreach ($tool in 'cl', 'lib', 'dumpbin') {
        if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) { throw "$tool is not on PATH after vcvars64.bat" }
    }
    Write-Host "cl: $((Get-Command cl).Source)"
}

# --- 3. Python tools ------------------------------------------------------------
$Venv = Join-Path $Deps 'venv'
$VenvPy = Join-Path $Venv 'Scripts\python.exe'
Step 'Python tools (aqtinstall, CMake, Ninja)' {
    $want = ($PipPackages -join ' ')
    $stamp = Join-Path $Venv '.packages'
    if ((Test-Path $VenvPy) -and (Test-Path $stamp) -and ((Get-Content -Raw $stamp).Trim() -eq $want)) {
        Write-Host "Up to date: $want"
    } else {
        if (Test-Path $Venv) { Remove-Item -Recurse -Force $Venv }
        $pyArgs = @($script:Python | Select-Object -Skip 1) + @('-m', 'venv', $Venv)
        Native 'python -m venv' { & $script:Python[0] @pyArgs }
        Native 'pip install' { & $VenvPy -m pip install --quiet --disable-pip-version-check @PipPackages }
        Set-Content -Path $stamp -Value $want
    }
    $env:PATH = (Join-Path $Venv 'Scripts') + ';' + $env:PATH
    Native 'cmake --version' { @(& cmake --version)[0] }
    Native 'ninja --version' { & ninja --version }
}

# --- 4. Qt ----------------------------------------------------------------------
$script:QtDir = $null
Step "Qt $QtVersion ($QtArch)" {
    $qtRoot = Join-Path $Deps 'Qt'
    $find = { Get-ChildItem -Path (Join-Path $qtRoot $QtVersion) -Directory -ErrorAction SilentlyContinue |
              Where-Object { Test-Path (Join-Path $_.FullName 'lib\cmake\Qt6\Qt6Config.cmake') } |
              Select-Object -First 1 }
    $dir = & $find
    if (-not $dir) {
        Write-Host 'Downloading Qt (about 1 GB unpacked; this takes a while once)...'
        Native 'aqt install-qt' { & aqt install-qt --outputdir $qtRoot windows desktop $QtVersion $QtArch }
        $dir = & $find
        if (-not $dir) { throw "aqt finished but no Qt6Config.cmake under $qtRoot\$QtVersion" }
    }
    $script:QtDir = $dir.FullName
    $env:PATH = (Join-Path $script:QtDir 'bin') + ';' + $env:PATH   # the tests load Qt's DLLs
    Write-Host "Qt: $script:QtDir"
}

# --- 5. libmpv ------------------------------------------------------------------
$MpvDir = Join-Path $Deps 'mpv'
# The engine choice reaches the getter and the smoke test (which checks that
# the installed notices are the engine's) through the environment. In a
# PowerShell window that environment outlasts the script, so the values from
# before are put back at the end (see the summary): a later run with the
# default engine must not be handed this run's archive and checksum.
foreach ($n in 'VP_LIBMPV_ENGINE', 'VP_LIBMPV_ARCHIVE', 'MPV_DEV_SHA256') {
    $script:EngineEnvWas[$n] = [Environment]::GetEnvironmentVariable($n)
}
$env:VP_LIBMPV_ENGINE = $Engine
if ($EngineArchive) { $env:VP_LIBMPV_ARCHIVE = (Resolve-Path $EngineArchive).Path }
if ($EngineSha256) { $env:MPV_DEV_SHA256 = $EngineSha256 }
Step "libmpv ($Engine engine, pinned package, SHA-256 checked)" {
    $getter = From-Src 'scripts\ci\get-libmpv-windows.ps1'
    # The pin lives in that script; the engine and a given package are part of it.
    $pin = (Get-FileHash $getter -Algorithm SHA256).Hash + "|$Engine|$env:VP_LIBMPV_ARCHIVE|$env:MPV_DEV_ASSET|$env:MPV_DEV_SHA256"
    $stamp = Join-Path $MpvDir '.pin'
    if ((Test-Path (Join-Path $MpvDir 'mpv.lib')) -and (Test-Path $stamp) -and ((Get-Content -Raw $stamp).Trim() -eq $pin)) {
        Write-Host "Up to date in $MpvDir"
    } else {
        & $getter -Dest $MpvDir   # throws on any failure
        if (-not (Test-Path (Join-Path $MpvDir 'mpv.lib'))) { throw "no mpv.lib in $MpvDir after the download" }
        Set-Content -Path $stamp -Value $pin
    }
}

# --- 6. build and test ----------------------------------------------------------
Step 'Configure (CMake)' {
    Native 'cmake configure' {
        & cmake -S $Src -B $Build -G Ninja -DCMAKE_BUILD_TYPE=Release `
            "-DCMAKE_PREFIX_PATH=$script:QtDir" "-DMPV_DIR=$MpvDir" -DVP_UI_TESTS=ON
    }
}
Step 'Build' {
    Native 'cmake --build' { & cmake --build $Build }
}
# --- tests that didn't run -------------------------------------------------------
# Under the two test steps the summary names each test that didn't run on
# this PC, and why ("not tested:"), and how a test measured or pressed keys
# ("note:"), so that a skip never reads as a pass. test-notes.py, beside this
# script, reads ctest's own log (Testing\Temporary\LastTest.log, which keeps
# every test's whole output, a passed one's too) and what ctest printed (for
# its "The following tests did not run:" list: the log says "Test Passed."
# for a skipped or disabled test too). It prints the same lines as
# build-macos.sh's NOTES_AWK, so both summaries read alike;
# tests/packaging/pc_not_tested_summary_test.py checks both on Linux.
$LastTestLog = Join-Path $Build 'Testing\Temporary\LastTest.log'
$CtestOutput = Join-Path $Build 'ctest-output.txt'
$WindowOutput = Join-Path $Build 'window-size-output.txt'

# Save-StepOutput <file>: what the running step's programs printed (Native
# keeps it: the first 5000 lines and the last 15000), into <file>.
function Save-StepOutput([string]$path) {
    try { @(@($script:StepOutput) + @($script:StepTail)) | Set-Content -LiteralPath $path -Encoding UTF8 } catch { }
}

# Get-TestNotes <files>: the "not tested:" and "note:" lines for a ctest run
# (its LastTest.log and its saved output), or one note line that says they
# could not be read.
function Get-TestNotes([string[]]$Files) {
    # In this function only: a program's error output is text (see Native).
    $ErrorActionPreference = 'Continue'
    $out = Join-Path $Build 'test-notes.txt'
    Remove-Item -LiteralPath $out -Force -ErrorAction SilentlyContinue
    $why = 'no Python in deps\venv'
    try {
        if (Test-Path -LiteralPath $VenvPy) {
            $said = @(& $VenvPy -I (Join-Path $PSScriptRoot 'test-notes.py') --out $out @Files 2>&1 | ForEach-Object { "$_" } |
                Where-Object { $_ -and $_ -notmatch 'RemoteException$' })
            if ($LASTEXITCODE -eq 0 -and (Test-Path -LiteralPath $out)) {
                # The home folder as ~, as in the why: lines (Format-CauseLine).
                return @(Get-Content -LiteralPath $out -Encoding UTF8 | Where-Object { $_ } | ForEach-Object { Format-CauseLine $_ })
            }
            $why = "test-notes.py: exit code $LASTEXITCODE$(if ($said.Count) { '; ' + $said[-1] })"
        }
    } catch { $why = "test-notes.py: $($_.Exception.Message)" }
    return @(Limit-CauseLine "note: the tests that didn't run could not be listed ($why): see ctest's lines in $LogFile" 300)
}

# Test-OnlyKnownFailures: whether the ctest run that just failed failed only
# where plain main fails on the owner's PC too (tests\known-failures-windows.txt,
# which scripts\local\test.ps1 doesn't count either). known-failures.py,
# beside this script, decides from ctest's own log and what it printed, and
# writes one "known:" or "new:" line a failure into $KnownFailures. A crash,
# a timeout, a test that ended early and any failure not on the list count.
$KnownFailures = Join-Path $Build 'known-failures.txt'
function Test-OnlyKnownFailures {
    # In this function only: a program's error output is text (see Native).
    $ErrorActionPreference = 'Continue'
    if (-not (Test-Path -LiteralPath $VenvPy)) { return $false }
    $list = From-Src 'tests\known-failures-windows.txt'
    if (-not (Test-Path -LiteralPath $list)) { return $false }
    & $VenvPy -I (Join-Path $PSScriptRoot 'known-failures.py') --out $KnownFailures $list $LastTestLog $CtestOutput 2>&1 |
        ForEach-Object { Write-Host "$_" }
    $only = ($LASTEXITCODE -eq 0)
    if (Test-Path -LiteralPath $KnownFailures) {
        Get-Content -LiteralPath $KnownFailures -Encoding UTF8 | Where-Object { $_ } | ForEach-Object { Write-Host $_ }
    }
    if ($only) { Write-Host 'Only failures that plain main has on this PC too (tests\known-failures-windows.txt): not counted.' }
    return $only
}

# tst_window depends on keyboard focus, so it runs on Linux only (as in CI);
# the window-size test has its own step below. ctest's own log and what it
# printed are kept for the "not tested:" lines (Get-TestNotes); old ones are
# deleted first, so they can never stand in for this run's. A run that
# failed only where plain main fails here too passes (Test-OnlyKnownFailures),
# so that the installer is still made.
Step 'Tests (ctest)' {
    Remove-Item -LiteralPath $LastTestLog, $CtestOutput, $KnownFailures -Force -ErrorAction SilentlyContinue
    # QtTest writes nothing when its program has no console (a shell with
    # none, as Claude Code's): every Qt test's output in ctest's log was
    # empty, and known-failures.py called each failed program new (the PC's
    # 0.5.0 check). Qt writes to the error output then, which ctest keeps.
    $stderrLogging = $env:QT_FORCE_STDERR_LOGGING
    $env:QT_FORCE_STDERR_LOGGING = '1'
    $failed = $null
    try {
        try {
            Native 'ctest' { & ctest --test-dir $Build --output-on-failure -E '^tst_window' }
        } catch {
            $failed = $_
        }
    } finally {
        Save-StepOutput $CtestOutput
        $env:QT_FORCE_STDERR_LOGGING = $stderrLogging
    }
    if ($null -ne $failed) {
        # Only ctest's own failure (Exec's message), never ctest missing.
        if ($failed.Exception.Message -notlike 'ctest failed (exit code *' -or -not (Test-OnlyKnownFailures)) { throw $failed }
    }
}
# Whatever it gave: each test that didn't run, and why, as "not tested:".
# tst_window never runs here (the step leaves it out), so it is named too.
# And each known failure that was not counted, as a "note:".
if ($Results['Tests (ctest)'] -ne 'NOT RUN') {
    $known = @()
    if ($Results['Tests (ctest)'] -like 'PASS*' -and (Test-Path -LiteralPath $KnownFailures)) {
        $known = @(Get-Content -LiteralPath $KnownFailures -Encoding UTF8 | Where-Object { $_ -like 'known: *' } |
            ForEach-Object { $kf = $_.Substring(7) -split ' ', 2; "note: $($kf[0]): $($kf[1]) failed, a known failure on this PC (not counted)" })
    }
    $Notes['Tests (ctest)'] = @("not tested: tst_window: the whole test (left out on a PC: it needs the keyboard's focus; Linux CI runs it)") +
        @(Get-TestNotes -Files $LastTestLog, $CtestOutput) + $known
}

# --- 7-9. install folder, installer, smoke test ----------------------------------

# A failed smoke test can leave its temporary install behind; remove it.
function Remove-SmokeLeftover {
    if (-not (Test-Path $UninstallKey)) { return }
    $loc = (Get-ItemProperty $UninstallKey -ErrorAction SilentlyContinue).InstallLocation
    if ($loc -notmatch $TestCopyPattern) { return }
    $unins = Join-Path $loc 'unins000.exe'
    if (Test-Path $unins) {
        Write-Host "Removing the test install left in $loc"
        Start-Process -FilePath $unins -ArgumentList '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART' -Wait | Out-Null
    }
}
Remove-SmokeLeftover
$script:Setup = $null

# The smoke test: installs this build (over your copy, with one) and checks it.
function Invoke-SmokeTest {
    Step-Install $SmokeName {
        if ($script:PreviousDir) {
            Write-Host "Note: Video Player is installed for you in $script:PreviousDir; this build is installed over it there, as you chose." -ForegroundColor Yellow
        }
        try {
            $smokeArgs = @{ Installer = $script:Setup; Media = @($SmokeMedia | ForEach-Object { From-Src $_ }) }
            # With your installed copy: install over it, in its folder, and keep it.
            if ($script:PreviousDir) { $smokeArgs['Upgrade'] = $script:PreviousDir }
            & (Join-Path $Src 'packaging\windows\smoke-test.ps1') @smokeArgs
        } catch {
            # Over your copy, Setup doesn't close an open Video Player: it
            # stops, and the smoke test says so (smoke-test.ps1).
            if ($script:PreviousDir -and "$($_.Exception.Message)" -like 'Setup stopped, and did not close the Video Player*') {
                $script:StoppedByPlayer = 'a Video Player was opened from your copy just as Setup started, so Setup stopped without closing it and your copy stays as it was: close Video Player and run this again'
                $script:SmokeLeftOut = $true
                Write-Host ''
                Write-Host "$($_.Exception.Message)" -ForegroundColor Yellow
            }
            throw
        } finally {
            # The smoke test forces Qt's software OpenGL (CI machines have no
            # GPU). This PC has one: the checks below use it, as people will.
            Remove-Item env:QT_OPENGL, env:VP_MPV_LOG, env:QT_FORCE_STDERR_LOGGING, env:VP_SETTINGS_DIR, env:VP_NO_SYSTEM_MEDIA_KEYS -ErrorAction SilentlyContinue
            Remove-SmokeLeftover
        }
    }
}
$script:SmokeWaits = $false      # put off: a Video Player was open
$script:SmokeLeftOut = $false    # left out: one was still open at the end

if (Test-Path (Join-Path $Src 'packaging\windows\VideoPlayer.iss.in')) {
    Step 'Install into stage\ (Qt, libmpv, MSVC runtime)' {
        if (Test-Path $Stage) { Remove-Item -Recurse -Force $Stage }
        Native 'cmake --install' { & cmake --install $Build --prefix $Stage }
        foreach ($f in 'VideoPlayer.exe', 'libmpv-2.dll', 'Qt6Core.dll', 'Qt6Widgets.dll', 'Qt6OpenGLWidgets.dll',
                       'opengl32sw.dll', 'vcruntime140.dll', 'msvcp140.dll', 'plugins\platforms\qwindows.dll') {
            if (-not (Test-Path (Join-Path $Stage $f))) { throw "missing from the install folder: $f" }
        }
        Write-Host "ok: $((Get-ChildItem -Recurse -File $Stage).Count) files in stage\"
    }

    Step 'Make the installer (Inno Setup)' {
        Get-ChildItem $Dist -Filter 'VideoPlayer-*-windows-x64-setup.exe' -ErrorAction SilentlyContinue | Remove-Item -Force
        Native 'ISCC' { & $script:Iscc "/DStageDir=$Stage" "/O$Dist" (Join-Path $Build 'packaging\VideoPlayer.iss') }
        $script:Setup = (Get-ChildItem $Dist -Filter 'VideoPlayer-*-windows-x64-setup.exe' | Select-Object -First 1).FullName
        if (-not $script:Setup) { throw 'ISCC made no installer' }
        Write-Host "Installer: $script:Setup ($([int]((Get-Item $script:Setup).Length / 1MB)) MB)"
    }

    if ($script:KeepInstalled) {
        Skip $SmokeName 'you kept your installed Video Player'
    } else {
        # Over your copy, Setup closes a Video Player that is open (when it
        # runs silently, Inno Setup closes the apps that use the files it
        # replaces). So not now if one is open: the checks below run first,
        # and it looks again after them ("9, put off", after the format test).
        # A first install goes to a new folder and can close nothing, and
        # after a failed build step there is nothing to install.
        $open = @()
        if ($script:PreviousDir -and -not $script:Blocked) { $open = @(Get-OpenPlayers $SmokeName) }
        if ($open.Count -gt 0) {
            $script:SmokeWaits = $true
            $Results[$SmokeName] = 'NOT RUN (Video Player was open: put off to the end of the run)'
            Write-Host ''
            Write-Host "Video Player is open ($($open -join '; '))." -ForegroundColor Yellow
            Write-Host 'Installing this build over your copy now would close it, so the smoke test waits: the other checks run first, then it looks again.' -ForegroundColor Yellow
            Write-Host 'To have this build installed, close Video Player once the window-size test has ended (until then, leave the mouse and keyboard alone); at the end the script waits up to 2 minutes for it to close, and if it is still open then, your copy stays as it is.' -ForegroundColor Yellow
        } else {
            Invoke-SmokeTest
        }
    }
} else {
    if (Test-Path $Stage) { Remove-Item -Recurse -Force $Stage }   # no app from an earlier run may stand in
    Skip 'Install into stage\ (Qt, libmpv, MSVC runtime)' 'this code has no Windows packaging yet'
    Skip 'Make the installer (Inno Setup)' 'no install folder'
    Skip $SmokeName 'no installer'
}

# The app the checks below run: the installed folder's copy when this code
# makes one, else the app in the build folder (Qt's DLLs are on PATH).
$AppExe = if (Test-Path (Join-Path $Stage 'VideoPlayer.exe')) { Join-Path $Stage 'VideoPlayer.exe' } else { Join-Path $Build 'bin\VideoPlayer.exe' }

# --- 10. window-size test -------------------------------------------------------
# The window-size rules (kept size, Fit button) in real windows on this PC's
# desktop, with its title bar and taskbar.
if (Test-Path (Join-Path $Build 'bin\tst_window_size.exe')) {
    Step 'Window-size test on the desktop' -Check {
        Write-Host 'Windows open, play short clips and resize themselves for about half a minute.' -ForegroundColor Yellow
        Write-Host "Please don't touch the mouse or keyboard until it ends." -ForegroundColor Yellow
        $env:VP_REQUIRE_PIXELS = '1'
        $env:QTEST_FUNCTION_TIMEOUT = '60000'
        # As in the ctest step: QtTest's lines in the log with no console too.
        $stderrLogging = $env:QT_FORCE_STDERR_LOGGING
        $env:QT_FORCE_STDERR_LOGGING = '1'
        # This ctest run writes its own LastTest.log: the ctest step's (read
        # above) goes first, so it can't stand in for this one's.
        Remove-Item -LiteralPath $LastTestLog, $WindowOutput -Force -ErrorAction SilentlyContinue
        try {
            Native 'tst_window_size' { & ctest --test-dir $Build -V -R '^tst_window_size$' --no-tests=error }
        } finally {
            Save-StepOutput $WindowOutput
            Remove-Item env:VP_REQUIRE_PIXELS, env:QTEST_FUNCTION_TIMEOUT -ErrorAction SilentlyContinue
            $env:QT_FORCE_STDERR_LOGGING = $stderrLogging
        }
    }
    if ($Results['Window-size test on the desktop'] -ne 'NOT RUN') {
        $Notes['Window-size test on the desktop'] = @(Get-TestNotes -Files $LastTestLog, $WindowOutput)
    }
} else {
    Skip 'Window-size test on the desktop' 'not in this code yet: the window-size pull request'
}

# The FFmpeg that makes the clips of steps 11 and 12: looked for once, when
# first needed (see Find-ClipFfmpeg). Path is $null when none has every
# encoder; Tried says why each was turned down.
$script:ClipFfmpeg = $null
function Get-ClipFfmpeg {
    if (-not $script:ClipFfmpeg) {
        $py = if (Test-Path $VenvPy) { @($VenvPy) } else { $script:Python }
        $checker = Get-ClipChecker $Src
        if ($py -and $checker) {
            $script:ClipFfmpeg = Find-ClipFfmpeg $py $checker
        } else {
            $script:ClipFfmpeg = [pscustomobject]@{ Path = $null; Tried = @('the encoder check could not run: no Python or no tests\formats\generate_clips.py') }
        }
        foreach ($t in $script:ClipFfmpeg.Tried) { Write-Host "Not this FFmpeg for the sample clips: $t" -ForegroundColor Yellow }
        if ($script:ClipFfmpeg.Path) { Write-Host "FFmpeg for the sample clips: $($script:ClipFfmpeg.Path)" }
    }
    return $script:ClipFfmpeg
}
$HaveFfmpeg = @(Get-FfmpegCandidates).Count -gt 0

# --- 11. 4K decoding: which decoder, how much processor --------------------------
# Big 4K films must play smoothly without the processor running flat out: the
# graphics chip's decoder should take them (mpv's d3d11va-copy, or nvdec on an
# NVIDIA card). Two 4K clips (HEVC 10-bit, AV1), 20 s each, made once and
# kept in build\decoding-clips; each played with the app's settings, then
# with hardware decoding off, for comparison. Then 4K at 60 frames a second
# (HEVC 10-bit) and 1080p at 120 (H.264), 10 s each, played once: do the
# heaviest videos play without dropped frames (d3d11va-copy, on AMD and
# Intel graphics, copies each 4K picture back to memory)? Reported, not
# judged, unless the app can't play a clip to the end.
$decName = '4K decoding: decoder and processor use'
$decTool = Join-Path $Src 'tests\formats\measure_decoding.py'
$decOut = Join-Path $Dist 'decoding-4k'
if (Test-Path $decOut) { Remove-Item -Recurse -Force $decOut }
if (-not (Test-Path $decTool)) {
    Skip $decName 'not in this code yet: the hardware decoding pull request'
} elseif (-not $HaveFfmpeg) {
    Skip $decName "FFmpeg not installed: winget install --id Gyan.FFmpeg $WingetFlags"
} else {
    Step $decName -Check {
        # Its clips need libx265, libx264 (the 1080p 120 clip) and libsvtav1
        # (or libaom-av1), which an FFmpeg with every clip encoder has; else
        # the first one found.
        $ff = (Get-ClipFfmpeg).Path
        if (-not $ff) { $ff = @(Get-FfmpegCandidates)[0] }
        Write-Host 'Video windows open and play 4K and 120 fps clips for about four minutes.' -ForegroundColor Yellow
        $ffArg = if (Test-ScriptOption $decTool '--ffmpeg') { @('--ffmpeg', $ff) } else { @() }
        Native 'measure_decoding.py' {
            & $VenvPy $decTool --app $AppExe --work (Join-Path $Build 'decoding-clips') `
                --out $decOut --seconds 20 --label 'Windows (this PC)' @ffArg
        }
    }
    $decSummary = Join-Path $decOut 'summary.txt'
    if (Test-Path $decSummary) {
        $Results[$decName] += ": $((Get-Content $decSummary | Select-Object -First 1)) (details: dist\decoding-4k\decoding.md)"
    }
}

# --- 11b. VR flat view: speed ------------------------------------------------------
# The flat VR view (docs\vr.md) makes each frame again in the processor, and
# each turn (J, L, I, K) builds its tables again. The heaviest VR film there
# is, the project's own clip (8K VR180 side by side, 60 fps HEVC 10-bit,
# made once and kept in build\vr-clips), played with the view on: the layout
# the app found, the decoder, frames drawn a second, dropped frames, and the
# time a turn takes. Reported, not judged, unless the app can't play it in
# its flat view. The tool plays only its own clip: never one of your videos.
# Its player has quit, or been ended by its process id, and is gone before
# the tool exits, so no Video Player of this step is left open.
$vrName = 'VR flat view: speed'
$vrTool = Join-Path $Src 'tests\formats\measure_vr.py'
$vrOut = Join-Path $Dist 'vr-speed'
if (Test-Path $vrOut) { Remove-Item -Recurse -Force $vrOut }
# With no FFmpeg, the clip is made by the libmpv beside the app, so nothing
# more is installed for this step: shinchiro's has libx265 and mpv's encoding
# mode (tests\formats\libmpv_encode.py). The own engine (-Engine own) has
# no libx265, and code from before the tool's --libmpv can't use one: both
# skip, as before.
$vrMpv = Join-Path (Split-Path $AppExe) 'libmpv-2.dll'
if (-not (Test-Path $vrMpv)) { $vrMpv = Join-Path $MpvDir 'libmpv-2.dll' }
if (-not (Test-Path $vrTool)) {
    Skip $vrName 'not in this code yet: the VR speed pull request'
} elseif (-not $HaveFfmpeg -and $Engine -ne 'shinchiro') {
    Skip $vrName "FFmpeg not installed, and the $Engine engine's libmpv has no HEVC encoder (libx265) to make the clip with: winget install --id Gyan.FFmpeg $WingetFlags"
} elseif (-not $HaveFfmpeg -and -not (Test-ScriptOption $vrTool '--libmpv')) {
    Skip $vrName "FFmpeg not installed: winget install --id Gyan.FFmpeg $WingetFlags"
} else {
    Step $vrName -Check {
        if ($HaveFfmpeg) {
            # Its clip needs libx265, which an FFmpeg with every clip encoder
            # has; else the first one found.
            $ff = (Get-ClipFfmpeg).Path
            if (-not $ff) { $ff = @(Get-FfmpegCandidates)[0] }
            $makeArg = @('--ffmpeg', $ff)
        } else {
            Write-Host "No FFmpeg: the clip is made with the app's own libmpv ($vrMpv)."
            $makeArg = @('--libmpv', $vrMpv)
        }
        Write-Host 'A video window opens and plays an 8K VR clip for about a minute (making the clip first takes a few minutes, once).' -ForegroundColor Yellow
        Native 'measure_vr.py' {
            & $VenvPy $vrTool --app $AppExe --work (Join-Path $Build 'vr-clips') `
                --out $vrOut --label 'Windows (this PC)' @makeArg
        }
    }
    $vrSummary = Join-Path $vrOut 'summary.txt'
    if (Test-Path $vrSummary) {
        # Format-CauseLine: a failure's reason may name a file in the home folder.
        $Results[$vrName] += ": $(Format-CauseLine ([string](Get-Content $vrSummary | Select-Object -First 1))) (details: dist\vr-speed\vr-speed.md)"
    }
}

# --- 12. format test ------------------------------------------------------------
$formatsDir = Join-Path $Src 'tests\formats'
$fmtName = 'Format test (~100 clips)'
if ($SkipFormats) {
    Skip $fmtName '-SkipFormats'
} elseif (-not (Test-Path (Join-Path $formatsDir 'play_clips.py'))) {
    Skip $fmtName 'not in this code yet: the format test pull request'
} elseif (-not $HaveFfmpeg) {
    Skip $fmtName "FFmpeg not installed: winget install --id Gyan.FFmpeg $WingetFlags"
} else {
    $script:FfmpegFix = $null
    Step $fmtName -Check {
        $found = Get-ClipFfmpeg
        if (-not $found.Path) {
            # Stop before making any clip: an FFmpeg without one of the
            # encoders would make only some of them, and the test would fail.
            $advice = Get-ClipFfmpegAdvice $found
            $script:FfmpegFix = "no FFmpeg here has every encoder the clips need; fix: $advice"
            Write-Host 'No FFmpeg on this PC can make every sample clip of the format test:' -ForegroundColor Red
            foreach ($t in $found.Tried) { Write-Host "  $t" -ForegroundColor Red }
            Write-Host '  The format test needs an FFmpeg with every encoder its clips ask for (among them libvorbis, libtheora and libspeex).' -ForegroundColor Red
            Write-Host "  Fix: $advice" -ForegroundColor Red
            throw 'no FFmpeg with every encoder the sample clips need'
        }
        $ff = $found.Path
        $clips = Join-Path $Build 'format-clips'
        $gen = Join-Path $formatsDir 'generate_clips.py'
        # The clips are made again when the clip maker or the FFmpeg changes,
        # so a set made by another FFmpeg (or one that stopped half-way) is never kept.
        $ffVersion = ''
        try { $ffVersion = "$(& $ff -hide_banner -version 2>$null | Select-Object -First 1)" } catch { }
        $want = "$((Get-FileHash $gen -Algorithm SHA256).Hash) $ff $ffVersion"
        $stamp = Join-Path $clips '.generator'
        if (-not ((Test-Path (Join-Path $clips 'manifest.json')) -and (Test-Path $stamp) -and
                  ((Get-Content -Raw -Encoding UTF8 $stamp).Trim() -eq $want.Trim()))) {
            if (Test-Path $clips) { Remove-Item -Recurse -Force $clips }
            # (A clip maker from before --ffmpeg uses the ffmpeg on the PATH.)
            $ffArg = if (Test-ScriptOption $gen '--ffmpeg') { @('--ffmpeg', $ff) } else { @() }
            Native 'generate_clips.py' { & $VenvPy $gen $clips @ffArg }
            Set-Content -Path $stamp -Value $want -Encoding UTF8
        }
        $out = Join-Path $Dist 'format-results'
        if (Test-Path $out) { Remove-Item -Recurse -Force $out }
        Native 'play_clips.py' {
            & $VenvPy (Join-Path $formatsDir 'play_clips.py') --app $AppExe `
                --clips $clips --out $out --label 'Windows (this PC)'
        }
        Write-Host "Results: $out"
    }
    $md = Join-Path $Dist 'format-results\results.md'
    if ($script:FfmpegFix) {
        $Results[$fmtName] += " ($script:FfmpegFix)"
    } elseif ((Test-Path $md) -and ((Get-Content -Raw $md) -match '(\d+ of \d+ formats passed)')) {
        $Results[$fmtName] += ": $($Matches[1]) (details: dist\format-results\results.md)"
    }
}

# --- 9, put off: the smoke test over your copy -------------------------------------
# It waited because a Video Player was open (step 9). Now, after the other
# checks: closed, or closed within 2 minutes, it runs; still open, it is
# left out and your copy stays as it was. Not a failure: nothing was wrong
# with the build.
if ($script:SmokeWaits) {
    $open = @(Wait-PlayersClosed $SmokeName)
    if ($open.Count -eq 0) {
        Write-Host ''
        Write-Host 'Video Player is closed: the smoke test installs this build over your copy.'
        Invoke-SmokeTest
    } else {
        $script:SmokeLeftOut = $true
        Skip $SmokeName 'Video Player was still open at the end of the run, so this build was not installed over your copy: close Video Player and run this again'
        Write-Host ''
        Write-Host "Video Player is still open ($($open -join '; '))." -ForegroundColor Yellow
        Write-Host 'This build was not installed over your copy, so that it was not closed. Close Video Player and run this again to install it.' -ForegroundColor Yellow
    }
}

# --- optional: install for real -------------------------------------------------
# With an installed copy that you let this build replace, the smoke test
# already installed it over that copy (an upgrade, in its folder). Otherwise,
# with -Install, only a build whose smoke test passed is installed, and not
# while a Video Player is open (Setup would close it).
$smokeOk = "$($Results[$SmokeName])" -like 'PASS*'
if ($script:PreviousDir -and -not $script:KeepInstalled) {
    $name = 'Install this build for you'
    $exeNow = Join-Path $script:PreviousDir 'VideoPlayer.exe'
    $stageExe = Join-Path $Stage 'VideoPlayer.exe'
    $isThisBuild = (Test-Path $exeNow) -and (Test-Path $stageExe) -and
        ((Get-FileHash $exeNow).Hash -eq (Get-FileHash $stageExe).Hash)
    $smokeRan = "$($Results[$SmokeName])" -like 'PASS*' -or "$($Results[$SmokeName])" -like 'FAIL*'
    if ($script:SmokeLeftOut) {
        # (Your copy may be this very build already, from an earlier run.)
        $Results[$name] = 'NOT RUN (Video Player was open, so your installed copy was not touched: close Video Player and run this again)'
    } elseif ($smokeOk -and $isThisBuild) {
        $Results[$name] = "PASS (the smoke test installed it over your copy, in $script:PreviousDir)"
    } elseif ($isThisBuild) {
        $Results[$name] = "FAIL (this build is installed over your copy, in $script:PreviousDir, but the smoke test then failed; it stays installed)"
        $Causes[$name] = @('the smoke test failed after installing this build over your copy: see its why: lines above')
        $Failed = $true
    } elseif (-not $smokeRan) {
        $Results[$name] = 'NOT RUN (your installed copy was not touched)'
    } else {
        $Results[$name] = "FAIL (the smoke test could not install this build over your copy in $script:PreviousDir; if Video Player is missing from the Start menu, install it again)"
        $Causes[$name] = @('the smoke test could not install this build over your copy: see its why: lines above')
        $Failed = $true
    }
} elseif ($Install -and $script:Setup -and $smokeOk) {
    $open = @(Wait-PlayersClosed 'Install this build for you')
    if ($open.Count -gt 0) {
        Skip 'Install this build for you' 'Video Player was open, and installing would close it: close Video Player and run this again'
        Write-Host ''
        Write-Host "Video Player is open ($($open -join '; ')): this build was not installed, so that it was not closed. Close Video Player and run this again to install it." -ForegroundColor Yellow
    } else {
        Step-Install 'Install this build for you' {
            # /NOCLOSEAPPLICATIONS: a Video Player opened since the look
            # above makes Setup stop, rather than be closed (Step-Install).
            $installArgs = @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', '/NOCLOSEAPPLICATIONS', '/CURRENTUSER', '/TASKS="openwith"')
            if ($script:PreviousDir) { $installArgs += "/DIR=`"$script:PreviousDir`"" }
            $p = Start-Process -FilePath $script:Setup -ArgumentList $installArgs -PassThru -Wait
            if ($p.ExitCode -ne 0) {
                # Setup stopped for an open player only if it stopped (exit
                # code 5: an install that couldn't replace a file in use,
                # with message boxes suppressed) and a Video Player is open
                # from the very folder it installs into. Any other failure,
                # or a player open from anywhere else, stays a FAIL.
                $into = $(if ($script:PreviousDir) { $script:PreviousDir } else { "$("$env:LOCALAPPDATA".TrimEnd('\'))\Programs\Video Player" }).TrimEnd('\')
                $all = @(Get-OpenPlayers 'Install this build for you')
                $open = @($all | Where-Object { $_ -match '^process \d+, (.+)$' -and $Matches[1].StartsWith($into + '\', 'OrdinalIgnoreCase') })
                if ($p.ExitCode -eq 5 -and $open.Count -gt 0) {
                    $script:StoppedByPlayer = 'a Video Player was opened just as Setup started, so Setup stopped without closing it: close Video Player and run this again'
                    Write-Host ''
                    Write-Host "Setup stopped (exit code $($p.ExitCode)), and did not close the Video Player that is open ($($open -join '; ')). Close Video Player and run this again to install this build." -ForegroundColor Yellow
                } elseif ($all.Count -gt 0) {
                    Write-Host ''
                    Write-Host "Video Player is open ($($all -join '; ')), but Setup did not stop for it (exit code $($p.ExitCode); it installs into $into): this stays a failure." -ForegroundColor Yellow
                }
                throw "installer exit code $($p.ExitCode)"
            }
            Write-Host 'Installed: Start menu > Video Player'
        }
    }
} elseif ($Install) {
    Skip 'Install this build for you' 'the smoke test did not pass'
}

$script:RunStopped = ''
} catch {
    # An error that no step caught (a step's own failure is caught by Step).
    Write-Host "ERROR: $($_.Exception.Message)" -ForegroundColor Red
    Write-Host $_.InvocationInfo.PositionMessage -ForegroundColor Red
    $script:RunStopped = "this script stopped on an error: $(Format-CauseLine "$($_.Exception.Message)")"
} finally {
# --- summary --------------------------------------------------------------------
# In the try block's finally block, left unindented (see "the steps" above):
# on the screen, in dist\local-build-summary.txt beside the log, and on the
# clipboard, so the person pastes it back in one go.
$ErrorActionPreference = 'Continue'   # nothing here may stop the summary
# A second Ctrl+C would stop the summary itself: while it is made, Ctrl+C is
# a plain key (put back before the end).
$script:CtrlCWas = $null
try { $script:CtrlCWas = [Console]::TreatControlCAsInput; [Console]::TreatControlCAsInput = $true } catch { }
# Get-WhyLines <step>: the "why:" lines under a FAIL line; every FAIL line has one.
function Get-WhyLines($k) {
    if ("$($Results[$k])" -notlike 'FAIL*') { return @() }
    $why = @($Causes[$k] | Where-Object { $_ })
    if (-not $why) { $why = @("no reason found: see the lines under '=== $k' in $LogFile") }
    return @($why | ForEach-Object { "    why: $_" })
}
# Get-NoteLines <step>: its "not tested:" and "note:" lines (Get-TestNotes),
# indented like the why: lines. $Untested: some test didn't run.
function Get-NoteLines($k) {
    return @($Notes[$k] | Where-Object { $_ } | ForEach-Object { "    $_" })
}
$Untested = @($Notes.Values | ForEach-Object { $_ } | Where-Object { "$_" -like 'not tested: *' }).Count -gt 0
$UntestedLine = 'Some tests did not run on this PC: see the "not tested:" lines {0}. They were not tested, not passed.'
# A run that stopped early: FAIL, with how it stopped, and the step it
# stopped in as STOPPED; the steps after it didn't run.
$StopName = ''
$StopLine = ''
if ($script:RunStopped) {
    $Failed = $true
    if ($script:CurrentStep) {
        $StopName = $script:CurrentStep
        $StopLine = 'STOPPED after {0:N0} s: the steps after it did not run' -f ((Get-Date) - $script:StepStart).TotalSeconds
    }
}
Banner 'Summary'
$w = (@($Results.Keys) + @($StopName) | Measure-Object -Maximum -Property Length).Maximum
foreach ($k in $Results.Keys) {
    $v = $Results[$k]
    $color = if ($v -like 'PASS*') { 'Green' } elseif ($v -like 'FAIL*') { 'Red' } else { 'Yellow' }
    Write-Host ("  {0}  {1}" -f $k.PadRight($w), $v) -ForegroundColor $color
    foreach ($line in (Get-WhyLines $k)) { Write-Host "  $line" -ForegroundColor $color }
    foreach ($line in (Get-NoteLines $k)) { Write-Host "  $line" }
}
if ($StopName) { Write-Host ("  {0}  {1}" -f $StopName.PadRight($w), $StopLine) -ForegroundColor Red }
Write-Host ('  Total time: {0:N0} min' -f ((Get-Date) - $StartedAll).TotalMinutes)
if ($script:Setup -and (Test-Path $script:Setup)) { Write-Host "  Installer:  $script:Setup" }
Write-Host "  Log:        $LogFile"
Write-Host ''
$verdict = if ($script:RunStopped) { "FAIL (the run stopped before its end: $script:RunStopped)" } elseif ($Failed) { 'FAIL' } else { 'PASS' }
Write-Host $verdict -ForegroundColor $(if ($Failed) { 'Red' } else { 'Green' })
if ($Untested) { Write-Host ($UntestedLine -f 'above') -ForegroundColor Yellow }

# The same summary in a small text file, to paste into a message.
$code = ''
try {
    $head = (& git -C $Src log -1 --format='%h %s' 2>$null)
    $name = if ($Branch) { "branch $Branch" } else { (& git -C $Src rev-parse --abbrev-ref HEAD 2>$null) }
    $code = "$name, $head"
} catch { }
$os = $null
try { $os = Get-CimInstance Win32_OperatingSystem } catch { }
$version = ''
try {
    $m = Select-String -LiteralPath (Join-Path $Src 'CMakeLists.txt') -Pattern '^\s*VERSION\s+([0-9][0-9.]*)' | Select-Object -First 1
    if ($m) { $version = $m.Matches[0].Groups[1].Value }
} catch { }
$summary = @("Video Player local build: $verdict")
if ($Untested) { $summary += ($UntestedLine -f 'below') }
$summary += @("Windows: $(if ($os) { "$($os.Caption) $($os.Version)" } else { [Environment]::OSVersion.VersionString })",
             "Code: $code",
             "Version: $version",
             "Date: $(Get-Date -Format 'yyyy-MM-dd HH:mm')", '')
foreach ($k in $Results.Keys) {
    $summary += ("{0}  {1}" -f $k.PadRight($w), $Results[$k])
    $summary += @(Get-WhyLines $k)
    $summary += @(Get-NoteLines $k)
}
if ($StopName) { $summary += ("{0}  {1}" -f $StopName.PadRight($w), $StopLine) }
$summary += ('Total time: {0:N0} min' -f ((Get-Date) - $StartedAll).TotalMinutes)
$summary += "Full log: $(Format-CauseLine $LogFile)"
$SummaryFile = Join-Path $Dist 'local-build-summary.txt'
$SummarySaved = ''
try { $summary | Set-Content -Path $SummaryFile -Encoding UTF8 -ErrorAction Stop } catch { $SummarySaved = Format-CauseLine "$($_.Exception.Message)" }

# Copy-Summary <text>: puts the text on the clipboard and reads it back to
# be sure; returns '' when the clipboard holds it, else why not. A failed
# copy never fails the run. Set-Clipboard first (Windows PowerShell 5.1 has
# it); else clip.exe, given a file of the text as UTF-16 with its byte-order
# mark, which it reads as Unicode (without one it would read the console's
# code page, and letters outside it would come out wrong), through cmd's <
# so that the bytes reach it as they are. clip.exe gets 10 s: it can wait
# for ever where no desktop answers.
function Copy-Summary([string]$text) {
    $want = ($text -replace "`r`n", "`n").TrimEnd()
    $why = @()
    $in = $null
    try {
        Set-Clipboard -Value $text -ErrorAction Stop
        if (Test-ClipboardHolds $want) { return '' }
        $why += 'Set-Clipboard: the clipboard did not hold the summary when read back'
    } catch { $why += "Set-Clipboard: $(Format-CauseLine "$($_.Exception.Message)")" }
    try {
        $clip = Get-Command clip.exe -CommandType Application -ErrorAction Stop | Select-Object -First 1
        $cmd = Get-Command cmd.exe -CommandType Application -ErrorAction Stop | Select-Object -First 1
        $in = Join-Path $Dist 'local-build-summary-utf16.txt'
        [IO.File]::WriteAllText($in, $text, [Text.Encoding]::Unicode)   # with its byte-order mark
        $psi = New-Object System.Diagnostics.ProcessStartInfo
        $psi.FileName = $cmd.Source
        $psi.Arguments = '/d /c ""' + $clip.Source + '" < "' + $in + '""'
        $psi.UseShellExecute = $false
        $p = [Diagnostics.Process]::Start($psi)
        if (-not $p.WaitForExit(10000)) {
            try { $p.Kill() } catch { }
            $why += "clip.exe didn't answer in 10 s"
        } elseif ($p.ExitCode -ne 0) {
            $why += "clip.exe: exit code $($p.ExitCode)"
        } elseif (Test-ClipboardHolds $want) {
            $why = @()
        } else {
            $why += 'clip.exe: the clipboard did not hold the summary when read back'
        }
    } catch { $why += "clip.exe: $(Format-CauseLine "$($_.Exception.Message)")" }
    if ($in) { Remove-Item -LiteralPath $in -Force -ErrorAction SilentlyContinue }
    return ($why -join '; ')
}
function Test-ClipboardHolds([string]$want) {
    try { $got = Get-Clipboard -Raw -ErrorAction Stop } catch { return $false }
    return ((("$got") -replace "`r`n", "`n").TrimEnd() -ceq $want)
}
if ($SummarySaved) {
    Write-Host "The summary could not be saved in $SummaryFile ($SummarySaved)." -ForegroundColor Yellow
} else {
    Write-Host "Summary to paste: $SummaryFile"
}
$copyWhy = Copy-Summary (($summary -join [Environment]::NewLine) + [Environment]::NewLine)
if (-not $copyWhy) {
    Write-Host 'The summary is on the clipboard: paste it into your message (it is in the file above too).'
} else {
    Write-Host "The summary could not be put on the clipboard ($copyWhy): copy it from the file above." -ForegroundColor Yellow
}
try { Stop-Transcript | Out-Null } catch { }
if ($null -ne $script:CtrlCWas) { try { [Console]::TreatControlCAsInput = $script:CtrlCWas } catch { } }
if ($script:Awake) { try { [void][VideoPlayerBuild.Power]::SetThreadExecutionState([uint32]2147483648) } catch { } }   # ES_CONTINUOUS alone: sleep as usual again
foreach ($n in $script:EngineEnvWas.Keys) { [Environment]::SetEnvironmentVariable($n, $script:EngineEnvWas[$n]) }   # $null removes it
if ($Failed) { exit 1 } else { exit 0 }
}
