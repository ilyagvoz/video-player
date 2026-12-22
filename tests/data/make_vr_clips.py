#!/usr/bin/env python3
"""Makes the VR sample clips (tests/data/README.md, docs/vr.md).

Each frame is drawn from a known scene, one picture per eye, in the VR
layout the clip is for. The scene: a chequered wall straight ahead (the
plane z = 1, squares 0.25 wide, light and mid-grey: its lines are straight
in the world, and none is black, which the window tests would take for a
bar), a disc on the wall at (0.5, 0.25), right of and above the middle, red
for the left eye and blue for the right, and a gentle colour by direction
elsewhere. So a flat view of a clip shows straight, even squares, and its
colour says which eye it shows (tst_vr_view, tst_player, tst_window_size).

Two clips say they are VR in their container: Google's spherical video
boxes ("sv3d", "st3d") put into the MP4's sample description by this
script, and the same in Matroska (FFmpeg's remux writes them as its
Projection and StereoMode). Two say it in their names only, as VR players
read them. And one ordinary 16:9 picture has a VR tag in its name, which
must not make it VR.

Needs Python 3 with numpy and Pillow, and ffmpeg. Run in tests/data:
    python3 make_vr_clips.py
The boxes alone (spherical_boxes(), add_to_sample_entry()) need neither:
tests/formats/measure_vr.py puts them into a clip of its own.
"""
import math
import os
import struct
import subprocess
import sys
import tempfile


# ------------------------------------------------------------- the scene --

def directions(kind, w, h, fov_deg=180.0):
    """Unit view directions (x right, y up, z forward) of each pixel's
    middle, for one eye's picture of `kind`."""
    import numpy as np
    j, i = np.meshgrid(np.arange(h) + 0.5, np.arange(w) + 0.5, indexing="ij")
    if kind in ("equirect360", "equirect180"):
        span = 2 * math.pi if kind == "equirect360" else math.pi
        lon = (i / w - 0.5) * span
        lat = (0.5 - j / h) * math.pi
        x = np.cos(lat) * np.sin(lon)
        y = np.sin(lat)
        z = np.cos(lat) * np.cos(lon)
        valid = np.ones_like(x, dtype=bool)
    elif kind == "fisheye":
        # Equidistant, as FFmpeg's v360 reads a fisheye: the distance from
        # the middle grows with the angle from straight ahead, and the
        # circle of `fov_deg` fills the square.
        u = (i / w - 0.5) * 2
        v = (0.5 - j / h) * 2
        r = np.hypot(u, v)
        theta = r * math.radians(fov_deg) / 2
        psi = np.arctan2(v, u)
        x = np.sin(theta) * np.cos(psi)
        y = np.sin(theta) * np.sin(psi)
        z = np.cos(theta)
        valid = r <= 1.0
    elif kind == "flat":
        # An ordinary camera, 90 degrees across.
        t = math.tan(math.radians(45))
        x = (i / w - 0.5) * 2 * t
        y = (0.5 - j / h) * 2 * t * h / w
        z = np.ones_like(x)
        n = np.sqrt(x * x + y * y + 1)
        x, y, z = x / n, y / n, z / n
        valid = np.ones_like(x, dtype=bool)
    else:
        raise SystemExit(f"unknown kind {kind}")
    return x, y, z, valid


def eye(kind, w, h, right_eye, fov_deg=180.0):
    import numpy as np
    x, y, z, valid = directions(kind, w, h, fov_deg)
    img = np.zeros((h, w, 3), dtype=np.float32)
    img[..., 0] = 0.35 + 0.25 * x
    img[..., 1] = 0.35 + 0.25 * y
    img[..., 2] = 0.35 + 0.25 * z
    ahead = z > 0.05
    px = np.where(ahead, x / np.maximum(z, 1e-6), 0)
    py = np.where(ahead, y / np.maximum(z, 1e-6), 0)
    wall = ahead & (np.abs(px) < 3) & (np.abs(py) < 3)
    cell = (np.floor(px / 0.25) + np.floor(py / 0.25)) % 2
    shade = np.where(cell == 0, 0.92, 0.30)
    for c in range(3):
        img[..., c] = np.where(wall, shade, img[..., c])
    disc = ahead & ((px - 0.5) ** 2 + (py - 0.25) ** 2 < 0.1 ** 2)
    colour = (0.1, 0.2, 0.95) if right_eye else (0.95, 0.15, 0.1)
    for c in range(3):
        img[..., c] = np.where(disc, colour[c], img[..., c])
    img[~valid] = 0
    return (np.clip(img, 0, 1) * 255 + 0.5).astype(np.uint8)


def frame(kind, stereo, eye_w, eye_h, fov_deg=180.0):
    import numpy as np
    left = eye(kind, eye_w, eye_h, False, fov_deg)
    if stereo == "mono":
        return left
    right = eye(kind, eye_w, eye_h, True, fov_deg)
    return np.concatenate([left, right], axis=1 if stereo == "sbs" else 0)


# ---------------------------------------------------- the spherical boxes --

def box(kind, body):
    return struct.pack(">I", 8 + len(body)) + kind + body


def full_box(kind, body, version=0, flags=0):
    return box(kind, struct.pack(">I", version << 24 | flags) + body)


def spherical_boxes(projection, stereo_mode):
    """Google's spherical video V2 boxes: "st3d" (0 mono, 1 top-bottom, 2
    left-right) and "sv3d" with an equirectangular projection; "half": the
    front half of the sphere (VR180), its sides cut off as bounds."""
    st3d = full_box(b"st3d", struct.pack(">B", stereo_mode))
    svhd = full_box(b"svhd", b"make_vr_clips.py\0")
    prhd = full_box(b"prhd", struct.pack(">iii", 0, 0, 0))
    quarter = 1 << 30   # 0.25 in 0.32 fixed point
    bounds = (0, 0, quarter, quarter) if projection == "half" else (0, 0, 0, 0)
    equi = full_box(b"equi", struct.pack(">IIII", *bounds))
    sv3d = box(b"sv3d", svhd + box(b"proj", prhd + equi))
    return st3d + sv3d


def boxes_of(data, start, end):
    at = start
    while at + 8 <= end:
        size, kind = struct.unpack(">I4s", data[at:at + 8])
        if size < 8 or at + size > end:
            raise SystemExit("a damaged box")
        yield at, size, kind
        at += size


def add_to_sample_entry(path, extra):
    """Puts `extra` (boxes) at the end of the video's first sample entry,
    and makes each box that holds it that much larger. The movie box must
    come after the media (FFmpeg's way without +faststart): nothing moves
    that a chunk offset points at."""
    data = bytearray(open(path, "rb").read())
    chain = []   # (offset, size) of moov, trak, mdia, minf, stbl, stsd, entry
    for at, size, kind in boxes_of(data, 0, len(data)):
        if kind == b"moov":
            chain.append(at)
            break
    else:
        raise SystemExit("no moov")
    if any(kind == b"mdat" and a > chain[0] for a, _, kind in boxes_of(data, 0, len(data))):
        raise SystemExit("the movie box must come last")

    def child(at, kind_wanted, skip=8):
        size = struct.unpack(">I", data[at:at + 4])[0]
        for a, s, k in boxes_of(data, at + skip, at + size):
            if k == kind_wanted:
                return a
        return None

    moov = chain[0]
    trak = None
    for a, s, k in boxes_of(data, moov + 8, moov + struct.unpack(">I", data[moov:moov + 4])[0]):
        if k != b"trak":
            continue
        mdia = child(a, b"mdia")
        hdlr = child(mdia, b"hdlr")
        if data[hdlr + 16:hdlr + 20] == b"vide":
            trak = a
            break
    mdia = child(trak, b"mdia")
    minf = child(mdia, b"minf")
    stbl = child(minf, b"stbl")
    stsd = child(stbl, b"stsd")
    entry = stsd + 16   # after its version, flags and count
    entry_end = entry + struct.unpack(">I", data[entry:entry + 4])[0]
    data[entry_end:entry_end] = extra
    for at in (moov, trak, mdia, minf, stbl, stsd, entry):
        size = struct.unpack(">I", data[at:at + 4])[0]
        data[at:at + 4] = struct.pack(">I", size + len(extra))
    open(path, "wb").write(data)


# ---------------------------------------------------------------- clips --

def encode(picture, out, seconds=2, rate=5):
    from PIL import Image
    with tempfile.TemporaryDirectory() as tmp:
        png = os.path.join(tmp, "frame.png")
        Image.fromarray(picture).save(png)
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-loop", "1", "-framerate", str(rate), "-i", png,
                        "-t", str(seconds), "-c:v", "libx264", "-preset", "veryslow", "-tune", "stillimage",
                        "-crf", "30", "-g", str(seconds * rate), "-pix_fmt", "yuv420p", "-an", out],
                       check=True)


def main():
    # VR180, side by side, said in the container (MP4): eyes of 512x512.
    encode(frame("equirect180", "sbs", 512, 512), "vrmeta_hemi_sbs.mp4")
    add_to_sample_entry("vrmeta_hemi_sbs.mp4", spherical_boxes("half", 2))
    # A whole sphere, top-bottom, said in the container (Matroska): eyes of
    # 1024x512, made in MP4 and copied into Matroska by FFmpeg.
    with tempfile.TemporaryDirectory() as tmp:
        mp4 = os.path.join(tmp, "sphere.mp4")
        encode(frame("equirect360", "tb", 1024, 512), mp4)
        add_to_sample_entry(mp4, spherical_boxes("whole", 1))
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", mp4, "-c", "copy", "vrmeta_sphere_tb.mkv"],
                       check=True)
    # Named only: a 200-degree fisheye pair (as the MKX200 lens films),
    # and a whole sphere, one eye.
    encode(frame("fisheye", "sbs", 512, 512, 200.0), "vrname_lens_MKX200.mp4")
    encode(frame("equirect360", "mono", 1024, 512), "vrname_walk_360.mp4")
    # The same in containers whose headers the player doesn't read.
    for other in ("vrname_walk_360.ts", "vrname_walk_360.avi"):
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", "vrname_walk_360.mp4", "-c", "copy", other], check=True)
    # An ordinary 16:9 picture with "180" in its name: not VR.
    encode(frame("flat", "mono", 640, 360), "notvr_match_180.mp4")


if __name__ == "__main__":
    sys.exit(main())
