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
| `src/player` | `tst_player`, `tst_seek`, `tst_startup_trace` (in lite already) |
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
  but plain lite): mouse and keyboard must be left alone.

# GitHub Actions

The owner's minutes are limited. Linux runners only, never macOS or Windows;
a workflow run stays within 4 minutes in all (`timeout-minutes` on every job).
Before a push or PR, read which workflows it starts.

# Installing on the owner's PC

Only after a lite run with the changed area passed. Install over the copy that
is there, as the installer's `/CURRENTUSER` update does: uninstalling first (as
the smoke test in `build-windows.ps1` does) can reset the owner's default video
app. If Video Player is running, ask the owner to close it; never end it.
