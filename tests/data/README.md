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
