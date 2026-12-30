<#
.SYNOPSIS
  Installs Video Player with its installer, plays media files with the
  installed copy, checks the "Open with" registration, then uninstalls it.

.DESCRIPTION
  Proves the installer is complete: Qt, libmpv and the MSVC runtime all load
  from the install folder on a machine where only the installer ran.
  Passes when the app plays every file to the end and exits 0
  (--exit-on-end) within the time limit, mpv's log shows video drawn through
  the OpenGL renderer and sound decoded, and the uninstaller removes the app
  and its registry entries. Also checks that the install folder has the
  third-party notices (licence texts), the same text as
  packaging/third-party/THIRD-PARTY-NOTICES-windows.txt, where the app's
  Help menu looks for them, and the MIDI instrument sounds (TimGM6mb.sf2).
  A .mid among the media files proves MIDI plays: it fails to load, and
  the app exits 1, without the instrument sounds.

  CI machines have no GPU, so the app is run with Qt's software OpenGL
  (opengl32sw.dll, shipped in the installer for exactly such machines).

  With -Upgrade <folder of the copy installed for this user>, it installs
  over that copy, in its folder (as a double-click on a newer installer does: the
  settings and the "Open with" entries stay), checks and plays the same way,
  and leaves the new build installed: it doesn't uninstall. If it fails
  after installing, the new build stays installed in place of the old copy.
  Setup is told not to close any app there (/NOCLOSEAPPLICATIONS): if a
  Video Player is open from that folder, Setup stops before it changes a
  file (the installer replaces VideoPlayer.exe first), the copy stays as it
  was, and this script fails with a message that starts "Setup stopped, and
  did not close the Video Player" (scripts/local/build-windows.ps1 looks
  for it).

.EXAMPLE
  pwsh packaging/windows/smoke-test.ps1 -Installer dist/VideoPlayer-0.10.0-windows-x64-setup.exe -Media tests/data/clip_160x90.mp4,tests/data/tone.opus
#>
param(
    [Parameter(Mandatory)] [string]$Installer,
    [Parameter(Mandatory)] [string[]]$Media,
    [int]$TimeoutSeconds = 120,
    [string]$Upgrade = ''   # the installed copy's folder: install over it, keep it installed
)

$ErrorActionPreference = 'Stop'

# Each environment variable once, whatever the case of its name. A program
# that starts this script may hand it both Path and PATH (some agent shells
# and Node-based tools do). Windows PowerShell 5.1's Start-Process then stops
# with "Item has already been added. Key in dictionary: 'Path'" whenever it
# redirects a program's output or uses -NoNewWindow, which would fail a good
# build. Path's entries are merged; for any other name, the value Windows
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
$Installer = (Resolve-Path $Installer).Path
$Media = $Media | ForEach-Object { (Resolve-Path $_).Path }
$work = Join-Path ([System.IO.Path]::GetTempPath()) ("vp-smoke-" + [guid]::NewGuid())
$dir = if ($Upgrade) { $Upgrade.TrimEnd('\') } else { Join-Path $work 'Video Player' }
New-Item -ItemType Directory -Force $work | Out-Null
# Settings of its own, so this run never changes the window size, place or
# volume that the person's own copy keeps in the registry.
$env:VP_SETTINGS_DIR = Join-Path $work 'settings'
# And Windows' media keys and media pop-up stay with the app you listen
# with: the installed app leaves them alone in this run (src/main.cpp).
$env:VP_NO_SYSTEM_MEDIA_KEYS = '1'

function Wait-Exit($proc, $seconds, $what) {
    if (-not $proc.WaitForExit($seconds * 1000)) {
        $proc.Kill()
        throw "$what did not finish within $seconds s"
    }
    return $proc.ExitCode
}

# --- install (current user, silent) -------------------------------------------------
# Whether the installed copy offers itself under "Open with" (an install
# choice, which an upgrade keeps); a fresh install here always does.
$wantOpenWith = $true
if ($Upgrade) { $wantOpenWith = Test-Path 'HKCU:\Software\Classes\VideoPlayer.media' }

if ($Upgrade) {
    # As a double-click on a newer installer: Setup itself keeps the folder
    # and the choices (such as "Open with") of the installed copy. But a
    # Video Player open from there is not closed: Setup stops instead.
    Write-Host "== installing over the installed copy in $dir"
    $setupArgs = @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', '/NOCLOSEAPPLICATIONS', '/CURRENTUSER', "/LOG=`"$work\install.log`"")
} else {
    Write-Host "== installing to $dir"
    $setupArgs = @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', '/CURRENTUSER',
        "/DIR=`"$dir`"", '/TASKS="openwith"', "/LOG=`"$work\install.log`"")
}
$p = Start-Process -FilePath $Installer -PassThru -ArgumentList $setupArgs
$null = $p.Handle   # keeps the exit code readable after the process ends
$rc = Wait-Exit $p 300 'The installer'
if ($rc -ne 0) {
    Get-Content "$work\install.log" -ErrorAction SilentlyContinue
    if ($Upgrade) {
        # Why it stopped, when it stopped (exit code 5: a file in use that it
        # couldn't replace, with message boxes suppressed) and a Video
        # Player is open from the copy's folder. Any other failure stays as
        # it was.
        $open = @(Get-Process -Name 'VideoPlayer' -ErrorAction SilentlyContinue | Where-Object {
            $exe = $null
            try { $exe = $_.Path } catch { }
            $exe -and $exe.StartsWith($dir + '\', 'OrdinalIgnoreCase')
        } | ForEach-Object { "process $($_.Id), $($_.Path)" })
        if ($rc -eq 5 -and $open.Count -gt 0) {
            throw "Setup stopped, and did not close the Video Player that is open from $dir ($($open -join '; ')): the installed copy is as it was (installer exit code $rc)"
        }
    }
    throw "installer exit code $rc"
}
$exe = Join-Path $dir 'VideoPlayer.exe'
if (-not (Test-Path $exe)) { throw "no VideoPlayer.exe after install" }
Get-ChildItem $dir | Format-Table Name, Length -AutoSize | Out-String | Write-Host

# --- third-party notices --------------------------------------------------------------
$notices = Join-Path $dir 'THIRD-PARTY-NOTICES.txt'
# The notices of the engine the build took (VP_LIBMPV_ENGINE=own: Video
# Player's own libmpv, packaging/windows/LIBMPV.md; cmake/Mpv.cmake picks the
# same file by the package).
$noticesName = if ($env:VP_LIBMPV_ENGINE -eq 'own') { 'THIRD-PARTY-NOTICES-windows-own-engine.txt' } else { 'THIRD-PARTY-NOTICES-windows.txt' }
$expectedNotices = Join-Path $PSScriptRoot "..\third-party\$noticesName"
if (-not (Test-Path $notices)) { throw "no THIRD-PARTY-NOTICES.txt after install" }
if ((Get-FileHash $notices).Hash -ne (Get-FileHash $expectedNotices).Hash) {
    throw "the installed notices differ from $expectedNotices"
}
$text = Get-Content -Raw $notices
foreach ($want in 'GNU General Public License, version 2', 'GNU General Public License, version 3',
                  'GNU Lesser General Public License, version 2.1', 'GNU Lesser General Public License, version 3',
                  'FFmpeg', 'libplacebo', 'Qt Core', 'TinySoundFont', 'TimGM6mb') {
    if (-not $text.Contains($want)) { throw "the notices do not mention ""$want""" }
}
$p = Start-Process -FilePath $exe -PassThru -ArgumentList '--notices-path' `
    -RedirectStandardOutput "$work\notices.out" -RedirectStandardError "$work\notices.err"
$null = $p.Handle
$rc = Wait-Exit $p 60 'The app (--notices-path)'
# The app writes UTF-8; Windows PowerShell 5.1 would read it as the ANSI code
# page and garble a user folder with non-Latin letters.
$found = ((Get-Content -Encoding UTF8 "$work\notices.out" -ErrorAction SilentlyContinue) -join '').Trim()
if ($rc -ne 0) { throw "the app did not find its notices (exit code $rc, looked at: $found)" }
if (-not (Test-Path -LiteralPath $found) -or (Get-FileHash -LiteralPath $found).Hash -ne (Get-FileHash $notices).Hash) {
    throw "the app looks for its notices at $found"
}
Write-Host "ok: $((Get-Item $notices).Length) bytes of notices installed, found by the app at $found"

# --- MIDI instrument sounds (src/player/MidiStream.h) ----------------------------------
$soundFont = Join-Path $dir 'TimGM6mb.sf2'
$expectedSoundFont = Join-Path $PSScriptRoot '..\..\resources\soundfonts\TimGM6mb.sf2'
if (-not (Test-Path $soundFont)) { throw "no TimGM6mb.sf2 (MIDI instrument sounds) after install" }
if ((Get-FileHash $soundFont).Hash -ne (Get-FileHash $expectedSoundFont).Hash) {
    throw "the installed TimGM6mb.sf2 differs from $expectedSoundFont"
}
Write-Host "ok: MIDI instrument sounds installed ($((Get-Item $soundFont).Length) bytes)"

# --- "Open with" registration ---------------------------------------------------------
if ($wantOpenWith) {
    $progIds = Get-ItemProperty 'HKCU:\Software\Classes\.mp4\OpenWithProgids' -ErrorAction SilentlyContinue
    if (-not ($progIds -and ($progIds.PSObject.Properties.Name -contains 'VideoPlayer.media'))) {
        throw '.mp4 is not registered for "Open with"'
    }
    $cmd = (Get-ItemProperty 'HKCU:\Software\Classes\VideoPlayer.media\shell\open\command').'(default)'
    if ($cmd -notlike "*$exe*") { throw "unexpected open command: $cmd" }
} elseif (Test-Path 'HKCU:\Software\Classes\VideoPlayer.media') {
    throw 'the upgrade added "Open with" entries that the installed copy did not have'
}
$defaultMp4 = (Get-ItemProperty 'HKCU:\Software\Classes\.mp4' -ErrorAction SilentlyContinue).'(default)'
if ($defaultMp4 -eq 'VideoPlayer.media') { throw 'the installer made itself the default app for .mp4' }
Write-Host $(if ($wantOpenWith) { 'ok: "Open with" entries present; default apps untouched' } else { 'ok: no "Open with" entries, as before the upgrade; default apps untouched' })

# --- play -----------------------------------------------------------------------------
Write-Host "== playing $($Media.Count) files"
$env:QT_OPENGL = 'software'
$env:QT_FORCE_STDERR_LOGGING = '1'
$env:VP_MPV_LOG = 'info'
$playArgs = @('--exit-on-end', '--mpv-option', 'ao=null') + ($Media | ForEach-Object { "`"$_`"" })
$p = Start-Process -FilePath $exe -PassThru -ArgumentList $playArgs `
    -RedirectStandardError "$work\play.err" -RedirectStandardOutput "$work\play.out"
$null = $p.Handle
$started = Get-Date
$rc = Wait-Exit $p $TimeoutSeconds 'The app'
$secs = [int]((Get-Date) - $started).TotalSeconds
$log = (Get-Content "$work\play.err", "$work\play.out" -ErrorAction SilentlyContinue) -join "`n"
Write-Host $log
if ($rc -ne 0) { throw "the app exited with code $rc" }
if ($log -notmatch 'VO: \[libmpv\] \d+x\d+') { throw "no video was drawn through libmpv's OpenGL renderer" }
if ($log -notmatch 'AO: \[null\]') { throw 'no sound was decoded' }
Write-Host "ok: played everything in $secs s"

# --- uninstall ------------------------------------------------------------------------
if ($Upgrade) {
    Write-Host "ok: this build is installed in $dir (it replaced the copy there; not uninstalled)"
    Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue
    return
}
Write-Host '== uninstalling'
$p = Start-Process -FilePath (Join-Path $dir 'unins000.exe') -PassThru -ArgumentList @(
    '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART')
$null = $p.Handle
$null = Wait-Exit $p 300 'The uninstaller'
# The uninstaller hands over to a copy of itself; wait for it to finish.
for ($i = 0; $i -lt 60 -and (Test-Path $exe); $i++) { Start-Sleep 1 }
if (Test-Path $exe) { throw 'VideoPlayer.exe is still there after uninstalling' }
if (Test-Path $notices) { throw 'THIRD-PARTY-NOTICES.txt is still there after uninstalling' }
foreach ($key in 'HKCU:\Software\Classes\VideoPlayer.media', 'HKCU:\Software\Classes\Applications\VideoPlayer.exe', 'HKCU:\Software\VideoPlayer.App') {
    if (Test-Path $key) { throw "registry key left after uninstalling: $key" }
}
$progIds = Get-ItemProperty 'HKCU:\Software\Classes\.mp4\OpenWithProgids' -ErrorAction SilentlyContinue
if ($progIds -and ($progIds.PSObject.Properties.Name -contains 'VideoPlayer.media')) { throw '"Open with" entry left after uninstalling' }
Write-Host 'ok: uninstalled cleanly'
Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue
