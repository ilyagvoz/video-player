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
  and its registry entries.

  CI machines have no GPU, so the app is run with Qt's software OpenGL
  (opengl32sw.dll, shipped in the installer for exactly such machines).

.EXAMPLE
  pwsh packaging/windows/smoke-test.ps1 -Installer dist/VideoPlayer-0.1.0-windows-x64-setup.exe -Media tests/data/clip_160x90.mp4,tests/data/tone.opus
#>
param(
    [Parameter(Mandatory)] [string]$Installer,
    [Parameter(Mandatory)] [string[]]$Media,
    [int]$TimeoutSeconds = 120
)

$ErrorActionPreference = 'Stop'
$Installer = (Resolve-Path $Installer).Path
$Media = $Media | ForEach-Object { (Resolve-Path $_).Path }
$work = Join-Path ([System.IO.Path]::GetTempPath()) ("vp-smoke-" + [guid]::NewGuid())
$dir = Join-Path $work 'Video Player'
New-Item -ItemType Directory -Force $work | Out-Null

function Wait-Exit($proc, $seconds, $what) {
    if (-not $proc.WaitForExit($seconds * 1000)) {
        $proc.Kill()
        throw "$what did not finish within $seconds s"
    }
    return $proc.ExitCode
}

# --- install (current user, silent) -------------------------------------------------
Write-Host "== installing to $dir"
$p = Start-Process -FilePath $Installer -PassThru -ArgumentList @(
    '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', '/CURRENTUSER',
    "/DIR=`"$dir`"", '/TASKS="openwith"', "/LOG=`"$work\install.log`"")
$null = $p.Handle   # keeps the exit code readable after the process ends
$rc = Wait-Exit $p 300 'The installer'
if ($rc -ne 0) { Get-Content "$work\install.log" -ErrorAction SilentlyContinue; throw "installer exit code $rc" }
$exe = Join-Path $dir 'VideoPlayer.exe'
if (-not (Test-Path $exe)) { throw "no VideoPlayer.exe after install" }
Get-ChildItem $dir | Format-Table Name, Length -AutoSize | Out-String | Write-Host

# --- "Open with" registration ---------------------------------------------------------
$progIds = Get-ItemProperty 'HKCU:\Software\Classes\.mp4\OpenWithProgids' -ErrorAction SilentlyContinue
if (-not ($progIds -and ($progIds.PSObject.Properties.Name -contains 'VideoPlayer.media'))) {
    throw '.mp4 is not registered for "Open with"'
}
$cmd = (Get-ItemProperty 'HKCU:\Software\Classes\VideoPlayer.media\shell\open\command').'(default)'
if ($cmd -notlike "*$exe*") { throw "unexpected open command: $cmd" }
$defaultMp4 = (Get-ItemProperty 'HKCU:\Software\Classes\.mp4' -ErrorAction SilentlyContinue).'(default)'
if ($defaultMp4 -eq 'VideoPlayer.media') { throw 'the installer made itself the default app for .mp4' }
Write-Host 'ok: "Open with" entries present; default apps untouched'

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
Write-Host '== uninstalling'
$p = Start-Process -FilePath (Join-Path $dir 'unins000.exe') -PassThru -ArgumentList @(
    '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART')
$null = $p.Handle
$null = Wait-Exit $p 300 'The uninstaller'
# The uninstaller hands over to a copy of itself; wait for it to finish.
for ($i = 0; $i -lt 60 -and (Test-Path $exe); $i++) { Start-Sleep 1 }
if (Test-Path $exe) { throw 'VideoPlayer.exe is still there after uninstalling' }
foreach ($key in 'HKCU:\Software\Classes\VideoPlayer.media', 'HKCU:\Software\Classes\Applications\VideoPlayer.exe', 'HKCU:\Software\VideoPlayer.App') {
    if (Test-Path $key) { throw "registry key left after uninstalling: $key" }
}
$progIds = Get-ItemProperty 'HKCU:\Software\Classes\.mp4\OpenWithProgids' -ErrorAction SilentlyContinue
if ($progIds -and ($progIds.PSObject.Properties.Name -contains 'VideoPlayer.media')) { throw '"Open with" entry left after uninstalling' }
Write-Host 'ok: uninstalled cleanly'
Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue
