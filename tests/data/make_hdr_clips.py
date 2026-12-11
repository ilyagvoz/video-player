#!/usr/bin/env python3
"""Makes the HDR test clips: what phones film (10-bit HEVC in HLG or HDR10)
with known colours, so a test can measure the picture the app shows.

    python3 tests/data/make_hdr_clips.py OUT_DIR

Every clip shows the same 5x3 grid of flat patches (PATCHES below), 64x60
pixels each, 320x180 in all, for 1 second at 10 fps. The patches are an
ordinary picture in SDR (BT.709) terms: black, greys, white, colours and a
skin tone. Each HDR clip holds that same picture as a phone records it:
BT.2020 colours, its white at 203 cd/m2 (the HDR reference white of ITU-R
BT.2408), and two patches brighter than white ("bright", 400 cd/m2, and
"peak", 1000 cd/m2), which an SDR screen can only tell apart from white if
the player tone-maps (compresses) the brightness above its white.

    hdr_sdr_control.mp4   8-bit H.264, BT.709: the picture itself (the bright
                          and peak patches are plain white)
    hdr_hlg.mov           10-bit HEVC, BT.2020, HLG (arib-std-b67), as iPhones
                          and most Android phones film, for an HLG display of
                          1000 cd/m2 (the peak patch is HLG 1.0)
    hdr_pq.mp4            10-bit HEVC, BT.2020, PQ (smpte2084) with HDR10
                          mastering-display and content-light metadata
                          (1000 cd/m2)
    hdr_dv84.mp4          hdr_hlg's stream in MP4 with a Dolby Vision 8.4
                          configuration record (dvvC: profile 8, HLG-
                          compatible base layer), as iPhones write it, made
                          with GPAC's MP4Box. Without MP4Box this one is
                          not made. It has no Dolby Vision metadata (RPU)
                          in the stream: players show its HLG base layer.
    hdr_dv5.mp4           Dolby Vision profile 5, as streaming services
                          send it: hdr_pq's picture in Dolby's own colour
                          space (IPTPQc2), 10-bit full range, no colour
                          tags, a profile 5 RPU in every frame. A player
                          that applies Dolby Vision shows hdr_pq's picture;
                          one that ignores it shows green and purple.
                          Needs dovi_tool, x265's command line and MP4Box;
                          without them this one is not made.
    hdr_pq_untagged.mkv   hdr_pq's picture and HDR10 metadata with every
                          colour tag lost (none in the stream, none in the
                          MKV), as a converter that drops them leaves it
    hdr_sdr10_untagged.mkv  the SDR picture as 10-bit HEVC with no colour
                          tags and no HDR metadata (common for 10-bit SDR
                          encodes); BT.601 matrix, which mpv assumes for a
                          picture this small

Needs: ffmpeg with libx265 and libx264, numpy. Run with python3 -I.
hdr_dv84.mp4 also needs MP4Box; hdr_dv5.mp4 also dovi_tool and x265.
"""

import os
import shutil
import subprocess
import sys
import tempfile

import numpy as np

W, H = 320, 180
PW, PH = 64, 60
FPS, SECONDS = 10, 1

# SDR (BT.709, gamma-encoded, 0..1) colour of each patch, row by row.
# A number in place of a colour is a neutral patch above white in HDR, in
# cd/m2; in the SDR picture it is white. tests/tst_hdr_colour.cpp holds the
# same table: change both.
PATCHES = [
    [("black", (0.0, 0.0, 0.0)), ("dark grey", (0.25, 0.25, 0.25)),
     ("mid grey", (0.5, 0.5, 0.5)), ("white", (1.0, 1.0, 1.0)), ("bright", 400.0)],
    [("red", (0.75, 0.0, 0.0)), ("green", (0.0, 0.75, 0.0)),
     ("blue", (0.0, 0.0, 0.75)), ("skin", (0.85, 0.62, 0.5)), ("peak", 1000.0)],
    [("yellow", (0.75, 0.75, 0.0)), ("cyan", (0.0, 0.75, 0.75)),
     ("magenta", (0.75, 0.0, 0.75)), ("orange", (0.9, 0.55, 0.1)), ("sky", (0.45, 0.65, 0.9))],
]

REF_WHITE = 203.0     # cd/m2, ITU-R BT.2408 HDR reference white
PEAK = 1000.0         # cd/m2, the peak patch, mastering peak and HLG display

# Linear BT.709 RGB to linear BT.2020 RGB (ITU-R BT.2087).
M709_TO_2020 = np.array([[0.6274, 0.3293, 0.0433],
                         [0.0691, 0.9195, 0.0114],
                         [0.0164, 0.0880, 0.8956]])


def pq_encode(nits):
    """ST 2084 inverse EOTF: cd/m2 to PQ signal 0..1."""
    m1, m2 = 2610 / 16384, 2523 / 4096 * 128
    c1, c2, c3 = 3424 / 4096, 2413 / 4096 * 32, 2392 / 4096 * 32
    y = np.clip(nits / 10000.0, 0, 1) ** m1
    return ((c1 + c2 * y) / (1 + c3 * y)) ** m2


def hlg_encode_display(rgb_nits, lw=PEAK):
    """BT.2100 HLG: display light (cd/m2, BT.2020 RGB) on a display of peak
    `lw` to the HLG signal (inverse OOTF with gamma 1.2, then the OETF)."""
    gamma = 1.2
    rgb_d = rgb_nits / lw
    yd = rgb_d @ np.array([0.2627, 0.6780, 0.0593])
    with np.errstate(divide="ignore", invalid="ignore"):
        scale = np.where(yd > 0, yd ** ((1 - gamma) / gamma), 0.0)
    rgb_s = np.clip(rgb_d * scale[..., None], 0, 1)
    a, b, c = 0.17883277, 1 - 4 * 0.17883277, 0.5 - 0.17883277 * np.log(4 * 0.17883277)
    with np.errstate(divide="ignore", invalid="ignore"):
        hi = a * np.log(np.maximum(12 * rgb_s - b, 1e-12)) + c
    return np.where(rgb_s <= 1 / 12, np.sqrt(3 * rgb_s), hi)


def picture(kind):
    """The grid as float RGB 0..1 in the clip's own signal (H x W x 3)."""
    img = np.zeros((H, W, 3))
    for r, row in enumerate(PATCHES):
        for c, (_, sdr) in enumerate(row):
            above_white = isinstance(sdr, float)
            if kind in ("sdr", "sdr10"):
                sig = np.array((1.0, 1.0, 1.0) if above_white else sdr)
            else:
                if above_white:
                    nits = np.array([sdr, sdr, sdr])
                else:
                    lin709 = np.array(sdr) ** 2.4          # BT.1886, black at 0
                    nits = (M709_TO_2020 @ lin709) * REF_WHITE
                sig = pq_encode(nits) if kind == "pq" else hlg_encode_display(nits[None, :])[0]
            img[r * PH:(r + 1) * PH, c * PW:(c + 1) * PW] = sig
    return img


# Dolby Vision profile 5 (IPTPQc2). The RPU that `dovi_tool generate
# --profile 5` writes holds Dolby's standard profile 5 matrices and an
# identity reshaping (as dovi_tool's info shows): YCbCr-like I'P'T' to
# PQ-coded L'M'S' (ycc_to_rgb, in 1/8192, offsets 0.5 for P and T) and the
# crosstalk of BT.2020 RGB to LMS (rgb_to_lms, in 1/16384). A player
# decodes L'M'S' = YCC_TO_LMS (code / 1024 - offset), applies PQ's EOTF,
# then the HPE LMS to BT.2020 matrix times the inverse crosstalk, and PQ's
# OETF again (libplacebo's src/shaders/colorspace.c, which mpv's gpu-next
# renderer uses). This is that path backwards.
DV5_YCC_TO_LMS = np.array([[8192, 799, 1681], [8192, -933, 1091], [8192, 267, -5545]]) / 8192
DV5_OFFSET = np.array([0.0, 0.5, 0.5])
DV5_CROSSTALK = np.array([[17081, -349, -349], [-349, 17081, -349], [-349, -349, 17081]]) / 16384
HPE_LMS_TO_2020 = np.array([[3.06441879, -2.16597676, 0.10155818],
                            [-0.65612108, 1.78554118, -0.12943749],
                            [0.01736321, -0.04725154, 1.03004253]])


def pq_decode(signal):
    """ST 2084 EOTF: PQ signal 0..1 to linear light (1.0 = 10000 cd/m2)."""
    m1, m2 = 2610 / 16384, 2523 / 4096 * 128
    c1, c2, c3 = 3424 / 4096, 2413 / 4096 * 32, 2392 / 4096 * 32
    p = np.clip(signal, 0, 1) ** (1 / m2)
    return (np.maximum(p - c1, 0) / (c2 - c3 * p)) ** (1 / m1)


def ipt_codes(pq_rgb):
    """BT.2020 PQ RGB (H x W x 3, 0..1) to 10-bit full-range IPTPQc2 codes."""
    lms_to_rgb = HPE_LMS_TO_2020 @ np.linalg.inv(DV5_CROSSTALK)
    lms = pq_decode(pq_rgb) @ np.linalg.inv(lms_to_rgb).T
    lms_pq = pq_encode(np.maximum(lms, 0) * 10000.0)
    ipt = lms_pq @ np.linalg.inv(DV5_YCC_TO_LMS).T + DV5_OFFSET
    return np.clip(np.round(ipt * 1024), 0, 1023).astype(np.uint16)


def encode_dv5(out, tmp, dovi_tool, x265, mp4box):
    codes = ipt_codes(picture("pq"))
    # 4:2:0: chroma averaged over 2x2 (each patch is 64x60, so no patch
    # shares a chroma sample with another).
    chroma = [codes[..., c].reshape(H // 2, 2, W // 2, 2).mean((1, 3)).round().astype("<u2") for c in (1, 2)]
    frame = codes[..., 0].astype("<u2").tobytes() + chroma[0].tobytes() + chroma[1].tobytes()
    yuv = os.path.join(tmp, "ipt.yuv")
    with open(yuv, "wb") as f:
        f.write(frame * (FPS * SECONDS))
    cfg, rpu, hevc = (os.path.join(tmp, n) for n in ("dv5.json", "rpu5.bin", "dv5.hevc"))
    with open(cfg, "w") as f:
        f.write('{"cm_version":"V40","length":%d,"level6":{"max_display_mastering_luminance":1000,'
                '"min_display_mastering_luminance":1,"max_content_light_level":1000,'
                '"max_frame_average_light_level":400}}' % (FPS * SECONDS))
    run([dovi_tool, "generate", "-j", cfg, "--profile", "5", "-o", rpu])
    # x265 writes profile 5's colour signalling itself: full range, no
    # colour tags (Dolby's rule for profile 5).
    run([x265, "--input", yuv, "--input-res", f"{W}x{H}", "--fps", str(FPS), "--input-depth", "10",
         "--input-csp", "i420", "--output-depth", "10", "--profile", "main10", "--preset", "slow",
         "--crf", "6", "--keyint", str(FPS), "--vbv-bufsize", "20000", "--vbv-maxrate", "20000",
         "--dolby-vision-profile", "5", "--dolby-vision-rpu", rpu, "--log-level", "error", "--output", hevc])
    if os.path.exists(out):
        os.remove(out)
    run([mp4box, "-quiet", "-add", f"{hevc}:fps={FPS}:dvp=5", "-new", out])


def run(cmd):
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)


def encode(kind, out, tmp, untagged=False):
    img = picture(kind)
    raw = os.path.join(tmp, kind + ".rgb48")
    with open(raw, "wb") as f:
        f.write(np.round(img * 65535).astype("<u2").tobytes())
    src = ["-f", "rawvideo", "-pix_fmt", "rgb48le", "-s", f"{W}x{H}", "-r", str(FPS),
           "-stream_loop", str(FPS * SECONDS - 1), "-i", raw, "-frames:v", str(FPS * SECONDS)]
    if kind == "sdr":
        run(["ffmpeg", "-y", "-v", "error", *src,
             "-vf", "scale=out_color_matrix=bt709:out_range=tv,format=yuv420p",
             "-c:v", "libx264", "-preset", "veryslow", "-crf", "12", "-g", "10",
             "-color_primaries", "bt709", "-color_trc", "bt709", "-colorspace", "bt709",
             "-color_range", "tv", "-an", "-movflags", "+faststart", out])
        return
    if kind == "sdr10":
        # No colour tags, no HDR metadata: only the range (limited) is said.
        run(["ffmpeg", "-y", "-v", "error", *src,
             "-vf", "scale=out_color_matrix=bt601:out_range=tv,format=yuv420p10le",
             "-c:v", "libx265", "-preset", "slow", "-crf", "8",
             "-x265-params", "log-level=error:range=limited:keyint=10:repeat-headers=1", "-an", out])
        return
    trc = "smpte2084" if kind == "pq" else "arib-std-b67"
    x265 = ["log-level=error", "range=limited", "keyint=10", "repeat-headers=1"]
    if not untagged:
        x265 += [f"colorprim=bt2020", f"transfer={trc}", "colormatrix=bt2020nc"]
    if kind == "pq":
        # HDR10: P3-D65 mastering display, 1000 / 0.0050 cd/m2; MaxCLL 1000, MaxFALL 400.
        x265 += ["hdr10=1", "master-display=G(13250,34500)B(7500,3000)R(34000,16000)"
                 "WP(15635,16450)L(10000000,50)", "max-cll=1000,400"]
    tags = [] if untagged else ["-color_primaries", "bt2020", "-color_trc", trc, "-colorspace", "bt2020nc",
                                "-color_range", "tv"]
    mp4 = [] if out.endswith(".mkv") else ["-tag:v", "hvc1", "-movflags", "+faststart"]
    run(["ffmpeg", "-y", "-v", "error", *src,
         "-vf", "scale=out_color_matrix=bt2020:out_range=tv,format=yuv420p10le",
         "-c:v", "libx265", "-preset", "slow", "-crf", "8",
         "-x265-params", ":".join(x265), *tags, "-an", *mp4, out])


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        encode("sdr", os.path.join(out, "hdr_sdr_control.mp4"), tmp)
        encode("hlg", os.path.join(out, "hdr_hlg.mov"), tmp)
        encode("pq", os.path.join(out, "hdr_pq.mp4"), tmp)
        encode("pq", os.path.join(out, "hdr_pq_untagged.mkv"), tmp, untagged=True)
        encode("sdr10", os.path.join(out, "hdr_sdr10_untagged.mkv"), tmp)
        mp4box = shutil.which("MP4Box")
        if mp4box:
            hevc = os.path.join(tmp, "hlg.hevc")
            run(["ffmpeg", "-y", "-v", "error", "-i", os.path.join(out, "hdr_hlg.mov"),
                 "-c:v", "copy", "-bsf:v", "hevc_mp4toannexb", "-f", "hevc", hevc])
            dv = os.path.join(out, "hdr_dv84.mp4")
            if os.path.exists(dv):
                os.remove(dv)
            # dvp=8.4: Dolby Vision profile 8, compatibility 4 (HLG base layer).
            run([mp4box, "-quiet", "-add", f"{hevc}:fps={FPS}:dvp=8.4:hdr=none", "-new", dv])
        else:
            print("MP4Box not found: hdr_dv84.mp4 not made", file=sys.stderr)
        tools = [shutil.which(t) for t in ("dovi_tool", "x265", "MP4Box")]
        if all(tools):
            encode_dv5(os.path.join(out, "hdr_dv5.mp4"), tmp, *tools)
        else:
            print("dovi_tool, x265 or MP4Box not found: hdr_dv5.mp4 not made", file=sys.stderr)


if __name__ == "__main__":
    main()
