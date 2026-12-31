# Video Player

A simple desktop video player for **Windows, macOS and Linux**. It plays practically
any video or audio file, keeps its window the size you give it, and has no settings
to learn. Built with Qt 6 and libmpv (mpv's engine, on FFmpeg).

![The player with its playlist open](docs/screenshot.png)

## Install

Download the file for your computer from the
[latest release](https://github.com/ilyagvoz/video-player/releases/latest):

- **Windows 10/11 (64-bit)**: `VideoPlayer-<version>-windows-x64-setup.exe`.
  Run it. You get a Start menu shortcut, an optional desktop shortcut and an
  uninstaller.
  (0.9.1 has no Windows installer yet: take
  [the one of 0.6.0](https://github.com/ilyagvoz/video-player/releases/download/v0.6.0/VideoPlayer-0.6.0-windows-x64-setup.exe).)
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

On Windows and macOS the app appears in **Open with** for video and audio files. It
never makes itself the default app.

The Windows and Mac installers are not signed (signing costs money), so the first
launch needs one extra step:

- **Windows**: on "Windows protected your PC", click **More info**, then
  **Run anyway**.
- **macOS 15 and later**: open the app once, click **Done**, then go to
  **System Settings > Privacy & Security** and click **Open Anyway** next to
  "Video Player".
- **macOS 13 and 14**: Control-click the app, choose **Open**, then **Open**.

After that it opens normally.

## Opening files

Drop files or a folder on the window, double-click a file that opens with Video
Player, or:

| | Windows (and Linux) | Mac |
|---|---|---|
| Open files | **Ctrl+O** | **Cmd+O** |
| Open a folder | **Ctrl+Shift+O** | **Cmd+Shift+O** |
| Add files or a folder to the playlist | The playlist panel's **+** and folder buttons | The same |

Every command is in the right-click menu, with its key. On a Mac the menu bar has
them too. If the Open window doesn't show a file with an unusual extension, choose
**All files** in its file-type list.

- **A folder** plays whole, subfolders included, from the biggest file to the
  smallest.
- **One video** plays first, and the other videos of its folder join the list.
- **There is one window.** A file opened while the player is open plays there.

[docs/opening-files.md](docs/opening-files.md) has every rule.

## What it does

- **Plays what you have.** Over 370 types of video and sound file, MIDI and tracker
  music included. A file saved under the wrong name
  plays too.
- **The window keeps your size.** Opening a video never resizes the window, and it
  comes back at the same size and place next time.
- **One Fit button** (or **W**) gives the window the video's exact shape, as large
  as the screen allows, with no black bars. Bars stored inside the picture are
  trimmed too. **Undo** puts everything back. To have it done for each video, turn on
  **Fit Every Video Automatically** in the right-click menu.
  ([docs/sizing.md](docs/sizing.md))
- **A simple playlist** (**P**). Double-click to play, drag to reorder, **Delete** to
  remove. Clearing it can be undone.
- **VR videos as one flat picture.** A VR180 or 360 video plays as an ordinary
  picture. Drag it to look around; **V** shows it as stored. A few rarer kinds play as
  stored only. ([docs/vr.md](docs/vr.md))
- **HDR on an ordinary screen**, without the grey, washed-out look.
  ([docs/hdr.md](docs/hdr.md))
- **Media keys and headphone buttons** work, also with another app in front.
  ([docs/media-keys.md](docs/media-keys.md))
- **The sound follows your headphones** when you plug them in or out.
  ([docs/sound-output.md](docs/sound-output.md))
- **Files still in iCloud** show their download, then play.
  ([docs/cloud-files.md](docs/cloud-files.md))
- **Says what is wrong.** A file that is cut short, still downloading, missing or
  copy-protected is named, and the list goes on.
  ([docs/damaged-files.md](docs/damaged-files.md))
- **Works by keyboard alone and with screen readers.**

Left out on purpose: subtitles, picture adjustments, equalisers, speed control,
skins and a media library.

## Keys

| Key | What it does |
|---|---|
| Space, or a click on the video | Play or pause |
| Left / Right | Back or forward 5 seconds (with Shift: 30) |
| Up / Down | Previous or next file |
| N / B | Next file / back to the start of this one, or the previous file |
| Ctrl+Up / Ctrl+Down (Cmd on a Mac), or the mouse wheel | Volume |
| M | Mute |
| F, F11, Enter, or a double-click | Fullscreen. Esc leaves it. |
| W | Fit the window to the video |
| P | Playlist |
| V | VR video: flat view, or as stored. J, L, I and K look around. |
| Ctrl+Z (Cmd+Z) | Undo a Fit or a cleared playlist |
| Ctrl+Q (Cmd+Q) | Quit |
| F1 (Cmd+? on a Mac) | The full list of keys |

## Known limits

- The Mac app needs Apple Silicon. There is no Intel version.
- Copy-protected films and songs (from streaming services or iTunes) can't play.
- Some kinds of file can be cut short without the player noticing. They just end:
  among them Ogg, Opus and WMA songs, and `.ts`, `.mpg` and `.wmv` films.
- A few raw formats have no index, so nothing can skip through them
  ([docs/seeking.md](docs/seeking.md), "Files no seek works in").
- That the sound follows headphones was tested on Linux only. On Windows and macOS
  it rests on mpv's own code.

## Build it yourself

- **An installer, with one command**, on your own Windows PC or Mac:
  [BUILDING-ON-YOUR-COMPUTER.md](BUILDING-ON-YOUR-COMPUTER.md).
- **By hand**, on Windows, macOS or Linux: [BUILDING.md](BUILDING.md). Once Qt 6 and
  libmpv are installed:

  ```sh
  cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
  cmake --build build
  ctest --test-dir build --output-on-failure
  ```

All documents are listed in [docs/README.md](docs/README.md).

## Code layout

| Folder | What lives there |
|---|---|
| `src/player/` | Playback. `MpvPlayer` wraps libmpv and `MpvVideoWidget` draws its picture. The rest helps files that libmpv alone gets wrong: true lengths (`MediaLength`, `SoundLength`), streams that mend a file as it is read (`LocalStreams` chooses one), black bars (`BarProbe`, `PictureTrim`), VR (`VrView`, `VrFinder`), files in the cloud (`CloudFiles`), disks that stop answering (`ReadStops`, `DiskHangs`). |
| `src/playlist/` | The list and its order (`Playlist`), folders read in the background (`FolderScan`), which files count as media (`MediaFiles`, `MediaSniff`), files that are gone (`MissingFiles`) |
| `src/sizing/` | The window-size rules as pure functions |
| `src/ui/` | The window: `MainWindow`, `ControlBar`, `PlaylistPanel`, `EmptyState`, `WindowSizer`, `MediaKeys`, `ExternalOpen` (files from Finder and Explorer) |
| `src/instance/` | One window for all opens |
| `src/power/` | The screen stays on while a video plays ([docs/keep-awake.md](docs/keep-awake.md)) |
| `src/third_party/`, `resources/soundfonts/` | The MIDI synthesizer and its instrument sounds |
| `tests/` | Qt Test programs, sample media and the format check |
| `scripts/` | `local/` (tests and installers on your own computer), `ci/` (GitHub's helpers), `wine/` (the Windows build tried on Linux), `timing/`, `design/` |
| `packaging/` | The installers and the Linux AppImage, the Mac's and the AppImage's own libmpv builds, fixes to FFmpeg and libplacebo, and the third-party notices |

`src/player`, `src/sizing`, `src/playlist`, `src/instance` and `src/power` build into
`vp_core`, which has no widgets, so tests link it without a display. The widgets
build into `vp_ui`. Test builds also make `vp_core_test_hooks`, the same core with
test-only hooks; the app never links it (`src/CMakeLists.txt`).

## Licences

**The source code** of Video Player is under the [MIT licence](LICENSE). A
few files in this repository come from other projects and keep their own
licences:

| What | Licence |
|---|---|
| `resources/soundfonts/TimGM6mb.sf2`, the MIDI instrument sounds | GPL 2 |
| `packaging/ffmpeg-patches/*.patch`, changes to FFmpeg | LGPL 2.1 or later, as FFmpeg |
| `packaging/libplacebo-patches/*.patch`, changes to libplacebo | LGPL 2.1 or later, as libplacebo |
| `mpvScaledSize()` and `mpvPlace()` in `src/sizing/WindowSizing.cpp`, adapted from mpv | LGPL 2.1 or later, as mpv's file |
| The film grain values in `tests/libplacebo-patches/rect_check.c`, from libplacebo's tests | LGPL 2.1 or later, as libplacebo |
| `src/third_party/tinysoundfont/`, the MIDI synthesizer | MIT and zlib |
| `packaging/third-party/texts/`, other projects' licences and notices | each its own |

**The downloads** are under the GNU GPL, version 3 or later, as a whole,
because the video engine inside them (mpv with FFmpeg) is. You may use them
for anything and pass them on; whoever passes them on must offer the source
code too. Each download carries the full list of what is inside, also shown
in the app under **Third-Party Notices**. More on both:
[packaging/third-party/README.md](packaging/third-party/README.md).
