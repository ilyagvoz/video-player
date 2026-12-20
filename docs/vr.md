# VR videos shown flat

A VR video stores what a headset shows each eye bent onto a rectangle, most
often both eyes side by side or one above the other. Played as it is, it
shows two curved pictures next to each other: hard to judge, and half the
window wasted. The player shows a VR video as one eye's forward view, as an
ordinary camera would have filmed it: straight lines straight, the picture
the window's shape, at the file's own sharpness. The point is to judge a VR
video's content and quality on a computer screen, without a headset.

- **V** turns the flat view on and off (**Flat VR View** in the View menu
  and the right-click menu). A file the player knows is VR opens in it.
- **J, L, I, K** turn it left, right, up and down, 30 degrees a press, to
  see the rest of the picture.

## Which files are VR

The player looks, in order, at:

1. **What the container says** (read with the crop, `ContainerCrop.cpp`,
   before mpv opens the file):
   - MP4 and QuickTime: Google's spherical video boxes (`sv3d` with `equi`
     or `cbmp`, `st3d` for the eyes) in the video's sample description,
     the older form (an XML `uuid` box in the track), and Apple's (`vexu`
     with an `equi`, `hequ` or `fish` projection, `pkin` for the eyes,
     `hfov` for a lens's angle).
   - Matroska and WebM: `ProjectionType`, `ProjectionPrivate` (the same
     bodies as the MP4 boxes) and `StereoMode`.

   Bounds that cut a sphere to its front half (as YouTube's VR180 files
   have) make it VR180.
2. **The file's name**, as VR players read it (DeoVR, HereSphere, SKYBOX):
   tags such as `_180_LR`, `_360_TB`, `_MKX200`, `vr180`, `fisheye190`.
   Only tags that end the name count for the common ones (`180`, `360`,
   `fisheye`, `eac`): "trip_360.mp4" is VR, "The.360.Show.2160p.mkv" is
   not. `fisheye` alone names any lens's picture (an action camera's, a
   dashcam's, a doorbell's), so it counts only with a tag for two eyes
   (`_LR`, `_TB`): "GoPro_fisheye.mp4" plays as stored. A projection tag
   is needed: `_LR` alone is a flat 3D film. And the frame's shape must
   fit the tags: within a third with a stereo tag (a VR180 side by side
   squeezed into 3840 x 2160), within 6 % without one, which then decides
   the eyes' layout from the shape (Canon's dual fisheye frames, 8192 x
   4320, have eyes 0.95:1: side by side; a 16:9 frame fits no layout).
3. **A container that says the picture is flat** (Matroska's rectangular
   projection; Apple's `vexu` with a `rect` projection or none, which
   Apple's specification makes rectilinear, as on iPhone spatial video)
   wins over the name.

A file that is none of these plays as stored. V shows it flat anyway, by
its name's tags if it has some, else by its shape: 2:1 as VR180 side by
side, 1:1 as 360 top and bottom, 1:2 as VR180 top and bottom, 4:1 as 360
side by side. Taking an ordinary wide film for VR would be worse than
missing a VR file, which one key fixes.

Not shown flat: meshes (`mshp`, Matroska's type 3), Apple's immersive lens
(`prim`), whose lens needs its own model, and Matroska files whose eyes are
in alternate frames or colours. They play as stored.

## The flat view

`src/player/VrView.cpp` makes an FFmpeg `v360` filter for mpv's filter
chain, labelled `@vr`, set for the one file
(`file-local-options/vf`), so mpv takes it off as the file ends:

```
v360=input=hequirect:output=flat:in_stereo=sbs:out_stereo=2d:h_fov=100.000:
     v_fov=67.665:w=3108:h=1748:interp=spline16,setsar=1
```

- **One eye:** the left (or the top), whatever the file holds.
- **100 degrees across, 16:9:** about what a headset shows at once, on a
  screen's shape. The height's angle keeps the pixels square; the height
  is rounded down, never taller than 16:9 (see Looking around).
- **The file's own sharpness:** as many pixels per degree in the middle of
  the view as the file has there (a VR180 eye 4096 pixels across has 22.8
  a degree), so mpv scales the view to the window as it scales any video.
  An 8K VR180 file (8192 x 4096) gives 3108 x 1748; at most 3840 across.
- **Interpolation:** `spline16`, which kept the most fine detail against an
  exact render of a wall of fine stripes (a 2048-pixel VR180 eye, the view's
  middle third, FFmpeg 6.1):

  | v360 `interp` | Match (PSNR) | Detail kept |
  |---|---|---|
  | `near` | 26.7 dB | 98.9 % (with jagged edges) |
  | `line` | 30.3 dB | 84.5 % |
  | `lagrange9` | 31.0 dB | 92.6 % |
  | `cube` | 32.7 dB | 92.1 % |
  | **`spline16`** | **33.1 dB** | **94.3 %** |
  | `lanc` | 32.9 dB | 93.5 % |
  | `mitchell` | 30.7 dB | 85.7 % |

- **Frames in memory:** v360 works on frames in the computer's memory, so a
  decoder on the graphics chip copies them back (`hwdec` with `-copy`, as
  for a container's crop: docs/crop.md).
- **The whole view shown:** `video-crop` is the view's size while it is on;
  a crop the container names goes back as the view goes off. The Fit
  button's look for black bars leaves the view alone.

The view's size is what mpv reports, so the window rules work on it as on
any video (docs/sizing.md): the automatic Fit, and Fit, size the window to
16:9; V keeps the window's size, as any change of picture does. The size
read ahead of the first picture (`VideoProbe.cpp`) is the view's too.

### Looking around

J and L turn the view left and right, I and K up and down, 30 degrees a
press (v360's `yaw` and `pitch`; the horizon stays level). A whole sphere
turns round and round, up to straight up and down. VR180 and a lens's
picture turn as far as all of the view stays in the picture, its corners
included: past the edge, v360 stretches the edge's pixels into streaks (a
VR180) or shows the lens's corner (a fisheye), which would look like a
flaw in the video. For VR180 that is 40 degrees to each side looking
level, 56 up and down looking straight ahead, and less together: turned
30 degrees right, 21 up; tilted 30 up, 24 right; at 40 right, not up or
down at all. A press that would pass the edge turns as far as it goes,
to a thousandth of a degree (`vrview::turned()`, which checks each edge
of the view as the arc of a great circle it is). The message says where
it looks ("Looking 30° right, 21° up"), and "the picture goes no further"
when a press can't turn at all. V off and on again, and the next file,
look straight ahead.

Why keys that turn a step: judging a VR video's content means seeing all
of it, and a 100-degree view shows little more than half of a
VR180 and less than a third of a 360. A wider flat view won't do:
a 150-degree flat view stretches what is at its sides up to 15 times. The
stored picture (V off) shows all of it, bent. Steps keep each view
undistorted and sharp. Each turn rebuilds v360's tables, and mpv draws the
new view paused too (it shows the frame again). A quick run of presses
makes one or two rebuilds, not one each. The arrow keys seek and change
the file, so the turns use J, L, I and K, which sit together under the
right hand.

A turn with the mouse (drag to look) would be quicker to use; it is not
there yet, as a drag on the picture moves nothing now and would need its
own rules beside a click (play and pause) and a double click (full
screen).

## Measured

On the 4-core cloud machine (FFmpeg 6.1, mpv 0.37, software decoding), an
8K VR180 frame (8192 x 4096) to its 3108 x 1748 view:

- **Building v360's tables** (as the view comes on, and at each turn): about
  0.75 s.
- **Playing:** a test 8K clip played with no clock (`--untimed`) at about
  20 frames a second with the view and 80 without, using about three of
  the four cores. 8K VR180 at 30 or 60 frames a second needs more cores
  than this: the owner's PC and Mac have more, but the view hasn't been
  timed on them yet.
- **The local builds' "VR flat view: speed" step** (`tests/formats/measure_vr.py`)
  times it on the PC and the Mac, in real time, on an 8K VR180 clip of the
  project's own (60 frames a second, HEVC 10-bit). Here, under Xvfb with
  software drawing, as a dry run: about 8 of its 60 frames a second drawn,
  and a turn, paused, about 2.7 s from the press to the turned view drawn
  (paused, mpv also decodes the frame again from a key frame before it,
  here up to 30 frames of 8K in software).

The sample clips' views match an exact render of their scene to about one
grey level of 255 on average (tests below).

## Limits

- One eye only; no 3D. Either eye is the same scene a few centimetres
  apart.
- Fisheye files are read as FFmpeg reads a fisheye (equidistant, the
  circle filling its half of the frame). A lens whose circle is smaller or
  off-centre shows a little magnified or shifted.
- The direction of the view isn't kept: each file, and each time V turns
  the view on, starts straight ahead.
- The playlist's rows and the window's title don't say a file is VR; the
  now-playing line says "flat VR view" while it is on.

## Tests

- `tests/data/make_vr_clips.py` draws the scene each clip holds (a wall of
  squares straight ahead with a red disc for the left eye, blue for the
  right) in each layout: VR180 side by side said by Google's MP4 boxes, 360
  top and bottom said by Matroska's Projection, a 200-degree fisheye pair
  and a 360 named by their tags, and a 16:9 clip named "180" that isn't VR.
- `tst_vr_view` (lite): reading each kind of metadata, from made-up boxes
  and the clips; the name rules, with films that only look like VR; the
  view's size; its filter, read back from mpv's list; how far each kind
  turns, and that every view the keys reach in eight presses (some
  hundreds, many at an edge) keeps all of its edge in the picture, while
  each press cut short stopped at the edge.
- `tst_player` (`vrVideoShowsItsFlatView`, `flatVrViewTurnsOffAndOnAgain`,
  `flatVrViewTurns`, `flatVrViewOfAFileThatIsNotMarked`,
  `untaggedHdrColoursComeBeforeTheFlatVrView`): headless libmpv shows each clip's
  view and it matches the scene as an ordinary camera sees it, turned or
  not (a view turned the wrong way is off by over 80 levels); V off shows
  the stored frame and puts a container's crop back; the turned view
  stays the same size.
- `tst_window_size` (`flatVrViewFitsAndVTurnsItOff`): in the window, Fit
  gives a 16:9 window with no bars, V keeps the window's size, and J, L, I
  and K turn the view only while it is on.
- `tst_open_size`: the size read ahead is the view's.
