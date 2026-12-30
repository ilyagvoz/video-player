# The sound follows the headphones

> **Archived.** This is the text of December 2026, with its measurements. The current
> document is [../sound-output.md](../sound-output.md).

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
Keep it so: on Windows and macOS, naming a device, or taking one
exclusively, would pin the sound to it. (On Linux, PulseAudio 16 moves the
app's stream to a new default output even when its device was named, so the
test below can't catch a named device there.)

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
([ci.md](../ci.md)). To see it on a PC or a Mac: play a film, plug in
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
pace, and the two outputs together may not be silent for more than 1 s.
Then the sound must stay on the new output alone for 1.5 s (2.5 s after
the last move), playing on:

- One break in the sound may count 0.1 s, and all of them together
  0.2 s, once what the machine explains of them is left out (below). A
  break that the machine caused is explained all but a few hundredths of
  a second; a pause, a mute or a reload of the sound output in the player
  leaves more: 0.22-0.28 s for a reload or a 0.25 s pause, and 0.20-0.32 s
  for a mute (it can be caught as the sound comes back), in runs on an
  idle machine, and a 0.15 s pause leaves 0.12 s. A busy machine only
  makes such a break longer. Choppy sound adds up past the 0.2 s.
- By its pitch, the film may be at most 0.35 s behind where it should be
  (where it was plus the time since, by the output's own clock: how much
  sound it has played) and 0.6 s ahead. Normal runs beside
  full CPU load were at most 0.15 s behind; a jump back of 0.5 s is 0.5 s
  behind. A jump back of 0.3 s or less passes.
- Along the sound the output got, with its breaks cut out, the film must
  go on at 0.95 to 1.05 s a second: the slope of its position, by the
  pitch of each quarter second, against where that quarter second lies in
  the sound, fitted to each stretch between two breaks on its own (one
  slope, each stretch its own place). It is judged over the whole hold and
  over its newest stretch of sound as steady as 1.5 s with no break. A
  player playing slow or fast fails here, also one that turns slow late
  in the last hold (below). A hold goes on past its time, for at most 5 s,
  till its sound has such a stretch to judge by.
- A break while the threads that carry the sound waited for a CPU is the
  machine's, not the player's, and those waits are left out: the player's
  `core`, `demux`, `ao` and libpulse threads, and all of the sound server's,
  by the kernel's run-queue wait (`/proc/<pid>/task/<tid>/schedstat`), as
  `tst_big_folder` does for the window's stalls. A wait can explain only
  so much: the 0.1 s of sound queued at the server plays on through the
  start of a stall, so a stall of w s leaves a break of about w - 0.06 s
  to w - 0.1 s, never longer than w - 0.057 s in 48 runs. So each break
  counts less the longest that one of them waited, from 0.3 s before it
  began to 0.1 s after it ended, minus 0.08 s; a film behind its pace,
  less the same share of their waits since. A thread's wait shows in
  schedstat only once it runs again, so a break is held to the 0.1 s only
  once it has ended and those 0.1 s after it are over (till then, to
  0.2 s), and the film's pace is judged only then too. The log names
  every break, what the threads waited meanwhile and what was counted.
  Where schedstat can't be read, breaks count in full.

It judges by the samples the outputs get, not by what the player reports.

It fails when broken on purpose: a stand-in player whose stream may not be
moved (the sound stays on the speakers), and the app changed to jump back
to the start, to pause for 1.5 s, or to mute for 1.5 s just after the
switch, all went red. So did the real app broken from outside through
mpv's IPC (`--extra-mpv-option input-ipc-server=...`) once the sound had
reached the headphones: a jump to the start; an exact jump back of 0.5 s
or 1 s, and mpv's usual (keyframe) jump back of 1 s; a jump ahead of 2 s;
a pause of 0.3, 0.7 or 1.5 s; a mute of 0.7 or 1.5 s; choppy sound (four
or five mutes or pauses of 0.1-0.12 s, 0.3 s apart); one reload of the
sound output; the volume down to 5 %; and a helper that moved the stream
back to the speakers every 50 ms. Since the 0.1 s limit on one break,
a 0.15 s pause fails too (it leaves 0.12 s), and one of 0.08 s fails or
passes by chance (0.08-0.12 s). Before it, one pause of 0.08 or 0.15 s, or one mute
of 0.1 s, passes; two pauses of 0.08 s fail, as each leaves about 0.12 s
of silence. A reload of the sound output at the moment the default
changes, which is what mpv does on Windows and macOS, passes (6 of 6). Choosing `audio-device=pulse/speakers` is no such
break on Linux: PulseAudio moves the stream anyway.

Why the waits are left out: on 13 Dec 2026 main's CI failed here once with
a 0.21 s break just after the switch, and mpv's "Audio device underrun
detected". The switch itself was not the cause: in 29 runs here (20 on two
cores beside four busy loops, 9 beside the window tests as CI runs them)
it left no break at all. mpv 0.37 keeps only 0.1 s of sound queued at
PulseAudio (`pulse-buffer`), so when its threads, or the server's, get no
CPU for longer than that, the sound breaks off: taking both cores from the
test for 0.3 s just after the switch (two real-time busy loops) gave
0.22-0.24 s breaks and that same message, 3 of 3 runs; stopping the app
for 0.2 s before the switch left a 0.11 s break too. That CI run was
starved: its build took 52 s against 27-37 s in the runs around it, and
`tst_big_folder` there measured the window's threads waiting up to 0.65 s
for a CPU. With the waits left out, 0.2, 0.3 and 0.5 s of such
starvation pass (10 of 10), while every break-on-purpose above (a pause of
0.3 s, a mute of 0.7 s, a reload of the sound output, a jump back of 0.5 s
or to the start, choppy sound) still fails, on an idle machine and beside
the four busy loops; a 0.15 s pause passed then (it fails since the
0.1 s limit on one break, below).

Why only the part of a wait past 0.08 s: leaving out the whole wait let
a real fault through when the machine was starved at the same moment. A
pause of 0.35 s with both cores taken for 0.2 s inside it leaves a break
of 0.34-0.36 s, as long as the pause, while the threads waited
0.20-0.22 s; less the whole wait it counted 0.14-0.16 s and passed. A
stall, by contrast, leaves a break shorter than itself (the queue plays
on), so less the wait minus 0.08 s that pause counts 0.21 s or more and
fails (20 of 20 beside the four busy loops; the whole wait left out, it
passed 3 of 3), while starvation alone (0.12-0.8 s) counts at most
0.023 s (0.3 s of it passed 20 of 20 there). Small waits on a busy
machine (0.01-0.05 s) no longer excuse anything, so a frozen player,
which itself waits for no CPU, counts in full: a 0.3 s freeze leaves a
break of 0.20-0.24 s and failed 10 of 10, though by as little as
0.002 s against the 0.2 s limit that every break was then held to.

Why one break may count only 0.1 s: a pause of 0.3 s with both cores
taken for 0.2 s inside it still passed 30 of 50 times on main beside
the four busy loops, counting 0.14-0.20 s against that 0.2 s. A wait explains only the part of a pause it lies in, so such a
pause counts most of its length less the wait, while starvation alone is
explained all but a few hundredths of a second. So one break may now
count 0.1 s, and all breaks together still 0.2 s (choppy sound). Beside
the four busy loops, on the test's two cores:

| Run | Runs | Result | Most that one break counted |
|---|---|---|---|
| Pause 0.3 s, both cores taken for 0.2 s from 0.075 s in | 20 | fail 20 | 0.18-0.21 s |
| The same, the test's own process on other cores | 5 | fail 5 | 0.19-0.21 s |
| The same, taken from 0.15 s in | 5 | fail 5 | 0.23-0.25 s |
| Pause 0.5 s, taken for 0.35 s inside | 3 | fail 3 | 0.24-0.26 s |
| Freeze 0.3 s; pause 0.3 s; pause 0.15 s; mute 0.3 or 0.7 s | 5, 3, 3, 3+3 | all fail | 0.15-0.32 s |
| Jump back 0.5 or 1 s, ahead 2 s | 3+3, 2, 2 | all fail | (the pace check) |
| Starved 0.3 s, nothing else wrong | 20 | pass 20 | 0.041 s |
| The same, four copies of the test at once | 12 | pass 12 | 0.043 s |
| Starved 0.3 or 0.5 s, the test's own process not starved | 8+8 | pass 16 | 0.021 s |
| Nothing wrong; four copies at once | 20+20 | pass 40 | no break |

One case sits near the line: both cores taken from the very moment of a
0.3 s pause failed 3 of 5. The player can't take the pause while it gets
no CPU, so that is a stall of 0.2 s and then a pause of about 0.1 s, and
counted 0.08-0.21 s.

Two more changes came with it, each a false failure found while testing
this (both failed on main too): a thread's wait for a CPU shows in
schedstat only once it runs again, and when the sound server itself gets
no CPU, the outputs' recordings stop growing (it renders what it missed
once it runs). So with the test's own process not starved, a 0.5 s
starvation made the film look 0.4 s behind with no wait seen yet (main
failed 3 of 3; now 8 of 8 pass). A break is therefore held to the 0.1 s
only once it has ended and the 0.1 s after it are over, and the film's
pace is judged then too, by the output's own clock: how much sound it
has played, not the wall clock.

Why the pace along the sound: a player playing 20 % slow (mpv's `speed`
0.8, which keeps the pitch, set once the sound reached the headphones)
passed 6 runs in 13 before it. Each hold judged the film's place against
the clock from where it was when the hold began, and 20 % slow over a
hold of 1.5 s is 0.3 s behind, under the 0.35 s allowed. Judging the
place across the whole run instead would have to forgive every break
that a starved machine leaves, all of them added up, and the film's
place across each move too. The pace along the sound needs neither: a
break, whoever caused it, is cut out, and a machine short of CPU makes
breaks, not slower or faster sound. Each hold's sound, breaks cut out, is
read a quarter second at a time in steps of 50 ms (none across a cut),
and the slope of the film's place against where in that sound it was is
the pace.

The first version of it (#338) fitted that slope across the breaks, with
a lower limit of 0.93 alone. A starved machine's break can lose some of
the film's sound, so the film is further on after it: across a break the
fit read as fast as 2.0 with nothing wrong, so there could be no upper
limit, and a player 20 % fast passed every run; and a 10 % slow player
starved in the same hold read 1.00-1.06 there. Fitted to each stretch
between two breaks on its own, the jump across a break counts for
nothing. A player that turned 10 % slow 0.3 s into the last hold read
0.94-0.97 over that hold, as its first part was still at full speed, and
no hold came after it. So the newest stretch is judged too, and the last
hold lasts 2.5 s, so that stretch is slow throughout. It is 1.5 s, not
less: mpv's time-stretching, which keeps the pitch at 0.9x, makes the
pitch jitter, and 0.75 s stretches of a 0.9x player read 0.78-0.97,
1.5 s ones 0.88-0.92. With breaks in it, the stretch reaches back until it
holds as much to go by as 1.5 s of unbroken sound.

Beside the four busy loops on the test's two cores (or, "split", the
test's own process on the other two), the change planted 0.3 s after the
sound reached the headphones unless named:

| Run | Runs | Result | Pace read (whole hold; newest 1.5 s) |
|---|---|---|---|
| Nothing wrong; split | 20; 10 | pass all | 0.988-1.016; 0.985-1.016 |
| Cores taken for 0.5, 1.0, 1.5, 2.0 s | 10, 20, 10, 10 | pass all | 0.987-1.017; 0.986-1.019 |
| Cores taken for 1.0 s in the last hold; 0.5 s, 1 s into it; 1.0 s split | 10; 10; 5 | pass all | 0.984-1.017; 0.984-1.017 |
| 1.2x; from 0.3 s into the last hold | 20; 10 | fail all | 1.095-1.122; 1.165-1.174 and 1.184-1.206 |
| 1.1x | 5 | fail 5 | 1.041-1.106 |
| 0.9x from 0.3 s into the last hold | 20 | fail 20 | 0.909-0.923; 0.881-0.910 |
| 0.9x from 1.0 s into the last hold | 10 | fail 10 | 0.958-0.963; 0.900-0.924 |
| 0.9x with the cores taken for 0.5 s in the same hold | 10 | fail 10, in that hold | 0.892-0.914 |
| 0.9x; 0.8x | 5; 5 | fail all | 0.939-0.962; 0.872-0.888 |

The faults the test failed before still fail (5 runs each, beside the
busy loops): a pause of 0.3 s, also with the cores taken for 0.2 s inside
it; a freeze of 0.3 s; a mute of 0.15 s; an exact jump back or ahead of
1 s; 1.5x. Choppy sound (three 60 ms pauses, 0.3 s apart) failed 4 of 5,
as before. Main's test, the same evening, passed 1.2x and 0.9x from
0.3 s into the last hold, 3 of 3 each.

Each part is needed. From #338: with the breaks left in the sound, not
cut out, cores taken for 0.5 s read 0.61-0.65 and failed 5 of 5 with
nothing wrong; and with the hold ending at its 1.5 s whatever sound it
had, cores taken for 1.0 s left 0.64-0.68 s of sound, too little to
judge, and failed 5 of 5. Main's test then let 0.8x through 3 runs in 5.
From this change, by the same runs' sound read again: fitted across the
breaks, cores taken for 1.0 s read up to 1.23, for 2.0 s up to 2.0;
judged over the newest 1.0 s with the last hold 1.5 s long, healthy and
starved runs read 0.965-1.035 and 0.9x from 0.3 s into the last hold up
to 0.947, too close; and with the last hold 2.0 s long, 0.9x from 1.0 s
into it read 0.958-0.969 over the newest 1.5 s, and passed.

Holds with the cores taken for 2.0 s went on to about 4.0 s (4.01-4.03 s
in 3 runs), till their sound had 1.5 s of steady sound; the test takes
about 9 s on an idle machine, 1.1 s more than before (9.1 s against 8.0 s,
3 runs each), most of it the last hold's extra second.

Still let through: a player that turns 10 % slow later than about 1.2 s
into the last hold (the newest stretch is then partly at full speed), and
one 5 % slow or fast or less, which reads inside 0.95-1.05; healthy runs
read 0.984-1.019, so the band can't be much narrower with mpv's pitch
jitter. A 0.15 s freeze still passes, as on main: it leaves a break of
about 0.05 s, which starvation alone can leave too (up to 0.043 s
counted).

A deeper queue at the server (`pulse-buffer=500`) also rides out a 0.4 s
stall, but makes a volume change take 0.55 s to be heard instead of
0.15 s, as mpv's volume works on the sound before the queue; the app keeps
mpv's 0.1 s. It's Linux only either way: Windows and macOS don't use
PulseAudio.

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
- The test passes the app `--mpv-option ao=pulse`, so libmpv opens its
  PulseAudio output straight away. Left to choose, it tries PipeWire first,
  finds no server, and falls back to PulseAudio; on Ubuntu 26.04's libmpv
  (mpv 0.41 with PipeWire 1.6) that giving-up can freeze the engine for
  good, about once in 60 opens on a busy machine (fixed in mpv 0.42 by
  commit 1a78f9f, which the Windows and Mac builds have). The app itself
  still names no output; only the test does. Any other Linux rig that plays
  real sound against its own PulseAudio server should pass the same option.

It needs `pulseaudio` and `pulseaudio-utils` and a display; without them it
reports itself skipped. CI's package list ([ci.md](../ci.md)) installs both,
so it runs on GitHub.
