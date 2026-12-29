#include "LocalStreams.h"

#include "player/AmigaSound.h"
#include "player/DiskLooks.h"
#include "player/DssEnd.h"
#include "player/FileBytes.h"
#include "player/GrowingMatroska.h"
#include "player/IamfMix.h"
#include "player/MatroskaStart.h"
#include "player/MediaLength.h"
#include "player/PlaybackPolicy.h"
#include "player/Ra144TimeFix.h"
#include "player/RealAudio1.h"
#include "player/RealMediaIndex.h"
#include "player/SoundChoice.h"
#include "player/StartupTrace.h"
#include "player/TiVoClock.h"
#include "player/TsJoins.h"
#include "player/VrFinder.h"
#include "player/VrShader.h"
#include "player/WavHeaderFix.h"
#include "playlist/MediaFiles.h"

#include <mpv/client.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QList>
#include <QVariantMap>

#ifdef Q_OS_WIN
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <fcntl.h>
#  include <io.h>
#elif defined(Q_OS_LINUX)
#  include <sys/vfs.h>
#else
#  include <sys/mount.h>
#  include <sys/param.h>
#endif

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <future>
#include <iterator>
#include <mutex>
#include <optional>

namespace localstreams {

namespace {

// The reply mpv gives OnLoad's hook.
constexpr uint64_t kOnLoadHook = 1;
// And its "on_preloaded" hook: the file is open, its tracks not yet chosen.
constexpr uint64_t kOnPreloadedHook = 2;

// mpv's read-ahead, in seconds, for a file read to its end ahead of play
// (Route::readWhole); mpv still keeps at most demuxer-max-bytes (150 MB)
// ahead, and demuxer-max-back-bytes (50 MB) of what it has played, among
// which it then finds a place itself (demuxer-seekable-cache). (More with
// Route::holdAll: kHoldAllBytes.)
constexpr char kWholeFileReadahead[] = "86400";

// What mpv is given to open in place of a copy-protected file
// (Route::copyProtected): no stream of anyone's, so its load fails.
constexpr char kNotOpened[] = "vpcopyprotected://";

// What Olympus dictation is held with (Route::holdBytes) in place of
// kDictationHoldBytes, if not empty: tests change it
// (setDictationHoldForTests()), and routeFor() reads it off the window's
// thread.
std::mutex g_dictationHoldMutex;
// The most of a Dahua export that is read whole (kDahuaWholeBytes), or the
// tests' own (setDahuaWholeForTests()): read on the OnLoad thread.
std::atomic<qint64> g_dahuaWholeBytes{0};
QByteArray g_dictationHold;
QByteArray g_dictationHoldBack;
// What a TiVo recording is held with, if not empty (setTiVoHoldForTests()).
QByteArray g_tiVoHold;
QByteArray g_tiVoHoldBack;

enum class WeakSuffix { None, Avr, Vdr, Ulw, Sbc };

// The names of weaklyFoundFormat()'s files.
WeakSuffix weakSuffix(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix == QLatin1String("avr"))
        return WeakSuffix::Avr;
    if (suffix == QLatin1String("vdr"))
        return WeakSuffix::Vdr;
    if (suffix == QLatin1String("ulw"))
        return WeakSuffix::Ulw;
    if (suffix == QLatin1String("sbc") || suffix == QLatin1String("msbc"))
        return WeakSuffix::Sbc;
    return WeakSuffix::None;
}

// The file names a stream may be for, by name alone: anything else is
// opened as it is without a look inside.
bool mayGoThroughAStream(const QString &path)
{
    return wavfix::isWavFileName(path) || dssend::isDssFileName(path) || ra144fix::isRealMediaFileName(path)
           || amigasound::isAmigaSoundFileName(path) || isMotionJpegFileName(path)
           || QFileInfo(path).suffix().compare(QLatin1String("roq"), Qt::CaseInsensitive) == 0
           || isIamfFileName(path) || isVivoFileName(path) || containercrop::mayStartLate(path)
           || isRawDiracFileName(path) || tsjoin::isTsFileName(path)
           || mayBeReadStraight(path)
           || isDahuaExportFileName(path) || isMusepackFileName(path) || isFilmstripFileName(path)
           || growingmkv::isRawVideoFileName(path)
           || weakSuffix(path) != WeakSuffix::None || media::isKaraokePictures(path);
}

// The files that FFmpeg can't seek in right, each told by its name, then by
// a look inside: read straight through by the stream that can't seek
// (RealAudio1.h, linearStreamUrl()), and held whole by mpv, which seeks
// among what it holds (Route::readWhole, Route::holdAll). Another such
// format is one more line here.
struct StraightRead {
    bool (*named)(const QString &path);
    bool (*is)(const QString &path);
};
constexpr StraightRead kStraightReads[] = {
    {isOggSoundFileName, isChainedOgg},    // FFmpeg's seek loses every stream after the first
    {isPs2StreamFileName, isPs2Stream},    // FFmpeg's seek reads on past the place, the start lost
    {isXwmaFileName, isXwma},              // FFmpeg's seek to the start lands on the second packet
    {isWestwoodAudFileName, isWestwoodAud},   // FFmpeg's seek fails, the start lost
    {isUnindexedFilmFileName, isUnindexedFilm},   // FFmpeg's seek ends them, or lands nowhere near
    {isTiVoFileName, isTiVoRecording},     // FFmpeg's seek lands at the start, or nowhere near
    {isFlacFileName, isFlacOfBigFrames},   // FFmpeg's seek fails, or the file doesn't open
};

// Shows only `crop` of the file about to open, and a VR picture (`vr`,
// made from `vrFrame`) as one flat view, with these settings for it alone
// (ContainerCrop.h, VrView.h): its frames are cut and reprojected in video
// filters, the cut first, and mpv shows the whole of each frame they make.
// The filters work on frames in memory: where the graphics chip decodes
// the video, its frames are copied back to memory for them
// (playback::copyBackHwdec()); else the cut would only mark the part on
// each frame for the renderer, as mpv's own crop does.
// With a renderer that can (VrShader.h), the flat view is drawn there
// instead, from the frames where the graphics chip decoded them.
void applyPicture(mpv_handle *client, const containercrop::Crop &crop, const vrview::Layout &vr,
                  const QSize &vrFrame)
{
    const bool byShader = vrshader::knows(vr.projection) && vrshader::usedBy(client);
    if (byShader) {
        const QByteArray file = vrshader::file().toUtf8();
        // A list of one, as a node: a path is never split at a separator.
        mpv_node item{};
        item.format = MPV_FORMAT_STRING;
        item.u.string = const_cast<char *>(file.constData());
        mpv_node_list list{};
        list.num = 1;
        list.values = &item;
        mpv_node shaders{};
        shaders.format = MPV_FORMAT_NODE_ARRAY;
        shaders.u.list = &list;
        mpv_set_property_string(client, "file-local-options/glsl-shader-opts",
                                vrshader::options(vr, vrFrame).toUtf8().constData());
        mpv_set_property(client, "file-local-options/glsl-shaders", MPV_FORMAT_NODE, &shaders);
        mpv_set_property_string(client, "file-local-options/video-aspect-override",
                                vrshader::aspect().toUtf8().constData());
        if (!crop.isValid())
            return;   // nothing for the filters: the frames stay on the chip
    }
    if (char *hwdec = mpv_get_property_string(client, "hwdec")) {
        const QString now = QString::fromUtf8(hwdec);
        mpv_free(hwdec);
        const QString copyBack = playback::copyBackHwdec(now);
        if (copyBack != now)
            mpv_set_property_string(client, "file-local-options/hwdec", copyBack.toUtf8().constData());
    }
    QStringList filters;
    if (crop.isValid())
        filters << containercrop::filterFor(crop);
    if (vr.isVr() && !byShader)
        filters << vrview::filterFor(vr, vrFrame);
    filters.removeAll(QString());
    mpv_set_property_string(client, "file-local-options/vf", filters.join(QLatin1Char(',')).toUtf8().constData());
    const QString videoCrop = vr.isVr() && !byShader ? vrview::videoCropFor(vr, vrFrame) : containercrop::videoCropFor(crop);
    mpv_set_property_string(client, "file-local-options/video-crop", videoCrop.toUtf8().constData());
}

// The flat view a file opens with (vrview::opensWith()), and the log's word of it.
vrview::Layout vrLayoutFor(const vrview::Metadata &metadata, const QString &path, const QSize &stored,
                           const QSize &frame)
{
    vrview::noteOwnLayout(path, vrview::decide(metadata, path, frame));
    const vrview::Layout vr = vrview::opensWith(metadata, path, stored, frame);
    if (vrview::Layout chosen; vrview::viewersChoice(path, stored, &chosen))
        qInfo("VR: %s, as the viewer chose for this file", chosen.isVr() ? qPrintable(vrview::describe(chosen))
                                                                          : "shown as stored");
    if (vr.isVr())
        qInfo("VR: shown flat as %s (frames %dx%d)", qPrintable(vrview::describe(vr)), frame.width(), frame.height());
    return vr;
}

} // namespace

void setDahuaWholeForTests(qint64 bytes)
{
    g_dahuaWholeBytes = bytes;
}

void setDictationHoldForTests(const QByteArray &ahead, const QByteArray &back)
{
    const std::lock_guard<std::mutex> lock(g_dictationHoldMutex);
    g_dictationHold = ahead;
    g_dictationHoldBack = back;
}

void setTiVoHoldForTests(const QByteArray &ahead, const QByteArray &back)
{
    const std::lock_guard<std::mutex> lock(g_dictationHoldMutex);
    g_tiVoHold = ahead;
    g_tiVoHoldBack = back;
}

Route routeFor(const QString &path, const std::function<bool()> &goOn)
{
    Route route;
    if (wavfix::isWavFileName(path) && wavfix::checkFile(path).needed()) {
        route.url = wavfix::streamUrl(path);
    } else if (amigasound::isAmigaSoundFileName(path) && amigasound::isAmigaSound(path)) {
        // Read as an AIFF, a piece at a time with its time, so that the
        // clock runs and skips land (AmigaSound.h).
        route.url = amigasound::streamUrl(path);
    } else if (dssend::isDssFile(path)) {
        // Dictation: read straight through, never seeked in by FFmpeg (whose
        // seek in it up to 8.0 loses its time), and held whole by mpv, which
        // seeks among what it has read; if padded past its last frame, read
        // up to that frame, so that FFmpeg 8.0 and older don't play the
        // padding; and if paused or edited on the recorder, read with its
        // frames run on, so that they don't read the rest out of step, as
        // noise (DssEnd.h). The stream decides which as it opens the file.
        route.url = dssend::streamUrl(path);
        route.readWhole = true;
        route.holdAll = true;
        // Less than other files held whole: a long recording is reached
        // wherever it is asked for all the same (kDictationHoldBytes).
        const std::lock_guard<std::mutex> lock(g_dictationHoldMutex);
        route.holdBytes = g_dictationHold.isEmpty() ? QByteArray(kDictationHoldBytes) : g_dictationHold;
        route.holdBackBytes = g_dictationHoldBack.isEmpty() ? QByteArray(kDictationHoldBackBytes) : g_dictationHoldBack;
    } else if (ra144fix::isRealMediaFileName(path)) {
        // RealAudio's old format (".ra" 0xfd) can't be seeked in, and a
        // newer mpv's first seek in it lost its sound (RealAudio1.h).
        if (realaudio1::isOldFormatFile(path)) {
            route.url = realaudio1::streamUrl(path);
            return route;
        }
        if (ra144fix::checkFile(path).needed())
            route.url = ra144fix::streamUrl(path);
        // FFmpeg's RealMedia files have no index: FFmpeg finds a place in
        // them by a search through the packets, which can take bytes of a
        // picture for a packet and land late or run off the end
        // (RealMediaIndex.h). mpv reads them whole and seeks among the
        // packets it holds instead. (With the sound stamped 0:00 mpv used
        // to read the whole file ahead, its 1 s ahead never reached.)
        route.readWhole = !route.url.isEmpty() || rmindex::lacksIndexFile(path);
    } else if (isDahuaExportFileName(path) && isDahuaExport(path)) {
        // Read whole ahead into mpv's cache, among which skips land, if it
        // is small enough; a bigger one as it is (isDahuaExport()).
        const qint64 most = g_dahuaWholeBytes.load() > 0 ? g_dahuaWholeBytes.load() : kDahuaWholeBytes;
        route.readWhole = QFileInfo(path).size() <= most;
    } else if (isMusepackFileName(path) && medialength::musepackSv8Length(path)) {
        // Musepack SV8: read as it is, ahead into mpv's cache and held
        // whole, among which every skip lands; FFmpeg's own seek in it
        // lands up to 1.7 s late, or past the end (isMusepackFileName()).
        route.readWhole = true;
        route.holdAll = true;
    }
    if (isMotionJpegFileName(path) && isRawMotionJpeg(path))
        route.lavfFormat = QStringLiteral("mjpeg");
    else if (const QString weak = weaklyFoundFormat(path); !weak.isEmpty())
        route.lavfFormat = weak;
    // Raw µ-law has no header to state its rate: 8 kHz, as telephones,
    // answering machines and Apple's .ulw sound have it (FFmpeg's reader
    // takes 44.1 kHz unless told; one channel is its own).
    if (route.lavfFormat == QLatin1String("mulaw"))
        route.lavfOptions = QByteArrayLiteral("sample_rate=8000");
    if (QFileInfo(path).suffix().compare(QLatin1String("roq"), Qt::CaseInsensitive) == 0 && isSoundOnlyRoq(path))
        route.url = realaudio1::streamUrl(path);   // read as it is, with no seek
    if (isIamfFileName(path))
        route.url = realaudio1::streamUrl(path);   // the same: FFmpeg can't seek in raw IAMF
    if (isVivoFileName(path) && isVivo(path)) {
        route.url = realaudio1::streamUrl(path);   // the same: FFmpeg can't seek in Vivo
        route.picturesOwnClock = true;             // and its sound has no times
    }
    containercrop::Header header;
    if (containercrop::mayStartLate(path))
        header = containercrop::headerOf(path);
    route.findStart = header.startsAt > 0;
    // (The rest of it is for these names alone.)
    if (!containercrop::mayHaveCrop(path) && !containercrop::mayBeCopyProtected(path) && !mkvstart::isMatroskaFileName(path))
        header = {};
    route.copyProtected = header.copyProtected;
    if (route.copyProtected)
        return route;
    if (containercrop::mayHaveCrop(path)) {
        route.crop = header.crop;
        route.vrFrame = header.shown();
        vrview::noteContainersWord(path, header.vr.marked || header.vr.flat);
        if (header.vr.marked)
            qInfo("VR: the container says %s", qPrintable(header.vr.what));
        // The viewer's own choice for this file, made with V as it played
        // before, over what the file says.
        route.vr = vrLayoutFor(header.vr, path, header.frame, route.vrFrame);
    }
    if (mkvstart::isMatroskaFileName(path)) {
        const mkvstart::Look start = mkvstart::lookAtFile(path);
        route.mkvStartAtZero = start.late;
        route.matroskaByLavf = start.sizesMisread;
        route.findStart = route.findStart || start.sizesMisread;
        // Still being written (a download that comes in as it plays): read
        // a whole cluster at a time, waiting at the end of what has come
        // (GrowingMatroska.h).
        if (route.url.isEmpty() && growingmkv::isStillBeingWritten(path))
            route.url = growingmkv::streamUrl(path);
    }
    // Raw video still being written (a recording): read as it is, waiting
    // at its end only while it still grows, so that once it has stopped a
    // skip to its end, or playback, meets that end at once
    // (GrowingMatroska.h, rawStreamUrl()).
    if (route.url.isEmpty() && growingmkv::isRawVideoFileName(path) && growingmkv::isRawVideoStillBeingWritten(path))
        route.url = growingmkv::rawStreamUrl(path);
    if (isRawDiracFileName(path))
        route.ignoreTimes = isRawDirac(path, &route.frameRate);
    // Adobe's Filmstrip: read by mpv's reader of raw pictures, which times
    // them right and seeks by bytes (filmstripOf()).
    if (isFilmstripFileName(path))
        route.rawPictures = filmstripOf(path);
    // Karaoke pictures (MP3+G): the song beside them is their sound.
    if (media::isKaraokePictures(path))
        route.song = media::karaokeSongBeside(path);
    // MPEG-TS joined from pieces whose clocks start again: their times
    // moved to follow on, for one clock, the whole length and seeks that
    // land (TsJoins.h). Or of several channels, each with a clock of its
    // own: one of them alone.
    if (tsjoin::isTsFileName(path) && tsjoin::checkFile(path, goOn).needed()) {
        route.url = tsjoin::streamUrl(path);
        route.readAhead = isOnNetworkDrive(path);
    }
    // An MPEG-TS recording still being written (a TV or screen recording,
    // one clock): read as it is, as raw video above, so that once it has
    // stopped a skip to its end, or playback, meets that end at once
    // (GrowingMatroska.h, tsStreamUrl()); its length is looked at as it
    // grows (MpvPlayer::lookForTsGrowth()). (tsjoin's look leaves alone a
    // file written so lately.)
    else if (route.url.isEmpty() && tsjoin::isTsFileName(path) && growingmkv::isTsStillBeingWritten(path))
        route.url = growingmkv::tsStreamUrl(path);
    // Read straight through, never seeked in by FFmpeg, and held whole by
    // mpv, which seeks among what it has read (kStraightReads).
    for (const StraightRead &kind : kStraightReads) {
        if (kind.named(path) && kind.is(path)) {
            route.url = realaudio1::linearStreamUrl(path);
            route.readWhole = true;
            route.holdAll = true;
            // Still being copied or downloaded, maybe: its end waits for
            // more, or the song ended where the file did as mpv got there.
            if (kind.is == isFlacOfBigFrames && growingmkv::isTsStillBeingWritten(path))
                route.url = growingmkv::linearStreamUrl(path);
            // FFmpeg's TiVo reader looks at the first 3 chunks (384 KB),
            // then goes back to the file's start: mpv's stream that can't
            // seek goes back only within what it keeps of what was read,
            // 64 KB by default (half its buffer), and the reader went on
            // from the fourth chunk, the film's first second or two lost
            // ("Cannot seek backward in linear streams!"; isTiVoRecording()).
            if (kind.is == isTiVoRecording) {
                // One whose clock rolls over part-way: read with every time
                // moved on, so that its clock runs on from its start to its
                // end (TiVoClock.h).
                if (tivoclock::checkFile(path, goOn).needed())
                    route.url = tivoclock::streamUrl(path);
                route.streamBuffer = kTiVoStreamBuffer;
                const std::lock_guard<std::mutex> lock(g_dictationHoldMutex);
                route.holdBytes = g_tiVoHold;
                route.holdBackBytes = g_tiVoHoldBack;
            }
            break;
        }
    }
    // Sound that turns with the view, made stereo (AmbisonicSound.h): not in
    // a file that is read through another stream (one still being written).
    if (route.url.isEmpty()) {
        QFile ogg;
        if (isOggSoundFileName(path) && openToRead(ogg, path))
            route.ambisonic = ambisonic::soundOfOgg(ogg);
        else
            route.ambisonic = ambisonic::soundOf(header.sounds);
        if (!route.ambisonic.isEmpty()) {
            route.url = ambisonic::streamUrl(path, route.ambisonic);
            route.readAhead = isOnNetworkDrive(path);
        }
    }
    return route;
}

bool mayBeReadStraight(const QString &path)
{
    return dssend::isDssFileName(path)
           || std::any_of(std::begin(kStraightReads), std::end(kStraightReads),
                          [&](const StraightRead &kind) { return kind.named(path); });
}

bool isRawDiracFileName(const QString &path)
{
    return QFileInfo(path).suffix().compare(QLatin1String("drc"), Qt::CaseInsensitive) == 0;
}

bool isRawDirac(const QString &path, double *frameRate)
{
    if (frameRate)
        *frameRate = 0;
    QFile file;
    if (!openToRead(file, path))
        return false;
    // The sequence header comes first, a few dozen bytes long; a parse
    // unit or two of other data (padding, auxiliary data) may come before
    // it.
    const QByteArray head = file.read(64 * 1024);
    if (!head.startsWith("BBCD"))
        return false;
    if (frameRate)
        *frameRate = rawDiracFrameRate(head);
    return true;
}

double rawDiracFrameRate(const QByteArray &head)
{
    // Dirac's numbers: "interleaved exp-Golomb", each bit of the number
    // (plus 1, its leading 1 left out) after a 0 bit, then a 1 bit to end
    // it (specification 9.4, read_uint).
    struct Bits {
        const QByteArray &bytes;
        qsizetype at;   // in bits
        bool over = false;
        bool bit()
        {
            if (at >= bytes.size() * 8) {
                over = true;
                return true;   // ends every number: the loop below stops
            }
            const bool b = (quint8(bytes[at / 8]) >> (7 - at % 8)) & 1;
            ++at;
            return b;
        }
        quint32 number()
        {
            quint64 value = 1;
            while (!bit()) {
                value = value << 1 | (bit() ? 1 : 0);
                if (value > 0xFFFFFFFFu) {
                    over = true;
                    return 0;
                }
            }
            return quint32(value - 1);
        }
    };
    const auto be32 = [&](qsizetype at) {
        quint32 v = 0;
        for (int i = 0; i < 4; ++i)
            v = v << 8 | quint8(head[at + i]);
        return v;
    };
    // Parse units: "BBCD", the parse code (0x00: sequence header), the
    // offset of the next unit and of the previous one, then the unit's
    // data (specification 9.6, parse_info).
    constexpr int kParseInfo = 13;
    qsizetype unit = 0;
    for (int n = 0; n < 8; ++n) {
        if (unit + kParseInfo > head.size() || head.mid(unit, 4) != "BBCD")
            return 0;
        const quint32 next = be32(unit + 5);
        if (quint8(head[unit + 4]) == 0x00)
            break;
        // Past what was read (also on a 32-bit build, where qsizetype is
        // 32 bits): no header there to read.
        if (next < quint32(kParseInfo) || quint64(next) >= quint64(head.size() - unit))
            return 0;
        unit += next;
        if (n == 7)
            return 0;
    }
    Bits bits{head, (unit + kParseInfo) * 8};
    // parse_parameters: version (major, minor), profile, level.
    for (int i = 0; i < 4; ++i)
        bits.number();
    // The base video format (table 10.1): each sets a frame rate, by its
    // index in the table of rates below (table 10.3), unless the header
    // then sets one of its own.
    static constexpr quint8 kBaseRate[] = {1, 9, 10, 9, 10, 9, 10, 4, 3, 7, 6,
                                           4, 3, 7, 6, 2, 2, 7, 6, 7, 6};
    const quint32 base = bits.number();
    if (bits.over || base >= std::size(kBaseRate))
        return 0;
    quint32 rateIndex = kBaseRate[base];
    // source_parameters: the frame size, chroma format and scan format,
    // each a flag and, if set, its values (10.3.2-10.3.4).
    if (bits.bit()) {
        bits.number();   // width
        bits.number();   // height
    }
    if (bits.bit())
        bits.number();   // chroma format
    if (bits.bit())
        bits.number();   // progressive or interlaced
    // The frame rate (10.3.5): an index in the table, or 0 and a fraction.
    double numerator = 0, denominator = 0;
    if (bits.bit()) {
        rateIndex = bits.number();
        if (rateIndex == 0) {
            numerator = bits.number();
            denominator = bits.number();
        }
    }
    if (bits.over)
        return 0;
    static constexpr struct { int numerator, denominator; } kRates[] = {
        {24000, 1001}, {24, 1}, {25, 1}, {30000, 1001}, {30, 1},
        {50, 1}, {60000, 1001}, {60, 1}, {15000, 1001}, {25, 2}};
    if (rateIndex > std::size(kRates))
        return 0;
    if (rateIndex > 0) {
        numerator = kRates[rateIndex - 1].numerator;
        denominator = kRates[rateIndex - 1].denominator;
    }
    if (denominator <= 0)
        return 0;
    const double rate = numerator / denominator;
    return rate >= 1 && rate <= 1000 ? rate : 0;
}

bool isIamfFileName(const QString &path)
{
    return QFileInfo(path).suffix().compare(QLatin1String("iamf"), Qt::CaseInsensitive) == 0;
}

bool isOggSoundFileName(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    return suffix == QLatin1String("ogg") || suffix == QLatin1String("oga") || suffix == QLatin1String("opus")
           || suffix == QLatin1String("spx") || suffix == QLatin1String("axa");
}

// An Ogg page's header (RFC 3533 6): "OggS", version 0, its flags (0x02:
// the first page of a stream), granule position, the stream's serial
// number at byte 14, page number, CRC, then the number of segments at
// byte 26 and their sizes. `bytes` holds it from `at`; the page's whole
// length, or 0 if `bytes` holds no page header there.
int oggPageLength(const QByteArray &bytes, qsizetype at)
{
    if (at < 0 || at + 27 > bytes.size() || std::memcmp(bytes.constData() + at, "OggS", 4) != 0
        || bytes[at + 4] != 0)
        return 0;
    const int segments = quint8(bytes[at + 26]);
    if (at + 27 + segments > bytes.size())
        return 0;
    int length = 27 + segments;
    for (int i = 0; i < segments; ++i)
        length += quint8(bytes[at + 27 + i]);
    return length;
}

namespace {

quint32 oggSerial(const QByteArray &bytes, qsizetype at)
{
    quint32 v = 0;
    for (int i = 3; i >= 0; --i)
        v = v << 8 | quint8(bytes[at + 14 + i]);
    return v;
}

} // namespace

bool isChainedOgg(const QString &path)
{
    QFile file;
    if (!openToRead(file, path))
        return false;
    // The streams the file starts with: its first pages, each the first of
    // a stream (a song's sound; a film's picture and sound), before any
    // page of their data.
    const QByteArray head = file.read(64 * 1024);
    QList<quint32> first;
    for (qsizetype at = 0; first.size() < 64;) {
        const int length = oggPageLength(head, at);
        if (length == 0 || !(quint8(head[at + 5]) & 0x02))
            break;
        first.append(oggSerial(head, at));
        at += length;
    }
    // Not Ogg; or a film, picture and sound (more streams at its start),
    // whose later streams FFmpeg doesn't play read either way.
    if (first.size() != 1)
        return false;
    // The stream the file ends with: its last page, found in its last
    // 64 KB (a page is at most 65,307 bytes), the last place a page header
    // starts whose page ends within the file.
    const qint64 size = file.size();
    const qint64 tailStart = std::max<qint64>(0, size - 66 * 1024);
    if (!file.seek(tailStart))
        return false;
    const QByteArray tail = file.read(size - tailStart);
    std::optional<quint32> last;
    for (qsizetype at = tail.indexOf("OggS"); at >= 0; at = tail.indexOf("OggS", at + 1)) {
        const int length = oggPageLength(tail, at);
        if (length > 0 && at + length <= tail.size())
            last = oggSerial(tail, at);
    }
    // Another stream at the end than the one it started with: streams one after
    // another (an internet radio recording, each song a stream of its own).
    return last && !first.contains(*last);
}

bool isFilmstripFileName(const QString &path)
{
    return QFileInfo(path).suffix().compare(QLatin1String("flm"), Qt::CaseInsensitive) == 0;
}

Route::RawPictures filmstripOf(const QString &path)
{
    QFile file;
    if (!openToRead(file, path))
        return {};
    const qint64 size = file.size();
    if (size < 36 || !file.seek(size - 36))
        return {};
    const QByteArray footer = file.read(36);
    if (footer.size() != 36 || !footer.startsWith("Rand"))
        return {};
    const auto u16 = [&](int at) { return int(quint8(footer[at])) << 8 | quint8(footer[at + 1]); };
    const quint32 pictures = quint32(u16(4)) << 16 | quint32(u16(6));
    // Packing 0 (FFmpeg reads no other); 2 bytes FFmpeg skips; the width,
    // height, leading and pictures a second.
    if (u16(8) != 0)
        return {};
    Route::RawPictures layout;
    layout.width = u16(12);
    layout.height = u16(14);
    const int leading = u16(16);
    layout.rate = u16(18);
    layout.pictureBytes = qint64(layout.width) * (layout.height + leading) * 4;
    // What mpv's reader takes (demux/demux_raw.c): up to 8192 by 8192, up
    // to 1000 pictures a second, a picture of up to 8192 x 8192 x 4 bytes.
    constexpr qint64 kMostBytes = 8192LL * 8192 * 4;
    if (layout.width < 1 || layout.width > 8192 || layout.height < 1 || layout.height > 8192 || layout.rate < 1
        || layout.rate > 1000 || layout.pictureBytes > kMostBytes || pictures == 0
        || qint64(pictures - 1) * layout.pictureBytes + qint64(layout.width) * layout.height * 4 > size - 36)
        return {};
    return layout;
}

bool isVivoFileName(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    return suffix == QLatin1String("viv") || suffix == QLatin1String("vivo");
}

bool isVivo(const QString &path)
{
    QFile file;
    if (!openToRead(file, path))
        return false;
    // As FFmpeg's reader tells it (libavformat/vivo.c, vivo_probe()): a 0
    // byte (packet type 0, sequence 0), the text's length in one or two
    // bytes of 7 bits, then "\r\nVersion:Vivo/" and the version's digit.
    const QByteArray head = file.read(19);
    if (head.size() < 3 || head[0] != 0)
        return false;
    int at = 1;
    quint8 c = quint8(head[at++]);
    int length = c & 0x7F;
    if (c & 0x80) {
        c = quint8(head[at++]);
        length = length << 7 | (c & 0x7F);
    }
    if ((c & 0x80) || length > 1024 || length < 21)
        return false;
    at += 2;   // "\r\n"
    return head.size() >= at + 14 && head.mid(at, 13) == "Version:Vivo/" && head[at + 13] >= '0'
           && head[at + 13] <= '2';
}

bool isPs2StreamFileName(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    return suffix == QLatin1String("ss2") || suffix == QLatin1String("ads");
}

bool isPs2Stream(const QString &path)
{
    QFile file;
    if (!openToRead(file, path))
        return false;
    // As FFmpeg's reader tells it (libavformat/ads.c, ads_probe()).
    const QByteArray head = file.read(36);
    return head.size() == 36 && head.startsWith("SShd") && head.mid(32, 4) == "SSbd";
}

bool isXwmaFileName(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    return suffix == QLatin1String("xwm") || suffix == QLatin1String("xwma");
}

bool isXwma(const QString &path)
{
    QFile file;
    if (!openToRead(file, path))
        return false;
    // As FFmpeg's reader tells it (libavformat/xwma.c, xwma_probe()).
    const QByteArray head = file.read(12);
    return head.size() == 12 && head.startsWith("RIFF") && head.mid(8, 4) == "XWMA";
}

bool isFlacFileName(const QString &path)
{
    return QFileInfo(path).suffix().compare(QLatin1String("flac"), Qt::CaseInsensitive) == 0;
}

bool isFlacOfBigFrames(const QString &path)
{
    // What FFmpeg's parser of FLAC holds to find a frame's start in
    // (libavcodec/flac_parser.c, flac_parse_init()), less what it may lack
    // of the header there: it is handed 1 KB at a time.
    constexpr quint32 kFindsAStartWithin = 13 * 8192 - 2048;
    QFile file;
    if (!openToRead(file, path))
        return false;
    // After any ID3v2 tags, which FFmpeg steps over: "fLaC", then the first
    // block's header (4 bytes), always the stream's description: the least
    // and the most samples a frame holds (2 bytes each), then the bytes
    // (3 each; 0: not known).
    QByteArray head = file.read(18);
    for (qint64 tags = 0; head.size() == 18; head = file.read(18)) {
        const qint64 tag = medialength::id3v2Bytes(reinterpret_cast<const uchar *>(head.constData()));
        if (tag == 0)
            break;
        tags += tag;
        if (!file.seek(tags))
            return false;
    }
    if (head.size() != 18 || !head.startsWith("fLaC") || (head.at(4) & 0x7f) != 0)
        return false;
    const auto byte = [&](int i) { return quint32(quint8(head.at(i))); };
    return (byte(15) << 16 | byte(16) << 8 | byte(17)) > kFindsAStartWithin;
}

bool isOnNetworkDrive(const QString &path)
{
#ifdef Q_OS_WIN
    QString native = QDir::toNativeSeparators(path);
    if (native.startsWith(QLatin1String("\\\\?\\UNC\\"), Qt::CaseInsensitive))
        return true;
    if (native.startsWith(QLatin1String("\\\\?\\")))
        native.remove(0, 4);
    if (native.startsWith(QLatin1String("\\\\")))
        return true;
    return native.size() >= 2 && native.at(1) == QLatin1Char(':')
           && GetDriveTypeW((native.left(2).toStdWString() + L"\\").c_str()) == DRIVE_REMOTE;
#elif defined(Q_OS_LINUX)
    // Of mpv's own list: NFS, SMB (three kinds) and FUSE.
    struct statfs fs;
    if (statfs(QFile::encodeName(path).constData(), &fs) != 0)
        return false;
    constexpr quint32 kNetwork[] = {0x6969, 0x517B, 0xFF534D42, 0xFE534D42, 0x65735546};
    return std::find(std::begin(kNetwork), std::end(kNetwork), quint32(fs.f_type)) != std::end(kNetwork);
#else
    struct statfs fs;
    return statfs(QFile::encodeName(path).constData(), &fs) == 0 && !(fs.f_flags & MNT_LOCAL);
#endif
}

bool isWestwoodAudFileName(const QString &path)
{
    return QFileInfo(path).suffix().compare(QLatin1String("aud"), Qt::CaseInsensitive) == 0;
}

bool isWestwoodAud(const QString &path)
{
    QFile file;
    if (!openToRead(file, path))
        return false;
    // As FFmpeg's reader tells it (libavformat/westwood_aud.c, wsaud_probe()).
    const QByteArray head = file.read(20);
    if (head.size() != 20)
        return false;
    const auto byte = [&](int i) { return quint32(quint8(head.at(i))); };
    const quint32 rate = byte(0) | byte(1) << 8;
    const quint32 mark = byte(16) | byte(17) << 8 | byte(18) << 16 | byte(19) << 24;
    return rate >= 8000 && rate <= 48000 && !(byte(10) & 0xFC) && (byte(11) == 1 || byte(11) == 99)
           && mark == 0x0000DEAF;
}

bool isUnindexedFilmFileName(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    // .nsa: Winamp's Nullsoft Streaming Audio, NSV with no picture.
    return suffix == QLatin1String("nuv") || suffix == QLatin1String("thp") || suffix == QLatin1String("nsv")
           || suffix == QLatin1String("nsa");
}

bool isUnindexedFilm(const QString &path)
{
    QFile file;
    if (!openToRead(file, path))
        return false;
    // As FFmpeg's readers tell them (their read_probe()), by the name each
    // is offered by.
    const QByteArray head = file.read(12);
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix == QLatin1String("nuv"))
        return head == QByteArray("NuppelVideo", 12) || head == QByteArray("MythTVVideo", 12);
    if (suffix == QLatin1String("thp"))
        return head.startsWith(QByteArray("THP", 4));
    if (suffix == QLatin1String("nsv") || suffix == QLatin1String("nsa"))
        return head.startsWith("NSVf") || head.startsWith("NSVs");
    return false;
}

bool isTiVoFileName(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    return suffix == QLatin1String("ty") || suffix == QLatin1String("ty+");
}

bool isTiVoRecording(const QString &path)
{
    QFile file;
    if (!openToRead(file, path))
        return false;
    // As FFmpeg's reader tells it (libavformat/ty.c, ty_probe()): a part
    // header (F5 46 7A BD, 2, the chunk size 128 KB) at the start of a
    // chunk, the first one here.
    static const char kPartHeader[] = "\xF5\x46\x7A\xBD\0\0\0\x02\0\x02\0\0";
    return file.read(12) == QByteArray(kPartHeader, 12);
}

bool isDahuaExportFileName(const QString &path)
{
    return QFileInfo(path).suffix().compare(QLatin1String("dav"), Qt::CaseInsensitive) == 0;
}

bool isDahuaExport(const QString &path)
{
    QFile file;
    if (!openToRead(file, path))
        return false;
    // As FFmpeg's reader tells it (libavformat/dhav.c, dhav_probe()).
    const QByteArray head = file.read(5);
    if (head.startsWith("DAHUA"))
        return true;
    const auto type = head.size() > 4 ? quint8(head.at(4)) : 0;
    return head.startsWith("DHAV") && (type == 0xf0 || type == 0xf1 || type == 0xfc || type == 0xfd);
}

bool isMusepackFileName(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    return suffix == QLatin1String("mpc") || suffix == QLatin1String("mpp") || suffix == QLatin1String("mp+");
}

bool isMotionJpegFileName(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    return suffix == QLatin1String("mjpeg") || suffix == QLatin1String("mjpg") || suffix == QLatin1String("mjp");
}

bool isSoundOnlyRoq(const QString &path)
{
    QFile file;
    if (!openToRead(file, path))
        return false;
    // The file's header: chunk 0x1084, size 0xffffffff, frames a second.
    const QByteArray head = file.read(8);
    if (head.size() < 8 || !head.startsWith(QByteArray("\x84\x10\xff\xff\xff\xff", 6)))
        return false;
    // Then chunks of an id (2 bytes), a size (4) and an argument (2), all
    // little-endian: sound is 0x1020 (mono) or 0x1021 (stereo); a picture
    // starts with its size (0x1001) before its first frame. The first 16
    // chunks, or all of a shorter file, must all be sound.
    const auto le = [](const QByteArray &b, int at, int bytes) {
        quint32 v = 0;
        for (int i = bytes - 1; i >= 0; --i)
            v = v << 8 | quint8(b[at + i]);
        return v;
    };
    int sound = 0;
    for (qint64 at = 8; sound < 16; ++sound) {
        if (!file.seek(at))
            return false;
        const QByteArray chunk = file.read(8);
        if (chunk.isEmpty())
            break;   // the end of the file
        if (chunk.size() < 8)
            return false;
        const quint32 id = le(chunk, 0, 2);
        if (id != 0x1020 && id != 0x1021)
            return false;
        at += 8 + qint64(le(chunk, 2, 4));
    }
    return sound > 0;
}

namespace {

// The length of the SBC or mSBC frame whose header starts `h` (3 bytes), as
// FFmpeg's parser reads it (libavcodec/sbc_parser.c; the same count as
// medialength::countBluetoothSound()), or 0 where no frame starts.
int sbcFrameLength(const uchar *h)
{
    if (h[0] == 0xAD && h[1] == 0 && h[2] == 0)
        return 57;   // mSBC
    if (h[0] != 0x9C || h[2] == 0)
        return 0;    // no SBC sync byte, or a bitpool of 0
    const int blocks = (((h[1] >> 4) & 3) + 1) * 4;
    const int mode = (h[1] >> 2) & 3;   // mono, dual channel, stereo, joint stereo
    const int subbands = ((h[1] & 1) + 1) * 4;
    const int channels = mode == 0 ? 1 : 2;
    return 4 + subbands * channels / 2 + (((mode == 1) + 1) * blocks * h[2] + (mode == 3) * subbands + 7) / 8;
}

// Whether `file`, from its start, holds a whole SBC or mSBC frame followed
// by another frame's header, or by the file's end.
bool startsWithSbcFrames(QFile &file)
{
    // The longest SBC frame: 16 blocks, 8 subbands, two channels coded
    // apart (dual channel), a bitpool of 255: 1,032 bytes.
    const QByteArray head = file.read(1100);
    const auto *bytes = reinterpret_cast<const uchar *>(head.constData());
    if (head.size() < 3)
        return false;
    const int first = sbcFrameLength(bytes);
    if (first == 0 || head.size() < first)
        return false;
    if (head.size() == first)
        return true;   // a file of one frame
    return head.size() >= first + 3 && sbcFrameLength(bytes + first) != 0;
}

} // namespace

QString weaklyFoundFormat(const QString &path)
{
    const WeakSuffix kind = weakSuffix(path);
    if (kind == WeakSuffix::None)
        return {};
    QFile file;
    if (!openToRead(file, path))
        return {};
    if (kind == WeakSuffix::Sbc)
        return startsWithSbcFrames(file) ? QStringLiteral("sbc") : QString();
    const QByteArray head = file.read(4);
    if (head.size() < 4)
        return {};
    if (kind == WeakSuffix::Avr)
        return head == "2BIT" ? QStringLiteral("avr") : QString();
    if (kind == WeakSuffix::Ulw) {
        // µ-law in a file with a header of its own, whose rate and channels
        // FFmpeg reads from it: Sun's audio (".snd", au.c), WAV ("RIFF",
        // "RIFX", "RF64" or "BW64", wavdec.c), Sony's Wave64 ("riff",
        // w64.c), AIFF-C ("FORM", aiffdec.c), Apple's Core Audio Format
        // ("caff", cafdec.c) and NIST SPHERE ("NIST", nistspheredec.c).
        // Read as raw µ-law at 8 kHz, a 16 kHz stereo WAV played four times
        // as long, its header a click.
        static const char *const kOwnHeaders[] = {".snd", "RIFF", "RIFX", "RF64", "BW64", "riff", "FORM", "caff", "NIST"};
        for (const char *own : kOwnHeaders) {
            if (head == QByteArray(own, 4))
                return {};
        }
        return QStringLiteral("mulaw");
    }
    const quint8 id = quint8(head[3]);
    const bool packet = head.startsWith(QByteArray("\x00\x00\x01", 3))
                        && ((id >= 0xe0 && id <= 0xef) || (id >= 0xc0 && id <= 0xdf) || id == 0xbd);
    return packet ? QStringLiteral("mpeg") : QString();
}

bool isRawMotionJpeg(const QString &path)
{
    QFile file;
    if (!openToRead(file, path))
        return false;
    return file.read(3) == QByteArray("\xff\xd8\xff", 3);
}

// On Windows not with QFile's own open, which shares only read and write
// (FILE_SHARE_READ | FILE_SHARE_WRITE, qtbase's qfsfileengine_win.cpp):
// mpv's own file stream adds FILE_SHARE_DELETE (mpv's osdep/io.c), so a file
// that plays can be deleted or renamed in File Explorer, and so can these.
// The path comes as the player handed it to mpv, with the \\?\ prefix if
// it is long (MpvPlayer::pathForMpv()).
bool openToRead(QFile &file, const QString &path, bool unbuffered)
{
    const QIODevice::OpenMode mode = unbuffered ? QIODevice::ReadOnly | QIODevice::Unbuffered : QIODevice::ReadOnly;
#ifdef Q_OS_WIN
    const std::wstring native = QDir::toNativeSeparators(path).toStdWString();
    const HANDLE handle = CreateFileW(native.c_str(), GENERIC_READ,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return false;
    const int fd = _open_osfhandle(intptr_t(handle), _O_RDONLY | _O_BINARY);
    if (fd < 0) {
        CloseHandle(handle);
        return false;
    }
    if (!file.open(fd, mode, QFileDevice::AutoCloseHandle)) {
        _close(fd);   // closes the handle too
        return false;
    }
    return true;
#else
    file.setFileName(path);
    return file.open(mode);
#endif
}

// What OnLoad's thread and a file's check share: the check runs on a
// thread of its own, which OnLoad doesn't wait for when it closes, since
// reading a header can wait as long as the drive does.
struct OnLoad::Shared {
    std::mutex mutex;
    std::condition_variable changed;
    bool stop = false;      // OnLoad closes
    quint64 asked = 0;      // checks started
    quint64 answered = 0;   // the last one that finished
    quint64 abandoned = 0;  // the last one nobody waits for (abandonAllBut())
    QString path;           // the file of the last one started
    Route route;            // its answer
};

OnLoad::OnLoad(mpv_handle *mpv)
    : m_client(mpv_create_client(mpv, "local-streams")), m_shared(std::make_shared<Shared>())
{
    if (!m_client)
        return;
    // Only the hook, a file that has loaded and the end wake this thread.
    for (int id = 1; id < 64; ++id) {
        if (id != MPV_EVENT_HOOK && id != MPV_EVENT_FILE_LOADED && id != MPV_EVENT_SHUTDOWN)
            mpv_request_event(m_client, mpv_event_id(id), 0);
    }
    m_ok = mpv_hook_add(m_client, kOnLoadHook, "on_load", 0) >= 0;
    // Without it, IAMF surround sound plays its first sub-stream, as mpv
    // chooses: a file still plays.
    if (m_ok && mpv_hook_add(m_client, kOnPreloadedHook, "on_preloaded", 0) < 0)
        qWarning("mpv: no on_preloaded hook: IAMF surround sound plays its front pair alone, "
                 "and a VR name counts only in MP4 and Matroska files");
    if (m_ok)
        m_thread = std::thread([this] { run(); });
}

OnLoad::~OnLoad()
{
    if (!m_client)
        return;
    {
        const std::lock_guard<std::mutex> lock(m_shared->mutex);
        m_shared->stop = true;
    }
    m_shared->changed.notify_all();
    mpv_wakeup(m_client);
    if (m_thread.joinable())
        m_thread.join();
    // A file that came in meanwhile goes on as it is.
    for (;;) {
        const mpv_event *event = mpv_wait_event(m_client, 0);
        if (event->event_id == MPV_EVENT_NONE || event->event_id == MPV_EVENT_SHUTDOWN)
            break;
        if (event->event_id == MPV_EVENT_HOOK)
            mpv_hook_continue(m_client, static_cast<const mpv_event_hook *>(event->data)->id);
    }
    mpv_destroy(m_client);
}

bool sameFileName(const QString &a, const QString &b, bool windows)
{
    if (!windows)
        return a == b;
    const auto plain = [](const QString &name) {
        // (Not QDir::fromNativeSeparators(): it changes nothing off Windows,
        // where the test of this runs too.)
        QString s = name;
        s.replace(QLatin1Char('\\'), QLatin1Char('/'));
        if (s.startsWith(QLatin1String("//?/UNC/"), Qt::CaseInsensitive))
            s = QLatin1String("//") + s.mid(8);
        else if (s.startsWith(QLatin1String("//?/")))
            s = s.mid(4);
        return s;
    };
    return plain(a).compare(plain(b), Qt::CaseInsensitive) == 0;
}

Route OnLoad::routeOf(const QString &path)
{
    return lookOf(path, [](const QString &file, const std::function<bool()> &goOn) {
        // Here, where the player can go on to another file meanwhile. Beside
        // the look at the file, so that a slow disk is waited for once; its
        // end is waited for as this returns.
        const std::future<void> folder = std::async(std::launch::async, disklooks::askFolderOf, file);
        return mayGoThroughAStream(file) ? routeFor(file, goOn) : Route();
    });
}

Route OnLoad::lookOf(const QString &path,
                     const std::function<Route(const QString &, const std::function<bool()> &)> &look)
{
    quint64 ticket;
    {
        const std::lock_guard<std::mutex> lock(m_shared->mutex);
        ticket = ++m_shared->asked;
        m_shared->path = path;
    }
    // Counted until it ends (DiskLooks.h): OnLoad doesn't wait for it as
    // it closes, and so neither may the app's end.
    disklooks::start(disklooks::kStreamRouteName, [shared = m_shared, path, ticket, look] {
        // A look that reads much (TsJoins.h) stops once nobody waits for it:
        // OnLoad closes (the app quits), mpv was asked for another file, or
        // another file's look has started.
        const Route route = look(path, [&shared, ticket] {
            const std::lock_guard<std::mutex> lock(shared->mutex);
            return !shared->stop && shared->abandoned < ticket && ticket == shared->asked;
        });
        {
            const std::lock_guard<std::mutex> lock(shared->mutex);
            if (ticket < shared->asked)
                return;   // abandoned, and another file's has started since
            shared->answered = ticket;
            shared->route = route;
        }
        shared->changed.notify_all();
    });
    std::unique_lock<std::mutex> lock(m_shared->mutex);
    const auto answered = [&] { return m_shared->answered == ticket; };
    m_shared->changed.wait(lock, [&] { return m_shared->stop || answered() || m_shared->abandoned >= ticket; });
    return m_shared->stop || !answered() ? Route() : m_shared->route;
}

void OnLoad::abandonAllBut(const QString &path)
{
    {
        const std::lock_guard<std::mutex> lock(m_shared->mutex);
#ifdef Q_OS_WIN
        constexpr bool kWindows = true;
#else
        constexpr bool kWindows = false;
#endif
        // The file mpv is opening now is `path`, which mpv may spell in its
        // own way (sameFileName()): its own look goes on.
        if (sameFileName(m_shared->path, path, kWindows) || m_shared->answered == m_shared->asked)
            return;
        m_shared->abandoned = m_shared->asked;
    }
    m_shared->changed.notify_all();
}

namespace {

// mpv's track list, as maps of what each track's entry says: its type, id,
// codec, channels, and whether mpv marks it dependent. Or another list of
// mpv's of that shape (its "decoder-list").
QVariantList trackList(mpv_handle *client, const char *name = "track-list")
{
    QVariantList tracks;
    mpv_node node{};
    if (mpv_get_property(client, name, MPV_FORMAT_NODE, &node) < 0)
        return tracks;
    if (node.format == MPV_FORMAT_NODE_ARRAY) {
        for (int i = 0; i < node.u.list->num; ++i) {
            const mpv_node &entry = node.u.list->values[i];
            if (entry.format != MPV_FORMAT_NODE_MAP)
                continue;
            QVariantMap track;
            for (int k = 0; k < entry.u.list->num; ++k) {
                const mpv_node &v = entry.u.list->values[k];
                const QString key = QString::fromUtf8(entry.u.list->keys[k]);
                if (v.format == MPV_FORMAT_STRING)
                    track.insert(key, QString::fromUtf8(v.u.string));
                else if (v.format == MPV_FORMAT_FLAG)
                    track.insert(key, bool(v.u.flag));
                else if (v.format == MPV_FORMAT_INT64)
                    track.insert(key, qlonglong(v.u.int64));
            }
            tracks << track;
        }
    }
    mpv_free_node_contents(&node);
    return tracks;
}

// At mpv's "on_preloaded": a file whose header the player doesn't read
// (MPEG-TS, AVI, raw frames: any but containercrop::mayHaveCrop()'s) in its
// flat VR view, if its name says it is VR or the viewer chose so. mpv knows
// the size of its frames by now, which the name has to fit, and has shown
// none of them. Reads nothing of the file.
void showNamedVrFlat(mpv_handle *client)
{
    char *name = mpv_get_property_string(client, "path");
    const QString path = QString::fromUtf8(name);
    mpv_free(name);
    if (path.isEmpty() || path.contains(QLatin1String("://")))
        return;
    // The first video track, as in the files whose headers are read; never a
    // sound file's cover.
    const QVariantList tracks = trackList(client);
    for (const QVariant &entry : tracks) {
        const QVariantMap track = entry.toMap();
        if (track.value(QStringLiteral("type")) != QLatin1String("video") || track.value(QStringLiteral("albumart")).toBool())
            continue;
        const QSize frame(track.value(QStringLiteral("demux-w")).toInt(), track.value(QStringLiteral("demux-h")).toInt());
        if (const vrview::Layout vr = vrLayoutFor({}, path, frame, frame); vr.isVr())
            applyPicture(client, {}, vr, frame);
        return;
    }
}

} // namespace

bool OnLoad::joinSplitSound()
{
    // A local file (as the player handed it to mpv; mpv may read it through
    // one of the streams) whose sound mpv shows split among tracks it marks
    // dependent: IAMF's sub-streams. Anything else is left as mpv chooses,
    // with no look at the disk.
    char *name = mpv_get_property_string(m_client, "path");
    if (!name)
        return false;
    const QString path = QString::fromUtf8(name);
    mpv_free(name);
    if (path.contains(QLatin1String("://")) || !iamfmix::mayHoldIamf(path))
        return false;
    const QVariantList tracks = trackList(m_client);
    if (!iamfmix::hasSplitSound(tracks))
        return false;
    startuptrace::mark("IAMF layout look starts");
    const Route route = lookOf(path, [](const QString &p, const std::function<bool()> &) {
        Route r;
        r.iamf = iamfmix::layoutOfFile(p);
        return r;
    });
    startuptrace::mark("IAMF layout look done");
    // For this file only (mpv sets it back when the file ends); a graph is
    // made only from tracks mpv has, as a graph that names one it lacks
    // would stop the file playing.
    const QString graph = iamfmix::graphFor(route.iamf, tracks);
    if (graph.isEmpty())
        return false;
    mpv_set_property_string(m_client, "file-local-options/lavfi-complex", graph.toUtf8().constData());
    return true;
}

static QString stringProperty(mpv_handle *mpv, const char *name)
{
    char *value = mpv_get_property_string(mpv, name);
    const QString text = QString::fromUtf8(value);
    mpv_free(value);
    return text;
}

bool OnLoad::mixAmbisonicSound(const ambisonic::Sound &sound)
{
    if (sound.isEmpty())
        return false;
    char *aid = mpv_get_property_string(m_client, "aid");
    const bool chooses = aid && std::strcmp(aid, "auto") == 0;
    mpv_free(aid);
    qint64 id = 0;
    const QVariantList tracks = trackList(m_client);
    QByteArray filter = chooses ? ambisonic::filterFor(sound, tracks, &id) : QByteArray();
    // With languages asked for (--mpv-option=alang=…), mpv may choose another
    // track than `id`.
    if (filter.isEmpty() || !soundchoice::languageAllows(tracks, id, stringProperty(m_client, "alang")))
        return false;
    // Ahead of the filters that are set already (--mpv-option=af=…), which
    // the file's own list would take the place of.
    if (char *others = mpv_get_property_string(m_client, "af")) {
        if (*others)
            filter += ',' + QByteArray(others);
        mpv_free(others);
    }
    qInfo("mpv: sound track %lld turns with the view: played as stereo", qlonglong(id));
    // For this file only, and for this track: another would be mixed wrong.
    mpv_set_property_string(m_client, "file-local-options/aid", QByteArray::number(id).constData());
    mpv_set_property_string(m_client, "file-local-options/af", filter.constData());
    return true;
}

void OnLoad::chooseDecodableSound()
{
    // Only where mpv is to choose the sound itself, no track asked for.
    // (Called where joinSplitSound() joined nothing: no graph chooses.)
    char *aid = mpv_get_property_string(m_client, "aid");
    const bool chooses = aid && std::strcmp(aid, "auto") == 0;
    mpv_free(aid);
    if (!chooses)
        return;
    // The engine's decoders don't change while it runs: read once.
    if (!m_decodersRead) {
        m_decoders = soundchoice::decoderCodecs(trackList(m_client, "decoder-list"));
        m_decodersRead = true;
    }
    const qint64 id = soundchoice::playableInstead(trackList(m_client), m_decoders);
    if (id <= 0)
        return;
    qInfo("mpv: no decoder for the sound track it would choose: sound track %lld plays instead", qlonglong(id));
    // For this file only: mpv sets it back to "auto" when the file ends.
    mpv_set_property_string(m_client, "file-local-options/aid", QByteArray::number(id).constData());
}

void OnLoad::run()
{
    const auto stopping = [this] {
        const std::lock_guard<std::mutex> lock(m_shared->mutex);
        return m_shared->stop;
    };
    // Once a file has been held whole (Route::holdAll), mpv keeps what it
    // held when the file ends: mpv 0.38 and newer put each packet it lets go
    // of in a pool for reuse, with its data, and the pool doesn't shrink
    // with the next file's smaller cache. After a 4-hour recording that is
    // about 500 MB, until the player closes on mpv 0.41, or for a minute or
    // two of the next file on the newer mpv in the Windows and Mac builds,
    // which frees 64 old packets for each new one. mpv empties the pool when
    // a demuxer's cache limits shrink while it runs (thread_work() in
    // demux/demux.c), so the next file that is not held whole has its limit
    // of what it keeps behind made 1 byte smaller, once it has loaded: its
    // cache is the same, and the pool is let go at once. (mpv 0.37 has no
    // pool: there the memory is free already.)
    bool heldWhole = false;   // a file was held whole since the pool was emptied
    bool letGoOnLoad = false; // the file being opened empties it
    ambisonic::Sound ambisonicSound;   // its (Route::ambisonic)
    bool frameRead = false;   // its header was read for its frame, and so for VR (Route::vrFrame)
    for (;;) {
        const mpv_event *event = mpv_wait_event(m_client, -1);
        if (event->event_id == MPV_EVENT_SHUTDOWN)
            break;
        if (event->event_id == MPV_EVENT_FILE_LOADED && letGoOnLoad && !stopping()) {
            letGoOnLoad = false;
            heldWhole = false;
            int64_t back = 0;
            if (mpv_get_property(m_client, "demuxer-max-back-bytes", MPV_FORMAT_INT64, &back) >= 0 && back > 0)
                mpv_set_property_string(m_client, "file-local-options/demuxer-max-back-bytes",
                                        QByteArray::number(qint64(back - 1)).constData());
        }
        if (event->event_id == MPV_EVENT_HOOK && event->reply_userdata == kOnLoadHook) {
            bool holdsAll = false;
            frameRead = false;
            ambisonicSound = {};
            const uint64_t id = static_cast<const mpv_event_hook *>(event->data)->id;
            // The name mpv is about to open: what the player handed it. A
            // local file that needs one of the streams is opened through it
            // instead; mpv still reports the file by its own name.
            char *name = stopping() ? nullptr : mpv_get_property_string(m_client, "stream-open-filename");
            if (name) {
                const QString path = QString::fromUtf8(name);
                mpv_free(name);
                if (!path.contains(QLatin1String("://"))) {
                    startuptrace::mark("header look starts (crop, stream)");
                    const Route route = routeOf(path);
                    startuptrace::mark("header look done");
                    if (route.copyProtected) {
                        qInfo("mpv: not opened, all of it is copy-protected");
                        mpv_set_property_string(m_client, "stream-open-filename", kNotOpened);
                    } else if (!route.url.isEmpty())
                        mpv_set_property_string(m_client, "stream-open-filename", route.url.toUtf8().constData());
                    // For this file only: mpv sets them back when the file ends.
                    if (!route.lavfFormat.isEmpty())
                        mpv_set_property_string(m_client, "file-local-options/demuxer-lavf-format",
                                                route.lavfFormat.toUtf8().constData());
                    if (!route.lavfOptions.isEmpty())
                        mpv_set_property_string(m_client, "file-local-options/demuxer-lavf-o",
                                                route.lavfOptions.constData());
                    if (!route.streamBuffer.isEmpty())
                        mpv_set_property_string(m_client, "file-local-options/stream-buffer-size",
                                                route.streamBuffer.constData());
                    if (route.readWhole) {
                        mpv_set_property_string(m_client, "file-local-options/demuxer-readahead-secs",
                                                kWholeFileReadahead);
                        mpv_set_property_string(m_client, "file-local-options/demuxer-seekable-cache", "yes");
                    }
                    if (route.readAhead) {
                        // In place of "auto" alone: a yes or no given with
                        // --mpv-option stands, as for any other film.
                        char *cache = mpv_get_property_string(m_client, "cache");
                        if (cache && std::strcmp(cache, "auto") == 0)
                            mpv_set_property_string(m_client, "file-local-options/cache", "yes");
                        mpv_free(cache);
                    }
                    holdsAll = route.holdAll;
                    if (route.holdAll) {
                        mpv_set_property_string(m_client, "file-local-options/demuxer-max-bytes",
                                                route.holdBytes.isEmpty() ? kHoldAllBytes
                                                                          : route.holdBytes.constData());
                        mpv_set_property_string(m_client, "file-local-options/demuxer-max-back-bytes",
                                                route.holdBackBytes.isEmpty() ? kHoldAllBackBytes
                                                                              : route.holdBackBytes.constData());
                        mpv_set_property_string(m_client, "file-local-options/demuxer-donate-buffer", "yes");
                    }
                    frameRead = route.vrFrame.isValid();
                    ambisonicSound = route.ambisonic;
                    if (route.crop.isValid() || route.vr.isVr())
                        applyPicture(m_client, route.crop, route.vr, route.vrFrame);
                    if (route.mkvStartAtZero)
                        mpv_set_property_string(m_client, "file-local-options/demuxer-mkv-probe-start-time", "no");
                    if (route.findStart)
                        mpv_set_property_string(m_client, "file-local-options/demuxer-lavf-probe-info", "yes");
                    if (route.matroskaByLavf) {
                        qInfo("mpv: Matroska written live, with short marks for its sizes: read by FFmpeg's reader");
                        mpv_set_property_string(m_client, "file-local-options/demuxer", "lavf");
                    }
                    if (route.picturesOwnClock)
                        mpv_set_property_string(m_client, "file-local-options/video-sync", "desync");
                    if (route.rawPictures.isValid()) {
                        const Route::RawPictures &raw = route.rawPictures;
                        mpv_set_property_string(m_client, "file-local-options/demuxer-rawvideo-w",
                                                QByteArray::number(raw.width).constData());
                        mpv_set_property_string(m_client, "file-local-options/demuxer-rawvideo-h",
                                                QByteArray::number(raw.height).constData());
                        mpv_set_property_string(m_client, "file-local-options/demuxer-rawvideo-fps",
                                                QByteArray::number(raw.rate).constData());
                        mpv_set_property_string(m_client, "file-local-options/demuxer-rawvideo-mp-format", "rgba");
                        mpv_set_property_string(m_client, "file-local-options/demuxer-rawvideo-size",
                                                QByteArray::number(raw.pictureBytes).constData());
                        mpv_set_property_string(m_client, "file-local-options/demuxer", "rawvideo");
                    }
                    if (!route.song.isEmpty()) {
                        // A list of one, as a node: a path is never split
                        // at a separator of mpv's lists (":" or ";").
                        const QByteArray song = route.song.toUtf8();
                        mpv_node item{};
                        item.format = MPV_FORMAT_STRING;
                        item.u.string = const_cast<char *>(song.constData());
                        mpv_node_list list{};
                        list.num = 1;
                        list.values = &item;
                        mpv_node songs{};
                        songs.format = MPV_FORMAT_NODE_ARRAY;
                        songs.u.list = &list;
                        mpv_set_property(m_client, "file-local-options/audio-files", MPV_FORMAT_NODE, &songs);
                    }
                    if (route.ignoreTimes) {
                        mpv_set_property_string(m_client, "file-local-options/correct-pts", "no");
                        if (route.frameRate > 0)
                            mpv_set_property_string(m_client, "file-local-options/container-fps-override",
                                                    QByteArray::number(route.frameRate, 'g', 17).constData());
                    }
                }
            }
            letGoOnLoad = heldWhole && !holdsAll;
            heldWhole = heldWhole || holdsAll;
            mpv_hook_continue(m_client, id);
        }
        if (event->event_id == MPV_EVENT_HOOK && event->reply_userdata == kOnPreloadedHook) {
            const uint64_t id = static_cast<const mpv_event_hook *>(event->data)->id;
            if (!stopping() && !joinSplitSound() && !mixAmbisonicSound(ambisonicSound))
                chooseDecodableSound();
            if (!stopping() && !frameRead)
                showNamedVrFlat(m_client);
            mpv_hook_continue(m_client, id);
        }
        if (stopping())
            break;   // ~OnLoad() continues what is left
    }
}

} // namespace localstreams
