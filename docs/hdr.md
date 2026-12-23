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
| macOS | the Windows build's mpv commit, after 0.42 (built from source) | gpu-next | spline |
| Windows | a build of mpv's code after 0.42 (shinchiro) | gpu-next | spline |

Since November 2026 libmpv's render API draws with gpu-next unless an app
asks for another renderer. Its default curve, spline, drew HDR's reference
white (203 cd/m2, where faces and white walls sit) at about half the
screen's brightness, so every phone video looked dim and dull on Windows
(the macOS build drew with gpu until it moved to the same mpv, for Dolby
Vision profile 5: below).
BT.2390 keeps it at about 70 % (CIELAB L* 86) and still shows highlights
above it as brighter, not as one flat white.

## How it is measured

`tests/tst_hdr_colour.cpp` plays clips with known colours
(`tests/data/make_hdr_clips.py`: an SDR test picture, the same picture as
HLG, HDR10 with its metadata, Dolby Vision 8.4 and Dolby Vision 5) in the real window and
reads the window's pixels from the screen. It checks the colour difference
to the picture (CIEDE2000), how colourful the colours stay, that white is
not dimmed, that black stays black and dark grey is not lifted, and that
two patches above white (400 and 1000 cd/m2) stay brighter than white and
than each other. It also checks that mpv reads each clip's colours as the
clip declares them (transfer, primaries, YCbCr matrix, range: mpv's
`video-out-params`), which is exact: a wrong matrix or range moves the
picture too little to tell from the measured colours alone.

With no monitor, or one that is off or locked, every point can read as white,
as on the owner's PC in the first two checks of 0.7.0. So where all patches read
alike, the test looks for plain colours in a window of its own, without the
player. If those are missing too, it fails with `NO SCREEN`: nothing was
measured. If they are there, it is the player's fault, and fails as one.

### One renderer, two pictures

mpv's gpu renderer (Linux and macOS builds) measures each frame's
brightness and dims bright scenes (`hdr-compute-peak`), but only where
OpenGL has compute shaders (OpenGL 4.3). Linux CI's software OpenGL has
them. A Mac's OpenGL stops at 4.1 and has none, so mpv turns the
measuring off there ("Disabling HDR peak computation" in its log), and the
same clip comes out brighter and closer to the picture. Both pictures are
right; the limits hold for both with room to spare. The Mac-like numbers
were measured with mpv 0.42.0 (the macOS build's version) on OpenGL
limited to 4.1 without compute shaders, not on a Mac.

Measured in the window (HDR10 clip; the HLG clip is within 1 of each):

| Picture | Colour difference | Colourfulness | White (L*) | 400 over white | 1000 over 400 |
|---|---|---|---|---|---|
| gpu renderer with frame measuring (Linux CI), BT.2390 | 6.5 | 89 % | 85.6 | 10.6 | 3.7 |
| gpu renderer without it (OpenGL 4.1: macOS before it moved to gpu-next), BT.2390 | 1.7 | 98 % | 91.3 | 7.0 | 1.7 |
| gpu-next (Windows, macOS; with or without compute shaders), BT.2390 | 3.7 | 90 % | 85.9 | 9.3 | 4.8 |
| gpu-next measuring each frame (NVIDIA RTX 4090, Windows), BT.2390 | 5.8 | 86 % | 82.0 | 10.2 | 7.2 |
| the same, HLG clip | 6.0 | 85 % | 81.4 | 10.3 | 7.5 |
| gpu-next, Dolby Vision 5 clip | 4.1 | 94 % | 85.6 | 9.3 | 5.1 |
| gpu renderer, Dolby Vision 5 clip (Dolby Vision ignored) | 28.0 | - | - | - | - |
| gpu-next, its own spline (before) | 8.9 | 81 % | 74.8 | 11.2 | 14.0 |
| clipped (`tone-mapping=clip`) | 6.0 | 89 % | 88.6 | 11.4 | 0.0 |
| HDR signal sent to the screen (`target-trc=pq`) | 16.3 | 39 % | 62.1 | 7.0 | 9.3 |
| HDR read as SDR (colour tags ignored) | 16.3 | 39 % | 62.1 | 7.0 | 9.3 |
| limits the test sets | at most 7.5 | at least 83 % | at least 80 | at least 3 | at least 0.5 |

Without frame measuring, BT.2390 puts 1000 cd/m2 at the screen's white and
400 just below it (pixel value 250 of 255), so "1000 over 400" is small
there; clipped, it is exactly 0.

On that NVIDIA card gpu-next draws HDR a little darker, and its measuring
is why: `hdr-compute-peak=no` gives the numbers of the row without the card
to the digit. The app leaves the measuring on. It is there for films
mastered far brighter than most of their scenes, which would look dim
without it.

Each clip plays as the first file of a new window, and the clips once more
one after another in one window (with an HDR10 clip that lost its tags
between SDR ones: the next file gets its own colours back). libmpv before 0.38 (Linux CI) keeps the
first file's colours when only the colours change from one file to the
next (mpv fixed that in 0.38), so that part skips there.

## HDR10 that lost its colour tags

Some converters and muxers drop a file's colour tags (transfer, primaries,
matrix) but keep the HDR10 metadata in the stream (mastering display,
content light level). mpv then guesses an SDR picture and shows it grey and
washed out (the "HDR read as SDR" row above). That metadata only goes with
HDR10, so when the decoder reports it and no transfer tag
(`video-dec-params`: `gamma` "auto" with `max-luma` or `max-cll`), the app
shows the file as HDR10: PQ, and BT.2020 for the primaries and matrix that
are untagged too (`playback::untaggedHdr10Filter()`, applied by
`MpvPlayer::checkUntaggedHdr()` as a `format` video filter for that file
alone). Tags the file has are kept; a file with no HDR metadata, such as a
10-bit SDR encode without tags, is left alone; so is Dolby Vision.
The filter also repeats the file's HDR metadata (`min-luma`, `max-luma`,
`max_cll`, `max_fall`): mpv drops it when a filter changes the transfer, and
without it the Windows build's tone mapping assumed the brightest possible
master and showed the clip too dark (white at L* 68 against 86 for the
tagged file, colour difference 12.2, under Wine). mpv's `format` filter
takes these four options from libmpv 0.41 on (`video/filter/vf_format.c`
has none of them up to 0.40). Older libmpv refuses the filter, which
changes nothing on screen: 0.38 to 0.40 log an error line for each such
file, and 0.37 (Ubuntu 24.04) then freed the refused filter's settings
twice when the next file started: the player crashed on Next from one such
file to another. So the app sets no filter before 0.41
(`playback::formatFilterTakesHdrData()`, from `mpv-version`; `tst_player`'s
`untaggedHdrColoursLeftToAnMpvThatRefusesThem` plays such files one after
another, and fails on any refusal).

The filter is set when the decoder's first report arrives, so the first
picture or two may show the guessed colours. The app first asks mpv whether
the file is Dolby Vision, and drops the answer if a file was asked for (Next)
or playback stopped (Clear) since the question: mpv may already be past the
file, and the filter would land on the next one. The filter is written as a
file-local option, which mpv applies at once, takes away when the file ends,
and refuses when no file is playing (`tst_player`'s
`untaggedHdrColours...` tests). It goes after the filters the file already
has: a container's crop (crop.md) sets its own cutting filter for the file
before it opens, and the colours must not replace it. mpv's `format` filter
works the picture's shape out again from the frame it gets and the crop
mark on it, which goes wrong after a container's crop (a 320x140 cut came
out 448x140) and with a crop left as mpv's own mark (411x140 for 320x140).
So in those cases the filter also states the shape (`dw`, `dh`:
`playback::untaggedHdr10Shape()`), in the pixel shape mpv shows
(`video-params`, which holds the container's pixel shape, such as an MP4
`pasp` box or a Matroska display size; the decoder's report has only the
stream's). Everything the decision needs is asked of mpv at once, so the
answers describe one moment of one file. A trim of burnt-in bars works on
screen (`video-crop`), after all filters, and needs nothing. Brightness values past 10000 nits, which the
filter refuses, are capped. With libmpv before 0.41 the app sets no
filter (above), and before 0.38 the change would not reach the screen
anyway (the same "colours only" limit as above), so `tst_hdr_colour` skips
that clip there, and `tst_player`'s tests of the filter skip; the Windows
and macOS builds have newer libmpv. A file with no tags and no HDR metadata can't be told from
SDR, and stays as mpv guesses.

Not covered here: hardware decoders (CI machines have none).

## Dolby Vision profile 5 (streaming services)

Profile 5 is what streaming services send in Dolby Vision, and what their
downloads hold: 10-bit HEVC whose picture is not YCbCr at all but Dolby's
own colour space (IPTPQc2: intensity and two colour-difference channels of
PQ-coded LMS), full range, with no colour tags. Each frame carries Dolby
Vision metadata (an RPU) that says how to turn it into an HDR picture:
reshaping curves, a matrix to LMS, and LMS to RGB. Other Dolby Vision
profiles (8.1 with an HDR10 picture underneath, 8.4 with HLG) still look
right to a player that ignores the metadata; profile 5 doesn't: read as
YCbCr, red comes out magenta, green orange, blue green, and greys tinted.

mpv applies the metadata only in its gpu-next renderer (libplacebo). Its
old gpu renderer throws it away (`mp_image_params_restore_dovi_mapping()`
in `video/out/gpu/video.c`) and shows the IPT values as YCbCr. libmpv's
render API, which the app draws with, has gpu-next only from client API
2.7 (mpv after 0.42, November 2026); mpv 0.42.0 and older render with gpu
alone. So the macOS build moved from mpv 0.42.0 to the Windows build's mpv
commit (`packaging/macos/build-libmpv.sh`): both builds now draw with
gpu-next and show profile 5 right. FFmpeg (8.0) and libplacebo (7.387)
stay as they were: FFmpeg's HEVC decoder hands mpv the metadata, and
libplacebo 7.387 applies it.

Measured in the app's window, on the engines each installer bundles (built
on Linux from the same sources), a profile 5 clip against the same picture
as HDR10 (mean CIEDE2000 over the 15 patches):

| Engine | Profile 5 against HDR10 |
|---|---|
| macOS, mpv 0.42.0 (before) | 28.0: green and purple |
| macOS, the Windows build's mpv (now) | 1.6 |
| Windows | 1.6 |
| Linux CI (Ubuntu 24.04's 0.37; Ubuntu 26.04's 0.41) | 28.0 |

The clip (`tests/data/hdr_dv5.mp4`, `make_hdr_clips.py`) is the test
picture turned into IPTPQc2 by the exact reverse of what the RPU describes
(Dolby's standard profile 5 matrices; `dovi_tool generate --profile 5`
writes them, with reshaping that leaves the values as they are), so a
player that applies Dolby Vision shows the HDR10 picture. Real profile 5
streams use the same matrices and real reshaping curves, which libplacebo
applies the same way; no real streaming file was available to test with.
`tst_hdr_colour` checks the clip like the other HDR clips, and skips it
with libmpv older than client API 2.7, which can't show it (Linux CI).

Moving the macOS build to gpu-next changed ordinary HDR on the Mac a
little: its HDR10 test picture came out as the Windows build shows it
(colour difference 1.7 to 3.7 against the picture, white at L* 86 instead
of 91), and an SDR picture stayed the same (mean CIEDE2000 0.4 between the
two renderers, measured without mpv's gpu-dumb-mode on OpenGL 4.1).
