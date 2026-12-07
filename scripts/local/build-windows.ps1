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
  second run takes a few minutes.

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

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File scripts\local\build-windows.ps1

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File scripts\local\build-windows.ps1 -Branch BRANCH-NAME

  Builds a pull request's branch (its name in place of BRANCH-NAME) in
  work\BRANCH-NAME.
#>
param(
    [string]$Branch = '',
    [switch]$Clean,
    [switch]$SkipFormats,
    [switch]$Install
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

if ($Clean) {
    foreach ($d in $Build, $Stage, $Dist) { if (Test-Path $d) { Remove-Item -Recurse -Force $d } }
}
New-Item -ItemType Directory -Force $Dist, $Deps | Out-Null
# Results of an earlier run must not show up as this run's.
Remove-Item -Recurse -Force (Join-Path $Dist 'format-results') -ErrorAction SilentlyContinue
Get-ChildItem $Dist -Filter 'VideoPlayer-*-windows-x64-setup.exe' -ErrorAction SilentlyContinue | Remove-Item -Force
$LogFile = Join-Path $Dist 'local-build-log.txt'
try { Start-Transcript -Path $LogFile -Force | Out-Null } catch { }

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
$UninstallKey = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\${AppId}_is1"
$SmokeName = 'Smoke test (install for this user, play 3 files, uninstall)'
$script:PreviousDir = $null
$script:KeepInstalled = $false
if (Test-Path $UninstallKey) {
    $loc = (Get-ItemProperty $UninstallKey -ErrorAction SilentlyContinue).InstallLocation
    if ($loc -notmatch 'vp-smoke-') { $script:PreviousDir = $loc }   # not a test copy left by a failed run
}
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

function Find-First([string[]]$paths) {
    foreach ($p in $paths) { if ($p -and (Test-Path $p)) { return (Resolve-Path $p).Path } }
    return $null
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
        if (-not (Get-Command git -ErrorAction SilentlyContinue)) { throw 'Git is missing:  winget install Git.Git  (then open a new window)' }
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
    $missing = @()

    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $script:VsPath = & $vswhere -latest -products * `
            -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    }
    if (-not $script:VsPath) {
        $missing += 'Visual Studio Build Tools with C++:  winget install Microsoft.VisualStudio.2022.BuildTools --override "--wait --passive --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"'
    } else { Write-Host "Visual Studio C++: $script:VsPath" }

    # Python 3.12 first (every pinned package has ready-made wheels for it).
    foreach ($cand in @(@('py', '-3.12'), @('py', '-3'), @('python'))) {
        $exe = Get-Command $cand[0] -ErrorAction SilentlyContinue
        if (-not $exe) { continue }
        $args1 = @($cand | Select-Object -Skip 1)
        # (Windows PowerShell turns a program's error output into an exception
        # under 'Stop'; the Microsoft Store's python.exe placeholder writes some.)
        $v = $null
        try { $v = & $exe.Source @args1 -c 'import sys; print(*sys.version_info[:2], sep=chr(46))' 2>$null } catch { continue }
        if ($LASTEXITCODE -eq 0 -and $v -match '^3\.(\d+)$' -and [int]$Matches[1] -ge 9) {
            $script:Python = @($exe.Source) + $args1
            Write-Host "Python $v`: $($exe.Source)"
            break
        }
    }
    if (-not $script:Python) { $missing += 'Python 3.9 or newer:  winget install Python.Python.3.12' }

    if (-not (Get-Command git -ErrorAction SilentlyContinue)) { $missing += 'Git:  winget install Git.Git' }

    if (-not (Get-Command 7z -ErrorAction SilentlyContinue)) {
        $sz = Find-First @("$env:ProgramFiles\7-Zip\7z.exe", "${env:ProgramFiles(x86)}\7-Zip\7z.exe")
        if ($sz) { $env:PATH = (Split-Path $sz) + ';' + $env:PATH }
        else { $missing += '7-Zip:  winget install 7zip.7zip' }
    }
    if (Get-Command 7z -ErrorAction SilentlyContinue) { Write-Host "7-Zip: $((Get-Command 7z).Source)" }

    $script:Iscc = Find-First @("${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe", "$env:ProgramFiles\Inno Setup 6\ISCC.exe",
                                "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe")
    if (-not $script:Iscc) {
        $c = Get-Command iscc -ErrorAction SilentlyContinue
        if ($c) { $script:Iscc = $c.Source }
    }
    if (-not $script:Iscc) { $missing += 'Inno Setup 6:  winget install JRSoftware.InnoSetup' }
    else { Write-Host "Inno Setup: $script:Iscc" }

    if ($missing) {
        Write-Host ''
        Write-Host 'Install these first (each command in a PowerShell window), then open a new window and run this again:' -ForegroundColor Yellow
        $missing | ForEach-Object { Write-Host "  - $_" -ForegroundColor Yellow }
        throw "$($missing.Count) tool(s) missing"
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
    if ($loc -notmatch 'vp-smoke-') { return }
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
    Skip $decName 'FFmpeg not installed: winget install Gyan.FFmpeg'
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
    Skip $fmtName 'FFmpeg not installed: winget install Gyan.FFmpeg'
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
if ($Failed) { exit 1 } else { exit 0 }
