#!/bin/bash
# Sample media for the long-play run (tests/soak/README.md). Output: $1 (folder)
# About 5.5 GB and a few minutes on 4 cores.
set -e
if [ -z "${1:-}" ]; then echo "usage: $0 OUTPUT_DIR" >&2; exit 2; fi
O=$1; T=$O/.tmp; mkdir -p "$O/long" "$O/series" "$O/album" "$O/uhd" "$T"
F="ffmpeg -hide_banner -loglevel error -y"
cat_copy() { # out reps in
  local out=$1 n=$2 in=$3; : > "$T/list.txt"
  for i in $(seq $n); do echo "file '$in'" >> "$T/list.txt"; done
  $F -f concat -safe 0 -i "$T/list.txt" -c copy "$out"; }
# 1080p H.264 + AAC, 2 min base, x10 = 20 min (a "movie", a big file)
$F -f lavfi -i testsrc2=size=1920x1080:rate=30:duration=120 -f lavfi -i sine=frequency=330:duration=120 \
   -c:v libx264 -preset ultrafast -crf 20 -pix_fmt yuv420p -c:a aac -b:a 160k -shortest "$T/b1080.mp4"
cat_copy "$O/long/Movie 1080p H264 (20 min).mp4" 10 "$T/b1080.mp4"
# 4K HEVC in MKV, 30 s base, x6 = 3 min
$F -f lavfi -i testsrc2=size=3840x2160:rate=30:duration=30 -f lavfi -i sine=frequency=550:duration=30 \
   -c:v libx265 -preset ultrafast -crf 28 -x265-params log-level=error -c:a libopus -b:a 128k -shortest "$T/b4k.mkv"
cat_copy "$O/uhd/UHD 4K HEVC (3 min).mkv" 6 "$T/b4k.mkv"
# 4K H.264 60 fps MP4, 30 s base x4 = 2 min
$F -f lavfi -i testsrc2=size=3840x2160:rate=60:duration=30 -f lavfi -i sine=frequency=660:duration=30 \
   -c:v libx264 -preset ultrafast -crf 26 -pix_fmt yuv420p -c:a aac -b:a 128k -shortest "$T/b4k60.mp4"
cat_copy "$O/uhd/UHD 4K60 H264 (2 min).mp4" 4 "$T/b4k60.mp4"
# 720p series: 10 episodes of 3 min, names that need natural sorting
$F -f lavfi -i testsrc2=size=1280x720:rate=25:duration=180 -f lavfi -i sine=frequency=440:duration=180 \
   -c:v libx264 -preset ultrafast -crf 26 -pix_fmt yuv420p -c:a aac -b:a 96k -shortest "$T/ep.mkv"
for i in $(seq 1 10); do cp "$T/ep.mkv" "$O/series/Show - Episode $i.mkv"; done
# VP9 WebM 480p 5 min
$F -f lavfi -i testsrc2=size=854x480:rate=25:duration=300 -f lavfi -i sine=frequency=500:duration=300 \
   -c:v libvpx-vp9 -deadline realtime -cpu-used 8 -b:v 600k -c:a libopus -b:a 96k -shortest "$O/long/Lecture 480p VP9 (5 min).webm"
# Portrait phone clip 1080x1920, 1 min
$F -f lavfi -i testsrc2=size=1080x1920:rate=30:duration=60 -f lavfi -i sine=frequency=700:duration=60 \
   -c:v libx264 -preset ultrafast -crf 26 -pix_fmt yuv420p -c:a aac -shortest "$O/long/Phone portrait 1080x1920 (1 min).mp4"
# Audio album: 8 tracks of 3 min in 4 formats
for i in 1 2 3 4 5 6 7 8; do
  case $((i % 4)) in 0) ext=mp3; c="-c:a libmp3lame -b:a 192k";; 1) ext=flac; c="-c:a flac";; 2) ext=m4a; c="-c:a aac -b:a 192k";; 3) ext=opus; c="-c:a libopus -b:a 128k";; esac
  $F -f lavfi -i "sine=frequency=$((200+i*60)):duration=180,aformat=channel_layouts=stereo" $c "$O/album/Track $i.$ext"
done
# Podcast: 45 min mono MP3
$F -f lavfi -i "sine=frequency=300:duration=2700" -ac 1 -c:a libmp3lame -b:a 64k "$O/long/Podcast (45 min).mp3"
# Still picture, for --selftest's frozen-picture check
$F -f lavfi -i color=c=orange:s=1280x720:d=60:r=25 -f lavfi -i sine=d=60 -c:v libx264 -preset ultrafast \
   -pix_fmt yuv420p -c:a aac -shortest "$O/still-orange-60s.mp4"
# The format test's 99 short clips and its two broken controls
python3 "$(dirname "$0")/../formats/generate_clips.py" "$O/formats"
rm -rf "$T"
du -sh "$O"/*
