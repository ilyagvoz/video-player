# TinySoundFont

`tsf.h` (SoundFont 2 synthesizer, MIT licence) and `tml.h` (MIDI file
reader, zlib licence) from https://github.com/schellingb/TinySoundFont at
commit a3621a19c6504885cd9583e6e26c35bc954fc8ec (tsf 0.9, tml 0.7),
unchanged. `LICENSE` is the project's licence file; the installers' notices
carry the newer MIT notice from `tsf.h`'s header, and the zlib licence of
`tml.h` from its header.

Compiled once, in `src/player/MidiStream.cpp`, which plays MIDI files with
it. Their notices ship in the installers' third-party notices
(`packaging/third-party/components.json`).
