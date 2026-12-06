# Long-play run

Plays the real app for about an hour the way a person would, on Linux under
Xvfb and openbox, and watches it for crashes, stalls, a hung window, leaks and
leftover processes. It is a local tool: it is not run in CI (an hour is far
over the CI time limit).

What it does, every 8-25 s, in a seeded random order: seek keys (5 s, 30 s),
clicks on the seek bar, volume keys and the mouse wheel, mute, next/previous,
Fit (key and button), window resizes, full screen in and out; and every few
minutes a bigger step: the Open Folder dialog, real drag-and-drop of files and
folders on either half of the drop zone, Clear with and without Undo, and
seeking to just before a file's end to play into the next one. Halfway it
quits and starts again (the size must come back, the quit must be clean).

What it checks:

- each action had its effect (the time moved by the right amount, the volume
  by 5, Fit gave the video's shape, the size held across file changes, Undo
  came back at the same file and time, a drop started or queued its files);
- once a second, over mpv's IPC (read-only): a stall, playing but the time
  frozen for 6 s, or waiting for data for 10 s;
- every minute, two pictures 1.5 s apart through the app's `--test-hooks`
  grab: a frozen or black picture while a video plays, and how long the UI
  thread took to answer;
- every 30 s: resident memory, peak memory, threads, open files, CPU time and
  child processes (`samples.csv`);
- on quit: exit code, time to exit, and no process left behind.

## Run it

```sh
sudo apt-get install qt6-base-dev libqt6opengl6-dev libgl-dev libmpv-dev ninja-build \
    xvfb openbox xdotool x11-utils imagemagick ffmpeg python3-pil
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo && cmake --build build
g++ -O1 -fPIC tests/soak/dragsrc.cpp -o tests/soak/dragsrc $(pkg-config --cflags --libs Qt6Widgets)
tests/soak/make_media.sh ~/soak-media
Xvfb :77 -screen 0 1920x1080x24 & DISPLAY=:77 openbox --sm-disable &
export DISPLAY=:77
python3 -I tests/soak/soak.py --app build/bin/VideoPlayer --media ~/soak-media --out ~/soak-out --selftest
python3 -I tests/soak/soak.py --app build/bin/VideoPlayer --media ~/soak-media --out ~/soak-out --minutes 55
```

`--selftest` first: it feeds a file through a pipe that stops for 20 s,
freezes the app for 12 s and plays a still picture, and should report one
fault for each. Then a real run reports nothing it shouldn't.

Results are in the out folder: `events.jsonl` (every action, check and
`FAULT`), `samples.csv`, the app's own log per start, and screenshots of each
fault. `--leakloop N` makes N fast passes through 100 files (N every 1.1 s,
then 4K, then a 720p file) and prints the memory after each pass.

Software OpenGL (llvmpipe) is slow for 4K: expect high CPU use and an
occasional "Audio/Video desynchronisation" warning from mpv there; sound goes
to `ao=null`.
