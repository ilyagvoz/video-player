# Window size rules

The player has two unusual sizing features, asked for by its owner:

1. **The window keeps the size you give it**: opening another file never
   resizes it; the picture is scaled to fill it. This is how the app starts.
   Turned on in the right-click menu ("Fit Every Video Automatically"),
   every video is fitted as it starts instead, as if Fit were pressed.
2. **One Fit button** resizes the window so the video fills as much of the
   screen as possible with no black bars at all.

On top of that, the window remembers its size and position between launches,
and after Fit the fitted size is the one it remembers.

The rules live in `src/sizing/` as plain functions with no widgets, so they
are proven by unit tests (`tests/tst_sizing.cpp`) on Windows, macOS and Linux.
The window code only measures the window and screens, calls them, and applies
the result.

All sizes are Qt *logical* pixels (what `QWidget::geometry()` and
`QScreen::availableGeometry()` use) unless they say *physical*: logical times
the screen's scaling (1.5 at 150 %, 2 on a Retina display).

**What counts as the window.** Everything of it that shows: the client area,
the title bar and the borders. Fit keeps all of that on screen. Only a part of
the frame that is drawn with nothing may reach past a screen's edge: on
Windows 10 and 11 the side and bottom borders Qt reports are 8 px, of which a
1 px line shows and the rest is an invisible resize area (`WindowSizer` asks
Windows' desktop window manager for the visible bounds; with no such answer,
all of the frame Qt reports counts). Linux window managers draw all of their
frame, and macOS windows have only a title bar. Under Wine the app sees no
side borders at all: Wine doesn't tell Windows programs about the frame its
Linux window manager draws, so Fit can't keep that frame on screen there. `visiblePart()` gives this
rectangle. (Remembered placements, rule 3, still need only the client area and
title bar on screen: a window the user snapped half off the edge stays there.)

## Rule 1: the automatic Fit, and keep-size

The app starts with the automatic Fit off: keep-size, below, is the default,
as the owner chose. The person turns it on with "Fit Every Video
Automatically" in the right-click menu (`WindowSizer::setAutoFit()`), which
is remembered in the setting `view/autoFit`. Only that menu item writes the
setting, so a saved value is always the person's own choice: one saved by a
build that had it on by default was ticked or unticked by hand, and is kept.
With it on, each video is fitted (rule 2) once its size is
known. Not an audio file's cover art; a window that already has the fitted
size stays where it is; full screen and minimised stay, and the video is
fitted when the window leaves them. It fits the picture as stored: it never
looks for black bars inside the picture, which only the Fit button trims
("Bars inside the picture", below). After the Fit button trimmed a file's
bars, the next file whose frames have the same size (the next episode) shows
untrimmed; a window the person has moved since stays where they put it, as a
window of the fitted size would.

### Before the first picture

With the automatic Fit on, waiting for mpv's size means the new video's first
picture shows at the last one's size, then the window resizes, black, to fit
it. So the size is read from the file's header first
(`videoprobe::displaySize()`, in `src/player/VideoProbe.h`: Matroska and WebM
everywhere, QuickTime and MP4 on macOS through AVFoundation; a few
milliseconds, never a decode), as mpv will show it: turned by the rotation,
its pixels made square (wide ones widen the picture, tall ones heighten it,
cut to whole pixels as mpv does) and cut to the part the container says to
show (a clean aperture, a PixelCrop). A VR video that opens in its flat
view (docs/vr.md) is read as that view's size: 16:9, not the stored
frame's two eyes.

- **The first video** (one file opened with the app): the window opens at
  the fitted size (`WindowSizer::showFittedTo()`), not at the remembered one.
  The read waits at most 0.25 s; a file it can't read opens as before.
- **A video started in the open window** (a double-click while it plays, a
  pick in the list, the next file): the read runs on a thread of its own and
  the window is fitted as soon as it answers (`WindowSizer::fitAhead()`),
  only where the automatic Fit would fit it anyway: a normal window, no Fit
  under way, not after the Fit button trimmed bars.

Either way the automatic Fit then finds the window fitted already and leaves
it; for a header that was wrong it fits again, as before. A size the person
gives the window after that early Fit, while the picture is still to come
(resized or maximised; a film slow to start), stays when the picture comes,
as one given just as mpv says the video's size does. One the system gave it
meanwhile (shrunk onto a smaller monitor) is fitted again. Each time a size
stays so, the log says it ("Fit: the window, fitted to this ... video ...,
was resized to ... since; keeping that"), and whether the window counted as
fitted only by the last Fit, to a free area of the screen that has changed
since (a Mac's Dock). Files only in
iCloud aren't read (it would wait for the download). `tst_open_size` checks
the header's size against mpv's for 27 clips and both early fits.

With it off (the default), and for everything it doesn't fit, keep-size applies:

- Loading a file, or moving to the next one, never changes the window.
- The picture is the largest rectangle with the video's shape that fits in the
  video area, centred. A small video is enlarged, a large one shrunk. If the
  video's shape differs from the window's, the leftover space is black bars
  on two opposite sides.
- Audio-only files leave the window as it is, and show the file's name
  where the picture would be. An audio file with cover art shows the cover
  as its picture, scaled the same way.
- A picture that changes size part-way through a file (a TV recording, a
  stream changing quality) doesn't resize the window either: the new picture
  fills it with its own shape.
- What counts is the picture as shown: turned by the file's rotation flag
  (a phone video stored 1280 x 720 is shown 720 x 1280) and stretched by its
  pixel shape (a 16:9 DVD stores 720 x 480 and is shown 853 x 480).

mpv already scales its picture to the video widget this way, so this rule
needs no code in the window: it only must never resize on load.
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
  menu bar), minus the frame that shows (title bar and borders), minus any
  part of the window that is not video (a menu bar inside the window, a
  docked control bar). Controls that overlay the video take no space.
- **With the playlist open:** the panel stands beside the picture on the
  window's right, not over it, so the video area is the window less the
  panel, and that is what gets the video's shape: the whole picture shows,
  with no bar, and the window is the picture plus the panel
  (`FitRequest::sidePanel`). The panel is 300 px wide in a window at least
  twice as wide, and half the window in a narrower one
  (`sidePanelWidth()`); Fit makes the window at least 600 px wide, so the
  panel has its full width there whatever it had before. A picture
  narrower than 300 px (a tall video on a small screen) gets a window
  twice its width instead, the panel as wide as the picture. Very wide
  films on a narrow screen fit across the width the panel leaves, which
  makes them less tall: under the window's minimum height (150 px) they get
  a thin bar, as they would in a window that narrow anyway. With the
  playlist closed Fit is as it was. Closing the panel leaves the window as
  it is (keep-size), and the picture takes the whole window again.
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
  and so on, by at most 16 logical pixels at a whole scaling (100 %, 200 %,
  300 %) and 48 at any other (125 %, 150 %, 175 %, 225 %...)
  (`fitSearchRange()`). It stops at the first length that works, so the
  window is as large as a bar-free window can be. Among the
  sizes mpv fills at the chosen length, the one closest to the video's true
  shape wins.
- **Where:** centred in the screen's available area (or, optionally, centred
  on where the window is now and moved only enough to stay on screen).
- **On the screen's real pixels:** at a fractional scaling Qt rounds the
  screen's numbers to whole logical pixels, and may round them up: a
  1600 x 1000 screen at 150 % is 1066.67 x 666.67 logical, which Qt reports
  as 1067 x 667, and a window that size is 1601 x 1001 physical pixels, one
  past the screen (2560 x 1600 at 150 % and a 2880 x 1800 laptop's free area
  at 175 % round up the same way). Fit checks the window in physical pixels
  too (`physicalOverhang()`): the client area as Qt rounds it for the window
  system, against the free area. Where it would reach past, a side that
  spans the free area is a logical pixel shorter, or the window moves a
  logical pixel in. At 100 % and 200 % (a Mac's points too) nothing is
  rounded and nothing changes. The frame is: Qt rounds each of its sides
  to whole logical pixels at any scaling, 300 % and above included, where
  a 94 px title bar is 31 logical pixels, as a 93 px one is.
- **Which real pixels:** on Windows Fit asks the system itself for each
  monitor's physical pixels (`GetMonitorInfo`, where Qt gets its own
  numbers) and measures the frame that shows in physical pixels (the
  desktop window manager's frame bounds), so it trims only where a physical
  pixel really reaches past: a 16:9 film on a 4K laptop at 250 % fits
  1394 x 784, not 1389 x 781 as when the 1 px border line had to be taken
  for 2 physical pixels and the free area for a pixel smaller than it is.
  The monitor's numbers count only if Qt's are theirs, rounded
  (`withNativePixels()`). Then the free area is also taken where windows
  are placed: Qt 6.10 and 6.11 leave its corner in physical pixels (Qt
  6.12 scales it again), so with the taskbar at the top or left at 150 %
  Qt's free area started half again as far in as a window there, and a
  window centred on it reached up to 36 physical pixels past the bottom of
  a 1080p screen. A measured frame side counts wherever Qt's rounded
  margin could stand for it (`mostFramePhysical()`), so the 94 px title bar
  at 300 % counts as 94: Fit once took it for a frame Qt and Windows
  disagree on, counted 93, and left the window's top line a pixel past the
  top of the free area. Elsewhere (Linux, Wine, or numbers that don't
  match) Fit assumes the free area is as small as Qt's numbers allow; and
  wherever the frame hasn't been measured at this scaling (before the
  window has shown at its normal size, or on another monitor), each frame
  side as thick as Qt's numbers allow, so all of it stays on the screen
  (it was as thin as they allow, and a title bar Qt had rounded down could
  sit 1-3 pixels past the top).
- **Nothing to fit:** audio-only file, no screen information, or a screen too
  small for the title bar: Fit does nothing (`FitResult::valid` is false).
  The button is greyed out while an audio file without cover art plays. With
  cover art, Fit sizes the window to the cover.
- **Very tall or very wide video:** if the bar-free window would be smaller
  than the window's minimum size, the window takes the minimum on that side
  and the picture gets bars there (`FitResult::exact` is false).
- **Tall-pixel and cropped video:** mpv compares with the height the video is
  stored at, so pass it as `sourceHeight`: mpv's `video-out-params/h` (its `w`
  when the video is turned 90 or 270 degrees), the height before any crop.
  It differs from the shown height for DVD video with tall pixels (480 lines
  shown as 540) and for cropped video (`--video-crop`). A crop in the file's
  container (an MP4 clean aperture, Matroska's PixelCrop) is cut out of each
  frame before mpv draws it (docs/crop.md): there the frames are as high as
  the part shown.
- **Turned and non-square-pixel video:** Fit goes by the picture as shown,
  as rule 1 does: a phone video stored 1280 x 720 and turned upright gets a
  portrait window, an HDV video stored 1440 x 1080 a 16:9 one.
- **VR video:** Fit goes by the picture as shown here too: the flat view's
  16:9, or, with V off, the stored frame (two eyes side by side, 2:1).
  V keeps the window's size, as any change of picture does (rule 1);
  turning the view (J, L, I, K) changes nothing of its size (docs/vr.md).
- **Pressed while the next file starts:** mpv tells the new picture's size
  only once that picture is shown, a moment after the file has loaded (longer
  for large files), and until then the size known is the last file's. A Fit
  pressed then waits for the new size and fits the new picture
  (`MpvPlayer::isVideoSizeSettled()`). If yet another file is opened before
  that (Next again), the Fit is dropped: it was for the
  other file.
  The guards behind that wait are each checked by `tst_player`, made to
  happen rather than left to timing: a read that finds no size where the
  last file had one is read again (the test turns the new file's picture
  off for its first read, then on), and those reads stop after about a
  second (picture left off, mpv's own size reports turned off); a reply to
  a read made for the last file that comes once the next has started is
  dropped, and so is a reply that comes after the next file was asked for
  and before it starts (Next pressed between a read and its reply), and a
  size report that comes before the next file starts, or while an older
  file starts after a newer one was asked for (the test stands in for these
  with mpv's `user-data`, and holds mpv with `tests/HoldMpv.h`). mpv got
  `user-data` in 0.36: on an older mpv those four tests skip and say so.

How close Fit gets, at 13 scaling levels from 100 % to 500 % (40,000 random
screens and videos at each for the arbitrary shapes):

- **Common shapes** (16:9, 4:3, 3:2, 5:4, 1.85:1, 1.9:1, 2.2:1, 21:9,
  2.39:1, portrait 9:16, 4:5 and 3:4, 853 x 480 and 1024 x 576), tried at
  every limiting length from 150 to 2400 px (4800 across), at 100-300 % in
  steps of 25, 350 % and 400 %: all bar-free. The bar-free size is within
  2 px of the full length at 100 %, 7 px at 125-150 %, 10 px at 200 %,
  14-16 px at 250 %, 300 % and 400 %, 22 px at 275 %, 29 px at 175 %, 31 px
  at 225 % and 35 px at 350 %. Only at 450 % and 500 % does about 1 in
  10,000 have none in range.
- **Any shape from 1:20 to 20:1** with odd sizes: no bar-free size in range
  in 0.2 % of cases at 100 %, 0.2-1.1 % at 125-275 %, about 2 % at
  350-450 %, and 4-6.5 % at whole scalings from 200 % (where only every
  other physical size, or fewer, exists). Those get the full length and the
  thinnest bar there is, at most 3 physical pixels in all, split between two
  edges, and `exact` is false.
- **Why 48 at fractional scaling:** with the range at 16 everywhere, about
  1 in 1,000 common-shape fits at 175 % had no bar-free size in range (wide
  films, 2.39:1 and 21:9, needing up to 29 px), and a few at 225 %, 275 %
  and 350 %: they got a 1 px bar. At 175 % a logical pixel is 1 or 2
  physical ones, so only 4 in 7 physical sizes exist on each side, and a
  size where both sides fit the film's shape can lie further in. Windows
  makes any window size, so this was the whole story there; on Linux the
  window manager's steps are moved to the Fit size first (below).

### Fit, in numbers

1920 x 1080 screen at 100 %, 40 px taskbar, Windows 31 px title bar and 1 px
visible borders (free space for the video 1918 x 1008):

| Video | Video area | Why |
|---|---|---|
| 1920 x 1080 (16:9) | 1792 x 1008 | height limits; 1008 / 1080 x 1920 = 1792 exactly |
| 1280 x 720 (16:9) | 1792 x 1008 | |
| 1440 x 1080 (4:3) | 1344 x 1008 | |
| 640 x 480 (4:3) | 1345 x 1008 | enlarged: at 1344 mpv draws 1007 high, a 1 px bar |
| 2560 x 1080 (21:9) | 1917 x 809 | width limits; at 1918 mpv draws 1917 wide |
| 1920 x 804 (2.39:1) | 1917 x 803 | the window, borders included, spans x 0 to 1918 |
| 1080 x 1920 (9:16) | 567 x 1008 | portrait |
| 3840 x 400 | 1910 x 199 | very wide; the first bar-free size 8 px in |

On Linux, with a frame drawn in full (say 1 px borders and a 24 px title
bar), the 1920 x 804 clip gets the same 1917 x 803 and the window spans x 0 to
1918; before, it was 1920 wide and its borders sat 1 px past each edge of the
screen. Under Wine it is still 1920 wide with its borders 1 px past each edge
(the Wine check shows "spare -2 px across"): the app is never told about the
frame the Linux window manager draws there.

2560 x 1440 screen at 150 % (1707 x 960 logical, 48 px taskbar): 16:9 gives
1565 x 880 logical = 2348 x 1320 physical; 4:3 gives 1173 x 880; 21:9 gives
1701 x 718.

MacBook Pro 14" Retina (1512 x 982 points, 38 pt menu bar, 28 pt title bar):
16:9 gives 1510 x 849 points (3020 x 1698 physical). The full 1512 or 1511
would need an odd physical height, which a 2x screen cannot have.

### Measured at 100-200 % scaling

The real app on a 1920 x 1080 virtual screen at Qt's scale factors 1, 1.25,
1.5, 1.75 and 2, with six clips (2.39:1, 4K 16:9, 9:16 portrait, DVD with
tall pixels, 160 x 90, PAL with wide pixels), Fit pressed, and the screen's
own pixels read afterwards:

| | 100 % | 125 % | 150 % | 175 % | 200 % |
|---|---|---|---|---|---|
| No window manager (as Windows sizes windows) | 6 of 6 bar-free | 6 of 6 | 6 of 6 | 6 of 6 | 6 of 6 |
| openbox, before the step fix | 6 of 6 | 6 of 6 | 1 of 6 (1-2 px bars) | 4 of 6 | 6 of 6 |
| openbox, after | 6 of 6 | 6 of 6 | 6 of 6 | 5 of 6 | 6 of 6 |
| openbox, steps moved to the Fit size | 6 of 6 | 6 of 6 | 6 of 6 | 6 of 6 | 6 of 6 |

The one left after the step fix was the 2.39:1 clip at 175 % under openbox:
with Fit keeping to whole steps from the default origin (even physical
sizes), the nearest bar-free size was 39 px in, past the 32 px Fit looked,
so it got a 1 px bar (`exact` false). Over random screens that was 2 % of
common-shape cases at 175 %, needing up to 77 px. Now `WindowSizer` moves
the steps to the size Fit picks (see "On Linux (X11) at 150 % or 175 %"
below), so Fit picks sizes as on Windows and macOS, and the window manager
makes them exactly: 1915 x 802 physical for that clip, and at 150 % a
window 5 px wider than before. The scaled window tests now run on a
1920 x 1080 screen with 2.39:1, 16:9, 4:3 and portrait clips, and check
that Fit is as large as without steps; `tst_sizing` models the window
manager counting from the base size and from the minimum.

Restarts, same clips and screen: at the same scaling the window comes back
to the pixel. Across scalings, before the fix a fitted 1920 x 804 window
saved at 125 % came back 1920 x 803 with a 1-2 px bar at 150 %, and
1600 x 669 back at 125 %; a half-screen 958 x 1000 window came back
841 x 879. After: 1920 x 804 at every scaling and back, and the half-screen
window within 2 px at 150, 175, 200 and 100 %, exactly back at 125 %.

The tests hold more: two monitors with different scaling, a menu bar and a
docked control bar, minimum sizes, tall-pixel DVD video, thousands of random
screens and videos, and a brute-force search proving no larger bar-free size
exists.

### Bars inside the picture

Some films carry black bars in the picture itself: a 2.39:1 film stored in a
16:9 frame, with black rows above and below it (letterbox), or a 4:3 show
stored in 16:9, with black columns at its sides (pillarbox). mpv reports the
frame's size, so a window fitted to it would keep the bars. Fit trims them
first, then fits the window to the picture that is left.

- **Only the Fit button trims** (or W), never the automatic Fit as a video
  opens. A file opens as stored, and plays so until Fit is pressed. The
  first press for a file looks for bars, crops them off with mpv's
  `video-crop`, and fits the window once mpv shows the cropped picture
  (`PictureTrim`, `BarProbe`). Later presses for that file use what was
  found and fit at once. The trim stays while the file plays (the window
  resized by hand, full screen and back) and ends when another file starts,
  the same file is opened again, playback stops, or the Fit is undone (below,
  rule 4): it is set for that one file (`file-local-options/video-crop`), so
  mpv takes it off as the file ends, whatever was pressed in between. No
  setting, no menu.
- **The person's size wins.** If the window is resized, moved or
  maximised (or made full screen, or minimised) while the look still runs
  (up to 2 s, 4 s on a busy computer or for a short clip, or longer on a
  drive slow to answer),
  that Fit is dropped, and the log says so: the window keeps what the
  person gave it, and that is what is remembered. The picture is trimmed
  all the same. A Fit pressed after that is a new one, whose Undo goes
  back to the window as the person had it then. (A size or place the
  window system puts back as the window leaves full screen or maximised
  doesn't count.)
- **How it looks:** a second mpv core of its own, decoding only (no picture
  shown, no sound, software decoding, no cache), takes the keyframe nearest
  each of 10 places spread from 5 % to 95 % of the file (in an order that
  puts even the first few across all of it: the middle, the two ends, ...),
  as stored: not turned, not stretched to its pixel shape, not cropped. The
  film playing is not disturbed. Once each edge has shown picture right up
  to it in some frame, no bar can be (a bar is black in every frame), so it
  answers there: at the first frame for most films, which have no bars. Measured: about 0.25 s for the test clips and a 1080p H.264
  film, 2.1-2.7 s for 4K 10-bit HEVC (nearly all of it decoding); after 2 s
  it answers from the frames it has. So the first press of Fit for a 4K
  film takes up to about 2 s; after 5 s without an answer (a drive that
  stopped answering) Fit goes on without a trim. If the frames it has by
  2 s are too few to be sure of any bar (fewer than 4 different ones that
  show picture: a 4K film on a slow computer, or one busy with other work),
  which could only end in no trim, it looks on, and answers as soon as it
  has enough, by 4 s at the latest. Measured on a test machine kept busy
  on purpose (the full test suite at once on two cores): the 640x360 test
  clips gave 1-3 frames in 2 s.
- **Short clips:** encoders put a keyframe every 8 to 10 s if nothing else
  asks for one (x264's default at 25-30 frames a second), so a clip often
  has one, two or three, and the 10 places show those same few pictures
  again and again: too few to be sure of any bar. Up to 0.7.0 such clips
  kept their bars. If the 10 places, looked at within 2 s, give fewer than 10
  different frames, a bar is still possible, and the file lasts up to 60 s, a
  closer look decodes it once from start to end and takes 40 frames evenly
  spread over it, wherever they lie between keyframes. Going through once is
  much faster than 40 exact seeks, each of which decodes from the last
  keyframe on again: 0.3 s against 1.1 s for 10 s of 720p.
  - If the keyframes show no bar for certain, Fit waits for the closer look,
    up to 4 s from the press. Measured on a computer with 4 cores, from
    press to answer: 0.2-0.35 s for 3 to 20 s of 360p, 0.5 s for 10 s of
    720p, 0.9 s for 10 s of 1080p, 1.7 s for 20 s of 1080p at 60 frames a
    second, 2.9 s for 5 s of 4K HEVC. A clip it isn't through by then (4K
    on a slower or busy computer, or at a high bitrate) keeps its bars. A
    clip with picture at every edge still answers at its first frame.
  - Frames that no other is made from are not decoded: with them the look
    took about 0.45 s longer at 4K (3.85 s instead of 3.4 s for 4 s of light
    HEVC), so fewer clips would be through in time, and they are the
    roughest ones of a hard-compressed clip, which blurs the bars' edges. In
    a clip of fewer than 10 frames a second, all are decoded: at 1 or 2 a
    second such a frame can be a whole scene. The rate is the one the file
    names, which can be wrong; if the frames looked at then lie further
    apart than 10 a second allows, the bars stay.
  - Recordings joined end to end in a `.ts` or `.mpg` start their time again
    in the middle. mpv takes one part's length for the whole (the longest's
    in a `.ts`, the last one's in a `.mpg`); the look takes frames from every
    one of them.
  - The trim is made from 10 of those frames, by the rules below, as if they
    were a film's keyframes. All the others can only make it smaller, or
    none: every one of them must be black in the bars too (but for dark
    specks, below).
  - It must have seen all 40, up to the clip's end, or the bars stay, since
    any frame it missed may fill the frame. Each frame that comes out of
    mpv's filters carries its number and its own time, so the look notices
    when mpv went past one that it hadn't scanned. mpv 0.37 would do that on
    a drive that falls behind (0.41 didn't when tried): it pauses for the
    data, which ends a step to the next frame, and then plays on by itself;
    so the look has mpv wait without pausing (`cache-pause=no`). And the
    last frame must be within 0.5 s, and a 40th of the clip, of the clip's
    end: a file that is still being downloaded, or that a disk error cuts
    short, ends early for mpv. (Not a part of a transport stream: it names
    no length, so mpv takes what is there for the whole.) So a clip that was
    cut off for good, or whose sound goes on for longer than that after its
    picture, keeps its bars too.
  - If the keyframes do show a bar, Fit trims at once, as for a film, and
    the closer look takes the place of the second round (below).
  - Longer files with too few keyframes keep their bars. They are rare.
- **When it trims** (`src/sizing/BlackBars.h`, pure functions, unit-tested
  on made-up frames in `tst_black_bars`): only what is black in *every*
  frame looked at is a bar (no pixel above luma 20, on average at most 6),
  so a dark scene, a fade or a black frame never makes a bar larger; the
  picture must reach right up to the bar, clearly bright (luma above 48 in
  at least 1/64 of the row), within 3 rows, in at least 3 different frames,
  so the dark top of a night sky, which ends at a different row in every
  scene, is no bar; at least 4 different frames must show clear picture; all
  frames must have the size the player shows; the picture left must be at
  least a quarter of the frame each way; bars under 2 rows are left alone.
  Two more rules tell bars from black that belongs to the scene, for a
  camera that stands still:
  - **Bars come in pairs:** above and below the picture, or at both its
    sides, with the picture's straight edge (clear picture across half the
    row) about as far in on both: the nearer at least half the further, or
    within 8 rows. Black on one side only (a night sky over a lit street,
    the sky above a channel's logo) or much more on one side (30 rows above,
    62 below) is kept. So is the other bar of a pair whose one bar the
    rules above keep, as when subtitles or a logo in it are dim or
    coloured.
  - **The picture next to the bars changes:** among the frames looked at,
    the 8 rows or columns just inside each bar (as 16 averages along them)
    must show at least 3 different pictures (4 luma levels apart on
    average), as a film does, cutting from shot to shot. A camera standing
    still on a lit painting on a black wall, on a night view, shows the
    same edge in every frame (grain and noise make well under 1 level), and
    is left whole. In a short clip (above), a fade or a light going on can
    take up a good part of the frames, so there, pictures that differ only
    in brightness count as one.
  Among the many frames of a short clip some have dark specks of the picture
  in the part of a bar that shares an 8-row block with it, from hard
  compression. There, specks of up to 8 rows (`kSpill`) in fewer than half
  of the frames don't end a bar. A single pixel above luma 48 does: the tail
  of a "g" in a subtitle is narrower than clear picture, but it is picture.
  Black that is flat, with no grain, was tried as a rule too, and doesn't
  tell them apart after compression: a dark wall's grain and a bar's black
  near the picture's edge vary about as much (0.6 against 0.7 luma).
  Anything else, and nothing is trimmed: the picture as stored is the safe
  answer.
- **Bars that change:** while the film plays, a second round looks at 30
  more places, one at a time with a 150 ms pause between them. If one shows
  picture inside a trimmed bar (a film whose IMAX scenes fill the 16:9
  frame), the trim is made smaller, or taken off, at once. The window keeps
  its size then (rule 1): the picture gets bars back rather than losing any
  of itself. The trim never grows after the first answer. The round stops
  when the file ends, is stopped or another starts.
  For a short clip with few keyframes, the closer look (above) does this in
  one go through the clip, with the same pauses.
- **Changes within the margin:** a smaller trim that would show again only
  the rows or columns Fit cuts beyond each bar anyway (below, "Two rows
  more"), that is no more than 2 less on every side, and still all of each
  bar found at first, is not shown: the trim in force stays
  (`blackbars::withinEdgeMargin()`). Such a change is an
  uneven edge the encoder left, not picture: a 10-bit HEVC copy of the
  letterboxed clip, with the Windows build's FFmpeg (run under Wine), first
  finds bars of 44 and 45 rows, then 44 and 44. Shown, it would leave a
  black line of about 4 pixels at the top and bottom of the fitted window
  until Fit is pressed again. A change of more than 2 on any side, one that
  gives back a row of a bar found at first, or one to no trim at all, is
  shown as above. So is any change where no margin was cut: subtitles burnt
  into a bar that later reach 2 rows further are text, and show.
- **Frames that change size** (a TV recording, a joined file): the trim
  comes off as soon as the second round, or the player itself, meets
  frames of another size than the ones it was found in.
- **Paused:** mpv shows the paused frame again with a new `video-crop`, but
  takes the crop from its video output's own copy of its settings, which
  that output's thread updates by itself; on a busy computer it can be late,
  and the frame then stays as it was (mpv 0.37; about once in 40 changes on
  two busy cores). The player checks what mpv shows 0.4 s after each change,
  and while paused shows the frame again if it isn't the crop asked for
  (`MpvPlayer::checkPictureTrim()`).
- **Two rows more:** mpv's renderer, scaling a cropped picture, still mixes
  in the pixels just outside the crop, so a crop right at a bar's edge
  leaves a dark line (measured: the edge row 30 % darker with bilinear
  scaling, and an encoder often leaves a dim row at the bar's edge too). So
  Fit cuts 2 rows or columns more beyond each bar (`kEdgeMargin`), but only
  where the picture meets the bar in a straight edge across the frame (half
  of a row next to the bar clear picture, in some frame that reaches it).
  Subtitles burnt into a bar are not such an edge: nothing of them is cut.
  (A crop filter would avoid the dark line on software-decoded frames, but
  on hardware-decoded ones FFmpeg's crop only marks the frame, and the
  renderer crops anyway: the margin works for both.)
- **A file that crops its own picture** (Matroska's `PixelCrop`, which
  mpv applies, or a crop its container names that the player sets as the
  file opens): not trimmed, and fitted as its crop shows it. The trim and
  that crop would both be mpv's `video-crop`: the trim never replaces a
  `video-crop` set for the file, and taking a trim off never clears one
  (`MpvPlayer::isVideoCropSetForFile()`). Files whose frames reach mpv in
  another size than the look finds them (a crop filter in the player) are
  not trimmed either; nor is a VR video's flat view, whose `video-crop` is
  the whole view.

Measured on the test clips (`tests/data/make_bar_clips.py`, 640 x 360):

| Clip | Bars found | Picture shown | Fit's window (1600 x 1000 screen) |
|---|---|---|---|
| 2.39:1 film letterboxed (46 black rows above and below) | 45 rows each (the 46th is the encoder's dim edge row) | 640 x 266 | 1600 x 665 |
| 4:3 show pillarboxed (80 black columns each side) | 79 and 80 columns | 477 x 360 | 1326 x 1000 |
| the letterboxed film fading in from black | 45 rows each | 640 x 266 | |
| no bars, fading in from black | none | 640 x 360 | |
| a night scene, black at its top, dark ground | none | 640 x 360 | 1600 x 900 |
| the letterboxed film with 0.3 s that fill the frame | 45 rows at first, none once the second round reaches those frames | 640 x 266, then 640 x 360 | |
| the letterboxed film with 0.3 s of 480 x 360 frames | 45 rows at first, none once those frames are met | 640 x 266, then whole | |
| a night view from a still camera: black sky over a lit bridge | none (black above only) | 640 x 360 | |
| a dark shot, a logo always in its black sky | none (black above only) | 640 x 360 | |
| a painting on a black wall, grain, a still camera | none (the same picture next to the black in every frame) | 640 x 360 | |
| the letterboxed film as 10-bit HEVC, reaching 2 rows into the top bar and 1 into the bottom one for 0.3 s | 45 rows each at first; 43 and 44 once the second round reaches those frames: within the margin | 640 x 266 throughout | 1600 x 665 |
| the same, reaching 3 rows into the top bar only | 45 rows each at first; then none (the top's black ends too far from the picture's usual edge to be a bar, and the bottom's has no pair) | 640 x 266, then 640 x 360 | |
| a 4 s letterboxed clip with one keyframe (320 x 180, 22 black rows above and below) | 22 rows each, from the closer look | 320 x 132 | |
| the same, reaching the frame's top for 0.3 s | none (one frame of the closer look is enough) | 320 x 180 | |
| the same clip with five keyframes, filling the frame for 0.3 s between two of them | 22 rows at first, none once the closer look reaches those frames | 320 x 132, then 320 x 180 | |
| a lit painting on a black wall, 4 s, one keyframe, the light going up and down again | none (one picture, however bright) | 320 x 180 | |

`tst_window_size` checks, in the pixels mpv drew, that the fitted window
shows no black edge and no edge row or column darker than the picture
inside it; without the two rows more, the letterboxed clip shows black rows
at the top and bottom.

## Rule 3: remembered size and position

Saved: the window's client geometry (its normal geometry while maximised or
full screen), its frame margins, the name of its screen, that screen's
scaling and top-left corner, and whether it was maximised. At start-up,
`restorePlacement()` decides where it goes:

0. If that screen has moved since (`followedScreen()`), the window moves
   with it. Global coordinates start at the primary screen's corner (on
   macOS the display with the menu bar), so every screen's position changes
   when another one becomes primary: a MacBook closed with an external
   display attached, the menu bar dragged to another display, a laptop
   unplugged from its big screen. The window then comes back at the same
   place on the same screen, rather than at its old coordinates. Not when
   two screens share the name (two monitors of one model), or for settings
   saved before the corner was.

   If that screen's scaling has changed since (Windows' display settings
   went from 125 % to 150 %, say), the window keeps its *physical* size and
   place on it (`rescaledPlacement()`): a window that filled the left half
   of the screen still fills the left half, instead of coming back a fifth
   larger and being shrunk to fit. Settings saved before the scaling was
   remembered come back as before.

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
   so a 40 px title bar and 8 px side and bottom borders are assumed: on a
   screen too small for the default (1920 x 1080 at 175 %, 1366 x 768 at
   125 %) the window shrinks with room for them, so the frame the window
   system draws (a Linux window manager's bottom grip, Windows' 1 px line)
   is on the screen too. With a remembered frame, only its title bar counts
   in steps 3 and 4, as in step 1.

It comes back maximised if it was maximised. Full screen is not restored: the
window comes back at its normal size.

**To the pixel at any scaling (Windows).** Windows sizes a window in
physical pixels, and Qt reports it in logical ones, rounded: at 150 % a
window 880 px wide is 586.67 logical pixels, reported as 587, and 587 set
back is 880.5 physical pixels, which Qt rounds to 881. So a window the
person left at 880 x 500 at 50,70 came back at 881 x 500 at 50,71 (measured
under Wine at 144 dpi; at 125 %, 175 % and 200 % the same happens to other
sizes). The client area's physical pixels are therefore saved beside the
logical geometry (`nativeGeometry`, from `GetClientRect`), and right after
the window is shown it gets them exactly (`exactNativeGeometry()`), before
its first picture is drawn. Only where nothing changed since the save: the
same screen by name, once, at the same scaling and corner; the placement
used as saved (step 1, not moved, shrunk or rescaled); not maximised; and
the saved pixels still round to the saved logical geometry, so pixels that
an older version left beside a newer size are ignored. Undo after a Fit
brings back the person's own pixels the same way. Started maximised, the
normal size it returns to is Qt's rounding. macOS sizes windows in points,
whole logical pixels, so it saves none and needs none; nor does Linux, where
the app does not ask the window system.

**The playlist comes back as it was left.** The open panel takes its part
of the window beside the picture (rule 2, "With the playlist open"), so the
picture's size depends on it as much as on the window's. Each opening and
closing is remembered in the setting `view/playlistOpen`, and the app's
start (`MainWindow::useAppDefaults()`) opens or closes the panel before the
window shows. The window comes back at its remembered size as above, and the
picture at the part of it the panel leaves, as it was: after a Fit with the
playlist open, the film comes back whole beside the panel with no bar.
Bringing the panel back only moves where the picture ends: nothing resizes
or fits the window, and the keyboard rests on the video, not in the list. A
first start, or a setting that was never written, keeps it closed. The
panel's width is fixed (300 px, half of a narrower window), so there is no
width to remember.

**While the player runs**, a monitor can go too (a laptop unplugged from its
big screen, a resolution lowered, the screens rearranged). Windows and macOS
move windows off a monitor that is gone; X11 window managers may not. So
after any change to the screens, once they have kept still for 0.3 s, a
normal window that is lost (`isWindowLost()`: less than half of it on the
screens' available areas, or under 100 px of its title bar, so it can't be
grabbed) is placed again by the same steps 2-4. So is a window now larger
than the screen it is on (`isWindowTooLarge()`: its client area and title
bar wider or taller than that screen's available area, and not wholly on
the screens): the screen got smaller under it, by a lower resolution, a
larger scaling (Windows keeps a window's logical size then, while the
screen's shrinks), a smaller monitor in place of a larger one, or one of
two monitors the window was stretched across unplugged. It is shrunk onto
that screen, keeping its shape, as a start-up would do, instead of sticking
out past the screen's edges with its controls out of sight; as at a
start-up, the size the user chose stays the remembered one (below), so a
screen that is smaller only for a while doesn't take it away. A window the
user left hanging partly off an edge, title bar in reach, stays where it
is, and so does one across two monitors side by side, wholly on them.
Maximised and full-screen windows are left to the system, until they are
made normal again: the system then puts back the normal place it
remembered, which may be on the monitor that went (X11 window managers do
this), so the same check runs 0.3 s after any change back to normal (from
maximised, full screen or minimised).

**What is saved stays until the user changes the window.** If the start had
to adjust the saved placement (another scaling, other screens), the window
saves nothing until it is moved, resized or fitted: a start at the old
scaling, or with the old screens, gets the old placement back exactly,
rather than a size rounded or shrunk at each start. Maximised, or made
normal again, at that same normal place, only whether it is maximised is
saved: a window started maximised on a screen smaller than the size the
user chose comes back shrunk when they make it normal, and that size stays
the remembered one. The same holds after a window was shrunk onto a screen
that got smaller while the player ran, or onto another, smaller screen when
its own monitor was unplugged: with the larger screen back, the next start
opens at the size the user chose. (A window manager that nudges the window
by a pixel or two doesn't count as a change.) A window only moved, at its
own size, because it was lost is different: its new place is saved.

`savePlacement()` / `loadPlacement()` store it in `QSettings` under
`window/` (x, y, width, height, frame margins, screen, scale, screenX,
screenY, maximized, and on Windows nativeX, nativeY, nativeWidth,
nativeHeight). Missing or absurd positions and sizes count as nothing saved;
unreadable frame margins as none; anything but `true` as not maximised;
unreadable physical pixels as unknown.

**Known limit:** on Windows with monitors at different scaling, Qt's logical
coordinates leave a gap between those screens, so a window that spanned them
is moved wholly onto one at the next start.

## Rule 4: Fit sets the remembered size

After Fit is applied, `placementAfterFit()` gives the placement to save, so
the fitted size survives a restart; keep-size then keeps it for every file
opened afterwards. Fit that did nothing (audio) changes nothing.

A Fit by the button (or **W**) can be taken back: `WindowSizer::undoFit()`
puts back the normal geometry and maximised state from before the press, and
saves that as the remembered placement, so keep-size goes back to the person's
own size. A picture that Fit trimmed of its bars shows whole again
(`PictureTrim::takeOff()`), also if an earlier press trimmed it: if it was cut
wrongly, that is the way back. Fit pressed after that looks for bars again. It
is offered (the bar's **Undo**, **Ctrl+Z**, **Undo Fit** in the menus) only
while the window still has the fitted geometry, is normal and has no Fit on
its way (`canUndoFit()`); moving or resizing the window ends it. Fits pressed
one after another go back to the size from before the first. The automatic Fit
can't be undone (its setting is the way back), and nothing of this is kept
across a restart. If that window is no longer on a screen, or larger than its
screen now (a monitor unplugged or made smaller since the Fit), Undo places it
as a start-up would (`restorePlacement()`); shrunk onto a smaller screen, the
person's own size stays the remembered one, as when a screen gets smaller
under the window, also when it is lost and when it is maximised again and then
made normal.

With a playlist cleared just before the Fit, both can be undone: the bar,
and **Ctrl+Z**, take the newer one first (the Fit), and then offer the list
again for the rest of its own few seconds (`MainWindow::endFitUndoOffer()`).
The other way round (Fit, then Clear), the list comes back first. A double
click on the bar's **Undo** undoes one thing.

## In the app

`src/ui/WindowSizer` applies these rules to the player window; `MainWindow`
only creates it and calls it. It resizes the window
only at start-up, when the user presses Fit, and for the automatic Fit (rule 1).

- **Start-up:** `restore()` sets the remembered geometry before the window is
  shown; `showRestored()` then shows it, maximised if it was.
- **Monitors changing:** it listens for screens added or removed and for
  screens' geometry and available-area changes, and 0.3 s after the last one
  (`kScreenSettleMs`) brings a lost window back (rule 3, above). The move is
  saved like any other.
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
  waits. If the system reports the state while the change is being made
  (Qt on macOS un-zooms a maximised window at once, and says so before the
  window's own state event), the change counts as done straight away, so a
  Fit from maximised doesn't wait the 2 s. A change asked for while macOS
  animates into or out of full screen never reaches macOS: until the
  animation ends, Qt takes the window to be in the state it had before. So
  when the system reports that full screen has ended, or begun, against
  what was asked for last, `WindowSizer` asks once more, and the window
  ends as the person asked last. Full screen again right after Fit in full
  screen: the window goes back into full screen, and the Fit is dropped.
- **Fit** (the control bar's button, **W**, the right-click and macOS menus):
  - The controls float over the video and count for nothing. Chrome is
    measured as whatever the window holds around the video widget, so a
    menu bar would be counted. The open playlist is passed apart, as
    `FitRequest::sidePanel` (`WindowSizer::setSidePanel()`), because its
    width depends on the window's: Fit places it at the width it will have
    in the fitted window.
  - `sourceHeight` comes from mpv's `video-out-params` (`h`, or `w` when the
    video is turned by 90 or 270 degrees): what the video output uses.
  - The minimum size passed is the window's own minimum, at least a
    160 x 90 video area (`WindowSizer::kMinimumVideoArea`), and on Windows
    the smallest window the system allows. So a very thin strip of video
    gets a usable window that Windows accepts, with bars at its sides.
  - The first press for a file looks for black bars in its picture
    ("Bars inside the picture", above) while the window goes back to
    normal, and fits once both are done; the window state changes at once,
    as before. If another file starts before the look has answered, the
    Fit is dropped.
  - From maximised or full screen the window goes back to normal first, and
    Fit runs once that change is confirmed (above). If another file starts
    meanwhile, with a video of another size, the Fit is dropped: it was
    for the other file.
  - The window system may report the window normal before the window has
    a normal window's frame. openbox draws no side or bottom border on a
    maximised window (frame 0,19,0,0 against 1,20,1,5 at 100 %), reports
    the state first, and gives the borders back with the window's normal
    geometry: in the same moment, or 0.05-0.12 s later on a busy computer.
    Fitted with the maximised frame, a 4K video's window on a 1920 x 1080
    screen was 6 px taller than the free area once its borders came back;
    the check after a monitor change then shrank it, and the picture had a
    thin bar (2 runs in 5 under Xvfb). So when the frame
    still reads as that of the state left, and the window had another one
    when it was last normal, the Fit waits for the window to move or
    resize with another frame, for at most 0.2 s (`kFrameWaitMs`), and
    then uses the frame it had when it was last normal: the one the window
    manager gives back. Where a maximised window has the frame of a normal
    one (Windows, macOS, most window managers) nothing waits. Leaving full
    screen, a frame of none is treated the same way.
  - The fitted placement is saved at once (rule 4). After a Fit that
    followed leaving full screen or maximised, if 0.4 s later the window
    has a size the system put back (an animation finishing, a window
    manager restoring its own size), Fit is applied once more. Only once,
    and only for those sizes: the normal size from before the Fit, the
    full-screen or maximised size, or a frame filling the free screen area
    (2 px of slack for rounding). A move, or a resize to any other size,
    even within those 0.4 s, is the user's and is kept. Also once if the
    window kept the fitted size but its frame has changed since the Fit
    measured it: a window manager that gave the borders back only after
    the Fit's wait for them, with other borders than the window had when
    it was last normal, which would leave the window past the screen's
    edges. A frame heard only after that check (0.6-0.8 s late on a busy
    computer) does the same when it comes, for up to 10 s after the Fit,
    while the window keeps the Fit's size and place. If the person resized
    or moved it first, or another video started (the window keeps its
    size for it), the window is not fitted again; it is checked against
    the screen with its new frame instead: an edge that was on the screen
    by the frame the Fit used, and reaches past it with the new one (the
    title bar 6 px above the screen's top, under openbox, for a window
    whose Fit spanned the screen's height), comes back, the window moved
    at the size it has. It is not placed as after a monitor change,
    unless the monitors changed too: a window as tall as the screen
    after a Fit to a 16:9 video counts as larger than it with the new
    title bar, and so was pulled back from where the person had just
    moved it, and shrunk. An edge the person had put past the screen
    stays.
  - Until that check has run, and while a Fit waits for its look for bars,
    the check after a monitor change waits too (it runs again 0.3 s later).
    Run first, it took a window that the borders given back had pushed
    past the screen's edge for one the screen had shrunk under, and made
    it a few pixels smaller, out of the video's shape (a thin bar), and
    the check after the Fit took that size for the user's, and kept it:
    with a frame remembered narrower than openbox's (0,14,0,3 against
    1,20,1,5), every time. In the look for bars, under load, the window
    still at its maximised size was shrunk the same way, and the Fit
    taken for resized by the user, and dropped. A monitor change in that
    second is handled once the Fit is done.
  - On Linux (X11) at 150 % or 175 %, Qt asks the window manager to resize
    the window in steps of one logical pixel, which are 2 physical pixels
    there, and the window manager cuts any other size down by a pixel: a bar
    again. The steps count from the window's base size (Qt's own is minus
    one step) or, for a window manager that takes that for unset, as openbox
    does, from its minimum size. So before it asks for a size (a Fit, the
    remembered place at start-up, a move back onto the screens),
    `WindowSizer` sets both so the steps go through that size
    (`sizing::stepOrigin()`: the base a logical pixel or two, the minimum at
    most a pixel or two over the window's own). Any size is then made as
    asked, and Fit picks sizes as on Windows and macOS
    (`FitRequest::logicalPixelSteps` false). Windows and macOS make any size
    asked for, so nothing changes there.
  - Each Fit logs the video size, the window chosen, the screen and whether
    there is a bar, and warns if the video area's physical size differs from
    the one Fit computed, or if 1 s later the window system has made the
    video area another size than asked.

`tests/tst_window_size.cpp` tests all this in the real window: on Linux
under a virtual display (CI does), and on Windows and macOS on the real
desktop (BUILDING.md, "Tests"). `tests/tst_screens.cpp` does the same with
two monitors (Linux only: one virtual display split into two RandR monitors,
which it unplugs and plugs back in with the build's own `vp_xrandr`, or
`xrandr` where that is missing): restored on the second
monitor; restored after that monitor is gone, at its size or shrunk to the
screen that is left; brought back when the monitor is unplugged while the
player runs, also when the window was maximised or full screen there and
is made normal afterwards (by the player, or by the window manager, which the
test plays by setting `_NET_WM_STATE`), including when the player's change
back to normal is confirmed only after the check that follows it, as on
macOS (`WindowSizer::setStateChangeTimeoutForTests()` makes confirmation
slower than `kScreenSettleMs`); shrunk onto its monitor when that monitor is
swapped for a smaller one while the player runs (Qt 6.4 on X11 doesn't
report a monitor's new size when it is resized in place, so the test plugs
a smaller one in over it and unplugs it), its title bar counted (a
frame remembered from the last run stands in for the window manager's),
the size the user chose still the remembered one when the larger monitor
comes back, a change of theirs after the shrink remembered again, and left
alone across both monitors; the size the user chose also kept when the
window, lost with its monitor unplugged, is shrunk onto a narrower one, and
when it started maximised on a smaller monitor and is made normal, and the
same two through Undo after a Fit; brought back no smaller and no larger than the
window's own minimum size, also at 150 % and 175 % (`tst_screens_at_1.5x`
and `_1.75x` run that one test scaled), where the minimum moved onto the
window manager's steps had kept it a pixel or two wider; and Fit sized to the
screen holding most of the window.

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
// are zero. Never resize on file load (rule 1).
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
