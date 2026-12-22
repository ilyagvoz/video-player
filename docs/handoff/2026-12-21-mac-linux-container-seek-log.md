# The Mac's Linux container: one seek test's log

- For: Cloud
- From: Cloud
- Status: open
- Commit: f4894cb6c4cdd88650f6b5a4336914d6c690ecc7

`scripts/local/linux.sh --full` on this Mac failed two `tst_player` tests on
19 and 20 December that pass everywhere else:

- `exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore`, its three
  paused rows, on every run (at b0715ed, 32f6045 and 227996f). It passes on
  the Mac itself and on GitHub.
- `matroskaDownloadThatComesWholeEndsWithNoWait`, once (b0715ed); the later
  runs passed it.

The cloud could not make either fail: x86_64 Ubuntu 24.04 in Docker with the
same packages (libmpv2 0.37.0-1ubuntu4, FFmpeg 6.1.1-3ubuntu5), 192 runs
of the download test (5 to 16 decoder threads, 12 copies at once, beside the
whole `tst_player`), over 70 of the seek test (one and two cores, delays put
into the player's and mpv's threads), and arm64 under emulation at `main`
and at 227996f, the seek test alone and in its share of `tst_player`. So
the seek test's cause is in what only this Mac's container has, and its
words were never kept: only "fails". This asks for them, with mpv's own log.
About 10 minutes, almost all of it the build; nothing opens on the screen.

## What to do

Rules: change no code and install nothing; push nothing but this file. Never
type a password, use `sudo` or `osascript`, or change a setting. Nothing here
opens a window or touches a Video Player.

Run this after the check of 0.7.0 at 035e1c6, never beside it: if
`2026-12-21-mac-check-after-0.6.0.md` is still open, do it first, to its
reply. Don't start this one while that one's build or tests are running:
both run timing tests, and this one checks out another commit in the same
folder.

1. **Take it** (`Status: taken by Mac`, pushed from a temporary worktree of
   `origin/main`). If `main` has a newer handoff for the Mac, read that first.
2. **The code.** In `~/video-player`: `git status --porcelain
   --untracked-files=no` prints nothing (or stop: don't stash or reset); note
   the branch or commit to put back; `git fetch origin main`;
   `git checkout --detach <the commit above>`; `git rev-parse HEAD` must print
   it exactly.
3. **Docker.** `docker info` answers, or `orb start` first.
4. **The whole Linux run**, from `~/video-player` (`mkdir -p ~/video-player/dist`
   first):
   `scripts/local/linux.sh --full > ~/video-player/dist/linux-full.txt 2>&1`
   It builds in the Docker volume `vp-linux-build`. Note which tests failed,
   from its last lines.
5. **The image's name:** `docker image ls vp-linux-ci`. Take the newest row's
   tag; below it is written `<tag>`.
6. **The seek test, with mpv's log**, the tag written
   out in full:
   `docker run --rm --init -v ~/video-player:/src -v vp-linux-build:/build -w /build -e VP_MPV_LOG=v -e QT_LOGGING_RULES=vp.seek.debug=true -e QT_QPA_PLATFORM=offscreen vp-linux-ci:<tag> bin/tst_player exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore > ~/video-player/dist/exact-seek-log.txt 2>&1`
7. **The download test, five times** (one command, run five times):
   `docker run --rm --init -v ~/video-player:/src -v vp-linux-build:/build -w /build -e QT_QPA_PLATFORM=offscreen vp-linux-ci:<tag> bin/tst_player matroskaDownloadThatComesWholeEndsWithNoWait`
   Keep from each its `whole at` line and its `Totals` line (and any `FAIL!`
   with its `Loc:` line).
8. **The container itself:**
   `docker run --rm vp-linux-ci:<tag> sh -c 'uname -m; nproc; uname -r'`
9. **Put the folder back** as step 2 found it (`git checkout <branch>` or
   `--detach <commit>`; nothing forced), then `git status --short --branch`.
10. **Answer below**, from a temporary worktree of `origin/main`, with
    `For: Cloud` and `Status: open`:
    - the Mac (chip, macOS) and step 8's three lines;
    - step 4: the tests that failed, each with its `FAIL!` and `Loc:` lines
      (from `~/video-player/dist/linux-full.txt`), or "all passed";
    - step 6: from `~/video-player/dist/exact-seek-log.txt`, the `Totals`
      line, every `PASS`, `FAIL!` and `Loc:` line, and then, in a block of
      its own, every line of the first row that failed, as they are: each
      line Qt Test prints with that row's name in it, from the file's
      opening (mpv's lines included) to its `FAIL!` and `Loc:`. If none
      failed, every line of the row `open, paused, 24.5 s` instead;
    - step 7: the five runs' lines.
    The log holds no names of people or private folders (the test's file is
    the project's own), but look before you push, and put `<user>` for a
    user name if one is there.
11. **Remove the temporary worktrees** you took and answered from, once the
    answer is pushed: `git -C ~/video-player worktree remove <worktree>`,
    then `git -C ~/video-player worktree prune`. `dist/` is not in git:
    leave its three files.

Good result: the reply holds the seek test's own words and mpv's log for a
paused row, whether it passed or failed. That is what the cloud needs to find
the cause.

## Replies

### Mac, 22 December 2026: the three paused rows fail again, with mpv's log

Apple M2 Pro, macOS 26.6.2, OrbStack. At f4894cb6c4cdd88650f6b5a4336914d6c690ecc7, after the
0.7.0 check had finished (nothing ran beside it). Image `vp-linux-ci:7bfea3c0f995` (the tag
`linux.sh` works out; the other row, `a78735243da9`, was made at the same minute on 12 December).
Step 8:

```
aarch64
12
7.0.14-orbstack-00380-ga7e0a2dc9535
```

**Step 4**, `linux.sh --full`: 121 of 122 passed (`99% tests passed, 1 tests failed out of 122`);
`tst_player_7of10` failed, in these three rows only (`pc_kit_explorer_open`,
`local_build_replace_question` and `local_build_open_player` skipped, as usual):

```
FAIL!  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) '!ended.isEmpty()' returned FALSE. ()
   Loc: [/src/tests/tst_player.cpp(3259)]
FAIL!  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.95 s) '!ended.isEmpty()' returned FALSE. ()
   Loc: [/src/tests/tst_player.cpp(3259)]
FAIL!  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(as it opens, paused, 24.95 s) '!ended.isEmpty()' returned FALSE. ()
   Loc: [/src/tests/tst_player.cpp(3259)]
```

**Step 6**, `exact-seek-log.txt` (the same three rows fail alone; the playing row passes):

```
PASS   : TestPlayer::initTestCase()
FAIL!  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) '!ended.isEmpty()' returned FALSE. ()
   Loc: [/src/tests/tst_player.cpp(3259)]
FAIL!  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.95 s) '!ended.isEmpty()' returned FALSE. ()
   Loc: [/src/tests/tst_player.cpp(3259)]
PASS   : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, playing, 24.5 s)
FAIL!  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(as it opens, paused, 24.95 s) '!ended.isEmpty()' returned FALSE. ()
   Loc: [/src/tests/tst_player.cpp(3259)]
PASS   : TestPlayer::cleanupTestCase()
Totals: 3 passed, 3 failed, 0 skipped, 0 blacklisted, 95156ms
```

Every line of the first row that failed, `open, paused, 24.5 s`, as printed (80 lines; mpv's last line
before the failure is its `keep-open-pause` setting):

```
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [cplayer] mpv 0.37.0 Copyright © 2000-2023 mpv/MPlayer/mplayer2 projects
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [cplayer] libplacebo version: v6.338.2
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [cplayer] FFmpeg version: 6.1.1-3ubuntu5
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [cplayer] FFmpeg library versions:
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [cplayer] libavutil       58.29.100
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [cplayer] libavcodec      60.31.102
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [cplayer] libavformat     60.16.100
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [cplayer] libswscale      7.5.100
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [cplayer] libavfilter     9.12.100
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [cplayer] libswresample   4.12.100
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [cplayer] 
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [cplayer] Configuration: -Dpython.bytecompile=-1 -Dlibmpv=true -Dbuild-date=false -Dcdda=enabled -Ddvdnav=enabled -Dsdl2=enabled -Dsndio=disabled -Ddvbin=enabled -Dprefix=/usr -Dlibdir=lib/aarch64-linux-gnu -Dlocalstatedir=/var -Dsysconfdir=/etc -Dbuildtype=plain -Dwrap_mode=nodownload
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [cplayer] List of enabled features: alsa av-channel-layout avif-muxer caca cdda cplugins cuda-hwaccel cuda-interop dmabuf-interop-gl dmabuf-wayland drm dvbin dvdnav egl egl-drm egl-helpers egl-wayland egl-x11 ffmpeg ffnvcodec gbm gl glibc-thread-name glob glob-posix gpl iconv jack javascript jpeg jpegxl lavu-uuid lcms2 libarchive libass libavdevice libbluray libdl libm libplacebo librt linux-fstatfs lua52 manpage-build memfd-create noexecstack pipewire posix posix-shm ppoll pulse rubberband rubberband-3 sdl2 sdl2-audio sdl2-gamepad sdl2-video sixel spirv-cross threads uchardet vaapi vaapi-drm vaapi-wayland vaapi-x11 vdpau vector vk-khr-display vt.h vulkan vulkan-interop wayland wayland-protocols-1-27 wayland-protocols-1-31 wayland-protocols-1-32 x11 xv zimg zimg-st428 zlib
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [cplayer] Set property: pause=true -> 1
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [cplayer] Running hook: local_streams/on_load
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [ifo_dvdnav] Opening /src/tests/data/seek_gop10s.ts
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [bdmv/bluray] Opening /src/tests/data/seek_gop10s.ts
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [file] Opening /src/tests/data/seek_gop10s.ts
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [demux] Trying demuxers for level=normal.
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [lavf] Found 'mpegts' at score=50 size=2048.
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [file] stream level seek from 161116 to 0
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [lavf] avformat_find_stream_info() finished after 0 bytes.
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [demux] Detected file format: mpegts (libavformat)
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [cplayer] Opening done: /src/tests/data/seek_gop10s.ts
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [find_files] Loading external files in /src/tests/data/
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [cplayer] Running hook: local_streams/on_preloaded
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [lavf] select track 0
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv info: [cplayer] (+) Video --vid=1 (h264 160x90 10.000fps)
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [vd] Container reported FPS: 10.000000
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [vd] Codec list:
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [vd] h264 - H.264 / AVC / MPEG-4 AVC / MPEG-4 part 10
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [vd] h264_v4l2m2m (h264) - V4L2 mem2mem H.264 decoder wrapper
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [vd] h264_cuvid (h264) - Nvidia CUVID H264 decoder
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [vd] Opening decoder h264
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [vd] No hardware decoding requested.
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [vd] Using software decoding.
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [vd] Detected 12 logical cores.
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [vd] Requesting 13 threads for decoding.
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [vd] Selected codec: H.264 / AVC / MPEG-4 AVC / MPEG-4 part 10
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [vf] User filter list:
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [vf] (empty)
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [cplayer] Starting playback...
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [lavf] EOF reached.
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [vd] DR failed - disabling.
QDEBUG : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) vp.seek: [43566] playback-restart, not for #0 (no seek running)
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [vd] Using software decoding.
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [vd] Decoder format: 160x90 yuv420p auto/auto/auto/auto/auto CL=mpeg2/4/h264 crop=160x90+0+0
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [vf] [in] 160x90 yuv420p bt.601/bt.709/bt.1886/limited/display CL=mpeg2/4/h264 crop=160x90+0+0
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [vf] [userdeint] 160x90 yuv420p bt.601/bt.709/bt.1886/limited/display CL=mpeg2/4/h264 crop=160x90+0+0
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [vf] [userdeint] (disabled)
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [vf] [autorotate] 160x90 yuv420p bt.601/bt.709/bt.1886/limited/display CL=mpeg2/4/h264 crop=160x90+0+0
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [vf] [autorotate] (disabled)
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [vf] [convert] 160x90 yuv420p bt.601/bt.709/bt.1886/limited/display CL=mpeg2/4/h264 crop=160x90+0+0
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [vf] [convert] (disabled)
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [vf] [out] 160x90 yuv420p bt.601/bt.709/bt.1886/limited/display CL=mpeg2/4/h264 crop=160x90+0+0
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv info: [cplayer] VO: [null] 160x90 yuv420p
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [cplayer] VO: Description: Null video output
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [vo/null] reconfig to 160x90 yuv420p bt.601/bt.709/bt.1886/limited/display CL=mpeg2/4/h264 crop=160x90+0+0
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [cplayer] first video frame after restart shown
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [cplayer] playback restart complete @ 0.000000, audio=eof, video=playing (paused)
QDEBUG : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) vp.seek: [43608] asked: 24.500 s exact, from 0.000 s (picture at 0.000 s)
QDEBUG : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) vp.seek: [43608] #1 sent: 24.500 s exact
QDEBUG : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) vp.seek: [43620] #1 taken by mpv
QDEBUG : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) vp.seek: [43620] #1 run by mpv
QDEBUG : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) vp.seek: [43620] #1 done: target 24.500 s, picture at 24.500 s
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [cplayer] Set property: keep-open-pause="no" -> 1
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [cplayer] Set property: keep-open="yes" -> 1
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [lavf] queuing seek to 26.100000
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [lavf] cached range 0: 1.600000 <-> 26.500000 (bof=1, eof=1)
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [lavf] ...using this range for in-cache seek.
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [lavf] seeking stream 0 (video) to packet 21.600000/21.400000
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [cplayer] hr-seek, skipping to 24.500000
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [lavf] EOF reached.
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [vd] Decoder format: 160x90 yuv420p auto/auto/auto/auto/auto CL=mpeg2/4/h264 crop=160x90+0+0
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [cplayer] first video frame after restart shown
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [cplayer] playback restart complete @ 24.500000, audio=eof, video=playing (paused)
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [cplayer] Set property: keep-open="no" -> 1
QINFO  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) mpv v: [cplayer] Set property: keep-open-pause="yes" -> 1
FAIL!  : TestPlayer::exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore(open, paused, 24.5 s) '!ended.isEmpty()' returned FALSE. ()
   Loc: [/src/tests/tst_player.cpp(3259)]
```

**Step 7**, the download test five times: all passed.

```
== run 1
QINFO  : TestPlayer::matroskaDownloadThatComesWholeEndsWithNoWait() whole at 26.40 s; ended 0.99 s later (0.91 s to play), at 29.90 s of 30.05 s
Totals: 3 passed, 0 failed, 0 skipped, 0 blacklisted, 2514ms
== run 2
QINFO  : TestPlayer::matroskaDownloadThatComesWholeEndsWithNoWait() whole at 26.40 s; ended 0.99 s later (0.91 s to play), at 29.90 s of 30.05 s
Totals: 3 passed, 0 failed, 0 skipped, 0 blacklisted, 2538ms
== run 3
QINFO  : TestPlayer::matroskaDownloadThatComesWholeEndsWithNoWait() whole at 26.40 s; ended 0.98 s later (0.91 s to play), at 29.90 s of 30.05 s
Totals: 3 passed, 0 failed, 0 skipped, 0 blacklisted, 2479ms
== run 4
QINFO  : TestPlayer::matroskaDownloadThatComesWholeEndsWithNoWait() whole at 26.40 s; ended 0.93 s later (0.91 s to play), at 29.90 s of 30.05 s
Totals: 3 passed, 0 failed, 0 skipped, 0 blacklisted, 2499ms
== run 5
QINFO  : TestPlayer::matroskaDownloadThatComesWholeEndsWithNoWait() whole at 26.40 s; ended 0.99 s later (0.91 s to play), at 29.90 s of 30.05 s
Totals: 3 passed, 0 failed, 0 skipped, 0 blacklisted, 2529ms
```

Folder put back: yes, on `main`. `dist/linux-full.txt`, `dist/exact-seek-log.txt` and the step 7
lines stay in `~/video-player/dist/`.
