#!/usr/bin/env bash
# Makes the ready-made samples in this folder: formats that FFmpeg plays but
# that the machines making the other clips can't encode (README.md here says
# which encoder made each one). Run it only to remake them; the format test
# copies the files as they are.
#
#   FF=<ffmpeg 8 with libvvenc, liboapv (0.2.0.x), liblc3, libx265 (10-bit)>
#   X265=<x265 4.1 command line, built with ENABLE_ALPHA and ENABLE_MULTIVIEW>
#   DOVI_TOOL=<dovi_tool>  MP4BOX=<MP4Box (GPAC)>
#   and Ubuntu's libvo-amrwbenc0 (AMR-WB, through make_amrwb.py)
#   bash tests/formats/samples/make_samples.sh OUT_DIR
#
# SECONDS_LONG=<n> makes the video samples n seconds long instead of 1 (as
# for a manual seek check; the committed ones are 1 s). The sound-only ones
# (IAMF, LC3, AMR-WB) are SOUND_SECONDS long, 3 s, as long as the other sound
# clips (generate_clips.py, SOUND_SECONDS), so the format check judges them
# as strictly. AUDIO_ONLY=1 makes only those (an FFmpeg 8 without libvvenc,
# liboapv or libx265 will do, like Ubuntu 26.04's); LC3 is made only by an
# FFmpeg with liblc3.
set -euo pipefail
SECS=${SECONDS_LONG:-1}
ASECS=${SOUND_SECONDS:-3}
FF=${FF:-ffmpeg} X265=${X265:-x265} DOVI_TOOL=${DOVI_TOOL:-dovi_tool} MP4BOX=${MP4BOX:-MP4Box}
out=${1:?OUT_DIR}; mkdir -p "$out"; out=$(cd "$out" && pwd)
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
ff() { "$FF" -hide_banner -nostdin -loglevel error -y "$@"; }
# The same moving test pattern and tone as generate_clips.py: 320x180,
# 25 fps, 1 s (SECONDS_LONG), 440 Hz.
V=(-f lavfi -i testsrc2=size=320x180:rate=25:duration=$SECS)
A=(-f lavfi -i sine=frequency=440:sample_rate=48000:duration=$SECS,aformat=channel_layouts=stereo)
AAC=(-c:a aac -b:a 64k)

if [[ ${AUDIO_ONLY:-} != 1 ]]; then
# H.266 / VVC: Fraunhofer's vvenc (10-bit internally), in MP4 and in MKV.
ff "${V[@]}" "${A[@]}" -c:v libvvenc -preset faster -qp 40 "${AAC[@]}" -shortest "$out/mp4_vvc_aac.mp4"
ff "${V[@]}" "${A[@]}" -c:v libvvenc -preset faster -qp 40 -c:a libopus -b:a 48k -shortest "$out/mkv_vvc_opus.mkv"

# APV: the OpenAPV reference encoder, 4:2:2 10-bit, in MP4.
ff "${V[@]}" "${A[@]}" -pix_fmt yuv422p10le -c:v liboapv -qp 50 "${AAC[@]}" -shortest "$out/mp4_apv_aac.mp4"

# HEVC with an alpha layer, and MV-HEVC with two views (iPhone spatial
# video): x265 4.1's command line, built with ENABLE_ALPHA and
# ENABLE_MULTIVIEW (FFmpeg's libx265 wrapper drops the second layer's
# pictures). GPAC keeps both layers in one track; FFmpeg then copies it
# into a MOV beside the sound.
layered_mov() {   # layered_mov <in.hevc> <out.mov>
    rm -f "$tmp/layers.mp4"
    "$MP4BOX" -quiet -add "$1:fps=25:svcmode=merge" -new "$tmp/layers.mp4" > /dev/null
    ff -i "$tmp/layers.mp4" "${A[@]}" -map 0:v -map 1:a -c:v copy -tag:v hvc1 "${AAC[@]}" -shortest "$2"
}
# Alpha: the left half opaque, the right half see-through.
ff "${V[@]}" -vf "format=yuva420p,geq=lum='p(X,Y)':cb='p(X,Y)':cr='p(X,Y)':a='if(lt(X,W/2),255,96)'" \
   -pix_fmt yuva420p -f rawvideo "$tmp/alpha.yuv"
"$X265" --alpha --input "$tmp/alpha.yuv" --input-res 320x180 --fps 25 --preset ultrafast --crf 34 \
   --log-level error --output "$tmp/alpha.hevc"
layered_mov "$tmp/alpha.hevc" "$out/mov_hevc_alpha.mov"
# Two views: the right one shifted by 8 pixels.
ff "${V[@]}" -pix_fmt yuv420p -f rawvideo "$tmp/left.yuv"
ff "${V[@]}" -vf "crop=312:180:8:0,pad=320:180:0:0" -pix_fmt yuv420p -f rawvideo "$tmp/right.yuv"
printf -- '--num-views 2\n--format 0\n--input %s\n--input %s\n' "$tmp/left.yuv" "$tmp/right.yuv" > "$tmp/mv.cfg"
"$X265" --multiview-config "$tmp/mv.cfg" --input-res 320x180 --fps 25 --preset ultrafast --crf 34 \
   --log-level error --output "$tmp/mv.hevc"
layered_mov "$tmp/mv.hevc" "$out/mov_mvhevc_spatial.mov"

# Dolby Vision: x265 10-bit with an RPU (dovi_tool generate) for each frame.
# Profile 5: no HDR10 picture underneath (IPTPQc2), in MP4 (dvh1), by GPAC.
# Profile 8.1: an HDR10 picture underneath, in MKV with E-AC-3 5.1.
dv() {   # dv <profile> <x265 extra params> <output .hevc>
    printf '{"cm_version":"V40","length":%d,"level6":{"max_display_mastering_luminance":1000,"min_display_mastering_luminance":1,"max_content_light_level":1000,"max_frame_average_light_level":400}}' "$((25 * SECS))" > "$tmp/dv.json"
    "$DOVI_TOOL" generate -j "$tmp/dv.json" --profile "$1" -o "$tmp/rpu$1.bin" > /dev/null
    # x265's command line reads the RPU file (FFmpeg's wrapper doesn't).
    ff "${V[@]}" -pix_fmt yuv420p10le -f yuv4mpegpipe -strict -1 "$tmp/dv.y4m"
    "$X265" --input "$tmp/dv.y4m" --output-depth 10 --preset ultrafast --crf 34 --log-level error \
       $2 --dolby-vision-profile "$1" --dolby-vision-rpu "$tmp/rpu$1.bin" --output "$3"
}
dv 5 "--colorprim bt2020 --transfer smpte2084 --colormatrix bt2020nc --range full --vbv-bufsize 20000 --vbv-maxrate 20000" "$tmp/dv5.hevc"
ff "${A[@]}" "${AAC[@]}" "$tmp/a.m4a"
rm -f "$out/mp4_hevc_dv5.mp4"
"$MP4BOX" -quiet -add "$tmp/dv5.hevc:fps=25:dvp=5" -add "$tmp/a.m4a" -new "$out/mp4_hevc_dv5.mp4" > /dev/null
dv 8.1 "--colorprim bt2020 --transfer smpte2084 --colormatrix bt2020nc --hdr10 --master-display G(13250,34500)B(7500,3000)R(34000,16000)WP(15635,16450)L(10000000,1) --max-cll 1000,400 --vbv-bufsize 20000 --vbv-maxrate 20000" "$tmp/dv81.hevc"
"$MP4BOX" -quiet -add "$tmp/dv81.hevc:fps=25:dvp=8.1" -new "$tmp/dv81.mp4" > /dev/null
ff -i "$tmp/dv81.mp4" -f lavfi -i "sine=frequency=440:sample_rate=48000:duration=$SECS,aformat=channel_layouts=5.1" \
   -map 0:v -map 1:a -c:v copy -c:a eac3 -b:a 192k "$out/mkv_hevc_dv81.mkv"
fi

# The sound-only samples: the same tone, ASECS long.
A=(-f lavfi -i sine=frequency=440:sample_rate=48000:duration=$ASECS,aformat=channel_layouts=stereo)

# IAMF (Immersive Audio Model and Formats): Opus in an IAMF audio element,
# FFmpeg's own IAMF muxer. 5.1 as IAMF splits it: front, surround (pairs),
# centre and LFE (mono); and stereo in MP4. The tone is in every channel:
# FFmpeg and mpv play the front pair alone, and a mono tone made 5.1 by
# aformat lands in the centre only, which left the played pair silent (the
# format check's sound level caught it, 15 December 2026).
ff -f lavfi -i "sine=frequency=440:sample_rate=48000:duration=$ASECS,pan=5.1(side)|FL=c0|FR=c0|FC=c0|LFE=c0|SL=c0|SR=c0" \
   -filter_complex "[0:a]asplit=4[a][b][c][d];[a]pan=stereo|c0=FL|c1=FR[f];[b]pan=stereo|c0=SL|c1=SR[s];[c]pan=mono|c0=FC[c];[d]pan=mono|c0=LFE[l]" \
   -map "[f]" -map "[s]" -map "[c]" -map "[l]" -c:a libopus -b:a 64k \
   -stream_group "type=iamf_audio_element:id=1:st=0:st=1:st=2:st=3:audio_element_type=channel,layer=ch_layout=5.1(side)" \
   -stream_group "type=iamf_mix_presentation:id=2:stg=0:annotations=en-us=Mix,submix=parameter_id=100:parameter_rate=48000|element=stg=0:parameter_id=101:parameter_rate=48000:annotations=en-us=Element|layout=sound_system=stereo" \
   -streamid 0:0 -streamid 1:1 -streamid 2:2 -streamid 3:3 "$out/audio_iamf.iamf"
ff "${A[@]}" -c:a libopus -b:a 64k \
   -stream_group "type=iamf_audio_element:id=1:st=0:audio_element_type=channel,layer=ch_layout=stereo" \
   -stream_group "type=iamf_mix_presentation:id=2:stg=0:annotations=en-us=Mix,submix=parameter_id=100:parameter_rate=48000|element=stg=0:parameter_id=101:parameter_rate=48000:annotations=en-us=Element|layout=sound_system=stereo" \
   -streamid 0:0 "$out/audio_iamf_mp4.mp4"

# LC3 (Bluetooth LE Audio): Google's liblc3, in FFmpeg's raw LC3 file.
# (The list is read whole: grep -q in a pipe can cut FFmpeg off mid-list, and
# pipefail would then call liblc3 missing.)
encoders=$("$FF" -hide_banner -encoders 2>/dev/null) || encoders=
if grep -q liblc3 <<<"$encoders"; then
    ff "${A[@]}" -c:a liblc3 -b:a 96k "$out/audio_lc3.lc3"
else
    echo "LC3 not made: $FF has no liblc3" >&2
fi

# AMR-WB (Android's wideband voice recordings): the VisualOn encoder
# (Ubuntu's libvo-amrwbenc0), called by make_amrwb.py, 16 kHz mono.
ff -f lavfi -i "sine=frequency=440:sample_rate=16000:duration=$ASECS,aformat=channel_layouts=mono" -c:a pcm_s16le "$tmp/wb.wav"
python3 -I "$(dirname "${BASH_SOURCE[0]}")/make_amrwb.py" "$tmp/wb.wav" "$out/audio_amrwb.awb"
ls -l "$out"
