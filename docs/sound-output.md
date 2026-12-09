# The sound follows the headphones

When headphones (or a speaker, a TV, Bluetooth headphones) are plugged in
while a film or song plays, the sound moves to them; when they are unplugged,
it moves back to the speakers. The film plays on from where it was: no
restart, no stall, no lasting silence. The app does nothing special for this:
it leaves the choice of output to the system, and libmpv follows the
system's default output on each of the three systems.

## The rule

The app never names a sound device. It sets no `audio-device` (mpv's default
is `auto`: the system's default output), no `audio-exclusive` and no
`audio-spdif`, so libmpv plays to whatever the system's default output is
now, and follows it when it changes. (`src/player/MpvPlayer.cpp` sets only
`ao=null` for the headless player that tests use, and `audio-client-name`.)
Keep it so: naming a device, or taking one exclusively, would pin the sound
to it.

## What each system does

| System | How the sound moves | Checked how |
|---|---|---|
| Linux, PulseAudio | The sound server moves the app's stream to the new default output itself; mpv's stream doesn't notice. The film plays on with no gap that a 1/4 s look can see. | Run: `sound_follows_output` (below), with the real app, on PulseAudio 16.1 and Ubuntu 24.04's libmpv (mpv 0.37). Desktops on PipeWire (Ubuntu's default since 22.10), where mpv uses its PipeWire output first, were not tried |
| Windows (WASAPI) | mpv watches Windows' default output (`IMMNotificationClient::OnDefaultDeviceChanged`, role "multimedia"). When it changes, and no device was named, mpv reloads its sound output on the new device and goes on; a removed device does the same. Expect a short break in the sound at the switch, not measured. | Read only: mpv's `audio/out/ao_wasapi_changenotify.c` at the commit of the pinned Windows build (`scripts/ci/get-libmpv-windows.ps1`) |
| macOS (Core Audio) | mpv listens for changes of the system's default output and of the device list. On a change it picks the default again, and if that is another device it reloads its sound output there. This reload came with mpv 0.42.0 (mpv commit 76f198a9d, October 2026); before it, mpv only updated its latency and stayed on the old device. Expect a short break at the switch, not measured. | Read only: mpv's `audio/out/ao_coreaudio.c` and `ao_coreaudio_utils.c` at v0.42.0, the version `packaging/macos/build-libmpv.sh` builds |

So the Mac kit must stay on mpv 0.42.0 or newer for this: an older libmpv
(a Homebrew mpv older than 0.42 in a development build, say) keeps the sound
on the device it started on.

On Windows and macOS this has not been run, only read: there is no Windows
or Mac machine here, and GitHub's are not used for this repository
([ci.md](ci.md)). To see it on a PC or a Mac: play a film, plug in
headphones (or pick another output in the system's sound settings), and
listen; then unplug them.

Which output is the default is the system's choice: macOS and Windows
usually make newly plugged headphones the default on their own, though some
PC sound drivers ask first (from their usual behaviour, not checked here).
Where the system doesn't switch, the app doesn't either.

## The test

`tests/sound/sound_follows_output_test.py` (ctest `sound_follows_output`,
about 8 s) runs the real app on a sound server of the test's own:
PulseAudio with two "null" outputs, which only count the samples they get,
and a stand-in microphone as default input. It plays
`tests/data/chirp_30s.mp4`, a film whose sound rises in pitch 40 Hz each
second, so the pitch on an output says where in the film the sound is from.

1. The film plays on "speakers".
2. "headphones" become the default output (plugged in): the samples must
   arrive there within 4 s and stop on the speakers.
3. "headphones" are removed (unplugged): the samples must come back to the
   speakers.

After each move the film must have gone on from where it was, at its own
pace (a restart or a stall fails it), the sound must stay on the new output
alone for 1.5 s, and the two outputs together may not be silent for more
than 1 s. It judges by the samples the outputs get, not by what the player
reports.

It fails when broken on purpose: a stand-in player whose stream may not be
moved (the sound stays on the speakers), and the app changed to jump back
to the start, to pause for 1.5 s, or to mute for 1.5 s just after the
switch, all went red.

Details of the set-up, learned the hard way:

- The headphones' output exists from the start, unused; plugging in is its
  becoming the default. A newly made null output delivers its first samples
  only after about 2 s, which would stall a stream moved onto it, a hold-up
  that real headphones don't have.
- A stand-in microphone is the default input. Otherwise PulseAudio's default
  input is the default output's monitor, and the test's own recordings of
  the outputs would move with it.
- The app is pointed at the test's server alone (its own runtime folder and
  `PULSE_SERVER`, and a `PIPEWIRE_REMOTE` that doesn't exist), so a
  desktop's PipeWire or PulseAudio is neither used nor touched.

It needs `pulseaudio` and `pulseaudio-utils` and a display; without them it
reports itself skipped. CI's package list ([ci.md](ci.md)) has neither, so on
GitHub it is skipped for now.
