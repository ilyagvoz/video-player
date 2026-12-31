# How fast the player opens

A double-clicked file shows its first picture about 0.35-0.4 s after the start
on Linux with warm caches, and Next takes about 0.03-0.07 s. Almost none of that
is the player's own work. The full measurements, on Linux and under Wine in
December 2026, are in [archive/startup-time.md](archive/startup-time.md). Real
Windows PCs and Macs were not measured.

## Where the time goes

| Case | What it waits for |
|---|---|
| Double-click | The 0.3 s wait for other selected files (below). The picture is decoded during it. |
| Double-click into a window that plays | The whole 0.3 s, then mpv's opening. Opening it ahead would stop what plays, for a file that may not be the one played. |
| A file dropped on the window | mpv's own opening and first picture, about 0.1 s |
| A folder of 3,000 files dropped | The same, plus 0.03-0.06 s to read it |
| Next | mpv's own opening and first picture |

## The wait for other selected files

Explorer starts the app once per selected file, and Finder sends one event per
file. Nothing says how many will come. So the window waits a moment for them, and
they all become one list (`src/ui/ExternalOpen.h`):

- The start's own files wait until 0.3 s after `main()` began, and at least
  0.1 s once the window can take files (`ExternalOpen::kSettleMs`).
- Files that another start hands over wait 0.3 s after the last of them, and up
  to 2 s more while others are on their way
  (`SingleInstance::handOffsUnderWay()`).

A shorter wait risks files that arrive after the list is made, and play out of
order.

## Opening the file while the wait runs

While that wait runs, mpv already opens the first file and decodes its first
picture, out of sight (`MpvPlayer::preload()`):

- for the start's own file, and for a file handed to a window that is open and
  empty;
- the window shows nothing of it: no name, no size, no sound;
- when the wait ends and that file is the list's first, it shows at once;
- if another file is first, or the batch plays nothing at once, the file is
  dropped without a trace, and what mpv said meanwhile is asked afresh.

Nothing in it may wait for mpv on the window's thread. `tst_open_files` and
`tst_launch` check each of these, by what the app planned rather than by the
clock, so a busy machine can't fail them.

## On a Mac: the window waits for Finder's file

A file double-clicked in Finder comes as an event about 70 ms after the window
would show. So when the app starts with no file, the window is held until the
event arrives (`ExternalOpen::holdWindowForFinder()`), and opens at the size it
should have. Started from the Dock, macOS says that no file comes, and the window
shows at once. With neither answer it shows after 0.6 s.

## Every format

Opening and Next were timed for each of the format check's sample files. No
format is slow because of the player. On Linux, a file whose sound has another
rate or channel layout than the one before can take up to 2 s after Next: mpv's
PulseAudio output does that, with no player involved too.

## Timing it yourself

The app writes one line per step into the file that `VP_STARTUP_LOG` names, or
to its log with `QT_LOGGING_RULES="vp.startup.info=true"`. Each line has the
milliseconds since `main()` began and the wall clock:

    vp.startup: 160.3 ms (1796923132863): video surface ready

Several copies of the app may write to one log. Their lines stay whole, but can
interleave.

`scripts/timing/open-times.py` starts the app as a double-click does, several
times, and prints each step's median, fastest and slowest time:

    scripts/timing/open-times.py --app build/bin/VideoPlayer --runs 9 \
        small=clip.mp4 film=film.mkv folder=/path/to/folder
    scripts/timing/open-times.py --cold ...   # empties the file cache first (Linux, root)
    scripts/timing/open-times.py --wine build-wine/wineprefix --app path/to/VideoPlayer.exe ...
                                              # a prefix for this alone: its programs are ended

`scripts/timing/first-picture.py` times every sample file, opened by a
double-click and reached by Next:

    python3 tests/formats/generate_clips.py clips --offered
    scripts/timing/first-picture.py --app build/bin/VideoPlayer --clips clips --out timing --runs 5
    scripts/timing/first-picture.py ... --modes next --auto-fit   # with "Fit Every Video Automatically" on

Both open windows: leave the mouse and keyboard alone while they run. After Next
or a drop on a playing window, read `mpv: first picture ready`: the `picture on
screen` mark can come a frame later.

Where sound goes to PulseAudio (Linux), its stalls count in these times. To leave
them out, compare with a run with `ao=null`.
