# Third-party notices

Every download carries a `THIRD-PARTY-NOTICES.txt`: what software by others is
inside, its licence, where its source can be had, and the licence texts and
copyright notices themselves. The app shows it under **Help > Third-Party
Notices** on macOS and in the right-click menu on Windows and Linux
(`src/ui/Notices.cpp`).

| File | What |
|---|---|
| `THIRD-PARTY-NOTICES-macos.txt` | Installed as `Video Player.app/Contents/Resources/THIRD-PARTY-NOTICES.txt` |
| `THIRD-PARTY-NOTICES-windows.txt` | Installed as `THIRD-PARTY-NOTICES.txt` next to `VideoPlayer.exe` |
| `THIRD-PARTY-NOTICES-linux.txt` | `usr/bin/THIRD-PARTY-NOTICES.txt` inside the AppImage, followed there by part 4: the system libraries from Ubuntu's packages that the AppImage carries, with each package's copyright file (`packaging/linux/collect-libs.py` writes it as it copies them) |
| `components.json` | The libraries inside each installer: name, version, licence, source, licence files |
| `qt-attributions.json`, `texts/qt/` | The third-party code inside the shipped Qt modules, imported from Qt's own `qt_attribution.json` files by `tools/import-qt.py` |
| `texts/<part>/` | Licence and copyright files, verbatim from each project's sources |
| `texts/common/` | Licences that several parts share (GNU GPL 2 and 3, LGPL 2.0, 2.1 and 3, Apache 2.0, MPL 2.0), once |
| `THIRD-PARTY-NOTICES-windows-own-engine.txt` | Installed in its place when the Windows build takes Video Player's own libmpv ([`packaging/windows/LIBMPV.md`](../windows/LIBMPV.md); `cmake/Mpv.cmake` picks the file) |
| `make-notices.py` | Writes the notices files from the above |

The notices files are generated but committed, so a review sees exactly
the text that ships. Don't edit them by hand: change the inputs and run

```sh
python3 packaging/third-party/make-notices.py
```

CI runs `make-notices.py --check` (Linux job). It fails when a notices file
is stale, and when the versions it describes no longer match the build: the
library versions and the libplacebo commit in
`packaging/macos/build-libmpv.sh`, the Windows libmpv package in
`scripts/ci/get-libmpv-windows.ps1`, and what `packaging/linux` pins (its own
libraries, the AppImage runtime, Qt). `QT_VERSION` in `make-notices.py` must
match the Qt the installers are built with; CI no longer builds them, so it
can't check that.
The smoke tests check that each installed app has the file, byte for byte,
and that the app finds it (`VideoPlayer --notices-path`).

The MIDI synthesizer (TinySoundFont, `src/third_party/tinysoundfont`) and its
instrument sounds (TimGM6mb, `resources/soundfonts`) are listed under group
`midi` in `components.json`; their texts are under `texts/tinysoundfont/` and
`texts/timgm6mb/`.

## After a version bump

- **A macOS library** (`build-libmpv.sh`): update its `version` and `source`
  in `components.json`; if its licence file changed, replace the file under
  `texts/<part>/` with the new release's.
- **Video Player's own Windows libmpv** (`packaging/windows/build-libmpv.sh`):
  its parts are the Mac's entries marked `windows-own` (with a `for`
  entry where its source differs), plus `own-zlib` and `own-angle-headers`;
  a Mac version bump moves both. `--check` also compares `ZLIB_VER` and
  `ANGLE_COMMIT` there.
- **Linux** (`packaging/linux/build-engine.sh`): its engine is the Mac's
  entries marked `linux` (with a `for` entry where the source differs), plus
  `own-zlib`, `own-miniz`, `own-stb_vorbis` and the `linux-*` entries. A Mac
  version bump moves all but the last.
- **Windows libmpv** (`get-libmpv-windows.ps1`): update `WIN_LIBMPV_ASSET`
  and `WIN_RECIPE` in `make-notices.py`. If the new build adds or drops
  libraries, update the `win-*` entries: the set is mpv's dependencies in
  `packages/*.cmake` of [mpv-winbuild-cmake](https://github.com/shinchiro/mpv-winbuild-cmake)
  at the commit the build was made from, plus the Rust crates of subrandr
  (`cargo tree --target x86_64-pc-windows-gnu -e normal,no-proc-macro -p subrandr`
  in a subrandr checkout of the build's date).
- **Qt** (`QT_VERSION`): clone qtbase and qtsvg at the new tag and run
  `tools/import-qt.py` (its header shows how), then update `QT_VERSION` in
  `make-notices.py`. If more Qt modules or plug-ins get deployed, add their
  parts to `QT_PARTS` in that script.

Then run `make-notices.py` and commit the result.

## What the licences mean for distributing the app

Video Player's own source code is under the MIT licence
([`LICENSE`](../../LICENSE)), except for the few files from other projects
that the [README](../../README.md#licences) lists. The MIT licence allows its
code to be combined with GPL parts, so the source can be MIT while each
download, with the video engine inside, is under the GPL as a whole.

The video engine is GPL as built on all three systems, GPL 3 or later: on
macOS and Linux mpv's `gpl` option is on (GPL 2 or later), and FreeType
(FreeType License) and glad (Apache 2.0) can only be combined with it under
GPL 3; on Windows the prebuilt libmpv's FFmpeg is built with
`--enable-gpl --enable-version3`. An app that links it
and is given to others has to be distributed under GPL-compatible terms,
with its complete source code (the app's own code and these build scripts)
available to those who receive it. Qt is used under the LGPL 3, as
unmodified shared libraries.

**Downloads without GPL parts** would need three changes, none of them made:

- mpv built with `-Dgpl=false`, which makes it LGPL 2.1 or later. FFmpeg is
  already built without its GPL parts on the Mac and Linux. What mpv leaves
  out then (X11 windows of its own, DVD, audio CD and TV card input, JACK and
  OSS sound; its `Copyright` file has the list) isn't turned on in
  `packaging/macos/build-libmpv.sh` or `packaging/linux/build-engine.sh`.
- On Windows, Video Player's own engine
  ([`LIBMPV.md`](../windows/LIBMPV.md)), built that way, in place of the
  ready-made package, whose FFmpeg is GPL.
- Other instrument sounds than TimGM6mb (GPL 2), such as FluidR3 Mono (MIT),
  which is about 18 MB larger ([`resources/soundfonts`](../../resources/soundfonts/README.md)).

On Linux, the libraries from Ubuntu's packages that the AppImage carries (part
4 of its notices) would have to be checked for GPL parts as well.

The app's own part would then be MIT in the downloads too, but mpv, FFmpeg,
libplacebo, FriBidi and Qt would stay under the LGPL, with its duties: their
notices, their source, and a way to replace them.
