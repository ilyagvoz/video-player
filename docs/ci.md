# CI: what runs on GitHub

The rule for this repository's GitHub Actions:

- **Linux runners only.** No macOS or Windows runner, ever. The Windows and
  macOS builds, the installers and their smoke tests run on the owner's own
  computers ([packaging/README.md](../packaging/README.md)).
- **No workflow run takes more than 4-5 minutes in total**, counting every
  job. GitHub rounds each job up to a whole minute, so each workflow is one
  job, and that job's `timeout-minutes: 5` is the hard cap.

Check a workflow against this rule before pushing a change that would start
it (a commit message with `[skip ci]` starts nothing).

## The workflows

| Workflow | Job | What it proves |
|---|---|---|
| `ci.yml` | Linux (build, tests, window test, app quits cleanly) | the notices match the build; one Debug build; `tst_player`, `tst_playlist`, `tst_sizing` (the window-size rules), `app_quit_clean` (the app plays a clip, quits and exits 0, with Debug asserts on), `tst_window` (the real window), `tst_window_size` (the kept size and the Fit button, with `VP_REQUIRE_PIXELS=1` so a blank picture fails) and `tst_big_folder` (a 2,000-file folder opens in order without freezing the window, also on a simulated slow drive, and what happens while a folder is still being read, about 16 s), and `tst_seek` (the picture follows keys, clicks and drags; [seeking.md](seeking.md)) on a virtual display with Mesa's software OpenGL |
| `formats.yml` (with the format test) | Play formats on Linux | FFmpeg makes ~50 sample files in 20+ containers and codecs plus two controls that must fail; the real app plays each to the end |

Both run on pushes to `main`, on pull requests, and by hand (Actions tab →
the workflow → **Run workflow**). A change that touches only documentation
(`*.md` at the top, `docs/`, any `README.md`) starts neither. A newer push
cancels the older run on the same branch.

## How long a run takes

Measured on 6 December 2026 on a 2-core Ubuntu 24.04 machine, the size of
GitHub's standard Linux runner for a private repository, running each
workflow's own `run:` steps. GitHub adds roughly 15-30 s per job for setting
up the machine, checking out, and restoring and saving the caches.

`ci.yml`:

| Step | First run (no caches) | Typical run (caches warm) |
|---|---|---|
| Notices check | 0.1 s | 0.1 s |
| apt install (Qt 6, libmpv, Ninja, Xvfb, ccache) | 30 s | 12 s |
| Configure | 0.6 s | 0.7 s |
| Build (Debug, with tests) | 26 s | 3 s |
| Tests (5, under Xvfb; `tst_window` is 26 s of it) | 32 s | 32 s |
| **Steps in total** | **89 s** | **47 s** |
| With GitHub's overhead, about | 2 min | 1-1.5 min |

The tests have grown since: `tst_window_size` (about 55 s),
`tst_big_folder` (about 16 s) and `tst_seek` (about 20 s) joined, and
`tst_window` takes about 75 s. On GitHub's runner on 6 December 2026 the
Test step took about 180 s and the whole job about 4 minutes 10 s (without
`tst_seek`, 21 s of it: 3 minutes 57 s), under the 5-minute timeout with
little room left: time any new test before adding it, and look for time
to win back in the slowest ones first.

`formats.yml` (all 99 sample files and 2 controls):

| Step | A run | Another run |
|---|---|---|
| apt install (as above, plus FFmpeg) | 31 s | 45 s |
| Generate clips | 15 s | 12 s |
| Build the app (Release) | 24 s | 19 s |
| Play every clip, in two halves at once | 110 s | 106 s |
| **Steps in total** | **180 s** | **182 s** |
| With GitHub's overhead | 3 min 16 s | 3 min 25 s |

(Measured on pull request 16, which added 51 rarer and damaged files of
1 s each.)

Playing the clips one after another takes ~200 s: playback is real-time, so
the machine is mostly idle, and the workflow plays two halves of the list at
once on two virtual displays and joins their results.

## Caches

- **apt**: the downloaded `.deb` files, so apt only unpacks them. The key
  changes with the workflow file (where the package list is).
- **ccache**: the compiler cache, saved after every run and restored from the
  newest one. A pull request's cache is visible only to that pull request;
  `main`'s to all.

## Adding to a workflow

Add steps to the existing job rather than a new job. Time the new step on a
2-core Linux machine first and keep the run under 4 minutes of steps, which
leaves room for GitHub's overhead under the 5-minute timeout. Anything that
needs Windows or macOS goes into the scripts run on the owner's computers.
