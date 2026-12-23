#pragma once

#include <QString>

#include <functional>
#include <optional>

/// Lengths of files whose own headers don't say, or say it wrong, so the
/// seek bar can be honest about them (see docs/seeking.md).
namespace medialength {

/// What the top-level boxes of an MP4, MOV or M4A file say of its index
/// (its "moov" box: where each picture and sound is, and how to decode
/// them). A camera or phone writes it last, so a download or copy that
/// stopped part-way, or a recording that was never finished, has none, and
/// nothing in it can be played: FFmpeg only says "moov atom not found".
enum class Mp4Index {
    NotMp4,        ///< not an MP4 or QuickTime file, or it can't be read
    Present,       ///< it has its index (or another reason not to play)
    CutOffBefore,  ///< its media data runs past the end of the file, with no index before it
    Missing,       ///< its media data is whole, but no index follows it
};

/// A raw Motion JPEG file up to this size is counted at once; a bigger one
/// is estimated first, then counted (MpvPlayer).
constexpr qint64 kMotionJpegQuickCountBytes = 256LL * 1024 * 1024;

/// What a seek and the clock can do in a file (see docs/seeking.md).
struct Seeking {
    /// A seek lands where it was asked to. False: any seek, even back to
    /// the start, ends playback there and then.
    bool canSeek = true;
    /// mpv's time moves as the file plays. False: it stays where it is.
    bool clockRuns = true;
    /// A seek decodes the sound again from the file's very start, up to
    /// where it lands: each sample of it is stored as a change from the
    /// one before, with no place to start afresh, so sound decoded from
    /// anywhere else plays wrong to the end of the file.
    bool fromStart = false;
};

/// The exact length of an MP3 (or other MPEG audio) file, in seconds, by
/// counting its frames: a VBR MP3 without a Xing or VBRI header doesn't say
/// how long it is, and FFmpeg guesses from the bitrate of its first frames,
/// which can be off by half or more. Reads the whole file, which takes
/// milliseconds for a song from the disk cache, and as long as the disk
/// takes to read it otherwise (14 s for 2 hours of audio at 10 MB/s), so
/// call it off the GUI thread. Asks `goOn` at every frame, and every 64 KB
/// where there is none, and stops (nothing) when it says no: the app's exit
/// waits for it otherwise. Nothing if `path` isn't MPEG audio.
std::optional<double> scanMpegAudio(const QString &path, const std::function<bool()> &goOn = {});

/// scanMpegAudio()'s count, and what the file's own header says: an MP3
/// from LAME (most of them: VBR and CBR alike) or another encoder that
/// writes a Xing, Info or VBRI header in its first frame states how many
/// frames follow. A download or copy that stopped part-way keeps that
/// header, and holds fewer: its sound ends early. (FFmpeg, and so mpv,
/// takes the header's length and says nothing of it but a warning.)
struct MpegAudioCount
{
    double seconds = 0;          ///< the frames there are, as scanMpegAudio()
    /// The length the header's frame count states, if the file is shorter
    /// than the bytes it states too (where it states them): -1 if it states
    /// none, or the file holds all its bytes (damage inside isn't a cut).
    double claimedSeconds = -1;
    /// With claimedSeconds: the size the file has once it holds all the
    /// bytes its header states (a download or copy still being written gets
    /// there), or -1 if the header states no bytes.
    qint64 wholeBytes = -1;
};
std::optional<MpegAudioCount> countMpegAudio(const QString &path, const std::function<bool()> &goOn = {});

/// Reads a few bytes at each top-level box (at most 64 of them), so it is
/// quick, but call it off the GUI thread: on a network share each read is
/// a round trip.
Mp4Index mp4Index(const QString &path);

/// The length of an AVI file, in seconds, by counting its video frames:
/// an AVI whose header was never filled in (written to a pipe, or by a
/// capture that stopped) claims 2^30 frames, and has no index to count.
/// Reads each chunk's 8-byte header, which on a slow drive takes about as
/// long as reading the file, so call it off the GUI thread. Asks `goOn` at
/// every chunk, and stops (nothing) when it says no. Nothing if `path`
/// isn't an AVI with a video stream.
std::optional<double> scanAvi(const QString &path, const std::function<bool()> &goOn = {});

/// scanAvi()'s count, and what the header states, if the file was cut
/// short: an AVI download or copy that stopped part-way keeps its header,
/// which states every frame, but loses the rest of its frames and its
/// index (at the end). FFmpeg, and so mpv, takes the header's length, and
/// the film ends early with no word of it.
struct AviCount
{
    double seconds = 0;          ///< the frames there are, as scanAvi()
    /// The length the header's frame count states, if the file also ends
    /// before its RIFF header says it does: -1 if not (a whole file; one
    /// whose header was never filled in, which states no size and 2^30
    /// frames; damage inside a file that holds all its bytes).
    double claimedSeconds = -1;
    /// With claimedSeconds: where the last RIFF part seen says it ends, the
    /// size the file reaches as it is written on (a download or copy still
    /// being written). In an OpenDML file of many parts, the next part's
    /// header then says how much more is to come.
    qint64 wholeBytes = -1;
};
std::optional<AviCount> countAvi(const QString &path, const std::function<bool()> &goOn = {});

/// The length of the part of a Matroska / WebM or MP4 / MOV file that is
/// there, in seconds, if the file was cut short: an interrupted download or
/// copy keeps the header, which states the whole length, but not the frames
/// at the end. mpv takes the header's length, so the seek bar spanned the
/// whole film, and a click past where the file stops ended it (in a list:
/// the next file played). This is the time of the last whole frame the file
/// holds: in Matroska, the last cluster's last block, found by looking back
/// from the end (a few MB at most); in MP4, by the sample tables, which say
/// where each frame is: the latest that a track of pictures or sound shows,
/// in the film's time (its edit list followed), a track with every frame
/// counting whole. Nothing if the file isn't shown to be cut short (its
/// Segment, of a size it states, or each top-level box ends within the
/// file; in MP4, a frame of a track that plays is missing), isn't one of
/// these, nothing whole is found, or an MP4 track has an edit list other
/// than one edit at normal speed, after one empty edit or none (an empty
/// edit first, as FFmpeg writes when it copies a film with B-frames from
/// Matroska, shows the track that much later), or a Matroska file's
/// clusters tried hold more elements than any real file's (a crafted one).
/// Asks `goOn` at each MB looked back through, each 4096 Matroska elements
/// and each 64K MP4 frames counted, and stops (nothing) when it says no.
/// Call it off the GUI thread.
///
/// `clusterHint`, for a file looked at again as it grows (a download still
/// being written): where a Matroska file's clusters last counted start, set
/// by a look that found a length, and given to the next look at the same
/// file, which then reads forward from there, a header a cluster, rather
/// than megabytes back from the end. -1, or a place where no cluster
/// starts, searches back as at first. MP4 needs none (its tables say where
/// each frame is).
std::optional<double> scanCutShort(const QString &path, const std::function<bool()> &goOn = {},
                                   qint64 *clusterHint = nullptr);

/// Whether a Matroska / WebM or MP4 / MOV file states more than it holds:
/// its Segment, or a top-level box, ends past the file's end. Nothing if
/// that can't be told (not one of these, damaged, or a read failed). A file
/// found cut that grows is whole once this says false: scanCutShort()'s
/// nothing alone can also be a read that failed (MpvPlayer).
std::optional<bool> statesMoreThanIsThere(const QString &path);

/// Whether the Matroska / WebM file at `path` was written live, front to
/// back with nothing filled in after: its Segment states no size. Browsers
/// save their recordings of a screen or a webcam so (MediaRecorder), with
/// no length and no index; so does a recorder that stopped half-way, or
/// still records. Reads its first headers. Call it off the GUI thread.
bool isWrittenLive(const QString &path);

/// The length of such a file, in seconds, from the start that mpv counts
/// from (its first cluster's time): the time of the last whole frame there
/// is, found from the file's end as in scanCutShort(). A file of up to
/// kLiveWalkBytes is walked through too, for the latest frame in all of it:
/// some pages save a recording joined to the ones made before it, each
/// from 0:00 again. (In a bigger one the length grows as mpv reads past
/// it.) Nothing for any other file, or if no whole frame is found. It
/// can't say whether more is still to come: the caller looks at when the
/// file was last written. Asks `goOn`, and stops, as scanCutShort() does.
/// Call it off the GUI thread.
std::optional<double> scanLiveLength(const QString &path, const std::function<bool()> &goOn = {});

/// About a minute of a browser's recording at its usual 2.5 Mbit/s; under
/// 2 s to read from a slow drive (10 MB/s).
constexpr qint64 kLiveWalkBytes = 16LL * 1024 * 1024;

/// scanCutShort() looks back from the end of a Matroska file this far for
/// its last cluster: well past the biggest cluster a muxer writes (FFmpeg:
/// 5 MB or 5 s; mkvmerge: 5 s, about 60 MB at 100 Mbit/s).
constexpr qint64 kCutSearchBack = 256LL * 1024 * 1024;

/// FFmpeg's raw Motion JPEG reader gives a file no rate of its own: it
/// reads every one at its "framerate" option's default, 25 pictures a
/// second (mpv's container-fps), which the app leaves as it is.
constexpr double kMotionJpegRate = 25.0;

/// countMotionJpeg() searches a stretch with no picture in it this much at
/// a time: 0.2 s's reading on a slow drive (10 MB/s), well under a
/// millisecond's from the disk cache.
constexpr qint64 kMotionJpegSearchPart = 2LL * 1024 * 1024;

/// How many pictures a raw Motion JPEG file holds (JPEG pictures one after
/// another, as webcams and IP cameras save them to .mjpeg/.mjpg), which
/// says no length of its own: mpv's grows as it reads the file. Counted:
/// the whole file is read, which takes about 0.3 s a GB from the disk
/// cache, as long as the disk takes to read it otherwise. Pictures start
/// with a JPEG start marker followed by another marker; one inside a
/// picture's header (a thumbnail) isn't counted. Asks `goOn` at every
/// picture, and every kMotionJpegSearchPart bytes where there is none, and
/// stops (nothing) when it says no. Call it off the GUI thread.
/// Nothing if `path` doesn't start with a JPEG picture.
std::optional<double> countMotionJpeg(const QString &path, const std::function<bool()> &goOn = {});

/// The same number, estimated in milliseconds from a few MB of the file:
/// the pictures a byte holds, measured at 256 places spread over it, times
/// its size. Within 0.1% where the pictures' size changes little over the
/// file (a camera's recording of one scene); off by a fifth or more where
/// it changes many times over (a scene that goes from still to busy).
/// Asks `goOn` at each place, and stops (nothing) when it says no: on a
/// slow drive the 256 reads can take seconds.
std::optional<double> estimateMotionJpeg(const QString &path, const std::function<bool()> &goOn = {});

/// The length of a raw MPEG-1 or MPEG-2 video stream (.m1v, .m2v, .mpv:
/// pictures one after another with no container, FFmpeg's "mpegvideo"),
/// in seconds, as FFmpeg times its pictures (see the count). The stream
/// says no length of its own, and mpv's is how far it has read, a second
/// or so as it starts, so a skip past that was cut short. Counted: the
/// whole file is read, which takes about 0.4 s a GB from the disk cache,
/// as long as the disk takes to read it otherwise. Asks `goOn` at every
/// start code (a picture's, a slice's, a header's) and every 64 KB read
/// between them, and stops (nothing) when it says no. Call it off the GUI thread. Nothing if `path` doesn't
/// start with a sequence header (within its first 64 KB), or states a
/// frame rate FFmpeg doesn't know, or is only in the cloud.
std::optional<double> countMpegVideo(const QString &path, const std::function<bool()> &goOn = {},
                                     double *perPicture = nullptr);

/// The length of a raw MPEG-4 Part 2 video stream (.m4v, FFmpeg's "m4v"),
/// in seconds, as FFmpeg times it: such a stream states each picture's
/// time (from its VOL header's clock), so from the first picture's time to
/// the end of the last one shown. Reads the start codes of the whole file,
/// as countMpegVideo() does, asking `goOn` at each; nothing if told to
/// stop, if it states no clock, or if it is in the studio profile.
std::optional<double> countMpeg4Video(const QString &path, const std::function<bool()> &goOn = {},
                                      double *perPicture = nullptr);

/// The length of a raw H.261 video stream (FFmpeg's "h261"), as FFmpeg
/// times it: its pictures at 30000/1001 a second (H.261 states no rate).
/// Reads every byte (a picture's start isn't aligned to one), asking
/// `goOn` at each picture and every 64 KB. Nothing if no picture starts in
/// it.
std::optional<double> countH261Video(const QString &path, const std::function<bool()> &goOn = {},
                                     double *perPicture = nullptr);

/// The length of a raw H.263 video stream (FFmpeg's "h263"), as FFmpeg
/// times it: its pictures at the rate its first picture headers state
/// (30000/1001, or an H.263+ custom picture clock), the first ones at 25 a
/// second. Reads every byte, asking `goOn` at each picture and every 64 KB.
/// Nothing if no picture starts in it, or it states a rate FFmpeg times
/// nothing at (1000 a second or more).
std::optional<double> countH263Video(const QString &path, const std::function<bool()> &goOn = {},
                                     double *perPicture = nullptr);

/// The length of a raw AV1 stream as low-overhead OBUs (.obu, FFmpeg's
/// "obu"), as FFmpeg times it: a frame for each temporal unit, at the rate
/// its sequence header's timing info states, or 25 a second. Reads each
/// OBU's header and skips the rest, asking `goOn` at each.
std::optional<double> countAv1Obu(const QString &path, const std::function<bool()> &goOn = {});

/// The length of an Autodesk FLIC animation (.fli, .flc, .flx: FFmpeg's
/// "flic"), as FFmpeg times it: its frame chunks, counted as FFmpeg's
/// reader reads them (the header's own count leaves out Animator's "ring"
/// frame at the end, which FFmpeg plays), each lasting the speed the header
/// states (1/70 s units in a .fli, ms in a .flc), or as FFmpeg times X-COM's
/// and Magic Carpet's. Reads each chunk's 6-byte header and skips the
/// rest, asking `goOn` at each. Nothing if it isn't FLIC as FFmpeg reads it.
std::optional<double> countFlic(const QString &path, const std::function<bool()> &goOn = {});

/// The length of a raw Dolby TrueHD or MLP stream (.thd, .truehd, .mlp:
/// FFmpeg's "truehd" and "mlp"), as FFmpeg times it: its access units from
/// the first major sync on, each 40 samples at the stream's base rate
/// (1/1200 s in the 48 kHz family, 1/1102.5 s in the 44.1 kHz one), less
/// those FFmpeg's parser drops (a major sync whose CRC fails, a unit whose
/// parity fails or that the file's end cuts off, and those up to the next
/// major sync after a drop). Reads the first bytes of each unit (a few
/// hundred bytes to a few KB apart: about the whole file), asking `goOn`
/// at each. Nothing if it holds no major sync FFmpeg reads.
std::optional<double> countTrueHd(const QString &path, const std::function<bool()> &goOn = {});

/// The length of raw Bluetooth sound as FFmpeg times it: aptX and aptX HD
/// ("aptx", "aptx_hd": .aptx, .aptxhd), whose 4- and 6-byte blocks are 4
/// samples each at 48 kHz, by the file's size alone; SBC and mSBC ("sbc":
/// .sbc, .msbc), by its frames, each as long as its header says, up to the
/// first byte where FFmpeg's parser finds none, and short of a last frame
/// the file's end cuts off. Reads 3 bytes of each SBC frame (about the
/// whole file), asking `goOn` at each. Nothing for other formats, or if no
/// block or frame is there.
std::optional<double> countBluetoothSound(const QString &format, const QString &path,
                                          const std::function<bool()> &goOn = {});

/// The length of a TiVo recording (.ty, FFmpeg's "ty"), as mpv shows it:
/// from its first picture's time to its last's, and that picture's own
/// time (its frame rate from the first sequence header). Reads the record
/// headers of its first and last chunks of 128 KB (up to 32 at each end,
/// past part headers), asking `goOn` at each. Nothing if no picture's time
/// is found, or the times span no time or more than a day.
std::optional<double> countTiVo(const QString &path, const std::function<bool()> &goOn = {});

/// A Musepack SV8 file's length, from its stream header: the samples it
/// states over its rate (libavformat/mpc8.c reads the same header). FFmpeg
/// times SV8 by its packets, 64 frames of 1152 samples each as Musepack's
/// encoder (mpcenc) writes them, 1.67 s at 44.1 kHz, and states the
/// length in whole packets: up to one packet short (a 3 s song 1.67 s, a
/// 20 s one 18.39 s; mpv 0.41 with FFmpeg 8.0.1), so the bar ended early
/// and a skip near the end was cut short of it. Reads the file's first
/// chunks ("MPCK", after an ID3v2 tag if there is one, then the chunks up
/// to the stream header, within its first 64 KB). Nothing if it isn't SV8
/// as FFmpeg's reader tells it, or the header states no samples or a rate
/// FFmpeg doesn't know.
std::optional<double> musepackSv8Length(const QString &path);

/// The count above that fits mpv's file-format for the file: "mpegvideo"
/// (countMpegVideo()), "m4v", "h261", "h263", "obu", "flic" (countFlic()),
/// "ty" (countTiVo()), "truehd" and "mlp" (countTrueHd()), or "aptx",
/// "aptx_hd" and "sbc" (countBluetoothSound()). Nothing for others. `perPicture`, where given:
/// how long each of the last pictures lasts in the count (H.263's after its
/// first ones at 25 a second, MPEG-4 Part 2's last frame, MPEG-1/2's on
/// average), or 0 where that isn't known (AV1, FLIC, TiVo, TrueHD, aptX, SBC). With
/// countRawPictureStarts(), the length of what a recording still being
/// written got since its count.
std::optional<double> countRawVideo(const QString &format, const QString &path,
                                    const std::function<bool()> &goOn = {}, double *perPicture = nullptr);

/// The pictures that start in bytes `from` to `until` of a raw video
/// stream, by their start codes, as the counts above find them: H.263's
/// and H.261's picture start codes, MPEG-4 Part 2's VOP start codes,
/// MPEG-1/2's picture start codes. A start code counts where its last byte
/// lies, so a range that starts where an earlier count's file ended counts
/// only what came after it. Reads only those bytes and the few before
/// them: a look at what a recording still being written has got since its
/// count (MpvPlayer::rawWrittenSeconds()). Nothing for other formats
/// ("obu", "flic"), or where the bytes can't be read.
std::optional<qint64> countRawPictureStarts(const QString &format, const QString &path, qint64 from, qint64 until);

/// True for FFmpeg's raw video streams (mpv's file-format) that state no
/// length and have no times of their own, but that FFmpeg seeks in by
/// timing their pictures as it reads them: MPEG-4 Part 2 ("m4v"), H.261,
/// H.263 and AV1 as OBUs ("obu"); FLIC ("flic"), whose reader numbers
/// its pictures as it reads them, and finds a place by reading on from the
/// first; raw Dolby TrueHD and MLP sound ("truehd", "mlp"), timed by
/// their access units the same way; and raw aptX, aptX HD and SBC ("aptx",
/// "aptx_hd", "sbc"), timed by their blocks and frames. mpv's length is then how far it has read,
/// a second or so ahead of playback (mpv 0.37 and 0.41), so a seek cut to
/// it fell short: the player counts their length as FFmpeg times them
/// (countRawVideo()), estimating it from the bitrate meanwhile (MpvPlayer).
/// Raw MPEG-1/2 video ("mpegvideo") is counted too (countMpegVideo()), raw
/// Motion JPEG too (countMotionJpeg()); raw H.264, HEVC and Dirac can't be
/// seeked in (seekingFor()).
bool rawWithNoLength(const QString &format);

/// True for the sound (mpv's file-format; for Olympus dictation, "dss",
/// its codec too, as seekingFor() is given it) that is decoded again from
/// the file's start for every seek (Seeking::fromStart): see the list in
/// MediaLength.cpp, and docs/seeking.md.
bool soundFromStart(const QString &format, const QString &audioOnlyCodec = {});

/// True for the sound and films (mpv's file-format) that FFmpeg states no
/// length for and reads with no index, so that mpv's length is how far it
/// has read, as in rawWithNoLength()'s streams, but that aren't counted:
/// raw LOAS; MSF, MUSX, MTV, LVF and PVA (the list in MediaLength.cpp);
/// not FLIC, TiVo, TrueHD, MLP, aptX or SBC, which are counted. The
/// player estimates their length from the bitrate, and a seek isn't cut to
/// it (MpvPlayer).
bool lengthIsHowFarRead(const QString &format);

/// For tests: each count of a file's length (countMotionJpeg(), countRawVideo(),
/// scanMpegAudio(), scanAvi(), scanCutShort(), scanLiveLength(), ra144fix::soundSeconds()) waits this long
/// at each step (a picture, a frame, a chunk, a packet, a start code, an OBU), so a small file
/// counts as slowly as a big one on a slow drive. 0, the default, waits
/// not at all.
void setScanPauseForTests(int microseconds);

/// Waits as setScanPauseForTests() says: each count calls it at each step.
void pauseForTests();

/// For tests: called with the file's path, on the thread that counts, right
/// after countMotionJpeg(), estimateMotionJpeg(), scanMpegAudio(), scanAvi()
/// or scanCutShort() or scanLiveLength() has opened the file and taken its size, before it reads any of
/// it, so a test can write more to it then, as a camera that still records
/// it does, or cut it shorter, as one that starts again under the same name
/// does. Not for countRawPictureStarts()'s look at part of a file. Null, the
/// default, calls nothing.
///
/// What a count looks at is what the file held when it was opened: what is
/// written after isn't counted. A file cut shorter meanwhile gives nothing
/// (the count is of no file there is now), and never crashes the app: the
/// counts read the file a window at a time, and map none of it (a mapped
/// page that the file no longer holds is a SIGBUS on Linux and macOS).
void setOpenedHookForTests(void (*hook)(const QString &path));

/// True if `seconds` can't be the length of a video file of `bytes` bytes:
/// over a day at under 2 KB a second. An AVI written where the writer
/// couldn't go back to fill in its header (a capture to a pipe, say) claims
/// 2^30 frames, about 1.4 years at 25 frames a second.
bool implausibleVideoLength(double seconds, qint64 bytes);

/// Seeking in a file of FFmpeg's format `format` (mpv's file-format), whose
/// length is `seconds` (0 if unknown), and whose only sound, in a file
/// without video, is in FFmpeg's codec `audioOnlyCodec` (empty for a file
/// with video, or while unknown). Raw video streams (H.264, HEVC, Dirac,
/// and MJPEG as FFmpeg guesses it, "jpeg_pipe"; and VVC, "vvc"), Flash .swf,
/// id's .roq game videos and Shorten sound (.shn) have no index and no
/// timestamps to find a place by: FFmpeg can't seek in them, though mpv
/// calls every local file seekable. Nor in RealAudio 1.0 (.ra: "rm" without
/// a length, or RealAudio 14.4 sound alone), whose clock doesn't move
/// either: a .ra written to a pipe, as a stream recorder writes it, states
/// an hour in its header. A RealMedia file with a length and other sound or
/// a picture (.rm, .rmvb) has an index and seeks. `soundTimesFixed`: the
/// file is RealMedia whose 14.4 sound the app reads with its times put
/// right (Ra144TimeFix.h); its clock runs and it seeks, sound alone too,
/// whatever length it states. Raw MJPEG read with FFmpeg's raw Motion JPEG
/// reader ("mjpeg", as the app opens a .mjpeg/.mjpg file) seeks: a seek
/// lands on the picture at that time, 25 a second.
///
/// Game and phone sound whose every sample is stored as a change from the
/// one before, with nothing in the file to start afresh from (High
/// Voltage's ALP, Capcom's MCA, Yamaha's SMAF, Dreamcast streams,
/// Westwood's AUD, Olympus dictation in LP mode, Xilam's DERF:
/// soundFromStart()),
/// seeks by decoding again from its start (Seeking::fromStart).
Seeking seekingFor(const QString &format, double seconds, const QString &audioOnlyCodec = {},
                   bool soundTimesFixed = false);

} // namespace medialength
