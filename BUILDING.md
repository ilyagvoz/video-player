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
| macOS (for development) | Homebrew: `brew install mpv` | Homebrew's prefix (pkg-config is not needed: Homebrew's `mpv.pc` names keg-only packages and often fails) |
| macOS (for the .dmg, and in CI) | built from source for macOS 13+ by `packaging/macos/build-libmpv.sh`: one self-contained `libmpv.2.dylib` per architecture, joined into a universal one | `-DMPV_DIR=<out>/universal` |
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
3. Update the third-party notices for the new package
   ([`packaging/third-party/README.md`](packaging/third-party/README.md),
   "After a version bump"); CI's notices check fails until then.
4. Push a branch and let the Windows job build and test it before merging.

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
- `tst_playlist`: the playlist (order, auto-advance, next/previous, insert,
  remove, drag to reorder, the current entry through all of these) and
  opening folders (media files only, natural order "2" before "10",
  subfolders, hidden files, folder links that loop).
- `tst_sizing`: placeholder for the window-size rules.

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

`.github/workflows/ci.yml` builds and runs the tests. To save Actions
minutes, not every job runs on every push: Linux always; Windows and the
first macOS job on pull requests into `main` that aren't drafts, on `main`
and by hand; the macOS 15 jobs when `packaging/macos/` changes or by hand.
[docs/ci.md](docs/ci.md) has the rules and how to run more.

| Job | Machine | Qt | libmpv |
|---|---|---|---|
| Linux | ubuntu-latest | apt (6.4 on 24.04) | apt |
| Linux debug | ubuntu-latest, Debug build, Xvfb, also runs `app_quit_clean` | apt | apt |
| macOS | macos-latest (Apple Silicon), builds a universal app and the .dmg, smoke-tests it (also its Intel half, under Rosetta) | install-qt-action 6.10.1, cached | built from source for macOS 13+, cached |
| macOS 15, Apple Silicon / Intel | macos-15 and macos-15-intel: install the .dmg built above and play sample files | (in the .dmg) | (in the .dmg) |
| Windows | windows-latest, MSVC 2022, builds the installer, smoke-tests install, playback and uninstall | install-qt-action 6.10.1, cached | shinchiro package, pinned by SHA-256, cached |

The Linux job also builds and runs the window test (`tst_window`) under
`xvfb-run`, with Mesa's software OpenGL.

The installers are kept as artifacts of each run that builds them; see
[packaging/README.md](packaging/README.md). In a private repository GitHub
bills macOS minutes at 10 times the Linux rate (Windows at 2 times), and
rounds each job up to a whole minute. The
macOS jobs take a few minutes each once the libmpv build is cached; a change
to `build-libmpv.sh` rebuilds only the libraries it touches (about 5 minutes
per architecture for all of them).

## Installers

`cmake --install build --prefix "$PWD/stage"` gathers the app with everything
it needs (Qt through windeployqt or macdeployqt, libmpv, on Windows the MSVC
runtime). The Windows installer (Inno Setup) and the macOS .dmg are made from
that folder. How, and what each one does: [packaging/README.md](packaging/README.md).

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
