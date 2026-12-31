# The sound follows the headphones

When headphones, a speaker or a TV are plugged in while a film or song plays, the
sound moves to them. When they are unplugged, it moves back. The film plays on
from where it was. The app does nothing special for this: the system chooses the
output, and libmpv follows the system's default.

## The rule

**The app never names a sound device.** It sets no `audio-device` (mpv's default
is `auto`), no `audio-exclusive` and no `audio-spdif`. Keep it so: on Windows and
macOS, naming a device or taking one exclusively would pin the sound to it.
(`src/player/MpvPlayer.cpp` sets only `audio-client-name`, and `ao=null` for the
headless player that tests use.)

## What each system does

| System | How the sound moves | Checked |
|---|---|---|
| Windows (WASAPI) | mpv watches Windows' default output, and reloads its sound output on the new device when it changes. Expect a short break in the sound. | By reading mpv's code (`ao_wasapi_changenotify.c`) at the commit of the pinned build |
| macOS (Core Audio) | mpv listens for changes of the default output and reloads its sound output there. Expect a short break. | By reading mpv's code (`ao_coreaudio.c`). This came with mpv 0.42.0; the version built for the .dmg is newer. |
| Linux, PulseAudio | The sound server moves the app's stream itself, with no gap to hear. | By `sound_follows_output`, with the real app. Desktops on PipeWire were not tried. |

An mpv older than 0.42 on a Mac, such as an old Homebrew one in a development
build, keeps the sound on the device that it started on.

Which output is the default is the system's choice. Where the system doesn't
switch, the app doesn't either.

## The test

`tests/sound/sound_follows_output_test.py` (ctest `sound_follows_output`, about
9 s, on Linux) runs the real app on a PulseAudio server of the test's own, with
two outputs that only count what they get. It plays `tests/data/chirp_30s.mp4`,
whose pitch rises 40 Hz a second, so the pitch says where in the film the sound
is from. "Headphones" become the default output, and are then removed. After each
move:

- the samples must arrive on the new output within 4 s, and stop on the old one;
- both outputs together may not be silent for more than 1 s;
- the sound must then stay there and play on: one break may count 0.1 s, all
  breaks together 0.2 s;
- the film may be at most 0.35 s behind its place and 0.6 s ahead, and must go
  on at 0.95 to 1.05 s a second.

A break while the threads that carry the sound waited for a CPU is the machine's,
not the player's. Those waits are read from the kernel (`schedstat`) and left out,
less 0.08 s, which is what the queued sound covers. The limits, and the
pauses, freezes, jumps and speed changes they were tried on, are in
[archive/sound-output.md](archive/sound-output.md).

It needs `pulseaudio`, `pulseaudio-utils` and a display, and reports itself
skipped without them. CI installs both.

Any other Linux test that plays real sound against its own PulseAudio server
should do as this one does:

- pass the app `--mpv-option ao=pulse`: left to choose, mpv before 0.42 tries
  PipeWire first, and giving that up can freeze it;
- make a stand-in microphone the default input, or PulseAudio moves the test's
  own recordings along with the output;
- let the second output exist from the start: a new null output gives its first
  samples only after about 2 s.
