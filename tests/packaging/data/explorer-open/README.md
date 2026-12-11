# Timing logs of the real app, for the PC check's Explorer step

The app's own timing log (`VP_STARTUP_LOG`, src/player/StartupTrace.h) from
five copies of the app, each started with one of five files (`Part 1.mp4`,
`Part 2.mp4`, `Part 3.mp4`, `Part 10.mp4`, `Part 20.mp4`, last name first),
as Explorer starts it for a selection. `tests/packaging/explorer_open_test.py`
runs the step's own log reader (the C# in
`packaging/windows/explorer-open-check.ps1`) on each and wants what the
file's `# expect:` and `# says:` lines name. `# created:` gives the copies'
start times (ms after the first), standing in for the ones Windows records.

| File | Made with | Reads as |
|---|---|---|
| linux-main-29648c1-0ms.log | Linux, main 29648c1, copies started together | one list of 5, in name order |
| linux-main-29648c1-450ms.log | the same, copies 450 ms apart | 5 parts |
| linux-pr205-2e0e1b6-0ms.log | Linux, pull request #205 at 2e0e1b6 (a lone file opened ahead), together | one list of 5, in name order; the file opened ahead is dropped unseen |
| linux-pr205-2e0e1b6-450ms.log | the same, 450 ms apart | 5 parts; the first file is the one opened ahead |
| wine-29648c1-direct.log | Wine 9, the Windows build of main 29648c1, copies started together (Wine's shell can't run a file type's Open, so this stands in for Explorer) | one list of 5, in name order |

The Wine log, made at main 29648c1, has one `Qt started` line for five
copies: up to then, copies that appended to the log at once overwrote each
other's lines on Windows (Qt's Append mode there moves to the end only once,
at open). Since the app opens the log for appending only on Windows, every
copy's lines stay (`tests/tst_startup_trace.cpp`, and the open phase of
`scripts/wine/check-wine.py`). The step still counts the copies, and times
them, by the start times Windows itself records, and counts the windows on
screen as well.

Made again with

    tests/tools/with-xvfb.sh python3 -I tests/packaging/explorer_open_test.py \
        --app build/bin/VideoPlayer --record <folder>

(then add the commit to the file names and first line). The Wine runs
(`tests/packaging/wine/explorer_open_wine.py`) keep theirs the same way.
