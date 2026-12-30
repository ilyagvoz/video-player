# CI: what runs on GitHub

The rule for this repository's GitHub Actions:

- **Linux runners only.** No macOS or Windows runner, ever. The Windows and
  macOS builds, the installers and their smoke tests run on the owner's own
  computers ([packaging/README.md](../packaging/README.md)).
- **No workflow run takes more than 5 minutes in total**, counting every
  job: "never more than 4-5 minutes total per workflow run across all jobs", in
  the owner's words. GitHub rounds each job up to a whole minute, so each
  workflow is one job, and that job's `timeout-minutes: 5` is the hard cap.

Check a workflow against this rule before pushing a change that would start it.
A commit message with `[skip ci]` starts nothing.

How the runs were made to fit, with every measurement from December 2026, is in
[archive/ci.md](archive/ci.md).

## The workflows

| Workflow | What it proves | When it runs |
|---|---|---|
| `ci.yml` | The third-party notices match the build. One Debug build compiles. Every test in `tests/CMakeLists.txt` passes on virtual displays with software OpenGL. | Every pull request, every push to `main`, by hand |
| `formats.yml` | The real app plays about 600 short sample files to their end, in every file type the app offers, and refuses the controls that must fail. After a skip in a file of steady sound, the sound is the file's own at that place. ([tests/formats](../tests/formats/README.md)) | Every push to `main`; a pull request only when it changes playback (the list is in the workflow); by hand |
| `clips-ffmpeg9.yml` | FFmpeg 9.1, which the Mac and PC checks use, makes the same sample files, none longer than it should be | Only when the clips, that FFmpeg or the check change |
| `ffmpeg-patches.yml` | Video Player's own [fixes to FFmpeg](../packaging/ffmpeg-patches/README.md) fix what they say, and each fault comes back without its patch | Only when the patches, their check or the Mac's FFmpeg change |
| `libplacebo-patches.yml` | The same for its [fixes to libplacebo](../packaging/libplacebo-patches/README.md) | Only when the patches, their check or the Mac's libmpv build change |

A change that touches only documentation (`*.md` at the top, `docs/`, any
`README.md`) starts neither CI nor the format check. A newer push cancels the
older run on the same branch.

What each test covers is said at the top of its file in `tests/`.
[CLAUDE.md](../CLAUDE.md) names the tests to run for each part of the code.

## A test that hangs

It fails by name inside the cap, not at it. The tests' own limits are longer than
the job, so each workflow keeps a clock from its first step:

- `ci.yml` stops ctest 4 min 40 s after the job began (`--stop-time`). Every test
  still running prints its output as `***Timeout`.
- `formats.yml` stops its lanes at the same moment (`play_lanes.py --stop-at`),
  and names each with the clip it was playing. Each clip has a 60 s limit of its
  own too.

Both print how long before that stop they ended ("room"), and warn under 40 s. A
normal run must leave more than that.

A Fit that never comes fails its test at once: the window tests wait for one with
`VP_TRY_FIT` and `VP_TRY_FITS` (`tests/FitWait.h`), which end as soon as the
player says it dropped the Fit.

## What makes a run short

- The tests run side by side (`ctest -j`), each window on a display of its
  own. The longest programs are split into shares (`VP_TEST_SHARDS`), and the
  longest start first.
- Tests that measure time run alone at the end, so that a busy machine doesn't
  fail them.
- Mesa's software OpenGL is most of the cost. Tests use small windows where the
  size doesn't matter (`tests/ShortWindow.h`).

## Caches

| Cache | What it holds | A new one is made when |
|---|---|---|
| Installed packages (`scripts/ci/apt-install.sh`) | Every file that installing the packages changed; unpacked instead of running apt | The runner image, the package list or the script changes |
| apt | The downloaded packages, for a run without that snapshot | The workflow file or the script changes |
| ccache | Compiled files, saved after every run, also a failed one | Every run; its fixed key part stands for the compiler and its flags, so change it only with them |
| `ccache-pr-<number>` (an artifact, kept 7 days) | What a pull request's build compiled, for `main`'s first run after the merge (`scripts/ci/fetch-pr-ccache.sh`) | Each run of a pull request |

GitHub lets a run on `main` read only `main`'s caches. A pull request reads its
own, on top of `main`'s newest (`scripts/ci/main-ccache-key.sh`). After a change
to a cache's fixed key part, the first run compiles everything.

## Adding to a workflow

- Add steps to the existing job, not a new job, and tests to the existing `ctest`
  run.
- A test program that opens a window needs `${VP_DISPLAY_LAUNCHER}` in front of
  its command (see `tests/CMakeLists.txt`).
- Time the new step on Linux first (`scripts/local/linux.sh` on a Mac), and keep
  more than 40 s of room before the stop.
- Anything that needs Windows or macOS goes into the scripts run on the owner's
  computers.
