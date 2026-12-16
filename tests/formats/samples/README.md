# Ready-made format samples

Files the format test copies as they are (`generate_clips.py`, `sample()`):
formats that FFmpeg plays but that the machines making the other clips
can't encode, as their FFmpeg lacks the encoder or the encoder can't write
what the format needs. All were made here, by `make_samples.sh`, from the
same 320x180 25 fps test pattern and 440 Hz tone as the generated clips:
the video ones 1 s each, the sound-only ones (IAMF, AMR-WB, ACT) 3 s, as long as
the other sound clips, so the format check judges them as strictly; none
comes from anyone else's site. The LC3 one is 1 s: the test expects it to
be refused, so its length doesn't matter, and the FFmpeg that made the 3 s
ones (Ubuntu 26.04's 8.0.1, `AUDIO_ONLY=1`) has no liblc3. 1,225 KB in all.

| File | What it is | Made with |
|---|---|---|
| mp4_vvc_aac.mp4 | H.266 / VVC 10-bit, AAC, in MP4 | FFmpeg 8.0.1 with vvenc 1.14.0 (Fraunhofer) |
| mkv_vvc_opus.mkv | H.266 / VVC 10-bit, Opus, in MKV: its first frame is shown at 0.92 s, after which the 23 frames before it follow (the player starts it at 0, MatroskaStart.h) | FFmpeg 8.0.1 with vvenc 1.14.0 |
| mp4_apv_aac.mp4 | APV (Advanced Professional Video, Samsung's camera codec) 4:2:2 10-bit, AAC | FFmpeg 8.0.1 with OpenAPV 0.2.0.4 |
| mp4_hevc_dv5.mp4 | Dolby Vision profile 5 (no HDR10 picture underneath; streaming services), AAC, dvh1 | x265 4.1, dovi_tool 41dae64 (RPU), GPAC 2.2.1 (MP4Box) |
| mkv_hevc_dv81.mkv | Dolby Vision profile 8.1 (HDR10 underneath; phones, Blu-ray rips), E-AC-3 5.1, MKV | x265 4.1, dovi_tool 41dae64, GPAC 2.2.1, FFmpeg 8.0.1 |
| mov_hevc_alpha.mov | HEVC with an alpha layer (Apple's "HEVC with Alpha"): left half opaque, right half see-through | x265 4.1 (ENABLE_ALPHA), GPAC 2.2.1, FFmpeg 8.0.1 |
| mov_mvhevc_spatial.mov | MV-HEVC with two views (iPhone and Vision Pro spatial video) | x265 4.1 (ENABLE_MULTIVIEW), GPAC 2.2.1, FFmpeg 8.0.1 |
| audio_iamf.iamf | IAMF (Immersive Audio Model and Formats) 5.1 in Opus, raw; each channel its own tone at its own level, which the format check measures channel by channel (FFmpeg and mpv by themselves play its front pair alone; the app joins all six, src/player/IamfMix.h) | FFmpeg 8.0.1 (its IAMF muxer, libopus; Ubuntu 26.04's) |
| audio_iamf51_mp4.mp4 | the same 5.1, in MP4, as YouTube and Android ship IAMF | FFmpeg 8.0.1 (Ubuntu 26.04's) |
| mp4_h264_iamf51.mp4 | the same 5.1 beside an H.264 picture, in MP4, 1 s | FFmpeg 8.0.1 with x264 (Ubuntu 26.04's) |
| audio_iamf_scalable_mp4.mp4 | scalable IAMF in MP4: the same 5.1 as its base layer, then a 7.1.4 layer of three more pairs, each its own quieter tone; the app joins the base layer's six channels (FFmpeg and mpv by themselves play its front pair alone) | FFmpeg 8.0.1 (Ubuntu 26.04's) |
| audio_iamf_scalable.iamf | the same scalable IAMF, raw; mpv by itself can't open it (it seeks to the start, and FFmpeg can't seek in raw IAMF), so the app reads it through a stream that can't seek (src/player/LocalStreams.cpp, isIamfFileName()) and joins the base layer's six channels | FFmpeg 8.0.1 (Ubuntu 26.04's) |
| audio_iamf_gain_mp4.mp4 | scalable IAMF in FLAC, in MP4: a 3.1.2 base layer that asks the decoder to raise its front left and top front pair by 4.5 dB (output gain, as AOM's test files 225, 226, 228 and 229 do), then a 5.1.2 layer; each base channel its own tone at its own level, 0.5 s, then silence to 3 s; the format check holds each channel to 0.3 dB of the level AOM's reference decoder (libiamf) renders | FFmpeg 8.0.1 (its FLAC encoder, in frames of 960 samples; Ubuntu 26.04's) |
| audio_iamf_mp4.mp4 | IAMF stereo in Opus, in MP4 | FFmpeg 8.0.1 (Ubuntu 26.04's) |
| audio_lc3.lc3 | LC3 (Bluetooth LE Audio), raw; the player doesn't offer it: no shipped FFmpeg decodes it (the test expects a refusal) | FFmpeg 8.0.1 with Google's liblc3 1.1.3 |
| audio_amrwb.awb | AMR-WB (Android's wideband voice recordings), 23.85 kbit/s, 16 kHz mono; the offered-types check plays it as off_awb.awb | the VisualOn AMR-WB encoder (Ubuntu 26.04's libvo-amrwbenc 0.1.3) through `make_amrwb.py` |
| video_vvc.266 | the H.266 / VVC picture of mp4_vvc_aac.mp4, raw (Annex B), 1 s; the offered-types check plays it as off_266.266, off_vvc.vvc and off_h266.h266 | FFmpeg 8.0.1 (its vvc_mp4toannexb filter; Ubuntu 26.04's), from mp4_vvc_aac.mp4 |
| audio_act.act | ACT (cheap dictaphones' and MP3 players' voice recordings): G.729 at 8 kHz mono, 3 s, behind the 512-byte header FFmpeg's act.c reads; the offered-types check plays it as off_act.act | Belledonne's G.729 encoder (Ubuntu 24.04's libbcg729-0 1.1.1) through `make_act.py` |

To remake them, or longer video ones for a seek check (`SECONDS_LONG=8`),
run `make_samples.sh` with those tools (its first lines say which builds);
`AUDIO_ONLY=1` makes only the sound-only ones.
