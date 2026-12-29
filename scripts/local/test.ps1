<#
.SYNOPSIS
  Builds and tests the player on this PC: a lite run (seconds) or a full one
  (about 4 minutes). When to use which: CLAUDE.md, "Testing".

.DESCRIPTION
  Lite (the default): the tests with no window, all at once. Add the window
  tests your change is about with -Only.
  Full: every test. First those that don't need the keyboard, four at a time;
  then, one by one, those that do (leave mouse and keyboard alone).

  A failure is run once more on its own. Failures listed in
  tests\known-failures-windows.txt (they fail here without your change too)
  don't count. Exit code: 0 no new failure, 1 new failures, 2 no build.

  Needs a configured build folder (BUILDING.md, with -DVP_UI_TESTS=ON).

.EXAMPLE
  scripts\local\test.ps1
.EXAMPLE
  scripts\local\test.ps1 -Only tst_window:playsBiggestFirst,tst_window_size
.EXAMPLE
  scripts\local\test.ps1 -Full
#>
[CmdletBinding()]
param(
    [switch]$Full,
    # Also these: a test program, or program:function.
    [string[]]$Only = @(),
    [switch]$NoBuild,
    [string]$Build = ''
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot\..\..").Path
if (-not $Build) { $Build = "$root\build" }
$started = Get-Date

$liteTests  = 'tst_playlist', 'tst_playback', 'tst_sizing', 'tst_container_crop', 'tst_vr_view', 'tst_matroska_start', 'tst_iamf_mix', 'tst_ambisonic_sound', 'tst_ts_joins', 'tst_single_instance', 'tst_startup_trace', 'tst_no_opengl', 'tst_media_keys'
# No window: Qt's offscreen platform, as in tests\CMakeLists.txt. Not
# tst_media_keys: Windows ties its media controls to a real window (one that
# is never shown).
$noWindow   = @($liteTests | Where-Object { $_ -ne 'tst_media_keys' }) + 'tst_player', 'tst_keep_awake'
# These press keys or look at what is on screen, so nothing may cover them;
# tst_seek times pictures, so nothing may run beside it.
$needsFocus = 'tst_vanished_files', 'tst_seek', 'tst_access', 'tst_window', 'tst_window_size'

if (-not (Test-Path "$Build\CMakeCache.txt")) { Write-Host "No build in $Build (see BUILDING.md)."; exit 2 }
$cache = @{}
foreach ($line in Get-Content "$Build\CMakeCache.txt") { if ($line -match '^([^:#/]+):[^=]*=(.*)$') { $cache[$Matches[1]] = $Matches[2] } }

if (-not $NoBuild) {
    if (-not (Get-Command cl -ErrorAction SilentlyContinue)) {
        $vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -property installationPath
        foreach ($line in (& cmd.exe /d /c "`"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul 2>&1 && set")) {
            if ($line -match '^([^=]+)=(.*)$') { Set-Item -Path "env:$($Matches[1])" -Value $Matches[2] }
        }
    }
    $out = & $cache['CMAKE_COMMAND'] --build $Build
    if ($LASTEXITCODE -ne 0) { $out | Select-String 'error|FAILED' | Select-Object -First 20 | ForEach-Object { Write-Host $_.Line }; exit 2 }
    Write-Host ("Built in {0:0} s" -f ((Get-Date) - $started).TotalSeconds)
}
$env:PATH = "$($cache['CMAKE_PREFIX_PATH'])\bin;$($cache['MPV_DIR']);$env:PATH"
$env:QTEST_FUNCTION_TIMEOUT = '60000'
$logs = "$Build\test-logs"
New-Item -ItemType Directory -Force $logs | Out-Null

# The test writes its own log: Qt's window programs print nothing to a pipe.
function Start-OneTest([string]$name, [string]$function, [string]$tag) {
    $log = "$logs\$name$tag.txt"
    if (Test-Path $log) { Remove-Item $log }
    $testArgs = @('-o', "`"$log,txt`"")
    if ($function) { $testArgs = @($function) + $testArgs }
    if ($noWindow -contains $name) { $env:QT_QPA_PLATFORM = 'offscreen' } else { $env:QT_QPA_PLATFORM = $null }
    $p = Start-Process "$Build\bin\$name.exe" -WorkingDirectory "$Build\bin" -ArgumentList $testArgs -NoNewWindow -PassThru
    $null = $p.Handle   # or ExitCode stays empty
    $env:QT_QPA_PLATFORM = $null
    return [pscustomobject]@{ Name = $name; Function = $function; Process = $p; Log = $log; Began = Get-Date }
}

# The functions that failed, and '(ended early)' if it ended before its totals.
function Get-Failures($run) {
    $lines = @()
    if (Test-Path $run.Log) { $lines = @(Get-Content $run.Log) }
    $failed = @($lines | ForEach-Object { if ($_ -match '^(FAIL!|XPASS)\s*: \w+::(\w+)\(') { $Matches[2] } } | Select-Object -Unique)
    $ended = @($lines | Where-Object { $_ -match '^Totals:' }).Count -gt 0
    # A run that ended before its totals (killed, or a crash after a known
    # failure) counts too, whatever failed before.
    if (-not $ended -or ($failed.Count -eq 0 -and $run.Process.ExitCode -ne 0)) { $failed += @('(ended early)') }
    return , $failed
}

$known = @{}
foreach ($line in Get-Content "$root\tests\known-failures-windows.txt") { if ($line -match '^(tst_\w+) (\w+)') { $known["$($Matches[1]) $($Matches[2])"] = $true } }
$script:new = @(); $script:old = @(); $script:flaky = @()

function Complete-OneTest($run) {
    $failed = Get-Failures $run
    $mark = 'ok'
    foreach ($f in $failed) {
        $id = "$($run.Name) $f"
        if ($known[$id]) { $script:old += $id; if ($mark -eq 'ok') { $mark = 'ok (known failures)' } }
        else { $script:new += [pscustomobject]@{ Name = $run.Name; Function = $f; Log = $run.Log }; $mark = 'FAILED' }
    }
    Write-Host ("  {0,-22} {1,4:0} s  {2}" -f $run.Name, ((Get-Date) - $run.Began).TotalSeconds, $mark)
}

function Invoke-Tests($list, [int]$atOnce) {
    $waiting = New-Object System.Collections.Queue
    foreach ($t in $list) { $waiting.Enqueue($t) }
    $running = @()
    $n = 0
    while ($waiting.Count -or $running.Count) {
        while ($waiting.Count -and $running.Count -lt $atOnce) {
            $name, $function = ([string]$waiting.Dequeue()) -split ':', 2
            $running += Start-OneTest $name $function $(if ($function) { "-$((++$n))" } else { '' })
        }
        Start-Sleep -Milliseconds 100
        $still = @()
        foreach ($r in $running) {
            if ($r.Process.HasExited) { Complete-OneTest $r; continue }
            # tst_player whole took 539 s on the owner's PC (tests\CMakeLists.txt: 900 s there too).
            # tst_window whole took 296 s there, every function passing or skipped.
            $limit = if ($r.Function) { 300 } elseif ($r.Name -eq 'tst_player') { 900 } elseif ($r.Name -eq 'tst_window') { 600 } else { 300 }
            if (((Get-Date) - $r.Began).TotalSeconds -gt $limit) { $r.Process.Kill(); $r.Process.WaitForExit() }
            $still += $r
        }
        $running = $still
    }
}

$all = @(Get-ChildItem "$Build\bin\tst_*.exe" | ForEach-Object BaseName)
$Only = @($Only | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
foreach ($o in $Only) { if ($all -notcontains ($o -split ':')[0]) { Write-Host "No test program '$o' in $Build\bin."; exit 2 } }

# The script and packaging checks: a few seconds together.
$ctest = & $cache['CMAKE_CTEST_COMMAND'] --test-dir $Build -E '^tst_' -j 4 --output-on-failure
$scriptsFailed = $LASTEXITCODE -ne 0
if ($scriptsFailed) { $ctest | Select-Object -Last 40 | ForEach-Object { Write-Host $_ } }

if ($Full) {
    # The longest first, so that none is left running alone at the end.
    $long = 'tst_player', 'tst_mixed_folder', 'tst_big_folder'
    $side = @($all | Where-Object { $needsFocus -notcontains $_ })
    Invoke-Tests (@($long | Where-Object { $side -contains $_ }) + @($side | Where-Object { $long -notcontains $_ })) 4
    Write-Host 'Now the tests that need the keyboard: please leave mouse and keyboard alone.'
    Invoke-Tests @($needsFocus | Where-Object { $all -contains $_ }) 1
} else {
    Invoke-Tests @($liteTests | Where-Object { $all -contains $_ }) 5
    if ($Only.Count) { Invoke-Tests $Only 1 }
}

# Once more, alone: a busy PC or a lost focus must not read as a bug.
$stillNew = @()
$again = 0
foreach ($f in $script:new) {
    if ($f.Function -notmatch '^\w+$') { $stillNew += $f; continue }
    $run = Start-OneTest $f.Name $f.Function "-again$((++$again))"
    if (-not $run.Process.WaitForExit(120000)) { $run.Process.Kill(); $run.Process.WaitForExit() }
    if ((Get-Failures $run).Count) { $stillNew += [pscustomobject]@{ Name = $f.Name; Function = $f.Function; Log = $run.Log } }
    else { $script:flaky += "$($f.Name) $($f.Function)" }
}

Write-Host ''
if ($script:old.Count)   { Write-Host "Known failures, not counted ($($script:old.Count)): $($script:old -join ', ')" }
if ($script:flaky.Count) { Write-Host "Failed once, then passed alone: $($script:flaky -join ', ')" }
foreach ($f in $stillNew) {
    Write-Host "NEW FAILURE: $($f.Name) $($f.Function)  (log: $($f.Log))"
    if (Test-Path $f.Log) { Get-Content $f.Log | Select-String '^FAIL!|QFATAL' -Context 0, 3 | Select-Object -First 2 | ForEach-Object { Write-Host $_ } }
}
$kind = if ($Full) { 'Full' } else { 'Lite' }
$result = if ($stillNew.Count -or $scriptsFailed) { 'FAILED' } else { 'no new failures' }
Write-Host ("{0} test run: {1}, {2:0} s" -f $kind, $result, ((Get-Date) - $started).TotalSeconds)
exit $(if ($result -eq 'FAILED') { 1 } else { 0 })
