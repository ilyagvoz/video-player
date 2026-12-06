# Video Player

A simple desktop video player for **Windows and macOS** that plays practically
any video or audio file. Built with Qt 6 and libmpv (mpv's engine, on FFmpeg).

What it does now:

- Opens files from **File > Open**, the command line, or by **dragging files
  onto the window**; several files play one after another.
- **Space** plays and pauses.
- **Keeps the window size you set.** Loading a file never resizes the window;
  the picture is scaled up or down to fill it.

Coming next:

- A **Fit** button that resizes the window so the video fills as much of the
  screen as possible with no black bars, and remembering the window size
  between launches.
- Playlists (whole folders, a visible list), a seek bar, volume.

## Install

CI builds an installer for each system on every pull request (on GitHub:
Actions > the run > Artifacts):

- **Windows 10/11**: `VideoPlayer-<version>-windows-x64-setup.exe`. Start menu
  shortcut, optional desktop shortcut, uninstaller, and the app appears in
  **Open with** for video and audio files without becoming the default app.
- **macOS 13 or later, Apple Silicon or Intel**: `VideoPlayer-<version>-macos.dmg`.
  Open it and drag **Video Player** to **Applications**.

The installers are not signed (signing costs money), so the first launch
needs one extra step:

- **Windows**: on "Windows protected your PC", click **More info**, then
  **Run anyway**.
- **macOS 15 and later**: open the app once, click **Done**, then go to
  **System Settings > Privacy & Security** and click **Open Anyway** next to
  "Video Player". **macOS 13 and 14**: Control-click the app, choose
  **Open**, then **Open**.

After that it opens normally. Signing the installers would remove these
warnings. Details, and how the installers are built: [packaging/README.md](packaging/README.md).

## Build

See [BUILDING.md](BUILDING.md). Short version, once Qt 6 and libmpv are installed:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

## Code layout

| Folder | What lives there |
|---|---|
| `src/player/` | `MpvPlayer`: the libmpv wrapper (load, play/pause, seek, volume; signals for video size, duration, position, end of file, errors). `MpvVideoWidget`: draws mpv's video in an OpenGL widget. |
| `src/ui/` | `MainWindow` (menus, drag and drop, wiring) and `ControlBar` (the controls under the video). |
| `src/sizing/` | Window-size rules as pure functions, so they can be unit-tested (placeholder for now). |
| `src/playlist/` | `Playlist`: the ordered list of files and the current one. |
| `tests/` | Qt Test programs and tiny sample media. |
| `scripts/ci/` | Build helpers (getting libmpv on Windows). |
| `packaging/` | Installers: Inno Setup script (Windows), libmpv build for older Macs and .dmg scripts (macOS), smoke tests. |

`src/player`, `src/sizing` and `src/playlist` build into the `vp_core`
library, which has no widgets, so tests link it without a display.
