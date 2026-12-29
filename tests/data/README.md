# Test media

Tiny files (a few KB) so the tests run anywhere without downloads.
Regenerate with ffmpeg:

```sh
ffmpeg -f lavfi -i "testsrc2=size=160x90:rate=25:duration=2" \
       -f lavfi -i "sine=frequency=440:sample_rate=44100:duration=2" \
       -c:v libx264 -preset veryslow -crf 40 -g 5 -pix_fmt yuv420p \
       -c:a aac -b:a 24k -ac 1 -shortest -movflags +faststart clip_160x90.mp4

# 30 s, video only, 5 fps, a keyframe every second (seeking and fading tests)
ffmpeg -f lavfi -i "testsrc2=size=160x90:rate=5:duration=30" \
       -c:v libx264 -preset veryslow -crf 45 -g 5 -pix_fmt yuv420p -an \
       -movflags +faststart clip_30s.mp4

# 211 frames at 30 fps, video only: 7.0333 s, not a whole number of
# milliseconds, as most films (tst_window: the seek bar's right end is the end)
ffmpeg -f lavfi -i "testsrc2=size=160x90:rate=30" -frames:v 211 \
       -c:v libx264 -preset veryslow -crf 45 -g 30 -pix_fmt yuv420p -an \
       -movflags +faststart clip_211f_30fps.mp4

# 120 s, 640x360, 10 fps, a keyframe only every 20 s (tst_seek: a small
# stand-in for big files whose keyframes are far apart; about 540 KB)
ffmpeg -f lavfi -i "testsrc2=size=640x360:rate=10:duration=120" \
       -c:v libx264 -preset veryslow -crf 51 -g 200 -keyint_min 200 \
       -sc_threshold 0 -bf 0 -pix_fmt yuv420p -an -movflags +faststart \
       seek_longgop.mp4

# 30 s with sound, Matroska and MP4 (index first), 160x90, 10 fps, a
# keyframe every 2 s (tst_player: a download cut short has the length of
# what is there; the tests cut copies of them)
for ext in mkv mp4; do
  ffmpeg -f lavfi -i "testsrc2=size=160x90:rate=10:duration=30" \
         -f lavfi -i "sine=frequency=440:sample_rate=22050:duration=30" \
         -c:v libx264 -preset veryslow -crf 45 -g 20 -pix_fmt yuv420p \
         -c:a aac -b:a 16k -ac 1 -shortest $([ $ext = mp4 ] && echo -movflags +faststart) \
         clip_30s_sound.$ext
done

# The same MP4, its tracks stored one after another (all the video, then
# all the sound), and with its video starting 5 s late (an empty edit
# first): tst_player, a cut-short MP4's length by its longest track, and
# one with an empty edit first counted in the film's time (other edit
# lists, made from it in the test, are left to mpv)
python3 make_mp4_apart.py clip_30s_sound.mp4 clip_30s_sound_apart.mp4

# The same Matroska file with its index (Cues) before its frames, nothing
# of its own after them: cut short, mpv says nothing of the cut (tst_player,
# its early end is still told)
ffmpeg -i clip_30s_sound.mkv -c copy -cues_to_front 1 clip_30s_sound_cues_first.mkv
ffmpeg -i clip_30s_sound.mp4 -itsoffset 5 -i clip_30s_sound.mp4 \
       -map 1:v -map 0:a -c copy -movflags +faststart clip_30s_sound_late.mp4

# The Matroska file copied into MP4, as people do to turn a film from
# Matroska into MP4: its video has B-frames, so FFmpeg gives it an edit
# list of two edits, an empty one of 46 ms, then the track (tst_player:
# cut short, its length is still found, and it plays on as it grows)
ffmpeg -i clip_30s_sound.mkv -c copy -movflags +faststart clip_30s_sound_remuxed.mp4

# 25 s MPEG-TS, 160x90, 10 fps, a keyframe every 10 s (tst_player: exact
# seeks land although the demuxer finds only the keyframe after the target)
ffmpeg -f lavfi -i "testsrc2=size=160x90:rate=10:duration=25" \
       -c:v libx264 -preset veryslow -crf 51 -g 100 -keyint_min 100 \
       -sc_threshold 0 -pix_fmt yuv420p -an -f mpegts seek_gop10s.ts

# 20 s MPEG-TS of one picture a second, with B-frames, and 4 s MPEG-PS, a
# keyframe every 10 s and 2 s (tst_player: back to the start shows the
# first picture, not the next keyframe's)
ffmpeg -f lavfi -i "testsrc2=size=64x36:rate=1:duration=20" \
       -c:v libx264 -preset veryslow -crf 40 -g 10 -keyint_min 10 \
       -sc_threshold 0 -bf 4 -pix_fmt yuv420p -an \
       -f mpegts -fflags +bitexact slides_1fps.ts
ffmpeg -f lavfi -i "testsrc2=size=64x48:rate=25:duration=4" \
       -c:v mpeg2video -g 50 -bf 2 -sc_threshold 1000000000 -q:v 2 \
       -pix_fmt yuv420p -an -f mpeg -fflags +bitexact -flags:v +bitexact \
       ps_gop2s.mpg

# 12 s MPEG-TS, HEVC 160x90, 25 fps, x265's open GOPs: an IDR picture, then
# a CRA picture every 2 s, with RASL pictures before each (tst_player: an
# exact seek between two shows the film, not grey blocks; tst_ts_joins: the
# gap between its random-access pictures is found)
ffmpeg -f lavfi -i "testsrc2=size=160x90:rate=25:duration=12" \
       -c:v libx265 -preset medium -crf 32 \
       -x265-params "keyint=50:min-keyint=50:scenecut=0" -pix_fmt yuv420p \
       -an -f mpegts -fflags +bitexact seek_hevc_opengop2s.ts

# 12 s MPEG-TS as a TV recording: H.264 160x90, 25 fps, B-frames, a
# keyframe every second, and MP2 mono sound (tst_player: a recording that
# grew and stopped, skipped to its end; and one that plays on as it grows)
ffmpeg -f lavfi -i "testsrc2=size=160x90:rate=25:duration=12" \
       -f lavfi -i "sine=frequency=440:sample_rate=48000:duration=12" \
       -c:v libx264 -preset veryslow -crf 40 -g 25 -keyint_min 25 \
       -sc_threshold 0 -bf 2 -pix_fmt yuv420p -c:a mp2 -b:a 32k -ac 1 \
       -f mpegts tv_recording_12s.ts

# 10 s of picture and 13 s of sound in MPEG-TS: H.264 160x90, 25 fps, a
# keyframe every 5 s, MP2 mono (tst_player: a skip into the sound past the
# last picture shows that picture, not the one from before the skip)
ffmpeg -f lavfi -i "testsrc2=size=160x90:rate=25:duration=10" \
       -f lavfi -i "sine=frequency=440:sample_rate=16000:duration=13" \
       -c:v libx264 -preset veryslow -crf 45 -g 125 -keyint_min 125 \
       -sc_threshold 0 -bf 2 -pix_fmt yuv420p -c:a mp2 -b:a 8k -ac 1 \
       -f mpegts -fflags +bitexact ts_sound_past_picture.ts

# 8 s MPEG-TS as a DVB broadcast: MPEG-2 160x90, 25 fps, a GOP of 12 with
# B-frames, MP2 mono (tst_player: a bar jump or Right to a TS file's end
# shows the last picture)
ffmpeg -f lavfi -i "testsrc2=size=160x90:rate=25:duration=8" \
       -f lavfi -i "sine=frequency=440:sample_rate=48000:duration=8" \
       -c:v mpeg2video -g 12 -bf 2 -q:v 31 -c:a mp2 -b:a 32k -ac 1 \
       -f mpegts -fflags +bitexact tv_mpeg2_8s.ts

# 40 s MPEG-TS as a screen recording: H.264 160x90, 5 fps, a keyframe
# every 10 s, MP2 mono (tst_player: Right to the end of a TS file whose
# last keyframe is far before its end)
ffmpeg -f lavfi -i "testsrc2=size=160x90:rate=5:duration=40" \
       -f lavfi -i "sine=frequency=440:sample_rate=16000:duration=40" \
       -c:v libx264 -preset veryslow -crf 51 -g 50 -keyint_min 50 \
       -sc_threshold 0 -bf 2 -pix_fmt yuv420p -c:a mp2 -b:a 8k -ac 1 \
       -f mpegts -fflags +bitexact screen_recording_gop10s.ts

# 15 s MPEG-TS with no sound: H.264 160x90, 25 fps, a keyframe every 5 s,
# each picture a flat grey that brightens with its time (tst_player: a jump
# to the end of a TS file whose seek, and mpv's own seek of its last frame
# after it, show no picture: the last one shows, not the one from before)
ffmpeg -f lavfi -i "nullsrc=s=160x90:r=25:d=15,geq=lum='16+14*T':cb=128:cr=128" \
       -c:v libx264 -preset veryslow -crf 30 -g 125 -keyint_min 125 \
       -sc_threshold 0 -bf 2 -pix_fmt yuv420p -an -pat_period 1 -sdt_period 1 \
       -f mpegts -fflags +bitexact ts_gop5s_no_sound.ts

# 12 s FLV and MPEG-PS with no sound, 25 fps, a keyframe every 10 s
# (tst_player: paused, the bar dragged to the end stays on the last picture)
ffmpeg -f lavfi -i "testsrc2=size=64x36:rate=25:duration=12" -c:v libx264 \
       -preset slow -crf 35 -g 250 -sc_threshold 0 -pix_fmt yuv420p -an \
       -fflags +bitexact -flags:v +bitexact flv_gop10s.flv
ffmpeg -f lavfi -i "testsrc2=size=64x48:rate=25:duration=12" -c:v mpeg2video \
       -g 250 -sc_threshold 1000000000 -b:v 60k -maxrate 100k -bufsize 200k \
       -an -f vob -fflags +bitexact -flags:v +bitexact ps_gop10s.mpg

# 12 s VBR MP3 without a Xing header: a quiet tone, then noise, so FFmpeg's
# guess of its length from the first frames' bitrate is about 23 s
ffmpeg -f lavfi -i "aevalsrc='0.2*sin(2*PI*440*t)+if(gte(t,6),0.3*(2*random(0)-1),0)':s=22050:d=12" \
       -ac 1 -c:a libmp3lame -q:a 6 -write_xing 0 -id3v2_version 3 -metadata title=x \
       vbr_noxing.mp3

# 12 s AVI written to a pipe, so its header is never filled in: it claims
# 2^30 frames and has no index (FFmpeg says it lasts 76 minutes)
ffmpeg -f lavfi -i "testsrc2=s=160x90:r=10" -f lavfi -i "sine=f=440:r=22050" -t 12 \
       -c:v mpeg4 -q:v 10 -g 50 -c:a libmp3lame -b:a 32k -ac 1 -f avi pipe:1 > noindex.avi

ffmpeg -f lavfi -i "sine=frequency=660:sample_rate=48000:duration=2" \
       -c:a libopus -b:a 16k -ac 1 tone.opus

# 4 s AVI as FFmpeg writes it to a file: its header filled in, with an
# index (tst_player cuts a copy in half: a download that stopped)
ffmpeg -f lavfi -i "testsrc2=s=160x90:r=10" -f lavfi -i "sine=f=440:r=22050" -t 4 \
       -c:v mpeg4 -q:v 10 -g 20 -c:a libmp3lame -b:a 32k -ac 1 clip_4s.avi

# A song and an AVI big enough that mpv, paused at the start of their first
# half, hasn't read to its end (it reads about a second, and 32 KB more,
# ahead): tst_player writes the rest while they play, as a download that
# was still being written as it opened (about 240 and 230 KB)
ffmpeg -f lavfi -i "sine=frequency=660:sample_rate=44100:duration=6" \
       -c:a libmp3lame -b:a 320k -ac 1 song_6s_320k.mp3
ffmpeg -f lavfi -i "testsrc2=s=160x90:r=10" -f lavfi -i "sine=f=440:r=44100" -t 6 \
       -c:v mpeg4 -q:v 10 -g 20 -c:a libmp3lame -b:a 192k -ac 1 clip_6s.avi

# A song and an AVI long enough to play on, a few seconds at a time, while
# they are still being written: tst_player writes them in pieces as they
# play, a download that playback catches up with (about 290 and 400 KB)
ffmpeg -f lavfi -i "sine=frequency=550:sample_rate=44100:duration=24" \
       -c:a libmp3lame -b:a 96k -ac 1 song_24s_96k.mp3
ffmpeg -f lavfi -i "testsrc2=s=160x90:r=10" -f lavfi -i "sine=f=440:r=44100" -t 24 \
       -c:v mpeg4 -q:v 20 -g 20 -c:a libmp3lame -b:a 96k -ac 1 clip_24s.avi

# Chained Ogg: two Opus streams, one after the other (an internet radio
# recording, each song a stream of its own)
ffmpeg -f lavfi -i "sine=frequency=440:sample_rate=48000:duration=1.5" \
       -c:a libopus -b:a 16k -ac 1 -metadata title=First -f ogg a.opus
ffmpeg -f lavfi -i "sine=frequency=660:sample_rate=48000:duration=1.5" \
       -c:a libopus -b:a 16k -ac 1 -metadata title=Second -f ogg b.opus
cat a.opus b.opus > chained.opus

# 30 s film whose sound is a rising tone: 300 Hz at 0:00, 40 Hz higher each
# second, so the pitch heard on an output says where in the film it is
# (tests/sound/sound_follows_output_test.py). About 43 KB
ffmpeg -f lavfi -i "color=c=0x3060a0:size=160x90:rate=5:duration=30" \
       -f lavfi -i "aevalsrc='0.5*sin(2*PI*(300*t+20*t*t))':s=16000:d=30" \
       -c:v libx264 -preset veryslow -crf 51 -g 50 -pix_fmt yuv420p \
       -c:a libopus -b:a 8k -ac 1 -shortest -movflags +faststart chirp_30s.mp4

# 160x90 stored, tagged to be shown rotated by 90 degrees (so 90x160)
ffmpeg -f lavfi -i "testsrc2=size=160x90:rate=25:duration=1" \
       -c:v libx264 -preset veryslow -crf 40 -pix_fmt yuv420p -an plain.mp4
ffmpeg -display_rotation 90 -i plain.mp4 -c copy rotated_90.mp4

# 1 s ProRes 422 Proxy (the local build scripts time how fast it starts)
ffmpeg -f lavfi -i "testsrc2=size=160x90:rate=25:duration=1" \
       -f lavfi -i "sine=frequency=440:sample_rate=22050:duration=1" \
       -c:v prores_ks -profile:v 0 -c:a pcm_s16le -ac 1 prores_1s.mov

# 1 s H.264 640x360, video only (does the Mac's hardware decoder take it?)
ffmpeg -f lavfi -i "testsrc2=size=640x360:rate=25:duration=1" \
       -c:v libx264 -preset veryslow -crf 40 -pix_fmt yuv420p -profile:v high -an \
       -movflags +faststart h264_640x360.mp4

# 1 s HEVC Main 10 (10-bit), video only: the app plays it with its own
# decoder settings (app_hevc_decodes: hardware where the computer has one,
# else software, e.g. on CI machines with no graphics chip)
ffmpeg -f lavfi -i "testsrc2=size=160x90:rate=25:duration=1" \
       -c:v libx265 -preset veryslow -crf 40 -pix_fmt yuv420p10le \
       -x265-params log-level=error -an hevc10_160x90.mkv

# Solid colour, for the window-size test: a black row or column at the
# picture's edge is a bar. tallpixels: 720x480 stored with 8:9 pixels, shown
# as 720x540 (DVD-like). One picture a second: every picture is the same,
# and each one drawn costs a repaint of the whole window and, in 4K, its
# decoding, all on the processor on CI (at 5 a second, a quarter of what
# the window-size tests cost there).
for s in 3840x2160 1920x804 720x1280 40x3200 3200x40 160x90; do
  ffmpeg -f lavfi -i "color=c=0x2f8fd8:size=$s:rate=1:duration=2" \
         -c:v libx264 -preset veryslow -crf 45 -g 10 -pix_fmt yuv420p -an \
         -movflags +faststart color_$s.mp4
done
ffmpeg -f lavfi -i "color=c=0x2f8fd8:size=720x480:rate=1:duration=2,setsar=8/9" \
       -c:v libx264 -preset veryslow -crf 45 -g 10 -pix_fmt yuv420p -an \
       -movflags +faststart color_720x480_tallpixels.mp4
ffmpeg -display_rotation 90 -i color_160x90.mp4 -c copy color_160x90_rotated90.mp4

# Real-world shapes for the window-size test. Phone video: stored 1280x720,
# shown upright (720x1280). 16:9 DVD: wide pixels (NTSC 32:27, PAL 64:45).
V="-c:v libx264 -preset veryslow -crf 45 -g 10 -pix_fmt yuv420p -an -movflags +faststart"
C="color=c=0x2f8fd8"
ffmpeg -f lavfi -i "$C:size=1280x720:rate=1:duration=2" $V phone.mp4
ffmpeg -display_rotation 270 -i phone.mp4 -c copy color_1280x720_rotated270.mp4
ffmpeg -display_rotation 180 -i color_160x90.mp4 -c copy color_160x90_rotated180.mp4
ffmpeg -f lavfi -i "$C:size=720x480:rate=1:duration=2,setsar=32/27" $V color_720x480_widepixels.mp4
ffmpeg -f lavfi -i "$C:size=720x576:rate=1:duration=2,setsar=64/45" $V color_720x576_widepixels.mp4
ffmpeg -display_rotation 90 -i color_720x480_widepixels.mp4 -c copy color_720x480_widepixels_rotated90.mp4
# The same shapes in Matroska and WebM, whose sizes are read from their
# headers by hand (videoprobe, tst_open_size): a display size (-aspect),
# ProjectionPoseRoll (-display_rotation), pixels as wide or tall.
M="-c:v libx264 -preset veryslow -crf 40 -pix_fmt yuv420p -an"
ffmpeg -f lavfi -i "$C:size=640x360:rate=1:duration=2" $M color_640x360.mkv
ffmpeg -f lavfi -i "$C:size=640x360:rate=1:duration=2" $M -aspect 4:3 color_640x360_aspect43.mkv
ffmpeg -f lavfi -i "$C:size=640x360:rate=1:duration=2" $M -aspect 2.35 color_640x360_aspect235.mkv
ffmpeg -display_rotation 90 -i color_640x360.mkv -c copy color_640x360_rotated90.mkv
ffmpeg -i color_720x480_tallpixels.mp4 -c copy color_720x480_tallpixels.mkv
ffmpeg -i color_720x480_widepixels.mp4 -c copy color_720x480_widepixels.mkv
ffmpeg -display_rotation 270 -i color_720x480_widepixels.mp4 -c copy color_720x480_widepixels_rotated270.mkv
ffmpeg -f lavfi -i "$C:size=640x360:rate=1:duration=2" -c:v libvpx-vp9 -crf 50 -b:v 0 -an color_640x360.webm
# 4:3 PAL DVD (16:15 pixels, shown 768x576) and HDV camcorder video (1440x1080
# with 4:3 pixels, shown 1920x1080)
ffmpeg -f lavfi -i "$C:size=720x576:rate=1:duration=2,setsar=16/15" $V color_720x576_43pixels.mp4
ffmpeg -f lavfi -i "$C:size=1440x1080:rate=1:duration=2,setsar=4/3" $V color_1440x1080_anamorphic.mp4
# A phone's full HD video, stored 1920x1080 with a note to turn it either
# way (back and front camera); and a 4:3 picture whose MP4 says it is 16:9
# in its pasp box alone (the H.264 stream says nothing of its pixels)
ffmpeg -f lavfi -i "$C:size=1920x1080:rate=1:duration=2" $V phone1080.mp4
ffmpeg -display_rotation 90 -i phone1080.mp4 -c copy color_1920x1080_rotated90.mp4
ffmpeg -display_rotation 270 -i phone1080.mp4 -c copy color_1920x1080_rotated270.mp4
ffmpeg -f lavfi -i "$C:size=640x480:rate=1:duration=2" $V plain43.mp4
ffmpeg -i plain43.mp4 -c copy -aspect 16:9 color_640x480_flagged169.mp4
# The letterboxed film (bars_letterbox.mp4, below) turned by a note, and
# with pixels not square (in the H.264 stream and the MP4's pasp box, as a
# camera writes them), for Fit's trim of the bars
ffmpeg -display_rotation 90 -i bars_letterbox.mp4 -c copy bars_letterbox_rotated90.mp4
ffmpeg -display_rotation 270 -i bars_letterbox.mp4 -c copy bars_letterbox_rotated270.mp4
ffmpeg -i bars_letterbox.mp4 -c copy -bsf:v h264_metadata=sample_aspect_ratio=4/3 wide.mp4
ffmpeg -i wide.mp4 -c copy bars_letterbox_widepixels.mp4
ffmpeg -i bars_letterbox.mp4 -c copy -bsf:v h264_metadata=sample_aspect_ratio=3/4 tall.mp4
ffmpeg -i tall.mp4 -c copy bars_letterbox_tallpixels.mp4

# The picture changes size part-way: one H.264 stream in MPEG-TS, 2 s at
# 640x360, then 20 s at 480x360 (long, so a test sees the second size).
T="-c:v libx264 -preset veryslow -crf 45 -g 10 -pix_fmt yuv420p -an -f mpegts"
ffmpeg -f lavfi -i "$C:size=640x360:rate=5:duration=2" $T a.ts
ffmpeg -f lavfi -i "$C:size=480x360:rate=2:duration=20" $T b.ts
cat a.ts b.ts > color_640x360_then_480x360.ts

# A "show only this part" crop in the container (src/player/ContainerCrop.h;
# needs GPAC's MP4Box and MKVToolNix's mkvmerge). Each stores 640x480: a
# picture between a black bar above and below, which the crop cuts off.
# Four colours (red, green / blue, yellow by quarters), 60-line bars:
Q="color=c=black:size=640x480:rate=25:duration=2,format=yuv420p"
Q="$Q,drawbox=x=0:y=60:w=320:h=180:c=0xbf0000:t=fill,drawbox=x=320:y=60:w=320:h=180:c=0x00bf00:t=fill"
Q="$Q,drawbox=x=0:y=240:w=320:h=180:c=0x0000bf:t=fill,drawbox=x=320:y=240:w=320:h=180:c=0xbfbf00:t=fill"
ffmpeg -f lavfi -i "$Q" -c:v libx264 -preset veryfast -crf 18 -g 25 -pix_fmt yuv420p -an four.mp4
ffmpeg -i four.mp4 -c copy four.mkv
MP4Box -add "four.mp4#video:clap=640,1,360,1,0,1,0,1" -new crop_mp4_clap.mp4
mkvmerge -o crop_mkv_pixelcrop.mkv --cropping 0:0,60,0,60 four.mkv
# Solid colour, 64-line bars: on the codec's 16-line blocks, with its
# deblocking off, so the picture's edge rows are its colour, exactly.
S="color=c=0x2f8fd8:size=640x352:rate=5:duration=2,pad=640:480:0:64:black"
ffmpeg -f lavfi -i "$S" -c:v libx264 -preset veryslow -crf 30 -g 10 -x264-params no-deblock=1 \
       -pix_fmt yuv420p -an boxed.mp4
ffmpeg -i boxed.mp4 -c copy boxed.mkv
MP4Box -add "boxed.mp4#video:clap=640,1,352,1,0,1,0,1" -new color_640x480_clap352.mp4
mkvmerge -o color_640x480_pixelcrop352.mkv --cropping 0:0,64,0,64 boxed.mkv
ffmpeg -display_rotation 90 -i boxed.mp4 -c copy rotboxed.mp4   # (FFmpeg drops a clean aperture box)
MP4Box -add "rotboxed.mp4#video:clap=640,1,352,1,0,1,0,1" -new color_640x480_clap352_rotated90.mp4
# Off the centre: a clean aperture of 160x120 whose centre is 40 right and
# 30 down from the frame's, and a crop of 10 left, 20 top, 30 right, 40 bottom.
ffmpeg -f lavfi -i "testsrc2=size=320x240:rate=5:duration=1" \
       -c:v libx264 -preset veryslow -crf 45 -pix_fmt yuv420p -an small.mp4
ffmpeg -i small.mp4 -c copy small.mkv
MP4Box -add "small.mp4#video:clap=160,1,120,1,40,1,30,1" -new clap_offcentre_320x240.mp4
mkvmerge -o pixelcrop_uneven_320x240.mkv --cropping 0:10,20,30,40 small.mkv

# VR videos (docs/vr.md): a known scene drawn in each layout, two said VR
# by their containers, two by their names, and a 16:9 clip whose name has
# "180" in it that isn't VR (Python 3 with numpy and Pillow, and ffmpeg).
python3 make_vr_clips.py

# Audio only, and the same with cover art (one solid-colour picture each).
S="sine=frequency=660:sample_rate=44100:duration=2"
ffmpeg -f lavfi -i "$S" -c:a libmp3lame -b:a 32k -ac 1 tone.mp3
ffmpeg -f lavfi -i "$S" -c:a flac -ac 1 -sample_fmt s16 tone.flac
ffmpeg -f lavfi -i "$S" -c:a aac -b:a 24k -ac 1 -movflags +faststart tone.m4a
# Raw G.722 with no header, as phone systems save calls, its first 0.5 s
# silent (tst_playlist: a real one under .722, the name a split archive's
# 722nd part has too)
ffmpeg -f lavfi -i "$S,adelay=500" -ar 16000 -ac 1 -c:a g722 -f g722 tone_quiet_start.722
# Raw AAC, 8 s, silent after 3 s: its length, guessed from its start's
# bitrate, is 3.6 s (tst_player)
ffmpeg -f lavfi -i "sine=frequency=440:sample_rate=16000:duration=8" -af "volume='if(lt(t,3),1,0)':eval=frame" \
       -c:a aac -b:a 16k -ac 1 tone_quiet_end.aac
# D-Cinema sound (.daud, the .302 reader's other name: blocks of 24-bit 96 kHz
# 5.1, each after its size and 80 10), its first 10 ms silent (zero bytes),
# 25 ms in all (tst_playlist: a real one, where random bytes are left out)
ffmpeg -f lavfi -i "sine=frequency=660:sample_rate=96000:duration=0.015,adelay=10:all=1" -ac 6 -c:a pcm_s24daud -f daud tone_quiet_start.daud
ffmpeg -f lavfi -i "$C:size=300x300" -frames:v 1 cover_sq.png
ffmpeg -f lavfi -i "$C:size=320x240" -frames:v 1 -q:v 2 cover_43.jpg
ffmpeg -f lavfi -i "$C:size=500x500" -frames:v 1 -q:v 2 cover_big.jpg
ffmpeg -i tone.mp3 -i cover_sq.png -map 0 -map 1 -c copy -id3v2_version 3 \
       -disposition:v attached_pic tone_cover.mp3
ffmpeg -i tone.m4a -i cover_43.jpg -map 0 -map 1 -c copy -disposition:v attached_pic tone_cover.m4a
ffmpeg -i tone.flac -i cover_big.jpg -map 0 -map 1 -c copy -disposition:v attached_pic tone_cover.flac
# FLAC in Ogg, 8 s, 8 kHz mono, a different tone each second (400 Hz,
# then 200 Hz higher each second: stepTone()), in FFmpeg's 1 s pages
# (FFmpeg 6.1; tst_player oggFlacSkipLandsWhereTheClockSays)
ffmpeg -f lavfi -i "aevalsrc='0.1*sin(2*PI*(400+200*floor(t))*t)':s=8000:d=8" \
       -ac 1 -c:a flac -compression_level 12 -f ogg steps_8s.oga
# Speex in Ogg, 24 s, 8 kHz, speexenc 1.2.1 (Ubuntu 24.04) at its lowest
# bitrate with two frames to a packet: 10.2 s pages (tst_player
# oggSpeexSkipLandsWhereTheClockSays)
ffmpeg -f lavfi -i "aevalsrc='0.3*sin(2*PI*(400+200*mod(floor(t),8))*t)':s=8000:d=24" -c:a pcm_s16le steps_24s.wav
speexenc -n --quality 0 --nframes 2 steps_24s.wav steps_24s.spx
# The same tones for 32 s, with five frames to a packet: 15.2 s pages,
# the longest speexenc writes (they end at about 4 KB)
ffmpeg -f lavfi -i "aevalsrc='0.3*sin(2*PI*(400+200*mod(floor(t),8))*t)':s=8000:d=32" -c:a pcm_s16le steps_32s.wav
speexenc -n --quality 0 --nframes 5 steps_32s.wav steps_32s.spx

# Raw MPEG-2 video, 1 s (tst_player and tst_seek join 30 copies into a
# 30 s film), and raw MPEG-4 Part 2, 10 s: both say no length, and mpv's is
# how far it has read (MediaLength.h, countMpegVideo(), rawWithNoLength())
ffmpeg -f lavfi -i "testsrc2=size=160x90:rate=25:duration=1" \
       -c:v mpeg2video -q:v 20 -g 25 -f mpeg2video mpeg2_160x90_1s.m2v
ffmpeg -f lavfi -i "testsrc2=size=160x90:rate=10:duration=10" \
       -c:v mpeg4 -q:v 31 -g 10 -f m4v mpeg4_160x90_10s.m4v
# Raw H.261 and H.263+ video, and AV1 as OBUs (with no timing info, and
# with 29.97 a second stated), 3 s each: they say no length either, and
# are counted (MediaLength.h, countRawVideo()). FFmpeg 6.1.
ffmpeg -f lavfi -i "testsrc2=size=176x144:rate=30000/1001:duration=3" \
       -c:v h261 -q:v 31 -f h261 h261_176x144_3s.h261
ffmpeg -f lavfi -i "testsrc2=size=128x96:rate=15:duration=3" \
       -c:v h263p -q:v 31 -f h263 h263p_128x96_15fps_3s.h263
# The same H.263+ of a still grey picture: a quarter of the bytes a second
ffmpeg -f lavfi -i "color=c=gray:size=128x96:rate=15:duration=3" \
       -c:v h263p -q:v 31 -f h263 h263p_128x96_15fps_3s_still.h263
ffmpeg -f lavfi -i "testsrc2=size=64x36:rate=25:duration=3" \
       -c:v libaom-av1 -cpu-used 8 -crf 63 -f obu av1_64x36_3s.obu
ffmpeg -f lavfi -i "testsrc2=size=64x36:rate=30000/1001:duration=3" \
       -c:v libaom-av1 -cpu-used 8 -crf 63 \
       -bsf:v av1_metadata=tick_rate=30000/1001:num_ticks_per_picture=1 -f obu av1_64x36_2997_3s.obu
# Raw Dolby TrueHD and MLP, 1 s of silence each (tst_player joins copies
# into a 10 or 30 s song): they say no length either, and their access units
# are counted (countTrueHd()); and TrueHD at 44.1 kHz (1,103 units of 40
# samples: its last filled out)
ffmpeg -f lavfi -i "anullsrc=r=48000:cl=mono:d=1" -c:a truehd -strict -2 -f truehd silence_1s.thd
ffmpeg -f lavfi -i "anullsrc=r=48000:cl=mono:d=1" -c:a mlp -strict -2 -f mlp silence_1s.mlp
ffmpeg -f lavfi -i "anullsrc=r=44100:cl=mono:d=1" -c:a truehd -strict -2 -f truehd silence_1s_44k.thd
# Raw aptX and aptX HD, SBC (44.1 kHz stereo, 48 kHz mono) and mSBC, 1 s
# of silence each (tst_player joins copies into a 30 s capture): they say
# no length either; aptX is timed by its size, SBC's frames are counted
# (countBluetoothSound())
ffmpeg -f lavfi -i "anullsrc=r=48000:cl=stereo:d=1" -c:a aptx -f aptx silence_1s.aptx
ffmpeg -f lavfi -i "anullsrc=r=48000:cl=stereo:d=1" -c:a aptx_hd -f aptx_hd silence_1s.aptxhd
ffmpeg -f lavfi -i "anullsrc=r=44100:cl=stereo:d=1" -c:a sbc -b:a 328k -f sbc silence_1s_44k.sbc
ffmpeg -f lavfi -i "anullsrc=r=48000:cl=mono:d=1" -c:a sbc -b:a 128k -f sbc silence_1s_mono.sbc
ffmpeg -f lavfi -i "anullsrc=r=16000:cl=mono:d=1" -c:a sbc -msbc 1 -f sbc silence_1s.msbc
# SBC in joint stereo and in dual channel, 44.1 kHz, 1 s of silence each:
# FFmpeg's encoder writes only stereo and mono, so BlueZ's sbcenc
# (Ubuntu's sbc-tools 2.0) makes them from a .au file
ffmpeg -f lavfi -i "anullsrc=r=44100:cl=stereo:d=1" -c:a pcm_s16be -f au silence_44k.au
sbcenc -s 8 -B 16 -j -b 53 silence_44k.au > silence_1s_joint.sbc
sbcenc -s 8 -B 16 -d -b 32 silence_44k.au > silence_1s_dual.sbc
# Files FFmpeg can't seek in (MediaLength.h, seekingFor()): a raw H.264
# stream with no length, 10 s; a Flash .swf whose length grows as it plays,
# 10 s. Then RealMedia with RealAudio 14.4 sound alone, 6 s: FFmpeg can't
# seek in it as it is (its clock stands still), but the app reads it with
# its sound's times put right (Ra144TimeFix.h), and it seeks
ffmpeg -f lavfi -i "testsrc2=size=160x90:rate=10:duration=10" \
       -c:v libx264 -preset veryslow -crf 45 -g 10 -pix_fmt yuv420p -an -f h264 raw_160x90.h264
ffmpeg -f lavfi -i "testsrc2=size=160x96:rate=10:duration=10" \
       -f lavfi -i "sine=frequency=440:sample_rate=11025:duration=10" \
       -c:v flv -q:v 31 -c:a libmp3lame -b:a 8k -ac 1 -f swf -shortest flash_160x96.swf
ffmpeg -f lavfi -i "sine=frequency=440:sample_rate=8000:duration=6" -ac 1 -c:a real_144 tone_ra144.ra
# The same written to a pipe, as a stream recorder writes it: its header
# states an hour
ffmpeg -f lavfi -i "sine=frequency=440:sample_rate=8000:duration=6" -ac 1 -c:a real_144 -f rm - > tone_ra144_piped.ra
# Olympus dictation (.dss) as recorders write it, the last 512-byte block
# filled with zeros past the last frame (DssEnd.h): in SP mode, 126 frames
# of a voice-like buzz (3.02 s, about 7 KB), and in LP mode (G.723.1),
# 3 s of a 440 Hz tone (about 4 KB). The same as the format check's
# off_dss_sp.dss and off_dss.dss (tests/formats/offered_clips.py), from the
# repository's top folder
python3 tests/formats/generate_clips.py --offered --only off_dss_sp,off_dss /tmp/dss
cp /tmp/dss/off_dss_sp.dss tests/data/dictation_sp.dss
cp /tmp/dss/off_dss.dss tests/data/dictation_lp.dss
# Olympus dictation in SP mode paused after its 61st frame, as a recorder
# writes it (the frames after the pause start afresh at the next block),
# and the same 126 frames recorded without the pause (DssEnd.h,
# make_dss_paused.py): 3.02 s each, about 7 KB
python3 tests/data/make_dss_paused.py tests/data
# A Vivo film (.viv: VivoActive's web films), which FFmpeg can't write:
# H.263 128x96 at 15 fps and G.723.1 sound, 8 s, put together by
# tests/formats/offered_clips.py's wrap_vivo(), its frame rate stated in
# time units too (FFmpeg 6.1 misreads "FPS"), about 37 KB
ffmpeg -f lavfi -i "testsrc2=size=128x96:rate=15:duration=8" -c:v h263 -q:v 31 -an -f h263 /tmp/film.h263
ffmpeg -f lavfi -i "sine=frequency=440:sample_rate=8000:duration=8.05" -ac 1 -c:a g723_1 -b:a 6300 \
       -f g723_1 film_vivo_8s.viv
python3 -c "import runpy, sys; runpy.run_path('../formats/offered_clips.py')['wrap_vivo'](sys.argv[1], \
        sys.argv[2], w=128, h=96, time_units=True)" film_vivo_8s.viv /tmp/film.h263
# A Dahua security camera's export (.dav), which FFmpeg can't write: H.264
# with a key frame each second and an A-law tone (make_camera_dav.py), 2 s
python3 -I make_camera_dav.py camera_2s.dav
# Nullsoft video (.nsv), which FFmpeg can't write: VP8 and an MP3 tone,
# packed as the format check's off_nsv is (make_nullsoft_nsv.py), 6 s
python3 -I make_nullsoft_nsv.py nullsoft_6s.nsv
# RealAudio 1.0 (".ra" 0xfd), which FFmpeg can't write: the frames of
# tone_ra144.ra with the old header (make_tone_ra1.py), 6 s
python3 make_tone_ra1.py tone_ra144.ra tone_ra144_v1.ra
# A bare RealAudio 2 file (".ra" 0xfd, header version 4) with 28.8 sound,
# which FFmpeg can decode but not write: 5.76 s of hiss, its frames made by
# the script (make_noise_ra288.py), about 11 KB
python3 make_noise_ra288.py noise_ra288_v4.ra
# RealAudio 14.4 sound alone, a tone each second (400 Hz + 200 Hz a
# second), 8 s, written to a pipe: its header states an hour, and FFmpeg
# stamps all its sound 0:00 (Ra144TimeFix.h)
ffmpeg -f lavfi -i "aevalsrc='0.4*sin(2*PI*(400+200*floor(t))*t)':s=8000:d=8" \
       -c:a real_144 -ac 1 -f rm - > tone_steps_ra144_piped.rm
# RealVideo with RealAudio 14.4 sound, a tone each second (400 Hz + 200 Hz
# a second, as tst_player's stepTone()), 8 s, written to a pipe: its header
# states an hour, and FFmpeg stamps all its sound 0:00 (Ra144TimeFix.h)
ffmpeg -f lavfi -i "testsrc2=size=160x96:rate=10:duration=8" \
       -f lavfi -i "aevalsrc='0.4*sin(2*PI*(400+200*floor(t))*t)':s=8000:d=8" \
       -c:v rv10 -b:v 20k -g 10 -c:a real_144 -ac 1 -shortest -f rm - > rv10_ra144_piped.rm
# The same picture with AC-3 sound, 32 kHz: FFmpeg writes it with no index
# (RealMediaIndex.h), and its own search for a place in it can run off the
# end (skips to 4.5, 5.5 and 6.5 s, FFmpeg 6.1)
ffmpeg -f lavfi -i "testsrc2=size=160x96:rate=10:duration=8" \
       -f lavfi -i "aevalsrc='0.4*sin(2*PI*(400+200*floor(t))*t)':s=8000:d=8" \
       -c:v rv10 -b:v 20k -g 10 -c:a ac3 -b:a 32k -ac 1 -shortest -f rm - > rv10_ac3_piped.rm

# One JPEG picture each, as raw Motion JPEG (tst_player repeats it into a
# 1 s .mjpeg): 2.6 KB, which FFmpeg takes for a JPEG picture, and 0.5 KB,
# in which FFmpeg finds no format
ffmpeg -f lavfi -i "testsrc2=size=160x90:rate=25:duration=1" -frames:v 1 \
       -c:v mjpeg -q:v 10 -pix_fmt yuvj420p -f mjpeg jpeg_160x90.mjpeg
ffmpeg -f lavfi -i "testsrc2=size=64x36:rate=25:duration=1" -frames:v 1 \
       -c:v mjpeg -q:v 31 -pix_fmt yuvj420p -f mjpeg jpeg_64x36.mjpeg

# Flash Video, Sorenson Spark (FLV1), 0.5 s, no sound: 6 KB (tst_mixed_folder
# copies it under JavaFX's name, .fxm, with each FLV header version)
ffmpeg -f lavfi -i "testsrc2=size=160x90:rate=10:duration=0.5" \
       -c:v flv -q:v 10 -an -f flv flv_160x90.flv

# Raw Dirac / VC-2, 30 pictures at 30 a second (1 s), no container: FFmpeg
# stamps its pictures with wrong times, so the app plays it at its header's
# rate (tst_player)
ffmpeg -f lavfi -i "testsrc2=size=64x36:rate=30:duration=1" \
       -c:v vc2 -b:v 100k -f dirac dirac_64x36_30fps.drc

# Musepack SV8, 12 s, mono 44.1 kHz, a tone of 400 Hz rising 200 Hz each
# second (tst_player's stepTone()), so the pitch says where in the file the
# sound is: FFmpeg's own seek in SV8 lands 0.8 to 1.7 s late
# (LocalStreams.h, isMusepackFileName()). mpcenc is Ubuntu's
# musepack-tools (1.30.1); its packets are 1.67 s long. About 38 KB
ffmpeg -f lavfi -i "aevalsrc=0.4*sin(2*PI*(400*t+200*floor(t)*t-100*floor(t)*floor(t)-100*floor(t))):s=44100:d=12" \
       -c:a pcm_s16le steps.wav
mpcenc --telephone steps.wav steps_12s.mpc
```

| File | Content |
|---|---|
| clip_160x90.mp4 | H.264 160x90 + AAC mono, 2 s, a keyframe every 0.2 s |
| clip_30s.mp4 | H.264 160x90, no audio, 30 s, a keyframe every 1 s |
| clip_30s_sound.mkv, clip_30s_sound.mp4 | H.264 160x90 10 fps + AAC mono, 30 s, a keyframe every 2 s (about 135 KB each) |
| clip_30s_sound_cues_first.mkv | clip_30s_sound.mkv with its index (Cues) first: cut, mpv's reader says nothing of the cut |
| clip_30s_sound_apart.mp4 | clip_30s_sound.mp4 with its video stored whole before its sound (`make_mp4_apart.py`) |
| clip_30s_sound_late.mp4 | clip_30s_sound.mp4 with its video 5 s late, after an empty edit: 35 s |
| clip_30s_sound_remuxed.mp4 | clip_30s_sound.mkv copied into MP4 by FFmpeg: its video's edit list is an empty edit (46 ms), then the track; 30.046 s |
| flv_160x90.flv | Flash Video, Sorenson Spark (FLV1) 160x90, 10 fps, 0.5 s, no sound, header version 1 (tst_mixed_folder) |
| clip_211f_30fps.mp4 | H.264 160x90, no audio, 211 frames at 30 fps (7.0333 s), a keyframe every 1 s |
| seek_longgop.mp4 | H.264 640x360, no audio, 120 s, 10 fps, a keyframe every 20 s (about 540 KB) |
| seek_gop10s.ts | MPEG-TS, H.264 160x90, no audio, 25 s, a keyframe every 10 s (about 160 KB) |
| slides_1fps.ts | MPEG-TS, H.264 64x36, one picture a second with B-frames, no audio, 20 s, a keyframe every 10 s (17 KB) |
| ps_gop2s.mpg | MPEG-PS, MPEG-2 64x48 25 fps with B-frames, no audio, 4 s, a keyframe every 2 s (20 KB) |
| ts_sound_past_picture.ts | MPEG-TS whose sound runs on past its picture: H.264 160x90 25 fps with B-frames, a keyframe every 5 s, 10 s; MP2 mono, 13 s (120 KB) |
| seek_hevc_opengop2s.ts | MPEG-TS, HEVC 160x90 (x265, open GOPs), no audio, 12 s, a random-access picture (CRA) every 2 s (about 185 KB) |
| tv_recording_12s.ts | MPEG-TS as a TV recording: H.264 160x90 25 fps with B-frames, a keyframe every 1 s, MP2 mono, 12 s (188 KB) |
| tv_mpeg2_8s.ts | MPEG-TS as a DVB broadcast: MPEG-2 160x90 25 fps, a GOP of 12 with B-frames, MP2 mono, 8 s (162 KB) |
| screen_recording_gop10s.ts | MPEG-TS as a screen recording: H.264 160x90 5 fps with B-frames, a keyframe every 10 s, MP2 mono, 40 s (176 KB) |
| ts_gop5s_no_sound.ts | MPEG-TS with no sound: H.264 160x90 25 fps with B-frames, a keyframe every 5 s, a flat grey that brightens with time, 15 s (78 KB) |
| flv_gop10s.flv | FLV, H.264 64x36 25 fps with B-frames, no sound, a keyframe every 10 s, 12 s, no index (14 KB) |
| ps_gop10s.mpg | MPEG-PS, MPEG-2 64x48 25 fps, no sound, a keyframe every 10 s, 12 s (41 KB) |
| vbr_noxing.mp3 | VBR MP3 mono, 12 s, no Xing/VBRI length header (FFmpeg guesses 23 s) |
| noindex.avi | AVI written to a pipe: MPEG-4 160x90 + MP3 mono, 12 s, no index, header claims 2^30 frames (about 180 KB) |
| tone.opus | Opus audio only, 2 s |
| clip_4s.avi | AVI with its header filled in and an index: MPEG-4 160x90 + MP3 mono, 4 s (about 74 KB) |
| song_6s_320k.mp3 | MP3 mono at 320 kbit/s with an Info header (frames and bytes), 6 s (about 240 KB) |
| clip_6s.avi | AVI with its header filled in and an index: MPEG-4 160x90 + MP3 mono at 192 kbit/s, 6 s (about 230 KB) |
| song_24s_96k.mp3 | MP3 mono at 96 kbit/s with an Info header (frames and bytes), 24 s (about 290 KB) |
| clip_24s.avi | AVI with its header filled in and an index: MPEG-4 160x90 at 10 fps + MP3 mono at 96 kbit/s, 24 s (about 440 KB) |
| chained.opus | chained Ogg: two Opus mono streams of 1.5 s, one after the other (3 s, about 7 KB) |
| xwma_loud_start.xwma | xWMA as Microsoft's encoder writes it (WMA 2, 44.1 kHz stereo at 48 kbit/s, 2230-byte packets, frames running on from one packet into the next), 1.07 s: a 440 Hz tone in each channel, peaking at 12000 (left) and 6000 (right) in the first frame (2048 samples) and 6 dB below after it, so that a sound that starts late can't pass for its start (tst_player). Written by the format check's own generator: `cd tests/formats && python3 -c 'import offered_clips as o; open("../data/xwma_loud_start.xwma", "wb").write(o.xwma_file(1.0, loud_start=True))'`. About 7 KB |
| dictation_sp_paused.dss, dictation_sp_unbroken.dss | Olympus dictation in SP mode, the same 126 frames of a buzz whose pitch wanders (3.02 s, peaks at -15.5 dB): recorded with a pause after frame 61, the frames after it starting afresh at the next block, and without the pause. FFmpeg 8.0 and older read the paused one out of step after the pause, as noise |
| dictation_sp.dss, dictation_lp.dss | Olympus dictation in SP mode (126 frames, 3.02 s, peaks at -12.7 dB) and LP mode (100 frames, 3 s, -16.7 dB), each last block filled with zeros past its last frame, as recorders write it: FFmpeg 8.0 and older play the zeros as more sound (in SP a burst at full scale) |
| rotated_90.mp4 | H.264 160x90 with 90° display rotation, 1 s |
| prores_1s.mov | Apple ProRes 422 Proxy 160x90 + PCM mono, 1 s (about 100 KB) |
| h264_640x360.mp4 | H.264 High 640x360, no audio, 1 s (about 17 KB) |
| not_media.txt | plain text, must fail to play |
| color_3840x2160.mp4 | H.264 4K 16:9, one blue colour, 2 s |
| color_1920x804.mp4 | the same at 2.39:1 (film) |
| color_720x1280.mp4 | the same, portrait 9:16 (phone) |
| color_40x3200.mp4 | the same, a 1:80 strip (Fit's minimum size) |
| color_720x480_tallpixels.mp4 | the same, 720x480 with 8:9 pixels, shown 720x540 |
| color_160x90.mp4 | the same, tiny 16:9 (Fit enlarges it) |
| color_160x90_rotated90.mp4 | the same, with 90° display rotation, so 90x160 |
| color_1280x720_rotated270.mp4 | phone video: stored 1280x720, 270° display rotation, shown 720x1280 |
| color_160x90_rotated180.mp4 | 160x90 upside down (same shape) |
| color_720x480_widepixels.mp4 | 16:9 DVD: 720x480 with 32:27 pixels, shown 853x480 |
| color_720x576_widepixels.mp4 | 16:9 PAL DVD: 720x576 with 64:45 pixels, shown 1024x576 |
| color_720x480_widepixels_rotated90.mp4 | wide pixels and turned 90°, shown 480x853 |
| color_640x360.mkv | 640x360 in Matroska, no display size (tst_open_size) |
| color_640x360_aspect43.mkv | stored 640x360 with a 4:3 display size: shown 640x480 |
| color_640x360_aspect235.mkv | stored 640x360 with a 2.35:1 display size: shown 846x360 |
| color_640x360_rotated90.mkv | turned 90° (ProjectionPoseRoll): shown 360x640 |
| color_720x480_tallpixels.mkv | 8:9 pixels, as a display size: shown 720x540 |
| color_720x480_widepixels.mkv | 32:27 pixels, as a display size: shown 853x480 |
| color_720x480_widepixels_rotated270.mkv | wide pixels and turned 270°: shown 568x720 (mpv turns, then widens) |
| color_640x360.webm | 640x360 as VP9 in WebM |
| color_720x576_43pixels.mp4 | 4:3 PAL DVD: 720x576 with 16:15 pixels, shown 768x576 |
| color_1440x1080_anamorphic.mp4 | HDV camcorder: 1440x1080 with 4:3 pixels, shown 1920x1080 |
| color_1920x1080_rotated90.mp4, color_1920x1080_rotated270.mp4 | a phone's full HD video: stored 1920x1080, turned 90° or 270° by its display matrix, shown 1080x1920 |
| color_640x480_flagged169.mp4 | a 4:3 picture whose MP4 pasp box alone says 16:9 (4:3 pixels): shown 853x480 |
| color_640x360_then_480x360.ts | MPEG-TS whose picture changes from 640x360 to 480x360 after 2 s |
| crop_mp4_clap.mp4 | MP4 storing 640x480, four colours between 60-line black bars, with a clean aperture box: shows 640x360 (tst_container_crop, tst_player, tst_window_size) |
| crop_mkv_pixelcrop.mkv | the same in Matroska, with PixelCrop 60 top and bottom |
| color_640x480_clap352.mp4, color_640x480_pixelcrop352.mkv | the same two crops of a solid colour between 64-line bars, shown 640x352: the edge rows must be the picture's colour, not darker (tst_window_size) |
| vrmeta_hemi_sbs.mp4 | VR180, the eyes side by side (1024x512), said by Google's spherical video boxes in the MP4: a wall of squares straight ahead, a disc on it red for the left eye and blue for the right; shown flat 388x218 (tst_vr_view, tst_player, tst_window_size, tst_open_size on a Mac) |
| vrmeta_sphere_tb.mkv | 360, the eyes one above the other (1024x1024), said by Matroska's Projection and StereoMode; shown flat 388x218 (tst_vr_view, tst_player, tst_open_size) |
| vrname_lens_MKX200.mp4 | two 200-degree fisheye pictures side by side (1024x512), VR by the tag in its name alone; shown flat 350x196 |
| vrname_walk_360.mp4 | 360, one picture (1024x512). At this size the "360" that ends its name could be any film's, so it plays as stored; copied under a name that says VR ("walk_VR_360") it is shown flat 388x218 |
| vrname_walk_360.ts, vrname_walk_360.avi | the same in MPEG-TS and AVI, whose headers the player doesn't read: there a name that says VR counts once mpv has opened the file (tst_player) |
| notvr_match_180.mp4 | an ordinary 640x360 picture whose name ends in "180": not VR, as its shape doesn't fit (tst_vr_view, tst_player) |
| color_640x480_clap352_rotated90.mp4 | the clean aperture clip turned 90°: cut, then shown 352x640 (tst_player) |
| clap_offcentre_320x240.mp4 | MP4 320x240 whose clean aperture is 160x120 at 120,90: off the centre (tst_container_crop, tst_player) |
| pixelcrop_uneven_320x240.mkv | Matroska 320x240 with PixelCrop left 10, top 20, right 30, bottom 40: shows 280x180 |
| tone.mp3, tone.flac, tone.m4a | audio only, 2 s |
| tone_quiet_start.722 | raw G.722 (no header), 16 kHz mono: 0.5 s of silence, then 2 s of the tone. A real one under the name a split archive's 722nd part has too (tst_playlist) |
| tone_quiet_end.aac | raw AAC (ADTS), 16 kHz mono, 8 s: the tone, silent after 3 s (7.5 KB). FFmpeg guesses 3.6 s from its start's bitrate (tst_player rawAacShowsItsLengthOnceLeftAlone) |
| tone_quiet_start.daud | D-Cinema sound, 24-bit 96 kHz 5.1 in FFmpeg's three blocks: 10 ms of silence, then 15 ms of the tone (tst_playlist: random bytes under .daud are left out of folders, this is kept) |
| tone_cover.mp3 | MP3 with a 300x300 PNG cover |
| tone_cover.m4a | AAC in MP4 with a 320x240 JPEG cover |
| tone_cover.flac | FLAC with a 500x500 JPEG cover |
| steps_8s.oga | FLAC in Ogg, 8 kHz mono, 8 s, a different tone each second, in 1 s pages (66 KB): skipped into after mpv has read it all, each second's tone is where the clock says (tst_player oggFlacSkipLandsWhereTheClockSays) |
| steps_24s.spx | Speex in Ogg, 8 kHz, 24 s, speexenc's lowest bitrate with two frames to a packet: 10.2 s pages (7 KB). Skipped into after mpv has read it all, the sound runs from the target to the end and no further (tst_player oggSpeexSkipLandsWhereTheClockSays) |
| steps_32s.spx | Speex in Ogg as steps_24s.spx, 32 s, with five frames to a packet: 15.2 s pages, the longest speexenc writes (9 KB). With an 11 s head start a skip to 28 s landed at 26.2 s, clock and all (tst_player oggSpeexSkipLandsWhereTheClockSays) |
| tune.mid | MIDI music, 1 bar of piano, bass and drums (2 s of notes; the app plays 3 s with its release tail). Written by `python3 make_tune_mid.py tune.mid` |
| tune.mod | Tracker music (ProTracker module): four notes of a sine instrument, 1.92 s. Plays through libopenmpt, so it proves the Mac's self-built libmpv has it. Written by `python3 make_tune_mod.py tune.mod` |
| dv_1frame.dif | Raw DV, as a camcorder's tape is captured: one NTSC frame (720x480, 120,000 bytes), a flat colour. tst_playlist: a real DV clip under the .dif name that DIF spreadsheets share. `ffmpeg -f lavfi -i "color=c=0x3060a0:size=720x480:rate=30000/1001" -frames:v 1 -c:v dvvideo -pix_fmt yuv411p -an -f dv dv_1frame.dif` |
| avchd_160x90.mts | An AVCHD camcorder's clip as it is saved: MPEG-TS in 192-byte packets (a 4-byte time before each 0x47 sync byte), H.264 160x90 and AC-3 stereo, 1 s (24 KB). tst_playlist: a real clip under the .mts name that TypeScript's module sources share. `ffmpeg -f lavfi -i "testsrc2=size=160x90:rate=25:duration=1" -f lavfi -i "sine=frequency=440:sample_rate=48000:duration=1" -c:v libx264 -preset veryslow -crf 45 -g 25 -pix_fmt yuv420p -c:a ac3 -b:a 64k -ac 2 -shortest -mpegts_m2ts_mode 1 -f mpegts -fflags +bitexact avchd_160x90.mts` |
| film_vivo_8s.viv | a Vivo film, H.263 128x96 at 15 fps + G.723.1 sound with no times, 8 s: FFmpeg can't seek in it, and held to its sound it played slow; read through the app's stream that can't seek, with its pictures on their own clock (tst_player vivoFilmPlaysOnThroughASeekAtItsOwnSpeed, vivoFilmPlaysAsSoundAlone) |
| camera_2s.dav | A Dahua security camera's export, H.264 160x90 at 25 fps with a key frame each second + A-law 8 kHz, 2 s: tst_player repeats its packets, the camera's dates moved on, into exports of 30 s and 4 minutes (dahuaExportSkipsLand, dahuaExportBeyondWhatIsReadWholeStaysAsItIs). Written by make_camera_dav.py, about 30 KB |
| nullsoft_6s.nsv | Nullsoft video (Winamp, SHOUTcast TV), VP8 160x90 at 25 fps + MP3 mono, 6 s, with an empty table of contents as a stream recorder leaves it: FFmpeg's own seek lands far off; read straight through, skips land (tst_player nullsoftFilmSkipsLand). Written by make_nullsoft_nsv.py, about 54 KB |
| mpeg2_160x90_1s.m2v | raw MPEG-2 video (no container, no times), 160x90 at 25 pictures a second, 1 s, about 13 KB: joined 30 times over into a 30 s film, it shows 30 s once its pictures are counted, and Right and Left go 5 s each (tst_player rawMpegVideoShowsItsLengthAndSkips, tst_seek rawMpegVideoKeysSkipFiveSeconds); a count stops when the player closes (lengthScanStopsWithThePlayer) |
| mpeg4_160x90_10s.m4v | raw MPEG-4 Part 2 video, 160x90 at 10 pictures a second, 10 s, about 35 KB: it shows 10 s once its pictures are counted, and a skip past what mpv has read goes as far as asked (tst_player rawVideoShowsItsLength, rawMpeg4VideoSkipsPastWhatIsRead); a count stops when the player closes (lengthScanStopsWithThePlayer) |
| h261_176x144_3s.h261, h263p_128x96_15fps_3s.h263, av1_64x36_3s.obu | raw H.261 (QCIF, 29.97 a second, 31 KB), H.263+ (128x96 with a custom clock of 15 a second, 12 KB) and AV1 as OBUs (64x36, 25 a second, no timing info, 2 KB), 3 s each: joined 10 times over, they show their length once their pictures are counted (30.03, 29.97 and 30 s, as FFmpeg times them), play to that end, and Right goes 5 s (tst_player rawVideoShowsItsLength); counts stop when the player closes (lengthScanStopsWithThePlayer); the AV1 one also cut short and joined (av1ObusAreTimed) |
| h263p_128x96_15fps_3s_still.h263 | raw H.263+ as above, of a still grey picture, 3 s, 2.8 KB (a quarter of the moving one's bytes a second): joined after the moving one as a recording's newer part, the estimate of what is written from the file's size falls short of it, and a skip there goes no further back than where playback has been (tst_player rawVideoSkipInACheaperPartNeverGoesBack); joined before the moving one, the newer part costlier, the size says more than is written (rawVideoSkipInACostlierPartStopsAtWhatIsWritten) |
| av1_64x36_2997_3s.obu | AV1 as OBUs, 64x36, 90 frames with 29.97 a second stated in its sequence header's timing info, 2.4 KB: 3.003 s, alone and joined after a film with none (tst_player av1ObusAreTimed) |
| silence_1s.aptx, silence_1s.aptxhd | raw aptX and aptX HD (Bluetooth), 48 kHz stereo silence, 1 s, 48,000 and 72,000 bytes: joined 30 times over, they show 30 s soon after they open, timed by their size, and Right and Left go 5 s (tst_player bluetoothSoundIsTimed, bluetoothSoundShowsItsLength); the aptX one also grows as it plays (rawVideoGrowsWithItsFile) |
| silence_1s_44k.sbc, silence_1s_mono.sbc, silence_1s.msbc | raw SBC (44.1 kHz stereo, 344 frames, 41 KB; 48 kHz mono, 375 frames, 16 KB) and mSBC (16 kHz, 133 frames, 7.6 KB), 1 s of silence each: joined 30 times over, they show their length (29.954, 30 and 29.925 s, as FFmpeg times their frames) soon after they open, and Right and Left go 5 s; also cut short, with junk, a broken CRC, and SBC and mSBC joined (tst_player bluetoothSoundIsTimed, bluetoothSoundShowsItsLength); the 44.1 kHz one also grows as it plays (rawVideoGrowsWithItsFile) |
| silence_1s_joint.sbc, silence_1s_dual.sbc | raw SBC at 44.1 kHz in joint stereo (bitpool 53, 344 frames of 119 bytes, 41 KB) and dual channel (bitpool 32, 344 frames of 140 bytes, 48 KB), 1 s of silence each, made by BlueZ's sbcenc: joined 30 times over, and the two with plain stereo, they are timed as FFmpeg times their frames, so a frame-length rule that forgets either mode's extra bytes fails (tst_player bluetoothSoundIsTimed) |
| silence_1s.thd, silence_1s.mlp | raw Dolby TrueHD and MLP, 48 kHz mono silence, 1 s, about 16 KB each: joined 10 times over into a 10 s song, its length is estimated, and a skip past what mpv has read goes as far as asked (tst_player rawTrueHdSkipsPastWhatIsRead) |
| mpeg4_160x90_10s.m4v | raw MPEG-4 Part 2 video, 160x90 at 10 pictures a second, 10 s, about 35 KB: its length is estimated, and a skip past what mpv has read goes as far as asked (tst_player rawMpeg4VideoSkipsPastWhatIsRead) |
| raw_160x90.h264, flash_160x96.swf, tone_ra144_v1.ra | formats FFmpeg can't seek in: a seek ends playback (tst_window). tone_ra144_v1.ra is RealAudio 1.0, whose clock stands still; it plays to its end through the app's stream that can't seek (tst_player realAudio1PlaysToItsEnd) |
| noise_ra288_v4.ra | RealAudio's old format (".ra" 0xfd, version 4) with 28.8 sound, 5.76 s of hiss: its clock runs and its length shows, but it can't be seeked in; Play after its end plays it again (tst_player, tst_window). Made from nothing by make_noise_ra288.py, so no licence is owed. About 11 KB |
| tone_ra144.ra, tone_ra144_piped.ra | RealAudio 14.4 sound alone in RealMedia, as FFmpeg writes it, 6 s: no length in its header, or (written to a pipe) an hour. Read with its times put right, it seeks and shows 6 s (tst_player) |
| tone_steps_ra144_piped.rm | RealAudio 14.4 sound alone, 8 s, a different tone each second, header states an hour, all sound stamped 0:00 by FFmpeg: skips land, each second's tone in place after them (tst_player, tst_window). About 13 KB |
| rv10_ra144_piped.rm | RealVideo 160x96 + RealAudio 14.4, 8 s, a different tone each second, header states an hour, all sound stamped 0:00 by FFmpeg: seeks and keeps its sound through a skip (tst_player, tst_window). About 66 KB |
| rv10_ac3_piped.rm | RealVideo 160x96 + AC-3, 8 s, header states an hour, no index: skips land among the packets mpv has read, not by FFmpeg's search (tst_player). About 87 KB |
| jpeg_160x90.mjpeg, jpeg_64x36.mjpeg | one JPEG picture each (2.6 KB and 0.5 KB), as raw Motion JPEG: repeated into a 1 s .mjpeg, every picture plays; mixed into 30 s files, the length is counted or estimated, and a seek lands on the right picture (tst_player) |
| dirac_64x36_30fps.drc | raw Dirac (SMPTE VC-2), 30 pictures at 30 a second: plays every picture at that rate, in about 1 s, and makes no seek (tst_player). About 24 KB |
| hdr_sdr_control.mp4 | H.264 320x180, 1 s: a 5x3 grid of flat patches (black, greys, white, colours, skin) with known colours (tst_hdr_colour). Written by `python3 -I make_hdr_clips.py .` |
| hdr_hlg.mov | the same picture as phones film it: 10-bit HEVC, BT.2020, HLG, white at 203 cd/m2, two patches above white (400 and 1000 cd/m2) |
| hdr_pq.mp4 | the same in HDR10: 10-bit HEVC, BT.2020, PQ, with mastering-display (1000 cd/m2) and content-light metadata |
| hdr_pq_untagged.mkv | hdr_pq's picture and HDR10 metadata with every colour tag lost, in the stream and the MKV |
| hdr_pq_untagged_pixelcrop.mkv | hdr_pq_untagged.mkv with a Matroska PixelCrop of 20 rows top and bottom (`mkvmerge -o hdr_pq_untagged_pixelcrop.mkv --cropping 0:0,20,0,20 hdr_pq_untagged.mkv`): shows 320x140, as HDR10 (tst_player) |
| hdr_pq_untagged_wide_pixelcrop.mkv | the same crop with a display size of 480x180 (`mkvmerge -o hdr_pq_untagged_wide_pixelcrop.mkv --display-dimensions 0:480x180 --cropping 0:0,20,0,20 hdr_pq_untagged.mkv`): pixels half again as wide, shows 480x140 (tst_player) |
| hdr_pq_untagged_pasp_clap.mp4 | hdr_pq_untagged.mkv's stream in MP4 with 3:2 pixels and a 280x140 clean aperture from the container (`ffmpeg -i hdr_pq_untagged.mkv -c copy -bsf:v hevc_mp4toannexb u.hevc`, then `MP4Box -add u.hevc:fps=25:par=3:2:clap=280,1,140,1,0,1,0,1 -new hdr_pq_untagged_pasp_clap.mp4`): shows 420x140 (tst_player) |
| hdr_sdr10_untagged.mkv | the SDR picture as 10-bit HEVC with no colour tags and no HDR metadata (BT.601 matrix, as mpv assumes for its size) |
| hdr_dv84.mp4 | hdr_hlg's stream in MP4 with a Dolby Vision 8.4 configuration record (needs GPAC's MP4Box to make; no Dolby Vision metadata in the stream) |
| hdr_dv5.mp4 | Dolby Vision profile 5, as streaming services send it: hdr_pq's picture in Dolby's IPTPQc2 colour space (10-bit HEVC, full range, no colour tags) with a profile 5 RPU in every frame, in MP4 (dvh1). Shows hdr_pq's picture only where the player applies Dolby Vision (mpv's gpu-next renderer), else green and purple (needs dovi_tool, x265 and MP4Box to make) |
| bars_letterbox_rotated90.mp4, bars_letterbox_rotated270.mp4 | bars_letterbox.mp4 turned by its display matrix: shown 360x640, the bars at its sides (tst_window_size). About 7 KB each |
| bars_letterbox_widepixels.mp4, bars_letterbox_tallpixels.mp4 | bars_letterbox.mp4 with 4:3 or 3:4 pixels (H.264 stream and pasp box): shown 853x360 or 640x480; trimmed, the picture keeps its pixels' shape (tst_window_size). About 7 KB each |
| bars_letterbox.mp4 | H.264 640x360, 6 s at 5 frames a second: a 2.39:1 picture (640x268) with 46 black rows above and below it, burnt in, as many films are stored (Fit trims them: tst_black_bars, tst_window_size). About 7 KB. This and the others named bars_ below are written by `python3 make_bar_clips.py` (needs numpy, ffmpeg with libx265, and mkvmerge) |
| bars_pillarbox.mp4 | the same with a 4:3 picture (480x360) and 80 black columns at each side. About 8 KB |
| bars_fade_in.mp4 | the letterboxed film starting with 2 s of fade from black. About 8 KB |
| bars_none_fade_in.mp4 | a picture filling the frame, no bars, starting with the same fade: nothing to trim. About 6 KB |
| bars_change.mp4 | the letterboxed film, 10 frames a second, each a keyframe, whose picture fills the frame from 2.9 s to 3.2 s (the IMAX scenes of some films): the first look at the file trims, its second round takes the trim off. About 19 KB |
| bars_dark_scene.mp4 | a night scene filling the frame: a sky black at the top, getting lighter towards the horizon, stars, a rising moon, lit windows, dark ground. No bars: nothing is trimmed. About 56 KB |
| bars_size_change.mkv | the letterboxed film, 10 frames a second, each a keyframe, whose frames are 480x360 from 2.9 s to 3.2 s (a joined file): the first look trims, then the trim comes off. About 26 KB |
| bars_letterbox_pixelcrop.mkv | bars_letterbox.mp4 in Matroska with a crop of its own (PixelCrop, 10 rows off the top and the bottom), which mpv applies (shown 640x340): Fit leaves it as its crop shows it. About 13 KB |
| bars_edge_hevc10.mkv | the letterboxed film as 10-bit HEVC (Main 10), 10 frames a second, each a keyframe, whose picture reaches 2 rows further into the top bar and 1 into the bottom one from 2.9 s to 3.2 s (an uneven edge): the second round finds a trim smaller by no more than the margin Fit cuts beyond the bars, and the trim stays (tst_black_bars, tst_window_size). Needs ffmpeg with libx265. About 24 KB |
| bars_edge_far_hevc10.mkv | the same, reaching 3 rows further into the top bar only: more than the margin, so the second round's change is shown (the trim comes off). About 24 KB |
| bars_short.mp4 | H.264 320x180, 4 s at 10 frames a second, one keyframe: a letterboxed film (22 black rows above and below) with another shot every 0.6 s. Its keyframe alone can't tell bars from a dark scene; the closer look at its other frames can (tst_black_bars). About 8 KB |
| bars_short_change.mp4 | the same, but its picture reaches up to the frame's top from 2.3 s to 2.6 s: nothing is trimmed. About 8 KB |
| bars_short_slow.mp4 | bars_short.mp4's 40 frames at one a second: trimmed. About 8 KB |
| bars_short_change_slow.mp4 | the same, but a single frame (a B-frame that no other is made from) fills the frame: nothing is trimmed. About 9 KB |
| bars_short_change_says_25.mkv | the same as that, but the file says that it has 25 a second: nothing is trimmed. About 13 KB |
| bars_short_change_joined.ts | bars_short.mp4's film, then bars_short_change.mp4's, joined end to end as MPEG-TS, so time jumps back in the middle: nothing is trimmed. About 57 KB |
| bars_short_change_5_keyframes.mp4 | the same film with a keyframe every 0.9 s, its picture filling the frame for those 0.3 s, where no keyframe is: trimmed at first, then the closer look takes the trim off. About 9 KB |
| bars_none_short_fade.mp4 | a lit painting in the middle of a black wall, 4 s, one keyframe, the light going up and down again: no bars, nothing is trimmed. About 3 KB |
| film_ambisonic.webm | VP9 128x64, 2 s, with 4-channel ambisonic Opus sound (channel mapping family 2), as YouTube's 360 films have it: 440 Hz at the left, 880 Hz at the right, 1320 Hz ahead (tst_player: heard in stereo; tst_ambisonic_sound). Made up: no real film was at hand. Written by `python3 make_ambisonic_sound.py`. About 44 KB |
| sound_ambisonic_3.opus | 1 s of the same sound alone, family 3 (a matrix in the header), by libopus's own encoder for it (same script). About 13 KB |
| sound_ambisonic_pcm.mov | 0.5 s of the same sound as 16-bit PCM at 8 kHz, with Google's "SA3D" box (same script). About 32 KB |
| sound_spatial_first.mov | H.264 160x90, 1 s; a 4-channel sound track (660 Hz) marked as Apple's spatial APAC, which no FFmpeg decodes, first and default, then AAC stereo (440 Hz), not default: newer iPhones' spatial sound (tst_player: the stereo track plays). Written by `python3 make_spatial_sound.py` (FFmpeg writes both in AAC; the first sample entry is then renamed "apac"). About 14 KB |
| sound_spatial_first.m4a | the same two sound tracks alone, as a Voice Memos recording (tst_player: it plays, the stereo track). About 10 KB |
| sound_spatial_only.mov | H.264 160x90, 1 s, with the APAC track alone (tst_player: the picture plays, and the player says its sound can't be decoded). About 9 KB |
| sound_two_tracks.mov | sound_spatial_first.mov as FFmpeg wrote it, before the rename: AAC 4-channel (660 Hz) first and default, then AAC stereo (440 Hz) (tst_player: played after sound_spatial_first.mov, it plays its first track). About 14 KB |
| fragmented_6s.mp4 | 160x90, 5 fps, 6 s, a fragment each second, as recorders write an MP4 they are still recording (tst_vanished_files: its first 5,121 bytes are the first 2 s): `ffmpeg -f lavfi -i "testsrc2=size=160x90:rate=5:duration=6" -c:v libx264 -preset veryslow -crf 45 -g 5 -pix_fmt yuv420p -an -movflags +frag_keyframe+empty_moov+default_base_moof fragmented_6s.mp4`. About 14 KB |
| slides_80s.mp4 | a slide show without sound: H.264 320x180, a grey picture for 80 s, then one of noise for 0.5 s, so that nearly all of the file is its last picture (tst_vanished_files): `ffmpeg -f lavfi -i "color=0x204080:s=320x180:r=25,format=yuv420p,geq=lum='if(eq(N,1),random(1)*255,90)':cb=128:cr=128" -frames:v 2 -vf "setpts='N*80'/TB" -fps_mode vfr -enc_time_base 1:1000 -c:v libx264 -preset veryslow -crf 26 -x264-params keyint=1:scenecut=0 -bsf:v "setts=duration='if(eq(N,1),0.5/TB,DURATION)'" -pix_fmt yuv420p -movflags +faststart -video_track_timescale 1000 slides_80s.mp4`. About 33 KB |
| slides_last_long.mp4 | the same with five grey pictures in the first half second, the last of them until 80 s (`eq(N,5)` twice, `-frames:v 6`, and `setpts='if(lt(N,5),N/10,80)'/TB`): no two pictures tell how long that one stands. About 34 KB |
