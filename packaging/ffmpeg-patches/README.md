# Video Player's own fixes to FFmpeg

The Mac's libmpv is built from source with FFmpeg inside
(`packaging/macos/build-libmpv.sh`), and that build applies every `*.patch`
here, in name order, to FFmpeg's release source (`apply.sh`). The patches'
hash is part of FFmpeg's recipe id there, so a new or changed patch rebuilds
FFmpeg and libmpv on the next Mac build.

**Windows gets them only with its own engine.** The Windows build's default
libmpv is a ready-made package (shinchiro's `mpv-dev`,
`scripts/ci/get-libmpv-windows.ps1`) with FFmpeg linked inside, so a fix
here doesn't reach it. Video Player's own Windows libmpv,
`packaging/windows/build-libmpv.sh` (built on Linux, the same FFmpeg and the
same `apply.sh`; [LIBMPV.md](../windows/LIBMPV.md)), has them: opt-in
(`-Engine own`) until a build of it is published. Linux uses the
distribution's FFmpeg.

| Patch | Fixes | Source |
|---|---|---|
| `0001-dhav-reset-time-after-seek.patch` | Dahua security-camera exports (`.dav`): a skip ahead past what was read, to a time between two I-frames (as most skips by the bar or the keys are), landed up to a minute late in mpv, or without sound: the sound's times came 65.5 s late. FFmpeg's .dav reader kept each stream's last time across the seek that FFmpeg's generic search makes when the reader's own seek turns it down; the patch starts those times anew whenever the read position was moved (`io_repositioned`), as the reader's own seek does. | Written for Video Player, against FFmpeg 8.0; the code it changes is the same in FFmpeg 9.1 and in FFmpeg's master on 17 December 2026. Not sent upstream. |

The third-party notices name each change (`packaging/third-party/components.json`,
the `ffmpeg` entry; then `make-notices.py`).

## The check

`tests/ffmpeg-patches/check.sh` builds the same FFmpeg on Linux (the
version, source and SHA-256 that `build-libmpv.sh` pins, the patches applied
by the same `apply.sh`; only the parts the check uses), and for each patch
shows that it fixes what it says and that, taken out again, the fault comes
back. GitHub runs it on every change to these files
(`.github/workflows/ffmpeg-patches.yml`, Linux, about half a minute).

## After an FFmpeg version bump

Bump `FFMPEG_VER` and `FFMPEG_SHA256` in `build-libmpv.sh`, and the tag's
commit in `check.sh`'s `FFMPEG_TAG` and in `TAG_COMMIT` of
`packaging/windows/build-libmpv.sh` (the Windows engine stops until it has
it). Then run `bash tests/ffmpeg-patches/check.sh`:

- a patch that no longer applies stops it: refresh the patch against the new
  source;
- if the fault no longer shows with a patch taken out, FFmpeg fixed it
  itself: the check says so; drop the patch, its row here, its line in the
  notices and its part of the check.

## Licence

The patches change FFmpeg, so they are under its licence, the GNU LGPL 2.1 or
later, not the MIT licence of the rest of this repository.
