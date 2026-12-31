# How fast the player opens

> **Archived.** This is the text of December 2026, with its measurements. The current
> document is [../startup-time.md](../startup-time.md).

Measured on 10 December 2026: from the moment a file is opened as a
double-click opens it (the app started with the file as its argument) to
the file's first picture on screen; and from a big folder dropped on the
window to its first file playing.

**In short:** on Linux a double-clicked file now shows its first picture
about 0.46 s after the click when the app's files are in the disk cache
(0.57 s before), and 0.51-0.55 s on a cold start (0.71-0.78 s before). Of
the old time, 0.3 s was a wait that did nothing: the app held a
double-clicked file for 0.3 s after its window was up, in case Explorer was
still starting the app for other selected files. That wait now counts from
the app's start (below). A dropped folder of 2,000 files has its first file
asked for 0.04 s after the drop. Nothing else before the first picture is
slow for no reason.

**Since (same day):** the file is also opened, and its first picture
decoded, while that wait runs, out of sight; it shows the moment the wait
ends, about 0.09 s sooner again warm (0.39 s) and 0.13 s sooner cold
(0.64 s). Several files selected together still play as one list in name
order, and nothing of another file shows or sounds first ("Opening the file
while the wait runs", below).

**16 December:** a file double-clicked into a window that is open and
empty is opened ahead during the same wait too, so its picture shows as the
wait ends: 0.08-0.2 s sooner on Linux (warm), about 0.3 s sooner under
Wine ("A file double-clicked into an open, empty window", below). Measured
again, nothing else was slow for no reason.

## The numbers

Medians, in milliseconds from the start of the program to the first picture
drawn in the window (`picture on screen`). Linux: 9 runs warm, 5 cold
(the system's file cache emptied before each run, and no remembered window
size); Windows build under Wine: 7 runs warm, 3 cold. A 4-core cloud
machine, an X server with no graphics card (Xvfb, software OpenGL), sound
going to PulseAudio.

| Opened | Linux warm, before → after | Linux cold | Wine warm | Wine cold |
|---|---|---|---|---|
| Small clip (10 s, 640×360, 1 MB) | 570 → 460 | 777 → 513 | 2211 → 1772 | 2083 → 2045 |
| Film, 2 h 1080p H.264 MP4, 5.5 GB (index at the end) | 601 → 476 | 708 → 539 | 2297 → 1814 | 2270 → 2205 |
| Film, 20 min 4K H.264 MKV, 3 GB | 588 → 502 | 777 → 553 | 2280 → 1761 | 2254 → 2297 |
| Folder of 300 clips | 588 → 463 | 718 → 512 | 2159 → 1874 | 2108 → 1744 |
| A file in a folder of 3,000 (its folder fills the list) | 595 before | | | |

Dropped on an open window (tst_big_folder, VP_BIG_FOLDER_REPORT=1, Release
build): a folder of 2,000 files in subfolders with 1,862 other entries is in
the list 21 ms after the drop, and its first file is asked for 36 ms after
it; its picture follows about 0.1 s later, as for any file (below). The
window never stopped answering for more than 57 ms.

### Which numbers to trust

- **Linux, relative and absolute:** trustworthy for this machine. A real
  graphics card draws the first picture faster than the software OpenGL here
  (`mpv: first picture ready` is 60-120 ms after the file opened, most of
  it decoding and drawing on the CPU).
- **Wine:** only the differences between steps are worth reading, and only
  where Wine adds nothing. Wine takes 0.7-0.9 s before the app's own code
  runs (`Qt started`), and its mpv spends about 0.23 s trying hardware
  decoders that Wine doesn't have (`d3d11va-copy`, then `dxva2-copy`, in
  mpv's log). Neither happens on a real Windows PC. The batch wait (0.3 s
  before, 0.1 s after, since Wine's window is up 1.2-1.5 s after the start)
  is the same code there as on Windows. The cold Wine runs vary by ±0.2 s;
  3 runs don't separate before from after end to end.
- **Real Windows and Mac:** not measured. The guide's PC and Mac checks can
  time them (`VP_STARTUP_LOG`, below).

## What takes the time

Linux, warm, the small clip, after the change (median ms since the program
started):

| Step (as the log names it) | ms | What happens |
|---|---|---|
| `Qt started` | 54 | the system loads the program and its libraries; Qt starts |
| `single-instance check done` | 57 | is the app already open? (it would take the file) |
| `mpv initialized` | 63 | mpv started (6 ms) |
| `window made (mpv started)` | 80 | the window and its controls |
| `OpenGL ready`, `video surface ready`, `window shown` | 157-165 | the window shown, OpenGL started, mpv's renderer made |
| `files from outside wait for the rest of their batch` | 165 | the wait for other selected files begins |
| `batch complete`, `open` | 353 | ... and ends (0.3 s after main()) |
| `files looked at` | 353 | the file's folder read, to fill the list (sorted biggest first) |
| `file asked of mpv` | 357 | |
| `header look starts`, `header look done` | 357 | the crop and stream look at the file's header (ContainerCrop, WAV and RealMedia fixes): under 1 ms here, on mpv's thread. A .ts file is also looked at for joins (TsJoins.h): 5 ms for a 16 MB one, read whole, and 2-3 ms for a 1 GB one, looked at in places (8 and 21 ms with nothing in the disk cache, 15 December 2026); a look gives up after 2 s |
| `mpv: file opened` | 383 | mpv probes the file and opens its tracks (25-40 ms; 45 ms for the 5.5 GB MP4, whose index is at its end) |
| `mpv: first picture ready` | 457 | the first frame decoded and handed over |
| `picture on screen` | 460 | drawn in the window |

With "Fit Every Video Automatically" turned on (it is off by default), the
automatic Fit runs when the picture's size is known, between the last two
steps, and costs no visible time. The folder
of 300 clips is read in 9 ms; one of 3,000 in about 30 ms; and the list is
sorted biggest first as it is read.

## What changed: the wait for other selected files

Explorer starts the app once per selected file. So the first start, the one
that opens the window, waits a moment (0.3 s) for the other starts to hand
over their files, and they all become one list in name order
(`src/ui/ExternalOpen.h`, `tst_launch`'s `severalFilesOpenedTogether*`).
That moment used to start once the window was up. But the other starts
begin with this one, and `SingleInstance` answers them on a thread of its
own while the window is still being built; their files are waiting in the
event queue when the window comes up. So a file double-clicked alone waited
0.3 s for nothing, after a start that had already taken 0.15 s (Linux) to
over 1 s (Wine).

Now the app's own files (its command line; on macOS Finder's files at
launch) wait until 0.3 s after `main()` began, and at least 0.1 s
(`ExternalOpen::kSettleMs`) once the window can take other starts' files.
Files that another start hands over still wait the whole 0.3 s after the last
of them, as more may follow, so several selected files still come together
as before. On Linux that is 0.11-0.12 s sooner warm and 0.17-0.26 s cold;
on a start that takes more than 0.2 s before its window is up (Wine, and
likely a real PC's cold start), the full 0.2 s.

The guards: `tst_open_files`'s `filesOfTheStartWaitFromTheStart` and
`finderFilesAtLaunchWaitFromTheStart` check the wait the batch plans, and
`tst_launch`'s `launchedFileWaitsFromTheStart` reads the real app's timing
log: the file must be asked for by 0.3 s after `main()`, or 0.1 s after the
window took over, whichever is later. They check the wait the app planned,
not a clock, so a busy test machine can't fail them, and each fails if the
wait counts from the window again, if a start's file cuts another start's
wait short, or if Finder's files stop counting from the start. `tst_launch`
passed 20 times in a row on 2 cores beside two CPU hogs.

A batch also waits, up to 2 s more, while another start's files are on
their way (`SingleInstance::handOffsUnderWay()`: read, not yet in the
window). Handing them over needs the window's thread twice, once to answer
the start and once to take its files, while the batch's own timer needs it
only once. So a window busy for a few tenths of a second ended the batch
with the late files still on their way, and they cut in a moment later as
a batch of their own: the first file started, then another took over, the
list out of name order. Under heavy load on Linux (`tst_launch`'s
`severalFilesOpenedTogetherJoinOneList`, 8 copies beside a 10-job build on
4 cores) that happened in 12 of 400 runs before, and 0 of 400 after
(21 December 2026). A file double-clicked alone isn't held: its own
hand-off ends as it arrives.

## Opening the file while the wait runs

The wait for other selected files (0.1 s once the window is up, more on a
fast start) was still spent doing nothing for a file double-clicked alone:
only after it did mpv open the file and decode its first picture (about
0.1 s more). Three ways were weighed:

- **Play the file at once, and rebuild the list if other files arrive.**
  With several files selected, the one Explorer started first (often not
  the first by name) would show for a moment, with its sound and the
  window's Fit to its shape, before the list's first file: a visible
  restart, worse than the wait. Not done.
- **Skip the wait when only one file was opened.** Nothing says so:
  Explorer starts the app once per selected file with that file alone, and
  Finder sends one event per file. Not possible.
- **Open the file at once, out of sight, and show it when the wait ends.**
  Done. The start's own file, alone, is asked of mpv as the window comes up
  (`MpvPlayer::preload()`, from `ExternalOpen::addAtStart()`), paused, while
  the player reads none of mpv's reports, so the window sees nothing of it:
  black, no name, no size, no sound. When the wait ends and the list's
  first file is that one, the player takes over what mpv has (its reports
  are read then, as if just asked), and the picture is ready. If other
  files came and another is first, mpv stops the file and every report of
  it is dropped as it is read, its picture is never drawn, and what mpv
  says of its size until the next file's picture is ready is left unread;
  then mpv reports every property afresh. If the batch plays nothing at
  once (its files are still being read), the file is dropped the same way.

Nothing in it waits for mpv on the window's thread: a first version set
mpv's pause synchronously, and waited 0.2 s whenever mpv was busy opening
the sound device. And drawing black over a picture mpv had just drawn
needed the widget's own framebuffer bound again (`MpvVideoWidget::paintGL`):
mpv leaves its own bound. And newer mpv (the Windows build's) can still say
the file is paused when the player starts reading again, after it was asked
to play: what it says of pause is left unread until it confirms (about one
run in two showed the window a paused file for a moment without that).

Linux, Release build, the same machine and setup as above (PulseAudio
running), median ms from the start to the picture on screen:

| Opened | Warm, 15 runs: before → after | Cold, 7 runs: before → after |
|---|---|---|
| Small clip (10 s, 640×360) | 471 → 385 | 774 → 637 |
| 1080p H.264 clip (20 s, 6 Mbit/s) | 498 → 403 | 766 → 641 |

The picture is now on screen 5-10 ms (warm) after the wait ends, where it
took 0.11-0.14 s. The wait itself ends 20-35 ms later than before when warm
(the window's thread shares the machine with mpv's decoding meanwhile; the
planned wait is the same). Not measured on Windows, under Wine or on a Mac.
On a real PC, where the window usually takes more than 0.2 s to come up,
the wait is the 0.1 s after the window, and mpv's opening and first picture
(often under 0.1 s with a graphics card's decoder) now fit inside it: the
picture should show as the wait ends (estimated, not measured).

The guards, in `tst_open_files`: `launchFileOpensAheadWhileItsBatchWaits`
(mpv has the first picture while the batch still waits, the window is
black and knows nothing of it, and the same mpv entry plays, not opened
again), `filesOpenedTogetherNeverShowTheFileOpenedAhead` (a file opened
ahead and then not first: every frame drawn is checked for its colour, and
every report the window gets for its name, size, start and end; the check
is shown to find that file's picture when it does play),
`fileOpenedAheadNeverLooksPaused`, `fileOpenedAheadThatFailsIsReported`
(a double-clicked file that can't be played still says why) and
`fileOpenedAheadAndDroppedLeavesNoTrace`; in `tst_launch`,
`launchedFileIsAskedForAtOnce` reads the real app's timing log. Each was
seen to fail with its part of the change taken out.

Three safeguards that only matter when mpv or the disk is slow have tests
of their own that make that happen every time; each fails, 10 runs in 10,
with its safeguard taken out:

- `fileOpenedAheadNeverLooksPausedWhileMpvCatchesUp`: pause is left
  unread until mpv says it is back as it was. mpv keeps, for the window,
  the last pause its core read, so a core still busy (opening the sound
  device) says "paused" when the window starts reading again: about one
  run in two with the newest mpv, never seen with Ubuntu's 0.37, though
  its code works the same way. A test-only hook holds that step back
  (`mpvtesthooks::holdPauseBack()`, `src/player/MpvPlayerTestHooks.h`).
- `muteWhileAFileWaitsForItsBatchIsKept`: mpv says a change only once, so
  whatever it said while a file was opened ahead goes with that file when
  it is dropped. The window asks mpv afresh for everything it watches once
  that file is gone, or a Mute pressed during the wait would never show.
- `folderAmongFilesOpenedTogetherHoldsNothingBack`: a folder in the batch
  is read in the background, seconds on a network drive. The file opened
  ahead is let go as the batch opens (`ExternalOpen::flush()`), so mpv's
  reports aren't held back for as long as the reading takes.

## A file double-clicked into an open, empty window

Measured on 16 December 2026. A file double-clicked while the app is
already open is handed over by the second start (`SingleInstance`; on a
Mac, Finder sends it), and waits 0.3 s for other selected files, as above.
A start's own file was opened ahead during that wait; a handed-over one
wasn't: the window did nothing for 0.3 s, and only then asked mpv for the
file, so its first picture came 0.07-0.1 s (a small clip) to 0.2-0.28 s
(a 4K HEVC film) after the wait on Linux, and 0.37-0.52 s after it under
Wine.

Now, when the window is open and empty (started with nothing, or its list
cleared), the first file of a hand-over is opened ahead the same way
(`ExternalOpen::add()`, `MainWindow::openAheadFromOutside()`), and shows
as the wait ends. A window with a list keeps it as it is, playing or
paused, while the wait runs: opening ahead there would stop what plays for
the length of the wait, for a file that may not even be the one played.
Not done.

Median ms from the second start to the new file's picture on screen,
before → after, the same machine and setup as above (Linux: 7 runs warm, 5
cold; Wine: 5 warm, 3 cold; cold: the file cache emptied just before the
second start):

| Opened into an empty window | Ubuntu 24.04 warm | cold | Ubuntu 26.04 warm | cold | Windows build under Wine, warm | cold |
|---|---|---|---|---|---|---|
| Small clip (10 s, 640×360) | 443 → 363 | 520 → 411 | 446 → 369 | 541 → 447 | 1028 → 716 | 1258 → 869 |
| 4K HEVC clip (10-bit) | 571 → 367 | | 573 → 401 | | 1188 → 857 | |
| 4K HEVC film (13 min, 1.5 GB) | 581 → 385 | 674 → 434 | 580 → 390 | 706 → 488 | 1211 → 863 | 1468 → 931 |

On Linux the picture is now on screen 5-10 ms after the wait ends, where it
came 70-280 ms after it. Under Wine the second start takes about 0.37 s to
hand the file over (Wine's own start, not a real PC's), and mpv's opening
takes most of the wait there (it tries the graphics card's decoders Wine
lacks, about 0.25 s), so the picture follows the wait by 0.05-0.2 s instead
of 0.37-0.52 s.

The guards, in `tst_open_files`: `launchFileOpensAheadWhileItsBatchWaits`
and `filesOpenedTogetherNeverShowTheFileOpenedAhead` run for the three ways
a file comes (the start's own, a later start's into an empty window,
Finder's into an open, empty window); `laterStartAfterClearOpensAhead`
(a cleared list) and `laterStartWhilePlayingLetsItPlayOnMeanwhile` (a
playing list plays on, unpaused, through the wait); in `tst_launch`,
`fileHandedToAnEmptyWindowIsAskedForAtOnce` reads the real app's timing
log. Each was seen to fail with the change taken out (the last-but-one
with a window that plays opening ahead instead).

### The rest, measured again

The same day, nothing else the person waits for was slow for no reason.
Median ms, warm, Linux 24.04 / 26.04 / Wine:

| Case | Ubuntu 24.04 | Ubuntu 26.04 | Wine |
|---|---|---|---|
| Double-click, small clip (from the start) | 365 | 366 | 1655 |
| Double-click, 4K HEVC film (from the start) | 398 | 437 | 1956 |
| Double-click, 4K60 H.264 film, index at the end (from the start) | 365 | 361 | 1796 |
| Double-click into a window that plays, 4K HEVC clip (from the second start) | 559 | 544 | 1220 |
| Drop of one file on the empty window (from the drop) | 101 | 94 | 426 |
| Drop of a folder of 3,000 clips (from the drop) | 137 | 118 | 484 |
| Drop of 3,000 .ts files, looked inside for joins (from the drop) | 154 | 139 | |
| Next in a list of 600 (to mpv's first picture ready) | 41 | 32 | |

(A drop here takes 25-30 ms to reach the app from the program that drags;
Next isn't timed under Wine, whose mpv has no Unix socket to press it
through.)

Where it goes: a double-click is the 0.3 s wait for other selected files
(on Linux the picture is ready inside it for all but 4K HEVC, which mpv
decodes on the CPU here; under Wine mpv's opening outlasts it); a drop is mostly mpv's own opening and first picture
(reading a folder of 3,000 files, biggest first, takes 26-40 ms warm and
45-60 ms cold; the bound on looks inside .ts files holds, 10-15 ms more);
Next is mpv's time. A file double-clicked into a window that plays waits
the whole 0.3 s and is opened only then (0.18-0.19 s more for 4K HEVC on
Linux):
opening it ahead would stop what plays, for a file that may not be the
one played (above). Under Wine, Wine's own start (0.7-0.8 s before `Qt
started`) and mpv trying decoders Wine lacks (about 0.25 s per file
opened) are most of the time; neither happens on a real PC.

After a file change (Next, a drop or "Play now" on a playing window), the
`picture on screen` mark can come one frame (40-50 ms) after `mpv: first
picture ready`: the new file's first frame may be drawn before mpv says
playback restarted, and the mark counts only frames drawn after that. Read
`mpv: first picture ready` for those.

## On a Mac: the window waits for Finder's file

A file double-clicked in Finder doesn't come as an argument: it comes as an
"open this file" event about 70 ms after the window would show. Shown at
once, the window had the last video's size, then jumped to the new one's.
So when the app is started with no file (Finder's way), the window is held
until Finder's file arrives (`ExternalOpen::holdWindowForFinder()`), then
opens at that video's fitted size (docs/sizing.md, "Before the first
picture"). Started from the Dock, with no file to come, macOS says so as the
launch ends (`launchkind::whenLaunched()`, `src/ui/LaunchKind.mm`) and the
window shows at once, as before (about 0.38 s here). If neither answer
comes, the window shows after 0.6 s (`ExternalOpen::kHoldWindowMs`).

## What could still be faster

- **The wait itself** (0.1 s after the window, or until 0.3 s after the
  start): the picture is ready during it, but shows only when it ends, as
  other selected files may still come. A shorter one risks those files
  arriving after the list is made, and playing out of name order.
- **Starting OpenGL and mpv's renderer** (about 75 ms here, as the window
  is shown). They need the window.
- **A file double-clicked into a window that plays** waits the whole 0.3 s,
  then opens (0.18-0.19 s for 4K HEVC here). Opening it ahead would stop
  what plays for the length of the wait, for a file that may not be the one
  played.

## Every format: opening and Next

Measured on 13 December 2026 for each of the format check's 215 sample files
(`tests/formats/generate_clips.py --offered`): from a double-click (the app
started with the file) to its first picture on screen, and from a press of
Next in a list (the folder of all 215, biggest first) to the next file's
first picture; for a sound-only file, to its sound starting (mpv's playback
restart; a file opened ahead plays its sound once the wait ends). 5 runs
each, Linux (Ubuntu 24.04, mpv 0.37), 4-core cloud machine, Xvfb with
software OpenGL, sound to PulseAudio; "busy" is the app, its display and two
programs that use a whole core each, all held to the same 2 cores
(`taskset`). Times in ms, the median over files of each file's median, and
the slowest single run:

| Case | Files | Idle: median (90th pct) | Idle: slowest | Busy: median (90th pct) | Busy: slowest |
|---|---|---|---|---|---|
| Double-click, video | 129 | 355 (359) | 474 | 565 (598) | 931 |
| Double-click, sound | 73 | 354 (358) | 393 | 460 (481) | 624 |
| Next, video | 125 | 65 (140) | 2046 | 141 (351) | 2277 |
| Next, sound | 68 | 14 (21) | 89 | 46 (67) | 264 |

Files this Linux mpv can't play (H.266/VVC, APV, IAMF, LC3, MIDI without a
sound font here, the empty file, the MP4s with a broken header or no index)
have no time; the formats workflow plays them on
Ubuntu 26.04. Next times every file in the list but the first, and a file
reached after one that failed (the list moves on by itself).

**Where the time goes.** Almost none of it is the player's own:

- A double-click: about 355 ms for every format, the deliberate wait for
  other selected files (0.3 s after `main()`, above). The file's picture is
  ready inside it (opened ahead) for nearly every format here; the
  heaviest (10-bit and HDR HEVC, HDR AV1, 4K) show 10-25 ms after it ends. Busy,
  the wait ended about 0.1 s late in the logs read, most likely while the
  window's thread drew the hidden first picture on software OpenGL (not
  checked further), which the shown picture needs anyway.
  The rest of the busy time is the program loading (about 0.15 s before
  `main()`) and, for 4K and 10-bit HEVC, mpv decoding on starved cores.
- Next: the player's part, from the press to asking mpv for the file, is
  1.5 ms (median, idle and busy; header looks under 1 ms, a few ms more
  for a .ts file's look for joins). Then mpv: about
  5-20 ms to start the file, 8-30 ms to read its header, 15-70 ms to decode
  and start the sound, and for some files one or two frame times more
  (40-90 ms, with no sound output too) before mpv asks for the first
  picture to be drawn. With auto-fit on, Next was about 30 ms slower (median, one run), likely
  as the fitted window is bigger and software OpenGL draws every pixel.
- The slow Next cases (0.5-2.3 s: RMVB, MTS, DAV, MPE, 3GP2, Dolby Vision,
  M2TS, DTS, WTV, fragmented MOV, TOD) are mpv's PulseAudio output: for these
  files mpv's core stops for up to 2 s after "starting AO" (each had sound
  of another rate or channel layout than the file before; not proven to be
  the cause), and the picture waits for the sound. The
  window keeps answering meanwhile. A bare libmpv program with no player
  code does the same (2.0 s for RMVB, MTS and the Dolby Vision MKV; 30-60 ms
  for H.264 MP4), and with `ao=null` the same files take 100-200 ms. Without
  them, Next's slowest video is 167 ms idle and 504 ms busy. Windows
  (WASAPI) and macOS (Core Audio) use other sound outputs: not measured.

Nothing was cut: the one wait the player adds, the 0.3 s for other selected
files, decides what plays when several files are opened together (above,
"What could still be faster").

Not measured: Windows and the Mac, whose builds bundle a newer mpv and
FFmpeg, decode with the graphics card, and draw with real OpenGL; the
script below runs there too.

## Timing it yourself

The app writes one line per step when asked: into the file that
`VP_STARTUP_LOG` names (any system; on Windows a windowed app's own log
goes nowhere one can read), or to its log with
`QT_LOGGING_RULES="vp.startup.info=true"`. Each line has the ms since
`main()` began and the wall clock:

    vp.startup: 160.3 ms (1796923132863): video surface ready

Several copies may write to one log at once (Explorer starts one copy per
selected file): each line is added at the log's end as it is written, so
every copy's lines are there, whole, though lines of different copies can
interleave (`tests/tst_startup_trace.cpp`; under Wine, the open phase of
`scripts/wine/check-wine.py`). On Windows the copies take turns at the log
(Wine's appends from several copies at once can cut lines); a copy that
waits over a second for its turn goes on starting, and its line follows
later, with its own times, so lines in the log aren't always in time
order. `scripts/wine/stress.sh tst_startup_trace` runs that test hundreds
of times under Wine, four at once.

`scripts/timing/open-times.py` starts the app as a double-click does, runs
each case several times, and prints each step's median, fastest and slowest
time since the program's start:

    scripts/timing/open-times.py --app build/bin/VideoPlayer --runs 9 \
        small=clip.mp4 film=film.mkv folder=/path/to/folder
    scripts/timing/open-times.py --cold ...   # empties the file cache first (Linux, root)
    scripts/timing/open-times.py --wine build-wine/wineprefix --app path/to/VideoPlayer.exe ...
                                              # a prefix for this alone: its programs are ended

`scripts/timing/first-picture.py` times every sample file, opened as a
double-click opens it and reached by Next (above, "Every format"), from the
same log; it presses Next through `--test-hooks` (`vp-test-next`) and writes
each file's median and slowest time to a table:

    python3 tests/formats/generate_clips.py clips --offered
    scripts/timing/first-picture.py --app build/bin/VideoPlayer --clips clips --out timing --runs 5
    scripts/timing/first-picture.py ... --modes next --auto-fit   # with "Fit Every Video Automatically" on

It opens windows (on Windows its IPC is a named pipe); on a person's own
computer, leave the mouse and keyboard alone while it runs.

The films here were made with ffmpeg: a 60 s 1080p clip at 6 Mbit/s joined
120 times without re-encoding (`-f concat -c copy`, which puts the MP4's
index at its end), and a 30 s 4K clip at 20 Mbit/s joined 40 times into MKV.
