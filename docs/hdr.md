# HDR video (phones) on an ordinary screen

Phones film in HDR by default: 10-bit HEVC in HLG (iPhone, most Android
phones), HDR10 (PQ) or Dolby Vision 8.4, whose picture underneath is HLG.
An ordinary (SDR) screen can't show HDR's brightness, so the player must
fit it to the screen (tone mapping). Without that the picture looks grey
and washed out; with too hard a curve, dim and dull; with brightness
above white cut off (clipped), skies and lamps turn into flat white.

## The rule

mpv tone-maps HDR to the screen. The app sets the curve itself,
`tone-mapping=bt.2390` (`src/player/MpvPlayer.cpp`), so every build draws
HDR the same way, whatever renderer its libmpv uses:

| Build | libmpv | Renderer | mpv's own default curve |
|---|---|---|---|
| Linux (CI) | 0.37 (Ubuntu 24.04) | gpu | BT.2390 |
| macOS | 0.42.0 (built from source) | gpu | BT.2390 |
| Windows | a build of mpv's code after 0.42 (shinchiro) | gpu-next | spline |

Since November 2026 libmpv's render API draws with gpu-next unless an app
asks for another renderer. Its default curve, spline, drew HDR's reference
white (203 cd/m2, where faces and white walls sit) at about half the
screen's brightness, so every phone video looked dim and dull on Windows.
BT.2390 keeps it at about 70 % (CIELAB L* 86) and still shows highlights
above it as brighter, not as one flat white.

## How it is measured

`tests/tst_hdr_colour.cpp` plays clips with known colours
(`tests/data/make_hdr_clips.py`: an SDR test picture, the same picture as
HLG, HDR10 with its metadata, and Dolby Vision 8.4) in the real window and
reads the window's pixels from the screen. It checks the colour difference
to the picture (CIEDE2000), how colourful the colours stay, that white is
not dimmed, that black stays black and dark grey is not lifted, and that
two patches above white (400 and 1000 cd/m2) stay brighter than white and
than each other.

Measured in the window (HDR10 clip; the HLG clip is within 1 of each):

| Picture | Colour difference | Colourfulness | White (L*) | 400 over white | 1000 over 400 |
|---|---|---|---|---|---|
| gpu renderer (Linux, macOS), BT.2390 | 6.3 | 89 % | 85.6 | 10.6 | 3.7 |
| gpu-next (Windows), BT.2390 | 3.5 | 90 % | 85.9 | 9.3 | 4.8 |
| gpu-next, its own spline (before) | 8.9 | 81 % | 74.8 | 11.2 | 14.0 |
| clipped (`tone-mapping=clip`) | 6.0 | 89 % | 88.6 | 11.4 | 0.0 |
| HDR signal sent to the screen (`target-trc=pq`) | 16.3 | 39 % | 62.1 | 7.0 | 9.3 |
| HDR read as SDR (colour tags ignored) | 16.3 | 39 % | 62.1 | 7.0 | 9.3 |
| limits the test sets | at most 7.5 | at least 85 % | at least 80 | at least 3 | at least 1.5 |

Each clip plays as the first file of a new window, and the clips once more
one after another in one window. libmpv before 0.38 (Linux CI) keeps the
first file's colours when only the colours change from one file to the
next (mpv fixed that in 0.38), so that part skips there.

Not covered here: hardware decoders (CI machines have none) and Dolby
Vision metadata in the stream (the clip carries only its configuration
record; players then show the HLG picture underneath).
