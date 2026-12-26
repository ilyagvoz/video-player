#!/usr/bin/env python3
"""Makes the clips with black bars burnt into the picture, for Fit's trim
of them (src/sizing/BlackBars.h, tests/tst_black_bars.cpp,
tests/tst_window_size.cpp). Each is 640x360 (16:9), 6 s at 5 frames a
second, a keyframe every 3 frames (10 different keyframes to look at),
but bars_change.mp4:

  bars_letterbox.mp4   a 2.39:1 picture (640x268) with 46 black rows above
                       and below it
  bars_pillarbox.mp4   a 4:3 picture (480x360) with 80 black columns at
                       each side
  bars_fade_in.mp4     the letterboxed film, starting with 2 s of fade
                       from black
  bars_none_fade_in.mp4  a picture filling the frame (no bars), starting
                       with the same fade from black
  bars_change.mp4      the letterboxed film, but from 2.9 s to 3.2 s its
                       picture fills the frame, as the IMAX scenes of some
                       films do. 10 frames a second, each a keyframe, so
                       the fit's first look (at 10.6 %, 19.6 %, ... 91.6 %
                       of the file, src/player/BarProbe.cpp) passes those
                       frames by and only its second round, between those
                       places, finds them
  bars_dark_scene.mp4  a night scene filling the frame (no bars): a sky
                       black at the top, getting lighter towards the
                       horizon, with stars and a moon rising, lit windows,
                       dark ground
  bars_size_change.mkv the letterboxed film, 10 frames a second, each a
                       keyframe, whose frames are 480x360 (the same bars)
                       from 2.9 s to 3.2 s, as a joined file or a TV
                       recording can be: the first look trims, its second
                       round meets the other frames and takes the trim off
  bars_letterbox_pixelcrop.mkv  bars_letterbox.mp4 in Matroska with a crop
                       of its own (PixelCrop, 10 rows off the top and the
                       bottom), which mpv applies: Fit leaves such a file as
                       its crop shows it. Needs mkvmerge (MKVToolNix)
  bars_edge_hevc10.mkv the letterboxed film as 10-bit HEVC (x265, as many
                       films are), 10 frames a second, each a keyframe,
                       whose picture reaches 2 rows further into the top bar
                       and 1 row further into the bottom one from 2.9 s to
                       3.2 s: an edge the encoder leaves a little uneven.
                       The second round finds a trim smaller by no more
                       than the rows Fit cuts beyond each bar anyway
                       (kEdgeMargin), so the trim stays as it is
  bars_edge_far_hevc10.mkv the same, but the picture reaches 3 rows further
                       into the top bar only: more than that margin, so the
                       trim is made smaller (here it comes off: the top's
                       black ends too far from where the picture usually
                       begins to be a bar, and the bottom's has no pair)

and three shots with no bars from a camera that stands still, with black
in the scene where a bar could be, which Fit must leave whole (after
clips a review of the trim made, which an earlier version cut):

  bars_none_night_still.mp4  a night view: a black sky (with a little
                       noise) over a lit bridge straight across at row
                       126, a city below with lit windows, dark ground, a
                       car's lights moving along it. Black above only
  bars_none_dark_logo.mp4  a dark shot: a black sky over a horizon that
                       rises and falls, and a channel's white logo always
                       at rows 40-60 in the top right corner. Black above
                       the logo only
  bars_none_still_painting.mp4  a lit painting (320x200) in the middle of
                       a black wall, with film grain all over: black on all
                       four sides, the same picture in every frame

and eight short clips, 320x180, 4 s at 10 frames a second, for the closer look
at a clip with too few keyframes (src/player/BarProbe.h):

  bars_short.mp4       letterboxed (22 black rows above and below), with one
                       keyframe only, as many phone and web clips have:
                       another shot (eight stripes of other colours) every
                       0.6 s
  bars_short_change.mp4  the same, but from 2.3 s to 2.6 s its picture reaches
                       up to the frame's top, between two of the ten frames
                       a trim is made from: only the clip's other frames
                       show it
  bars_short_change_5_keyframes.mp4  the same film with a keyframe every
                       0.9 s, its picture filling the frame for those 0.3 s:
                       they are enough for a trim at first, but none of
                       them shows the frames that fill the picture
  bars_short_slow.mp4  bars_short.mp4's 40 frames at one a second
  bars_short_change_slow.mp4  the same, but a single frame, which no other is
                       made from, fills the frame
  bars_short_change_says_25.mkv  the same as that, but the file says that it
                       has 25 a second
  bars_short_change_joined.ts  bars_short.mp4's film, then the one that reaches
                       up to the top, joined end to end: in the middle,
                       time jumps back to the start
  bars_none_short_fade.mp4  a lit painting on a black wall, the light on
                       it going up for 1.5 s and down again for 1.5 s, one
                       keyframe: no bars, one still picture, however bright

The pictures of the first ones are the window test's solid blue (0x2f8fd8), a little
lighter or darker from frame to frame, with a light square moving across
it, so each frame differs from the others.

  python3 make_bar_clips.py     (in tests/data; needs numpy, ffmpeg with libx265, and MKVToolNix)
"""
import os
import subprocess

import numpy as np

W, H, FPS, SECONDS = 640, 360, 5, 6
N = FPS * SECONDS
BLUE = np.array([0x2f, 0x8f, 0xd8], float)


def picture(w, h, i):
    """The picture of frame i: the blue, brighter or darker by up to 12 %,
    and a 60x60 light square moving left to right."""
    img = np.empty((h, w, 3), float)
    img[:] = BLUE * (1.0 + 0.12 * np.sin(i * 0.9))
    x = int((w - 60) * i / (N - 1))
    y = (h - 60) // 2
    img[y:y + 60, x:x + 60] = (225, 225, 210)
    return img


def boxed(pic, top, left):
    img = np.zeros((H, W, 3), float)
    h, w = pic.shape[:2]
    img[top:top + h, left:left + w] = pic
    return img


def fade(img, i):
    """Black at first, full at 2 s."""
    return img * min(1.0, i / (2.0 * FPS))


def night(i):
    """A night scene: sky luma about 3 at the top rising to 30 at the
    horizon (row 144), twinkling stars, a moon rising from the left; a band
    of grey buildings with lit windows; dark ground with some noise."""
    rng = np.random.default_rng(1000 + i)
    img = np.zeros((H, W, 3), float)
    horizon = 144
    ramp = np.linspace(3, 30, horizon)[:, None]
    img[:horizon] = np.stack([ramp * 0.5, ramp * 0.7, ramp * 1.6], axis=-1)
    for _ in range(25):   # stars, a few pixels each
        sx, sy = rng.integers(0, W - 2), rng.integers(0, horizon - 20)
        img[sy:sy + 2, sx:sx + 2] = 200
    mx = int(60 + 500 * i / (N - 1))   # the moon, rising as it goes right
    my = int(120 - 100 * i / (N - 1))
    yy, xx = np.mgrid[0:H, 0:W]
    img[(xx - mx) ** 2 + (yy - my) ** 2 <= 15 ** 2] = (235, 230, 200)
    img[horizon:250] = (30, 32, 38)   # buildings
    for _ in range(60):   # lit windows
        wx, wy = rng.integers(0, W - 6), rng.integers(horizon + 4, 244)
        img[wy:wy + 5, wx:wx + 4] = (250, 210, 120)
    img[250:] = (14, 13, 12)   # the ground
    img[250:] += rng.normal(0, 2.0, (H - 250, W, 1))
    return img


def write(name, frames, fps=FPS, gop=3, extra=()):
    raw = np.clip(np.stack(frames), 0, 255).astype(np.uint8)
    height, width = raw.shape[1:3]
    subprocess.run(["ffmpeg", "-y", "-v", "error", "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", f"{width}x{height}",
                    "-r", str(fps), "-i", "-", "-c:v", "libx264", "-preset", "veryslow", "-crf", "30",
                    "-g", str(gop), "-keyint_min", str(gop), "-sc_threshold", "0", *extra, "-pix_fmt", "yuv420p",
                    "-color_primaries", "bt709", "-color_trc", "bt709", "-colorspace", "bt709",
                    "-an", "-movflags", "+faststart", name],
                   input=raw.tobytes(), check=True)


def h264_part(name, width, frames):
    """Raw H.264 (Annex B) at 10 frames a second, every frame a keyframe."""
    raw = np.clip(np.stack(frames), 0, 255).astype(np.uint8)
    subprocess.run(["ffmpeg", "-y", "-v", "error", "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", f"{width}x{H}",
                    "-r", "10", "-i", "-", "-c:v", "libx264", "-preset", "veryslow", "-crf", "30", "-g", "1",
                    "-pix_fmt", "yuv420p", "-bsf:v", "h264_mp4toannexb", "-f", "h264", name],
                   input=raw.tobytes(), check=True)


def hevc10(name, frames, fps=2 * FPS):
    """10-bit HEVC (Main 10) in Matroska, every frame a keyframe."""
    raw = np.clip(np.stack(frames), 0, 255).astype(np.uint8)
    subprocess.run(["ffmpeg", "-y", "-v", "error", "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", f"{W}x{H}",
                    "-r", str(fps), "-i", "-", "-c:v", "libx265", "-preset", "medium", "-crf", "30",
                    "-pix_fmt", "yuv420p10le", "-x265-params", "log-level=error", "-force_key_frames", "expr:1",
                    "-forced-idr", "1",
                    "-color_primaries", "bt709", "-color_trc", "bt709", "-colorspace", "bt709",
                    "-an", name],
                   input=raw.tobytes(), check=True)


def reaching(i, top, bottom):
    """Frame i of 60 (10 a second) of the letterboxed film, its picture
    reaching `top` rows further into the top bar and `bottom` rows further
    into the bottom one from 2.9 s to 3.2 s."""
    if 29 <= i < 32:
        return boxed(picture(640, 268 + top + bottom, i // 2), 46 - top, 0)
    return boxed(picture(640, 268, i // 2), 46, 0)


hevc10("bars_edge_hevc10.mkv", [reaching(i, 2, 1) for i in range(2 * N)])
hevc10("bars_edge_far_hevc10.mkv", [reaching(i, 3, 0) for i in range(2 * N)])


def letterboxed(width, i):
    """The 2.39:1 film (268 rows) letterboxed in a frame `width` wide, at
    frame i of 60 (10 a second)."""
    img = np.zeros((H, width, 3), float)
    img[46:46 + 268] = BLUE * (1.0 + 0.12 * np.sin(i * 0.45))
    x = int((width - 60) * i / 59)
    img[150:210, x:x + 60] = (225, 225, 210)
    return img


write("bars_letterbox.mp4", [boxed(picture(640, 268, i), 46, 0) for i in range(N)])
write("bars_pillarbox.mp4", [boxed(picture(480, 360, i), 0, 80) for i in range(N)])
write("bars_fade_in.mp4", [fade(boxed(picture(640, 268, i), 46, 0), i) for i in range(N)])
write("bars_none_fade_in.mp4", [fade(picture(W, H, i), i) for i in range(N)])
# 60 frames of 0.1 s; picture(..., i // 2) keeps the 30-frame motion.
write("bars_change.mp4", [picture(W, H, i // 2) if 29 <= i < 32 else boxed(picture(640, 268, i // 2), 46, 0)
                          for i in range(2 * N)], fps=2 * FPS, gop=1)
write("bars_dark_scene.mp4", [night(i) for i in range(N)])


def night_still(i):
    rng = np.random.default_rng(100 + i)
    img = np.zeros((H, W, 3), float)
    img[:126] = rng.normal(2.0, 0.8, (126, W, 1)).clip(0, None)   # the sky
    img[126:134] = (200, 190, 150)   # the lit bridge
    img[134:260] = (28, 30, 36)      # the city
    windows = np.random.default_rng(7)
    for _ in range(120):
        wy, wx = int(windows.integers(150, 250)), int(windows.integers(0, W - 6))
        img[wy:wy + 5, wx:wx + 4] = (250, 210, 120)
    img[260:] = (12, 12, 12)         # the ground
    cx = int((i * 21) % (W - 20))
    img[300:306, cx:cx + 20] = (255, 255, 230)   # a car's lights
    return img


def dark_logo(i):
    img = np.zeros((H, W, 3), float)
    horizon = int(150 + 60 * np.sin(i * 0.25))
    img[horizon:] = (110, 100, 90)
    img[horizon:horizon + 6] = (200, 190, 170)
    img[40:60, 520:600] = (230, 230, 230)   # the logo
    return img


def still_painting(i):
    img = np.zeros((H, W, 3), float)
    img[80:280, 160:480] = (192, 128, 64)
    return img + np.random.default_rng(500 + i).normal(0, 2.5, (H, W, 1))


write("bars_none_night_still.mp4", [night_still(i) for i in range(N)])
write("bars_none_dark_logo.mp4", [dark_logo(i) for i in range(N)])
write("bars_none_still_painting.mp4", [still_painting(i) for i in range(N)])
subprocess.run(["mkvmerge", "-q", "-o", "bars_letterbox_pixelcrop.mkv", "--cropping", "0:0,10,0,10",
                "bars_letterbox.mp4"], check=True)

# Three parts, 640, 480 and 640 wide, joined as one H.264 stream in Matroska.
h264_part("part_a.h264", 640, [letterboxed(640, i) for i in range(0, 29)])
h264_part("part_b.h264", 480, [letterboxed(480, i) for i in range(29, 32)])
h264_part("part_c.h264", 640, [letterboxed(640, i) for i in range(32, 60)])
with open("parts.h264", "wb") as joined:
    for part in ("part_a.h264", "part_b.h264", "part_c.h264"):
        with open(part, "rb") as f:
            joined.write(f.read())
subprocess.run(["ffmpeg", "-y", "-v", "error", "-r", "10", "-i", "parts.h264", "-c", "copy", "bars_size_change.mkv"],
               check=True)
for part in ("part_a.h264", "part_b.h264", "part_c.h264", "parts.h264"):
    os.remove(part)


def shot(h, i):
    """Frame i of a short film, 320 x h: another shot every 6 frames, each
    eight stripes of its own colours, a light square moving over them."""
    colours = np.random.default_rng(40 + i // 6).integers(70, 220, (8, 3))
    img = np.empty((h, 320, 3), float)
    img[:] = np.repeat(colours, 40, axis=0)
    img[h // 2 - 15:h // 2 + 15, 7 * i:7 * i + 30] = (225, 225, 210)
    return img


def short_film(i, change=0, when=range(23, 26)):
    """shot() letterboxed: 136 rows, 22 black ones above and below. With
    `change`, the picture is that many rows high, from the frame's top on,
    from 2.3 s to 2.6 s (the frames `when`)."""
    img = np.zeros((180, 320, 3), float)
    if change and i in when:
        img[:change] = shot(change, i)
    else:
        img[22:22 + 136] = shot(136, i)
    return img


def short_painting(i):
    img = np.zeros((180, 320, 3), float)
    img[40:140, 80:240] = (192, 128, 64)
    img += np.random.default_rng(500 + i).normal(0, 2.5, (180, 320, 1))
    return img * min(1.0, i / 15, (39 - i) / 15)


def joined(name, *films):
    with open(name, "wb") as whole:
        for frames in films:
            write("part.ts", frames, fps=10, gop=40)
            with open("part.ts", "rb") as part:
                whole.write(part.read())
            os.remove("part.ts")


FOUR_S = range(40)
write("bars_short.mp4", [short_film(i) for i in FOUR_S], fps=10, gop=40)
write("bars_short_change.mp4", [short_film(i, 158) for i in FOUR_S], fps=10, gop=40, extra=("-bf", "0"))
write("bars_short_change_5_keyframes.mp4", [short_film(i, 180) for i in FOUR_S], fps=10, gop=9)
write("bars_short_slow.mp4", [short_film(i) for i in FOUR_S], fps=1, gop=40)
write("bars_short_change_slow.mp4", [short_film(i, 180, when=[23]) for i in FOUR_S], fps=1, gop=40)
subprocess.run(["mkvmerge", "-q", "--deterministic", "8", "-o", "bars_short_change_says_25.mkv", "bars_short_change_slow.mp4"],
               check=True)
subprocess.run(["mkvpropedit", "-q", "bars_short_change_says_25.mkv", "--edit", "track:v1",
                "--set", "default-duration=40000000"], check=True)
joined("bars_short_change_joined.ts", [short_film(i) for i in FOUR_S], [short_film(i, 158) for i in FOUR_S])
write("bars_none_short_fade.mp4", [short_painting(i) for i in FOUR_S], fps=10, gop=40)
