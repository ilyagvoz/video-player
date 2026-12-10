# Crops in the container: "show only this part"

Some files say in their container, not in the video stream, that only a part
of each stored frame is the picture:

- **MP4 and QuickTime: the clean aperture** (a `clap` box in the video's
  sample description). Some cameras and ProRes files carry one; a 640x480
  frame may say "show the middle 640x360".
- **Matroska and WebM: PixelCrop** (`PixelCropTop`, `-Bottom`, `-Left`,
  `-Right` in the video track).

A crop inside the video stream (H.264's and HEVC's own cropping, as in every
1080p file, which stores 1088 lines) is applied by FFmpeg as it decodes, and
needs nothing from the player. Black bars that are part of the picture's
pixels are not a crop at all.

## What went wrong

Measured with the clips in `tests/data` (`crop_*`, `color_640x480_*`) on
Ubuntu's mpv 0.37 with FFmpeg 6.1 and on mpv 0.42 with FFmpeg 8.1 (the
engine of the Windows and Mac builds), each with mpv's full renderer and
with its simple mode (`gpu-dumb-mode`, which CI's software OpenGL uses), and
on the Windows build itself, under Wine (`scripts/wine`), with its own libmpv:

| File | Before | Now |
|---|---|---|
| MP4 clean aperture 640x360 of 640x480 | the whole 640x480 frame, bars and all; Fit sized the window to it | 640x360 alone; Fit sizes to it |
| MKV PixelCrop 640x352 of 640x480 | cropped, but the top and bottom rows darker: 63,132,186 against the picture's 47,142,215 | every edge row and column the picture's colour |

FFmpeg 8 reads the clean aperture (as `AV_PKT_DATA_FRAME_CROPPING` side data
on the stream), but mpv, up to 0.42 at least, never passes it on. mpv reads
PixelCrop itself and crops in its renderer: the frame goes to the graphics
card whole, and as the renderer scales the picture and fills in the colour
(stored at half height), it reads the stored rows just outside the crop, the
black bar, into the picture's edge rows.

## What the player does

`src/player/ContainerCrop.cpp` reads the crop from the file's headers before
mpv opens it, on a thread of its own for each file while mpv's `on_load`
hook waits (`LocalStreams.h`, where the player decides how other odd files
are opened): the box headers on the way to the first video track's sample
description in MP4 and QuickTime, the elements on the way to the track list
in Matroska. It reads no media, skips `mdat` and finds the track list by the
seek head rather than reading clusters, and gives up on anything damaged or
cut short (a Matroska file still being copied is read as far as it goes).

On a network share each read the drive is asked for can wait for the
server, so the headers are read in a few large reads and walked in memory:
the file's first 8 KiB (most files' whole header region, mkvmerge's 4 KB of
reserved space included), then, for what lies past it, more at a time, but
never past the end of the part being walked:

- **MP4.** Until the movie box (`moov`) is found, a read past the first
  8 KiB takes only a box's header, or, in the file's last 64 KiB, the rest
  of the file (a movie box at the end). A movie box of up to 2 MiB is then
  read whole, so a video track behind a large sound track (an hour-long file
  with its sound stored first) costs no read of its own; a larger one is
  read 64 KiB at a time, so a giant movie box never becomes one huge read.
  mpv then reads the movie box again: a client that keeps what it read
  (Windows, macOS 13 and later, by default) serves it from memory, but on
  a share with no such cache an hour-long MP4 with its movie box last
  opens about 0.15-0.3 s slower (measured on Samba at 20 ms, 100 Mbit/s).
- **Matroska.** Inside the track list, a read stops at its end: a track
  list that runs past the first 8 KiB (behind a large subtitle header) is
  read to its end and no further. Between the
  segment's elements, a read stops at the element that the seek head names
  next after the track list, or after 64 KiB.

An MP4 or Matroska file takes one or two reads; three where the movie box
starts past the first 8 KiB, but not in the file's last 64 KiB; more only
where a movie box over 2 MiB holds its video track past its first 64 KiB. Walking the
headers one by one took 20 to 50, each a round trip (up to a second per
file on a share that answers each read in 20 ms). The file is opened
unbuffered, so the drive is asked for those reads alone. Every byte they
take is one that mpv reads too as it opens the file (it reads the whole
movie box, or track list, before it plays), and none is of the media past
the first 8 KiB, but in two Matroska layouts: a track list that starts
past the first 8 KiB with nothing named after it before the first cluster
(mkvmerge's files with a title over about 4 KB) takes up to 64 KiB of that
cluster, which mpv reads next, and so does one that comes after a cluster
(which no common muxer writes). So on a share that goes silent part-way the
reader waits no sooner than mpv would (`tst_closing` and the
`app_*_with_drive_silent` tests).

For a file with a crop, these settings hold for that file alone
(`file-local-options`):

- `vf=lavfi-crop=w=[min(W,iw)]:h=[min(H,ih)]:x=X:y=Y:exact=1`: FFmpeg's crop filter cuts the part
  out of each frame in memory, before the renderer sees it. The renderer gets
  a frame that is the picture and nothing else, so nothing outside it can
  bleed in. `exact=1` keeps an odd offset exact where the colour is stored at
  half size. The `min()` keeps the filter working on a frame smaller than the
  container said (a stream that changes size part-way): mpv drops a filter
  that fails, and would show the frame uncut under the `video-crop` below.
- `video-crop=WxH+0+0` (the whole cut frame): a Matroska crop that mpv read
  itself stays marked on each frame as it leaves the filter, and mpv would cut
  it a second time out of the cut frame (640x240 of 640x360). This puts all
  of the cut frame back on view.
- `hwdec`, where the graphics chip decodes: its copy mode
  (`playback::copyBackHwdec()`: `auto-safe` becomes `auto-copy-safe`,
  `videotoolbox` `videotoolbox-copy`). FFmpeg's crop filter cuts only frames
  in memory; a frame still on the graphics card it would only mark, adding to
  the Matroska mark, for the renderer to crop.

Another filter for the same file goes after the crop's, never in its place:
HDR10 whose colour tags were lost gets a `format` filter for its colours
(hdr.md), added to this list, with the cut picture's shape stated in it.

The picture's size (`video-out-params`) is then the cut frame's, so the
window-size rules and Fit work on it as on any other file: the picture
fills the user's window, and Fit sizes the window to the part shown
(docs/sizing.md).

If a later mpv starts to crop clean apertures itself, in the decoder, the
frames arrive already cut: the filter finds the part's size equal to the
frame's and cuts nothing. If it marks them for the renderer instead, as it
does PixelCrop, the filter cuts and `video-crop` clears the mark, as for
Matroska now.

## Limits

- The crop is the first video track's. A file with several video tracks
  whose first has a crop and another, chosen instead, has none or another,
  gets the first's.
- Where a copy mode can't copy a frame back, mpv falls back to software, and
  the app remembers that codec as failing on the graphics chip
  (`PlaybackPolicy.h`, hwdecmemory), for every file. No machine here has a
  graphics chip that decodes, so the copy modes run on the owner's own
  computers only: CI and Wine decode in software.
- A frame left on the graphics card (an `hwdec` value with no copy mode)
  would reach the filter, which then only marks the part; `video-crop` would
  show the frame's top-left corner instead. The app sets only `auto-safe` and
  `videotoolbox`, which have copy modes (`copyBackHwdec()` turns each entry
  of a list too).

## Tests

- `tst_container_crop`: the reader, on the clips (centred, off the centre,
  four uneven sides), on files with no crop, on made-up clean aperture boxes
  (fractions, offsets, the whole frame, broken values, a sound track) and on
  files cut short at every few bytes; and that the headers take one or two
  reads (three where the movie box lies past the first 8 KiB, media after
  it), none past an MP4's movie box but the file's first 8 KiB; and, for
  rarer layouts (a video track behind 800 KB of sound tables, a track list
  past the first 8 KiB), two or three reads with nothing of the media, and
  no read over 64 KiB in a movie box over 2 MiB; a damaged seek head that
  names a place inside the track list still gets it read in two.
- `tst_player` (`displaySizeOfTurnedAndNonSquareVideo`): headless libmpv
  reports each clip at the size of its part, with frames as high as it; a
  clean aperture turned 90 degrees is cut, then turned (352x640).
- `tst_window_size` (`containerCropShowsOnlyItsPart`): in the real window
  (on Linux, and as a Windows program under Wine),
  the picture fills the user's window with clean edge rows, Fit makes a
  bar-free window for the part, the solid-colour clips' edge rows and
  columns are the middle's colour within 6 levels after Fit, and the
  four-colour clips show each quarter nearest its own colour.

With the settings taken out, all four window rows fail, on Linux with both
engines and on the Windows build under Wine: the clean aperture
clips show 640x480, the Matroska ones have darker edge rows (29 levels off
in blue) and a black row after Fit. With them, the edges match the middle
to the level.
