# MIDI instrument sounds

`TimGM6mb.sf2` is the General MIDI SoundFont the app plays MIDI music with
(`src/player/MidiStream.h`): 128 instruments and the standard drum kit in
5.7 MB (about 5.4 MB more in the Windows installer, which compresses it).

| | |
|---|---|
| Made by | Tim Brechbill (2004), with changes by David Bolton (2010) for MuseScore |
| Licence | GNU General Public License, version 2 (`packaging/third-party/texts/timgm6mb/copyright`, full text in `texts/common/GPL-2.0.txt`) |
| Source | MuseScore 1.3, https://github.com/musescore/musescore-old/commit/90c33ef9d87b3f5ff92efd3b07d89eb455fb1fef; this copy is Ubuntu 24.04's `timgm6mb-soundfont` 1.3-5 package, unchanged |
| SHA-256 | `c5378b62028c920cb11e4803327983fee2f2cdff5dc89c708e39da417e51c854` |

It is a data file the app reads at run time, installed beside it
(`TimGM6mb.sf2` next to `VideoPlayer.exe` on Windows, in
`Video Player.app/Contents/Resources` on macOS; `cmake/Packaging.cmake`). The
SoundFont is its own source, so shipping it unchanged meets the GPL's
source requirement; its notice is in the installers' third-party notices.

Why this one: it is the smallest complete General MIDI set with a licence
that allows shipping it in a free installer, and it was MuseScore's default
for years. Larger free sets sound richer but cost far more space:
FluidR3 Mono (MIT) is 23.6 MB even compressed as SF3, FluidR3 GM (MIT)
148 MB, GeneralUser GS about 30 MB.

Another SoundFont (.sf2) can be tried without rebuilding: start the app
with the environment variable `VP_SOUNDFONT` set to its path.
