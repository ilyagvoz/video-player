# Building Video Player

Video Player is C++17 + Qt 6 (Widgets) + libmpv, built with CMake.

| Need | Version |
|---|---|
| CMake | 3.21 or newer |
| C++ compiler | MSVC 2022, Apple Clang (Xcode 15+, or just its command line tools: Qt needs the Xcode app only to build Qt itself), GCC 11+ or Clang 14+ |
| Qt | 6.4 or newer: Core, Gui, Widgets, OpenGL, OpenGLWidgets (Test for the tests). The Windows and macOS installers use 6.10.1 (macOS 26 needs 6.9.2 or newer). |
| libmpv | mpv 0.33 or newer (client API 1.108) |
| Ninja | recommended generator on every OS |

## Where libmpv comes from

libmpv is mpv's playback engine, on top of FFmpeg. It is what lets the player
open practically any video or audio format.

| OS | Source | How the build finds it |
|---|---|---|
| Windows x64 | `mpv-dev-x86_64-<date>-git-<hash>.7z` from [shinchiro/mpv-winbuild-cmake](https://github.com/shinchiro/mpv-winbuild-cmake/releases), the builds mpv.io links to. One self-contained `libmpv-2.dll` with FFmpeg and all codecs inside. | `scripts/ci/get-libmpv-windows.ps1` downloads it and generates `mpv.lib` for MSVC; pass `-DMPV_DIR=<folder>` to CMake. |
| Windows x64, opt-in | Video Player's own build, `packaging/windows/build-libmpv.sh` on Linux: the Mac's recipe and FFmpeg fixes, one self-contained `libmpv-2.dll` ([packaging/windows/LIBMPV.md](packaging/windows/LIBMPV.md)) | `get-libmpv-windows.ps1 -Engine own` (`build-windows.ps1 -Engine own`), pinned by SHA-256 like the default |
| macOS (for development) | Homebrew: `brew install mpv` | Homebrew's prefix (pkg-config is not needed: Homebrew's `mpv.pc` names keg-only packages and often fails) |
| macOS (for the .dmg) | built from source for macOS 13+ by `packaging/macos/build-libmpv.sh`: one self-contained `libmpv.2.dylib` for Apple Silicon | `-DMPV_DIR=<out>/universal` |
| Linux | distribution package, e.g. `apt install libmpv-dev` | pkg-config, else the usual system paths |

The Mac's FFmpeg carries Video Player's own fixes, applied by
`build-libmpv.sh` ([packaging/ffmpeg-patches](packaging/ffmpeg-patches/README.md):
what each fixes, and how to check them after an FFmpeg bump). The default
Windows package is ready-made, so they don't reach it; Video Player's own
Windows engine (opt-in until it is published as a download) has them.
Linux uses the system's FFmpeg.

The Mac's libplacebo carries fixes too, backported from libplacebo's own
later code ([packaging/libplacebo-patches](packaging/libplacebo-patches/README.md)):
without them every scaler but bilinear fails on hardware-decoded video,
whose frames reach libplacebo as rectangle textures. They are for the Mac
alone; no Windows engine needs them.

The Windows package is pinned to one build and checked by its SHA-256, so
every build uses exactly the same DLL and a changed or tampered download
stops the build. Both values are at the top of
`scripts/ci/get-libmpv-windows.ps1` (`$PinnedAsset`, `$PinnedSha256`).

### Moving the pin to a newer libmpv

Upstream deletes old releases after a while; once the pinned one is gone, the
Windows build fails at the download. To move to a newer build:

1. From a Developer PowerShell, run
   `pwsh scripts/ci/get-libmpv-windows.ps1 -Latest -Dest deps/mpv-new`.
   It downloads the newest `mpv-dev-x86_64-…` package and prints the line to
   paste, with its name and SHA-256. (Or download the `.7z` from the releases
   page and run `Get-FileHash -Algorithm SHA256` / `sha256sum` on it.)
2. Put the new name and checksum in `$PinnedAsset` and `$PinnedSha256`.
3. Update the third-party notices for the new package
   ([`packaging/third-party/README.md`](packaging/third-party/README.md),
   "After a version bump"); CI's notices check fails until then.
4. Build, test and make the installer on Windows before merging (CI has no
   Windows job).

To try another package without editing the script, set `MPV_DEV_ASSET` and
`MPV_DEV_SHA256` (or pass `-Asset` and `-Sha256`).

## Windows (MSVC)

From a **Developer PowerShell for VS 2022** (so `cl`, `lib` and `dumpbin` are on PATH):

```powershell
# Qt: e.g. the Qt online installer, or: pip install aqtinstall; aqt install-qt windows desktop 6.10.1 win64_msvc2022_64
pwsh scripts/ci/get-libmpv-windows.ps1 -Dest deps/mpv
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release `
      -DCMAKE_PREFIX_PATH=C:/Qt/6.10.1/msvc2022_64 -DMPV_DIR="$PWD/deps/mpv"
cmake --build build
ctest --test-dir build --output-on-failure
```

The build copies `libmpv-2.dll` into `build/bin`, next to every executable. To
run the app from there, Qt's DLLs must be on PATH (or run `windeployqt` on it).

## macOS (Apple Silicon)

```sh
brew install mpv pkgconf ninja qt     # or Qt from the online installer / aqtinstall
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
open build/bin/VideoPlayer.app --args /path/to/video.mkv
```

If Qt is not Homebrew's, add `-DCMAKE_PREFIX_PATH=<Qt>/6.10.1/macos`.

## Linux (Ubuntu 24.04)

```sh
sudo apt install qt6-base-dev libqt6opengl6-dev libgl-dev libmpv-dev ninja-build
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
./build/bin/VideoPlayer video.mp4
```

This build uses the distribution's Qt and libmpv, and is for work on the code.
The Linux download is built another way, with its own:
[packaging/README.md](packaging/README.md#linux).

## Tests

`scripts/local/test.ps1` (Windows) and `scripts/local/test.sh` (Linux, macOS)
build and run a lite set in seconds, or everything with `-Full` or `--full`.
`scripts/local/linux.sh` runs `test.sh` as Linux CI does (Ubuntu 24.04, in
Docker) from a Mac or any machine with Docker, with the same arguments.
[CLAUDE.md](CLAUDE.md) says when to use which.

`ctest` runs four Qt Test programs. They need no display:

- `tst_player` drives the real libmpv headless (no window, no sound) on small
  files in `tests/data`: loading, H.264/AAC/Opus decoding, the video size
  (including rotated video), duration, pause, seek, volume, end of file and
  errors for broken or missing files.
- `tst_playlist`: the playlist (order, auto-advance, next/previous, insert,
  remove, drag to reorder, the current entry through all of these) and
  opening folders (media files only, natural order "2" before "10",
  subfolders, hidden files, folder links that loop), the loose files of
  a drop sorted by name while folders keep their place, and files added to
  a list sorted biggest first taking their place by name among those of
  their size, the current entry and the one after it unchanged.
- `tst_sizing`: the window-size rules (docs/sizing.md) as pure functions:
  the picture inside a kept window size, mpv's exact picture rectangle
  (checked against the real mpv), the Fit button's bar-free size on many
  screens and scalings, and the remembered placement after monitors change.
- `tst_single_instance`: one window for all opens (`src/instance`): a later
  start hands its files to the running app in order and is told to exit;
  starts that race each other (Explorer starts the app once per selected
  file) end with one window that gets every file; a lock or socket left by
  a crash doesn't block the next start; a hung app doesn't stop a start;
  a first start that is still building its window (seconds, on a slow PC)
  answers the others at once, so they don't open windows of their own (for
  its first 30 s only, so one stuck before its window stops taking files); a
  start that gave up waiting never has its file played twice; a player run
  by another user account is never handed files.
- `installer_file_types` (Python): what the Windows installer script and
  the macOS Info.plist register, generated as a Windows or macOS build
  would (`cmake/FileTypes.cmake`): every format of the format test under
  "Open with", no default app taken over, everything removed on uninstall.
- `tst_keep_awake`: the screen stays on while a video plays and sleeps
  again on pause, stop, the end, a failed file, sound alone and close
  (`src/power`, [docs/keep-awake.md](docs/keep-awake.md)), on a real
  headless player, plus the system's own record of the request on Windows
  and macOS. On Linux `tst_keep_awake_dbus` checks the D-Bus screen-saver
  calls against a stand-in on a bus of its own (needs `dbus-run-session`).
- `tst_playback`: how a decoder and drawing mode are chosen
  (`src/player/PlaybackPolicy.h`): the hardware-decoder failure detector on
  the log GitHub's Mac produced, the remembered-codec list and its expiry,
  software OpenGL detection, and that the options reach a real libmpv.

With `-DVP_APP_QUIT_TEST=ON`, `ctest` also runs `app_quit_clean`: the app
itself plays a short clip with `--exit-on-end` and must exit with code 0. It
opens a real window, so it needs a display (on Linux, run ctest under
`xvfb-run`), and it is most useful in a Debug build, where Qt's asserts turn a
teardown fault into a failure. CI runs it that way in its Linux job. With
Python 3 it also runs `app_quit_during_count` (`tests/tools/quit_during_count.py`):
the app quits while it still counts an MP3's length in the background (the
count made slow on purpose with `VP_TEST_COUNT_PAUSE_US`, 23 s in full) and
must exit within 5 s of the file's end, saying it stopped the count. An app
from before `VP_TEST_COUNT_PAUSE_US` (no "Length counts:" line) fails first
as "too old for this step", not as a slow or broken quit. The Mac
build script runs the same script on the app from its disk image, and the PC
check kit has the same step.

On Linux, with Python 3, it also runs `app_close_with_drive_silent`,
`app_quit_with_drive_silent` and `app_quit_with_count_stuck`
(`tests/tools/close_with_drive_silent.py`): the app's film, or the count of
an MP3's length, stops getting answers from its drive, as when a network
share's server goes silent, and closing the window, or quitting, must still
end the app within 1 s, exit code 0, with the window's size saved. The silent
drive is a stand-in, `tests/tools/silent_drive.cpp`, loaded with `LD_PRELOAD`:
from a given byte on, reads of one file wait for ever.

More drive the real window. They need a display and OpenGL, so they are
built only with `-DVP_UI_TESTS=ON`:

- `tst_window`: opening a folder, dropping files on the window and on the
  playlist panel, the keyboard shortcuts, the seek bar and volume clicks, the
  controls fading, deleting the playing item, the remembered volume, dropped
  files in name order (also among files of one size dropped on a list that
  plays, with no new start of the file playing), play/previous/next staying in narrow windows, the
  About box and Qt's file dialog reading in light and dark mode (with the
  app's stylesheet loaded), that loading files never resizes the window,
  and the first-use fixes: the end of the list held on its last frame, the
  "Play now" / "Add to playlist" drop halves, exact 5 s seeks, F / F11 /
  Alt+Enter for fullscreen and W for Fit, "2 of 8 · name", the volume
  message, and Undo after clearing the playlist.
- `tst_window_size`: the window-size rules in the real window. Videos of
  other sizes and shapes (4K, tiny, portrait, 2.39:1, rotated, tall-pixel
  DVD, audio) never change the window, and mpv draws each picture exactly
  where the rules say; the size and place the user gave the window, or the
  one Fit gave it, come back after a restart; the Fit button (and W, and from
  full screen) gives a window as large as the screen allows, and in the
  pixels mpv drew there is no black row or column at any edge (solid-colour
  clips, so a bar would show). Where mpv draws nothing (no usable OpenGL),
  the pixel checks are skipped with a warning; set `VP_REQUIRE_PIXELS=1` to
  make that a failure, as CI does.
- `tst_open_files`: files from outside the window (`src/ui/ExternalOpen`):
  macOS's open events from Finder, files a later start hands over, and the
  launch's own files. Into an empty window they become the playlist:
  several items, from one start or several, sorted as a drop is (by the
  app's defaults the biggest file first, by name among files of one size,
  as Explorer and Finder list them); one item plays as given. Into a
  playing one they play at once after the current file; a later start
  brings a minimised window back.
- `tst_launch`: the built app program. Several files given at launch (as
  Explorer gives the files dropped on the app's shortcut) play sorted as a
  drop is, one file as given; a second start hands its files to the open
  window and ends at once (relative paths too); several files opened
  together from Explorer (one start each, all at once) become one list in
  one window, with or without the player already open; a start after a
  crash plays as normal.
- `tst_closing` (Linux): closing the window while its film's reads wait on
  a silent network share (the stand-in above): the window closes within 1 s,
  also after Next, and with a look at newly opened files held on the share
  (`SlowDrive.h`); the size the user gave it is still saved, and the
  playback engine left to finish ends once the reads go on; with nothing
  stuck, the engine is gone with the window, as before
  (`src/player/EngineClose.h`).
- `tst_seek`: how the picture follows the arrow keys (one press, held down),
  a click on the seek bar and a drag of its handle, on a file whose
  keyframes are 20 s apart: pictures show while a key is held or the handle
  moves, every press counts and the last lands exactly, a click seeks once,
  and the bar shows where a seek goes at once. With `VP_SEEK_FILES` it
  measures any files instead ([docs/seeking.md](docs/seeking.md)).

On Linux run them under a virtual display:

```sh
sudo apt install xvfb libgl1-mesa-dri    # Linux only
cmake -S . -B build -G Ninja -DVP_UI_TESTS=ON
cmake --build build
xvfb-run -a ctest --test-dir build --output-on-failure   # plain ctest on Windows/macOS
```

Linux CI runs them faster, side by side, each window test on a virtual
display of its own, and the two long window tests as two processes each
that share out their test functions:

```sh
cmake -S . -B build -G Ninja -DVP_UI_TESTS=ON -DVP_APP_QUIT_TEST=ON \
  -DVP_TEST_OWN_DISPLAY=ON -DVP_TEST_SHARDS=2
cmake --build build
ctest --test-dir build --output-on-failure -j 12   # no xvfb-run: each test starts its own
```

`tests/tools/with-xvfb.sh` starts the display for one test, and
`tests/tools/qtest-shard.sh` runs every N-th test function of a program, with
a home folder of its own so the shares' saved settings stay apart.

A bare virtual display has no window manager, so the window has no title bar
and full screen changes nothing. To try the window-size rules with both, and
at 150 % scaling, run `tst_window_size` under openbox
(`sudo apt install openbox`):

```sh
QT_SCALE_FACTOR=1.5 xvfb-run -a -s "-screen 0 1920x1080x24" \
  sh -c 'openbox --sm-disable & sleep 2; exec ./build/bin/tst_window_size'
```

With `-DVP_TEST_OWN_DISPLAY=ON`, ctest does this itself for a few cases at
125, 150, 175 and 200 % (`tst_window_size_at_1.25x` to `_at_2x`, under
openbox if it is installed, checking the screen's own pixels): what CI runs.

On Windows and macOS, `tst_window_size` runs on the real desktop (title bar,
taskbar or Dock): `ctest --test-dir build -V -R tst_window_size`.
`tst_window` depends on keyboard focus and is meant for Linux.

For a scripted run of the app itself, `--exit-on-end` quits after the last
file (exit code 1 if any failed) and prints one `Playing n/N: <file>` line per
file; `--mpv-option=ao=null` silences it. A folder on the command line plays
all its media:

```sh
./build/bin/VideoPlayer --exit-on-end --mpv-option=ao=null ~/Videos/samples
```

On Windows the app is a GUI program: start it with
`Start-Process -Wait -PassThru` to get its exit code, and read the
`Playing` lines with a debug-output viewer (they go to the debugger, not the
console).

### When a test crashes (Linux)

Every Qt Test program on Linux carries a crash report of its own
(`tests/CrashReport.cpp`; nothing runs until a crash). On SIGSEGV, SIGBUS,
SIGILL, SIGFPE or SIGABRT in any thread (an `abort()`, a failed assert,
`qFatal` and Qt Test's own time-out included) it prints, after Qt's
`Received signal` line with the test function's name (that line comes only
while tests run, inside `QTest::qExec`):

```
=== Crash report: signal 11 (SIGSEGV) in thread 8525 "Thread (pooled)" (not the main thread, which is 8524), address 0x0 ===
--- Stack of the thread that crashed, taken in that thread ---
...one line per frame: module(function+offset)[address]...
--- gdb: thread 8525, the one that crashed ---
...the same stack with names and lines...
--- gdb: every thread ---
...
=== End of crash report ===
```

The first stack is taken inside the crashing thread before anything else
runs, so it is that thread's own, even when the crash is on one of mpv's
threads or a thread pool's: start there. Qt's own report, which this
replaces (it sets `QTEST_DISABLE_STACK_DUMP=1` unless that is already set),
started gdb while the other threads ran on, so it showed where the main
thread had got to; when the main thread finished the tests meanwhile, the
crash was lost and the program passed.

One exception: on Qt Test's time-out ("Test function timed out") the
crashing thread is Qt's "QtTest Watchdog", and where the test waited is in
the main thread's stack in the gdb part.

The gdb parts come where `gdb` is installed (`sudo apt install gdb`; they
take about a second, 30 s at most). Under ctest or a script the whole
program is stopped for them, so no thread moves on, and let go afterwards.
Run by hand from an interactive shell it is not stopped (the shell would
report it as "Stopped"): the other threads may run on while gdb starts, but
none can end the program before the report does. Without gdb (GitHub's
Ubuntu runner has none), the report names the crashing thread's frames in
the test program's own file (the test and the app code linked into it) with
function, file and line, by `addr2line`, which comes with the compiler; for
a library frame, `addr2line -Cfipe MODULE OFFSET` on the same build. Either way the program then ends with the crash's own signal,
as before (exit status, ctest's result, and a core dump where enabled).

Set the environment variable `VP_CRASH_REPORT=0` when running a test to
turn the report off, leaving Qt's own.

## Continuous integration

GitHub Actions runs Linux only, and each workflow run stays within 4
minutes: `.github/workflows/ci.yml` is one Linux job that checks the notices,
makes one Debug build and runs every test, including `app_quit_clean` and the
window tests (`tst_window`, `tst_window_size`, with `VP_REQUIRE_PIXELS=1`) under
`xvfb-run` with Mesa's software OpenGL. Qt and
libmpv come from apt (Qt 6.4 on Ubuntu 24.04); apt packages and ccache
are cached. No macOS or Windows runner is used: those builds, the installers
and their smoke tests run on the owner's own computers
([packaging/README.md](packaging/README.md)). [docs/ci.md](docs/ci.md) has
the rule and the measured time of each step.

## Installers

To build, install and test both installers with one command on your own
Windows PC or Mac, see
[BUILDING-ON-YOUR-COMPUTER.md](BUILDING-ON-YOUR-COMPUTER.md).

`cmake --install build --prefix "$PWD/stage"` gathers the app with everything
it needs (Qt through windeployqt or macdeployqt, libmpv, on Windows the MSVC
runtime). The Windows installer (Inno Setup) and the macOS .dmg are made from
that folder. How, and what each one does: [packaging/README.md](packaging/README.md).
That deploy step needs Qt 6.5 or newer; `-DVP_QT_DEPLOY=OFF` skips it, for a
build that copies Qt itself, like the Windows test build made on Linux
(`scripts/wine/build-and-test.sh`, which builds the installer and tests it
under Wine; `scripts/wine/run.sh` runs the installed app, or another Windows
program, by hand afterwards with that script's Wine prefix and fonts, which
plain `wine` doesn't: see `scripts/wine/fonts.sh`).

**Per-user installs aren't checked under Wine.** The installer installs for
the current user by default (`PrivilegesRequired=lowest`), into
`DefaultDirName={autopf}\Video Player`, which Inno Setup turns into
`{userpf}`, the user's own Programs folder (`%LOCALAPPDATA%\Programs`),
by asking Windows for `FOLDERID_UserProgramFiles`; it does so even when
`/DIR` names another folder. Windows has had that folder since Windows 7.
Wine had it only from 10.14 on: Ubuntu 24.04's Wine 9.0 and 26.04's
Wine 10.0 still answer `E_INVALIDARG` (`0x80070057`), so a `/CURRENTUSER`
install there stops with "Failed to expand shell folder constant
"autopf"" before it copies anything, while `/ALLUSERS` works. So
`scripts/wine/check-wine.py` and `check-upgrade.py` try `/CURRENTUSER`
first and fall back to `/ALLUSERS` (noting it) on that one error only;
on a Wine of 10.14 or newer they check the per-user install as it is.
The per-user install itself is checked on the owner's PC, where the smoke
test of `scripts/local/build-windows.ps1` installs with `/CURRENTUSER`.

## How the video is drawn, and why

`MpvVideoWidget` uses libmpv's **render API** on OpenGL inside a
`QOpenGLWidget`, not mpv's `wid` window embedding. `wid` embedding does not
work from libmpv on macOS and is fragile on Wayland, while the render API
behaves the same on Windows, macOS and Linux, leaves Qt in charge of the
window (keyboard, drag and drop, overlays), and lets Qt widgets draw over the
video. mpv scales the picture to the widget with its aspect ratio kept, which
is what keeps the window size independent of the video's resolution. On
macOS the app asks for an OpenGL 3.2 core profile, which mpv needs there.

## Developer options

| Option | Effect |
|---|---|
| `--exit-on-end` | Quit after the last file; exit code 1 if any file could not be played. For scripted runs. |
| `--mpv-option name=value` | Set any mpv property before playback, e.g. `ao=null` (no sound device) or `gpu-dumb-mode=yes`. Repeatable. |
| `VP_MPV_LOG=v` | Environment variable: show mpv's log at that level (`info`, `v`, `debug`). Default `warn`. |
| `VP_SETTINGS_DIR=<folder>` | Environment variable: keep this run's settings (window size and place, volume, decoder notes) in `<folder>/VideoPlayer/Video Player.ini` instead of your own copy's (the registry, the Mac's preferences, `~/.config`). Every test and script that starts the app sets it, so a test run never changes what your own player remembers; `tst_launch` checks that. |

On machines with only software OpenGL (CI VMs, containers with Mesa
llvmpipe, a Mac VM's "Apple Software Renderer"), mpv's full GPU pipeline
sometimes draws a black or misshapen picture; standalone mpv does the same
there. The app now detects such a renderer by its name and turns on mpv's
`gpu-dumb-mode` itself (it prints a line saying so). Real GPUs are not
affected.

## Hardware decoding, and when it fails

The app asks mpv for hardware decoding (`hwdec=auto-safe`; on macOS
`hwdec=videotoolbox`). A hardware decoder can fail on a file; GitHub's
virtual Macs failed every ProRes frame, and each failure cost about 2 s. So:

- mpv gives up on the hardware decoder after its **first** failed frame
  (`hwdec-software-fallback=yes`, mpv's default is 3) and decodes the same
  frames again in software, so nothing is lost.
- On macOS only VideoToolbox's direct mode is tried: its copy mode runs the
  same decoder and fails the same way.
- A codec whose hardware decoder failed before showing a single frame on
  **two different files** is remembered (settings group
  `hwdecSoftwareOnly`) and decoded in software at once for 14 days, or
  until the app version changes; then hardware is tried again. One failure
  alone is only noted (group `hwdecSuspect`, the file kept as a short hash,
  not its name): a damaged file fails its first frame just as a broken
  decoder does, so one bad file must not slow every later film of its
  format. A file is known by its real path (links followed, case ignored
  on Windows and on a Mac disk that ignores case, and on Windows long names
  and a network drive's share path), so the same file opened another way is not a second file;
  a copy is. A file of that codec that the hardware decoder shows fine
  forgets the note. Each file that fails still plays, in software. The app
  logs a line for each failure and when it remembers a codec. A damaged
  frame in the middle of a file never counts. The list kept before this
  rule (group `hwdecFailed`, where one failure was enough) is deleted at
  start.

What these settings give with the app's drawing path (mpv's render API on
the app's own OpenGL context), from mpv's source:

- **Windows:** `d3d11va` and `dxva2` without copying need an ANGLE/EGL or
  Direct3D context, or the `WGL_NV_DX_interop` extension in the extension
  list, which mpv's render API never sees, so mpv skips them. `auto-safe`
  then takes `nvdec` (direct, through CUDA's OpenGL interop) on an NVIDIA
  card, and `d3d11va-copy` (the graphics chip decodes, the picture is copied
  back) on any other chip. Both are hardware decoding.
- **macOS:** `videotoolbox` maps the decoded picture straight into OpenGL;
  it needs OpenGL 3.0 or newer, which the 3.2 core profile set in
  `src/main.cpp` provides.
- **Linux:** `vaapi` without copying needs EGL; on X11 the app's context is
  GLX, so `auto-safe` takes `vaapi-copy` or `nvdec`.
- Where no hardware decoder exists or works, mpv decodes in software (CI's
  machines, which have no graphics chip; `app_hevc_decodes` plays a 10-bit
  HEVC clip there).

The app logs the decoder of each file: `[player] video decoder: software`
or `... hardware (d3d11va-copy)`. The local build scripts' "4K decoding"
step (`tests/formats/measure_decoding.py`) plays 4K HEVC 10-bit and AV1
clips with the app's settings and with `hwdec=no`, and reports the decoder,
the processor time and the dropped frames of each; then 4K 60 fps HEVC
10-bit and 1080p 120 fps H.264 clips, once each with the app's settings,
with their dropped frames out of their frames, the decoding path (copied
back to memory for `-copy` decoders) and the main screen's refresh rate
(asked of the system: mpv's `display-fps` is unknown with `vo=libmpv`). The format
test's table shows each clip's decoder too.

`VP_MPV_LOG=v` shows mpv's choice ("Using hardware decoding (...)" or
"Using software decoding", and "codec ... is not on whitelist" for a
remembered codec).
