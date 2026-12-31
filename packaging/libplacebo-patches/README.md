# Video Player's fixes to libplacebo

The Mac's libmpv is built from source with libplacebo inside
(`packaging/macos/build-libmpv.sh`), and that build applies every `*.patch`
here, in name order, to a copy of libplacebo's pinned source (`apply.sh`).
The patches' hash is part of libplacebo's recipe id there, so a new or
changed patch rebuilds libplacebo and libmpv on the next Mac build.

**Why:** on the Mac, mpv hands each plane of a frame that VideoToolbox
decoded to libplacebo as a rectangle texture (`GL_TEXTURE_RECTANGLE`: that is
how macOS's OpenGL shows an IOSurface; mpv's `video/out/hwdec/hwdec_mac_gl.c`).
libplacebo 7.387.0's scalers ask such a texture's size with
`textureSize(tex, 0)`, which GLSL has only for the other kinds of texture, so
the shader of the chroma's scaling fails to compile on every hardware-decoded
video ("No matching function for call to textureSize(sampler2DRect, int)",
then "Failed dispatching scaler.. disabling"). libplacebo then turns every
scaler but bilinear off for as long as the player's renderer lives
(`PL_RENDER_ERR_SAMPLING`): the rest of the session's videos, decoded in
hardware or not, are scaled up and down with plain bilinear filtering instead
of mpv's Lanczos and Hermite. A 4:2:2 frame isn't drawn at all, which is why
the player asks VideoToolbox for 4:2:0 frames (`hwdec-image-format=p010` in
`src/player/MpvPlayer.cpp`). libplacebo's own master fixed this on 12 December
2026, after its latest release; these are those commits, backported.

**Windows doesn't take them.** mpv's ways of handing hardware-decoded frames
to OpenGL there (`video/out/opengl/hwdec_dxva2gldx.c` and the others) give
libplacebo ordinary 2D textures, or copy the frames back to memory, so the
fault can't happen; Video Player's own Windows libmpv
(`packaging/windows/build-libmpv.sh`) builds libplacebo as it is. Linux uses
the distribution's libmpv.

| Patch | Fixes | Source |
|---|---|---|
| `0001-glsl_preproc-add-texSize-and-texFetch.patch` | Nothing by itself: adds `sh_tex_size()` and `sh_tex_fetch()` (and `${texSize: ...}`, `${texFetch: ...}` in libplacebo's GLSL templates), which give a texture's size and fetch a texel the right way for its kind; the next two use them. | libplacebo commit 2a5f6e49, unchanged |
| `0002-shaders-fix-the-texture-size-of-rectangle-samplers.patch` | The scalers (Lanczos, Hermite, bicubic, Gaussian, oversample, the polar ones) and mpv's user shaders on rectangle textures: the Mac's "textureSize(sampler2DRect, int)" error, the bilinear-only picture after it, and the black 4:2:2 picture. | libplacebo commit 997068c6; v7.387.0 still has two copies of the bicubic code in `sampling.c` that upstream later merged into `sh_bicubic()`, so its one-line change there is made in both |
| `0003-film_grain-fix-texelFetch-on-rectangle-samplers.patch` | AV1 film grain on rectangle textures: its shader failed to compile and the grain was left out from then on. Not reached in the player today: mpv hands libplacebo the grain only with `--vd-lavc-film-grain=gpu`, or when its video output says it draws grain, which the render API's (`vo_libmpv`) doesn't. Taken as the rest of upstream's fix, so a later mpv that hands the grain over keeps working. (H.274's grain, changed the same way, needs compute shaders, which macOS's OpenGL lacks.) | libplacebo commit 6d11c1c3; the same change, written with `GLSL()` as v7.387.0's code is |

Left as it is: libplacebo's deinterlacer still asks `textureSize(tex, 0)`
(upstream's later 4a559ea7 only makes it refuse rectangle textures
cleanly). mpv's gpu-next never asks libplacebo to deinterlace unless
`--libplacebo-opts` says so, and the player doesn't.

The third-party notices name the changes (`packaging/third-party/components.json`,
the `libplacebo` entry; then `make-notices.py`).

## The check

`tests/libplacebo-patches/check.sh` builds the same libplacebo on Linux (the
version and commit that `build-libmpv.sh` pins, with its options, the patches
applied by the same `apply.sh`) and draws video frames whose planes are
rectangle textures, as on the Mac, in an OpenGL context made like the Mac's
(GLSL 4.10, no compute shaders; Mesa's software renderer, no window), next
to the same frames from ordinary textures (`rect_check.c`). With the patches
each picture is the same either way, to one step in 255, with no error;
with a patch taken out, its fault comes back (Mesa's compiler gives the
Mac's error). GitHub runs it on every change to these files
(`.github/workflows/libplacebo-patches.yml`, Linux, a minute or two with
the packages' install).

## After a libplacebo version bump

Bump `LIBPLACEBO_VER` and `LIBPLACEBO_COMMIT` in `build-libmpv.sh`, then run
`bash tests/libplacebo-patches/check.sh` on Linux (it needs EGL and Mesa; from
a Mac, inside `scripts/local/linux.sh --shell`, after installing the packages
the script names), or let GitHub run it on the bump's pull request:

- a patch that no longer applies stops it: if the new release has
  libplacebo's commits above, drop the patches, their rows here, the note in
  the notices and this check; otherwise refresh them;
- if a fault no longer shows with its patch taken out, libplacebo fixed it
  itself: the check says so; drop that patch.

## Licence

The patches change libplacebo, so they are under its licence, the GNU LGPL 2.1 or
later, not the MIT licence of the rest of this repository.
