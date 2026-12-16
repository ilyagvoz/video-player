# An evening of use: the long-playlist soak

`soak.py` plays a long mixed playlist through the real, running player the
way a person does over an evening, and checks at every file change that
nothing drifts, grows or gets stuck. It is run by hand (Linux, or a cloud
session): a few hundred switches take 15-60 minutes, far past CI's 4-minute
budget. CI runs only its verdict's own test (`soak_test.py`, a fraction of a
second), so the rules that judge a run can't quietly weaken.

## What a run does

The player starts on a folder of the format check's sample clips (about 180
files, 1-6 s each: 110 videos of every size and shape, 64 sound-only files, a few
damaged ones it must skip), with settings of its own, so the shipped
defaults hold: **Keep my size** (the window keeps the size the person gave
it; the video scales into it). Then, file after file:

- most files play to their end and the next starts by itself;
- N (Next) on every 5th, B (Previous) now and then, seeks forward and back,
  Space to pause and play again, Ctrl+Down/Ctrl+Up for the volume;
- W (Fit) at switches 40, 130 and 230 (`--fit-at`), one resize of the window
  by hand at 85 (`--resize-at`), and one folder dropped on the window half
  way ("Play now", through the X server's own drag and drop, `--drop-at`);
- when the list ends, the folder is opened again from outside, as a second
  double-click does, until `--switches` file changes have been seen;
- at the end, Ctrl+Q, and a fresh start, which must come back at the last
  size.

At each switch it writes one line to `OUT/switches.jsonl`: what started it,
how long until the new file played (mpv's playback restart, read through
mpv's IPC inside the app), the window's size, and the player's memory (RSS),
open files and threads. Every 5th video, the app's own picture grab
(`--test-hooks`) must not be black.

It lists in `OUT/faults.json`, and exits 1 for, any of:

| Kind | When |
|---|---|
| `size` | With Keep my size, the window isn't the size the person last gave it (their resize or a Fit), 1 px of slack; or a restart doesn't bring it back. |
| `stuck` | No next file within `--limit` (5 s) of a file's end, a key or the drop; playback that stops before the list's last file (by the player's own `Playing N/M` line); a file that starts but never plays; Space that doesn't pause; a quit over 5 s. |
| `picture` | A playing video whose picture is black three grabs running (a grab overlapped by a file change is taken again: mpv draws nothing for a moment between files). |
| `growth` | Memory, on runs of 300 switches or more: over the last half it still rises by more than 0.75 MB a switch, and by more than half that in each of its two quarters (a steady climb, not one step up). Open files or threads, on runs of 100 or more: the last quarter's highest is over the first quarter's by more than 4. A shorter run says `NOT JUDGED` on stderr, in `OUT/steps.log` and under `not_judged` in `OUT/summary.json`: that is no pass. |
| `slow` | For the files met in both halves of the run (10 at least), the median switch to each, after the file before it ended by itself, is later over twice its first time plus 200 ms. |

## Running it

```sh
# Packages: APT_PACKAGES of .github/workflows/ci.yml, and
sudo apt-get install xdotool x11-utils ffmpeg python3-pil
cmake -S . -B build-rel -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo && ninja -C build-rel VideoPlayer
g++ -O1 -fPIC -std=c++17 -o /tmp/drag_source tests/tools/folder_walk/drag_source.cpp \
    $(pkg-config --cflags --libs Qt6Widgets)
python3 tests/formats/generate_clips.py /tmp/soak/clips          # ~2 min
python3 tests/soak/soak.py --make-drop-folder /tmp/soak/drop      # 24 bigger clips, ~1 min
python3 tests/soak/soak.py --app build-rel/bin/VideoPlayer --clips /tmp/soak/clips \
    --drop-folder /tmp/soak/drop --drag-source /tmp/drag_source --switches 330 --out /tmp/soak/run
```

It starts its own X display (Xvfb, with openbox) and a stand-in sound card
(PulseAudio's null sink), so it needs no screen and leaves the desktop
alone. `--app-env VP_MPV_LOG=v` passes a setting to the player (here: mpv's
full log, in `OUT/player-stderr.log`). `OUT/steps.log` notes each Fit,
resize and fault as it happens; `OUT/summary.json` has the numbers.

## Reading a run

- Memory rises in steps over the first few hundred switches and then
  levels off (here from about 250 MB to about 690 MB by switch 500, then
  670-700 MB to switch 1,000): FFmpeg's
  frame pools and the drawing buffers grow to fit the biggest picture and
  the biggest window met, and glibc keeps freed memory for reuse. A Fit to
  a bigger window part way raises the level once. That climb can be
  steeper than a leak: one clean run gained 3.5 MB a switch over its first
  90, while a planted leak of 3 MB a file gained about 3. So memory is
  judged only from 300 switches on, by the median slope between pairs of
  points of the last half (one step up moves few of those, a leak moves
  them all). Clean runs of 300-1,000 switches stayed at or under 0.54 MB a
  switch there; planted leaks of 1 and 3 MB a file read 1.23-1.33 and
  3.03-3.13. A
  leak under about 0.75 MB a file passes: for that, run longer and look
  for a level that never settles.
- Switch times depend on the files: a sound-only file after a video, or a
  video after one, reopens the sound output or the picture (about 0.3 s
  here); an 8 kHz MP3 about 1 s. The list plays biggest first, so the
  sound-only files come last: the slow verdict compares each file with
  itself, early and late, not one stretch of the list with another.
- Under the null sink each file's clock stays at 0:00 for about 2 s while
  mpv opens the sound output: the stand-in, not the player, as the same app
  and files start the clock in 0.2 s with `--mpv-option ao=null`. Don't
  read real-time playback from these runs. (Measured when mpv still tried
  PipeWire before PulseAudio; the soak now passes `--mpv-option ao=pulse`,
  since on Ubuntu 26.04's libmpv that try can freeze the player for good:
  docs/sound-output.md.)

## Under Wine (the Windows build)

The same evening runs against the Windows build, installed in a Wine prefix
by `scripts/wine/build-and-test.sh` (`--phases install` is enough), with
`--wine`:

```sh
W=build-wine   # the build script's work folder
$W/deps/llvm-mingw-*/bin/x86_64-w64-mingw32-clang -O1 -o /tmp/wine_helper.exe \
    tests/soak/wine_helper.c -lws2_32 -lpsapi
export WINEPREFIX=$W/wineprefix WINEARCH=win64 WINEDEBUG=-all \
    WINEDLLOVERRIDES="mscoree,mshtml=" FONTCONFIG_FILE=$W/fontconfig/fonts.conf
python3 tests/soak/soak.py --wine --wine-helper /tmp/wine_helper.exe \
    --app "$W/wineprefix/drive_c/vp-test/Video Player/VideoPlayer.exe" --clips $W/clips \
    --drop-folder /tmp/soak/drop --drag-source /tmp/drag_source --switches 330 --out /tmp/soak/wine
```

What differs from a Linux run:

- **mpv's IPC** is a Windows named pipe, which Linux programs can't open.
  `wine_helper.exe bridge` (run under Wine by the soak) relays it to a TCP
  port on 127.0.0.1.
- **Handles.** Wine 9.0 answers 0 to `GetProcessHandleCount`, 0 for private
  bytes, and 0 GDI and USER objects, for any process. `wine_helper.exe
  probe` counts the player's handles from the system's handle table
  instead, which Wine's server keeps right (a test program holding 5,000
  more events read exactly 5,000 more). They are judged as memory is: a
  fault when they still rise by more than 0.25 a switch over the last half
  of a run of 100 switches or more (one handle kept from every fourth file),
  and by half of that in each of its quarters. GDI and USER objects can't
  be read under Wine.
- **Memory and threads** are the Wine process's, from `/proc`, as on Linux.
  Wine's own "pagefile" figure is its anonymous memory (`RssAnon`): a test
  program holding 50 MB more read 51 MB more.
- **Open files are not judged under Wine:** the Wine process holds 4
  descriptors for each thread and about 20 more (Wine's channels to its
  server), so they follow the threads. A 330-switch run read 4 x threads +
  20 in 319 of 330 rows, and the Linux rule called that run's late decoder
  threads a rise in open files.
- **The list's end.** The player's "Playing N/M" lines reach no file under
  Wine (not with `QT_FORCE_STDERR_LOGGING` nor Wine's `debugstr` channel),
  so when playback stops the soak presses Next, which starts nothing at the
  list's last file. A file that starts counts as a player stuck mid-list.
- **Sound** goes through Windows' own output, which Wine hands to the
  stand-in PulseAudio; mpv's log goes to `OUT/mpv.log`.

- **Slower opens.** Under Wine a file opens in about 0.2-0.5 s, so an N
  pressed as a short file ends lands more often while the list is already
  moving on by itself, which the player counts as that same move
  (`MainWindow::playNext()`). Such a switch is timed from the file's end
  and marked `end, N pressed as the list moved on` (before, it was timed
  from the key and ran on to the end of the next file: up to 4.5 s).

Measured on the Windows build of ba74e57 (16 December 2026, Wine 9.0,
Qt 6.10.1, the installers' libmpv): 330 and 1,000 switches with Keep my
size found no fault: the window kept the person's size at every switch and
after a restart, nothing stuck, 124 picture grabs all showed a picture.
Memory rose from about 440 MB and levelled off at 860-870 MB (means of
each 100 switches over the last 300; 0.1 MB a switch over the last half),
handles stayed at 137-158, threads at 19-32. Both runs are in
`measured_runs.json` (`wine_clean_330`, `wine_clean_1000`).

`--auto-fit` starts with "Fit Every Video Automatically" turned on: then a
video may size the window, and each Fit pressed on a playing video must
change nothing. `--plant-auto-fit` turns it on but judges by Keep my size,
to see the size rule fire (under Wine: 17 size faults in 40 switches).

## Does it catch faults?

Faults were planted in local builds and the soak run on them: Fit forced
on at every file (`size`, 15 faults in 50 switches), the end of a file
ignored after the 40th (`stuck`, 29 in 50), and 1 MB or 3 MB kept from
every file opened (`growth`, at every length from 300 switches; a
120-switch run of the 3 MB leak says memory was not judged).
`soak_test.py` holds the verdict to those runs and to four clean ones
(`measured_runs.json`) at every length from 100 switches, to leaks of
0.8-1.9 MB a switch added to the clean 1,000, and to one late step up of
250 MB, which must pass.
