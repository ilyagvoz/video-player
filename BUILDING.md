# Building Video Player

Video Player is C++17 + Qt 6 (Widgets) + libmpv, built with CMake.

| Need | Version |
|---|---|
| CMake | 3.21 or newer |
| C++ compiler | MSVC 2022, Apple Clang (Xcode 15+), GCC 11+ or Clang 14+ |
| Qt | 6.4 or newer: Core, Gui, Widgets, OpenGL, OpenGLWidgets (Test for the tests). CI uses 6.10.1 on Windows and macOS (macOS 26 needs 6.9.2 or newer). |
| libmpv | mpv 0.33 or newer (client API 1.108) |
| Ninja | recommended generator on every OS |

## Where libmpv comes from

libmpv is mpv's playback engine, on top of FFmpeg. It is what lets the player
open practically any video or audio format.

| OS | Source | How the build finds it |
|---|---|---|
| Windows x64 | `mpv-dev-x86_64-<date>-git-<hash>.7z` from [shinchiro/mpv-winbuild-cmake](https://github.com/shinchiro/mpv-winbuild-cmake/releases), the builds mpv.io links to. One self-contained `libmpv-2.dll` with FFmpeg and all codecs inside. | `scripts/ci/get-libmpv-windows.ps1` downloads it and generates `mpv.lib` for MSVC; pass `-DMPV_DIR=<folder>` to CMake. |
| macOS | Homebrew: `brew install mpv` | Homebrew's prefix (pkg-config is not needed: Homebrew's `mpv.pc` names keg-only packages and often fails) |
| Linux | distribution package, e.g. `apt install libmpv-dev` | pkg-config, else the usual system paths |

The Windows package is pinned to one build and checked by its SHA-256, so
every build uses exactly the same DLL and a changed or tampered download
stops the build. Both values are at the top of
`scripts/ci/get-libmpv-windows.ps1` (`$PinnedAsset`, `$PinnedSha256`). CI
caches the unpacked package per asset name and checksum.

### Moving the pin to a newer libmpv

Upstream deletes old releases after a while; once the pinned one is gone, the
Windows build fails at the download (a cached copy keeps CI going for up to
a week). To move to a newer build:

1. From a Developer PowerShell, run
   `pwsh scripts/ci/get-libmpv-windows.ps1 -Latest -Dest deps/mpv-new`.
   It downloads the newest `mpv-dev-x86_64-…` package and prints the line to
   paste, with its name and SHA-256. (Or download the `.7z` from the releases
   page and run `Get-FileHash -Algorithm SHA256` / `sha256sum` on it.)
2. Put the new name and checksum in `$PinnedAsset` and `$PinnedSha256`.
3. Push a branch and let the Windows job build and test it before merging.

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

## macOS (Apple Silicon or Intel)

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

Linux is built for quick checks; Windows and macOS are the targets.

## Tests

`ctest` runs four Qt Test programs. They need no display:

- `tst_player` drives the real libmpv headless (no window, no sound) on small
  files in `tests/data`: loading, H.264/AAC/Opus decoding, the video size
  (including rotated video), duration, pause, seek, volume, end of file and
  errors for broken or missing files.
- `tst_playlist`: the playlist (order, auto-advance, next/previous, insert,
  remove, drag to reorder, the current entry through all of these) and
  opening folders (media files only, natural order "2" before "10",
  subfolders, hidden files, folder links that loop).
- `tst_sizing`: placeholder for the window-size rules.
- `tst_playback`: how a decoder and drawing mode are chosen
  (`src/player/PlaybackPolicy.h`): the hardware-decoder failure detector on
  the log GitHub's Mac produced, the remembered-codec list and its expiry,
  software OpenGL detection, and that the options reach a real libmpv.

With `-DVP_APP_QUIT_TEST=ON`, `ctest` also runs `app_quit_clean`: the app
itself plays a short clip with `--exit-on-end` and must exit with code 0. It
opens a real window, so it needs a display (on Linux, run ctest under
`xvfb-run`), and it is most useful in a Debug build, where Qt's asserts turn a
teardown fault into a failure. CI runs it that way in the "Linux debug" job.

A fourth, `tst_window`, drives the real window: opening a folder, dropping
files on the window and on the playlist panel, the keyboard shortcuts, the
seek bar, the controls fading, deleting the playing item, the remembered
volume, and that loading files never resizes the window. It needs a display
and OpenGL, so it is built only with `-DVP_UI_TESTS=ON`; on Linux run it
under a virtual display:

```sh
sudo apt install xvfb libgl1-mesa-dri    # Linux only
cmake -S . -B build -G Ninja -DVP_UI_TESTS=ON
cmake --build build
xvfb-run -a ctest --test-dir build --output-on-failure   # plain ctest on Windows/macOS
```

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

## Continuous integration

`.github/workflows/ci.yml` builds and runs the tests on every pull request and
on pushes to `main`:

| Job | Machine | Qt | libmpv |
|---|---|---|---|
| Linux | ubuntu-latest | apt (6.4 on 24.04) | apt |
| Linux debug | ubuntu-latest, Debug build, Xvfb, also runs `app_quit_clean` | apt | apt |
| macOS | macos-latest (Apple Silicon) | install-qt-action 6.10.1, cached | Homebrew |
| Windows | windows-latest, MSVC 2022 | install-qt-action 6.10.1, cached | shinchiro package, pinned by SHA-256, cached |

The Linux job also builds and runs the window test (`tst_window`) under
`xvfb-run`, with Mesa's software OpenGL.

There is no Intel macOS job: in a private repository GitHub bills macOS
minutes at 10 times the Linux rate (Windows at 2 times), so every macOS job
uses up the free monthly minutes fast. An Intel job can be added to the matrix
later (`macos-15-intel`) if it is needed.

## Shipping notes (for the installer work)

- **Windows**: ship `libmpv-2.dll` next to `VideoPlayer.exe` and run
  `windeployqt` for Qt. libmpv needs nothing else.
- **macOS**: `macdeployqt build/bin/VideoPlayer.app` copies Qt and also the
  Homebrew dylibs libmpv pulls in (FFmpeg etc.); check the result with
  `otool -L`. Homebrew bottles are built for the macOS version of the machine
  that installs them, so an app built on `macos-latest` may not start on older
  macOS releases; a self-built or prebuilt libmpv with a lower deployment
  target fixes that if older Macs matter.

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
- A codec whose hardware decoder failed before showing a single frame is
  remembered (settings group `hwdecFailed`) and decoded in software at once
  for 14 days, or until the app version changes; then hardware is tried
  again. The app logs a line when it remembers one. A damaged frame in the
  middle of a file never counts.

`VP_MPV_LOG=v` shows mpv's choice ("Using hardware decoding (...)" or
"Using software decoding", and "codec ... is not on whitelist" for a
remembered codec).
