# How fast the player opens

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
| `header look starts`, `header look done` | 357 | the crop and stream look at the file's header (ContainerCrop, WAV and RealMedia fixes): under 1 ms here, on mpv's thread |
| `mpv: file opened` | 383 | mpv probes the file and opens its tracks (25-40 ms; 45 ms for the 5.5 GB MP4, whose index is at its end) |
| `mpv: first picture ready` | 457 | the first frame decoded and handed over |
| `picture on screen` | 460 | drawn in the window |

The first start's Fit (auto-fit, on by default) runs when the picture's size
is known, between the last two steps, and costs no visible time. The folder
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

## What could still be faster

- **The 0.1-0.2 s that remain of the batch wait.** Only playing the file
  at once, and rebuilding the list if other selected files arrive, removes
  it. Then selecting several files in Explorer would show the first one
  clicked for a moment, with its sound, before the list's first. Not done:
  it trades a correct first file for a faster one.
- **Starting OpenGL and mpv's renderer** (about 75 ms here, as the window
  is shown). They need the window.

## Timing it yourself

The app writes one line per step when asked: into the file that
`VP_STARTUP_LOG` names (any system; on Windows a windowed app's own log
goes nowhere one can read), or to its log with
`QT_LOGGING_RULES="vp.startup.info=true"`. Each line has the ms since
`main()` began and the wall clock:

    vp.startup: 160.3 ms (1796923132863): video surface ready

`scripts/timing/open-times.py` starts the app as a double-click does, runs
each case several times, and prints each step's median, fastest and slowest
time since the program's start:

    scripts/timing/open-times.py --app build/bin/VideoPlayer --runs 9 \
        small=clip.mp4 film=film.mkv folder=/path/to/folder
    scripts/timing/open-times.py --cold ...   # empties the file cache first (Linux, root)
    scripts/timing/open-times.py --wine build-wine/wineprefix --app path/to/VideoPlayer.exe ...
                                              # a prefix for this alone: its programs are ended

The films here were made with ffmpeg: a 60 s 1080p clip at 6 Mbit/s joined
120 times without re-encoding (`-f concat -c copy`, which puts the MP4's
index at its end), and a 30 s 4K clip at 20 Mbit/s joined 40 times into MKV.
