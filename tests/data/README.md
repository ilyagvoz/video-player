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

ffmpeg -f lavfi -i "sine=frequency=660:sample_rate=48000:duration=2" \
       -c:a libopus -b:a 16k -ac 1 tone.opus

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

# Solid colour, for the window-size test: a black row or column at the
# picture's edge is a bar. tallpixels: 720x480 stored with 8:9 pixels, shown
# as 720x540 (DVD-like).
for s in 3840x2160 1920x804 720x1280 40x3200 160x90; do
  ffmpeg -f lavfi -i "color=c=0x2f8fd8:size=$s:rate=5:duration=2" \
         -c:v libx264 -preset veryslow -crf 45 -g 10 -pix_fmt yuv420p -an \
         -movflags +faststart color_$s.mp4
done
ffmpeg -f lavfi -i "color=c=0x2f8fd8:size=720x480:rate=5:duration=2,setsar=8/9" \
       -c:v libx264 -preset veryslow -crf 45 -g 10 -pix_fmt yuv420p -an \
       -movflags +faststart color_720x480_tallpixels.mp4
ffmpeg -display_rotation 90 -i color_160x90.mp4 -c copy color_160x90_rotated90.mp4
```

| File | Content |
|---|---|
| clip_160x90.mp4 | H.264 160x90 + AAC mono, 2 s, a keyframe every 0.2 s |
| clip_30s.mp4 | H.264 160x90, no audio, 30 s, a keyframe every 1 s |
| tone.opus | Opus audio only, 2 s |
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
