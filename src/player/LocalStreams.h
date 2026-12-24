#pragma once

#include "player/AmbisonicSound.h"
#include "player/ContainerCrop.h"
#include "player/IamfMix.h"

#include <QByteArray>
#include <QSet>
#include <QString>

#include <functional>
#include <memory>
#include <thread>

class QFile;
struct mpv_handle;

/// The app's own streams that some local files are read through so that
/// they play right: ADPCM WAVs whose header misstates their bytes per
/// second ("vpwav://", WavHeaderFix.h), Olympus dictation, read straight
/// through, held whole, and if padded past its last frame read up to that
/// frame ("vpdss://", DssEnd.h), RealMedia
/// videos whose RealAudio 14.4 sound FFmpeg stamped 0:00 ("vpra144://", Ra144TimeFix.h), and
/// RealAudio's old format, read with no seek ("vpra1://", RealAudio1.h), and
/// Matroska files still being written, read a whole cluster at a time
/// ("vpgrowmkv://", GrowingMatroska.h). And RealMedia files with no index,
/// those included, are read whole ahead of play, for skips to land
/// (Route::readWhole, RealMediaIndex.h). And MP4,
/// QuickTime and Matroska files whose container says to show only a part
/// of the picture show that part alone (Route::crop, ContainerCrop.h), and
/// VR videos show one eye's view, flat (Route::vr, VrView.h). And
/// Matroska files whose first frames come before their first cluster's time
/// start at 0 (Route::mkvStartAtZero, MatroskaStart.h). And raw Dirac
/// video plays frame by frame at the rate its header states, its times
/// ignored (Route::ignoreTimes, rawDiracFrameRate()). And chained Ogg
/// files are read straight through, held whole (isChainedOgg(),
/// Route::holdAll). And MPEG-TS files joined from pieces whose clocks start
/// again part-way have their times moved to run on ("vpts://", TsJoins.h).
/// And TiVo recordings whose clock rolls over part-way, the same
/// ("vpty://", TiVoClock.h).
/// And PlayStation 2 music (.ss2), which FFmpeg can't seek in, and Xbox
/// and PC games' xWMA sound and Westwood's .aud, whose start FFmpeg's seek
/// to it misses, are read straight through, held whole (isPs2Stream(),
/// isXwma(), isWestwoodAud(), Route::holdAll), as is FLAC whose frames are
/// too big for FFmpeg to seek in (isFlacOfBigFrames()). And the films FFmpeg can't find a place in (MythTV's
/// .nuv, Nintendo's .thp and Nullsoft's .nsv) are read straight through
/// and held whole the same way (isUnindexedFilm()); security cameras' .dav
/// is read as it is, ahead into mpv's cache (isDahuaExport()), and so is
/// Musepack SV8, held whole (isMusepackFileName()).
/// And Amiga IFF sound is read as an AIFF ("vpiff://", AmigaSound.h).
/// And 360 films whose sound turns with the view are read with other words
/// for what its channels are, so that mpv takes them ("vpambi://",
/// AmbisonicSound.h).
/// And karaoke pictures (.cdg) play with the song beside them as their
/// sound (Route::song).
///
/// Which files go through one is decided on a thread of its own (OnLoad),
/// never on the window's: reading a header can wait, as on a stalled
/// network drive. The player hands mpv every file by its path, and mpv
/// still reports it by that name. And on Windows the streams open a file
/// the way mpv opens files (openToRead()), so that it can still be renamed,
/// moved or deleted while it plays.
namespace localstreams {

/// How mpv is to open a local file.
struct Route {
    QString url;              ///< the stream to read it through; empty: as it is
    bool readWhole = false;   ///< read it to its end ahead of play, seek among what was read
    /// FFmpeg's reader to open it with (mpv's demuxer-lavf-format); empty:
    /// FFmpeg's own guess. "mjpeg" for raw Motion JPEG (isRawMotionJpeg()).
    QString lavfFormat;
    /// Options for that reader, in mpv's words (its demuxer-lavf-o:
    /// "sample_rate=8000"); empty: none. Raw µ-law (.ulw with no header,
    /// weaklyFoundFormat()) is read at 8 kHz.
    QByteArray lavfOptions;
    /// The part of the picture its container says to show (ContainerCrop.h);
    /// invalid: all of it, or as mpv reads it itself.
    containercrop::Crop crop;
    /// Nothing in it plays, as all of it is copy-protected
    /// (containercrop::Header::copyProtected): not opened at all, so that it
    /// fails at once, with that reason (MpvPlayer::describeLoadError()),
    /// where mpv would show grey pictures and no sound to its end.
    bool copyProtected = false;
    /// A VR picture, shown as one flat view (VrView.h): how its container
    /// or its name says it is laid out; None for any other picture. Looked
    /// for where the crop is.
    vrview::Layout vr;
    /// The frames the flat view is made from: as they leave the crop.
    QSize vrFrame;
    /// Start it at 0, not where mpv reads its start from its first cluster
    /// (mpv's demuxer-mkv-probe-start-time off): a Matroska file whose first
    /// frames are shown before that (MatroskaStart.h).
    bool mkvStartAtZero = false;
    /// Have FFmpeg's reader read on to where its first picture or sound is
    /// as it opens (mpv's demuxer-lavf-probe-info), for mpv to start there,
    /// at 0:00: an MP4 or QuickTime clip with nothing at its start
    /// (containercrop::Header::startsAt). Without that, mpv showed the wait
    /// before it ("0:02" at its start), its length grew as it played, and a
    /// click on the bar landed that much early.
    bool findStart = false;
    /// Read this Matroska file with FFmpeg's reader (mpv's demuxer=lavf),
    /// with findStart: mpv's own ends its clusters too early
    /// (mkvstart::Look::sizesMisread).
    bool matroskaByLavf = false;
    /// Play its frames one after another at `frameRate` a second, the
    /// times stamped on them ignored (mpv's correct-pts off): raw Dirac
    /// (isRawDirac()), whose times FFmpeg gets wrong.
    bool ignoreTimes = false;
    /// The frames a second to play it at (mpv's container-fps-override);
    /// 0: as mpv reads it.
    double frameRate = 0;
    /// Hold all of it that has been read, up to kHoldAllBytes, not mpv's
    /// usual 150 MB ahead and 50 MB behind (with readWhole): a file read
    /// through a stream that can't seek, whose every part must stay in
    /// mpv's cache for a seek back to land there (isChainedOgg(),
    /// isPs2Stream(), isXwma(), isWestwoodAud(), and Olympus dictation,
    /// DssEnd.h).
    bool holdAll = false;
    /// With holdAll: how much mpv holds ahead and behind, in mpv's words
    /// ("96MiB"), in place of kHoldAllBytes and kHoldAllBackBytes; empty:
    /// those. Olympus dictation holds less (kDictationHoldBytes).
    QByteArray holdBytes;
    QByteArray holdBackBytes;
    /// mpv's stream-buffer-size for it, in mpv's words ("1MiB"); empty:
    /// mpv's own (128 KiB). mpv's stream that can't seek goes back only
    /// within half of it: a TiVo recording's reader goes back 384 KB
    /// (isTiVoRecording(), kTiVoStreamBuffer).
    QByteArray streamBuffer;
    /// IAMF surround sound: its sub-streams' channels, joined back into
    /// one sound as the file's tracks are chosen (IamfMix.h; OnLoad, mpv's
    /// "on_preloaded" hook). Looked for only where mpv shows the sound split
    /// among tracks; empty otherwise.
    iamfmix::Layout iamf;
    /// Sound that turns with the view, made ordinary stereo as the file's
    /// tracks are chosen (AmbisonicSound.h). Empty for any other file.
    ambisonic::Sound ambisonic;
    /// Read far ahead, as mpv does of itself for a file on a network drive
    /// (its cache=auto), but not for one it reads through the app's stream:
    /// it held 1 s of such a film, and stood still at every short stall.
    bool readAhead = false;
    /// Show the pictures by their own times, not held to the sound's
    /// (mpv's video-sync=desync): a Vivo film (isVivo()), whose sound has
    /// no times.
    bool picturesOwnClock = false;
    /// Read by mpv's own reader of raw pictures (its demuxer "rawvideo"),
    /// not FFmpeg's, with this layout: Adobe's Filmstrip (filmstripOf()),
    /// whose pictures FFmpeg's reader loses the times of. Invalid (no
    /// width): read as mpv reads it.
    struct RawPictures {
        int width = 0;
        int height = 0;
        int rate = 0;              ///< pictures a second
        qint64 pictureBytes = 0;   ///< from one picture's start to the next's
        bool isValid() const { return width > 0 && height > 0 && rate > 0 && pictureBytes > 0; }
    } rawPictures;
    /// Karaoke pictures (CD+G, .cdg: media::isKaraokePictures()): the song
    /// beside them (media::karaokeSongBeside()), played as their sound
    /// (mpv's audio-files, for this file only), so the track's pictures
    /// and song play, pause and skip as one. Empty: none, the pictures
    /// play silent.
    QString song;
};

/// How much of a file mpv holds with Route::holdAll: up to 512 MiB of what
/// is still to play (demuxer-max-bytes), and of what has played 128 MiB,
/// and as much more as is not taken up ahead (demuxer-max-back-bytes, with
/// demuxer-donate-buffer): 640 MiB at most in all, and only as much as the
/// file needs. mpv keeps about 500 bytes of its own beside each packet (a
/// Vorbis packet is about 23 ms, an Opus one 20 ms), so an hour of sound
/// takes about 120 MB, whatever its bit rate: 2 hours of Vorbis at
/// 128 kbit/s (a 74 MB file) took 240 MB in mpv's cache, the player 322 MB
/// in all; of Opus at 96 kbit/s (58 MB), 249 MB (Ubuntu's mpv 0.37, 14
/// December 2026). So all of a recording of up to about 4 hours is held.
/// In a longer one, a seek to a place mpv doesn't hold goes all the same:
/// mpv steps on to it, or opens the file again from its start out of
/// sight (MpvPlayer::startReach()).
constexpr char kHoldAllBytes[] = "512MiB";
constexpr char kHoldAllBackBytes[] = "128MiB";

/// What Olympus dictation is held with (DssEnd.h): 96 MiB ahead and 32
/// behind, 128 MiB at most in all. mpv keeps about 24 KB a second of SP
/// (500 bytes beside each frame of 24 ms), so all of an hour of SP is held,
/// as with kHoldAllBytes (an hour's 6 MB file took 102 MB in all, mpv
/// 0.37), and of a longer one about an hour and a half at a time. A seek
/// elsewhere goes all the same (MpvPlayer::startReach()). Held whole up to
/// kHoldAllBytes, an 8-hour SP recording took 580 to 720 MB; held so, 116
/// to 152 MB, and a seek anywhere in it landed in 0.8 s at most, one back
/// to its start in 0.26 s (mpv 0.37, 4 cores). Its 8-hour LP, 540 MB, and
/// 110 to 190 MB.
constexpr char kDictationHoldBytes[] = "96MiB";
constexpr char kDictationHoldBackBytes[] = "32MiB";

/// The most of a Dahua export that is read whole ahead into mpv's cache
/// (isDahuaExport()): 128 MiB, 85 s at 12 Mbit/s, and 4 to 9 minutes at a
/// camera's usual 2 to 4. mpv's usual hold ahead (demuxer-max-bytes, 150
/// MiB) holds all of it, and it takes no more memory than its own size.
constexpr qint64 kDahuaWholeBytes = qint64(128) << 20;

/// For tests: the most of a Dahua export that is read whole, in place of
/// kDahuaWholeBytes; 0 puts that back.
void setDahuaWholeForTests(qint64 bytes);

/// For tests: what Olympus dictation is held with, in place of
/// kDictationHoldBytes and kDictationHoldBackBytes, so that a short
/// recording is longer than what mpv holds of it; empty puts those back.
void setDictationHoldForTests(const QByteArray &ahead, const QByteArray &back);

/// For tests: what a TiVo recording is held with (isTiVoRecording()), in
/// place of kHoldAllBytes and kHoldAllBackBytes, so that a short recording
/// is longer than what mpv holds of it; empty puts those back.
void setTiVoHoldForTests(const QByteArray &ahead, const QByteArray &back);

/// Whether `path` is named as a raw IAMF file (.iamf: Immersive Audio Model
/// and Formats, the sound of AV1 streaming, outside an MP4). FFmpeg reads
/// it with no times and can't seek in it, and mpv's seek to the start, as it
/// turns the sound on (RealAudio1.h), landed past the file's end: it ended
/// at once with nothing heard, on mpv 0.41 with FFmpeg 8. Such a file goes
/// through the stream that reads a file as it is and can't seek
/// (RealAudio1.h), and plays whole. (mpv 0.42 and later, the Mac's and the
/// Windows build's, play IAMF only with its tracks shown: MpvPlayer.cpp,
/// show-dependent-tracks.)
bool isIamfFileName(const QString &path);

/// Whether `path` is named as Ogg sound: .ogg, .oga, .opus, .spx or .axa
/// (Annodex's sound, Ogg with a Skeleton stream).
bool isOggSoundFileName(const QString &path);

/// The length of the Ogg page (RFC 3533 6) whose header starts at `at` of
/// `bytes`, or 0 if no page header is there.
int oggPageLength(const QByteArray &bytes, qsizetype at);

/// Whether the file at `path` is a chained Ogg file: streams one after
/// another, each starting when the last ends, as internet radio recordings
/// are (each song a Vorbis or Opus stream of its own, with its own title),
/// and as files joined end to end are. FFmpeg plays such a file through,
/// but once it has seeked in it (mpv seeks to the start as it turns the
/// sound on), it can't read past the first stream: the file ended after
/// its first song, on mpv 0.41 with FFmpeg 8.0 ("ogg: Codec not found").
/// So such a file is read straight through, by the stream that can't seek
/// (RealAudio1.h, linearStreamUrl()), and held whole by mpv (readWhole,
/// holdAll), which plays every stream and seeks among what it holds: all of
/// a recording of up to about 4 hours (kHoldAllBytes). With mpv's usual
/// cache, 150 MB ahead and 50 MB behind, it held about an hour and a half:
/// the length stopped there at first, and a seek back to the start of a
/// longer one did nothing. In a longer file than kHoldAllBytes holds, a seek
/// back to before what mpv still holds opens it again from its start, out
/// of sight (MpvPlayer::startReach()).
/// Told by its last page: a stream other than the one the file starts with.
/// A file that starts with more than one stream (a film: picture and sound)
/// is no such file: FFmpeg plays no stream after the first of a film's
/// either way (it changes a stream for another only where it is the
/// file's only one), so it keeps its seek. A file whose last stream is
/// its first again (A, B, then A once more) is not told either. Reads its
/// first 64 KB and its last 66 KB.
bool isChainedOgg(const QString &path);

/// Whether `path` is named as raw Motion JPEG: .mjpeg or .mjpg, as webcams,
/// IP cameras and old digital cameras save it, or .mjp, MPlayerX's name.
bool isMotionJpegFileName(const QString &path);

/// Whether the file at `path` is raw Motion JPEG: JPEG pictures one after
/// another, with nothing around them (it starts with a JPEG picture's
/// first bytes, FF D8 FF). FFmpeg takes such a file for a single JPEG
/// picture ("jpeg_pipe", one of its image readers) when its pictures are
/// over about 2 KB, and finds no format at all in smaller ones. Ubuntu's
/// mpv 0.37 still plays every picture of a "jpeg_pipe" file; a newer mpv
/// (the Windows build's libmpv, and the Mac's 0.42) shows its first picture
/// alone, and the video ends there. Read with FFmpeg's raw Motion JPEG
/// reader ("mjpeg"), each picture is a frame at 25 a second, on every mpv.
/// An AVI, QuickTime or multipart (camera stream) file named .mjpeg starts
/// otherwise and keeps FFmpeg's own guess. Reads the file's first bytes.
bool isRawMotionJpeg(const QString &path);

/// FFmpeg's reader for a file of a format FFmpeg is too unsure of to
/// name by itself, or "" for any other. FFmpeg finds both by their first
/// bytes, but gives each a score of 25, one short of what mpv takes a
/// guess at (26): mpv then opened neither ("unrecognized file format"), on
/// every engine the app ships. So the reader is named by the file's name
/// and first bytes together:
///   - .avr, starting "2BIT": Audio Visual Research sound (Atari and Mac
///     samplers), FFmpeg's "avr";
///   - .vdr, starting with an MPEG video or sound packet (00 00 01, then
///     E0-EF, C0-DF or BD): a Linux VDR recording, MPEG-2 packets one after
///     another with none of a program stream's pack headers, FFmpeg's
///     "mpeg" (its program stream reader, which reads them);
///   - .ulw starting with none of the headers that FFmpeg finds and reads
///     a rate from (".snd": Sun's audio; "RIFF", "RIFX", "RF64", "BW64":
///     WAV; "riff": Wave64; "FORM": AIFF-C; "caff": Core Audio; "NIST":
///     NIST SPHERE): µ-law with no header, as Apple's and telephone
///     systems' .ulw sound is, which FFmpeg can't find at all, its
///     "mulaw", read at 8 kHz, one channel (Route::lavfOptions). Any bytes
///     play so: a folder lists a .ulw only where ".snd" starts it
///     (media::headProvesMedia()), so only one picked by hand, or opened
///     with the app, is read so;
///   - .sbc and .msbc, starting with a whole SBC or mSBC frame (9C, or
///     AD 00 00) and the next frame's header, or the file's end: Bluetooth
///     sound as captured, FFmpeg's "sbc". FFmpeg finds that reader by the
///     name alone, which mpv doesn't give it, so mpv took a guess at the
///     bytes: SBC of 4 subbands and 4 blocks at a bitpool of 20 (BlueZ's
///     sbcenc -s 4 -B 4 -b 20) is 18-byte frames, as AMR-NB's of its mode
///     3, and each frame's 9C reads as that mode's header. mpv then played
///     it as AMR-NB, 30 s as 20 minutes of noise (mpv 0.37 and 0.41 on
///     Linux, and the Windows build's engine, 18 December 2026).
/// Reads the file's first 4 bytes (SBC: up to 1,100), and only for those
/// names.
QString weaklyFoundFormat(const QString &path);

/// Whether `path` is named as raw Dirac video (.drc: Dirac or SMPTE VC-2
/// pictures one after another, with nothing around them, as the BBC's
/// Dirac tools and FFmpeg's VC-2 encoder write them).
bool isRawDiracFileName(const QString &path);

/// Whether the file at `path` is raw Dirac: it starts with a Dirac parse
/// unit ("BBCD"), as FFmpeg reads it as raw Dirac. FFmpeg stamps each of
/// its pictures with the picture's number, but counts them in
/// 1/1,200,000 s (its raw video reader's clock), so every picture falls
/// within the first 0.1 ms: mpv dropped them all and ended the file at
/// once, on every mpv the app ships (11 December 2026). Played with
/// those times ignored, one picture after another at the rate the
/// header states (rawDiracFrameRate()), it plays whole on every mpv.
/// Like the other raw streams, it has no length and no seek
/// (MediaLength.h). Reads the file's first bytes; `frameRate`, if
/// given, gets the header's rate, or 0 if it can't be read.
bool isRawDirac(const QString &path, double *frameRate = nullptr);

/// The frames a second that a raw Dirac stream's sequence header states
/// (Dirac specification 2.2.3, section 10: the base video format's rate,
/// or the one the header sets), from the stream's first bytes `head`.
/// 0 if `head` holds no sequence header that can be read, or its rate is
/// not one a video can have.
double rawDiracFrameRate(const QByteArray &head);

/// Whether the file at `path` is an id RoQ file (.roq, the game video
/// format) with sound alone: its first chunks are all sound, with no
/// picture. FFmpeg can't seek in RoQ, and a newer mpv than Ubuntu's 0.37
/// (the Windows build's libmpv, and the Mac's 0.42) seeks to the start as
/// it turns a file's sound on, unless the file has a picture: the seek
/// failed and dropped what FFmpeg had read to tell the format, the first
/// sound chunk (0.27 s of a 4 s file and of a 60 s one). Such a file goes
/// through the stream that reads a file as it is and can't seek
/// (RealAudio1.h), and plays whole on every mpv. Reads its first chunks.
bool isSoundOnlyRoq(const QString &path);

/// Whether `path` is named as a Vivo film (VivoActive's web films of
/// 1996-1998): .viv or .vivo.
bool isVivoFileName(const QString &path);

/// Whether the file at `path` is a Vivo film as FFmpeg's reader tells one
/// (libavformat/vivo.c, vivo_probe()): a text packet first, type 0 and
/// sequence 0, of 21 to 1024 bytes, that starts "\r\nVersion:Vivo/" and
/// a version of 0 to 2. Reads the file's first 19 bytes.
///
/// That reader has no seek of its own, and FFmpeg's generic seek lands
/// past a packet's header while the reader keeps the next header's type:
/// it then reads picture bytes as headers ("vivo: unknown packet type")
/// and stops. Yet mpv called the file seekable, and one press of the right
/// arrow, or a click on the bar, ended the film at once (FFmpeg 6.1 to 8.0
/// and master alike); and a newer mpv than 0.37 (Ubuntu 26.04's 0.41, the
/// Windows and Mac builds' libmpv) seeks to the start as it turns a
/// track on or off, which ended a film played as sound alone at once. So
/// such a file goes through the stream that reads a file as it is and
/// can't seek (RealAudio1.h): mpv seeks in it no more, nor does the app
/// (MpvPlayer::canSeek()). And its sound (G.723.1, or Siren in version 2)
/// has no times: mpv held each picture back to a sound clock it couldn't
/// read, and the pictures ran at 0.7 of their speed until the sound ended
/// (an 8 s film took 10 s, a 20 s one 26 s, mpv 0.37 and 0.41 alike). With
/// the pictures on their own clock (Route::picturesOwnClock) both run at
/// their own speed, side by side from the start, and the film takes its
/// length.
bool isVivo(const QString &path);

/// Whether `path` is named as Adobe's Filmstrip (.flm: Premiere's and After
/// Effects' strips of pictures).
bool isFilmstripFileName(const QString &path);

/// The layout of the Filmstrip at `path`, as its 36-byte footer states it
/// (as FFmpeg's reader reads it, libavformat/filmstripdec.c): "Rand", the
/// number of pictures, packing 0 (the only one there is), the width and
/// height, the "leading" (blank rows after each picture) and the pictures
/// a second. Each picture is width x height RGBA, 4 bytes a pixel, then
/// its leading rows. Invalid if the file has no such footer, or states a
/// layout mpv's reader of raw pictures can't take (wider or taller than
/// 8192, more than 1000 pictures a second, none) or more pictures than it
/// holds. Reads the file's last 36 bytes.
///
/// FFmpeg's reader stamps each picture with its number, but then reads it
/// into a packet that is cleared first (av_get_packet()), so the time is
/// lost, and FFmpeg numbers the pictures as they are read, from 0 again
/// after a seek. mpv's length was then how far it had read (1 s as a 10 s
/// strip opened), a skip was cut to that, and a skip past it ran to twice
/// as far: from 1 s, Right (to 6 s) asked for the 90th picture, FFmpeg
/// went there and called it 0:00, and mpv read on for 90 more, past the
/// last, and the film ended (FFmpeg 6.1 to 8.0; mpv 0.37 and 0.41, 17
/// December 2026). mpv's own reader of raw pictures times each by where
/// it is in the file and seeks by bytes: read by it with this layout
/// (Route::rawPictures), the length is the strip's, and skips land.
Route::RawPictures filmstripOf(const QString &path);

/// Whether `path` is named as PlayStation 2 music or sound: .ss2 or .ads,
/// the names FFmpeg's reader of Sony's "SShd"/"SSbd" streams ("ads") takes.
bool isPs2StreamFileName(const QString &path);

/// Whether the file at `path` is a PS2 stream as FFmpeg's "ads" reader
/// tells one: "SShd" at its start and "SSbd" at byte 32. That reader can't
/// seek (no seek of its own, no index): FFmpeg's search for a place reads
/// on from the start of the sound, past where it was asked to go, then
/// gives up ("Operation not permitted") and leaves the reading there. mpv
/// newer than 0.37 (Ubuntu 26.04's 0.41, and the Windows and Mac builds'
/// libmpv) seeks to the start as it turns the sound on (RealAudio1.h), so
/// the sound started late, and the decoder, missing the samples before,
/// played it off its level: a stereo song with Sony's usual 1 KB interleave
/// started 0.06 s in, its right channel 2.4 dB too loud, and a mono sound
/// lost its first 56 samples (mpv 0.41 with FFmpeg 8.0.1, and the Windows
/// build's libmpv under Wine, 15 December 2026). And a seek landed late,
/// 30.15 s for 30, with the sound off its level after it. So such a file
/// is read straight through, by the stream that can't seek (RealAudio1.h,
/// linearStreamUrl()), and held whole by mpv (Route::readWhole,
/// Route::holdAll), which plays it from its first sample and seeks among
/// what it holds, where it is asked to. Reads the file's first 36 bytes.
bool isPs2Stream(const QString &path);

/// Whether `path` is named as xWMA, Xbox 360 and PC games' music and
/// voices (WMA 2 in RIFF "XWMA"): .xwm or .xwma.
bool isXwmaFileName(const QString &path);

/// Whether the file at `path` is xWMA as FFmpeg's reader tells it: "RIFF"
/// at its start and "XWMA" at byte 8. That reader keeps an index entry for
/// the end of each packet (from the file's "dpds" chunk), none for the
/// start of the first: mpv newer than 0.37 (Ubuntu 26.04's 0.41, and the
/// Windows and Mac builds' libmpv) seeks to the start as it turns the sound
/// on (RealAudio1.h), and that seek landed on the second packet. The sound
/// lost its first packet and, as WMA's frames run on from one packet into
/// the next (Microsoft's encoder writes them so), the frame begun in it:
/// 0.42 s with Microsoft's usual 2230-byte packets at 48 kbit/s, 0.05 s
/// with FFmpeg's encoder (a frame a packet), on mpv 0.41 with FFmpeg 8.0.1
/// and the Windows build's libmpv under Wine (15 December 2026). So such a
/// file is read straight through, by the stream that can't seek, and held
/// whole by mpv (Route::readWhole, Route::holdAll), which plays it from its
/// first sample and seeks among what it holds. xWMA is game sound of 48 to
/// 192 kbit/s: what mpv holds of it stays small (an hour at 192 kbit/s is
/// 86 MB, and more than kHoldAllBytes is never held). Reads the file's
/// first 12 bytes.
bool isXwma(const QString &path);

/// Whether `path` is named as FLAC (.flac).
bool isFlacFileName(const QString &path);

/// Whether the FLAC file at `path` says that its largest frame is more than
/// about 100 KB: surround sound at 96 or 192 kHz as FFmpeg writes it, whose
/// frames last 0.09 s at any rate (the `flac` program's hold 4096 samples:
/// 98 KB at most, with 8 channels). FFmpeg looks for a place in FLAC by
/// going there and reading on to the next frame's start, and its parser
/// gives up after 104 KB without one (libavcodec/flac_parser.c, FFmpeg 6.1
/// to 8.0): "read_timestamp() failed in the middle". The seek fails, which
/// mpv takes for the file's end: a click on the bar ended the song. With
/// frames of 160 KB or so mpv's first seek, to the start, failed too, and
/// the song didn't play. So such a file is read straight through, by the
/// stream that can't seek, and held by mpv (Route::readWhole,
/// Route::holdAll), which seeks among what it holds. That is up to 640 MB
/// of memory: about 7 minutes of 8 channels at 96 kHz. One with frames of
/// 231 KB or more (8 channels at 192 kHz, and 6 where the sound is full)
/// doesn't play even so: the parser gives up on its first one. False where
/// the header doesn't say. Reads the file's first 18 bytes, and 18 more
/// after an ID3v2 tag.
bool isFlacOfBigFrames(const QString &path);

/// Whether the file at `path` is on a network drive, as mpv tells
/// (check_stream_network() in its stream/stream_file.c). Never call it on
/// the window's thread: a drive that doesn't answer holds it up.
bool isOnNetworkDrive(const QString &path);

/// Whether `path` is named as Westwood Studios' game sound (.aud: Command
/// & Conquer, Red Alert, Blade Runner).
bool isWestwoodAudFileName(const QString &path);

/// Whether the file at `path` is Westwood's sound as FFmpeg's reader tells
/// it (libavformat/westwood_aud.c, wsaud_probe()): a rate of 8 to 48 kHz,
/// the top six bits of its flags clear, its kind 1 (SND1) or 99 (IMA
/// ADPCM), and the first chunk's mark 0x0000DEAF at byte 16. That reader
/// has no seek of its own, and FFmpeg's search for a place in it fails
/// having read on (mpv: "Seek failed"): mpv newer than 0.37 (Ubuntu
/// 26.04's 0.41) seeks to the start as it turns the sound on (RealAudio1.h),
/// and the sound lost its first two chunks. Its IMA ADPCM, each sample a
/// change from the one before, then played from a wrong state, 25 dB too
/// quiet at first and still 4 dB at 20 s (mpv 0.41 with FFmpeg 8.0.1, 18
/// December 2026); and a skip, decoded afresh from wherever the search
/// stopped, the same. So such a file is read straight through, by the
/// stream that can't seek, and held whole by mpv (Route::readWhole,
/// Route::holdAll), which plays it from its first sample and seeks among
/// what it holds, back to the start for each skip
/// (medialength::soundFromStart()). Game sound of 22 kHz at 4 bits a
/// sample: an hour is 40 MB. Reads the file's first 20 bytes.
bool isWestwoodAud(const QString &path);

/// Whether `path` is named as one of the films whose reader in FFmpeg
/// can't find a place in them (isUnindexedFilm()): .nuv, .thp or .nsv.
bool isUnindexedFilmFileName(const QString &path);

/// Whether the file at `path` is one of these films, as FFmpeg's reader of
/// its name tells one by its first bytes:
///   - MythTV's and NuppelVideo's recordings (.nuv: "MythTVVideo" or
///     "NuppelVideo", nuv.c): the reader has no seek of its own, and
///     FFmpeg's search for a place ran off the end: the first skip ended
///     the film;
///   - Nintendo's THP film scenes (.thp: "THP" and a zero, thp.c): no
///     index; only what FFmpeg had already read could be reached, and a
///     skip past it ended the film;
///   - Nullsoft video (.nsv: "NSVf" or "NSVs", nsvdec.c), whose table of
///     contents may be empty, as a stream recorder leaves it: a skip didn't
///     move the film, while the clock jumped ahead and ran past its end
///     (0:58 of a 0:24 film).
/// Each the same with mpv 0.41 and FFmpeg 8.0.1, and with the Windows
/// build's libmpv under Wine (17 December 2026). Read straight through, by
/// the stream that can't seek (RealAudio1.h, linearStreamUrl()), and held
/// whole by mpv (Route::readWhole, Route::holdAll), each plays from its
/// start, and every skip lands where it was asked to, among the packets
/// mpv holds, with picture and sound. In a film longer than mpv holds, a
/// skip elsewhere steps on to it, or opens the film again from its start,
/// out of sight (MpvPlayer::startReach()). Reads the file's first bytes.
bool isUnindexedFilm(const QString &path);

/// Whether `path` is named as a TiVo recording (.ty, or .ty+ for one
/// copied off the box in parts).
bool isTiVoFileName(const QString &path);

/// Whether the file at `path` is a TiVo recording, as FFmpeg's reader
/// tells one (ty.c): a part header at its start. FFmpeg's reader has no
/// seek and keeps no index, so FFmpeg can't find a place in it at all: mpv
/// reached only what it had read ahead, and a 5 s skip just after a 24 s
/// recording opened landed at its start, one near its end ended it with
/// 0:00 shown, and one after the end to 22.5 s landed at 7.5 s (mpv 0.41
/// with FFmpeg 8.0.1, and 0.37 with 6.1, 17 December 2026). Read straight
/// through, held whole, like isUnindexedFilm()'s films, every skip lands;
/// with a stream buffer of kTiVoStreamBuffer, so that FFmpeg's look at its
/// first chunks can go back to its start (Route::streamBuffer). Its length
/// is read from its first and last chunks (medialength::countTiVo()). One
/// whose clock rolls over part-way is read through a stream of the app's
/// own that moves its times on, so that its clock runs on ("vpty://",
/// TiVoClock.h). Reads the file's first 12 bytes.
bool isTiVoRecording(const QString &path);

/// mpv's stream buffer for a TiVo recording: mpv keeps half of it of what
/// was read for a seek back, 512 KB, more than the 3 chunks of 128 KB that
/// FFmpeg's reader looks at before it goes back to the start.
constexpr char kTiVoStreamBuffer[] = "1MiB";

/// Whether `path` is named as a Dahua security camera's export (.dav).
bool isDahuaExportFileName(const QString &path);

/// Whether the file at `path` is a Dahua security camera's export, as
/// FFmpeg's reader tells it (dhav.c, dhav_probe()): "DAHUA", or "DHAV" and
/// a packet type. FFmpeg times its packets by the camera's date stamps, a
/// second at a time, and the milliseconds within it. A seek ahead of what
/// it has read searches on from the last key frame it has read; the first
/// packet there, in the same second as the last one read, is taken for
/// 65.5 s later (dhav.c, get_pts(), whose state FFmpeg's search in seek.c
/// doesn't reset; the code the same on FFmpeg's master, 17 December 2026).
/// So a skip of less than about a minute ahead landed far off: a 5 s skip
/// landed at 1:16 of a 0:24 film, or at 1:09 of a 3-minute one, and a
/// click on the bar could end it; a skip further ahead read on past that,
/// and landed (mpv 0.37 and 0.41, FFmpeg 6.1 and 8.0.1).
///
/// An export of up to kDahuaWholeBytes is read whole ahead into mpv's
/// cache (Route::readWhole), as the file it is, so that FFmpeg finds its
/// length from its last packet at once; every skip then lands among what
/// mpv holds. A bigger one is read as it is, as before, for its memory:
/// mpv reads its usual second or so ahead, and a skip within the minute
/// ahead may still land far off. Neither is read straight through: its
/// length was then unknown until read, and in a long export mpv's hold cut
/// it off (a 36-minute export of 3.3 GB showed 15:49, reached no further,
/// and took 1.2 GB). Reading a big one ahead into mpv's usual hold (150
/// MB) took up to 250 MB more, and moved the minute where a skip lands far
/// off to just past what it held, where a skip landed before. Reads the
/// file's first 5 bytes.
bool isDahuaExport(const QString &path);

/// Whether `path` is named as Musepack (.mpc, and the older .mpp and
/// .mp+). One that is SV8, as Musepack's encoder (mpcenc) has written since
/// 2009 (medialength::musepackSv8Length() reads its header), is read as it
/// is, ahead into mpv's cache and held whole (Route::readWhole,
/// Route::holdAll): mpv then finds every place among the packets it holds,
/// timed as FFmpeg read them in order. FFmpeg's own seek in SV8 goes by the
/// file's seek table, a place every second packet (each 1.67 s at 44.1
/// kHz), and takes the second one for the second packet where it is the
/// third (libavformat/mpc8.c, mpc8_parse_seektable(): its time `i`, not `i
/// << seekd`; the same in FFmpeg 8.0, 9.1 and master, 18 December 2026).
/// So a seek to anywhere from 0.84 s to 5.85 s, as Left back to the start
/// makes, landed 1.67 s late, with the clock showing the place asked for
/// and running 1.67 s behind the sound to the end; in a 3 s song that
/// third packet is past the end, and any skip ended it. FFmpeg rounds the
/// place to the nearest packet first, so a seek elsewhere can land up to
/// 0.84 s late; the player then seeks again from further back
/// (MpvPlayer, kLateSeek), and near the start that went into the wrong
/// packet too. Measured in the app with each skip's sound
/// compared with the file decoded straight through (mpv 0.41 with FFmpeg
/// 8.0.1, 18 December 2026): Right from 1 s landed at 7.70 s for 6.02 and
/// Left from 7 s at 3.70 for 2.02 (a 3-minute song), back from 30 minutes
/// in at 4.71 for 3.02 (an hour's). Among the packets mpv holds, each skip
/// landed where it was asked to. An hour at Musepack's usual quality (about
/// 170 kbit/s) is about 75 MB, well within kHoldAllBytes. SV7 and older
/// (FFmpeg's "mpc" reader, a seek table of single frames) are left as they
/// are.
bool isMusepackFileName(const QString &path);

/// Whether `path` is named as a file that may be read straight through
/// and held whole (isChainedOgg(), isPs2Stream(), isXwma(),
/// isFlacOfBigFrames(), isUnindexedFilm(), and Olympus dictation, DssEnd.h): by its name alone,
/// without a look inside.
bool mayBeReadStraight(const QString &path);

/// Whether the file at `path` (a local path, as the player hands it to
/// mpv) goes through one of the streams. Reads its headers, which can take
/// as long as the drive does: never call it on the window's thread. A look
/// that reads more than headers (a .ts file's, TsJoins.h) asks `goOn`
/// before each read, and stops when it says no.
Route routeFor(const QString &path, const std::function<bool()> &goOn = {});

/// Opens `path` to read. On Windows not with QFile's own open, which lets
/// others read and write the file but not rename, move or delete it: with
/// FILE_SHARE_DELETE too, as mpv opens files itself.
/// `unbuffered`: each read asks the drive for what it reads alone, not a
/// buffer's worth more (QIODevice::Unbuffered), for a reader that skips
/// about a file and must not wait on parts of it it never needs.
bool openToRead(QFile &file, const QString &path, bool unbuffered = false);

/// Whether `a` and `b` name the same local file, as the player handed it to
/// mpv and as mpv reports it back (its "stream-open-filename"). On Windows
/// (`windows`) mpv turns the player's forward slashes into backslashes, and
/// a name may come with or without the long-path prefix (\\?\); case
/// doesn't count there either. Elsewhere the names are compared as they are.
bool sameFileName(const QString &a, const QString &b, bool windows);

/// Decides, for each file mpv is about to open, how it is opened, on a
/// thread of this object's own: mpv's "on_load" hook, on a client of its
/// own, with routeFor() there. mpv waits for this before it opens the
/// file, while the window goes on. And, once mpv has opened it and before
/// it chooses its tracks (its "on_preloaded" hook), joins the tracks of
/// IAMF surround sound that mpv shows split, so that all its channels
/// play (IamfMix.h): read from the file's descriptors, with the same
/// wait; or, where mpv would choose a sound track it has no decoder for,
/// has it play one it can decode (SoundChoice.h). Delete it before the mpv core
/// (mpv_terminate_destroy), after stopping playback: a check that still
/// waits (a stalled drive) is then left behind, not waited for, and mpv,
/// stopped, doesn't open the file.
class OnLoad
{
public:
    explicit OnLoad(mpv_handle *mpv);
    ~OnLoad();
    OnLoad(const OnLoad &) = delete;
    OnLoad &operator=(const OnLoad &) = delete;

    /// False if libmpv refused the client or the hook.
    bool ok() const { return m_ok; }

    /// mpv has been asked for `path` (and has taken note: it will not open
    /// the file before it any more). If that file's headers are still being
    /// read, from a drive that doesn't answer, mpv no longer waits for them:
    /// without this, `path` didn't start until that drive answered.
    void abandonAllBut(const QString &path);

private:
    struct Shared;
    void run();
    // routeFor(path) on a thread of its own; as it is if OnLoad closes
    // first.
    Route routeOf(const QString &path);
    // `look`(path) the same way.
    Route lookOf(const QString &path, const std::function<Route(const QString &, const std::function<bool()> &)> &look);
    // At mpv's "on_preloaded": the join of the file's IAMF sub-streams, if
    // it has them; true if they were joined.
    bool joinSplitSound();
    // Then, if not: a sound track mpv can decode, where it would choose
    // one it can't (SoundChoice.h).
    void chooseDecodableSound();
    // Or, first, the ambisonic track mpv would choose (AmbisonicSound.h),
    // with the filter that makes stereo of it; true if it is one.
    bool mixAmbisonicSound(const ambisonic::Sound &sound);

    mpv_handle *m_client = nullptr;
    std::shared_ptr<Shared> m_shared;
    bool m_ok = false;
    // The codecs of mpv's decoders (chooseDecodableSound()), read once.
    QSet<QString> m_decoders;
    bool m_decodersRead = false;
    std::thread m_thread;
};

} // namespace localstreams
