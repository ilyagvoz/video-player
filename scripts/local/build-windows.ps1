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
    6. Configure (with the window tests), build, run the tests (ctest).
    7. cmake --install into stage\, check the files the installer needs.
    8. Inno Setup: dist\VideoPlayer-<version>-windows-x64-setup.exe.
    9. packaging\windows\smoke-test.ps1: installs it for the current user,
       silently, into a temporary folder, checks the notices and the
       "Open with" entries, plays four sample files to the end (one is MIDI music), uninstalls.
       If Video Player is already installed for you and you let this build
       replace it, the smoke test instead installs this build over your
       copy, in its folder (an upgrade: your settings and "Open with"
       entries stay), runs the same checks and leaves it installed.
   10. The window-size test (when the code has it) in real windows on this
       PC's desktop.
   11. 4K decoding (when the code has it and FFmpeg is installed): makes a
       4K HEVC 10-bit and a 4K AV1 clip (once), plays each for 20 s with the
       app's settings and again with hardware decoding off, and reports the
       decoder mpv used, the processor time and the dropped frames of each
       (tests\formats\measure_decoding.py).
   12. The format test (when the code has it and FFmpeg is installed): makes
       ~100 short clips in many video and audio formats and plays each one
       in the app.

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
  "Open with" entries), so it is in the Start menu.

.PARAMETER CheckTools
  Only check this PC and the tools, change nothing, and print one line for
  each: OK, MISSING with the exact winget command that installs it, OPTIONAL
  (FFmpeg), YOU (a step for you, said in words) or STOP (this PC can't run
  the build: an ARM or 32-bit Windows, too little disk space). Also says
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
    [switch]$CheckTools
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

    # FFmpeg: only the format test and the 4K check need it.
    $f = Get-Command ffmpeg -ErrorAction SilentlyContinue
    if ($f) { & $row 'OK' 'tool' 'FFmpeg' $f.Source }
    else { & $row 'OPTIONAL' 'tool' 'FFmpeg' 'not installed: without it the format test and the 4K check are skipped' "winget install --id Gyan.FFmpeg $WingetFlags" }

    # winget, which installs whatever is missing
    $missing = @($rows | Where-Object { $_.State -in 'MISSING', 'OPTIONAL' })
    if ($missing -and -not (Get-Command winget -ErrorAction SilentlyContinue)) {
        $state = if (@($missing | Where-Object { $_.State -eq 'MISSING' })) { 'STOP' } else { 'INFO' }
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
    if ($answer -notmatch '^\s*(y|yes)\s*$') {
        $script:KeepInstalled = $true
        Write-Host 'Keeping your installed copy; the smoke test will be skipped.'
    }
}
if ($script:PreviousDir -and -not $script:KeepInstalled) {
    $SmokeName = 'Smoke test (install over your copy, play 3 files, keep it)'
}

$Failed = $false    # any step or check failed: the verdict is FAIL
$Blocked = $false   # a build step failed: later steps can't run
$StartedAll = Get-Date

function Banner($text) { Write-Host ''; Write-Host "=== $text" -ForegroundColor Cyan }

# Runs one step. A failed step blocks every later one; a failed check (-Check)
# is recorded and the other checks still run.
function Step($name, [scriptblock]$body, [switch]$Check) {
    if ($script:Blocked) { $script:Results[$name] = 'NOT RUN'; return }
    Banner $name
    $t = Get-Date
    try {
        & $body
        $script:Results[$name] = 'PASS ({0:N0} s)' -f ((Get-Date) - $t).TotalSeconds
    } catch {
        Write-Host "FAILED: $($_.Exception.Message)" -ForegroundColor Red
        $script:Results[$name] = 'FAIL'
        $script:Failed = $true
        if (-not $Check) { $script:Blocked = $true }
    }
}
function Skip($name, $why) {
    $script:Results[$name] = if ($script:Blocked) { 'NOT RUN' } else { "SKIPPED ($why)" }
}

function Exec($what) {   # throw if the last native command failed
    if ($LASTEXITCODE -ne 0) { throw "$what failed (exit code $LASTEXITCODE)" }
}

# Runs a program with its output also in the log (Windows PowerShell's
# transcript misses output that bypasses the pipeline), then checks its exit code.
function Native($what, [scriptblock]$cmd) {
    & $cmd | Out-Host
    Exec $what
}

# A file of the code being built, else this checkout's copy.
function From-Src($rel) {
    $p = Join-Path $Src $rel
    if (Test-Path $p) { return $p }
    return (Join-Path $Root $rel)
}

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
    $bad = @($rows | Where-Object { $_.Kind -eq 'tool' -and $_.State -in 'MISSING', 'YOU' -and
                                    -not ($_.Tool -eq 'Python' -and $script:Python) })
    if ($bad) {
        Write-Host ''
        Write-Host 'Install these first (each command in a PowerShell window), then run this again (no new window needed):' -ForegroundColor Yellow
        $bad | ForEach-Object { Write-Host "  - $($_.Tool): $(if ($_.Fix) { $_.Fix } else { $_.Text })" -ForegroundColor Yellow }
        throw "$($bad.Count) tool(s) missing"
    }
}

# --- 2. MSVC environment --------------------------------------------------------
Step 'Set up the C++ compiler (MSVC x64)' {
    if ((Get-Command cl -ErrorAction SilentlyContinue) -and $env:VSCMD_ARG_TGT_ARCH -eq 'x64') {
        Write-Host 'Already in an x64 developer environment.'
    } else {
        $vcvars = Join-Path $script:VsPath 'VC\Auxiliary\Build\vcvars64.bat'
        if (-not (Test-Path $vcvars)) { throw "no $vcvars" }
        $envLines = & cmd.exe /d /c "`"$vcvars`" >nul 2>&1 && set"
        Exec 'vcvars64.bat'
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
    Native 'cmake --version' { & cmake --version | Select-Object -First 1 }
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
Step 'libmpv (pinned package, SHA-256 checked)' {
    $getter = From-Src 'scripts\ci\get-libmpv-windows.ps1'
    $pin = (Get-FileHash $getter -Algorithm SHA256).Hash   # the pin lives in that script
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
# tst_window depends on keyboard focus, so it runs on Linux only (as in CI);
# the window-size test has its own step below.
Step 'Tests (ctest)' {
    Native 'ctest' { & ctest --test-dir $Build --output-on-failure -E '^tst_window' }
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
    Step $SmokeName -Check {
        if ($script:PreviousDir) {
            Write-Host "Note: Video Player is installed for you in $script:PreviousDir; this build is installed over it there, as you chose." -ForegroundColor Yellow
        }
        try {
            $smokeArgs = @{ Installer = $script:Setup; Media = @($SmokeMedia | ForEach-Object { From-Src $_ }) }
            # With your installed copy: install over it, in its folder, and keep it.
            if ($script:PreviousDir) { $smokeArgs['Upgrade'] = $script:PreviousDir }
            & (Join-Path $Src 'packaging\windows\smoke-test.ps1') @smokeArgs
        } finally {
            # The smoke test forces Qt's software OpenGL (CI machines have no
            # GPU). This PC has one: the checks below use it, as people will.
            Remove-Item env:QT_OPENGL, env:VP_MPV_LOG, env:QT_FORCE_STDERR_LOGGING, env:VP_SETTINGS_DIR -ErrorAction SilentlyContinue
            Remove-SmokeLeftover
        }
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
        try {
            Native 'tst_window_size' { & ctest --test-dir $Build -V -R '^tst_window_size$' --no-tests=error }
        } finally {
            Remove-Item env:VP_REQUIRE_PIXELS, env:QTEST_FUNCTION_TIMEOUT -ErrorAction SilentlyContinue
        }
    }
} else {
    Skip 'Window-size test on the desktop' 'not in this code yet: the window-size pull request'
}

# --- 11. 4K decoding: which decoder, how much processor --------------------------
# Big 4K films must play smoothly without the processor running flat out: the
# graphics chip's decoder should take them (mpv's d3d11va-copy, or nvdec on an
# NVIDIA card). Two 4K clips (HEVC 10-bit, AV1), 20 s each, made once and
# kept in build\decoding-clips; each played with the app's settings, then
# with hardware decoding off, for comparison. Reported, not judged, unless
# the app can't play a clip to the end.
$decName = '4K decoding: decoder and processor use'
$decTool = Join-Path $Src 'tests\formats\measure_decoding.py'
$decOut = Join-Path $Dist 'decoding-4k'
if (Test-Path $decOut) { Remove-Item -Recurse -Force $decOut }
if (-not (Test-Path $decTool)) {
    Skip $decName 'not in this code yet: the hardware decoding pull request'
} elseif (-not (Get-Command ffmpeg -ErrorAction SilentlyContinue)) {
    Skip $decName "FFmpeg not installed: winget install --id Gyan.FFmpeg $WingetFlags"
} else {
    Step $decName -Check {
        Write-Host 'Video windows open and play 4K clips for about three minutes.' -ForegroundColor Yellow
        Native 'measure_decoding.py' {
            & $VenvPy $decTool --app $AppExe --work (Join-Path $Build 'decoding-clips') `
                --out $decOut --seconds 20 --label 'Windows (this PC)'
        }
    }
    $decSummary = Join-Path $decOut 'summary.txt'
    if (Test-Path $decSummary) {
        $Results[$decName] += ": $((Get-Content $decSummary | Select-Object -First 1)) (details: dist\decoding-4k\decoding.md)"
    }
}

# --- 12. format test ------------------------------------------------------------
$formatsDir = Join-Path $Src 'tests\formats'
$fmtName = 'Format test (~100 clips)'
if ($SkipFormats) {
    Skip $fmtName '-SkipFormats'
} elseif (-not (Test-Path (Join-Path $formatsDir 'play_clips.py'))) {
    Skip $fmtName 'not in this code yet: the format test pull request'
} elseif (-not (Get-Command ffmpeg -ErrorAction SilentlyContinue)) {
    Skip $fmtName "FFmpeg not installed: winget install --id Gyan.FFmpeg $WingetFlags"
} else {
    Step $fmtName -Check {
        $clips = Join-Path $Build 'format-clips'
        $gen = Join-Path $formatsDir 'generate_clips.py'
        $genHash = (Get-FileHash $gen -Algorithm SHA256).Hash
        $stamp = Join-Path $clips '.generator'
        if (-not ((Test-Path (Join-Path $clips 'manifest.json')) -and (Test-Path $stamp) -and
                  ((Get-Content -Raw $stamp).Trim() -eq $genHash))) {
            if (Test-Path $clips) { Remove-Item -Recurse -Force $clips }
            Native 'generate_clips.py' { & $VenvPy $gen $clips }
            Set-Content -Path $stamp -Value $genHash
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
    if ((Test-Path $md) -and ((Get-Content -Raw $md) -match '(\d+ of \d+ formats passed)')) {
        $Results[$fmtName] += ": $($Matches[1]) (details: dist\format-results\results.md)"
    }
}

# --- optional: install for real -------------------------------------------------
# With an installed copy that you let this build replace, the smoke test
# already installed it over that copy (an upgrade, in its folder). Otherwise,
# with -Install, only a build whose smoke test passed is installed.
$smokeOk = "$($Results[$SmokeName])" -like 'PASS*'
if ($script:PreviousDir -and -not $script:KeepInstalled) {
    $name = 'Install this build for you'
    $exeNow = Join-Path $script:PreviousDir 'VideoPlayer.exe'
    $stageExe = Join-Path $Stage 'VideoPlayer.exe'
    $isThisBuild = (Test-Path $exeNow) -and (Test-Path $stageExe) -and
        ((Get-FileHash $exeNow).Hash -eq (Get-FileHash $stageExe).Hash)
    $smokeRan = "$($Results[$SmokeName])" -like 'PASS*' -or "$($Results[$SmokeName])" -like 'FAIL*'
    if ($smokeOk -and $isThisBuild) {
        $Results[$name] = "PASS (the smoke test installed it over your copy, in $script:PreviousDir)"
    } elseif ($isThisBuild) {
        $Results[$name] = "FAIL (this build is installed over your copy, in $script:PreviousDir, but the smoke test then failed; it stays installed)"
        $Failed = $true
    } elseif (-not $smokeRan) {
        $Results[$name] = 'NOT RUN (your installed copy was not touched)'
    } else {
        $Results[$name] = "FAIL (the smoke test could not install this build over your copy in $script:PreviousDir; if Video Player is missing from the Start menu, install it again)"
        $Failed = $true
    }
} elseif ($Install -and $script:Setup -and $smokeOk) {
    Step 'Install this build for you' {
        $installArgs = @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', '/CURRENTUSER', '/TASKS="openwith"')
        if ($script:PreviousDir) { $installArgs += "/DIR=`"$script:PreviousDir`"" }
        $p = Start-Process -FilePath $script:Setup -ArgumentList $installArgs -PassThru -Wait
        if ($p.ExitCode -ne 0) { throw "installer exit code $($p.ExitCode)" }
        Write-Host 'Installed: Start menu > Video Player'
    }
} elseif ($Install) {
    Skip 'Install this build for you' 'the smoke test did not pass'
}

# --- summary --------------------------------------------------------------------
Banner 'Summary'
$w = ($Results.Keys | Measure-Object -Maximum -Property Length).Maximum
foreach ($k in $Results.Keys) {
    $v = $Results[$k]
    $color = if ($v -like 'PASS*') { 'Green' } elseif ($v -like 'FAIL*') { 'Red' } else { 'Yellow' }
    Write-Host ("  {0}  {1}" -f $k.PadRight($w), $v) -ForegroundColor $color
}
Write-Host ('  Total time: {0:N0} min' -f ((Get-Date) - $StartedAll).TotalMinutes)
if ($script:Setup -and (Test-Path $script:Setup)) { Write-Host "  Installer:  $script:Setup" }
Write-Host "  Log:        $LogFile"
Write-Host ''
$verdict = if ($Failed) { 'FAIL' } else { 'PASS' }
Write-Host $verdict -ForegroundColor $(if ($Failed) { 'Red' } else { 'Green' })

# The same summary in a small text file, to paste into a message.
$code = ''
try {
    $head = (& git -C $Src log -1 --format='%h %s' 2>$null)
    $name = if ($Branch) { "branch $Branch" } else { (& git -C $Src rev-parse --abbrev-ref HEAD 2>$null) }
    $code = "$name, $head"
} catch { }
$os = $null
try { $os = Get-CimInstance Win32_OperatingSystem } catch { }
$summary = @("Video Player local build: $verdict",
             "Windows: $(if ($os) { "$($os.Caption) $($os.Version)" } else { [Environment]::OSVersion.VersionString })",
             "Code: $code",
             "Date: $(Get-Date -Format 'yyyy-MM-dd HH:mm')", '')
foreach ($k in $Results.Keys) { $summary += ("{0}  {1}" -f $k.PadRight($w), $Results[$k]) }
$summary += ('Total time: {0:N0} min' -f ((Get-Date) - $StartedAll).TotalMinutes)
$SummaryFile = Join-Path $Dist 'local-build-summary.txt'
$summary | Set-Content -Path $SummaryFile -Encoding UTF8
Write-Host "Summary to paste: $SummaryFile"
try { Stop-Transcript | Out-Null } catch { }
if ($script:Awake) { try { [void][VideoPlayerBuild.Power]::SetThreadExecutionState([uint32]2147483648) } catch { } }   # ES_CONTINUOUS alone: sleep as usual again
if ($Failed) { exit 1 } else { exit 0 }
