# Damaged, unfinished, locked and missing files

What the player does with a file that isn't whole or can't be read. The rule in
all of it: say what happened in one short line, play what can be played, and go on
with the list. Nothing here waits for a disk on the window's thread.

A file that can't be played stays in the list, dimmed, with a warning mark; the
pointer over it shows why.

## Cut short

A file that was cut off (an unfinished download or copy) plays up to the cut, and
the message line says that it ended early.

- For MP3, AVI, Matroska, MP4, FLAC, WavPack, APE, TTA, WAV and AIFF, the player
  compares what is there with what the file states.
- Ogg, Opus, WMA, raw AAC, AC-3, DTS, and `.ts`, `.m2ts`, `.mpg`, `.flv`, `.wmv`
  and `.ogv` films give no sign of a cut. They just end.
- An MP4 or MOV whose index comes last, as cameras and phones write them, can't
  play at all without it. The reason says so (`medialength::mp4Index()`).

## Still downloading or being written

- Playback that catches up with a download waits there: "Waiting for more of
  film.mkv to download". It plays on once 4 s more have come, or the file is
  whole. After 30 s with no growth it ends, told as cut short.
- While a file grows, mpv reads only 2 s ahead of playback, and reads on when
  playback comes near the end of what was there
  (`MpvPlayer::readOnIfMpvHeldAnOldEnd()`).
- mpv's own reader takes the end of a Matroska file written in pieces for damage,
  and skips seconds. So such a file is read through a stream that gives mpv only
  whole parts (`src/player/GrowingMatroska.h`).
- "Making sure film.avi has finished downloading" shows when the file came whole
  just as playback neared its end: mpv's reader waits up to 4 s there, and no
  option of mpv's shortens that.
- mpv 0.37 crashes if it drops what it read ahead with no file open. So each drop
  first has mpv hold the file open, and goes only if one is there
  (`MpvPlayer::dropReadAhead()`).

`tst_player` has a test for each case (`download…`, `grown…`, `matroska…`).

## Copy-protected

An MP4 film or song whose every picture and sound track is encrypted (saved from
a streaming service, bought from iTunes, an Audible book) isn't opened, and says
"Can't play Film.mp4: it is copy-protected". The player only names the reason.
Nothing in it unlocks anything.

A file that would play must never be called protected, so the file's own word is
checked against what else it holds (`src/player/ContainerCrop.h`,
`copyProtected`):

- One track that isn't encrypted, or a track with some parts not encrypted, is
  enough to play the file. An iTunes film's chapter pictures don't count.
- A `pssh` box says nothing: it stays in unlocked files.
- `encv` and `enca` count only where the `tenc` box says that the samples are
  encrypted and the records of how (`senc`, `saiz`) are there. Where the samples
  share one start value, sound may do without those records.
- Sound that reads as AAC has been unlocked, and plays.

Known limits:

- Two rare kinds of unlocked file are refused, both of which kept their old
  description and records: a film in fragments with AAC sound, and a film or song
  with no AAC sound.
- A film whose start is unlocked mostly isn't opened either.
- Protected DVDs, WebM, Matroska, Windows Media and transport streams aren't told.
- No real protected file has been tried, only stand-ins (`tests/LockedClip.h`,
  `tst_container_crop`, `tst_mixed_folder`).

## Gone

A file that was deleted, renamed or whose drive was removed is skipped with a
note, marked, and plays again once it is back.

- A run of them goes in one step: "Can't play 001.mp4 or 1,999 more: they are no
  longer there". If a whole folder or drive is gone, the disk isn't asked again
  for each file (`src/playlist/MissingFiles.h`).
- A file whose drive goes away while it plays "stopped: the file is no longer
  there". It isn't called cut short.

## A disk that stops answering

**A read fails, the file still there.** mpv takes that for the end of the file.
The player sees that much of the file was unread (`src/player/ReadStops.h`), keeps
the place, and tries the disk once a second: "2.mp4 stopped at 0:08: its disk or
network folder doesn't answer. It plays on once that does". A skip or Pause
meanwhile counts from that place. After 20 s the file is marked and the list goes
on; the last file of a list stays, and Play tries again.

**A read hangs.** If the disk gives nothing for 3 s where the film should play, the
note says so (`src/player/DiskHangs.h`). Next, Previous and closing the window
don't wait for that disk: the player leaves that engine to close by itself and
goes on with a new one, at most four at a time (`src/player/EngineClose.h`).

`tests/tst_vanished_files` and `tests/tst_closing` check both.

## Changed while it is open

An export saved once more over the same file, or a recording still being written,
is a new file, while mpv holds on to the old one. When it is played again from its
end, or its reads stop, the player asks whether the file is still the one it
opened (`missing::versionLater()`), and opens the new version at the same place.
While that can't be opened yet, the note says "its file has changed and can't be
played yet".
