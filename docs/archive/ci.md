# CI: what runs on GitHub

> **Archived.** This is the text of December 2026, with its measurements. The current
> document is [../ci.md](../ci.md).

The rule for this repository's GitHub Actions:

- **Linux runners only.** No macOS or Windows runner, ever. The Windows and
  macOS builds, the installers and their smoke tests run on the owner's own
  computers ([packaging/README.md](../../packaging/README.md)).
- **No workflow run takes more than 5 minutes in total**, counting every
  job: "never more than 4-5 minutes total per workflow run across all
  jobs", in the owner's words. GitHub rounds each job up to a whole minute,
  so each workflow is one job, and that job's `timeout-minutes` is the hard
  cap: 5 for `ci.yml` (4 until 14 December 2026, below), 5 for
  `formats.yml` (4 until 16 December 2026, below).

Check a workflow against this rule before pushing a change that would start
it (a commit message with `[skip ci]` starts nothing).

**A test that hangs** fails by name inside the cap, not at it. The tests'
own limits are longer than the job (ctest's `TIMEOUT`, up to 300 s, and Qt's
`QTEST_FUNCTION_TIMEOUT`, up to 240 s, which the long window tests need on
a desktop), so each workflow keeps a clock from the job's first step:

- `ci.yml` runs ctest with `--stop-time` 4 min 40 s after the job began
  (3 min 40 s under a 4-minute cap until 14 December 2026).
  ctest then stops every test still running, prints each one's output as
  `***Timeout`, and the step says the tests stopped at the job's time limit.
  A normal run's tests must end well before that stop: the step prints how
  long before ("room"), and warns under 40 s. On 120 runs of 11-13
  December 2026 they ended 2 min 4 s-3 min 32 s after the job began, the
  latest 8 s before the stop; the start order and the shared shader cache
  below were then put in to give a normal run more room. On 14 December
  2026 about one runner in three ran every test 25-35 % slower (the busy
  part 130-141 s against 105-112 s, 19 runs), and the start before the
  tests took 14-73 s (31-35 files compiled again after a change to
  `MpvPlayer.h`: 35-54 s; once 51 s of cache downloads). A slow runner with
  a slow start left 3 s (`cf36d50`), or reached the stop with every test
  passing (`7fef87b`). The tests keep the 4 cores 96-99 % busy until the
  timing tests at the end, so no start order wins that back: the cap went
  to 5 minutes and the stop to 4 min 40 s, which gives such a run 60 s more
  and a normal run the same time as before.
- `formats.yml` gives `play_lanes.py` `--stop-at` 4 min 40 s after the job
  began (3 min 40 s under a 4-minute cap until 16 December 2026). Lanes still playing then are stopped (with their app and display)
  and named, with the clip each was playing. Each clip has
  its own 60 s limit too, so one clip that hangs fails by itself. With ten
  lanes the step took 81-101 s on 14 December 2026 and ended 1 min 42 s-2 min
  11 s after the job began, 89-118 s before the stop; the build before it
  took 15-23 s there, on a warm compiler cache. By 16 December 2026 the
  lanes took about 138 s for 411 clips, and on the first run after a change
  to what makes the clips, with many files to compile again, the start
  before them took 83 s: the stop cut five lanes off on their last clip.
  Making every clip and compiling every file both keep the 4 cores busy,
  so no order of the two wins that back: the cap went to 5 minutes and the
  stop to 4 min 40 s, as for `ci.yml`. The step prints how long before the
  stop the lanes ended ("room"), and warns under 40 s. To prove the slowest
  start, raise the version in the compiler cache's and the clips' cache
  names (`-v8` and `-v9` in `formats.yml`): both then start empty.

Each job's `timeout-minutes` (5 for both) stays the hard cap behind them.

**A Fit that never comes** fails its test at once, not at that stop. Qt
6.4's `QTRY_*` (Ubuntu 24.04) counts its steps, not the time, and a step
can take a second or more while a busy runner draws a 4K picture in
software; a failing `QTRY` then waits twice its timeout again. So the window
tests wait for a Fit with `VP_TRY_FIT` and `VP_TRY_FITS`
(`tests/FitWait.h`): by the clock, and ending as soon as the player says it
dropped the Fit (`WindowSizer::fitDropped`), with the reason in the
failure. A Fit lost with no word fails at the wait's own limit: 11 s for
the Fit button, whose look for bars in the picture may take 9 s, and 5 s
for most automatic Fits.

## The workflows

| Workflow | Job | What it proves |
|---|---|---|
| `ci.yml` | Linux (build, tests, window test, app quits cleanly) | the notices match the build; one Debug build; `tst_player`, `tst_playlist`, `tst_sizing` (the window-size rules), `tst_black_bars` (Fit's trim of black bars stored in the picture: the rules on made-up frames, then real letterboxed, pillarboxed, fading and dark clips, headless, about 9 s; [sizing.md](../sizing.md)), `app_quit_clean` (the app plays a clip, quits and exits 0, with Debug asserts on), `app_quit_during_count` (the app quits while it still counts an MP3's length, made slow on purpose, and must exit within 5 s and say it stopped the count; tests/tools/quit_during_count.py, about 6 s), `app_close_with_drive_silent`, `app_quit_with_drive_silent` and `app_quit_with_count_stuck` (the app closes or quits while its film's, or an MP3 length count's, reads wait on a stand-in silent network share, and must exit within 1 s with its window size saved; tests/tools/close_with_drive_silent.py, about 3 s each), `tst_closing` (the same for the window itself, also after Next, about 5 s), `app_hevc_decodes` (the app plays a 10-bit HEVC clip to the end with its own decoder settings and names the decoder: software there, as the machine has no graphics chip, about 1.5 s), `tst_window` (the real window), `tst_window_size` (the kept size and the Fit button, also on films with black bars in the picture, the app's own start keeping the size the person gave the window as videos of every shape open, with the automatic Fit off by default, and the same rules with it turned on in the menu: each shape fitted with no bar, the setting and the fitted size kept across restarts, the person's size kept once it is turned off; with `VP_REQUIRE_PIXELS=1` so a blank picture fails), `tst_big_folder` (a 2,000-file folder, a 6,400-folder music library and a 25,000-file folder open whole and in order without freezing the window, also on a simulated slow drive; the message when a bound on files or folders is reached; what happens while a folder is still being read; and that, of several opens on a slow drive, the first opened plays first, in whatever order the drive answers; about 57 s alone, run as three shares beside the other tests; a stall is the longest gap in the window's answers, less the time it waited for a CPU and less Mesa's software OpenGL composing the window, which a graphics card does in well under a millisecond: what is left is the app's own blocking, its waits and its own work, against 250 ms; the first file plays within 2 s, less the time the reading thread waited for a CPU before it handed that file over, beyond the CPU time the app's other threads used meanwhile (on GitHub's runners, beside the other tests, most of the 25,000-file folder's 0.5-2 s to its first file is that wait; its own work is about 0.1 s; a player whose own threads keep the reading thread waiting fails, which a test plants); CI prints each run's figures in the step "Window stalls while folders are read"), `tst_single_instance` (a later start hands its files to the open app; crash leftovers don't block a start, a slow first start still gets every file, an answer that comes before the start hears its files went is taken at once, a start that comes as the first begins to listen is answered, about 2 s), `tst_keep_awake` and `tst_keep_awake_dbus` (the screen stays on while a video plays and sleeps again on pause, stop, the end, a failed file, sound alone and close, on a headless player and against a stand-in screen saver on a D-Bus bus of its own; about 5 s and 2 s; [keep-awake.md](../keep-awake.md)), `installer_file_types` (what the Windows installer and Info.plist register, under 1 s), `tst_open_files` (Finder's open events and handed-over files in the real window, and a double-clicked file opened ahead while the files selected with it come, about 30 s), `tst_launch` (the app program: several launch files in a drop's order, second start hands off, several files opened at once join one list, start after a crash, and that none of those runs changed the person's own saved settings, about 11 s), `tst_shipped` (the app program as the owner gets it, with its shipped defaults on, which most other tests turn off: a folder lists its playable files biggest first, files of one size in a file manager's order; one video brings its folder and plays first; several files on one command line play biggest first, files of one size in a file manager's order; with nothing saved (a fresh install) the window keeps its first-start size, then the size the person gives it, while a 4K, a tiny and a portrait video scale into it, and W fits it; with the automatic Fit turned on by its setting each new video fits the window with no bar, as large as the screen allows and on it, and a resize by the person stays until W fits it again; turned off again, the window keeps the size given while a tiny and a 4K video scale into it, and W fits it; seen from outside through the app's log, mpv's IPC socket and the X server, under openbox on a 1280 x 800 screen, about 15 s), `tst_seek` (the picture follows keys, clicks and drags, about 20 s; [seeking.md](../seeking.md)), `tst_mixed_folder` (a folder of videos, songs with and without cover art, and empty, cut-short and misnamed files plays to its last video by itself: each bad file skipped with a note and no dialog, every good file played once and to its own end, the window kept at the user's size throughout, seeking and the volume working on a song; and a folder of only bad files stops with a note and tries nothing twice; under openbox where installed, about 10 s), `tst_vanished_files` (files that go away under a playing list: the next file deleted or renamed, a folder moved or a drive with subfolders removed while a file on it plays, 200 files of a folder deleted, a drive gone while a file on it plays (an MP4, of which mpv says the data ended early, and a transport stream, of which it says nothing), a share that stops answering, whose questions wait off the window's thread while the window runs on, the list edited while it waits (rows added, removed or dragged), and an old answer that comes after the list moved on: each gone file is skipped and marked, a run of them in one step after one try with one note, the file playing is not called cut short, the files elsewhere play, and the gone ones play again once they are back; and a disk whose reads fail for a moment: the film waits where it stopped and plays on from there, also as the last of the list, is waited for still if the disk stops again as it opens, keeps its Pause, a skip made meanwhile and Fit's trim, and is marked if the disk stays silent; and a file that changes while it is open (saved over, still being recorded, deleted, emptied, written just as it opened, or changed on a disk slow to say so) plays as it now is once it is played again from its end, and one saved over while it plays, or as its disk stops, is waited for, about 70 s alone, run as three shares beside the other tests), `tst_odd_names` (files and folders named with accents, Japanese, Korean, Cyrillic, Hebrew, emoji, `# % & ' ; [ ]` and a path over 260 characters open, play and list in a file manager's order from the Open dialog, a drop, the command line and a second start, about 10 s), `tst_window_size_at_1.25x` to `_at_2x` (Fit and the remembered size at 125, 150, 175 and 200 % display scaling, with the screen's own pixels checked (under the openbox window manager, which CI installs), about 8 s each, side by side, and about 20 s at 150 %, which also plays a list of turned, plain and non-square-pixel video, and about 17 s at 200 %, which also runs the automatic Fit through a playlist; [sizing.md](../sizing.md)), `tst_window_size_small_1.5x` and `_small_1.75x` (on a 1600 x 1000 screen, which Qt rounds at those scalings: Fit's phone video, tall-pixel DVD and tiny 16:9 at 150 % without a window manager stay on the screen's own pixels, and the first start's window, shrunk to the screen at 175 % under openbox, keeps its frame on it; about 8 s and 1 s, beside the others), `tst_window_size_short_1x` and `_short_1.5x` (Fit with the playlist open on a screen 480 logical px tall, at 100 % without a window manager and at 150 % under openbox: a phone video's picture is narrower than the panel there, so the panel is half the window and as wide as the picture, with no bar; the only place the real window rests on the rule that a window with the full panel is at least twice the panel across; about 3 s each), `tst_access` (every control by keyboard alone, and what a screen reader gets for each through Qt's accessibility interface: names, the seek bar's time, the playlist rows, Tab order, Space and Return on the focused control, the focus ring; about 8 s; its focus ring again at 200 % display scaling, a Retina Mac's, as `tst_access_at_2x`, about 1 s) and `tst_screens` (the remembered window and Fit with two monitors, one of them unplugged at start-up or while the player runs, about 5 s, on a display split into two monitors by the build's own `vp_xrandr`, so no `xrandr` package is needed) on a virtual display with Mesa's software OpenGL |
| `formats.yml` (with the format test) | Play formats on Linux | FFmpeg makes sample files in 20+ containers and codecs, plus one of every other file type the app offers (with sox and mpcenc for AMR and Musepack), and thirteen controls that must fail (a black video, a video whose picture never changes, two that freeze or go black halfway, a silent sound file, sound files that go silent after 1 s and after 2.1 s of 3, one silent for its first second, four songs cut off at 64-72% (MP3 and WAV, 1 and 2 s), a text file named .mp4): 288 clips in all on 14 December 2026; the real app plays each to the end; a type the app offers with no sample fails it; then every clip of steady sound alone is skipped in once, and the sound after the skip must be the file's own at that place (`skip_sound.py`) |
| `clips-ffmpeg9.yml` | Make the sample clips with FFmpeg 9.1 | the format test's sample clips (`generate_clips.py`, without `--offered`, as the owner's Mac and PC checks make them) are all made by FFmpeg 9.1, the version those checks use, and none says it is longer than the clip list by more than the format test allows (`tests/formats/clip_lengths.py`, with 9.1's own ffprobe). FFmpeg 9.1 is built from `build-macos.sh`'s pinned source and codec libraries, only the parts the clips use (`scripts/ci/clip-ffmpeg.sh`, `tests/formats/clip_ffmpeg_parts.py`), and cached. It plays nothing: `formats.yml` does. Runs only when the clips, their samples, the FFmpeg pin or the check change (the list is in the workflow); on GitHub 126 s with nothing cached (FFmpeg built, 78 s of it), 16 s with FFmpeg cached (16 December 2026, pull request 490) |
| `ffmpeg-patches.yml` | FFmpeg patches fix what they say (FFmpeg as the Mac's) | Video Player's own fixes to FFmpeg, which the Mac's libmpv build applies ([packaging/ffmpeg-patches](../../packaging/ffmpeg-patches/README.md)), on the FFmpeg version and source `build-libmpv.sh` pins, patched by the same script: `tests/ffmpeg-patches/check.sh` builds only the parts it uses, then shows that each patch fixes its fault and that the fault comes back with the patch taken out (today: skips through a Dahua `.dav` export, which land with the sound 65.5 s late without the patch). Runs only when the patches, their check or the Mac's FFmpeg pin change; about 20 s on a 4-core machine (17 December 2026) |
| `libplacebo-patches.yml` | libplacebo patches fix what they say (libplacebo as the Mac's) | Video Player's own fixes to libplacebo, which the Mac's libmpv build applies ([packaging/libplacebo-patches](../../packaging/libplacebo-patches/README.md)), on the libplacebo version and commit `build-libmpv.sh` pins, built with its options and patched by the same script: `tests/libplacebo-patches/check.sh` draws video frames from rectangle textures, as mpv's VideoToolbox interop hands them over on the Mac, in an OpenGL context made like the Mac's (GLSL 4.10, no compute shaders; Mesa's software renderer, no window), and compares each with the same frame from ordinary textures; then it shows that each patch's fault comes back with the patch taken out (today: every scaler but bilinear failed to compile on the Mac's hardware-decoded video, "textureSize(sampler2DRect, int)"; AV1 film grain failed too, where mpv hands it to libplacebo, which the player doesn't), and that ordinary textures draw the same with and without the patches. Runs only when the patches, their check or the Mac's libmpv build change; about 25 s on a 4-core machine plus installing Meson, EGL and Mesa (19 December 2026) |

`sound_follows_output` (the sound moves to newly plugged-in headphones and
back, about 9 s, [sound-output.md](../sound-output.md)) is in CI's test list
and runs there: CI's package list installs `pulseaudio` and
`pulseaudio-utils`, which it needs. Without them it reports itself
skipped.

CI and the format check run on pushes to `main` and by hand (Actions tab → the workflow →
**Run workflow**). On a pull request CI always runs; the format check only
when the pull request changes what decides how a file of some format plays:
`src/player/`, `src/main.cpp`, `src/playlist/MediaFiles.cpp` (the types the
app offers), `src/ui/MainWindow.*`, `src/third_party/`,
the CMake files, `tests/formats/`, `formats.yml` or
`scripts/ci/apt-install.sh` (the list is in `formats.yml`). A change
elsewhere that stops files playing at all fails CI's own whole-app tests
(`app_quit_clean`, `app_hevc_decodes`). Half of the 30 pull requests before
10 December 2026 would have skipped it, about 2.5 runner minutes each. A
change that touches only documentation (`*.md` at the top, `docs/`, any
`README.md`) starts neither. A newer push cancels the older run on the same
branch.

## How long a run takes

Measured on GitHub on 10 December 2026 (pull request 209), job time from
start to end. GitHub's runner for this repository has 4 cores
(`ubuntu24 20261129.29.1`). A full Debug build takes about 39 MB of compiler
cache, so CI's 200 MB limit holds about five builds.

| Step | CI, before | CI, snapshot made | CI, snapshot unpacked | Formats, before | Formats, snapshot made | Formats, snapshot unpacked |
|---|---|---|---|---|---|---|
| Restore the snapshot | - | - | 2 s | - | - | 1-9 s |
| Install the packages | 33-57 s | 64-73 s (apt 54-63 s, snapshot 10 s) | 2 s | 43-55 s | 46 s (apt 38 s, snapshot 8 s) | 1-2 s |
| Build (formats: also make the clips) | 20-59 s | 24 s | 62 s | 16-36 s | 13 s | 17-29 s |
| Tests (CI) / play every clip (formats) | 90-119 s | 97-98 s | 113 s | 70-84 s | 70 s | 70-77 s |
| **Whole job** | **2 min 37 s-3 min 56 s** | **3 min 40 s-3 min 43 s** | **3 min 11 s** | **2 min 26 s-3 min 4 s** | **2 min 23 s** | **1 min 47 s-2 min 7 s** |

"Before" is `main` and the pull requests of 10 December (#203-#205, and
`main` after #205, whose CI job took 3 min 56 s). The build takes longer when
a change touches a header that many files include, or after `main` was
merged in (the "snapshot unpacked" run above). "Snapshot made" is the first
run on a runner image (or after the package list or
`scripts/ci/apt-install.sh` changed): apt installs, then the snapshot is
made. Later runs on the same image unpack it instead; more runs are in
pull request 209's description.

The tests are what is left. They keep the 4 cores busy (about 80 % on
average with `ctest -j 12`, near 100 % in the middle), and about half of
that is Mesa's software OpenGL (llvmpipe) drawing the video in the window
tests. A build with optimisation (`-O1`), fewer llvmpipe threads
(`LP_NUM_THREADS=0`), cheaper mpv scaling and less debug information (`-g1`) each
made no difference to the tests' time, measured locally on 4 cores (`-g1`
does shorten the build: below). On CI the end
was set by a few long window tests, not by the cores: on 11 December the
longest shares (`tst_window_size_2of2`, `tst_big_folder_2of2`,
`tst_window_1of2`) took 63-110 s each and ended last. In three shares of
every N-th function they still came out uneven (78 s against 38 s), and
then every one of the 12 slots was taken until the timing tests at the end:
the busy part lasted the tests' seconds over 12. Shares of even seconds and
16 slots took the local run from 96 s to 89-91 s.

How the time is kept down, all inside the one job:

- **CI tests run side by side** (`ctest -j 28`, at most 16 of them busy). Every test that opens a
  window gets a virtual display of its own (`tests/tools/with-xvfb.sh`,
  `-DVP_TEST_OWN_DISPLAY=ON`); if Xvfb doesn't start, it prints Xvfb's own
  error output and starts it once more before the test fails (when both
  starts hang, measured 23 s lost on an idle machine and about 29 s under
  heavy CPU load). `tst_big_folder`, mostly real-time waits, runs as
  three processes that share out its test functions
  (`tests/tools/qtest-shard.sh`, `-DVP_TEST_SHARDS=3`), and
  `tst_window`, the longest (about 356 s of functions beside the others on
  CI), as five: in three, one of its shares ended the busy part on CI
  (160 s on the slower runners, against 132-136 s for the other two) and
  the timing tests waited for it (here, one or two window shares ran alone
  for 10-14 s, the cores 10-40 % busy); in five they end with the other busy
  tests (the tests took 137-138 s on 4 cores here against `main`'s
  150-169 s, the same CPU time, 18 December 2026). `tst_window_size` runs
  as five too since 22 December 2026: in three, its shares had become the
  last to end. `tst_vanished_files` runs as three since 23 December 2026:
  whole, it had grown to 99 s on CI, and was the last busy test to end, 7 s
  after the next one. Each share runs
  with its own home folder so saved settings stay apart; together they run
  every function. The shares get about the same seconds each, by how long
  each function took in a whole run (`tests/shard-seconds.txt`, written by
  `tests/tools/shard_seconds.py`; a new function counts as its program's
  average until the file is written again). `tst_seek` is split the same
  way. `tst_player` (about
  140 s one function after another, headless; 145-185 s on CI beside the
  other tests) runs as ten: Qt 6.4.2's watchdog caps most of each process
  at `QTEST_FUNCTION_TIMEOUT`, which was 60 s, and in three CI's shares
  took 52-64 s, one of them stopped at 60 s; in five they took about
  30-40 s, until with 121 functions one
  share took 60.7 s on CI (#392), so six; the tests of playback waiting at
  a download's edge added about 23 s, so seven; the steady download's
  next stop and the stop as a download comes whole near its end added
  about 10 s, so eight; reading a Matroska download a whole cluster at a
  time added about 28 s (about 45 s a share in eight), so nine (20-40 s
  each beside a full run here); timing raw TrueHD and MLP added about 6 s,
  so ten. With ten, CI's shares still took 45-65 s (18 December 2026), up to
  the 60 s limit, so it is 120 s now for every test of `vp_add_test`
  (`VP_QTEST_FUNCTION_TIMEOUT` in `tests/CMakeLists.txt`): Qt 6.4.2 starts
  the watchdog's clock again only when its thread happens to wake between
  two test functions, which it mostly misses. Its shares start first,
  before the window tests (their `COST`), and three long-radio functions,
  which read
  a 2.5-hour file with all the CPU they get (2-6 s alone, 12-24 s beside
  the other tests), count by their time beside the others
  (`tests/shard-seconds-busy.txt`), so no share holds two: the two shares
  that did took 47-50 s on CI, started 80 s in, the others 28-31 s. The timing-sensitive tests
  (`tst_playlist`, whose background-scan test expects the window's thread to
  keep up, `tst_seek` and `tst_launch`) don't run beside the busy window
  tests: they run together once every other test has ended (`DEPENDS` in
  `tests/CMakeLists.txt`). `tst_playlist` runs there as three shares
  (`tst_playlist_1of3`...; no display), about 4 s each: whole, it took
  11-22 s on CI, mostly its own CPU, and was the last of them to end while
  the rest of the machine sat idle. The quit checks with a drive that doesn't answer
  (`app_close_with_drive_silent` and the three after it), which time the
  app's exit against 1 s or 3 s, run last of all, together, after those:
  beside the busy tests every program waits its turn for a core, and the
  app's exit took up to 1.8 s there with nothing slow in the app. The
  longest tests start first: every test of 2 s or more has a `COST`, its
  median time on CI on 13 December (`vp_test_seconds` in
  `tests/CMakeLists.txt`, a sharded program's total split among its
  shares), so ctest starts them longest first whatever its own record of
  earlier runs says. A test with no `COST` starts after all of those, at the
  end of the busy part, and the timing tests wait for it: `tst_no_opengl`,
  new and without one, held them back by up to 14 s that way. The step
  **Long tests started late** names a test of 5 s or more that has none
  (`tests/tools/late_starts.py`); add it to `vp_test_seconds` with its CI
  time. The tests share one shader cache (`MESA_SHADER_CACHE_DIR`): the
  sharded and display-scaled window tests each get a home folder of their
  own, and each compiled the software OpenGL's shaders again, a few seconds
  of CPU each. With both, the tests took 125 s on 4 cores here, against
  148-150 s before (the build and the tests keep CI's 4 cores busy, so
  CPU saved is time saved). Light tests that
  disturb no timing (`vp_light_tests`: scripts, headless checks,
  `tst_player`) start with the busy ones but don't hold back the quiet
  tests at the end. Each busy test takes one "heavy" place of the 16 that
  `tests/ci-resources.json` gives ctest (its `RESOURCE_GROUPS`) and one
  "busy" place of 19, and ctest runs up to 28 tests in all: the script
  checks take no place, and run beside the 16. `tst_player`'s shares take a
  busy place each but no heavy one: beside 16 busy tests, on 3 cores (a
  slow runner) or 2, their long Ogg and growing-file functions ran out of
  time (16 December 2026), and with 19 busy places all ten start at once
  with the nine longest busy tests (in 16 places, with `tst_window` in five
  shares, three would wait for a place, and start in the busiest stretch).
  At most 16 busy tests run at once, as before. The share
  with `fitUsesTheFrameItGetsBackWhenItComes` starts first (`COST`), while
  those shares, which mostly wait, hold 10 of the 19 places: in the middle of
  the run, 3 cores made it miss all three tries in 2 of 6 runs. The quiet tests at the end run in
  shares too: `tst_seek` in five, `tst_seek_keys_without_system` in two.
  `tst_launch` stays one test: as two shares side by side it failed its
  hand-over of several files opened together once in 9 runs on 3 cores.
  On 17 December 2026, against main on the same machine
  (`taskset`, ctest's saved timings cleared before each run): 4 cores
  119 s twice against main's 129 s twice; 3 cores 142-149 s in five runs
  against main's 146-150 s in three; every test passing in all of them. A `ctest` run without the
  resource file (`scripts/local/test.sh`) ignores the busy places.
  One after another the tests take ~130 s; side by side about 46 s.
  About a quarter of the tests' CPU on CI is Qt putting each test window
  together again, in software, after every change to its widgets (a
  window with an OpenGL widget in it is put together whole each time);
  so the tests' time follows how many window tests there are.
- **The clips play in eighteen lanes** (`tests/formats/play_lanes.py --lanes 18`;
  ten until file types batch 10, fourteen until batch 11, 16 December 2026),
  each on its own display, split so that each lane takes about as long;
  the step fails unless every clip has exactly one result. Since batch 11
  the app starts in a 480x300 window (`play_clips.py --window`; 960x600
  before), Mesa draws on the app's own thread (`LP_NUM_THREADS=0`) and
  each lane's screen is 1024x768: the cores were full while the lanes
  played, and drawing in software was most of it. In Ubuntu 26.04 in
  Docker on 4 cores, the 445 clips of that day took 118-123 s in fourteen
  lanes as before, and 79-85 s with all of this; held to 3 cores, 137 s
  and 90-101 s (`formats.yml`, the step's comment). The measurements below
  are from before. Each clip cost about 1 s more than its length (the app
  starts anew for it), so lanes, not cores, set the pace. For the 288 clips of 14
  December 2026, in Ubuntu 26.04 in Docker on 4 cores with every clip
  passing: six lanes 126 s (CI's: 128 s), seven 112 s, eight 108 s, ten
  77-93 s; held to 3 cores, ten lanes 87-111 s; held to 2 cores, 107-110 s.
  On GitHub, ten lanes played them in 81-101 s. For the 426 clips of 16
  December 2026, in the same Docker, every clip passing: on 4 cores ten
  lanes 123.5 s, twelve 109-111 s, fourteen 102.6 s; held to 3 cores, ten
  134.1 s, twelve 125.8 s, fourteen 120.7 s (`formats.yml`, the step's
  comment). FFmpeg
  makes the clips while the app builds, as many at a time as there are
  cores (`--jobs`): about 9 s for all of them, against 18 s one by one.
- **The clips are made once per change to what makes them.** The format
  check keeps the clips it made in GitHub's cache, keyed on the scripts
  that make them (`generate_clips.py`, `offered_clips.py`), the samples and
  test media they copy, the app's list of offered types (`MediaFiles.cpp`)
  and the runner image with its package list. A run with the same inputs
  plays the same clips without making them: making them took about 45 s
  of CPU on 4 cores here for 235 of them (more for the 364 of 16 December
  2026), while the app built beside it on the same cores.
- **mpv's built-in scripts stay out of the player** (the app's own change,
  `playback::builtinScriptOffOptions()`): the stats overlay, the console
  and the others could never be reached in the app, yet each player
  started a Lua interpreter for each, and the console read all of mpv's
  messages. On 4 cores here, 1-5 % of the tests' CPU (two whole runs each).
- **The packages come from a snapshot** of an earlier install on the same
  runner image (below): a few seconds instead of 33-57 s of apt and dpkg.
- **CI compiles with `-g1`**, not Debug's `-g` (`ci.yml`, Configure): line
  numbers and function names, which the crash reports' backtraces use,
  without the full description of every variable and type; Debug's asserts
  are untouched. A change to a header that many files include (`MpvPlayer.h`:
  32 files) has the compiler cache miss 35-40 files, which took 33-60 s of
  the job on 13-14 December 2026. On 4 cores here, such a build (38 misses)
  took 29.5 s against 33.5 s, a cold one 45 s against 52 s, and the
  compiler cache holds about half as much per build. Also
  `CMAKE_AUTOGEN_ORIGIN_DEPENDS=OFF`: a test's moc no longer waits for the
  app's libraries (nothing it reads is generated by them), so the long test
  files start compiling at once. Tried and not taken: precompiled Qt
  headers (10 % less compiling, but a 150-200 MB file per group of programs
  in a 200 MB cache).
- **CI compiles with Clang 18, not GCC**, since 24 December 2026 (`ci.yml`,
  Configure): the same files in about a sixth less time (37 files, as #707's
  run compiled: 26.8-27.3 s against 32.2-32.7 s on 4 cores here). It was
  tried earlier in the month, when a run had more room, and not taken then
  for 3 s. The tests run as fast as in GCC's build (their 22 heaviest: 195
  CPU s against 197). By its number, `clang++-18`: the runner image has
  several, and the compiler cache's key names this one.

  What the checks lose by it, and what they don't. Neither compiler makes
  what is shipped: MSVC makes the Windows app and Apple's Clang the Mac's.
  GCC still builds the app, without the tests, in `formats.yml` (Release,
  on the pull requests that start it), and everything in
  `scripts/local/linux.sh` and `test.sh`. So code in `src/` that GCC alone
  refuses may be seen only there, and a test that GCC alone refuses only
  on a computer. No warning fails a build, with either. The warnings that
  GCC alone gives (`-Wmaybe-uninitialized` and others of its optimiser;
  `-Wimplicit-fallthrough`, which Clang leaves out of `-Wextra`) are no
  longer in CI's log; Clang has some of its own. On the whole build of that
  day both named the same 11 places, and Clang 45 more, all `QSKIP` with
  one argument (`-Wgnu-zero-variadic-macro-arguments`), which is harmless.
- **moc reads less** (`scripts/ci/moc.sh`, `CMAKE_AUTOMOC_EXECUTABLE`): CI
  builds in a new folder and no cache holds moc's output, so moc reads all
  58 files on every run. It read the system's headers too and expanded
  `QVERIFY` and its like through the long tests, to write out the classes
  alone: 11.3 CPU s for the 58, 4.1 with the script, and 1.3 s against 0.3
  for `tst_player.cpp`, which starts to compile only then. The output is the
  same to the byte for all 58. A file whose `#if` asks about a name that
  the system's headers may set gets them as before: a test function that
  moc leaves out never runs, and nothing says so. `ci_moc_same_output`, one
  of the tests, holds the script to plain moc's output on both kinds of
  file.
- **Qt's most used headers are read once per build**
  (`cmake/QtHeadersOnce.cmake`, `VP_QT_HEADERS_ONCE`, Clang's precompiled
  headers): with this, Clang and moc.sh together, #707's change (48 of 179
  files, its base's cache there) built in 22.0-22.7 s on 4 cores here,
  against 40.1-41.8 s before (three builds each, 24 December 2026), and in
  half the processor time (79 s, not 153). About a second of each file's
  compiling went into reading `<QObject>`, `<QTest>` and `<QWidget>` and
  what they include, and a changed header compiles 35-50 files. ccache keeps
  the three as it keeps objects, so a build that compiles nothing doesn't
  make them either (the cache of one build grows from 38 to 70 MB with
  them). Whole groups of Qt headers, with GCC, were tried earlier and not
  taken (above); these hold only what each file that gets one includes
  anyway.

  A precompiled header hides a missing `#include`, which would then fail
  only on the owner's computers. So `ci_qt_headers_hide_nothing` follows
  the `#include` lines of every file that uses one, and fails for a file
  that doesn't reach the same headers itself. It can't see that a header
  uses `QString` a line before the one that includes it; `formats.yml` and
  every build on a computer can. `scripts/local/linux.sh` and `test.sh`
  build without this, as before.
- **`<QVariant>`, not `<QVariantList>` or `<QVariantMap>`, in a header.** In
  Qt 6.4 those two names bring in Qt's JSON values, which almost no file
  that includes the player's headers uses.
- **The build is configured while the compiler caches download**
  (`scripts/ci/in-background.sh`), and GitHub is asked for the name of
  `main`'s newest cache while the packages unpack: steps run one after
  another, and those mostly wait. On #707's run at `721f2fd` configuring took
  3.9 s of the job and asking 1.9 s. The Build step waits for the first,
  the install step for the second, and each fails if its command failed.
- **The longest test files compile first** (`VP_SHORT_COMPILE_JOBS=4`,
  `tests/CMakeLists.txt`): at most 4 of the other files compile at once,
  and `tst_player.cpp`, `tst_window.cpp`, `tst_playlist.cpp`,
  `tst_window_size.cpp` and `tst_big_folder.cpp` take Ninja's other 2
  places as soon as their moc is done. Ninja (1.11) started the files that
  were ready in the order they are written, the app's libraries first, so
  `tst_player.cpp` (16-19 s on 4 cores) began late and was compiled alone
  at the end. On 4 cores here, 18 December 2026: a change to
  `LocalStreams.h` and `tst_player.cpp` (19 files, like #568) 21.5-22.2 s
  to 18.0-18.3 s; #561's change (70 steps, the cores busy throughout)
  25.7-25.9 s to 24.7-24.8 s; a build from nothing 69 s to 61 s.
  CI builds in a new folder each time, so all 39 moc steps run on every
  run, in the places the 4 other compiles leave, and a long file waits for
  its own: on 15 runs of 18 December 2026 `tst_player`'s moc ended 3.5-30 s
  into the build, later the more files there were to compile.
  `tst_window.cpp` waits for its copy of the app's resources (rcc) as well.
  Splitting `tst_player.cpp` into two or three files was measured and not
  taken (18 December 2026, 4 cores here, each build in a new folder as on
  CI). Alone, the longest part took 10.8 s or 8.1 s against 16.4 s for the
  whole file, but the parts took 2.5-5 s more CPU in all. A change to
  `tst_player.cpp` alone built in 16.2-16.7 s as two files and 14.5-15.1 s
  as three, against 19.7-21.6 s; `LocalStreams.h` with it 23.7-24.3 s and
  23.7-23.8 s against 28.7-32.6 s; `MpvPlayer.h` with it 46.5-50.6 s and
  51.6-56.8 s against 42.3-43.0 s, the extra files taking the long files'
  places so that `tst_window.cpp` started later. That last build kept the
  4 cores 93 % busy: only fewer or cheaper files to compile shorten it.
- **`MpvPlayer.h` has only what the rest of the app can use.** 32 of the
  build's files included it, the longest tests among them, and it changed in
  58 of the 422 commits of 12-22 December 2026: each time, those 32 were
  compiled again (35-63 s of the job on GitHub, the cores busy throughout),
  and that took the first runs of #660 and #661 to the tests' stop. 34 of
  the 58 touched only its private part, which is in `MpvPlayerPrivate.h`
  now (`MpvPlayer::Private`): only `MpvPlayer.cpp` includes that, so a
  change there compiles 2 files again (`MpvPlayer.cpp`, once for the app
  and once with the test hooks). Held to 2 cores here, each build in a new
  folder as on CI, 22 December 2026: 37 s, not 113 s (31 s with nothing to
  compile); on 4 cores 20 s, not 55 s. A change to `MpvPlayer.h` itself
  still compiles every file that includes it (30 since `MainWindow.h`
  doesn't, below). A header that `MpvPlayer.h`, `MainWindow.h` or a test's
  shared header includes costs the same: keep what changes often out of
  them.
- **So has `MainWindow.h`.** 19 of the build's files include it, the
  longest window tests among them, and it changed in 33 commits on `main` of
  12-23 December 2026, 20 of which touched only its private part. That part
  is in `MainWindowPrivate.h` now (`MainWindow::Private`), which only
  `MainWindow.cpp` includes: a change there compiles that one file again.
  Here, each build in a new folder as on CI, 23 December 2026: 8 s, not
  26-29 s, on 4 cores (5 s with nothing to compile), and 12 s, not 49 s, on 2
  (9 s). A change to `MainWindow.h` itself still compiles all 19. (On a pull
  request, `formats.yml` starts for `src/ui/MainWindow.*`, which isn't
  `MainWindowPrivate.h`: a change to that header alone starts CI only.)
- **The shares get even seconds.** A function `tests/shard-seconds.txt`
  times at 0 s counts as 0 when the shares are made, not as the program's
  average: as the average, `tst_seek`'s `measure` gave one share 4 s more
  than another (9, 12 and 14 s; now 11-12 s each), and the quiet part of the
  run waits for its longest share.
- **The quit checks end together.** `app_quit_with_look_stuck`'s six kinds
  of stuck look run as two tests (`app_quit_with_read_look_stuck` has the
  two that read the film, and the app's start), so the last part of the run takes about 3.5 s,
  not 6.5 s; each exit took the same 0.5-0.6 s with five at once as with
  four, also held to 2 cores.
- **CI links with mold** (`-fuse-ld=mold`): linking the ~25 test programs
  and the app took GNU ld about 5 s of the build on 4 cores, mold about 1 s.
- **The window tests that aren't about the window's size draw half the
  pixels.** On displays of their own (`VP_TEST_OWN_DISPLAY`: CI and
  `scripts/local/linux.sh`), the windows of `tst_window`, `tst_seek` and
  `tst_access` start 300 px tall (200 px since 22 December 2026, below) at
  their usual width (`ShortWindow.h`,
  `VP_TEST_WINDOW_HEIGHT` in `tests/CMakeLists.txt`). Mesa's software
  OpenGL draws every video frame and every change to the window pixel by
  pixel, so its CPU follows the window's area: on 4 cores here (14 December
  2026), those seven tests took 93 CPU s alone against 141, and whole runs
  of all tests 442 CPU s against 468 (121.6 s against 127.9 s, three runs
  each). The width stays, so the controls lay out as on the owner's
  computers; the short window is centred where the usual one would be, so
  the pointer the display starts at the screen's centre rests on the
  picture, not on the controls. A build with coverage ran exactly the same
  lines of the app and of the three test files at both heights (two runs
  each). On 17 December 2026 `tst_big_folder`, `tst_open_files` and
  `tst_odd_names` started short too: on 4 cores here their five tests took
  37.7 CPU s alone against 51.5 (three runs each), and whole runs, against
  main on the same machine, took 194-206 s against 198-207 s on 2 cores
  (three pairs, the change faster in each) and 110-112 s against 114-115 s
  on 4 (two pairs). Their windows' size is not what they check: the one
  check of `tst_open_files` on the size the person gave sets that size
  itself, as `tst_big_folder` sets the first-start size for its message,
  and `tst_big_folder`'s stalls already leave out the window's software
  composing. A build with coverage ran exactly the same lines of the app
  and of their three test files at both heights (one run each, 11,531
  lines), and each still fails at 300 px on a fault planted in what it
  guards (a stalled window, a held picture left on screen, a mangled file
  name in the title). The tests of the window's size and of Fit (`tst_window_size`,
  `tst_screens`, `tst_shipped`) keep their sizes, and the owner's Mac and PC
  open every test window at its usual size. A smaller width (640x400) saved
  as much but lays the controls out narrower, and wasn't taken; neither
  were cheaper mpv scaling, no dithering, fewer llvmpipe threads or a 16-bit
  display, which saved under 10 %. 200 px tall, with `tst_cloud_files`, since
  22 December 2026: the functions of `tst_window` took 12.4 CPU s against
  14.9, and those of `tst_seek` 4.3 against 5.9. A build with coverage ran
  every line of the app that it ran at 300 px (12,498 lines). The tests that
  press or drop on the playlist's fourth row ask for the 300 px it needs
  (`shortwindow::roomForRows()`).
- **The tests' own work is small.** On 22 December 2026 the slowest
  runners reached the stop at 280 s, so the dearest test functions were
  measured one by one and made cheaper, with the same checks (whole runs'
  times are in the pull request of that day):
  - Mesa draws a video's every frame, whoever looks. So the solid clips
    (`tests/data/color_*`), which only have a size, show 1 picture a second
    and not 5, and the tests of the window's size run on smaller screens of
    the same shape: 1280 x 800, and 1280 x 720 under openbox. The screens
    of real computers and their scalings stay (`tst_window_size_at_...`).
  - PowerShell takes most of a second to start. A script's cases now run in
    one PowerShell, each in a runspace of its own
    (`tests/packaging/powershell_cases.py`), and the reader of
    `explorer_open_test.py` is compiled once.
  - Two sort tests look at every three names of about 1,500. They compare
    64 at once, as bits.
  - In a chained Ogg recording, FFmpeg files each packet among those of the
    pieces before and moves the later ones along. So two tests of a
    2.5-hour one have four short pieces before a long one, not five of 30
    minutes. One case of one of them
    (`longChainedOggSeekAsItLoadsWaitsForTheReading`, a skip right after a
    drag of the bar) keeps five of 30 minutes: it needs mpv to read for
    longer than the player's 1.5 s seek watchdog waits.
  - `sizing/BlackBars.cpp` reads every pixel of a frame, so a Debug build
    optimises it too; `player/VrView.cpp`, which compares the halves of a
    wide picture, since 24 December 2026.
  - A test that takes the best of three rounds stops at the first round
    that is good enough.
  - A test that watches for a state that must never be seen, not even for a
    moment, looks after each turn of the event loop that did something
    (`tests/EveryTurn.h`, 24 December 2026). It used to turn the loop as
    fast as it could, a whole core for as long as it watched. It sees no
    less: a wrong state of 1 ms, planted in the player, was caught in 28 of
    32 runs, and in 18 of 32 the old way.
  - `tst_hdr_colour` looks at colours, not at the window: 300 px tall
    since 24 December 2026, so that its picture stays larger than its clips.
  - Tried on 24 December 2026 and not taken, each worth less than the
    machine's own swings: at most 60 pictures a second from Mesa, other
    settings for malloc and PowerShell, a shader cache filled beforehand.
- **Resource code stays in the compiler cache.** rcc writes each resource
  file's date into the code it makes, and a checkout gives every file a new
  date; `QT_RCC_SOURCE_DATE_OVERRIDE` in both workflows fixes the date, so
  the 20 programs' resource code no longer misses ccache on every run.
- **A change to the media file rules rebuilds 7 files, not 24.**
  `main` can't read a pull request's compiler cache, so after a merge it
  compiled again whatever the change touched (until the merged pull
  request's cache came along as an artifact, under Caches). `playlist/MediaFiles.h`
  changed in four of the merges of 15 December 2026, and reached most of the
  window tests through `FolderScan.h` and `MainWindow.h`: 24 files to
  compile (40 misses and a 65 s build on `266d992`). `FolderScan.h` needs
  only `media::LeftOut`, now in `playlist/LeftOut.h`; a change to
  `MediaFiles.h` now compiles its own code, `FolderScan.cpp`,
  `Playlist.cpp`, `MainWindow.cpp` and the three tests that use it.

## Caches

- **The installed packages' snapshot** (`~/apt-snapshot`, see
  `scripts/ci/apt-install.sh`): every file under `/usr`, `/etc`, `/var/lib`
  and `/var/cache` that installing the packages made or changed (programs,
  libraries, dpkg's own records, the users and caches the packages' scripts
  made), about 100 MB compressed. The first run on a runner image installs
  with apt (below) and then makes it, a few seconds more; later runs on the
  same image unpack it instead of running apt, and check that dpkg then lists
  exactly the packages it listed after that install (else they install with
  apt). The key names the runner image (`ImageOS`, `ImageVersion`), the
  package list and the install script, so a new image, a changed list or a
  changed script makes a new snapshot. GitHub updates the image about once a
  week: the first run after that, on `main` and on each pull request, takes
  the slow way once.
- **apt**, for runs without a snapshot: the downloaded `.deb` files and the package lists that chose
  them (`~/apt-cache`, see `scripts/ci/apt-install.sh`). With both cached,
  apt installs without `apt-get update` and without downloading; without
  them, or for a package new to the list, it updates and installs as before.
  The key changes with the workflow file (where the package list is) and the
  install script. The runner's own package lists can't be used: they are
  older than the cached files.
- **ccache**: the compiler cache, saved after every run and restored from the
  newest one (key `ccache-linux-debug-g1-clang18-`: objects built with `-g1`
  by Clang 18). The last step saves it (`actions/cache/save`, `if: always()`), also when a
  test failed or the tests reached their stop: with `actions/cache`'s own
  save, only a job that passed saved it, so after a failed run on `main`
  every later run compiled that run's files again (64-72 s builds on 14
  December 2026, which then reached the stop themselves). A pull request's caches are visible only to that pull request
  (a run started by hand on its branch doesn't see them); `main`'s to all.
  After the build it keeps only what that build used (`ccache
  --evict-older-than`, the build's own length): restored files keep their
  dates, so ccache's own clean-up at `CCACHE_MAXSIZE` threw out first the
  files compiled longest ago, the ones that never change. Until 13 December
  2026 the cache was over its 200 MB on every run (32-53 clean-ups during
  each build), and even a re-run of the same commit compiled 15-18 files
  again. A change to the key's fixed part (`-g1`, pull request 373) leaves
  every run without a cache until `main` has saved one under the new key:
  the first run on `main` after it compiled everything (a 96 s build on 14
  December 2026), and the runs after it found the cache again (10-25 s).
  So it is again with the change to Clang (24 December 2026): a pull
  request's first run under the new key compiles all 165 files, and on the
  slowest kind of runner that may take it near the tests' stop (39.6 s here
  on 4 cores, about as long as 48 files took before). It saves its cache all
  the same, so running a stopped job again has the usual room.
  Change that part only with the compiler flags it stands for.
- **A merged pull request's compiler cache, for main** (artifact
  `ccache-pr-<number>`, kept 7 days): GitHub's caches are scoped, and a run
  on `main` reads only `main`'s, so the first run on `main` after a merge
  compiled again all that the pull request changed, which the pull
  request's own runs had just compiled (17 December 2026: a 70 s build
  and 23 s of room after #527, 38 s and 56 s after #528; 5 s and 16 s on
  a re-run). Artifacts have no such scope. Each run of a pull request from
  this repository's own branches (not a fork's) writes every compiler cache
  entry its build uses to a folder of its own (ccache's remote storage with
  `CCACHE_RESHARE`), and uploads it, about 20 MB, uncompressed, since the
  entries are. A run on `main`, or one started by hand on a branch, that
  has no exact cache asks GitHub which pull request its commit came from
  (`scripts/ci/fetch-pr-ccache.sh`) and reads that pull request's newest
  artifact as ccache's read-only remote storage: ccache looks in `main`'s
  restored cache first and there only for what it lacks, and copies each
  hit into the local cache that the job then saves. ccache checks each entry
  as it checks its own, so an entry that doesn't fit is a miss. Without a
  pull request or an artifact (a commit made straight on `main`, an
  artifact more than 7 days old) the build runs on `main`'s cache alone, as
  before. The Build step's statistics show the remote storage's hits.
- **`main`'s newest compiler cache, for a pull request**: GitHub restores a
  pull request's own newest cache ahead of `main`'s, however old, but each
  run of a pull request builds it merged with `main` as `main` is then. So
  once `main` had moved on, the build compiled again what `main`'s runs had
  compiled already: 48 of 165 files on #557's run at `51aeb56` (79 s of
  the job on a slow runner, 6 s of room) and 37 on #561's at `be4311b`
  (70 s, 20 s of room), 18 December 2026. A pull request's run that has a
  cache of its own, but none for its very commit, now looks up `main`'s
  newest by name (`scripts/ci/main-ccache-key.sh`, the caches API, `actions:
  read`) and restores it first; its own is then unpacked over it, so each
  file is found in one or the other, and an entry both hold is the pull
  request's. #557 at `51aeb56`, built here on each: 49 files compiled on
  its own cache (59 s), 31 on `main`'s and its own (44 s), the 31 its own
  changes need. A pull request's first run gets `main`'s newest as its own
  anyway, and a re-run its exact cache, so neither looks it up.

## Adding to a workflow

Add steps to the existing job rather than a new job, and new tests to the
existing `ctest` run, which runs them side by side. A new test program that
opens a window needs `${VP_DISPLAY_LAUNCHER}` in front of its command (see
`tests/CMakeLists.txt`). Time the new step on a 2-core Linux machine first and keep the run under 3 minutes of steps, which
leaves room for GitHub's overhead under the job's timeout. Anything that
needs Windows or macOS goes into the scripts run on the owner's computers.
