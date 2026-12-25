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
  Pressed right after Next or Previous, before the new file's picture
  shows, it counts once that does: the view is made from that file's own
  frames. A second press before then takes it back.
- **Drag the picture** with the mouse to look around; a click still pauses.
- **J, L, I, K** turn it left, right, up and down, 30 degrees a press, to
  see the rest of the picture.

## Which files are VR

The player looks, in order, at:

1. **What the container says** (read with the crop, `ContainerCrop.cpp`,
   before mpv opens the file):
   - MP4 and QuickTime: Google's spherical video boxes (`sv3d` with `equi`,
     `cbmp` or a mesh, `st3d` for the eyes) in the video's sample description,
     the older form (an XML `uuid` box in the track), and Apple's (`vexu`
     with an `equi`, `hequ` or `fish` projection, `pkin` for the eyes,
     `hfov` for a lens's angle).
   - Matroska and WebM: `ProjectionType`, `ProjectionPrivate` (the same
     bodies as the MP4 boxes) and `StereoMode`.

   Bounds that cut a sphere to its front half make it VR180. A mesh counts
   if it is one of the layouts below in other words (A mesh).
2. **The file's name**, as VR players read it (DeoVR, HereSphere, SKYBOX):
   tags such as `_180_LR`, `_360_TB`, `_MKX200`, `vr180`, `fisheye190`.
   Only tags that end the name count for the common ones (`180`, `360`,
   `fisheye`, `eac`): "trip_360.mp4" is VR, "The.360.Show.2160p.mkv" is
   not (it may be a film's title; V reads it, below). `mono360` counts
   anywhere. `fisheye` alone names any lens's picture (an action camera's, a
   dashcam's, a doorbell's), so it counts only with a tag for two eyes
   (`_LR`, `_TB`): "GoPro_fisheye.mp4" plays as stored. A projection tag
   is needed: `_LR` alone is a flat 3D film. And the frame's shape must
   fit the tags: within a third with a stereo tag (a VR180 side by side
   squeezed into 3840 x 2160), within 6 % without one, which then decides
   the eyes' layout from the shape (Canon's dual fisheye frames, 8192 x
   4320, have eyes 0.95:1: side by side; a 16:9 frame fits no layout).
   A `180` or `360` with nothing else for VR in the name needs more
   (below, "A number alone").
   The name counts in every kind of file. In MP4, QuickTime, Matroska and
   WebM the header read for the first point gives the frame's size; in any
   other (MPEG-TS, AVI, MPEG, Windows Media, raw frames) mpv has it once
   it has opened the file, before it shows anything
   (`showNamedVrFlat()`, `src/player/LocalStreams.cpp`), so nothing more
   is read, and there too the first picture shown is the flat view's.
3. **A container that says the picture is flat** (Matroska's rectangular
   projection; Apple's `vexu` with a `rect` projection or none, which
   Apple's specification makes rectilinear, as on iPhone spatial video)
   wins over the name.

### A mesh

A file can say how its picture lies round the viewer with a mesh: points on
a surface, each with its place in the picture (Google's Spherical Video V2,
`mshp`; Matroska's projection type 3 holds the same bytes). YouTube says it so
for its VR180 films and its cube maps, in MP4 under a box name of its own,
`ytmp`. The flat view draws no meshes. But these are plain layouts put into
words as a mesh, so `src/player/VrMesh.cpp` reads the points and asks whether
all of them lie where such a layout has them:

| Each point lies as in | Within | Shown as |
|---|---|---|
| a picture even in angle, 180 degrees high and 120 to 240 across | 0.5 degrees | VR180, of so many degrees across |
| the same, 360 across | 0.5 degrees | a whole sphere |
| YouTube's equi-angular cube map | 2 degrees | that |
| the same turned a quarter to the right | 2 degrees | that, turned back |

YouTube's VR180 has 207.48 degrees across each eye, in frames of 4:3
(1920 x 1440, each eye 2:3): the black round the picture is most of the
rest. Its cube map for one eye is upright in a 16:9 frame; for two eyes each
eye's is turned, and the two stand side by side. (2 degrees: it leaves out a
pixel or two along each face's edges, half a degree in 1080p and more in
smaller files. A plain cube is 4 degrees off, and isn't taken for one.)

Any other mesh is left alone, and the file plays as stored: a lens's own (as
YouTube sends some headsets), or one of part of the picture. So is one that is
damaged. The mesh comes from the file, so every count in it is checked
against the bytes that are there; it is unpacked to 1 MB at most (YouTube's
have 60 KB), by a small unpacker of our own (`inflated()`), as Qt's wants a
header and a checksum that a mesh hasn't. Packed it may have 256 KB
(YouTube's have 10), in MP4 as in Matroska: a larger one could be made of
blocks with nothing in them, and hold its file's opening up for seconds.
Only the first mesh is read, the left eye's or both eyes', and not how its
points join up.

One film cut out of such a VR180 (one eye, 960 x 1440) says nothing in its
container: tools that cut or repack a video often drop the boxes. V shows such
a one right, by its shape (below).

### A number alone

A name that ends in `180` or `360`, with no stereo tag (`_LR`, `_TB`,
`_mono`) and no word for VR (`VR` anywhere, `vr180`, Plex's `Proj-360`), may
as well be a film's title or its quality: "Skate 360", "video_360". So such a
name counts only if the frame has the shape within 2 %, and each eye's
picture is 1500 lines high or more. What that rests on (December 2026, from
the makers' and players' pages and reviews):

| | Frame | Shape | Opens flat by the number alone |
|---|---|---|---|
| Series and films in 2:1 | 1280x640, 1920x960, 2560x1280 | 2.00 | no |
| The same in 4K | 3840x1920 | 2.00 | **yes, wrongly**: V shows it as stored |
| IMAX, cinema 4K, drones and cameras in 17:9 | 1920x1012, 4096x2160, 5120x2700, 8192x4320 | 1.90 | no |
| Phones and their screens in 18:9 | 2160x1080, 2880x1440 (or upright) | 2.00 | no |
| Square clips for phones | 1080x1080, 2160x2160 | 1.00 | no (a "180" of 1500 lines or more: yes) |
| 360 cameras, 2016 on | 3000x1504, 3008x1504, 3040x1520, 3840x1920, 4096x2048, 5760x2880, 7680x3840 | 2.00 | yes |
| VR180 cameras and films | 3840x1920, 5760x2880, 7680x3840, 8192x4096 | 2.00 | yes |
| Early 360 cameras, and the low modes of later ones | 1280x640, 1920x960, 2560x1280 | 2.00 | no: V shows it flat, by its number, at once |

At 3840x1920, size and shape can't tell a 4K series from a 360 camera's
film. There the number decides: a 4K series' file rarely ends its name in a
bare number, a camera's film named by hand often does. A file whose
container says that it is VR, or that V is pressed on, needs no such proof: its
number counts as before. And a 2:1 file of 1400 to 1499 lines still has its
pictures looked at (below), so two eyes at 2880x1440 open flat all the same.

### When the container and the name differ

A container's word loses to the name in two cases:

- Its layout can't fit the frame's shape (a 2:1 frame of two eyes marked as
  a 360 for two eyes, say), and the name's tags fit it closely.
- It says one picture of a whole sphere, and the name says two eyes' halves
  (`_180_LR`) or a lens (`_MKX200`) that fit the frame. Tools that know only
  whole spheres write that mark into any VR file, and nobody names a 360
  `_180_LR`. A `180` alone may be a title's ("Turn 180"), so it doesn't count
  against the mark.

A lens's name on a file marked VR180 leaves the mark standing: such a file
may as well be a lens's film turned into a VR180 that kept its old name. If it
is not, it opens bent, and only its name or its mark can mend that.

### By its pictures

Many VR180 files say it nowhere: plain names, no boxes. So for a 2:1 file
at least 1400 pixels high that none of the above names (and whose container
says nothing of its picture: neither flat nor a kind of VR not shown), the player looks at the pictures themselves
(`src/player/VrFinder.cpp`): a small second mpv decodes seven key frames
spread over the file, 256 x 128 each, and each is asked whether its left
half shows again in its right half, moved a little, as two eyes' pictures
do. Three pictures with something to compare, alike by 0.70 at the median,
make it two eyes side by side. Black corners round lit rims make them a
lens's circles (190 degrees; 200 in a frame 2900 high, as such cameras
write them); anything else is VR180.

Each picture's left half is compared in 64 blocks, each looked for up to 18
of the half's 128 columns away: 25 degrees, what the two eyes' views of a
thing 14 cm off differ by. All that is near moves the same way from one eye
to the other, so each way is looked along on its own, and the picture counts
by the better one. (A look 10 columns to both sides at once missed a film of
close-ups: at the edge of its reach what is close isn't found.)

Only a block that can be found in one place counts, and a picture says
something with 12 of them. A block that is found beside itself in
its own half (half a block to 18 pixels away, alike by 0.8 or more) is
the same all along its row there: a plain gradient, the edge of a sky, a
horizon, soft focus. It is found wherever it is looked for, in any
picture's other half, so it says nothing of two eyes. When such blocks
counted, an ordinary 2:1 film with a plain sky over a blurred ground scored
0.73 to 0.79 and opened flat.

The file plays as stored until the answer is there, then the view turns
flat and the automatic Fit follows. It takes about 0.3 s on the small test
clips, 0.9 s for a 6144 x 3072 HEVC file on an external disk, longer when
that disk slept (the look goes on for up to 45 s), and is remembered while
the player runs. V pressed meanwhile wins.

This has been checked on made-up pictures, the project's clips, a wide
single picture among them, and one bought VR180 file with nothing in its
name or container (its pictures alike by 0.85 to 0.91, measured before
blocks found beside themselves were left out). A second such film, 7680 x
3840 and mostly close-ups, scored 0.70 with the look 10 columns to both
sides and a limit of 0.72, and played as stored; now it scores 0.73. Of
seven pictures drawn at random from 63 places in it, the old rule found two
eyes in 77 % of the draws, this one in all 4,000. Of 4,350 made-up film
frames (29 photos that come with Windows, cropped at five zooms, sharp and
blurred), 2,031 have enough detail to count, and 5 of those score 0.70 or
more, four of them with 12 to 14 blocks that count (the old rule at 0.72
took 3); a film needs most of its pictures to.

With the older look 10 columns to both sides, on 1,980 made-up 2:1 film
frames (22 photos cropped three ways at two zooms, sharp and blurred, with
and without a plain sky over half or more of the frame), no frame that isn't
a repeating pattern scores 0.72 or more with enough detail to count; 399 did before (and 43 regular patterns, from
177). A real stereo pair (scikit-image's motorcycle) scores 0.81 (it
was 0.82). Still taken for VR: a film with the same picture twice side by
side (some music videos), and a frame filled by a regular pattern (a brick
wall, a chessboard, rows of coins or of text) in most of the pictures
looked at. V shows them as stored.

### What the viewer chose

V's choice for a file stands each time it opens again while the player
runs, over what its container, its name or its pictures say
(`vrview::noteViewersChoice()`, `src/player/VrFinder.h`). After V showed
it as stored, it opens as stored, and the window's size read ahead is the
stored picture's. After V showed it flat, it opens flat as V showed it, in
every kind of file. V on a file that opened as stored for this choice shows
it as its container or its name says, as when it first opened
(`vrview::ownLayout()`, noted anew at each opening); only a file that
doesn't say is guessed at (below). A choice is kept with the
size of the file's frames as it stores them: a file put in its place under
the same name, with frames of another size (an ordinary 16:9 film over a
VR video), is another file, and opens as it says itself; what the look
at a file's pictures found is kept by the same size, so such a file's own
pictures are looked at. The player
forgets these choices when it quits, as it forgets its playlist; what it keeps are
settings for every file (the window, the volume, mute, the automatic Fit,
the playlist panel).

### V on a file that doesn't say

A file that is none of these plays as stored. Taking an ordinary wide film
for VR would be worse than missing a VR file, which one key fixes: V shows
it flat, as the first of these that says how (`VrFinder::flatView()`):

1. The tags that end its name, if the frame's shape fits them.
2. Its pictures, for the shapes that more than one kind of VR has. They are
   the ones the look above has seen, or, where it hasn't looked (a file under
   1400 pixels high, or of another shape than 2:1) or hasn't ended, those it
   sees now. V then comes on once it has: 0.2 to 1.3 s on the test clips, up
   to 2.8 s with frames of 5760 x 2880 decoded in software. After 3 s what was
   seen by then has to do, and the look goes on (A guess put right, below).
   V pressed again before that leaves the view off.
   - 2:1: two eyes, as above; else one whole sphere if the picture goes on
     across its middle or from its right edge round to its left, and its
     halves are seen to differ (alike by less than 0.65); two of them, one
     above the other and squeezed, if its upper and lower half are alike by
     0.70; else VR180.
   - 16:9: the same, but by its edges alone, or YouTube's cube map
     (Widescreen frames, below).
   - 4:3: YouTube's VR180 if the halves are two eyes'.
   - 1:1: a 360 top and bottom if the two halves are two eyes'; one eye's
     VR180 if they are clearly not (alike by less than 0.55).
3. A `360` or `180` anywhere in its name ("Title 360 VR 4K", "Title_360
   (1)"), with its stereo tag if it has one. In 16:9 such a 360 is YouTube's
   equi-angular cube map: no whole sphere has that shape. (One that its tags
   name, "Title_360", is a sphere squeezed into 16:9.) That is what counts if
   its pictures (2) don't say; if they show two eyes, it is YouTube's cube map
   for two. A 180 in 4:3 or 2:3 is YouTube's VR180, both eyes or one.
   A `360` joined to letters ("Insta360 beach", "Kyoto360 [abc]") is read as
   if it stood by itself, unless it is a picture's lines or a rate ("360p",
   "720x360", "360fps") or the name also says two eyes. It is a hint only: such
   a camera films VR180 too, so what the pictures show (2) goes before it.
4. Its shape alone: 2:1 as VR180 side by side, 1:1 as 360 top and bottom,
   1:2 as VR180 top and bottom, 4:1 as 360 side by side, 2:3 as one eye of
   YouTube's VR180.

(Where the pictures haven't been looked at yet, a number in the name that
says something else than the shape does answers at once, without the look.)
Such a number doesn't open a file flat by itself, as "The.360.Show" and
"Making of 360 4K" are ordinary films. A file that has been in its flat view
goes back to it as it was, at once.

**A guess put right.** Where nothing but the processor decodes, the look at a
large film can take longer than those 3 s: on 4 cores at 2.1 GHz about 6 s for
one of 6K and 11 s for one of 8K at a high bit rate. V then shows what the
shape or the name says, mostly VR180, also of a whole sphere, and the look goes
on beside the film. Once it has ended and says something else, the view changes
to that by itself, once (`VrFinder::decided()`, `MpvPlayer::setVrView()`),
in one step from the one view to the other. The window keeps its size; one that
Fit gave its size for the view, and that was left so, fits the new one. A view
turned since V stays as it is, and one taken off stays off; both are right the
next time V turns the view on. The look ends as the film is left or stopped; the
list's last film, held on its last picture, can still be put right. A film left
before that opens again with the guess, which is then put right the same way.

**Whole or cut.** The step in grey from one column of the 256 x 128 picture
to the next is compared with the two steps beside it: up to 1.5 times their
mean, the picture goes on there. Columns with no detail, or in the dark where
a VR180's edges fade out, say nothing; if none says anything, neither does
the picture. Measured on the eight photographed whole spheres that come with
Blender (1024 x 512, each turned to 32 directions, at two brightnesses): of
512 whole spheres all go on, and of 512 VR180 pictures cut from them 508 are
cut, 2 say nothing and 2 go on. A VR180 whose two sides look alike goes on
too (the drawn room of the tester's clips does), so halves alike by 0.65 or
more count as two eyes here; the whole spheres' were alike by 0.08 to 0.65,
0.33 at the median. The middle alone isn't enough: the test clip has
an edge of its own exactly there. On the
real 360 films below it holds too.

**Widescreen frames.** Many a 360 is squeezed into 16:9, the shape of nearly
every ordinary film, whose picture goes on across its middle as well. So here
only the edges count: from the right one round to the left one, a whole sphere
goes on. The step there, over the mean of the two beside it, at the middle one
of the pictures that say anything:

| Films (seven pictures each) | Step round the edges |
|---|---|
| 23 files of 360 films, 6 of them in 16:9 | 0.2 to 1.9 |
| 93 ordinary films, clips and screen recordings whose edges say something | 2.7 and more (in 16:9: 3.1), but 0 to 0.5 for 5 drawn ones, none in 16:9 |
| 103 others | nothing: plain or dark edges |
| YouTube's cube map (one film) | 8.8 |

Up to 2 it is a whole sphere, if the halves differ too. If not, but the
picture goes on across its middle (up to 2) and not from its upper half to
its lower (3 or more; the film has 5.8), it is YouTube's cube map, whose two
rows of faces are two pictures. None of the ordinary films looked so. If the
pictures say neither, the name or the shape decides. Any three of the seven
pictures gave the same answer for every one of the 360 films. In 16:9 V alone
asks for this look: such a file is never taken for VR as it opens.

**Plain or dim pictures.** At dusk or in an even room one eye's right side is
like the other's left, so two eyes go on into each other as well, and there may
be fewer than the 12 blocks with detail that the look above asks for. V takes
such pictures for a whole sphere only if the 2 blocks or more that they have
show halves alike by less than 0.65; else they don't say, and the name or the
shape decides, as if nobody had looked. Measured on 45 drawn rooms and fields,
each as a VR180 and as a whole sphere, at seven lights from full to 8 %: no
VR180 is shown as a whole sphere, and of the whole spheres 69 in 90 are seen
as such at full light, 54 at 30 %, none at 8 %. Photographs dimmed the same
way: no VR180 in 1536 wrong.

Not shown flat: meshes that are no plain layout (A mesh), Apple's immersive lens
(`prim`), whose lens needs its own model, and Matroska files whose eyes are
in alternate frames or colours. They play as stored.

## The flat view

Two ways draw the same view. Where mpv's renderer runs shaders (gpu-next,
in the Windows and Mac builds), the graphics chip does; elsewhere (an older
libmpv, software OpenGL, no window) FFmpeg's `v360` filter does,
on the processor.

### On the graphics chip

`src/player/VrShader.cpp` writes a small mpv user shader
(`glsl-shaders`) that looks up, for each pixel of the window's picture,
where the file holds that direction, and draws the pixels around it with
spline36. It draws at the size the window shows it, on a scaled screen too,
so mpv doesn't scale the view after it, which softened fine detail
(Measured, below). Resizing the window draws it at the new size; nothing is
rebuilt.

Where the window is coarser than the file, the file has detail finer than
the window's pixels can show. The spline as it is would let it through:
fine lines and texture would turn into false stripes, and small bright
points would blink as the picture moves. So it is widened there to what the
window's pixel covers, each way by itself, and what it averages it averages
as light, as mpv does when it scales a video down, or small bright points
would go dim. The second comes in gradually, whole from two of the file's
pixels to one of the window's: nearer the file's own size it would cut dark
notches in bright lines.

A spline also draws a dark line round a bright thing on a dark ground (a
sign at night), and a glowing one inside it: a black one, where light is
averaged. That looks like a film sharpened by its maker, and the view is
there to judge the film by. So a pixel is never darker or brighter than the
file's pixels around its place, as far as the window's next pixel, at any
size of window. On an HLG test card, the
glowing lines also made mpv take the picture for a brighter one, and dim all
of it.

A cube map is six pictures in one, and most of the faces that touch on the
cube are apart in the frame, or on their side. So the view finds the face
that a direction goes through and the place in it, and takes the pixels
around that place from the cube, not from the frame: past the face's edge,
each is the one that the next face has in that direction. The size of the
window's pixel is measured on the one face too. Read as the frame has them,
the cube's edges would show as lines. YouTube's cube maps repeat two pixels
round each row of faces, which the view leaves out, as v360 does.

A video has its colour at half its size, and mpv enlarges it before the view
is drawn, in the frame as it lies. So near a face's edge some colour of the
face beside it in the frame runs over, and drew a thin line along the edges
of the plain cube, which has no pixels to spare between its faces. The view
takes a face's outermost pixels (three in the plain cube, one in YouTube's)
with their own brightness and the colour of the nearest pixel further in.
Measured on a scene known in every direction, stored so, in views across the
edges of the plain cube: 27 to 36 dB beside them before, the worst pixel
off by 0.14 to 0.40 of white; now 42 to 49 dB and at most 0.04, as v360's.

The layout and the direction are its parameters (`glsl-shader-opts`), so a
turn changes two numbers and nothing is rebuilt. The frames never leave the
graphics chip: the decoder's own frames are drawn from. mpv's "dumb mode"
(which the app picks for software OpenGL) runs no shaders, so the filter is
used there. The frame keeps its stored size for mpv, shown at 16:9
(`video-aspect-override`); `vrshader::viewSize()` gives the size the window
rules see.

The shader is a file in a temporary folder, which a cleaner may empty
while the player stays open for days. Each use looks for it and writes it
again if it has gone: without it, mpv would show the frame squashed into
16:9 with the view said to be on. (mpv's renderer keeps each shader it
read by its path while it lives, a missing one too, so the file has to be
there before the use, not after. Each one written has a name of its own,
so one that mpv found missing, removed in the moment between the check and
mpv's read, is never what the next use gets.)

As a file loads, the window's thread asks mpv nothing that waits: whether
the file opened in the view drawn here is read back without waiting
(`glsl-shader-opts`). A read that waits for mpv's core then can hold the
window for up to 200 ms, since the core may itself be waiting for the
window to draw the first frame (mpv's `vo_libmpv.c`, "not being called or
stuck"), and the frame is dropped. Measured on Linux in a window: 89 of
215 loads held for over 50 ms, most of them near 200 ms.

A driver may not take the shader's code, or give no texture to draw it into.
mpv then shows the frame as the file stores it, squashed into 16:9, and has
no property that says so: only its renderer's own words in mpv's log, once
(`vrshader::saysItWontDraw()`). The renderer tries that shader no more for as
long as it lives. So from those words on the filter makes the view, for the
file that is playing, looking the same way, and for every later one until the
player is closed. It may be too slow for an 8K film, but it is the right
picture. What the driver takes and then draws wrong, nothing says, and
nothing here notices.

### On the processor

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
- **The file's own sharpness** (the filter only; the chip draws at the
  window's size): as many pixels per degree in the middle of the view as
  the file has there (a VR180 eye 4096 pixels across has 22.8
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

- **Frames in memory** (the filter only): v360 works on frames in the computer's memory, so a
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
level (YouTube's wider one too: what is past the half in front is mostly
black), 56 up and down looking straight ahead, and less together: turned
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
undistorted and sharp. mpv draws the new view paused too. With the filter,
each turn rebuilds v360's tables, and a quick run of presses makes one or
two rebuilds, not one each. Playing, in a file's last stretch (once mpv has
read it to its end), a turn or V also decodes the frame again from a key
frame before it, as paused: there mpv can lose the file's end with the
filter it replaces, and the file stood still for good, never ending
(`MpvPlayer::writeVrFilters()`; whether mpv was paused as it took the turn
is asked of mpv itself, as the window's own pause is told it later). On a
local disk that stretch is about the last second. From a network drive
(SMB, NFS, AFP, WebDAV, and on Linux and a Mac any FUSE drive, such as
NTFS through ntfs-3g) mpv reads ahead as far as 150 MB
(`demuxer-max-bytes`): the last 12-25 s of a 50-100 Mbit/s VR film, and
the whole of a smaller file. There each turn, and each step of a drag,
holds the picture longer: on Linux's mpv 0.37 with software decoding, a
turn of a 4K 360 (key frames 2 s apart) held it for about 0.5 s against
0.1 s, an 8K one for about 0.6 s against 0.3 s. Ending is worth it.
(Turning v360 by its runtime commands, `vf-command`, would rebuild no
filter, but mpv makes the filter again from its "vf" entry at each seek,
so a turn made that way is lost at the next one.) The arrow keys seek and
change the file, so the turns use J, L, I and K, which sit together under
the right hand.

**Dragging the picture** with the left button turns the view too, playing or
paused (`vrview::dragged()`): the picture goes with the hand, so what was
grabbed stays under the pointer, the view tilted or not, and a drag to the
left looks right. (Near straight up or down in a 360 no view with a level
horizon can follow the hand: it turns round, at most four times as fast.) At the
edge of a VR180 or a lens's picture the view slides along it, a little back
towards straight ahead, where a key would go no further: a hand at the side
can still look up. It says no message, as the picture says it all.

A click is still play and pause, a double click full screen
(`MainWindow::dragVrView()`):

- Moved less than the system's drag distance, it is a click.
- Once it has moved further it is a drag, and never pauses.
- A click pauses after the double-click time, as on any video, but not while
  the button is still down: held longer than that, it pauses as it is let go,
  if it didn't become a drag.
- With the view off, and on any other video, a drag does what it always did:
  it counts as a click.

The renderer's shader is told of one turn at a time, and always of the last
(`MpvPlayer::writeVrLook()`), as a mouse can move a thousand times a second.
With the filter a drag follows slowly, a step each time its tables are built.

## Measured

On the owner's PC (NVIDIA RTX 4090, mpv after 0.42, decoding on the chip),
the project's 8K VR180 clip (8192 x 4096, 60 frames a second, HEVC 10-bit),
while the chip still drew the view at the file's own size:

| | On the graphics chip | FFmpeg's filter |
|---|---|---|
| Playing | 60.0 of 60 frames a second, none dropped | 6.8 |
| A turn, paused | 2 ms | 2.0 to 3.2 s |
| Turning while it plays | 60.0 of 60 | - |

How much of fine stripes' contrast the chip's view keeps, drawn at the
window's size and, as it was at first, at the file's own size and then
scaled by mpv; an 8K VR180, stripes in all directions, by how fine they are
(100 % is the finest the file can hold). False: how much is in the picture that
isn't in the file's scene. (Software drawing by the Mac build's mpv.)

| View's width | Drawn at | 10-30 % | 30-50 % | 50-70 % | 70-85 % | 85-100 % | False |
|---|---|---|---|---|---|---|---|
| 3840 | the file's size, scaled | 100 | 101 | 96 | 80 | 53 | 14 |
| 3840 | **the window's size** | 99 | 99 | 96 | **85** | **64** | 13 |
| 2560 | the file's size, scaled | 95 | 84 | 67 | 48 | - | 17 |
| 2560 | **the window's size** | 100 | **99** | **91** | **69** | - | 13 |
| 1280 | the file's size, scaled | 84 | 55 | 32 | - | - | 14 |
| 1280 | **the window's size** | **97** | **78** | 41 | - | - | 13 |

(-: finer than the window's own pixels can show.) FFmpeg's spline16 at the
window's size, never widened, keeps 79 % at 70-85 % in a 2560 window, but
with 26 false, and 62 false at 1280.

Dark lines round bright things: letters, discs, dots and lines at 0.92 on a
ground of 0.15 (0 black, 1 white), and how much of the ground is over 0.02
too dark, with its darkest place. Near: how near all of it is to a true
picture of the same card, in dB (more is nearer).

| View's width | At the file's size, scaled | Near | At the window's size, the spline alone | Near | **Never past the file's pixels** | Near |
|---|---|---|---|---|---|---|
| 1280 | 0.01 %, 0.126 | 31.8 | 4.14 %, 0 | 29.8 | **none** | **33.2** |
| 1920 | 0.31 %, 0.091 | 31.0 | 2.19 %, 0 | 32.3 | **none** | **33.1** |
| 2560 | 0.65 %, 0.052 | 30.1 | 1.57 %, 0 | 31.4 | **none** | **31.7** |
| 3840 | 1.49 %, 0.004 | 29.9 | 1.55 %, 0 | 29.9 | **none** | **30.1** |

(Dark things on a bright ground come out alike. A texture like leaves was up
to 0.6 dB nearer at the file's size, scaled, in views up to 3108 wide: a true
picture averages over each pixel, so it is as soft.)

What that costs is some contrast in strong, even stripes from 50 to 70 % as
fine as the file can hold, in a window finer than the file: such stripes at
60 %, alone, keep 88 % at 3840, where the file's size, scaled, kept 98. (The
first table's are 40 faint ones mixed, as fine detail in a film is.) Letting the spline
past the file's pixels there, by degrees, won back 1 to 8 of those and
brought the dark lines back with them (0.6 to 1.6 % of the ground), and the
card was a little further from the true one. So it is never let past.

It costs more time than before: a whole drawing of that 8K frame took 43 to
47 % longer in software at 3840, 31 to 35 % at 2560 and 24 % at 1920. No
graphics chip has been timed with it yet. The lighter way, for one that can't
keep up, is spline16 (`#define VR_REACH 2` in `VrShader.cpp`): at most 8 %
more time than before, and 92, 78 and 59 % from 50 % up at 3840, 84 and 62 %
at 2560.

The filter on the 4-core cloud machine (FFmpeg 6.1, mpv 0.37, software decoding), an
8K VR180 frame (8192 x 4096) to its 3108 x 1748 view:

- **Building v360's tables** (as the view comes on, and at each turn): about
  0.75 s.
- **Playing:** a test 8K clip played with no clock (`--untimed`) at about
  20 frames a second with the view and 80 without, using about three of
  the four cores. 8K VR180 at 30 or 60 frames a second needs more cores
  than this.
- **The local builds' "VR flat view: speed" step** (`tests/formats/measure_vr.py`)
  times it on the PC and the Mac, in real time, on an 8K VR180 clip of the
  project's own (60 frames a second, HEVC 10-bit). Here, under Xvfb with
  software drawing, as a dry run: about 8 of its 60 frames a second drawn,
  and a turn, paused, about 2.7 s from the press to the turned view drawn
  (paused, mpv also decodes the frame again from a key frame before it,
  here up to 30 frames of 8K in software).

The sample clips' views match an exact render of their scene to about one
grey level of 255 on average (tests below).

## Sound that turns with the view

YouTube's 360 films, and others, can carry ambisonic sound: channels that
are no speakers' but the sound field round the camera, which a headset turns
with the head. Such a film played here in complete silence, with no message
(a tester's find with Firefox's `opus-mapping2` samples, December 2026).
FFmpeg gives this sound a channel layout of its own kind, which no mpv takes
yet, for each piece: "Converting libavcodec frame to mpv frame failed".

It is now heard as ordinary stereo: what comes from the left of the film's
middle on the left, from the right on the right, and from ahead, behind,
above and below in both. It doesn't turn with the flat view. Music laid
beside the field as a plain stereo pair ("head-locked") is mixed in.

- **How:** the player reads the file through a stream of its own that
  changes the few bytes in its header that say what the channels are, so
  that mpv takes them as numbered ones, and a filter for that file mixes
  them (`src/player/AmbisonicSound.h`). The file itself is never changed.
- **Which:** Opus with channel mapping family 2 (WebM, Matroska, MP4, Ogg)
  and 3 (all but MP4), and plain PCM with Google's "SA3D" box in MP4 and
  QuickTime files; any whole order, up to 64 channels. AAC with that box was
  always heard: its own header names speakers.
- **The mix:** half of W with half of Y added at the left and taken away at
  the right. A sound right at the left keeps its level there, one ahead is
  6 dB down in each speaker, and the field alone can never clip.
- **On a network drive** mpv reads some 50 s ahead of a film, but only 1 s
  of one that comes through a stream of the player's, which then stood still
  whenever the drive did for a moment. So the player looks at the drive as
  mpv does (`localstreams::isOnNetworkDrive()`) and has as much read ahead.
- **Where it can't be done** (family 3 in MP4, a film that is still being
  downloaded, a damaged header), the film plays on and the player says "No
  sound: this player can't decode the sound of ...". A sound file with only
  such sound says that it can't be played.

All of this is measured on made-up films, whose sound FFmpeg's and
libopus's own encoders wrote by the published rules
(`tests/data/make_ambisonic_sound.py`): no real one was at hand. Tones
from the left, the right and ahead came out at 0.200, 0.200 and 0.100 of
full scale where they should, and under 0.001 on the other side (up to 0.004
in the family 3 sample, at its low bitrate).

## Limits

- One eye only; no 3D. Either eye is the same scene a few centimetres
  apart.
- Fisheye files are read as FFmpeg reads a fisheye (equidistant, the
  circle filling its half of the frame). A lens whose circle is smaller or
  off-centre shows a little magnified or shifted.
- Sound that turns with the view in a headset is plain stereo here, and
  stays where it is as the view turns.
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
  and the clips; meshes made here, plain ones and others, packed each way,
  cut short and damaged (`layoutOfMesh`, `aDamagedMeshIsSafe`); the name
  rules, with films that only look like VR; the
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
  stays the same size. A name counts in MPEG-TS and AVI as in MP4, and a
  number in a film's title doesn't (`aTsFileThatIsNotNamedVrShowsAsStored`).
- `tst_window_size` (`flatVrViewIsDrawnStraight`): the graphics chip's
  view, read back from the window, matches the scene, turned or not, for
  each layout. (`flatVrViewKeepsFineDetailAndMakesNoneUp`): the shader
  alone, so on Linux too: fine stripes stay in a view larger and smaller
  than the file's own, and in one too small for them become an even grey as
  bright as they are, and bright bars get no dark or glowing line at their
  edges; a half sphere's picture lies as many degrees across as the file says.
  (`flatVrViewOfACubeHasNoSeams`): the shader alone again, on each kind of
  cube map: the view is the scene that was stored, over the cube's edges and
  corners too, in a fine view and a coarse one, with none of the colour that
  runs over between faces beside each other in the frame.
  (`unlabelledVrIsFoundByItsPictures`): the clips with
  no name and no boxes to go by open flat, a single wide picture and a mesh don't.
  (`theViewersChoiceStandsWhenTheFileOpensAgain`): after V, the same file
  opened again stays as V left it, whether its container or its pictures
  made it VR, and in a kind of file whose boxes aren't read (raw frames).
  (`aFilmThatSaysItsKindIsNotGuessedAtAfterItWasLeftAsStored`): V off,
  another film, back and V: the view is the kind its container says; and a
  file put in its place that says nothing is guessed at.
- When the chip refuses the shader: `tst_vr_view`
  (`theRenderersRefusalIsKnown`), the renderer's words; `tst_player`
  (`aRefusedFlatVrViewGoesToTheFilter`), what the player does at them, on
  Linux too; `tst_window_size` (`aShaderTheChipRefusesGivesWayToTheFilter`,
  only where the renderer draws the view), a mistake put in the shader's
  file, so that a new mpv with other words is noticed.
- `tst_vr_view` (`twoEyesAreSeenInThePictures`,
  `aSkyOverSoftGroundIsNoTwoEyes`): the look at the pictures on made-up
  ones: two eyes and two lenses are found, a film's two halves aren't, nor
  a plain sky over a soft ground, which the same scene twice still is.
- `tst_window_size` (`flatVrViewFitsAndVTurnsItOff`): in the window, Fit
  gives a 16:9 window with no bars, V keeps the window's size, and J, L, I
  and K turn the view only while it is on.
- `tst_vr_view` (`dragging`): how far a drag turns each kind of picture, and
  along its edge. `tst_window_size` (`aDragLooksRoundTheFlatVrView`): drags
  and clicks in the window, quick and slow, playing and paused.
- `tst_open_size`: the size read ahead is the view's.
- `tst_ambisonic_sound` (lite): what is changed in each kind of header, the
  mix for each number of channels, and what is left alone. `tst_player`
  (`soundThatTurnsWithTheViewIsHeardInStereo`,
  `filmWhoseSoundNothingCanUseSaysSo`): the level of each tone on each side,
  after a skip too, and the message.
- By hand, on a computer with a graphics chip (`tests/formats/vr_file_again.py
  --app PATH/TO/VideoPlayer`, 5 to 15 s, not on CI): the view comes back in
  the window once the shader's file has been removed from the temporary folder.
- By hand, on the same computers (`tests/formats/compare_vr_view.py --app
  PATH/TO/VideoPlayer`, about 2 min, not on CI): the view is sharper than the
  one before (`vr_view_before.glsl`), draws no lines round a bright disc and
  loses no more frames, in a window as large as the screen, from 1280 wide up;
  if it loses frames, whether the lighter way passes.
  `compare_vr_view_check` (CI) tests what it counts and says.
