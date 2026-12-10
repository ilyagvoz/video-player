# Window size rules

The player has two unusual sizing features, asked for by its owner:

1. **Every video as large as the screen allows, with no black bars at all.**
   Each video that starts resizes the window to fit it. Turn that off (**Fit
   Every Video Automatically** in the right-click menu, on macOS in **View**)
   and **the window keeps the size you give it** instead: opening another
   file never resizes it, and the picture is scaled up or down to fill it.
2. **One Fit button** (or **F**) does the same at any time.

On top of that, the window remembers its size and position between launches,
and after Fit the fitted size is the one it remembers.

The rules live in `src/sizing/` as plain functions with no widgets, so they
are proven by unit tests (`tests/tst_sizing.cpp`) on Windows, macOS and Linux.
The window code only measures the window and screens, calls them, and applies
the result.

All sizes are Qt *logical* pixels (what `QWidget::geometry()` and
`QScreen::availableGeometry()` use) unless they say *physical*: logical times
the screen's scaling (1.5 at 150 %, 2 on a Retina display).

**What counts as the window.** Only the client area and the title bar must be
on screen. The side and bottom borders may reach past a screen's edge: on
Windows 10 and 11 they are mostly an invisible 7-8 px resize area, and a window
snapped to half the screen already has them past the edge. macOS windows have
no borders. `visiblePart()` gives this rectangle.

## Rule 1: automatic Fit, or keep-size

Automatic Fit is on unless the user turns it off; the choice is remembered
(`view/autoFit` in the settings).

With it **on**:

- Each video that starts (opened, dropped, or next in the playlist) is fitted
  by rule 2, as if the user pressed Fit. So is a video whose size changes
  while it plays.
- A size or place the user gives the window lasts until the next video. If
  the window already has the size that video needs, it also stays in place.
- Full screen and minimised are the user's choice and stay: the video is
  fitted when the window leaves them. A maximised window goes back to normal,
  because it would show bars beside most videos.
- Audio files, with cover art or without, leave the window as it is.

With it **off** (keep-size):

- Loading a file, or moving to the next one, never changes the window.
- The picture is the largest rectangle with the video's shape that fits in the
  video area, centred. A small video is enlarged, a large one shrunk. If the
  video's shape differs from the window's, the leftover space is black bars
  on two opposite sides.
- Audio-only files leave the window as it is.

mpv already scales its picture to the video widget this way, so keep-size
needs no code in the window: it only must not resize on load.
`fittedVideoRect()` states the rule in numbers (for overlays, or to check),
and `mpvPictureRect()` gives the exact pixels mpv draws.

Example: a window snapped to the left half of a 1080p screen has a video area
of 958 x 1008. A 1920 x 1080 video is shown 958 x 539 (mpv, which truncates,
draws 958 x 538), with bars of about 235 px above and below.

## Rule 2: the Fit button

Fit makes the window as large as it can be on its screen while the video area
has exactly the video's shape, so the picture fills it to the last pixel.

- **Which screen:** the one the window is mostly on (largest overlap; on a
  tie, the one holding the window's centre; off every screen, the nearest).
- **Free space:** that screen's available area (without the taskbar, Dock or
  menu bar), minus the title bar's height, minus any part of the window that
  is not video (a menu bar inside the window, a docked control bar). Controls
  that overlay the video take no space.
- **Size:** the video's shape decides which side limits. A video relatively
  wider than the free space gets the full width; a taller one the full
  height. That side is made as long as possible; the other follows from the
  video's shape.
- **No 1-pixel bar:** mpv computes the picture size in physical pixels and
  truncates, so a size that is only *nearly* the right shape leaves a black
  line on one edge. Fit models mpv's own arithmetic (`mpvFillsFramebuffer()`,
  copied from mpv's `video/out/aspect.c`), including the conversion to
  physical pixels at the screen's scaling, and picks a size mpv fills
  completely. If the full length does not give one, it tries a pixel shorter,
  and so on, by at most 16 logical pixels (`kFitSearchRange`). Among the
  sizes mpv fills at the chosen length, the one closest to the video's true
  shape wins.
- **Where:** centred in the screen's available area (or, optionally, centred
  on where the window is now and moved only enough to stay on screen).
- **Nothing to fit:** audio-only file, no screen information, or a screen too
  small for the title bar: Fit does nothing (`FitResult::valid` is false).
- **Very tall or very wide video:** if the bar-free window would be smaller
  than the window's minimum size, the window takes the minimum on that side
  and the picture gets bars there (`FitResult::exact` is false).
- **Tall-pixel and cropped video:** mpv compares with the height the video is
  stored at, so pass it as `sourceHeight`: mpv's `video-out-params/h` (its `w`
  when the video is turned 90 or 270 degrees), the height before any crop.
  It differs from the shown height for DVD video with tall pixels (480 lines
  shown as 540) and for cropped video (a crop in the file, or `--video-crop`).

How close Fit gets, measured on 4,000 random screens at each of eight scaling
levels (100 % to 300 %):

- **Common shapes** (16:9, 4:3, 1.85:1, 1.9:1, 21:9, 2.39:1, portrait 9:16
  and 3:4, 853 x 480 and 720 x 576): bar-free in all but 7 of 32,000 cases,
  all at 175 %. The bar-free size is within 2 px of the full length at
  100 %, within 8 px at 125-150 %, and within 16 px above that.
- **Any shape from 1:20 to 20:1** with odd sizes: no bar-free size within
  16 px in 0.1 % of cases at 100 %, 2-4 % at 125-175 % and 5-6.5 % at
  200-300 % (where only every other physical size exists). Those get the
  full length and the thinnest bar there is, at most 3 physical pixels in
  all, split between two edges, and `exact` is false.

### Fit, in numbers

1920 x 1080 screen at 100 %, 40 px taskbar, Windows 31 px title bar (free
space for the video 1920 x 1009):

| Video | Video area | Why |
|---|---|---|
| 1920 x 1080 (16:9) | 1793 x 1009 | height limits; mpv shrinks to 1009 / 1080 x 1920 = 1793.8, truncated to 1793 |
| 1280 x 720 (16:9) | 1794 x 1009 | enlarged: mpv computes the height from the width (1009.1, truncated to 1009) |
| 1440 x 1080 (4:3) | 1345 x 1009 | |
| 2560 x 1080 (21:9) | 1920 x 810 | width limits |
| 1920 x 804 (2.39:1) | 1920 x 804 | |
| 1080 x 1920 (9:16) | 567 x 1009 | portrait |
| 3840 x 400 | 1920 x 200 | very wide |

2560 x 1440 screen at 150 % (1707 x 960 logical, 48 px taskbar): 16:9 gives
1567 x 881 logical = 2351 x 1322 physical; 4:3 gives 1175 x 881; 21:9 gives
1707 x 720.

MacBook Pro 14" Retina (1512 x 982 points, 38 pt menu bar, 28 pt title bar):
16:9 gives 1510 x 849 points (3020 x 1698 physical). The full 1512 or 1511
would need an odd physical height, which a 2x screen cannot have.

The tests hold more: two monitors with different scaling, a menu bar and a
docked control bar, minimum sizes, tall-pixel DVD video, thousands of random
screens and videos, and a brute-force search proving no larger bar-free size
exists.

## Rule 3: remembered size and position

Saved: the window's client geometry (its normal geometry while maximised or
full screen), its frame margins, the name of its screen, and whether it was
maximised. At start-up, `restorePlacement()` decides where it goes:

1. If the saved window (client area and title bar) lies wholly on the screens'
   available areas as they are now, including across two monitors side by
   side or snapped to half a screen, it comes back exactly.
2. Otherwise it goes to the screen it overlaps most. If it overlaps none (its
   monitor was unplugged or moved), to the screen with the saved name, else
   the primary screen.
3. If it is larger than that screen's available area, it shrinks, keeping its
   proportions, but never below the window's minimum size.
4. If at least half of it was still on that screen, it moves only as far as
   needed to be fully visible; otherwise it is centred there.
5. First launch, or unreadable settings: the default size, centred on the
   primary screen. The frame is not known before the window is first shown,
   so a 40 px title bar is assumed.

It comes back maximised if it was maximised. Full screen is not restored: the
window comes back at its normal size.

`savePlacement()` / `loadPlacement()` store it in `QSettings` under
`window/` (x, y, width, height, frame margins, screen, maximized). Missing or
absurd positions and sizes count as nothing saved; unreadable frame margins
as none; anything but `true` as not maximised.

**Known limit:** on Windows with monitors at different scaling, Qt's logical
coordinates leave a gap between those screens, so a window that spanned them
is moved wholly onto one at the next start.

## Rule 4: Fit sets the remembered size

After Fit is applied, by the user or by itself, `placementAfterFit()` gives
the placement to save, so the fitted size survives a restart; keep-size then
keeps it for every file opened afterwards. Fit that did nothing (audio) changes nothing.

## In the app

`src/ui/WindowSizer` applies these rules to the player window; `MainWindow`
only creates it and calls it. It resizes the window at start-up, when the
user presses Fit, and, with the automatic Fit on (`setAutoFit()`), when the
player reports that a video started (`MpvPlayer::videoStarted`: the first
frame of each file is up, or its size changed while playing).

- **Start-up:** `restore()` sets the remembered geometry before the window is
  shown; `showRestored()` then shows it, maximised if it was.
- **Remembering:** it watches the window's moves, resizes and state changes
  and saves the placement 0.4 s after they stop, on close, and when the
  window is destroyed. A minimised window is not saved. In full screen it
  saves the size the window had before, and whether it was maximised. The
  frame margins are measured only while the window is normal.
- **State changes the program asks for** (full screen, maximised, normal):
  Qt records the new state at once, but the window system may take a while
  to get there (macOS animates full screen). Until the system reports the
  state, or 2 s pass on macOS (0.3 s elsewhere, where some changes are
  never reported: Windows leaving full screen, Linux without a window
  manager), the change is unconfirmed: the placement is not saved and a Fit
  waits.
- **Fit** (the control bar's button, **F**, the right-click and macOS menus):
  - Only the title bar counts as chrome: the controls and the playlist float
    over the video. Chrome is measured as whatever the window holds around
    the video area, so a menu bar or a docked panel would be counted.
  - `sourceHeight` comes from mpv's `video-out-params` (`h`, or `w` when the
    video is turned by 90 or 270 degrees): what the video output uses.
  - The minimum size passed is the window's own minimum, at least a
    160 x 90 video area (`WindowSizer::kMinimumVideoArea`), and on Windows
    the smallest window the system allows. So a very thin strip of video
    gets a usable window that Windows accepts, with bars at its sides.
  - From maximised or full screen the window goes back to normal first, and
    Fit runs once that change is confirmed (above). If another file starts
    meanwhile, with a video of another size, the Fit is dropped: it was for
    the old one (the automatic Fit then follows for the new one).
  - The fitted placement is saved at once (rule 4). After a Fit that
    followed leaving full screen or maximised, if 0.4 s later the window
    has a size the system put back (an animation finishing, a window
    manager restoring its own size), Fit is applied once more. Only once,
    and only for those sizes: the normal size from before the Fit, the
    full-screen or maximised size, or a frame filling the free screen area
    (2 px of slack for rounding). A move, or a resize to any other size,
    even within those 0.4 s, is the user's and is kept.
  - Each Fit logs the video size, the window chosen, the screen and whether
    there is a bar, and warns if the video area's physical size differs from
    the one Fit computed.

`tests/tst_window_size.cpp` tests all this in the real window: on Linux
under a virtual display (CI does), and on Windows and macOS on the real
desktop (BUILDING.md, "Tests").

## Calling the rules directly

This is what `WindowSizer` does, in short:

```cpp
#include "sizing/WindowMemory.h"   // includes WindowSizing.h

// Start-up, before show():
QSettings settings;
const auto placed = sizing::restorePlacement(sizing::loadPlacement(settings),
                                             sizing::currentScreens(),
                                             QSize(960, 600), minimumSize());
setGeometry(placed.geometry);
placed.maximized ? showMaximized() : show();

// Fit button. If the window is maximised or full screen, call showNormal()
// first and run this once the window state has changed (on macOS leaving
// full screen is animated and finishes later).
sizing::FitRequest req;
req.video = player->videoSize();          // empty for audio: Fit does nothing
req.sourceHeight = /* mpv video-out-params/h (w if turned 90/270), optional */ 0;
req.frameGeometry = frameGeometry();
req.frameMargins = QMargins(geometry().left() - frameGeometry().left(),
                            geometry().top() - frameGeometry().top(),
                            frameGeometry().right() - geometry().right(),
                            frameGeometry().bottom() - geometry().bottom());
req.chrome = /* client area minus the video widget: menu bar, docked controls */ {};
req.minimumSize = minimumSize();
const sizing::FitResult fit = sizing::fitWindowToVideo(req, sizing::currentScreens());
if (fit.valid) {
    setGeometry(fit.geometry);
    sizing::savePlacement(settings, sizing::placementAfterFit(fit));   // rule 4
}

// Whenever the user moves or resizes the window (debounced), and on close:
// save {normalGeometry(), frame margins, screen()->name(), isMaximized()}.
// Measure the frame margins while the window is normal: in full screen they
// are zero. On file load, resize only by the automatic Fit (rule 1).
```

Notes for that work:

- On Windows the menu bar is inside the window, so it is chrome; on macOS it is
  the global menu bar and already outside the available area.
- `FitResult::framebuffer` is the physical size mpv will draw into; after
  applying the geometry, the video widget's `qRound(width() * dpr)` should
  equal it. If a platform rounds differently, log both.
- If the rare thin bar (above) ever matters, mpv's `panscan=1` while the bar is
  under a pixel would hide it; it is not needed for the rules.

## How the mpv model was checked

`mpvPictureRect()` was compared with the real mpv 0.37.0 binary: clips of nine
shapes (16:9 at two sizes, 21:9, 2.39:1, 9:16, 4:3, a 3840 x 400 strip, and
two DVD clips with tall and wide pixels) were made with ffmpeg and played with
`mpv --vo=sdl --geometry=WxH -v` in a virtual X display. The picture
rectangle mpv logs ("Video display: ... -> (x, y) w x h") matched the model
for all 1,917 window sizes tried, around Fit results and at random. Then 216
Fit results for random screens at all eight scaling levels were played the
same way: the 211 that Fit marks bar-free were filled completely, and the 5
it does not (a 9.6:1 strip) had a 1-2 px bar exactly where the model put it.
A cropped clip (`--video-crop`) and 90 sizes around the tall-pixel clip's
shape matched too.

A sample of those cases is a test table (`mpvModelMatchesRealMpv`), and
`tests/tools/record_mpv_rects.py` records them again, for a new mpv version.
The arithmetic in `video/out/aspect.c` that the model copies is the same from
mpv 0.33 to the current development version for this player's settings, and
mpv uses it for every video output, including the libmpv render API this
player uses.
