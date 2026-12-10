# Testing

On the owner's Windows PC, use `scripts\local\test.ps1`. It builds, runs the
tests, retries a failure once on its own, and leaves out the failures that
plain `main` has on that PC too (`tests/known-failures-windows.txt`).

| Run | Command | Time | When |
|---|---|---|---|
| Lite | `scripts\local\test.ps1` | about 10 s | After each edit, and before each local commit |
| Lite + the area | `scripts\local\test.ps1 -Only tst_window:playsBiggestFirst,...` | under 1 min | When a feature or fix seems done, and before installing it for the owner to try |
| Full | `scripts\local\test.ps1 -Full` | 4-5 min | Once, before pushing to `main` or opening a PR; after merging `main` into a branch |

Times are without the build. Docs-only changes need no run.

What to name in `-Only`:

| Changed | Tests |
|---|---|
| `src/playlist` | `tst_playlist` (in lite already), `tst_big_folder`, `tst_odd_names` |
| `src/player` | `tst_player`, `tst_seek` |
| `src/ui/WindowSizer`, `src/sizing` | `tst_window_size`, `tst_screens` |
| `src/ui/MainWindow`, keys, playlist panel | `tst_window`, `tst_access` (name functions where you can) |
| `src/main.cpp`, `src/ui/ExternalOpen` | `tst_launch`, `tst_open_files` |
| Colours, drawing | `tst_hdr_colour` |

- Run the full set once, at the end: not after every fix. After fixing what it
  found, run lite with `-Only` those functions.
- A new failure is yours until shown otherwise. Only if it looks unrelated,
  build plain `main` in another worktree and run that one function there; if
  it fails there too, add it to `tests/known-failures-windows.txt`.
- Warn the owner before a run that opens windows (anything but plain lite):
  mouse and keyboard must be left alone.
- GitHub's CI is no substitute: test here first (its minutes are limited).

# Installing on the owner's PC

Only after a lite run with the changed area passed. Install over the copy that
is there, as the installer's `/CURRENTUSER` update does: uninstalling first (as
the smoke test in `build-windows.ps1` does) can reset the owner's default video
app. If Video Player is running, ask the owner to close it; never end it.
