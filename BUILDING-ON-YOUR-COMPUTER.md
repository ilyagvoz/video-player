# Building the installers on your own computer

GitHub only checks this project on Linux. The Windows installer (`.exe`) and
the Mac disk image (`.dmg`) are built on your own Windows PC and Mac, with one
command on each. That command:

- downloads what the build needs (the exact versions the project is pinned to,
  each download checked against its fingerprint),
- builds the player and runs its tests,
- makes the installer,
- installs the player from it, plays a few sample files with the installed
  copy, and checks the window-size rules in real windows,
- prints **PASS** or **FAIL**, with one line per step.

Everything it downloads or builds stays inside the project folder. Nothing is
installed elsewhere, except the tools in "Before the first run" and, on
Windows, a test install that is removed again.

## Windows

### Before the first run (once)

You need a Windows account that is an administrator: Microsoft's C++
compiler and 7-Zip always install for all users, so Windows asks an
administrator to allow them (on a standard account, that box asks for an
administrator's password). The build needs a 64-bit Intel or AMD PC
(x64), not an ARM one, and winget, Windows' own installer (in Windows 11
and current Windows 10).

1. Open the **Start** menu, type `PowerShell`, and open **Windows PowerShell**.
2. Copy each line below into the window, press **Enter**, and wait for it to
   finish. Each one installs a tool with winget, from its own catalogue. The
   first may ask you to accept the terms of winget's catalogue: type `Y`.
   Windows may ask whether to allow an installer to make changes: click
   **Yes**. The first line takes the longest (20–40 minutes; it is
   Microsoft's C++ compiler, about 7 GB on drive C:). If it says a restart
   is needed, restart Windows before you go on.

   ```powershell
   winget install --id Microsoft.VisualStudio.2022.BuildTools --exact --source winget --override "--wait --passive --norestart --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"
   winget install --id Git.Git --exact --source winget
   winget install --id Python.Python.3.12 --exact --source winget
   winget install --id 7zip.7zip --exact --source winget
   winget install --id JRSoftware.InnoSetup --exact --source winget
   winget install --id Gyan.FFmpeg --exact --source winget
   ```

   If winget says a package is already installed, that one is done. If
   Visual Studio is already there without its C++ part, winget can't add
   it: open **Visual Studio Installer**, click **Modify**, tick **Desktop
   development with C++**, and click **Modify**.
   Python 3.12 is the version the script looks for first, even if you have
   others. Inno Setup must be version 6 (Inno Setup 7 is a separate
   program; 6 installs beside it). FFmpeg is only for the format test
   (about 100 kinds of video and audio file), the 4K decoding check and the
   VR speed check; without it, those three are skipped and everything else still runs. The
   format test needs an FFmpeg with every encoder its clips ask for (among
   them Vorbis, Theora and Speex), which winget's Gyan.FFmpeg has. The
   script uses the first FFmpeg that has them all (the one in the
   `VP_FFMPEG` environment variable if you set one, else each `ffmpeg` on
   the PATH, then winget's), so an older or smaller FFmpeg earlier on the
   PATH doesn't get in the way. If none has them all, the tool check's
   FFmpeg line says which encoders are missing and what fixes it (when
   winget can, the line says MISSING, with the winget command), and the
   format test fails with the same words before it makes any clip.
3. Close the PowerShell window and open a new one, so it finds the new tools.
4. Get the project (about 30 MB):

   ```powershell
   cd $HOME
   git clone https://github.com/ilyagvoz/video-player.git
   ```

You need about 12 GB of free disk space in all (7 GB of it on drive C:,
for the compiler).

To see what is still missing, without changing anything, run this in the
`video-player` folder; it prints one line per tool, with the command that
installs each missing one:

```powershell
powershell -ExecutionPolicy Bypass -File scripts\local\build-windows.ps1 -CheckTools
```

### Each run

1. Open **Windows PowerShell** and type:

   ```powershell
   cd $HOME\video-player
   git pull
   powershell -ExecutionPolicy Bypass -File scripts\local\build-windows.ps1
   ```

   (`-ExecutionPolicy Bypass` lets this one script run; it changes no
   setting.)
   If Video Player is already installed for you, it asks first: the test
   install puts the new build over your copy, in its folder, as an upgrade
   (your settings, such as the window size and volume, and the "Open with"
   entries stay), checks it there and leaves it installed, even if a later
   check fails. Type `y` and **Enter** for that. Just **Enter** keeps your
   copy as it is, but then the run skips the smoke test and installs
   nothing: it checks neither the installer nor the "Install for me only"
   install below, and that step shows SKIPPED. Press Enter alone only if
   you don't want your copy replaced now.
   Installing over your copy would close a Video Player that is open, so
   the run never does while one is: keep Video Player closed until the
   run ends. If one is open when the smoke test comes, the other checks
   run first and the script looks again at the end, every 5 seconds for
   up to 2 minutes, so you can still close it then; if it is still open
   after that, your copy stays as it was, the smoke test and "Install this
   build for you" say why, and the run doesn't fail for it. Close Video
   Player and run the script again to install the new build. Setup itself
   is told not to close Video Player: if you open it just as Setup starts,
   Setup stops and leaves your copy as it was, and the summary says so in
   the same way. A Video Player running from the build's own folders
   (`build\`, `stage\`) or from a test install isn't yours, and Setup
   can't close it, so the install doesn't wait for it; the summary notes it,
   since it is probably left over from the build's tests.
   The test install is the "Install for me only" kind (no admin rights),
   and a run on your PC whose smoke test runs (you typed `y`, or no Video
   Player was installed for you) is the only place it is checked: on Linux, the
   Wine that Ubuntu ships (9.0 and 10.0) can't install a program for one
   user, so the Linux checks install it for all users instead (see
   "Installers" in [BUILDING.md](BUILDING.md)). If the smoke test fails
   with "Failed to expand shell folder constant", paste that line too.
2. Plug a laptop in, and leave the computer unlocked. The script asks
   Windows not to sleep or turn the screen off while it runs (a lock that
   your organisation forces may still happen). Once the player is built,
   windows open now and then until the end (the tests, then the installer
   test), play short clips and resize themselves: don't touch the mouse or
   keyboard then.
3. At the end it prints a summary and **PASS** (green) or **FAIL** (red),
   just above the line "Summary to paste", and puts the summary on the
   clipboard. If Claude ran the script, it reads the summary itself; if you
   ran it, just tell Claude on this computer that the run is done.
   The line under "Summary to paste" says that it is on the clipboard, or
   why it couldn't be put there (then copy it from the file that line names).

The first run takes about 40–60 minutes (it downloads Qt, about 1 GB, and
libmpv, the playback engine, then makes the 4K clips and about 100 format
clips once). Later runs take about 15–25 minutes (an estimate: the checks
play every clip each time).

**Where the installer ends up:**
`video-player\dist\VideoPlayer-0.10.0-windows-x64-setup.exe` (the number is
the version). Double-click it to install the player for yourself. To have the
script install it for you at the end, add `-Install` to the last command.

## Mac

### Before the first run (once)

1. Open **Terminal** (in Applications, Utilities).
2. Install Apple's command-line developer tools: type
   `xcode-select --install`, press **Enter**, and click **Install** in the
   window that appears (about 10 minutes). You don't need Apple's full Xcode
   app: these tools are enough to build the player.
3. Install Homebrew, a tool installer for the Mac: open https://brew.sh, copy
   the one command shown under "Install Homebrew" into Terminal, press
   **Enter**, and follow what it prints (it asks for your Mac password, and
   at the end shows two or three lines to copy and run, which put Homebrew
   on your Terminal's path).
4. Close Terminal and open it again.
5. Get the project (about 30 MB):

   ```sh
   cd ~
   git clone https://github.com/ilyagvoz/video-player.git
   ```

The script installs the rest itself with Homebrew (meson, ninja, pkgconf,
nasm, and FFmpeg for the 4K check and the format test). You need about 15 GB
of free disk space in all.

The format test needs an FFmpeg with Vorbis, Theora and Speex encoders, which
Homebrew's plain `ffmpeg` leaves out. On an Apple Silicon Mac with macOS 15 or
later the script installs Homebrew's `ffmpeg-full` for it (ready-made, about
100 packages; to have that done before a run: `brew install ffmpeg-full`). On
macOS 13 or 14, Homebrew would compile `ffmpeg-full` and
most of what it needs from source, which takes hours, so the script instead
installs `libvorbis theora speex` and builds a small FFmpeg itself, once,
into `deps/ffmpeg-clips` (5–20 minutes, from the same source as Homebrew's
FFmpeg, checked by its SHA-256 before anything is installed or built).

It needs an Apple Silicon Mac (M1 or newer): the Mac app is not made for
Intel Macs. Run it from Terminal as it is, not under Rosetta.
If the Terminal it runs in does use Rosetta ("Open using Rosetta" in
Terminal's Get Info), the script notices and starts itself again as Apple
Silicon code; if it can't, it stops at once and says how to run it.

### Each run

1. In **Terminal**, type:

   ```sh
   cd ~/video-player
   git pull
   scripts/local/build-macos.sh
   ```

2. Leave the Mac awake and unlocked. Once the player is built, windows open
   now and then until the end (the tests, then the disk image's test), play
   short clips and resize themselves: don't touch the mouse or keyboard then.
3. At the end it prints a summary and **PASS** (green) or **FAIL** (red),
   just above the line "Summary to paste", and puts the summary on the
   clipboard. If Claude ran the script, it reads the summary itself; if you
   ran it, just tell Claude on this computer that the run is done.
   The line under "Summary to paste" says that it is on the clipboard, or
   why it couldn't be put there (then copy it from the file that line names).

The first run takes about 30–45 minutes: it builds libmpv, the playback
engine, from source for macOS 13 and later
(5–10 minutes, once), and downloads Qt (about 1 GB). Later runs take about
5–10 minutes.

**Where the disk image ends up:** `video-player/dist/VideoPlayer-0.10.0-macos.dmg`.
Open it and drag **Video Player** to **Applications**. The script itself only
installs a test copy in a temporary folder, which it deletes.

## After a run

- The summary is on the clipboard and saved in
  `dist/local-build-summary.txt` (`dist\local-build-summary.txt` on Windows),
  beside the full log. You don't have to send it anywhere: Claude on this
  computer reads it there and passes what matters to Claude in the cloud
  through `docs/handoff/`. It holds the commit, the system and its
  version, the player's version, each step's PASS or FAIL (with the format
  test's count and the 4K line's dropped frames), and the full log's path.
- A run that stops early (Ctrl+C, or an error in the script itself) still
  saves and copies what it has: its first line then says FAIL and how the
  run stopped, and the step it stopped in shows **STOPPED**; the steps after
  it didn't run. (A window closed with its X, or a computer that restarts,
  may stop it before it can.)
- Under each **FAIL** line the summary has one to three `why:` lines: the
  lines of that step's own output that say why it failed (its error line, a
  check's own FAIL line, a crash), so the summary alone is enough to fix it.
  Which lines count is set in `scripts/local/failure-causes.txt`.
  One that says `NO SCREEN` is not about the player: the computer had no
  monitor, or it was off or locked, so its colours could not be measured.
  Switch it on, unlock the computer and run it again.
- The full log is `dist/local-build-log.txt`, for when someone asks for it.
- **SKIPPED** means the code doesn't have that test yet (for example, before
  the window-size or format test is merged), or a tool for it is missing; the
  line says which. It doesn't make the run fail.
- On the Mac, under **Tests (ctest)** and **Window-size test on the desktop**,
  a line `not tested:` names each test that didn't run on this Mac and why
  (for example `tst_window`, which needs the keyboard's focus and runs on
  Linux only). A step can say PASS while some of its tests didn't run: those
  were not tested, not passed. When any test didn't run, the summary's second
  line says so. A line `note:` says how a test measured or pressed keys: the
  HDR colour test measures the screen's pixels, or mpv's own picture when
  Terminal has no Screen Recording access; the key tests say whether macOS
  brought their window to the front or, when Terminal stayed in front, the
  window was made active inside the player alone (the keys then still go
  through the player's own shortcuts; pressing an arrow key in the installed
  player shows that macOS hands it the keys).
- On the PC, under **Tests (ctest)** and **Window-size test on the desktop**,
  a line `not tested:` names each test that didn't run on this PC and why
  (for example `tst_window`, which needs the keyboard's focus and runs on
  Linux only, or a test that ctest skipped). A step can say PASS while some
  of its tests didn't run: those were not tested, not passed. When any test
  didn't run, the summary's second line says so. A line `note:` says how a
  test measured or pressed keys.
- A test that fails on that computer without any change to the code is
  listed in `tests/known-failures-windows.txt` (the PC) or
  `tests/known-failures-macos.txt` (the Mac). Its failure doesn't fail
  **Tests (ctest)**: a line `note:` under it names it, "a known failure on
  this PC (not counted)". A crash, a timeout, a test that ended early or any
  other failure still fails it.
- The Mac summary has a line **Decoding** that says whether an ordinary
  H.264 video was decoded by the Mac's hardware (normal on every Mac that runs
  macOS 13) and gives four times for a 1-second ProRes video: the first
  play, a second play, one with hardware decoding turned off, and a third
  file. About 1–2 seconds each is normal. After "app said" it gives, for the
  first, second and third file, the decoder the app used and what the app
  noted: if the Mac's hardware decoder failed on the first two, the second
  says "remembered" and the third "hardware not tried". **SLOW** means the
  second or third play took over 6 seconds: please paste the summary.
- The line **4K decoding** says, for a 4K HEVC 10-bit video and a 4K AV1
  video, which decoder played it and how hard the processor worked (100% is
  one core busy all the time), first with the app's settings, then with
  hardware decoding turned off. With the graphics chip decoding, expect a
  "hardware" decoder, a small fraction of the processor use with it off, and
  no or few dropped frames. "software" for HEVC means the graphics chip
  didn't take it: please paste the summary. (AV1 needs a recent chip: an
  Apple M3 or newer, an NVIDIA RTX 30, AMD RX 6000 or Intel 11th-generation
  or newer; on older ones "software" for AV1 is normal.) The full table is in
  `dist/decoding-4k/decoding.md`. The same line then gives, for the two
  heaviest videos to draw, 4K at 60 frames a second and 1080p at 120 (10 s
  each, played once with the app's settings), how many of their frames
  were dropped: "3 of 600 frames dropped". On a 60 Hz screen a 120 fps
  video can show only half its frames in any player, so the line adds
  "on a 60 Hz screen" there, and the table says how many of those drops no
  player could avoid; a MacBook Pro's 120 Hz screen shows them all. The
  table's "Decoding path" says whether the graphics chip handed each
  picture straight to drawing, or copied it back to memory first (Windows
  with AMD or Intel graphics), which costs more at 4K 60. The first run
  makes the four clips, which takes two or three minutes; the check then
  takes about two and a half minutes. If FFmpeg can make only some clips,
  the line names the others as "not measured" and the check still passes.
  **FAIL: NOT MEASURED** means FFmpeg could make no clip, so nothing was
  checked; the line gives FFmpeg's reason: please paste the summary.
- The line **VR flat view: speed** plays an 8K VR180 clip the script makes
  itself (once, a few minutes; never one of your videos; on Windows without
  FFmpeg, with the app's own libmpv, so nothing more is installed) with the
  flat VR view on, and says which layout the app found ("VR180 side by side"), the
  decoder, how many of the clip's 60 frames a second the window drew and
  how many were dropped, and how long a turn of the view (J, L, I, K)
  takes: paused, from the key press to the turned picture on screen (the
  middle and the slowest of 8), and the frames drawn and dropped while
  turning as it plays. These are reported, not judged; the full report is
  in `dist/vr-speed/vr-speed.md`. It fails only if the app couldn't play the
  clip in its flat view, or if no clip could be made ("NOT MEASURED").
- If the window-size test crashes on the Mac, the script saves the crash
  report and a second run's backtrace in `dist/`; attach those files too. For
  that second run macOS may ask for your password (to let the debugger
  attach); type it, or press Cancel, and only the backtrace is missing.

## Building a branch that isn't merged yet

To try a pull request's code before it is merged, give its branch name. The
branch is put in `work/` inside the project folder; your own folder stays as
it is.

```sh
scripts/local/build-macos.sh --branch BRANCH-NAME      # Mac
```

```powershell
powershell -ExecutionPolicy Bypass -File scripts\local\build-windows.ps1 -Branch BRANCH-NAME   # Windows
```

Put the branch's name, as the pull request on GitHub shows it, in place of
`BRANCH-NAME`.

A branch that doesn't have the installer files yet is still built and tested;
the installer steps then show SKIPPED.

## Other options

| Mac | Windows | What it does |
|---|---|---|
| `--clean` | `-Clean` | Start the build from scratch (keeps the downloads: Qt, libmpv) |
| `--skip-formats` | `-SkipFormats` | Leave out the format test (saves 3–5 minutes) |
| | `-Install` | Install the new build for you at the end |
| | `-Engine own -EngineArchive FILE.7z -EngineSha256 SHA` | Build with Video Player's own playback engine, which has the fix for skips in Dahua camera files, from a package on this PC ([packaging/windows/LIBMPV.md](packaging/windows/LIBMPV.md)); the default is the ready-made one |

To free the disk space later, delete the `deps`, `build`, `stage`, `work` and
`dist` folders inside `video-player` (or the whole folder).

## What the script does, for developers

The scripts are `scripts/local/build-windows.ps1` and
`scripts/local/build-macos.sh`. They run the same steps, tools and pins the
Windows and macOS CI jobs ran before CI became Linux-only: Qt 6.10.1 through
aqtinstall (as install-qt-action did), the checksum-pinned libmpv package
(`scripts/ci/get-libmpv-windows.ps1`) on Windows, libmpv built from pinned,
checksummed sources by `packaging/macos/build-libmpv.sh` on the Mac,
`cmake --install`, Inno Setup or `packaging/macos/make-dmg.sh`, and the
installers' smoke tests (`packaging/windows/smoke-test.ps1`,
`packaging/macos/smoke-test.sh`). They add the window-size test on the real
desktop (`tst_window_size` with `VP_REQUIRE_PIXELS=1`), the format test
(`tests/formats/`) when present, the 4K decoding check
(`tests/formats/measure_decoding.py`) and the VR speed check
(`tests/formats/measure_vr.py`) when present, and on the Mac the ProRes start-up timing
(`tests/data/prores_1s.mov`). Each script's header lists its steps; `--help`
(Mac) or `Get-Help scripts\local\build-windows.ps1 -Detailed` (Windows) shows
it. See [packaging/README.md](packaging/README.md) for what the installers
contain and [BUILDING.md](BUILDING.md) for building by hand.
