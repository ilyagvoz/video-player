# Seeking: keys, the seek bar, and files that are hard to seek in

> **Archived.** This is the text of December 2026, with its measurements. The current
> document is [../seeking.md](../seeking.md).

What happens when the user moves through a file, why, and how it is
measured. The numbers are in the pull request that brought this in and in
the project's seeking report; `tests/tst_seek.cpp` reproduces them.

## The rules

| Input | What the player does |
|---|---|
| Right / Left, one press | An **exact** seek 5 s on (Shift: 30 s). 5 s is 5 s, even where keyframes are far apart. |
| Right / Left **held down** (or pressed faster than every 200 ms) | Each repeat is a **keyframe** seek, which shows a picture fast however far apart keyframes are; every press still counts 5 s. 250 ms after the last repeat, an exact seek lands exactly where the presses lead (ten repeats: exactly 50 s on). |
| Right / Left pressed again **before the last seek is done** (taps on a big file, where an exact seek takes half a second or more) | A **keyframe** seek, which shows a picture at once, and the exact seek right after it (it waits for that picture). Before, each press was an exact seek that replaced the last one before it showed anything: tapping three times a second on 4K HEVC showed no new picture until the taps stopped (1.6 s with a keyframe every 2 s; 6 s with one every 20 s). On ordinary files a seek is done before the next press, and every press stays exact. |
| A click on the seek bar | One exact seek to the clicked time (it used to seek twice, on press and on release). |
| Dragging the handle | Keyframe seeks while it moves, so the picture follows; letting go lands exactly where the handle is. |

A press **while a film is still opening** (a moment, or seconds on a slow
drive) goes once it has opened, that far from its start: mpv takes no seek
before. Such a press was lost. A key held down counts once there, or twice if
it is held past the system's delay before a key repeats, as nothing shows how
far its repeats have gone (repeats over 120 ms apart, a slow setting, count
one by one), and a press in the first moment after the list moved on by itself
was meant in the film that ended, so it doesn't count. Left takes a Right
back however soon it comes, and Previous in the list's first film starts it
at 0 (`MainWindow::Private::seekBy`, `playPrevious`, `tst_window`
`skipsAsAFilmOpensCount`).

Two things make bursts (a held key, a drag) show pictures as they go:

- **Pacing** (`MpvPlayer::seekTo`). While a keyframe seek runs, the next
  one waits for it to show its picture, and only the newest waiting seek is
  kept. Without this, each new seek cancels the one before it before
  anything is drawn: holding Right on a 4K file with keyframes 20 s apart
  showed no picture for as long as the key was held. An exact seek, which
  can decode for seconds, is replaced at once by the next one instead.
- **Never backwards.** Going forward from a picture at 20 s with the next
  keyframe at 40 s, a keyframe seek to 25 s shows 40 s; the one to 30 s
  would show 20 s again. A keyframe seek that would move the picture
  against the way the seeks go is skipped; the picture waits until the
  seeks pass it, and the final exact seek lands on the target.

## The bar and the time stay honest

- While a seek runs, the bar and the time show **where it goes**
  (`MpvPlayer::position()`), and never jump back to where the picture was
  before the seek finished. Once it is done they show where the picture is.
- **Paused on a song** (no picture, or a still one like a cover), mpv's
  time after an exact seek reads short of where the seek went by the sound
  output's buffer (0.2 s with `ao=null`; not measured on real Windows or
  Mac sound devices), though playback resumes at the target. Counting each
  press from that reading lost the buffer every time: five presses of Right
  went 24.0 s, not 25. So, paused on sound alone after an exact seek that
  landed, the bar, the time and the next press go by the target, until
  playback or the next seek (`MpvPlayer::m_seekHeld`). Video goes by its
  picture's time, as before. The next seek ends the hold even when it
  isn't made: a drag back from a held jump to a place between mpv's short
  reading and the target is a keyframe seek back that mpv's reading has
  already passed, so it isn't sent and nothing moves. The time is then mpv's reading, as after every
  keyframe seek paused on a song (under 0.2 s from the target with
  `ao=null`), until the drag ends and its exact seek lands and holds again.
- **Played again** from there, mpv's first time is still the short one and
  its next is the target, so the bar flicked back about 0.15 s for a moment.
  Now the bar, the time and a press keep the target until mpv's time
  reaches it (`MpvPlayer::m_resumeHeld`), or turns out to be 1 s or more
  short of it (mpv was moved without the player asking), or the next seek
  or file comes.
- **A song with a cover, taken to its end**, keeps the place it was sent to
  (`placeInASongWithACover()`). An exact seek there lands
  past the last sound, and mpv 0.37 then gives the picture's own time, which
  for a cover is 0:00, with `eof-reached` set: the song stood at 0:00, and Left
  and then Play started it over. A click at the end of the bar and Right past
  the end always did that. A drag did it only once letting go sent an exact
  seek (`tst_window` `aSongWithACoverStaysAtItsEnd`). A film whose sound goes
  on past its picture reads the same way in MP4 and `.mpg`: 20 s of picture
  with 30 s of sound shows 0:19 at its end. That stays, since a film cut off at
  0:19 reads just the same, and its early end is how the player knows that it
  was cut.
- **mpv's late report of its time:** mpv sends changed properties only
  once its other reports are read, so its first report of the time after
  a seek can come after the seek's end (playback-restart), with the time it
  had while seeking: the target. The player reads mpv's time at once as a
  seek ends, so that late report put the picture's place
  (`MpvPlayer::shownPosition()`) back at the target until mpv's next time,
  about 50 ms later, and on a busy computer much later. Paused on a song,
  that hid the hold's short reading (a full parallel test run failed so).
  The first time report after a seek ends is now checked against mpv's time
  read then (`MpvPlayer::m_checkNextTime`; tst_player
  `seekEndsAtMpvsOwnTime`).
- **The window never waits for mpv in a film's skips:** a plain read or
  set of an mpv property waits until mpv's core ends its turn, and the core
  waits up to 200 ms for its video output, which waits for the window to
  draw. So in a 4K film, with Left or Right held, the window stood still for
  0.2 s at a time, up to 0.7 s where such waits came together: at each
  Right past the end (the length read), as a seek landed (mpv's time
  read), at each seek of a `.ts` that needs another offset (below), and a
  second into a slow seek. Now mpv is asked, and its answer comes as an
  event. As a seek lands, and at mpv's first word of its time after that,
  what the player needs to know (`endplace::Readings`) is asked for on the
  mpv client that watches the time (`endplace::Watch::ask()`), and that event
  and all after it wait for the answer (`MpvPlayer::Private::readAheadFor()`),
  so everything is still decided in the order mpv said it. Sent queued,
  the offset still counts for the very next seek: mpv empties its queue
  before it makes one (`tellDemuxerOffset()`). mpv runs plain calls ahead
  of queued ones, so a plain set beside a queued seek changed the seek
  before it too. Still plain: the look whether mpv holds the end, made
  with no seek running (at most 0.2 ms measured), sound files read
  straight through, and files still being written (tst_player
  `skipsNeverWaitForMpv`).
- **mpv's late report of a length that grows:** a seek is cut to the
  length, and a file read straight through (a chained Ogg recording,
  `LocalStreams.h`) has a length that grows as mpv reads it, which mpv
  tells a moment late. A seek to near the end of a 2.5-hour recording, made
  as mpv finished reading it, was cut to the length of a third of a second
  before, and landed 2 to 18 minutes short, in 1 to 6 runs of 10. A seek
  past the length the player knows now first reads how far mpv's reader
  has read, once it has read the whole file (`MpvPlayer::readLengthNow()`;
  tst_player `longChainedOggSeeksBackToItsStart`). mpv's own `duration`
  wasn't enough: mpv takes it from its reader only at the start of each of
  its turns, and answered a read with the last turn's in 1 seek of 40
  with the Windows and Mac builds' mpv. In any other file the seek goes at
  once, as far as the length known, and again if mpv then answers that the
  file is longer (`askLengthForSeek()`).
- **A seek past what mpv has read** of a file read straight through: mpv
  can't seek there yet ("Cannot seek in this stream"), and cut to the
  length read so far, the seek landed there. Undo of a cleared list goes
  back into such a recording the moment it loads, when mpv has read
  seconds of it, so it came back at the start or minutes in. Such a seek
  now waits until mpv has read 1 s past its target, or the whole file,
  looked at every 50 ms (about 2 s for 2:13:20 in a 2.5-hour recording,
  3.5 s for 3:43:20 in a 4-hour one), the target shown meanwhile; a newer
  seek replaces it, and a keyframe seek still running then no longer
  sends it early. After 20 s at most (a drive that stalls) it goes as far
  as mpv has read then, a second short of it (`MpvPlayer::seekWaitsForReading()`,
  `checkReading()`; tst_player
  `longChainedOggSeekAsItLoadsWaitsForTheReading`). Only seeks past the
  length heard, in a file opened through the app's straight-through stream,
  look at mpv's reading. The sound plays on from where it is meanwhile.
  Keys pressed during the wait count from the waiting place, but the way
  the seeks go (**Never backwards**, above) counts from where mpv is once
  the wait ends or a seek into what mpv has read takes its place: Left
  held through the wait counted as going back past a picture at the start,
  so no keyframe seek was made and the time showed 0:00 until the key was
  let go. The same holds after a raw Motion JPEG file's wait for its first
  picture (tst_player `aKeyHeldBackWhileASeekWaitsForTheReadingGoesBack`,
  `aKeyHeldBackWhileASeekWaitsForTheFirstPictureGoesBack`).
- **A place mpv doesn't hold** of a file read straight through, longer
  than mpv holds of it (512 MiB ahead and 128 behind, or for dictation 96
  and 32: `LocalStreams.h`): mpv reads no further once it holds all it may
  ahead, so a seek past that went as far as it held, and once it had let
  go of the start, a seek back to it did nothing at all, the sound stuck
  where it was and the time standing still (an 8-hour dictation, mpv
  0.37). FFmpeg never seeks in such a file. Now mpv is held paused out of
  sight for it (`MpvPlayer::startReach()`), the window going by the pause
  asked for: for a place past what it reads, it steps on to the end of
  what it has read, a keyframe seek there, which lets go of what lies
  behind as it reads on (`hopOn()`), until it has read past the place;
  for one before what it still holds (`seekNeedsReopen()`: mpv's
  `bof-cached` and `seekable-ranges`), the file is opened again from its
  start (`loadfile` with `replace`, `reopenFromStart()`). Then the seek
  goes as any, and once it has landed, pause goes back
  (`endReach()`). None of it shows: the place shown is the target all
  along, and the file opened again isn't said to start, load or end, nor
  the one it replaces to end, nor its length to go (`swallowForReach()`).
  Another file or a stop meanwhile ends the reach. An 8-hour SP dictation:
  every seek landed in 0.8 s at most, one back to its start in 0.26 s (tst_player
  `aDictationLongerThanWhatIsHeldSeeksAnywhere`). The length shown is all
  of it from the start, counted from the frames its blocks state
  (`countDictationLength()`): FFmpeg's was a guess from its size, 4% short
  in LP, and in the Windows build's newer reader only as far as mpv had
  read, so a recording looked as long as what mpv held, and no seek could
  reach past that (`aLongDictationShowsItsWholeLengthAtOnce`). FFmpeg up
  to 8.0 plays more of an LP recording that was paused (it reads on
  through the padding at each pause), so the length grows as playback
  passes it (`aPausedLpDictationNeverPlaysPastItsLength`). A seek back sent
  while mpv still steps on toward a place far ahead opens the file again,
  and mpv steps on from its start afresh: with the steps on through the
  file before left counted, such a seek landed where the reading of the
  file opened again stopped (`aSeekBackWhileSteppingOnLandsThere`).
- **Only a little short:** the target counts only while mpv reads at most
  1 s short of it (0.2 s with `ao=null`, 0.32 s at double speed; every jump
  is 5 s or more). Further short, the seek didn't move the sound, and the
  place is where mpv says. So on a **still picture** with no sound (an image
  behind a video file's name; the app skips picture files when they are
  opened), Right and Left do nothing: the time stays 0:00, as Right at the
  end of a song stays at the end. Before, five presses showed 0:25 on a
  picture with no length. (For the 15 ms the seek takes, the time shows the
  5 s it asked for, as it did before the hold was added.)
- **MPEG-TS and MPEG-PS** files have no index; FFmpeg finds the keyframe
  after the target, not before it, so an exact seek showed a picture up to
  a keyframe gap too late (9 s in a TS with 10 s between keyframes). When an
  exact seek lands more than 0.3 s late, the player seeks again starting
  earlier (mpv's `hr-seek-demuxer-offset`: the lateness plus 1 s, doubling,
  at most 60 s, for that file only, up to six times). From then on that
  file's seeks land on the first try. With three tries (2, 4 and 8 s back)
  a seek to 9 s in a TS with a keyframe every 10 s showed 10 s, and stayed
  there.
- **MPEG-TS and MPEG-PS, back to the start** (B, the bar, Play at the
  end): FFmpeg finds the place by the time each picture is decoded. In a
  film with B-frames that comes before the time it is shown, so at the
  start's own time FFmpeg finds the second or third picture, past the first
  keyframe, and the film started at the next one: 10 s in where keyframes
  are 10 s apart, up to 1 s in in a TV recording, with mpv 0.37 and with the
  Windows and Mac builds' alike. A `.mts` clip with one keyframe kept the
  picture from before the seek. A seek to within a second of the start now
  goes from the file's first byte (an offset of 60 s, until it has landed), so
  it decodes a second at most and later seeks start no further back. So
  does a keyframe seek there (the bar held at its start), sent as an exact
  one, since keyframe seeks take no offset (`tst_player`
  `backToTheStartShowsTheFirstPicture`). An offset of a second or two isn't
  enough: a film of one picture a second decodes its first picture seconds
  before it shows.
- **MPEG-TS, past its last keyframe** (a screen recording, or a film made
  with FFmpeg's x264 defaults: a keyframe every 250 pictures, 10 s at 25 a
  second): FFmpeg reads on from the place it finds to the next keyframe,
  and there is none, so an exact seek there decoded nothing and mpv met
  the file's end. Where the end wasn't held (more files after it in the
  list), mpv ended the file: Undo of a cleared list, or a move back, into
  the last stretch of such a recording, or the bar taken there, went on to
  the next file. While an exact seek runs in a TS file (or one whose format
  mpv hasn't said yet, as it opens), mpv holds the file open at its end,
  not paused there; it goes back to the last picture, and the seek goes
  again from further back, as above, until it lands. The end it met isn't
  said, and the hold goes as the seek lands, so the film plays on to its
  own end as before
  (`tst_player` `exactSeekInTransportStreamPastItsLastKeyframeLands`,
  `tst_window` `undoIntoTheLastStretchOfALongGopRecordingLands`).
  **Playing**, a seek to the end itself, or past it, ends the film there
  and the next file plays, as in any film. So does one into the file's last
  second (where a late landing isn't sought again), or in a film with one
  keyframe, more than a minute past it. The end it met then is left to mpv,
  not said as an end held: the window took that for a film played to its
  end and moved on by itself too (`tst_player`
  `exactSeekIntoTheLastSecondOfATransportStream`). On a network drive mpv
  keeps what it has read in its cache and finds the keyframe there: once it
  has read to the film's end, such a seek lands (`tst_player`
  `exactSeekIntoTheLastSecondOfACachedTransportStreamLands`).
- **Paused in a film, a skip near its end or to it stays in that film**, on
  its last picture (or the one asked for), whatever the format and the way
  of skipping (an arrow key pressed or held, the bar clicked or dragged, the
  wheel over it), with more files after it in the list too. Play then
  finishes it, and the next file plays. mpv does so by itself only while it
  has a picture on the screen (`handle_eof()` in its `playloop.c`): an MP4 or
  Matroska film stayed. Where FFmpeg's seek found no keyframe after the
  place, mpv ended the film, and the next file came, waiting paused at 0:00.
  With 51 films in the real window (Linux, mpv 0.37), the bar or Right to
  the end did so in nearly every MPEG-TS, with sound too, and in some
  `.mpg`, `.vob` and FLV files. Now the hold above is taken by any seek made
  while paused in a film, and stays past its landing until Play
  (`MpvPlayer::staysAtItsEnd()`; as the file opens, also before mpv has said
  its tracks: the answer lets go of a song); the end mpv meets meanwhile isn't said, or
  the window would move on and play (the review of #573;
  `tst_window` `reviewPausedJumpIntoTheLastSecondKeepsThePause`). There an
  exact seek into the last second goes again from further back until the
  picture is there, as in a TS file at its very end (below), in MPEG-PS and
  FLV too (`MpvPlayer::mayMissItsPicture()`, `tst_player`
  `pausedDragToTheEndStaysOnTheLastPicture`). Two limits: more than a minute
  past a film's only keyframe the film stays, but on the picture from before
  the skip; and a file still being written has holds of its own (below). A
  song is as before: paused and taken to its end it ends, and the next file
  waits paused (`tst_window` `aSongPausedAtItsEndLeavesTheNextPaused`).
- **While the seek bar is held with the mouse, the file stays**, playing or
  paused, film or song: the hand may still go back into it. Dragged to the
  end of a playing film and held there, the bar let the next file start, and
  the way back moved through that one. The bar now takes the hold above as it
  is pressed (`MpvPlayer::setSeekBarHeld()`, `staysAtItsEnd()`), so a film
  that plays on to its end under a still hand waits there too. Let go at the
  end, a playing file ends and the next one plays, and a paused film stays.
  A click at the end counts as it is let go. The end met under the hold isn't
  said in the last file of a list either, until it is let go: there, a
  paused `.ts`, `.mpg` or FLV film counted as played to its end by the drag
  itself (a keyframe seek past its last keyframe), and moving the bar on
  played it (`tst_window` `aFilmStaysWhileTheSeekBarIsHeldAtItsEnd`).
  The bar also lets go when it goes out of sight, the window minimised or
  hidden under the hand: that release may never come, and the file would wait
  at its end (`SeekSlider::hideEvent()`,
  `tst_window` `heldSeekBarLetsGoWhenItGoesOutOfSight`).
- **HEVC in MPEG-TS** (DVB-T2 broadcasts, TV recorders, x265's own TS
  output): FFmpeg's TS reader keeps no list of keyframes, so a seek lands on
  whatever picture its search finds, in any FFmpeg (8.0 and its newest code
  too). FFmpeg 6.1's HEVC decoder (Ubuntu 24.04's) makes up the pictures
  that one refers to as flat grey, and shows everything up to the next
  random-access picture broken: an exact seek into the middle of a gap
  showed grey blocks (88-97 % of the picture, measured with open and closed
  GOPs, random-access pictures 0.5, 1, 2 and 5 s apart, and interlaced
  video), held there while paused. FFmpeg 8 (the Windows and Mac builds')
  shows none of them, so the seek landed late, at that picture, and the
  rule above sought again, up to three times. As such a file opens, the
  player reads its first random-access pictures (by its programme tables
  and each picture's first slice: `tsjoin::keyframeGap()`, at most 5
  pictures or 64 MB, on a thread of its own) and starts exact seeks 1 s
  further back than the longest gap between them, so the decoder passes
  one before the target: the picture is the film's, the same as a decode
  from the file's start shows there, on the first try
  (`exactSeekInHevcTransportStreamShowsTheFilm`). The price is decoding
  from further back: an exact 5 s skip in a 1080p file with 5 s between
  random-access pictures took 0.6-0.8 s, where the same video in Matroska
  (which has an index) took 0.4-0.6 s, on a busy 4-core Linux box with
  FFmpeg 6.1; with 1 s between them, as in broadcasts, 0.26-0.34 s.
  Keyframe seeks (the pictures shown while the bar is dragged or a key
  tapped fast) take no offset, and with FFmpeg 6.1 may still show grey;
  the exact seek after them shows the film. An exact seek asked before
  the look has answered waits for it, 3 s at most: the way back after
  Undo of a cleared list (and a move back) seeks right as the file opens,
  before mpv has said what the file holds and the look has started, and
  went with no offset. In a file named as MPEG-TS (`.ts`, `.m2ts`,
  `.mts`, `.tp`, `.trp`, ...) such a seek now waits for mpv to say what
  the file holds, then, in HEVC, for the look; any other file seeks at
  once, as before. With FFmpeg
  8 such a seek into the stretch after a film's last random-access
  picture decoded nothing: in the Windows build under Wine, Undo at 0:37
  of a 40 s 720p HEVC TS (a random-access picture every 10 s, sound)
  left the window with no picture, calling the film "Audio", and Play
  played its last seconds as sound alone, then the next file; a film
  with no sound ended at once (`tst_player`
  `hevcTsSeekBeforeTheKeyframeLookShowsTheFilm`). With FFmpeg 6.1 the
  same Undo showed grey blocks. Now both show the film there; the Undo's
  seek waited 21 ms for the look on Linux. A look
  still running after 3 s (a slow network drive) lets that seek go, and
  the exact seeks after it start 12 s back (further than x265's default
  gap between keyframes, 250 pictures) until the look answers.
- **MPEG-TS joined byte-wise from pieces whose clocks start again** (a
  stream download stitched together after an ad break or a restart; `cat
  a.ts b.ts`): FFmpeg reads a TS file's length from the times at its head
  and its tail, so the seek bar showed the last piece's length (20.2 s of
  the test data's 22 s file); a skip past that length was cut to it (to
  21 s landed at 20.1 s), and one into the first piece could land in a
  later one with the same times (to 1 s landed in the second piece); and
  played through a join, mpv could end the file there (the format check's
  joined clip: 0.98 of 2 s with mpv 0.37, 0.94 with 0.41). mpv's own
  mend (`demuxer-lavf-linearize-timestamps`) can't
  be turned on for every TS file: mpv 0.41 never resets what it has seen
  on a seek, so a skip back in an ordinary one would shift everything
  after it. So the player looks at each TS file as mpv opens it (on the
  thread of `src/player/LocalStreams.h`): a file of up to 16 MB whole, a
  bigger one in 256 samples spread through it, reading on wherever the
  clock steps back more than 0.1 s, jumps ahead more than a minute, or
  moves to another stream. A jump counts as a join only if the clock keeps
  to it (its next three clocks go on from it, the first from it alone);
  one that comes back is a damaged byte (a reception error, a bad sector),
  and an ordinary file with one plays as it always did (the review of
  #409 found such a 30 s file shown 26 hours long; 0 of 16,800 damaged
  ordinary files get a join now). Each piece moves by its frames' times
  alone, those within 10 s of its clock, and a jump with no frames on one
  side is no join. A file with a join goes to mpv through a
  read-only stream of its own (`vpts://`, `src/player/TsJoins.h`) that
  moves each later piece's times (PCR, and each packet's PTS and DTS) on
  to follow the one before, so the clock runs on, the seek bar has the
  whole length, and skips past the join and back land where they were
  asked to (to 10, 21, 1, 15.5, 0.6 and 3 s, paused, each on its own
  piece's picture). Files with no join, written in the last 30 s (a
  download or recording still
  growing, read as it comes: below), or only in the cloud, open as before, and so
  does a file whose look takes over 2 s (a slow network drive: mpv waits
  for the look before it opens the file); that answer is kept, so the
  next open doesn't wait again. A look stops at its next read once mpv
  no longer waits for it (Next, or the app quits). The file on disk is
  never changed.
- **A raw recording of several TV channels** (all that a transmitter sends:
  MPEG-TS with several programmes, each with a clock of its own): FFmpeg
  takes the earliest clock of all for the file's start and the latest for
  its end, and the channel that plays is hours from it: 8 s of it started at
  2:45:46. And mpv plays the lowest-numbered channel that lists streams: one
  that sends nothing didn't open. The same look as for joins reads the
  tables and the first frames of each channel (until each has shown a
  picture, 1.5 s of them or 8 MB at most: 2-12 ms), and the same stream then
  leaves the other channels out (`Fix::programme`: their packets are read as
  null packets, and the table of programmes names the one): the
  lowest-numbered with pictures, or with sound where none has. That is the
  channel that mpv plays, but for one that sends nothing or a radio channel
  before it. The player has no choice of channels, so nothing is lost by it.
  Channels on one clock (within 1 s) are left as they are. A file written in
  the last 30 s is too: it still shows the broadcaster's clock.
  From a network folder, such a recording and a joined one are read as far
  ahead as mpv reads any file there (`Route::readAhead`): it doesn't by
  itself for what comes through the app's stream, and held 1 s of them.
- **An MPEG-TS recording that grew while it was open, then stopped** (a
  TV or screen recording, `.ts`, `.m2ts`, `.mts` and the other TS names):
  mpv's own reader, once it had seen the file grow, waited at its end for
  more of it ("File is apparently being appended to"), and the length
  stayed FFmpeg's from the file as it opened, moved on only as mpv read
  past it. In the real app (Linux, mpv 0.37) the first skip after a
  30 s recording stopped took 14 s, and Right after Right stopped at
  0:15, held there as at the end. A TS file written to within 30 s as
  it opens (and not one with a join, above, which such a file never is)
  is now read through the app's growing-file stream (`vpgrowts://`,
  `src/player/GrowingMatroska.h`): its end waits for more only while the
  file grows (written within the last 3 s, by its drive's date once a
  read has seen it grow), and not before the stream has seen it grow at
  all (FFmpeg reads to a TS file's end as it opens it: a wait there made
  a fresh recording's first picture 2.9 s late). Its length is looked at
  each second while it grows, from its first and last times as FFmpeg
  counts them (`tsjoin::lengthOfFile()`). An exact seek that shows a
  picture more than 0.3 s before its target goes again from further
  back, as one that lands late does above: FFmpeg found a place after
  the last keyframe, and mpv took the seek to the last frame before the
  length it knew (0.5 to 0.9 s short from where mpv had read none of the
  end). Each Right now lands in 20 to 30 ms, the last on the last
  picture, and one that goes on growing plays on into what came
  (`tst_player` `tsSkipToAStoppedRecordingsEndLandsAtOnce`,
  `tsRecordingOpensAtOnceAndPlaysOnAsItGrows`).
- **Any finished MPEG-TS file, at its very end** (`.ts`, `.m2ts`, `.mts`):
  the same early landing hit ordinary files too. FFmpeg's TS seek goes by
  the clock, not by keyframes, so near the end it can land after the last
  keyframe; mpv then gets no picture for the exact seek and shows one from
  further back (its "seeking to last frame"), sometimes only after the
  seek has been read as landed. In the real app (Linux, mpv 0.37) a jump
  on the bar to the end of a 60 s 1080p TS with a keyframe every 10 s
  showed 52.6 s, Right from 58.8 s went back to 52.7 s, and a 120 s one
  with 30 s between keyframes showed 107.8 s; headless, 20 of 40 such
  jumps in ten TS, M2TS and MTS files landed 0.5 s to 22 s short. Now an
  exact seek in any TS file with video that shows a picture more than
  0.3 s before its target goes again from further back (the shortfall plus
  1 s, doubling, up to six times and 60 s; it stops once two tries show
  the same picture, as in a file whose sound runs on past its last
  picture), and the offset goes back to what it was at the next seek.
  Such a seek can also show **no picture at all**: FFmpeg's place came
  after the last keyframe, and nothing from there decodes. mpv then seeks
  its last frame on its own (its keep-open does so only when its video
  output has no picture at the end), from about the same place, and gives
  that no second try. mpv's time can't tell this from a landing: with no
  picture it reads the target, or for a moment the sound's place where
  sound came first. In the real app (Linux, mpv 0.37) a jump on the bar to
  the end of a full-HD camcorder film (50 pictures a second, a keyframe
  every 5 s) kept the picture from before the jump, the time reading the
  end, 1 jump in 8 on a quiet computer and 3 in 5 on a busy one; with no
  sound, every time. So mpv's own seek after an exact seek to within 1 s of
  a TS file's end counts as no picture: 50 ms later the player seeks again
  from further back, whatever the time reads (by how far short it reads,
  if well short; else twice as far back as the last try, 2 s at least,
  with the same limits, and not stopped by a landing like the one before,
  as each with no picture reads the target). Each try with no picture
  brings mpv's own seek again, and the next try. Each now lands on the
  last picture (within 0.03 s of the end in the real app, 20 jumps of 20
  on the camcorder film, quiet and busy; `tst_player`
  `tsSeekToTheEndShowsTheLastPicture`, which compares the picture shown
  with the last one decoded from the file's start). Seeks elsewhere
  in a TS file, and other formats, are unchanged (the format check's 18
  TS clips play as before; MPEG-PS and FLV films paused at their end came
  later, above). In an HEVC TS the offset that goes back is
  the one the look at its keyframes (above) set, also when that look
  answers while the retries run: else the seeks after the jump started
  from where the file opened, and showed grey blocks again
  (`hevcKeyframeLookDuringAnEarlyRetryIsKept`).
- **MPEG-TS whose sound runs on past its last picture** (some TV and
  camcorder recordings): an exact seek into the stretch of sound alone, or
  anywhere past the last keyframe, decoded no picture (FFmpeg reads on from
  the place it finds to the next keyframe, and there is none). The sound
  still plays there, so mpv meets no end and makes no seek of its own:
  it lands on the sound, its time reads the target, and the picture from
  before the skip stayed. In the real app (Linux, mpv 0.37), a 20 s film
  with 23 s of sound and a keyframe every 5 s, paused: the bar to 20.0 s
  from 11.5 s kept the 11.5 s picture, Right from 15 s to 20 s kept 15 s.
  mpv has no word for a seek that decoded no picture, but its rate of the
  pictures shown since the seek (`estimated-vf-fps`) is there only once
  one was: after such a landing, with the sound still playing (mpv's
  `audio-pts` is there), the player seeks again from further back (twice
  as far each time, 2 s at least, with the limits above). From a keyframe
  before the target, mpv decodes on to it, or to the film's last picture
  and shows that (`MpvPlayer::seekAgainIfNoPicture()`, `tst_player`
  `tsSkipIntoSoundPastThePictureShowsTheLastPicture`). This takes in a
  jump to the very end while mpv still has sound there: such a jump that
  shows no picture now goes again from further back at once, before mpv
  seeks its last frame on its own. In `tst_player`
  `tsSeekToTheEndShowsTheLastPicture`, the film with a keyframe every
  10 s, whose sound lasts to the end, takes this way every time. The TV
  recording's sound ends 66 ms before its picture, so its end jump goes
  either way: this way when mpv's sound clock still runs at the landing
  (it stops short of the end), mpv's own seek and the watch for it when
  mpv already reports the sound as ended (often under load); its rows
  pass either way. mpv's own seek and the watch for it (above) come
  where no sound plays at the landing (a film with no sound, or a jump
  past the sound's end), or once these tries have run out; the rows with
  no sound there always go that way.
- **ADPCM WAVs whose header misstates their bytes per second** (IMA and
  Microsoft ADPCM, the voice-recorder kinds): FFmpeg's WAV reader seeks by
  that figure alone, and FFmpeg's own encoder (every release up to 8.1)
  writes 16000 there whatever the codec makes. In a 30 s IMA ADPCM WAV it
  made, a skip to 20 s read from 29 s while the clock showed 20 s, and the
  file ended 0.7 s later; in an 8 kHz Microsoft ADPCM WAV the same skip
  went past the end and playback stood still. For these two codecs the true
  figure follows from the header (block size, samples per block, rate), so
  the player hands such a file to mpv through a read-only stream of its own
  (`vpwav://`, `src/player/WavHeaderFix.h`) that reads it as it is, with
  only those four header bytes put right; files whose figure is within 2 %
  open as before, and the file on disk is never changed.
- **FLAC in Ogg** (.oga, and .ogg holding FLAC): FFmpeg's Ogg reader
  (6.1 to 9.1, and the master of December 2026 in the Windows engine)
  times only the packet that ends a page, and counts the others on from
  where it was asked to start. Every packet it has read goes into FFmpeg's
  list of places with its page's position, so all but one entry per page
  pair the page's start with a later time. A skip into what has been read
  (back, or forward into what mpv read ahead) starts at the page and counts
  from such a time: the sound played from up to a page earlier than the
  place asked for (1 s as FFmpeg writes them, 0.34 s as the flac tool
  does), while the clock showed that place, ran on and then stepped back
  to the sound at the next page. The bar to 12.0 s in a 24 s song played
  from 11.16 s; the clock moved 1.1 s in the 2 s after the click. In such a
  file exact seeks start 2 s earlier (`hr-seek-demuxer-offset`,
  `kOggFlacOffset`): mpv decodes the mis-timed page, drops it as before
  the target, and lands by the next page's own time. Ogg Vorbis and Opus
  time each page's first packet themselves, and plain .flac files don't go
  through Ogg: they are left as they were. Measured on the Linux, Mac and
  Windows engines alike (`tst_player oggFlacSkipLandsWhereTheClockSays`).
  The player learns that a file is FLAC in Ogg from mpv's answers on its
  tracks and format, a moment after the file opens (more on a busy
  computer), so an exact skip made before then in a file named as Ogg
  waits for them (below, at "Which of these a file is"). Before, on a busy
  computer mpv had read a whole song before the answers came, and a skip
  to 5.7 s in that moment played from 5.05 s. Such sound under another
  name still can.
- **RealMedia with RealAudio 14.4 sound, as FFmpeg writes it** (videos,
  and sound alone, .rm or .ra by FFmpeg's name; .rmvb, and .rv, .rvx and
  .rax, the names freedesktop.org's MIME database gives RealMedia, go the
  same way: a .rv film read as it is played silent and a quarter slow):
  FFmpeg's RealMedia writer stamps every 14.4 sound packet 0:00 (it gets
  the codec's frame length as 0; FFmpeg 6.1, and its code as of December
  2026). mpv then hears the sound stand still at the start: the picture
  fell about half a second behind the sound in the first seconds, and after
  any skip mpv threw away every sound packet as "before the place skipped
  to", so the rest of the film, and every later skip, played silent. Each
  14.4 frame is 20 bytes and 20 ms of sound, so the player hands such a
  file to mpv through a read-only stream of its own (`vpra144://`,
  `src/player/Ra144TimeFix.h`) that reads it as it is, with only those
  packets' times put right: 20 ms for each frame before them. It finds the
  packets as mpv reads, so a file opens as fast as before. With sound
  alone the clock stood still and any skip ended the file, so it couldn't
  be skipped through at all (below); read this way its clock runs, a skip
  lands where it was asked to (to 1, 2.5, 3.5, 5 and 7 s in an 8 s
  file, paused, each second's tone in place after it), and its length is
  counted from its frames (`ra144fix::soundSeconds`): its header states
  an hour (written to a pipe) or none (written to a file). Only files whose
  first 14.4 packets all say 0:00 go this way; sound whose packets carry
  their times, as the format means them to, other sound, and RealAudio 1.0
  (below) open as before, and the file on disk is never changed. Which files go through either stream is
  decided as mpv opens them, on a thread of their own
  (`src/player/LocalStreams.h`), so a file on a stalled drive doesn't
  hold the window.
- **RealMedia written by FFmpeg** (any sound: 14.4, AC-3, ...) has no
  index: the header's index offset is 0. FFmpeg then finds a place by a
  search that reads from the middle of a packet, and it can take bytes of
  a picture or of the sound for a packet header: the skip lands late, or
  runs off the end and ends the file (in an 8 s film with AC-3 sound,
  paused skips to 4.5, 5.5 and 6.5 s did). Reading the whole file ahead
  is not enough (5.5 s still failed: FFmpeg searches between the
  keyframes it knows). So for a RealMedia file whose header names no
  index the player has mpv read it whole ahead of play and find the place
  among the packets it holds (`demuxer-readahead-secs` and
  `demuxer-seekable-cache`, for that file only;
  `src/player/RealMediaIndex.h`). mpv holds at most 150 MB ahead of the
  place played and 50 MB behind it; a skip further away than that goes
  to FFmpeg's search, as before. A file whose header names an index
  (RealProducer's) is opened as any other.
- **Speex in Ogg** (.spx, and .ogg or .oga holding Speex): the same fault
  as FLAC in Ogg (above; FFmpeg's Speex code times a page's first packet
  only at the very start of the file), with longer pages. A page holds up
  to 255 packets of 20 ms or more: 1 s as FFmpeg writes them (skips up to
  0.95 s early), 1 to 2 s as speexenc writes ordinary speech, 5.1 s at its
  lowest bitrates and with VBR over quiet stretches, 10.2 s there with two
  frames to a packet (up to 9.8 s early; the clock itself landed seconds
  early too), and 14.5 to 15.2 s with three or more, the longest it
  writes: its pages end at about 4 KB. In such a file exact seeks start
  16 s earlier (`kOggSpeexOffset`; 2 s and 6 s fell short, and 11 s with
  15 s pages, up to 10 s early), about 20 to 40 ms more per skip. Only
  digital silence with VAD and DTX makes longer pages (up to 51 s), and
  a skip that starts early there starts in silence.
  Speex beside a moving picture (Theora) is left as it was: FFmpeg then
  finds the place by the picture's times, and the sound lands right.
  Measured from the sound on the Linux engine (FFmpeg 6.1 and 8.0) and the
  Windows engine (`tst_player oggSpeexSkipLandsWhereTheClockSays`).
- **VBR MP3 without a Xing or VBRI header** doesn't say how long it is, and
  FFmpeg guesses from its first frames' bitrate: an hour-long file that is
  quiet first and loud later was shown as 1 h 52 min, so a click at 75 %
  of the bar went past the end. The player counts the MP3's frames in the
  background (`medialength::scanMpegAudio`, milliseconds per song) and uses
  that length when it differs. Seeking itself is exact in those files
  (checked by ear, see below).
- **Matroska (.mkv, .webm) and MP4 (.mp4, .mov) cut short** (an
  interrupted download or copy) keep a header that states the whole
  length, and mpv took it: in a 30-minute film cut at 70 %, the bar showed
  30:00 though only 21:00 was there, and a click at three quarters of the
  bar or later went past the end and ended the film (in a list: the next
  file played). The player looks at the file's top level as it opens
  (`medialength::scanCutShort`): a Matroska Segment whose stated size, or an
  MP4 box (most often the media data) that ends past the file's end, is
  cut. Only then it finds the last whole frame: in Matroska, the last two
  clusters' blocks, found by looking back from the end (B-frames shown
  later can sit in the cluster before the last); in MP4, by the sample
  tables, the first frame that ends past the cut, in each track: the film
  lasts as long as its longest track, so a file that stores its video
  whole before its sound (not beside it) keeps the video's length though
  part of the sound is gone. Frames are timed as shown (B-frames' offsets)
  and moved by the track's edit list; an edit list of more than one edit
  (a track that starts late, after an empty edit) is left to mpv, but for
  the wait that all tracks start with (the next point). That time is the file's
  length, so the bar spans what can be played and a click lands in the
  film. Milliseconds, in the background; a whole file reads a few headers.
  The end of such a file is still told as early ("ended early: the file is
  cut short"), against the length it states, also where mpv's reader says
  nothing of the cut (a Matroska file with its index first). An MP4 whose
  index comes last
  (FFmpeg's default) and was cut doesn't open at all; a Matroska file of
  unknown size (written live) says nothing of its end: see the next point.
  Left to mpv is an MP4 whose cut leaves every frame (padding after them cut off),
  a file only in the cloud (any read of it waits for the whole download),
  and a Matroska file whose clusters tried hold more elements than a real
  file's (a crafted one: the look gives up rather than take hours).
  A download still being written as it opens (wget, curl, a browser
  writing under the final name) looks cut too. A file found cut is looked
  at again each second (its size, on a disk look of its own; its frames
  only if it grew): its length grows with it, and once it is whole it has
  the length it states, so a seek past where it stood when it opened
  lands. Only once its top level says so (`statesMoreThanIsThere`): a look
  that finds nothing after a read failed keeps the length and tries again.
  A Matroska file is looked at again from where the last look's clusters
  were, forward a cluster header at a time (stepping over padding, a
  SeekHead, Cues or Tags between clusters): a few hundred bytes read, not
  the megabytes of its end that a look from scratch reads (on a network
  drive that doubled the traffic of the download). Playback that passes
  the length grows it at once. A length found only after Next (mpv still
  taking the file down) isn't shown beside the next file's name.
- **An MP4 or MOV with nothing at its start** (a clip cut out of a longer
  film or a camera's recording, its times kept: every sound and picture
  track begins with an empty edit): mpv doesn't move an MP4's times to 0, as
  it takes FFmpeg not to look for their start ("skipinfo" in its
  demux_lavf.c), so a clip of 10 s with a wait of 10 s started at 0:10,
  "0:10 / 0:10", and its length grew to 0:19 as it played; a click at 60 %
  went back to the start. As such a file opens (its header is read for its
  crop anyway: `containercrop::Header::startsAt`), the player has mpv look for
  the start (`demuxer-lavf-probe-info`), for that file alone: it plays from
  0:00, and lasts as long as it lasts. Only where every track waits, for
  1 s or more (`kLateStart`): a track that starts later than another keeps
  its wait, and the shifts of a frame or two that most MP4s have stay as
  they were. Nor where the edits leave out frames of a track (a clip trimmed
  by its edit list alone): FFmpeg's length of it is that of the frames, which
  only the wait hides.
- **Matroska and WebM written live**, front to back with nothing filled in
  after: a browser's recording of a screen or a webcam (MediaRecorder), or
  that of a recorder that stopped half-way. The Segment states no size,
  and there is no length and no index. mpv's length is then how far it has
  read: a 29.8 s recording from Chrome showed 0:02, and a click at 95 % of
  the bar went 2 s ahead, cut to that. mpv itself can seek anywhere in such
  a file: it reads on to the place, noting the keyframes on its way (mpv
  0.37, 0.41 and the Windows and Mac builds' commit, built on Linux). So
  only the length was missing. The player takes the last frame's time
  (`medialength::scanLiveLength()`), looked for from the file's end as in a
  file cut short, once the file has loaded: a few MB read at most in an
  ordinary recording. A file of up to 16 MB is walked through whole, for
  the latest time in it: some pages save a recording joined to the ones
  made before it. Such a file plays on through them all, but its clock
  starts again with each, so the bar reaches only as far as the longest.
  (Of a bigger one it knows the last recording's end only, until mpv reads
  a later frame.)
  Nothing in the file tells one that has stopped from one still being
  recorded. So only a file that nothing was written to for 10 s
  (`kLiveSettledMs`) gets this length; a newer one keeps mpv's until then.
  It is looked at each second (its size only) until it hasn't grown for
  30 s. If it grows meanwhile, its length is mpv's again, until those 30 s
  have passed (`MpvPlayer::lookForLiveLength()`; tst_player
  `liveRecordingShowsItsLengthOnceItHasStopped`). One written to again
  later still, as after a long pause in the recording, isn't noticed: its
  length then grows as mpv reads past it.
  The first skip far ahead reads all of the file up to there: in an hour of
  720p (1.2 GB), to 90 %, 0.3 s from the disk cache and 10 s from a drive
  of 100 MB/s that had 30 % read already. The picture stands still
  meanwhile; Next works. Skips back, and to places passed before, take no
  such time.
  A size can be marked as unknown in one byte as well as in eight, and the
  Matroska project's test file of a live stream does so. The mpv of the
  Windows and Mac builds takes the short marks for a size (127
  bytes, for one byte: `ebml_read_length` in its ebml.c), and said that the
  file is damaged. Where the first cluster has one, and the file goes on past
  what it would say (`mkvstart::Look::sizesMisread`, read with the look for a
  late start), FFmpeg's reader plays the file, for that file alone.
- **An MP3 or AVI cut short, or still being written as it opens**: its
  length is the frames counted (`countMpegAudio`, `countAvi`), and the
  bar's end grows as playback passes it. Once the file reaches the size
  its header states (looked at each second, its size only) it is counted
  again and has its whole length; its end is judged against the length
  the header states, so a download that finished while it played isn't
  called cut short.
- **A song cut short, or that states no length** (`player/SoundLength.h`,
  `soundlength::count()`): FFmpeg takes the header's word in FLAC, APE,
  WavPack, TTA, AIFF, AU, DSF and WAV of compressed sound, so a song cut in
  half showed all of its length, and a skip past the cut ended it. What is
  there is counted from its own marks, not decoded: in FLAC and WavPack the
  last whole frame says its place (a FLAC's checked by its checksum), looked
  for in the last 64 KB and up to 4 MB back; APE and TTA keep a table of
  their frames; the others' bytes last alike. Then it is as an MP3 cut short:
  told at its end, held at the edge of a download, and longer as more comes.
  WAV and AIFF whose sizes were never filled in claim nothing, nor does a
  FLAC or WavPack made in a pipe from such a WAV, which states 2 or 4 GB of
  sound. Songs joined end to end in one file number their frames afresh:
  16 places are looked at, and where the numbers don't rise there is no count
  (mpv's length, the first song's, stays; all of it plays). FLAC and
  WavPack don't say how big the whole file is, so one that grows is counted
  again at each look (its end alone is read).
  A FLAC or WavPack file may state no length (one recorded, or made through
  a pipe), and raw AAC never does: mpv then shows how far it has read, or a
  guess from the bitrate. Its count is its length (raw AAC's frames are
  walked through, as an MP3's), but only once nothing has been written to it
  for 10 s (`kSongSettledMs`): nothing in it tells one that has ended from
  one still being recorded. Such a file says nothing of a cut.
  Left to mpv: raw AAC in LATM or ADIF, DSD and odd sample rates in WavPack,
  a FLAC whose sample rate or depth changes part-way. Formats that show what
  is there but say nothing of a cut: Ogg (Vorbis, Opus, Speex), CAF, W64,
  VOC, AC-3, DTS and WMA (a cut WMA's length is a few seconds off, too).
  A whole WMA song can state more than it holds (one cut out of a longer song
  with that one's header kept: 0:59 for 7 s, whose click at 60 % ended it).
  Its last packets say when their sound starts and how long it is, and where
  that is over 1 s short of what the header states, it is the length
  (`countAsf`). Only of sound alone, with all its packets there: nothing says
  that such a song is cut, as it isn't.
- **An AVI whose header was never filled in** (written to a pipe or by a
  capture that stopped) claims 2^30 frames and has no index; FFmpeg then
  says anything from an hour to 1035 hours. The player counts the AVI's
  video frames in the background (`medialength::scanAvi`: it reads each
  chunk's 8-byte header, 0.3 s for a 370 MB file read from disk) and uses
  that length when it differs. Until the count is in, a length that claims
  over a day at under 2 KB a second is replaced by an estimate from the
  rate mpv reads the file at. The length grows if playback passes it (a
  file still being written). Seeking in such a file works: FFmpeg reads
  forward to the target, so a click far into a big one can take a few
  seconds. A merely truncated AVI (an interrupted download) already gets a
  sensible length from FFmpeg.
- **Raw Motion JPEG** (.mjpeg, .mjpg: JPEG pictures one after another, as
  webcams and IP cameras save them) says no length and has no index. The
  player opens it with FFmpeg's raw Motion JPEG reader (see "Files no seek
  works in" for the other way FFmpeg reads it), which numbers the pictures
  25 a second as it reads them and finds a place by reading on to it, once:
  with mpv 0.37 and 0.42, a seek forward or back lands on the picture at
  that time (in a 60 s file whose noise changes with every picture, the
  one FFmpeg decodes there: 26-27 dB alike, 16 dB for the pictures either
  side of it), in 0.1 s through 150 MB and 1.2-3.6 s through 1.5-3.3 GB in the
  disk cache, and at once after that. mpv's length is how far it has read
  (1.4 s at the start). The player counts the pictures in the background
  (`medialength::countMotionJpeg`: a picture's start marker, skipping its
  header, so a thumbnail in it doesn't count; about 0.3 s a GB from the
  disk cache, the disk's own speed otherwise) and shows no length until
  then. A file over 256 MB first gets an estimate, in milliseconds: the
  pictures a byte holds, measured at 256 places, times the file's size
  (`medialength::estimateMotionJpeg`; within 0.3 % in camera-like files of
  60 s to 10 min, 3-20 % off in files whose scene swaps between still and
  busy many times). Until the count replaces it, an estimate that playback
  or mpv's reading passes grows; a seek past the true end ends the file,
  as at the end of any file. A seek asked for before the file's first
  picture is shown waits for it (FFmpeg's decoder otherwise takes smaller
  pictures that follow for one field of interlaced video), but at most
  5 s: a picture that never comes (a stalled drive) doesn't keep seeking
  held. The first picture came within 0.1 s of a seek as the file loaded,
  also beside heavy CPU load, and within 1.35 s with mpv reading 150 MB of
  the file before it plays (`tst_player`
  `rawMotionJpegSeekWaitForTheFirstPictureEnds`).
- **Raw MPEG-1 and MPEG-2 video** (.m1v, .m2v, .mpv: pictures one after
  another with no container, FFmpeg's "mpegvideo", as DVD and broadcast
  tools write them) says no length and has no times. FFmpeg times the
  pictures as it reads them and seeks by reading on to the place, but
  mpv's length is how far it has read, a second or so ahead of playback,
  and a seek was cut to it: in a 30 s film Right went 1.7 s, not 5, and
  Left didn't land where asked either (mpv 0.41 with FFmpeg 8.0); with
  mpv 0.37 and FFmpeg 6.1 the length read 1.08 s more than the place
  played, and three presses of Right in four did nothing at all. The player counts the pictures in the
  background (`medialength::countMpegVideo`) the way FFmpeg times them:
  its parser makes a packet of each picture, or of a field and the
  picture after it, and gives each packet one frame, or more where its
  first picture's coding extension repeats a field (3:2 pulldown) or a
  frame, at the rate the last sequence header (and its extension) states.
  This was checked against FFmpeg 6.1 and 8.0's own packet times on films
  at 23.976, 25, 29.97, 50 and 120 a second, MPEG-1 and MPEG-2, with B
  pictures, joined at three rates, cut off mid-picture, and with pulldown
  flags, repeated frames and field pictures set in their headers; FFmpeg
  9.1's parser and timing code read the same as 8.0's. (Right after a rate
  changes, FFmpeg itself can time one group of pictures at the old rate,
  as it ends its first look at the file: 7 ms in a joined test film.)
  At a file's end it does as FFmpeg does too: bytes after the sequence
  end code, like zeros a tool padded the file with, are one more picture's
  time, and a sequence header cut off by the end is no header.
  About 0.4 s a GB from the disk cache. Until the count is in, the length
  is estimated from the rate mpv reads the file at, and seeks aren't cut
  to it. A 30 s film now shows 30 s, and Right and Left go 5 s each way
  (`tst_seek` `rawMpegVideoKeysSkipFiveSeconds`, `tst_player`
  `rawMpegVideoShowsItsLengthAndSkips`).
- **Other raw video streams FFmpeg seeks in** (MPEG-4 Part 2 as .m4v,
  H.261, H.263, AV1 as .obu) have the same length, how far mpv has read,
  and an estimate from the rate mpv reads them at showed 57 to 90% of a
  30 s film (0:17 to 0:27). Their pictures are counted too, the way FFmpeg
  times them (`medialength::countRawVideo`), checked against FFmpeg 6.1
  and 8.0's own packet times (ffprobe) and mpv 0.37 and 0.41 on over 50 films
  made by FFmpeg's, Xvid's, libaom's, SVT-AV1's and rav1e's encoders and
  14 streams of headers made by hand; FFmpeg 9.1's code for them reads the
  same as 8.0's:
  - *MPEG-4 Part 2* states each picture's time (its VOL header's clock,
    GOV time codes, each VOP's seconds and ticks), and FFmpeg keeps those
    times: the length runs from the first picture's time to the end of the
    last one shown, gaps (a camera that drops pictures), B pictures and
    pictures that aren't coded (Xvid's) and all. The last picture lasts a
    frame at the fixed rate the VOL header states, or with none (FFmpeg's
    own encoder at 29.97), as long as the shortest gap between the last
    pictures' times (not the gap before it: a film cut after a P picture,
    before its B pictures, read two frames long). Two films joined
    start their times again: mpv shows the longer one's length, and so
    does the player.
  - *H.261* states no rate: FFmpeg plays its pictures at 30000/1001 a
    second (so a film made at 25 lasts 5/6 as long). A picture starts at
    any bit.
  - *H.263* at the rate its first picture headers state: H.263's own
    30000/1001, or an H.263+ custom clock (15 a second, say). FFmpeg times
    the first picture, and those that end in the same 1024 bytes it reads
    as the first one, at 25 a second, before its decoder reads a header:
    7 ms more each at 29.97 (a first picture bigger than 1 KB takes the
    next ones that end in its last 1024 bytes with it).
  - *AV1* a frame for each temporal unit (hidden frames and frames shown
    again ride in one), at the rate the sequence header's timing info
    states, or 25 a second where it states none (most encoders write
    none: a 29.97 film then plays at 25). An OBU cut off by the file's
    end ends it there.
  FFmpeg 6.1 times raw H.261's first pictures at 25 a second too, as
  H.263's (8.0 and 9.1 don't): there the film plays 7 ms longer for each
  picture in its first 1024 bytes, 0.02 s for a 30 s CIF film. The count
  takes 0.3 s a GB for AV1 (it reads only each OBU's header), 0.5 s for
  MPEG-4, 1.5 s for H.263 and 2.7 s for H.261, which look at every byte
  (a Debug build, from the disk cache); such films are rarely that big.
  Until it is in, the length is estimated from the rate mpv reads the
  file at (mpv's count of the bytes it holds ahead includes its own
  bookkeeping, so a film of very small
  pictures comes out short: 4 s for a 10 s, 35 KB one), it grows if
  playback or a seek passes it, a later measure doesn't make it shorter
  than the farthest place reached, and seeks aren't cut to it
  (`tst_player` `rawMpeg4VideoSkipsPastWhatIsRead`,
  `rawVideoShowsItsLength`, `mpeg4VideoIsTimed`, `h263VideoIsTimed`,
  `h261VideoIsTimed`, `av1ObusAreTimed`).
  Paused at an estimated end, Play plays on rather than starting the film
  over. With no size or rate to estimate by, the length shown is
  mpv's, still not one a seek is cut to. A count that can't be made (no
  clock in an MPEG-4 stream, MPEG-4's studio profile, a rate FFmpeg times
  nothing at) leaves the estimate.
  A recording still being written as it opened, in any of these and in
  raw MPEG-1/2: a seek past the counted length, or playback passing it,
  looks at the file's size, and if it has grown since the count, the
  length is an estimate again (playback makes it longer) until the file
  is counted again (`tst_player` `rawVideoGrowsWithItsFile`). A seek past
  the count goes no further than what is written
  (`MpvPlayer::rawWrittenSeconds()`; the count alone where the file
  hasn't grown, as a recording that has stopped): the count, and on from
  it the pictures that start in the bytes written since, each as long as
  the count's last ones (`medialength::countRawPictureStarts()`, by their
  start codes in H.263, H.261, MPEG-4 Part 2 and MPEG-1/2). Up to 2 MB of
  the newest bytes are read, from the disk cache where the recording has
  just put them, once for each size of the file: all that came since
  where it fits, else the newest at their rate, and no more than the
  bytes written since hold at the counted rate. A newer part that takes
  more bytes a second (a moving scene after a still one, a better
  quality) is shorter than its bytes say at that rate: on a 5-hour
  recording of 1 GB, 6 s more at twelve times the rate read 74 s, and
  quick Rights went 24 s past what was written, the picture standing
  still while the file was counted again; now they stop at 0.4 s short of
  it (`rawVideoSkipInACostlierPartStopsAtWhatIsWritten`). AV1 and FLIC,
  with no look, go by the bytes alone. Never short of where playback, or
  a skip that landed, has been: a newer part that takes fewer bytes a
  second (a still scene after a moving one) is longer than its bytes say,
  and Right there went back to the estimate
  (`rawVideoSkipInACheaperPartNeverGoesBack`). A skip cut to the count,
  where the file grows before mpv makes it, can land on the first picture
  written after it: the length then holds that place, an estimate again,
  and the file is counted again. Each skip counts
  from the last one's place, so before, when a seek into what came since
  went as far as asked and mpv waited there for the recording to get that
  far, a held Right or quick presses went 5 s further each time (1:17 into
  a 30 s recording with 13 s written, the picture standing still, and the
  bar kept that length); now they stop at the newest picture written
  (`rawVideoSkipsStopAtWhatIsWritten`). A count of the new size that falls
  short of where a seek landed, or of where playback has reached, doesn't
  make it shorter, and leaves the length an estimate, not a counted length
  that the place stands at, which the window would take for the end
  (`MainWindow::heldAtEnd()`: paused, the last file, within a quarter
  second of a length that counts as final); the file is counted again
  once it has grown. Paused at a recording's written edge with a counted
  length, or held there by a skip that landed on it, Play first looks at
  the file's size: grown, mpv reads on from there into what came since,
  and plays on (it had met the old end); not grown, it is the film's end,
  and Play starts it again (`tst_window`
  `pausedSkipPastARecordingsWrittenPartPlaysOn`,
  `pausedAtARecordingsWrittenEdgePlaysOn`,
  `heldRightPastARecordingsWrittenPartStopsThereAndPlaysOn`). Each count
  reads the whole file, and watched close to where it is being written
  playback passes each count soon after it, so the next count waits until
  4 times as long as the last one took has passed since it ended, 30 s at
  most (`rawVideoCountedAgainAtAPace`): at most a fifth of a core. The
  size is looked at on the window's thread (a stat, microseconds on a
  local disk) at each seek past the count, and as playback passes it.
  mpv's own reader, once it has seen the file grow, waits at each end it
  meets for more of it, 10 reads of 0.2 s ("File is apparently being
  appended to"): a seek to one of a grown file's last two pictures landed
  only then (8 to 18 s with mpv 0.37, nothing more written), one to the
  third from its end at once, so in a recording that had stopped a skip
  to its end showed the last picture late, and playback ended late. Such
  a recording (raw video named so, written to within 30 s as it opens) is
  now read through the app's own stream (`GrowingMatroska.h`,
  `rawStreamUrl()`), which waits at its end only while the file still
  grows (written to within the last 3 s), and wakes at a seek of the
  player's; once it has stopped, its end is the end at once: Right to it
  lands in about 50 ms (`tst_player`
  `rawVideoSkipToAStoppedRecordingsEndLandsAtOnce`). In a recording that
  goes on, the next pictures written end that wait, as before.
  Sound and films that FFmpeg states no length for and reads with no
  index show the same, how far mpv has read (24 s samples showed 0.6 to
  1.5 s as they opened and about 4.4 s three seconds in, and Right then
  went about 1.4 s). They aren't counted: their length is estimated from
  the rate mpv reads them at, as above (about 17.5 s of 24 s, then
  growing as playback passes it), and seeks aren't cut to it
  (`medialength::lengthIsHowFarRead`): AAC in LATM/LOAS, Sony's MSF and
  Eurocom's MUSX, MTV, LVF, TechnoTrend's PVA. Raw aptX and aptX HD, SBC
  and mSBC (Bluetooth captures: .aptx, .aptxhd, .sbc, .msbc) were among
  them too, and the estimate fell short: 30 s of aptX showed 0:19 (aptX
  HD 0:22), of SBC 0:05 and of mSBC 0:02, growing only as playback passed
  it (mpv 0.37 with FFmpeg 6.1, 18 December 2026). They are timed as
  FFmpeg times them now (`medialength::countBluetoothSound`): aptX by its
  size alone (no header, no sync: 4-byte blocks, 6 in aptX HD, of 4
  samples at 48 kHz, the reader's own rate), SBC by its frames, each as
  long as its header says, up to the first byte where FFmpeg's parser
  finds no frame (it plays nothing after that), in milliseconds for an
  hour; a capture still being written is counted again as it grows
  (`tst_player` `bluetoothSoundIsTimed`, `bluetoothSoundShowsItsLength`,
  `rawVideoGrowsWithItsFile`). Raw Dolby TrueHD and MLP (.thd, .truehd, .true-hd, .mlp) were
  among them, and a 30 s song showed 0:03 of 0:03 at 3.9 s in, the bar
  only as long as what had played: their access units are counted now, as
  FFmpeg's parser reads and times them (`medialength::countTrueHd`: 40
  samples each at the stream's base rate, those it drops left out), in
  about 0.9 s for 2 hours (5 GB) from the disk cache, a disk's reading
  time otherwise, estimated from the bitrate meanwhile (`tst_player`
  `trueHdIsTimed`, `trueHdShowsItsLength`,
  `rawTrueHdSkipsPastWhatIsRead`). TiVo's recordings (.ty, .ty+) can't be
  seeked in by FFmpeg at all (its reader has no seek and keeps no index):
  mpv reached only what it had read ahead, so Right just after one opened
  landed at its start, Right near its end ended it with 0:00 shown, and a
  seek after its end went to 7.5 s of 22.5. They are read straight through
  and held whole, as the unindexed films below, with a 1 MiB stream buffer
  so that FFmpeg's look at their first chunks can go back to the start;
  their length is read from their first and last chunks' picture times
  (`medialength::countTiVo`; `tst_player` `tiVoSkipsLand`). A TiVo stamps
  them with the broadcast's own clock, 33 bits of 90 kHz that roll over to
  0 every 26.5 hours of it, at any moment of a recording (about one
  hour-long recording in 25), and FFmpeg's reader hands those times on as
  they are: in one that rolled over 10 s in, mpv took the fall from
  95443.7 s to 0 for a new start, and Right just after it opened landed at
  0.04 s, Right 6 s in at 1.5 s ("Cannot seek in this stream"). Such a
  recording is read through a stream of the app's own ("vpty://") that
  moves every time FFmpeg reads in it on by one amount, so that its
  earliest is 10 s and its clock runs on to its end, and skips land
  (`TiVoClock.h`; `tst_player` `tiVoSkipsLand`,
  `aTiVoClockThatRollsOverIsMovedOn`,
  `aTiVoSoundHeaderSplitOverTwoChunksIsMovedWhole`). One whose clock
  doesn't come within 5 s of rolling over is read as it is.
  AMV films (cheap MP4 players') showed the
  same; their frames are counted, as an AVI's are. Adobe's Filmstrip
  (.flm) showed it too, and a skip past what was read ended it: FFmpeg's
  reader loses each picture's time and numbers them from 0 again after a
  seek, so a skip to 6 s ran on to 12 s, past the end. It is read by
  mpv's own reader of raw pictures instead, with the layout its footer
  states (`localstreams::filmstripOf`): its length is whole from the
  start, and skips land (`tst_player` `filmstripSkipsLand`).
  Which of these a file is, the player learns from mpv's answer on its
  format, which comes a moment after mpv has said its length (up to half a
  second on a busy computer). A skip past that length made in between waits
  for the answer, and then goes as any skip does: cut to the length only
  where it is one to cut to. Before, a skip to 1 s in raw TrueHD in that
  moment was cut to the 0.1 s mpv had read (once on CI; `tst_player`
  `aSkipAsAFileOpensWaitsForItsFormat`). In a file named as Ogg an exact
  skip within the length waits too, the way back after Undo included (it
  is made as the window hears of the file, after the answers are asked
  for), since the answer says whether it is FLAC or Speex in Ogg (above).
  So does every skip by a key (`MpvPlayer::seekRelative`): in a film no seek
  works in (below), one sent before the answer ended it. Other seeks within
  the length (the seek bar's, the way back after Undo) go at once.
  Raw H.266 shows no length at all (FFmpeg 8.0), so no seek was cut.
  Raw H.264, HEVC and Dirac can't be seeked in (below).
- **FLIC animations** (Autodesk's .fli and .flc, from DOS games, Animator
  and 3D Studio, and .flic, Media Player Classic's name for either) are
  counted the same way. FFmpeg's FLIC reader states no
  length and keeps the place of its first picture alone (every later one
  is drawn over the one before), so mpv's length was how far it had read:
  a 30 s film showed 1.04 s as it opened (mpv 0.41 with FFmpeg 8.0.1, and
  the Windows build's libmpv under Wine), and Right at 3 s landed at
  4.3 s (mpv 0.41). Its frames are counted as FFmpeg's reader
  reads them, each lasting the speed its header states (1/70 s units in a
  .fli, ms in a .flc and .flx; X-COM's and Magic Carpet's films as FFmpeg
  times them), in milliseconds: it reads only each chunk's header. The
  header's own count of frames isn't used: it leaves out the "ring" frame
  Animator adds at the end, back to the first picture, which FFmpeg plays
  as one more. Every skip then lands: mpv goes back to the first picture
  and decodes on to the place (`tst_player` `flicIsTimed`,
  `flicShowsItsLength`).

Each of these counts reads about the whole file, which on a slow drive (a
network share, an old USB stick) takes as long as the drive takes to read
it: at 10 MB/s, 14 s for a 2-hour MP3, 37 s for a 390 MB AVI, 10 s for a
96 MB RealAudio file. The app's exit waits for a count still running, so
each one stops when the player closes or the next file starts: it asks at
every frame, chunk, packet, picture or MPEG video start code, every 64 KB across damage in an
MP3 and every 2 MB across a stretch with no picture in Motion JPEG. On
such a drive the app then quits within half a second during any of them
(it waited 6-34 s for these three before). `tst_player`'s
`lengthScanStopsWithThePlayer` and `motionJpegCountStopsWithThePlayer`
slow each count down with a pause at each step to show it.

## A seek that can't be made

A live stream, or a file read from a pipe, can be seeked only within what
mpv has already read. Farther, mpv drops the seek ("Cannot seek in this
stream" in its log) and never says it is done. The player ends such a seek
itself, so the clock and the bar go back to where the picture is and play on:
at once when mpv's log says so, and otherwise a second after mpv took the
seek, once mpv is no longer seeking (`MpvPlayer::checkSeekIgnored`; a long
exact seek keeps mpv "seeking" the whole time, so it isn't cut short).

## Past the end

The list's last file stops on its last frame (`MpvPlayer::setHoldAtEnd`),
and mpv pauses there. A seek while paused stops on the last frame without
mpv calling it the end, so a seek to the end of a file mpv holds there would
undo the end: the list would no longer count as finished (a file added then
waits instead of playing, and Previous restarts the file instead of going
back one). So a seek to the end is not made while mpv holds the file there
and no other seek runs (`MpvPlayer::startSeek`). Forward at the held end
came to this every time. So did one Shift+Right on a busy machine: a press
during a seek goes to a keyframe first, the last one, from which mpv plays on
to the end, and the exact seek that follows went only once the window read
that landing; if mpv was at the end by then, the file was no longer held
(CI failed `tst_window seekingPastTheEndHolds` so, with that test first in
its share). mpv's own `eof-reached` is read at once for this: its report of
reaching the end comes after the landing. A seek that is still running
leaves the end, so a seek to the end asked for meanwhile is made: back, then
at once forward past the end, ends on the last frame, paused.

## Files no seek works in

Some formats have no index and no timestamps to find a place by, and
FFmpeg can't seek in them at all, though mpv calls every local file
seekable: raw H.264 and HEVC streams (.h264, .264, .hevc), raw Dirac
(.drc, which plays frame by frame at the rate its header states, the times
FFmpeg stamps on it ignored: `localstreams::isRawDirac`; a seek past its
start ended playback on mpv 0.37 and on the Windows build's libmpv),
MJPEG under another name than .mjpeg/.mjpg (FFmpeg's guess, "jpeg_pipe";
see above for those two), Flash .swf and id's .roq game videos, Vivo
films (.viv, .vivo: VivoActive's web films of 1996-1998, which the app reads
through its stream that can't seek, `localstreams::isVivo`; see below), raw
VVC / H.266 (.266, .h266, .vvc: seeks were ignored) and Shorten (.shn: its
packets carry no times, so mpv can't seek even among what it holds; mpv 0.41
and FFmpeg 8.0.1, December 2026), and RealAudio 1.0 (.ra
files that start ".ra" 0xfd: 14.4 sound with no packets, an older format
than the RealMedia FFmpeg writes, with nothing to put right; and RealMedia
with 14.4 sound alone that isn't read through the stream above). A seek there, even back to the start, ends playback: the
picture froze, paused, and Play after the end did nothing. Measured with
mpv 0.37 and FFmpeg 6.1 on 30-second files; a list, not a test seek, since
a failed seek can't be undone (`medialength::seekingFor`).

In these files the player makes no seek (`MpvPlayer::canSeek`). The arrow
keys leave the file playing and say "This file can't be skipped through" in
the bar; the seek bar shows how far the file has played, in grey and with no
handle, takes no click or drag, and says the same when hovered; an unknown
length shows as "–:––", not 0:00; and Play after the end, or Previous,
opens the file again. RealAudio 1.0's clock stands still while it plays
(mpv reports about -0.3 s throughout), so its time played is "–:––" too,
and so is a length its header states. RealMedia with RealVideo, or with
AC-3 sound alone, seeks, also with a stated hour, and FFmpeg's RealMedia with
14.4 sound, alone too, is read with its times put right and seeks (above).

The same old format holds other sound too: a bare .ra of RealAudio 2 to 5
(header version 4 or 5) with 28.8, Cook, Sipro or ATRAC3 sound. Its sound
gets times, so its clock runs and the length its header's bitrate gives
shows, but FFmpeg can't seek in it either, and the app reads every file of
the old format through a stream of its own that can't seek (`RealAudio1.h`):
mpv answers any seek "Cannot seek in this stream". So a file read through
that stream can't be seeked in, whatever its format says
(`MpvPlayer::updateSeeking`): no seek bar to click, and Play after the end
opens it again (`noise_ra288_v4.ra`, tst_player and tst_window).

A Vivo film's sound (G.723.1) has no times either, so mpv's clock follows
its pictures, and they are shown by their own times, not held to the sound
(mpv's video-sync=desync, `localstreams::Route::picturesOwnClock`): held to
a sound clock mpv couldn't read, they ran at 0.7 of their speed until the
sound ended, and an 8 s film took 10 s (mpv 0.37 and 0.41).

A Vivo film played as sound alone (its picture turned off) has no clock at
all: mpv's follows the pictures, and without them it stood at 0:00 to the
end. So its time played is "–:––" then (`MpvPlayer::updateSeeking`), and
runs again once the picture is back on.

## Files read straight through, and seeked among what is held

Some films have no index, and FFmpeg's own seek in them ends playback or
lands far off: MythTV's NuppelVideo (.nuv), Nintendo's THP (.thp) and
Nullsoft video (.nsv). On mpv 0.37 the first skip in a .nuv ended it, and
a .nsv's skip to 3.5 s landed at 6.4 s and the next one back at 11.7 s.
Read from the start through the app's stream that can't seek, held whole
as it plays (`localstreams::isUnindexedFilm`, chosen by the file's first
bytes), mpv seeks among what it holds, and every skip lands where asked;
one past what is held reads on to it (`nullsoft_6s.nsv`, tst_player
nullsoftFilmSkipsLand).

Dahua security camera exports (.dav) are timed by the camera's date, a
second at a time, and FFmpeg's seek ahead of what it has read took the
first packet it found for 65.5 s later: a 5 s skip jumped to 1:16 of a
0:24 file for a moment, the length ran on to 1:17, and a click on the
bar's middle then ended it. Read straight through, as the films above,
their length was unknown until read, and mpv's hold cut a long export
off: a 36-minute export of 3.3 GB showed 15:49 and took 1.2 GB. So an
export of up to 128 MiB (85 s at 12 Mbit/s, 4 to 9 minutes at a camera's
usual 2 to 4) is read whole into mpv's cache as the file it is
(`localstreams::isDahuaExport`): its length shows at once, and every
skip lands. A bigger one plays as before, with its length at once and
little memory, but a skip of less than a minute ahead may still land far
off for a moment; reading it ahead into mpv's usual 150 MB hold fixed
those, took up to 250 MB more, and moved the same fault to skips just past what
was held (tst_player dahuaExportSkipsLand,
dahuaExportBeyondWhatIsReadWholeStaysAsItIs).

Musepack SV8 (.mpc, .mpp, .mp+) is timed by FFmpeg in packets of 1.67 s
(at 44.1 kHz), and its reader takes the second place in the file's seek
table, which is the third packet, for the second (FFmpeg 8.0, 9.1 and
master). A seek to anywhere from 0.84 s to 5.85 s, as Left back near the
start makes, landed 1.67 s late, the clock showing the place asked for and
running 1.67 s behind the sound to the end, in songs of any length; in a
3 s song any skip ended it. And its stated length is whole packets, up to
1.67 s short. The file is read whole into mpv's cache as it is, and held
(`localstreams::isMusepackFileName`): every skip lands among what mpv
holds, where asked. Its length is the header's samples
(`medialength::musepackSv8Length`; tst_player
musepackSkipLandsWhereTheClockSays, `steps_12s.mpc`).

FLAC is a row of frames, each with the same number of samples, and FFmpeg
finds a place in one by going there and reading on to the next frame's
start. Its parser gives up after 104 KB without one (FFmpeg 6.1 to 8.0), so
in a song with bigger frames a click on the bar ended it, or it didn't open
at all. Those are surround songs at 96 or 192 kHz made with FFmpeg, whose
frames last about 0.09 s at any rate; the `flac` program's hold 4096 samples,
98 KB at the very most. Such a file, told by the largest frame its header
states, is read straight through and held, as the films above
(`localstreams::isFlacOfBigFrames`; tst_player `flacOfBigFramesSkipsLand`):

| Channels, rate (24 bit) | Largest frame | Before | Now |
|---|---|---|---|
| 8, 96 kHz | 135 KB | a click ended it | every click lands |
| 6, 192 kHz | 194 and 210 KB | "Can't play" (one of 184 KB played until a click) | plays, every click lands |
| 6, 192 kHz | 231 KB and more | "Can't play" | the same: the parser gives up on the first frame |
| 8, 192 kHz | 269 and 354 KB | "Can't play" | the same |

It costs memory: as much as the song is big, up to 640 MB. A 10-minute song
of 944 MB took about 0.9 GB in all, and clicks at 92, 10 and 95 % of it, past
what is held and back, landed within 3 s from a local disk
(`MpvPlayer::startReach()`). Every other FLAC opens as before, once the first
18 bytes have been read. Giving FFmpeg a seek table made here instead would
hold nothing, but it needs every frame it names found first, and a song with
frames over 160 KB still didn't open with one. The songs with the biggest
frames need a change in FFmpeg.

Such a song may still be being copied or downloaded as it plays. Read so, it
ended where the file did as mpv got there, though the rest came later. One
written to in the last 30 s is read through the growing-file stream instead
(`vpgrowline://`, `growingmkv::linearStreamUrl()`), which waits at the end
until the song is all there, or the file has not grown for 30 s: a longer
pause of the copy ends the song where the copy stood. Playback that catches up
with it meanwhile says that it waits. (With 3 s, as other growing files have,
a copy that paused for longer, or a click during the pause, made playback jump
ahead, start over or end: the player then drops what mpv holds and reads on,
and this stream can't go back for it. So no song read straight through is read
on, `m_readStraight`.)

## Amiga sound

FFmpeg's IFF reader hands an Amiga sample (.8svx, .svx, .iff, .16sv) over
as one piece of sound, so mpv's clock stood near 0:00 while all of it
played, and a skip past the middle ended it. The app reads such a file as
an AIFF of the same sound, made as it is read (`AmigaSound.h`, the "vpiff"
stream): FFmpeg's AIFF reader hands it over in small pieces with their own
times, so the clock runs and skips land (tst_player
amigaSoundClockRunsAndSkipsLand). Plain samples come out the same as
FFmpeg's own decode, bit for bit; a sample packed with Fibonacci deltas is
unpacked as the format's specification says, high nibble first (FFmpeg
takes the low one first, which adds noise: 29 dB against 34 dB on a clean
tone). The format check fails an audio clip whose decoder hands over more
than 0.6 s at once (`play_clips.py`, PIECE_MAX).

## Sound stored as changes from one sample to the next

Some game and phone sound stores each sample as a change from the one
before, carried from packet to packet, with nothing in the file to start
afresh from: High Voltage's ALP (.tun, .pcm), Capcom's MCA, Yamaha's SMAF
(.mmf), Dreamcast streams (.str), Westwood's .aud, Olympus dictation
in LP mode (.dss, G.723.1) and Xilam's DERF (.adp). FFmpeg's decoder starts those running
values from zero after a seek, so the sound after a skip was wrong to the
end of the file, though the skip landed where it should: 21 to 24 dB too quiet
(.tun), shifted off centre by 0.02 to 0.32 of full scale (.str, .mca,
.mmf, the last also 5 to 9 dB too loud), 3 dB too loud and then, a few
seconds on, a loud full-scale noise (.dss). So a seek in these formats decodes the
sound again from the file's start (`medialength::soundFromStart()`,
`Seeking::fromStart`): every seek in them is exact, and mpv's reader goes
back to 0 s exactly (mpv's `hr-seek-demuxer-offset` as long as the
target), the one place ALP's reader can go back to; the decoder decodes
from there up to the target. mpv keeps that offset as a float, so the
target is made one and sent in full: an offset 0.02 ms short of the target
had ALP's reader asked for 0.000023 s, which it refused, and the sound
after a skip near the end of an hour's .tun was a full-scale offset
(`MpvPlayer::sendSeek()`).

Westwood's .aud was wrong even with no skip: its FFmpeg reader can't seek,
and its search for a place fails having read on, so mpv's seek to the
start as it turns the sound on (mpv newer than 0.37) lost its first two
chunks, and the sound played 25 dB too quiet, still 4 dB at 20 s. It is
read straight through and held, as the films above
(`localstreams::isWestwoodAud`), and plays from its first sample.

What a skip costs, near the end of a long file (the app, mpv 0.41 with
FFmpeg 8.0.1, 4 cores, 18 December 2026; a skip near the start costs
nothing more):

| File | A skip to 10 s before its end |
|---|---|
| .mmf, 1 hour | 0.35 s |
| .aud, 1 hour | 0.38 s |
| .tun, 1 hour | 0.55 s |
| .dss (LP), 1 hour | 1.3 s |
| .str, 10 minutes | 0.31 s (about 2 s an hour) |
| .mca, 10 minutes | 0.71 s (about 4 s an hour) |

Each file of the other offered types came back right after a seek, or
right within half a second as speech decoders settle (Speex, AMR, GSM).
Not G.729 (.g729, .act): its sound after a seek is as loud, within 0.4 dB
from 2 s on, its wave a little off, as in any player, and it decodes
slowly enough that a skip near the end of an hour's call would take many
seconds. The format check skips in every clip of steady sound and holds
the sound after the skip to the file's own at that place, played straight
through (`tests/formats/skip_sound.py`); without the decoding from the
start, it fails the eight offered types above.

A key held down, or quick presses, in such a file: while mpv decodes for
one skip, the next waits for it to land, the newest only, and the window
asks nothing of mpv meanwhile (`MpvPlayer::seekTo()`, `endSeek()`). mpv
answers nothing else as it decodes a file it holds from its start, and
each repeat used to start a new decode from the start: in an hour of LP
dictation or .aud the window stood still for up to 8 s on Linux and 9 s
under Wine, and skips landed seconds after the key was let go. Now the
window answers within 15 ms, and the last skip lands 0.5 to 1.6 s after
the key (2 s of Left from 58 minutes, Ubuntu 26.04, 4 cores; tst_player
aKeyHeldInLongDictationKeepsTheWindowAnswering). In LP dictation longer
than mpv holds (about an hour and a half, `kDictationHoldBytes`), a seek
goes once mpv holds all it may from the file's start, and mpv reads on as
it decodes; a skip there costs a decode from the start, about 2 s an hour.

## What stays slow

An exact seek must decode every frame from the keyframe before the target.
In a 4K 10-bit HEVC file with 20 s between keyframes, decoded in software
on a 4-core machine, that is 2-4 s per press, and up to 6 s for the exact
landing after a held key or a drag (the target can be nearly 20 s past the
keyframe); the bar and time move at once, the picture follows when it is
decoded. With hardware decoding (the default
on Windows and macOS) it is several times faster, and ordinary files (a
keyframe every 1-10 s) take a few hundred milliseconds or less. Showing a
keyframe's picture first would jump the picture back or forward by up to
the keyframe gap and then again, which is worse than waiting.

## Measuring

`tst_seek` drives the real window and times each input to the first new
picture on screen (mpv's playback-restart, and the frame the video widget
drew for it; see "A busy machine" below):

```sh
VP_SEEK_FILES=/path/a.mkv,/path/b.ts VP_SEEK_REPORT=seek.jsonl \
QTEST_FUNCTION_TIMEOUT=3600000 xvfb-run -a -s "-screen 0 1600x1000x24" \
  ./build/bin/tst_seek measure
```

Scenarios, per file: five single presses of Right, of Left and of
Shift+Right; Right held for 3 s (a press every 33 ms after 500 ms, as a
keyboard repeats); five clicks on the bar; a 2 s drag over half the bar.
It prints one line each: time to the first picture (median and worst),
pictures shown while a key was held or the handle dragged (and how many of
them were new: a burst of keyframe seeks can show one keyframe many times;
with `VP_SEEK_PIXELS=1` "new" is judged by what was on screen), the longest
wait between them, the time from letting go to the last picture, and how
far from the asked-for place it landed. The time to the last picture
counts until the exact seek that ends a burst is done, which on a slow file
can be seconds after the last keyframe picture. The harness reads where a
seek landed when mpv says it is done, never with a call that waits on mpv:
such a call waits for the next seek to finish, and held the window, and the
input being measured, for 0.2 s at a time. `VP_SEEK_MPV="name=value ..."` sets
mpv options for a run; `VP_SEEK_ONLY=drag` runs only the scenarios with
that in their name; `VP_SEEK_TRACE=1` prints every picture.

`QT_LOGGING_RULES="vp.seek.debug=true"` (the app, or any test) logs every
seek the player handles: asked for (exact or keyframe, and from where),
sent to mpv, taken, done, and where the picture landed; keyframe seeks not
made because the picture is already past them; and seeks that waited too
long for a picture. Its `[12345]` is the clock that `VP_SEEK_TRACE` prints
too (milliseconds), so the two read together. That log is how a check that
failed on a busy machine is told apart from a seek that was lost: see
"A busy machine" below.

The files we measure with are made with FFmpeg (they are too big for the
repository):

```sh
# a normal 1080p H.264 film-like file, 10 min
ffmpeg -f lavfi -i "testsrc2=s=1920x1080:r=25,noise=alls=8:allf=t" -t 600 \
  -c:v libx264 -preset veryfast -crf 23 -pix_fmt yuv420p base_1080p_h264.mp4
# 4K 10-bit HEVC, 20 s between keyframes, 3 min
ffmpeg -f lavfi -i "testsrc2=s=3840x2160:r=24,noise=alls=6:allf=t,format=yuv420p10le" -t 180 \
  -c:v libx265 -preset ultrafast -crf 26 \
  -x265-params "keyint=480:min-keyint=480:scenecut=0" -tag:v hvc1 hevc_4k_10bit_longgop.mp4
# 2 hours, small
ffmpeg -f lavfi -i "testsrc2=s=320x180:r=25" -f lavfi -i "sine=f=440:r=44100" -t 7200 \
  -c:v libx264 -preset ultrafast -crf 28 -c:a aac -b:a 64k long_2h_180p.mp4
# AVI with no index at all (written to a pipe)
ffmpeg -f lavfi -i "testsrc2=s=640x360:r=25" -f lavfi -i "sine=f=440:r=44100" -t 1800 \
  -c:v mpeg4 -q:v 5 -g 250 -c:a libmp3lame -b:a 128k -f avi pipe:1 > noindex_360p_mpeg4.avi
# MPEG-TS, 720p, 10 s between keyframes, 30 min
ffmpeg -f lavfi -i "testsrc2=s=1280x720:r=25,noise=alls=6:allf=t" -f lavfi -i "sine=f=440:r=48000" \
  -t 1800 -c:v libx264 -preset ultrafast -crf 26 -g 250 -c:a aac -b:a 128k ts_720p_h264.ts
# VBR MP3 without a Xing header, 60 min: a rising tone (its pitch tells the
# true time: 100 + 3t Hz), quiet first half, noisy second half
ffmpeg -f lavfi -i "aevalsrc='0.3*sin(2*PI*(100*t+1.5*t*t))+if(gte(t,1800),0.25*(2*random(0)-1),0)':s=44100:d=3600" \
  -c:a libmp3lame -q:a 2 -write_xing 0 vbr_noxing_60min.mp3
```

The MP3's true position after a seek is checked by ear, in effect: decode
half a second there (`mpv --start=T --length=0.6 --af=format=s16 --ao=pcm`)
and read the tone's pitch; it matched every asked-for time to 0.3 s.

## In CI

`tst_seek` without `VP_SEEK_FILES` runs on `tests/data/seek_longgop.mp4`
(640x360, a keyframe every 20 s, 540 KB), a small stand-in for big files, in
about 20 s. It checks what can't depend on the machine's speed: a held key
shows at least three new pictures and then lands exactly, a click seeks once, the bar
shows the target at once and never jumps back, a drag shows pictures and
lands on the handle; and, with loose limits, that a single exact press takes
less than 4 s; and that a held key's repeats ask for keyframe seeks, not
exact ones. It also checks a held key's pacing from the player's own seek
log, which no busy machine changes: each seek that can go is sent in the
very call that handles the key, or the picture it waited for, before the
player handles anything else (`SeekPacing` in `tst_seek.cpp`). One such
wait is made to happen on any machine: the picture of the fourth press's
seek is held back until the fifth press has come. A count of pictures
can't do this: a player that sent each waiting seek 300 ms after the
picture passed it in 9 runs of 24 on a busy machine, and in every run on a
quiet one, where no seek waits; the pacing check failed it in every run.
`tst_player` checks that exact seeks land in an MPEG-TS
(`seek_gop10s.ts`), and on the last picture at a TS file's end
(`tv_mpeg2_8s.ts`, `screen_recording_gop10s.ts`), the MP3 frame count (`vbr_noxing.mp3`), the
target-while-seeking position, and the AVI frame count (`noindex.avi`).
In a few milliseconds it checks that a skip to 1 s in a 6 s IMA ADPCM WAV
with FFmpeg's header (written by the test, a different tone each second)
plays the last 5 s with each second's tone in place (the sound goes to a
file, mpv's `ao=pcm`; before the fix 2.1 s were heard), and which WAV
headers get put right; the same for a skip to 5 s in an 8 s RealVideo
file with 14.4 sound written by FFmpeg (`rv10_ra144_piped.rm`: the last
3 s, each second's tone in place; before the fix none was heard; it also
checks that such a file is read to its end ahead, and the next file
isn't), and which RealMedia files get their sound's times put right;
for 14.4 sound alone (`tone_steps_ra144_piped.rm`), that skips paused
(one, back, and three in a row) end where asked, each second's tone in
place after them, that its length is its frames' and not the stated hour,
and that RealAudio 1.0 (`tone_ra144_v1.ra`) still can't seek (Windows'
newer libmpv plays no RealAudio 1.0 at all: its first seek, to the start,
fails and the file ends with nothing played; that part is skipped there);
and that neither check holds the window (a FIFO named `.wav` or `.rm`).
`tst_window` checks that the arrow key skips 5 s in that file, landing
there, and its sound plays on from there, and that the arrow keys skip 5 s
there and back in the file of 14.4 sound alone, which shows its length. It
also checks, in about 6 s, what holds on any machine and fails if its part
of the player is taken out: pacing (three keyframe seeks at once show the
first one's picture, then the last one's) and the skipped backward keyframe
seek; that during playback the bar is never sent the old place while a seek
runs; that a seek sent as a file opens isn't ended by the file's first
picture (made sure with `tests/HoldMpv.h`, not left to timing); that exact
seeks a few milliseconds apart aren't taken for late ones; and that a seek
in a stream that can't be seeked there ends, with mpv's log on and off (not
sooner than a second without it), after which relative seeks count from the
picture again. In about 4 s it checks that five 5 s presses paused on a song
(a 40 s WAV it writes) go 25 s and five back return, also on a 2 s FLAC
with a cover, with the bar on the target, and that after playing a press
counts from where playback is. In about 9 s more it checks the rest of
that hold, each part made to happen, not left to timing: on a still picture
with no length seven presses leave the time at 0; played again after
paused jumps, three times, no time the bar or `position()` is given goes
back; the moment playback starts again the time is the target and a jump
then counts from it; mpv's time coming in up to 1 s below the target
(mpv moved there behind the player's back) never sends the bar back, and
mpv moved further away is followed at once; a jump on a
playing song isn't held (the bar moves on); and a new file, opened while
paused after a jump or the moment playback starts again, has its own time
and its first jump counts from there; and a keyframe seek that isn't made
ends the hold, after which finishing it lands exactly. In about 2 s more it checks that a slow exact seek isn't cut
short: a filter (`vf=lavfi=[realtime=speed=10]`, with
`hr-seek-framedrop=no`) lets mpv decode at most ten times as fast as the file
plays, so a seek 195 frames past its keyframe takes about 2 s on any machine,
twice the player's wait for a seek mpv dropped. `tst_seek`'s
`tapDuringASlowSeekShowsAPicture` uses the same filter to make one press's
exact seek take about 1.6 s, presses Right again 0.3 s into it, and checks
that a keyframe picture shows before the exact one, and that the two
presses land exactly 10 s on (about 3 s; on the player before, the second
press was exact and the only picture was its own).

`tst_seek measure` also has "Right paused (5 s)", "Left paused (5 s)" and
"Right held 3 s, paused" (the same presses with the film paused: only the
seek's own picture shows, so its time and place are the seek's alone),
"Left held 3 s", "Right tapped 3/s" (six
presses 330 ms apart: slower than a key repeats, faster than an exact seek
on a big file), a "bar off" column (once a seek has settled, how far the
bar's time is from mpv's), and measures files with no picture by mpv's
playback-restart.

The small file decodes fast, so the held-key and drag checks there pass on
the old player too; the difference they guard shows only on big files
(measured above). What the small file does catch: a click that seeks twice,
a bar that lags its seek, and a burst that doesn't land exactly.

### A busy machine

Beside full CPU load on the two cores it ran on, `heldKeyShowsPicturesThenLandsExactly`
and `timeShowsTheTargetAtOnce` failed in most runs: a held key "landed" 10.8
or 15.8 s short, or the time check waited 20 s for a picture. The seek log
showed the player right every time: the last seek landed exactly on its
target and mpv drew it. The harness missed that picture. mpv sends
playback-restart only once the window has drawn the seek's picture (it
waits up to 0.2 s for that), so that frame came first; the harness counted
the next one, and while paused there was a next one only if something else
made the window draw again (on an idle machine something usually did,
30-100 ms later; on a busy one often nothing did). Then the time check
never saw its picture, and the held key's landing was read from the
keyframe picture before it.

The harness never asks for a repaint: one would draw mpv's newest frame
itself and hide a video widget that stops drawing them (paused, the old
picture would stay on screen while the checks passed). It counts only
frames the widget drew for mpv. `MpvVideoWidget` counts mpv's requests to
draw (its update callback) and how many of them its last render answered;
a frame swap counts if that paint answered new requests, so a repaint of
the window for the seek bar or the time doesn't. At playback-restart the
seek's picture is the last such frame since the restart before, if every
request is answered by then; otherwise it is the next one the widget
draws. A widget that ignores mpv's requests while paused, or repaints
without drawing mpv's frame, fails both checks.

A held key still "landed" 15-20 s short now and then on a busy machine
(100 s for 120 s, 80 s for 95.7 s: the keyframe picture before the
target), and the seek log again showed the player right: the burst's
exact seek was sent and run by mpv every time, but the test had stopped
waiting before it landed. It waited a fixed 300 ms after the key was let
go for the window's 250 ms timer to send that seek, then for no seek to
run, then for 800 ms without a new picture. On a busy machine the timer
fired after the 300 ms, when the last keyframe seek was already done, and
the exact seek, from the keyframe 20 s back, took longer than 800 ms. The
test now waits until the player has asked for that exact seek
(`isKeyframeSeek()` false) and it is done.
