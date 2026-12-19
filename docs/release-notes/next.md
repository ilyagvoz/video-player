_Not released yet. These are the changes on `main` since version 0.4.0, up to 19 December 2026 (commit 4178fed). When the next version is cut, this file becomes `<version>.md`, as [packaging/README.md](../../packaging/README.md#releases) says, and gets its Download and "Checked for this release" sections then._

The next version of Video Player opens files with 20 more name endings, makes skips land in more kinds of song and recording, gives game and dictation sound the right loudness after a skip, and stops a click that only brings the window forward from pausing the film.

## What's new

**More files open**
- 20 more file name endings, 379 in all (playlists included; most of them are other names for formats that already played). They show in the Open dialog, join the list when you open their folder, and appear in Open With. Each plays and can be skipped in (checked on Linux and in a Windows build of the player run under Wine, not yet on a Mac):
  - Apple Voice Memos recordings (.qta: checked with a file made to look like one, as no real recording was at hand), audio CD tracks copied on a Mac (.cdda), and MPEG, 3GPP, MP4 and MPEG-TS files under the names other players give them (.m1s, .mpm, .mpv1, .mp1v, .sdv, .lmp4, .tps, and .swa for MP3).
  - DVD-style MPEG-2 films (.dvd), Silicon Graphics movies (.mv, .movie), IMAX game films (.imx), Youku downloads (.kux), game sound from Konami (.mtaf), High Voltage (.pcm) and Xilam (.adp) titles, Computerized Speech Lab speech recordings (.nsp), and Ensoniq PARIS studio recordings (.paf).
- Other programs' files that share one of these names (Nintendo Switch games, family trees, TopSpeed databases, CNC macros, LibreOffice gallery files, archives and more) stay out of a folder's list: a folder lists such a file only when what is inside it shows it is video or sound.

**Skips that land**
- Game and dictation sound stored as changes from one sample to the next (.tun, .mca, .mmf, .str, long-play Olympus .dss, and the newly offered .pcm and .adp) sounds right after a skip. Before, the sound from the skip to the end of the file was much too quiet, too loud, or distorted with a click, and long-play dictation could also give a few seconds of loud noise. A skip in these files now takes longer, more the further into the file it goes. Near the end of an hour-long file on a 4-core computer (measured on Linux) it takes about half a second for .tun and .mmf, about 1.3 seconds for long-play dictation, and about 2 seconds for .str and 4 seconds for .mca game sound (worked out from 10-minute files). It takes more on a slower or busy computer, and a few seconds just after a long file opens. Checked on Linux and in the Windows build under Wine, not yet on a Mac.
- Westwood .aud game sound plays at its right loudness, from the start and after a skip; before, it started far too quietly and was still too quiet 20 seconds in. Checked on Linux and in the Windows build under Wine, not yet on a Mac.
- Skips in Musepack (.mpc, .mpp, .mp+) songs land where they should. Before, a skip near the start of a song landed almost 2 seconds late, with the clock running behind the sound to the end, and in a very short song any skip ended it. Musepack songs also show their full length. (This is the current Musepack format; older Musepack files play as before.) Checked in the player on Linux, and by the player's own tests of this in the Windows build under Wine; not yet on a Mac.
- In FLAC songs in Ogg files (.oga, .ogg) and Speex speech in Ogg (.spx, and .ogg or .oga holding Speex), a click on the seek bar or a skip back starts the sound at the place asked for. The same goes for a skip forward into what the player has already read ahead. Before, the sound could start up to a second early in FLAC, and up to about 10 seconds early in Speex, mostly while the clock showed the place asked for. Checked in the player on Linux. The playback engine inside the Windows version, run on its own under Wine, was checked with the FLAC fix and an earlier, shorter form of the Speex fix; not yet in the Windows player itself or on a Mac.

**Sound tracks**
- In a file with two sound tracks where the first can't be decoded and the second can (videos from newer iPhones that film spatial sound), the player chooses the one it can play. On Windows and Mac the playback engine already did this by itself.
- When no sound track of a file can be decoded, the picture plays and the player says "No sound: this player can't decode the sound of …", instead of playing silently with nothing said.
- Both were checked with made-up files of the same layout, on Linux and in the Windows build under Wine. No real iPhone file was at hand, and they haven't run on a Mac.

**Clicking the picture**
- With another app's window in front, a click on the picture only brings the player forward. Before, that click also paused the film (or, at the end of the list, started the last file again), so a second click was needed to undo it. Under Wine, which follows Windows' rules for this, the click even left the player behind the other window. The next click pauses and plays as before, and a double click is still full screen. Checked on Linux, and for Windows under Wine; not yet on a Windows PC or a Mac.

## Checked so far

- **Linux:** the full set of automatic tests, the window-size and Fit tests among them, and the format check (playback of a sample in every offered format, and the sound after a skip in the sound samples), pass on GitHub's Linux machines on `main` at 4178fed.
- **Windows:** each change above that names Wine was checked under Wine on Linux in its own pull request, as each line says. No full Wine check of `main` since 0.4.0 has run yet, and no real Windows PC has run any of these changes.
- **Mac:** none of these changes has run on a Mac yet.
