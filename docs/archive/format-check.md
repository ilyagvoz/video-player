# Format playback test

> **Archived.** This is the text of December 2026, with every group of types and its
> measurements. The current document is [tests/formats/README.md](../../tests/formats/README.md).

Proves the player plays the files people actually have, and that the picture
really appears in its window. CI runs it on Linux for each push to `main` and each pull request that
changes the player, its start or its build (`.github/workflows/formats.yml`,
list in [docs/ci.md](../ci.md): one job, about 2-3 minutes). GitHub's macOS
and Windows machines are not used for this repository; on those systems the
same scripts run on the owner's own computers (see "Run it yourself").

1. **Make clips.** `generate_clips.py` uses FFmpeg on Ubuntu to make 219
   sample files, 1–3 seconds each (about 80 MB in all), plus on CI one of
   every other type the app offers (129 more, below), and copies 10
   ready-made ones from `samples/` (formats that FFmpeg plays but can't make:
   `samples/README.md`): video in many containers and codecs, audio-only
   files, and the rarer and damaged files that commonly trip players up (see
   "What is covered"). CI runs on Ubuntu 26.04, whose FFmpeg 8.0 and mpv 0.41
   decode what the app's own builds decode (the Mac's libmpv is built on
   FFmpeg 8.0, the Windows build's on a newer one); Ubuntu 24.04's FFmpeg 6.1
   can't decode H.266 / VVC, APV or IAMF. The same files then go to
   every system, so a difference between systems is the player's, not the
   samples'. CI makes them on the same machine that plays them. If FFmpeg can't make one of them, the run fails, unless that
   clip is named in `--allow-skip` (none is today). Each FFmpeg call has a
   time limit (`--call-limit`, 30 s; the slowest clip takes about 2 s on CI
   and at most 8.4 s on a heavily loaded machine): a stuck call is killed, named, and tried once more, and a
   clip still not made fails the run the same way. After 3 stuck calls
   (`--max-stuck`) it stops and fails, so a hung FFmpeg costs about
   105 s at most (3 × 30 s, plus 5 s each when something it started holds
   its output open), never the job's whole time.
   CI keeps the clips for its next runs (actions/cache). Next to the
   manifest, `inputs.json` lists every file of the repository that making
   them read, with its SHA-256: the script records what it really opened
   (Python's audit hooks), so the list is never kept by hand. It also holds
   the first line of `ffmpeg -version` of the FFmpeg that made them, and the
   clips' cache key names that line too (`generate_clips.py
   --ffmpeg-version`), so after a change of FFmpeg the clips are made anew
   once and kept under the new key. A run takes cached clips, whether found
   by their exact key or one whose files differ only where no clip reads
   (say, a new test file in `tests/data`), only once `generate_clips.py
   clips --check-inputs` finds every listed file the same and FFmpeg giving
   the same version line; else it makes them anew
   (`.github/workflows/formats.yml`).
2. **Play them in the real app.** `play_clips.py` starts the built
   `VideoPlayer` once per file, as a user would open a file, with
   `--exit-on-end` (the app quits at the end, exit code 1 if it couldn't
   play), `--mpv-option ao=null` (no sound card on CI) and `--test-hooks`
   (below). It also turns on the app's mpv IPC
   (`--mpv-option input-ipc-server=…`) to watch the app's own player.
   mpv answers nothing while its core is busy, as when it sets up a
   decoder (FFV1's Vulkan decoder, on a machine with no graphics card and
   Mesa's software Vulkan: 3 s on 2 cores, over 10 s with six lanes on 2
   cores), so the watch waits for each answer as long as the app runs; the
   clip's time limit bounds that wait. An answer slower than 5 s is named
   as a "slow to answer" warning. A connection lost while the app still
   runs fails the clip and says so (`play_clips_test.py`, in ctest, stands
   in for the app to prove each case).
3. **Check.** A file passes when all of these hold:
   - the app played it to the end by itself (exit code 0) and at least 75%
     of its length played. That bar is the same on every run: a run may
     ask for more, never for less, and only a file cut short plays to a
     lower share of its own (30%). The self-test fails if the default
     changes, a script or doc sets the bar itself (it looks for the
     option's name in every one, so this text leaves it out), the run plays
     a clip with another bar, or another clip gets a lower share. The run
     itself stops before any clip plays if it is given a lower bar, or no
     number (NaN), or if its clip list, as written, gives a clip a lower
     share than that (the self-test plants each). A script that plays a
     clip itself (`force_end_race.py`) can't pass a lower bar either. The
     bar is a share of each clip's length in the clip list, so a shorter
     length lowers it the same way: the run stops if the list gives a clip
     less length than `generate_clips.py` makes it, the self-test checks
     that each clip's length is no less than its FFmpeg commands make it,
     and a clip fails if the app's player says the file is more than
     0.25 s longer than the list does (real files: up to 0.12 s longer;
     the player can't tell the length of raw H.264, HEVC and Dirac streams
     and Musepack files, which the other two checks cover). A **video** file must be seen playing that far:
     the position is the last frame's, which mpv reports before the end
     (81–98% of every sample clip). The check reads it by request, and
     mpv also sends each new one of itself (it is observed), so a busy
     machine that holds the check up can't miss the last ones: the DVD
     clip, 15 pictures a second, is past 75% only for its last 0.15 s. An
     **audio-only** file passes that way too, or when mpv reported
     the end of the file after at least that much playing time (real time
     from the answer that first gave a position until mpv's first answer
     after it reported the end, or until the app quit if none came; a first
     answer slower than 0.1 s is stuck time, not playing, so it counts from
     0.1 s before that answer; and never before mpv's playback-restart
     event, its "playback has started": a song with its album cover inside
     shows position 0 with the picture, and its sound starts up to 0.23 s
     later on a busy machine, so a player that stopped at 0.4 s of a 1 s
     song with its cover passed 22 times in 54 with that time counted;
     the check reads the event late if a busy machine holds it up, while
     the sound plays on, so a hold counts as playing only as far as the
     position read after it shows; a file that fails only for that, and
     would pass were its sound's start as early as it can have been, is
     played again, up to 3 times; with no position seen at all, as when
     mpv plays a short song out whole as it opens, it counts from that
     event alone, read as late as it can have come, not from the app's
     start: with the app's start and mpv opening the file counted, about
     0.65 s here, a player that stopped at 0.4 s of a 1 s song passed on
     2 or 3 of 54 songs in every run).
     A later answer slower than 0.1 s is taken
     out of the playing time too, as far as the next position seen doesn't
     show that the file moved on across it: a player that answered once,
     stood still 1 s, then stopped at 0.4 s of a 1 s file, passed with 1.43 s
     of playing time, and one stuck 2.3 s that stopped at 0.05 s, with 2.36 s.
     Slow answers between the same two positions are added up, and the
     position's move across them is taken off once: a player frozen 1.5 s,
     then slow 0.4 s while it played, that stopped at 0.45 s, passed while
     the 0.4 s it played was taken off each of the two.
     A player can also stand still while it answers at once: then its
     position falls behind real time. Past 0.35 s (mpv's position trails
     what played by up to a block: 0.12 s at most on 2 busy cores, but on
     the samples whose blocks are long, TTA's 1.04 s frames, WavPack's
     0.5 s blocks and 8 kHz WAV's 0.512 s packets, up to a whole block,
     so those clips name their block in the manifest and get it plus
     0.1 s), the time it
     fell behind, from the first
     position seen to the last, is taken out instead, when that is more.
     A player that kept answering while its position stood still 1.5 s at
     0.2 s of a 1 s file, or 1 s at 0.05 s, then said the file ended,
     passed (playing time 1.72 s and 1.06 s): read until the end, its
     position was never charged.
     A wait with no position seen after it still counts as playing: that is
     mpv at the very end of a file, playing out its queue answering nothing,
     then saying the file is gone as the app quits (TTA, 0.99 s; WavPack,
     0.56 s; no real file stalled anywhere else). But only as far as the
     file had that much left: mpv's position never runs ahead of what
     played, so from the last position seen to the player's first answer
     after it reported the end (with none, to its last answer, or to the
     app's quit while a request waited) may take no longer than
     the clip's length less that position, plus 0.6 s. Longer, and the
     player stood still there, so the time doesn't show how much played,
     and the file must be seen playing 75% of its length: a player that
     stood still 1.5 s at 0.2 s of a 1 s file, then said the file was gone
     and quit, passed with 1.77 s of playing time. (On 2 busy cores with six
     lanes, no real audio file went on more than 0.13 s past what was
     left.) Nor longer than what mpv ever plays out that way, about a
     block of the file's sound, plus 0.6 s, however much was left: 0.5 s,
     or a clip's own block plus 0.2 s: on a 3 s clip, a player that showed
     0.6 s, then stood still answering nothing for 2 s and said the file
     ended, passed. (TTA went on 1.00 s after its last position, WavPack
     0.58 s, 8 kHz WAV 0.52 s, every other file 0.22 s at most.) A stall no
     longer than both, then a
     quit, still can't be told from mpv playing out the end, and passes:
     one of 0.9 s at 0.2 s of a 1 s file does. Its position alone
     can stop short: mpv reports the end while the last audio is still
     queued and plays it out, answering nothing, before it answers again
     (most of a 1 s WavPack clip, whose blocks are 0.5 s long). mpv's end
     report alone is not enough either: a player that stops early also
     reports it, and then its playing time is too short. That playing time
     ends at mpv's first answer after its end report: by then it has played
     out the last of the file (mpv 0.37 and 0.41 alike), and nothing plays
     after that. It doesn't run on to the app's quit, which comes later: the
     app first saves its settings, with two syncs to disk, and a disk busy
     with other writes (a Docker build, clip making and large file writes
     on the machine's other cores) held one sync up to 0.37 s. With each
     sync 0.3 s slow, a player that stopped at 0.4 s of a 1 s song passed on
     49 of 54 songs while the quit counted, and on none now. Only with no
     answer after the end report does it run to the quit. Video goes by its
     position alone: there the picture requests count too, and with the
     quit counted (0.2–0.45 s in all), a 1 s video stopped at 50–70% passed.
     The playing
     time doesn't count either once the app's player was stuck, answering
     nothing, for more than 2.5 s in all during that playing time: every
     wait for an answer beyond 0.1 s adds up, also a request still
     unanswered when the app quit, from the round of requests that first
     saw a position (or from the app's start, if none was seen) to the end
     of the playing time. Waits before it, as when a file is slow to open,
     add nothing to the playing time, so they don't count, and nor do those
     after it, as while the app is slow to quit. The
     time it was stuck counted as playing: a player stuck for 11 s, 4.9 s
     or twice 3 s that then stopped 0.05 s into a 1 s file passed. Such a
     file must be seen playing 75% of its length. (On 2 cores with two CPU
     hogs and six lanes, the most any audio file was stuck was 0.89 s, TTA;
     mpv's position can lag what it played by a whole block, 1 s on TTA,
     so it can't bound the time instead);
   - an audio-only file **holds the sound it is judged to have played**:
     no more of it can play than its player decoded. A song cut off short
     of the bar, as an interrupted download leaves it (its header still
     stating the whole length), plays to its cut, and a cut MP3's
     position then stands still there for up to 0.8 s before the app says
     the file ended. With that standstill forgiven up to 0.35 s, and the
     time after the last position counted, a 2 s MP3 cut to 64-72% passed
     in one run of four on 4 cores (1.28 s of sound, 1.66 s of playing
     time). So mpv says, of itself, how many samples it has
     decoded, each time the count changes (the third `astats` below,
     observed: mpv looks for a change at every step of playback, 0.37 and
     0.41 alike), and the last count before the end of the file is all
     the sound that went through. A file whose sound in all is short of
     its bar fails, its sound "ran out", whatever its playing time. It is
     judged only where the counts show all of the sound: mpv said 3 or
     more, each more than the one before, and the last is no less than
     the furthest position seen, less 0.05 s (the position never runs
     ahead of the sound decoded, so a count short of it is one that mpv
     stopped saying). Otherwise the playing time alone judges it, as
     before: 2 to 4 of the 241 audio-only samples in each run, all game
     sound in ADPCM (Westwood's AUD, Konami's SVAG, Square's SVS, GENH),
     whose position at the end runs ahead of the count mpv said last
     (AUD: 2.886 s against 2.814 s of sound). Of those judged, the
     nearest to its bar holds 24% more sound than the bar (that AUD, in
     the runs where it is judged: 2.81 s of 3). The four cut songs among
     the controls (below) must fail so. Measured in Ubuntu 26.04 Docker
     on 17 December 2026, 18 lanes, against the check before it: the
     songs 3 times on 4 cores and 3 times held to 2, and as often again
     with a CPU hog on each core (stress-ng at 60%), 12 plays of each:

     | Songs (a tone, 1 and 2 s) | Passed before | Pass now |
     |---|---|---|
     | MP3 and WAV cut to 64, 67, 70 and 72% (the WAV of its samples, the MP3 of its bytes; 16 files) | 3 plays of 192 (the 1 s MP3 cut to 72%) | none |
     | MP3 and WAV cut to 74% (4 files) | 33 plays of 48 | 10 of 48: the 1 s MP3, which holds 0.755-0.759 s of sound when it passes |
     | FLAC, M4A and Ogg cut to 64-74% (30 files) | none | none |
     | Whole, the five types (10 files) | all | all |
     | The samples and controls | all 480, the 9 controls fail | all 480, the 13 controls fail |

     The lanes took 88.6 and 93.1 s on 4 cores, against 87.3 and 87.5 s
     for the check before it, and 146.9 and 147.1 s held to 2, against
     141.6 and 141.4 s, runs alternated (four more clips, the controls);
   - an audio decoder ran (when the file has sound): read when the file
     plays, or, if that read came too late (a short file mpv has queued
     whole by then, on a busy machine), from what mpv itself said as the
     decoder started;
   - its sound **can be heard** (when the file has sound): the decoder may
     run and still give silence (a tracker song that starts no note, a
     broken encoder, a decoder that gives zeros; a silent WAV passed while
     only the decoder was asked for). With no sound card there is nothing
     to listen to, so the sound is measured on its way to the output:
     FFmpeg's `astats` filter, in the app's player's filter chain right after
     the decoder (`--mpv-option af=@vplevel:lavfi=[astats=...]`; it
     changes no sample), keeps the loudest sample of any channel since the
     file opened, and mpv shows it as `af-metadata/vplevel`. That
     peak must rise above -60 dB of full scale (a thousandth of full
     scale): every sound sample peaks between -23 and -5 dB, silence at
     -inf. (It found one: the raw IAMF 5.1 sample's front pair, the
     channels FFmpeg and mpv play, held no sound; the sample was remade.)
     mpv says the first value of itself (on a busy machine, also when no
     request of the check gets there in time), and the check reads it
     again, round by round, until it is loud enough, so a sound that starts
     quiet passes once it gets loud. The app's volume and mute act after the
     measure, so the player must also not be muted or at volume 0. A level
     never measured fails too;
   - its sound **is still heard late in the clip**: that peak is the
     loudest moment since the file opened, so a copy whose sound is lost
     after its first moments (zeros from some byte on, as a disk error or
     an unfinished copy leaves a file) peaked loud before the loss and
     passed. Zeros decode to silence, or, for 8-bit, mu-law and A-law PCM,
     DSD and most ADPCM (the game sound), to one flat level that nobody
     hears, which the peak counts as loud. A second `astats` follows the
     first (`@vplate`, on the sound cut into blocks of 512 samples,
     `asetnsamples`, its numbers started anew with each block), so
     `af-metadata/vplate` is the block decoded last; a third, never started
     anew, says how many samples were decoded to that block's end, so where
     in the sound it lies. From
     60% of the clip on (of a file cut short, that share of its own bar),
     the check reads it every round until a block is heard: its peak above
     -60 dB and not one flat level (some step between two samples). A clip
     whose every block from there is silent or flat fails, its sound "went
     silent late". The decoder runs ahead of what plays, never behind, so
     a block read at a position is from there or later. A clip whose sound
     ends early by design names that time (`sound_ends`: the MIDI clips,
     whose notes end at 2 s of 3; the IAMF sample with an output gain, a
     0.5 s tone): it is judged from 0.6 s before it, or not late at all.
     A clip so short that no position past that point is read before it
     ends is not judged late, with a warning, nor is one whose every quiet
     block read there began where a quiet ending may begin (87% of its
     sound, below): of a 0.4 s file the decoder can be there already. Measured in Ubuntu 26.04
     Docker on 16 December 2026, against the check before it:

     | Copies (each played whole by the app) | Passed before | Pass now |
     |---|---|---|
     | 405 sound clips, zeroed from half their bytes on | 62 | 5 |
     | 356 sound clips, zeroed after their first 4 KB | 57 | 6 |
     | 127 videos with sound, their sound silenced from 30% on (picture as it was) | 121 | 0 |
     | Batch 12's 16 new samples (pull request #486), zeroed from half / after 4 KB | 8 / 4 | 0 / 0 |
     | The clips and controls themselves, two runs each (with batch 12's types) | all 462 | all 463 (the new control fails, as it must) |
     | 48 good sound files: fading out over the whole clip or its second half, fading to silence at 70%, a pause from 50% to 80%, a -50 dB tone, 0.2-0.5 s long; WAV, MP3, AAC, Opus, FLAC, Vorbis | 48 | 48 |

     Those that still pass decode zeros to a loud buzz, not to silence
     (G.722, GSM), or keep their sound past 80% of the clip (4 KB of
     low-rate GSM or RealAudio 14.4). The rule read one value, once, on
     each good clip (all were heard at the first read), so it cost the
     lanes nothing that shows: with batch 12's types, 74.6 and 75.9 s
     against 75.2 and 75.5 s for the check before it, runs alternated (18
     lanes, 4 cores; before batch 12, 78.7, 76.6, 73.9 and 73.0 s against
     76.4, 73.2 and 75.6 s). A read that finds no level (as the file ends between a
     round's position and its read) is no block; three such, and none
     with a level, fail as never measured;
   - its sound **is heard to near its end**: the rule above asks for one
     heard block from 60% on, so a copy whose sound is lost after that
     (silenced from 70% or 80% of the clip, zeros from 75% of its bytes)
     passed. So once a clip is heard late, the check reads the block
     decoded last on every round to the end, and keeps the run of reads
     after the last heard one that were all silent or flat. If that silent
     end began before 87% of the clip's sound (`SOUND_TO_END`; of a file
     cut short, that share of its own bar), with two reads or more, the
     clip fails: its sound "stopped before the end". Where it began is
     told by the samples decoded, not by the position it was read at (see
     below; at first it was told by the position, from 85% of the clip).
     A clip whose sound ends early by design (`sound_ends`) is judged from 0.6 s
     before that end, as above. A file whose sound fades to silence at 70%
     and then holds silence to its end fails like a lost one: nothing in
     the sound tells the two apart, so such a sample would name its
     `sound_ends`. Of the 458 samples, only the MIDI ones (by design) show
     a silent end at all. Measured in Ubuntu 26.04 Docker on 16 December
     2026, 18 lanes, against the check before it (each played whole by the
     app; three runs, the last held to 2 cores, the same each time):

     | Copies | Passed before | Pass now |
     |---|---|---|
     | Sound silenced from 70% and from 80%: WAV, 8-bit and mu-law WAV, IMA ADPCM, MP3, AAC, Opus, FLAC, Vorbis, AC-3, ALAC, WavPack (3 s), and WAV, MP3, AAC, Opus, FLAC, Vorbis at 1, 2 and 10 s, MP3, AAC, Opus at 60 s | 58 of 66 | 0 |
     | Videos with sound (H.264 with AAC, VP9 with Opus; 2 and 10 s), sound silenced from 70% and 80% | 8 of 8 | 0 |
     | WAV, 8-bit and mu-law WAV and IMA ADPCM, zeros from 75% and from 85% of their bytes | 8 of 8 | 0 |
     | The clips and controls themselves | all 465 | all 466 (the new control fails, as it must) |
     | Good files: a pause from 50% to 75%, a fade over the whole clip or its second half, -55 dB from 60%, speech-like bursts that end in silence at 90%, silence from 92%, 0.25 and 0.4 s long, a fade over 0.4 s and over the second half of 1 s (12 sound types; no -55 dB in 8-bit WAV, which can't hold it); a -50 dB mono tone, quiet pink noise, a 10 s file fading over its last 2 s, a 60 s one with a pause from 30 to 45 s (4 types) | all but tiny WavPack | all but tiny WavPack |
     | A fade to silence at 70%, then silence (WAV, MP3, AAC, Opus) | 4 of 4 | 0 |

     The tiny WavPack files (0.25 and 0.4 s) fail now and then, before and
     after this rule alike: their level is never measured at all. Good
     files' silent ends began at 86.7% of their length at the earliest
     (the bursts), lost copies' at 82.7% at the latest (zeros from 85% of
     the bytes). The lanes took 71.9, 71.9 and 72.0 s against 72.1 and
     72.2 s for the check before it (4 cores), and 108 s held to 2 cores,
     every clip passing.

     **By the samples decoded**, since 16 December 2026 (later that day).
     Judged by the position, a silent end showed as far before it began
     as the decoder ran ahead: 0.10-0.14 s on 4 cores, up to 0.23 s on 2
     busy ones. On a 1 s file that is most of its last 15%: a good 1 s
     file whose last 8-10% was quiet failed in 8 of 14 sound types, and a
     3 s FLAC file quiet from 90% failed once on 2 cores. A flat allowance
     can't fix that: 0.25 s would let a 1 s MP3 copy silenced from 80%
     pass. So each block read also says where in the sound it ends (the
     samples decoded to it, over the rate), and the silent end is placed
     between the last block heard and the first quiet one after it, read
     every 10 ms near the line (not while a video's late frames are due).
     Where the sound starts after the picture, the most the decoded sound
     was seen behind the position moves that placing on, taken only on
     reads that found new sound decoded: once a video's sound track ends
     before its picture, the position runs on while the samples stand, and
     counting that gap let a video silent from 75%, whose track ended at
     85%, pass.
     The line is 87% of the clip's sound: at 85%, an Opus copy silenced
     from 75%, whose encoder carries its sound to 83%, passed once on 2
     cores. Measured in Ubuntu 26.04 Docker, 18 lanes, on 4 cores and held
     to 2, against where each file's sound truly ends (its last sample
     above -60 dB, decoded by FFmpeg):

     | Files (WAV, 8-bit, mu-law WAV, IMA ADPCM, MP3, AAC, Opus, FLAC, Vorbis, AC-3, ALAC, WavPack, MP2, WMA) | 4 cores | 2 cores |
     |---|---|---|
     | 168 lost copies: silenced from 70, 75 and 80%, or turned down 60 dB from 75% (1 and 3 s, and 2 and 10 s in six types), zeros from 75 and 83% of the bytes | all fail | all fail |
     | Good 1 and 3 s files quiet from 90 and 92% (56) | all pass | all pass |
     | Good 3 s files quiet from 88% (14) | all pass | all pass |
     | Good 1 s files quiet from 88% (14), at the line | 13 pass | 10 pass |
     | The other good files of the check before (262: pauses, fades, -55 dB, bursts, 0.4 s, 10 s) | all but the 1 s bursts | all but the 1 s bursts, and in one run a 1 s WMA file at -55 dB, which dips under -60 dB |
     | 16 videos (H.264 with AAC, VP9 with Opus; 2 and 10 s): 8 silenced from 70 and 80%, 8 good | as they should | as they should |
     | 12 videos (H.264 with AAC, VP9 with Opus; 2, 3 and 10 s) silenced from 75% whose sound track then ends at 85 or 90% | all fail | all fail |
     | 2 videos whose sound starts 0.3 s after the picture, silenced from 75%, and 2 good ones so | as they should | as they should |
     | Where the silent end was placed, against where the sound truly ends (ends that hover at -60 dB aside) | within 0.031 s | within 0.047 s |
     | The clips and controls themselves | all 466 | all 466, but one run in which a video's picture output failed to start |

     The 1 s "bursts" files, whose last burst ends at 80%, fail, as their
     sound is lost from there. Of the samples, none has a silent end
     before 97% of its length but MIDI (by design). The lanes took
     85-88 s against 83-86 s for the check before it, runs alternated
     (4 cores), and 148-168 s against 149-160 s held to 2 cores;
   - its sound **is heard from near its start**: a tracker song read a few
     bytes out of step (the first SoundFX 2.0 sample, missing the 4 bytes
     after its order list) lost its first note and began with 0.84 s of
     silence, then played to its end, and every rule above passed it. So
     from the start the check reads the block decoded last on every round
     until one is heard, and keeps the last read before it that was
     silent or flat. As a block read at a position is from there or later,
     silence read at or after 30% of the clip (`START_SOUND`; 0.5 s at
     most, `START_SOUND_MAX`; of a file cut short, that share of its own
     bar), in two reads or more, means the sound had not begun there: the
     clip fails, its sound "started late". A slow first read can't fail a
     clip, nor can a decoder's short silence before its first sound. A
     clip whose sound starts late by design names that time
     (`sound_starts`) and is judged from 0.5 s after it. The control
     `control_silent_start` (silence for 1 s of 3, then a tone) must fail
     so. Measured in Ubuntu 26.04 Docker on 17 December 2026, 18 lanes:
     of the 471 samples, every one with sound was heard at its first read
     but that SoundFX 2.0 sample as first made, which failed (silent to
     0.73 s, first heard at 0.77 s); made right, it is heard from its
     start. The lanes took 84.2 and 79.5 s against 79.2 and 77.6 s for
     the check before it on the 458 samples of the day, runs alternated;
   - its **sound track goes on to near its end**: a video whose sound
     track simply ends at 75% of its picture passed the late-sound and
     silent-end rules above, its last block, heard, read again and again
     to the end. So the sound
     must also go as far as the same line, 87% of the clip
     (`TRACK_TO_END`): how far it went is the samples decoded (moved on
     where the sound starts after the picture, as above), or where mpv's
     sound output said it was (its `audio-pts`, watched on videos),
     whichever is further. It is judged once the position has run past
     that line, and to where the sound went at the last read of the count
     (or to within 0.05 s of it, where the decoder, while it has sound,
     runs 0.10-0.23 s ahead): mpv's clock follows the sound while there is
     any, so a position that runs on while the count stands means the
     track has ended. The sound output's time counts as
     mpv may play the sound after a gap in it (a damaged file's lost
     packets) at once, not at its own time: the damaged MKV
     (`mkv_zeroed_piece`) lacks 0.62 s of its sound, and in one run of
     four on 2 cores its sound ran out at 1.45 s of 2. Such a sample
     names what it lacks (`sound_lost`), and its sound may run out that
     much sooner. Measured in Ubuntu 26.04 Docker on 17 December 2026, 18
     lanes, two runs on 4 cores and two held to 2:

     | Files | Before | Now |
     |---|---|---|
     | 60 videos whose sound track ends at 70, 75 or 80% (H.264 with AAC in MP4 and with MP3 in MKV, VP9 with Opus in WebM, MPEG-4 with AC-3 in AVI, H.264 with PCM in MOV; 1, 2, 3 and 10 s) | 52 pass on 4 cores, 52 on 2 | all fail, but on 2 cores, in one run of two, a 1 s one whose track ends at 0.8 s: its last round of reads came at 0.76 s, while the late frames were taken |
     | 100 good videos of the same kinds: the track to the end, ending at 95 or 97%, or 50 ms short, or silent from 90% | all pass | all pass |
     | 20 the same whose track ends at 85%, short of the line | | 2-3 pass (sound that its encoder carries past 87%) |
     | 3 videos whose sound starts 0.3 s after the picture and ends at 75%, and 3 good ones so | | as they should |
     | 148 lost sound copies, and the good files above (the 1 s bursts and the decay files fail by design, before and now) | | none judged by this rule |
     | The samples and controls | | all 466, but on 2 cores a few whose second screenshot failed, as before |

     The lanes took 75-79 s on 4 cores, against 75-77 s for the check
     before it, and 134 and 134 s held to 2, against 137 and 137 s, runs
     alternated.

     mpv's sound output says where it is to the very end of the sound only
     with `gapless-audio=no`, which the check sets for videos alone: by
     default mpv stops saying it once the last sound is queued, 0.07-0.11 s
     before that has played. A good 1 s video whose sound starts 0.25 s
     after the picture and ends at 95% was then placed at 0.84-0.86 s, and
     failed every run in MP4/AAC, MKV/FLAC, MKV/Opus and MOV/ALAC. With it,
     measured in Ubuntu 26.04 Docker on 17 December 2026, 18 lanes, two
     runs on 4 cores and two held to 2, against videos of 8 kinds (MP4/AAC,
     MKV/FLAC, MKV/Opus, MOV/ALAC, MPEG-TS/MP2, WebM/Vorbis, ASF/WMA,
     Ogg/Vorbis; 1, 2 and 4 s):

     | Files | Before | Now |
     |---|---|---|
     | 1 s videos whose sound starts 0.25 s late and ends at 95% (MP4/AAC, MKV/FLAC, MKV/Opus, MOV/ALAC) | fail, placed at 0.84-0.86 s | pass, placed at 0.91-0.95 s |
     | 1 s videos that lost the packets from 35 to 75% of their sound, played to the end | pass with 0.004 s of room or more | pass with 0.086 s or more |
     | Videos whose track ends at 60, 72 or 80%, or starts 0.25 s late and ends at 72% (96 per run) | all fail | all fail, but the 1 s ASF/WMA one that ends at 80%, on 4 cores |
     | 1, 2 and 4 s ASF/WMA videos whose track ends at 70 or 75% | all fail | all fail |
     | The 480 samples and controls | all pass | all pass |

     mpv plays WMA's sound in ASF about 0.09 s after its time (its first
     sound comes at 0.09 s), so that ASF video's "80%" sound is heard to
     0.86-0.88 s of the 1 s clip, past the line on 4 cores; the one that
     ends at 75%, heard to 0.78-0.84 s, fails. In the other kinds every
     track that ends early was placed within 0.02 s after its end (80% at
     0.80-0.82 s). The 1 s
     MPEG-TS and WebM ones whose sound starts late, and WebM ones that lost
     packets, fail by the silent-end rule above, as before; in Ogg the
     muxer drops the late start and the lost packets, so those files really
     end early. The samples' lanes took 83.9 and 82.6 s on 4 cores against
     83.7 and 82.6 s before, and 133.1 and 133.9 s held to 2 against 133.8
     and 133.4 s, runs alternated. Songs (clips of kind "audio") don't get
     the option: on a song it also moves when mpv says the file has ended,
     from when its last sound is queued to when that has played out, and
     what played is counted some 0.04 s further. With it for every clip,
     songs cut to 64-74% of their sound passed the 75% bar in 36 of 240
     plays, against 17 without it; with it for videos alone, 22 of 300
     plays passed against 25 on main (12 of 270 each without the 2 s MP3
     ones, which pass now and then either way), and every whole song
     passed (MP3, FLAC, M4A, Ogg, WAV, 1 and 2 s; four runs on 4 cores and
     two held to 2);
   - for the IAMF 5.1 samples, **every channel plays as itself**: each
     channel holds its own tone at its own level (front left -14 dB, front
     right -18, centre -22, LFE -26, left surround -30, right surround
     -34), and the same filter keeps each channel's peak
     (`lavfi.astats.N.Peak_level`). All six must reach the output, each
     within 1.5 dB of its level: the front pair alone (all that FFmpeg and
     mpv play of such a file by themselves, 2 channels), a silent channel
     or two swapped fail. The app joins the file's sub-streams back into
     one sound (src/player/IamfMix.h);
   - for the IAMF sample whose base layer asks for an **output gain**
     (`audio_iamf_gain_mp4`: a 3.1.2 base layer whose front left and top
     front pair the decoder must raise by 4.5 dB, then a 5.1.2 layer, in
     FLAC), every channel at the level AOM's reference decoder (libiamf)
     gives it, **within 0.3 dB**: a player that gives no gain, too little
     or too much, or gives it to a channel that doesn't take it, fails; so
     does one that plays no sound, as when FFmpeg rejects the gain's filter
     and the file doesn't load. FLAC keeps each peak exact (Opus moved
     these tones' peaks by up to 0.6 dB, hence the 1.5 dB above);
   - for video, **what the app's window shows**: mid-clip the test asks the
     app for a picture of its video area, taken from the OpenGL widget's own
     framebuffer, the pixels the user sees. The picture inside the black
     bars must not be black or flat, and must have the clip's display shape
     (so a lost rotation or pixel aspect ratio fails);
   - for video, mpv's decoded frame (before drawing) must also be non-black
     with the right shape;
   - for video, **the picture moves, to the end**: mpv's decoded frame is
     taken twice more, late in the clip, 0.15 s of it apart and the second
     at 80% of it (`move_pair` in play_clips.py), and at least 0.3% of a
     128x128 copy of the picture must have changed brightness by 16 of 255
     or more (`LATE_GAP`, `MOVE_SHARE`); neither of the two may be black or
     flat. If the two are the same, frames are taken on, each new one the
     clip shows, until one has moved on, and one must have by 0.3 s after
     the first (`further_after`): a file stored at 25 frames a second
     whose picture changes only 5 times a second (each picture repeated
     for 0.2 s) can show one picture in both frames of the pair, though it
     plays fine, while a picture that froze stays the same. Every moving
     sample changes by about 2% or more (the 4K ones least, their moving
     parts being small); two pictures of one frame, by
     0. A file whose later pictures are lost can decode to one picture that
     never changes, or to black, and still play to its end: the Bink
     sample zeroed after its first 4 KB (a disk error, an unfinished copy)
     did, and so did copies of the Bink, Sega FILM and SER samples zeroed
     from half their bytes on, while the pair was taken early in the clip
     (0.3 s and 0.6 s), in their good first half. A file cut short (the
     `truncated_*` samples) holds less than its length says, so its pair
     ends that much sooner, by its own share to play: it stays at the frame
     judged first and 0.3 s later. So does a clip too short for a late pair
     after that frame. A one-frame file is left out. If the file ends before
     the second frame is due (a busy machine that saw the clip late), or
     ends between the look that found it due and the screenshot (the
     screenshot then fails once the player has said the file ended, as
     the CRI USM sample's did once on CI), the clip gets a "not seen to
     move" warning, not a failure, unless the late first frame is black or
     flat. A screenshot that fails while the file still plays fails;
   - for the subtitle clip, mpv must be showing its subtitle line.

   A **damaged or unplayable file** (cut off before its index, a
   destroyed header, an empty file) passes when the app gives
   up within 10 s, exits with code 1 and shows a message saying why (the
   app also writes it to its log as `Can't play <file>: <reason>`); for the
   empty file the reason must say so, and for the MP4 cut off before its
   index, that it is cut off before its index. A file **cut off halfway**
   (an interrupted download) must play up to the cut and the app must say
   that it ended early. A **one-frame** file plays with the app's own
   settings (no option of the test's): mpv shows its single picture for
   1 s (mpv 0.37, Linux) or 5 s (the newer mpv of the Windows and Mac
   builds), long enough to be checked, and then the app must move on. If the
   picture is still up after 20 s of playing time, the app would never get
   past a still picture in a playlist, and the clip fails. Once the picture
   has ended (the app's player is idle, with no file loaded), the app is
   only quitting: that is never blamed on the picture. An app that doesn't
   quit within the clip's time limit fails for that, and one that quits more
   than 5 s after the end passes with a "slow to quit" warning.

   Thirteen **controls** must fail every time: an all-black video (it must be
   caught by the window check), a video of colour bars that never change
   (bright, with sound and the right shape: it must be caught by the check
   that the picture moves), two videos that move for their first half and
   then freeze, or go black (they must be caught by the late pair of
   frames: the one that freezes as standing still there, the black one as
   a picture lost later, black; every frame taken earlier is good, so if
   the late pair or its black check stops working, they pass, and the run
   fails), a 3 s WAV of digital silence (it plays to
   its end, decoded, and must be caught by the sound level check below), a
   3 s WAV of a tone for 1 s, then silence (it must be caught by the check
   that the sound is still heard late, not by its peak), a 3 s WAV of a
   tone for 2.1 s, then silence (heard late, it must be caught by the check
   that the sound is heard to near its end), a 3 s WAV silent for its
   first second, then a tone (it must be caught by the check that the
   sound is heard from near its start), four songs cut off short of 75%
   as an interrupted download leaves them, a 2 s MP3 at 70% and a 1 s one
   at 72%, a 2 s WAV at 64% and a 1 s one at 72% (they must be caught by
   the check that a song holds the sound it is judged to have played) and
   a text file named `.mp4` (the app must report it can't play it). If a control passes, the run fails: the checks
   would not catch a real fault on that machine.
4. **Report.** A Markdown table goes into the job summary and the
   `format-results-linux` artifact (with logs, the window pictures, the
   decoded frames, and pictures of the whole screen as extra evidence).
   `summarize.py` can join the results of several systems into one table.
   Any failure fails the workflow. CI plays the clips in eighteen lanes at
   once (`play_lanes.py`, split so that each takes about as long), each on
   its own virtual display, the app's window 480x300 (`--window`: drawing
   in software is most of what a clip costs there), joins the results, and
   fails unless every clip has exactly one result. A clip
   that takes more than 5× its length plus 5 s is flagged "slow" (not a
   failure; CI machines have no GPU).

## The sound after a skip

`skip_sound.py` plays each clip of steady sound alone (the sine tone; 202 of
them) in the app with no window, skips once from 0.6 s, 1 s on, as Right
does (`vp-test-skip`, below), and measures the sound on its way to the
output: each channel's level and offset (DC), in blocks of 0.1 s, by
FFmpeg's `astats` filter in the app's own player, written to the app's log.
It measures the file played straight through by FFmpeg the same way. A clip
fails when its sound before the skip, or from 0.2 to 1 s after its landing,
is more than 1 dB or 0.01 of full scale off the same stretch played straight
through, in any of its channels (one silent where the file's isn't fails),
or the skip landed more than 0.75 s off. A clip the app refuses to skip in
fails, but for Shorten, which the app refuses by design (`REFUSES`), and
which fails if it skips. Some game and phone
formats store each sample as a change from the one before (ALP's .tun and
.pcm, MCA, SMAF's .mmf, Dreamcast .str, Westwood .aud, Olympus .dss, DERF's
.adp), and sound decoded
from anywhere but the file's start played wrong to its end after a skip, 3
to 26 dB off or shifted off centre, though the skip landed where it should;
the app now decodes such sound again from the start for each skip
(`soundFromStart()` in `src/player/MediaLength.cpp`). Without that, the
check fails those eight; right ones are within 0.32 dB and 0.0032, and the
smallest fault, LP dictation's, was 1.5 dB (18 December 2026). CI runs it after the lanes, 48 clips at a time (about 13 s on 4 cores; 16 at a time took 26-29 s, as the clips mostly wait on real time):

```sh
QT_QPA_PLATFORM=offscreen python3 tests/formats/skip_sound.py --app build/bin/VideoPlayer \
    --clips /tmp/clips --audio-only --jobs 48
#   --only off_tun,off_mca: just those; --skip-at 4 --skip-by 5: a longer skip
#   in longer copies of the clips
```

## A key held down, a disk pulled out, and a film saved again

`hold_and_unplug.py` is a tool for the PC and the Mac, not run on CI. It holds
Right and Left in a 4K film and measures how long the window stands still (PC
only), takes a disk away while a film on it plays, is paused, and for good,
saves a film again while the app has it open, and looks for a black picture
after V:

```sh
python3 tests/formats/hold_and_unplug.py --app PATH/TO/VideoPlayer
#   --libmpv PATH/TO/libmpv-2.dll: where there is no FFmpeg (the PC)
#   --only keys|disk|saved|black: one part; --clean-up: only clean up after a killed run
```

The disk is an image that it makes itself, an ISO file on Windows and a `.dmg`
on the Mac, and takes out by that file's path only. It never touches another
disk, another player or another window, asks for no administrator, and cleans
up after itself. Killed outright, it can leave its disk in (and on the Mac its
player open): the next run, or `--clean-up`, finds both by the folders it made.
The start of the script says how.

## A network folder that stops answering

`network_folder.py` is a tool for the PC and the Mac, not run on CI. It puts in
a network folder of its own (a small WebDAV server on the same computer, no
administrator needed) that stops answering when told to: as the app is opened
with a film in it, as Next goes to one, and in the middle of a film (the Mac
only: Windows fetches such a film whole first). The app must say so, go on with
Next, and play the film once the folder answers:

```sh
python3 tests/formats/network_folder.py --app PATH/TO/VideoPlayer
```

It cleans up after itself, and touches no network drive of the person's. Killed
outright, it can leave its network folder in (and on the Mac its player open):
the next run, or `--clean-up`, finds both. The start of the script says how.

## The app's test hook

`--test-hooks` (hidden from `--help`) makes the app answer mpv
`script-message`s: `vp-test-grab <file.png>` saves
`QOpenGLWidget::grabFramebuffer()` of the video widget to that file, then the
app replies `vp-test-grab-done <file> ok|failed`; `vp-test-skip <seconds>`
skips by that much, as Right or Left does (`skip_sound.py`,
`hold_and_unplug.py`). For the flat VR
view's speed (`measure_vr.py`): `vp-test-frames` answers
`vp-test-frames-done <n>`, the frames of mpv's the window has drawn so far;
`vp-test-vr-turn <right> <up>` turns the view as J, L, I and K do and
answers `vp-test-vr-turn-done <ms>` once the window draws another picture
than before the turn (or `edge`, `off`, `timeout`). Without the flag the app
ignores them all. It only matters when something can talk to mpv, which
the app allows only when started with `--mpv-option input-ipc-server=…`.

## What is covered

| Video | Audio-only |
|---|---|
| MP4: H.264/AAC, H.264 10-bit, HEVC, HEVC 10-bit, AV1; portrait; rotated by metadata; 4K 60 fps; no sound track | MP3 |
| MOV: H.264/AAC, ProRes 422/PCM | M4A: AAC, Apple Lossless (ALAC) |
| MKV: VP9/Opus, AV1/Opus, H.264/FLAC, HEVC/AC-3 5.1, H.264/E-AC-3 5.1, H.264/DTS 5.1, HEVC 4K 10-bit, HEVC 10-bit HDR10, H.264 with SRT subtitles | raw AAC (ADTS) |
| WebM: VP8/Vorbis, VP9/Opus at an odd size (333x187) | FLAC, FLAC 24-bit 96 kHz |
| AVI: MPEG-4 Part 2 (XviD)/MP3, Motion JPEG/PCM | WAV, AIFF |
| WMV (WMV 8/WMA 2), FLV (Sorenson/MP3, H.264/AAC) | Ogg Vorbis, Opus |
| MPEG-TS H.264/AAC, interlaced MPEG-2 (TV recording), Blu-ray .m2ts HEVC/AC-3 | WMA |
| MPEG-2 program stream (DVD, anamorphic 16:9) | AC-3 5.1, E-AC-3 5.1, DTS 5.1 |
| 3GP H.263/AAC, Ogg Theora/Vorbis | Matroska audio (MKA) |

Every audio-only clip lasts 3 s or more (`SOUND_SECONDS` in
generate_clips.py; the MIDI files, the tracker music and the ready-made
AMR-WB and IAMF samples too, but for the LC3 sample, which must be refused),
video clips 1-2 s. A sound file is judged by the time it took
to play, and that time is loose by about 0.35 s of mpv's position lag and
by what mpv plays out at the end answering nothing: on a 1 s clip that was
a third of it, so a player whose position stood still 0.4 s in, or that
went quiet 0.3 s before it said the file ended, passed. On 3 s it is an
eighth, and both fail. The longer sound adds about 20 s to the Linux run.
The files that come in long blocks are allowed a block more of each, so
they are longer: TTA 6 s, WavPack and the 8 kHz 8-bit and A-law WAV files
4 s. On every sound clip, a player that stands still as long as it may, then
goes quiet as long as it may before it says the file ended, fails unless
it was seen past about a quarter of the clip (it passed on a 3 s TTA clip
from 0.05 s, and on the others from 0.25 s; on the 1-1.9 s MIDI, tracker,
AMR-WB and IAMF clips from the start). The self-test checks that for every
sound clip in the list, from both sides: not looser than a quarter, no
tighter than 30%, and allowing the most that real samples showed
(play_clips_test.py, check_limits).

Rarer files (added for the files that commonly trip players up; 1 s and
small, so they add about 45 s to the run):

| Video | Audio-only | Damaged or odd |
|---|---|---|
| HEVC 10-bit HLG and HDR10 in MP4; VP9 10-bit, AV1 in WebM; AV1 10-bit | FLAC 24-bit 192 kHz, ALAC 24-bit 96 kHz | MKV named .mp4, MP3 named .wav, MP4 named .avi, MP4 saved as .txt, Video CD MPEG named .dat, MKV and MP3 with no extension (must play) |
| H.264 4:4:4, H.264 4:2:2 10-bit (camera MOV), HEVC 4:4:4 (no hardware decoder takes these) | WavPack, TTA, WAV 32-bit float 96 kHz, WAV 8-bit 8 kHz, Wave64, Sun AU µ-law | MKV, MP4, fragmented MP4 (screen recording, no sound) and MP3 cut off halfway (play to the cut, say "ended early") |
| VP9 with alpha (WebM), ProRes 4444 with alpha | Apple CAF (ALAC), M4B audiobook, MPEG Layer II, Speex, WebM audio (Opus) | MP4 cut off before its index (refused, saying so), MP4 with its first 4 KB destroyed, empty file (refused with a message) |
| DNxHR in MXF, FFV1/FLAC in MKV, DV (PAL camcorder) | AAC 7.1, FLAC 7.1, Dolby TrueHD 7.1, Opus 5.1, MIDI (played by the app's own synthesizer), tracker music (.mod, through libopenmpt; written byte by byte, as FFmpeg can't make one) | |
| Interlaced H.264 TV recording (TS), DVD .VOB (interlaced MPEG-2 16:9, AC-3), Video CD MPEG-1 | | one-frame MP4; variable frame rate MKV; 240 fps MP4; raw Dirac / VC-2 (.drc, 30 fps; FFmpeg stamps its pictures with wrong times, so the app plays them at its header's rate) |
| DivX 3 (MS-MPEG4v3) AVI, WMV 7/WMA 1, RealMedia (RealVideo 2, RealAudio 14.4), Cinepak AVI, QuickTime Animation, H.264 in AVI, ASS styled subtitles | | |

What people's own disks hold (types the app already offered, with the
codecs real files of those types carry; added 12 December 2026, 1 s each,
about 8 s of the run):

| Video | Audio-only |
|---|---|
| SD camcorder .MOD (JVC Everio, Panasonic, Canon: MPEG-2 program stream, 16:9, AC-3; the same type name as tracker music, which libmpv tells apart by its content) | Telegram voice message (Opus mono in .ogg) |
| DVD rip: XviD with AC-3 5.1 in AVI | Voice recorder WAV (IMA ADPCM), recorded phone call WAV (G.711 A-law) |
| Lossless capture in AVI: Ut Video (OBS, Bandicam), Huffyuv (VirtualDub) | RF64 WAV (field recorders, takes over 4 GB) |
| Windows 95 CD-ROM AVI (Microsoft Video 1, 8-bit PCM), 1990s Mac QuickTime (Sorenson Video 1, IMA ADPCM) | Songs with their album cover inside: MP3 (ID3v2 picture), M4A (iTunes), FLAC (picture block) |

More of what people's disks hold (added 14 December 2026; video 1 s,
sound 3 s, each made by an encoder inside FFmpeg itself, so the PC's and
Mac's runs make them too; about 10 s of the run):

| Video | Audio-only |
|---|---|
| MakeMKV DVD rip (MPEG-2 16:9 and AC-3 in MKV); YouTube download (VP9 and Opus in MP4); HEVC tagged hev1 in MP4 (as FFmpeg and HandBrake write it) | Windows ADPCM WAV (1990s); MP3 inside WAV (radio playout); Broadcast Wave with MPEG Layer II |
| MOV with a timecode track (camera and editing exports); 2000s photo camera MOV (Motion JPEG 4:2:2, 8-bit PCM) | 5.1 24-bit WAV (WAVE_FORMAT_EXTENSIBLE, surround mixes) |
| GoPro CineForm 10-bit, PNG and uncompressed 10-bit 4:2:2 (v210) in MOV | WAV ripped from a DTS music CD (DTS inside what looks like CD audio; this one in whole 16-bit words, no IEC 61937 wrapper): it must be decoded as DTS (the clip's `audio_decoder`), as a player that takes it for PCM plays loud noise |
| Game capture: MagicYUV AVI; DOSBox's ZMBV AVI (320x200, 70 fps, 256 colours); uncompressed RGB AVI | MP3 at 8 kHz (MPEG 2.5, voice recorders) |
| JPEG 2000 in MXF (digital cinema, film archives); Flash webcam recording (FLV: Sorenson Spark and Nellymoser) | DVB radio recording (AAC in LATM, in MPEG-TS); E-AC-3 5.1 in MP4 |

Still more of what disks hold (added 14 December 2026, later; video 1 s,
sound 3 s, each made by an encoder inside FFmpeg itself, about 10 s of the
run). Each was checked the way the ones above were: with the app's video
decoding switched off every new video clip fails, with its sound decoding
off every new clip with sound fails, and the four whose shape comes from
narrow pixels fail when the player ignores them (`video-aspect-method=ignore`;
the MKV whose shape is in Matroska's display size alone also fails when the
player reads the shape from the picture stream only):

| Video | Audio-only |
|---|---|
| Avid DNxHD 36 in MOV (editing exports); Sony XDCAM HD422 (MPEG-2 4:2:2, 50 Mbit/s) in MXF | WAV ripped from a DTS music CD packed 14 bits to a word, as most DTS CDs are (written here from FFmpeg's DTS: `dts_14bit_wav`): it must be decoded as DTS too |
| MiniDV tape captured to AVI (NTSC, 4:1:1, 4:3); Panasonic DVCPRO HD in MOV (1280x1080 shown 1920x1080) | G.726 ADPCM WAV (telephone systems, voice recorders) |
| MPEG-4 Part 2 in MP4 (2000s phones and cameras); HandBrake MP4 with AC-3 5.1 passed through | IMA4 ADPCM in AIFF-C (Mac sounds) and in CAF (iPhone game sounds) |
| SD TV recording: H.264 720x576 in MPEG-TS, its 16:9 shape in the stream alone; MKV whose 16:9 shape is in Matroska's display size alone (mkvmerge's `--aspect-ratio`) | AIFF 24-bit 96 kHz (studio masters) |
| German DVB-T2 HD recording: HEVC with E-AC-3 in MPEG-TS | MP3 with variable bit rate and its Xing header (most MP3 rips; `audio_mp3` is constant) |
| 1990s Mac QuickTime: Apple Video (rpza) and Apple Graphics (smc); Windows 95 Microsoft RLE AVI | |

Newest formats (what cameras, phones and streaming use today; 1 s each,
about 15 s of the run):

| Video | Audio-only |
|---|---|
| H.266 / VVC in MP4 and MKV (ready-made; vvenc's files start their picture late in MKV, which the app corrects: src/player/MatroskaStart.h) | IAMF 5.1 raw (.iamf), in MP4, and in MP4 beside an H.264 picture, every channel checked; scalable IAMF (5.1 base, 7.1.4 layer), raw and in MP4, the base layer's every channel checked; scalable IAMF whose base layer has an output gain, each channel within 0.3 dB; IAMF stereo in MP4 (ready-made; FFmpeg can't seek in raw IAMF, so the app reads it without seeking) |
| APV 4:2:2 10-bit (Samsung's camera codec, ready-made) | Opus 7.1; Opus ambisonics (heard in stereo) |
| AV1 10-bit HDR10 with film grain (MKV) | FLAC in MP4 |
| Dolby Vision profile 5 (MP4) and 8.1 (MKV, E-AC-3 5.1), ready-made | DSD: DSF and DFF (written byte by byte) |
| HEVC with alpha (Apple), MV-HEVC spatial video (iPhone), both ready-made | LC3 (Bluetooth LE Audio, ready-made): refused, as no shipped FFmpeg decodes it, and the app doesn't offer .lc3 |
| HEVC 4:2:2 10-bit (camera MOV), XAVC-style H.264 4:2:2 10-bit intra in MXF, fragmented MP4 and MOV, H.264/Opus in MP4 | |

A fourth round of what disks hold (added 14 December 2026; video 1 s,
sound 3 s, each made by an encoder or writer inside FFmpeg itself; about
10 s of the run). Each was checked the way the ones above were: with the
app's video switched off (`vid=no`) every new video clip fails, with its
sound off (`aid=no`) every new clip with sound fails, the five whose shape
comes from narrow or wide pixels fail when the player ignores them, and the
trimmed MP4 fails when the player ignores its edit list:

| Video | Audio-only |
|---|---|
| Sony XAVC S camera MP4 (H.264 with uncompressed 'twos' PCM, brand XAVC); Blu-ray .m2ts with Blu-ray LPCM; music DVD .VOB with DVD LPCM | Internet radio recordings: chained Ogg Vorbis and chained Ogg Opus (two songs, each a stream of its own, one after the other) |
| Sony IMX (D-10 MXF: MPEG-2 4:2:2 intra, 720x608, 50 Mbit/s, 4 channels 24-bit); Avid OP-Atom MXF (DNxHD 36, its sound in files of its own) | Vorbis in WebM audio (.weba) |
| HDV camcorder .m2t (MPEG-2 1440x1080 interlaced, shown 1920x1080); Super Video CD (MPEG-2 480x480, shown 4:3) | Recorded VoIP call: G.722 in WAV |
| Phone video trimmed by an edit list (the first 0.6 s hidden); MP4 with a text subtitle track (iTunes, HandBrake) | Sound alone in a QuickTime .mov |
| Browser recording (WebM written as it streams: no length, no index, a segment of unknown size); anime with two sound tracks, the second the default | Raw Dolby Digital Plus under its usual name, .ec3 (now offered) |
| XviD with quarter-pixel motion and B-frames; XviD rip with VBR MP3 in AVI; Flash webcam recording with Speex sound | |
| DVB-S TV recording with two sound tracks (MPEG-2, MPEG Layer II and AC-3); a TV recording that starts mid-packet and mid-picture (its first 3% gone); an AVI cut off halfway (plays to the cut, says "ended early") | |

Two of them failed before the app was changed:
- Chained Ogg (Vorbis and Opus) played only the first song: FFmpeg plays
  such a file through, but once it has seeked in it (mpv seeks to the start
  as it turns the sound on), it can't read past the first stream. The app
  now reads such a file straight through, never seeked in by FFmpeg, and
  mpv holds all of it and seeks among what it holds (src/player/LocalStreams.h,
  `isChainedOgg()`).
- The AVI cut off halfway played to the cut but ended with no word: the
  app now reads the header's frame count and the RIFF size against what is
  there, as it does for MP3, Matroska and MP4 files (src/player/MediaLength.h,
  `countAvi()`).

A fifth round (added 14 December 2026): files people meet that nothing
above covered, most often met first; video 1-2 s, sound 3 s, all made with
FFmpeg (about 5 s of the run). Each was checked the same way: with the
app's video switched off (`vid=no`) every new video clip fails, with its
sound off (`aid=no`) every new clip fails, and with rotation ignored
(`video-rotate=no`) the two turned to portrait fail (the clip turned 180°
keeps its shape, so only its playing is checked):

| Video | Audio-only |
|---|---|
| Phone video stored turned 270° (front camera) and 180° (phone upside down); the iPhone's default: HEVC 10-bit HLG in MOV, turned, with a timecode track | YouTube's sound alone as yt-dlp and browsers save it: Opus in a .webm |
| Phone and screen recording in MP4 at a variable frame rate (30, 5, then 60 pictures a second) | Raw AAC named .mp3 |
| MPEG-TS stream download saved as .mp4 | A WAV whose header a crashed recorder never finished (sizes zero) |
| TV recording with reception errors (packets lost and damaged across the middle) | A song recorded from internet radio, starting inside an MP3 frame |
| Unfinished download or torrent: an MKV and an MP4 with a 16 KB piece of zeros in the middle | 32-bit whole-number WAV (extensible); AIFF-C with little-endian sound ('sowt', Mac exports) |
| MP3 sound in MP4; AAC sound in AVI; HEVC in FLV (enhanced RTMP: OBS streams, Chinese video sites) | FLAC with an ID3v2 tag in front; sound alone in a .mkv |
| US TV recording (ATSC): MPEG-2 1080i and AC-3 5.1 in MPEG-TS | Opus with its cover as yt-dlp embeds it; Matroska audio with its cover as an attachment |
| 360° cameras: Insta360 .insv (a track per lens) and GoPro MAX .360 (two HEVC tracks), which the app didn't offer before: the Open dialog hid them and folders left them out | An album ripped to one FLAC, opened by its .cue sheet |

One more was tried and left out, as it fails today: two MPEG-TS pieces
of a stream download joined into one file, the second's clock starting
again from the first's start. mpv plays all of it, but its position falls
back to 0 halfway, so the check sees half of it played (and the seek bar
shows the first piece's length). mpv's own remedy
(`demuxer-lavf-linearize-timestamps`) mends the timeline, but breaks every
other TS file after a seek back, so it isn't turned on.

Every other file type the app offers (`offered_clips.py`, made only with
`--offered`, as the Linux CI check does; 1–3 s each, 129 files, about 60 s of
the run): the Open dialog and folder reading take every type in
`mediaExtensions()` (src/playlist/MediaFiles.cpp), about 177, and the list
above samples only some of them. So a type the app offers but no engine
plays fails here, as raw Dirac (.drc) would have (it was offered until
11 December 2026: mpv drops all its frames). With `--offered`, or alone as
`--check-offered` (ctest's `offered_types_have_samples`), the generator also
fails if an offered type has no sample and isn't named in `NO_SAMPLE` there.

| Video | Audio-only |
|---|---|
| 3GPP/3GPP2 (.3g2 .3gp2 .3gpp), MP4 under other names (.m4v .svi .f4v), QuickTime as .qt, .mk3d | .3ga, .adts, .aif, AIFF-C (.aifc), .alac, .m4r, .mpa, MPEG layer I (.mp1, written bit by bit) |
| ASF (MS-MPEG4 v2/WMA 1), plain ASF as .dvr-ms, Media Center .wtv, .divx, AMV | Ogg FLAC (.oga), .snd, Creative .voc, GSM (.gsm), RealAudio 14.4 in a RealMedia file as .ra |
| Program streams: .mpeg .mpe .m2p .vro, and .evo (MPEG-2, not HD DVD's VC-1 or H.264) | MLP (.mlp), TrueHD (.thd), DTS-HD file (.dtshd, a DTS core) |
| Transport streams: .m2t .mts .tts .tod .trp | AMR-NB (.amr, made with sox) |
| Raw streams, no sound: .h264 .h265 .hevc .m1v .m2v .mp2v .mpv .mp4v .mjpeg .mjpg .y4m, IVF (.ivf .vp8 .vp9), AV1 OBU (.obu .av1), id RoQ (.roq) | Musepack SV8 (.mpc .mpp .mp+, made with mpcenc: Ubuntu's tools no longer write the SV7 of old .mp+ files) |
| NUT (.nut), plain Ogg under .ogm (no OGM stream headers), RealMedia under .rmvb (RealVideo 2) | MIDI under .midi .kar, RIFF MIDI (.rmi); tracker music .xm .s3m .it (written byte by byte) |
| Security cameras and dashcams: Dahua DVR export (.dav: H.264 and A-law, written byte by byte), raw H.264 and HEVC as .264 and .265 | AMR-WB (.awb, Android's wideband voice recordings; ready-made, as no FFmpeg here encodes it) |
| HDTV recorders' and capture cards' .tp (MPEG-TS), broadcast servers' GXF (.gxf) | Broadcast Wave (.bwf, with its bext chunk) |
| Nullsoft video (.nsv, Winamp: written byte by byte, VP8 and MP3; real files hold VP3 or VP6, which FFmpeg can't make) | Game music: CRI ADX (.adx), Nintendo AST (.ast) |
| Old phone video: 3GP with H.263 and AMR narrowband (sox) | Shorten (.shn, live-concert trading's lossless format: written bit by bit, as no encoder for it ships; FFmpeg decodes it back to exactly the samples written) |
| | GSM 06.10 in WAV (voicemail, Windows Sound Recorder; libgsm) |

Added 15 December 2026: 25 more names that people's files carry, each newly
offered (Open dialog, folder reading, "Open with" on Windows and Mac) and
each with a sample here (video 1 s, sound 3 s; the run played for 100 s
with them, against 92 s before, in Ubuntu 26.04 Docker with 10 lanes). With
the app's video off (`vid=no`) all 10 video clips fail, with its sound off
(`aid=no`) all 25 fail.

| Video | Audio-only |
|---|---|
| Ogg with several streams as Xiph names it (.ogx: Theora and Vorbis) | MPEG audio under older names: MPEG-1 Layer II as .m1a, MPEG-2 (half-rate, 24 kHz) Layer II as .m2a; MP3 under its web type's name (.mpga) |
| Raw DV as .dif (DV capture tools, Final Cut and iMovie exports: PAL 4:3, PCM) | WAV as .wave; RF64 (.rf64: WAV past 4 GB, broadcast and field recorders, 24-bit) |
| AVI under XviD's name (.xvid) and Google Video's (.gvi), MPEG-4 Part 2 and MP3 | AAC in LATM/LOAS (.latm .loas: TV sound as tools save it); Dolby Digital's old name (.a52) |
| Smooth Streaming downloads (.ismv: fragmented MP4, H.264 and AAC); Windows Media as .wm (WMV 8, WMA 2) | Flash's MP4 sound and audiobooks (.f4a .f4b); Smooth Streaming sound (.isma) |
| QuickTime under the old Mac's name (.moov: Cinepak and PCM, as such files hold); Sony cameras' QuickTime (.mqv) | Tracker music, written byte by byte: OpenMPT's own (.mptm: an IT file with OpenMPT's block, read as MPTM), Scream Tracker 2 (.stm), Composer 669 (.669), MultiTracker (.mtm) |
| Korean phones' 3GP (.k3g: MPEG-4 Part 2, .skm: H.263; AAC) | |

Tried and left out: the Amiga's IFF 8SVX (.8svx .svx). Both engines'
FFmpeg reads a file's whole sound as one packet, so mpv answers nothing
while it plays (the check saw no position for 2.9 s of a 3 s file), and
the seek bar couldn't follow it.

Added 16 December 2026: 22 more, each newly offered (Open dialog, folder
reading, "Open with" on Windows and Mac) and each with a sample here.

| Video | Audio-only |
|---|---|
| Motion JPEG 2000 (.mj2: archives, digital cinema masters; JPEG 2000 and PCM in QuickTime, brand mjp2) | Yamaha SMAF ringtones (.mmf: Yamaha ADPCM); SoX's own format (.sox); IRCAM sound files (.ircam: 32-bit float) |
| Linux VDR recordings (.vdr: MPEG-2 PES packets with no pack headers, as VDR wrote them until 2008) | Raw G.722 (.g722: wideband phone calls, Asterisk); NIST SPHERE (.sph: TIMIT and other speech corpora, written with its text header) |
| Blu-ray 3D's .ssif (MPEG-TS with 192-byte packets; the sample holds a base view alone, as no free encoder writes MVC) | Audio Visual Research (.avr: Atari and Mac samplers; sox) |
| Autodesk FLIC (.fli: 64-level colours, 1/70 s ticks; .flc: 256 colours, milliseconds), written byte by byte | Sony OpenMG (.oma with MP3 inside, .aa3 with PCM inside: Sony's own files mostly hold ATRAC3, which no free encoder writes; FFmpeg decodes it, untested here; protected files don't play) |
| | Tracker music written byte by byte: NoiseTracker (.nst), Mod's Grave (.wow: 8 channels under the M.K. tag, told apart by size), Ultimate Soundtracker (.stk) and Soundtracker 2 (.m15), Unreal Tournament's music packages (.umx, an Impulse Tracker song inside), Oktalyzer (.okt), UltraTracker (.ult), Farandole Composer (.far), PolyTracker (.ptm) |

Tried and left out: Macintosh HCOM (.hcom). Both engines' FFmpeg reads it,
but mpv's first seek back to the start fails on it and the file then ends
with nothing played. Left out on purpose: GoPro's and DJI's low-resolution
copies (.lrv, .lrf: the app skips them, as each would play its clip
twice), Asterisk's raw .sln (Visual Studio's solutions share the name), and
raw G.711 (.ul, .al: FFmpeg reads them at 44.1 kHz, not the 8 kHz they
hold).

Added later on 16 December 2026: 18 more, each newly offered (Open dialog,
folder reading, "Open with" on Windows and Mac) and each with a sample here
(video 1 s, sound 3 s; the run played for 106 and 109 s with them, against
105 and 104 s before, in Ubuntu 26.04 Docker with 10 lanes). With the app's sound off (`aid=no`) all 15 sound
samples and the MythTV recording fail; with its video off (`vid=no`) all 3
video samples fail.

| Video | Audio-only |
|---|---|
| Astronomy cameras' SER (.ser: SharpCap, FireCapture; raw RGB frames, written byte by byte) | Nintendo's game music: Wii's .brstm, Wii U's and Switch's .bfstm, 3DS's .bcstm (DSP ADPCM, encoded here, as no free tool writes it) |
| MythTV recordings (.nuv: NuppelVideo as MythTV wrote it, MPEG-4 Part 2 and MP3, written byte by byte) | PlayStation sound: .vag and PS2's .ss2 (PlayStation ADPCM, encoded here), PS3's .msf (MP3 inside) |
| Raw H.264 under its codec's name (.avc) | Xbox and PC games' xWMA (.xwm, .xwma: WMA 2); Westwood's .aud (Command & Conquer: IMA ADPCM) |
| | Olympus and Philips dictation (.dss: G.723.1, the recorders' LP mode); MIDI Sample Dump Standard (.sds: samplers' sounds, 16-bit) |
| | Sony OpenMG's older name (.omg, MP3 inside) |
| | Tracker music written byte by byte: Digi Booster (.digi) and DigiBooster Pro (.dbm), both Amiga; General Digital Music (.gdm: DOS games' songs, converted by BWSB's 2GDM) |

Two of these names are other programs' too, so a folder's file under them
is looked inside, as .ts and .dif are: Thunderbird keeps a mail folder's
summary as .msf (text), and Java programs save objects as .ser (they start
AC ED 00 05); a .msf at any size, as the summary of a big mail folder
passes the 16 MB past which other shared names are taken unread. Tried and
left out: Ada sources share .ads, Switch packages
.nsp, genealogy files .paf; KuGou's .kux holds its video 15 MB into the
file, too big a sample (all three offered since the twenty-second group,
.nsp and .paf where their first bytes prove them); QCELP voice memos (.qcp) have no free encoder;
LC3 (Bluetooth LE Audio) is still not decoded by the Mac's FFmpeg.

Added after that: the forms most real files of these types take, each
written byte by byte, as no free tool writes them (the run played for
124 s with them, against 123 s before, in Ubuntu 26.04 Docker with 10
lanes on 4 cores). Each stereo one holds a tone at -8.7 dB on the left
and one at -14.7 dB on the right, and fails if a channel plays at another
level (a lost, swapped or garbled channel):

- Nintendo's .brstm, .bfstm and .bcstm in stereo and looping, as game
  music is;
- PS2's .ss2 in stereo, 1 KB of each channel in turn (FFmpeg can't seek
  in it, so the app reads it straight through: LocalStreams.h,
  isPs2Stream());
- PS3's .msf with ATRAC3 at 132, 105 and 66 kbit/s (codecs 6, 5 and 4,
  the last joint stereo), as Sony's tools wrote it;
- xWMA as Microsoft's encoder writes it: no codec data in the header, a
  bit reservoir carrying frames across packets, and a block length for
  each frame; it and the two xWMA samples FFmpeg's encoder makes play
  their first frame (0.05 s) at these levels and the rest 6 dB below, so
  a player that loses the start of the sound fails them, said so
  ("loud_start": mpv's seek to the start landed on the second packet, and
  the app reads xWMA straight through: LocalStreams.h, isXwma());
- .dss in SP mode (standard play, Olympus' own codec, 11 kHz), which most
  recorders use.

Both .dss samples (SP, and LP above) fill their last 512-byte block with
zeros past the last frame, as recorders write whole blocks. FFmpeg 8.0
and older (the Mac's and Linux's engines) read those zeros as more
frames: in SP a burst at full scale, 0.2 s of it, in LP 0.15 s of near
silence. The app's player reads such a file only up to its last frame, as
the block headers state it (src/player/DssEnd.h), and newer FFmpeg (the
Windows engine's) stops there anyway. So the SP sample's whole-file check
measures the frames it states and no more (`file_peaks_samples`), and
`tst_player` (`aDictationEndsAtItsLastFrame`) plays the same files through
the app's player and measures every sample.

The .sds sample now ends in silence (its last packet was padded with
zeros, which this format reads as full scale: a click). Each sample
written byte by byte lists its channels' levels (`file_peaks`): the
generator decodes the whole file once made and fails if a channel peaks
more than 1.5 dB away. The app's own level reading ends before a file's
last samples, so it caught that click in one run out of three.

Added later on 16 December 2026: 16 more, each newly offered (Open dialog,
folder reading, "Open with" on Windows and Mac) and each with a sample here
(sound 3 s; the run played for 117 and 115 s with them, against 112 and
112 s before, in Ubuntu 26.04 Docker with 10 lanes on 4 cores). With the
app's sound off (`aid=no`) all 17 new samples fail. Each also played to
its end, with its start and every channel's level as FFmpeg decodes the
whole file, through the Windows build's pinned libmpv on its own (a small
libmpv program under Wine, not the app).

| Audio-only | |
|---|---|
| Tracker music written byte by byte: ProTracker 3.6 (.pt36: a MOD in IFF chunks), SoundTracker 2.6 (.st26) and Ice Tracker (.ice: a track per channel), DSIK's RIFF modules (.dsm: Epic's and Apogee's DOS games), Imago Orpheus (.imf) | WSD (.wsd: the 1-bit Audio Consortium's DSD files, Japanese hi-res shops; DSD64 stereo, written byte by byte) |
| Quite OK Audio (.qoa: games, raylib; encoded here, as Ubuntu's FFmpeg has no encoder for it) | Radical Entertainment's game sound (.rsd: RSD4 with PlayStation ADPCM in stereo, as the PS2 games hold it, and with PCM) |
| Minecraft's ComputerCraft speakers (.dfpwm); Lego Mindstorms NXT (.rso) | Bluetooth sound as captured: SBC (.sbc) and wideband speech's mSBC (.msbc) |
| Voice modems' Portable Voice Format (.pvf: vgetty) | Other names of offered types: raw G.722 (.722), IRCAM (.sf, 16-bit), NIST SPHERE (.nist) |

Ten of these names are other programs' too (id Software's game music
.imf, ZeroC's .ice, Visual C++ 6's .dsm, PlantUML's .wsd, Java's .SF,
Space Engineers' .sbc, Rosetta Stone's .rsd, PC Stitch's .pvf,
Nintendo's .rso; and .msbc captures with their radio framing): a folder
lists such a file only where its first bytes are the media's
(`media::headProvesMedia()`; tested by `tst_playlist` and
`app_others_files_folder`). In one folder with such files, every sample
here that Ubuntu 24.04's FFmpeg makes (all but .qoa) was listed and
played to its end (by hand, 16 December 2026).

Raw G.722 (.722) is the 722nd part of a split archive's name too, and
has no header: FFmpeg took 4 MB of random bytes named backup.7z.722 for
it and played them as 524 s of loud white noise. A folder lists a .722
only where its bytes, at its start and 31 places evenly spread to its
end, are all codes G.722's encoders write (a raw film's or a screenshot's
bytes fit in long flat stretches; read in four places, about one such
part in 7 was listed) (`media::laterBlocksProveMedia()`; tested by
`tst_playlist` and `app_others_files_folder`); this sample is.

Tried and left out, as they play with a fault on both engines (the
Windows build's libmpv and Linux's): raw H.261 (.h261), which FFmpeg reads
at 25 pictures a second whatever the call's rate, so a 15-per-second clip
played in 0.6 s of its 1 s; raw G.723.1 (.tco, .g723_1), half of a 3 s
file played; Konami's .svag, Sony's .xvag and GENH files, PlayStation
ADPCM that FFmpeg can't seek in, as .ss2 was before the app read it
straight through (isPs2Stream()): mpv loses packets at their start (a
stereo .svag with 2 KB interleave came out 0.33 s short, a stereo GENH
with 4 KB interleave 0.65 s short, and a mono .xvag's start garbled, 0.5
dB over its level); .vpk, of which mpv played nothing; and
Capcom's .mca, whose last unfinished block FFmpeg itself drops (4 ms of
3 s here, up to 9 ms in a real file). Raw aptX (.aptx, .aptxhd) holds no
rate: FFmpeg takes 48 kHz, so a 44.1 kHz capture plays 9% fast.

Added last on 16 December 2026: 14 more types offered (Open dialog,
folder reading, "Open with" on Windows and Mac), each with a sample here
(sound 3 s), and a Video CD's track as copied from the disc, which the
app plays for what is inside (a folder's .dat is looked inside, not
offered by name). In Ubuntu 26.04 Docker with 10 lanes on 4 cores, two
runs each, the 426 clips and controls played in 121 and 122 s, against 117
and 116 s for the 411 before them. On GitHub, with both of the check's caches
empty, they left 32 s of room in 10 lanes, so the check now plays them in
14 lanes (102.6 s in the same Docker, 120.7 s held to 3 cores, every clip
passing: `.github/workflows/formats.yml`). With the app's sound off (`aid=no`) all
14 new sound samples fail, and with its picture off (`vid=no`) the Video
CD's. Each new sample also played to its end in Ubuntu 24.04 and 26.04,
in the installed Windows app (with its pinned libmpv) under Wine, and decoded to its end
with the Mac's engine pins (FFmpeg 8.0, libopenmpt 0.8.10) built on
Linux; all 15 in one folder were listed and played to their end.

| Video | |
|---|---|
| A Video CD track as copied from the disc (MPEGAV/AVSEQ01.DAT: RIFF "CDXA" around raw 2352-byte Mode 2 sectors, PAL MPEG-1 and MPEG Layer II, written sector by sector) | |

| Audio-only | |
|---|---|
| PlayStation 2 game music under its most common name (.ads: the SShd/SSbd stream of .ss2, PlayStation ADPCM in stereo) | ATRAC3 in a WAV (.at3: PSP and PS3 games, written byte by byte, as no free tool encodes ATRAC3) |
| DTS-HD Master Audio as tools save it (.dtsma: the same file as .dtshd) | Tracker music written byte by byte: OctaMED (.med), Epic MegaGames MASI (.psm), Jazz Jackrabbit 2 (.j2b, zlib-packed), X-Tracker (.dmf) |
| More trackers, byte by byte: MadTracker 2 (.mt2), Digitrakker (.mdl), Velvet Studio (.ams), SoundFX (.sfx) | And SoundTracker Pro II (.stp), Digital Tracker (.dtm), Disorder Tracker 2 (.plm) |

Twelve of these names (all but .at3 and .dtsma) are other programs' too (Ada's
package specs .ads; Quake's, Half-Life's and Simulink's models .mdl;
STEP CAD parts .stp; terrain models .dtm; self-extracting archives'
modules .sfx; DefleMask's songs .dmf, which libopenmpt doesn't read): a
folder lists such a file only where its first bytes are the marks
libopenmpt's or FFmpeg's reader checks first (`media::headProvesMedia()`;
tested by `tst_playlist` and `app_others_files_folder`).

Added for the eleventh group (16 December 2026): 19 more types offered
(Open dialog, folder reading, "Open with" on Windows and Mac), each with a
sample here, and the three that were offered with none before (Bink, TAK,
Monkey's Audio) now have one: every offered type has a sample. In Ubuntu
26.04 Docker with 14 lanes on 4 cores, runs alternated, the 445 clips and
controls played in 128.8 and 116.7 s, against 123.2 and 111.4 s for the 426
before them, and making every clip took 33.3 s against 33.2 s. On GitHub, with both of the check's caches empty,
the first run left 45 s of room before its stop on a slow runner (its 4K
HEVC clip took 17.8 s to make, against 10.9 s in the cold run before this
group), and the second 79 s; the next, on a new runner image with only
the compiler cache (packages installed and every clip made anew), 89 s.
With the app's sound off
(`aid=no`) every new sample with sound fails (all but Bink's and the raw
H.266), and with its picture off (`vid=no`) every new video. Each new
sample also played to its end in the installed Windows app (with its pinned libmpv) under
Wine, and the 12 that FFmpeg reads decoded to their end with the Mac's
FFmpeg pin (8.0, its n8.0 tag, built on Linux); the Mac's libopenmpt
0.8.10 was read, not built: its loaders for the four new trackers are
the same as in Ubuntu 26.04's 0.8.4, which plays them. All 19 in one
folder were listed and played to their end.

| Video | |
|---|---|
| Bink (.bik: games' cut scenes; written byte by byte, its "fill" blocks) | Smacker (.smk: older games' cut scenes; written byte by byte, with 16-bit PCM sound) |
| GameCube and Wii games' THP (.thp: JPEG pictures, DSP ADPCM stereo; assembled here from FFmpeg's JPEGs) | Sega FILM (.cpk: Saturn and Sega CD games; Cinepak and PCM, FFmpeg's film_cpk muxer) |
| Topfield and other video recorders' .rec (MPEG-2 and MP2 in MPEG-TS behind Topfield's 3712-byte header) | Raw H.266 / VVC under its three names (.266, .vvc, .h266: cut from the VVC MP4 sample) |

| Audio-only | |
|---|---|
| TAK (.tak: Tom's lossless Audio Kompressor; written byte by byte, decodes to exactly its PCM) | Monkey's Audio (.ape: version 3.86 "fast", written byte by byte, decodes to exactly its PCM) |
| ACT (.act: cheap dictaphones' and MP3 players' G.729 recordings; ready-made, `samples/make_act.py`) | Raw AAC as Windows names it (.adt) |
| Tracker music written byte by byte: Real Tracker 2 (.rtm), DSMI's AMF (.amf: DOS games), Symphonie (.symmod: Amiga) | Future Composer (Amiga): 1.4 (.fc14) and 1.3 under its three names (.fc, .fc13, .smod) |

Seven of these names are other programs' too (Photoshop's colour tables
.act, Advantage Database's tables .adt, GNU recutils' and countless other
programs' .rec, CRI's game archives .cpk, 3D printers' .amf, SELinux's
file contexts .fc, gfortran's submodules .smod): a folder lists such a
file only where its first bytes are the media's (`media::headProvesMedia()`;
tested by `tst_playlist` and `app_others_files_folder`). FFmpeg ends every
ACT file with "Invalid data found when processing input", as its reader
asks for one more frame at the end: the whole file plays before it.

Added for the twelfth group (16 December 2026): 16 more types offered
(Open dialog, folder reading, "Open with" on Windows and Mac), each with a
sample here. In Ubuntu 26.04 Docker with 18 lanes on 4 cores, runs
alternated, the 458 clips and 4 controls played in 89.2 and 85.8 s,
against 95.8 and 82.6 s for the 442 clips and 4 controls before them, and
making every clip took 38.8 and 38.4 s against 41.3 and 37.0 s. The PlayStation and Nintendo ADPCM encoders
here are Python, and the clips' threads take turns at them: they now stop
trying a frame's shift once it can't beat the best so far, and encode each
tone once for all the files that hold it (the same bytes, sooner: in one
run before that change, making every clip took 12.6 s longer). With the app's sound off
(`aid=no`) every new sample with sound fails, and with its picture off
(`vid=no`) every new video; each one cut to half its length fails. Each
new sample also played to its end in the installed Windows app (with its pinned libmpv)
under Wine. For the Mac, FFmpeg's n8.0 tag was read, not built: none of
the readers and decoders these samples use differ from 8.0.1, which plays
them here.

| Video | |
|---|---|
| CRI USM (.usm: games' film scenes, Sofdec2; VP9 and CRI ADX, written byte by byte around FFmpeg's) | LVF (.lvf: video recorders' and IP cameras' recordings; H.264 and A-law, written byte by byte) |
| Amiga CDXL (.cdxl: CDTV and CD32 films; 64 colours in 6 bit planes, 8-bit sound, written byte by byte) | Playdate video (.pdv: Panic's handheld; 1-bit pictures in zlib, written byte by byte) |
| Raw H.261 (.h261: video calls) | Raw H.263 (.h263: video calls, old phones; CIF with its 12:11 pixels) |

| Audio-only | |
|---|---|
| PlayStation ADPCM game music, written byte by byte: Konami's .svag, Sony's .vpk (PS2) and .xvag (PS3, Vita), Square's .svs, Eurocom's .musx, rippers' .genh | Capcom's .mca (3DS, Switch; Nintendo DSP ADPCM, written byte by byte) |
| Raw G.729 (.g729: VoIP call recorders; from the ready-made ACT sample) | Raw aptX and aptX HD (.aptx, .aptxhd: Bluetooth sound as captured) |

Five of these names are other programs' too (Valve's game archives
.vpk, Minecraft's region files .mca, Aperio's microscope slide scans
.svs, Finale's scores .musx, other programs' video projects .pdv): a
folder lists such a file only where its first bytes are the media's, as
FFmpeg's own readers check them (`media::headProvesMedia()`; tested by
`tst_playlist` and `app_others_files_folder`), and as those files can
pass 16 MB, it looks inside them at any size, as it does a .msf.

Tried and left out: IFV (.ifv: CCTV recorders' exports). FFmpeg's reader
marks no frame as a key frame, and the Windows build's libmpv, with
hardware decoding, drops up to 96 such frames after it starts: the
sample played its sound there with no picture, and a real recording would
lose its first seconds of picture. Ubisoft's APM (.apm): Linux plays the
sample right, but the Windows build's libmpv played it about 13 dB low,
rising over the clip and 0.3 s short, and the cause wasn't found.

Added for the thirteenth group (17 December 2026): 13 more types offered
(Open dialog, folder reading, "Open with" on Windows and Mac), each with a
sample here. In Ubuntu 26.04 Docker with 18 lanes on 4 cores, runs
alternated, the 471 clips and 9 controls played in 84.2 and 79.5 s,
against 79.2 and 77.6 s for the 458 clips and 8 controls before them, and
making every clip took 25.9 and 24.5 s against 26.2 and 22.4 s. With the app's sound off (`aid=no`) every new
sample with sound fails, and with its picture off (`vid=no`) every new
video; each one cut to half its length fails. Each new sample also played
to its end in the installed Windows app (with its pinned libmpv) under Wine. For the Mac,
FFmpeg's n8.0 tag was read, not built: none of the readers and decoders
these samples use differ from 8.0.1, which plays them here; nor do the
Mac's and Windows' libopenmpt 0.8.10 loaders for the four trackers differ
from Ubuntu's 0.8.4 but in UNIC's size check, which the sample passes.

| Video | |
|---|---|
| TiVo recordings (.ty, and .ty+ for one in parts: Series 2 stand-alone box, MPEG-2 and MP2, written byte by byte around FFmpeg's) | Adobe Filmstrip (.flm: Premiere's and After Effects' frame exports, raw RGBA) |
| Raw H.264 under its draft's name (.h26l: the JM reference tools') | |

| Audio-only | |
|---|---|
| High Voltage Software's ALP (.tun: their games' music; IMA ADPCM) | Marble's WADY (.way: Japanese visual novels' voices and sound; its DPCM, encoded here) |
| D-Cinema sound under its two names (.302, .daud: SMPTE 302M, 24-bit, 96 kHz 5.1) | Sample Dump eXchange (.sdx: samplers' sounds from a MIDI sample dump; written byte by byte) |
| Tracker music written byte by byte: SoundFX 2.0 (.sfx2: Amiga), Scream Tracker Music Interface Kit (.stx: DOS), UNIC Tracker (.unic: Amiga), Game Music Creator (.gmc: Amiga) | |

Four of these names are other programs' too (templates and forms .stx,
GPS waypoint lists .way, indexes .sdx, and the 302nd part of a split
archive .302): a folder lists such a file only where its first bytes are
the media's, as FFmpeg's and libopenmpt's own readers check them
(`media::headProvesMedia()`; tested by `tst_playlist` and
`app_others_files_folder`). A split archive's part has no head of its
own, and FFmpeg takes any file named .302 as D-Cinema sound (it played
4 MB of random bytes as loud white noise), so a .302 must be a chain of
blocks: each block's size a whole number of 5.1 frames of 24 bits, the
next block where the size says, its first four blocks checked
(`media::laterBlocksProveMedia()`). The same reader takes .daud, and
random bytes under that name played as loud, so a .daud is checked the
same way. A map's spatial index (.sdx) and a split archive's part can
pass 16 MB, so .sdx, .302 and .daud files are looked inside at any size,
as .msf files are. The SoundFX 2.0 sample first left
out the 4 bytes after its order list, which libopenmpt skips: it played
late and lost its first note, and the format check passed it. Made
right, it plays its four notes in time, as the SoundFX sample does, and
the check now fails a sound that starts late (above).

Tried and left out: Xbox film scenes (.xmv). FFmpeg's reader takes the film's
length, in milliseconds, as the sound track's count of 64-sample blocks:
at 44.1 kHz a 1 s sample showed as 1.45 s long, and the format check
failed it for ending early. Argonaut's CVG (.cvg: PlayStation game sound):
FFmpeg's reader scores only 26 of 100 on a file's first bytes, and mpv,
probing, takes the sample for AMR-NB and plays noise for 47 s. Beam
Software's SIFF sound (.son): FFmpeg's reader can't seek back to the
start after mpv's probe has read ahead, so mpv starts each file 2 s in
(a 3 s sample played nothing), and every sound-only SIFF file ends with a
read error.

Added for the fourteenth group (17 December 2026): 9 more types offered
(Open dialog, folder reading, "Open with" on Windows and Mac), each with
a sample here. In Ubuntu 26.04 on 4 cores, in CI's 18 lanes, with and
without this group, taking turns twice: the whole set (480 samples now,
471 before) played in 90 s and 88 s with it and 89 s and 88 s without,
and was made in 29 s both times with it and 27 s and 31 s without, so the
format check's room is unchanged within its noise. With the app's sound
off (`aid=no`) every new sample fails, and with its picture off
(`vid=no`) every new video; each one cut to half its length fails. Each
new sample also played to its end in the installed Windows app (with its pinned libmpv)
under Wine. For the Mac, FFmpeg's n8.0 tag was read, not built: none of
the readers and decoders these samples use differ from 8.0.1, which plays
them here. MIDI as .smf plays through the app's own synthesizer, as .mid
does.

| Video | |
|---|---|
| MTV (.mtv: cheap MP4 players' films; raw RGB565 pictures, bottom row first, and MP3, written byte by byte) | TechnoTrend PVA (.pva: DVB cards' TV recordings; MPEG-2 and MPEG Layer II, written byte by byte) |

| Audio-only | |
|---|---|
| Amiga IFF 8SVX under its three names: .8svx (8-bit stereo), .svx (8-bit mono), .iff (Fibonacci-delta packed, packed here); written byte by byte | Amiga IFF 16SV (.16sv: 16-bit stereo, written byte by byte) |
| BW64 (.bw64: Broadcast Wave 64, ITU-R BS.2088, as Dolby Atmos and ADM tools write it; 24-bit) | Psion voice notes (.wve: Series 3 and 5 organisers; A-law, 8 kHz) |
| Standard MIDI file named .smf | |

Four of these names are other programs' too (Amiga's ILBM and Maya's
pictures and other IFF forms .iff, voxel models .svx, Wondershare's video
editing projects .wve, StarMath's formulas .smf): a folder lists such a
file only where its first bytes are the media's, as FFmpeg's own readers
check them (`media::headProvesMedia()`; tested by `tst_playlist` and
`app_others_files_folder`). FFmpeg shows an Amiga picture as a one-frame
video, so without that check a folder of Amiga pictures would list them
all. A Maya render in floating point can pass 16 MB, so .iff files are
looked inside at any size, as .msf files are.

Tried and left out: the PSP's homebrew films (.pmp: H.264 and MP3).
FFmpeg's reader marks no frame as a key frame, and the Windows build's
libmpv, decoding in hardware, drops every picture while it waits for one:
under Wine the installed app played the sample's sound and showed nothing (Ubuntu's mpv,
decoding in software, showed all 25 frames). Sierra's SOL (.sol: game sound). mpv reads all of a
short file while it probes, then can't seek back to its start, so it
starts 0.19 s in, with its DPCM out of step and loud. YouKu's KUX (.kux):
FFmpeg skips 14 MB of the file's own header, then seeks to where the FLV
header inside says, and what real files hold there couldn't be told from
FFmpeg's code alone. Square Enix's SCD (.scd): FFmpeg reads only its PCM
and MP3 forms, and games' files are mostly Vorbis or MS ADPCM. CRI's AIX
(.aix): it holds several layers of a song, and mpv plays only one. GoPro's
.lrv and DJI's .lrf proxies stay left out on purpose (docs/opening-files.md):
each sits beside its full video, which would then play twice.

Added for the fifteenth group (17 December 2026): 10 more types offered
(Open dialog, folder reading, "Open with" on Windows and Mac), each with
a sample here. In Ubuntu 26.04 on 4 cores, in CI's 18 lanes, with and
without this group, taking turns twice: the whole set (490 samples now,
480 before) played in 79 s and 79 s with it and 78 s and 79 s without,
and was made in 22 s and 22 s with it and 21 s and 23 s without, so the
format check's room is unchanged within its noise. With the app's sound
off (`aid=no`) every new sound sample fails, and with its picture off
(`vid=no`) the new video; each one cut to half its length fails. Random bytes under each of the ten names
play nothing in mpv. Each new sample also played to its end in the
installed Windows app (with its pinned libmpv) under Wine, the .cine film with its picture
upright, as here. For the Mac, FFmpeg's n8.0 tag was read, not built: the
readers and decoders the .cine and .mac samples use are the same in 8.0.1,
which plays them here. The eight trackers play through libopenmpt: the
loaders they use are the same in 0.8.4 (Ubuntu's, which plays them here)
and 0.8.10 (the Mac's and Windows').

| Video | |
|---|---|
| Phantom (.cine: Vision Research's high-speed cameras' films; raw 24-bit pictures, bottom row first, written byte by byte) | |

| Audio-only | |
|---|---|
| Monkey's Audio under its first versions' name (.mac: version 3.86, as the .ape sample) | TCB Tracker (.tcb: Atari ST; written byte by byte) |
| EasyTrax (.etx: DOS; written byte by byte) | Chuck Biscuits and Black Artist's modules (.cba: Atari Falcon; written byte by byte) |
| CDFM Composer 670 (.c67: DOS; its sample channels, written byte by byte) | FM Tracker (.fmt: DOS; OPL, through libopenmpt's OPL emulator, written byte by byte) |
| PumaTracker (.puma: Amiga; its built-in waveforms, written byte by byte) | Face The Music (.ftm: Amiga; written byte by byte) |
| Graoumf Tracker (.gtk: Atari Falcon; written byte by byte) | |

Five of these names are other programs' too (MacPaint's pictures .mac,
comic books packed with ACE .cba, Setext's text .etx, other programs'
format and report files .fmt, FamiTracker's songs .ftm, which neither
engine reads): a folder lists such a file only where its first bytes are
the media's, as FFmpeg's and libopenmpt's own readers check them
(`media::headProvesMedia()`; tested by `tst_playlist` and
`app_others_files_folder`). A comic book of scans passes 16 MB, so .cba
files are looked inside at any size. A Monkey's Audio rip of an album
passes it too, and is taken at its name unread, as MacPaint's pictures
are small. Each guard, broken alone, failed `tst_playlist`.

Tried and left out: the game music that only libgme reads (.nsf, .spc,
.vgm and the rest), as the Mac's and Windows' engines are built without
it; .667 (Composer 667's songs), a name split archives' parts have too,
with no first bytes to tell them; .amb (Ambisonics B-format WAV), whose
four channels FFmpeg plays as plain sound, not decoded for speakers; raw
PCM under names with no rate (.sw, .ub, .al and the like); .ims (Images
Music System), which shares its name with IncrediMail's mail and has no
tag to tell it; Karl Morton's .mus, two games' music under a name many
programs use; the GT2 form of Graoumf Tracker, which is far larger to
write; and the packed forms (.mo3, .xpk, .ppm, .mmcmp), which no free tool
writes.

Added for the sixteenth group (17 December 2026): 11 more types offered
(Open dialog, folder reading, "Open with" on Windows and Mac), each with
a sample here. Six are the names freedesktop.org's shared MIME database
(shared-mime-info 2.4, which Linux file managers go by) gives formats the
app already played under other names (.rv .rvx .rax .3gpp2 .mjp2
.aiffc); five are formats of their own. In Ubuntu 26.04 on 4 cores, in
CI's 18 lanes, with and without this group, taking turns twice: the whole
set (501 samples now, 490 before, and the 9 controls) played in 94 s and
99 s with it and 96 s and 95 s without, and was made in 26 s and 29 s
with it and 26 s and 27 s without, so the format check's room is about
the same. With the app's
sound off (`aid=no`) every new sample fails, and with its picture off
(`vid=no`) every new video; each one cut to half its length fails. Random
bytes under each of the eleven names play nothing in mpv. Each new sample
also played to its end in the installed Windows app (with its pinned libmpv) under Wine.
For the Mac, FFmpeg's n8.0 tag was read, not built: its RealMedia, Vivo,
MP4 and AIFF readers are the same in 8.0.1, which plays them here. The
three trackers play through libopenmpt, whose loaders for them are the
same in 0.8.4 (Ubuntu's, which plays them here) and 0.8.10 (the Mac's and
Windows').

| Video | |
|---|---|
| RealMedia named .rv (RealVideo 1, RealAudio 14.4) | RealMedia named .rvx (RealVideo 2, AC-3 as RealAudio's dnet) |
| 3GPP2 named .3gpp2 (MPEG-4 Part 2, AAC) | Motion JPEG 2000 named .mjp2 (JPEG 2000, 24-bit PCM) |
| Vivo (.viv: VivoActive's web films of 1996-1998; H.263 and G.723.1, written byte by byte) | Vivo named .vivo |

| Audio-only | |
|---|---|
| RealMedia named .rax (AC-3 as RealAudio's dnet) | AIFF-C named .aiffc (A-law) |
| MultiMedia Sound (.mms: Amiga; SoundFX 2.0's layout, as the .sfx2 sample) | ProTracker modules named .fst |
| Digital Symphony (.dsym: Acorn Archimedes; written byte by byte) | |

The Vivo samples' 176x144 H.263 has 12:11 pixels, as that standard's
picture sizes do, so they show as 192x144. One of the names is other
programs' too: FL Studio's plugin states (.fst). A folder lists an .fst
only where a module's tag lies at byte 1080, after a song length of 1 to
128 orders at byte 950, as libopenmpt's ProTracker loader reads it (the
check the app already made for a song's tag, `hasTrackerTag()`, through
`media::headProvesMedia()`; tested by `tst_playlist` and
`app_others_files_folder`), at any size, as a sampler's state can pass
16 MB. Each part of that guard, and each new name's place in the list,
broken alone, failed `tst_playlist`.

Not taken from that database: .movie (SGI's films: both engines read
them after all, and they are offered since the twenty-second group) and
.mxmf (Mobile XMF ringtones), which neither engine reads; .uni (MikMod's songs) and .xi
(FastTracker 2's instruments), which libopenmpt doesn't open; .qtvr
(QuickTime VR: panoramas to turn, not films); and .aa, .aax and .aaxc
(Audible's books, locked to their buyer).

Tried and left out: FMOD's sound banks
(.fsb), as FFmpeg reads only FSB3 and FSB4 with PCM, ADPCM, XMA2 or DSP,
and most games' files are FSB5 with Vorbis; CRI's .hca, Interplay's .acm,
Sony's .aea, Yamaha's .vqf, Bonk, OptimFROG DualStream (.osq), RK Audio
(.rka), Cryo's .apc (the twenty-second group wrote one: see there) and
Bink Audio (.binka), as no free tool makes a sample of them; AC-4 (no decoder); Codec 2, AVS2, AVS3 and EVC (.c2, .avs2, .avs3,
.evc), as their decoders need libraries the Mac's engine pins leave out.

Added for the seventeenth group (17 December 2026): 11 more types offered
(Open dialog, folder reading, "Open with" on Windows and Mac), each with a
sample here. Seven are names other lists give formats the app already
played: freedesktop.org's shared MIME database (.avf for AVI, .wvp for
WavPack), Debian's /etc/mime.types (.mpg4 for MP4, .mpega for MP3, .lsf for
NetShow's streaming ASF), Windows Media Player's own list of the types it
plays (.mpv2, raw MPEG-2 video) and Annodex's names for Ogg with a
Skeleton stream (.axv, .axa: the shared MIME database and Python's
mimetypes still list them). Four are formats of their own, through readers
both engines already carry: Ensoniq PARIS's sound files (.fap, FFmpeg's
epafdec.c), SBaGen's binaural-beat sequences (.sbg: text that FFmpeg's
sbgdec.c plays through its own synthesizer) and OggMod's modules (.oxm:
FastTracker 2 modules whose samples are Ogg Vorbis, through libopenmpt).
In Ubuntu 26.04 (FFmpeg 8.0.1, mpv 0.41, libopenmpt 0.8.4), each new
sample plays to its end in the app; with the app's sound off (`aid=no`)
every new sample with sound fails, and with its picture off (`vid=no`)
every new video; each one cut to half its length fails, but for the
OggMod's, whose cut lands inside its Ogg sample, which libopenmpt then
plays as raw bytes, as it does any XM whose sample is cut, so the song
holds its length. That sample instead fails, silent, when its Vorbis
setup is broken with the Ogg pages kept whole, as a libopenmpt built
without Vorbis plays it. Random bytes under each of the eleven names
play nothing in mpv. 30 s films of the ten FFmpeg types each played at
their own speed in the app, with the Right and Left keys moving 5 s
forward and back and the film playing on to its end.

| Video | |
|---|---|
| AVI named .avf (MPEG-4 Part 2, MP3) | MP4 named .mpg4 (H.264, AAC) |
| ASF named .lsf (MS MPEG-4 v3, WMA 2) | Raw MPEG-2 video named .mpv2 |
| Annodex video (.axv: Theora and Vorbis in Ogg, with an Ogg Skeleton 3.0 stream, written around FFmpeg's Ogg) | |

| Audio-only | |
|---|---|
| WavPack named .wvp | MP3 named .mpega |
| Annodex sound (.axa: Vorbis in Ogg, with a Skeleton stream) | Ensoniq PARIS (.fap: 16-bit PCM after a 2048-byte header, written byte by byte) |
| SBaGen sequence (.sbg: a 300 Hz tone beating at 8 Hz) | OggMod module (.oxm: the XM sample above, as Ogg Vorbis) |

One of the names is other programs' too: IBM Spectrum LSF's job scripts
(.lsf), text that HPC users keep beside their work. A folder lists an
.lsf only where ASF's header object's GUID starts it, all 16 bytes, as
FFmpeg's ASF reader probes it (`media::headProvesMedia()`; tested by
`tst_playlist` and `app_others_files_folder`). Each byte of that GUID, the
name's place in the shared names, and each new name's place in the list,
broken alone, failed `tst_playlist`. Annodex's sound joins the Ogg sound
names the app reads straight through when the file is chained
(`localstreams::isOggSoundFileName`).

Not taken from those lists: .uvu, .uva and their kin (DECE's UltraViolet
films, locked to their buyer), .l16 and .726 (raw sound with no rate in
it), .xhe (xHE-AAC, which no free encoder writes) and the playlists among
them (.asx, .wax, .wvx, .wmx, .mxu, .m4u, .vlc, .pla, .amz). Tried and left out:
Nintendo's GameCube .afc and WavArc's .wa: FFmpeg's readers of both can't
seek and mark no times, and the .afc reader takes any file by that name,
random bytes as loud noise. Limitless Audio (.laf): FFmpeg reads each of
its channels as a track of its own, and mpv plays one of them. DXA films
(.dxa, ScummVM's cut-scenes): FFmpeg's reader keeps its own place in the
file and has no seek. Apple's .mpeg4 and .vfw and CMAF's .cmfv and .cmfa
were not found in a list that could be read.

Added for the eighteenth group (17 December 2026): 12 more types offered
(Open dialog, folder reading, "Open with" on Windows and Mac), each with a
sample here. All are names other players and lists give formats the app
already played: VLC's own list of the types it opens (.mpeg1, .mpeg2,
.mpeg4, .ps: `include/vlc_interface.h`), Media Player Classic's
(.mpv4, .hdmov, .wmp: `src/mpc-hc/MediaFormats.cpp`), SMPlayer's (.vfw:
`src/extensions.cpp`), freedesktop.org's shared MIME database (.fxm:
JavaFX's name for FLV) and the Apache web server's mime.types (.mp2a,
.m3a, .mp4a; Apache Tika's list has them too). In Ubuntu 26.04 (FFmpeg
8.0.1, mpv 0.41), each new sample plays to its end in the app; with the
app's sound off (`aid=no`) all 12 fail, and with its picture off
(`vid=no`) all 9 videos; each cut to half its length fails; random bytes
under each of the twelve names play nothing in mpv. 30 s copies of each
played at their own speed in the app, with the Right and Left keys moving
5 s forward and back and the file playing on to its end, in Ubuntu 26.04
and in the installed Windows app (with its pinned libmpv) under Wine.

| Video | |
|---|---|
| MPEG-1 system stream named .mpeg1 (MPEG-1, MPEG Layer II) | MPEG-2 program stream named .mpeg2 (MPEG-2, AC-3) |
| MPEG-2 program stream named .ps (MPEG-2, MPEG Layer II) | MP4 named .mpeg4 (H.264, AAC) |
| MP4 named .mpv4 (MPEG-4 Part 2, AAC) | MP4 named .hdmov (H.264, AC-3) |
| ASF named .wmp (WMV2, WMA 2) | AVI named .vfw (Cinepak, 8-bit PCM: Video for Windows) |
| FLV named .fxm (Sorenson Spark, MP3) | |

| Audio-only | |
|---|---|
| MPEG Layer II named .mp2a | MP3 named .m3a |
| MP4 sound (AAC) named .mp4a | |

Two of the names are other programs' too: PostScript's pages and
Encapsulated PostScript's pictures (.ps), and Windows Media Photo's
pictures, now JPEG XR (.wmp). A folder lists a .ps only where an MPEG pack
header starts it (00 00 01 BA, then MPEG-2's marker bits '01' or MPEG-1's
'0010', as FFmpeg's mpeg.c reads the pack), and a .wmp only where ASF's
header object's GUID does, all 16 bytes, at any size, as print jobs and
HDR photos pass 16 MB (`media::headProvesMedia()`; tested by `tst_playlist`
and `app_others_files_folder`). Each byte of the start code and the GUID,
the marker bits, each name's place in the shared names, its place in the
names looked inside at any size, and each new name's place in the lists,
broken alone, failed `tst_playlist`.

Later the same day: .fxm is Fuxoft's ZX Spectrum AY music too (its own
compiler, `fxmasm.lua` in github.com/fuxoft/fxmasm, writes and checks
"FXSM" and a load address first; ZXTune's source has no reader for it, and
neither engine plays it). A folder lists an .fxm only where Flash Video's
header starts it: "FLV", version 1, and a data offset past the 9-byte
header that fits in 24 bits, as FFmpeg's flvdec.c probes it. AY tunes are
a few kilobytes, so an .fxm of 16 MB or more is still taken at its name
unread. Picked by hand, an AY tune is still tried. The version check, each
of the offset's bounds, the name's place in the shared names, in the names
proved by their head and out of the names looked inside at any size, and
the whole check, each broken alone, failed `tst_playlist`; the name's
places, and the whole check, failed `app_others_files_folder` too, whose
folder now holds an AY tune.

Later still: the check takes every FLV header version FFmpeg reads, 0 to 4
(every encoder writes 1; FFmpeg's flvdec.c probe, the same in 6.1, 8.0 and
its master, refuses 5 and up), and, as that probe does, wants more than 100
bytes past the data offset within the 10 MB mpv probes (a 109-byte file of
header and padding FFmpeg refuses, a 110-byte one it opens). `tst_mixed_folder`
plays a folder of a 0.5 s FLV under .fxm with versions 0 to 4, skipping an AY
tune and version 5; with the old check it listed version 1 alone. Each part
of the check, broken alone, failed `tst_playlist`.

Not taken from those lists: .dat (SMPlayer's and Kodi's: a Video CD's
track is looked inside already, not offered by name, above); .aob (DVD-Audio:
FFmpeg reads its MLP, but takes its plain PCM for MLP); .mxg (MxPEG: FFmpeg's
reader has no probe and no seek, and its A-law sound is timed by the
camera's clock); .rpl (ARMovie: FFmpeg decodes only two of its video codecs,
not the Moving Lines most films hold); .xa (Maxis XA: no free encoder);
.dsm, .dsv, .dsa (DirectShow Media: no FFmpeg reader); VLC's .txd (game
textures), .xesc, .crf, .amrec, .vp6 and .m5p, which no reader names.
Left out of this group at first: Media Player Classic's .flic, FLIC
under a third name. FFmpeg's FLIC reader has no seek and no length, so
mpv guessed the length from the first frames (4 s for a 30 s film) and a
skip landed far off (5 s on from 3 s landed at 5 s), as it did in the
.fli and .flc films the app already offered. The player now counts a FLIC
film's frames for its length (`docs/seeking.md`), so .fli, .flc and .flic
films show their whole length and every skip lands; .flic is offered
since (below).

Added later on 17 December 2026: Media Player Classic's .flic, offered
(Open dialog, folder reading, "Open with" on Windows and Mac) with a
sample here: an Animator Pro FLIC (256 colours, 25 a second), written
byte by byte as the .flc one is. In Ubuntu 26.04 (FFmpeg 8.0.1, mpv
0.41) the sample plays to its end in the app. 30 s copies under the name
(one with an Animator .fli inside, one with an Animator Pro .flc) were
counted at 30 s each in the app; in the .flc one, paused at 3, 6, 20 and
27 s, Right and Left landed at 8, 1, 25 and 22 s, to the frame, and played
from 28 s it ran to its end and the folder's next film followed. The
Windows build's pinned libmpv on its own (a small libmpv program under
Wine, not the app) played the sample and both copies
to their end, its exact seeks landing; the Mac pins' FFmpeg 8.0, with the
app's patches and built on Linux, decoded every frame of each with no
error. Random bytes under the name open in neither engine. The name taken
out of the Open dialog's list failed `tst_playlist` and the installers'
check (`installer_file_types`); taken out of the installers' list or
`PLAYED_ON_BOTH`, it failed that check; the sample taken out failed the
offered types' count (`generate_clips.py --check-offered`). `tst_player`
`flicShowsItsLength` has a .flic row.

Added for the nineteenth group (18 December 2026): 11 more types offered
(Open dialog, folder reading, "Open with" on Windows and Mac), each with a
sample here. All are names other players and lists give formats the app
already played: mpv's own list of the types it opens on a Mac
(`TOOLS/osxbundle/mpv.app/Contents/Info.plist`: .rmd and .rmj, RealMedia; .hdv, HDV camcorders'
MPEG-2 in MPEG-TS; .263, raw H.263; freedesktop.org's MIME database names
.rmj too), DivX's players (.div: DivX in AVI), RealPlayer's and Nokia's
video tools (.m4e: MP4), MPC-BE's (.sfd: Sega's Sofdec, MPEG-1 system
streams with CRI's ADX sound, `src/apps/mplayerc/MediaFormats.cpp`),
Winamp's and KMPlayer's (.nsa: Nullsoft Streaming Audio, NSV with no
picture), Nero's and
some rippers' FLAC (.fla), VLC's AAC+ streams (.aacp: ADTS, which VLC's
`modules/demux/mpeg/es.c` opens as AAC by that name) and Windows Media Player's
DTS CDs' tracks (.dtswav: DTS packed in a WAV's 16-bit samples). FFmpeg
has no Sofdec or DTS-in-WAV muxer, so those two samples are written here:
an MPEG-1 system stream with Sofdec's private stream ("SofdecStream", as
FFmpeg's mpeg.c looks for it, to read stream C0 as ADX) and ADX packets
timed alongside the pictures; and 14-bit DTS frames, each padded to 2048
bytes so the stream fills 44.1 kHz stereo 16-bit PCM, as a DTS CD's does.
The NSV sample is MP3 in NSV chunks with a sync chunk each second and no
picture. In Ubuntu 26.04 (FFmpeg 8.0.1, mpv 0.41), each new sample plays
to its end in the app; with the app's sound off (`aid=no`) all 10 with
sound fail, and with its picture off (`vid=no`) all 6 videos; each cut to
half its length fails; random bytes under each of the eleven names play
nothing in mpv. 30 s copies of each played at their own speed in the
app, with the Right and Left keys moving 5 s forward and back and the
file playing on to its end; the raw .263's length, which FFmpeg doesn't
state, is counted from its pictures (30.04 s). The installed Windows app (with its pinned
libmpv) under Wine played each sample with its sound and picture, and the
30 s copies there with Right and Left landing 5 s on and back.

| Video | |
|---|---|
| RealMedia named .rmd (RealVideo 2, AC-3) | AVI named .div (DivX: MPEG-4 Part 2 DX50, MP3) |
| MP4 named .m4e (MPEG-4 Part 2, AAC) | MPEG-TS named .hdv (MPEG-2 1440x1080 shown 16:9, MPEG Layer II) |
| raw H.263 named .263 (CIF, 30 fps, no sound) | Sega Sofdec .sfd (MPEG-1, CRI ADX) |

| Audio-only | |
|---|---|
| RealMedia sound named .rmj (AC-3) | NSV with no picture, .nsa (MP3) |
| FLAC named .fla | ADTS AAC named .aacp |
| DTS in WAV, .dtswav | |

Four of the names are other programs' too: R Markdown's notebooks (.rmd),
NScripter's and ONScripter's game archives (.nsa), Adobe Flash's and
Animate's projects (.fla) and FontForge's fonts (.sfd). A folder lists an
.rmd only where RealMedia's header starts it (".RMF" or ".RMP" and two
zeros, or RealAudio 1.0's ".ra" FD, as FFmpeg's rmdec.c probes), an .nsa
only where NSV's does ("NSVf", or a stream's first sync chunk "NSVs", as
nsvdec.c probes), an .fla only where FLAC's does ("fLaC", or an ID3v2 tag
of version 2 to 4 before it), and an .sfd only where an MPEG pack header
does, as for .ps (`media::headProvesMedia()`). Game archives and Flash
projects pass 16 MB, so .nsa and .fla files are looked inside at any size;
notebooks and fonts are text and small. Picked by hand, such a file is
still tried. `tst_playlist` (`nineteenthGroupIsListedAndProvedByItsHead`)
and `app_others_files_folder`, whose folder now holds a notebook, a game
archive, a Flash project and a font, test it.

Not taken: .hm10 (raw HEVC: the app can't seek in raw H.264, H.265 or
H.266, by design); .261 (no player or list names it); .adp and .dtk
(Nintendo's GameCube ADPCM: FFmpeg's reader gives no times, as with .afc);
.rms, .rmx, .f4p and .m4p (DRM-locked); .rmm (RealPlayer's metafile, a
link list); .psp and .xl (other programs' files, with no mark of their
own); .pss (PlayStation 2 films: FFmpeg plays no sound from them); .dmskm
(its container is unknown); .tpr and .nsr (not media); .dvx (other
programs' files under the name).

Added for the twentieth group (18 December 2026): 9 more types offered
(Open dialog, folder reading, "Open with" on Windows and Mac), each with a
sample here. Seven are names MKVToolNix's mkvmerge takes formats the app
already played by (`mkvmerge --list-types`, MKVToolNix in Ubuntu 26.04):
.evob (HD DVD's MPEG program streams), .webmv and .webma (WebM, and WebM
sound), .eb3 (raw E-AC-3), .truehd and .true-hd (raw Dolby TrueHD) and
.dts-hd (raw DTS). One is freedesktop.org's shared MIME database's name
for Annodex (.anx, application/annodex: Ogg with a Skeleton and a CMML
text stream). One is a format of its own, through a reader both engines
already carry: SigmaTel's Motion Video (.smv, cheap MP3 and video
players' films: JPEG pictures, several to a JPEG, after a WAV of IMA
ADPCM, which FFmpeg's wavdec.c reads; multimedia.cx's SMV page has the
layout). FFmpeg has no SMV muxer, so that sample is written here, byte by
byte around FFmpeg's JPEGs and IMA ADPCM. The .anx sample is the .axv one
with a CMML stream added, which FFmpeg lists as a stream of no known kind
and mpv leaves alone. In Ubuntu 26.04 (FFmpeg 8.0.1, mpv 0.41), each new
sample plays to its end in the app; with the app's sound off (`aid=no`)
all 9 fail, and with its picture off (`vid=no`) all 4 videos;
each cut to half its length fails. 30 s copies of each played at their
own speed in the app, the Right and Left keys moving 5 s forward and back
(five Right, four Left, four Right from a pause) and the file playing on
to its end. In the .evob, as in the same file named .vob, a skip lands on
the next keyframe, 0.2 to 0.28 s past the time asked (FFmpeg finds the
keyframe after the target in a program stream; the app seeks again only
when that is over 0.3 s late, `docs/seeking.md`). The installed Windows app (with its
pinned libmpv) under Wine played each sample with its sound and picture,
and the 30 s copies there with Right and Left landing as in Ubuntu.
Raw TrueHD (.truehd, .true-hd, and .thd before them) has no length in it,
where FFmpeg guessed 2 to 5 s for a 30 s file: the app counts its access
units for its whole length (`medialength::countTrueHd`, `docs/seeking.md`).

| Video | |
|---|---|
| MPEG-2 program stream named .evob (MPEG-2, DTS) | WebM named .webmv (VP9, Opus) |
| Annodex .anx (Theora, Vorbis, with Skeleton and CMML streams) | SigmaTel Motion Video .smv (JPEG, 5 frames to a picture, IMA ADPCM) |

| Audio-only | |
|---|---|
| raw E-AC-3 named .eb3 (5.1) | raw Dolby TrueHD named .truehd |
| raw Dolby TrueHD named .true-hd | raw DTS named .dts-hd |
| WebM sound named .webma (Opus) | |

Two of the names are other programs' too: HotDocs' answer files and IBM
i2 Analyst's Notebook's charts are saved as .anx (both XML), NIST
Smokeview's fire simulations and NuSMV's models as .smv (both text). A
folder lists an .anx only where an Ogg page starts it ("OggS", version 0
and header flags of 7 or less, as FFmpeg's oggdec.c probes), and an .smv
only where a WAV does ("RIFF" with "WAVE" at byte 8, as wavdec.c probes:
an SMV's pictures follow its WAV) (`media::headProvesMedia()`). An
investigation's chart or a big simulation can pass 16 MB, so both are
looked inside at any size. Picked by hand, such a file is still tried.
`tst_playlist` (`twentiethGroupIsListedAndProvedByItsHead`) and
`app_others_files_folder`, whose folder now holds an answer file, a chart,
a Smokeview case and a NuSMV model, test it. The other seven names are
known as no other program's. A new name taken out of the Open dialog's list
(.smv) failed `tst_playlist` (`rarerFilesPeopleKeep`, whose rows hold all
nine) and the installers' check (`installer_file_types`); one taken out of
the installers' list (.true-hd) or `PLAYED_ON_BOTH` (.anx) failed that
check; a sample taken out (.eb3) failed the offered types' count
(`generate_clips.py --check-offered`). The .webmv and .webma names
join Matroska's for the player's own Matroska reading
(`tst_matroska_start`, `tst_container_crop`).

Not taken: .x264 and .x265 (mkvmerge's names for raw H.264 and HEVC: the
app can't seek in raw H.264, H.265 or H.266, by design); .thd+ac3
(TrueHD with AC-3 between its frames, as Blu-ray discs carry it: FFmpeg's
TrueHD reader stopped at 5 s of a 30 s file, "Invalid nonrestart_substr",
and read as AC-3 or E-AC-3 it played nothing). CMAF's .cmfv and .cmfa
are still in no list that could be read. (.cdg, CD+Graphics, was left out
of this group: listed alone, a karaoke folder would have played each song
twice, first as silent pictures, then as sound with no pictures. It is
offered since the pictures play with their song, below.)

Added on 18 December 2026, after the twentieth group: CD+Graphics (.cdg),
karaoke discs' pictures (the lyrics and screens, 300x216, no sound), as
rippers save each track:
the pictures and the song (usually an MP3) as two files of one name,
"MP3+G". FFmpeg's cdg.c reads them, by that name. A folder of such tracks,
or a track's two files dropped together, lists each track once, as its
pictures, and the app plays them with the song beside them as their
sound, so a skip moves both (`src/playlist/MediaFiles.h`,
`isKaraokePictures()`; `tst_playlist` `karaokeFolderListsEachTrackOnce`,
`tst_player` `karaokePicturesPlayWithTheirSong`, `tst_window_size`
`karaokeScreenKeepsTheSizeAndFitsWhole`, with the pair in
`tests/data/karaoke`). Pictures with no song beside them play silent, as
this sample does: they are what there is of that track. FFmpeg has no CD+G
muxer, so the sample is written here: 300 packets a second (a Memory
Preset each second, where a skip lands, a white border, the 16 colours,
then tile blocks spread over the screen). Zipped pairs (.zip holding the
.mp3 and .cdg, as some karaoke shops sell them) aren't opened.

| Video | |
|---|---|
| CD+Graphics .cdg (16 colours, written byte by byte) | |

Added for the twenty-first group (18 December 2026): 10 more types offered
(Open dialog, folder reading, "Open with" on Windows and Mac), each with a
sample here. Seven are names other players and lists give formats the app
already played: MPlayerX's list of the types it opens
(`MPlayerX/MPlayerX-Info.plist`: .mjp, raw Motion JPEG, opened as .mjpeg is
(`localstreams::isMotionJpegFileName()`); .mpg2, an MPEG-2 program stream),
IINA's (`iina/Info.plist`: .mpg3, MP3), Apple's own types on macOS
(public.mpeg: .m75, an MPEG-1 system stream; public.ulaw-audio: .ulw, Sun's
audio in µ-law), FFmpeg's name for IEC 61937 streams (.spdif: AC-3 in
S/PDIF bursts, as its spdif muxer writes and its spdif reader finds by
content) and VLC's list of sound names (`include/vlc_interface.h`: .amb,
Richard Dobson's ambisonic B-format WAV: WAVE_FORMAT_EXTENSIBLE with no
speaker mask and the ambisonic PCM subformat, which FFmpeg's riffdec.c
reads as PCM; four channels, W X Y Z). Three are game formats both engines
read and seek in: the Bitmap Brothers' JV films (.jv), Sega's Dreamcast
streams (.str, Yamaha AICA ADPCM) and Konami's XMD sound (.xmd). FFmpeg
has no muxer or encoder for those three, so their samples are written
here: the JV film as 8x8 blocks each filled with one colour of a 256-colour
picture (FFmpeg's test picture in RGB 3-3-2, its palette given with every
frame so a seek lands on a whole picture), with 8-bit sound beside each
frame; the Dreamcast stream as its 0x800-byte header ("Sega Stream" at
213) and blocks of each channel's 4-bit codes, chosen one at a time as
FFmpeg's adpcm_aica decoder will step through them; the XMD the same way,
21-byte blocks of two history samples, a scale and 30 codes, chosen as
FFmpeg's adpcm_xmd decoder predicts. Both decode as loud as the sine they
were made from (-21.8 LUFS). In Ubuntu 26.04 (FFmpeg 8.0.1,
mpv 0.41), each new sample plays to its end in the app; with the app's
sound off (`aid=no`) all 9 with sound fail, and with its picture off
(`vid=no`) all 4 videos; each cut to half its length fails; random bytes
under each of the ten names play nothing in mpv. 30 s copies of each
played at their own speed in the app, with the Right and Left keys moving
5 s forward and back and the file playing on to its end. The installed Windows app (with its pinned libmpv) under Wine played each sample with its sound and
picture, and the 30 s copies there with Right and Left landing 5 s on and
back.

| Video | |
|---|---|
| raw Motion JPEG named .mjp | MPEG-2 program stream named .mpg2 (AC-3) |
| MPEG-1 system stream named .m75 (MPEG Layer II) | Bitmap Brothers JV .jv (320x200, 8-bit PCM) |

| Audio-only | |
|---|---|
| MP3 named .mpg3 | Sun audio named .ulw (µ-law, 8 kHz) |
| S/PDIF stream .spdif (AC-3 in IEC 61937) | ambisonic B-format WAV .amb (4 channels) |
| Sega Dreamcast stream .str (AICA ADPCM) | Konami XMD .xmd (XMD ADPCM) |
| µ-law with no header named .ulw (8 kHz) | |

Five of the names are other programs' too: many programs keep their string
tables in .str files (text, or binary counts and strings), and PlayStation
films of CD sectors use it, which FFmpeg reads but no sample here proves;
synthesizers' preset banks and renderers' lighting caches are .amb,
plug-in packages (XML or INI text) .mjp, and games' data files and disc
images .xmd. And most .ulw files are µ-law sound with no header. A folder
lists an .str only where "Sega Stream" stands at byte 213, as FFmpeg's
dcstr.c probes, a .ulw only where Sun's ".snd" starts it, as au.c probes,
an .amb only where a WAV's header does ("RIFF" or "RIFX" and "WAVE", or
"RF64" or "BW64" with "WAVE" and "ds64", as wavdec.c probes), an .mjp
only where a JPEG's FF D8 FF does, and an .xmd only where "xmd", 1 or 2
channels, a rate and a size that aren't 0 do, as xmd.c probes
(`media::headProvesMedia()`), at any size: a game's string tables, a long
call recorded as raw µ-law, an ambisonic field recording and a camera's
Motion JPEG pass 16 MB. Picked by hand, such a file is still tried, and a
.ulw with no header plays as µ-law at 8 kHz, one channel, as telephones
and old Macs record it (FFmpeg can't find it by itself:
`localstreams::weaklyFoundFormat()`); the second .ulw sample is one. A
.ulw that starts with a header FFmpeg reads a rate from (Sun's audio, a
WAV, Wave64, AIFF-C, Core Audio or NIST SPHERE file holding µ-law) keeps
FFmpeg's own reader, and so its rate and channels.
`tst_playlist` (`twentyFirstGroupIsListedAndProvedByItsHead`) and
`app_others_files_folder`, whose folder now holds two string tables, a
headerless µ-law file and seven other programs' .amb, .mjp and .xmd
files, test it. `tst_player` (`rawMotionJpegPlaysEveryPicture`) plays raw
Motion JPEG named .mjp, (`weaklyFoundFormatsPlay`) a .ulw with no
header at its 8 kHz length, and (`ulawWithAHeaderNamedUlwKeepsItsRate`)
µ-law WAV, AIFF-C and Core Audio files named .ulw at their own rates.

Not taken: .rl2 (RL2 films: FFmpeg states no length and estimates one
from the sound's bitrate alone, so mpv showed 18 s for a 1 s film and
144 s for a 30 s one); .fwse (Capcom's MT Framework sound: mpv can't seek
in it); .iss (Funcom's sound: no seek); .tmv (8088flex films: after a
seek the times start again at 0); .dnxhd, .dnxhr and .vc2 (raw streams with
no times: no length, no seek); .dvb (other files under the name).

Added for the twenty-second group (18 December 2026): 10 more types offered
(Open dialog, folder reading, "Open with" on Windows and Mac), each with a
sample here, all formats both engines read and seek in. Films: DVD-flavoured
MPEG-2 program streams under the name FFmpeg's own dvd muxer writes them by
(.dvd, MPEG-2 with AC-3), Silicon Graphics' movies (.mv and .movie: version
2, raw ARGB pictures and 16-bit big-endian sound, FFmpeg's mvdec.c),
Simbiosis Interactive's IMAX game films (.imx: 320x160 at 256 colours with
8-bit sound, FFmpeg's imx.c) and Youku's downloads (.kux: an FLV after
Youku's own header, read by FFmpeg's flvdec.c from byte 0xE40000). Sound:
High Voltage Software's ALP under its other name (.pcm: IMA ADPCM, as
FFmpeg's alp muxer writes it with `-type pcm`; .tun is offered already),
Konami's MTAF (.mtaf), Computerized Speech Lab's speech files (.nsp:
"FORMDS16", then 16-bit PCM), Xilam's DERF (.adp: DPCM, the sound of
Xilam's games) and Ensoniq PARIS under its other name (.paf, as .fap,
here in its big-endian form, " paf"). FFmpeg has no muxer or encoder for
all but the first, .pcm and .paf, so their samples are written here
(offered_clips.py) around FFmpeg's own test picture and sine: the SGI movie
and IMAX film frame by frame (the IMAX film's picture as RGB 3-3-2 with its
palette before every frame, so a seek lands on a whole picture), the KUX by
moving FFmpeg's FLV to byte 0xE40000 and counting its data offset from the
start of the file, as flvdec.c reads it, and the MTAF and DERF sound by
choosing, sample by sample, the code whose decoding (as FFmpeg's adpcm.c
and dpcm.c decode it, from the same state) comes nearest the sine. Each
decodes as loud as the sine it was made from. Earlier groups left out SGI's
.movie ("neither engine reads"), and the types added later on 16 December
2026 Switch packages' .nsp, genealogy files' .paf and .kux (its
film 14 MB into the file, too big a sample): both engines read SGI's films, each of the other three is
listed now only where its first bytes prove it, and the .kux sample is
mostly zeros, which the clips' cache keeps small. In Ubuntu 26.04 (FFmpeg
8.0.1, mpv 0.41), each new sample plays to its end in the app; with the
app's sound off (`aid=no`) all 10 fail, and with its picture off
(`vid=no`) all 5 videos; each cut to half its length fails; random bytes
under each of the ten names play nothing in mpv. 30 s copies of each played at their own speed in the app, with the
Right and Left keys moving 5 s forward and back and the file playing on to
its end. The installed Windows app (with its pinned libmpv) under Wine played each sample
with its sound and picture, and the 30 s copies there with Right and Left
landing 5 s on and back.

| Video | |
|---|---|
| DVD-flavoured MPEG-2 program stream .dvd (AC-3) | Silicon Graphics movie .mv (raw ARGB, 16-bit PCM) |
| Silicon Graphics movie .movie (the same) | Simbiosis IMAX film .imx (256 colours, 8-bit PCM) |
| Youku download .kux (H.264, AAC in FLV) | |

| Audio-only | |
|---|---|
| High Voltage ALP .pcm (IMA ADPCM) | Konami MTAF .mtaf (MTAF ADPCM, 48 kHz) |
| Computerized Speech Lab .nsp (16-bit PCM, 16 kHz) | Xilam DERF .adp (DERF DPCM) |
| Ensoniq PARIS .paf (big-endian 16-bit PCM) | |

Eight of the names are other programs' too: Nintendo Switch's game
packages are .nsp, raw sound with no header (no rate to play it at) is
.pcm, GameCube's headerless ADPCM streams are .adp, Personal Ancestral
File's family trees .paf, and .dvd, .mv, .movie and .imx are short names
many programs' files take. A folder lists
such a file only where the media's first bytes start it, as FFmpeg probes
it (`media::headProvesMedia()`): a pack header's 00 00 01 BA with MPEG-2's
or MPEG-1's marker bits (.dvd, as .ps), "MOVI" and a version below 3 (.mv,
.movie), "IMAX", a frame count and a rate that aren't 0 and 02 01 (.imx),
"ALP ", a header of 8 or 12 bytes and "ADPCM" (.pcm), "FORMDS16" (.nsp),
"DERF" and 1 or 2 channels (.adp), "fap " with 1 or " paf" with 0 at
byte 8, a rate and a channel count (.paf), at any size: a Switch game is
gigabytes, an album of raw sound passes 16 MB, and a family tree can hold
its photos. Picked by hand, such a file is still tried.
`tst_playlist` (`twentySecondGroupIsListedAndProvedByItsHead`) and
`app_others_files_folder`, whose folder now holds ten other programs'
files under those names, test it. Each guard broken alone, and each name
taken out of the shared names, the names looked inside at any size or the
offered list, failed `tst_playlist`.

Tried and left out after the Windows build's run under Wine: Cryo's APC
(.apc), as mpv drops its first 0.37 s (two packets with no time) and
decodes the rest from the wrong ADPCM state, 19 dB too quiet, on both
engines; Beam Software's SIFF sound (.son), as the Windows build's newer
FFmpeg started it 2 s in and ended it with read errors, 4 s of a 6 s
sample (Ubuntu 26.04's played it whole). The .pcm (ALP) and .adp
(DERF) samples were held back from this group's first pull request, as the
sound after a skip in them was wrong (each sample is a change from the one
before, and FFmpeg starts that running sum from zero after a seek); they
came in with the fix, a seek that decodes them again from the file's start
(docs/seeking.md, "Sound stored as changes from one sample to the next"),
after which the sound after a skip matched FFmpeg's own decoding
(`skip_sound.py`).

Not taken: Maxis XA (.xa: after a seek back FFmpeg's xa.c keeps counting
from where it was and ends the sound early; the app's list ended there);
raw G.723.1 (.tco: still no length, as above); Psygnosis' YOP films (.yop:
after a seek FFmpeg's yop.c gives no times, and a third seek ended the
film); Gremlin's GDV films (.gdv: no seek); American Laser Games' MM
films (.mm: FFmpeg guesses 4.7 s for a 30 s film); ITU's G.729 bitstreams
(.bit: 2.5 s guessed for 30 s); EA's CDATA (.cdata: wrong times); Magic
Lantern's MLV (.mlv: the sound's times are wrong, and cameras write 14-bit
lossless pictures); RED's R3D (.r3d: FFmpeg seeks to a byte numbered as a
frame); BFI films (.bfi: times broken by a seek); Amiga CDXL under its
other name (.xl: FFmpeg's reader refuses every seek); IFF ANIM, DFA,
id's CIN, VMD, Bethesda VID and Delphine's CIN (no seek or no length).

Added for the twenty-third group (18 December 2026): 10 more types offered
(Open dialog, folder reading, "Open with" on Windows and Mac), each with a
sample here, all names other players and systems give formats the app
already played. QuickTime Player's and Windows Media Player's (.m1s, .mpm:
"MPEG video/audio stream") and Android's (`android.mime.types`: .mpv1 and
.mp1v, with its .mpv2 and .mp2v) names for MPEG-1: the .mpv1 sample is
MPEG-1 video alone, as the .mpv2 one is MPEG-2's, the others system
streams; Apple's name for 3GPP (.sdv, in its public.3gpp type), GOM
Player's and PotPlayer's for MP4 (.lmp4), K-Lite's and Media Player
Classic's for MPEG-TS (.tps); and three sound names of Apple's: Voice
Memos' QuickTime audio (.qta, iOS 26 on), and QuickTime's and iTunes'
names for AIFF (.cdda, an audio CD's track) and MP3 (.swa). A .qta from
Voice Memos holds a stereo AAC track and a spatial track in Apple's APAC
that neither engine decodes (and two timed-metadata tracks): the app
plays the AAC track. FFmpeg can write neither APAC nor those metadata
tracks, so the sample is FFmpeg's QuickTime file with a stereo AAC track
and a 4-channel one whose sample entry is then renamed APAC and its AAC
description made a "free" box (`wrap_qta()`): FFmpeg 8.0.1 then shows the
second track as "apac", 4.0, with no decoder, as it shows a real one. In
Ubuntu 26.04 (FFmpeg 8.0.1, mpv 0.41), each new sample plays to its end
in the app; with the app's sound off (`aid=no`) all 9 with sound fail (the
.mpv1 one has none), and with its picture off (`vid=no`) all 7 videos; each
cut to half its length fails. 30 s copies of each played at their own
speed in the app, the Right and Left keys moving 5 s forward and back
(4.88 to 4.99 s, -5.0 to -5.11 s) and the file playing on to its end; the
sound recorded from the app (PulseAudio) has the same level in the second
after each key as in the second before it, within 0.35 dB, and no DC
offset (at most 0.0001). The installed Windows app (with its pinned libmpv) under Wine
played each sample with its sound and picture, and the 30 s copies there
with Right and Left landing 5 s on and back (.tps as .ts does: the first
look lands on the next key frame, 20 s, and the app's second seek brings
it to 12 s, as asked); each second of the videos' sound there, the
skips' included, at the same level (within 0.11 dB) with no DC offset,
and the sound samples, started 13.5 s in, at the level they have when
played from the start (within 0.04 dB), with no DC offset.

| Video | |
|---|---|
| MPEG-1 system stream named .m1s (MPEG Layer II) | MPEG-1 system stream named .mpm (MPEG Layer II) |
| raw MPEG-1 video named .mpv1 | MPEG-1 system stream named .mp1v (MPEG Layer II) |
| 3GPP named .sdv (H.263, AAC mono) | MP4 named .lmp4 (H.264, AAC) |
| MPEG-TS named .tps (H.264, AAC) | |

| Audio-only | |
|---|---|
| QuickTime audio .qta (AAC, beside an APAC track) | AIFF named .cdda |
| MP3 named .swa | |

Eight of the names are other programs' too: Mach3's and Mach4's CNC
macros are .m1s (text); Max Payne's mod packages (tens of megabytes,
starting "RAS") and a Motorola browser's documents are .mpm; LibreOffice's
gallery views (OLE2 files) are .sdv; Clarion's TopSpeed databases (up to
gigabytes, "tOpS" at byte 14), Topcon GNSS receivers' logs, TexturePacker's
projects and Tinn-R's scripts are .tps; a disc tool (UltraISO) registers
.cdda, and may save a CD track there as raw CD audio with no header; a
driver installer (DriverPack) registers .lmp4; a "qtar" archive (tar) is
.qta; and ACDSee, Scrapbook Factory and a GPS guidance program (SATLOC
FreeTrac) register .swa. Most .m1s files, two in five .sdv files, one in
ten .qta files and one in seven .swa files that filext.com has seen are of
no format it knows, and some of those .sdv files run to hundreds of
megabytes. A folder lists an .m1s or .mpm only where an MPEG pack header
with MPEG-1's or MPEG-2's marker bits, or MPEG video's sequence header (00
00 01 B3), starts it, an .sdv, .lmp4 or .qta only where "ftyp" stands at
byte 4 with a brand that isn't a photo's, a .tps only where three MPEG-TS
packets' sync bytes stand 188 or 192 bytes apart, a .cdda only where
"FORM" and "AIFF" or "AIFC" start it, and an .swa only where an ID3v2 tag
or two MP3 frames alike, one where the other ends, start it, or Director's
Shockwave Audio head (00 00 01 40 00 00 00 03) with such frames after it
(`media::headProvesMedia()`), all eight at any size, as those programs'
files can pass 16 MB (`lookedInsideAtAnySize()`). Picked by hand, such a
file is still tried. Shockwave Audio, MP3 behind Director's head, plays
as MP3: FFmpeg finds the frames after the head. Only the first 1468 bytes
are read, so a Shockwave Audio file whose head runs past about 1460 bytes
is left out of a folder; opened by hand, it plays. `tst_playlist`
(`twentyThirdGroupIsListedAndProvedByItsHead`) writes each of those
programs' files, small and 25 to 40 MB, and `app_others_files_folder`,
whose folder now holds a Mach3 macro as .m1s, a web page and Max Payne
mods (one of 25 MB) as .mpm, LibreOffice's settings and a gallery view as
.sdv, an R script, a TopSpeed database, a 40 MB TopSpeed database, a
receiver's log and a TexturePacker project as .tps, raw CD audio (one of
40 MB) as .cdda, tar archives (one of 20 MB) as .qta, and Director's head
with no MP3 after it and other programs' binary files (one of 20 MB) as
.swa, test it: without each name's guard or its reading at any size, one
of them fails.

Tried and left out: Magic Lantern's raw video (.mlv, from Canon cameras).
FFmpeg reads its 14-bit raw pictures and seeks in them, but with sound
its reader gives the sound's times as frame counts, and after a start
5 s in mpv wrote no sound at all. Also not taken: .vc1 (no encoder for a
sample), .m4s (an MP4 segment, not a file to play alone), .glv (a
camera's low-resolution copy, as .lrv), and .ts4, .kmv, .blv, .amc and
.dpg (no player's list found that offers them, or their format not
known for sure).

The playlists and CUE sheets the dialog also takes (.m3u .m3u8 .pls
.cue) are files that name media, not media: `tst_playlist` reads them; this
check plays one CUE sheet (an album ripped to one FLAC), not the playlists.

Not covered, because FFmpeg can't make them (no encoder) and no sample
files from other people's sites are used: WMV 9 / VC-1, RealVideo 3/4
(.rmvb) and Cook audio, Musepack SV7, HE-AAC and
xHE-AAC (Ubuntu's AAC encoders make plain AAC only), WMA
Pro/Lossless/Voice, image subtitles (PGS, VobSub), DTS-HD MA, TrueHD's and
E-AC-3's Atmos parts (their core plays, as Dolby TrueHD 7.1 and E-AC-3 5.1
above), AC-4 and MPEG-H 3D Audio (no shipped FFmpeg decodes them). Also not
covered: long files and seeking. libmpv decodes
most of these; they are not tested here. MIDI needs a synthesizer, which
libmpv doesn't have: the app plays MIDI notes with its own
(src/player/MidiStream.h, TinySoundFont with the TimGM6mb instruments).

## Run it yourself

```sh
python3 tests/formats/generate_clips.py --check-encoders      # does this ffmpeg have every encoder?
python3 tests/formats/generate_clips.py /tmp/clips            # needs ffmpeg
#   --offered: every offered type too (needs sox and mpcenc: Ubuntu's sox,
#   musepack-tools); --jobs 4: four clips at a time
#   macOS: Homebrew's plain ffmpeg has no Vorbis, Theora or Speex encoder;
#   use ffmpeg-full:  --ffmpeg "$(brew --prefix ffmpeg-full)/bin/ffmpeg"
#   (scripts/local/build-macos.sh finds, installs or builds one by itself)
#   Windows: winget's Gyan.FFmpeg has them all; scripts/local/build-windows.ps1
#   uses the first FFmpeg that passes this check (VP_FFMPEG, the PATH, winget's)
#   and stops with the fix if none does
pip install pillow
python3 tests/formats/play_clips.py --app build/bin/VideoPlayer \
    --clips /tmp/clips --out /tmp/results --label "my machine"
#   macOS:   --app build/bin/VideoPlayer.app/Contents/MacOS/VideoPlayer
#   Windows: --app build\bin\VideoPlayer.exe   (Qt's bin folder on PATH)
#   Linux without a display: xvfb-run -a python3 ... --mpv-option gpu-dumb-mode=yes
```

`--only mp4_h264_aac,audio_flac` plays just those; `--screen-grab` also saves a
picture of the whole screen per video clip.

## Notes on the method

- The window check was proven by breaking the app on purpose: with the
  video widget changed to draw nothing (it only clears to black), all 33
  video clips fail with "app window shows a black or blank picture", and the
  audio-only clips still pass. Ignoring rotation or pixel aspect ratio fails
  the rotated and DVD clips on shape.
- With `ao=null` and mpv's default 0.4 s of audio buffering, mpv reports the
  end of an audio file while its last 0.4 s is still queued; the app then
  quits, so the last position seen is short of the end. The script shrinks
  the buffers (`ao-null-buffer`, `audio-buffer`, with 64-sample bursts so an
  8 kHz file is not cut) and counts mpv's own end-of-file report as proof of
  reaching the end, when the playing time until its next answer (or the
  app's quit, if none came) also covers 75% of the clip. This is a
  test-only effect: in normal use mpv plays out the buffer. With large
  audio blocks (WavPack's are 0.5 s) the last position
  seen stays near a quarter of a 1 s clip, so the end-of-file report decides;
  the script keeps the events mpv sent before the app closed the connection,
  even those behind the last reply. `force_end_race.py` forces that race
  (no pause between requests) and, with `--mpv-option length=0.4`, a player
  that stops early but still reports the end: the first must pass, the
  second fail, on audio and on video clips.
- The CI machine has no GPU: Linux uses Mesa's software OpenGL on Xvfb,
  where mpv's full renderer draws some clips black or only partly though
  they decode fine, so the CI run uses mpv's `gpu-dumb-mode=yes`, which draws
  them correctly. A real GPU is not tested on CI.
- Earlier runs on GitHub's macOS and Windows machines, which this repository
  no longer uses, found the same on the Mac VM ("Apple Software Renderer":
  VP8, MJPEG and Sorenson black or partly drawn without `gpu-dumb-mode`), and
  that the Windows VM's Qt fell back to its Mesa software OpenGL
  (`opengl32sw.dll`), where the full renderer worked. They also found ProRes
  slow on the Mac VM: with `hwdec=auto-safe`, mpv first tried Apple's
  VideoToolbox, which failed there ("output image buffer is null: -19092")
  before decoding in software, so a 1 s clip took about 30 s (about 3 s with
  `hwdec=no`). Real Macs normally decode ProRes in VideoToolbox; run the test
  on your own Mac to see (see "Run it yourself").
- `QT_QPA_PLATFORM=offscreen` isn't used: with Ubuntu 24.04's Qt 6.4 the app
  crashes there (its OpenGL video widget gets no context, then Qt's repaint
  crashes). The tests use a real or virtual display.
- The app is started with `QT_FORCE_STDERR_LOGGING=1`: otherwise a Windows
  GUI program sends its messages to the debugger, and Qt on macOS can send
  them to the system log, so the per-clip logs (and the checks that read
  the app's messages) would be empty there. The checks compare only the
  file's name in the app's messages, since Qt writes paths with / on every
  system.
