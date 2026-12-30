# Video Player

A simple desktop video player for **Windows, macOS and Linux** that plays practically
any video or audio file. Built with Qt 6 and libmpv (mpv's engine, on FFmpeg).

## Opening files

Drop files or a folder on the window, or:

| | Windows (and Linux) | Mac |
|---|---|---|
| Open files | **Ctrl+O**, the start screen's **Open files…** button, or right-click the window > **Open Files…** | **Cmd+O**, the start screen's **Open files…** button, **File > Open Files…**, or Control-click (right-click) the window > **Open Files…** |
| Open a folder | **Ctrl+Shift+O**, the start screen's **Open folder…** button, or right-click > **Open Folder…** | **Cmd+Shift+O**, the start screen's **Open folder…** button, **File > Open Folder…**, or Control-click > **Open Folder…** |
| Add to the playlist | right-click > **Add to Playlist…**, or the playlist panel's **+** (Add files…) | **File > Add to Playlist…**, Control-click > **Add to Playlist…**, or the playlist panel's **+** (Add files…) |
| Add a folder to the playlist | right-click > **Add Folder to Playlist…**, or the playlist panel's folder button (Add a folder…) | **File > Add Folder to Playlist…**, Control-click > **Add Folder to Playlist…**, or the playlist panel's folder button |

On Windows the window has no menu bar: every command is in the right-click
menu, with its key beside it. On a Mac the same commands are also in the
menu bar at the top of the screen. The Open dialogs show only video and
audio files; to open a file with an unusual extension, choose **All files**
in the dialog's file-type list.

## What it does

- **Playlists without fuss.** Open a whole folder (see above, or drop it on
  the window) and every video and audio file in it, subfolders
  included, plays from the biggest file to the smallest. Open one video and
  the other videos of its folder join the list: it plays first, then the
  smaller ones. A big folder (thousands of files, or a slow network
  drive) is read in the background, and plays once all of it is read. Add
  files while something plays and they are sorted in among the files still
  to come, never above what plays (files of one size by name: "Ep 1" before
  "Ep 2" and "Ep 10"); files already in the list aren't listed twice; files
  dropped on a row of the playlist, and rows you drag, stay where you put
  them. The
  playlist panel (**P**) shows each file with its size, and what is playing; double-click to jump, drag to
  reorder, **Delete** (or right-click the file > **Remove from Playlist**) to remove. A file that can't be played stays in the
  list, dimmed with a warning mark; hold the pointer over it to see why.
- **MIDI music too.** MIDI files (.mid, .midi, .kar, .rmi) hold notes, not
  sound; the player plays them with its own synthesizer and built-in General
  MIDI instrument sounds (TimGM6mb, see
  [resources/soundfonts/README.md](resources/soundfonts/README.md)). The seek
  bar, volume and playlist work as for any audio file.
- **Tracker music.** Amiga and PC tracker modules (.mod, .xm, .it, .s3m)
  play on Windows, macOS and Linux, through libopenmpt in the playback
  engine.
- **VR videos as one flat picture.** A VR180 or 360 video plays as an
  ordinary, undistorted picture (one eye's forward view), to judge it without
  a headset. Drag the picture to look around. **V** shows the video as stored,
  and flat again; it also turns the flat view on for a VR file the player
  didn't recognise. A few rarer kinds play as stored. See
  [docs/vr.md](docs/vr.md).
- **Controls that stay out of the way.** They float over the bottom of the
  video and fade, with the pointer, after 2 seconds without movement: play,
  previous/next, a seek bar to click or drag, volume and mute, playlist and
  fullscreen.
- **Keyboard**: Space play/pause · Left/Right 5 s · Shift+Left/Right 30 s ·
  Up/Down previous/next file · Ctrl+Up/Ctrl+Down (Cmd+Up/Cmd+Down on a Mac)
  or the mouse wheel volume · M mute · N next · B back to the start of the file (in
  its first 3 seconds: the previous file) · P playlist · F, F11, Enter or
  double-click fullscreen (also Alt+Enter on Windows and Linux, Ctrl+Cmd+F
  on a Mac) · Esc leaves fullscreen · W fits the window ·
  V flat VR view on or off (J/L and I/K look around in it) · Ctrl+Q (Cmd+Q on a
  Mac) quits · on a Mac, Cmd+W closes the window and Cmd+M minimizes it ·
  F1 (Cmd+? on a Mac), or right-click > **Keyboard Shortcuts**, lists every key. Tab walks every control (Space or Return presses it), and
  screen readers name each one. The volume is remembered.
- **Media keys**: the keyboard's own play/pause, next and previous keys, a
  Mac's Touch Bar and headphone buttons work too, also with another app in
  front, once something has played. The system's media panel (Windows'
  media pop-up, a Mac's Now Playing) shows the file and has the same
  buttons (docs/media-keys.md).
- **At the end of the list** the player pauses on the last frame; Play
  starts that file again, Previous plays the one before it.
- **Dropping files on a playing video** shows two halves: "Play now" and
  "Add to playlist" (once the list has finished, one: "Play"). Added files
  are sorted into the list by size, as the half says. Dropped files that
  aren't video or audio (a photo, a text file) are left out, and the bar
  says which; a video or song saved under the wrong name or none (a
  "clip.txt", a file with no extension) plays all the same, in a folder
  too, and a download cut off part-way plays up to the cut and says it
  ended early (but some kinds just end there, and nothing in the player tells
  that they were cut: among them Ogg, Opus, WMA, raw AAC, AC-3 and DTS songs,
  and `.ts`, `.m2ts`, `.mpg`, `.flv`, `.wmv` and `.ogv` films). A copy-protected film or song (saved from a streaming
  service, bought from iTunes) can't play, and the bar says that it is
  copy-protected. Clearing the
  playlist can be undone for a few seconds.
- **Opens files the usual way**: double-click a video in Explorer or Finder
  (once you have chosen Video Player for it), use **Open with**, drop files
  or a folder on the Dock icon, or give them on the command line. There is one window: a
  file opened while the player is open plays there at once: a video from another
  folder starts a new playlist with that folder's videos, and several files opened together become one
  playlist, sorted as a drop on the window is (also files dropped on the
  player's desktop shortcut, which arrive as one command line); if any of
  them is from another folder, they start a new playlist. Files of the
  playing folder that are in the playlist already aren't listed twice: only
  the new ones join it. Of up to 64 files opened together, the one that
  would play first plays (where it is, if it was listed already); of more,
  the first new one plays, or, with none new, the first of them in the
  list. `--new-instance` opens a
  separate window.
- **The window keeps the size you give it.** Loading a file never resizes
  the window: put it on half the screen, and every video, small or huge, is
  scaled to fill that window. The window comes back at the
  same size and place the next time the player starts (moved back onto the
  screen if that monitor is gone), with the playlist open or closed as you
  left it, so the picture comes back at its size too. If you'd rather have every video as large
  as it fits, turn on "Fit Every Video Automatically" in the right-click menu
  (off by default; remembered): then, as a video starts, the window takes the
  largest size with no black bars, as if you pressed Fit. It reads the
  video's size from the file first, so the window opens at that size, or
  takes it before the first picture, rather than jumping once the video
  shows.
- **One Fit button** (or **W**) resizes the window so the video fills as much
  of the screen as possible with no black bar on any side: the window takes
  the video's exact shape, as large as the screen allows above the taskbar or
  Dock. Black bars stored inside the picture itself (a wide film in a 16:9
  frame, an old 4:3 show with black sides) are trimmed first, so the window
  fits the film, not its bars: only when you press Fit, never as a video
  starts by itself, and only bars it is sure of (black on both sides of the
  picture, beside a picture that changes through the film); anything else
  stays whole. The fitted size is then the one kept. Changed your mind? Right
  after a Fit the bar offers **Undo** for a few seconds, and until you move
  or resize the window **Ctrl+Z** (Cmd+Z) or right-click > **Undo Fit** puts
  back the size, place and maximised state from before the Fit, and the
  picture whole if Fit trimmed its bars (kept for this session, not across a
  restart). See [docs/sizing.md](docs/sizing.md).
- **Files still in iCloud play once they're here.** On a Mac, a video whose
  file is only in iCloud Drive (not downloaded yet) shows how much has come
  while macOS downloads it, then plays; you can pick another file meanwhile.
  See [docs/cloud-files.md](docs/cloud-files.md).
- **The sound follows your headphones.** Plug them in while a film plays and
  the sound moves to them; unplug them and it comes back to the speakers.
  The film plays on. (Tested on Linux; on Windows and macOS it rests on
  mpv's own code, read but not yet tried there.) See
  [docs/sound-output.md](docs/sound-output.md).

## Install

Download the file for your computer from the
[latest release](https://github.com/ilyagvoz/video-player/releases/latest):

- **Windows 10/11 (64-bit)**: `VideoPlayer-<version>-windows-x64-setup.exe`.
  (0.9.0 has no Windows installer yet: take
  [the one of 0.6.0](https://github.com/ilyagvoz/video-player/releases/download/v0.6.0/VideoPlayer-0.6.0-windows-x64-setup.exe).)
  Run it. You get a Start menu shortcut, an optional desktop shortcut and an
  uninstaller, and the app appears in **Open with** for video and audio files
  without becoming the default app.
- **macOS 13 or later, Apple Silicon (M1 or newer)**: `VideoPlayer-<version>-macos.dmg`.
  Open it and drag **Video Player** to **Applications**.
- **Linux, 64-bit Intel or AMD, from 2022 or later (such as Ubuntu 22.04,
  Debian 12, Fedora 36, or newer)**: `VideoPlayer-<version>-linux-x86_64.AppImage`.
  This one file is the whole app: keep it where you like, and delete it to
  remove the app. Allow it to run once (right-click it > **Properties** >
  **Executable as Program**, or `chmod +x` in a terminal), then double-click
  it. It doesn't put itself in the applications menu or in **Open With**: a
  tool such as Gear Lever or AppImageLauncher does that. If it says that it
  can't mount, start it with `--appimage-extract-and-run`.

If a release has no file for your system yet, its notes say so.

The Windows and Mac installers are not signed (signing costs money), so the
first launch needs one extra step:

- **Windows**: on "Windows protected your PC", click **More info**, then
  **Run anyway**.
- **macOS 15 and later**: open the app once, click **Done**, then go to
  **System Settings > Privacy & Security** and click **Open Anyway** next to
  "Video Player". **macOS 13 and 14**: Control-click the app, choose
  **Open**, then **Open**.

After that it opens normally. Signing the installers would remove these
warnings. Details, and how the installers are built: [packaging/README.md](packaging/README.md).

You can also make the installer yourself, on your own Windows PC or Mac, with
one command that builds, installs and checks it.
[BUILDING-ON-YOUR-COMPUTER.md](BUILDING-ON-YOUR-COMPUTER.md) has that command,
what to install first, and where the finished installer is saved (the `dist`
folder inside the project). GitHub Actions runs Linux checks only
([docs/ci.md](docs/ci.md)).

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
| `src/player/` | `MpvPlayer`: the libmpv wrapper (load, play/pause, seek, volume; signals for video size, duration, position, end of file, errors). `MpvVideoWidget`: draws mpv's video in an OpenGL widget. `PlaybackPolicy`: decoder and drawing-mode choices (fast software fallback when a hardware decoder fails). `MidiStream`: plays MIDI files' notes with TinySoundFont and hands mpv the sound as a WAV stream. `VideoProbe`: a video's shown size from its file's header, before mpv opens it. `CloudFiles`: files that are only in the cloud (iCloud Drive on a Mac, OneDrive on Windows, or another service's folder), and their download. |
| `src/third_party/` | TinySoundFont, the MIDI synthesizer (MIT and zlib licences). |
| `resources/soundfonts/` | `TimGM6mb.sf2`, the General MIDI instrument sounds (GPL-2.0). |
| `src/ui/` | `MainWindow` (the window: overlays, fading, shortcuts, drag and drop, wiring), `ControlBar` (the controls over the video), `PlaylistPanel`, `EmptyState` (the screen with nothing loaded or audio only), `WindowSizer` (applies the window-size rules to the window: remembered size and place, the Fit button). |
| `src/sizing/` | Window-size rules as pure functions, unit-tested: the picture inside a kept window size, the Fit button's bar-free size (modelled on mpv's own arithmetic), remembered placement. |
| `src/playlist/` | `Playlist`: the ordered list of files, the current one, and the playlist panel's model. `MediaFiles`: folders to media files, natural order. `FolderScan`: the same, read in the background for big folders. |
| `src/instance/` | `SingleInstance`: one window for all opens; a later start hands its files to the running app. |
| `src/power/` | `KeepAwake`: the screen stays on while a video plays ([docs/keep-awake.md](docs/keep-awake.md)). |
| `tests/` | Qt Test programs and tiny sample media. |
| `scripts/ci/` | Build helpers (getting libmpv on Windows). |
| `scripts/local/` | One command to build, install and test the installer on your own Windows PC or Mac ([BUILDING-ON-YOUR-COMPUTER.md](BUILDING-ON-YOUR-COMPUTER.md)). |
| `packaging/` | What people download: Inno Setup script (Windows), libmpv build for older Macs and .dmg scripts (macOS), the AppImage (Linux), smoke tests. |

`src/player`, `src/sizing`, `src/playlist`, `src/instance` and `src/power`
build into the `vp_core` library, which has no widgets, so tests link it
without a display. The widgets build into `vp_ui`, which the app and the window tests link, each
with one of the two cores.
Test builds also make `vp_core_test_hooks`, the same library with
`MpvPlayer`'s test-only hooks compiled in, for the tests that need them
(a window test links it beside `vp_ui` in place of `vp_core`); the app
never links it (`src/CMakeLists.txt`).
