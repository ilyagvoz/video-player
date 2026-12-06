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

`ctest` runs three Qt Test programs. They need no display:

- `tst_player` drives the real libmpv headless (no window, no sound) on small
  files in `tests/data`: loading, H.264/AAC/Opus decoding, the video size
  (including rotated video), duration, pause, seek, volume, end of file and
  errors for broken or missing files.
- `tst_playlist`: playlist order and navigation.
- `tst_sizing`: placeholder for the window-size rules.

With `-DVP_APP_QUIT_TEST=ON`, `ctest` also runs `app_quit_clean`: the app
itself plays a short clip with `--exit-on-end` and must exit with code 0. It
opens a real window, so it needs a display (on Linux, run ctest under
`xvfb-run`), and it is most useful in a Debug build, where Qt's asserts turn a
teardown fault into a failure. CI runs it that way in the "Linux debug" job.

## Continuous integration

`.github/workflows/ci.yml` builds and runs the tests on every pull request and
on pushes to `main`:

| Job | Machine | Qt | libmpv |
|---|---|---|---|
| Linux | ubuntu-latest | apt (6.4 on 24.04) | apt |
| Linux debug | ubuntu-latest, Debug build, Xvfb, also runs `app_quit_clean` | apt | apt |
| macOS | macos-latest (Apple Silicon) | install-qt-action 6.10.1, cached | Homebrew |
| Windows | windows-latest, MSVC 2022 | install-qt-action 6.10.1, cached | shinchiro package, pinned by SHA-256, cached |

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
llvmpipe), mpv's full GPU pipeline sometimes draws a black picture; standalone
mpv does the same there. `--mpv-option gpu-dumb-mode=yes` renders correctly
on those machines. Real GPUs are not affected.
