# Ownership

Claude is this app's primary maintainer and technical owner, by the owner's
decision (12 Dec 2026). Get things working end to end without checking in:
fix what is broken, push to `main` directly, open, review, approve and merge
pull requests, tag releases and publish them. Don't ask for approval for
the work itself. Report what was done; stop and ask only where the rules in
this file or a tool refuse something. The rules below (tests before a push,
CI minutes, the owner's own computers and files) still hold. Watch CI on
every push and pull request through to green, and fix what fails.

## Branches

- Push to `main` by default. A branch and pull request are for work that
  needs review first, or that runs in parallel with other work on the same
  files (another session, a cloud mission).
- Delete a branch once its work is merged; GitHub deletes a pull request's
  branch when it merges. Delete your local copies too
  (`git branch -d`, `git fetch --prune`).
- When a pull request closes unmerged, delete its branch unless you will
  reopen it. GitHub keeps every pull request's commits, so its page can
  restore the branch.
- Never delete the branch of an open pull request: another session may be
  working on it.

# Testing

For every session in this repository: on the owner's PC, on a Mac, in the cloud.

| Run | Windows | Linux, cloud, Mac | When |
|---|---|---|---|
| Lite, seconds | `scripts/local/test.ps1` | `scripts/local/test.sh` | After each edit, and before each local commit |
| Lite + the area, about 1 min | `scripts/local/test.ps1 -Only tst_window:keyboard,...` | `scripts/local/test.sh tst_window:keyboard ...` | When a feature or fix seems done, and before installing it for the owner to try |
| Full, 3-5 min | `scripts/local/test.ps1 -Full` | `scripts/local/test.sh --full` | Once, before pushing to `main` or opening a PR; after merging `main` into a branch |

- **Windows:** the script retries a failure once on its own, and leaves out the
  failures that plain `main` has on the owner's PC too
  (`tests/known-failures-windows.txt`).
- **Linux and cloud:** install what is missing first: the packages in
  `APT_PACKAGES` in `.github/workflows/ci.yml` (Ubuntu 24.04; `cmake` too). No
  failure is known there, so each one counts. If they can't be installed, say
  that nothing was tested; don't use GitHub's CI to find out instead. The
  tests named for the area run side by side there, each window on a display
  of its own, as on CI (half the time of one after another).
- A branch without these scripts is older than them: merge `main` first.

Times are without the build. Docs-only changes need no run.

What to name for the area:

| Changed | Tests |
|---|---|
| `src/playlist` | `tst_playlist` (in lite already), `tst_big_folder`, `tst_odd_names`, `tst_shipped` |
| `src/player` | `tst_player`, `tst_seek`, `tst_startup_trace`, `tst_cloud_files`, `tst_open_size`, `tst_no_opengl` (the last four in lite already) |
| `src/ui/WindowSizer`, `src/sizing` | `tst_window_size`, `tst_screens`, `tst_shipped` |
| `src/ui/MainWindow`, keys, playlist panel | `tst_window`, `tst_access` (name functions where you can) |
| `src/main.cpp`, `src/ui/ExternalOpen` | `tst_launch`, `tst_open_files`, `tst_shipped` |
| Colours, drawing | `tst_hdr_colour` |

- Run the full set once, at the end: not after every fix. After fixing what it
  found, run lite with `-Only` those functions.
- A new failure is yours until shown otherwise. Only if it looks unrelated,
  build plain `main` in another worktree and run that one function there; on
  Windows, if it fails there too, add it to `tests/known-failures-windows.txt`.
- On the owner's own computer, warn before a run that opens windows (anything
  but plain lite): mouse and keyboard must be left alone. On a Mac `test.sh`
  runs the tests that open windows last, in one block, with a red note on
  screen saying so (`scripts/local/hands-off.swift`, which never takes the
  focus: a window that did would leave every later test window inactive).
- Window logic can often be tested with no window on screen
  (`QT_QPA_PLATFORM=offscreen`), as `tst_cloud_files` and `tst_open_size`
  do: put files in the list with `playlist()->insert()` and `playRow()`
  (`openFiles()` holds files until the video widget is ready or says it
  can't show a picture, and it says neither before the window is shown;
  offscreen with no OpenGL, as on a Mac, a shown window plays them as
  sound, see `tst_no_opengl`), and stand
  in for what can't be had there with the `setForTest()` seams
  (`cloudfiles`, `videoprobe`).

# On a Mac

- `scripts/local/build-macos.sh` installs CMake in `deps/venv/bin`; Ninja is
  Homebrew's (`/opt/homebrew/bin`). `test.sh` finds both itself; other
  commands need them on the `PATH`.
- Apple Silicon only (arm64): no Intel build, no Rosetta run.
- The build folder's app is `com.videoplayer.app.dev`; only the `.dmg`'s is
  `com.videoplayer.app` (`make-dmg.sh`). A copy with the real ID anywhere but
  `/Applications` can become the app that opens the owner's videos: don't
  leave one in `stage/` or elsewhere, and unregister it
  (`lsregister -u <path>`) once done with it.
- Files in iCloud Drive may be only in the cloud (`SF_DATALESS`). Reading one
  starts its download and waits for all of it: a tool or test that reads
  the owner's files checks `cloudfiles::isCloudOnly()` first (`stat`, which
  reads nothing). The owner's own videos are private: numbers and
  metadata only, no frames, no titles in messages.
- The shell is zsh: `log` is a built-in (use `/usr/bin/log`), quote globs,
  and `ls` here isn't the usual one (use `find` in scripts).

# GitHub Actions

The owner's minutes are limited. Linux runners only, never macOS or Windows;
a workflow run stays within 4 minutes in all (`timeout-minutes` on every job).
Before a push or PR, read which workflows it starts.

# Installing on the owner's PC

Only after a lite run with the changed area passed. Install over the copy that
is there, as the installer's `/CURRENTUSER` update does: uninstalling first (as
the smoke test in `build-windows.ps1` does) can reset the owner's default video
app. If Video Player is running, ask the owner to close it; never end it.
