# Walking a messy folder through the real player

A check by hand of the owner's first must-have: drop a whole folder (or a
bunch of files) on the player, and it plays them as a list. Unlike the unit
tests (`tst_big_folder`, `tst_mixed_folder`, `tst_odd_names`, `tst_playlist`),
it drives the real, built app on an X display: a real drag and drop, real
keys, real decoding and drawing, and it times what a person would see.

| File | What it does |
|---|---|
| `make_messy_folder.py` | Makes a folder like a real Downloads folder: about 380 files, folders 2-3 deep, video and sound in ~30 containers/codecs, names with spaces, emoji, Cyrillic, CJK, Arabic, copies of the repository's test clips, files that can't play (zero bytes, cut short, random bytes, text named `.mp4`), things that aren't media (`.txt`, `.jpg`, `.nfo`, `.srt`, `.lnk`, `.exe`, `.part`, `desktop.ini`, ...), and a 3.4 GB hour-long 1080p film. About a minute on 4 cores. `--small` makes ~110 files in 10 s; `--no-big` leaves the big film out. It replaces only a folder it made itself (marked by `.made-by-make_messy_folder`) or an empty one, and stops with an error on any other. |
| `drag_source.cpp` | A small Qt window that starts a drag of the files listed in a text file, as a file manager does. |
| `walk.py` | Starts Xvfb, openbox, a stand-in sound server if asked (`--sound`, below) and the player; drags the folder (or `--files LIST`) onto the player with xdotool; times the first picture and the list's fill; presses N through the list, then lets the last `--auto-advance` files play out; checks the order (biggest file first, then folder and name) and that nothing but media played; notes any step over `--stall` seconds, and memory along the way. `--cores 0,1 --load` runs the player on two cores that are busy with other work. `--rounds N` drops and walks N times in one run of the player (memory that keeps growing is a leak). |

## Running it (Linux, or a cloud session)

```sh
# Packages: those of APT_PACKAGES in .github/workflows/ci.yml, and
sudo apt-get install xdotool x11-utils
cmake -S . -B build-rel -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build-rel --target VideoPlayer
g++ -O1 -fPIC -std=c++17 -o /tmp/drag_source tests/tools/folder_walk/drag_source.cpp \
    $(pkg-config --cflags --libs Qt6Widgets)
python3 tests/tools/folder_walk/make_messy_folder.py /tmp/messy
python3 tests/tools/folder_walk/walk.py --app build-rel/bin/VideoPlayer \
    --folder /tmp/messy --drag-source /tmp/drag_source --json /tmp/walk.json
```

A full walk of the 349 files takes about 2 minutes; it prints a summary and
exits 1 if a check failed. The timing log and error output of the player are
kept beside the JSON (`.startup.log`, `.stderr.log`).

## Sound

By default the player plays to the machine's own sound device
(`--sound system`). A cloud container has none: videos then play without
sound, and a file with only sound says "Can't play ...: the sound device
could not be opened" and the list moves on (a check of that path too). Two
stand-ins let sound files play, and each misleads in its own way in a
container, so their times are not the player's:

- `--sound pulse-null`: PulseAudio with a null sink. Its clock stands still
  for about 2 s as a file with sound starts (plain `mpv` does the same; a
  try with smaller fragments in `daemon.conf` didn't help), so pictures
  start late.
- `--sound alsa-null`: ALSA's null device. It has no clock: a sound file
  ends the moment it starts, and the list moves on under the walk's keys.

On a desktop, `system` uses the real sound device, and its times hold.

## Why it is not part of CI

The owner's rule: a workflow run stays within 4 minutes in all. CI already
takes about 2.5-3 minutes; this walk adds 1-2 minutes even trimmed (the
folder, xdotool, the drag source, the walk), and its times on a shared
runner say little. What it checks in logic (order, what is left out, bad
files, folders read in the background) runs in CI already through the unit
tests named above; this walk is for timing and for the whole app together,
before a release or after a change to opening, the list or playback.

What a walk found becomes a unit test where it can: its first runs found
the player crashing on Next from one HDR10 clip without colour tags to
another with Ubuntu's mpv 0.37 (`docs/hdr.md`); `tst_player`'s
`untaggedHdrColoursLeftToAnMpvThatRefusesThem` now keeps that in CI.
