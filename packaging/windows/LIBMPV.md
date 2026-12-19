# Video Player's own libmpv for Windows

`libmpv-2.dll` is the playback engine: mpv on top of FFmpeg. By default the
Windows build takes a ready-made one, shinchiro's `mpv-dev` package
(`scripts/ci/get-libmpv-windows.ps1`). Its FFmpeg lacks Video Player's own
fixes (`packaging/ffmpeg-patches`), which the Mac build has carried since
#533: on Windows, skips ahead in big Dahua camera exports (`.dav`) land late,
freeze or play without sound. FFmpeg itself has no such fix (its master on
17 December 2026 doesn't), so no ready-made package can have it.

`build-libmpv.sh` here builds the engine ourselves, on Linux, by the Mac's
recipe, with the fixes. Under Wine, in the installed app, 9 test skips by
clicks on the seek bar in a 273 MB Dahua export all landed with it, three runs
of three: two seconds after each skip the picture was within 0.12 s of where
it should be, the sound with it. With shinchiro's engine in the same app the
picture was 0.8 s behind on average (up to 2 s), and in one run 2 of the 9
skips played without sound; driven through bare libmpv, 7 of 9 went wrong.

## What it builds

One self-contained `libmpv-2.dll` for 64-bit Windows 10 and 11 (it needs
only Windows' own DLLs and the Universal C runtime), shaped like shinchiro's
package so the build takes either: `libmpv-2.dll`, `libmpv.dll.a` (MinGW),
`mpv.def` (MSVC's `lib.exe` makes `mpv.lib` from it), `include/mpv/`, plus
`VIDEO-PLAYER-ENGINE.txt` (what is inside) and `licenses/`.

| Part | Version | Licence |
|---|---|---|
| mpv | the Mac's commit (0.42.0-248-g97f1d5071), `gpl` option on | GPL-2.0-or-later |
| FFmpeg | 8.0 with Video Player's patches, no `--enable-gpl`; d3d11va and dxva2 hardware decoding | LGPL-2.1-or-later |
| libplacebo | 7.387.0, OpenGL only (with glad: MIT and Apache-2.0; fast_float: MIT) | LGPL-2.1-or-later |
| dav1d (AV1) | 1.5.1 | BSD-2-Clause |
| libopenmpt (tracker music) | 0.8.10, with its bundled miniz 3.1.2 and stb_vorbis 1.22 | BSD-3-Clause; MIT; MIT or public domain |
| libass, HarfBuzz, FreeType, FriBidi (subtitles) | 0.17.3, 10.4.0, 2.13.3, 1.0.16 | ISC, MIT, FTL, LGPL-2.1-or-later |
| zlib | 1.3.1 | Zlib |
| ANGLE | EGL and KHR headers only | BSD-3-Clause, Apache-2.0 |
| llvm-mingw's runtime code | LLVM 17.0.6's libc++, libc++abi, libunwind, compiler-rt built-ins; the mingw-w64 C runtime's start-up and helpers | Apache-2.0 WITH LLVM-exception, older code also NCSA and MIT (each library's own `LICENSE.TXT`); mingw-w64's runtime licence and others |

As on the Mac, the glad code under Apache 2.0 makes the DLL as a whole GPL
version 3 or later. The compiler's own runtime code is linked in: LLVM's
C++ library, unwinder and built-ins, and parts of the mingw-w64 C runtime
(the linker's map of the DLL shows these and no winpthreads: nothing in it
uses POSIX threads on Windows). llvm-mingw ships only LLVM's general licence;
each of the four LLVM libraries has its own, with its own copyright line
for its older code, so the build takes those four files from LLVM's source
at the commit llvm-mingw's clang names (pinned by SHA-256) and puts them
in `licenses/llvm-runtimes/`.

libopenmpt's Makefile builds, in place of the optional libraries left out,
small decoders that come with it. Two stay in, as the app offers types that
need them: miniz unpacks Jazz Jackrabbit 2's `.j2b` and stb_vorbis the Ogg
Vorbis samples of OggMod's `.oxm`. The third, minimp3, only unpacks the MP3
samples of MO3 modules, a type the app doesn't offer, so it is left out
(`NO_MINIMP3=1`), as on the Mac, and the build stops if the library's
decoders differ from that. The Mac's libopenmpt has none of the three
fallbacks: it links the Mac's own zlib and libogg and libvorbis instead,
for `.j2b` and `.oxm` (`packaging/README.md`).

The app's third-party notices for an
install with this engine are
`packaging/third-party/THIRD-PARTY-NOTICES-windows-own-engine.txt`
(`make-notices.py`, platform `windows-own`); CMake installs them in place of
the shinchiro ones when the package has `VIDEO-PLAYER-ENGINE.txt`
(`cmake/Mpv.cmake`). FFmpeg's and mpv's licences ask for the source beside
the binary: the build writes `<package>-sources.tar.xz`, every source as
built plus this recipe, which goes wherever the package goes.

Compared with shinchiro's engine it leaves out about 20 rare decoders and 17
rare formats (DVD folders, JPEG XL, AVS2/AVS3 broadcast video and others
that came into FFmpeg after 8.0 or need extra libraries); none is among the
app's test clips. It is 40 MB instead of 123 MB (12 MB packed instead of 32).

## Pins

Every source is pinned. The versions are the Mac's (`packaging/macos/build-libmpv.sh`),
read from its script, so the two can't drift; `build-libmpv.sh` holds the
commit of each version's release tag (sources from the projects' GitHub
repositories) or uses the Mac's SHA-256 for the same release file. If the
Mac moves a version, the Windows build stops until that version's commit is
added to `TAG_COMMIT`. The compiler is the Wine check's llvm-mingw
(`scripts/wine/build-and-test.sh`). The build is reproducible: the same
sources give the same package, byte for byte, in any folder.

## Building it

On Linux x86-64 (Ubuntu 24.04), with meson, ninja, nasm, pkgconf, perl,
python3, git, make, curl, xz, 7z and patch:

```sh
packaging/windows/build-libmpv.sh --out /tmp/libmpv-win
```

About 10 minutes on 4 cores. Not in GitHub Actions: that is twice the
owner's 5-minute limit for a workflow run.

## Using it

Opt-in: the default stays shinchiro's. The r3 package is published as the
`engine-r3` pre-release of this repository, with its full source beside it,
and pinned in `get-libmpv-windows.ps1`, so `-Engine own` (and `--engine own`)
needs nothing more.

- PC build: `build-windows.ps1 -Engine own -EngineArchive <package>.7z -EngineSha256 <its SHA-256>`
  (or `get-libmpv-windows.ps1 -Engine own -Archive ... -Sha256 ...`).
- Wine check: `scripts/wine/build-and-test.sh --engine own --engine-archive <package>.7z --engine-sha256 <its SHA-256>`.

For a newer build, publish it as a release download with its source, then
put its file name, address and SHA-256 in `get-libmpv-windows.ps1`:
`$OwnAsset`, `$OwnUrl` and `$OwnSha256`, all three together. Making it the
default is a later, separate change.
