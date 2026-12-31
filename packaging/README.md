# Installers

A release has three downloads: for Windows, for macOS and for Linux. The first
two are built and smoke-tested on the owner's own computers, a
Windows PC and a Mac, with the steps below. One command on each runs all of
them: [BUILDING-ON-YOUR-COMPUTER.md](../BUILDING-ON-YOUR-COMPUTER.md). The Linux one is
built in Docker by Claude in the cloud ([Linux](#linux) below). GitHub Actions builds none of
them: it runs Linux checks only, never a Windows or macOS runner, and never
for more than 5 minutes ([docs/ci.md](../docs/ci.md)).

| File | What it is |
|---|---|
| `VideoPlayer-<version>-windows-x64-setup.exe` | for Windows 10 and 11 (x64; also runs on Windows 11 on Arm through its x64 emulation) |
| `VideoPlayer-<version>-macos.dmg` | for macOS 13 Ventura and later, Apple Silicon Macs (M1 or newer) |
| `VideoPlayer-<version>-linux-x86_64.AppImage` | for Linux on 64-bit Intel or AMD, glibc 2.35 or later (Ubuntu 22.04, Debian 12, Fedora 36 and newer) |
| `macos-bundle-report.txt` | what is inside the Mac app and the oldest macOS each part needs (the output of `make-dmg.sh`) |
| `linux-bundle-report.txt` | what is inside the AppImage and what it needs of the system (the output of `linux/collect-libs.py`) |

No download is signed, so the first launch needs one extra click; see
[First launch](#first-launch) below.

## Windows

`cmake --install build --prefix "$PWD/stage"` puts in `stage/` everything the app
needs: `VideoPlayer.exe`, `libmpv-2.dll` (which has FFmpeg and all codecs
inside), the Qt DLLs and plugins (copied by `windeployqt` through Qt's CMake
deploy script), Qt's software OpenGL fallback `opengl32sw.dll` for PCs whose
graphics driver lacks OpenGL 2, and the MSVC runtime DLLs, so no separate
Visual C++ Redistributable is needed.

The installer is made with [Inno Setup](https://jrsoftware.org/isinfo.php) 6
from `build/packaging/VideoPlayer.iss`, which CMake writes from
[`windows/VideoPlayer.iss.in`](windows/VideoPlayer.iss.in):

```powershell
cmake --install build --prefix "$PWD/stage"   # an absolute path: Qt's deploy step needs one
iscc "/DStageDir=$PWD\stage" "/O$PWD\dist" build\packaging\VideoPlayer.iss
```

What it does:

- Asks whether to install for the current user (no administrator rights) or
  for everyone.
- Start menu shortcut; desktop shortcut if ticked (off by default).
- "Add Video Player to Open with" (on by default): the app shows up in the
  **Open with** menu of the types listed in `cmake/FileTypes.cmake`: the
  Open dialog's types, each played on both the Windows and the Mac build's
  engine, and the playlists and CUE sheets; and in
  **Settings > Apps > Default apps**. It does not make itself the default
  app for anything; people choose that (there is no installer option for
  it: Windows 10 and 11 let only the person set a default app). Several
  files selected in Explorer and opened together play as one playlist in
  one window, any number of them.
- An uninstaller (Settings > Apps, or the Start menu), which removes the app
  and those entries. Settings the app saved (window size and place, volume,
  in the registry under `HKCU\Software\VideoPlayer`) stay, so a later
  install remembers them.
- Upgrades: a newer installer, run over an installed copy, installs into the
  same folder with the same choices (it keeps the app id). Just before it
  copies its files, it sets the installed version's program folder aside
  and installs into an empty one, so nothing the new build no longer ships
  stays behind. Once the install succeeds it deletes the set-aside folder;
  if the install fails or is cancelled, it puts it back, so the installed
  version stays whole. This needs room for both versions for a moment
  (about 160 MB more). The settings stay. Only the player's own files are
  ever set aside: Setup keeps a list of them in the program folder
  (`VideoPlayer.files`), and when the folder holds anything else (your own
  files, or other programs if you chose a shared folder such as `D:\Apps`),
  it replaces the player's files in place instead, as installers before
  this did, and keeps everything else. A setup stopped half way (killed, a
  power cut) can leave a set-aside folder, `Video Player.previous`, behind:
  the next install that succeeds deletes it, if every file in it is on its
  own list. Setup closes an open copy of the
  app first, where Windows lets it; if the app is still open, Setup stops
  at its first file, the app itself, before any other file changes (Retry
  once it is closed; a silent install ends with an error).
  [`../scripts/wine/check-upgrade.sh`](../scripts/wine/check-upgrade.sh)
  checks all this under Wine on Linux.

Silent install, for scripts: `VideoPlayer-...-setup.exe /VERYSILENT /CURRENTUSER /TASKS="openwith"`.

## macOS

The hard part on macOS is the oldest version the app runs on. Homebrew's
libmpv, FFmpeg and friends are built for the macOS of the machine that
installs them (macOS 26 on GitHub's `macos-latest`), so an app that bundles
them refuses to start on older Macs. So
[`macos/build-libmpv.sh`](macos/build-libmpv.sh) builds libmpv from source,
with every library under it (FFmpeg, dav1d, libopenmpt with libogg and
libvorbis, libplacebo, libass, HarfBuzz, FreeType, FriBidi) built for macOS 13
and linked into one
`libmpv.2.dylib`, the same shape as the Windows `libmpv-2.dll`. It and the
app are built for Apple Silicon only: macOS is ending support for Intel
apps. mpv's macOS code includes some Swift, which is compiled with the same
macOS 13 target. mpv is the same commit as the Windows build's libmpv
(newer than the 0.42.0 release, fetched with git and checked by its commit
id): its render API draws with the gpu-next renderer, which applies Dolby
Vision (docs/hdr.md). One small patch is applied to FFmpeg's `configure`: its check for
libopenmpt (tracker music: .mod, .xm, .it, .s3m) links `-lstdc++`, which
macOS doesn't have; libopenmpt's own pkg-config file names `-lc++` instead.
libopenmpt is built with macOS's own zlib (for Jazz Jackrabbit 2's .j2b
music) and with libogg and libvorbis (for the Ogg Vorbis sounds inside
OggMod's .oxm and MO3 modules); libvorbis's `configure` loses its
`-force_cpusubtype_ALL` option, from the PowerPC days, as in Homebrew's
libvorbis formula.

```sh
brew install meson ninja pkgconf nasm
packaging/macos/build-libmpv.sh --out deps/macos --min-macos 13.0 --arch arm64
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES=arm64 \
      -DCMAKE_OSX_DEPLOYMENT_TARGET=13.0 -DMPV_DIR="$PWD/deps/macos/universal"
cmake --build build
cmake --install build --prefix "$PWD/stage" # VideoPlayer.app; macdeployqt copies Qt and libmpv in
packaging/macos/make-dmg.sh stage dist/VideoPlayer-0.10.0-macos.dmg --min-macos 13.0
```

`make-dmg.sh` names the app "Video Player.app", drops the Intel code from
Qt's files, runs
[`macos/check-bundle-libs.py`](macos/check-bundle-libs.py) and
[`macos/macho-report.sh`](macos/macho-report.sh) over the bundle, signs it ad
hoc (Apple Silicon runs only signed code; an ad-hoc signature is not a
Developer ID signature) and writes the .dmg with a link to Applications.

`check-bundle-libs.py` proves the app needs nothing from the Mac it was built
on. It reads every Mach-O file in the bundle (each architecture of a
universal file) and resolves each library it loads the way dyld does,
`@executable_path`, `@loader_path` and `@rpath` included. The build fails,
naming each file, if a library resolves outside the bundle and macOS
(`/usr/lib`, `/System`), such as `/opt/homebrew`, `/usr/local` or the build
folder, also through a symlink or an `LC_RPATH` entry; if a library named by
`@rpath`, `@loader_path` or `@executable_path` is missing from the bundle; or
if the same library is in it twice. Before checking, it deletes `LC_RPATH`
entries that point outside the bundle (that can only turn a hidden
dependence into a "missing" failure, never hide one); the app is signed
after that. The smoke test runs the same check on the app installed from the
.dmg, and runs the app with `DYLD_PRINT_LIBRARIES=1`, failing on any image
dyld really loaded from outside the app and macOS: on a Mac with Homebrew, an
app that still pointed at it would otherwise start and play. Add-ons that
macOS itself may load into any app from the Mac's own add-on folders (input
methods, audio, camera and professional video plug-ins and the like, in
`/Library` or `~/Library`) belong to other programs on that Mac, so they are
listed as notes, not failures; a library from Homebrew, MacPorts, a build
folder or anywhere else still fails, naming the file (also `/Users/Shared`,
which is no one's home, and a path through the data volume,
`/System/Volumes/Data/...`, which is judged as the same path without that
prefix, never as part of macOS). The check's own
test, `tests/packaging/check_bundle_libs_test.py`, runs in `ctest` on any
machine.

`macho-report.sh` fails the build if any file in the bundle needs a newer
macOS than `--min-macos`. It reads the minimum version straight from each
binary (`LC_BUILD_VERSION` / `minos`).

The app registers for the types it plays in Finder's **Open With** menu
(`macos/Info.plist.in`: the extensions of `cmake/FileTypes.cmake`, and type
declarations for Matroska, WebM, Ogg and Opus, which macOS has no name for)
without becoming the default app. It doesn't claim every type macOS counts
as a movie or a sound (`public.movie`, `public.audio`): those take in
copy-protected iTunes music (.m4p) and Audible audiobooks (.aa, .aax),
which the app can't play. Files
opened in Finder or dropped on the Dock icon play in the one window. It also
declares folders, at rank `None`, so that a folder dropped on the Dock icon
opens as a playlist, as Open Folder does, while Finder stays every folder's
default app.

`tests/packaging/check_file_types.py` (run by `ctest` on any machine) checks
what both installers register: exactly the types the Open dialog offers,
each with a record of playing on both engines, no whole family of Mac types,
no default taken over, and on Windows that the uninstaller removes it all.
On a Mac, the smoke test asks Launch Services itself
([`macos/open-with-test.py`](macos/open-with-test.py)).

## Linux

One file, an AppImage: it runs on any distribution with glibc 2.35 or later,
with nothing installed first and no administrator's rights.

```sh
packaging/linux/build-appimage.sh --commit <the release's commit>
packaging/linux/smoke-test.sh dist/VideoPlayer-0.10.0-linux-x86_64.AppImage
```

It needs Docker on Linux x86-64. A session in the cloud has it: start the
service first (`dockerd &`), and name the network's own certificate
in `VP_PROXY_CA` if its proxy has one. The first build takes about an hour
on 4 cores (Qt and the video engine, which are kept for later builds). It isn't
built in GitHub Actions, where a run may take 5 minutes.

What is in it:

- **The video engine**, `libmpv.so.2`
  ([`linux/build-engine.sh`](linux/build-engine.sh)): FFmpeg, mpv, libplacebo,
  libass and the rest at the Mac's versions, with Video Player's FFmpeg
  patches, in one library. The versions are read from the Mac's and the
  Windows engine's scripts, so a security fix made there is in the next
  Linux build too, whatever FFmpeg the distribution has.
- **Qt**, built from its source at the version of the other two
  ([`linux/build-qt.sh`](linux/build-qt.sh)), for X11 and Wayland.
- **Libraries that belong to the system** (X11, Wayland, fontconfig, VA-API,
  PulseAudio, ALSA and what they need), copied from Ubuntu 22.04. Each is
  used only on a computer that hasn't got it
  ([`linux/launcher.c`](linux/launcher.c)): a copy in place of the
  computer's own can stop newer graphics drivers from loading. A few that
  use each other's insides go together (`FAMILIES` in `collect-libs.py`): the
  system's new libxkbcommon with an old libxkbcommon-x11 crashed at the start.
- Not in it: the C library and the graphics driver's OpenGL, which are always
  the computer's own. [`linux/collect-libs.py`](linux/collect-libs.py) fails
  the build if anything else is missing, or needs a newer C or C++ library
  than Ubuntu 22.04's.

Everything it is built from is pinned: the build container (Ubuntu's image by
digest, its packages by the day of Ubuntu's archive), each source by SHA-256
or commit, and the AppImage project's runtime, the start of the file, by
SHA-256.

**Before a release, raise `SNAPSHOT`** in [`linux/Dockerfile`](linux/Dockerfile), and
the same day in `linux/*.sh` and `linux/collect-libs.py`, to a recent day, so the
libraries from Ubuntu have their latest security fixes.

On a Wayland desktop the app runs through XWayland, because Wayland lets no
program put its window where it was; without X11 it uses Wayland itself.
`QT_QPA_PLATFORM=wayland` chooses Wayland.

The format test plays its samples with the AppImage too: unpack it with
`--appimage-extract` and name `squashfs-root/AppRun` as `--app`
(`tests/formats/play_lanes.py`). Do so when the engine or a library changes.

## Releases

**A release is for all three systems: Windows, macOS and Linux** (the owner,
30 Dec 2026: "we should always ship all three"). Build and check all three from
the release's commit. If one can't be made (Windows couldn't for 0.9.0 and 0.9.1), the
notes name the missing system in **Download** and in **Checked for this
release**, and its file, built from the same commit, is added once it can be.

A release is a tag `v<version>` on `main`, the version being `project(VERSION)`
in the top `CMakeLists.txt` of the release's commit, and a GitHub release of that tag with the
installers built from it on the owner's computers and the AppImage built from it
in the cloud (GitHub Actions builds none). Before tagging: `scripts/local/test.sh --full` (or `test.ps1 -Full`)
and the format test pass on that commit. Then attach the three files (not
`macos-bundle-report.txt`, which names folders on the computer that built
it, nor `linux-bundle-report.txt`), with their SHA-256 in the notes. Each release's notes are written
ahead in `docs/release-notes/<version>.md`.

Take the installers that the check of the release's commit kept in
`~/VideoPlayer-<version>/`, not those in `dist/`, which the next build
replaces. The notes name the SHA-256 that each check wrote down. A line at
their top saying that the version isn't released yet goes first: the whole file
becomes the release's text.

A release is put together as a draft, which only this repository's writers see,
and is published once all three files are proved to be in it. The PC or the cloud
may have made the draft already, with its file. On the Mac, from an up-to-date
`main` (whose own version is already the next one):

1. **The release's values**: its version, its checked commit in full, and the
   size and SHA-256 of the Windows installer and the AppImage from the PC's and
   the cloud's answers (in small letters), not from GitHub. The commands below use them: run them all in this one shell, or, where
   each command gets a new shell (as in Claude Code), with this block before each.

   ```sh
   version=1.2.3
   commit=0123456789abcdef0123456789abcdef01234567
   exe_size=12345678
   exe_sum=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
   app_size=12345678
   app_sum=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
   notes=docs/release-notes/$version.md
   exe=VideoPlayer-$version-windows-x64-setup.exe
   app=VideoPlayer-$version-linux-x86_64.AppImage
   dmg=~/VideoPlayer-$version/VideoPlayer-$version-macos.dmg
   dmg_size=$(wc -c < "$dmg" | tr -d ' ')
   dmg_sum=$(shasum -a 256 "$dmg" | cut -d' ' -f1)
   ```

2. **Look for a draft first.** `gh release create` doesn't notice one: it would
   publish a second release of the same version beside it.

   ```sh
   gh api "repos/{owner}/{repo}/releases?per_page=100" \
       --jq '.[] | [.tag_name, .draft, .target_commitish] | @tsv'
   git ls-remote origin "refs/tags/v$version"
   ```

   - One line has the release's tag, with `true` and the checked commit: that is
     the draft. Go on with step 3.
   - No line has the tag: make the draft, once.

     ```sh
     gh release create "v$version" --draft --target "$commit" \
         --title "Video Player $version" --notes-file "$notes"
     ```

   - Anything else, or the second command prints a line (the tag is there
     already, and GitHub would leave it where it is): stop, and find out why.

3. **Add the disk image**, unless the draft holds it already. If `grep` prints
   nothing, that file isn't the one that was checked, and nothing is added.

   ```sh
   grep -F "${dmg_sum:?}" "$notes" && gh release upload "v$version" "$dmg"
   ```

   If the Windows installer isn't in the draft, the PC adds it with
   `gh release upload v<version> "$HOME\VideoPlayer-<version>\VideoPlayer-<version>-windows-x64-setup.exe"`,
   once `Get-FileHash` gives the SHA-256 in the notes for it too (it prints
   capitals; large or small letters are the same).

   If the AppImage isn't in the draft, the session that built it adds it, or,
   where GitHub refuses it that (a cloud session's proxy may), leaves it to
   the Mac: `gh release upload "v$version" "$app"`, once its `shasum -a 256` is
   the SHA-256 in the notes.

4. **Publish**, only if GitHub holds one release with this tag, still a draft of
   the checked commit, and in it exactly the three files, whole; if the tag itself
   isn't there yet; and if the notes are finished and name each file's SHA-256.
   Where a release goes out without one of them, take that file's line out of
   `want`, and its `grep`:

   ```sh
   want=$(printf '%s\n' "true $commit" \
       "$app $app_size uploaded sha256:$app_sum" \
       "VideoPlayer-$version-macos.dmg $dmg_size uploaded sha256:$dmg_sum" \
       "$exe $exe_size uploaded sha256:$exe_sum")
   have=$(gh api "repos/{owner}/{repo}/releases?per_page=100" --jq ".[]
       | select(.tag_name == \"v$version\")
       | [.draft, .target_commitish],
         (.assets | sort_by(.name)[] | [.name, .size, .state, .digest])
       | map(tostring) | join(\" \")")
   if [ "$have" = "$want" ] &&
       tags=$(git ls-remote origin "refs/tags/v${version:?}") && [ -z "$tags" ] &&
       grep -F "${dmg_sum:?}" "$notes" && grep -F "${exe_sum:?}" "$notes" &&
       grep -F "${app_sum:?}" "$notes" &&
       ! grep -Ei "to be written|isn't released yet" "$notes"
   then
       gh release edit "v$version" --draft=false --target "$commit" \
           --title "Video Player $version" --notes-file "$notes"
   else
       printf 'This published nothing. Wanted:\n%s\nGitHub has:\n%s\n' "$want" "$have"
   fi
   ```

   `false` in GitHub's first line means that the release is public already.

5. **Look at the result.** The first command shows the checked commit, the second
   the release's tag:

   ```sh
   git ls-remote origin "refs/tags/v$version"
   gh api "repos/{owner}/{repo}/releases/latest" --jq .tag_name
   ```

**A file that comes after the release is out** (a system that had to wait): add
it to the published release with `gh release upload "v$version" <file>`, once its
SHA-256 is in the notes, then put the notes there too:
`gh release edit "v$version" --notes-file "$notes"`. Never replace a file that is
already there.

Without `--target`, GitHub tags the newest `main`. Publishing a draft with
`gh api` instead of `gh release edit` needs its tag said again
(`-f tag_name=v<version> -F draft=false`): without it, GitHub published 0.6.0
under the draft's stand-in tag, `untagged-...`.

**As soon as a release's commit is chosen, raise the version on `main`**,
before anything else is merged, so that no later build can be taken for that
release: `project(VERSION)` (the installers, the app's About box, the Mac's
Info.plist and the build scripts all read it from there), and the file names
in the examples in this file, `BUILDING-ON-YOUR-COMPUTER.md` and
`windows/smoke-test.ps1`. The same change starts
`docs/release-notes/<version>.md` for the new version, where the notes for
what is merged from then on gather.

## Licences and third-party notices

The source code is under the MIT licence, the downloads under the GPL 3 or
later as a whole ([README](../README.md#licences)).

Each download carries `THIRD-PARTY-NOTICES.txt` (in the app bundle's
Resources on macOS, next to `VideoPlayer.exe` on Windows, in `usr/bin` inside the
AppImage), shown by the app
under **Help > Third-Party Notices** on macOS and in the right-click menu
on Windows and Linux: every library inside, its licence and
source, and the licence texts. How it is made and kept up to date:
[`third-party/README.md`](third-party/README.md).

Every download of the macOS build is pinned: the source archives by SHA-256,
libplacebo (cloned with git for its submodules) by commit. The build stops if
the cloned commit, or any of its submodules' commits, differs from the pin,
or if the tree has local changes, also when the source comes from an
earlier build's output folder.

## Smoke tests

The installers are tested the way a person would use them, on a real Windows
PC and a real Mac, the AppImage on clean systems in containers:

- Windows ([`windows/smoke-test.ps1`](windows/smoke-test.ps1)): silent
  install for the current user, check the "Open with" entries and that no
  default app changed, play sample files with the installed app, uninstall,
  check that the app and its entries are gone (with `-Upgrade <folder>`:
  install over the copy installed there and keep it, no uninstall). It also checks that the
  notices file is installed, matches the one in the repository, and is the
  one the app finds.
- macOS ([`macos/smoke-test.sh`](macos/smoke-test.sh)): mount the .dmg, copy
  the app out, check its signature, its libraries (all inside the app or
  macOS) and its notices file (as on Windows), play sample files with it,
  listing every library dyld loads (all of which must be inside
  the app or macOS). Ask Launch Services which types Finder's Open With
  offers the app for ([`macos/open-with-test.py`](macos/open-with-test.py)):
  every type it lists, and none of .m4p, .aa and .aax. Then
  ([`macos/finder-open-test.sh`](macos/finder-open-test.sh)) open the first
  sample in that app the way Finder does: `open -n -W -a <app> <file>`, so
  LaunchServices hands the file over as an open-documents Apple Event, not
  on the command line, with the run's own settings folder (`--env`) and its
  log caught by `--stdout`/`--stderr`. It fails unless the file arrives and
  plays to the end; when that Mac's `open` can't start the app with the
  run's own settings folder, it opens no file and says "not tested".
- Linux ([`linux/smoke-test.sh`](linux/smoke-test.sh)): play sample files with
  the AppImage in Docker containers, on bare Ubuntu 22.04, 24.04 and 26.04,
  on one with only some of a desktop's libraries, and on whole Fedora, Arch
  and Debian desktops, on X11 and on Wayland
  alone; check its notices, its window's class and where every library
  comes from. Not covered, for want of a real desktop: hardware decoding,
  sound on a real output, and mounting the file (the containers unpack it).

## Which macOS versions it runs on

| macOS | How we know |
|---|---|
| 26 | The smoke test, on the Mac that each .dmg is built on |
| 15 | An early version's .dmg was installed and played the sample files; not run since |
| 13 and 14 | Not run. Every binary in the app (the app, Qt's frameworks and plugins, libmpv) records macOS 13.0 as its minimum (`macho-report.sh` checks this on every build), so macOS 13 and 14 load it. What this cannot rule out is a call to a newer system function that the code does not guard; that would show as a crash in one feature, not a failure to start. |
| 12 and older | No: Qt 6.10 itself needs 13. |

"Play" means the app plays an H.264/AAC video, an Opus file and a rotated
video to the end and quits (`--exit-on-end`, no sound device:
`--mpv-option ao=null`), and mpv's log shows that the video went through
the app's OpenGL renderer and the sound through an audio output. On a
machine without a GPU, the Windows test uses Qt's software OpenGL.

## First launch

**Linux.** The file must be allowed to run once: right-click it >
**Properties** > **Executable as Program**, or `chmod +x`. There is no other
warning.

The installers are not signed, because signing costs money (Windows: a code
signing certificate; macOS: the Apple Developer Program, about 99 USD a
year). Without a signature both systems warn once:

**Windows.** SmartScreen says "Windows protected your PC". Click **More
info**, then **Run anyway**. Installing for all users also shows a UAC
prompt naming an "Unknown publisher". After installing, the app starts
normally.

**macOS 15 Sequoia and later.** Double-clicking the app says Apple could not
verify it. Click **Done**, open **System Settings > Privacy & Security**,
scroll down to the message about "Video Player" and click **Open Anyway**,
then confirm with your password. **macOS 13 and 14:** Control-click (or
right-click) the app in Applications, choose **Open**, then **Open** again.
Either way it is needed once; later launches are normal.

Signing (an Authenticode certificate on Windows, Developer ID plus Apple's
notarization on macOS) removes these warnings. The scripts are ready for it:
it would be one signing step before the installer is built.
