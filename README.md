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
- Installers for Windows and macOS.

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

`src/player`, `src/sizing` and `src/playlist` build into the `vp_core`
library, which has no widgets, so tests link it without a display.
