// MpvPlayer against real files, with libmpv decoding headless (vo=null,
// ao=null). Proves libmpv is linked, loads on this OS, decodes H.264/AAC/Opus,
// plays MIDI through the app's synthesizer, and reports what the UI and the
// window-size logic rely on.

#include "VrScene.h"
#include "HoldMpv.h"
#include "Skip.h"
#include "ThreadStall.h"
#include "player/AmigaSound.h"
#include "player/CloudFiles.h"
#include "player/DiskLooks.h"
#include "player/DssEnd.h"
#include "player/GrowingMatroska.h"
#include "player/LocalStreams.h"
#include "player/MediaLength.h"
#include "player/MidiStream.h"
#include "player/MpvPlayer.h"
#include "player/MpvPlayerTestHooks.h"
#include "player/Ra144TimeFix.h"
#include "player/RealAudio1.h"
#include "player/RealMediaIndex.h"
#include "player/SoundLength.h"
#include "player/TiVoClock.h"
#include "player/TsJoins.h"
#include "player/VrFinder.h"
#include "player/VrShader.h"
#include "player/WavHeaderFix.h"

#include <mpv/client.h>
#include <mpv/render.h>

#include <QBuffer>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QTest>
#include <QThread>
#include <QThreadPool>
#include <QTimer>
#include <QtEndian>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

#ifndef Q_OS_WIN
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#ifdef __GLIBC__
#include <malloc.h>   // mallinfo2()
#endif
#ifdef Q_OS_LINUX
#include <dlfcn.h>
#include <sys/vfs.h>
#endif

#include <atomic>
#include <mutex>

Q_DECLARE_METATYPE(vrview::Layout)

#ifdef Q_OS_LINUX
// True: every folder is a network share for the app, which asks this program's
// own statfs() (localstreams::isOnNetworkDrive()), in front of the C library's
// as in SlowDrive.cpp. mpv asks the C library, so what it does then is what
// the app has told it.
static std::atomic<bool> s_allOnNetworkDrive{false};
extern "C" int statfs(const char *path, struct statfs *buf) noexcept
{
    using Statfs = int (*)(const char *, struct statfs *);
    static const Statfs real = reinterpret_cast<Statfs>(dlsym(RTLD_NEXT, "statfs"));
    const int result = real(path, buf);
    if (result == 0 && s_allOnNetworkDrive)
        buf->f_type = 0x6969;   // NFS
    return result;
}
#endif

namespace {
QString media(const char *name)
{
    return QStringLiteral(VP_TEST_DATA_DIR "/") + QLatin1String(name);
}
// The 360 sample in `dir` under a name that says VR: at its small size the
// "360" that ends its own could be any film's (vrview::fromFileName()).
QString named360(const QTemporaryDir &dir, const QString &suffix)
{
    const QString path = dir.filePath(QStringLiteral("walk_VR_360.") + suffix);
    return QFile::copy(media("vrname_walk_360.") + suffix, path) ? path : QString();
}
constexpr int kTimeoutMs = 10000;
// A seek in sound decoded again from the file's start (MpvPlayer::sendSeek(),
// medialength::soundFromStart()): its time is the decode's, up to the place,
// and that is CPU. An hour of Olympus LP dictation (G.723.1) decoded to
// 3500 s took 1.5 s on one free core and 3 s on half of one; on GitHub's
// runners, with 16 or more busy tests on 4 cores, 1170 s of it took about
// 7 s and 3500 s more than 10 (18 December 2026). The tests wait for these
// as long as that, and say how long it took where it matters.
constexpr int kDecodeFromStartMs = 3 * kTimeoutMs;

// Bits written most significant first, as the headers of raw MPEG-4,
// H.263 and H.261 video are.
struct Bits
{
    QByteArray bytes;
    int used = 0;   // the bits of the last byte written so far (0: all 8)
    Bits &put(quint64 value, int n)
    {
        for (int i = n - 1; i >= 0; --i) {
            if (used == 0)
                bytes.append('\0');
            if ((value >> i) & 1)
                bytes[bytes.size() - 1] = char(uchar(bytes.back()) | (0x80 >> used));
            used = (used + 1) & 7;
        }
        return *this;
    }
    // MPEG-4's stuffing to the next byte: a 0, then 1s.
    Bits &stuff()
    {
        put(0, 1);
        while (used)
            put(1, 1);
        return *this;
    }
};

// Running as a Windows program under Wine (scripts/wine), not on Windows.
bool underWine()
{
#ifdef Q_OS_WIN
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    return ntdll && GetProcAddress(ntdll, "wine_get_version");
#else
    return false;
#endif
}

// Calls `before` as each timer event reaches `target`, before `target`
// takes it: what a timer's handler is about to read can be read first.
class BeforeTimerEvents : public QObject
{
public:
    BeforeTimerEvents(QObject *target, std::function<void()> before)
        : m_before(std::move(before))
    {
        target->installEventFilter(this);
    }
    bool eventFilter(QObject *, QEvent *event) override
    {
        if (event->type() == QEvent::Timer)
            m_before();
        return false;
    }

private:
    std::function<void()> m_before;
};

// Shows mpv's warnings and errors in the test output, for failures on CI.
void showLog(MpvPlayer &player)
{
    QObject::connect(&player, &MpvPlayer::logMessage, [](const QString &level, const QString &text) {
        qInfo("mpv %s: %s", qPrintable(level), qPrintable(text));
    });
}

// mpv's video decoder holds back a picture for each thread it decodes with,
// and mpv gives it a thread for each of the computer's logical processors
// and one more, up to 16 (mpv's mp_set_avcodec_threads()): playback of a file
// still being written stands still that many pictures short of what mpv has
// read, 0.1 s each in a film of 10 pictures a second. 0.5 s on GitHub's
// 4-core runners; 1.3 s on the owner's Mac and 1.6 s on the PC, where two
// tests that time such a stop failed (19 December 2026). Those decode with
// two threads, so that it stops at the same place on every computer.
void decodeWithTwoThreads(MpvPlayer &player)
{
    player.setMpvProperty(QStringLiteral("vd-lavc-threads"), 2);
}

// The picture mpv shows (decoded, before it is drawn), as 8-bit B, G, R and
// a byte left over, row after row (mpv's "screenshot-raw"); empty if mpv
// has none, or gave it in another form.
struct Picture {
    int width = 0;
    int height = 0;
    QByteArray bgr0;   // width * 4 bytes a row
};

Picture shownPicture(mpv_handle *mpv)
{
    const char *args[] = {"screenshot-raw", "video", nullptr};
    mpv_node result{};
    if (mpv_command_ret(mpv, args, &result) < 0)
        return {};
    const auto free = qScopeGuard([&] { mpv_free_node_contents(&result); });
    if (result.format != MPV_FORMAT_NODE_MAP)
        return {};
    Picture picture;
    qint64 stride = 0;
    const mpv_byte_array *data = nullptr;
    bool bgr0 = false;
    for (int i = 0; i < result.u.list->num; ++i) {
        const char *key = result.u.list->keys[i];
        const mpv_node &v = result.u.list->values[i];
        if (std::strcmp(key, "w") == 0 && v.format == MPV_FORMAT_INT64)
            picture.width = int(v.u.int64);
        else if (std::strcmp(key, "h") == 0 && v.format == MPV_FORMAT_INT64)
            picture.height = int(v.u.int64);
        else if (std::strcmp(key, "stride") == 0 && v.format == MPV_FORMAT_INT64)
            stride = v.u.int64;
        else if (std::strcmp(key, "format") == 0 && v.format == MPV_FORMAT_STRING)
            bgr0 = std::strcmp(v.u.string, "bgr0") == 0;
        else if (std::strcmp(key, "data") == 0 && v.format == MPV_FORMAT_BYTE_ARRAY)
            data = v.u.ba;
    }
    if (!bgr0 || !data || picture.width <= 0 || picture.height <= 0 || stride < picture.width * 4
        || qint64(data->size) < stride * picture.height)
        return {};
    for (int y = 0; y < picture.height; ++y)
        picture.bgr0.append(static_cast<const char *>(data->data) + y * stride, picture.width * 4);
    return picture;
}

// How far apart two pictures of one size are: the mean difference of their
// B, G and R values, 0 to 255 (-1: not the same size, or none).
double pictureDifference(const Picture &a, const Picture &b)
{
    if (a.bgr0.isEmpty() || a.width != b.width || a.height != b.height)
        return -1;
    const auto *x = reinterpret_cast<const uchar *>(a.bgr0.constData());
    const auto *y = reinterpret_cast<const uchar *>(b.bgr0.constData());
    qint64 sum = 0;
    for (qsizetype i = 0; i < a.bgr0.size(); ++i) {
        if (i % 4 != 3)
            sum += std::abs(int(x[i]) - int(y[i]));
    }
    return double(sum) / double(a.bgr0.size() / 4 * 3);
}

// The share of a picture that is flat mid-grey (what FFmpeg makes up for a
// picture the one decoded refers to and it hasn't got), 0 to 1.
double greyShare(const Picture &p)
{
    const auto *b = reinterpret_cast<const uchar *>(p.bgr0.constData());
    qsizetype grey = 0;
    for (qsizetype i = 0; i + 3 < p.bgr0.size(); i += 4) {
        const int blue = b[i], green = b[i + 1], red = b[i + 2];
        if (std::abs(red - green) < 10 && std::abs(green - blue) < 10 && red > 105 && red < 155)
            ++grey;
    }
    return p.bgr0.isEmpty() ? 0 : double(grey) / double(p.bgr0.size() / 4);
}

// The pictures mpv shows after exact seeks to `places` in the file at
// `path`, with an mpv core of its own that starts each seek from the
// file's start (hr-seek-demuxer-offset of 1000 s, nothing else set): the
// film as it is there, whatever the file's keyframes. A place at or past
// the end gives the last picture (keep-open: mpv holds it there). Empty on
// a failure.
std::vector<Picture> picturesFromTheStart(const QString &path, const std::vector<double> &places)
{
    mpv_handle *mpv = mpv_create();
    if (!mpv)
        return {};
    const auto destroy = qScopeGuard([&] { mpv_terminate_destroy(mpv); });
    for (const auto &[name, value] : {std::pair{"vo", "null"}, {"ao", "null"}, {"pause", "yes"}, {"config", "no"},
                                      {"terminal", "no"}, {"hwdec", "no"}, {"hr-seek", "yes"},
                                      {"hr-seek-demuxer-offset", "1000"}, {"keep-open", "yes"}}) {
        if (mpv_set_option_string(mpv, name, value) < 0)
            return {};
    }
    if (mpv_initialize(mpv) < 0)
        return {};
    const auto waitFor = [&](mpv_event_id id) {
        QElapsedTimer clock;
        clock.start();
        while (clock.elapsed() < 30000) {
            const mpv_event *e = mpv_wait_event(mpv, 1.0);
            if (e->event_id == id)
                return true;
            if (e->event_id == MPV_EVENT_END_FILE || e->event_id == MPV_EVENT_SHUTDOWN)
                return false;
        }
        return false;
    };
    const QByteArray file = path.toUtf8();
    const char *load[] = {"loadfile", file.constData(), nullptr};
    if (mpv_command(mpv, load) < 0 || !waitFor(MPV_EVENT_FILE_LOADED) || !waitFor(MPV_EVENT_PLAYBACK_RESTART))
        return {};
    std::vector<Picture> pictures;
    for (const double place : places) {
        const QByteArray to = QByteArray::number(place, 'f', 3);
        const char *seek[] = {"seek", to.constData(), "absolute+exact", nullptr};
        if (mpv_command(mpv, seek) < 0 || !waitFor(MPV_EVENT_PLAYBACK_RESTART))
            return {};
        pictures.push_back(shownPicture(mpv));
        if (pictures.back().bgr0.isEmpty())
            return {};
    }
    return pictures;
}

// Ogg pages (RFC 3533 6), to make long chained Ogg files at run time from a
// short one in tests/data: a page's bytes, which oggPage() writes again
// with another stream, page number, granule position and flags.
QList<QByteArray> oggPages(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    const QByteArray bytes = file.readAll();
    QList<QByteArray> pages;
    for (qsizetype at = 0; at + 27 <= bytes.size() && bytes.mid(at, 4) == "OggS";) {
        const int segments = quint8(bytes[at + 26]);
        qsizetype length = 27 + segments;
        for (int i = 0; i < segments; ++i)
            length += quint8(bytes[at + 27 + i]);
        pages.append(bytes.mid(at, length));
        at += length;
    }
    return pages;
}

qint64 oggGranule(const QByteArray &page)
{
    quint64 v = 0;
    for (int i = 7; i >= 0; --i)
        v = v << 8 | quint8(page[6 + i]);
    return qint64(v);
}

QByteArray oggPage(QByteArray page, quint32 serial, quint32 number, qint64 granule, quint8 flags)
{
    const auto put = [&](int at, quint64 v, int bytes) {
        for (int i = 0; i < bytes; ++i)
            page[at + i] = char(v >> (8 * i) & 0xFF);
    };
    page[5] = char(flags);
    put(6, quint64(granule), 8);
    put(14, serial, 4);
    put(18, number, 4);
    put(22, 0, 4);
    // Its CRC: polynomial 0x04C11DB7, not reflected, from 0, over the whole
    // page with the CRC's own bytes 0.
    static const std::array<quint32, 256> table = [] {
        std::array<quint32, 256> t{};
        for (quint32 i = 0; i < 256; ++i) {
            quint32 r = i << 24;
            for (int k = 0; k < 8; ++k)
                r = r & 0x80000000u ? r << 1 ^ 0x04C11DB7u : r << 1;
            t[i] = r;
        }
        return t;
    }();
    quint32 crc = 0;
    for (const char c : std::as_const(page))
        crc = crc << 8 ^ table[(crc >> 24 ^ quint8(c)) & 0xFF];
    put(22, crc, 4);
    return page;
}

// Writes to `out` a chained Ogg file of streams, one after another, each as
// many seconds long as `lengths` says: the single stream of the Ogg Opus file `source`
// (tests/data/tone.opus) under a serial number of its own, its sound
// pages repeated, their granule positions going on. (The sound jumps where
// a repeat starts; its packets are whole.) `film`: the first link starts
// with two streams, as a film's picture and sound do, the second only its
// header pages. False if `source` can't be read or `out` written.
bool writeChainedOgg(const QString &source, const QString &out, const QList<double> &lengths, bool film = false)
{
    const QList<QByteArray> pages = oggPages(source);
    // OpusHead, OpusTags, then the sound, the last page of which (end of
    // stream) may hold fewer samples than its granule position says.
    if (pages.size() < 4 || oggGranule(pages[pages.size() - 2]) <= 0)
        return false;
    const QList<QByteArray> headers = pages.mid(0, 2);
    const QList<QByteArray> sound = pages.mid(2, pages.size() - 3);
    const qint64 unit = oggGranule(sound.last());   // 48 kHz samples
    QFile file(out);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    QByteArray buffer;
    for (int link = 0; link < lengths.size(); ++link) {
        const int repeats = std::max(1, int(std::ceil(lengths[link] * 48000 / unit)));
        const quint32 serial = 0x5EED0000u + quint32(link);
        quint32 number = 0;
        buffer += oggPage(headers[0], serial, number++, 0, 0x02);
        if (film && link == 0)
            buffer += oggPage(headers[0], serial + 0x100, 0, 0, 0x02);
        buffer += oggPage(headers[1], serial, number++, 0, 0);
        if (film && link == 0) {
            buffer += oggPage(headers[1], serial + 0x100, 1, 0, 0);
            buffer += oggPage(pages.last(), serial + 0x100, 2, oggGranule(pages.last()), 0x04);
        }
        for (int r = 0; r < repeats; ++r) {
            for (int i = 0; i < sound.size(); ++i) {
                const bool last = r == repeats - 1 && i == sound.size() - 1;
                buffer += oggPage(sound[i], serial, number++, oggGranule(sound[i]) + qint64(r) * unit,
                                  last ? 0x04 : 0);
            }
            if (buffer.size() > (1 << 20)) {
                if (file.write(buffer) != buffer.size())
                    return false;
                buffer.clear();
            }
        }
    }
    return file.write(buffer) == buffer.size();
}

// A 2.5-hour internet radio recording: four short pieces, then a long one.
// Each piece's times start at 0 again, and FFmpeg files every packet of it
// among those of the pieces before, moving all that come later along: with
// five pieces of 30 minutes, that was more than half of the tests' CPU time.
// mpv reads and holds as many packets either way.
const QList<double> kRadioLinks = {2 * 60, 3 * 60, 5 * 60, 10 * 60, 130 * 60};

// While it lives, writes `more` to the end of the file at `path` as soon as
// a count of a raw Motion JPEG file's pictures, or the estimate of their
// number, has opened it (medialength::setOpenedHookForTests()), as a camera
// that still records the file writes on meanwhile. Other files are left
// alone. times(): how often it has written.
class GrowWhenOpened
{
public:
    GrowWhenOpened(const QString &path, const QByteArray &more)
    {
        {
            const std::lock_guard<std::mutex> lock(state().mutex);
            state().path = QFileInfo(path).absoluteFilePath();
            state().more = more;
            state().times = 0;
        }
        medialength::setOpenedHookForTests(&grow);
    }
    ~GrowWhenOpened()
    {
        medialength::setOpenedHookForTests(nullptr);
        const std::lock_guard<std::mutex> lock(state().mutex);
        state().path.clear();
    }
    GrowWhenOpened(const GrowWhenOpened &) = delete;
    GrowWhenOpened &operator=(const GrowWhenOpened &) = delete;

    int times() const
    {
        const std::lock_guard<std::mutex> lock(state().mutex);
        return state().times;
    }

private:
    struct State
    {
        std::mutex mutex;
        QString path;
        QByteArray more;
        int times = 0;
    };
    static State &state()
    {
        static State s;
        return s;
    }
    // On the thread that counts.
    static void grow(const QString &path)
    {
        const std::lock_guard<std::mutex> lock(state().mutex);
        if (state().path.isEmpty() || QFileInfo(path).absoluteFilePath() != state().path)
            return;
        QFile f(path);
        if (f.open(QIODevice::Append) && f.write(state().more) == state().more.size())
            ++state().times;
    }
};

// While it lives, cuts the file at `path` down to its first `bytes` bytes
// as soon as a count of its length (countMotionJpeg(), estimateMotionJpeg(),
// scanMpegAudio(), scanAvi()) has opened it and taken its size
// (medialength::setOpenedHookForTests()), as a camera that starts its
// recording again under the same name does, or a smaller file copied over
// it. Other files are left alone. times(): how often it has cut.
class CutWhenOpened
{
public:
    CutWhenOpened(const QString &path, qint64 bytes)
    {
        {
            const std::lock_guard<std::mutex> lock(state().mutex);
            state().path = QFileInfo(path).absoluteFilePath();
            state().bytes = bytes;
            state().times = 0;
        }
        medialength::setOpenedHookForTests(&cut);
    }
    ~CutWhenOpened()
    {
        medialength::setOpenedHookForTests(nullptr);
        const std::lock_guard<std::mutex> lock(state().mutex);
        state().path.clear();
    }
    CutWhenOpened(const CutWhenOpened &) = delete;
    CutWhenOpened &operator=(const CutWhenOpened &) = delete;

    int times() const
    {
        const std::lock_guard<std::mutex> lock(state().mutex);
        return state().times;
    }

private:
    struct State
    {
        std::mutex mutex;
        QString path;
        qint64 bytes = 0;
        int times = 0;
    };
    static State &state()
    {
        static State s;
        return s;
    }
    // On the thread that counts. (Windows refuses to cut a file that is
    // mapped: the counts map none.)
    static void cut(const QString &path)
    {
        const std::lock_guard<std::mutex> lock(state().mutex);
        if (state().path.isEmpty() || QFileInfo(path).absoluteFilePath() != state().path)
            return;
        if (QFile::resize(path, state().bytes))
            ++state().times;
    }
};

// Writes a song (a quiet 440 Hz tone, mono 16-bit PCM WAV at
// 8 kHz) of `seconds` to `path`: long enough for 5-second jumps, with no
// file in tests/data.
bool writeToneWav(const QString &path, int seconds)
{
    constexpr quint32 rate = 8000;
    constexpr double pi = 3.14159265358979323846;
    const quint32 samples = rate * quint32(seconds);
    QByteArray data;
    data.reserve(int(44 + samples * 2));
    auto u32 = [&](quint32 v) { for (int i = 0; i < 4; ++i) data.append(char((v >> (8 * i)) & 0xff)); };
    auto u16 = [&](quint16 v) { data.append(char(v & 0xff)); data.append(char(v >> 8)); };
    data.append("RIFF");
    u32(36 + samples * 2);
    data.append("WAVEfmt ");
    u32(16);
    u16(1);            // PCM
    u16(1);            // mono
    u32(rate);
    u32(rate * 2);     // bytes per second
    u16(2);            // bytes per frame
    u16(16);           // bits per sample
    data.append("data");
    u32(samples * 2);
    for (quint32 i = 0; i < samples; ++i)
        u16(quint16(qint16(2000 * std::sin(2 * pi * 440 * double(i) / rate))));
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

// Writes a still picture (a 64x48 grey PPM) to `path`: mpv shows it as an
// image (current-tracks/video "image"), with no sound and no length.
bool writeStillPicture(const QString &path)
{
    QByteArray data("P6\n64 48\n255\n");
    data.append(QByteArray(64 * 48 * 3, char(0x80)));
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

// Sets mpv's user-data property `name` to a picture size shaped like mpv's
// video-out-params (w, h, dw, dh), so a test can stand in for mpv's report
// or reply about the picture's size.
bool setUserSize(MpvPlayer &player, const char *name, QSize size)
{
    mpv_node values[4];
    char *keys[4] = {const_cast<char *>("w"), const_cast<char *>("h"), const_cast<char *>("dw"),
                     const_cast<char *>("dh")};
    const int numbers[4] = {size.width(), size.height(), size.width(), size.height()};
    for (int i = 0; i < 4; ++i) {
        values[i].format = MPV_FORMAT_INT64;
        values[i].u.int64 = numbers[i];
    }
    mpv_node_list list{4, values, keys};
    mpv_node node;
    node.format = MPV_FORMAT_NODE_MAP;
    node.u.list = &list;
    return mpv_set_property(player.handle(), name, MPV_FORMAT_NODE, &node) >= 0;
}

// mpv's user-data property, which the size tests use to stand in for mpv's
// reports and replies, came with mpv 0.36; BUILDING.md allows 0.33. Asked
// once: on an older mpv those tests skip, and say why, rather than fail.
// Any other error setting it fails the test that uses it, as before.
bool hasUserData(MpvPlayer &player)
{
    static const bool has = mpv_set_property_string(player.handle(), "user-data/vp-test/probe", "1")
                            != MPV_ERROR_PROPERTY_NOT_FOUND;
    return has;
}
#define VP_NEEDS_USER_DATA(player)                                                                     \
    do {                                                                                               \
        if (!hasUserData(player))                                                                      \
            VP_SKIP("this mpv has no user-data property (it came with mpv 0.36)");                     \
    } while (false)

// The names of mpv's video filters now in use, joined by commas: "" when
// there are none.
QString videoFilters(MpvPlayer &player)
{
    QStringList names;
    for (const QVariant &f : player.getMpvProperty(QStringLiteral("vf")).toList())
        names << f.toMap().value(QStringLiteral("name")).toString();
    return names.join(QLatin1Char(','));
}

// The colours mpv shows the picture with: its transfer (gamma), "" until the
// first picture.
QString shownTransfer(MpvPlayer &player)
{
    return player.getMpvProperty(QStringLiteral("video-out-params/gamma")).toString();
}

// Whether this libmpv is a 0.x older than 0.`minor` (an unknown version is
// taken as new, as the app does).
bool mpvBefore(MpvPlayer &player, int minor)
{
    const QString version = player.getMpvProperty(QStringLiteral("mpv-version")).toString();
    const QRegularExpressionMatch v = QRegularExpression(QStringLiteral("(\\d+)\\.(\\d+)")).match(version);
    return v.hasMatch() && v.captured(1).toInt() == 0 && v.captured(2).toInt() < minor;
}

// libmpv's "format" filter has the brightness options (min-luma, max-luma,
// max_cll, max_fall) that the app gives an HDR10 file without colour tags
// (playback::untaggedHdr10Filter()) from 0.41 on; before that it refuses
// the filter, so the app sets none (playback::formatFilterTakesHdrData()).
// Worked out here on its own, from mpv's source, not by asking the app.
// Such an mpv also shows a change of colours alone from file to file (mpv
// before 0.38 kept the first file's). Ubuntu 24.04 (Linux CI) has 0.37; the
// Windows and macOS builds have newer. Tests that need the filter skip on
// older mpv, and say why.
bool takesHdrDataFilter(MpvPlayer &player)
{
    return !mpvBefore(player, 41);
}
#define VP_NEEDS_HDR_DATA_FILTER(player)                                                                     \
    do {                                                                                                     \
        if (!takesHdrDataFilter(player))                                                                     \
            VP_SKIP("this mpv refuses the colour filter for untagged HDR10 (its HDR data options came with " \
                    "mpv 0.41)");                                                                            \
    } while (false)

// Plays the HDR10 clip whose colour tags were lost, paused, with the answers
// to the player's questions held back, until the player has read the
// decoder's report and asked mpv whether it is Dolby Vision; then runs
// `meanwhile` (the next file, a stop) and waits, without reading mpv's
// reports, until mpv is past the clip (`pastIt`). Only then does the player
// get mpv's answer, as on a busy computer where the window reads it after
// a click: mpv answered before it started the next file, so the answer
// comes first. (A test function: QVERIFY returns from it.)
void untaggedHdrAnswerAfter(MpvPlayer &player, const std::function<void()> &meanwhile,
                            const std::function<bool()> &pastIt)
{
    QTRY_VERIFY_WITH_TIMEOUT(player.isIdle(), kTimeoutMs);
    player.holdReadAnswersForTests(true);
    player.pause();
    player.load(media("hdr_pq_untagged.mkv"));
    // All four answers of the player's one look (MpvPlayer::checkUntaggedHdr())
    // held: handed over together, they reach the player before it hears
    // that mpv has moved on, so only its own note of the Next or the stop
    // can tell that they are stale.
    QTRY_VERIFY_WITH_TIMEOUT(player.heldReadAnswersForTests() >= 4, kTimeoutMs);
    QCOMPARE(videoFilters(player), QString());   // nothing set before the answer
    meanwhile();
    QElapsedTimer clock;
    clock.start();
    while (!pastIt() && clock.elapsed() < kTimeoutMs)
        QThread::msleep(5);
    QVERIFY(pastIt());
    player.passReadAnswersForTests();
    player.holdReadAnswersForTests(false);
}

/// matchVrScene() (VrScene.h) of a picture taken from mpv.
VrSceneMatch matchVrScene(const Picture &picture, const vrview::Look &look = {})
{
    if (picture.bgr0.isEmpty())
        return {};
    return ::matchVrScene(reinterpret_cast<const uchar *>(picture.bgr0.constData()), picture.width, picture.height,
                        qsizetype(picture.width) * 4, look);
}

// mpv shows no picture track (vid=no): mpv gives "no" back as false.
bool pictureOff(MpvPlayer &player)
{
    const QString vid = player.getMpvProperty(QStringLiteral("vid")).toString();
    return vid == QLatin1String("no") || vid == QLatin1String("false");
}

// The frequency of the tone in second `k` of writeImaAdpcmWav()'s file.
double stepTone(int k)
{
    return 400.0 + 200.0 * k;
}

// A FLAC file of `count` frames of 8192 samples of 8 channels at 48 kHz, 16
// bits each, stored as they are ("verbatim"), so 131 KB a frame: a song in 7.1
// with frames as big as FFmpeg's encoder makes them at 96 kHz. Every
// channel has the same tone, another each second (stepTone()).
QByteArray flacOfBigFrames(int count)
{
    constexpr int kSamples = 8192, kRate = 48000, kChannels = 8;
    const auto crc = [](const QByteArray &bytes, int bits, quint32 polynomial) {
        const quint32 top = 1u << (bits - 1), mask = (top << 1) - 1;
        std::array<quint32, 256> ofByte;   // a song is megabytes: not bit by bit
        for (quint32 b = 0; b < 256; ++b) {
            quint32 v = b << (bits - 8);
            for (int i = 0; i < 8; ++i)
                v = v & top ? v << 1 ^ polynomial : v << 1;
            ofByte[b] = v & mask;
        }
        quint32 v = 0;
        for (const char c : bytes)
            v = (v << 8 ^ ofByte[v >> (bits - 8) ^ quint8(c)]) & mask;
        return v;
    };
    QByteArray frames;
    qsizetype biggest = 0;
    for (int n = 0; n < count; ++n) {
        QByteArray channel(1, 0x02);   // verbatim
        for (int i = 0; i < kSamples; ++i) {
            const double t = double(n * kSamples + i) / kRate;
            const auto v = qint16(6000 * std::sin(2 * M_PI * stepTone(int(t)) * t));
            channel += char(v >> 8);
            channel += char(v & 0xff);
        }
        // Fixed size; 8192 samples, 48 kHz; 8 channels, 16 bits; its number
        // (in UTF-8's way, below 128 a byte).
        QByteArray frame("\xff\xf8\xda\x78", 4);
        frame += char(n);
        frame += char(crc(frame, 8, 0x07));
        for (int c = 0; c < kChannels; ++c)
            frame += channel;
        const quint32 sum = crc(frame, 16, 0x8005);
        frame += char(sum >> 8);
        frame += char(sum & 0xff);
        biggest = std::max(biggest, frame.size());
        frames += frame;
    }
    QByteArray info;
    const auto put = [&](quint64 v, int bytes) {
        for (int i = bytes - 1; i >= 0; --i)
            info += char(v >> (8 * i) & 0xff);
    };
    put(kSamples, 2);
    put(kSamples, 2);
    put(quint64(biggest), 3);
    put(quint64(biggest), 3);
    put(quint64(kRate) << 44 | quint64(kChannels - 1) << 41 | quint64(16 - 1) << 36 | quint64(count) * kSamples, 8);
    info += QByteArray(16, '\0');
    return QByteArray("fLaC\x80\0\0\x22", 8) + info + frames;
}

// Writes an IMA ADPCM WAV (mono, 8 kHz, 256-byte blocks of 505 samples, as
// voice recorders make them) of `seconds`, a different tone each second
// (stepTone()), whose header says `statedBytesPerSecond`. The blocks make
// 4055 bytes a second; FFmpeg's encoder (up to 8.1 at least) writes 16000.
bool writeImaAdpcmWav(const QString &path, int seconds, quint32 statedBytesPerSecond)
{
    static const int steps[89] = {
        7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66,
        73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408,
        449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066,
        2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630,
        9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794,
        32767};
    static const int indexChange[8] = {-1, -1, -1, -1, 2, 4, 6, 8};
    constexpr quint32 rate = 8000;
    constexpr int blockAlign = 256;
    constexpr int perBlock = (blockAlign - 4) * 2 + 1;   // 505
    constexpr double pi = 3.14159265358979323846;
    const int samples = int(rate) * seconds;
    std::vector<qint16> pcm(static_cast<size_t>(samples));
    double phase = 0;
    for (int i = 0; i < samples; ++i) {
        phase += 2 * pi * stepTone(i / int(rate)) / rate;
        pcm[size_t(i)] = qint16(12000 * std::sin(phase));
    }
    QByteArray sound;
    int index = 0;
    for (int first = 0; first < samples; first += perBlock) {
        int predicted = pcm[size_t(first)];
        const auto at = [&](int i) { return first + i < samples ? int(pcm[size_t(first + i)]) : 0; };
        sound.append(char(predicted & 0xff)).append(char((predicted >> 8) & 0xff));
        sound.append(char(index)).append(char(0));
        quint8 pair = 0;
        for (int i = 1; i < perBlock; ++i) {
            const int step = steps[index];
            int diff = at(i) - predicted;
            int code = 0;
            if (diff < 0) { code = 8; diff = -diff; }
            int delta = step >> 3;
            if (diff >= step) { code |= 4; diff -= step; delta += step; }
            if (diff >= step >> 1) { code |= 2; diff -= step >> 1; delta += step >> 1; }
            if (diff >= step >> 2) { code |= 1; delta += step >> 2; }
            predicted = std::clamp(code & 8 ? predicted - delta : predicted + delta, -32768, 32767);
            index = std::clamp(index + indexChange[code & 7], 0, 88);
            if (i % 2 == 1) {
                pair = quint8(code);
            } else {
                sound.append(char(pair | code << 4));
            }
        }
    }
    QByteArray data;
    auto u32 = [&](quint32 v) { for (int i = 0; i < 4; ++i) data.append(char((v >> (8 * i)) & 0xff)); };
    auto u16 = [&](quint16 v) { data.append(char(v & 0xff)); data.append(char(v >> 8)); };
    data.append("RIFF");
    u32(quint32(4 + 28 + 12 + 8 + sound.size()));
    data.append("WAVEfmt ");
    u32(20);
    u16(0x11);                 // IMA ADPCM
    u16(1);                    // mono
    u32(rate);
    u32(statedBytesPerSecond);
    u16(blockAlign);
    u16(4);                    // bits per sample
    u16(2);                    // extension: samples per block
    u16(perBlock);
    data.append("fact");
    u32(4);
    u32(quint32(samples));
    data.append("data");
    u32(quint32(sound.size()));
    data.append(sound);
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

// The tone of `pcm` (16-bit mono at 8 kHz) from `from` for `length`
// seconds, in Hz, by counting rises through zero.
// A DSS file (Olympus dictation) laid out as recorders write it, for
// dssend::soundEnd(): the 1024-byte header ("\x02dss", the codec at 0x2A4),
// then 512-byte blocks of a 6-byte header (byte 0 bit 7: the first frame
// is swapped; byte 1: where it starts, in 16-bit words; byte 2: how many
// frames start in the block) and 506 bytes of frames that run on from block
// to block. SP: `frames` frames (an even number) of 41 bytes, a pair 82
// bytes, the second one swapped, starting 42 bytes into its pair. LP:
// `frames` G.723.1 frames, 24 bytes each but every 4th of 20. The rest of
// the last block is `fill`, unless `wholeBlock` is false (the file ends at
// the last frame); `emptyBlocks` blocks stating no frame follow. The
// frames' own bytes are 0x55, whose low bits make a 24-byte LP frame
// (0x54: 20 bytes). `end`, if given, gets where the last frame ends.
QByteArray dssFile(int codec, int frames, char fill = 0, bool wholeBlock = true, int emptyBlocks = 0,
                   qint64 *end = nullptr)
{
    QByteArray head(1024, '\0');
    head[0] = 2;
    head.replace(1, 3, "dss");
    head[0x2A4] = char(codec);
    QByteArray stream;
    QList<int> starts;
    for (int k = 0; k < frames; ++k) {
        if (codec == dssend::kCodecSp) {
            starts.append(82 * (k / 2) + (k % 2 ? 42 : 0));
            stream.append(QByteArray(41, '\x55'));
        } else {
            // A G.723.1 frame's size is in its first byte's low bits: 00,
            // 24 bytes (0x54); 01, 20 bytes (0x55).
            const bool short20 = k % 4 == 3;
            starts.append(int(stream.size()));
            stream.append(short20 ? '\x55' : '\x54');
            stream.append(QByteArray(short20 ? 19 : 23, '\x55'));
        }
    }
    QByteArray body;
    for (int at = 0; at < stream.size(); at += 506) {
        const QByteArray piece = stream.mid(at, 506);
        int first = int(stream.size()) - at, odd = 0, count = 0;
        for (int k = 0; k < frames; ++k) {
            if (starts[k] >= at && starts[k] < at + 506 && count++ == 0) {
                first = starts[k] - at;
                odd = codec == dssend::kCodecSp ? k % 2 : 0;
            }
        }
        body.append(char(0x80 * odd));
        body.append(char((6 + first) / 2 - odd));
        body.append(char(count));
        body.append(3, '\0');
        body.append(piece);
        if (piece.size() < 506 && wholeBlock)
            body.append(QByteArray(506 - piece.size(), fill));
    }
    if (end) {
        const qint64 last = stream.size() - 1;
        *end = 1024 + (last / 506) * 512 + 6 + last % 506 + 1;
    }
    for (int i = 0; i < emptyBlocks; ++i)
        body.append(QByteArray(512, '\0'));
    return head + body;
}

// A long DSS recording at `path`, not padded: the header of dssFile(codec,
// frames), dated as FFmpeg 8.0 needs to open it, then its blocks `times`
// times over (`frames` such that they end at a block's end: 506 in SP, 44
// in LP). An hour is 297 times 506 SP frames, or 2727 times 44 LP frames.
bool writeLongDss(const QString &path, int codec, int frames, int times)
{
    const QByteArray stretch = dssFile(codec, frames, 0, /*wholeBlock=*/false);
    if ((stretch.size() - 1024) % 512 != 0)
        return false;
    QByteArray head = stretch.left(1024);
    // When it was recorded, which FFmpeg 8.0 needs to open it.
    head.replace(0x26, 12, "261216100000");
    head.replace(0x32, 12, "261216110000");
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(head) != head.size())
        return false;
    for (int i = 0; i < times; ++i)
        if (file.write(stretch.constData() + 1024, stretch.size() - 1024) != stretch.size() - 1024)
            return false;
    return true;
}

// SP frames for dssend::reframed(): `count` frames of 41 bytes, each byte
// telling the frame (its number from `first`) and its place in it apart, so
// that a frame read out of step or out of order shows.
QList<QByteArray> dssSpFrames(int count, int first = 0)
{
    QList<QByteArray> frames;
    for (int k = first; k < first + count; ++k) {
        QByteArray frame(41, '\0');
        for (int i = 0; i < 41; ++i)
            frame[i] = char((k * 7 + i * 13 + 1) & 0xff);
        frames.append(frame);
    }
    return frames;
}

// Blocks holding one stretch of SP frames from a fresh start, as a recorder
// writes them after its file header, or where it resumes after a pause: the
// frames run on, 41 bytes each, each 16-bit word's bytes swapped; frame k
// read from 82 (k / 2), or 42 into its pair, swapped, if it is the second.
// Each block's header: bit 7 of byte 0, its first frame is swapped; byte
// 1, where that frame is read from, in words, less one if swapped; byte 2,
// how many frames start in it (with `pauseForm`, the last block's count in
// byte 5 and 0 in byte 2, as a recorder writes it where it pauses). The
// last block filled with zeros, unless `wholeBlock` is false.
// `skip` leaves out the stream's first bytes (an even number), as in a file
// cut out of a longer recording; frames read from before that are left out
// of the counts.
QByteArray dssSpBlocks(const QList<QByteArray> &frames, bool pauseForm = false, bool wholeBlock = true,
                       qsizetype skip = 0)
{
    QByteArray stream = frames.join();
    if (stream.size() % 2)
        stream.append('\0');
    for (qsizetype i = 0; i + 1 < stream.size(); i += 2)
        std::swap(stream[i], stream[i + 1]);
    stream.remove(0, skip);
    const auto readFrom = [skip](qsizetype k) { return 82 * (k / 2) + (k % 2 ? 42 : 0) - skip; };
    QByteArray body;
    for (qsizetype at = 0; at < stream.size(); at += 506) {
        qsizetype first = -1, count = 0;
        for (qsizetype k = 0; k < frames.size(); ++k) {
            if (readFrom(k) >= at && readFrom(k) < at + 506 && count++ == 0)
                first = k;
        }
        const int odd = first >= 0 ? int(first % 2) : 0;
        const qsizetype from = (first >= 0 ? readFrom(first) : stream.size()) - at;
        const bool last = at + 506 >= stream.size();
        body.append(char(0x80 * odd));
        body.append(char((6 + from) / 2 - odd));
        body.append(char(pauseForm && last ? 0 : count));
        body.append(2, '\0');
        body.append(char(pauseForm && last ? count : 0));
        const QByteArray piece = stream.mid(at, 506);
        body.append(piece);
        if (piece.size() < 506 && wholeBlock)
            body.append(QByteArray(506 - piece.size(), '\0'));
    }
    return body;
}

// A DSS file's 1024-byte header for SP ("\x02dss", codec 0 at 0x2A4).
QByteArray dssSpHead()
{
    QByteArray head(1024, '\0');
    head[0] = 2;
    head.replace(1, 3, "dss");
    head[0x2A4] = char(dssend::kCodecSp);
    return head;
}

double toneAt(const std::vector<qint16> &pcm, double from, double length)
{
    const auto begin = size_t(from * 8000);
    const auto end = std::min(pcm.size(), size_t((from + length) * 8000));
    int rises = 0;
    for (size_t i = begin + 1; i < end; ++i)
        rises += pcm[i - 1] < 0 && pcm[i] >= 0;
    return end > begin ? rises / (double(end - begin) / 8000) : 0.0;
}
// `rm`, RealMedia with RealAudio 14.4 sound alone as FFmpeg writes it,
// as a file in RealAudio's old format: its 14.4 frames, `times` over, with
// no packets, after RealAudio's own header. Version 3, RealAudio 1.0's, as
// tests/data/make_tone_ra1.py writes it; or version 4, RealAudio 2's, the
// one FFmpeg writes into the stream's header in `rm` (".ra" 0xfd too).
QByteArray asOldRealAudio(const QByteArray &rm, int times = 1, int version = 3)
{
    const auto be16 = [&](qint64 at) { return quint16(quint8(rm[at]) << 8 | quint8(rm[at + 1])); };
    const auto be32 = [&](qint64 at) { return quint32(be16(at)) << 16 | be16(at + 2); };
    qint64 at = be32(4);
    while (at + 8 <= rm.size() && rm.mid(at, 4) != "DATA")
        at += be32(at + 4);
    at += 18;
    QByteArray frames;
    while (at + 12 <= rm.size() && be16(at) == 0) {
        const quint16 length = be16(at + 2);
        if (length <= 12)
            break;
        frames += rm.mid(at + 12, length - 12);
        at += length;
    }
    if (version == 4) {
        const qsizetype header = rm.indexOf(QByteArray(".ra\xfd\0\4", 6));
        if (header < 4)
            return {};
        QByteArray ra = rm.mid(header, be32(header - 4));   // the stream header's codec part
        for (int i = 0; i < times; ++i)
            ra.append(frames);
        return ra;
    }
    // Its size, 8 bytes, bytes a minute, 4 bytes, title, author, copyright
    // and comment (empty), a byte, then the codec.
    QByteArray body(8, '\0');
    body.append(char(60000 >> 8)).append(char(60000 & 0xff));
    body.append(QByteArray(4 + 4 + 1, '\0')).append("\4lpcJ");
    QByteArray ra(".ra\xfd\0\3", 6);
    ra.append(char(body.size() >> 8)).append(char(body.size() & 0xff)).append(body);
    for (int i = 0; i < times; ++i)
        ra.append(frames);
    return ra;
}

// `rm`, a RealMedia file as FFmpeg writes it, with an index added as
// RealProducer writes one: an INDX chunk per track, each entry a keyframe's
// time, place and packet number, and PROP's index offset pointing at the
// first.
QByteArray withIndex(QByteArray rm)
{
    const auto be16 = [&](qint64 at) { return quint16(quint8(rm[at]) << 8 | quint8(rm[at + 1])); };
    const auto be32 = [&](qint64 at) { return quint32(be16(at)) << 16 | be16(at + 2); };
    const auto put16 = [](QByteArray &d, quint16 v) { d.append(char(v >> 8)).append(char(v)); };
    const auto put32 = [&](QByteArray &d, quint32 v) { put16(d, quint16(v >> 16)); put16(d, quint16(v)); };
    qint64 at = be32(4), prop = -1;
    while (at + 10 <= rm.size() && rm.mid(at, 4) != "DATA") {
        if (rm.mid(at, 4) == "PROP")
            prop = at;
        at += be32(at + 4);
    }
    QMap<quint16, QList<std::pair<quint32, quint32>>> keyframes;   // per track: time, place
    quint32 packet = 0;
    for (qint64 p = at + 18; p + 12 <= rm.size() && be16(p) == 0 && be16(p + 2) > 12; p += be16(p + 2), ++packet) {
        if (quint8(rm[p + 11]) & 2)
            keyframes[be16(p + 4)].append({be32(p + 6), quint32(p)});
    }
    if (prop < 0 || keyframes.isEmpty())
        return {};
    QByteArray index;
    for (auto it = keyframes.cbegin(); it != keyframes.cend(); ++it) {
        const quint32 size = 20 + 14 * quint32(it->size());
        const bool last = std::next(it) == keyframes.cend();
        index.append("INDX");
        put32(index, size);
        put16(index, 0);
        put32(index, quint32(it->size()));
        put16(index, it.key());
        put32(index, last ? 0 : quint32(rm.size() + index.size() - 16 + size));
        quint32 n = 0;
        for (const auto &[time, place] : *it) {
            put16(index, 0);
            put32(index, time);
            put32(index, place);
            put32(index, n++);
        }
    }
    QByteArray offset;
    put32(offset, quint32(rm.size()));
    rm.replace(prop + 38, 4, offset);
    return rm + index;
}

// In `player`, after whatever it played before: opens seek_longgop.mp4 (a
// keyframe every 20 s) paused, and drags by keyframes to 0:25, which shows
// a keyframe either side of it, then on halfway back to that picture: the
// way the seeks go is from 0:25, so the picture is past this one, which
// isn't made. Counted from the picture, the seek would go the other way,
// and move the picture against the drag. finishSeek() lands exactly.
void keyframeDragStaysWithThePicture(MpvPlayer &player)
{
    QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
    QSignalSpy firstPicture(&player, &MpvPlayer::playbackRestarted);
    player.pause();
    player.load(media("seek_longgop.mp4"));
    QVERIFY(loaded.wait(kTimeoutMs));
    QTRY_VERIFY_WITH_TIMEOUT(player.duration() > 100 && player.isPaused() && !player.isSeeking(), kTimeoutMs);
    // The film's own first picture, before the seek: on a busy computer
    // one that comes after mpv took the seek is taken as the seek's, its
    // place still the target, for a moment.
    QTRY_VERIFY_WITH_TIMEOUT(!firstPicture.isEmpty(), kTimeoutMs);
    QList<double> shown;   // where each picture is, as it comes
    const QMetaObject::Connection pictures = QObject::connect(
        &player, &MpvPlayer::playbackRestarted, &player, [&] { shown.append(player.shownPosition()); });
    const auto stopListening = qScopeGuard([&] { QObject::disconnect(pictures); });
    player.seekTo(25, /*exact=*/false);
    QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
    const double at = player.shownPosition();
    QVERIFY2(std::abs(at - 25) > 2 && std::abs(at - 25) < 20,
             qPrintable(QStringLiteral("a keyframe seek to 0:25 shows %1").arg(at)));
    const double between = (at + 25) / 2;
    shown.clear();
    player.seekTo(between, /*exact=*/false);
    QVERIFY2(!player.isSeeking(), qPrintable(QStringLiteral("picture at %1, seeks from 25 to %2: the keyframe seek "
                                                            "against the drag was made")
                                                 .arg(at)
                                                 .arg(between)));
    QTest::qWait(200);
    QVERIFY2(shown.isEmpty() && std::abs(player.shownPosition() - at) < 0.1,
             qPrintable(QStringLiteral("the picture moved from %1 to %2").arg(at).arg(player.shownPosition())));
    player.finishSeek();
    QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
    QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.shownPosition() - between) < 0.15,
                              qPrintable(QStringLiteral("at %1 of %2").arg(player.shownPosition()).arg(between)),
                              kTimeoutMs);
}

} // namespace

// A time FFmpeg reads in a TiVo recording (TestPlayer::tiVoTimes()).
struct TiVoTime {
    tivoclock::Reader::Place place;
    qint64 value;
};

class TestPlayer : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        qRegisterMetaType<MpvPlayer::EndReason>();
    }

    // mpv's built-in Lua scripts (the stats overlay, the console and its
    // commands, the track menu, panning, the context menu) stay out of the
    // player: it passes mpv no key, so none of them could be reached, and
    // each started a Lua interpreter of its own in every player, the
    // console also reading all of mpv's messages (playback::
    // builtinScriptOffOptions()). A loaded script is an mpv client that a
    // message can be sent to; with none of that name, mpv refuses it.
    void builtinScriptsStayOut()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        // Each name as mpv's scripts call themselves; a version without one
        // of them refuses it too (mpv 0.37 has only the first two).
        for (const char *script : {"stats", "console", "commands", "select", "positioning", "context_menu"}) {
            const char *cmd[] = {"script-message-to", script, "vp-test-hello", nullptr};
            const int err = mpv_command(player.handle(), cmd);
            QVERIFY2(err < 0, qPrintable(QStringLiteral("mpv's built-in script \"%1\" is loaded")
                                             .arg(QLatin1String(script))));
        }
        // The check itself: a client that is there takes the message (the
        // player's own handle is one, named "main" by mpv).
        const char *own[] = {"script-message-to", "main", "vp-test-hello", nullptr};
        QCOMPARE(mpv_command(player.handle(), own), 0);
    }

    // The helper that waits for mpv to play a file knows that file by its
    // name, which mpv on Windows gives back rewritten (whole, backslashes):
    // other spellings of the same file count, another file doesn't.
    void testHelperKnowsTheSameFile()
    {
        const QString clip = media("clip_160x90.mp4");
        const QFileInfo info(clip);
        QVERIFY(info.exists());
        QVERIFY(holdmpv::sameFile(clip, clip));
        QVERIFY(holdmpv::sameFile(info.absolutePath() + QStringLiteral("/../") + info.dir().dirName()
                                      + QStringLiteral("/./clip_160x90.mp4"),
                                  clip));
        QVERIFY(holdmpv::sameFile(QDir::current().relativeFilePath(clip), clip));
        QVERIFY(!holdmpv::sameFile(media("tone.opus"), clip));
        QVERIFY(!holdmpv::sameFile(info.absolutePath(), clip));
        QVERIFY(!holdmpv::sameFile(QString(), clip));
        QVERIFY(!holdmpv::sameFile(info.absolutePath() + QStringLiteral("/missing.mp4"), clip));
#ifdef Q_OS_WIN
        QVERIFY(holdmpv::sameFile(QDir::toNativeSeparators(info.absoluteFilePath()), clip));
        QVERIFY(holdmpv::sameFile(QDir::toNativeSeparators(info.absoluteFilePath()).toUpper(), clip));
#endif
    }

    void reportsVideoSizeAndDuration()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy size(&player, &MpvPlayer::videoSizeChanged);
        // When it says the file is loaded, the player is no longer idle,
        // even if mpv's own word on that is still to come (held back here,
        // as on a busy computer): a file added to a list in that moment
        // would take over playback. First mpv settles, idle.
        QTRY_VERIFY_WITH_TIMEOUT(player.isIdle() && player.getMpvProperty(QStringLiteral("idle-active")).toBool(),
                                 kTimeoutMs);
        bool idleWhenLoaded = true;
        QObject context;
        connect(&player, &MpvPlayer::fileLoaded, &context, [&] { idleWhenLoaded = player.isIdle(); });

        // Paused, so a slow machine can't reach the end (which resets
        // these values) before they are checked.
        player.pause();
        player.load(media("clip_160x90.mp4"));
        QVERIFY(holdmpv::untilPlaying(player, media("clip_160x90.mp4")));
        QVERIFY(loaded.wait(kTimeoutMs));
        QVERIFY(!idleWhenLoaded);
        QCOMPARE(loaded.first().first().toString(), media("clip_160x90.mp4"));
        QCOMPARE(player.currentFile(), media("clip_160x90.mp4"));

        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(160, 90), kTimeoutMs);
        QVERIFY(!size.isEmpty());
        QCOMPARE(size.last().first().toSize(), QSize(160, 90));
        QTRY_VERIFY_WITH_TIMEOUT(qAbs(player.duration() - 2.0) < 0.1, kTimeoutMs);
    }

    void playsToEndOfFile()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QSignalSpy position(&player, &MpvPlayer::positionChanged);
        QSignalSpy incomplete(&player, &MpvPlayer::fileIncomplete);

        QSignalSpy idle(&player, &MpvPlayer::idleChanged);
        // Four times normal speed: to the end sooner, the end the same.
        player.setMpvProperty(QStringLiteral("speed"), 4.0);
        player.load(media("clip_160x90.mp4"));
        player.play();
        QVERIFY(ended.wait(kTimeoutMs));
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        QCOMPARE(ended.first().at(1).toString(), media("clip_160x90.mp4"));
        QVERIFY(!position.isEmpty());
        QVERIFY(qAbs(player.position() - 2.0) < 0.2 || player.position() == 0.0);
        // Went busy while playing, then idle again after the end.
        QTRY_VERIFY_WITH_TIMEOUT(idle.count() >= 2 && player.isIdle(), kTimeoutMs);
        QVERIFY(incomplete.isEmpty());   // a whole file is not "cut short"
    }

    // An interrupted download: the first half of a file whose index comes
    // first. The half that is there plays, then the player says the file
    // ended early.
    void saysWhenAFileIsCutShort()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("half.mp4"));
        QVERIFY(QFile::copy(media("clip_160x90.mp4"), path));
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadWrite));
        QVERIFY(file.resize(file.size() / 2));
        file.close();

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QSignalSpy incomplete(&player, &MpvPlayer::fileIncomplete);
        QSignalSpy failed(&player, &MpvPlayer::loadFailed);
        // As the last of a list, held at its end, it says so too.
        MpvPlayer last(MpvPlayer::Mode::Headless);
        QSignalSpy reached(&last, &MpvPlayer::reachedEnd);
        QSignalSpy lastIncomplete(&last, &MpvPlayer::fileIncomplete);
        last.setHoldAtEnd(true);
        last.load(path);
        last.play();
        player.load(path);
        player.play();
        QVERIFY(ended.wait(kTimeoutMs));
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        QCOMPARE(incomplete.count(), 1);
        QCOMPARE(incomplete.first().at(0).toString(), path);
        QVERIFY(failed.isEmpty());
        QTRY_COMPARE_WITH_TIMEOUT(reached.count(), 1, kTimeoutMs);
        QCOMPARE(lastIncomplete.count(), 1);
    }

    // mpv's hardware decoder fails on a broken frame as mpv makes a seek
    // (on the Mac, VideoToolbox at the end of a film cut short, in the last
    // second before the cut): the decoder mpv goes on with gets none of what
    // mpv sent the one that failed, and the seek never landed
    // (MpvPlayer::seekAgainAsSent()). mpv is asked for it
    // again, makes it once more, and it lands where it was asked to. No
    // hardware decoder here: the player is told what mpv's log would say
    // (leaveHardwareDecodingForTests()), and mpv's word that the seek landed
    // is held until then, as if mpv had lost the seek. (Not for long: mpv
    // has made it, and a second on, checkSeekIgnored() would end it.)
    void aSeekMpvRunsAsItLeavesHardwareDecodingIsMadeAgain_data()
    {
        QTest::addColumn<bool>("paused");
        QTest::addColumn<double>("target");
        QTest::newRow("paused, by the cut") << true << 14.0;   // its last picture is at 14.6 s
        QTest::newRow("playing") << false << 8.0;
    }

    void aSeekMpvRunsAsItLeavesHardwareDecodingIsMadeAgain()
    {
        QFETCH(bool, paused);
        QFETCH(double, target);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("Half.mp4"));
        QVERIFY(QFile::copy(media("clip_30s.mp4"), path));
        {
            QFile file(path);
            QVERIFY(file.open(QIODevice::ReadWrite));
            QVERIFY(file.resize(file.size() / 2));
            // Cut short long ago, not a download still being written.
            QVERIFY(file.setFileTime(QDateTime::currentDateTime().addSecs(-3600), QFileDevice::FileModificationTime));
        }
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        player.setMpvProperty(QStringLiteral("vo"), QStringLiteral("null"));
        // The seeks mpv makes, counted by a client of the test's own.
        mpv_handle *watch = mpv_create_client(player.handle(), "test-seeks");
        QVERIFY(watch);
        const auto unwatch = qScopeGuard([&] { mpv_destroy(watch); });
        int seeksMade = 0;
        const auto seeks = [&] {
            for (const mpv_event *event = mpv_wait_event(watch, 0); event->event_id != MPV_EVENT_NONE;
                 event = mpv_wait_event(watch, 0)) {
                if (event->event_id == MPV_EVENT_SEEK)
                    ++seeksMade;
            }
            return seeksMade;
        };
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.load(path);
        player.play();
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(!player.isStarting() && player.duration() > 10, kTimeoutMs);
        if (paused) {
            player.pause();
            QTRY_VERIFY_WITH_TIMEOUT(player.isPaused(), kTimeoutMs);
        }
        seeks();
        seeksMade = 0;

        player.holdPlaybackRestartsForTests(true);
        auto unhold = qScopeGuard([&] { player.holdPlaybackRestartsForTests(false); });
        player.seekTo(target, true);
        QTRY_VERIFY_WITH_TIMEOUT(seeks() == 1, kTimeoutMs);   // mpv makes it
        QVERIFY(player.isSeeking());
        player.leaveHardwareDecodingForTests();
        QTRY_VERIFY2_WITH_TIMEOUT(seeks() == 2, "the seek wasn't asked for again", kTimeoutMs);
        unhold.dismiss();
        player.holdPlaybackRestartsForTests(false);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(player.position() >= target - 0.1 && player.position() < 14.9,
                 qPrintable(QString::number(player.position())));
        QCOMPARE(player.currentFile(), path);
        QCOMPARE(seeks(), 2);
    }

    // The flat view turned as mpv makes a seek, in a file mpv has read to
    // its end: the filter that the turn replaces can hold that end, and the
    // seek never landed (MpvPlayer::Private::writeVrFilters();
    // tst_vanished_files aDiskThatStopsForAMomentDoesNotEndTheFilm shows it
    // now and then). mpv is asked for the seek again. Its word that the
    // seek landed is held here, as if mpv had lost it, as above.
    void aSeekMpvRunsAsTheViewTurnsIsMadeAgain()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        // Each frame shows 0.44 s, as in aTurnedViewStillEnds(): mpv makes
        // no seek of its own for the new filter.
        player.setMpvProperty(QStringLiteral("speed"), 0.45);
        player.load(media("vrmeta_hemi_sbs.mp4"));
        QTRY_VERIFY_WITH_TIMEOUT(player.isVrViewOn() && player.duration() > 1.9, kTimeoutMs);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isStarting() && player.position() > 0, kTimeoutMs);
        const auto readToItsEnd = [&] {
            return player.getMpvProperty(QStringLiteral("demuxer-cache-state")).toMap().value(QStringLiteral("eof")).toBool();
        };
        QTRY_VERIFY_WITH_TIMEOUT(readToItsEnd(), kTimeoutMs);
        // The seeks mpv makes, counted by a client of the test's own.
        mpv_handle *watch = mpv_create_client(player.handle(), "test-seeks");
        QVERIFY(watch);
        const auto unwatch = qScopeGuard([&] { mpv_destroy(watch); });
        int seeksMade = 0;
        const auto seeks = [&] {
            for (const mpv_event *event = mpv_wait_event(watch, 0); event->event_id != MPV_EVENT_NONE;
                 event = mpv_wait_event(watch, 0)) {
                if (event->event_id == MPV_EVENT_SEEK)
                    ++seeksMade;
            }
            return seeksMade;
        };

        player.holdPlaybackRestartsForTests(true);
        auto unhold = qScopeGuard([&] { player.holdPlaybackRestartsForTests(false); });
        player.seekTo(0.4, true);
        QTRY_COMPARE_WITH_TIMEOUT(seeks(), 1, kTimeoutMs);   // mpv makes it
        QTRY_VERIFY_WITH_TIMEOUT(readToItsEnd(), kTimeoutMs);
        QVERIFY(player.isSeeking());
        QVERIFY(player.turnVrView(10, 0));
        // (Within a second: checkSeekIgnored() then ends the seek.)
        QTRY_VERIFY2_WITH_TIMEOUT(seeks() == 2, "the seek wasn't asked for again", 900);
        unhold.dismiss();
        player.holdPlaybackRestartsForTests(false);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(player.position() >= 0.3 && player.position() < 1.3, qPrintable(QString::number(player.position())));
        QCOMPARE(seeks(), 2);
    }

    // A song cut off part-way (an interrupted download) whose first frame
    // states how many follow, as LAME's and FFmpeg's MP3s do: FFmpeg takes
    // that length and says nothing at the end. The half that is there
    // plays, then the player says the file ended early. A whole song, and
    // a VBR song with no such header, are not cut short.
    void saysWhenASongIsCutShort()
    {
        const std::optional<medialength::MpegAudioCount> whole = medialength::countMpegAudio(media("tone.mp3"));
        QVERIFY(whole);
        // Whole: it holds all the bytes its header states, so no length is
        // claimed against the count.
        QCOMPARE(whole->claimedSeconds, -1.0);
        const std::optional<medialength::MpegAudioCount> noHeader = medialength::countMpegAudio(media("vbr_noxing.mp3"));
        QVERIFY(noHeader);
        QCOMPARE(noHeader->claimedSeconds, -1.0);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("half.mp3"));
        QVERIFY(QFile::copy(media("tone.mp3"), path));
        {
            QFile file(path);
            QVERIFY(file.open(QIODevice::ReadWrite));
            QVERIFY(file.resize(file.size() / 2));
        }
        const std::optional<medialength::MpegAudioCount> half = medialength::countMpegAudio(path);
        QVERIFY(half);
        // Half of it: the header's length, which the whole file has.
        QVERIFY2(std::abs(half->claimedSeconds - whole->seconds) < 0.1, qPrintable(QString::number(half->claimedSeconds)));
        QVERIFY2(half->seconds < whole->seconds * 0.6, qPrintable(QString::number(half->seconds)));

        // Its last 0.8 s gone: at 32 kbit/s that is only 3.2 KB, yet more
        // than the 0.5 s that is told.
        const QString tailPath = dir.filePath(QStringLiteral("tail.mp3"));
        QVERIFY(QFile::copy(media("tone.mp3"), tailPath));
        {
            QFile file(tailPath);
            QVERIFY(file.open(QIODevice::ReadWrite));
            QVERIFY(file.resize(file.size() - 3300));
        }
        const std::optional<medialength::MpegAudioCount> tail = medialength::countMpegAudio(tailPath);
        QVERIFY(tail);
        QVERIFY2(tail->claimedSeconds - tail->seconds > 0.5,
                 qPrintable(QStringLiteral("%1 / %2").arg(tail->claimedSeconds).arg(tail->seconds)));

        // Whole, with a stretch of damage inside (a bad sector, a copy that
        // went wrong): fewer frames count than the header states, but the
        // file holds all the bytes it states, and played to its end it is
        // not cut short.
        const QString damagedPath = dir.filePath(QStringLiteral("damaged.mp3"));
        QVERIFY(QFile::copy(media("tone.mp3"), damagedPath));
        {
            QFile file(damagedPath);
            QVERIFY(file.open(QIODevice::ReadWrite));
            const qint64 size = file.size();
            QVERIFY(file.seek(size / 4));
            QVERIFY(file.write(QByteArray(int(size / 3), '\0')) == size / 3);
        }
        const std::optional<medialength::MpegAudioCount> damaged = medialength::countMpegAudio(damagedPath);
        QVERIFY(damaged);
        QVERIFY2(damaged->seconds < whole->seconds - 0.5, qPrintable(QString::number(damaged->seconds)));
        QCOMPARE(damaged->claimedSeconds, -1.0);

        for (const QString &song : {path, damagedPath, media("tone.mp3"), media("vbr_noxing.mp3")}) {
            MpvPlayer player(MpvPlayer::Mode::Headless);
            showLog(player);
            player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
            // The cut one at its own speed: its frames are counted on a
            // thread of the pool, which on a busy machine (tests side by
            // side) can come after a second of sound at 4x has ended.
            player.setMpvProperty(QStringLiteral("speed"), song == path ? 1.0 : 4.0);
            QSignalSpy ended(&player, &MpvPlayer::endOfFile);
            QSignalSpy incomplete(&player, &MpvPlayer::fileIncomplete);
            QSignalSpy failed(&player, &MpvPlayer::loadFailed);
            player.load(song);
            player.play();
            QVERIFY2(ended.wait(kTimeoutMs), qPrintable(song));
            QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
            QVERIFY(failed.isEmpty());
            QCOMPARE(incomplete.count(), song == path ? 1 : 0);
        }
    }

    // A WMA song that keeps the header of a longer one it was cut from (2 s
    // of sound here, 10 stated): it lasts as long as its last packet says,
    // and nothing says that it is cut short. One that is cut short, a
    // broadcast and a film are left to mpv. (Made here, its sound plain
    // samples, half its packets with one piece of sound and half with ten.)
    void wmaThatStatesMoreThanItHoldsLastsAsLongAsItsSound()
    {
        const auto le = [](quint64 v, int n) {
            QByteArray b;
            for (; n > 0; --n, v >>= 8)
                b += char(v & 0xFF);
            return b;
        };
        constexpr int kPacket = 1700;   // of 0.1 s: 1600 bytes
        constexpr int kPreroll = 1000;
        // `film`: its one stream is a picture. `inside`: a picture is described
        // in the header's extension.
        const auto song = [&](double stated, int flags, bool film, bool inside = false) {
            QByteArray packets;
            for (int i = 0; i < 20; ++i) {
                const quint64 at = quint64(kPreroll + i * 100);
                const bool ten = i % 2;
                QByteArray body = QByteArray("\x01\x07", 2);   // stream 1, a piece's number
                if (ten) {
                    body = '\x81' + body + le(at, 4) + le(1, 1) + le(10, 1) + le(10 * 161, 2);
                    for (int k = 0; k < 10; ++k)
                        body += le(160, 1) + QByteArray(160, '\0');
                } else {
                    body += le(0, 4) + le(8, 1) + le(1600, 4) + le(at, 4) + QByteArray(1600, '\0');
                }
                const int padding = kPacket - 12 - int(body.size());
                packets += QByteArray("\x82\0\0", 3) + (ten ? '\x09' : '\x08') + '\x5D' + le(quint64(padding), 1)
                           + le(at, 4) + le(100, 2) + body + QByteArray(padding, '\0');
            }
            // Parity of the ones before it: no sound, whatever it looks like.
            packets += QByteArray("\x92\x02\0", 3) + packets.mid(3, 9) + "\x01\x07" + le(0, 4) + le(8, 1) + le(1600, 4)
                       + le(9000, 4) + QByteArray(kPacket - 27, '\0');
            const QByteArray file = QByteArray::fromHex("A1DCAB8C47A9CF118EE400C00C205365") + le(104, 8)
                                    + QByteArray(32, '\0') + le(20, 8) + le(quint64((stated * 1000 + kPreroll) * 10000), 8)
                                    + le(quint64(stated * 1e7), 8) + le(kPreroll, 8) + le(quint64(flags), 4)
                                    + le(kPacket, 4) + le(kPacket, 4) + le(128000, 4);
            const QByteArray stream = QByteArray::fromHex("9107DCB7B7A9CF118EE600C00C205365") + le(78 + 18, 8)
                                      + QByteArray::fromHex(film ? "C0EF19BC4D5BCF11A8FD00805F5C442B"
                                                                 : "409E69F84D5BCF11A8FD00805F5C442B")
                                      + QByteArray::fromHex("0057FB20555BCF11A8FD00805F5C442B") + le(0, 8) + le(18, 4)
                                      + le(0, 4) + le(1, 2) + le(0, 4) + le(1, 2) + le(1, 2) + le(8000, 4)
                                      + le(16000, 4) + le(2, 2) + le(16, 2) + le(0, 2);
            const QByteArray extension
                = !inside ? QByteArray()
                          : QByteArray::fromHex("B503BF5F2EA9CF118EE300C00C205365") + le(24 + 40, 8)
                                + QByteArray::fromHex("9107DCB7B7A9CF118EE600C00C205365") + le(40, 8)
                                + QByteArray::fromHex("C0EF19BC4D5BCF11A8FD00805F5C442B");
            const QByteArray head = QByteArray::fromHex("3026B2758E66CF11A6D900AA0062CE6C")
                                    + le(quint64(30 + file.size() + stream.size() + extension.size()), 8) + le(2, 4)
                                    + "\x01\x02" + file + stream + extension;
            return head + QByteArray::fromHex("3626B2758E66CF11A6D900AA0062CE6C") + le(quint64(50 + packets.size()), 8)
                   + QByteArray(16, '\0') + le(21, 8) + le(0x0101, 2) + packets;
        };
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("song.wma"));
        const auto count = [&](const QByteArray &bytes) -> std::optional<soundlength::Count> {
            return writeAsOf(path, bytes, 60) ? soundlength::count(QStringLiteral("asf"), path) : std::nullopt;
        };
        QVERIFY(!count(song(2.4, 2, false)));   // near enough
        QVERIFY(!count(song(10, 1, false)));    // a broadcast
        QVERIFY(!count(song(10, 2, true)));     // a film
        QVERIFY(!count(song(10, 2, false, true)));
        const QByteArray wma = song(10, 2, false);
        QVERIFY(!count(wma.left(wma.size() - 1)));
        QVERIFY(!count(wma.left(100)));
        const std::optional<soundlength::Count> whole = count(wma);
        QVERIFY(whole && whole->misstated && !whole->unstated && whole->claimedSeconds < 0);
        QVERIFY2(std::abs(whole->seconds - 2) < 0.001, qPrintable(QString::number(whole->seconds)));

        MpvPlayer player(MpvPlayer::Mode::Headless);
        player.pause();
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QSignalSpy incomplete(&player, &MpvPlayer::fileIncomplete);
        player.load(path);
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - 2) < 0.01,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        player.seek(1.8);
        player.play();
        QVERIFY(ended.wait(kTimeoutMs));
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        QVERIFY(incomplete.isEmpty());
    }

    // Songs whose header states a length that nothing looks at again: cut
    // off part-way, they showed it all, and a click past the cut went to
    // the next song. The count (soundlength::count()) says what is there,
    // and what the header claims; a whole one claims nothing. Each is made
    // here, its sound left empty, but for the FLAC.
    void countsTheSongsWhoseHeadersStateMore()
    {
        const auto le = [](quint64 v, int n) {
            QByteArray b;
            for (; n > 0; --n, v >>= 8)
                b += char(v & 0xFF);
            return b;
        };
        const auto be = [&](quint64 v, int n) {
            QByteArray b = le(v, n);
            std::reverse(b.begin(), b.end());
            return b;
        };
        const auto read = [](const QString &path) {
            QFile file(path);
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };
        const auto wav = [&](const QByteArray &fmt, int data) {
            const QByteArray chunks = "WAVEfmt " + le(fmt.size(), 4) + fmt + "data" + le(data, 4);
            return "RIFF" + le(chunks.size() + data, 4) + chunks + QByteArray(data, '\0');
        };
        // IMA ADPCM: 505 samples in a block of 256 bytes, and a wrong
        // number of bytes a second, as FFmpeg writes.
        const QByteArray ima = wav(le(0x11, 2) + le(1, 2) + le(8000, 4) + le(9999, 4) + le(256, 2) + le(4, 2) + le(2, 2)
                                       + le(505, 2), 256 * 40);
        const QByteArray aiff = "AIFFCOMM" + be(18, 4) + be(1, 2) + be(16000, 4) + be(16, 2) + be(0x400B, 2)
                                + be(64000, 2) + QByteArray(6, '\0') + "SSND" + be(8 + 32000, 4)
                                + QByteArray(8 + 32000, '\0');
        const QByteArray au = ".snd" + be(24, 4) + be(16000, 4) + be(1, 4) + be(8000, 4) + be(1, 4)
                              + QByteArray(16000, '\0');
        const QByteArray dsf = "DSD " + le(28, 8) + le(92 + 40000, 8) + le(0, 8) + "fmt " + le(52, 8) + le(1, 4)
                               + le(0, 4) + le(1, 4) + le(1, 4) + le(160000, 4) + le(1, 4) + le(320000, 8) + le(4096, 4)
                               + le(0, 4) + "data" + le(12 + 40000, 8) + QByteArray(40000, '\0');
        QByteArray wv, apeTable, ttaTable;
        for (int i = 0; i < 20; ++i) {   // blocks and frames of 0.1 s
            wv += "wvpk" + le(24 + 500, 4) + le(0x410, 2) + le(0, 2) + le(88200, 4) + le(i * 4410, 4) + le(4410, 4)
                  + le(9 << 23, 4) + le(0, 4) + QByteArray(500, '\0');
            apeTable += le(76 + 80 + i * 500, 4);
        }
        const QByteArray ape = "MAC " + le(3990, 2) + le(0, 2) + le(52, 4) + le(24, 4) + le(80, 4) + le(0, 4)
                               + le(20 * 500, 4) + le(0, 8) + QByteArray(16, '\0') + le(2000, 2) + le(0, 2) + le(4410, 4)
                               + le(4410, 4) + le(20, 4) + le(16, 2) + le(2, 2) + le(44100, 4) + apeTable
                               + QByteArray(20 * 500, '\0');
        const int ttaFrame = 44100 * 256 / 245;
        for (int i = 0; i < 3; ++i)
            ttaTable += le(4000, 4);
        const QByteArray tta = "TTA1" + le(1, 2) + le(2, 2) + le(16, 2) + le(44100, 4) + le(ttaFrame * 3, 4) + le(0, 4)
                               + ttaTable + le(0, 4) + QByteArray(3 * 4000, '\0');
        const QByteArray flac = read(media("tone.flac"));
        QVERIFY(flac.size() > 10000);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("song"));
        const auto count = [&](const char *format, const QByteArray &bytes) -> std::optional<soundlength::Count> {
            QFile file(path);
            if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
                return std::nullopt;
            file.close();
            return soundlength::count(QLatin1String(format), path);
        };
        const QByteArray tag = "ID3" + QByteArray("\x03\0\0\0\0\x02\0", 7) + QByteArray(256, 'x');
        const struct {
            const char *format;
            QByteArray bytes;
            double seconds;
            bool tagged;   // FFmpeg steps over an ID3v2 tag before it
        } songs[] = {
            {"flac", flac, 2, true}, {"wv", wv, 2, true},
            {"ape", ape, 2, true},   {"tta", tta, 3.0 * ttaFrame / 44100, true},
            {"wav", ima, 40 * 505 / 8000.0, true}, {"aiff", "FORM" + be(aiff.size(), 4) + aiff, 2, true},
            {"au", au, 2, false},    {"dsf", dsf, 2, false},
        };
        for (const auto &song : songs) {
            for (const QByteArray &before : {QByteArray(), tag}) {
                if (!before.isEmpty() && !song.tagged)
                    continue;
                const std::optional<soundlength::Count> whole = count(song.format, before + song.bytes);
                QVERIFY2(whole, song.format);
                QVERIFY2(std::abs(whole->seconds - song.seconds) < 0.01, qPrintable(QString::number(whole->seconds)));
                QVERIFY2(whole->claimedSeconds == -1 && !whole->unstated, song.format);
                const std::optional<soundlength::Count> half = count(song.format,
                                                                     before + song.bytes.left(song.bytes.size() / 2));
                QVERIFY2(half, song.format);
                QVERIFY2(half->seconds > song.seconds * 0.3 && half->seconds < song.seconds * 0.55,
                         qPrintable(QStringLiteral("%1: %2").arg(QLatin1String(song.format)).arg(half->seconds)));
                QVERIFY2(std::abs(half->claimedSeconds - song.seconds) < 0.01, song.format);
                QVERIFY2(half->wholeBytes == -1 || half->wholeBytes == before.size() + song.bytes.size(), song.format);
            }
            QVERIFY2(!count(song.format, song.bytes.left(20)), song.format);
        }

        // A WAV whose sizes were never filled in (a recording that broke
        // off, or a pipe): they claim nothing.
        QByteArray piped = ima;
        piped.replace(4, 4, le(0xFFFFFFFF, 4)).replace(ima.indexOf("data") + 4, 4, le(0xFFFFFFFF, 4));
        QVERIFY(!count("wav", piped));

        // A FLAC that doesn't state its length (recorded, or made through a
        // pipe): its last frame's number says it.
        QByteArray live = flac;
        live[21] = char(live[21] & 0xF0);
        live.replace(22, 4, QByteArray(4, '\0'));
        const std::optional<soundlength::Count> unstated = count("flac", live);
        QVERIFY(unstated && unstated->unstated);
        QVERIFY2(std::abs(unstated->seconds - 2) < 0.01, qPrintable(QString::number(unstated->seconds)));
        QCOMPARE(unstated->claimedSeconds, -1.0);

        // The same through a pipe from a WAV that didn't know its size: the
        // length stated is that of 4 GB of sound, and no song's.
        const int frameBytes = ((uchar(live[20]) >> 1 & 7) + 1) * 2;
        const std::optional<soundlength::Count> fromPipe =
            count("flac", QByteArray(live).replace(22, 4, be(0xFFFFFFFF / frameBytes, 4)));
        QVERIFY(fromPipe && fromPipe->unstated && fromPipe->claimedSeconds == -1);
        const std::optional<soundlength::Count> wvFromPipe = count("wv", QByteArray(wv).replace(12, 4, le(0xFFFFFFFF / 2, 4)));
        QVERIFY(wvFromPipe && wvFromPipe->unstated && wvFromPipe->claimedSeconds == -1);

        // Two songs in one file, the second shorter: its last frame's number
        // says nothing of the whole.
        QVERIFY(!count("flac", flac + flac.left(flac.size() / 2)));
        QVERIFY(!count("wv", wv + wv.left(wv.size() / 2)));

        // One made of nothing but the starts of frames, each of which could
        // be a frame up to any later one: given up, not tried for hours.
        const QByteArray start("\xFF\xF8\xC9\x18\x00\xC2", 6);
        QVERIFY(!count("flac", live.left(42).replace(4, 1, "\x80") + start.repeated(200000)));

        // An MP3 after two tags, the second a big one (a cover picture).
        const std::optional<medialength::MpegAudioCount> plain = medialength::countMpegAudio(media("tone.mp3"));
        count("", tag + "ID3" + QByteArray("\x03\0\0\0\x08\0\0", 7) + QByteArray(8 << 14, 'x') + read(media("tone.mp3")));
        const std::optional<medialength::MpegAudioCount> tagged = medialength::countMpegAudio(path);
        QVERIFY(plain && tagged);
        QCOMPARE(tagged->seconds, plain->seconds);
    }

    // The same, played: a FLAC cut in half shows the half that is there, a
    // skip in it lands, and at its end the player says it ended early.
    void aFlacCutShortSkipsInWhatIsThereAndSaysSo()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("half.flac"));
        QVERIFY(QFile::copy(media("tone.flac"), path));
        {
            QFile file(path);
            QVERIFY(file.open(QIODevice::ReadWrite));
            QVERIFY(file.resize(file.size() / 2));
            // Cut short long ago, not a download still being written.
            QVERIFY(file.setFileTime(QDateTime::currentDateTime().addSecs(-3600), QFileDevice::FileModificationTime));
        }
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QSignalSpy incomplete(&player, &MpvPlayer::fileIncomplete);
        player.load(path);
        player.pause();
        QTRY_VERIFY_WITH_TIMEOUT(player.duration() > 0.5 && player.duration() < 1.1, kTimeoutMs);
        player.seekTo(player.duration() * 0.5, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY(ended.isEmpty());
        QVERIFY2(std::abs(player.position() - player.duration() * 0.5) < 0.05, qPrintable(QString::number(player.position())));
        player.play();
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, kTimeoutMs);
        QCOMPARE(incomplete.count(), 1);

        // The last of a list, or the only one, is held at its end: said there
        // too, each time it plays to it, and not again as the hold goes.
        player.setHoldAtEnd(true);
        QSignalSpy reached(&player, &MpvPlayer::reachedEnd);
        player.load(path);
        player.pause();
        QTRY_VERIFY_WITH_TIMEOUT(player.duration() > 0.5 && player.duration() < 1.1, kTimeoutMs);
        for (int times = 1; times <= 2; ++times) {
            player.seekTo(player.duration() * 0.5, true);
            player.play();
            QTRY_COMPARE_WITH_TIMEOUT(reached.count(), times, kTimeoutMs);
            QCOMPARE(incomplete.count(), 1 + times);
        }
        QCOMPARE(ended.count(), 1);
        player.setHoldAtEnd(false);
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 2, kTimeoutMs);
        QCOMPARE(incomplete.count(), 3);

        // Not of a film that lacks only its last bytes, and plays in full.
        const QString film = dir.filePath(QStringLiteral("film.mp4"));
        QVERIFY(QFile::copy(media("clip_160x90.mp4"), film));
        {
            QFile file(film);
            QVERIFY(file.open(QIODevice::ReadWrite));
            QVERIFY(file.resize(file.size() - 8));
        }
        player.setMpvProperty(QStringLiteral("speed"), 4.0);
        player.setHoldAtEnd(true);
        player.load(film);
        player.play();
        QTRY_COMPARE_WITH_TIMEOUT(reached.count(), 3, kTimeoutMs);
        QCOMPARE(incomplete.count(), 3);
    }

    // Raw AAC states no length, and mpv's is a guess from the bitrate of
    // its start: 3.6 s for this 8 s file, which is quiet after 3 s. Its
    // frames are counted, but only once nothing has been written to it for
    // 10 s: until then it may still be being recorded.
    void rawAacShowsItsLengthOnceLeftAlone()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("song.aac"));
        QVERIFY(QFile::copy(media("tone_quiet_end.aac"), path));
        const QDateTime written = QDateTime::currentDateTime().addMSecs(-9500);
        {
            QFile file(path);
            QVERIFY(file.open(QIODevice::ReadWrite));
            QVERIFY(file.setFileTime(written, QFileDevice::FileModificationTime));
        }
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        qint64 counted = -1;
        connect(&player, &MpvPlayer::durationChanged, this, [&](double seconds) {
            if (counted < 0 && std::abs(seconds - 8.06) < 0.05)
                counted = written.msecsTo(QDateTime::currentDateTime());
        });
        player.load(path);
        player.pause();
        QTRY_VERIFY_WITH_TIMEOUT(counted >= 0, kTimeoutMs);
        QVERIFY2(counted > 9900, qPrintable(QString::number(counted)));
    }

    // An AVI cut off part-way (an interrupted download): it keeps its
    // header, which states every frame and the whole file's size, and loses
    // its index (at the end). FFmpeg plays the half that is there and ends
    // with no word of it; the player says the file ended early. A whole
    // AVI, and one whose header was never filled in (written to a pipe: no
    // size, 2^30 frames), are not cut short.
    void saysWhenAnAviIsCutShort()
    {
        const std::optional<medialength::AviCount> whole = medialength::countAvi(media("clip_4s.avi"));
        QVERIFY(whole);
        QVERIFY2(std::abs(whole->seconds - 4.0) < 0.15, qPrintable(QString::number(whole->seconds)));
        QCOMPARE(whole->claimedSeconds, -1.0);
        const std::optional<medialength::AviCount> pipe = medialength::countAvi(media("noindex.avi"));
        QVERIFY(pipe);
        QCOMPARE(pipe->claimedSeconds, -1.0);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("half.avi"));
        QVERIFY(QFile::copy(media("clip_4s.avi"), path));
        {
            QFile file(path);
            QVERIFY(file.open(QIODevice::ReadWrite));
            QVERIFY(file.resize(file.size() / 2));
        }
        const std::optional<medialength::AviCount> half = medialength::countAvi(path);
        QVERIFY(half);
        // The header's length, which the whole file has; about half of it there.
        QVERIFY2(std::abs(half->claimedSeconds - whole->seconds) < 0.15, qPrintable(QString::number(half->claimedSeconds)));
        QVERIFY2(half->seconds < whole->seconds * 0.65, qPrintable(QString::number(half->seconds)));

        for (const QString &film : {path, media("clip_4s.avi")}) {
            MpvPlayer player(MpvPlayer::Mode::Headless);
            showLog(player);
            player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
            player.setMpvProperty(QStringLiteral("vo"), QStringLiteral("null"));
            // The cut one at its own speed: its chunks are counted on a
            // thread of the pool, which on a busy machine can come late.
            player.setMpvProperty(QStringLiteral("speed"), film == path ? 1.0 : 4.0);
            QSignalSpy ended(&player, &MpvPlayer::endOfFile);
            QSignalSpy incomplete(&player, &MpvPlayer::fileIncomplete);
            QSignalSpy failed(&player, &MpvPlayer::loadFailed);
            player.load(film);
            player.play();
            QVERIFY2(ended.wait(kTimeoutMs), qPrintable(film));
            QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
            QVERIFY(failed.isEmpty());
            QCOMPARE(incomplete.count(), film == path ? 1 : 0);
        }
    }

    // A song or an AVI still being copied or downloaded as it opens: its
    // count finds less than its header states, and it looks cut short. Once
    // the rest is written, before mpv has read to where it stopped, it
    // plays to its end, which is no early one: nothing is said, and its
    // length is all of it. One whose writing stops part-way again is still
    // cut short, and told. A song whose header states no size isn't counted
    // again: its end alone says it was whole. (Side by side: at the end of
    // a file that grew, mpv waits a few seconds for more.) The one that
    // stops is told so once it hasn't grown for a while (here 2 s, not
    // the app's half minute: downloadWaitsAtItsEdgeAndPlaysOnAsItComes()),
    // by then long past, as playback reaches the end of what came: it ends
    // there at the next look at the file. What came as it played, mpv's
    // reader read as it came: it isn't read on there once more, which took
    // mpv 12 s more at the end of a file it had seen grow (its reader waits
    // 2 s each time it meets that end), the picture and time standing still.
    //
    // Under Wine the AVI is left out, and the function says so (skipped):
    // mpv's first read of it, as it opens, reaches where it then stops, and
    // Wine's C runtime (9.0) answers every _read() of a file after one that
    // read nothing with nothing again, until a seek, however much the file
    // has grown since. Microsoft's C runtime only does that after a Ctrl+Z
    // in a file read as text: mpv reads it as binary, and reads on as on
    // Linux and macOS. (A trace of Wine's runtime shows mpv's first read of
    // the AVI meeting that end as it opens, and every read after it grew
    // answered "already at EOF"; the songs' reads meet only their real end.)
    void grownWhilePlayingIsNotCutShort()
    {
        MpvPlayer::setDownloadStallForTests(2000);
        const auto stall = qScopeGuard([] { MpvPlayer::setDownloadStallForTests(0); });
        struct Case {
            const char *file;
            bool whole;   // written to its end, or to 70 % only
            bool statesSize;   // its Info header's byte count left in
            double stated;
            QString path;
            QByteArray all;
            std::unique_ptr<MpvPlayer> player;
            std::unique_ptr<QSignalSpy> loaded, ended, incomplete;
            double furthest = 0;
            QElapsedTimer waited = {};   // since playback reached the end of what came
            qint64 endedAfterWaitMs = -1;
        };
        std::vector<Case> cases;
        cases.push_back({"song_6s_320k.mp3", true, true, 6.06, {}, {}, {}, {}, {}, {}});
        if (!underWine())
            cases.push_back({"clip_6s.avi", true, true, 6.1, {}, {}, {}, {}, {}, {}});
        cases.push_back({"song_6s_320k.mp3", false, true, 6.06, {}, {}, {}, {}, {}, {}});
        cases.push_back({"song_6s_320k.mp3", true, false, 6.06, {}, {}, {}, {}, {}, {}});
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto cutAt = [](const Case &c) { return c.all.size() / 2; };
        for (Case &c : cases) {
            QFile in(media(c.file));
            QVERIFY(in.open(QIODevice::ReadOnly));
            c.all = in.readAll();
            if (!c.statesSize) {
                // Its first frame's Info header: flags 0x0F (frames, bytes,
                // seek table, quality); the bytes' flag taken out.
                const qsizetype info = c.all.indexOf("Info");
                QVERIFY(info > 0 && info < 100);
                QCOMPARE(quint8(c.all[info + 7]), quint8(0x0F));
                c.all[info + 7] = char(0x0D);
            }
            c.path = dir.filePath(QStringLiteral("download %1 %2").arg(&c - cases.data()).arg(QLatin1String(c.file)));
            QFile out(c.path);
            QVERIFY(out.open(QIODevice::WriteOnly));
            QCOMPARE(out.write(c.all.left(cutAt(c))), cutAt(c));
        }
        for (Case &c : cases) {
            c.player = std::make_unique<MpvPlayer>(MpvPlayer::Mode::Headless);
            showLog(*c.player);
            c.player->setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
            c.player->setMpvProperty(QStringLiteral("vo"), QStringLiteral("null"));
            c.loaded = std::make_unique<QSignalSpy>(c.player.get(), &MpvPlayer::fileLoaded);
            c.ended = std::make_unique<QSignalSpy>(c.player.get(), &MpvPlayer::endOfFile);
            c.incomplete = std::make_unique<QSignalSpy>(c.player.get(), &MpvPlayer::fileIncomplete);
            connect(c.player.get(), &MpvPlayer::positionChanged, c.player.get(),
                    [&c](double at) { c.furthest = std::max(c.furthest, at); });
            connect(c.player.get(), &MpvPlayer::waitingForDownloadChanged, c.player.get(), [&c](bool waiting) {
                if (waiting && !c.waited.isValid())
                    c.waited.start();
            });
            connect(c.player.get(), &MpvPlayer::endOfFile, c.player.get(), [&c] {
                if (c.waited.isValid())
                    c.endedAfterWaitMs = c.waited.elapsed();
            });
            c.player->pause();
            c.player->load(c.path);
        }
        for (Case &c : cases) {
            QTRY_VERIFY_WITH_TIMEOUT(!c.loaded->isEmpty(), kTimeoutMs);
            // Counted: the length of what is there, about half the header's.
            QTRY_VERIFY2_WITH_TIMEOUT(c.player->duration() > 0 && c.player->duration() < c.stated * 0.6,
                                      qPrintable(QString::number(c.player->duration())), kTimeoutMs);
        }
        // Written on, before mpv has read to where it stopped (paused, it
        // reads about a second ahead).
        for (Case &c : cases) {
            const qsizetype to = c.whole ? c.all.size() : c.all.size() * 7 / 10;
            QFile out(c.path);
            QVERIFY(out.open(QIODevice::WriteOnly | QIODevice::Append));
            QCOMPARE(out.write(c.all.mid(cutAt(c), to - cutAt(c))), to - cutAt(c));
        }
        // Whole, and of a size it states: counted again, its length is all
        // of it. Else the bar's end grows only as playback passes it.
        for (Case &c : cases) {
            if (c.whole && c.statesSize)
                QTRY_VERIFY2_WITH_TIMEOUT(std::abs(c.player->duration() - c.stated) < 0.15,
                                          qPrintable(QString::number(c.player->duration())), kTimeoutMs);
        }
        for (Case &c : cases) {
            c.player->setMpvProperty(QStringLiteral("speed"), 4.0);
            c.player->play();
        }
        for (Case &c : cases) {
            QTRY_VERIFY_WITH_TIMEOUT(!c.ended->isEmpty(), 3 * kTimeoutMs);
            QCOMPARE(c.ended->first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
            // The whole one played to its end, the other stopped short of it.
            if (c.whole)
                QVERIFY2(c.furthest > c.stated - 0.5, qPrintable(QString::number(c.furthest)));
            else
                QVERIFY2(c.furthest < c.stated - 0.5, qPrintable(QString::number(c.furthest)));
            QVERIFY2(c.incomplete->count() == (c.whole ? 0 : 1), qPrintable(c.path));
            // The one that stops: waited there for the next look at most.
            if (!c.whole)
                QVERIFY2(c.endedAfterWaitMs >= 0 && c.endedAfterWaitMs < 5000,
                         qPrintable(QStringLiteral("ended %1 ms after it began to wait").arg(c.endedAfterWaitMs)));
        }
        if (underWine())
            VP_SKIP("the songs pass; the AVI is left out under Wine, whose C runtime reads nothing more of a file "
                    "once a read has met its end, however it grows (see above)");
    }

    // An MP4 whose index comes last (as cameras and phones write them), cut
    // off before it, or a recording that was never finished: nothing in it
    // can play, and the reason says why in plain words, not "not a video
    // or audio file".
    void saysWhenAnMp4HasNoIndex()
    {
        using medialength::Mp4Index;
        QCOMPARE(medialength::mp4Index(media("clip_160x90.mp4")), Mp4Index::Present);
        QCOMPARE(medialength::mp4Index(media("tone.mp3")), Mp4Index::NotMp4);
        QCOMPARE(medialength::mp4Index(media("not_media.txt")), Mp4Index::NotMp4);
        QCOMPARE(medialength::mp4Index(media("color_640x360.mkv")), Mp4Index::NotMp4);

        const auto box = [](const char *type, quint32 size, const QByteArray &body) {
            QByteArray out(4, '\0');
            out[0] = char(size >> 24);
            out[1] = char(size >> 16);
            out[2] = char(size >> 8);
            out[3] = char(size);
            return out + type + body;
        };
        const QByteArray ftyp = box("ftyp", 24, QByteArray("isom\0\0\x02\0isomavc1", 16));
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto write = [&](const char *name, const QByteArray &bytes) {
            QFile file(dir.filePath(QLatin1String(name)));
            return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
        };
        // Its pictures' box says 100,000 bytes; 5,000 arrived.
        QVERIFY(write("cut.mp4", ftyp + box("free", 8, {}) + box("mdat", 100000, QByteArray(4992, '\x11'))));
        // Its pictures are whole; no index follows.
        QVERIFY(write("unfinished.mov", ftyp + box("mdat", 5008, QByteArray(5000, '\x11'))));
        // A 64-bit size, as files over 4 GB have, cut off too.
        QVERIFY(write("big.mp4", ftyp + box("mdat", 1, QByteArray::fromHex("0000000140000000") + QByteArray(4000, '\x11'))));
        // With its index first, cut off: plays to the cut (saysWhenAFileIsCutShort()).
        QVERIFY(write("indexfirst.mp4", ftyp + box("moov", 16, QByteArray(8, '\0')) + box("mdat", 100000, QByteArray(100, '\x11'))));
        QCOMPARE(medialength::mp4Index(dir.filePath("cut.mp4")), Mp4Index::CutOffBefore);
        QCOMPARE(medialength::mp4Index(dir.filePath("unfinished.mov")), Mp4Index::Missing);
        QCOMPARE(medialength::mp4Index(dir.filePath("big.mp4")), Mp4Index::CutOffBefore);
        QCOMPARE(medialength::mp4Index(dir.filePath("indexfirst.mp4")), Mp4Index::Present);
        // An iPhone photo (HEIC) or an AVIF picture is built the same way,
        // with no index: no recording, so no word of one.
        QVERIFY(write("photo", box("ftyp", 24, QByteArray("heic\0\0\0\0mif1heic", 16)) + box("meta", 108, QByteArray(100, '\0'))
                                   + box("mdat", 5008, QByteArray(5000, '\x11'))));
        QVERIFY(write("picture", box("ftyp", 24, QByteArray("avif\0\0\0\0avifmif1", 16)) + box("meta", 108, QByteArray(100, '\0'))
                                     + box("mdat", 5008, QByteArray(5000, '\x11'))));
        QCOMPARE(medialength::mp4Index(dir.filePath("photo")), Mp4Index::NotMp4);
        QCOMPARE(medialength::mp4Index(dir.filePath("picture")), Mp4Index::NotMp4);
        // Only in the cloud: not read, as a read would download all of it.
        {
            cloudfiles::setForTest([](const QString &path) { return path.endsWith(QLatin1String("unfinished.mov")); });
            const auto cloudBack = qScopeGuard([] { cloudfiles::setForTest(nullptr); });
            QCOMPARE(medialength::mp4Index(dir.filePath("unfinished.mov")), Mp4Index::NotMp4);
        }

        // A real camera file, cut in half: its index was at the end.
        QFile clip(media("clip_160x90.mp4"));
        QVERIFY(clip.open(QIODevice::ReadOnly));
        const QByteArray bytes = clip.readAll();
        // Moved to the end, as a camera writes it: ftyp, free, mdat, moov.
        const QByteArray moov = bytes.mid(32, 3019);
        const QByteArray mdat = bytes.mid(32 + 3019 + 8);
        QVERIFY(write("camera.mp4", (bytes.left(32) + mdat + moov).left((32 + mdat.size() + moov.size()) / 2)));
        QCOMPARE(medialength::mp4Index(dir.filePath("camera.mp4")), Mp4Index::CutOffBefore);

        const struct { const char *name; const char *says; } cases[] = {
            {"cut.mp4", "cut off before its index"},
            {"camera.mp4", "cut off before its index"},
            {"unfinished.mov", "its index is missing"},
        };
        for (const auto &c : cases) {
            MpvPlayer player(MpvPlayer::Mode::Headless);
            showLog(player);
            QSignalSpy failed(&player, &MpvPlayer::loadFailed);
            player.load(dir.filePath(QLatin1String(c.name)));
            player.play();
            QVERIFY2(failed.wait(kTimeoutMs), c.name);
            const QString reason = failed.first().at(1).toString();
            QVERIFY2(reason.contains(QLatin1String(c.says)), qPrintable(reason));
        }
        // Not said of a file that is no MP4.
        MpvPlayer player(MpvPlayer::Mode::Headless);
        QSignalSpy failed(&player, &MpvPlayer::loadFailed);
        player.load(media("not_media.txt"));
        player.play();
        QVERIFY(failed.wait(kTimeoutMs));
        QVERIFY2(!failed.first().at(1).toString().contains(QLatin1String("index")), qPrintable(failed.first().at(1).toString()));
    }

    // A file's own header look (crop, the streams that fix a file's times)
    // isn't abandoned as mpv starts that same file: on Windows mpv hands the
    // hook the player's path with backslashes ("C:/a/b.mp4" comes back as
    // "C:\\a\\b.mp4"), and before, every look still running then was
    // dropped, so a crop or a RealMedia, ADPCM WAV or Motion JPEG fix was
    // left out now and then (seen under Wine with mpv 0.42).
    void mpvsSpellingOfAFileIsTheSameFile()
    {
        using localstreams::sameFileName;
        QVERIFY(sameFileName(QStringLiteral("C:/Users/me/a b.mp4"), QStringLiteral("C:\\Users\\me\\a b.mp4"), true));
        QVERIFY(sameFileName(QStringLiteral("c:/users/ME/A B.MP4"), QStringLiteral("C:\\Users\\me\\a b.mp4"), true));
        QVERIFY(sameFileName(QStringLiteral("\\\\?\\C:\\long\\a.mp4"), QStringLiteral("C:\\long\\a.mp4"), true));
        QVERIFY(sameFileName(QStringLiteral("\\\\?\\UNC\\server\\share\\a.mp4"), QStringLiteral("//server/share/a.mp4"), true));
        QVERIFY(sameFileName(QStringLiteral("Z:/data/Café ✨.mkv"), QStringLiteral("Z:\\data\\Café ✨.mkv"), true));
        // Other files stay other files.
        QVERIFY(!sameFileName(QStringLiteral("C:/a/b.mp4"), QStringLiteral("C:\\a\\c.mp4"), true));
        QVERIFY(!sameFileName(QStringLiteral("C:/a/b.mp4"), QStringLiteral("D:\\a\\b.mp4"), true));
        QVERIFY(!sameFileName(QStringLiteral("C:/a/b.mp4"), QString(), true));
        // Elsewhere a backslash is part of a name, and case counts.
        QVERIFY(sameFileName(QStringLiteral("/home/me/a.mp4"), QStringLiteral("/home/me/a.mp4"), false));
        QVERIFY(!sameFileName(QStringLiteral("/home/me/a.mp4"), QStringLiteral("/home/me/A.mp4"), false));
        QVERIFY(!sameFileName(QStringLiteral("/home/me/a\\b.mp4"), QStringLiteral("/home/me/a/b.mp4"), false));
    }

    // The reason shown for a file that can't be played says what is wrong
    // in plain words.
    // Windows: a path too long for plain CreateFileW (what mpv opens files
    // with) goes to mpv with the "\\?\" prefix, whole and with
    // backslashes; short paths, links and other systems' paths as they are.
    void longWindowsPathsGetThePrefix()
    {
        const QString dir = QStringLiteral("C:/Users/me/Videos/") + QString(240, QLatin1Char('x'));
        const QString winDir = QStringLiteral("C:\\Users\\me\\Videos\\") + QString(240, QLatin1Char('x'));
        QCOMPARE(MpvPlayer::pathForMpv(dir + QStringLiteral("/Ünï ✨ #1.mp4"), true),
                 QStringLiteral("\\\\?\\") + winDir + QStringLiteral("\\Ünï ✨ #1.mp4"));
        QCOMPARE(MpvPlayer::pathForMpv(dir + QStringLiteral("/sub/../a.mp4"), true),
                 QStringLiteral("\\\\?\\") + winDir + QStringLiteral("\\a.mp4"));
        QCOMPARE(MpvPlayer::pathForMpv(QStringLiteral("//server/share/") + QString(240, QLatin1Char('y')) + QStringLiteral("/a.mp4"), true),
                 QStringLiteral("\\\\?\\UNC\\server\\share\\") + QString(240, QLatin1Char('y')) + QStringLiteral("\\a.mp4"));
        const QString already = QStringLiteral("\\\\?\\") + winDir + QStringLiteral("\\a.mp4");
        QCOMPARE(MpvPlayer::pathForMpv(already, true), already);
        // Left as they are:
        const QString shortPath = QStringLiteral("C:/Users/me/Videos/Café #1.mp4");
        QCOMPARE(MpvPlayer::pathForMpv(shortPath, true), shortPath);
        const QString url = QStringLiteral("https://example.com/") + QString(300, QLatin1Char('z')) + QStringLiteral(".mp4");
        QCOMPARE(MpvPlayer::pathForMpv(url, true), url);
        QCOMPARE(MpvPlayer::pathForMpv(dir + QStringLiteral("/a.mp4"), false), dir + QStringLiteral("/a.mp4"));
    }

    void describesWhyAFileCantPlay()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString empty = dir.filePath(QStringLiteral("empty.mkv"));
        const QString midi = dir.filePath(QStringLiteral("song.mid"));
        QFile e(empty);
        QVERIFY(e.open(QIODevice::WriteOnly));
        e.close();
        QFile m(midi);
        QVERIFY(m.open(QIODevice::WriteOnly));
        m.write(QByteArray::fromHex("4d54686400000006000000010060"));
        m.close();

        const auto reasonFor = [](const QString &path) {
            MpvPlayer player(MpvPlayer::Mode::Headless);
            QSignalSpy failed(&player, &MpvPlayer::loadFailed);
            player.load(path);
            return failed.wait(kTimeoutMs) ? failed.first().at(1).toString() : QString();
        };
        // Each reason is asked for once: every call starts a player.
        const QString emptyReason = reasonFor(empty);
        QVERIFY2(emptyReason.contains(QLatin1String("empty")), qPrintable(emptyReason));
        // A MIDI header without any notes: a broken MIDI file.
        const QString midiReason = reasonFor(midi);
        QVERIFY2(midiReason.contains(QLatin1String("MIDI file, but it is damaged")), qPrintable(midiReason));
        const QString textReason = reasonFor(media("not_media.txt"));
        QVERIFY2(textReason.contains(QLatin1String("not a video or audio file")), qPrintable(textReason));
        const QString goneReason = reasonFor(dir.filePath(QStringLiteral("gone.mp4")));
        QVERIFY2(goneReason.contains(QLatin1String("no longer there")), qPrintable(goneReason));
    }

    // Of links, only those to a file or a web stream are given to mpv
    // (playback::mayOpen()). One of another kind, wherever it came from,
    // fails with the reason, and all else goes as with any other link that
    // can't be played: the film before it ends, the failure is told once,
    // later and not from inside load(), and what is asked for next plays.
    void linksOfOtherKindsAreNotGivenToMpv()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString clip = media("clip_160x90.mp4");
        const QString wav = dir.filePath(QStringLiteral("song.wav"));
        QVERIFY(writeToneWav(wav, 3));

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.pause();
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QStringList events;
        QString reason;
        connect(&player, &MpvPlayer::loadFailed, this, [&](const QString &path, const QString &why) {
            events.append(QStringLiteral("failed ") + path);
            reason = why;
        });
        connect(&player, &MpvPlayer::endOfFile, this, [&](MpvPlayer::EndReason how, const QString &path) {
            events.append(QStringLiteral("end %1 %2").arg(int(how)).arg(path));
        });
        // What mpv was asked to open last, read once it has been.
        const auto given = [&] { return player.getMpvProperty(QStringLiteral("playlist/0/filename")).toString(); };
        // From a film that plays: what was told, up to the failure's end.
        const auto failsAfterAFilm = [&](const QString &link) {
            loaded.clear();
            player.load(clip);
            if (!loaded.wait(kTimeoutMs))
                return QStringList{QStringLiteral("the film didn't load")};
            events.clear();
            player.load(link);
            const bool toldAtOnce = !events.isEmpty();
            const QString last = QStringLiteral("end %1 %2").arg(int(MpvPlayer::EndReason::Error)).arg(link);
            if (toldAtOnce || !QTest::qWaitFor([&] { return events.contains(last); }, kTimeoutMs))
                return QStringList{QStringLiteral("told at once, or no failure")} + events;
            QTest::qWait(50);   // nothing more is told
            return events;
        };
        const auto asAnyOther = [&](const QString &link) {
            return QStringList{QStringLiteral("end %1 %2").arg(int(MpvPlayer::EndReason::Stop)).arg(clip),
                               QStringLiteral("failed ") + link,
                               QStringLiteral("end %1 %2").arg(int(MpvPlayer::EndReason::Error)).arg(link)};
        };

        // A web link that nothing answers: mpv is asked for it, and says so.
        const QString web = QStringLiteral("http://127.0.0.1:1/film.mp4");
        QCOMPARE(failsAfterAFilm(web), asAnyOther(web));
        QCOMPARE(given(), web);
        const QString webReason = reason;

        for (const QString &link :
             {QStringLiteral("av://lavfi:testsrc"), QStringLiteral("AV://lavfi:testsrc"), QStringLiteral("edl://") + clip,
              QStringLiteral("lavf://file:") + clip, QStringLiteral("memory://text"), QStringLiteral("archive://") + clip,
              QStringLiteral("file:av://lavfi:testsrc"), wavfix::streamUrl(wav)}) {
            QCOMPARE(failsAfterAFilm(link), asAnyOther(link));
            QVERIFY2(given() != link && !given().isEmpty(), qPrintable(given()));
            QVERIFY2(reason != webReason && reason.contains(QLatin1String("links of this kind")), qPrintable(reason));
            QCOMPARE(reason, MpvPlayer::describeLoadError(link, MPV_ERROR_LOADING_FAILED));
            QVERIFY(player.isIdle() && !player.isStarting());
        }
        // The next one asked for plays, as if nothing had been.
        loaded.clear();
        events.clear();
        player.load(QUrl::fromLocalFile(clip).toString());
        QVERIFY(loaded.wait(kTimeoutMs));
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(player.position() > 0.0, kTimeoutMs);
        QVERIFY2(events.isEmpty(), qPrintable(events.join(QStringLiteral("; "))));
        // One asked for and replaced at once takes nothing from the next.
        loaded.clear();
        player.load(QStringLiteral("av://lavfi:testsrc"));
        player.load(clip);
        QVERIFY(loaded.wait(kTimeoutMs));
        QCOMPARE(loaded.last().first().toString(), clip);
        QCOMPARE(given(), clip);
        QVERIFY(!player.isIdle());
    }

    // A playlist saved under a media name that names itself, or two that
    // name each other: mpv plays the file named in its place, finds a list
    // it has opened already, and stops it as an endless loop, said only in
    // its log, with the end of a file stopped, as when another file is
    // asked for; then it waits. It is a file that can't be played, told
    // once, whichever of the two the window reads first (held: the log
    // line first, as on a busy computer). A list under a media name that
    // names a song, and one that names the same song twice, play it.
    void aPlaylistThatNamesItselfCantPlay_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<bool>("logFirst");
        QTest::addColumn<bool>("plays");
        QTest::newRow("itself") << "self.mp4" << false << false;
        QTest::newRow("itself, log read first") << "self.mp4" << true << false;
        QTest::newRow("each other") << "a.mp3" << false << false;
        QTest::newRow("each other, log read first") << "a.mp3" << true << false;
        QTest::newRow("a song") << "list.mp3" << false << true;
        QTest::newRow("a song twice") << "twice.mkv" << false << true;
    }

    void aPlaylistThatNamesItselfCantPlay()
    {
        QFETCH(QString, name);
        QFETCH(bool, logFirst);
        QFETCH(bool, plays);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto write = [&](const char *file, const QByteArray &text) {
            QFile f(dir.filePath(QLatin1String(file)));
            return f.open(QIODevice::WriteOnly) && f.write(text) == text.size();
        };
        QVERIFY(write("self.mp4", "#EXTM3U\nself.mp4\n"));
        QVERIFY(write("a.mp3", "#EXTM3U\nb.mkv\n"));
        QVERIFY(write("b.mkv", "#EXTM3U\na.mp3\n"));
        QVERIFY(write("list.mp3", "#EXTM3U\ntone.flac\n"));
        QVERIFY(write("twice.mkv", "#EXTM3U\ntone.flac\ntone.flac\n"));
        QVERIFY(QFile::copy(media("tone.flac"), dir.filePath(QStringLiteral("tone.flac"))));
        const QString path = dir.filePath(name);

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.holdStopEndsForTests(logFirst);
        QSignalSpy failed(&player, &MpvPlayer::loadFailed);
        QStringList ends;   // the app's file's ends, but those said as stopped or redirected
        connect(&player, &MpvPlayer::endOfFile, &player, [&](MpvPlayer::EndReason reason, const QString &at) {
            if (at == path && reason == MpvPlayer::EndReason::Eof)
                ends.append(QStringLiteral("end"));
            else if (at == path && reason == MpvPlayer::EndReason::Error)
                ends.append(QStringLiteral("error"));
        });
        player.load(path);
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(!ends.isEmpty(), kTimeoutMs);
        // A late second word would show by now.
        QTest::qWait(500);
        if (plays) {
            QCOMPARE(ends.first(), QStringLiteral("end"));   // the song may play again after
            QVERIFY2(failed.isEmpty(), qPrintable(failed.isEmpty() ? QString() : failed.first().at(1).toString()));
            return;
        }
        QCOMPARE(ends, QStringList({"error"}));
        QCOMPARE(failed.count(), 1);
        QCOMPARE(failed.first().at(0).toString(), path);
        const QString why = failed.first().at(1).toString();
        QVERIFY2(why.contains(QLatin1String("not a video or audio file")), qPrintable(why));
    }

    // The same, while another file was asked for (Next pressed as the list
    // stopped): mpv gives out its log after its other reports, so its word
    // on the loop can come after the next file has started. That file is
    // not the one it speaks of: stopped later by the person, or left for a
    // third file picked after it, it is no file that can't be played.
    void aPlaylistThatNamesItselfSaysNothingOfTheNextFile_data()
    {
        QTest::addColumn<bool>("thirdFile");
        QTest::newRow("stopped") << false;
        QTest::newRow("another file picked") << true;
    }

    void aPlaylistThatNamesItselfSaysNothingOfTheNextFile()
    {
        QFETCH(bool, thirdFile);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString self = dir.filePath(QStringLiteral("self.mp4"));
        QFile f(self);
        QVERIFY(f.open(QIODevice::WriteOnly));
        QVERIFY(f.write("#EXTM3U\nself.mp4\n") > 0);
        f.close();
        const QString next = media("clip_30s.mp4");

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QTRY_VERIFY_WITH_TIMEOUT(player.isIdle() && player.getMpvProperty(QStringLiteral("idle-active")).toBool(),
                                 kTimeoutMs);
        QSignalSpy failed(&player, &MpvPlayer::loadFailed);
        holdmpv::FileStarts starts(player);
        player.load(self);
        player.play();
        // mpv stops the list and waits, idle; then the next file plays.
        // Every word of both waits unread, its log last. mpv is idle from
        // before until it has taken the list: the idle waited for is the
        // one after the list started, or the next file would take its place
        // before it plays, and nothing here would be tested.
        QTest::qWait(0);
        QVERIFY(starts.untilStarted());
        QVERIFY(holdmpv::untilIdle(player));
        player.load(next);
        QVERIFY(holdmpv::untilPlaying(player, next));
        QTRY_VERIFY_WITH_TIMEOUT(player.currentFile() == next && !player.isIdle(), kTimeoutMs);
        QTest::qWait(300);   // the log, read by now
        // Stopped as any file is (Clear), or as any file is when another is
        // picked: no file that can't be played.
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        if (thirdFile) {
            const QString third = media("clip_160x90.mp4");
            player.load(third);
            QVERIFY(holdmpv::untilPlaying(player, third));
        } else {
            player.stop();
        }
        QTRY_VERIFY_WITH_TIMEOUT(!ended.isEmpty(), kTimeoutMs);
        QTest::qWait(300);
        for (const QList<QVariant> &args : failed)
            QVERIFY2(args.at(0).toString() != next, qPrintable(args.at(1).toString()));
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Stop);
        QCOMPARE(ended.first().at(1).toString(), next);
    }

    // MIDI is notes, not sound: the app's synthesizer plays them
    // (MidiStream.h) and mpv gets a WAV. Length, seeking and the end of the
    // file work as for any audio file, and everything reported names the
    // .mid file.
    void playsMidiFiles()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy failed(&player, &MpvPlayer::loadFailed);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.pause();
        player.load(media("tune.mid"));
        QVERIFY(loaded.wait(kTimeoutMs));
        QCOMPARE(loaded.first().first().toString(), media("tune.mid"));
        // 2 s of notes and the 1 s release tail.
        QTRY_VERIFY_WITH_TIMEOUT(qAbs(player.duration() - 3.0) < 0.05, kTimeoutMs);
        QTRY_COMPARE_WITH_TIMEOUT(player.getMpvProperty(QStringLiteral("audio-codec-name")).toString(),
                                  QStringLiteral("pcm_s16le"), kTimeoutMs);
        player.seek(2.7);
        player.play();
        QVERIFY(ended.wait(kTimeoutMs));
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        QCOMPARE(ended.first().at(1).toString(), media("tune.mid"));
        QVERIFY(failed.isEmpty());
    }

    // The synthesizer makes sound: the notes are heard (piano, bass, drums),
    // the tail fades to silence, and an .rmi (the same song in a RIFF
    // wrapper) sounds the same.
    void midiSynthesizerMakesSound()
    {
        QFile f(media("tune.mid"));
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray song = f.readAll();
        const QString font = midi::findSoundFont();
        QVERIFY2(!font.isEmpty(), "no TimGM6mb.sf2 beside the test");

        const midi::SongInfo info = midi::songInfo(song);
        QVERIFY(info.ok);
        QCOMPARE(info.notes, 4 * 3 + 2 + 8 + 2 + 2);   // chords, bass, hi-hat, kick, snare
        QVERIFY(qAbs(info.lengthMs - 1990) <= 1);       // the last note ends 10 ms before 2 s
        const QByteArray pcm = midi::renderAll(song, font);
        const qsizetype frames = qsizetype(info.lengthMs + midi::kTailMs) * midi::kSampleRate / 1000;
        QCOMPARE(pcm.size(), frames * midi::kChannels * 2);

        const auto peak = [&](double from, double to) {
            const auto *s = reinterpret_cast<const qint16 *>(pcm.constData());
            Q_ASSERT(qsizetype(to * midi::kSampleRate) * midi::kChannels * 2 <= pcm.size());
            int p = 0;
            for (qsizetype i = qsizetype(from * midi::kSampleRate) * midi::kChannels;
                 i < qsizetype(to * midi::kSampleRate) * midi::kChannels; ++i)
                p = std::max(p, std::abs(int(s[i])));
            return p;
        };
        QVERIFY2(peak(0.0, 0.5) > 4000, qPrintable(QString::number(peak(0.0, 0.5))));
        QVERIFY2(peak(1.5, 2.0) > 4000, qPrintable(QString::number(peak(1.5, 2.0))));
        QVERIFY2(peak(2.88, 2.98) < 300, qPrintable(QString::number(peak(2.88, 2.98))));
        QVERIFY(peak(0.0, 2.98) < 32767);   // no clipping

        QByteArray rmi = "RIFF" + QByteArray(4, '\0') + "RMIDdata";
        const quint32 n = quint32(song.size());
        rmi += QByteArray(reinterpret_cast<const char *>(&n), 4) + song;   // little-endian hosts
        QCOMPARE(midi::renderAll(rmi, font), pcm);
        // A chunk that claims more bytes than the file has: refused, no crash.
        QVERIFY(midi::midiData("RIFF" + QByteArray(4, '\0') + "RMIDdata" + QByteArray(4, '\xff') + "MThd").isEmpty());
    }

    // Without the instrument sounds, the message says what is missing.
    void saysWhenTheInstrumentSoundsAreMissing()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString song = dir.filePath(QStringLiteral("song.mid"));
        QVERIFY(QFile::copy(media("tune.mid"), song));
        qputenv("VP_SOUNDFONT", dir.filePath(QStringLiteral("gone.sf2")).toUtf8());
        const QString reason = MpvPlayer::describeLoadError(song, MPV_ERROR_LOADING_FAILED);
        qunsetenv("VP_SOUNDFONT");
        QVERIFY2(reason.contains(QLatin1String("instrument sounds")), qPrintable(reason));
        QVERIFY2(reason.contains(midi::soundFontFileName()), qPrintable(reason));
        // A sound device that fails is not blamed on the MIDI file.
        QVERIFY(!MpvPlayer::describeLoadError(song, MPV_ERROR_AO_INIT_FAILED).contains(QLatin1String("MIDI")));
    }

    void holdsTheLastFrameAtTheEnd()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QSignalSpy reached(&player, &MpvPlayer::reachedEnd);
        player.setHoldAtEnd(true);
        // Four times normal speed: the 2 s clip is played to its end three
        // times; the ends are the same.
        player.setMpvProperty(QStringLiteral("speed"), 4.0);
        player.load(media("clip_160x90.mp4"));
        player.play();
        QVERIFY(reached.wait(kTimeoutMs));
        QVERIFY(player.isAtEnd());
        QVERIFY(!player.isIdle());
        QTRY_VERIFY_WITH_TIMEOUT(player.isPaused(), kTimeoutMs);
        QCOMPARE(player.currentFile(), media("clip_160x90.mp4"));
        QVERIFY(ended.isEmpty());   // still loaded

        // Seeking back leaves the end; playing on reaches it again.
        player.seek(0.5);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isAtEnd() && qAbs(player.position() - 0.5) < 0.1, kTimeoutMs);
        player.play();
        QVERIFY(reached.wait(kTimeoutMs));
        QCOMPARE(reached.count(), 2);

        // A file loaded there is no longer at the end, even if mpv's own
        // word on that is still to come (held back here, as on a busy
        // computer). Turned off, the next end unloads the file as before.
        bool atEndWhenLoaded = true;
        QObject context;
        connect(&player, &MpvPlayer::fileLoaded, &context, [&] { atEndWhenLoaded = player.isAtEnd(); });
        player.setHoldAtEnd(false);
        player.load(media("tone.opus"));
        player.play();
        QVERIFY(holdmpv::untilPlaying(player, media("tone.opus")));
        QTRY_VERIFY_WITH_TIMEOUT(player.currentFile() == media("tone.opus"), kTimeoutMs);
        QVERIFY(!atEndWhenLoaded);
        QTRY_VERIFY_WITH_TIMEOUT(!ended.isEmpty() && ended.last().at(0).value<MpvPlayer::EndReason>()
                                     == MpvPlayer::EndReason::Eof, kTimeoutMs);
        QTRY_VERIFY_WITH_TIMEOUT(player.isIdle(), kTimeoutMs);
    }

    void rotatedVideoReportsDisplaySize()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.pause();
        player.load(media("rotated_90.mp4"));
        // Stored as 160x90, shown rotated: the window logic needs 90x160.
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(90, 160), kTimeoutMs);
    }

    // The size the window rules and Fit work from is the shape the picture
    // is shown in, for every way that differs from the size stored in the
    // file: turned by the file's display matrix (phone video), pixels that
    // aren't square (DVD, HDV camcorders), and both at once. The height of
    // the stored frames, turned like the picture, comes with it (Fit needs
    // it for tall pixels, sizing::mpvPictureRect()). Headless, mpv turns the
    // picture with a filter (vo=null can't turn it); the real window's
    // renderer turns it itself, which tst_window_size checks. Not here: wide
    // pixels that are also turned. mpv's filter keeps the pixels' shape
    // unturned (shown 568x720), the renderer turns it too (480x853), and the
    // app only ever plays through the renderer.
    void displaySizeOfTurnedAndNonSquareVideo_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<QSize>("shown");
        QTest::addColumn<int>("sourceHeight");
        QTest::newRow("turned 90") << "color_160x90_rotated90.mp4" << QSize(90, 160) << 160;
        QTest::newRow("turned 180") << "color_160x90_rotated180.mp4" << QSize(160, 90) << 90;
        QTest::newRow("phone, turned 270") << "color_1280x720_rotated270.mp4" << QSize(720, 1280) << 1280;
        QTest::newRow("4:3 DVD, 8:9 pixels") << "color_720x480_tallpixels.mp4" << QSize(720, 540) << 480;
        QTest::newRow("16:9 DVD, 32:27 pixels") << "color_720x480_widepixels.mp4" << QSize(853, 480) << 480;
        QTest::newRow("16:9 PAL DVD, 64:45 pixels") << "color_720x576_widepixels.mp4" << QSize(1024, 576) << 576;
        QTest::newRow("4:3 PAL DVD, 16:15 pixels") << "color_720x576_43pixels.mp4" << QSize(768, 576) << 576;
        QTest::newRow("HDV 1440x1080, 4:3 pixels") << "color_1440x1080_anamorphic.mp4" << QSize(1920, 1080) << 1080;
        // Crops in the container (ContainerCrop.h): the frames are cut to
        // the part shown, so they are as high as it.
        QTest::newRow("MP4 clean aperture 640x360 of 640x480") << "crop_mp4_clap.mp4" << QSize(640, 360) << 360;
        QTest::newRow("MKV PixelCrop 640x360 of 640x480") << "crop_mkv_pixelcrop.mkv" << QSize(640, 360) << 360;
        QTest::newRow("MP4 clean aperture off the centre") << "clap_offcentre_320x240.mp4" << QSize(160, 120) << 120;
        QTest::newRow("MKV PixelCrop on four sides") << "pixelcrop_uneven_320x240.mkv" << QSize(280, 180) << 180;
        // Cut, then turned upright: 640x352 stored part, shown 352x640.
        QTest::newRow("MP4 clean aperture, turned 90") << "color_640x480_clap352_rotated90.mp4" << QSize(352, 640) << 640;
    }

    void displaySizeOfTurnedAndNonSquareVideo()
    {
        QFETCH(QString, file);
        QFETCH(QSize, shown);
        QFETCH(int, sourceHeight);
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.pause();
        player.load(media(qPrintable(file)));
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), shown, kTimeoutMs);
        QCOMPARE(player.videoSourceHeight(), sourceHeight);
    }

    // A VR video shows one eye's view, flat (VrView.h, docs/vr.md): known
    // by its container (Google's boxes in MP4, Matroska's Projection) or by
    // its name, at the size that keeps its detail, as an ordinary camera 100
    // degrees across would have filmed it: straight squares, the left eye's
    // red disc where it should be.
    void vrVideoShowsItsFlatView_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<QSize>("shown");
        QTest::addColumn<vrview::Layout>("layout");
        using vrview::Projection;
        using vrview::Stereo;
        QTest::newRow("MP4 VR180 side by side, by its boxes")
            << "vrmeta_hemi_sbs.mp4" << QSize(388, 218)
            << vrview::Layout{Projection::HalfEquirect, Stereo::SideBySide, 0};
        QTest::newRow("Matroska 360 top-bottom, by its Projection")
            << "vrmeta_sphere_tb.mkv" << QSize(388, 218) << vrview::Layout{Projection::Equirect, Stereo::TopBottom, 0};
        QTest::newRow("fisheye 200 side by side, by its name")
            << "vrname_lens_MKX200.mp4" << QSize(350, 196)
            << vrview::Layout{Projection::Fisheye, Stereo::SideBySide, 200};
        QTest::newRow("360 one eye, by its name")
            << "walk_VR_360.mp4" << QSize(388, 218) << vrview::Layout{Projection::Equirect, Stereo::Mono, 0};
        // Containers whose headers the player doesn't read (showNamedVrFlat() in LocalStreams.cpp).
        QTest::newRow("360 one eye, by its name, MPEG-TS")
            << "walk_VR_360.ts" << QSize(388, 218) << vrview::Layout{Projection::Equirect, Stereo::Mono, 0};
        QTest::newRow("360 one eye, by its name, AVI")
            << "walk_VR_360.avi" << QSize(388, 218) << vrview::Layout{Projection::Equirect, Stereo::Mono, 0};
    }

    void vrVideoShowsItsFlatView()
    {
        QFETCH(QString, file);
        QFETCH(QSize, shown);
        QFETCH(vrview::Layout, layout);
        QTemporaryDir dir;
        const QString path = file.startsWith(QLatin1String("walk_VR_360")) ? named360(dir, QFileInfo(file).suffix())
                                                                           : media(qPrintable(file));
        QVERIFY(!path.isEmpty());
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.pause();
        player.load(path);
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), shown, kTimeoutMs);
        QTRY_VERIFY_WITH_TIMEOUT(player.isVrViewOn(), kTimeoutMs);
        QVERIFY2(player.vrLayout() == layout, qPrintable(vrview::describe(player.vrLayout())));
        QCOMPARE(player.videoFrameSize(), shown);
        QVERIFY(player.isVideoCropSetForFile());   // no trim of bars in the view
        const VrSceneMatch match = matchVrScene(shownPicture(player.handle()));
        qInfo("the scene: off by %.1f, the disc %.2f red, %.2f blue", match.difference, match.red, match.blue);
        QVERIFY2(match.difference < 8 && match.red > 0.8 && match.blue == 0,
                 qPrintable(QStringLiteral("off by %1, the disc %2 red, %3 blue")
                                .arg(match.difference)
                                .arg(match.red)
                                .arg(match.blue)));
    }

    // The same .ts under a film's title that holds a number plays as stored,
    // and so does the named one once the viewer has turned its view off.
    void aTsFileThatIsNotNamedVrShowsAsStored_data()
    {
        QTest::addColumn<bool>("named");
        QTest::newRow("a number in its title") << false;
        QTest::newRow("turned off by the viewer") << true;
    }

    void aTsFileThatIsNotNamedVrShowsAsStored()
    {
        QFETCH(bool, named);
        QTemporaryDir dir;
        QString path;
        if (named) {
            path = named360(dir, QStringLiteral("ts"));
            QVERIFY(!path.isEmpty());
            vrview::noteViewersChoice(path, QSize(1024, 512), vrview::Layout());
        } else {
            path = dir.filePath(QStringLiteral("The.360.Show.2160p.ts"));
            QVERIFY(QFile::copy(media("vrname_walk_360.ts"), path));
        }
        const auto forget = qScopeGuard([] { vrview::forgetViewersChoices(); });
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.pause();
        player.load(path);
        QTRY_VERIFY_WITH_TIMEOUT(player.isVideoSizeSettled(), kTimeoutMs);
        QCOMPARE(player.videoSize(), QSize(1024, 512));
        QCOMPARE(videoFilters(player), QString());
        QVERIFY(!player.isVrViewOn());
    }

    // V turns the view off, the picture as stored, and on again, paused:
    // mpv shows the new picture and says its size. The next file starts
    // with it off again; one that isn't VR shows as stored.
    void flatVrViewTurnsOffAndOnAgain()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy changed(&player, &MpvPlayer::vrViewChanged);
        player.pause();
        QVERIFY(!player.setVrView(true));   // nothing playing
        player.load(media("vrmeta_hemi_sbs.mp4"));
        QTRY_VERIFY_WITH_TIMEOUT(player.isVrViewOn(), kTimeoutMs);
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(388, 218), kTimeoutMs);
        QCOMPARE(changed.count(), 1);
        QVERIFY(!player.setPictureTrim(QRect(0, 10, 388, 200)));   // the view's video-crop stays
        QVERIFY(player.setVrView(false));
        QVERIFY(!player.isVrViewOn());
        QCOMPARE(changed.count(), 2);
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(1024, 512), kTimeoutMs);
        QTRY_COMPARE_WITH_TIMEOUT(shownPicture(player.handle()).width, 1024, kTimeoutMs);
        QCOMPARE(videoFilters(player), QString());
        QCOMPARE(player.getMpvProperty(QStringLiteral("video-crop")).toString(), QString());
        QVERIFY(!player.isVideoCropSetForFile());
        QVERIFY(player.setVrView(true));
        QVERIFY(player.isVrViewOn());
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(388, 218), kTimeoutMs);
        QVERIFY((player.vrLayout() == vrview::Layout{vrview::Projection::HalfEquirect, vrview::Stereo::SideBySide, 0}));
        QTRY_COMPARE_WITH_TIMEOUT(shownPicture(player.handle()).width, 388, kTimeoutMs);
        const VrSceneMatch match = matchVrScene(shownPicture(player.handle()));
        QVERIFY2(match.difference < 8 && match.red > 0.8, qPrintable(QString::number(match.difference)));
        QCOMPARE(changed.count(), 3);
        player.load(media("clip_160x90.mp4"));
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(160, 90), kTimeoutMs);
        QVERIFY(!player.isVrViewOn());
        QCOMPARE(changed.count(), 4);
        QCOMPARE(videoFilters(player), QString());
        player.load(media("notvr_match_180.mp4"));   // "180" on a 16:9 picture
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(640, 360), kTimeoutMs);
        QTest::qWait(200);   // its filters, had it any, would be read by now
        QVERIFY(!player.isVrViewOn());
        QCOMPARE(changed.count(), 4);
    }

    // Where the graphics chip draws the view and then refuses to (mpv's
    // renderer says so in its log), mpv shows the frame as it is stored. The
    // filter takes over, looking the same way, whether the file is playing,
    // just opening or shown as stored then, and for the next file. Headless,
    // so nothing here draws the shader: the frame shows as it does there.
    void aRefusedFlatVrViewGoesToTheFilter_data()
    {
        QTest::addColumn<QString>("when");
        QTest::newRow("as it shows") << "shown";
        QTest::newRow("as it opens") << "opening";
        QTest::newRow("as it opens, its view read late") << "opening late";
        QTest::newRow("as it shows, and put right at once") << "put right";
        QTest::newRow("while V has it off") << "off";
    }
    void aRefusedFlatVrViewGoesToTheFilter()
    {
        QFETCH(QString, when);
        vrshader::setForTest(true);
        const auto back = qScopeGuard([] {
            vrshader::setForTest(false);
            vrshader::setRefused(false);
        });
        const auto shaders = [](MpvPlayer &player) {
            return player.getMpvProperty(QStringLiteral("glsl-shaders")).toStringList().size();
        };
        const auto shows = [](MpvPlayer &player, const vrview::Look &look) {
            return QTest::qWaitFor([&] {
                const VrSceneMatch match = matchVrScene(shownPicture(player.handle()), look);
                return match.difference < 8 && match.red > 0.8 && match.blue == 0;
            }, kTimeoutMs);
        };
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy changed(&player, &MpvPlayer::vrViewChanged);
        const auto refuse = [&] {
            mpvtesthooks::readRendererLine(player, "libmpv_render/libplacebo", "Failed executing hook, disabling\n");
        };
        // Taken for another kind, then for what it is.
        const auto putRight = [](MpvPlayer &player) {
            const vrview::Layout is = player.vrLayout();
            return player.setVrView(true, {vrview::Projection::Equirect, vrview::Stereo::Mono, 0})
                   && player.setVrView(true, is);
        };
        const bool opening = when.startsWith(QLatin1String("opening"));
        if (opening)
            connect(&player, &MpvPlayer::fileLoaded, &player, refuse, Qt::SingleShotConnection);
        player.pause();
        // As the app asks for a hardware decoder; the filter needs its frames
        // copied into memory, whether or not this computer has one.
        player.setMpvProperty(QStringLiteral("hwdec"), QStringLiteral("auto-safe"));
        // Late: that the file opened in the view is known after its size.
        const bool late = when == QLatin1String("opening late");
        player.holdReadAnswersForTests(late);
        player.load(media("vrmeta_hemi_sbs.mp4"));
        if (late) {
            QTRY_VERIFY_WITH_TIMEOUT(player.isVideoSizeSettled(), kTimeoutMs);
            QVERIFY(!player.isVrViewOn());
            player.holdReadAnswersForTests(false);
        }
        vrview::Look look;
        if (!opening) {
            QTRY_VERIFY_WITH_TIMEOUT(player.isVrViewOn() && player.isVideoSizeSettled(), kTimeoutMs);
            QCOMPARE(videoFilters(player), QString());
            QCOMPARE(shaders(player), 1);
            if (when != QLatin1String("put right")) {
                QVERIFY(player.turnVrView(-20, 0));
                look = {-20, 0};
            }
            QCOMPARE(shownPicture(player.handle()).width, 1024);   // as stored
            if (when == QLatin1String("off")) {
                QVERIFY(player.setVrView(false));
                look = {};
            }
            refuse();
            if (when == QLatin1String("off")) {
                QVERIFY(!player.isVrViewOn());
                QVERIFY(player.setVrView(true));
            }
            // Its pictures say meanwhile how it is stored (VrFinder), before
            // the filter's first view.
            if (when == QLatin1String("put right"))
                QVERIFY(putRight(player));
        }
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(388, 218), kTimeoutMs);
        QVERIFY(player.isVrViewOn());
        QVERIFY(player.vrLook() == look);
        QVERIFY(shows(player, look));
        QCOMPARE(videoFilters(player), QStringLiteral("lavfi"));
        QCOMPARE(player.getMpvProperty(QStringLiteral("hwdec")).toStringList(), QStringList{QStringLiteral("auto-copy-safe")});
        QTRY_COMPARE_WITH_TIMEOUT(shaders(player), 0, kTimeoutMs);
        QTRY_VERIFY_WITH_TIMEOUT(player.getMpvProperty(QStringLiteral("video-aspect-override")).toDouble() <= 0, kTimeoutMs);
        QCOMPARE(changed.count(), when == QLatin1String("off") ? 3 : 1);
        // Turned, off and on, and the next file: all with the filter.
        QVERIFY(player.turnVrView(10, 0));
        QVERIFY(shows(player, {look.yaw + 10, 0}));
        QVERIFY(player.setVrView(false));
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(1024, 512), kTimeoutMs);
        QVERIFY(player.setVrView(true));
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(388, 218), kTimeoutMs);
        // Put right, the view is of the file's frames again.
        QVERIFY(putRight(player));
        QVERIFY(shows(player, {}));
        QCOMPARE(player.videoSize(), QSize(388, 218));
        QCOMPARE(shaders(player), 0);
        player.load(media("vrmeta_sphere_tb.mkv"));
        QTRY_VERIFY_WITH_TIMEOUT(player.isVideoSizeSettled() && player.isVrViewOn(), kTimeoutMs);
        QCOMPARE(shaders(player), 0);
        QVERIFY(shows(player, {}));
    }

    // J, L, I and K turn the view, paused too: mpv shows the scene turned
    // that way, at the same size, as far as the picture goes, and the view
    // comes back straight ahead with V off and on, and with the next file.
    // A quick run of turns ends where the last one asked.
    void flatVrViewTurns()
    {
        QTemporaryDir dir;
        const QString sphere = named360(dir, QStringLiteral("mp4"));
        QVERIFY(!sphere.isEmpty());
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.pause();
        QVERIFY(!player.turnVrView(30, 0));   // nothing playing
        player.load(media("vrmeta_hemi_sbs.mp4"));
        QTRY_VERIFY_WITH_TIMEOUT(player.isVrViewOn(), kTimeoutMs);
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(388, 218), kTimeoutMs);
        QVERIFY(player.vrLook() == vrview::Look{});
        QSignalSpy sized(&player, &MpvPlayer::videoSizeChanged);
        const auto shows = [&](const vrview::Look &look) {
            VrSceneMatch match;
            QTest::qWaitFor([&] {
                match = matchVrScene(shownPicture(player.handle()), look);
                return match.difference < 8 && match.red > 0.8;
            }, kTimeoutMs);
            qInfo("looking %s: off by %.1f, the disc %.2f red", qPrintable(vrview::describe(look)), match.difference,
                  match.red);
            return match.difference < 8 && match.red > 0.8;
        };
        QVERIFY(shows({}));
        // Not the same picture turned the other way: the check tells them
        // apart.
        QVERIFY(matchVrScene(shownPicture(player.handle()), vrview::Look{30, 0}).difference > 30);
        QVERIFY(player.turnVrView(30, 0));
        QVERIFY((player.vrLook() == vrview::Look{30, 0}));
        QVERIFY(shows({30, 0}));
        QVERIFY(matchVrScene(shownPicture(player.handle()), vrview::Look{-30, 0}).difference > 30);
        // A VR180's view goes as far as its edge: 40 degrees right, where
        // its right side is on the edge, and it can't tilt: its corners
        // would go past.
        QVERIFY(player.turnVrView(30, 0));
        QVERIFY((player.vrLook() == vrview::Look{40, 0}));
        QVERIFY(!player.turnVrView(30, 0));
        QVERIFY(!player.turnVrView(0, 30));
        QVERIFY(!player.turnVrView(0, -30));
        QVERIFY((player.vrLook() == vrview::Look{40, 0}));
        QVERIFY(shows({40, 0}));
        // Three turns at once: the last one's view.
        QVERIFY(player.turnVrView(-30, 0));
        QVERIFY(player.turnVrView(-30, 0));
        QVERIFY(player.turnVrView(0, 30));
        QVERIFY((player.vrLook() == vrview::Look{-20, 30}));
        QVERIFY(shows({-20, 30}));
        // Up as far as its corners stay in the picture.
        QVERIFY(player.turnVrView(0, 30));
        QVERIFY((player.vrLook() == vrview::Look{-20, 35.045}));
        QVERIFY(shows({-20, 35.045}));
        QCOMPARE(player.videoSize(), QSize(388, 218));
        QCOMPARE(sized.count(), 0);
        // Off and on again: straight ahead.
        QVERIFY(player.setVrView(false));
        QVERIFY(!player.turnVrView(30, 0));
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(1024, 512), kTimeoutMs);
        QVERIFY(player.setVrView(true));
        QVERIFY(player.vrLook() == vrview::Look{});
        QTRY_COMPARE_WITH_TIMEOUT(shownPicture(player.handle()).width, 388, kTimeoutMs);
        QVERIFY(shows({}));
        // The next file: straight ahead, as it opens.
        QVERIFY(player.turnVrView(-30, 0));
        player.load(sphere);
        QTRY_VERIFY_WITH_TIMEOUT(player.currentFile() == sphere && player.isVrViewOn(), kTimeoutMs);
        QVERIFY(player.vrLook() == vrview::Look{});
        // A whole sphere's view goes round: 180 right is behind.
        for (int i = 0; i < 6; ++i)
            QVERIFY(player.turnVrView(30, 0));
        QVERIFY((player.vrLook() == vrview::Look{180, 0}));
        QVERIFY(player.turnVrView(30, 0));
        QVERIFY((player.vrLook() == vrview::Look{-150, 0}));
        QVERIFY(player.turnVrView(150, 0));
        QVERIFY(shows({}));
    }

    // The flat view turned twice as a file that plays comes to its end:
    // the file still ends (MpvPlayer::writeVrFilters()). Each turn is a new
    // v360 in mpv's filters (the filter path: Linux, cube maps, software
    // OpenGL), which takes the decoder's next output at once. Two frames
    // before the end, the decoder has sent all the frames, so that is the
    // file's end; the second turn freed it with the filter, and the file
    // stood still for good, "playing". So did V on and off now and then on
    // GitHub's Linux check (tst_window_size's flatVrViewFitsAndVTurnsItOff,
    // whose 2 s clip loops); this stood still every time.
    void aTurnedViewStillEnds()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        int writes = 0;
        QObject::connect(&player, &MpvPlayer::logMessage, &player, [&](const QString &, const QString &text) {
            if (text.contains(QLatin1String("the flat view looks")))
                ++writes;
        });
        // Each frame (0.2 s at 5 fps) shows 0.44 s: long enough for the
        // turns, and under the 0.5 s from which mpv itself makes the frame
        // again after a change of its filters (mp_force_video_refresh()).
        player.setMpvProperty(QStringLiteral("speed"), 0.45);
        player.pause();
        player.load(media("vrmeta_hemi_sbs.mp4"));
        QTRY_VERIFY_WITH_TIMEOUT(player.isVrViewOn() && player.duration() > 1.9, kTimeoutMs);
        // The last frame but two (of ten). Playing, mpv takes the last one
        // at once, and asks for nothing more until the next one shows: the
        // turns come in that while.
        player.seekTo(1.4, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY(qAbs(player.getMpvProperty(QStringLiteral("time-pos")).toDouble() - 1.4) < 0.01);
        player.play();
        QTest::qWait(150);
        QVERIFY(player.turnVrView(10, 0));
        QTRY_COMPARE_WITH_TIMEOUT(writes, 1, kTimeoutMs);
        QVERIFY(player.turnVrView(-10, 0));
        QTRY_COMPARE_WITH_TIMEOUT(writes, 2, kTimeoutMs);
        QVERIFY2(QTest::qWaitFor([&] { return !ended.isEmpty(); }, 3000),
                 qPrintable(QStringLiteral("playing, it stands at %1 s").arg(player.position())));
        QCOMPARE(ended.first().first().value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
    }

    // The same check goes by whether mpv itself was paused as it took the
    // write, not by the window's pause, which mpv reports later than it
    // answers reads: just after a press of play the window can still
    // believe it paused while mpv plays, and the file's end would go
    // unguarded (mpv makes no new picture itself then). Here the check's
    // answer is held back while a pause is reported instead, which leaves
    // the window believing the same at the answer while mpv played as it
    // took the write: the player shows the frame again (a restart).
    void aTurnJustAfterPlayIsStillChecked()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        int writes = 0;
        QObject::connect(&player, &MpvPlayer::logMessage, &player, [&](const QString &, const QString &text) {
            if (text.contains(QLatin1String("the flat view looks")))
                ++writes;
        });
        player.pause();
        player.load(media("vrmeta_hemi_sbs.mp4"));
        QTRY_VERIFY_WITH_TIMEOUT(player.isVrViewOn() && player.duration() > 1.9, kTimeoutMs);
        player.seekTo(1.4, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        player.setMpvProperty(QStringLiteral("speed"), 0.1);   // the end 6 s away
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(!player.isPaused(), kTimeoutMs);
        const auto undo = qScopeGuard([&] { player.holdReadAnswersForTests(false); });
        player.holdReadAnswersForTests(true);
        QVERIFY(player.turnVrView(10, 0));
        QTRY_COMPARE_WITH_TIMEOUT(player.heldReadAnswersForTests(), 1, kTimeoutMs);
        player.passReadAnswersForTests();   // the filters: written, and the check asked
        QCOMPARE(writes, 1);
        QTRY_VERIFY_WITH_TIMEOUT(player.heldReadAnswersForTests() >= 1, kTimeoutMs);
        player.pause();
        QTRY_VERIFY_WITH_TIMEOUT(player.isPaused(), kTimeoutMs);
        QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
        player.holdReadAnswersForTests(false);
        QTRY_VERIFY2_WITH_TIMEOUT(!restarted.isEmpty(), "the frame was not shown again", 3000);
    }

    // A file that isn't VR as it opens, shown flat by V as its shape
    // suggests (vrview::forFlatView()), and as it was again: a crop its
    // container names comes back as it was (a Matroska crop, which mpv
    // also marks on the frames, cut once). The Fit button's trim comes off.
    void flatVrViewOfAFileThatIsNotMarked_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<QSize>("stored");
        QTest::newRow("16:9, named 180") << "notvr_match_180.mp4" << QSize(640, 360);
        QTest::newRow("MP4 clean aperture") << "crop_mp4_clap.mp4" << QSize(640, 360);
        QTest::newRow("Matroska PixelCrop") << "crop_mkv_pixelcrop.mkv" << QSize(640, 360);
    }

    void flatVrViewOfAFileThatIsNotMarked()
    {
        QFETCH(QString, file);
        QFETCH(QSize, stored);
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.pause();
        const QString path = media(qPrintable(file));
        player.load(path);
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), stored, kTimeoutMs);
        QTest::qWait(200);   // its filters, had it any, would be read by now
        QVERIFY(!player.isVrViewOn());
        const bool cropped = player.isVideoCropSetForFile();
        if (!cropped) {
            QVERIFY(player.setPictureTrim(QRect(0, 20, 640, 320)));
            QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(640, 320), kTimeoutMs);
        }
        const QSize flat = vrview::flatSize(vrview::forFlatView(path, stored), stored);
        QVERIFY(flat.isValid());
        QVERIFY(player.setVrView(true));
        QVERIFY(!player.isPictureTrimmed());
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), flat, kTimeoutMs);
        QVERIFY(player.isVideoCropSetForFile());
        QVERIFY(player.setVrView(false));
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), stored, kTimeoutMs);
        QCOMPARE(player.videoCrop(), QRect(QPoint(0, 0), stored));
        QCOMPARE(player.isVideoCropSetForFile(), cropped);
    }

    // From load() until the new file's first picture shows, videoSize() is
    // still the last file's; isVideoSizeSettled() says when it is the new
    // one's (Fit waits for that). Also for a file of the same size, for
    // which mpv reports no change, and for an audio file, which has none.
    void videoSizeSettlesForEachFile()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy settled(&player, &MpvPlayer::videoSizeSettled);
        player.pause();
        const struct { const char *file; QSize size; } files[] = {
            {"color_1280x720_rotated270.mp4", {720, 1280}},
            {"color_720x1280.mp4", {720, 1280}},   // the same shape, not turned
            {"color_1440x1080_anamorphic.mp4", {1920, 1080}},
            {"tone.opus", {}},
        };
        for (const auto &f : files) {
            const int before = settled.count();
            player.load(media(f.file));
            QVERIFY(!player.isVideoSizeSettled());
            QTRY_VERIFY_WITH_TIMEOUT(player.isVideoSizeSettled(), kTimeoutMs);
            QCOMPARE(settled.count(), before + 1);
            QCOMPARE(player.currentFile(), media(f.file));
            QCOMPARE(player.videoSize(), f.size);
        }
    }

    // A read of the picture's size that finds none, where the last file had
    // one, is read again (mpv's video output can be between two setups),
    // so the new file's size is the one it settles on: here mpv shows no
    // picture at the new file's first read, then shows it. mpv's own
    // reports of the size are turned off, so only the reads count.
    void emptySizeReadIsReadAgain()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.pause();
        player.load(media("color_720x1280.mp4"));
        QTRY_VERIFY_WITH_TIMEOUT(player.isVideoSizeSettled(), kTimeoutMs);
        QCOMPARE(player.videoSize(), QSize(720, 1280));
        QVERIFY(mpv_unobserve_property(player.handle(), MpvPlayer::kVideoSizeReportId) > 0);
        player.setMpvProperty(QStringLiteral("vid"), QStringLiteral("no"));
        QTRY_VERIFY_WITH_TIMEOUT(pictureOff(player), kTimeoutMs);
        QList<QSize> settledAt;
        connect(&player, &MpvPlayer::videoSizeSettled, this, [&] { settledAt.append(player.videoSize()); });
        QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
        player.load(media("clip_160x90.mp4"));   // its picture off: the first read finds none
        QTRY_VERIFY_WITH_TIMEOUT(!restarted.isEmpty() && player.currentFile() == media("clip_160x90.mp4"), kTimeoutMs);
        player.setMpvProperty(QStringLiteral("vid"), QStringLiteral("auto"));
        QTRY_VERIFY_WITH_TIMEOUT(player.isVideoSizeSettled(), kTimeoutMs);
        QCOMPARE(settledAt, QList<QSize>{QSize(160, 90)});
        QCOMPARE(player.videoSize(), QSize(160, 90));
    }

    // Those reads stop: a file that shows no picture (its picture off, and
    // mpv's own reports turned off) settles with no size after about a
    // second, and doesn't wait for one forever.
    void emptySizeReadsEnd()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.pause();
        player.load(media("color_720x1280.mp4"));
        QTRY_VERIFY_WITH_TIMEOUT(player.isVideoSizeSettled(), kTimeoutMs);
        QVERIFY(mpv_unobserve_property(player.handle(), MpvPlayer::kVideoSizeReportId) > 0);
        player.setMpvProperty(QStringLiteral("vid"), QStringLiteral("no"));
        QTRY_VERIFY_WITH_TIMEOUT(pictureOff(player), kTimeoutMs);
        QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
        player.load(media("clip_160x90.mp4"));
        QTRY_VERIFY_WITH_TIMEOUT(!restarted.isEmpty() && player.currentFile() == media("clip_160x90.mp4"), kTimeoutMs);
        QElapsedTimer clock;
        clock.start();
        QTRY_VERIFY_WITH_TIMEOUT(player.isVideoSizeSettled(), 5000);
        qInfo("settled with no picture after %lld ms", clock.elapsed());
        QVERIFY(!player.videoSize().isValid());
    }

    // A reply to a read of the picture's size made for the last file, that
    // comes once the next file has started, is not the new file's size.
    // The test makes such a reply: it reads, as the player would for the
    // last file, a size neither file has (from mpv's user-data), once mpv
    // has started the next file and before the player has read that.
    void lateSizeReplyForTheLastFileIsDropped()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.pause();
        player.load(media("color_720x1280.mp4"));
        QTRY_VERIFY_WITH_TIMEOUT(player.isVideoSizeSettled(), kTimeoutMs);
        const quint64 lastFile = player.fileGeneration();
        // Only reads settle the size here, so the stand-in comes first:
        // mpv's own report of the new size could otherwise come before it.
        QVERIFY(mpv_unobserve_property(player.handle(), MpvPlayer::kVideoSizeReportId) > 0);
        VP_NEEDS_USER_DATA(player);
        QVERIFY2(setUserSize(player, "user-data/vp-test/size", QSize(1000, 500)), "setting mpv's user-data failed");
        QList<QSize> settledAt;
        connect(&player, &MpvPlayer::videoSizeSettled, this, [&] { settledAt.append(player.videoSize()); });
        const QString next = media("clip_160x90.mp4");
        player.load(next);
        QVERIFY(holdmpv::untilPlaying(player, next));   // its start waits unread
        QVERIFY(mpv_get_property_async(player.handle(), MpvPlayer::kVideoSizeReadTag | lastFile,
                                       "user-data/vp-test/size", MPV_FORMAT_NODE) >= 0);
        QTRY_VERIFY_WITH_TIMEOUT(player.isVideoSizeSettled(), kTimeoutMs);
        QVERIFY(player.fileGeneration() != lastFile);
        QCOMPARE(settledAt, QList<QSize>{QSize(160, 90)});
        QTest::qWait(100);
        QCOMPARE(player.videoSize(), QSize(160, 90));
    }

    // A report of the picture's size that comes while the next file asked
    // for hasn't started (the last file's, late) doesn't settle the size:
    // only the new file's does. The test holds mpv before it starts the
    // next file, and stands in for mpv's report with its own (mpv's
    // user-data, observed under the id of the player's size reports).
    void lateSizeReportBeforeTheNextFileIsNotSettled()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.pause();
        player.load(media("color_720x1280.mp4"));
        QTRY_VERIFY_WITH_TIMEOUT(player.isVideoSizeSettled(), kTimeoutMs);
        QVERIFY(mpv_unobserve_property(player.handle(), MpvPlayer::kVideoSizeReportId) > 0);
        VP_NEEDS_USER_DATA(player);
        QVERIFY2(setUserSize(player, "user-data/vp-test/size", QSize(720, 1280)), "setting mpv's user-data failed");
        QVERIFY(mpv_observe_property(player.handle(), MpvPlayer::kVideoSizeReportId, "user-data/vp-test/size",
                                     MPV_FORMAT_NODE) >= 0);
        QTest::qWait(100);
        QCOMPARE(player.videoSize(), QSize(720, 1280));
        QList<QSize> settledAt;
        connect(&player, &MpvPlayer::videoSizeSettled, this, [&] { settledAt.append(player.videoSize()); });
        {
            holdmpv::BeforeNextFile hold(player);
            player.load(media("clip_160x90.mp4"));
            QVERIFY(hold.reached());
            QVERIFY(setUserSize(player, "user-data/vp-test/size", QSize(1000, 500)));   // the late report
            QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(1000, 500), kTimeoutMs);
            QTest::qWait(100);
            QVERIFY2(!player.isVideoSizeSettled(), "a size reported before the next file started was taken for its own");
        }
        QTRY_VERIFY_WITH_TIMEOUT(player.isVideoSizeSettled(), kTimeoutMs);
        QCOMPARE(settledAt, QList<QSize>{QSize(160, 90)});
    }

    // The same while a file has started that isn't the newest asked for:
    // Next pressed twice, the first of the two files starts after the
    // second was asked for. Its size, reported then, is not the newest
    // file's. The test holds mpv once it has reported that the older file
    // starts, and asks for the newer one before the player reads that.
    void sizeReportForAnOlderFileIsNotSettled()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.pause();
        player.load(media("color_720x1280.mp4"));
        QTRY_VERIFY_WITH_TIMEOUT(player.isVideoSizeSettled(), kTimeoutMs);
        QVERIFY(mpv_unobserve_property(player.handle(), MpvPlayer::kVideoSizeReportId) > 0);
        VP_NEEDS_USER_DATA(player);
        QVERIFY2(setUserSize(player, "user-data/vp-test/size", QSize(720, 1280)), "setting mpv's user-data failed");
        QVERIFY(mpv_observe_property(player.handle(), MpvPlayer::kVideoSizeReportId, "user-data/vp-test/size",
                                     MPV_FORMAT_NODE) >= 0);
        QTest::qWait(100);
        QList<QSize> settledAt;
        connect(&player, &MpvPlayer::videoSizeSettled, this, [&] { settledAt.append(player.videoSize()); });
        {
            holdmpv::BeforeNextFile hold(player, "on_load");
            const quint64 before = player.fileGeneration();
            player.load(media("color_1440x1080_anamorphic.mp4"));
            QVERIFY(hold.reached());   // mpv said it starts; the player hasn't read that
            player.load(media("clip_160x90.mp4"));
            QTRY_VERIFY_WITH_TIMEOUT(player.fileGeneration() > before, kTimeoutMs);
            QVERIFY(player.isStarting());
            QVERIFY(setUserSize(player, "user-data/vp-test/size", QSize(1000, 500)));   // the older file's size
            QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(1000, 500), kTimeoutMs);
            QTest::qWait(100);
            QVERIFY2(!player.isVideoSizeSettled(), "a size reported for an older file was taken for the newest one's");
        }
        QTRY_VERIFY_WITH_TIMEOUT(player.isVideoSizeSettled(), kTimeoutMs);
        QCOMPARE(settledAt, QList<QSize>{QSize(160, 90)});
    }

    // A reply to a read of the picture's size that comes after Next was
    // pressed, before the next file has started, is not the next file's
    // size, though it still carries the file generation of now: the player
    // reads the size at each playback-restart (a seek's too), and Next can
    // come between that read and its reply. The test holds mpv before it
    // starts the next file, and makes such a reply: a read of a size
    // neither file has (mpv's user-data) under the generation of now.
    void sizeReplyAfterNextIsNotTheNextFilesSize()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.pause();
        player.load(media("color_720x1280.mp4"));
        QTRY_VERIFY_WITH_TIMEOUT(player.isVideoSizeSettled(), kTimeoutMs);
        // Only the read stands in here: mpv's own reports of the size are off.
        QVERIFY(mpv_unobserve_property(player.handle(), MpvPlayer::kVideoSizeReportId) > 0);
        VP_NEEDS_USER_DATA(player);
        QVERIFY2(setUserSize(player, "user-data/vp-test/size", QSize(1000, 500)), "setting mpv's user-data failed");
        QList<QSize> settledAt;
        connect(&player, &MpvPlayer::videoSizeSettled, this, [&] { settledAt.append(player.videoSize()); });
        {
            holdmpv::BeforeNextFile hold(player);
            player.load(media("clip_160x90.mp4"));
            QVERIFY(hold.reached());
            QVERIFY(player.isStarting());
            const quint64 now = player.fileGeneration();
            QVERIFY(mpv_get_property_async(player.handle(), MpvPlayer::kVideoSizeReadTag | now,
                                           "user-data/vp-test/size", MPV_FORMAT_NODE) >= 0);
            QTest::qWait(200);   // the reply comes and is read
            QCOMPARE(player.fileGeneration(), now);   // the next file still waits
            QVERIFY2(!player.isVideoSizeSettled() && settledAt.isEmpty(),
                     "a size read before the next file started was taken for its own");
            QCOMPARE(player.videoSize(), QSize(720, 1280));
        }
        QTRY_VERIFY_WITH_TIMEOUT(player.isVideoSizeSettled(), kTimeoutMs);
        QCOMPARE(settledAt, QList<QSize>{QSize(160, 90)});
        QCOMPARE(player.videoSize(), QSize(160, 90));
    }

    void audioOnlyHasNoVideoSize()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.pause();
        player.load(media("tone.opus"));
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(qAbs(player.duration() - 2.0) < 0.1, kTimeoutMs);
        QVERIFY(!player.videoSize().isValid());
    }

    // Newer iPhones' spatial sound (src/player/SoundChoice.h): Apple's APAC
    // track first and marked default, which no FFmpeg decodes, then the same
    // sound in stereo AAC (tests/data/make_spatial_sound.py). The stereo
    // track plays, beside a picture and alone (a Voice Memos recording,
    // which otherwise did not play at all), and nothing says the sound
    // can't be decoded. mpv by itself chose the APAC track: 0.41 and older
    // then had no sound (0.42 tries the next track once a decoder fails).
    void soundTrackWithNoDecoderGivesWayToOneWithOne_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<bool>("picture");
        QTest::newRow("video") << QStringLiteral("sound_spatial_first.mov") << true;
        QTest::newRow("sound alone") << QStringLiteral("sound_spatial_first.m4a") << false;
    }

    void soundTrackWithNoDecoderGivesWayToOneWithOne()
    {
        QFETCH(QString, name);
        QFETCH(bool, picture);
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy failed(&player, &MpvPlayer::loadFailed);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QSignalSpy undecodable(&player, &MpvPlayer::soundUndecodable);
        const QString path = media(name.toUtf8().constData());
        player.load(path);
        QVERIFY2(loaded.wait(kTimeoutMs), qPrintable(QStringLiteral("%1 didn't load: %2").arg(name,
                 failed.isEmpty() ? QString() : failed.first().at(1).toString())));
        const QVariantMap sound = player.getMpvProperty(QStringLiteral("current-tracks/audio")).toMap();
        QCOMPARE(sound.value(QStringLiteral("codec")).toString(), QStringLiteral("aac"));
        QCOMPARE(sound.value(QStringLiteral("audio-channels")).toInt(), 2);
        QTRY_VERIFY_WITH_TIMEOUT(player.getMpvProperty(QStringLiteral("audio-params")).toMap().value(
                                     QStringLiteral("channel-count")).toInt() == 2, kTimeoutMs);
        if (picture)
            QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(160, 90), kTimeoutMs);
        QTRY_VERIFY_WITH_TIMEOUT(!ended.isEmpty(), kTimeoutMs);
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        QVERIFY(failed.isEmpty());
        QVERIFY(undecodable.isEmpty());
    }

    // The track chosen in place of the APAC one is this file's choice only
    // (file-local-options/aid): the next file, with a single sound track,
    // has its sound, and a file with two decodable tracks after it plays
    // its default first track, as mpv chooses, not the track number chosen
    // for the APAC file.
    void soundTrackChosenInsteadLastsForItsFileOnly()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy failed(&player, &MpvPlayer::loadFailed);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        const auto sound = [&player] {
            return player.getMpvProperty(QStringLiteral("current-tracks/audio")).toMap();
        };
        const auto channels = [&player] {
            return player.getMpvProperty(QStringLiteral("audio-params")).toMap().value(
                QStringLiteral("channel-count")).toInt();
        };
        const auto play = [&](const char *name) {
            loaded.clear();
            ended.clear();
            player.load(media(name));
            return loaded.wait(kTimeoutMs);
        };

        QVERIFY(play("sound_spatial_first.mov"));
        QCOMPARE(sound().value(QStringLiteral("id")).toInt(), 2);
        QTRY_VERIFY_WITH_TIMEOUT(!ended.isEmpty(), kTimeoutMs);

        // One mono AAC track, id 1.
        QVERIFY(play("clip_160x90.mp4"));
        QCOMPARE(sound().value(QStringLiteral("id")).toInt(), 1);
        QCOMPARE(sound().value(QStringLiteral("codec")).toString(), QStringLiteral("aac"));
        QTRY_COMPARE_WITH_TIMEOUT(channels(), 1, kTimeoutMs);
        QTRY_VERIFY_WITH_TIMEOUT(!ended.isEmpty(), kTimeoutMs);
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);

        // Track 1 (4 channels, default) and track 2 (stereo), both AAC.
        QVERIFY(play("sound_two_tracks.mov"));
        QCOMPARE(sound().value(QStringLiteral("id")).toInt(), 1);
        QTRY_COMPARE_WITH_TIMEOUT(channels(), 4, kTimeoutMs);
        QVERIFY(failed.isEmpty());
    }

    // Sound that turns with the view, as 360 films from YouTube have it
    // (AmbisonicSound.h): mpv took none of it, so such a film played in
    // silence and a sound file not at all. It is heard as stereo: the
    // tone from the left (440 Hz) at the left alone, the one from the right
    // (880 Hz) at the right alone, the one from the front (1320 Hz) in both,
    // at half. And after a skip.
    void soundThatTurnsWithTheViewIsHeardInStereo_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<double>("from");
        QTest::addColumn<double>("seconds");
        QTest::addColumn<bool>("swapped");
        QTest::newRow("film") << QStringLiteral("film_ambisonic.webm") << 0.0 << 2.0 << false;
        QTest::newRow("film, after a skip") << QStringLiteral("film_ambisonic.webm") << 1.0 << 1.0 << false;
        QTest::newRow("film, with a filter set already") << QStringLiteral("film_ambisonic.webm") << 0.0 << 2.0 << true;
        QTest::newRow("Opus with a matrix") << QStringLiteral("sound_ambisonic_3.opus") << 0.0 << 1.0 << false;
        QTest::newRow("PCM") << QStringLiteral("sound_ambisonic_pcm.mov") << 0.0 << 0.5 << false;
    }

    void soundThatTurnsWithTheViewIsHeardInStereo()
    {
        QFETCH(QString, name);
        QFETCH(double, from);
        QFETCH(double, seconds);
        QFETCH(bool, swapped);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString out = dir.filePath(QStringLiteral("heard.raw"));
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        for (const auto &[option, value] : {std::pair{"ao", "pcm"}, {"ao-pcm-file", nullptr},
                                            {"ao-pcm-waveheader", "no"}, {"audio-format", "s16"},
                                            {"audio-samplerate", "8000"}}) {
            const QByteArray v = value ? QByteArray(value) : out.toUtf8();
            QVERIFY2(mpv_set_option_string(player.handle(), option, v.constData()) >= 0, option);
        }
        // A filter of the viewer's own (--mpv-option=af=…) comes after the mix.
        // This one swaps the sides, at half the level.
        if (swapped)
            QVERIFY(mpv_set_option_string(player.handle(), "af", "@own:lavfi=[pan=stereo|c0=.5*c1|c1=.5*c0]") >= 0);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QSignalSpy undecodable(&player, &MpvPlayer::soundUndecodable);
        const QString path = media(name.toUtf8().constData());
        // Paused only for a skip. mpv ends a paused song at once when all of it
        // fits its sound buffer, as it does with this output (65536 samples):
        // on a busy computer play() then came too late, and nothing was heard.
        if (from > 0)
            player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QCOMPARE(loaded.first().first().toString(), path);
        if (from > 0) {
            QTRY_VERIFY_WITH_TIMEOUT(player.canSeek() && player.duration() > from, kTimeoutMs);
            player.seek(from);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        }
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(!ended.isEmpty(), kTimeoutMs);
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        QVERIFY(undecodable.isEmpty());

        // mpv's sound output may still be writing the last of it.
        QByteArray bytes;
        const auto heard = [&] {
            QFile file(out);
            bytes = file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
            return double(bytes.size()) / 4 / 8000;
        };
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(heard() - seconds) < 0.1,
                                  qPrintable(QStringLiteral("heard %1 s").arg(heard())), 3000);
        // How loud `hz` is on a side (0 left, 1 right), over 0.2 s from the
        // middle on.
        const auto level = [&](int side, double hz) {
            const auto *pcm = reinterpret_cast<const qint16 *>(bytes.constData());
            const qsizetype first = bytes.size() / 8, count = 1600;
            double c = 0, s = 0;
            for (qsizetype i = 0; i < count && (first + i) * 2 + side < bytes.size() / 2; ++i) {
                const double v = pcm[(first + i) * 2 + side] / 32768.0;
                c += v * std::cos(2 * M_PI * hz * double(i) / 8000);
                s += v * std::sin(2 * M_PI * hz * double(i) / 8000);
            }
            return 2 * std::hypot(c, s) / double(count);
        };
        for (const auto &[side, hz, loud] : {std::tuple{0, 440, 0.2}, {1, 440, 0.0}, {0, 880, 0.0}, {1, 880, 0.2},
                                             {0, 1320, 0.1}, {1, 1320, 0.1}}) {
            const int at = swapped ? 1 - side : side;
            const double want = swapped ? loud / 2 : loud;
            QVERIFY2(std::abs(level(at, hz) - want) < 0.02,
                     qPrintable(QStringLiteral("%1 Hz at the %2: %3, not %4")
                                    .arg(hz).arg(at ? QStringLiteral("right") : QStringLiteral("left"))
                                    .arg(level(at, hz)).arg(want)));
        }

        // The mix was for that file only.
        loaded.clear();
        player.load(media("clip_160x90.mp4"));
        QVERIFY(loaded.wait(kTimeoutMs));
        QCOMPARE(player.getMpvProperty(QStringLiteral("af")).toList().size(), swapped ? 1 : 0);
        if (swapped)
            return;
        // A mono file after it plays as it is.
        QTRY_COMPARE_WITH_TIMEOUT(player.getMpvProperty(QStringLiteral("audio-params")).toMap().value(
                                      QStringLiteral("channel-count")).toInt(), 1, kTimeoutMs);
    }

    // The same film where that can't be done, here for a table that names a
    // channel there isn't, so no decoder opens, or a name that isn't looked
    // into: the picture plays to its end, and the player says that the
    // sound can't be decoded.
    void filmWhoseSoundNothingCanUseSaysSo_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<int>("firstChannel");
        QTest::newRow("no decoder opens") << QStringLiteral("film.webm") << 200;
        QTest::newRow("no channels for mpv") << QStringLiteral("film.bin") << 0;
    }

    void filmWhoseSoundNothingCanUseSaysSo()
    {
        QFETCH(QString, name);
        QFETCH(int, firstChannel);
        QFile sample(media("film_ambisonic.webm"));
        QVERIFY(sample.open(QIODevice::ReadOnly));
        QByteArray bytes = sample.readAll();
        const qsizetype head = bytes.indexOf("OpusHead");
        QVERIFY(head > 0);
        bytes[head + 21] = char(firstChannel);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(name);
        QFile film(path);
        QVERIFY(film.open(QIODevice::WriteOnly) && film.write(bytes) == bytes.size());
        film.close();

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        QSignalSpy failed(&player, &MpvPlayer::loadFailed);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QSignalSpy undecodable(&player, &MpvPlayer::soundUndecodable);
        player.load(path);
        QTRY_COMPARE_WITH_TIMEOUT(undecodable.count(), 1, kTimeoutMs);
        QCOMPARE(undecodable.first().first().toString(), path);
        QTRY_VERIFY_WITH_TIMEOUT(!ended.isEmpty(), kTimeoutMs);
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        QVERIFY(failed.isEmpty());
        // Once, however often it starts again.
        QCOMPARE(undecodable.count(), 1);
    }

    // The same picture with the APAC track alone: no sound can be had, so
    // the picture plays to its end with none, and the player says that its
    // sound can't be decoded (the window shows it), not that it played.
    void videoWhoseSoundHasNoDecoderPlaysAndSaysSo()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        QSignalSpy failed(&player, &MpvPlayer::loadFailed);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QSignalSpy undecodable(&player, &MpvPlayer::soundUndecodable);
        const QString path = media("sound_spatial_only.mov");
        player.load(path);
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(160, 90), kTimeoutMs);
        QTRY_COMPARE_WITH_TIMEOUT(undecodable.count(), 1, kTimeoutMs);
        QCOMPARE(undecodable.first().first().toString(), path);
        QTRY_VERIFY_WITH_TIMEOUT(!ended.isEmpty(), kTimeoutMs);
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        QVERIFY(failed.isEmpty());

        // A file whose sound plays says nothing of the kind.
        undecodable.clear();
        ended.clear();
        player.load(media("clip_160x90.mp4"));
        QTRY_VERIFY_WITH_TIMEOUT(!ended.isEmpty(), kTimeoutMs);
        QVERIFY(undecodable.isEmpty());
    }

    // A karaoke disc's track as rippers save it ("MP3+G"): its CD+G
    // pictures (.cdg, no sound) and its song beside them, one name. The
    // pictures play with the song as their sound (LocalStreams.h,
    // Route::song), so the window has the track's picture (300x216) and its
    // sound, and a skip moves both. Pictures with no song play silent.
    void karaokePicturesPlayWithTheirSong()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
        const QString pictures = media("karaoke/Track 01.cdg");
        player.pause();
        player.load(pictures);
        QVERIFY(loaded.wait(kTimeoutMs));
        QCOMPARE(player.currentFile(), pictures);
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(300, 216), kTimeoutMs);
        QTRY_VERIFY_WITH_TIMEOUT(qAbs(player.duration() - 4.0) < 0.1, kTimeoutMs);
        const QVariantMap sound = player.getMpvProperty(QStringLiteral("current-tracks/audio")).toMap();
        QVERIFY2(sound.value(QStringLiteral("external")).toBool(), "the song plays with the pictures");
        QCOMPARE(QFileInfo(sound.value(QStringLiteral("external-filename")).toString()).fileName(),
                 QStringLiteral("Track 01.mp3"));
        QCOMPARE(sound.value(QStringLiteral("codec")).toString(), QStringLiteral("mp3"));

        // A skip moves the song with the pictures.
        QTRY_VERIFY_WITH_TIMEOUT(restarted.count() > 0, kTimeoutMs);
        restarted.clear();
        player.seekTo(2.5, /*exact=*/true);
        QTRY_VERIFY_WITH_TIMEOUT(restarted.count() > 0 && !player.isSeeking(), kTimeoutMs);
        const auto soundAt = [&] { return player.getMpvProperty(QStringLiteral("audio-pts")); };
        QVERIFY2(QTest::qWaitFor([&] { return soundAt().isValid() && qAbs(soundAt().toDouble() - 2.5) < 0.15; }, 2000),
                 qPrintable(QStringLiteral("the song is at '%1' after a skip to 2.5 s").arg(soundAt().toString())));
        QVERIFY(qAbs(player.position() - 2.5) < 0.15);

        // The same pictures with no song beside them: silent, but they play.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString alone = dir.filePath(QStringLiteral("Track 01.cdg"));
        QVERIFY(QFile::copy(pictures, alone));
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.setMpvProperty(QStringLiteral("speed"), 4.0);
        loaded.clear();
        player.load(alone);
        QTRY_VERIFY_WITH_TIMEOUT(!loaded.isEmpty() && loaded.last().first().toString() == alone, kTimeoutMs);
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(300, 216), kTimeoutMs);
        QVERIFY(!player.getMpvProperty(QStringLiteral("current-tracks/audio")).toMap().value(QStringLiteral("external")).toBool());
        player.play();
        const auto endedAlone = [&] {
            for (const QList<QVariant> &end : std::as_const(ended)) {
                if (end.at(1).toString() == alone)
                    return end.at(0).value<MpvPlayer::EndReason>() == MpvPlayer::EndReason::Eof;
            }
            return false;
        };
        QTRY_VERIFY_WITH_TIMEOUT(endedAlone(), kTimeoutMs);
    }

    void videoSizeFollowsNewFile()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.pause();
        player.load(media("clip_160x90.mp4"));
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(160, 90), kTimeoutMs);
        player.load(media("rotated_90.mp4"));
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(90, 160), kTimeoutMs);
        QTRY_COMPARE_WITH_TIMEOUT(player.currentFile(), media("rotated_90.mp4"), kTimeoutMs);
        // Replacing a file ends the old one with Stop, naming the old file.
        QVERIFY(!ended.isEmpty());
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Stop);
        QCOMPARE(ended.first().at(1).toString(), media("clip_160x90.mp4"));
    }

    void pauseAndSeek()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.pause();
        player.load(media("clip_160x90.mp4"));
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.isPaused(), kTimeoutMs);
        qInfo("loaded and paused at %.3f", player.position());

        player.seek(1.0);
        QTRY_VERIFY2_WITH_TIMEOUT(qAbs(player.position() - 1.0) < 0.05,
                                  qPrintable(QString::number(player.position())), kTimeoutMs);
        player.seekRelative(-0.5, /*exact=*/true);
        QTRY_VERIFY2_WITH_TIMEOUT(qAbs(player.position() - 0.5) < 0.05,
                                  qPrintable(QString::number(player.position())), kTimeoutMs);
        // A plain relative seek may land on an earlier keyframe.
        player.seekRelative(-0.3);
        QTRY_VERIFY2_WITH_TIMEOUT(player.position() <= 0.25,
                                  qPrintable(QString::number(player.position())), kTimeoutMs);

        player.togglePause();
        QTRY_VERIFY_WITH_TIMEOUT(!player.isPaused(), kTimeoutMs);
    }

    // RealMedia that FFmpeg writes has no index, and FFmpeg finds a place
    // in it by a search that reads from the middle of a packet: a skip to
    // 4.5, 5.5 or 6.5 s of this 8 s film (AC-3 sound) took bytes of a
    // packet for a header and ran off the end, which ended the file. The
    // player has mpv read such a file whole and find the place among the
    // packets it holds (RealMediaIndex.h). Paused, exact: the picture must
    // show the place asked for. The same under .rvx, a RealVideo name
    // offered since 17 December 2026, which at first wasn't read so.
    void realMediaWithNoIndexSkipsLand_data()
    {
        QTest::addColumn<QString>("name");
        QTest::newRow(".rm") << QString();
        QTest::newRow(".rvx") << QStringLiteral("film.rvx");
    }

    void realMediaWithNoIndexSkipsLand()
    {
        QFETCH(QString, name);
        QTemporaryDir named;
        QVERIFY(named.isValid());
        QString film = media("rv10_ac3_piped.rm");
        if (!name.isEmpty()) {
            QVERIFY(QFile::copy(film, named.filePath(name)));
            film = named.filePath(name);
        }
        QVERIFY(rmindex::lacksIndexFile(film));
        QVERIFY(!ra144fix::checkFile(film).needed());   // read as it is

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
        player.pause();
        player.load(film);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.canSeek() && !restarted.isEmpty(), kTimeoutMs);
        const auto readahead = [&] {
            return player.getMpvProperty(QStringLiteral("demuxer-readahead-secs")).toDouble();
        };
        // "yes" comes as true, "auto" (mpv's default) as it is.
        const auto seeksInCache = [&] { return player.getMpvProperty(QStringLiteral("demuxer-seekable-cache")); };
        QVERIFY2(readahead() >= 3600, qPrintable(QString::number(readahead())));
        QCOMPARE(seeksInCache(), QVariant(true));
        QTRY_VERIFY_WITH_TIMEOUT(
            player.getMpvProperty(QStringLiteral("demuxer-cache-state")).toMap().value(QStringLiteral("eof")).toBool(),
            kTimeoutMs);
        for (double target : {5.5, 4.5, 6.5, 2.5, 7.5}) {
            player.seek(target);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            const QVariant at = player.getMpvProperty(QStringLiteral("time-pos"));
            QVERIFY2(at.isValid() && std::abs(at.toDouble() - target) < 0.2,
                     qPrintable(QStringLiteral("asked %1, shows %2").arg(target).arg(at.toString())));
        }

        // The same film with an index is opened as it is: mpv's 1 s ahead,
        // and FFmpeg finds the place.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString indexed = dir.filePath(QStringLiteral("indexed.rm"));
        {
            QFile in(film);
            QFile out(indexed);
            QVERIFY(in.open(QIODevice::ReadOnly) && out.open(QIODevice::WriteOnly));
            const QByteArray bytes = withIndex(in.readAll());
            QVERIFY(!bytes.isEmpty());
            QCOMPARE(out.write(bytes), qint64(bytes.size()));
        }
        QVERIFY(!rmindex::lacksIndexFile(indexed));
        loaded.clear();
        player.load(indexed);
        QVERIFY(loaded.wait(kTimeoutMs));
        QCOMPARE(loaded.first().first().toString(), indexed);
        QCOMPARE(readahead(), 1.0);
        QCOMPARE(seeksInCache(), QVariant(QStringLiteral("auto")));
    }

    // Which files count as RealMedia with no index: an index offset of 0,
    // or one that doesn't point at an INDX chunk, as FFmpeg reads it.
    void realMediaIndexIsLookedFor()
    {
        bool positionKept = true;
        const auto lacks = [&](const QByteArray &bytes) {
            QBuffer buffer;
            buffer.setData(bytes);
            buffer.open(QIODevice::ReadOnly);
            const qint64 at = std::min<qint64>(5, bytes.size());
            buffer.seek(at);
            const bool result = rmindex::lacksIndex(buffer);
            positionKept = positionKept && buffer.pos() == at;
            return result;
        };
        QFile file(media("rv10_ac3_piped.rm"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray ffmpeg = file.readAll();
        const QByteArray indexed = withIndex(ffmpeg);
        QVERIFY(lacks(ffmpeg));
        QVERIFY(!lacks(indexed));
        // The offset at an INDX elsewhere, past the end, or 0.
        const auto pointedAt = [&](quint32 at) {
            QByteArray d = indexed;
            const char be[4] = {char(at >> 24), char(at >> 16), char(at >> 8), char(at)};
            d.replace(18 + 38, 4, QByteArray(be, 4));
            return d;
        };
        QVERIFY(lacks(pointedAt(quint32(ffmpeg.size() - 100))));
        QVERIFY(lacks(pointedAt(quint32(indexed.size()))));
        QVERIFY(lacks(pointedAt(0)));
        QVERIFY(!lacks(pointedAt(quint32(ffmpeg.size()))));
        // A file cut off before the index: as FFmpeg finds it, none.
        QVERIFY(lacks(indexed.left(ffmpeg.size() + 2)));
        // No PROP before the packets.
        QVERIFY(lacks(ffmpeg.left(18) + ffmpeg.mid(ffmpeg.indexOf("CONT"))));
        // Not RealMedia at all, or nothing.
        QVERIFY(!lacks(QByteArray("not a RealMedia file at all")));
        QVERIFY(!lacks(QByteArray()));
        QVERIFY(positionKept);
        QVERIFY(!rmindex::lacksIndexFile(media("clip_160x90.mp4")));
        QVERIFY(!rmindex::lacksIndexFile(media("no such file.rm")));
    }

    // HEVC in MPEG-TS (DVB-T2 broadcasts, TV recorders, x265's own TS):
    // FFmpeg's TS reader lands an exact seek on whatever picture is there,
    // not on a keyframe. Ubuntu's FFmpeg 6.1 then showed grey blocks where
    // the film was (87-91 % of the picture flat grey, in the test data's
    // clip: open GOPs, a keyframe every 2 s), held there while paused;
    // FFmpeg 8 (the Windows and Mac builds') showed the next keyframe's
    // picture, late, and the player sought again from further back. The
    // player looks at how far apart the file's keyframes are as it opens
    // it, and starts exact seeks further back than that
    // (MpvPlayer::lookForKeyframeGap()): each seek lands at once (one
    // playback restart), on the place asked for, and shows the picture
    // mpv shows there decoding from the file's start.
    void exactSeekInHevcTransportStreamShowsTheFilm()
    {
        const QString path = media("seek_hevc_opengop2s.ts");
        const std::vector<double> places = {3.3, 7.7, 5.1, 9.9};
        const std::vector<Picture> film = picturesFromTheStart(path, places);
        QCOMPARE(film.size(), places.size());

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.duration() > 10 && !restarted.isEmpty(), kTimeoutMs);
        // The look at the keyframes runs on a thread of its own (a few
        // milliseconds here); a seek before it ends goes as before.
        if (!QTest::qWaitFor(
                [&] { return player.getMpvProperty(QStringLiteral("hr-seek-demuxer-offset")).toDouble() > 0; }, 5000))
            qInfo("no word of the file's keyframes after 5 s");
        for (size_t i = 0; i < places.size(); ++i) {
            const double target = places[i];
            const qsizetype restarts = restarted.size();
            player.seek(target);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            const double at = player.getMpvProperty(QStringLiteral("time-pos")).toDouble();
            const Picture shown = shownPicture(player.handle());
            const double off = pictureDifference(shown, film[i]);
            qInfo("to %.1f s: at %.3f s after %lld restarts, %.1f %% grey, %.2f from the film (%.1f %% grey)",
                  target, at, qint64(restarted.size() - restarts), 100 * greyShare(shown), off,
                  100 * greyShare(film[i]));
            QVERIFY2(std::abs(at - target) < 0.05, qPrintable(QStringLiteral("asked %1, shows %2").arg(target).arg(at)));
            QVERIFY2(off >= 0 && off < 2.0,
                     qPrintable(QStringLiteral("at %1 s the picture is %2 from the film's (%3 % grey)")
                                    .arg(target)
                                    .arg(off)
                                    .arg(100 * greyShare(shown))));
            QCOMPARE(restarted.size() - restarts, qsizetype(1));
        }
    }

    // The look at an HEVC TS file's keyframes answers while an exact seek
    // that landed short of its target is being made again from further
    // back (MpvPlayer::seekAgainIfEarly(): a jump to a recording's end).
    // Those retries put the offset back as it was with the next seek: the
    // look's offset has to be what goes back, or every seek after shows
    // grey blocks again. Here the retry went back 8 s, more than the look's
    // 3 s (a keyframe every 2 s), so the look changes nothing at once.
    void hevcKeyframeLookDuringAnEarlyRetryIsKept()
    {
        constexpr int kLookMs = 2000;
        MpvPlayer::setFileLookDelayForTests(kLookMs);
        // The seek goes at once, as if it had waited for the look as long as
        // it may (hevcTsSeekBeforeTheKeyframeLookShowsTheFilm), with no
        // offset: so its retry and the look overlap.
        mpvtesthooks::setKeyframeLookWaitLimit(0);
        const auto undo = qScopeGuard([] {
            MpvPlayer::setFileLookDelayForTests(0);
            mpvtesthooks::readNextTsLandingEarly(0);
            mpvtesthooks::setKeyframeLookWaitLimit(-1);
        });
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
        player.pause();
        player.load(media("seek_hevc_opengop2s.ts"));
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.duration() > 10 && !restarted.isEmpty(), kTimeoutMs);
        const auto offset = [&] { return player.getMpvProperty(QStringLiteral("hr-seek-demuxer-offset")).toDouble(); };
        QCOMPARE(offset(), 0.0);

        // Read as 7 s short of 7.7 s: made again from ceil(7 + 1) = 8 s back
        // (from the file's start). Not in the file's last 2 s: there, with
        // no offset yet, FFmpeg 8 (the Windows and Mac builds') decoded
        // nothing up to the end (an exact seek to 9.9 s), mpv closed the
        // file, and no landing came for the hook to stand in for. Here it
        // shows the picture at 8 s, where the next one starts.
        mpvtesthooks::readNextTsLandingEarly(7.0);
        player.seekTo(7.7, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(player.getMpvProperty(QStringLiteral("time-pos")).isValid(),
                 "mpv has no time after the first seek (the file closed?): no early landing, no test");
        QCOMPARE(offset(), 8.0);
        QVERIFY2(disklooks::stillRunning() > 0, "the look at the keyframes ended before the retry: no test");

        QVERIFY2(disklooks::waitForAll(kTimeoutMs), "the look never ended");
        QCoreApplication::sendPostedEvents();   // its answer
        QCOMPARE(offset(), 8.0);

        const double target = 3.3;
        player.seekTo(target, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        const double at = player.getMpvProperty(QStringLiteral("time-pos")).toDouble();
        QVERIFY2(std::abs(at - target) < 0.05, qPrintable(QStringLiteral("asked %1, shows %2").arg(target).arg(at)));
        // The look's, not the 0 the file opened with.
        QCOMPARE(offset(), 3.0);
    }

    // An exact seek in an HEVC TS file asked before the look at its
    // keyframes has answered: the way back after Undo of a cleared list, or
    // a move back, seeks as the file opens; a slow drive keeps the look
    // longer. Made with no offset, FFmpeg 8 (the Windows and Mac builds')
    // decoded nothing in the file's last stretch after its last
    // random-access picture (here from about 9.5 s): mpv had no picture and
    // no time, and closed the file (in the app, a film with sound lost its
    // picture and played on as sound alone). FFmpeg 6.1 (Linux) showed grey
    // blocks. The seek waits for the look (MpvPlayer::seekTo(),
    // kKeyframeLookWaitMs) and shows the film; a look slower than that wait
    // has the seek start kUnknownGapOffset (12 s) back until it answers.
    // Asked as the file opens (as Undo does), before mpv has said what the
    // file holds and the look has started, it waits for both.
    //
    // The look is held (mpvtesthooks::holdKeyframeLook()) until the seek
    // has been asked, or, where it is slower than the wait, until the test
    // has read the seek's offset: not held back for a fixed time, which a
    // busy machine's seek outlasted (decoding 11.2 s from the start took
    // over a second on a CI runner, and the look's 3 s took the 12 s's
    // place before it was read).
    void hevcTsSeekBeforeTheKeyframeLookShowsTheFilm_data()
    {
        QTest::addColumn<double>("target");
        QTest::addColumn<bool>("playing");
        QTest::addColumn<int>("waitLimitMs");   // < 0: the app's
        QTest::addColumn<bool>("asItOpens");
        QTest::newRow("paused") << 9.9 << false << -1 << false;
        QTest::newRow("playing") << 9.9 << true << -1 << false;
        QTest::newRow("look slower than the wait") << 11.2 << false << 200 << false;
        QTest::newRow("as the file opens") << 9.9 << false << -1 << true;
    }

    void hevcTsSeekBeforeTheKeyframeLookShowsTheFilm()
    {
        QFETCH(double, target);
        QFETCH(bool, playing);
        QFETCH(int, waitLimitMs);
        QFETCH(bool, asItOpens);
        mpvtesthooks::holdKeyframeLook(true);
        mpvtesthooks::setKeyframeLookWaitLimit(waitLimitMs);
        const auto undo = qScopeGuard([] {
            mpvtesthooks::holdKeyframeLook(false);
            mpvtesthooks::setKeyframeLookWaitLimit(-1);
        });
        const QString path = media("seek_hevc_opengop2s.ts");
        const std::vector<Picture> film = picturesFromTheStart(path, {target});
        QCOMPARE(film.size(), size_t(1));

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        const auto offset = [&] { return player.getMpvProperty(QStringLiteral("hr-seek-demuxer-offset")).toDouble(); };
        double offsetAtSeek = -1;
        if (asItOpens) {
            connect(&player, &MpvPlayer::fileLoaded, this, [&] {
                offsetAtSeek = offset();
                player.seekTo(target, true);
            });
        }
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        if (asItOpens) {
            QCOMPARE(offsetAtSeek, 0.0);
        } else {
            QTRY_VERIFY_WITH_TIMEOUT(player.duration() > 10 && !restarted.isEmpty(), kTimeoutMs);
            QCOMPARE(offset(), 0.0);
            QVERIFY2(disklooks::stillRunning() > 0, "the look at the keyframes has answered already: no test");
            if (playing)
                player.play();
            player.seekTo(target, true);
        }
        if (waitLimitMs <= 0) {
            // While the look is held, the seek waits for it: 300 ms on, far
            // less than the app's 3 s wait, it has gone neither from where
            // it is nor from 12 s back.
            QTest::qWait(300);
            QVERIFY2(player.isSeeking() && ended.isEmpty(), "the seek didn't wait for the look at the keyframes");
            QCOMPARE(offset(), 0.0);
            mpvtesthooks::holdKeyframeLook(false);
        }
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking() || !ended.isEmpty(), kTimeoutMs);
        const QVariant at = player.getMpvProperty(QStringLiteral("time-pos"));
        qInfo("to %.1f s: at %s, offset %.1f s, %s", target, qPrintable(at.toString()), offset(),
              ended.isEmpty() ? "the file open" : "the file ended");
        QVERIFY2(ended.isEmpty() && !player.isIdle(), "the seek ended the file");
        QVERIFY2(at.isValid(), "mpv has no time: no picture");
        // Playing, mpv's time may have moved on a little since it landed.
        QVERIFY2(at.toDouble() >= target - 0.05 && at.toDouble() < target + (playing ? 0.5 : 0.05),
                 qPrintable(QStringLiteral("asked %1, shows %2").arg(target).arg(at.toDouble())));
        if (!playing) {
            const Picture shown = shownPicture(player.handle());
            const double off = pictureDifference(shown, film[0]);
            QVERIFY2(off >= 0 && off < 2.0, qPrintable(QStringLiteral("the picture is %1 from the film's (%2 % grey)")
                                                           .arg(off)
                                                           .arg(100 * greyShare(shown))));
        }
        if (waitLimitMs > 0) {
            // It went before the look answered, from 12 s back; the look's
            // own offset takes its place once it answers.
            QCOMPARE(offset(), 12.0);
            mpvtesthooks::holdKeyframeLook(false);
            QVERIFY2(disklooks::waitForAll(kTimeoutMs), "the look never ended");
            QTRY_COMPARE_WITH_TIMEOUT(offset(), 3.0, kTimeoutMs);
        } else {
            QCOMPARE(offset(), 3.0);
        }
    }

    // An exact seek in an MPEG-TS file whose keyframes are 10 s apart: the
    // demuxer lands on the keyframe after the target, so the picture would
    // show up to 10 s too late. The player starts such seeks earlier
    // (hr-seek-demuxer-offset) until they land.
    void exactSeekInTransportStreamLands()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
        player.pause();
        player.load(media("seek_gop10s.ts"));
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.duration() > 20 && !restarted.isEmpty(), kTimeoutMs);
        for (double target : {14.0, 6.5, 17.2}) {
            player.seek(target);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            const double at = player.getMpvProperty(QStringLiteral("time-pos")).toDouble();
            QVERIFY2(std::abs(at - target) < 0.15,
                     qPrintable(QStringLiteral("asked %1, shows %2").arg(target).arg(at)));
        }
    }

    // Back to the start of an MPEG-TS or MPEG-PS film, or to just after it:
    // the film's own picture there, not the next keyframe's (2 or 10 s in).
    // By an exact seek (B, a click on the bar, Play at the end) and by a
    // keyframe seek (the bar held at its start). Once it has landed, seeks
    // elsewhere start no further back than before.
    void backToTheStartShowsTheFirstPicture_data()
    {
        QTest::addColumn<QString>("file");
        QTest::newRow("MPEG-TS") << QStringLiteral("seek_gop10s.ts");
        QTest::newRow("MPEG-TS, one picture a second") << QStringLiteral("slides_1fps.ts");
        QTest::newRow("MPEG-PS") << QStringLiteral("ps_gop2s.mpg");
    }

    void backToTheStartShowsTheFirstPicture()
    {
        QFETCH(QString, file);
        const QString path = media(file.toUtf8().constData());
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
        player.pause();
        player.load(path);
        QTRY_VERIFY_WITH_TIMEOUT(player.duration() > 3 && !restarted.isEmpty(), kTimeoutMs);
        const Picture first = shownPicture(player.handle());
        QVERIFY(!first.bgr0.isEmpty());
        const auto offset = [&] {
            return player.getMpvProperty(QStringLiteral("hr-seek-demuxer-offset")).toDouble();
        };
        for (const auto &[target, exact] : {std::pair{0.0, true}, {0.0, false}, {0.5, true}}) {
            player.seekTo(1.5, false);   // to the next keyframe
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            QVERIFY(pictureDifference(shownPicture(player.handle()), first) > 2.0);
            player.seekTo(target, exact);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            // At 0.5 s, the picture of that place: in the film of one a
            // second, the one before it or after it.
            const double at = player.getMpvProperty(QStringLiteral("time-pos")).toDouble();
            const double off = pictureDifference(shownPicture(player.handle()), first);
            QVERIFY2(target > 0 ? std::abs(at - target) < 0.55 : off >= 0 && off < 2.0,
                     qPrintable(QStringLiteral("to %1 s, %2: mpv's time is %3 s, the picture %4 from the film's first")
                                    .arg(target).arg(exact ? "exact" : "keyframe").arg(at).arg(off)));
            QCOMPARE(offset(), 0.0);
        }
    }

    // Skips never make the window wait for mpv. mpv's core waits up to 200 ms
    // for its video output, and that waits for the window to draw a picture,
    // so a window that asks mpv something meanwhile and waits for the answer
    // stands still for all of it: a held Right did, in a 4K film, at each
    // repeat past the film's end, and so did each skip in an MPEG-TS film
    // that starts further back than the one before (to its start and away).
    // Here nobody draws, so each picture takes mpv its 200 ms (a wait was
    // 160-360 ms). Any long step of this thread counts, a busy computer's as
    // well, so one may be.
    void skipsNeverWaitForMpv_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<double>("to");
        QTest::addColumn<double>("then");
        QTest::addColumn<bool>("exact");
        QTest::newRow("past the end") << QStringLiteral("seek_longgop.mp4") << 1000.0 << 1000.0 << false;
        QTest::newRow("MPEG-TS, its start") << QStringLiteral("seek_gop10s.ts") << 0.0 << 5.0 << true;
    }

    void skipsNeverWaitForMpv()
    {
        QFETCH(QString, file);
        QFETCH(double, to);
        QFETCH(double, then);
        QFETCH(bool, exact);
        MpvPlayer player(MpvPlayer::Mode::Render);
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        player.setMpvProperty(QStringLiteral("hwdec"), QStringLiteral("no"));
        mpv_render_param params[] = {{MPV_RENDER_PARAM_API_TYPE, const_cast<char *>(MPV_RENDER_API_TYPE_SW)},
                                     {MPV_RENDER_PARAM_INVALID, nullptr}};
        mpv_render_context *render = nullptr;
        QVERIFY(mpv_render_context_create(&render, player.handle(), params) >= 0);
        const auto freed = qScopeGuard([&] { mpv_render_context_free(render); });
        player.load(media(file.toUtf8().constData()));
        // (The MPEG-TS film's offset changes only once its format is known.)
        QTRY_VERIFY_WITH_TIMEOUT(player.duration() > 3 && (!exact || player.position() > 0), kTimeoutMs);
        int slow = 0;
        qint64 longest = 0;
        const auto step = [&](const auto &work) {
            QElapsedTimer clock;
            clock.start();
            work();
            longest = std::max(longest, clock.elapsed());
            slow += clock.elapsed() > 100;
        };
        for (int press = 0; press < 5; ++press) {
            step([&] { player.seekTo(press % 2 ? then : to, exact); });
            QElapsedTimer clock;
            clock.start();
            while (clock.elapsed() < 30) {
                step([] { QCoreApplication::processEvents(); });
                QThread::msleep(1);
            }
        }
        QVERIFY2(slow <= 1, qPrintable(QStringLiteral("%1 steps of the window's thread took over 100 ms, the longest %2 ms")
                                           .arg(slow).arg(longest)));
    }

    // An exact seek past the last keyframe of an MPEG-TS film whose
    // keyframes are 10 s apart (0, 10 and 20 s in): FFmpeg finds no
    // keyframe after the place it seeks to, nothing can be decoded from
    // there, and mpv ended the file, the end not held (more files after it
    // in the list): the window went on to the next file. Undo of a cleared
    // list, or a move back, made such a seek the moment the file opened; the
    // bar, a click on it or Left made the same seek once it played. And
    // one a moment before a keyframe (9 s) showed that keyframe, 1 s late:
    // the seeks from 2, 4 and 8 s further back all found the same one. Each
    // lands where asked, and the film plays on to its own end from there.
    void exactSeekInTransportStreamPastItsLastKeyframeLands_data()
    {
        QTest::addColumn<double>("target");
        QTest::addColumn<bool>("asItOpens");
        QTest::addColumn<bool>("playing");
        QTest::newRow("as it opens, paused, 20 s") << 20.0 << true << false;
        QTest::newRow("as it opens, playing, 22 s") << 22.0 << true << true;
        QTest::newRow("as it opens, paused, 9 s") << 9.0 << true << false;
        QTest::newRow("open, paused, 23 s") << 23.0 << false << false;
        QTest::newRow("open, playing, 21 s") << 21.0 << false << true;
        QTest::newRow("open, paused, 19 s") << 19.0 << false << false;
    }

    void exactSeekInTransportStreamPastItsLastKeyframeLands()
    {
        QFETCH(double, target);
        QFETCH(bool, asItOpens);
        QFETCH(bool, playing);
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        // The end the seek met isn't the file's: in the window, more files
        // after it, that would go on to the next.
        QSignalSpy reachedEnd(&player, &MpvPlayer::reachedEnd);
        if (asItOpens)
            connect(&player, &MpvPlayer::fileLoaded, this, [&] { player.seekTo(target, true); });
        if (playing)
            player.play();
        else
            player.pause();
        player.load(media("seek_gop10s.ts"));
        QVERIFY(loaded.wait(kTimeoutMs));
        if (!asItOpens) {
            QTRY_VERIFY_WITH_TIMEOUT(player.duration() > 20 && !restarted.isEmpty(), kTimeoutMs);
            player.seekTo(target, true);
        }
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking() || !ended.isEmpty(), kTimeoutMs);
        QVERIFY2(ended.isEmpty(), "the seek ended the file");
        QVERIFY2(reachedEnd.isEmpty(), "the seek said the file's end");
        const double at = player.getMpvProperty(QStringLiteral("time-pos")).toDouble();
        QVERIFY2(at >= target - 0.05 && at < target + (playing ? 0.6 : 0.15),
                 qPrintable(QStringLiteral("asked %1, shows %2").arg(target).arg(at)));
        QCOMPARE(player.isPaused(), !playing);
        // Played on from there (four times as fast: seconds of it), it ends
        // at its own end, as any film does: the file isn't left held open.
        player.setMpvProperty(QStringLiteral("speed"), 4.0);
        if (!playing)
            player.play();
        QTRY_VERIFY_WITH_TIMEOUT(!ended.isEmpty(), kTimeoutMs);
        QCOMPARE(ended.first().first().value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
    }

    // An exact seek into the last second of that film, past its last
    // keyframe, the end not held (more files after it in the list). Paused,
    // the film stays there, on the picture asked for, and says nothing of
    // an end; Play finishes it, and it ends as any film
    // (MpvPlayer::staysAtItsEnd()). mpv ended it there before, and the
    // window went on to the next file. Playing, mpv ends the file there and
    // says so (endOfFile), not as an end held too (reachedEnd, as at the
    // last file of a list): said twice, the window moved on twice, and
    // played the next file though paused (tst_window
    // reviewPausedJumpIntoTheLastSecondKeepsThePause).
    // With mpv's cache off, as it is by itself for a film on the computer's
    // own disk. For one on a network drive mpv turns it on
    // (check_stream_network() in its stream_file.c), and in a container on a
    // Mac the project's folder counts as one: the next test's way.
    void exactSeekIntoTheLastSecondOfATransportStream_data()
    {
        QTest::addColumn<double>("target");
        QTest::addColumn<bool>("asItOpens");
        QTest::addColumn<bool>("playing");
        QTest::newRow("open, paused, 24.5 s") << 24.5 << false << false;
        QTest::newRow("open, paused, 24.95 s") << 24.95 << false << false;
        QTest::newRow("open, playing, 24.5 s") << 24.5 << false << true;
        QTest::newRow("as it opens, paused, 24.95 s") << 24.95 << true << false;
    }

    void exactSeekIntoTheLastSecondOfATransportStream()
    {
        QFETCH(double, target);
        QFETCH(bool, asItOpens);
        QFETCH(bool, playing);
        const std::vector<Picture> there = picturesFromTheStart(media("seek_gop10s.ts"), {target});
        QCOMPARE(there.size(), size_t(1));
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QSignalSpy reachedEnd(&player, &MpvPlayer::reachedEnd);
        player.setMpvProperty(QStringLiteral("cache"), QStringLiteral("no"));
        if (asItOpens)
            connect(&player, &MpvPlayer::fileLoaded, this, [&] { player.seekTo(target, true); });
        if (playing)
            player.play();
        else
            player.pause();
        player.load(media("seek_gop10s.ts"));
        QVERIFY(loaded.wait(kTimeoutMs));
        if (!asItOpens) {
            QTRY_VERIFY_WITH_TIMEOUT(player.duration() > 20 && !restarted.isEmpty(), kTimeoutMs);
            player.seekTo(target, true);
        }
        if (!playing) {
            const auto at = [&] { return player.getMpvProperty(QStringLiteral("time-pos")).toDouble(); };
            QTRY_VERIFY2_WITH_TIMEOUT(!ended.isEmpty() || (!player.isSeeking() && std::abs(at() - target) < 0.15),
                                      qPrintable(QStringLiteral("asked %1, shows %2").arg(target).arg(at())), kTimeoutMs);
            // The picture is that of the place, not one from before the
            // seek, or none (Play then ended the film as one that can't be
            // played, now and then, as it opens). It comes with the last of
            // a few tries, each from further back (checkOwnSeek()), and the
            // time reads the place from the first.
            const auto offThere = [&] { return pictureDifference(shownPicture(player.handle()), there.front()); };
            (void)QTest::qWaitFor([&] {
                if (!ended.isEmpty())
                    return true;
                const double off = player.isSeeking() ? -1 : offThere();
                return off >= 0 && off < 2.0;
            }, kTimeoutMs);
            QTest::qWait(100);   // for an end that would still come
            QVERIFY2(ended.isEmpty(), "paused, the seek ended the film");
            QVERIFY(player.isPaused());
            const double off = offThere();
            QVERIFY2(off >= 0 && off < 2.0, qPrintable(QStringLiteral("the picture is %1 from the film's").arg(off)));
            player.play();
        }
        QTRY_VERIFY_WITH_TIMEOUT(!ended.isEmpty(), kTimeoutMs);
        QCOMPARE(ended.first().first().value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        // mpv's word on an end comes after END_FILE at the latest: a moment
        // for one that would still come.
        QTest::qWait(playing ? 300 : 100);
        QVERIFY2(reachedEnd.isEmpty(), "the end was said as one held, too");
        QVERIFY(!player.isPauseAsked());
    }

    // Paused, the bar dragged to the end of a film with more files after it
    // in the list (keyframe seeks on the way, an exact one as the hand lets
    // go): the film stays, on its last picture, and Play ends it. In the
    // formats FFmpeg seeks by the clock, where a place near the end has no
    // keyframe after it (MpvPlayer::mayMissItsPicture()): mpv ended the file
    // there, or, held open, kept the picture from before the drag.
    // Also a drag begun as the film opens, before mpv has said that it has a
    // moving picture (MpvPlayer::staysAtItsEnd()), as on a busy computer.
    void pausedDragToTheEndStaysOnTheLastPicture_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<bool>("asItOpens");
        QTest::newRow("MPEG-TS") << QStringLiteral("seek_gop10s.ts") << false;
        QTest::newRow("MPEG-PS") << QStringLiteral("ps_gop10s.mpg") << false;
        QTest::newRow("MPEG-PS, as it opens") << QStringLiteral("ps_gop10s.mpg") << true;
        QTest::newRow("FLV") << QStringLiteral("flv_gop10s.flv") << false;
    }

    void pausedDragToTheEndStaysOnTheLastPicture()
    {
        QFETCH(QString, file);
        QFETCH(bool, asItOpens);
        const QString path = media(file.toUtf8().constData());
        const std::vector<Picture> last = picturesFromTheStart(path, {1000.0});
        QCOMPARE(last.size(), size_t(1));
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QSignalSpy reachedEnd(&player, &MpvPlayer::reachedEnd);
        player.setMpvProperty(QStringLiteral("cache"), QStringLiteral("no"));   // as on the computer's own disk
        player.pause();
        bool tracksKnown = false;
        if (asItOpens) {
            connect(&player, &MpvPlayer::fileLoaded, &player, [&] {
                tracksKnown = player.videoTrack().has_value();
                player.seekTo(11.0, false);
            });
        }
        player.load(path);
        QTRY_VERIFY_WITH_TIMEOUT((player.duration() > 10 && !restarted.isEmpty()) || !ended.isEmpty(), kTimeoutMs);
        QVERIFY2(ended.isEmpty(), "paused, the skip ended the film as it opened");
        QVERIFY2(!tracksKnown, "too late to test a skip before mpv has said the file's tracks");
        const double seconds = player.duration();
        if (!asItOpens)
            player.seekTo(seconds - 1, false);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        player.seekTo(seconds, true);
        const auto offTheLast = [&] { return pictureDifference(shownPicture(player.handle()), last.front()); };
        (void)QTest::qWaitFor([&] {
            if (!ended.isEmpty())
                return true;
            const double off = player.isSeeking() ? -1 : offTheLast();
            return off >= 0 && off < 1.0;
        }, kTimeoutMs);
        QTest::qWait(100);   // for an end that would still come
        QVERIFY2(ended.isEmpty() && reachedEnd.isEmpty(), "paused, the drag ended the film");
        const double off = offTheLast();
        QVERIFY2(off >= 0 && off < 1.0,
                 qPrintable(QStringLiteral("the picture shown is %1 from the last one").arg(off)));
        QVERIFY(player.isPaused());
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(!ended.isEmpty(), kTimeoutMs);
        QCOMPARE(ended.first().first().value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        QVERIFY2(reachedEnd.isEmpty(), "the end was said as one held, too");
    }

    // The same seek once mpv holds the film in its cache, as it does one on
    // a network drive: mpv finds the keyframe before the place there, so the
    // seek lands, and the film stays there, paused. Played on, it ends.
    void exactSeekIntoTheLastSecondOfACachedTransportStreamLands()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QSignalSpy reachedEnd(&player, &MpvPlayer::reachedEnd);
        player.setMpvProperty(QStringLiteral("cache"), QStringLiteral("yes"));
        player.pause();
        player.load(media("seek_gop10s.ts"));
        QTRY_VERIFY_WITH_TIMEOUT(player.duration() > 20 && !restarted.isEmpty(), kTimeoutMs);
        QTRY_VERIFY_WITH_TIMEOUT(
            player.getMpvProperty(QStringLiteral("demuxer-cache-state")).toMap().value(QStringLiteral("eof")).toBool(),
            kTimeoutMs);
        player.seekTo(24.5, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking() || !ended.isEmpty(), kTimeoutMs);
        QTest::qWait(100);   // for an end that would still come
        QVERIFY2(ended.isEmpty() && reachedEnd.isEmpty(), "the seek ended the film");
        const double at = player.getMpvProperty(QStringLiteral("time-pos")).toDouble();
        QVERIFY2(std::abs(at - 24.5) < 0.15, qPrintable(QStringLiteral("asked 24.5, shows %1").arg(at)));
        QVERIFY(player.isPaused());
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(!ended.isEmpty(), kTimeoutMs);
        QCOMPARE(ended.first().first().value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        QVERIFY2(reachedEnd.isEmpty(), "the end was said as one held, too");
    }

    // The bar taken to the end of an ordinary MPEG-TS file (finished long
    // ago), or Right past it, shows its last picture, paused. FFmpeg finds
    // a place in a TS file by its clock, not by its keyframes: near the end
    // that place came after the last keyframe, nothing could be shown from
    // there, and mpv took the seek back to a picture before it: 0.8 s short
    // in an MPEG-2 TV recording, the bar there and Right alike, and Right
    // in a screen recording with a keyframe every 10 s (each try from 2, 4
    // and 8 s further back came out further back still, 8 s short; from
    // 16 s it lands). The player seeks again from further back
    // (MpvPlayer::seekAgainIfEarly()), and an exact seek elsewhere in the
    // file then lands as before.
    void tsSeekToTheEndShowsTheLastPicture_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<bool>("right");   // Right from 3 s before the end; else the bar, from a third in
        // mpv answered the read of its time as the seek landed with the
        // target, then sought its last frame on its own and showed a
        // picture before it (mpvtesthooks::readNextEndLandingAsTarget()):
        // in about one run in two here. Where mpv still has sound at that
        // landing, with no picture, the player now goes again from further
        // back at once (MpvPlayer::seekAgainIfNoPicture()), before mpv
        // seeks on its own. The TV recording's sound ends 66 ms before its
        // picture, so its rows take either way: the retry while mpv's sound
        // clock still runs, mpv's own seek and the player's watch for it
        // (MpvPlayer::checkOwnSeek()) once mpv reports the sound as ended
        // (often under load). The rows with no sound below always reach
        // mpv's own seek and that watch.
        QTest::addColumn<bool>("answeredFirst");
        QTest::addColumn<bool>("asItOpens");   // the bar to the end with no seek before it
        QTest::newRow("TV recording, the bar") << QStringLiteral("tv_mpeg2_8s.ts") << false << false << false;
        QTest::newRow("TV recording, the bar, read as landed with no picture")
            << QStringLiteral("tv_mpeg2_8s.ts") << false << true << false;
        QTest::newRow("TV recording, Right") << QStringLiteral("tv_mpeg2_8s.ts") << true << false << false;
        QTest::newRow("keyframe every 10 s, Right") << QStringLiteral("screen_recording_gop10s.ts") << true << false
                                                    << false;
        // With no sound, mpv's time after a jump that showed no picture, and
        // after its own seek that showed none either, reads the end: the
        // picture from before the jump stayed, every time
        // (MpvPlayer::checkOwnSeek()). With sound it did so in some jumps
        // only (a full-HD camcorder film, 1 in 8 to 3 in 5). As it opens,
        // three tries in a row show none (from 0, 2 and 4 s back).
        QTest::newRow("keyframe every 5 s, no sound, Right") << QStringLiteral("ts_gop5s_no_sound.ts") << true
                                                             << false << false;
        QTest::newRow("keyframe every 5 s, no sound, the bar as it opens")
            << QStringLiteral("ts_gop5s_no_sound.ts") << false << false << true;
    }

    void tsSeekToTheEndShowsTheLastPicture()
    {
        QFETCH(QString, file);
        QFETCH(bool, right);
        QFETCH(bool, answeredFirst);
        QFETCH(bool, asItOpens);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // Written long ago, as any finished recording: read by mpv's own
        // reader, not the app's stream for one still being written.
        const QString path = dir.filePath(file);
        QVERIFY(QFile::copy(media(file.toUtf8().constData()), path));
        {
            QFile old(path);
            QVERIFY(old.open(QIODevice::ReadWrite));
            QVERIFY(old.setFileTime(QDateTime::currentDateTime().addSecs(-3600), QFileDevice::FileModificationTime));
        }
        QVERIFY(localstreams::routeFor(path).url.isEmpty());
        // The last picture, decoded from the file's start.
        const std::vector<Picture> last = picturesFromTheStart(path, {1000.0});
        QCOMPARE(last.size(), size_t(1));

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        player.setHoldAtEnd(true);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.duration() > 5 && !restarted.isEmpty(), kTimeoutMs);
        const double seconds = player.duration();
        if (!asItOpens) {
            player.seekTo(right ? seconds - 3 : seconds / 3, true);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        }

        mpvtesthooks::readNextEndLandingAsTarget(answeredFirst);
        const auto noneLeft = qScopeGuard([] { mpvtesthooks::readNextEndLandingAsTarget(false); });
        if (right)
            player.seekRelative(5, true);
        else
            player.seekTo(seconds, true);
        const auto shortOfTheEnd = [&] { return seconds - player.getMpvProperty(QStringLiteral("time-pos")).toDouble(); };
        const auto offTheLast = [&] { return pictureDifference(shownPicture(player.handle()), last.front()); };
        // The last picture, with no seek running, first. A try that shows
        // no picture is followed by mpv's own seek, and the player looks
        // 50 ms after that and seeks again from further back
        // (MpvPlayer::checkOwnSeek()): no seek runs in between, 50-60 ms
        // here and longer on a busy computer. The film with no sound, as it
        // opens, takes four tries (from 0, 2, 4 and 8 s back), about 0.35 s
        // here: on CI the look for "no seek" below fell in the pause after
        // the third, and found the picture from before the jump, which the
        // fourth try then replaced (2 runs of 69, 18 December 2026; here
        // every run with the player's look made every 150 ms). Its result
        // is left to the checks below: if the last picture never comes,
        // they fail with what is shown instead.
        (void)QTest::qWaitFor([&] {
            if (player.isSeeking())
                return false;
            const double off = offTheLast();
            return off >= 0 && off < 2.0;
        }, kTimeoutMs);
        // Landed, and no seek 0.4 s later: mpv may take the seek back on
        // its own right after it said it landed, its time reading the
        // target meanwhile (MpvPlayer::checkOwnSeek()), and the player then
        // seeks again from further back, within 0.1 s here. (A look once
        // after each wait, not a watch over it: the wait above already
        // outlasts the player's tries. Not a wait for the place: the
        // target read then passes for a moment.)
        QElapsedTimer settling;
        settling.start();
        do {
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            QTest::qWait(400);
        } while (player.isSeeking() && settling.elapsed() < kTimeoutMs);
        QVERIFY(!player.isSeeking());
        QVERIFY2(std::abs(shortOfTheEnd()) < 0.1 && std::abs(player.shownPosition() - seconds) < 0.1,
                 qPrintable(QStringLiteral("%1 s short of %2 s, %3 s shown")
                                .arg(shortOfTheEnd()).arg(seconds).arg(player.shownPosition())));
        QVERIFY(!mpvtesthooks::landingReadAsTargetLeft());   // the race was made
        // And the picture is the last one: the time reads the end also
        // when no picture came, and the one from before the jump stays.
        const double off = offTheLast();
        QVERIFY2(off >= 0 && off < 2.0,
                 qPrintable(QStringLiteral("the picture shown is %1 from the last one").arg(off)));

        // An exact seek back into the middle lands where it was asked to.
        const double middle = std::floor(seconds / 2) + 0.4;
        player.seekTo(middle, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        const double at = player.getMpvProperty(QStringLiteral("time-pos")).toDouble();
        QVERIFY2(std::abs(at - middle) < 0.15, qPrintable(QStringLiteral("asked %1, shows %2").arg(middle).arg(at)));
    }

    // An MPEG-TS film whose sound goes on past its last picture, as some TV
    // and camcorder recordings do (picture 10 s, sound 13 s, a keyframe
    // every 5 s), paused: a skip into the stretch of sound alone, or past
    // the last keyframe, decoded no picture (FFmpeg reads on from the place
    // it finds to the next keyframe, and there is none), and the picture
    // from before the skip stayed while the clock read the new place. It
    // shows the film there: its last picture, past the picture's end
    // (MpvPlayer::seekAgainIfNoPicture()).
    void tsSkipIntoSoundPastThePictureShowsTheLastPicture_data()
    {
        QTest::addColumn<double>("from");
        QTest::addColumn<double>("target");
        QTest::addColumn<bool>("right");   // Right, 5 s on; else the bar
        // From 0: from the first picture, with no skip before (one that
        // lands late, a keyframe after its target, makes the player seek
        // from further back for the rest of the file).
        QTest::newRow("the bar past the last picture") << 0.0 << 10.4 << false;
        QTest::newRow("the bar to the last picture") << 0.0 << 9.98 << false;
        QTest::newRow("the bar into the sound alone") << 0.0 << 12.5 << false;
        QTest::newRow("the bar past the last keyframe") << 0.0 << 7.2 << false;
        QTest::newRow("Right into the sound alone") << 7.5 << 12.5 << true;
        // As the film opens (the way back after Undo, or a quick click):
        // before the player had seen a picture of it, it took the film for
        // one with none to miss, and the skip wasn't made again.
        QTest::newRow("as it opens, past the last keyframe") << -1.0 << 7.2 << false;
        QTest::newRow("as it opens, past the last picture") << -1.0 << 10.4 << false;
    }

    void tsSkipIntoSoundPastThePictureShowsTheLastPicture()
    {
        QFETCH(double, from);
        QFETCH(double, target);
        QFETCH(bool, right);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // Written long ago, as any finished recording: read by mpv's own
        // reader, not the app's stream for one still being written.
        const QString path = dir.filePath(QStringLiteral("ts_sound_past_picture.ts"));
        QVERIFY(QFile::copy(media("ts_sound_past_picture.ts"), path));
        {
            QFile old(path);
            QVERIFY(old.open(QIODevice::ReadWrite));
            QVERIFY(old.setFileTime(QDateTime::currentDateTime().addSecs(-3600), QFileDevice::FileModificationTime));
        }
        QVERIFY(localstreams::routeFor(path).url.isEmpty());
        // The film at the target, decoded from the file's start (past its
        // last picture: that one), and where the skip starts.
        const bool asItOpens = from < 0;
        const std::vector<Picture> film = picturesFromTheStart(path, {target, std::max(0.0, from)});
        QCOMPARE(film.size(), size_t(2));
        QVERIFY2(pictureDifference(film[0], film[1]) > 5.0, "the pictures before and after the skip look alike");

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
        if (asItOpens)
            connect(&player, &MpvPlayer::fileLoaded, this, [&] { player.seekTo(target, true); });
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.duration() > 12 && !restarted.isEmpty(), kTimeoutMs);
        if (from > 0) {
            player.seekTo(from, true);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        }
        if (!asItOpens) {
            const double before = pictureDifference(shownPicture(player.handle()), film[1]);
            QVERIFY2(before >= 0 && before < 2.0, qPrintable(QStringLiteral("at %1 s the picture is %2 from the film's")
                                                                 .arg(from)
                                                                 .arg(before)));
        }

        if (right)
            player.seekRelative(5, true);
        else if (!asItOpens)
            player.seekTo(target, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        // The clock reads the place asked for, the sound's...
        const double at = player.getMpvProperty(QStringLiteral("time-pos")).toDouble();
        QVERIFY2(std::abs(at - target) < 0.05 && std::abs(player.shownPosition() - target) < 0.05,
                 qPrintable(QStringLiteral("asked %1, mpv at %2, %3 shown").arg(target).arg(at).arg(player.shownPosition())));
        // ...and the picture is the film's there, not the one from before.
        const Picture shown = shownPicture(player.handle());
        const double off = pictureDifference(shown, film[0]);
        QVERIFY2(off >= 0 && off < 2.0,
                 qPrintable(QStringLiteral("the picture is %1 from the film's at %2 s (%3 from the one before the skip)")
                                .arg(off)
                                .arg(target)
                                .arg(pictureDifference(shown, film[1]))));
        QVERIFY(player.isPaused());
    }

    // Speex in Ogg (.spx; MpvPlayer.cpp, kOggSpeexOffset): FFmpeg's list
    // of places in such a file pairs the start of each page it has read
    // with the times of the page's later packets too, so a skip into what
    // it has read started at a page and counted on from a later time. The
    // sound then played from up to a page before the place asked for.
    // Pages as speexenc writes them at its lowest bitrate: 10.2 s with two
    // frames to a packet, where a skip to 17 s played from 10.2 s and one
    // to 21.5 s from 20.4 s, and with a head start of 2 or 6 s the skip to
    // 21.5 s landed at 13.3 and 17.3 s, clock and all; and 15.2 s with five
    // frames to a packet, the longest it writes (its pages end at about
    // 4 KB), where with a head start of 11 s the skip to 28 s started in
    // the second page, mis-timed, and landed at 26.2 s, clock and all.
    // mpv reads the whole song ahead first, as it reads a stretch ahead
    // while playing; then each skip, its sound written to a file (mpv's
    // ao=pcm), as fast as mpv decodes: from the target to the end, all of
    // it and no more. (The lowest bitrate is noise shaped like speech, so
    // its length is the measure, not its tones.) The last row's skip is made
    // with the answer on the file's format held back, as on a busy computer
    // (oggFlacSkipLandsWhereTheClockSays()): it waits for it.
    void oggSpeexSkipLandsWhereTheClockSays_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<double>("seconds");
        QTest::addColumn<QList<double>>("targets");
        QTest::addColumn<bool>("held");
        QTest::newRow("10.2 s pages") << QStringLiteral("steps_24s.spx") << 24.0 << QList<double>{17.0, 21.5} << false;
        QTest::newRow("15.2 s pages") << QStringLiteral("steps_32s.spx") << 32.0 << QList<double>{28.0} << false;
        QTest::newRow("10.2 s pages, format held") << QStringLiteral("steps_24s.spx") << 24.0 << QList<double>{21.5}
                                                    << true;
    }

    void oggSpeexSkipLandsWhereTheClockSays()
    {
        QFETCH(QString, file);
        QFETCH(double, seconds);
        QFETCH(QList<double>, targets);
        QFETCH(bool, held);
        const QString song = media(file.toUtf8().constData());
        for (const double target : targets) {
            QTemporaryDir dir;
            QVERIFY(dir.isValid());
            const QString out = dir.filePath(QStringLiteral("heard.raw"));
            MpvPlayer player(MpvPlayer::Mode::Headless);
            showLog(player);
            // gapless-audio=no, as in imaAdpcmSkipLandsWhereTheClockSays().
            for (const auto &[name, value] : {std::pair{"ao", "pcm"}, {"ao-pcm-file", nullptr},
                                              {"ao-pcm-waveheader", "no"}, {"audio-format", "s16"},
                                              {"audio-channels", "mono"}, {"audio-samplerate", "8000"},
                                              {"gapless-audio", "no"}, {"demuxer-readahead-secs", "60"}}) {
                const QByteArray v = value ? QByteArray(value) : out.toUtf8();
                QVERIFY2(mpv_set_option_string(player.handle(), name, v.constData()) >= 0, name);
            }
            QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
            QSignalSpy ended(&player, &MpvPlayer::endOfFile);
            QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
            mpvtesthooks::holdFormatAnswer(player, held);
            player.setHoldAtEnd(true);
            player.pause();
            player.load(song);
            QVERIFY(loaded.wait(kTimeoutMs));
            QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - seconds) < 0.05 && !restarted.isEmpty(),
                                      qPrintable(QString::number(player.duration())), kTimeoutMs);
            const double length = player.duration();
            // The whole song read before the skip.
            QTRY_VERIFY_WITH_TIMEOUT(player.getMpvProperty(QStringLiteral("demuxer-cache-state"))
                                         .toMap()
                                         .value(QStringLiteral("eof"))
                                         .toBool(),
                                     kTimeoutMs);
            if (held)
                QTRY_VERIFY_WITH_TIMEOUT(mpvtesthooks::formatAnswerHeld(player), kTimeoutMs);
            player.seek(target);
            if (held) {
                QTest::qWait(100);
                QVERIFY(player.isSeeking());
                mpvtesthooks::holdFormatAnswer(player, false);
            }
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            QVERIFY2(std::abs(player.position() - target) < 0.05,
                     qPrintable(QStringLiteral("skipped to %1 s, the clock reads %2 s").arg(target).arg(player.position())));
            player.setHoldAtEnd(false);
            player.play();
            QVERIFY(ended.wait(kTimeoutMs));
            QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);

            // From the target to the end: sound from before the target
            // makes it longer.
            const auto seconds = [&] { return QFileInfo(out).size() / 2 / 8000.0; };
            const double left = length - target;
            QTRY_VERIFY2_WITH_TIMEOUT(std::abs(seconds() - left) < 0.1,
                                      qPrintable(QStringLiteral("skipped to %1 s, heard %2 s, not %3")
                                                     .arg(target).arg(seconds()).arg(left)),
                                      3000);
        }
    }

    // An IMA ADPCM WAV (dictaphones) whose header says 16000 bytes a second
    // where its blocks make 4055, as FFmpeg writes them: FFmpeg's reader
    // seeks by that figure, so a skip to 1 s of 6 read from 3.9 s while the
    // clock showed 1 s, and the file ended 2 s later. (A skip whose byte
    // lands past the end is no test: mpv then starts from the beginning and
    // gets there.) The app reads it through a stream that puts the figure
    // right (WavHeaderFix.h). The sound goes to a file (mpv's ao=pcm), as
    // fast as mpv decodes: after the skip it must be the last 5 s, each
    // second's tone in place.
    void imaAdpcmSkipLandsWhereTheClockSays()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString wav = dir.filePath(QStringLiteral("dictaphone.wav"));
        const QString out = dir.filePath(QStringLiteral("heard.raw"));
        QVERIFY(writeImaAdpcmWav(wav, 6, 16000));

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        // gapless-audio=no: after the skip all 5 s left fit in ao=pcm's
        // buffer while paused. The newer mpv of the Windows and Mac builds
        // (0.42) then counts the sound as ended at once under the default
        // gapless-audio, also for a file writer like ao=pcm (mpv 0.37 made
        // an exception for it), so taking the hold off below could end the
        // file before play() started the writer, and the 5 s were never
        // written ("heard 0 s", about 1 run in 10 under load). With it off,
        // mpv waits for the writer on every version.
        for (const auto &[name, value] : {std::pair{"ao", "pcm"}, {"ao-pcm-file", nullptr},
                                          {"ao-pcm-waveheader", "no"}, {"audio-format", "s16"},
                                          {"audio-channels", "mono"}, {"audio-samplerate", "8000"},
                                          {"gapless-audio", "no"}}) {
            const QByteArray v = value ? QByteArray(value) : out.toUtf8();
            QVERIFY2(mpv_set_option_string(player.handle(), name, v.constData()) >= 0, name);
        }
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
        // ao=pcm writes as fast as mpv decodes, paused or not, so mpv may
        // finish this short file before the skip is sent (it did under
        // Wine): held at its end, it can still be skipped in.
        player.setHoldAtEnd(true);
        player.pause();
        player.load(wav);
        QVERIFY(loaded.wait(kTimeoutMs));
        QCOMPARE(loaded.first().first().toString(), wav);
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - 6.0) < 0.05 && !restarted.isEmpty(),
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        player.seek(1.0);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.position() - 1.0) < 0.05, qPrintable(QString::number(player.position())));
        player.setHoldAtEnd(false);
        player.play();
        QVERIFY(ended.wait(kTimeoutMs));
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        QCOMPARE(ended.first().at(1).toString(), wav);

        // From 1 s to the end: 5 s of sound (a 505-sample block is 0.06 s).
        // mpv's sound output may still be writing the last of it when the
        // file has ended.
        std::vector<qint16> heard;
        const auto seconds = [&] {
            QFile file(out);
            if (!file.open(QIODevice::ReadOnly))
                return 0.0;
            const QByteArray bytes = file.readAll();
            heard.resize(size_t(bytes.size() / 2));
            std::memcpy(heard.data(), bytes.constData(), heard.size() * 2);
            return heard.size() / 8000.0;
        };
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(seconds() - 5.0) < 0.1,
                                  qPrintable(QStringLiteral("heard %1 s").arg(heard.size() / 8000.0)), 3000);
        // Second 1's tone, then each next one's, changing a whole second in.
        for (const auto &[from, second] : {std::pair{0.05, 1}, {0.75, 1}, {1.05, 2}, {2.05, 3}, {3.75, 4},
                                           {4.75, 5}}) {
            const double tone = toneAt(heard, from, 0.2);
            QVERIFY2(std::abs(tone - stepTone(second)) < 30,
                     qPrintable(QStringLiteral("%1 s after the skip: %2 Hz, second %3 has %4 Hz")
                                    .arg(from).arg(tone).arg(second).arg(stepTone(second))));
        }
    }

    // Musepack SV8 (LocalStreams.h, isMusepackFileName()): FFmpeg's own seek
    // in it takes the second place in its seek table for the second packet
    // where it is the third (1.67 s each). A skip to 2 s landed at 3.67 s,
    // with the clock showing 2; one to 6 s first at 6.69 s (FFmpeg rounds
    // to the nearest packet), then, sought again from 2 s earlier, at
    // 7.67 s. mpv holds the file whole and finds the place among what it
    // holds. The sound goes to a file (mpv's ao=pcm), as fast as mpv
    // decodes: after the skip it must be the rest of the file, each
    // second's tone in place. And the length is the header's samples, 12 s,
    // not FFmpeg's whole packets, 11.70 s (countMusepackLength()).
    void musepackSkipLandsWhereTheClockSays()
    {
        const QString song = media("steps_12s.mpc");
        for (const double target : {2.0, 6.0}) {
            QTemporaryDir dir;
            QVERIFY(dir.isValid());
            const QString out = dir.filePath(QStringLiteral("heard.raw"));
            MpvPlayer player(MpvPlayer::Mode::Headless);
            showLog(player);
            // gapless-audio=no, as in imaAdpcmSkipLandsWhereTheClockSays().
            for (const auto &[name, value] : {std::pair{"ao", "pcm"}, {"ao-pcm-file", nullptr},
                                              {"ao-pcm-waveheader", "no"}, {"audio-format", "s16"},
                                              {"audio-channels", "mono"}, {"audio-samplerate", "8000"},
                                              {"gapless-audio", "no"}}) {
                const QByteArray v = value ? QByteArray(value) : out.toUtf8();
                QVERIFY2(mpv_set_option_string(player.handle(), name, v.constData()) >= 0, name);
            }
            QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
            QSignalSpy ended(&player, &MpvPlayer::endOfFile);
            QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
            player.setHoldAtEnd(true);
            player.pause();
            player.load(song);
            QVERIFY(loaded.wait(kTimeoutMs));
            QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - 12.0) < 0.01 && !restarted.isEmpty(),
                                      qPrintable(QString::number(player.duration())), kTimeoutMs);
            player.seek(target);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            QVERIFY2(std::abs(player.position() - target) < 0.05, qPrintable(QString::number(player.position())));
            player.setHoldAtEnd(false);
            player.play();
            QVERIFY(ended.wait(kTimeoutMs));
            QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);

            // From the target to the end: what FFmpeg decodes runs 0.016 s
            // past 12 s (the last frame's padding).
            std::vector<qint16> heard;
            const auto seconds = [&] {
                QFile file(out);
                if (!file.open(QIODevice::ReadOnly))
                    return 0.0;
                const QByteArray bytes = file.readAll();
                heard.resize(size_t(bytes.size() / 2));
                std::memcpy(heard.data(), bytes.constData(), heard.size() * 2);
                return heard.size() / 8000.0;
            };
            const double left = 12.016 - target;
            QTRY_VERIFY2_WITH_TIMEOUT(std::abs(seconds() - left) < 0.1,
                                      qPrintable(QStringLiteral("skipped to %1 s, heard %2 s, not %3")
                                                     .arg(target).arg(heard.size() / 8000.0).arg(left)),
                                      3000);
            // Each second's tone where the clock says it is, judged in its
            // middle (0.2 s from 0.1 s after the turn of a second).
            for (int second = int(target) + 1; second < 12; ++second) {
                const double from = second + 0.1 - target;
                const double tone = toneAt(heard, from, 0.2);
                QVERIFY2(std::abs(tone - stepTone(second)) < 30,
                         qPrintable(QStringLiteral("skipped to %1 s: %2 s after it, %3 Hz; second %4 has %5 Hz")
                                        .arg(target).arg(from).arg(tone).arg(second).arg(stepTone(second))));
            }
        }
    }

    // Musepack SV8 as FFmpeg's reader tells it, and its length from its
    // header (MediaLength.h, musepackSv8Length(); LocalStreams.h,
    // isMusepackFileName()).
    void musepackSv8IsHeldWholeAndTimedByItsHeader()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto write = [&](const QString &name, const QByteArray &bytes) {
            const QString path = dir.filePath(name);
            QFile f(path);
            if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size())
                return QString();
            return path;
        };
        // A chunk: its key, its size with the key and the size (7 bits a
        // byte, the top bit on all but the last), its data.
        const auto chunk = [](const char *key, const QByteArray &data) {
            const qint64 size = 2 + 1 + data.size();
            QByteArray c(key, 2);
            if (size < 128)
                c += char(size);
            else
                c += char(0x80 | ((size + 1) >> 7)) + QByteArray(1, char((size + 1) & 0x7F));
            return c + data;
        };
        // The stream header: CRC, version 8, the samples (529200, in 7-bit
        // bytes), the silence at the start (0), the rate's index (top 3
        // bits) and the channels and packet size (mono, 64 frames).
        const auto header = [&](int rateIndex) {
            return chunk("SH", QByteArray(4, '\0') + QByteArray::fromHex("08" "a0a630" "00")
                                   + char(rateIndex << 5) + char(0x03));
        };
        const QByteArray tags = chunk("RG", QByteArray(9, '\0')) + chunk("EI", QByteArray(4, '\0'));
        const QByteArray body = chunk("AP", QByteArray(300, '\x55')) + chunk("SE", {});
        const QByteArray song = "MPCK" + chunk("SO", QByteArray(1, '\x10')) + header(0) + tags + body;
        QCOMPARE(medialength::musepackSv8Length(write(QStringLiteral("song.mpc"), song)).value_or(-1), 12.0);
        // 48 kHz; after an ID3v2 tag (as FFmpeg skips one); the data file's.
        QCOMPARE(medialength::musepackSv8Length(write(QStringLiteral("song48.mpc"), "MPCK" + header(1) + body))
                     .value_or(-1),
                 529200.0 / 48000);
        const QByteArray id3 = QByteArray("ID3\x04\0\0\0\0\x01\x02", 10) + QByteArray(130, '\0');
        QCOMPARE(medialength::musepackSv8Length(write(QStringLiteral("tagged.mpc"), id3 + song)).value_or(-1), 12.0);
        QCOMPARE(medialength::musepackSv8Length(media("steps_12s.mpc")).value_or(-1), 12.0);
        // Read whole by mpv, as it is, under each of Musepack's names.
        for (const char *name : {"song.mpc", "SONG.MPP", "song.mp+"}) {
            const QString path = write(QString::fromLatin1(name), song);
            QVERIFY2(localstreams::isMusepackFileName(path), name);
            const localstreams::Route route = localstreams::routeFor(path);
            QVERIFY2(route.url.isEmpty(), name);
            QVERIFY2(route.readWhole, name);
            QVERIFY2(route.holdAll, name);
        }
        // Not SV8: SV7 ("MP+"), a rate FFmpeg doesn't know, no stream
        // header, no samples, not a chunk, a key that isn't two capital
        // letters before a good stream header, a chunk the most a size can
        // say long (2^63 - 1: added to its place, that would overflow), a
        // chunk of size 0 (the next would be at the same place), a size,
        // samples or silence count in more than the 9 bytes FFmpeg reads, a
        // stream header cut off in its samples or before its rate, an ID3v2
        // tag longer than the file, chunks after something else than "MPCK",
        // a size cut off by the end; played as they are.
        QByteArray noSamples = "MPCK" + chunk("SH", QByteArray(4, '\0') + QByteArray::fromHex("08" "00" "00" "00" "03"));
        const QByteArray tooBig = QByteArray::fromHex("ffffffffffffffff7f") + QByteArray(64, '\0');
        for (const auto &[name, bytes] :
             {std::pair{"sv7.mpc", QByteArray("MP+\x07", 4) + QByteArray(1020, '\x40')},
              {"rate.mpc", "MPCK" + header(4) + body}, {"noheader.mpc", "MPCK" + tags + body},
              {"nosamples.mpc", noSamples + body}, {"junk.mpc", QByteArray("MPCK\x01\x02\x03\x04", 8)},
              {"key.mpc", QByteArray("MPCK\x01\x02\x03", 7) + header(0) + body},
              {"lowkey.mpc", "MPCK" + chunk("so", QByteArray(1, '\x10')) + header(0) + body},
              {"huge.mpc", "MPCK" "AA" + tooBig}, {"hugelater.mpc", "MPCK" + tags + "AA" + tooBig},
              {"zero.mpc", "MPCK" "AA" + QByteArray(1, '\0') + header(0) + body},
              {"longsize.mpc", "MPCK" "AA" + QByteArray(9, '\x80') + char(12) + header(0) + body},
              {"longsilence.mpc", "MPCK" "SH" + QByteArray(1, char(23)) + QByteArray(4, '\0')
                                      + QByteArray::fromHex("08" "a0a630") + QByteArray(9, '\x80') + QByteArray(1, '\0')
                                      + QByteArray::fromHex("0003") + body},
              {"longsamples.mpc", "MPCK" "SH" + QByteArray(1, char(20)) + QByteArray(4, '\0') + QByteArray(1, '\x08')
                                      + QByteArray(9, '\x80') + QByteArray::fromHex("000003") + body},
              {"cutsamples.mpc", "MPCK" "SH" + QByteArray(1, char(14)) + QByteArray(4, '\0') + QByteArray::fromHex("08" "a0a6")},
              {"cutrate.mpc", "MPCK" "SH" + QByteArray(1, char(14)) + QByteArray(4, '\0') + QByteArray::fromHex("08" "a0a630" "00")},
              {"id3past.mpc", QByteArray("ID3\x04\0\0\0\0\x7f\x7f", 10) + song},
              {"magic.mpc", "MPCJ" + header(0) + body}, {"cutsize.mpc", "MPCK" + tags + "AA\x80"},
              {"short.mpc", QByteArray("MPCK")}}) {
            const QString path = write(QString::fromLatin1(name), bytes);
            QVERIFY2(!medialength::musepackSv8Length(path), name);
            QVERIFY2(!localstreams::routeFor(path).readWhole, name);
        }
        // Under another name it is not looked at.
        const QString renamed = write(QStringLiteral("song.raw"), song);
        QVERIFY(!localstreams::isMusepackFileName(renamed));
        QVERIFY(!localstreams::routeFor(renamed).readWhole);
    }

    // FLAC in Ogg (.oga; MpvPlayer.cpp, kOggFlacOffset): FFmpeg's list of
    // places in such a file pairs the start of each page it has read with
    // the times of the page's later packets too, so a skip into what it has
    // read started at a page and counted on from a later time. The sound
    // then played from up to a page (1 s as FFmpeg writes them) before the
    // place asked for, while the clock showed that place: a skip to 2.9 s
    // played from 2.04 s, one to 5.7 s from 5.05 s. mpv reads the whole
    // song ahead first, as it reads a stretch ahead while playing; then
    // each skip, its sound written to a file (mpv's ao=pcm), as fast as mpv
    // decodes: every second's tone must be where the clock says. That mpv
    // reads FLAC in Ogg the player learns from its answers on the file's
    // tracks and format; on a busy computer mpv had read the whole song
    // before they came, and a skip made then played from 5.05 s again (1 run
    // in 5 with 24 at once on 4 cores). The last skip is made with the
    // format's answer held back: it waits for it (MpvPlayer::seekTo()).
    void oggFlacSkipLandsWhereTheClockSays()
    {
        const QString song = media("steps_8s.oga");
        for (const auto &[target, held] : {std::pair{2.9, false}, {5.7, false}, {5.7, true}}) {
            QTemporaryDir dir;
            QVERIFY(dir.isValid());
            const QString out = dir.filePath(QStringLiteral("heard.raw"));
            MpvPlayer player(MpvPlayer::Mode::Headless);
            showLog(player);
            // gapless-audio=no, as in imaAdpcmSkipLandsWhereTheClockSays().
            for (const auto &[name, value] : {std::pair{"ao", "pcm"}, {"ao-pcm-file", nullptr},
                                              {"ao-pcm-waveheader", "no"}, {"audio-format", "s16"},
                                              {"audio-channels", "mono"}, {"audio-samplerate", "8000"},
                                              {"gapless-audio", "no"}, {"demuxer-readahead-secs", "20"}}) {
                const QByteArray v = value ? QByteArray(value) : out.toUtf8();
                QVERIFY2(mpv_set_option_string(player.handle(), name, v.constData()) >= 0, name);
            }
            QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
            QSignalSpy ended(&player, &MpvPlayer::endOfFile);
            QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
            mpvtesthooks::holdFormatAnswer(player, held);
            player.setHoldAtEnd(true);
            player.pause();
            player.load(song);
            QVERIFY(loaded.wait(kTimeoutMs));
            QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - 8.0) < 0.01 && !restarted.isEmpty(),
                                      qPrintable(QString::number(player.duration())), kTimeoutMs);
            // The whole song read before the skip.
            QTRY_VERIFY_WITH_TIMEOUT(player.getMpvProperty(QStringLiteral("demuxer-cache-state"))
                                         .toMap()
                                         .value(QStringLiteral("eof"))
                                         .toBool(),
                                     kTimeoutMs);
            if (held)
                QTRY_VERIFY_WITH_TIMEOUT(mpvtesthooks::formatAnswerHeld(player), kTimeoutMs);
            player.seek(target);
            if (held) {
                QTest::qWait(100);
                QVERIFY(player.isSeeking());
                mpvtesthooks::holdFormatAnswer(player, false);
            }
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            QVERIFY2(std::abs(player.position() - target) < 0.05, qPrintable(QString::number(player.position())));
            player.setHoldAtEnd(false);
            player.play();
            QVERIFY(ended.wait(kTimeoutMs));
            QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);

            // From the target to the end, all of it: sound from before the
            // target makes it longer.
            std::vector<qint16> heard;
            const auto seconds = [&] {
                QFile file(out);
                if (!file.open(QIODevice::ReadOnly))
                    return 0.0;
                const QByteArray bytes = file.readAll();
                heard.resize(size_t(bytes.size() / 2));
                std::memcpy(heard.data(), bytes.constData(), heard.size() * 2);
                return heard.size() / 8000.0;
            };
            const double left = 8.0 - target;
            const QString skip = QStringLiteral("skipped to %1 s%2").arg(target).arg(held ? " (format held)" : "");
            QTRY_VERIFY2_WITH_TIMEOUT(std::abs(seconds() - left) < 0.05,
                                      qPrintable(QStringLiteral("%1, heard %2 s, not %3")
                                                     .arg(skip).arg(heard.size() / 8000.0).arg(left)),
                                      3000);
            // Each second's tone where the clock says it is, judged in its
            // middle (0.2 s from 0.1 s after the turn of a second), and the
            // tone of the second skipped into, from the target on.
            const double first = toneAt(heard, 0.0, std::ceil(target) - target - 0.02);
            QVERIFY2(std::abs(first - stepTone(int(target))) < 40,
                     qPrintable(QStringLiteral("%1: %2 Hz at once; second %3 has %4 Hz")
                                    .arg(skip).arg(first).arg(int(target)).arg(stepTone(int(target)))));
            for (int second = int(target) + 1; second < 8; ++second) {
                const double from = second + 0.1 - target;
                const double tone = toneAt(heard, from, 0.2);
                QVERIFY2(std::abs(tone - stepTone(second)) < 30,
                         qPrintable(QStringLiteral("%1: %2 s after it, %3 Hz; second %4 has %5 Hz")
                                        .arg(skip).arg(from).arg(tone).arg(second).arg(stepTone(second))));
            }
        }
    }

    // Which WAV headers are put right: only IMA and Microsoft ADPCM whose
    // bytes-per-second figure is more than 2% off what their blocks make.
    void wavHeaderFixOnlyForWrongAdpcmHeaders()
    {
        // fmt chunk: tag, channels, rate, stated bytes/s, block, bits,
        // extension (samples per block); a LIST chunk before it.
        const auto wav = [](quint16 tag, quint16 channels, quint32 rate, quint32 stated, quint16 block,
                            quint16 bits, int perBlock) {
            QByteArray d;
            auto u32 = [&](quint32 v) { for (int i = 0; i < 4; ++i) d.append(char((v >> (8 * i)) & 0xff)); };
            auto u16 = [&](quint16 v) { d.append(char(v & 0xff)); d.append(char(v >> 8)); };
            d.append("RIFF");
            u32(0);
            d.append("WAVELIST");
            u32(5);
            d.append("INFOx");
            d.append('\0');   // pad to even
            d.append("fmt ");
            u32(perBlock >= 0 ? 20 : 16);
            u16(tag); u16(channels); u32(rate); u32(stated); u16(block); u16(bits);
            if (perBlock >= 0) { u16(2); u16(quint16(perBlock)); }
            d.append("data");
            u32(4);
            d.append("\0\0\0\0", 4);
            return d;
        };
        const auto fixOf = [](QByteArray bytes) {
            QBuffer buffer(&bytes);
            buffer.open(QIODevice::ReadOnly);
            const qint64 at = std::min<qint64>(7, bytes.size());
            buffer.seek(at);
            const wavfix::Fix fix = wavfix::check(buffer);
            [&] { QCOMPARE(buffer.pos(), at); }();   // left where it was
            return fix;
        };
        constexpr qint64 field = 12 + 8 + 6 + 8 + 8;   // RIFF+WAVE, LIST, fmt header, 8 bytes in
        // FFmpeg's IMA ADPCM, 22.05 kHz mono, 1024-byte blocks: 11063.
        wavfix::Fix fix = fixOf(wav(0x11, 1, 22050, 16000, 1024, 4, 2041));
        QCOMPARE(fix.offset, field);
        QCOMPARE(fix.stated, 16000u);
        QCOMPARE(fix.right, 11063u);
        // The same without the extension: worked out from the block size.
        QCOMPARE(fixOf(wav(0x11, 1, 22050, 16000, 1024, 4, -1)).right, 11063u);
        // FFmpeg's Microsoft ADPCM, 8 kHz mono, 1024-byte blocks of 2036.
        QCOMPARE(fixOf(wav(0x02, 1, 8000, 16000, 1024, 4, 2036)).right, 4024u);
        // Stereo IMA ADPCM (512-byte blocks of 505 samples): 44.1 kHz.
        QCOMPARE(fixOf(wav(0x11, 2, 44100, 16000, 512, 4, 505)).right, 44711u);
        // Right already (sox writes 11178), or within 2%: left alone.
        QVERIFY(!fixOf(wav(0x11, 1, 22050, 11178, 256, 4, 505)).needed());
        QVERIFY(!fixOf(wav(0x11, 1, 22050, 11300, 256, 4, 505)).needed());
        // Other codecs (PCM, MP3), a layout the extension contradicts, a
        // bit depth not 4, nonsense: left alone.
        QVERIFY(!fixOf(wav(0x01, 1, 8000, 1000, 2, 16, -1)).needed());
        QVERIFY(!fixOf(wav(0x55, 1, 8000, 16000, 1, 0, -1)).needed());
        QVERIFY(!fixOf(wav(0x11, 1, 22050, 16000, 1024, 4, 2000)).needed());
        QVERIFY(!fixOf(wav(0x11, 1, 22050, 16000, 1024, 3, 2041)).needed());
        QVERIFY(!fixOf(wav(0x11, 0, 22050, 16000, 1024, 4, 2041)).needed());
        QVERIFY(!fixOf(wav(0x11, 1, 22050, 16000, 4, 4, -1)).needed());
        QVERIFY(!fixOf(QByteArray("RIFF\0\0\0\0WAVE", 12)).needed());
        QVERIFY(!fixOf(QByteArray("not a wav file at all")).needed());
        QVERIFY(!fixOf(QByteArray()).needed());
        // A WAV cut short inside its format chunk.
        QVERIFY(!fixOf(wav(0x11, 1, 22050, 16000, 1024, 4, 2041).left(40)).needed());
        QVERIFY(wavfix::isWavFileName(QStringLiteral("/a/MEMO0001.WAV")));
        QVERIFY(wavfix::isWavFileName(QStringLiteral("b.wave")));
        QVERIFY(!wavfix::isWavFileName(QStringLiteral("c.mp3")));
    }

    // Where a DSS file's sound ends, as its block headers state its last
    // frame (DssEnd.h): the end of that frame, wherever the file goes on
    // past it, in zeros as Olympus' software pads it or in 0xFF, or in
    // blocks that state no frame; no cut where the file ends there, is cut
    // short, or is not SP or LP dictation.
    void dssSoundEndIsItsLastStatedFrame()
    {
        const auto endOf = [](QByteArray bytes) {
            QBuffer buffer(&bytes);
            buffer.open(QIODevice::ReadOnly);
            const qint64 at = std::min<qint64>(7, bytes.size());
            buffer.seek(at);
            const qint64 end = dssend::soundEnd(buffer);
            return buffer.pos() == at ? end : -2;   // the position is left where it was
        };
        qint64 end = 0;
        // SP, 126 frames, the last block filled with zeros: 5166 bytes of
        // frames, so it ends 106 bytes into its 11th block, as the format
        // sample did before it was padded.
        const QByteArray sp = dssFile(dssend::kCodecSp, 126, 0, true, 0, &end);
        QCOMPARE(sp.size(), 1024 + 11 * 512);
        QCOMPARE(end, qint64(1024 + 10 * 512 + 6 + 106));
        QCOMPARE(endOf(sp), end);
        QCOMPARE(endOf(dssFile(dssend::kCodecSp, 126, 0, false)), qint64(-1));   // it ends there
        QCOMPARE(endOf(sp.left(int(end) - 1)), qint64(-1));                     // cut short
        // 124 frames end 488 bytes into the 10th block (5084 = 10 x 506 +
        // 24); the last frame is the second of a pair, swapped: 40 bytes.
        // Two blocks stating no frame after it.
        const QByteArray trailing = dssFile(dssend::kCodecSp, 124, 0, true, 2, &end);
        QCOMPARE(endOf(trailing), end);
        // A frame that ends right at a block's end ends before the next
        // block's header: 506 x 41 bytes, 22 blocks of frames, 506 frames.
        const QByteArray atBlockEnd = dssFile(dssend::kCodecSp, 506, 0, true, 1, &end);
        QCOMPARE(end, qint64(1024 + 41 * 512));
        QCOMPARE(endOf(atBlockEnd), end);
        // The last block in the pause form: 0 in byte 2, its count in byte 5.
        QByteArray paused = sp;
        paused[1024 + 10 * 512 + 5] = paused[1024 + 10 * 512 + 2];
        paused[1024 + 10 * 512 + 2] = 0;
        QCOMPARE(endOf(paused), qint64(1024 + 10 * 512 + 6 + 106));
        // LP: zeros, as Olympus pads it, and 0xFF, as other files do.
        const QByteArray lp = dssFile(dssend::kCodecLp, 150, 0, true, 0, &end);
        QCOMPARE(endOf(lp), end);
        QCOMPARE(endOf(dssFile(dssend::kCodecLp, 150, '\xff', true, 3)), end);
        QCOMPARE(endOf(dssFile(dssend::kCodecLp, 150, 0, false)), qint64(-1));
        // Not dictation it can follow: another codec (1, variable rate SP,
        // which FFmpeg 8.0 doesn't play), another version, another format.
        QByteArray other = sp;
        other[0x2A4] = 1;
        QCOMPARE(endOf(other), qint64(-1));
        other = sp;
        other[0] = 4;
        QCOMPARE(endOf(other), qint64(-1));
        QCOMPARE(endOf(QByteArray("RIFF\0\0\0\0WAVE", 12)), qint64(-1));
        QCOMPARE(endOf(QByteArray()), qint64(-1));
        QCOMPARE(endOf(sp.left(1024)), qint64(-1));          // a header alone
        QCOMPARE(endOf(QByteArray(sp.left(1024)) + QByteArray(2048, '\0')), qint64(-1));   // no frame stated
        QVERIFY(dssend::isDssFileName(QStringLiteral("/rec/DS400012.DSS")));
        QVERIFY(dssend::isDssFileName(QStringLiteral("memo.dss")));
        QVERIFY(!dssend::isDssFileName(QStringLiteral("memo.ds2")));
    }

    // An SP recording paused, resumed or edited on the recorder starts its
    // frames afresh at the block where it resumes, as that block's header
    // states (DssEnd.h). FFmpeg 8.0 and older read straight on, out of step
    // from there; reframed() writes the same frames again as one unbroken
    // recording, which they read right: byte for byte what the recorder
    // writes without the pause, ending at the last frame. Files whose
    // frames FFmpeg 8.0 reads right anyway, LP and files it can't follow
    // are left alone.
    void dssPausedSpIsReframedAsOneRecording()
    {
        const auto reframe = [](QByteArray bytes) {
            QBuffer buffer(&bytes);
            buffer.open(QIODevice::ReadOnly);
            const qint64 at = std::min<qint64>(5, bytes.size());
            buffer.seek(at);
            const QByteArray out = dssend::reframed(buffer);
            return buffer.pos() == at ? out : QByteArray("moved");   // the position is left where it was
        };
        const QByteArray head = dssSpHead();
        // The frames run on unbroken, as the recorder writes them, ending at
        // the last frame: what FFmpeg 8.0 reads right.
        const auto unbroken = [&](const QList<QByteArray> &frames) { return head + dssSpBlocks(frames, false, false); };
        const QList<QByteArray> before = dssSpFrames(61), after = dssSpFrames(65, 61);
        const QByteArray expected = unbroken(before + after);

        // Paused after an odd number of frames (the first after the pause
        // then starts a pair, unswapped, where unbroken it would be the second
        // of one), and after an even one; the block it paused in in the
        // pause form, or not.
        QCOMPARE(reframe(head + dssSpBlocks(before, true) + dssSpBlocks(after)), expected);
        QCOMPARE(reframe(head + dssSpBlocks(before) + dssSpBlocks(after)), expected);
        const QList<QByteArray> before62 = dssSpFrames(62), after64 = dssSpFrames(64, 62);
        QCOMPARE(reframe(head + dssSpBlocks(before62, true) + dssSpBlocks(after64)),
                 unbroken(before62 + after64));
        // Two pauses, the last stretch shorter than a block, its block cut
        // where the recording ends; and a block stating no frame between.
        const QList<QByteArray> a = dssSpFrames(30), b = dssSpFrames(25, 30), c = dssSpFrames(5, 55);
        QCOMPARE(reframe(head + dssSpBlocks(a) + QByteArray(512, '\0') + dssSpBlocks(b, true)
                         + dssSpBlocks(c, false, false)),
                 unbroken(a + b + c));
        // A block in the middle that states fewer frames than it holds (an
        // edit cut the rest): the frames it states, then on from the next
        // block's header.
        QByteArray cut = head + dssSpBlocks(before) + dssSpBlocks(after);
        // before: 61 frames, 2501 bytes: 5 blocks, the 5th stating 11
        // (frames 50 to 60). Say 9: frames 59 and 60 are cut.
        QCOMPARE(int(cut[1024 + 4 * 512 + 2]), 11);
        cut[1024 + 4 * 512 + 2] = 9;
        QCOMPARE(reframe(cut), unbroken(before.mid(0, 59) + after));
        // A file cut out of a longer recording: it starts mid-frame, its
        // first block's header says where the first whole frame starts.
        const QByteArray whole = head + dssSpBlocks(dssSpFrames(126));
        const QByteArray tail = head + whole.mid(1024 + 512);
        // The second block's first frame is frame 13, read from 534 (82 x 6
        // + 42), swapped: its first byte, 2 bytes before that, is in the
        // block too. Frame 12 started in the block left out.
        QCOMPARE(reframe(tail), unbroken(dssSpFrames(126).mid(13)));
        // Cut right where a swapped frame is read from (frame 1, 42 bytes
        // in): its first byte, 2 bytes before, is not in the file, so FFmpeg's
        // newer reader leaves it out, and so does reframed().
        QCOMPARE(reframe(head + dssSpBlocks(dssSpFrames(126), false, true, 42)),
                 unbroken(dssSpFrames(126).mid(2)));

        // Left alone: an unbroken recording, padded or not (soundEnd() cuts
        // the padding), LP, another codec, not DSS, no frame stated.
        QVERIFY(reframe(whole).isEmpty());
        QVERIFY(reframe(expected).isEmpty());
        QByteArray other = head + dssSpBlocks(before) + dssSpBlocks(after);
        other[0x2A4] = char(dssend::kCodecLp);
        QVERIFY(reframe(other).isEmpty());
        other[0x2A4] = 1;
        QVERIFY(reframe(other).isEmpty());
        other[0x2A4] = 0;
        other[0] = 4;
        QVERIFY(reframe(other).isEmpty());
        QVERIFY(reframe(QByteArray()).isEmpty());
        QVERIFY(reframe(head).isEmpty());
        QVERIFY(reframe(head + QByteArray(2048, '\0')).isEmpty());
        // A paused recording that ends right at its last frame has no end to
        // cut, but is still served rewritten.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("DS0001.DSS"));
        {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(head + dssSpBlocks(before) + dssSpBlocks(after, false, false));
        }
        QCOMPARE(dssend::soundEndOfFile(path), qint64(-1));
        QVERIFY(dssend::needsStream(path));
        {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(expected);
        }
        QVERIFY(!dssend::needsStream(path));   // unbroken, and no padding: served as it is
        // Headers that state far more frames than the file holds (255 in
        // every block): no recording; left as it is, not held in memory.
        QByteArray overstated = head + dssSpBlocks(before) + dssSpBlocks(after);
        for (qsizetype at = 1024; at < overstated.size(); at += 512)
            overstated[at + 2] = char(255);
        QVERIFY(reframe(overstated).isEmpty());
        // A paused recording whose last frame runs past the file's end: the
        // sound ends with the frame before.
        const QByteArray short_ = head + dssSpBlocks(before) + dssSpBlocks(after, false, false);
        QCOMPARE(reframe(short_.left(short_.size() - 3)), unbroken(before + after.mid(0, 64)));
    }

    // A dictation paused after its 61st frame, as a recorder writes it
    // (tests/data/dictation_sp_paused.dss), plays through the app's player
    // sample for sample as the same frames recorded without the pause
    // (dictation_sp_unbroken.dss), on every FFmpeg (DssEnd.h). FFmpeg 8.0
    // and 6.1 alone read it out of step after the pause: noise that
    // correlates 0.015 with the sound, at full scale.
    void aPausedDictationPlaysOnAfterThePause()
    {
        const auto heard = [&](const char *name, std::vector<qint16> &pcm) {
            QTemporaryDir dir;
            QVERIFY(dir.isValid());
            const QString out = dir.filePath(QStringLiteral("heard.raw"));
            const QString path = media(name);
            MpvPlayer player(MpvPlayer::Mode::Headless);
            showLog(player);
            for (const auto &[option, value] : {std::pair{"ao", "pcm"}, {"ao-pcm-file", nullptr},
                                                {"ao-pcm-waveheader", "no"}, {"audio-format", "s16"},
                                                {"audio-channels", "mono"}, {"gapless-audio", "no"}}) {
                const QByteArray v = value ? QByteArray(value) : out.toUtf8();
                QVERIFY2(mpv_set_option_string(player.handle(), option, v.constData()) >= 0, option);
            }
            QSignalSpy ended(&player, &MpvPlayer::endOfFile);
            player.load(path);
            QVERIFY2(ended.wait(kTimeoutMs), name);
            QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
            // Its 126 frames, within a frame: mpv's sound output may still be
            // writing the last of them when the file has ended.
            constexpr size_t kSamples = 126 * 264;
            const auto samples = [&] {
                QFile file(out);
                if (!file.open(QIODevice::ReadOnly))
                    return size_t(0);
                const QByteArray bytes = file.readAll();
                pcm.resize(size_t(bytes.size() / 2));
                std::memcpy(pcm.data(), bytes.constData(), pcm.size() * 2);
                return pcm.size();
            };
            QTRY_VERIFY2_WITH_TIMEOUT(samples() + 264 > kSamples && samples() < kSamples + 264,
                                      qPrintable(QStringLiteral("%1: heard %2 samples, its frames hold %3")
                                                     .arg(QLatin1String(name)).arg(pcm.size()).arg(kSamples)),
                                      3000);
        };
        // The paused one is rewritten; the other only cut at its last frame.
        for (const auto &[name, rewritten] : {std::pair{"dictation_sp_paused.dss", true},
                                              {"dictation_sp_unbroken.dss", false}}) {
            QFile file(media(name));
            QVERIFY(file.open(QIODevice::ReadOnly));
            QCOMPARE(!dssend::reframed(file).isEmpty(), rewritten);
            QVERIFY2(dssend::needsStream(media(name)), name);
        }
        std::vector<qint16> unbroken, paused;
        heard("dictation_sp_unbroken.dss", unbroken);
        if (QTest::currentTestFailed())
            return;
        heard("dictation_sp_paused.dss", paused);
        if (QTest::currentTestFailed())
            return;
        // Sample for sample, up to the last frame (whose last samples the
        // sound output may not have written yet).
        const size_t compared = 125 * 264;
        QVERIFY(unbroken.size() >= compared && paused.size() >= compared);
        size_t differ = 0, first = compared;
        int peak = 0;
        for (size_t i = 0; i < compared; ++i) {
            if (unbroken[i] != paused[i] && differ++ == 0)
                first = i;
            peak = std::max(peak, std::abs(int(paused[i])));
        }
        QVERIFY2(differ == 0, qPrintable(QStringLiteral("%1 of %2 samples differ from the recording without the "
                                                        "pause, from frame %3 (the pause is after frame 61)")
                                             .arg(differ)
                                             .arg(compared)
                                             .arg(first / 264 + 1)));
        // Its sound peaks at -15.5 dB; read out of step, at full scale.
        QVERIFY2(20 * std::log10(std::max(peak, 1) / 32768.0) < -14.0, qPrintable(QString::number(peak)));
    }

    // Olympus dictation as recorders write it, its last block filled with
    // zeros past the last frame (tests/data: dictation_sp.dss in SP mode,
    // 126 frames; dictation_lp.dss in LP mode). FFmpeg 8.0 and older read
    // those zeros as more frames: in SP a burst at full scale at the end of
    // every file (3.20 s of sound peaking at 0.0 dB, for 3.02 s at -12.7 dB,
    // on FFmpeg 6.1 and 8.0.1), in LP 0.15 s of near silence. Through the
    // app's player each ends at its last frame, on every FFmpeg
    // (DssEnd.h). The sound goes to a file (mpv's ao=pcm), as fast as mpv
    // decodes, and all of it is measured.
    void aDictationEndsAtItsLastFrame()
    {
        struct Case {
            const char *file;
            size_t samples;    // its frames': 126 x 264 in SP, 100 x 240 in LP
            int frame;         // samples a frame
            double peakDb;     // as the frames decode
        };
        for (const Case &c : {Case{"dictation_sp.dss", 126 * 264, 264, -12.7},
                              Case{"dictation_lp.dss", 100 * 240, 240, -16.7}}) {
            QTemporaryDir dir;
            QVERIFY(dir.isValid());
            const QString out = dir.filePath(QStringLiteral("heard.raw"));
            const QString path = media(c.file);
            QVERIFY2(dssend::soundEndOfFile(path) > 0, c.file);   // padded, as recorders write it

            MpvPlayer player(MpvPlayer::Mode::Headless);
            showLog(player);
            // At its own rate (FFmpeg 8.0 says 11025 Hz for SP, newer 11000),
            // unresampled: each sample heard is one the decoder gave.
            for (const auto &[name, value] : {std::pair{"ao", "pcm"}, {"ao-pcm-file", nullptr},
                                              {"ao-pcm-waveheader", "no"}, {"audio-format", "s16"},
                                              {"audio-channels", "mono"}, {"gapless-audio", "no"}}) {
                const QByteArray v = value ? QByteArray(value) : out.toUtf8();
                QVERIFY2(mpv_set_option_string(player.handle(), name, v.constData()) >= 0, name);
            }
            QSignalSpy ended(&player, &MpvPlayer::endOfFile);
            player.load(path);
            QVERIFY2(ended.wait(kTimeoutMs), c.file);
            QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
            QCOMPARE(ended.first().at(1).toString(), path);

            // mpv's sound output may still be writing the last of it when
            // the file has ended. Within a frame of the frames' samples: the
            // padding came to 9 more in SP, 5 in LP.
            std::vector<qint16> heard;
            const auto samples = [&] {
                QFile file(out);
                if (!file.open(QIODevice::ReadOnly))
                    return size_t(0);
                const QByteArray bytes = file.readAll();
                heard.resize(size_t(bytes.size() / 2));
                std::memcpy(heard.data(), bytes.constData(), heard.size() * 2);
                return heard.size();
            };
            QTRY_VERIFY2_WITH_TIMEOUT(samples() + c.frame > c.samples && samples() < c.samples + c.frame,
                                      qPrintable(QStringLiteral("%1: heard %2 samples, its frames hold %3")
                                                     .arg(QLatin1String(c.file)).arg(heard.size()).arg(c.samples)),
                                      3000);
            int peak = 0;
            for (qint16 v : heard)
                peak = std::max(peak, std::abs(int(v)));
            const double peakDb = 20 * std::log10(std::max(peak, 1) / 32768.0);
            QVERIFY2(std::abs(peakDb - c.peakDb) < 1.0,
                     qPrintable(QStringLiteral("%1: peaks at %2 dB, its frames at %3 dB")
                                    .arg(QLatin1String(c.file)).arg(peakDb, 0, 'f', 1).arg(c.peakDb)));
        }
    }

    // Olympus dictation keeps its time through a seek (DssEnd.h). FFmpeg up
    // to 8.0 stamps no time on a DSS file's frames: it counts them on from
    // the start, and after a seek it had nothing to count from, so no frame
    // had a time and mpv's clock stood still. In the window a click on the
    // seek bar past the second or so mpv had read ahead stopped there, at
    // the time clicked, with nothing heard (FFmpeg 6.1 and 8.0.1, SP and LP
    // alike). Read straight through and held whole, every DSS file (here an
    // hour of each, not padded) lands where each seek asks, paused and
    // playing, forward and back, and its sound goes on from there. A seek
    // as it starts (Undo's way back) waits until mpv has read that far,
    // though FFmpeg has estimated the whole length already: mpv, which reads
    // an hour in about 0.2 s, answered "Cannot seek in this stream", and the
    // seek was lost.
    void aDictationKeepsItsTimeThroughSeeks()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        struct Case {
            const char *name;
            int codec;
            int frames;   // a stretch whose frames end at a block's end, repeated
            int times;    // to make an hour: 264 samples a frame at 11025 Hz in SP, 240 at 8000 in LP
        };
        for (const Case &c : {Case{"sp.dss", dssend::kCodecSp, 506, 297}, Case{"lp.dss", dssend::kCodecLp, 44, 2727}}) {
            const QString path = dir.filePath(QLatin1String(c.name));
            QVERIFY(writeLongDss(path, c.codec, c.frames, c.times));
            QCOMPARE(dssend::soundEndOfFile(path), qint64(-1));   // nothing to cut: it goes through for its time
            const localstreams::Route route = localstreams::routeFor(path);
            QVERIFY2(dssend::isStreamUrl(route.url) && route.readWhole && route.holdAll, c.name);

            MpvPlayer player(MpvPlayer::Mode::Headless);
            showLog(player);
            player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
            QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
            // The time of the sound mpv is at: none once FFmpeg had lost it.
            const auto sound = [&] { return player.getMpvProperty(QStringLiteral("audio-pts")); };
            const auto at = [&](double target) {
                return sound().isValid() && std::abs(sound().toDouble() - target) < 0.15;
            };
            const auto where = [&](const char *when, double target) {
                return QStringLiteral("%1, %2: sound at '%3', not %4 s")
                    .arg(QLatin1String(c.name), QLatin1String(when), sound().toString())
                    .arg(target);
            };
            // As it starts, a seek far into it, as Undo's way back makes
            // one: mpv has read minutes of it (about 800 s on a cloud
            // computer), not that far.
            player.pause();
            player.load(path);
            QTRY_VERIFY_WITH_TIMEOUT(restarted.count() > 0, kTimeoutMs);
            restarted.clear();
            player.seekTo(3500, /*exact=*/true);
            // LP's seeks decode from its start (kDecodeFromStartMs).
            QTRY_VERIFY2_WITH_TIMEOUT(restarted.count() > 0 && !player.isSeeking(), qPrintable(where("as it loads", 3500)),
                                      kDecodeFromStartMs);
            QTRY_VERIFY2_WITH_TIMEOUT(at(3500), qPrintable(where("as it loads", 3500)), kTimeoutMs);
            QVERIFY(player.canSeek());
            const auto seekTo = [&](double target) {
                restarted.clear();
                player.seekTo(target, /*exact=*/true);
                return QTest::qWaitFor([&] { return restarted.count() > 0 && !player.isSeeking(); },
                                       kDecodeFromStartMs);
            };
            // Forward again far into SP; less far into LP, each of whose
            // seeks decodes from the start (a third of this test's work).
            const bool lp = c.codec == dssend::kCodecLp;
            for (const double target : {600.0, 10.0, lp ? 900.0 : 3500.0}) {
                QVERIFY2(seekTo(target), qPrintable(where("paused", target)));
                QTRY_VERIFY2_WITH_TIMEOUT(at(target), qPrintable(where("paused", target)), kTimeoutMs);
            }
            player.play();
            for (const double target : {lp ? 1200.0 : 1800.0, 5.0}) {
                QVERIFY2(seekTo(target), qPrintable(where("playing", target)));
                // It plays on from there: its time runs.
                QTRY_VERIFY2_WITH_TIMEOUT(sound().isValid() && sound().toDouble() > target + 0.2,
                                          qPrintable(where("playing", target)), kTimeoutMs);
                QVERIFY2(sound().toDouble() < target + 3 && !player.isAtEnd(), qPrintable(where("playing", target)));
                QVERIFY(std::abs(player.position() - sound().toDouble()) < 1);
            }
        }
    }

    // A seek far into dictation as it loads, on a slow drive (a NAS over
    // busy Wi-Fi), waits while mpv reads on, and lands where it was asked
    // (MpvPlayer::seekTo(), DssEnd.h). It once went short: the wait took
    // FFmpeg's estimate of the whole length for how far mpv had read, so it
    // never saw the reading grow, and after kReadingStillMs (2 s) the seek
    // went to where mpv had read by then (19:40 of a seek to 58:20, in an
    // hour of LP read at 400 KB/s). Here 20 minutes of LP, read in about
    // 4 s (dssend::setReadRateForTests()), and a seek to 19:30 right after
    // it starts. And mpv's stream of it can't seek (DssEnd.h: FFmpeg up to
    // 8.0 must never seek in dictation, which loses its time for good):
    // mpv seeks only among what it holds.
    void aDictationSeekAsItLoadsWaitsForASlowDrive()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("slow.dss"));
        QVERIFY(writeLongDss(path, dssend::kCodecLp, 44, 909));   // 1200 s
        constexpr double kTarget = 1170;
        constexpr int kReadMs = 4000;
        dssend::setReadRateForTests(QFileInfo(path).size() * 1000 / kReadMs);
        const auto fullSpeed = qScopeGuard([] { dssend::setReadRateForTests(0); });

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
        const auto sound = [&] { return player.getMpvProperty(QStringLiteral("audio-pts")); };
        const auto readTo = [&] {
            return player.getMpvProperty(QStringLiteral("demuxer-cache-state"))
                .toMap()
                .value(QStringLiteral("cache-end"))
                .toDouble();
        };
        player.pause();
        QElapsedTimer clock;
        clock.start();
        player.load(path);
        QTRY_VERIFY_WITH_TIMEOUT(restarted.count() > 0, kTimeoutMs);
        restarted.clear();
        const qint64 startedMs = clock.elapsed();
        const double readAtSeek = readTo();
        // The seek must wait for the drive over kReadingStillMs, or this
        // proves nothing: mpv has read a third of it at most.
        QVERIFY2(readAtSeek < 400, qPrintable(QStringLiteral("mpv had read to %1 s as it started, in %2 ms")
                                                  .arg(readAtSeek)
                                                  .arg(startedMs)));
        // mpv's "seekable" is its demuxer's own, the stream's (mpv 0.37 to
        // 0.41): its cache seeks all the same.
        QVERIFY2(!player.getMpvProperty(QStringLiteral("seekable")).toBool(),
                 "mpv's stream of the dictation can seek: FFmpeg would seek in it, and lose its time");
        player.seekTo(kTarget, /*exact=*/true);
        const auto where = [&] {
            return QStringLiteral("sound at '%1', not %2 s, %3 ms after the seek (mpv had read to %4 s then, and to %5 s now)")
                .arg(sound().toString())
                .arg(kTarget)
                .arg(clock.elapsed() - startedMs)
                .arg(readAtSeek)
                .arg(readTo());
        };
        // About 4 s of reading, then the decode from the start (kDecodeFromStartMs).
        QTRY_VERIFY2_WITH_TIMEOUT(restarted.count() > 0 && !player.isSeeking(), qPrintable(where()),
                                  kDecodeFromStartMs);
        // Landed (a moment for mpv's report of the sound's time): a seek that
        // went short has landed too, elsewhere, and fails here at once.
        const auto landed = [&] { return sound().isValid() && std::abs(sound().toDouble() - kTarget) < 0.15; };
        QVERIFY2(QTest::qWaitFor(landed, 2000), qPrintable(where()));
        qInfo("landed at %.3f s, %lld ms after the seek; mpv had read to %.1f s then", sound().toDouble(),
              clock.elapsed() - startedMs, readAtSeek);
    }

    // A key held down near the end of an hour of Olympus LP dictation,
    // whose every seek decodes the sound again from the file's start
    // (medialength::soundFromStart()): the window is never kept waiting on
    // mpv, and once the key is let go the seeks settle on the last place
    // asked for, one decode from the start at a time (MpvPlayer::seekTo()).
    // Each repeat (every 33 ms, MainWindow::seekBy()) started a new decode
    // from the start, replacing the one running, and each call waited for
    // mpv, which answers nothing as it decodes: the window stood still for
    // up to 8 s, and seeks went on landing seconds after the key was let go
    // (the second look at #586); here each repeat waited up to 170 ms. Each
    // repeat now asks nothing of mpv while a decode runs, and the window
    // waits no more than 250 ms at a time, as in tst_big_folder. (Past all
    // mpv holds, aDictationLongerThanWhatIsHeldSeeksAnywhere.)
    void aKeyHeldInLongDictationKeepsTheWindowAnswering()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("hour.dss"));
        QVERIFY(writeLongDss(path, dssend::kCodecLp, 44, 2727));   // 3600 s, all held
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
        const auto sound = [&] { return player.getMpvProperty(QStringLiteral("audio-pts")); };
        player.load(path);
        QTRY_VERIFY_WITH_TIMEOUT(restarted.count() > 0, kTimeoutMs);
        constexpr double kFrom = 3500;
        QTRY_VERIFY_WITH_TIMEOUT(player.duration() > kFrom, kTimeoutMs);
        QVERIFY(player.canSeek());
        restarted.clear();
        player.seekTo(kFrom, /*exact=*/true);
        QTRY_VERIFY_WITH_TIMEOUT(restarted.count() > 0 && !player.isSeeking(), kDecodeFromStartMs);

        constexpr qint64 kStallMs = 250;
        qint64 longestGap = 0;
        QElapsedTimer beat;
        beat.start();
        QTimer heart;
        heart.setInterval(10);
        connect(&heart, &QTimer::timeout, &player, [&] { longestGap = std::max(longestGap, beat.restart()); });
        heart.start();
        qint64 longestCall = 0;
        int repeats = 0;
        QElapsedTimer held;
        held.start();
        while (held.elapsed() < 2000) {
            QElapsedTimer call;
            call.start();
            player.seekRelative(-5, /*exact=*/false);   // a repeat of a held Left
            longestCall = std::max(longestCall, call.elapsed());
            ++repeats;
            QTest::qWait(33);
        }
        const double target = player.position();   // the last place asked for
        QVERIFY2(std::abs(target - (kFrom - 5.0 * repeats)) < 0.5,
                 qPrintable(QStringLiteral("%1 repeats from %2 s shown at %3 s").arg(repeats).arg(kFrom).arg(target)));
        QElapsedTimer settle;
        settle.start();
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kDecodeFromStartMs);
        const qint64 settledMs = settle.elapsed();
        heart.stop();
        qInfo("%d repeats: the longest call took %lld ms, the longest wait between beats %lld ms; settled %lld ms "
              "after the key",
              repeats, longestCall, longestGap, settledMs);
        QVERIFY2(longestCall <= 100, qPrintable(QStringLiteral("a repeat took %1 ms").arg(longestCall)));
        QVERIFY2(longestGap <= kStallMs, qPrintable(QStringLiteral("the window waited %1 ms").arg(longestGap)));
        QTRY_VERIFY2_WITH_TIMEOUT(sound().isValid() && std::abs(sound().toDouble() - target) < 0.15,
                                  qPrintable(QStringLiteral("sound at '%1', not %2 s").arg(sound().toString()).arg(target)),
                                  2000);
    }

    // A dictation's length, shown as it opens, is all of it: the frames its
    // blocks state, at the rate FFmpeg's reader gives
    // (MpvPlayer::countDictationLength()), though mpv holds only part of a
    // long one. FFmpeg's own was a guess from its size, 4% short in LP, or
    // in its newer reader (the Windows build's) as far as mpv had read: a
    // recording longer than what mpv holds looked only that long.
    void aLongDictationShowsItsWholeLengthAtOnce()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        localstreams::setDictationHoldForTests("4MiB", "1MiB");
        const auto holdBack = qScopeGuard([] { localstreams::setDictationHoldForTests({}, {}); });
        struct Case {
            const char *name;
            int codec;
            int frames;   // writeLongDss()'s
            int times;
            int samples;  // a frame's
        };
        const Case cases[] = {{"SP", dssend::kCodecSp, 506, 100, dssend::kSpFrameSamples},   // 20 minutes
                              {"LP", dssend::kCodecLp, 44, 909, dssend::kLpFrameSamples}};   // 20 minutes
        for (const Case &c : cases) {
            const QString path = dir.filePath(QStringLiteral("%1.dss").arg(QLatin1String(c.name)));
            QVERIFY(writeLongDss(path, c.codec, c.frames, c.times));
            MpvPlayer player(MpvPlayer::Mode::Headless);
            showLog(player);
            player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
            player.pause();
            player.load(path);
            const auto rate = [&] {
                return player.getMpvProperty(QStringLiteral("current-tracks/audio/demux-samplerate")).toDouble();
            };
            QTRY_VERIFY_WITH_TIMEOUT(rate() > 0, kTimeoutMs);
            const double whole = double(c.frames) * c.times * c.samples / rate();
            QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - whole) < 0.05,
                                      qPrintable(QStringLiteral("%1: shown %2 s long, not %3 s")
                                                     .arg(QLatin1String(c.name))
                                                     .arg(player.duration())
                                                     .arg(whole)),
                                      kTimeoutMs);
            const QVariantMap cache = player.getMpvProperty(QStringLiteral("demuxer-cache-state")).toMap();
            QVERIFY2(!cache.value(QStringLiteral("eof")).toBool()
                         && cache.value(QStringLiteral("cache-end")).toDouble() < whole / 2,
                     qPrintable(QStringLiteral("%1: mpv read to %2 s").arg(QLatin1String(c.name))
                                    .arg(cache.value(QStringLiteral("cache-end")).toDouble())));
        }
    }

    // An LP dictation paused twice as it was recorded: each stretch's last
    // block ends in padding, and the next starts its frames afresh. FFmpeg
    // up to 8.0 (Linux's, the Mac's) reads on through the padding and out
    // of step after it (DssEnd.h), so it plays longer than the frames the
    // blocks state, which is the length shown (countDictationLength()):
    // the time ran on past the end of the bar. Now the length grows as
    // playback passes it. FFmpeg's newer reader (the Windows build's)
    // plays the frames stated, and ends at the length.
    void aPausedLpDictationNeverPlaysPastItsLength()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("paused.dss"));
        // Three stretches of 444 frames (13.3 s), each to the end of its
        // last block, dated as FFmpeg 8.0 needs.
        const QByteArray stretch = dssFile(dssend::kCodecLp, 444);
        QByteArray file = stretch;
        file.replace(0x26, 12, "261216100000");
        file.replace(0x32, 12, "261216110000");
        file += stretch.mid(1024) + stretch.mid(1024);
        {
            QFile out(path);
            QVERIFY(out.open(QIODevice::WriteOnly) && out.write(file) == file.size());
        }
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        double pastTheBar = 0;
        connect(&player, &MpvPlayer::positionChanged, &player,
                [&](double seconds) { pastTheBar = std::max(pastTheBar, seconds - player.duration()); });
        player.pause();
        player.load(path);
        const double counted = 3 * 444 * 0.03;
        QTRY_VERIFY2_WITH_TIMEOUT(restarted.count() > 0 && std::abs(player.duration() - counted) < 0.05,
                                  qPrintable(QStringLiteral("shown %1 s long").arg(player.duration())), kTimeoutMs);
        restarted.clear();
        player.seekTo(counted - 1, true);
        QTRY_VERIFY_WITH_TIMEOUT(restarted.count() > 0 && !player.isSeeking(), kTimeoutMs);
        player.play();
        // To 1 s past the frames stated, or the end.
        QTRY_VERIFY_WITH_TIMEOUT(!ended.isEmpty() || player.position() > counted + 1, kTimeoutMs);
        qInfo("played to %.2f s; shown %.2f s long", player.position(), player.duration());
        QVERIFY2(pastTheBar < 0.05, qPrintable(QStringLiteral("the time ran %1 s past the length").arg(pastTheBar)));
    }

    // A dictation longer than what mpv holds of it (DssEnd.h: an 8-hour SP
    // recording held 6.2 hours) is played anywhere in it all the same. mpv
    // reads it straight through, never seeked in by FFmpeg, and holds only
    // so much: a seek past what it has read went as far as it held, and
    // once it had let go of the start (after a seek near the end), a seek
    // back to the start did nothing at all, the sound stuck where it was
    // (mpv 0.37). Here what mpv holds is cut to about 3.5 minutes of a
    // 20-minute recording. Each seek lands where it asks and plays on, paused
    // and playing; the place shown never drops to 0:00 on the way (the file
    // is opened again from its start, out of sight), the list's file is not
    // said to end or load again, and pause and volume stay as they were.
    void aDictationLongerThanWhatIsHeldSeeksAnywhere_data()
    {
        QTest::addColumn<int>("codec");
        QTest::addColumn<int>("frames");
        QTest::addColumn<int>("times");
        // 506 SP frames (12.1 s) end at a block's end: 20 minutes and 12 s.
        QTest::newRow("SP") << int(dssend::kCodecSp) << 506 << 100;
        // LP, each seek decoded again from the start (medialength::
        // soundFromStart()): from a file opened again, as mpv reads on
        // through it. 20 minutes.
        QTest::newRow("LP") << int(dssend::kCodecLp) << 44 << 909;
    }

    void aDictationLongerThanWhatIsHeldSeeksAnywhere()
    {
        QFETCH(int, codec);
        QFETCH(int, frames);
        QFETCH(int, times);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("long.dss"));
        QVERIFY(writeLongDss(path, codec, frames, times));
        // About 170 s ahead and 40 s behind (mpv keeps about 24 KB a second
        // of SP).
        localstreams::setDictationHoldForTests("4MiB", "1MiB");
        const auto holdBack = qScopeGuard([] { localstreams::setDictationHoldForTests({}, {}); });

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        player.setVolume(37);
        QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QSignalSpy pausedSaid(&player, &MpvPlayer::pausedChanged);
        QSignalSpy volumeSaid(&player, &MpvPlayer::volumeChanged);
        QSignalSpy lengths(&player, &MpvPlayer::durationChanged);
        QList<double> shown;
        connect(&player, &MpvPlayer::positionChanged, &player, [&](double seconds) { shown.append(seconds); });
        const auto sound = [&] { return player.getMpvProperty(QStringLiteral("audio-pts")); };
        const auto at = [&](double target) {
            return sound().isValid() && std::abs(sound().toDouble() - target) < 0.15;
        };
        const auto where = [&](const char *when, double target) {
            return QStringLiteral("%1: sound at '%2', not %3 s; shown %4 s, %5")
                .arg(QLatin1String(when), sound().toString())
                .arg(target)
                .arg(player.position())
                .arg(player.isSeeking() ? QStringLiteral("seeking") : QStringLiteral("not seeking"));
        };
        player.pause();
        player.load(path);
        QTRY_VERIFY_WITH_TIMEOUT(restarted.count() > 0 && player.duration() > 1195, kTimeoutMs);
        QTRY_COMPARE_WITH_TIMEOUT(player.volume(), 37.0, kTimeoutMs);
        QVERIFY(player.isPaused());
        QTRY_VERIFY_WITH_TIMEOUT(player.getMpvProperty(QStringLiteral("demuxer-cache-state"))
                                         .toMap()
                                         .value(QStringLiteral("cache-end"))
                                         .toDouble()
                                     > 150,
                                 kTimeoutMs);
        QCOMPARE(loaded.count(), 1);
        const double length = player.duration();
        const auto seekTo = [&](double target, const char *when) {
            restarted.clear();
            shown.clear();
            pausedSaid.clear();
            volumeSaid.clear();
            lengths.clear();
            player.seekTo(target, /*exact=*/true);
            if (!QTest::qWaitFor([&] { return restarted.count() > 0 && !player.isSeeking(); }, kDecodeFromStartMs))
                return false;
            // The place shown on the way: the target, never 0:00 or where
            // mpv stood as it read up to it.
            for (const double s : std::as_const(shown)) {
                if (std::abs(s - target) > 1) {
                    qWarning("%s: shown %.3f s on the way to %.3f s", when, s, target);
                    return false;
                }
            }
            return true;
        };
        for (const double target : {1150.0, 30.0, 1190.0, 5.0}) {
            QVERIFY2(seekTo(target, "paused"), qPrintable(where("paused", target)));
            QTRY_VERIFY2_WITH_TIMEOUT(at(target), qPrintable(where("paused", target)), kTimeoutMs);
            QVERIFY2(player.isPaused() && pausedSaid.isEmpty(), qPrintable(where("paused", target)));
            QTest::qWait(100);   // still there: it doesn't play
            QVERIFY2(at(target) && player.isPaused(), qPrintable(where("paused", target)));
            QVERIFY(volumeSaid.isEmpty() && lengths.isEmpty());
            QCOMPARE(player.duration(), length);
        }
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(!player.isPaused(), kTimeoutMs);
        for (const double target : {1100.0, 10.0}) {
            QVERIFY2(seekTo(target, "playing"), qPrintable(where("playing", target)));
            // It plays on from there: its time runs.
            QTRY_VERIFY2_WITH_TIMEOUT(sound().isValid() && sound().toDouble() > target + 0.2,
                                      qPrintable(where("playing", target)), kTimeoutMs);
            QVERIFY2(sound().toDouble() < target + 3, qPrintable(where("playing", target)));
            QVERIFY(std::abs(player.position() - sound().toDouble()) < 1);
            QVERIFY2(!player.isPaused() && pausedSaid.isEmpty(), qPrintable(where("playing", target)));
            QVERIFY(volumeSaid.isEmpty() && lengths.isEmpty());
        }
        // Paused right after a seek back is asked: it stays paused there.
        // (Paused once it has played, mpv's time reads short of the place by
        // the sound output's buffer, 0.2 s here: the place shown is the
        // target, as after any seek paused on sound, MpvPlayer::m_seekHeld.)
        const auto heldAt = [&](double target) {
            return player.position() == target && sound().isValid() && sound().toDouble() > target - 0.3
                   && sound().toDouble() < target + 0.15;
        };
        restarted.clear();
        player.seekTo(1180, /*exact=*/true);
        QTRY_VERIFY_WITH_TIMEOUT(restarted.count() > 0 && !player.isSeeking(), kTimeoutMs);
        restarted.clear();
        player.seekTo(20, /*exact=*/true);
        player.pause();
        QTRY_VERIFY2_WITH_TIMEOUT(restarted.count() > 0 && !player.isSeeking() && heldAt(20),
                                  qPrintable(where("paused as it went", 20)), kTimeoutMs);
        QTRY_VERIFY_WITH_TIMEOUT(player.isPaused(), kTimeoutMs);
        QTest::qWait(150);
        QVERIFY2(heldAt(20) && player.isPaused(), qPrintable(where("paused as it went", 20)));
        // Still the one file, never said to end or load again.
        QCOMPARE(loaded.count(), 1);
        QVERIFY(ended.isEmpty());
        QCOMPARE(player.currentFile(), path);
        QCOMPARE(player.volume(), 37.0);
    }

    // A seek back sent while mpv still steps on toward a place far ahead in
    // such a dictation, once it has let go of the place asked for now: the
    // file is opened again from its start, and mpv steps on from there
    // afresh (MpvPlayer::reopenFromStart()). With the steps on toward the
    // end still counted, mpv stepped no further than what it read of the
    // file opened again, and the seek landed there after 2 s: 2:53 for 5:00
    // and 10:00. The drive gives 1 MB a second (dssend::
    // setReadRateForTests()), so that the steps on toward 19:10 take about
    // 2 s, and the seek back comes while they go on.
    void aSeekBackWhileSteppingOnLandsThere()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("long.dss"));
        QVERIFY(writeLongDss(path, dssend::kCodecSp, 506, 100));   // 20 minutes, 2.1 MB
        localstreams::setDictationHoldForTests("4MiB", "1MiB");
        dssend::setReadRateForTests(1 << 20);
        const auto restore = qScopeGuard([] {
            localstreams::setDictationHoldForTests({}, {});
            dssend::setReadRateForTests(0);
        });
        for (const double back : {300.0, 600.0}) {
            MpvPlayer player(MpvPlayer::Mode::Headless);
            showLog(player);
            player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
            QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
            QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
            player.pause();
            player.load(path);
            QTRY_VERIFY_WITH_TIMEOUT(restarted.count() > 0 && player.duration() > 1200, kTimeoutMs);
            const auto heldFrom = [&] {
                const QVariantList ranges = player.getMpvProperty(QStringLiteral("demuxer-cache-state"))
                                                .toMap()
                                                .value(QStringLiteral("seekable-ranges"))
                                                .toList();
                return ranges.isEmpty() ? -1.0 : ranges.first().toMap().value(QStringLiteral("start")).toDouble();
            };
            const auto sound = [&] { return player.getMpvProperty(QStringLiteral("audio-pts")); };
            player.seekTo(1150, true);
            // Stepped on past the place asked for next, and still stepping on.
            QTRY_VERIFY2_WITH_TIMEOUT(heldFrom() > back + 30 || !player.isSeeking(),
                                      qPrintable(QStringLiteral("mpv holds from %1 s").arg(heldFrom())), kTimeoutMs);
            QVERIFY2(player.isSeeking(), qPrintable(QStringLiteral("the seek to 1150 s landed before mpv let go of "
                                                                   "%1 s: the drive reads too fast for this test")
                                                        .arg(back)));
            restarted.clear();
            QElapsedTimer clock;
            clock.start();
            player.seekTo(back, true);
            QTRY_VERIFY2_WITH_TIMEOUT(restarted.count() > 0 && !player.isSeeking() && sound().isValid()
                                          && std::abs(sound().toDouble() - back) < 0.15,
                                      qPrintable(QStringLiteral("back to %1 s: sound at '%2', shown %3 s, %4")
                                                     .arg(back)
                                                     .arg(sound().toString())
                                                     .arg(player.position())
                                                     .arg(player.isSeeking() ? QStringLiteral("seeking")
                                                                             : QStringLiteral("not seeking"))),
                                      kTimeoutMs);
            QCOMPARE(player.position(), back);
            QVERIFY(player.isPaused());
            QCOMPARE(loaded.count(), 1);
            qInfo("back to %.0f s as mpv stepped on: landed in %lld ms", back, clock.elapsed());
        }
    }

    // A seek in such a dictation given up for another file, or a stop, as
    // mpv steps on through it or opens it again from its start (out of
    // sight, MpvPlayer::startReach()): nothing of it shows. The next file
    // plays as asked, paused here; the dictation is said to end once, and
    // never to load again; after a stop mpv is idle, still paused.
    void aSeekInALongDictationGivenUpLeavesNoTrace()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("long.dss"));
        const QString next = dir.filePath(QStringLiteral("next.dss"));
        QVERIFY(writeLongDss(path, dssend::kCodecSp, 506, 100));   // 20 minutes
        QVERIFY(writeLongDss(next, dssend::kCodecSp, 506, 2));     // 24 s
        localstreams::setDictationHoldForTests("4MiB", "1MiB");
        const auto holdBack = qScopeGuard([] { localstreams::setDictationHoldForTests({}, {}); });
        struct Case {
            const char *name;
            double from;      // where the seek before goes, and lands
            double target;    // the seek given up
            int afterMs;      // when it is given up
            bool stop;        // a stop, not the next file
        };
        const Case cases[] = {
            {"opening again, at once, next file", 1150, 5, 0, false},
            {"opening again, next file", 1150, 5, 60, false},
            {"opening again, later, next file", 1150, 5, 120, false},
            {"opening again, stop", 1150, 5, 60, true},
            {"stepping on, next file", 5, 1150, 70, false},
            {"stepping on, stop", 5, 1150, 70, true},
        };
        for (const Case &c : cases) {
            MpvPlayer player(MpvPlayer::Mode::Headless);
            showLog(player);
            player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
            QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
            QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
            QSignalSpy ended(&player, &MpvPlayer::endOfFile);
            player.pause();
            player.load(path);
            QTRY_VERIFY_WITH_TIMEOUT(restarted.count() > 0 && player.duration() > 1200, kTimeoutMs);
            QTRY_VERIFY_WITH_TIMEOUT(player.getMpvProperty(QStringLiteral("demuxer-cache-state"))
                                             .toMap()
                                             .value(QStringLiteral("cache-end"))
                                             .toDouble()
                                         > 150,
                                     kTimeoutMs);
            restarted.clear();
            player.seekTo(c.from, /*exact=*/true);
            QTRY_VERIFY2_WITH_TIMEOUT(restarted.count() > 0 && !player.isSeeking(), c.name, kTimeoutMs);
            player.seekTo(c.target, /*exact=*/true);
            QTest::qWait(c.afterMs);
            if (c.stop)
                player.stop();
            else
                player.load(next);
            QTest::qWait(500);   // all of it has come by now
            const QString state = QStringLiteral("%1: loaded %2, ended %3, current '%4', paused %5 (mpv %6)")
                                      .arg(QLatin1String(c.name))
                                      .arg(loaded.count())
                                      .arg(ended.count())
                                      .arg(QFileInfo(player.currentFile()).fileName())
                                      .arg(player.isPaused())
                                      .arg(player.getMpvProperty(QStringLiteral("pause")).toBool());
            // The dictation ends once, stopped, and the next file loads
            // once; nothing else loads or ends.
            QVERIFY2(loaded.count() == (c.stop ? 1 : 2), qPrintable(state));
            QVERIFY2(ended.count() == 1, qPrintable(state));
            QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Stop);
            QCOMPARE(ended.first().at(1).toString(), path);
            QVERIFY2(player.isPaused() && player.getMpvProperty(QStringLiteral("pause")).toBool(), qPrintable(state));
            QVERIFY(!player.isSeeking());
            if (c.stop) {
                QVERIFY2(player.isIdle(), qPrintable(state));
            } else {
                QCOMPARE(loaded.last().at(0).toString(), next);
                QCOMPARE(player.currentFile(), next);
                QVERIFY2(player.duration() > 20 && player.duration() < 30, qPrintable(state));
                QVERIFY2(player.position() < 1, qPrintable(state));
            }
        }
    }

    // Whether a WAV needs its header put right, or a RealMedia file its
    // sound's times, is read off the window's thread: on a network drive
    // that stalls, opening it can wait, and the window would wait with it.
    // Here it is a FIFO named .wav or .rm, whose opening waits until a
    // writer comes, 1.5 s on; load() must return at once. (The writer then
    // lets each reader in and gives it the end, so the load fails and mpv
    // lets go.)
    void headerIsNotReadOnTheWindowsThread_data()
    {
        QTest::addColumn<QString>("name");
        QTest::newRow("WAV") << QStringLiteral("stalled.wav");
        QTest::newRow("RealMedia") << QStringLiteral("stalled.rm");
    }

    void headerIsNotReadOnTheWindowsThread()
    {
#ifdef Q_OS_WIN
        QSKIP("needs a FIFO, a file whose opening waits");
#else
        QFETCH(QString, name);
        // A write as the reader lets go is an error, not the program's end.
        const auto oldSigpipe = ::signal(SIGPIPE, SIG_IGN);
        const auto restoreSigpipe = qScopeGuard([oldSigpipe] { ::signal(SIGPIPE, oldSigpipe); });
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString fifo = dir.filePath(name);
        const QByteArray fifoName = QFile::encodeName(fifo);
        QVERIFY(mkfifo(fifoName.constData(), 0600) == 0);
        QElapsedTimer clock;   // read by the writer
        struct Writer {
            std::atomic<bool> stop{false};
            std::thread thread;
            ~Writer()
            {
                stop = true;
                if (thread.joinable())
                    thread.join();
            }
        } writer;   // goes after the player, which may wait on the FIFO
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy failed(&player, &MpvPlayer::loadFailed);
        clock.start();
        writer.thread = std::thread([&] {
            while (!writer.stop && clock.elapsed() < 1500)
                QThread::msleep(10);
            while (!writer.stop) {
                // Opens only while a reader waits; closing at once gives it the end.
                const int fd = ::open(fifoName.constData(), O_WRONLY | O_NONBLOCK);
                if (fd >= 0) {
#ifdef Q_OS_MACOS
                    // But macOS's poll() never tells a reader waiting in it
                    // (mpv) that a writer came and went: it would wait for
                    // ever. Bytes that are no WAV or RealMedia file make the
                    // load fail there too, once mpv has looked at its 10 MB
                    // of them: in pieces small enough to wake it
                    // (aPipeNamedLikeASongIsNotCounted), until the reader
                    // lets go.
                    ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) & ~O_NONBLOCK);
                    static const QByteArray junk(4096, 'x');
                    for (int i = 0; i < 3000 && !writer.stop; ++i)
                        if (::write(fd, junk.constData(), size_t(junk.size())) < 0)
                            break;   // the reader is gone
#endif
                    ::close(fd);
                }
                QThread::msleep(10);
            }
        });
        player.load(fifo);
        const qint64 took = clock.elapsed();
        QVERIFY(failed.wait(kTimeoutMs));
        QVERIFY2(clock.elapsed() >= 1500, "the FIFO let a reader in before its writer came");
        QVERIFY2(took < 500, qPrintable(QStringLiteral("load() held the window %1 ms").arg(took)));
#endif
    }

    // And closing the player while that check still waits (the drive
    // stalls on) doesn't wait for it: the window would hang on quitting.
    // The FIFO's writer comes only 2 s on, to let the waiting check finish.
    // (That mpv, stopped first, drops the held file instead of opening it
    // can't be seen here: mpv opens a FIFO without waiting.)
    void closingDoesNotWaitForAStalledWavCheck()
    {
#ifdef Q_OS_WIN
        QSKIP("needs a FIFO, a file whose opening waits");
#else
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString fifo = dir.filePath(QStringLiteral("stalled.wav"));
        const QByteArray fifoName = QFile::encodeName(fifo);
        QVERIFY(mkfifo(fifoName.constData(), 0600) == 0);
        QElapsedTimer clock;   // read by the writer
        struct Writer {
            std::atomic<bool> stop{false};
            std::thread thread;
            ~Writer()
            {
                stop = true;
                if (thread.joinable())
                    thread.join();
            }
        } writer;
        auto player = std::make_unique<MpvPlayer>(MpvPlayer::Mode::Headless);
        showLog(*player);
        clock.start();
        writer.thread = std::thread([&] {
            while (clock.elapsed() < 2000)
                QThread::msleep(10);
            // Lets each waiting reader in (closing at once gives it the end),
            // until one came and the test is over, or 2 s.
            bool came = false;
            while (!(came && writer.stop) && clock.elapsed() < 4000) {
                const int fd = ::open(fifoName.constData(), O_WRONLY | O_NONBLOCK);
                if (fd >= 0) {
                    ::close(fd);
                    came = true;
                }
                QThread::msleep(10);
            }
        });
        player->load(fifo);
        QTest::qWait(300);   // mpv waits on the check, which waits on the FIFO
        const qint64 before = clock.elapsed();
        player.reset();
        const qint64 took = clock.elapsed() - before;
        QVERIFY2(took < 1000, qPrintable(QStringLiteral("closing the player took %1 ms").arg(took)));
#endif
    }

    // Nor does the file asked for next: one picked while the check of the
    // file before still waits plays at once. It used to wait for that
    // drive's answer too (minutes, for a file that was only in iCloud), so
    // whatever was picked, the player stood still.
    void aStalledFileDoesNotHoldTheNext()
    {
#ifdef Q_OS_WIN
        QSKIP("needs a FIFO, a file whose opening waits");
#else
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray fifo = QFile::encodeName(dir.filePath(QStringLiteral("stalled.wav")));
        QVERIFY(mkfifo(fifo.constData(), 0600) == 0);
        // The check is let go at the end, so the program can end.
        const auto letGo = qScopeGuard([&fifo] {
            const int fd = ::open(fifo.constData(), O_WRONLY | O_NONBLOCK);
            if (fd >= 0)
                ::close(fd);
        });
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.load(QFile::decodeName(fifo));
        QTest::qWait(300);   // mpv waits on the check, which waits on the FIFO
        QCOMPARE(loaded.count(), 0);
        // A file with a header check of its own, then one more.
        for (const char *name : {"clip_160x90.mp4", "tone.mp3"}) {
            loaded.clear();
            player.load(media(name));
            QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 5000);
            QCOMPARE(loaded.first().first().toString(), media(name));
        }
#endif
    }

    // A WAV that plays through the header-fixing stream can still be renamed
    // and deleted, as File Explorer does, while it plays, and goes on
    // playing to its end: on Windows the stream opens it with
    // FILE_SHARE_DELETE, as mpv opens files itself (QFile's own open would
    // refuse both). In a folder deeper than 260 characters on Windows, so
    // the long-path name reaches the stream too. A right WAV is opened by
    // mpv itself, as before.
    void wavInTheStreamCanBeRenamedAndDeletedWhilePlaying()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QString folder = dir.path();
#ifdef Q_OS_WIN
        while (folder.size() < 270)
            folder += QStringLiteral("/a-folder-with-a-long-name");
        QVERIFY(QDir().mkpath(folder));
#endif
        const QString wav = folder + QStringLiteral("/dictaphone.wav");
        const QString moved = folder + QStringLiteral("/renamed.wav");
        const QString right = folder + QStringLiteral("/song.wav");
        QVERIFY(writeImaAdpcmWav(wav, 6, 16000));
        QVERIFY(writeToneWav(right, 3));

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        const auto opened = [&] {
            return player.getMpvProperty(QStringLiteral("stream-open-filename")).toString();
        };

        player.pause();
        player.load(right);
        QVERIFY(loaded.wait(kTimeoutMs));
        QVERIFY2(!opened().startsWith(QLatin1String("vpwav://")), qPrintable(opened()));

        player.load(wav);
        QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 2, kTimeoutMs);
        QCOMPARE(loaded.last().first().toString(), wav);
        QVERIFY2(opened().startsWith(QLatin1String("vpwav://")), qPrintable(opened()));
        QTRY_VERIFY_WITH_TIMEOUT(player.duration() > 5.9, kTimeoutMs);
        ended.clear();

        QVERIFY2(QFile::rename(wav, moved), "renaming the playing WAV was refused");
        QVERIFY2(QFile::remove(moved), "deleting the playing WAV was refused");
        player.seek(5.0);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        player.play();
        QVERIFY(ended.wait(kTimeoutMs));
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        QCOMPARE(ended.first().at(1).toString(), wav);
    }

    // The same for a RealVideo file whose 14.4 sound plays through the
    // stream that stamps its times (Ra144TimeFix.h): that stream opens the
    // file with the same share flags (LocalStreams.h, openToRead), so it can
    // be renamed and deleted while it plays, and plays on to its end.
    void realMediaInTheStreamCanBeRenamedAndDeletedWhilePlaying()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QString folder = dir.path();
#ifdef Q_OS_WIN
        while (folder.size() < 270)
            folder += QStringLiteral("/a-folder-with-a-long-name");
        QVERIFY(QDir().mkpath(folder));
#endif
        const QString film = folder + QStringLiteral("/film.rm");
        const QString moved = folder + QStringLiteral("/renamed.rm");
        QVERIFY(QFile::copy(media("rv10_ra144_piped.rm"), film));

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.pause();
        player.load(film);
        QVERIFY(loaded.wait(kTimeoutMs));
        const QString opened = player.getMpvProperty(QStringLiteral("stream-open-filename")).toString();
        QVERIFY2(opened.startsWith(QLatin1String("vpra144://")), qPrintable(opened));

        QVERIFY2(QFile::rename(film, moved), "renaming the playing RealMedia file was refused");
        QVERIFY2(QFile::remove(moved), "deleting the playing RealMedia file was refused");
        player.seek(7.0);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        player.play();
        QVERIFY(ended.wait(kTimeoutMs));
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        QCOMPARE(ended.first().at(1).toString(), film);
    }

    // A RealVideo file with RealAudio 14.4 sound as FFmpeg writes it (8 s,
    // a different tone each second, stepTone()), written to a pipe so its
    // header states an hour. FFmpeg stamps all its sound 0:00: after a
    // skip mpv threw every sound packet away as before the place skipped
    // to, so the rest played silent, and on every later skip too. The app
    // reads it through a stream that stamps the sound right
    // (Ra144TimeFix.h). It also seeks: it has a picture, so it isn't
    // RealAudio, which can't. FFmpeg wrote it with no index, so mpv reads
    // it whole ahead of play (LocalStreams.h): read 1 s ahead, as other
    // files are, a skip from the start to 5 s could land near 6.8 s. The sound
    // goes to a file (mpv's ao=pcm), as fast as mpv decodes: after a skip
    // to 5 s it must be the last 3 s, each second's tone in place, in step
    // with the picture. The same under .rv, RealVideo's name in
    // freedesktop.org's MIME database: offered, but at first not read as
    // RealMedia, it played silent and slow, and lost its sound for good at
    // a skip (the seek sweep on main, 17 December 2026).
    void ra144VideoKeepsItsSoundAfterASkip_data()
    {
        QTest::addColumn<QString>("name");
        QTest::newRow(".rm") << QString();
        QTest::newRow(".rv") << QStringLiteral("film.rv");
    }

    void ra144VideoKeepsItsSoundAfterASkip()
    {
        QFETCH(QString, name);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString out = dir.filePath(QStringLiteral("heard.raw"));
        QString film = media("rv10_ra144_piped.rm");
        if (!name.isEmpty()) {
            QVERIFY(QFile::copy(film, dir.filePath(name)));
            film = dir.filePath(name);
        }
        QVERIFY(ra144fix::checkFile(film).needed());

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        for (const auto &[name, value] : {std::pair{"ao", "pcm"}, {"ao-pcm-file", nullptr},
                                          {"ao-pcm-waveheader", "no"}, {"audio-format", "s16"},
                                          {"audio-channels", "mono"}, {"audio-samplerate", "8000"}}) {
            const QByteArray v = value ? QByteArray(value) : out.toUtf8();
            QVERIFY2(mpv_set_option_string(player.handle(), name, v.constData()) >= 0, name);
        }
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.pause();
        player.load(film);
        QVERIFY(loaded.wait(kTimeoutMs));
        QCOMPARE(loaded.first().first().toString(), film);
        // Its format and tracks known: RealMedia with a picture seeks, and
        // its clock runs.
        QTRY_COMPARE_WITH_TIMEOUT(player.getMpvProperty(QStringLiteral("file-format")).toString(),
                                  QStringLiteral("rm"), kTimeoutMs);
        QTest::qWait(200);
        QVERIFY(player.canSeek());
        QVERIFY(player.clockRuns());
        // Read to its end ahead of play: FFmpeg finds a place in such a
        // file (no index) by guessing, and can run off its end, unless it
        // has seen every packet. With sound written to a file mpv reads
        // ahead that far anyway, so the setting itself is checked too.
        const auto readahead = [&] {
            return player.getMpvProperty(QStringLiteral("demuxer-readahead-secs")).toDouble();
        };
        QVERIFY2(readahead() >= 3600, qPrintable(QString::number(readahead())));
        QTRY_VERIFY_WITH_TIMEOUT(
            player.getMpvProperty(QStringLiteral("demuxer-cache-state")).toMap().value(QStringLiteral("eof")).toBool(),
            kTimeoutMs);
        player.seek(5.0);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.position() - 5.0) < 0.15, qPrintable(QString::number(player.position())));
        player.play();
        QVERIFY(ended.wait(kTimeoutMs));
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);

        // From 5 s to the end: 3 s of sound (it was none). mpv's sound
        // output may still be writing the last of it when the file has
        // ended.
        std::vector<qint16> heard;
        const auto seconds = [&] {
            QFile file(out);
            if (!file.open(QIODevice::ReadOnly))
                return 0.0;
            const QByteArray bytes = file.readAll();
            heard.resize(size_t(bytes.size() / 2));
            std::memcpy(heard.data(), bytes.constData(), heard.size() * 2);
            return heard.size() / 8000.0;
        };
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(seconds() - 3.0) < 0.15,
                                  qPrintable(QStringLiteral("heard %1 s").arg(heard.size() / 8000.0)), 3000);
        // Second 5's tone, then each next one's, changing a whole second in.
        for (const auto &[from, second] : {std::pair{0.05, 5}, {0.75, 5}, {1.05, 6}, {1.75, 6}, {2.05, 7},
                                           {2.75, 7}}) {
            const double tone = toneAt(heard, from, 0.2);
            QVERIFY2(std::abs(tone - stepTone(second)) < 30,
                     qPrintable(QStringLiteral("%1 s after the skip: %2 Hz, second %3 has %4 Hz")
                                    .arg(from).arg(tone).arg(second).arg(stepTone(second))));
        }

        // The next file is read ahead as any other: mpv's 1 s.
        loaded.clear();
        player.load(media("clip_30s.mp4"));
        QVERIFY(loaded.wait(kTimeoutMs));
        QCOMPARE(readahead(), 1.0);
    }

    // RealMedia with RealAudio 14.4 sound alone, as FFmpeg writes it (8 s,
    // a different tone each second, stepTone(); written to a pipe, so its
    // header states an hour). FFmpeg stamps all its sound 0:00, so mpv's
    // clock stood still and any skip ended the file: the app kept it from
    // seeking, with an unknown length. Read with its sound's times put right
    // (Ra144TimeFix.h) and whole ahead of play (no index), it seeks, and
    // each skip lands where it was asked to: after the last skip the sound
    // goes to a file (mpv's ao=pcm), as fast as mpv decodes, and must be the
    // rest of the file, each second's tone in place. Each row's skips, in
    // order, paused.
    void ra144SoundAloneSkipsLand_data()
    {
        QTest::addColumn<QList<double>>("skips");
        QTest::newRow("to 5 s") << QList<double>{5.0};
        QTest::newRow("to 1 s") << QList<double>{1.0};
        QTest::newRow("to 3.5 s") << QList<double>{3.5};
        QTest::newRow("to 6 s, back to 2.5 s") << QList<double>{6.0, 2.5};
        QTest::newRow("to 2 s, on to 4 s, on to 7 s") << QList<double>{2.0, 4.0, 7.0};
    }

    void ra144SoundAloneSkipsLand()
    {
        QFETCH(QList<double>, skips);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString out = dir.filePath(QStringLiteral("heard.raw"));
        const QString song = media("tone_steps_ra144_piped.rm");
        QVERIFY(ra144fix::checkFile(song).needed());

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        // At 96 kHz: mpv's file output takes 65536 samples at once, which
        // at 8 kHz is more than the whole file, so a newer mpv (Windows')
        // wrote it all out and ended the file while it was still paused;
        // at 96 kHz it is 0.68 s, less than is left after the last skip.
        for (const auto &[name, value] : {std::pair{"ao", "pcm"}, {"ao-pcm-file", nullptr},
                                          {"ao-pcm-waveheader", "no"}, {"audio-format", "s16"},
                                          {"audio-channels", "mono"}, {"audio-samplerate", "96000"}}) {
            const QByteArray v = value ? QByteArray(value) : out.toUtf8();
            QVERIFY2(mpv_set_option_string(player.handle(), name, v.constData()) >= 0, name);
        }
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.pause();
        player.load(song);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_COMPARE_WITH_TIMEOUT(player.getMpvProperty(QStringLiteral("file-format")).toString(),
                                  QStringLiteral("rm"), kTimeoutMs);
        // Its own length, counted from its frames (401 of 20 ms: FFmpeg
        // adds one), not the hour its header states.
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - 8.02) < 0.01,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        QVERIFY(player.canSeek());
        QVERIFY(player.clockRuns());
        // Read to its end ahead of play, and kept (no index). With sound
        // written to a file mpv reads ahead that far anyway, so the setting
        // itself is checked too.
        const double readahead = player.getMpvProperty(QStringLiteral("demuxer-readahead-secs")).toDouble();
        QVERIFY2(readahead >= 3600, qPrintable(QString::number(readahead)));
        QTRY_VERIFY_WITH_TIMEOUT(
            player.getMpvProperty(QStringLiteral("demuxer-cache-state")).toMap().value(QStringLiteral("eof")).toBool(),
            kTimeoutMs);
        for (const double to : skips) {
            player.seek(to);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            QVERIFY2(!player.isAtEnd(), qPrintable(QStringLiteral("a skip to %1 s ended it").arg(to)));
        }
        const double from = skips.last();
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(ended.count() > 0, kTimeoutMs);
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);

        // From the last skip to the end. mpv's sound output may still be
        // writing the last of it when the file has ended.
        std::vector<qint16> heard;
        const auto seconds = [&] {
            QFile file(out);
            if (!file.open(QIODevice::ReadOnly))
                return 0.0;
            // Every 12th sample: 8 kHz, as toneAt() reads it.
            const QByteArray bytes = file.readAll();
            heard.resize(size_t(bytes.size() / 24));
            for (size_t i = 0; i < heard.size(); ++i)
                std::memcpy(&heard[i], bytes.constData() + i * 24, 2);
            return heard.size() / 8000.0;
        };
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(seconds() - (8.02 - from)) < 0.1,
                                  qPrintable(QStringLiteral("heard %1 s after a skip to %2 s")
                                                 .arg(heard.size() / 8000.0).arg(from)),
                                  3000);
        // Each second's tone where it belongs: the rest of the second skipped
        // into, then each whole one, changing on the second.
        for (int second = int(from); second < 8; ++second) {
            const double start = std::max(0.0, second - from);
            const double end = second + 1 - from;
            if (end - start < 0.3)
                continue;
            for (const double at : {start + 0.1, end - 0.25}) {
                const double tone = toneAt(heard, at, 0.2);
                QVERIFY2(std::abs(tone - stepTone(second)) < 30,
                         qPrintable(QStringLiteral("%1 s after a skip to %2 s: %3 Hz, second %4 has %5 Hz")
                                        .arg(at).arg(from).arg(tone).arg(second).arg(stepTone(second))));
            }
        }
    }

    // What RealMedia with 14.4 sound alone shows: written by FFmpeg to a
    // file (no length in its header) or to a pipe (an hour), it is read
    // with its times put right, seeks, and shows its frames' length.
    // RealAudio 1.0 (".ra" 0xfd, tone_ra144_v1.ra: the same frames with the
    // old header, no packets) is read as it is, and still can't seek: a
    // skip there ended it. Its clock stands still, so its length is unknown.
    void ra144SoundAloneLengthAndSeeking_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<bool>("fixed");
        QTest::addColumn<double>("seconds");   // the length shown; 0: unknown
        QTest::newRow("written to a file") << QStringLiteral("tone_ra144.ra") << true << 6.02;
        QTest::newRow("written to a pipe") << QStringLiteral("tone_ra144_piped.ra") << true << 6.02;
        QTest::newRow("RealAudio 1.0") << QStringLiteral("tone_ra144_v1.ra") << false << 0.0;
    }

    void ra144SoundAloneLengthAndSeeking()
    {
        QFETCH(QString, file);
        QFETCH(bool, fixed);
        QFETCH(double, seconds);
        const QString path = media(qPrintable(file));
        QCOMPARE(ra144fix::checkFile(path).needed(), fixed);
        if (fixed)
            QCOMPARE(ra144fix::soundSecondsFile(path).value_or(0), seconds);
        else
            QVERIFY(!ra144fix::soundSecondsFile(path));

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        // RealAudio 1.0 plays on: a newer libmpv's first seek ended it
        // (RealAudio1.h, realAudio1PlaysToItsEnd()).
        if (!fixed)
            QVERIFY(!ended.wait(500));
        QTRY_COMPARE_WITH_TIMEOUT(player.getMpvProperty(QStringLiteral("file-format")).toString(),
                                  QStringLiteral("rm"), kTimeoutMs);
        // Within 0.05 s: written to a file, FFmpeg's guess from the bitrate
        // (6 s) is near enough to stand.
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - seconds) < 0.05,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        QTest::qWait(200);   // settled: no later answer changes it
        QVERIFY2(std::abs(player.duration() - seconds) < 0.05, qPrintable(QString::number(player.duration())));
        QCOMPARE(player.canSeek(), fixed);
        QCOMPARE(player.clockRuns(), fixed);
    }

    // RealAudio's old format (".ra" 0xfd, no packets: RealAudio 1.0, and
    // a bare .ra of RealAudio 2) plays to its end. A newer mpv than Ubuntu's 0.37 (Windows' and the
    // Mac's libmpv) seeks to the start as it turns the sound on, and FFmpeg
    // can't seek in this format: the seek failed and dropped what FFmpeg had
    // read while it looked at the file, its first 32 KB. A short file ended
    // at once with nothing heard (under Wine), and a 40 s one lost its first
    // 8 s. Read through the app's stream that can't seek (RealAudio1.h),
    // mpv makes no such seek. The sound goes to a file as fast as mpv
    // decodes it: it must be all there, the first second's tone first.
    void realAudio1PlaysToItsEnd_data()
    {
        QTest::addColumn<QByteArray>("file");
        QTest::addColumn<double>("seconds");
        QTest::addColumn<double>("firstTone");   // Hz
        QFile tone(media("tone_ra144_v1.ra"));
        QVERIFY(tone.open(QIODevice::ReadOnly));
        const QByteArray ra1 = tone.readAll();
        // 301 frames of 20 ms: FFmpeg reads them 1000 bytes at a time, the
        // last 20 bytes short. Cut to whole 1000 bytes too.
        QTest::newRow("6 s, a short last read") << ra1 << 6.02 << 440.0;
        QTest::newRow("6 s, whole reads") << ra1.left(ra1.size() - 20) << 6.0 << 440.0;
        // Longer than what FFmpeg reads to tell the format (32 KB, 32 s of
        // 14.4): the 8 s of tone steps, five times over.
        QFile steps(media("tone_steps_ra144_piped.rm"));
        QVERIFY(steps.open(QIODevice::ReadOnly));
        const QByteArray stepsRm = steps.readAll();
        QTest::newRow("40 s") << asOldRealAudio(stepsRm, 5) << 5 * 8.02 << stepTone(0);
        // RealAudio 2's header (version 4): FFmpeg reads it the same way.
        QTest::newRow("40 s, version 4") << asOldRealAudio(stepsRm, 5, 4) << 5 * 8.02 << stepTone(0);
    }

    void realAudio1PlaysToItsEnd()
    {
        QFETCH(QByteArray, file);
        QFETCH(double, seconds);
        QFETCH(double, firstTone);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("old.ra"));
        const QString out = dir.filePath(QStringLiteral("heard.raw"));
        {
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly) && f.write(file) == file.size());
        }
        QVERIFY(!file.isEmpty());
        QVERIFY(realaudio1::isOldFormatFile(path));
        const localstreams::Route route = localstreams::routeFor(path);
        QCOMPARE(route.url, realaudio1::streamUrl(path));
        QVERIFY(!route.readWhole);

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        for (const auto &[name, value] : {std::pair{"ao", "pcm"}, {"ao-pcm-file", nullptr},
                                          {"ao-pcm-waveheader", "no"}, {"audio-format", "s16"},
                                          {"audio-channels", "mono"}, {"audio-samplerate", "8000"}}) {
            const QByteArray v = value ? QByteArray(value) : out.toUtf8();
            QVERIFY2(mpv_set_option_string(player.handle(), name, v.constData()) >= 0, name);
        }
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QCOMPARE(loaded.first().first().toString(), path);   // by its own name
        QTRY_VERIFY_WITH_TIMEOUT(ended.count() > 0, 3 * kTimeoutMs);
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        QCOMPARE(ended.first().at(1).toString(), path);

        // All of it. mpv's sound output may still be writing the last of it
        // when the file has ended.
        std::vector<qint16> heard;
        const auto heardSeconds = [&] {
            QFile f(out);
            if (!f.open(QIODevice::ReadOnly))
                return 0.0;
            const QByteArray bytes = f.readAll();
            heard.resize(size_t(bytes.size() / 2));
            std::memcpy(heard.data(), bytes.constData(), heard.size() * 2);
            return heard.size() / 8000.0;
        };
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(heardSeconds() - seconds) < 0.1,
                                  qPrintable(QStringLiteral("heard %1 s of %2").arg(heard.size() / 8000.0).arg(seconds)),
                                  3000);
        const double tone = toneAt(heard, 0.1, 0.6);
        QVERIFY2(std::abs(tone - firstTone) < 30, qPrintable(QStringLiteral("first %1 Hz, not %2").arg(tone).arg(firstTone)));
    }

    // A bare RealAudio 2 file (".ra" 0xfd, header version 4) with 28.8
    // sound (noise_ra288_v4.ra, 5.76 s): RealAudio's old format, which
    // FFmpeg can't seek in, whatever its sound. Its header states a bitrate,
    // so FFmpeg says its length, and its 28.8 sound gets times: its clock
    // runs. But only 14.4 sound or an unknown length turned seeking off, so
    // it was called seekable, and a skip, or Play after its end (a seek to
    // the start), did nothing in the app's stream that can't seek
    // (RealAudio1.h). A file read through that stream can't be seeked in.
    void oldRealAudioOtherSoundCantSeek()
    {
        const QString path = media("noise_ra288_v4.ra");
        QVERIFY(realaudio1::isOldFormatFile(path));
        QCOMPARE(localstreams::routeFor(path).url, realaudio1::streamUrl(path));

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_COMPARE_WITH_TIMEOUT(player.getMpvProperty(QStringLiteral("file-format")).toString(),
                                  QStringLiteral("rm"), kTimeoutMs);
        QTRY_COMPARE_WITH_TIMEOUT(player.getMpvProperty(QStringLiteral("audio-codec-name")).toString(),
                                  QStringLiteral("ra_288"), kTimeoutMs);
        QTRY_VERIFY_WITH_TIMEOUT(!player.canSeek(), kTimeoutMs);
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - 5.76) < 0.05,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        QTRY_VERIFY_WITH_TIMEOUT(player.position() > 0.3, kTimeoutMs);
        QTest::qWait(200);   // settled: no later answer changes it
        QVERIFY(!player.canSeek());
        QVERIFY(player.clockRuns());   // its time goes on, unlike 14.4's
        QVERIFY2(std::abs(player.duration() - 5.76) < 0.05, qPrintable(QString::number(player.duration())));

        // A skip is not made, and the file plays on from where it was.
        const double before = player.position();
        player.seek(4.5);
        QTest::qWait(300);
        QVERIFY2(player.position() > before && player.position() < before + 1,
                 qPrintable(QStringLiteral("%1 s, then %2 s").arg(before).arg(player.position())));
        QVERIFY(!player.isSeeking() && ended.isEmpty());
        // Four times normal speed: to the end sooner, the end the same.
        player.setMpvProperty(QStringLiteral("speed"), 4.0);
        QTRY_VERIFY_WITH_TIMEOUT(ended.count() > 0, kTimeoutMs);
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
    }

    // Which RealMedia files get their 14.4 sound stamped: only those whose
    // 14.4 packets all say 0:00, with a picture or sound alone, and only
    // those packets' times change, to 20 ms a 20-byte frame.
    void ra144TimeFixOnlyForStillSound()
    {
        // A RealMedia file: .RMF, PROP, a stream header (MDPR) per track,
        // DATA with its packets (stream number, time in ms, payload size).
        struct Packet {
            quint16 stream;
            quint32 ms;
            int bytes;
        };
        // Written to a file, FFmpeg states the DATA chunk 18 bytes longer
        // than it is and ends with 8 zero bytes; to a pipe, it states 18.
        enum class Ending { File, FFmpegFile, Pipe };
        const auto rm = [](QList<QByteArray> tracks, QList<Packet> packets, Ending ending) {
            QByteArray d;
            auto u32 = [&](quint32 v) { for (int i = 3; i >= 0; --i) d.append(char((v >> (8 * i)) & 0xff)); };
            auto u16 = [&](quint16 v) { d.append(char(v >> 8)); d.append(char(v & 0xff)); };
            d.append(".RMF");
            u32(18); u16(0); u32(0); u32(quint32(2 + tracks.size()));
            d.append("PROP");
            u32(50); u16(0);
            d.append(QByteArray(40, '\0'));
            for (const QByteArray &t : tracks)
                d.append(t);
            const qsizetype data = d.size();
            d.append("DATA");
            u32(0); u16(0); u32(quint32(packets.size())); u32(0);
            for (const Packet &p : packets) {
                u16(0); u16(quint16(12 + p.bytes)); u16(p.stream); u32(p.ms); d.append('\0'); d.append('\2');
                d.append(QByteArray(p.bytes, char(0x5a)));
            }
            const quint32 length = ending == Ending::Pipe         ? 18
                                   : ending == Ending::FFmpegFile ? quint32(d.size() - data + 18)
                                                                  : quint32(d.size() - data);
            for (int i = 0; i < 4; ++i)
                d[data + 4 + i] = char((length >> (8 * (3 - i))) & 0xff);
            if (ending == Ending::FFmpegFile)
                d.append(QByteArray(8, '\0'));
            return d;
        };
        // A stream header: number, MIME type, the codec's own header.
        const auto track = [](quint16 number, const QByteArray &mime, const QByteArray &codec) {
            QByteArray b;
            auto u32 = [&](quint32 v) { for (int i = 3; i >= 0; --i) b.append(char((v >> (8 * i)) & 0xff)); };
            b.append(char(number >> 8)).append(char(number & 0xff));
            b.append(QByteArray(28, '\0'));
            b.append(char(5)).append("Track");
            b.append(char(mime.size())).append(mime);
            u32(quint32(codec.size()));
            b.append(codec);
            QByteArray c("MDPR");
            const quint32 size = quint32(10 + b.size());
            for (int i = 3; i >= 0; --i)
                c.append(char((size >> (8 * i)) & 0xff));
            c.append('\0').append('\0');
            return c + b;
        };
        const QByteArray video = track(0, "video/x-pn-realvideo", QByteArray("\0\0\0\x22VIDORV10", 12) + QByteArray(22, '\0'));
        // RealAudio's header, version 4 (as FFmpeg writes it) or 5, naming
        // its interleaver and codec; version 3 is always 14.4.
        const auto audio = [&](quint16 number, int version, const QByteArray &codec) {
            QByteArray h(".ra\xfd", 4);
            h.append('\0').append(char(version));
            if (version == 3)
                return track(number, "audio/x-pn-realaudio", h + QByteArray(30, '\0'));
            h.append(QByteArray(version == 5 ? 56 : 50, '\0'));
            if (version == 5)
                h.append("Int0").append(codec);
            else
                h.append(char(4)).append("Int0").append(char(codec.size())).append(codec);
            return track(number, "audio/x-pn-realaudio", h + QByteArray(8, '\0'));
        };
        // FFmpeg's interleaving: a picture, then four 14.4 packets, all at 0:00.
        const auto still = [](int frames) {
            QList<Packet> p;
            for (int i = 0; i < frames; ++i) {
                if (i % 4 == 0)
                    p.append({0, quint32(i * 25), 300});
                p.append({1, 0, 20});
            }
            return p;
        };
        const auto fixOf = [](QByteArray bytes) {
            QBuffer buffer(&bytes);
            buffer.open(QIODevice::ReadOnly);
            const qint64 at = std::min<qint64>(5, bytes.size());
            buffer.seek(at);
            const ra144fix::Fix fix = ra144fix::check(buffer);
            [&] { QCOMPARE(buffer.pos(), at); }();   // left where it was
            return fix;
        };

        const QByteArray ffmpeg = rm({video, audio(1, 4, "lpcJ")}, still(40), Ending::File);
        ra144fix::Fix fix = fixOf(ffmpeg);
        QVERIFY(fix.needed());
        QCOMPARE(fix.streams, QList<quint16>{1});
        QCOMPARE(fix.dataEnd, qint64(ffmpeg.size()));
        // Written to a pipe: the packets run to the end of the file.
        QVERIFY(fixOf(rm({video, audio(1, 4, "lpcJ")}, still(40), Ending::Pipe)).needed());
        QCOMPARE(fixOf(rm({video, audio(1, 4, "lpcJ")}, still(40), Ending::Pipe)).dataEnd, fix.dataEnd);
        // Other header versions, and the tracks the other way round.
        QVERIFY(fixOf(rm({video, audio(1, 3, {})}, still(40), Ending::File)).needed());
        QVERIFY(fixOf(rm({video, audio(1, 5, "lpcJ")}, still(40), Ending::File)).needed());
        QVERIFY(fixOf(rm({audio(1, 4, "lpcJ"), video}, still(40), Ending::File)).needed());
        // 14.4 sound alone, as FFmpeg writes it (.rm, or .ra by name):
        // the same.
        QList<Packet> alone;
        for (const Packet &p : still(40)) {
            if (p.stream == 1)
                alone.append(p);
        }
        QVERIFY(fixOf(rm({audio(1, 4, "lpcJ")}, alone, Ending::File)).needed());
        QVERIFY(fixOf(rm({audio(1, 4, "lpcJ")}, alone, Ending::Pipe)).needed());
        QCOMPARE(fixOf(rm({audio(1, 4, "lpcJ")}, alone, Ending::Pipe)).streams, QList<quint16>{1});
        // Sound whose packets carry their times, other sound (AC-3 is
        // "dnet"), too little to tell, RealAudio 1.0 (".ra" 0xfd, header
        // version 3, then the frames: no packets, nothing to put right),
        // and what isn't RealMedia or is cut short: left alone.
        QList<Packet> timed = still(40);
        for (int i = 0, n = 0; i < timed.size(); ++i) {
            if (timed[i].stream == 1)
                timed[i].ms = quint32(20 * n++);
        }
        QVERIFY(!fixOf(rm({video, audio(1, 4, "lpcJ")}, timed, Ending::File)).needed());
        // Enough sound packets at 0:00 to look still, but then the times
        // move on (as sound stamped a block at a time would): the file
        // carries its times, and is left alone.
        QList<Packet> blocks = still(40);
        for (int i = 0, n = 0; i < blocks.size(); ++i) {
            if (blocks[i].stream == 1) {
                blocks[i].ms = n < 6 ? 0 : quint32(120 + 20 * (n - 6));
                ++n;
            }
        }
        QVERIFY(!fixOf(rm({video, audio(1, 4, "lpcJ")}, blocks, Ending::File)).needed());
        QVERIFY(!fixOf(rm({video, audio(1, 4, "dnet")}, still(40), Ending::File)).needed());
        QVERIFY(!fixOf(rm({audio(1, 4, "dnet")}, alone, Ending::File)).needed());
        QVERIFY(!fixOf(rm({video, audio(1, 4, "lpcJ")}, still(4), Ending::File)).needed());
        QVERIFY(!fixOf(rm({audio(1, 4, "lpcJ")}, alone.mid(0, 4), Ending::File)).needed());
        QVERIFY(!fixOf(QByteArray(".ra\xfd\0\3\0\x18", 8) + QByteArray(18, '\0') + QByteArray("\0\4lpcJ", 6)
                       + QByteArray(800, char(0x5a)))
                     .needed());
        QVERIFY(!fixOf(ffmpeg.left(ffmpeg.indexOf("DATA"))).needed());
        QVERIFY(!fixOf(QByteArray("not a RealMedia file")).needed());
        QVERIFY(!fixOf(QByteArray()).needed());

        // How long such sound lasts: 20 ms a frame (two frames in one packet
        // count two), whatever the packets or the header say; nothing where
        // no times are put right. The position is left where it was.
        const auto secondsOf = [](QByteArray bytes) {
            QBuffer buffer(&bytes);
            buffer.open(QIODevice::ReadOnly);
            buffer.seek(3);
            const std::optional<double> seconds = ra144fix::soundSeconds(buffer);
            [&] { QCOMPARE(buffer.pos(), qint64(3)); }();
            return seconds;
        };
        QList<Packet> longer = alone;
        longer.insert(7, Packet{1, 0, 40});
        for (const Ending ending : {Ending::File, Ending::FFmpegFile, Ending::Pipe}) {
            QCOMPARE(secondsOf(rm({audio(1, 4, "lpcJ")}, alone, ending)).value_or(0), 0.8);
            QCOMPARE(secondsOf(rm({audio(1, 4, "lpcJ")}, longer, ending)).value_or(0), 0.84);
            QCOMPARE(secondsOf(rm({video, audio(1, 4, "lpcJ")}, still(40), ending)).value_or(0), 0.8);
        }
        QVERIFY(!secondsOf(rm({video, audio(1, 4, "lpcJ")}, timed, Ending::File)));
        QVERIFY(!secondsOf(rm({audio(1, 4, "dnet")}, alone, Ending::File)));
        QVERIFY(!secondsOf(QByteArray("not a RealMedia file")));

        // Read through it, in pieces of any size: the same bytes, with each
        // 14.4 packet's time 20 ms a frame before it in that track (two
        // frames in one packet count two), the pictures' untouched.
        QList<Packet> packets = still(40);
        packets.insert(7, Packet{1, 0, 40});
        // Written to a file (with FFmpeg's ending too) and to a pipe.
        for (const Ending ending : {Ending::File, Ending::FFmpegFile, Ending::Pipe}) {
            const QByteArray file = rm({video, audio(1, 4, "lpcJ")}, packets, ending);
            fix = fixOf(file);
            QVERIFY(fix.needed());
            QByteArray expected = file;
            qint64 at = fix.dataStart;
            quint32 ms = 0;
            for (const Packet &p : packets) {
                if (p.stream == 1) {
                    for (int i = 0; i < 4; ++i)
                        expected[at + 6 + i] = char((ms >> (8 * (3 - i))) & 0xff);
                    ms += quint32(p.bytes / 20 * 20);
                }
                at += 12 + p.bytes;
            }
            QCOMPARE(at, qint64(file.size()) - (ending == Ending::FFmpegFile ? 8 : 0));
            for (int piece : {1, 3, 7, 10, 32, 4096}) {
                QByteArray copy = file;
                QBuffer packetsRead(&copy);
                packetsRead.open(QIODevice::ReadOnly);
                ra144fix::Times times(packetsRead, fix);
                QByteArray got;
                for (qint64 from = 0; from < file.size(); from += piece) {
                    QByteArray part = file.mid(from, piece);
                    times.apply(from, part.data(), part.size());
                    got += part;
                }
                QVERIFY2(got == expected, qPrintable(QStringLiteral("read %1 bytes at a time").arg(piece)));
            }
            // A read far ahead first, then from the start: the same.
            {
                QByteArray copy = file;
                QBuffer packetsRead(&copy);
                packetsRead.open(QIODevice::ReadOnly);
                ra144fix::Times times(packetsRead, fix);
                QByteArray tail = file.mid(file.size() - 100);
                times.apply(file.size() - 100, tail.data(), tail.size());
                QCOMPARE(tail, expected.mid(file.size() - 100));
                QByteArray whole = file;
                times.apply(0, whole.data(), whole.size());
                QCOMPARE(whole, expected);
            }
        }

        QVERIFY(ra144fix::isRealMediaFileName(QStringLiteral("/a/MOVIE.RM")));
        QVERIFY(ra144fix::isRealMediaFileName(QStringLiteral("b.rmvb")));
        QVERIFY(ra144fix::isRealMediaFileName(QStringLiteral("c.ra")));
        QVERIFY(ra144fix::isRealMediaFileName(QStringLiteral("e.RV")));
        QVERIFY(ra144fix::isRealMediaFileName(QStringLiteral("f.rvx")));
        QVERIFY(ra144fix::isRealMediaFileName(QStringLiteral("g.rax")));
        QVERIFY(!ra144fix::isRealMediaFileName(QStringLiteral("d.mp4")));
    }

    void pausedSongJumpsAddUp_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<double>("step");
        QTest::addColumn<double>("playTo");
        QTest::newRow("song, 5 s jumps") << QString() << 5.0 << 0.6;
        QTest::newRow("song with a cover") << media("tone_cover.flac") << 0.25 << 0.2;
    }

    // Paused on a song (no moving picture), five presses of Right go 5 x 5 s
    // and five of Left come back, wherever the sound device is. Once sound
    // has played, mpv's time-pos after an exact seek reads short of where
    // the seek went by the sound output's buffer (0.2 s with ao=null, times
    // the speed; unknown on real devices), while playback resumes at the
    // target: counting each jump from that reading lost the buffer each
    // time (five 5 s jumps went 24.0 s). The seek bar shows the target too.
    // Played again, jumps count from where playback is.
    void pausedSongJumpsAddUp()
    {
        QFETCH(QString, file);
        QFETCH(double, step);
        QFETCH(double, playTo);
        QTemporaryDir dir;
        if (file.isEmpty()) {
            QVERIFY(dir.isValid());
            file = dir.filePath(QStringLiteral("song.wav"));
            QVERIFY(writeToneWav(file, 40));
        }
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.load(file);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.position() > playTo, kTimeoutMs);
        player.pause();
        QTRY_VERIFY_WITH_TIMEOUT(player.isPaused(), kTimeoutMs);
        QTest::qWait(100);
        const double start = player.position();
        qInfo("paused at %.3f s", start);
        QSignalSpy bar(&player, &MpvPlayer::positionChanged);   // what the seek bar and the time show

        auto press = [&](double seconds) {
            player.seekRelative(seconds, /*exact=*/true);
            const double sent = player.position();
            if (!QTest::qWaitFor([&] { return !player.isSeeking(); }, kTimeoutMs))
                return -1.0;
            QTest::qWait(200);   // a hand's pace: mpv's later reports come in
            qInfo("sent to %.3f s, bar at %.3f s, time-pos %.3f s", sent, player.position(),
                  player.getMpvProperty(QStringLiteral("time-pos")).toDouble());
            return sent;
        };
        double sent = 0;
        for (int i = 1; i <= 5; ++i) {
            sent = press(step);
            QVERIFY2(sent >= 0, "the seek never ended");
            QVERIFY2(std::abs(sent - (start + i * step)) < 0.05,
                     qPrintable(QStringLiteral("jump %1 went to %2, not %3").arg(i).arg(sent).arg(start + i * step)));
        }
        QVERIFY2(std::abs(player.position() - sent) < 0.05,
                 qPrintable(QStringLiteral("the time is %1, the seek went to %2").arg(player.position()).arg(sent)));
        QVERIFY(!bar.isEmpty());
        QVERIFY2(std::abs(bar.last().first().toDouble() - sent) < 0.05,
                 qPrintable(QStringLiteral("the bar shows %1, the seek went to %2").arg(bar.last().first().toDouble()).arg(sent)));
        for (int i = 4; i >= 0; --i) {
            sent = press(-step);
            QVERIFY2(sent >= 0, "the seek never ended");
            QVERIFY2(std::abs(sent - (start + i * step)) < 0.05,
                     qPrintable(QStringLiteral("back %1 went to %2, not %3").arg(5 - i).arg(sent).arg(start + i * step)));
        }

        // Playing: playback goes on from the target, and once it has, a
        // jump counts from where it is, not from the old target.
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(player.position() > start + 0.3, kTimeoutMs);
        player.pause();
        QTRY_VERIFY_WITH_TIMEOUT(player.isPaused(), kTimeoutMs);
        QTest::qWait(100);
        const double here = player.position();
        QVERIFY2(here > start + 0.1 && here < start + 1.5, qPrintable(QString::number(here)));
        sent = press(step);
        QVERIFY2(sent >= 0, "the seek never ended");
        QVERIFY2(std::abs(sent - (here + step)) < 0.05,
                 qPrintable(QStringLiteral("after playing went to %1, not %2").arg(sent).arg(here + step)));
    }

    // Paused on a still picture with no sound and no length (an image
    // behind a media file's name), Right and Left have nowhere to go: the
    // time stays at the start, like Right at a song's end, and doesn't
    // count up 5 s a press. mpv's time stays 0 there, which the hold for
    // songs (m_seekHeld) would take for a short reading and replace with
    // the target.
    void stillPictureJumpsGoNowhere()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString file = dir.filePath(QStringLiteral("still.mkv"));
        QVERIFY(writeStillPicture(file));
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
        player.pause();
        player.load(file);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(!restarted.isEmpty(), kTimeoutMs);
        const QVariantMap video = player.getMpvProperty(QStringLiteral("current-tracks/video")).toMap();
        QVERIFY2(video.value(QStringLiteral("image")).toBool(), "mpv doesn't show the file as a picture");
        QCOMPARE(player.duration(), 0.0);
        QSignalSpy bar(&player, &MpvPlayer::positionChanged);
        for (double step : {5.0, 5.0, 5.0, 5.0, 5.0, -5.0, 30.0}) {
            player.seekRelative(step, /*exact=*/true);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            QTest::qWait(50);
            QVERIFY2(player.position() < 0.5,
                     qPrintable(QStringLiteral("after a jump of %1 s the time is %2").arg(step).arg(player.position())));
            QVERIFY(!bar.isEmpty());
            QVERIFY2(bar.last().first().toDouble() < 0.5,
                     qPrintable(QStringLiteral("after a jump of %1 s the bar shows %2").arg(step).arg(bar.last().first().toDouble())));
        }
    }

    // Paused on a song as the person jumps, on a busy computer: mpv pauses,
    // then runs the jump and lands, before the window reads either. mpv
    // sends a change of its state only once every other report is read
    // (mpv_wait_event() in its client.c), so its word that it paused comes
    // after the landing, and the window took the landing for one while
    // playing: the place was mpv's short reading (see pausedSongJumpsAddUp),
    // not the target, and the next jump counted from there. Held here
    // without reading mpv's reports until mpv has paused and landed.
    void aPauseJustBeforeASongJumpHoldsItsTarget()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString file = dir.filePath(QStringLiteral("song.wav"));
        QVERIFY(writeToneWav(file, 40));
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.load(file);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(!player.isPaused() && player.position() > 0.6, kTimeoutMs);

        // Pause, then Right at once.
        player.pause();
        const double target = player.position() + 5.0;
        player.seekRelative(5.0, /*exact=*/true);
        // The time first: mpv says the target from the jump's start on, so
        // "not seeking" read before that could be from before the jump.
        const auto mpvLandedPaused = [&] {
            return player.getMpvProperty(QStringLiteral("pause")).toBool()
                   && std::abs(player.getMpvProperty(QStringLiteral("time-pos")).toDouble() - target) < 1.0
                   && !player.getMpvProperty(QStringLiteral("seeking")).toBool();
        };
        QElapsedTimer held;
        held.start();
        while (!mpvLandedPaused() && held.elapsed() < kTimeoutMs)
            QThread::msleep(2);
        QVERIFY2(mpvLandedPaused(), "mpv never paused at the target");
        const double mpvReads = player.getMpvProperty(QStringLiteral("time-pos")).toDouble();

        QTRY_VERIFY_WITH_TIMEOUT(player.isPaused() && !player.isSeeking(), kTimeoutMs);
        QTest::qWait(200);   // mpv's later reports come in
        qInfo("sent to %.3f s, mpv read %.3f s as it landed, the time is %.3f s", target, mpvReads, player.position());
        QVERIFY2(std::abs(player.position() - target) < 0.05,
                 qPrintable(QStringLiteral("the time is %1, the jump went to %2").arg(player.position()).arg(target)));
        // And the next jump counts from the target.
        player.seekRelative(5.0, /*exact=*/true);
        QCOMPARE(player.position(), target + 5.0);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QTest::qWait(200);
        QVERIFY2(std::abs(player.position() - (target + 5.0)) < 0.05, qPrintable(QString::number(player.position())));
    }

    // Played again after jumps paused on a song, the bar and the time go on
    // from where the last jump went and never back: mpv's first time after
    // Play is still the short reading (0.15-0.2 s short with ao=null), the
    // next is the target. The bar flicked back once, by that much.
    void playAfterPausedJumpsNeverGoesBack()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString file = dir.filePath(QStringLiteral("song.wav"));
        QVERIFY(writeToneWav(file, 40));
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.load(file);
        QVERIFY(loaded.wait(kTimeoutMs));
        for (int round = 0; round < 3; ++round) {
            QTRY_VERIFY_WITH_TIMEOUT(!player.isPaused() && player.shownPosition() > 0.6 + 10 * round, kTimeoutMs);
            player.pause();
            QTRY_VERIFY_WITH_TIMEOUT(player.isPaused(), kTimeoutMs);
            QTest::qWait(100);
            for (int i = 0; i < 2; ++i) {
                player.seekRelative(5, /*exact=*/true);
                QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
                QTest::qWait(150);
            }
            const double target = player.position();
            const double reads = player.getMpvProperty(QStringLiteral("time-pos")).toDouble();
            qInfo("round %d: held at %.3f s, mpv reads %.3f s", round, target, reads);
            QVERIFY2(target - reads > 0.05, "mpv's time doesn't read short here: nothing to check");
            QSignalSpy bar(&player, &MpvPlayer::positionChanged);
            QList<double> polled;   // position(), as the window reads it
            QElapsedTimer clock;
            player.play();
            clock.start();
            while (clock.elapsed() < 700) {
                polled.append(player.position());
                QTest::qWait(5);
            }
            QVERIFY(!bar.isEmpty());
            double last = target;
            for (const QList<QVariant> &args : std::as_const(bar)) {
                const double v = args.first().toDouble();
                QVERIFY2(v >= last - 0.001, qPrintable(QStringLiteral("round %1, held at %2: the bar went from %3 back to %4")
                                                       .arg(round).arg(target).arg(last).arg(v)));
                last = v;
            }
            for (double v : std::as_const(polled))
                QVERIFY2(v >= target - 0.001, qPrintable(QStringLiteral("round %1: position() went from %2 back to %3")
                                                         .arg(round).arg(target).arg(v)));
            QVERIFY2(last > target + 0.3, qPrintable(QStringLiteral("round %1: the bar stopped at %2 (held at %3)")
                                                     .arg(round).arg(last).arg(target)));
        }
    }

    void playFromHeldJumpFollowsMpv_data()
    {
        QTest::addColumn<double>("behind");
        QTest::newRow("a little behind the target") << 0.5;
        QTest::newRow("far behind the target") << 18.0;
    }

    // Played on from a held jump, mpv's time may come in below the target
    // (here mpv is moved there behind the player's back, as a sound device
    // that starts late might show). A little below (up to 1 s), the bar
    // keeps the target until mpv's time gets there, and never goes back;
    // far below, mpv was moved, and the bar goes by mpv's time at once.
    void playFromHeldJumpFollowsMpv()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString file = dir.filePath(QStringLiteral("song.wav"));
        QVERIFY(writeToneWav(file, 40));
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.load(file);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.shownPosition() > 0.6, kTimeoutMs);
        player.pause();
        QTRY_VERIFY_WITH_TIMEOUT(player.isPaused(), kTimeoutMs);
        QTest::qWait(100);
        player.seekRelative(20, /*exact=*/true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QTest::qWait(150);
        const double target = player.position();
        QVERIFY2(target - player.shownPosition() > 0.05, "not held: nothing to check");
        QFETCH(double, behind);
        // mpv goes back on its own (not through the player), then plays.
        const double moved = target - behind;
        player.mpvCommand({QStringLiteral("seek"), QString::number(moved, 'f', 3), QStringLiteral("absolute+exact")});
        QTRY_VERIFY_WITH_TIMEOUT(player.getMpvProperty(QStringLiteral("time-pos")).toDouble() < moved + 0.01, kTimeoutMs);
        QTest::qWait(100);
        QSignalSpy bar(&player, &MpvPlayer::positionChanged);
        player.play();
        if (behind > 1.0) {
            QTRY_VERIFY2_WITH_TIMEOUT(player.position() < moved + 2,
                                      qPrintable(QStringLiteral("the time stays at %1, mpv plays at %2")
                                                     .arg(player.position()).arg(player.shownPosition())), 1500);
            return;
        }
        QTRY_VERIFY2_WITH_TIMEOUT(player.position() > target + 0.3,
                                  qPrintable(QStringLiteral("the time stays at %1, mpv plays at %2")
                                                 .arg(player.position()).arg(player.shownPosition())), 3000);
        QVERIFY(!bar.isEmpty());
        for (const QList<QVariant> &args : std::as_const(bar))
            QVERIFY2(args.first().toDouble() >= target - 0.001,
                     qPrintable(QStringLiteral("held at %1, the bar went back to %2").arg(target).arg(args.first().toDouble())));
    }

    // The moment playback starts again after paused jumps on a song, the
    // time is where the last jump went, and a jump pressed then counts from
    // there, not from mpv's short reading (mpv's time hasn't moved on yet). The test jumps as the
    // player learns that playback goes on, before mpv's next time.
    void jumpAsPlayStartsCountsFromTheTarget()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString file = dir.filePath(QStringLiteral("song.wav"));
        QVERIFY(writeToneWav(file, 40));
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.load(file);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.shownPosition() > 0.6, kTimeoutMs);
        player.pause();
        QTRY_VERIFY_WITH_TIMEOUT(player.isPaused(), kTimeoutMs);
        QTest::qWait(100);
        player.seekRelative(5, /*exact=*/true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QTest::qWait(150);
        const double target = player.position();
        QVERIFY2(target - player.shownPosition() > 0.05, "not held: nothing to check");
        double sent = -1, atPlay = -1;
        connect(&player, &MpvPlayer::pausedChanged, this, [&](bool paused) {
            if (!paused && sent < 0) {
                atPlay = player.position();
                player.seekRelative(5, /*exact=*/true);
                sent = player.position();
            }
        });
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(sent >= 0, kTimeoutMs);
        QVERIFY2(std::abs(atPlay - target) < 0.001,
                 qPrintable(QStringLiteral("as playback starts the time is %1, not %2").arg(atPlay).arg(target)));
        QVERIFY2(std::abs(sent - (target + 5)) < 0.01,
                 qPrintable(QStringLiteral("went to %1, not %2").arg(sent).arg(target + 5)));
    }

    // As a seek ends, and after, the picture's place (shownPosition()) is
    // where mpv is. mpv sends changed properties only once its other
    // reports are read, so its first report of the time can come after the
    // seek's end, with the time it had while it was seeking: the target.
    // Paused on a song, mpv reads short of an exact seek's target, so that
    // report put the place at the target until mpv's next time, about 50 ms
    // later, and on a busy computer much later (newFileAsPlayStartsHasItsOwnTime
    // then failed: "not held"). Read every 2 ms from the seek's end, as a
    // window would.
    void seekEndsAtMpvsOwnTime()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString file = dir.filePath(QStringLiteral("song.wav"));
        QVERIFY(writeToneWav(file, 40));
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.load(file);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.shownPosition() > 0.3, kTimeoutMs);
        player.pause();
        QTRY_VERIFY_WITH_TIMEOUT(player.isPaused(), kTimeoutMs);
        QTest::qWait(100);
        for (const double target : {0.9, 5.0, 2.0}) {
            player.seek(target);
            QElapsedTimer clock;
            clock.start();
            while (player.isSeeking() && clock.elapsed() < kTimeoutMs) {
                QCoreApplication::processEvents();
                QThread::msleep(2);
            }
            QVERIFY(!player.isSeeking());
            clock.restart();
            int reads = 0;
            while (clock.elapsed() < 300) {
                const double mpvTime = player.getMpvProperty(QStringLiteral("time-pos")).toDouble();
                QVERIFY2(std::abs(player.shownPosition() - mpvTime) < 0.001,
                         qPrintable(QStringLiteral("%1 ms after the seek to %2 ended: the place is %3, mpv is at %4")
                                        .arg(clock.elapsed()).arg(target).arg(player.shownPosition()).arg(mpvTime)));
                ++reads;
                QCoreApplication::processEvents();
                QThread::msleep(2);
            }
            QVERIFY(reads > 10);
            // Held: the time is the target, the picture's place mpv's.
            QVERIFY2(target - player.shownPosition() > 0.05, "mpv's time doesn't read short here: nothing to check");
            QCOMPARE(player.position(), target);
        }
    }

    // Played on from a held jump, a new file the moment playback starts
    // goes by its own time at once, not by the last file's target until
    // its time gets there.
    void newFileAsPlayStartsHasItsOwnTime()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString first = dir.filePath(QStringLiteral("first.wav"));
        const QString second = dir.filePath(QStringLiteral("second.wav"));
        QVERIFY(writeToneWav(first, 40));
        QVERIFY(writeToneWav(second, 40));
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.load(first);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.shownPosition() > 0.3, kTimeoutMs);
        player.pause();
        QTRY_VERIFY_WITH_TIMEOUT(player.isPaused(), kTimeoutMs);
        QTest::qWait(100);
        player.seek(0.9);   // a target the next file's time passes only after 0.9 s
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QTest::qWait(150);
        QVERIFY2(0.9 - player.shownPosition() > 0.05, "not held: nothing to check");
        // So that the first file's time doesn't reach the target before the
        // next file starts, mpv is moved 0.5 s behind it (behind the
        // player's back: played on, the target holds until mpv gets there).
        player.mpvCommand({QStringLiteral("seek"), QStringLiteral("0.4"), QStringLiteral("absolute+exact")});
        QTRY_VERIFY_WITH_TIMEOUT(player.getMpvProperty(QStringLiteral("time-pos")).toDouble() < 0.45, kTimeoutMs);
        QTest::qWait(100);
        bool switched = false;
        connect(&player, &MpvPlayer::pausedChanged, this, [&](bool paused) {
            if (!paused && !switched) {
                switched = true;
                player.load(second);
            }
        });
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(player.currentFile() == second && !player.isStarting(), kTimeoutMs);
        QSignalSpy bar(&player, &MpvPlayer::positionChanged);
        QTest::qWait(300);
        QVERIFY2(player.position() < 0.6 && player.position() == player.shownPosition(),
                 qPrintable(QStringLiteral("the new file plays at %1, its time shows %2")
                                .arg(player.shownPosition()).arg(player.position())));
        for (const QList<QVariant> &args : std::as_const(bar))
            QVERIFY2(args.first().toDouble() < 0.6, qPrintable(QStringLiteral("the bar showed %1").arg(args.first().toDouble())));
    }

    // A jump on a playing song isn't held at its target: mpv's time is
    // where playback is, and the bar moves on from there.
    void playingSongJumpIsNotHeld()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString file = dir.filePath(QStringLiteral("song.wav"));
        QVERIFY(writeToneWav(file, 40));
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.load(file);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.shownPosition() > 0.6, kTimeoutMs);
        for (int i = 0; i < 2; ++i) {
            player.seekRelative(5, /*exact=*/true);
            const double target = player.position();
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            QSignalSpy bar(&player, &MpvPlayer::positionChanged);
            QTRY_VERIFY2_WITH_TIMEOUT(!bar.isEmpty() && bar.last().first().toDouble() > target + 0.3
                                          && player.position() > target + 0.3,
                                      qPrintable(QStringLiteral("jump %1 to %2: the time stays at %3")
                                                     .arg(i + 1).arg(target).arg(player.position())), 2000);
        }
    }

    // A held jump ends with the file: the next file's time is its own, and
    // its first jump counts from there, not from the last file's target.
    void heldJumpEndsWithTheFile()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString first = dir.filePath(QStringLiteral("first.wav"));
        const QString second = dir.filePath(QStringLiteral("second.wav"));
        QVERIFY(writeToneWav(first, 40));
        QVERIFY(writeToneWav(second, 40));
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.load(first);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.shownPosition() > 0.6, kTimeoutMs);
        player.pause();
        QTRY_VERIFY_WITH_TIMEOUT(player.isPaused(), kTimeoutMs);
        QTest::qWait(100);
        player.seekRelative(20, /*exact=*/true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QTest::qWait(150);
        const double held = player.position();
        QVERIFY2(held - player.shownPosition() > 0.05, "not held: nothing to check");

        player.load(second);   // still paused
        QTRY_VERIFY_WITH_TIMEOUT(player.currentFile() == second && !player.isStarting(), kTimeoutMs);
        QTest::qWait(300);
        QVERIFY2(player.position() < 1, qPrintable(QStringLiteral("the new file's time is %1 (the last one was held at %2)")
                                                      .arg(player.position()).arg(held)));
        player.seekRelative(5, /*exact=*/true);
        QVERIFY2(player.position() < 6, qPrintable(QStringLiteral("the new file's first jump went to %1 (the last one was held at %2)")
                                                     .arg(player.position()).arg(held)));
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        player.play();
        QSignalSpy bar(&player, &MpvPlayer::positionChanged);
        QTRY_VERIFY2_WITH_TIMEOUT(!bar.isEmpty() && bar.last().first().toDouble() > player.position() - 0.01
                                      && player.position() > 5.5, qPrintable(QString::number(player.position())), 2000);
    }

    // Paused on a song after a held jump, a keyframe seek that isn't made
    // (a drag back by less than mpv's short reading: the "picture" is
    // already past it) ends the hold, like any seek: the time is mpv's
    // reading, as after every keyframe seek paused on a song, not the
    // place asked for, which nothing has moved to. finishSeek() then lands
    // exactly there and holds it again.
    void keyframeSeekNotMadeEndsTheHold()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString file = dir.filePath(QStringLiteral("song.wav"));
        QVERIFY(writeToneWav(file, 40));
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.load(file);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.shownPosition() > 0.6, kTimeoutMs);
        player.pause();
        QTRY_VERIFY_WITH_TIMEOUT(player.isPaused(), kTimeoutMs);
        QTest::qWait(100);
        player.seekRelative(20, /*exact=*/true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QTest::qWait(150);
        const double held = player.position();
        const double reads = player.shownPosition();
        QVERIFY2(held - reads > 0.05, "not held: nothing to check");

        const double between = (held + reads) / 2;
        QSignalSpy bar(&player, &MpvPlayer::positionChanged);
        player.seekTo(between, /*exact=*/false);   // back, but not past mpv's reading
        QVERIFY2(!player.isSeeking(), "the keyframe seek was made: nothing to check");
        QVERIFY(player.isKeyframeSeek());
        QVERIFY2(std::abs(player.position() - reads) < 0.001,
                 qPrintable(QStringLiteral("held at %1, mpv reads %2, a seek to %3 not made: the time shows %4")
                                .arg(held).arg(reads).arg(between).arg(player.position())));
        QVERIFY(!bar.isEmpty());
        QVERIFY2(std::abs(bar.last().first().toDouble() - reads) < 0.001,
                 qPrintable(QStringLiteral("the bar shows %1, mpv reads %2").arg(bar.last().first().toDouble()).arg(reads)));

        player.finishSeek();
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QTest::qWait(150);
        QVERIFY2(std::abs(player.position() - between) < 0.001,
                 qPrintable(QStringLiteral("finished at %1, not %2").arg(player.position()).arg(between)));
    }

    // While a seek runs, position() is where it goes, never where the
    // picture was; and a burst of keyframe seeks ends exactly with
    // finishSeek().
    void positionIsTheTargetWhileSeeking()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.pause();
        player.load(media("seek_longgop.mp4"));
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.duration() > 100 && player.isPaused(), kTimeoutMs);
        QSignalSpy position(&player, &MpvPlayer::positionChanged);
        player.seek(30);
        QCOMPARE(player.position(), 30.0);
        QVERIFY(player.isSeeking());
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        for (const QList<QVariant> &args : position)
            QVERIFY2(args.first().toDouble() > 29.9, "the bar never goes back to 0 meanwhile");
        QVERIFY(std::abs(player.position() - 30) < 0.15);

        // Five relative steps of 5 s in a row go 25 s, wherever the
        // keyframes are (one every 20 s here), and finishSeek() lands there.
        for (int i = 0; i < 5; ++i)
            player.seekRelative(5);
        QVERIFY(std::abs(player.position() - 55) < 0.15);
        player.finishSeek();
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.position() - 55) < 0.15, qPrintable(QString::number(player.position())));
    }

    // A burst of keyframe seeks (a key held down, a drag) shows a picture
    // as it goes: a seek that comes while one runs waits for its picture,
    // and only the newest waiting one is kept. A keyframe seek that would
    // move the picture against the way the seeks go is not made.
    // seek_longgop.mp4 has a keyframe every 20 s.
    void burstOfKeyframeSeeksShowsPictures()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.pause();
        player.load(media("seek_longgop.mp4"));
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.duration() > 100 && player.isPaused() && !player.isSeeking(), kTimeoutMs);
        QTest::qWait(200);
        QList<double> shown;   // where each picture is, as it comes
        connect(&player, &MpvPlayer::playbackRestarted, this, [&] { shown.append(player.shownPosition()); });

        // Three seeks at once: the first is made, the second waits and is
        // replaced by the third, which is made once the first one's picture
        // is there. Unpaced, each would cancel the one before it and only
        // the last picture would show.
        player.seekTo(25, false);
        player.seekTo(45, false);
        player.seekTo(65, false);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QTest::qWait(100);
        qInfo() << "pictures at" << shown;
        QCOMPARE(shown.size(), 2);
        QVERIFY2(shown[0] > 15 && shown[0] < 45, "the first seek's picture shows");
        QVERIFY2(shown[1] > 55 && shown[1] < 85, "then the last one's");

        // Back to just past the picture: the keyframe there is the one
        // shown, and a seek to it would not move the picture back. It is
        // not made; finishSeek() lands exactly.
        const double at = player.shownPosition();
        shown.clear();
        player.seekTo(at + 1, false);
        QVERIFY(!player.isSeeking());
        QTest::qWait(300);
        QVERIFY2(shown.isEmpty(), qPrintable(QString::number(shown.value(0))));
        player.finishSeek();
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.position() - (at + 1)) < 0.15, qPrintable(QString::number(player.position())));
    }

    // While a seek runs during playback, the bar is told only where it
    // goes, never the place the picture plays on from before it lands.
    // mpv's reports of that place come late, after the seek was sent: the
    // test holds its thread a moment before each seek so they pile up.
    void playingSeekHoldsBackTheOldPlace()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.load(media("seek_longgop.mp4"));
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.duration() > 100 && player.position() > 0.5 && !player.isSeeking(), kTimeoutMs);
        QSignalSpy position(&player, &MpvPlayer::positionChanged);
        for (double target : {30.0, 75.0, 15.0}) {
            QThread::msleep(150);   // playing on, mpv's reports unread
            const double before = player.shownPosition();
            position.clear();
            player.seek(target);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            for (const QList<QVariant> &args : position)
                QVERIFY2(std::abs(args.first().toDouble() - target) < 1.0,
                         qPrintable(QStringLiteral("seek from %1 to %2: the bar was sent to %3")
                                        .arg(before).arg(target).arg(args.first().toDouble())));
            QTest::qWait(100);
        }
    }

    // A seek sent the moment a file opens (Undo after clearing the list
    // goes back to the old place then) ends with its own picture, not the
    // file's first one: the bar never goes back to the start meanwhile.
    // The case, made sure: the file's first picture is there and its
    // report waits unread when the seek is sent, and mpv is busy with the
    // seek when that report is read.
    void seekAsAFileOpensLandsThere()
    {
        for (int i = 0; i < 3; ++i) {
            MpvPlayer player(MpvPlayer::Mode::Headless);
            showLog(player);
            bool firstPicture = false, seekRuns = false, sent = false;
            int endedEarly = 0;     // the player said done while mpv still sought
            QList<double> sentTo;   // what the bar was told after the seek
            connect(&player, &MpvPlayer::fileLoaded, this, [&] {
                firstPicture = holdmpv::untilSeeking(player, false);
                // 195 frames from the keyframe, at most 100 a second: a fast
                // computer was done before this thread looked.
                player.setMpvProperty(QStringLiteral("hr-seek-framedrop"), false);
                player.setMpvProperty(QStringLiteral("vf"), QStringLiteral("lavfi=[realtime=speed=10]"));
                player.seek(19.5);
                sent = true;
                seekRuns = holdmpv::untilSeeking(player, true);
            });
            connect(&player, &MpvPlayer::playbackRestarted, this, [&] {
                if (sent && !player.isSeeking() && player.getMpvProperty(QStringLiteral("seeking")).toBool())
                    ++endedEarly;
            });
            connect(&player, &MpvPlayer::positionChanged, this, [&](double v) {
                if (sent)
                    sentTo.append(v);
            });
            player.pause();
            player.load(media("seek_longgop.mp4"));
            QTRY_VERIFY_WITH_TIMEOUT(sent && !player.isSeeking(), kTimeoutMs);
            QVERIFY(firstPicture && seekRuns);
            QCOMPARE(endedEarly, 0);
            QTest::qWait(50);   // mpv's late reports of where the picture was
            const double at = player.getMpvProperty(QStringLiteral("time-pos")).toDouble();
            QVERIFY2(std::abs(at - 19.5) < 0.15, qPrintable(QStringLiteral("try %1: ended with the picture at %2").arg(i).arg(at)));
            for (double v : std::as_const(sentTo))
                QVERIFY2(v > 19.4, qPrintable(QStringLiteral("try %1: the bar went to %2").arg(i).arg(v)));
        }
    }

    // A keyframe seek sent the moment a film opens, right after a seek in
    // the file before (dragging the bar just after Next), ends with its own
    // picture, at a keyframe, not with the film's first picture. mpv holds
    // a seek that comes within 0.3 s of its last one until the new film's
    // first picture shows; with no sound to wait for, it reports that
    // picture after it took the seek, and runs the seek only then. Taken as
    // the seek's, it told 0:25, the place asked for, with the picture at
    // the keyframe at 0:20; a drag step then was judged from 0:25.
    // seek_longgop.mp4 has no sound and a keyframe every 20 s. How often mpv
    // takes the seek before that picture depends on the computer: on a
    // quiet one, most runs of six rounds met it before the mend.
    void keyframeSeekAsAFilmOpensAfterASeekEndsOnItsPicture()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        player.pause();
        bool armed = false, sent = false, ended = false;
        int restarts = 0, restartsAtTheEnd = 0;
        double endedAt = -1;
        connect(&player, &MpvPlayer::fileLoaded, this, [&] {
            if (!std::exchange(armed, false))
                return;
            player.seekTo(25, false);
            sent = true;
        });
        // The seek's end tells the place (endSeek()), and only then the
        // restart that ended it is passed on.
        connect(&player, &MpvPlayer::positionChanged, this, [&] {
            if (sent && !ended && !player.isSeeking()) {
                ended = true;
                restartsAtTheEnd = restarts;
                endedAt = player.position();
            }
        });
        connect(&player, &MpvPlayer::playbackRestarted, this, [&] {
            if (sent)
                ++restarts;
        });
        for (int i = 0; i < 6; ++i) {
            QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
            player.load(media("tone.opus"));
            QVERIFY(loaded.wait(kTimeoutMs));
            player.seekTo(1, true);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            sent = ended = false;
            restarts = restartsAtTheEnd = 0;
            armed = true;
            player.load(media("seek_longgop.mp4"));
            QTRY_VERIFY_WITH_TIMEOUT(ended, kTimeoutMs);
            // mpv's last picture shown, and its report of it read: no
            // restart may come after the one that ended the seek.
            QVERIFY(holdmpv::untilSeeking(player, false));
            QTest::qWait(30);
            QVERIFY2(std::abs(endedAt - 25) > 2 && std::abs(endedAt - 25) < 20,
                     qPrintable(QStringLiteral("round %1: a keyframe seek to 0:25 ended at %2").arg(i).arg(endedAt)));
            QVERIFY2(restarts - restartsAtTheEnd <= 1,
                     qPrintable(QStringLiteral("round %1: the seek ended before its own picture (%2 restarts after it)")
                                    .arg(i).arg(restarts - restartsAtTheEnd - 1)));
        }
    }

    // A seek just after switching from a short file to a long one (the
    // previous item, then a key at once) goes where it was asked, not to
    // the short file's end. mpv reports the new file's length only after
    // "file loaded", and on a busy computer some time after it (held back
    // here): until then the player must not cut seeks to the old length.
    void seekRightAfterSwitchUsesTheNewLength()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.pause();
        player.load(media("clip_160x90.mp4"));   // 2 s long
        QTRY_VERIFY_WITH_TIMEOUT(qAbs(player.duration() - 2.0) < 0.1, kTimeoutMs);
        player.seek(1.5);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking() && qAbs(player.position() - 1.5) < 0.05, kTimeoutMs);

        double lengthWhenLoaded = -1, placeWhenLoaded = -1, aimedAt = -1;
        QObject context;
        connect(&player, &MpvPlayer::fileLoaded, &context, [&](const QString &path) {
            if (path != media("clip_30s.mp4"))
                return;
            lengthWhenLoaded = player.duration();
            placeWhenLoaded = player.position();
            player.seek(12);
            aimedAt = player.position();   // the target, while the seek runs
        });
        player.load(media("clip_30s.mp4"));
        // Its reports ("file loaded", then its length) wait unread together.
        QVERIFY(holdmpv::untilPlaying(player, media("clip_30s.mp4")));
        QTRY_VERIFY_WITH_TIMEOUT(aimedAt >= 0, kTimeoutMs);
        qInfo("at \"file loaded\": length %.2f s, place %.2f s; a seek to 12 s aimed at %.2f s",
              lengthWhenLoaded, placeWhenLoaded, aimedAt);
        QCOMPARE(aimedAt, 12.0);
        QVERIFY2(qAbs(lengthWhenLoaded - 2.0) > 0.1, "the length was still the last file's");
        QVERIFY2(placeWhenLoaded < 1.0, "the place was still in the last file");
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QTRY_VERIFY2_WITH_TIMEOUT(qAbs(player.position() - 12.0) < 0.1,
                                  qPrintable(QString::number(player.position())), kTimeoutMs);
        QTRY_VERIFY_WITH_TIMEOUT(qAbs(player.duration() - 30.0) < 0.1, kTimeoutMs);

        // The next file is just as long: its length is known too. mpv
        // reports the length only when it changes, and on a busy computer
        // the "no length" between two files can go unseen, so a file as
        // long as the last one may get no report at all: here mpv sends
        // none.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString same = dir.filePath(QStringLiteral("same_30s.mp4"));
        QVERIFY(QFile::copy(media("clip_30s.mp4"), same));
        QCOMPARE(mpv_unobserve_property(player.handle(), MpvPlayer::kLengthReportId), 1);
        player.load(same);
        QTRY_VERIFY2_WITH_TIMEOUT(player.currentFile() == same && player.position() < 1.0,
                                  qPrintable(QStringLiteral("%1 at %2 s").arg(player.currentFile()).arg(player.position())),
                                  kTimeoutMs);
        QTRY_VERIFY2_WITH_TIMEOUT(qAbs(player.duration() - 30.0) < 0.1,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
    }

    // Exact seeks a few milliseconds apart (faster than any hand): each
    // ends with its own picture, so none is taken for one that "landed
    // late", which would make every later seek in the file start earlier
    // and decode more.
    void quickExactSeeksAreNotTakenForLate()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.pause();
        player.load(media("seek_longgop.mp4"));
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.duration() > 100 && player.isPaused() && !player.isSeeking(), kTimeoutMs);
        for (double target = 115; target > 5; target -= 3) {
            player.seek(target);
            QTest::qWait(5);
        }
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QCOMPARE(player.getMpvProperty(QStringLiteral("hr-seek-demuxer-offset")).toDouble(), 0.0);
        QVERIFY2(std::abs(player.position() - 7) < 0.15, qPrintable(QString::number(player.position())));
    }

    // A slow seek (a big 4K file, a file on a network drive) is never cut
    // short. The player ends a seek mpv took but sent no playback-restart
    // for (seekThatCantBeMadeEnds()) only once mpv is no longer seeking, a
    // second after it took it. Slow on any machine: a filter lets mpv
    // decode at most 10 times as fast as the file plays, and every frame
    // from the keyframe on goes through it (hr-seek-framedrop=no), so the
    // exact seek to 19.5 s, 195 frames past its keyframe, takes about 2 s.
    void slowSeekIsNotCutShort()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("hr-seek-framedrop"), false);
        player.setMpvProperty(QStringLiteral("vf"), QStringLiteral("lavfi=[realtime=speed=10]"));
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
        player.pause();
        player.load(media("seek_longgop.mp4"));
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.duration() > 100 && player.isPaused() && !player.isSeeking()
                                     && !restarted.isEmpty(), kTimeoutMs);
        restarted.clear();
        int endedEarly = 0;     // the player said done while mpv still sought
        QList<double> sentTo;   // what the bar was told after the seek
        connect(&player, &MpvPlayer::positionChanged, this, [&](double v) {
            sentTo.append(v);
            if (!player.isSeeking() && player.getMpvProperty(QStringLiteral("seeking")).toBool())
                ++endedEarly;
        });
        QElapsedTimer clock;
        clock.start();
        player.seek(19.5);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), 20000);
        const qint64 took = clock.elapsed();
        qInfo("the exact seek ended after %lld ms", took);
        QCOMPARE(endedEarly, 0);
        QVERIFY2(!player.getMpvProperty(QStringLiteral("seeking")).toBool(), "mpv was still seeking");
        QCOMPARE(restarted.size(), 1);   // it ended with its own picture
        for (double v : std::as_const(sentTo))
            QVERIFY2(v > 19.4, qPrintable(QStringLiteral("the bar went to %1").arg(v)));
        const double at = player.getMpvProperty(QStringLiteral("time-pos")).toDouble();
        QVERIFY2(std::abs(at - 19.5) < 0.15, qPrintable(QString::number(at)));
        // The filter made the seek slower than the player's one-second wait;
        // without it this test would prove nothing.
        QVERIFY2(took > 1500, qPrintable(QString::number(took)));
    }

    // A live stream, or a file read from a pipe, can't be seeked beyond
    // what mpv has read. mpv then drops the seek ("Cannot seek in this
    // stream") and sends no playback-restart; the seek must still end, or
    // the clock and bar would stay at the target until the next file. With
    // mpv's log off, the player sees it a second later by itself.
    void seekThatCantBeMadeEnds()
    {
#ifdef Q_OS_WIN
        VP_SKIP("reads the file through a POSIX pipe (fd://)");
#else
        for (const char *log : {"", "no"}) {
            qputenv("VP_MPV_LOG", log);
            MpvPlayer player(MpvPlayer::Mode::Headless);
            qunsetenv("VP_MPV_LOG");
            QFile file(media("seek_gop10s.ts"));
            QVERIFY(file.open(QIODevice::ReadOnly));
            // The first 90 KB of the 25 s file (about 13 s) go down a pipe
            // that stays open: what comes after is not there yet.
            const QByteArray part = file.read(90000);
            int fds[2];
            QVERIFY(::pipe(fds) == 0);
            std::thread writer([fd = fds[1], part] {
                for (qsizetype done = 0; done < part.size();) {
                    const ssize_t n = ::write(fd, part.constData() + done, size_t(part.size() - done));
                    if (n <= 0)
                        break;
                    done += n;
                }
            });
            struct Closer {
                int fd;
                std::thread &writer;
                ~Closer() { writer.join(); ::close(fd); }
            } closer{fds[1], writer};

            QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
            QSignalSpy position(&player, &MpvPlayer::positionChanged);
            player.pause();
            const QString pipe = QStringLiteral("fdclose://%1").arg(fds[0]);
            mpvtesthooks::openLink(pipe);   // the player opens no such links
            const auto undo = qScopeGuard([] { mpvtesthooks::openLink({}); });
            player.load(pipe);
            QVERIFY(loaded.wait(kTimeoutMs));
            QTRY_VERIFY_WITH_TIMEOUT(player.isPaused() && !player.isSeeking(), kTimeoutMs);
            QTest::qWait(300);
            const double at = player.shownPosition();
            QVERIFY(at < 2);
            // An exact seek (a key press), then a keyframe one (a drag);
            // without the log, the first is enough.
            for (bool exact : {true, false}) {
                if (!exact && *log != '\0')
                    break;
                position.clear();
                QElapsedTimer clock;
                clock.start();
                // Past what was read (the length mpv knows grows with it).
                const double target = player.duration();
                QVERIFY2(target > at + 8, qPrintable(QString::number(target)));
                player.seekTo(target, exact);
                QCOMPARE(player.position(), target);
                QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), 3000);
                const qint64 took = clock.elapsed();
                qInfo("log '%s', %s seek: ended after %lld ms", log, exact ? "exact" : "keyframe", took);
                if (*log == '\0')
                    QVERIFY2(took < 900, "mpv's log says so at once");
                else   // not sooner: mpv may not have run a seek it took yet
                    QVERIFY2(took >= 1000, qPrintable(QStringLiteral("gave up after %1 ms").arg(took)));
                QVERIFY2(std::abs(player.position() - at) < 0.15, qPrintable(QString::number(player.position())));
                QVERIFY(!position.isEmpty());
                QVERIFY2(std::abs(position.last().first().toDouble() - at) < 0.15, "the bar goes back to the picture");
                // The picture stayed: there is nothing for finishSeek() to
                // land, and relative seeks count from the picture again.
                QVERIFY(!player.isKeyframeSeek());
            }
            // A relative seek counts from the picture, not from the place
            // that couldn't be reached.
            player.seekRelative(1.0, /*exact=*/true);
            QVERIFY2(std::abs(player.position() - (at + 1.0)) < 0.15, qPrintable(QString::number(player.position())));
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            QVERIFY2(std::abs(player.position() - (at + 1.0)) < 0.15, qPrintable(QString::number(player.position())));
            // A seek back, within what was read, is made as usual.
            player.seek(0.5);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            QVERIFY2(std::abs(player.position() - 0.5) < 0.15, qPrintable(QString::number(player.position())));
            player.stop();
        }
#endif
    }

    // A VBR MP3 without a Xing header doesn't say its length; FFmpeg
    // guesses about 23 s for this 12 s file. The player counts its frames.
    void vbrMp3WithoutHeaderHasItsTrueLength()
    {
        const std::optional<double> scanned = medialength::scanMpegAudio(media("vbr_noxing.mp3"));
        QVERIFY(scanned);
        QVERIFY2(std::abs(*scanned - 12.0) < 0.1, qPrintable(QString::number(*scanned)));
        QVERIFY(!medialength::scanMpegAudio(media("clip_160x90.mp4")));
        QVERIFY(!medialength::scanMpegAudio(media("not_media.txt")));

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.pause();
        player.load(media("vbr_noxing.mp3"));
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - 12.0) < 0.1,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
    }

    // On a network drive, one look at a file on disk (its size) can take a
    // second or more: a NAS whose disks are waking up, a share on slow
    // Wi-Fi busy with the video's own data. The player looks at each file
    // as it starts (checkLength()); the window's thread must not wait for
    // that answer. Nor must what doesn't need it: counting an MP3's frames,
    // and telling a file that can't be seeked in (raw H.264: a seek ends
    // playback), which must hold from the start, before any seek is made.
    void aSlowLookAtTheDiskDoesNotHoldTheWindow()
    {
        constexpr int kLookMs = 1500;
        MpvPlayer::setFileLookDelayForTests(kLookMs);
        const auto undo = qScopeGuard([] { MpvPlayer::setFileLookDelayForTests(0); });
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.pause();

        // The longest time the event loop didn't run, from each load until
        // the look has surely answered.
        threadstall::Watch stall;
        QElapsedTimer clock;
        clock.start();
        stall.start();

        player.load(media("vbr_noxing.mp3"));
        QVERIFY(loaded.wait(kTimeoutMs));
        qint64 loadedAt = clock.elapsed();
        // Counted well before the look answers (a fast machine: about
        // 50 ms after loading).
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - 12.0) < 0.1,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        const qint64 countedMs = clock.elapsed() - loadedAt;

        player.load(media("raw_160x90.h264"));
        QVERIFY(loaded.wait(kTimeoutMs));
        loadedAt = clock.elapsed();
        QTRY_VERIFY_WITH_TIMEOUT(!player.canSeek(), kTimeoutMs);
        const qint64 noSeekMs = clock.elapsed() - loadedAt;
        QTest::qWait(int(std::max<qint64>(0, kLookMs + 300 - (clock.elapsed() - loadedAt))));
        QVERIFY(!player.canSeek());   // still, after the look answered
        stall.stop();
        player.stop();

        // A busy shared machine holds a thread back now and then; nowhere
        // near the look's 1.5 s. On Linux the message says how the stop was
        // spent: mostly waiting for a CPU is the machine, not the app.
        QVERIFY2(stall.longest() < 700,
                 qPrintable(QStringLiteral("the window's thread stopped for %1 ms%2")
                                .arg(stall.longest())
                                .arg(stall.said())));
        QVERIFY2(countedMs < kLookMs - 500,
                 qPrintable(QStringLiteral("the MP3 was counted %1 ms after loading").arg(countedMs)));
        QVERIFY2(noSeekMs < kLookMs - 500,
                 qPrintable(QStringLiteral("seeking was turned off %1 ms after loading").arg(noSeekMs)));
    }

    // A file that fails is reported once a look at it says why (is it still
    // there?), and that look is taken on a thread of its own: on a network
    // share that has just dropped it can wait for the network timeout. So
    // loadFailed(), then endOfFile(Error), come late, and the window's
    // thread goes on meanwhile. If another file is asked for, or playback
    // is stopped, before the answer, its end doesn't come (a playlist would
    // move on past what the user asked for); its note does, unless the same
    // file was asked for again, which reports for itself (also once it has
    // played and another file is asked for after it), or a fresh start (a
    // new list, a row picked) came since, which it says nothing of.
    void aFailedFileIsReportedOnceTheDiskSaysWhy()
    {
        constexpr int kLookMs = 2000;
        MpvPlayer::setFileLookDelayForTests(kLookMs);
        const auto undo = qScopeGuard([] { MpvPlayer::setFileLookDelayForTests(0); });
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // One player each, side by side, so the waits for the look overlap:
        // left alone, another file asked for, the same file asked for again
        // (it is back), stopped, the same file asked for again and then
        // another, a fresh start with another file.
        enum { Alone, Other, Again, Stopped, AgainThenOther, Fresh, Count };
        std::vector<QStringList> events(Count);
        std::vector<int> mpvFailed(Count, 0);
        std::vector<std::unique_ptr<MpvPlayer>> players;   // after what they report into, so gone first
        QStringList gone;
        for (int i = 0; i < Count; ++i) {
            gone.append(dir.filePath(QStringLiteral("gone %1.mp4").arg(i)));
            players.push_back(std::make_unique<MpvPlayer>(MpvPlayer::Mode::Headless));
            MpvPlayer *player = players.back().get();
            showLog(*player);
            player->pause();
            connect(player, &MpvPlayer::loadFailed, this, [&events, i](const QString &path, const QString &why) {
                events[i].append(QStringLiteral("failed %1: %2").arg(QFileInfo(path).fileName(), why));
            });
            connect(player, &MpvPlayer::endOfFile, this, [&events, i](MpvPlayer::EndReason reason, const QString &path) {
                if (reason == MpvPlayer::EndReason::Error)
                    events[i].append(QStringLiteral("error end %1").arg(QFileInfo(path).fileName()));
            });
            // mpv's own word that it couldn't open it, which comes just
            // before its end of the file.
            connect(player, &MpvPlayer::logMessage, this, [&mpvFailed, i](const QString &, const QString &text) {
                if (text.contains(QLatin1String("Failed to open")))
                    ++mpvFailed[i];
            });
        }

        // The longest time the event loop didn't run.
        threadstall::Watch stall;
        QElapsedTimer clock;
        clock.start();
        stall.start();

        for (int i = 0; i < Count; ++i)
            players[i]->load(gone.at(i));
        QTRY_VERIFY_WITH_TIMEOUT(std::all_of(mpvFailed.begin(), mpvFailed.end(), [](int n) { return n > 0; }),
                                 kTimeoutMs);
        QTest::qWait(100);   // its end, read right after
        const qint64 failedAt = clock.elapsed();
        for (int i = 0; i < Count; ++i)
            QVERIFY2(events[i].isEmpty(), qPrintable(events[i].join(QStringLiteral("; "))));   // the look takes 2 s

        QSignalSpy loadedOther(players[Other].get(), &MpvPlayer::fileLoaded);
        players[Other]->load(media("clip_160x90.mp4"));
        QVERIFY(QFile::copy(media("clip_160x90.mp4"), gone.at(Again)));
        QSignalSpy loadedAgain(players[Again].get(), &MpvPlayer::fileLoaded);
        players[Again]->load(gone.at(Again));
        players[Stopped]->stop();
        QVERIFY(QFile::copy(media("clip_160x90.mp4"), gone.at(AgainThenOther)));
        QSignalSpy loadedAgainThenOther(players[AgainThenOther].get(), &MpvPlayer::fileLoaded);
        players[AgainThenOther]->load(gone.at(AgainThenOther));
        QSignalSpy loadedFresh(players[Fresh].get(), &MpvPlayer::fileLoaded);
        players[Fresh]->forgetEarlierFailures();
        players[Fresh]->load(media("clip_160x90.mp4"));
        QVERIFY(loadedOther.wait(kTimeoutMs));
        QTRY_COMPARE_WITH_TIMEOUT(loadedAgain.count(), 1, kTimeoutMs);
        QTRY_COMPARE_WITH_TIMEOUT(loadedFresh.count(), 1, kTimeoutMs);
        // It played after all; then another file is asked for, still
        // before the look at its first try has answered.
        QTRY_COMPARE_WITH_TIMEOUT(loadedAgainThenOther.count(), 1, kTimeoutMs);
        QCOMPARE(loadedAgainThenOther.first().at(0).toString(), gone.at(AgainThenOther));
        players[AgainThenOther]->load(media("clip_160x90.mp4"));
        QTRY_COMPARE_WITH_TIMEOUT(loadedAgainThenOther.count(), 2, kTimeoutMs);
        QVERIFY2(clock.elapsed() - failedAt < kLookMs - 500, "mpv took too long to load the other files");
        for (int i = 0; i < Count; ++i)
            QVERIFY2(events[i].isEmpty(), qPrintable(events[i].join(QStringLiteral("; "))));

        const QString why = MpvPlayer::goneReason();
        QTRY_COMPARE_WITH_TIMEOUT(events[Alone],
                                  QStringList({QStringLiteral("failed gone 0.mp4: ") + why,
                                               QStringLiteral("error end gone 0.mp4")}),
                                  kTimeoutMs);
        QTRY_COMPARE_WITH_TIMEOUT(events[Stopped], QStringList({QStringLiteral("failed gone 3.mp4: ") + why}),
                                  kTimeoutMs);
        QTRY_COMPARE_WITH_TIMEOUT(events[Other], QStringList({QStringLiteral("failed gone 1.mp4: ") + why}),
                                  kTimeoutMs);
        QTest::qWait(300);   // nothing more comes
        QCOMPARE(events[Alone].size(), 2);
        QCOMPARE(events[Other].size(), 1);
        QCOMPARE(events[Stopped].size(), 1);
        QVERIFY2(events[Again].isEmpty(), qPrintable(events[Again].join(QStringLiteral("; "))));
        QVERIFY2(events[AgainThenOther].isEmpty(), qPrintable(events[AgainThenOther].join(QStringLiteral("; "))));
        QVERIFY2(events[Fresh].isEmpty(), qPrintable(events[Fresh].join(QStringLiteral("; "))));
        QCOMPARE(players[Again]->currentFile(), gone.at(Again));
        QVERIFY(!players[Again]->isIdle());
        stall.stop();
        for (auto &player : players)
            player->stop();
        // A busy shared machine holds a thread back now and then; nowhere
        // near the look's 2 s. On Linux the message says how the stop was
        // spent: mostly waiting for a CPU is the machine, not the app.
        QVERIFY2(stall.longest() < 700,
                 qPrintable(QStringLiteral("the window's thread stopped for %1 ms%2")
                                .arg(stall.longest())
                                .arg(stall.said())));
    }

    // An MP3's count asks to go on at every frame, and every 64 KB across
    // a stretch with no frame (damage, a big picture in a tag): on a slow
    // drive the stretch takes its time to read too, and the app's exit
    // waits for the count otherwise. Told to stop, it stops there.
    void mpegAudioScanAsksAcrossDamage()
    {
        QFile song(media("vbr_noxing.mp3"));
        QVERIFY(song.open(QIODevice::ReadOnly));
        const QByteArray mp3 = song.readAll();
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("damaged.mp3"));
        QVERIFY(writeFile(path, mp3 + QByteArray(4 * 1024 * 1024, '\0') + mp3));
        int asked = 0;
        const std::optional<double> seconds = medialength::scanMpegAudio(path, [&] { return ++asked > 0; });
        QVERIFY2(seconds && std::abs(*seconds - 24.0) < 0.2, qPrintable(QString::number(seconds.value_or(-1))));
        // 2 x 462 frames, and 64 edges of 64 KB in the damage
        QVERIFY2(asked >= 2 * 462 + 63, qPrintable(QString::number(asked)));
        QVERIFY2(asked < 2 * 462 + 80, qPrintable(QString::number(asked)));
        // Told to stop in the damage: no further asks.
        asked = 0;
        QVERIFY(!medialength::scanMpegAudio(path, [&] { return ++asked <= 462 + 10; }));
        QCOMPARE(asked, 462 + 11);
    }

    // An MP3's count asks to go on at every frame. Told to stop at a frame
    // partway, it gives no length at all: what it had counted so far would
    // be too short. (The test above stops it in damage, a different ask.)
    void mpegAudioScanStoppedGivesNoLength()
    {
        const QString path = media("vbr_noxing.mp3");
        int asked = 0;
        const std::optional<double> whole = medialength::scanMpegAudio(path, [&] { return ++asked > 0; });
        QVERIFY2(whole && std::abs(*whole - 12.0) < 0.1, qPrintable(QString::number(whole.value_or(-1))));
        const int all = asked;
        QCOMPARE(all, 462);   // one ask a frame, none for damage
        // Stopped halfway through the frames: no further asks, no length.
        asked = 0;
        QVERIFY(!medialength::scanMpegAudio(path, [&] { return ++asked <= all / 2; }));
        QCOMPARE(asked, all / 2 + 1);
        // Stopped at the very last ask: still no length.
        asked = 0;
        QVERIFY(!medialength::scanMpegAudio(path, [&] { return ++asked < all; }));
        QCOMPARE(asked, all);
    }

    // AMV, as FFmpeg and cheap MP4 players write it: AVI's layout, every
    // list's and the file's size left 0, the main header named `amvh`
    // (microseconds a frame first), the streams' headers empty, and no
    // padding after a chunk of an odd size. FFmpeg states no length for it,
    // and mpv's was how far it had read (1.3 s of a 24 s film as it opened,
    // and Right went 1.4 s): its frames are counted, as an AVI's.
    void amvFramesAreCounted()
    {
        const auto le32 = [](quint32 v) {
            QByteArray b(4, '\0');
            qToLittleEndian(v, b.data());
            return b;
        };
        const auto chunk = [&](const char *id, const QByteArray &body) { return QByteArray(id, 4) + le32(body.size()) + body; };
        const auto list = [&](const char *type, const QByteArray &body) {
            return QByteArray("LIST", 4) + le32(0) + QByteArray(type, 4) + body;
        };
        QByteArray amvh = le32(66667) + QByteArray(52, '\0');   // 15 frames a second
        QByteArray movi;
        for (int i = 0; i < 45; ++i)   // 3 s: odd-sized pictures, and sound after each
            movi += chunk("00dc", QByteArray(301 + 2 * (i % 3), 'p')) + chunk("01wb", QByteArray(735, 's'));
        const QByteArray file = QByteArray("RIFF", 4) + le32(0) + QByteArray("AMV ", 4)
                                + list("hdrl", chunk("amvh", amvh) + list("strl", chunk("strh", QByteArray(56, '\0'))
                                                                                    + chunk("strf", QByteArray(36, '\0')))
                                                   + list("strl", chunk("strh", QByteArray(48, '\0'))
                                                                      + chunk("strf", QByteArray(20, '\0'))))
                                + list("movi", movi) + QByteArray("AMV_END_", 8);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("player.amv"));
        QVERIFY(writeFile(path, file));
        const std::optional<double> counted = medialength::scanAvi(path);
        QVERIFY(counted);
        QVERIFY2(std::abs(*counted - 3.0) < 0.001, qPrintable(QString::number(*counted)));
        // Named AMV but an AVI's form inside: read as an AVI (no frame
        // rate here, so no count).
        QByteArray avi = file;
        avi.replace(8, 4, "AVI ");
        const QString other = dir.filePath(QStringLiteral("other.amv"));
        QVERIFY(writeFile(other, avi));
        QVERIFY(!medialength::scanAvi(other));
    }

    // An AVI written to a pipe never gets its header filled in: it claims
    // 2^30 frames, and FFmpeg says 76 minutes for this 12 s file. The
    // player counts its frames.
    void aviWithoutHeaderHasItsTrueLength()
    {
        const std::optional<double> scanned = medialength::scanAvi(media("noindex.avi"));
        QVERIFY(scanned);
        QVERIFY2(std::abs(*scanned - 12.0) < 0.15, qPrintable(QString::number(*scanned)));
        QVERIFY(!medialength::scanAvi(media("clip_160x90.mp4")));
        QVERIFY(!medialength::scanAvi(media("not_media.txt")));

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.pause();
        player.load(media("noindex.avi"));
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - 12.0) < 0.15,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        // A seek near the end lands there.
        player.seek(10);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.position() - 10) < 0.15, qPrintable(QString::number(player.position())));
    }

    // An interrupted download or copy keeps its header, which states the
    // whole length: mpv took that, so the seek bar spanned the whole film,
    // and a click past where the file stops ended it (in a list, the next
    // file played). The player looks for the last whole frame instead.
    // clip_30s_sound: 30 s with sound, a keyframe every 2 s; cut at a part
    // of its bytes, the last whole frame is where FFmpeg's reader stops.
    void cutShortFileLengthIsWhatIsThere_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<double>("part");
        QTest::addColumn<double>("seconds");
        QTest::newRow("mkv, a quarter") << "clip_30s_sound.mkv" << 0.25 << 7.3;
        QTest::newRow("mkv, half") << "clip_30s_sound.mkv" << 0.5 << 15.0;
        QTest::newRow("mkv, 90 %") << "clip_30s_sound.mkv" << 0.9 << 27.0;
        QTest::newRow("mp4, a quarter") << "clip_30s_sound.mp4" << 0.25 << 5.4;
        QTest::newRow("mp4, half") << "clip_30s_sound.mp4" << 0.5 << 13.8;
        QTest::newRow("mp4, 90 %") << "clip_30s_sound.mp4" << 0.9 << 26.7;
        // The video stored whole before the sound (not beside it): cut at
        // three quarters, all of the video is there, and part of the sound.
        // The film lasts as long as the video, not as the sound that is left.
        QTest::newRow("mp4, tracks apart, half") << "clip_30s_sound_apart.mp4" << 0.5 << 26.1;
        QTest::newRow("mp4, tracks apart, 3/4") << "clip_30s_sound_apart.mp4" << 0.75 << 30.0;
    }

    void cutShortFileLengthIsWhatIsThere()
    {
        QFETCH(QString, file);
        QFETCH(double, part);
        QFETCH(double, seconds);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile in(media(qPrintable(file)));
        QVERIFY(in.open(QIODevice::ReadOnly));
        const QByteArray whole = in.readAll();
        const QString path = dir.filePath(file);
        const auto write = [&](qsizetype bytes) {
            QFile out(path);
            return out.open(QIODevice::WriteOnly | QIODevice::Truncate) && out.write(whole.left(bytes)) == bytes;
        };
        QVERIFY(write(qsizetype(whole.size() * part)));
        const std::optional<double> found = medialength::scanCutShort(path);
        QVERIFY(found);
        QVERIFY2(std::abs(*found - seconds) < 0.15, qPrintable(QString::number(*found)));
        // Whole, it is left to mpv; and something else isn't looked at.
        QVERIFY(!medialength::scanCutShort(media(qPrintable(file))));
        QVERIFY(!medialength::scanCutShort(media("not_media.txt")));
        QVERIFY(!medialength::scanCutShort(media("noindex.avi")));
        // Cut anywhere, from inside the header on: never more than the
        // next cut gives (each byte more holds as many whole frames), never
        // past the whole length, and never a crash or a hang.
        double before = 0;
        for (qsizetype bytes = 1; bytes < whole.size(); bytes += 509) {
            QVERIFY(write(bytes));
            const double s = medialength::scanCutShort(path).value_or(0.0);
            QVERIFY2(s >= before && s <= 30.0,
                     qPrintable(QStringLiteral("%1 bytes: %2 s, %3 s at fewer").arg(bytes).arg(s).arg(before)));
            before = s;
        }
        QVERIFY(before > 29.0);
    }

    // An MP4 whose track is shown a while after the film starts: an empty
    // edit, then the track (an edit list of two edits). FFmpeg writes one
    // when it copies a film with B-frames from Matroska (`ffmpeg -i x.mkv
    // -c copy x.mp4`: the video's first picture comes 46 ms in here), and
    // for a track that starts late (the video 5 s late here). Cut short,
    // it has the length of what is there in the film's time, the empty
    // edit counted: where mpv stops playing it (its last frame's start,
    // plus a frame, 0.1 s). Cut by a byte, it lasts as long as mpv plays
    // the whole file: 30.046 s and 35 s (mpv 0.37 says the second lasts
    // 30.046 s as it opens, but plays it to 35 s).
    void cutShortMp4WithALeadingEmptyEditIsCounted_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<double>("part");
        QTest::addColumn<double>("seconds");
        QTest::newRow("copied from mkv, a quarter") << "clip_30s_sound_remuxed.mp4" << 0.25 << 5.446;
        QTest::newRow("copied from mkv, half") << "clip_30s_sound_remuxed.mp4" << 0.5 << 13.846;
        QTest::newRow("copied from mkv, 90 %") << "clip_30s_sound_remuxed.mp4" << 0.9 << 26.746;
        QTest::newRow("copied from mkv, a byte short") << "clip_30s_sound_remuxed.mp4" << -1.0 << 30.046;
        QTest::newRow("video 5 s late, a quarter") << "clip_30s_sound_late.mp4" << 0.25 << 8.1;
        QTest::newRow("video 5 s late, half") << "clip_30s_sound_late.mp4" << 0.5 << 16.1;
        // (mpv plays this one to 29.0 s: the picture just before the cut,
        // which a B-frame cut through follows, doesn't show. So too in a
        // file with no edits: the latest whole frame is counted.)
        QTest::newRow("video 5 s late, 90 %") << "clip_30s_sound_late.mp4" << 0.9 << 29.1;
        QTest::newRow("video 5 s late, a byte short") << "clip_30s_sound_late.mp4" << -1.0 << 35.0;
    }

    void cutShortMp4WithALeadingEmptyEditIsCounted()
    {
        QFETCH(QString, file);
        QFETCH(double, part);
        QFETCH(double, seconds);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile in(media(qPrintable(file)));
        QVERIFY(in.open(QIODevice::ReadOnly));
        const QByteArray whole = in.readAll();
        const QString path = dir.filePath(file);
        {
            QFile out(path);
            QVERIFY(out.open(QIODevice::WriteOnly));
            const qsizetype bytes = part < 0 ? whole.size() - 1 : qsizetype(whole.size() * part);
            QCOMPARE(out.write(whole.left(bytes)), bytes);
        }
        const std::optional<double> found = medialength::scanCutShort(path);
        QVERIFY(found);
        QVERIFY2(std::abs(*found - seconds) < 0.02, qPrintable(QString::number(*found, 'f', 3)));
        // Whole, it is left to mpv.
        QVERIFY(!medialength::scanCutShort(media(qPrintable(file))));
    }

    // A clip cut out of a longer film with its times kept, or a camera's:
    // nothing in it is shown before its fifth second (an empty edit at the
    // start of every track). It plays from 0:00, for as long as it lasts,
    // and a skip lands where it was asked to; it started at 0:05, at its own
    // end, and its length grew as it played. Cut short, it is as much
    // shorter. (clip_30s_sound_late.mp4 without its sound, which starts at
    // once and keeps the wait.)
    void clipWithNothingAtItsStartPlaysFromZero()
    {
        const QString late = media("clip_30s_sound_late.mp4");
        QVERIFY(!localstreams::routeFor(late).findStart);
        QFile in(late);
        QVERIFY(in.open(QIODevice::ReadOnly));
        QByteArray bytes = in.readAll();
        const qsizetype sound = bytes.lastIndexOf("trak");
        QVERIFY(sound > bytes.indexOf("trak"));
        bytes.replace(sound, 4, "free");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("cut out.mp4"));
        QVERIFY(writeAsOf(path, bytes, 60));
        MpvPlayer player(MpvPlayer::Mode::Headless);
        player.pause();
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.load(path);
        QTRY_VERIFY_WITH_TIMEOUT(!loaded.isEmpty() && player.duration() > 0, kTimeoutMs);
        QVERIFY2(std::abs(player.duration() - 30.0) < 0.05, qPrintable(QString::number(player.duration())));
        QVERIFY2(player.position() < 0.05, qPrintable(QString::number(player.position())));
        player.seek(20.0);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.position() - 20.0) < 0.15, qPrintable(QString::number(player.position())));
        QVERIFY2(std::abs(player.duration() - 30.0) < 0.05, qPrintable(QString::number(player.duration())));

        const QString half = dir.filePath(QStringLiteral("half.mp4"));
        QVERIFY(localstreams::routeFor(path).findStart);
        QVERIFY(writeAsOf(half, bytes.left(bytes.size() / 2), 60));
        // Under a camera's name for an MP4, too.
        const QString camera = dir.filePath(QStringLiteral("camera.insv"));
        QVERIFY(writeAsOf(camera, bytes.left(bytes.size() / 2), 60));
        QVERIFY(localstreams::routeFor(camera).findStart);
        // (Played, too: which names are looked at is asked before that.)
        const QString whole = dir.filePath(QStringLiteral("whole.insv"));
        QVERIFY(writeAsOf(whole, bytes, 60));
        loaded.clear();
        player.load(whole);
        QTRY_VERIFY_WITH_TIMEOUT(!loaded.isEmpty() && player.duration() > 0, kTimeoutMs);
        QVERIFY2(std::abs(player.duration() - 30.0) < 0.05, qPrintable(QString::number(player.duration())));
        QVERIFY2(player.position() < 0.05, qPrintable(QString::number(player.position())));
        QCOMPARE(medialength::scanCutShort(camera).value_or(-1), medialength::scanCutShort(half).value_or(-2));
        const double there = medialength::scanCutShort(half).value_or(-1);
        QVERIFY2(std::abs(there - 11.1) < 0.02, qPrintable(QString::number(there)));   // 16.1 with the wait
    }

    // Any other edit list shows frames at times that can't be told from
    // where they lie in the file, or that mpv doesn't show as the list
    // says: such a file is left to mpv, cut short or not, rather than given
    // a wrong length. The video's list of clip_30s_sound_late.mp4 (an
    // empty edit of 5 s, then the track from its start), changed. Two
    // empty edits, 2 s and 3 s, then the track: mpv (FFmpeg's reader with
    // advanced_editlist off) counts only the first, and shows the track
    // from its media time 0, so its pictures from 2.2 s to 32.1 s, not
    // from 5 s to 34.9 s as the list says.
    void cutShortMp4WithOtherEditsIsLeftToMpv_data()
    {
        QTest::addColumn<QString>("change");
        QTest::newRow("as it is: counted") << "none";
        QTest::newRow("two stretches of the track") << "twoStretches";
        QTest::newRow("the empty edit after the track") << "emptyAfter";
        QTest::newRow("the track at half speed") << "halfSpeed";
        QTest::newRow("only the empty edit") << "onlyEmpty";
        QTest::newRow("two empty edits, then the track") << "twoEmpty";
    }

    void cutShortMp4WithOtherEditsIsLeftToMpv()
    {
        QFETCH(QString, change);
        QFile in(media("clip_30s_sound_late.mp4"));
        QVERIFY(in.open(QIODevice::ReadOnly));
        QByteArray bytes = in.readAll();
        // The first edit list is the video's: its two edits, 12 bytes each
        // (duration, media time, speed), past the box's header, version
        // and flags, and count.
        const qsizetype elst = bytes.indexOf("elst");
        QVERIFY(elst > 0);
        const qsizetype count = elst + 8, first = elst + 12, second = elst + 24;
        auto be32At = [&](qsizetype at) {
            return quint32(uchar(bytes[at])) << 24 | quint32(uchar(bytes[at + 1])) << 16
                   | quint32(uchar(bytes[at + 2])) << 8 | quint32(uchar(bytes[at + 3]));
        };
        auto setBe32 = [&](qsizetype at, quint32 v) {
            for (int i = 0; i < 4; ++i)
                bytes[at + i] = char(v >> (24 - 8 * i));
        };
        QCOMPARE(be32At(count), 2u);
        QCOMPARE(be32At(first + 4), 0xFFFFFFFFu);   // empty
        QCOMPARE(be32At(second + 4), 2048u);        // the track, from its first picture shown
        if (change == u"twoStretches") {
            setBe32(first + 4, 0);
        } else if (change == u"emptyAfter") {
            const QByteArray empty = bytes.mid(first, 12);
            bytes.replace(first, 12, bytes.mid(second, 12));
            bytes.replace(second, 12, empty);
        } else if (change == u"halfSpeed") {
            setBe32(second + 8, 0x00008000);
        } else if (change == u"onlyEmpty") {
            setBe32(count, 1);
        } else if (change == u"twoEmpty") {
            // An edit of 12 bytes put in first: each box it is in, and
            // each chunk's place in the file (the frames come after the
            // tables), 12 bytes on.
            QByteArray empty(12, '\0');
            bytes.insert(first, empty);
            setBe32(first, 2000);
            setBe32(first + 4, 0xFFFFFFFF);
            setBe32(first + 8, 0x00010000);
            setBe32(count, 3);
            setBe32(second, 3000);   // the 5 s empty edit, now second: 3 s
            const qsizetype moov = bytes.indexOf("moov") - 4;
            for (const qsizetype box : {moov, bytes.lastIndexOf("trak", elst) - 4,
                                        bytes.lastIndexOf("edts", elst) - 4, elst - 4})
                setBe32(box, be32At(box) + 12);
            const qsizetype moovEnd = moov + be32At(moov);
            for (qsizetype stco = bytes.indexOf("stco", moov); stco > 0 && stco < moovEnd;
                 stco = bytes.indexOf("stco", stco + 4)) {
                for (quint32 i = 0; i < be32At(stco + 8); ++i)
                    setBe32(stco + 12 + 4 * i, be32At(stco + 12 + 4 * i) + 12);
            }
        }
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("edited.mp4"));
        for (const double part : {0.25, 0.5, 0.9}) {
            QFile out(path);
            QVERIFY(out.open(QIODevice::WriteOnly | QIODevice::Truncate));
            const qsizetype n = qsizetype(bytes.size() * part);
            QCOMPARE(out.write(bytes.left(n)), n);
            out.close();
            QCOMPARE(medialength::statesMoreThanIsThere(path), std::optional<bool>(true));   // its boxes hold
            const std::optional<double> found = medialength::scanCutShort(path);
            if (change == u"none")
                QVERIFY2(found && *found > 5, qPrintable(QStringLiteral("%1: %2 s").arg(part).arg(found.value_or(0))));
            else
                QVERIFY2(!found, qPrintable(QStringLiteral("%1: %2 s").arg(part).arg(found.value_or(0))));
        }
    }

    // A download of an MP4 copied from Matroska (its video's edit list: an
    // empty edit, then the track), still being written as it plays, with
    // mpv's cache on (a network drive): found cut short as it opens, like
    // any MP4, and played on as it grows, a part at a time while playback
    // follows, to its own end, with nothing said about it being cut short.
    // (Before such edit lists were followed, it kept the length it states,
    // and ended where playback caught up with mpv's first read.)
    //
    // Under Wine it is left out, and says so (skipped): mpv can't read on
    // there, as in grownAfterItsOldEndWasReadPlaysToItsEnd. The half that
    // is there (67 KB) fits in mpv's own read buffer (128 KB): mpv reads it
    // in one go, meets its end, and makes every later seek in that buffer,
    // so none reaches the C runtime, and Wine's (9.0) answers each read
    // after that end with nothing, however much has come since. (Under
    // Wine 9.0 it passes with only that line of Wine's runtime taken out;
    // a trace of it shows one read to the end, then only "already at
    // EOF", with no seek between.)
    void cutShortMp4CopiedFromMatroskaPlaysOnAsItGrows()
    {
        if (underWine())
            VP_SKIP("left out under Wine, whose C runtime reads nothing more of a file once a read has met "
                    "its end, until a seek, however it grows (see above)");
        QFile in(media("clip_30s_sound_remuxed.mp4"));
        QVERIFY(in.open(QIODevice::ReadOnly));
        const QByteArray all = in.readAll();
        constexpr double kStated = 30.046;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("download copied.mp4"));
        qsizetype written = 0;
        const auto writeUpTo = [&](qsizetype bytes) {
            QFile out(path);
            if (!out.open(written ? QIODevice::WriteOnly | QIODevice::Append : QIODevice::WriteOnly)
                || out.write(all.mid(written, bytes - written)) != bytes - written)
                return false;
            written = bytes;
            return true;
        };
        QVERIFY(writeUpTo(all.size() / 2));
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        player.setMpvProperty(QStringLiteral("vo"), QStringLiteral("null"));
        player.setMpvProperty(QStringLiteral("cache"), QStringLiteral("yes"));
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QSignalSpy incomplete(&player, &MpvPlayer::fileIncomplete);
        double furthest = 0;
        connect(&player, &MpvPlayer::positionChanged, &player, [&](double at) { furthest = std::max(furthest, at); });
        // Its length as it ends: the player lets go of an ended file's length
        // as mpv reports it gone, which a busy computer may have read by the
        // time the wait for the end returns.
        double lengthAtEnd = -1;
        connect(&player, &MpvPlayer::endOfFile, &player, [&] { lengthAtEnd = player.duration(); });
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        // Found cut short: the length of the half that is there (where mpv
        // stops playing that half: 13.75 s, plus a frame), not the 30 s it
        // states.
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - 13.846) < 0.02,
                                  qPrintable(QString::number(player.duration(), 'f', 3)), kTimeoutMs);
        player.seek(10.0);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        // mpv has read all there is, and holds that end.
        QTRY_VERIFY_WITH_TIMEOUT(player.getMpvProperty(QStringLiteral("demuxer-cache-state"))
                                     .toMap()
                                     .value(QStringLiteral("eof"))
                                     .toBool(),
                                 kTimeoutMs);
        int readOns = 0;
        connect(&player, &MpvPlayer::playbackRestarted, &player, [&] { ++readOns; });
        player.setMpvProperty(QStringLiteral("speed"), 4.0);
        player.play();
        // The rest comes an eighth at a time, each once playback is within
        // 10 s of the end of what is there (2.5 s at this speed): never all
        // at once. While some is still to come its length grows with it.
        double length = player.duration();
        for (const int eighths : {5, 6, 7, 8}) {
            QTRY_VERIFY2_WITH_TIMEOUT(furthest > length - 10,
                                      qPrintable(QStringLiteral("at %1 s of %2 s").arg(furthest).arg(length)),
                                      kTimeoutMs);
            QVERIFY(ended.isEmpty());
            QVERIFY(writeUpTo(all.size() * eighths / 8));
            if (eighths < 8) {
                QTRY_VERIFY2_WITH_TIMEOUT(player.duration() > length + 2 && player.duration() < kStated - 1,
                                          qPrintable(QString::number(player.duration())), kTimeoutMs);
                length = player.duration();
            }
        }
        QVERIFY(ended.wait(kTimeoutMs));
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        QVERIFY2(furthest > kStated - 0.5, qPrintable(QString::number(furthest)));
        QVERIFY2(std::abs(lengthAtEnd - kStated) < 0.15, qPrintable(QString::number(lengthAtEnd)));
        QCOMPARE(incomplete.count(), 0);
        QVERIFY(readOns > 0);
    }

    // The player: such a file has the length of what is there, a seek near
    // its end (a click at 95 % of the bar) lands there and plays on, and its
    // end is still told as early, against the length it states.
    void cutShortFileSeeksWithinWhatIsThere_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<double>("seconds");
        QTest::newRow("mkv") << "clip_30s_sound.mkv" << 27.0;
        QTest::newRow("mp4") << "clip_30s_sound.mp4" << 26.7;
    }

    void cutShortFileSeeksWithinWhatIsThere()
    {
        QFETCH(QString, file);
        QFETCH(double, seconds);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("download ") + file);
        QVERIFY(QFile::copy(media(qPrintable(file)), path));
        {
            QFile cut(path);
            QVERIFY(cut.open(QIODevice::ReadWrite));
            QVERIFY(cut.resize(cut.size() * 9 / 10));
        }
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QSignalSpy incomplete(&player, &MpvPlayer::fileIncomplete);
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - seconds) < 0.15,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        const double target = player.duration() * 0.95;
        player.seek(target);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.position() - target) < 0.15, qPrintable(QString::number(player.position())));
        QTest::qWait(200);
        QVERIFY(ended.isEmpty());
        QVERIFY2(std::abs(player.duration() - seconds) < 0.15, qPrintable(QString::number(player.duration())));
        // Played on to its end: early, as before, against its stated 30 s.
        player.play();
        QVERIFY(ended.wait(kTimeoutMs));
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        QCOMPARE(incomplete.count(), 1);

        // A whole file keeps its own length.
        loaded.clear();
        player.pause();
        player.load(media(qPrintable(file)));
        QVERIFY(loaded.wait(kTimeoutMs));
        QTest::qWait(300);
        QVERIFY2(std::abs(player.duration() - 30.0) < 0.15, qPrintable(QString::number(player.duration())));
    }

    // A download still being written as it opens (wget, curl, a browser
    // that writes under the final name) looks cut short: it has the
    // length of what is there. As it grows, its length grows with it, and
    // once it is whole, it has its own: a seek past where it stood when it
    // opened lands, and its end is no early one.
    void cutShortFileThatGrowsGetsItsLength_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<double>("half");
        QTest::addColumn<bool>("inSteps");   // three quarters first, then the rest
        QTest::newRow("mkv") << "clip_30s_sound.mkv" << 15.0 << false;
        QTest::newRow("mp4") << "clip_30s_sound.mp4" << 13.8 << true;
    }

    void cutShortFileThatGrowsGetsItsLength()
    {
        QFETCH(QString, file);
        QFETCH(double, half);
        QFETCH(bool, inSteps);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile in(media(qPrintable(file)));
        QVERIFY(in.open(QIODevice::ReadOnly));
        const QByteArray whole = in.readAll();
        const QString path = dir.filePath(QStringLiteral("download ") + file);
        qsizetype written = 0;
        const auto writeUpTo = [&](qsizetype bytes) {
            QFile out(path);
            if (!out.open(QIODevice::WriteOnly | QIODevice::Append)
                || out.write(whole.mid(written, bytes - written)) != bytes - written)
                return false;
            written = bytes;
            return true;
        };
        QVERIFY(writeUpTo(whole.size() / 2));
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QSignalSpy incomplete(&player, &MpvPlayer::fileIncomplete);
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - half) < 0.15,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        // Written on to three quarters: still cut, and longer.
        if (inSteps) {
            QVERIFY(writeUpTo(whole.size() * 3 / 4));
            const double threeQuarters = medialength::scanCutShort(path).value_or(0.0);
            QVERIFY2(threeQuarters > half + 3 && threeQuarters < 29, qPrintable(QString::number(threeQuarters)));
            QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - threeQuarters) < 0.15,
                                      qPrintable(QString::number(player.duration())), kTimeoutMs);
        }
        // Whole: its own length, and it is looked at no more.
        QVERIFY(player.watchesCutGrowthForTests());
        QVERIFY(writeUpTo(whole.size()));
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - 30.0) < 0.15,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        QVERIFY(!player.watchesCutGrowthForTests());
        player.seek(29.3);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.position() - 29.3) < 0.15, qPrintable(QString::number(player.position())));
        player.play();
        QVERIFY(ended.wait(kTimeoutMs));
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        QCOMPARE(incomplete.count(), 0);
    }

    // On a network drive mpv reads ahead to the end of what is there (its
    // cache is on for such files: cache=yes here), so a download still
    // being written as it opened has been read to where it then stopped,
    // and mpv's reader keeps that end, before the rest arrives. Once the
    // file is whole it plays to its own end all the same, not to the end
    // it had when it opened, and nothing is said about it being cut short.
    // So too a download that comes in ahead of playback, part by part: mpv
    // reads on only as playback nears what it has read (each read-on is a
    // seek to where it plays), not at each look at the file.
    // (Side by side: each waits for its own reads.)
    //
    // Under Wine it is left out, all of it, and says so (skipped): every
    // case is held at its old end there, and only there. Wine's C runtime
    // (9.0) answers every _read() of a file after one that read nothing
    // with nothing again, until a seek, however much the file has grown
    // since, and no seek of mpv's reaches the runtime once the file has
    // grown. Microsoft's C runtime only does that after a Ctrl+Z in a file
    // read as text: mpv reads it as binary, and reads on as on Linux and
    // macOS. (Each case alone, under Wine 9.0: all five stop at their old
    // end with Wine's runtime as it ships and as rebuilt from its source,
    // and all five pass with that one line of it taken out; a trace of it
    // shows mpv's reader meeting the old end, then only "already at EOF",
    // with no seek between.)
    void grownAfterItsOldEndWasReadPlaysToItsEnd()
    {
        if (underWine())
            VP_SKIP("left out under Wine, whose C runtime reads nothing more of a file once a read has met "
                    "its end, until a seek, however it grows (see above)");
        struct Case {
            const char *file;
            double stated;
            double startAt;   // where playback starts, for the long ones: far before their old end, or near it
            bool inSteps;     // three quarters first; the rest once playback passes the old end
            QString path;
            QByteArray all;
            std::unique_ptr<MpvPlayer> player;
            std::unique_ptr<QSignalSpy> loaded, ended, incomplete;
            double furthest = 0;
            QList<double> readOnAt;   // where each seek after the file grew landed
        };
        Case cases[] = {{"song_6s_320k.mp3", 6.06, 0, false, {}, {}, {}, {}, {}, {}},
                        {"clip_6s.avi", 6.1, 0, false, {}, {}, {}, {}, {}, {}},
                        {"clip_30s_sound.mkv", 30.0, 4.0, false, {}, {}, {}, {}, {}, {}},
                        {"clip_30s_sound.mp4", 30.0, 12.0, false, {}, {}, {}, {}, {}, {}},
                        {"clip_30s_sound.mkv", 30.0, 4.0, true, {}, {}, {}, {}, {}, {}}};
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto write = [](Case &c, qsizetype from, qsizetype to) {
            QFile out(c.path);
            return out.open(from ? QIODevice::WriteOnly | QIODevice::Append : QIODevice::WriteOnly)
                   && out.write(c.all.mid(from, to - from)) == to - from;
        };
        for (Case &c : cases) {
            QFile in(media(c.file));
            QVERIFY(in.open(QIODevice::ReadOnly));
            c.all = in.readAll();
            c.path = dir.filePath(QStringLiteral("download %1 %2").arg(&c - cases).arg(QLatin1String(c.file)));
            QVERIFY(write(c, 0, c.all.size() / 2));
        }
        const auto readToItsEnd = [](Case &c) {
            return c.player->getMpvProperty(QStringLiteral("demuxer-cache-state"))
                .toMap()
                .value(QStringLiteral("eof"))
                .toBool();
        };
        for (Case &c : cases) {
            c.player = std::make_unique<MpvPlayer>(MpvPlayer::Mode::Headless);
            showLog(*c.player);
            c.player->setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
            c.player->setMpvProperty(QStringLiteral("vo"), QStringLiteral("null"));
            c.player->setMpvProperty(QStringLiteral("cache"), QStringLiteral("yes"));
            c.loaded = std::make_unique<QSignalSpy>(c.player.get(), &MpvPlayer::fileLoaded);
            c.ended = std::make_unique<QSignalSpy>(c.player.get(), &MpvPlayer::endOfFile);
            c.incomplete = std::make_unique<QSignalSpy>(c.player.get(), &MpvPlayer::fileIncomplete);
            connect(c.player.get(), &MpvPlayer::positionChanged, c.player.get(),
                    [&c](double at) { c.furthest = std::max(c.furthest, at); });
            c.player->pause();
            c.player->load(c.path);
        }
        for (Case &c : cases) {
            QTRY_VERIFY_WITH_TIMEOUT(!c.loaded->isEmpty(), kTimeoutMs);
            // Counted: the length of what is there, about half of it.
            QTRY_VERIFY2_WITH_TIMEOUT(c.player->duration() > 0 && c.player->duration() < c.stated * 0.6,
                                      qPrintable(QString::number(c.player->duration())), kTimeoutMs);
            if (c.startAt > 0) {
                c.player->seek(c.startAt);
                QTRY_VERIFY_WITH_TIMEOUT(!c.player->isSeeking(), kTimeoutMs);
            }
            // mpv has read all there is.
            QTRY_VERIFY_WITH_TIMEOUT(readToItsEnd(c), kTimeoutMs);
            // From here the only seeks are mpv's reads on (a seek ends in
            // a playback-restart).
            connect(c.player.get(), &MpvPlayer::playbackRestarted, c.player.get(),
                    [&c] { c.readOnAt.append(c.player->position()); });
        }
        const auto oldEnd = [](const Case &c) { return c.stated / 2; };
        for (Case &c : cases)
            QVERIFY(write(c, c.all.size() / 2, c.inSteps ? c.all.size() * 3 / 4 : c.all.size()));
        for (Case &c : cases) {
            // Whole: its length is all of it. In steps: three quarters, and
            // mpv doesn't read on yet, so far before its old end.
            const double length = c.inSteps ? c.stated * 3 / 4 : c.stated;
            QTRY_VERIFY2_WITH_TIMEOUT(std::abs(c.player->duration() - length) < 0.5,
                                      qPrintable(QString::number(c.player->duration())), kTimeoutMs);
        }
        for (Case &c : cases) {
            c.player->setMpvProperty(QStringLiteral("speed"), 4.0);
            c.player->play();
        }
        for (Case &c : cases) {
            if (!c.inSteps)
                continue;
            QTRY_VERIFY2_WITH_TIMEOUT(c.furthest > oldEnd(c) + 1, qPrintable(QString::number(c.furthest)), kTimeoutMs);
            QVERIFY(write(c, c.all.size() * 3 / 4, c.all.size()));
        }
        for (Case &c : cases) {
            QTRY_VERIFY2_WITH_TIMEOUT(!c.ended->isEmpty(), qPrintable(c.path), kTimeoutMs);
            QCOMPARE(c.ended->first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
            QVERIFY2(c.furthest > c.stated - 0.5,
                     qPrintable(QStringLiteral("%1 played to %2").arg(c.path).arg(c.furthest)));
            QVERIFY2(c.incomplete->isEmpty(), qPrintable(c.path));
            QStringList at;
            for (const double s : c.readOnAt)
                at.append(QString::number(s, 'f', 1));
            qInfo("%s: read on at %s s", qPrintable(c.path), qPrintable(at.join(u' ')));
            // Read on once whole, or, in steps, first only once playback
            // came near its old end, not as the first part came in.
            QVERIFY(!c.readOnAt.isEmpty());
            if (c.inSteps)
                QVERIFY2(c.readOnAt.first() > c.startAt + 1, qPrintable(QString::number(c.readOnAt.first())));
        }
    }

    // On a network drive (cache=yes) mpv has read a download still being
    // written to where it stood, and holds that as the file's end. A jump
    // past that end, into what has come since, lands there and plays on:
    // not at the old end, where mpv's cache said the file ended, and with
    // no word that it is cut short. Once whole it plays to its own end.
    // Paused, and playing (the jump made a second into the film). An MP4
    // is read by FFmpeg, which keeps the end it met too; a Matroska file
    // by mpv. (Side by side, as above.) Also with the window's thread
    // held for half a second right after mpv's read-ahead is dropped, as
    // on a busy computer: mpv must not end the playing film in that time.
    //
    // Under Wine it is left out, each case, and says so (skipped), for the
    // reason grownAfterItsOldEndWasReadPlaysToItsEnd is: Wine's C runtime
    // (9.0) answers every read of a file after one that met its end with
    // nothing, until a seek, and none of mpv's seeks reaches it here. Half
    // of each film (65 to 67 KB) fits in mpv's own read buffer (128 KB): mpv
    // reads it in one go and seeks in that buffer from then on, so the
    // jump past the old end lands there, or not at all. Microsoft's runtime
    // reads on in a file opened as binary, as mpv opens it. (Under Wine
    // 9.0 all three cases pass with only that line of Wine's runtime taken
    // out; a trace shows, for each film, one read to its end, then only
    // "already at EOF", with no seek between.)
    void seekIntoWhatCameSinceMpvReadPlaysOn_data()
    {
        QTest::addColumn<int>("pauseAfterDrop");
        QTest::addColumn<bool>("rightAfterAnotherJump");
        QTest::newRow("at once") << 0 << false;
        QTest::newRow("a pause after the drop") << 500 << false;
        // The moment a jump within what mpv read lands: mpv holds a seek
        // that comes within 0.3 s of the last until a picture shows.
        QTest::newRow("right after another jump") << 0 << true;
    }
    void seekIntoWhatCameSinceMpvReadPlaysOn()
    {
        if (underWine())
            VP_SKIP("left out under Wine, whose C runtime reads nothing more of a file once a read has met "
                    "its end, until a seek, however it grows (see above)");
        QFETCH(int, pauseAfterDrop);
        QFETCH(bool, rightAfterAnotherJump);
        MpvPlayer::setPauseAfterDropForTests(pauseAfterDrop);
        const auto noPause = qScopeGuard([] { MpvPlayer::setPauseAfterDropForTests(0); });
        struct Case {
            const char *file;
            double stated;
            bool playing;
            QString path;
            QByteArray all;
            std::unique_ptr<MpvPlayer> player;
            std::unique_ptr<QSignalSpy> loaded, ended, incomplete;
            double furthest = 0;
            double target = 0;
            double landed = -1;   // where the jump left it (a playing one plays on from there)
            bool firstJump = false;   // a jump within what mpv read goes first
            bool jumped = false;      // the jump to the target is made
            int restarts = 0;         // mpv's playback-restarts
            int restartsAtLanding = -1;
            bool whole = false;   // the rest is written
        };
        Case cases[] = {{"clip_30s_sound.mp4", 30.0, false, {}, {}, {}, {}, {}, {}, 0, 0, -1, false, false, 0, -1, false},
                        {"clip_30s_sound.mp4", 30.0, true, {}, {}, {}, {}, {}, {}, 0, 0, -1, false, false, 0, -1, false},
                        {"clip_30s_sound.mkv", 30.0, false, {}, {}, {}, {}, {}, {}, 0, 0, -1, false, false, 0, -1, false}};
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto write = [](Case &c, qsizetype from, qsizetype to) {
            QFile out(c.path);
            return out.open(from ? QIODevice::WriteOnly | QIODevice::Append : QIODevice::WriteOnly)
                   && out.write(c.all.mid(from, to - from)) == to - from;
        };
        const auto cacheState = [](Case &c) {
            return c.player->getMpvProperty(QStringLiteral("demuxer-cache-state")).toMap();
        };
        for (Case &c : cases) {
            QFile in(media(c.file));
            QVERIFY(in.open(QIODevice::ReadOnly));
            c.all = in.readAll();
            c.path = dir.filePath(QStringLiteral("download %1 %2").arg(&c - cases).arg(QLatin1String(c.file)));
            QVERIFY(write(c, 0, c.all.size() / 2));
            c.player = std::make_unique<MpvPlayer>(MpvPlayer::Mode::Headless);
            showLog(*c.player);
            c.player->setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
            c.player->setMpvProperty(QStringLiteral("vo"), QStringLiteral("null"));
            c.player->setMpvProperty(QStringLiteral("cache"), QStringLiteral("yes"));
            c.loaded = std::make_unique<QSignalSpy>(c.player.get(), &MpvPlayer::fileLoaded);
            c.ended = std::make_unique<QSignalSpy>(c.player.get(), &MpvPlayer::endOfFile);
            c.incomplete = std::make_unique<QSignalSpy>(c.player.get(), &MpvPlayer::fileIncomplete);
            connect(c.player.get(), &MpvPlayer::positionChanged, c.player.get(),
                    [&c](double at) {
                        c.furthest = std::max(c.furthest, at);
                        if (c.player->isSeeking())
                            return;
                        // The jump past mpv's end goes as soon as the first
                        // one has landed (from the event loop, not inside
                        // the player's own report).
                        if (std::exchange(c.firstJump, false)) {
                            QTimer::singleShot(0, c.player.get(), [&c] {
                                c.jumped = true;
                                c.player->seek(c.target);
                            });
                        }
                        // The first place said once the jump is done.
                        if (c.jumped && c.landed < 0) {
                            c.landed = at;
                            c.restartsAtLanding = c.restarts;
                        }
                    });
            connect(c.player.get(), &MpvPlayer::playbackRestarted, c.player.get(), [&c] { ++c.restarts; });
            c.player->pause();
            c.player->load(c.path);
        }
        for (Case &c : cases) {
            QTRY_VERIFY_WITH_TIMEOUT(!c.loaded->isEmpty(), kTimeoutMs);
            QTRY_VERIFY2_WITH_TIMEOUT(c.player->duration() > 0 && c.player->duration() < c.stated * 0.6,
                                      qPrintable(QString::number(c.player->duration())), kTimeoutMs);
            // mpv has read all there is: about half.
            QTRY_VERIFY_WITH_TIMEOUT(cacheState(c).value(QStringLiteral("eof")).toBool(), kTimeoutMs);
        }
        // Three quarters there. Playback is far from the old end, so mpv
        // doesn't read on (readOnIfMpvHeldAnOldEnd()).
        for (Case &c : cases) {
            if (c.playing)
                c.player->play();
            QVERIFY(write(c, c.all.size() / 2, c.all.size() * 3 / 4));
        }
        for (Case &c : cases) {
            QTRY_VERIFY2_WITH_TIMEOUT(c.player->duration() > c.stated * 0.65,
                                      qPrintable(QString::number(c.player->duration())), kTimeoutMs);
            const QVariantMap state = cacheState(c);
            const double oldEnd = state.value(QStringLiteral("cache-end")).toDouble();
            QVERIFY2(state.value(QStringLiteral("eof")).toBool() && oldEnd < c.stated * 0.55,
                     qPrintable(QString::number(oldEnd)));
            // Into what has come since: past the old end, short of the new.
            QVERIFY2(c.player->position() < oldEnd - 8, qPrintable(QString::number(c.player->position())));
            c.target = std::ceil(oldEnd) + 3;
            QVERIFY2(c.target > oldEnd + 2 && c.target < c.player->duration() - 2,
                     qPrintable(QStringLiteral("%1 to %2").arg(oldEnd).arg(c.player->duration())));
            if (rightAfterAnotherJump) {
                c.firstJump = true;
                c.player->seek(c.player->position() + 1.0);
            } else {
                c.jumped = true;
                c.player->seek(c.target);
            }
        }
        // All landed before any plays on: one that played while another
        // still sought (a slow runner) could reach what is there before
        // the rest is written.
        for (Case &c : cases) {
            QTRY_VERIFY_WITH_TIMEOUT(!c.player->isSeeking() && c.landed >= 0, kTimeoutMs);
            QVERIFY2(std::abs(c.landed - c.target) < 0.5,
                     qPrintable(QStringLiteral("%1: %2").arg(c.path).arg(c.landed)));
        }
        // The jump ended with mpv's last restart for it (said right after
        // the landing), not one before (that mpv sent before it ran the
        // seek): a paused file has no more.
        if (rightAfterAnotherJump)
            QTest::qWait(500);
        for (Case &c : cases) {
            if (!c.playing && rightAfterAnotherJump)
                QVERIFY2(c.restarts == c.restartsAtLanding + 1,
                         qPrintable(QStringLiteral("%1: %2 restarts after it landed")
                                        .arg(c.path)
                                        .arg(c.restarts - c.restartsAtLanding - 1)));
        }
        for (Case &c : cases)
            c.player->play();
        // It plays on from there, the rest not come yet (at its own speed:
        // seconds before it reaches what is there). Each gets the rest as
        // soon as it has.
        QTRY_VERIFY_WITH_TIMEOUT(([&] {
                                     bool all = true;
                                     for (Case &c : cases) {
                                         if (!c.whole && c.ended->isEmpty() && c.furthest > c.target + 1) {
                                             c.whole = write(c, c.all.size() * 3 / 4, c.all.size());
                                             c.player->setMpvProperty(QStringLiteral("speed"), 4.0);
                                         }
                                         all = all && (c.whole || !c.ended->isEmpty());
                                     }
                                     return all;
                                 }()),
                                 kTimeoutMs);
        for (Case &c : cases)
            QVERIFY2(c.whole, qPrintable(QStringLiteral("%1 ended at %2").arg(c.path).arg(c.furthest)));
        for (Case &c : cases) {
            QTRY_VERIFY2_WITH_TIMEOUT(!c.ended->isEmpty(), qPrintable(c.path), kTimeoutMs);
            QCOMPARE(c.ended->first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
            QVERIFY2(c.furthest > c.stated - 0.5,
                     qPrintable(QStringLiteral("%1 played to %2").arg(c.path).arg(c.furthest)));
            QVERIFY2(c.incomplete->isEmpty(), qPrintable(c.path));
        }
    }

    // What mpv read ahead of a download is dropped for a jump into what has
    // come since (seekIntoWhatCameSinceMpvReadPlaysOn), and as mpv reads on
    // once more has come (grownAfterItsOldEndWasReadPlaysToItsEnd). mpv 0.37
    // crashed, and the app with it, if the film had ended by the time the
    // drop came: a jump to the end of a cut-off film as it ends, or a read
    // on as playback reaches what mpv read, on a busy computer. Here the
    // window's thread waits at that moment until the film has met its end:
    // before mpv holds it open for the drop (the film ends, nothing is
    // dropped), or while it does (the drop goes on from its end). No crash:
    // a cut-off film ends there, once; a growing one read on plays on past
    // its old end. Neither is said to be held at its end, as the last file
    // of a list is (the next file would start in place of the jump). The
    // cut-off film was written long ago: one written just now may still be
    // downloading, and mpv holds it at that end from the start, so it
    // can't end before the drop (downloadWaitsAtItsEdgeAndPlaysOnAsItComes).
    // So too the growing one, once seen to grow: it plays on also with
    // the pause before the drop's own hold.
    //
    // Under Wine the growing one is left out, both ways, and says so
    // (skipped), for the reason seekIntoWhatCameSinceMpvReadPlaysOn is: mpv
    // read the half there in one go, and Wine's C runtime (9.0) gives no
    // more of it with no seek between. (Both pass under Wine 9.0 with only
    // that line of Wine's runtime taken out. The pause before the hold
    // passed there too until the growing one was held at its edge from the
    // start, as above: now it stops at its old end, 13.7 of 13.8 s.) The
    // other two end the film, there as here, and run.
    void aDropAsTheFilmEndsEndsItOrPlaysOn_data()
    {
        QTest::addColumn<bool>("grows");
        QTest::addColumn<bool>("whileHeld");
        QTest::newRow("a jump to its end, a pause before it is held") << false << false;
        QTest::newRow("a jump to its end, a pause while it is held") << false << true;
        QTest::newRow("reading on at its old end, a pause before it is held") << true << false;
        QTest::newRow("reading on at its old end, a pause while it is held") << true << true;
    }
    void aDropAsTheFilmEndsEndsItOrPlaysOn()
    {
        QFETCH(bool, grows);
        QFETCH(bool, whileHeld);
        if (grows && underWine())
            VP_SKIP("left out under Wine, whose C runtime reads nothing more of a file once a read has met "
                    "its end, until a seek, however it grows (see above)");
        // The jump to the end comes as the film crawls (below), and the film
        // plays on to its end in the pause, at four times its speed.
        mpvtesthooks::setPauseBeforeDrop(kTimeoutMs, whileHeld, grows ? 0 : 4.0);
        const auto noPause = qScopeGuard([] { mpvtesthooks::setPauseBeforeDrop(0, false); });
        QFile in(media("clip_30s_sound.mp4"));
        QVERIFY(in.open(QIODevice::ReadOnly));
        const QByteArray all = in.readAll();
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("download.mp4"));
        const auto write = [&](qsizetype from, qsizetype to) {
            QFile out(path);
            return out.open(from ? QIODevice::WriteOnly | QIODevice::Append : QIODevice::WriteOnly)
                   && out.write(all.mid(from, to - from)) == to - from;
        };
        QVERIFY(write(0, all.size() / 2));
        if (!grows) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::ReadWrite));
            QVERIFY(file.setFileTime(QDateTime::currentDateTime().addSecs(-3600), QFileDevice::FileModificationTime));
        }
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        player.setMpvProperty(QStringLiteral("vo"), QStringLiteral("null"));
        player.setMpvProperty(QStringLiteral("cache"), QStringLiteral("yes"));
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QSignalSpy heldAtItsEnd(&player, &MpvPlayer::reachedEnd);
        double furthest = 0;
        connect(&player, &MpvPlayer::positionChanged, &player, [&furthest](double at) {
            furthest = std::max(furthest, at);
        });
        player.pause();
        player.load(path);
        QTRY_VERIFY_WITH_TIMEOUT(!loaded.isEmpty(), kTimeoutMs);
        QTRY_VERIFY2_WITH_TIMEOUT(player.duration() > 0 && player.duration() < 30 * 0.6,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        // mpv has read all there is: about half.
        QTRY_VERIFY_WITH_TIMEOUT(player.getMpvProperty(QStringLiteral("demuxer-cache-state"))
                                     .toMap()
                                     .value(QStringLiteral("eof"))
                                     .toBool(),
                                 kTimeoutMs);
        const double oldEnd = player.duration();
        // Seconds before that end, playing (within what mpv read: no drop).
        player.seek(oldEnd - (grows ? 4 : 1.5));
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        // mpv's reader looks for the file's end again after that seek: until
        // it has met it, a jump past what mpv read is one in the file, with
        // nothing to drop (MpvPlayer::readOnForASeek()).
        QTRY_VERIFY_WITH_TIMEOUT(player.getMpvProperty(QStringLiteral("demuxer-cache-state"))
                                     .toMap()
                                     .value(QStringLiteral("eof"))
                                     .toBool(),
                                 kTimeoutMs);
        QCOMPARE(mpvtesthooks::pausesBeforeDropThatMetTheEnd(), 0);
        if (!grows) {
            // Crawling until the jump (a twentieth of its speed: 26 s for
            // the 1.3 s to its end), so the film can't meet its end before
            // the jump has come, however late this thread gets there on a
            // busy computer: at its own speed, one that got there 1.3 s
            // late ended the film first, and nothing was dropped (CI,
            // 18 December 2026). The pause sets it going again. Set at
            // once, not queued: mpv runs what is sent at once ahead of what
            // waits in its queue, so a crawl queued here ran after the
            // pause's own speed on a busy computer, and the film crawled
            // through the pause.
            double crawl = 0.05;
            QVERIFY(mpv_set_property(player.handle(), "speed", MPV_FORMAT_DOUBLE, &crawl) >= 0);
        }
        player.play();
        if (grows) {
            // More comes: at its next look the player has mpv read on from
            // where it plays, which is near what mpv read.
            QVERIFY(write(all.size() / 2, all.size() * 3 / 4));
        } else {
            // The end of the bar: past what mpv read by its last frame.
            player.seek(player.duration());
        }
        // The pause, at the drop, lasted until the film met its end.
        QTRY_VERIFY_WITH_TIMEOUT(mpvtesthooks::pausesBeforeDropThatMetTheEnd() == 1, kTimeoutMs);
        if (grows) {
            // Held at its old end, it plays on from there, into what came
            // (faster from here: the drop has gone).
            player.setMpvProperty(QStringLiteral("speed"), 4.0);
            QTRY_VERIFY2_WITH_TIMEOUT(furthest > oldEnd + 1,
                                      qPrintable(QStringLiteral("%1, old end %2").arg(furthest).arg(oldEnd)),
                                      kTimeoutMs);
            QVERIFY2(ended.isEmpty(), qPrintable(QString::number(furthest)));
        } else {
            // It ends there (where the pause met its end), once.
            QTRY_VERIFY_WITH_TIMEOUT(!ended.isEmpty(), kTimeoutMs);
            QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
            QTest::qWait(300);
            QCOMPARE(ended.size(), 1);
        }
        QVERIFY2(heldAtItsEnd.isEmpty(), qPrintable(QString::number(furthest)));
    }

    // The window's asks of mpv are queued, and mpv runs one sent at once
    // (as the look, before a drop, whether a film is there) ahead of them:
    // a stop, or the hold at the last file's end taken back (Next made
    // possible), sent just before a jump past what mpv read, could run
    // between that look and the drop, and end the film before the drop
    // came (mpv 0.37 crashed then, and the app with it). Here each reaches
    // mpv right after the look, and the window's thread waits until the
    // film has ended. Nothing is dropped: the film is stopped, or ends at
    // its end, once, and the app plays on. The film was cut off long ago
    // (one written just now is held at that end as a download may be).
    void aStopOrUnholdQueuedBeforeADropDropsNothing_data()
    {
        QTest::addColumn<bool>("stops");
        QTest::newRow("a stop") << true;
        QTest::newRow("the hold at the end taken back") << false;
    }
    void aStopOrUnholdQueuedBeforeADropDropsNothing()
    {
        QFETCH(bool, stops);
        // The film crawls until the jump (below), and plays on to its end in
        // the pause, at four times its speed.
        mpvtesthooks::setPauseBeforeDrop(kTimeoutMs, true, 4.0);
        const auto noPause = qScopeGuard([] {
            mpvtesthooks::setPauseBeforeDrop(0, false);
            mpvtesthooks::holdQueuedUntilADrop(false);
        });
        QFile in(media("clip_30s_sound.mp4"));
        QVERIFY(in.open(QIODevice::ReadOnly));
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("download.mp4"));
        {
            QFile out(path);
            QVERIFY(out.open(QIODevice::WriteOnly));
            QVERIFY(out.write(in.read(in.size() / 2)) == in.size() / 2);
            QVERIFY(out.setFileTime(QDateTime::currentDateTime().addSecs(-3600), QFileDevice::FileModificationTime));
        }
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        player.setMpvProperty(QStringLiteral("vo"), QStringLiteral("null"));
        player.setMpvProperty(QStringLiteral("cache"), QStringLiteral("yes"));
        player.setHoldAtEnd(!stops);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QSignalSpy heldAtItsEnd(&player, &MpvPlayer::reachedEnd);
        player.pause();
        player.load(path);
        QTRY_VERIFY_WITH_TIMEOUT(!loaded.isEmpty(), kTimeoutMs);
        QTRY_VERIFY2_WITH_TIMEOUT(player.duration() > 0 && player.duration() < 30 * 0.6,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        QTRY_VERIFY_WITH_TIMEOUT(player.getMpvProperty(QStringLiteral("demuxer-cache-state"))
                                     .toMap()
                                     .value(QStringLiteral("eof"))
                                     .toBool(),
                                 kTimeoutMs);
        // A stop comes mid-film; the hold is taken back near its end.
        player.seek(player.duration() - (stops ? 4 : 1.5));
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        // As above (aDropAsTheFilmEndsEndsItOrPlaysOn): mpv has met the
        // file's end again, and the film can't meet it before the jump
        // (its crawl set at once, as there).
        QTRY_VERIFY_WITH_TIMEOUT(player.getMpvProperty(QStringLiteral("demuxer-cache-state"))
                                     .toMap()
                                     .value(QStringLiteral("eof"))
                                     .toBool(),
                                 kTimeoutMs);
        double crawl = 0.05;
        QVERIFY(mpv_set_property(player.handle(), "speed", MPV_FORMAT_DOUBLE, &crawl) >= 0);
        player.play();
        mpvtesthooks::holdQueuedUntilADrop(true);
        if (stops)
            player.stop();
        else
            player.setHoldAtEnd(false);
        player.seek(player.duration());   // past what mpv read by its last frame
        QTRY_VERIFY_WITH_TIMEOUT(mpvtesthooks::pausesBeforeDropThatMetTheEnd() == 1, kTimeoutMs);
        QTRY_VERIFY_WITH_TIMEOUT(!ended.isEmpty(), kTimeoutMs);
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(),
                 stops ? MpvPlayer::EndReason::Stop : MpvPlayer::EndReason::Eof);
        QTest::qWait(300);
        QCOMPARE(ended.size(), 1);
        QVERIFY(heldAtItsEnd.isEmpty());
        QVERIFY(!player.isSeeking());
    }

    // A drop of what mpv read ahead that is refused, as above (here a stop
    // still queued), leaves a Matroska download's stream no wake
    // (growingmkv::wake()): the wake is set only once the drop runs. One
    // set before, for the seek after the drop that never came, stayed until
    // the next read, and that read, at the end of what had come of a file
    // still coming, ended at once, as if the file had: so too for a change
    // of keep-open still queued, where the film plays on. The film was
    // written just now, so mpv reads it through the app's own stream.
    void aRefusedDropLeavesADownloadNoWake()
    {
        mpvtesthooks::resetRefusedDrops();
        const auto noHold = qScopeGuard([] {
            mpvtesthooks::holdQueuedUntilADrop(false);
            mpvtesthooks::resetRefusedDrops();
        });
        QFile in(media("clip_30s_sound.mkv"));
        QVERIFY(in.open(QIODevice::ReadOnly));
        const QByteArray all = in.readAll();
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("download.mkv"));
        const auto write = [&](qsizetype from, qsizetype to) {
            QFile out(path);
            return out.open(from ? QIODevice::WriteOnly | QIODevice::Append : QIODevice::WriteOnly)
                   && out.write(all.mid(from, to - from)) == to - from;
        };
        QVERIFY(write(0, all.size() / 2));
        // Last written 5 s ago: still a download (within 30 s), but one that
        // has stood still longer than the stream waits (3 s), so mpv reads
        // all there is as it opens, with no wait.
        {
            QFile file(path);
            QVERIFY(file.open(QIODevice::ReadWrite));
            QVERIFY(file.setFileTime(QDateTime::currentDateTime().addSecs(-5), QFileDevice::FileModificationTime));
        }
        QVERIFY(growingmkv::isStreamUrl(localstreams::routeFor(path).url));
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        player.setMpvProperty(QStringLiteral("vo"), QStringLiteral("null"));
        player.setMpvProperty(QStringLiteral("cache"), QStringLiteral("yes"));
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.pause();
        player.load(path);
        QTRY_VERIFY_WITH_TIMEOUT(!loaded.isEmpty(), kTimeoutMs);
        QTRY_VERIFY2_WITH_TIMEOUT(player.duration() > 0 && player.duration() < 30 * 0.6,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        // mpv has read all there is.
        QTRY_VERIFY_WITH_TIMEOUT(player.getMpvProperty(QStringLiteral("demuxer-cache-state"))
                                     .toMap()
                                     .value(QStringLiteral("eof"))
                                     .toBool(),
                                 kTimeoutMs);
        QCOMPARE(growingmkv::wakesLeft(), 0);
        // More comes, seen at the next look: a jump in what mpv holds then
        // drops what it read ahead (readOnForASeek()), here with a stop
        // still queued: nothing is dropped.
        const double counted = player.duration();
        QVERIFY(write(all.size() / 2, all.size() * 3 / 5));
        QTRY_VERIFY2_WITH_TIMEOUT(player.duration() > counted + 0.5, qPrintable(QString::number(player.duration())),
                                  kTimeoutMs);
        const int dropWakes = growingmkv::dropWakes();
        mpvtesthooks::holdQueuedUntilADrop(true);
        player.stop();
        player.seek(std::floor(counted) - 5);
        QTRY_COMPARE_WITH_TIMEOUT(mpvtesthooks::refusedDrops(), 1, kTimeoutMs);
        QCOMPARE(mpvtesthooks::wakesLeftAfterRefusedDrops(), 0);
        QCOMPARE(growingmkv::dropWakes(), dropWakes);
        QTRY_VERIFY_WITH_TIMEOUT(!ended.isEmpty(), kTimeoutMs);
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Stop);
        QCOMPARE(mpvtesthooks::refusedDrops(), 1);
    }

    // A download to a network drive (mpv's cache on) that comes in bursts,
    // seconds apart, a few seconds ahead of playback, plays whole, with
    // nothing skipped, and mpv reads on once at most. Once it is seen to
    // grow, mpv reads it only a little ahead of where it plays
    // (limitReadAhead()), and a jump while its reader holds the end it met
    // drops what mpv read ahead with it, also a jump in what mpv holds
    // (readOnForASeek()). Before, mpv's cache read on to the end of each
    // burst, where the part still being written was, waited there 2 s and
    // took that part for all there was: a Matroska film then skipped the
    // rest of that part (mpv took it for damage, "Corrupt file detected"),
    // and an MP4 was read on again at each burst, each time with a gap in
    // its sound. And a jump in what mpv held had its reader go on from the
    // end it met, part way into a cluster, and skip the rest of it. A skip
    // shows as a jump in its time past the time that passed, or as such a
    // resync while no seek runs (one while a seek runs is dropped with what
    // was read ahead: the seek reads from where it lands). (Side by side,
    // as above.)
    //
    // A read on is counted once: by its seek's playback-restart, not by
    // the one mpv may say before it runs that seek. That one is the drop's
    // own: mpv's decoders, started again, at once meet the end its reader
    // had met (a read on drops what mpv read ahead, then seeks; MpvPlayer
    // sendSeekAfterADrop()). Counted, one read on was two, now and then on
    // a busy computer. And nothing is read on once the file is whole: the
    // look that finds it so lets mpv read on to its end, which it does at
    // once from a local disk, and on a busy computer the window asked mpv
    // whether it held an old end only after that, took the file's own end
    // for one, and read on again for nothing (MpvPlayer
    // noteEndMetBeforeWhole(); GitHub's Linux check, 17 December 2026).
    // That look's window waits here, as on such a computer
    // (setPauseAfterGrowthLookForTests()), so it comes every time.
    //
    // Under Wine it is left out, and says so (skipped), for the reason
    // seekIntoWhatCameSinceMpvReadPlaysOn is: the first part of each film
    // (78 to 80 KB) fits in mpv's own read buffer (128 KB), so mpv reads it
    // in one go, meets its end, and makes no seek that reaches the C
    // runtime, and Wine's (9.0) answers each read after that end with
    // nothing, however much has come since. (Under Wine 9.0 it passes with
    // only that line of Wine's runtime taken out; a trace shows, for each
    // film, one read to its end, then only "already at EOF", with no seek
    // between.)
    void downloadInBurstsPlaysWholeAndReadsOnOnce()
    {
        if (underWine())
            VP_SKIP("left out under Wine, whose C runtime reads nothing more of a file once a read has met "
                    "its end, until a seek, however it grows (see above)");
        struct Case {
            const char *file = nullptr;
            QString path;
            QByteArray all;
            std::unique_ptr<MpvPlayer> player;
            std::unique_ptr<QSignalSpy> loaded, ended, incomplete;
            int readOns = 0;        // seeks that landed since the jump near the end of what was there
            int readOnsWhole = 0;   // ... of them, once the file was whole
            int resyncs = 0;        // mpv's Matroska reader skipped on to the next cluster, no seek running
            double counted = 0;     // the length of what was there as it opened
            double furthest = 0;
            double speed = 1;
            double lastAt = -1;     // playing: where it was last said to be, and when
            qint64 lastWall = 0;
            double skipped = 0;     // the most its time moved on at once past the time that passed
            double skippedAt = 0;
            qsizetype dribbled = 0; // written past two thirds as the first seek starts
        };
        Case cases[2];
        cases[0].file = "clip_30s_sound.mkv";
        cases[1].file = "clip_30s_sound.mp4";
        constexpr double kStated = 30.0;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto write = [](Case &c, qsizetype from, qsizetype to) {
            QFile out(c.path);
            return out.open(from ? QIODevice::WriteOnly | QIODevice::Append : QIODevice::WriteOnly)
                   && out.write(c.all.mid(from, to - from)) == to - from;
        };
        const auto cacheState = [](Case &c) {
            return c.player->getMpvProperty(QStringLiteral("demuxer-cache-state")).toMap();
        };
        const auto setSpeed = [](Case &c, double speed) {
            c.speed = speed;   // before mpv's first time at that speed
            c.lastAt = -1;
            c.player->setMpvProperty(QStringLiteral("speed"), speed);
        };
        QElapsedTimer clock;
        clock.start();
        for (Case &c : cases) {
            QFile in(media(c.file));
            QVERIFY(in.open(QIODevice::ReadOnly));
            c.all = in.readAll();
            c.path = dir.filePath(QStringLiteral("download %1 %2").arg(&c - cases).arg(QLatin1String(c.file)));
            QVERIFY(write(c, 0, c.all.size() * 3 / 5));
            c.player = std::make_unique<MpvPlayer>(MpvPlayer::Mode::Headless);
            showLog(*c.player);
            // What it skipped, it took for damage. (It may play on through
            // such a gap, picture and sound held, so the time doesn't
            // always jump.)
            connect(c.player.get(), &MpvPlayer::logMessage, c.player.get(), [&c](const QString &, const QString &text) {
                if (text.contains(QLatin1String("Corrupt file detected")) && !c.player->isSeeking())
                    ++c.resyncs;
            });
            c.player->setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
            c.player->setMpvProperty(QStringLiteral("vo"), QStringLiteral("null"));
            c.player->setMpvProperty(QStringLiteral("cache"), QStringLiteral("yes"));
            c.loaded = std::make_unique<QSignalSpy>(c.player.get(), &MpvPlayer::fileLoaded);
            c.ended = std::make_unique<QSignalSpy>(c.player.get(), &MpvPlayer::endOfFile);
            c.incomplete = std::make_unique<QSignalSpy>(c.player.get(), &MpvPlayer::fileIncomplete);
            c.player->pause();
            c.player->load(c.path);
        }
        for (Case &c : cases) {
            QTRY_VERIFY_WITH_TIMEOUT(!c.loaded->isEmpty(), kTimeoutMs);
            // Counted: what is there, about three fifths (the Matroska
            // file's cut just past the start of a 2 s cluster).
            QTRY_VERIFY2_WITH_TIMEOUT(c.player->duration() > 0 && c.player->duration() < kStated * 0.7,
                                      qPrintable(QString::number(c.player->duration())), kTimeoutMs);
            c.counted = c.player->duration();
            // mpv's cache has read all there is, as the file opened.
            QTRY_VERIFY_WITH_TIMEOUT(cacheState(c).value(QStringLiteral("eof")).toBool(), kTimeoutMs);
        }
        // A first burst, to two thirds, seen at the next look at the file.
        // Playback is far from the end mpv met (at the start): mpv still
        // holds it.
        for (Case &c : cases)
            QVERIFY(write(c, c.all.size() * 3 / 5, c.all.size() * 2 / 3));
        for (Case &c : cases) {
            QTRY_VERIFY2_WITH_TIMEOUT(c.player->duration() > c.counted + 0.5,
                                      qPrintable(QString::number(c.player->duration())), kTimeoutMs);
            // A jump in what mpv holds, near its end: what comes next is a
            // few seconds ahead.
            // It lands at once: a Matroska film's reader, standing at the
            // end it had met, waited for more as the seek's drop started it
            // again, and the seek waited 3 s, until the file stood still
            // (growingmkv::wake()). The film's download goes on just before:
            // a little more of the part being written, not all of it, so a
            // read at that end would wait 3 s from here. (With nothing more,
            // that wait had run on since the burst, while the player looked
            // at the file and said it lasted longer: the seek then took 3 s
            // only now and then, 2 runs in 8.)
            if (c.path.endsWith(QLatin1String(".mkv"))) {
                const qsizetype from = c.all.size() * 2 / 3;
                const auto wholeTo = [&c](qsizetype size) {
                    QByteArray part = c.all.left(size);
                    QBuffer file(&part);
                    growingmkv::WholeParts parts;
                    return file.open(QIODevice::ReadOnly) ? parts.update(file, size) : -1;
                };
                // (The burst ends 264 bytes short of the end of a cluster.)
                c.dribbled = 512;
                while (c.dribbled > 16 && wholeTo(from + c.dribbled) != wholeTo(from))
                    c.dribbled /= 2;
                QCOMPARE(wholeTo(from + c.dribbled), wholeTo(from));   // no part more is whole
                QVERIFY(write(c, from, from + c.dribbled));
            }
            const int dropWakes = growingmkv::dropWakes();
            QElapsedTimer seeking;
            seeking.start();
            c.player->seek(std::floor(c.counted) - 5);
            QTRY_VERIFY_WITH_TIMEOUT(!c.player->isSeeking(), kTimeoutMs);
            QVERIFY2(seeking.elapsed() < 1500,
                     qPrintable(QStringLiteral("%1: the seek took %2 ms").arg(c.path).arg(seeking.elapsed())));
            // mpv's reader may meet that end before it runs the seek, or
            // not (about 1 run in 2): the drop wakes the stream's next read
            // either way (each wake's own rules: tst_matroska_start
            // growingStreamWakesOneReadAtATime). And no wake is left once
            // the seek has ended, also where mpv made it with no read of
            // the stream (1 run in 3): one left ended a read long after,
            // at the end of what had come, at once, as if the file had.
            QVERIFY2(growingmkv::dropWakes() > dropWakes, qPrintable(c.path));
            QVERIFY2(growingmkv::wakesLeft() == 0, qPrintable(QStringLiteral("%1: a wake still set").arg(c.path)));
            // A restart with a seek still running is the drop's own, said
            // before mpv runs the seek (above): the seek's restart counts.
            connect(c.player.get(), &MpvPlayer::playbackRestarted, c.player.get(), [&c] {
                if (c.player->isSeeking())
                    return;
                ++c.readOns;
                if (std::abs(c.player->duration() - kStated) < 0.5)
                    ++c.readOnsWhole;
            });
            connect(c.player.get(), &MpvPlayer::positionChanged, c.player.get(), [&c, &clock](double at) {
                c.furthest = std::max(c.furthest, at);
                const qint64 now = clock.elapsed();
                if (c.player->isPaused() || c.player->isSeeking()) {
                    c.lastAt = -1;
                    return;
                }
                if (c.lastAt >= 0 && at - c.lastAt - (now - c.lastWall) / 1000.0 * c.speed > c.skipped) {
                    c.skipped = at - c.lastAt - (now - c.lastWall) / 1000.0 * c.speed;
                    c.skippedAt = c.lastAt;
                }
                c.lastAt = at;
                c.lastWall = now;
            });
        }
        // It plays, and the next burst comes seconds later (longer than
        // mpv's reader waits at the end of a file that grows): all but its
        // last second or two.
        for (Case &c : cases)
            c.player->play();
        QTest::qWait(2500);
        for (Case &c : cases)
            QVERIFY(write(c, c.all.size() * 2 / 3 + c.dribbled, c.all.size() * 14 / 15));
        // Nothing more for longer than mpv's reader waits at the end of a
        // file that grows (2 s), also where the next look at the file had
        // it read on (a second later at most); then the rest. The look that
        // finds it whole waits before it asks mpv whether to read on, as on
        // a busy computer (above).
        QTest::qWait(4000);
        MpvPlayer::setPauseAfterGrowthLookForTests(300);
        const auto noPause = qScopeGuard([] { MpvPlayer::setPauseAfterGrowthLookForTests(0); });
        for (Case &c : cases)
            QVERIFY(write(c, c.all.size() * 14 / 15, c.all.size()));
        // Whole, mpv reads it as far ahead as any file: on to its end, long
        // before playback gets there.
        for (Case &c : cases) {
            QTRY_VERIFY2_WITH_TIMEOUT(std::abs(c.player->duration() - kStated) < 0.5,
                                      qPrintable(QString::number(c.player->duration())), kTimeoutMs);
            double at = 0;
            const auto readToItsEnd = [&] {
                return cacheState(c).value(QStringLiteral("cache-end")).toDouble() > kStated - 0.5;
            };
            QTRY_VERIFY2_WITH_TIMEOUT(!c.ended->isEmpty() || (readToItsEnd() && (at = c.player->position(), true)),
                                      qPrintable(QStringLiteral("%1 at %2, read on %3 times, %4 resyncs")
                                                     .arg(c.path)
                                                     .arg(c.player->position())
                                                     .arg(c.readOns)
                                                     .arg(c.resyncs)),
                                      kTimeoutMs);
            QVERIFY2(c.ended->isEmpty(), qPrintable(QStringLiteral("%1 ended at %2").arg(c.path).arg(c.furthest)));
            QVERIFY2(at < kStated - 5, qPrintable(QStringLiteral("%1: read to its end at %2").arg(c.path).arg(at)));
            setSpeed(c, 4.0);
        }
        for (Case &c : cases) {
            QTRY_VERIFY2_WITH_TIMEOUT(!c.ended->isEmpty(), qPrintable(c.path), kTimeoutMs);
            qInfo("%s: read on %d times (%d once whole); %d resyncs; played to %.2f; skipped %.2f s at most, at %.2f",
                  qPrintable(c.path), c.readOns, c.readOnsWhole, c.resyncs, c.furthest, c.skipped, c.skippedAt);
            QCOMPARE(c.ended->first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
            QVERIFY2(c.furthest > kStated - 0.5,
                     qPrintable(QStringLiteral("%1 played to %2").arg(c.path).arg(c.furthest)));
            QVERIFY2(c.incomplete->isEmpty(), qPrintable(c.path));
            QVERIFY2(c.resyncs == 0, qPrintable(QStringLiteral("%1: %2 resyncs").arg(c.path).arg(c.resyncs)));
            QVERIFY2(c.skipped < 0.5,
                     qPrintable(QStringLiteral("%1 skipped %2 s at %3").arg(c.path).arg(c.skipped).arg(c.skippedAt)));
            QVERIFY2(c.readOns <= 1, qPrintable(QStringLiteral("%1 read on %2 times").arg(c.path).arg(c.readOns)));
            QVERIFY2(c.readOnsWhole == 0,
                     qPrintable(QStringLiteral("%1 read on %2 times once whole").arg(c.path).arg(c.readOnsWhole)));
        }
    }

    // A download's 2 s read-ahead (limitReadAhead()) is that file's alone:
    // the next file is read as far ahead as any. Also where a look at the
    // download first sees it grow just as the next file is asked for: its
    // limit, sent after the load and before mpv starts the next file (here
    // in that very gap: from inside the look's answer, once mpv plays the
    // next file), reached that one, and stayed until it ended.
    void nextFileReadsAheadAsAnyAfterADownloadsLimit_data()
    {
        QTest::addColumn<bool>("limitAsTheNextStarts");
        QTest::newRow("limited, then the next file") << false;
        QTest::newRow("limited as the next file starts") << true;
    }
    void nextFileReadsAheadAsAnyAfterADownloadsLimit()
    {
        QFETCH(bool, limitAsTheNextStarts);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile in(media("clip_30s_sound.mkv"));
        QVERIFY(in.open(QIODevice::ReadOnly));
        const QByteArray all = in.readAll();
        const QString download = dir.filePath(QStringLiteral("download.mkv"));
        const QString next = dir.filePath(QStringLiteral("next.mp4"));
        QVERIFY(QFile::copy(media("clip_30s_sound.mp4"), next));
        const auto write = [&](qsizetype from, qsizetype to) {
            QFile out(download);
            return out.open(from ? QIODevice::WriteOnly | QIODevice::Append : QIODevice::WriteOnly)
                   && out.write(all.mid(from, to - from)) == to - from;
        };
        QVERIFY(write(0, all.size() * 3 / 5));
        MpvPlayer p(MpvPlayer::Mode::Headless);
        showLog(p);
        p.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        p.setMpvProperty(QStringLiteral("vo"), QStringLiteral("null"));
        p.setMpvProperty(QStringLiteral("cache"), QStringLiteral("yes"));
        QSignalSpy loaded(&p, &MpvPlayer::fileLoaded);
        p.pause();
        p.load(download);
        QTRY_VERIFY_WITH_TIMEOUT(!loaded.isEmpty(), kTimeoutMs);
        QTRY_VERIFY2_WITH_TIMEOUT(p.duration() > 0 && p.duration() < 21, qPrintable(QString::number(p.duration())),
                                  kTimeoutMs);
        const double counted = p.duration();
        const double asAny = p.getMpvProperty(QStringLiteral("cache-secs")).toDouble();
        QVERIFY2(asAny > 10, qPrintable(QString::number(asAny)));
        const auto cacheSecs = [&p] { return p.getMpvProperty(QStringLiteral("cache-secs")).toDouble(); };
        // The next look sees it grow: it lasts longer (said in the look's
        // answer, before the limit is sent).
        bool nextStarted = false;
        if (limitAsTheNextStarts) {
            connect(&p, &MpvPlayer::durationChanged, &p, [&](double seconds) {
                if (nextStarted || seconds <= counted + 0.5)
                    return;
                nextStarted = true;
                p.load(next);
                QElapsedTimer waited;
                waited.start();
                while (!p.getMpvProperty(QStringLiteral("path")).toString().endsWith(QLatin1String("next.mp4"))
                       && waited.elapsed() < kTimeoutMs)
                    QThread::msleep(5);
            });
        }
        QVERIFY(write(all.size() * 3 / 5, all.size() * 2 / 3));
        if (limitAsTheNextStarts) {
            QTRY_VERIFY_WITH_TIMEOUT(nextStarted, kTimeoutMs);
        } else {
            QTRY_VERIFY2_WITH_TIMEOUT(cacheSecs() < 3, qPrintable(QString::number(cacheSecs())), kTimeoutMs);
            p.load(next);
        }
        QTRY_VERIFY_WITH_TIMEOUT(loaded.size() == 2 && p.currentFile() == next, kTimeoutMs);
        // On Windows mpv names it with backslashes: the Windows builds' mpv
        // makes each path whole with GetFullPathNameW (mp_normalize_path(),
        // since October 2026), on a PC as under Wine.
        QCOMPARE(QDir::fromNativeSeparators(p.getMpvProperty(QStringLiteral("path")).toString()), next);
        // Asked in mpv's queue, so answered once mpv has taken all sent
        // before: the limit, and it being set back. cacheSecs() goes ahead
        // of that queue (mpv_get_property() takes mpv's lock): it read as
        // any, then 2 s, then as any again, which QTRY_COMPARE called
        // "10050 ms would have been sufficient" (the Mac's check of 0.5.0).
        std::optional<double> inTurn;
        p.readMpvProperty(QStringLiteral("cache-secs"), &p, [&](const QVariant &v) { inTurn = v.toDouble(); });
        QTRY_VERIFY_WITH_TIMEOUT(inTurn.has_value(), kTimeoutMs);
        QCOMPARE(*inTurn, asAny);
        QTest::qWait(300);
        QCOMPARE(cacheSecs(), asAny);
    }

    // A download that comes on steadily, but slower than it plays (here at
    // half the speed, a piece every half second): mpv runs out of what it
    // read and stands still until a second more is in (its cache-pause),
    // never at an end it reports (its reader waits at the end of a file
    // that grows). It stood still for 2 s every 3 s, saying nothing. Now it
    // waits until a few seconds are in, and says so (onPausedForCache()):
    // said within each stop (the next one too), gone as it plays on, and
    // it plays on for seconds, not one, before it may stop again. A song
    // and a film, as on a local disk (mpv's cache off: on, as on a network
    // drive, mpv's cache reads all that is there as it opens, and playback
    // meets that end first, where it waits as above). Played at twice the
    // speed, the download coming as fast as it plays, at half: the same,
    // in half the time.
    //
    // Under Wine it is left out, both cases, and says so (skipped), for the
    // reason grownAfterItsOldEndWasReadPlaysToItsEnd is: Wine's C runtime
    // (9.0) answers every read of a file after one that met its end with
    // nothing, until a seek, however much has come since; Microsoft's reads
    // on in a file opened as binary, as mpv opens it. There the song stands
    // still at 6.7 s and plays on only to 6.8 s. (The film, read through
    // the app's own Matroska reader, plays on there as here; under Wine 9.0
    // both pass with only that line of Wine's runtime taken out.)
    void steadySlowDownloadWaitsAFewSecondsAndSaysSo()
    {
        if (underWine())
            VP_SKIP("left out under Wine, whose C runtime reads nothing more of a file once a read has met "
                    "its end, until a seek, however it grows (see above)");
        struct Case {
            const char *file = nullptr;
            double stated = 0;
            double opened = 0;     // what has come as it opens
            QString path;
            QByteArray all;
            qsizetype written = 0;
            std::unique_ptr<MpvPlayer> player;
            double lastPos = -1;
            QElapsedTimer still;   // since position last moved
            bool stopped = false;  // standing still a while now
            double stoppedAt = -1; // where it first stood still a while
            int stopTicks = 0, saidTicks = 0;   // looks within that stop (once still a while), and saying it waits
            double playedOnTo = -1;   // as far as it played on from there, before it stood still again
            bool stoppedAgain = false;
            double saidFrom = -1;  // played on from there: where it was first seen saying it waits since (< 0: not)
            QString wordStayed;    // still said, a second on from there
            int againTicks = 0, againSaidTicks = 0;   // looks within the next stop, and saying it waits
            // Into the next stop for a while: each stop is said, not only
            // the first (mpv set back as it plays on, onPausedForCache()).
            bool done() const { return againTicks >= 8; }
        };
        Case cases[2];
        cases[0].file = "song_24s_96k.mp3";
        cases[0].stated = 24.03;
        // Less, and mpv's reader would meet the end of what had come before
        // the file first grew, and take it as the end: where playback waits
        // as above, or, for a film, reads on as it grows, standing still a
        // moment as it does.
        cases[0].opened = 0.2;
        cases[1].file = "clip_30s_sound.mkv";
        cases[1].stated = 30.0;
        cases[1].opened = 0.2;
        constexpr double kSpeed = 2.0;
        constexpr double kRate = 0.5;   // of playback's speed
        constexpr int kTickMs = 500;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        for (Case &c : cases) {
            QFile in(media(c.file));
            QVERIFY(in.open(QIODevice::ReadOnly));
            c.all = in.readAll();
            c.path = dir.filePath(QStringLiteral("download %1").arg(QLatin1String(c.file)));
            c.written = qsizetype(c.all.size() * c.opened);
            QFile out(c.path);
            QVERIFY(out.open(QIODevice::WriteOnly));
            QCOMPARE(out.write(c.all.left(c.written)), c.written);
            out.close();
            c.player = std::make_unique<MpvPlayer>(MpvPlayer::Mode::Headless);
            showLog(*c.player);
            c.player->setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
            c.player->setMpvProperty(QStringLiteral("vo"), QStringLiteral("null"));
            c.player->setMpvProperty(QStringLiteral("speed"), kSpeed);
        }
        QTimer grow;
        grow.setInterval(kTickMs);
        connect(&grow, &QTimer::timeout, &grow, [&] {
            for (Case &c : cases) {
                const qsizetype to = std::min<qsizetype>(
                    c.all.size(), c.written + qsizetype(c.all.size() / c.stated * kRate * kSpeed * kTickMs / 1000));
                QFile out(c.path);
                if (to > c.written && out.open(QIODevice::WriteOnly | QIODevice::Append)) {
                    out.write(c.all.mid(c.written, to - c.written));
                    c.written = to;
                }
            }
        });
        QTimer look;
        look.setInterval(100);
        connect(&look, &QTimer::timeout, &look, [&] {
            for (Case &c : cases) {
                if (c.done())
                    continue;
                const double at = c.player->position();
                if (at != c.lastPos) {
                    c.lastPos = at;
                    c.still.start();
                    if (c.stopped) {
                        c.stopped = false;
                        c.playedOnTo = at;
                    } else if (c.playedOnTo >= 0) {
                        c.playedOnTo = at;
                        // (Said as it stops again, a moment before it stands still.)
                        c.saidFrom = !c.player->isWaitingForDownload() ? -1 : c.saidFrom < 0 ? at : c.saidFrom;
                        if (c.wordStayed.isEmpty() && c.saidFrom >= 0 && at - c.saidFrom > 1)
                            c.wordStayed = QStringLiteral("%1: still said at %2 s, since %3 s, played on from %4 s")
                                               .arg(QLatin1String(c.file))
                                               .arg(at)
                                               .arg(c.saidFrom)
                                               .arg(c.stoppedAt);
                    }
                    continue;
                }
                // mpv stood still for 1 s (at twice the speed) each time.
                if (!c.still.isValid() || at <= 0 || c.still.elapsed() < 600)
                    continue;
                if (!c.stopped) {
                    c.stopped = true;
                    if (c.stoppedAt < 0)
                        c.stoppedAt = at;
                    else
                        c.stoppedAgain = true;
                }
                if (c.playedOnTo < 0) {
                    ++c.stopTicks;
                    if (c.player->isWaitingForDownload())
                        ++c.saidTicks;
                } else if (c.stoppedAgain) {
                    ++c.againTicks;
                    if (c.player->isWaitingForDownload())
                        ++c.againSaidTicks;
                }
            }
        });
        // Growing as it opens, as a download does.
        grow.start();
        for (Case &c : cases)
            c.player->load(c.path);
        look.start();
        QTRY_VERIFY_WITH_TIMEOUT(std::all_of(std::begin(cases), std::end(cases), [](const Case &c) { return c.done(); }),
                                 40000);
        for (const Case &c : cases) {
            qInfo("%s: stood still at %.1f s, saying it waits at %d of %d looks; played on to %.1f s, then stood still "
                  "again, saying it waits at %d of %d looks",
                  c.file, c.stoppedAt, c.saidTicks, c.stopTicks, c.playedOnTo, c.againSaidTicks, c.againTicks);
        }
        for (const Case &c : cases) {
            QVERIFY2(c.stoppedAt > 0, c.file);
            // Said within the stop (the look may come a moment before the word).
            QVERIFY2(c.stopTicks > 0 && c.saidTicks >= c.stopTicks * 8 / 10, c.file);
            // A few seconds in before it plays on: it plays on for seconds.
            QVERIFY2(c.playedOnTo - c.stoppedAt >= 4, c.file);
            QVERIFY2(c.wordStayed.isEmpty(), qPrintable(c.wordStayed));
            // And within the next stop.
            QVERIFY2(c.againSaidTicks >= c.againTicks * 8 / 10, c.file);
        }
    }


    // A download that comes whole as playback nears its end: mpv's reader,
    // which saw the file grow, waits 2 s at that end each time it meets it
    // before it takes it as the end (an AVI's reader meets it twice: 4 s),
    // and mpv's decoders give their last moment only then. Playback stood
    // still that long a moment short of the end, saying nothing (an AVI
    // 1.2-2.6 s, written at 0.6 times the speed of playback, as it came
    // whole). It says so now (isWaitingForDownloadEnd(): "Making sure ...
    // has finished downloading"), for as long as it stands still, and plays
    // to its end. Each file grows once while it plays (mpv's reader meets
    // the end of what has come, and waits there for more), then comes
    // whole a moment before playback is there.
    //
    // Under Wine it is left out, both cases, and says so (skipped), for the
    // reason steadySlowDownloadWaitsAFewSecondsAndSaysSo is: Wine's C
    // runtime (9.0) gives nothing more of a file once a read has met its
    // end, until a seek, so neither plays to its end there (the AVI to 4.1
    // of 6.1 s, the song to 5.0 of 6.1 s). (Under Wine 9.0 both pass with
    // only that line of Wine's runtime taken out.)
    void aDownloadThatComesWholeNearItsEndSaysWhyItStandsStill()
    {
        if (underWine())
            VP_SKIP("left out under Wine, whose C runtime reads nothing more of a file once a read has met "
                    "its end, until a seek, however it grows (see above)");
        struct Case {
            const char *file = nullptr;
            double grownTo = 0;    // of the file, at the start of playback
            double wholeAt = 0;    // the rest is written once playback is here (s)
            bool holdAtEnd = false;   // as the last file of a list (setHoldAtEnd())
            QString path;
            QByteArray all;
            bool whole = false;
            std::unique_ptr<MpvPlayer> player;
            std::unique_ptr<QSignalSpy> loaded, ended;   // ended: endOfFile(), or reachedEnd() held there
            double lastPos = -1;
            QElapsedTimer still;   // since position last moved
            int stillTicks = 0, saidTicks = 0, endTicks = 0;   // looks while it stood still once whole, and saying so
            double longestStill = 0;
            bool saidAtEnd = false;   // still said as it ended, or was held there
        };
        Case cases[2];
        cases[0].file = "clip_6s.avi";
        cases[0].grownTo = 0.7;
        cases[0].wholeAt = 3.4;
        cases[1].file = "song_6s_320k.mp3";
        cases[1].grownTo = 0.85;
        cases[1].wholeAt = 4.2;
        cases[1].holdAtEnd = true;
        constexpr double kSpeed = 2.0;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        for (Case &c : cases) {
            QFile in(media(c.file));
            QVERIFY(in.open(QIODevice::ReadOnly));
            c.all = in.readAll();
            c.path = dir.filePath(QStringLiteral("download %1").arg(QLatin1String(c.file)));
            QFile out(c.path);
            QVERIFY(out.open(QIODevice::WriteOnly));
            const qsizetype part = c.all.size() * 4 / 10;
            QCOMPARE(out.write(c.all.left(part)), part);
            out.close();
            c.player = std::make_unique<MpvPlayer>(MpvPlayer::Mode::Headless);
            showLog(*c.player);
            c.player->setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
            c.player->setMpvProperty(QStringLiteral("vo"), QStringLiteral("null"));
            c.player->setMpvProperty(QStringLiteral("speed"), kSpeed);
            // So that the film comes whole a moment before playback is there,
            // as this case means it to, on any computer. With 16 threads, on
            // the owner's PC, playback stood still 1.6 s short of what mpv
            // had read, mpv's reader met the edge first, and the film came
            // whole only as playback waited there (the test below).
            decodeWithTwoThreads(*c.player);
            c.loaded = std::make_unique<QSignalSpy>(c.player.get(), &MpvPlayer::fileLoaded);
            c.player->setHoldAtEnd(c.holdAtEnd);
            c.ended = c.holdAtEnd ? std::make_unique<QSignalSpy>(c.player.get(), &MpvPlayer::reachedEnd)
                                  : std::make_unique<QSignalSpy>(c.player.get(), &MpvPlayer::endOfFile);
            const auto atEnd = [&c] { c.saidAtEnd = c.player->isWaitingForDownload(); };
            if (c.holdAtEnd)
                connect(c.player.get(), &MpvPlayer::reachedEnd, c.player.get(), atEnd);
            else
                connect(c.player.get(), &MpvPlayer::endOfFile, c.player.get(), atEnd);
            c.player->pause();
            c.player->load(c.path);
        }
        // Grown since it opened, as a download does, before playback starts:
        // mpv's reader meets the end of that.
        for (Case &c : cases) {
            QTRY_VERIFY_WITH_TIMEOUT(!c.loaded->isEmpty(), 10000);
            QFile out(c.path);
            QVERIFY(out.open(QIODevice::WriteOnly | QIODevice::Append));
            const qsizetype from = c.all.size() * 4 / 10;
            const qsizetype to = qsizetype(c.all.size() * c.grownTo);
            QCOMPARE(out.write(c.all.mid(from, to - from)), to - from);
        }
        QTimer look;
        look.setInterval(50);
        connect(&look, &QTimer::timeout, &look, [&] {
            for (Case &c : cases) {
                if (!c.ended->isEmpty())
                    continue;
                const double at = c.player->position();
                if (!c.whole && at >= c.wholeAt) {
                    QFile out(c.path);
                    if (out.open(QIODevice::WriteOnly | QIODevice::Append)) {
                        const qsizetype from = qsizetype(c.all.size() * c.grownTo);
                        out.write(c.all.mid(from));
                        c.whole = true;
                        qInfo("%s: whole at %.2f s", c.file, at);
                    }
                }
                if (at != c.lastPos) {
                    c.lastPos = at;
                    c.still.start();
                    continue;
                }
                // Once whole: playback at twice the speed moves on every
                // few looks, unless it stands still.
                if (!c.whole || !c.still.isValid() || c.still.elapsed() < 300)
                    continue;
                c.longestStill = std::max(c.longestStill, c.still.elapsed() / 1000.0);
                ++c.stillTicks;
                if (c.player->isWaitingForDownload())
                    ++c.saidTicks;
                if (c.player->isWaitingForDownloadEnd())
                    ++c.endTicks;
            }
        });
        look.start();
        for (Case &c : cases)
            c.player->play();
        QTRY_VERIFY_WITH_TIMEOUT(std::all_of(std::begin(cases), std::end(cases),
                                             [](const Case &c) { return !c.ended->isEmpty(); }),
                                 20000);
        look.stop();
        for (const Case &c : cases) {
            qInfo("%s: played to %.2f s of %.2f s; stood still for up to %.2f s once whole, saying so at %d of %d looks "
                  "(%d: making sure it ended)",
                  c.file, c.lastPos, c.player->duration(), c.longestStill, c.saidTicks, c.stillTicks, c.endTicks);
        }
        for (const Case &c : cases) {
            QVERIFY2(c.whole, c.file);
            // It stands still (mpv's reader at the end): else this shows nothing.
            QVERIFY2(c.longestStill >= 0.6, c.file);
            // Said for as long as it stands still (the look may come a
            // moment before the word), as a download that has ended.
            QVERIFY2(c.saidTicks >= c.stillTicks * 8 / 10, c.file);
            QVERIFY2(c.endTicks == c.saidTicks, c.file);
            // Played to its end, and the word has gone by then, also where
            // it is held there (the word goes as mpv plays on).
            QVERIFY2(c.player->position() >= c.player->duration() - 0.3 || c.lastPos >= c.player->duration() - 0.3,
                     c.file);
            QVERIFY2(!c.saidAtEnd, c.file);
            QVERIFY2(!c.player->isWaitingForDownload(), c.file);
        }
    }

    // A download that comes whole as playback waits at the end of what had
    // come (onDownloadEdge()), with only a moment of it left to play. Once
    // the player has found it whole (its next look at the file), it says
    // that it makes sure the download has ended (isWaitingForDownloadEnd():
    // "Making sure ... has finished downloading"), not that it waits for
    // more, for as long as it stands still, and the window is told so
    // (waitingForDownloadChanged()). mpv reads on from the edge, and stands
    // still again short of the file's end until its reader has waited
    // there (an AVI's reader twice, 4 s). It said "Waiting for more of ...
    // to download" all that while, and a change of form never reached the
    // window: on the owner's PC (19 December 2026), where mpv decodes with
    // 16 threads and holds back 16 pictures (1.6 s of this film), playback
    // met the edge before the file came whole in the test above, read on
    // from there, and stood still again less than kPlaysOnFromEdgeSeconds
    // on (MpvPlayer::readToTheEnd()). Decoded with 16 threads here too, as
    // there, wherever it runs; at twice the speed.
    void aDownloadThatComesWholeAsItWaitsAtItsEdgeSaysItHasAllCome()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile in(media("clip_6s.avi"));
        QVERIFY(in.open(QIODevice::ReadOnly));
        const QByteArray all = in.readAll();
        const QString path = dir.filePath(QStringLiteral("download clip_6s.avi"));
        const auto writeUpTo = [&](qsizetype from, qsizetype to, QIODevice::OpenMode mode) {
            QFile out(path);
            return out.open(mode) && out.write(all.mid(from, to - from)) == to - from;
        };
        const qsizetype opened = all.size() * 4 / 10;
        const qsizetype grown = all.size() * 7 / 10;
        QVERIFY(writeUpTo(0, opened, QIODevice::WriteOnly));
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        player.setMpvProperty(QStringLiteral("vo"), QStringLiteral("null"));
        player.setMpvProperty(QStringLiteral("speed"), 2.0);
        player.setMpvProperty(QStringLiteral("vd-lavc-threads"), 16);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        bool windowSaysEnd = false;   // as the window was last told
        connect(&player, &MpvPlayer::waitingForDownloadChanged, &player,
                [&](bool waiting, bool atEnd) { windowSaysEnd = waiting && atEnd; });
        bool saidAtEnd = false;   // still said as it ended
        connect(&player, &MpvPlayer::endOfFile, &player, [&] { saidAtEnd = player.isWaitingForDownload(); });
        player.pause();
        player.load(path);
        QTRY_VERIFY_WITH_TIMEOUT(!loaded.isEmpty(), kTimeoutMs);
        // Counted, and held at the end of what has come (written to just
        // now), before it grows: a count that read the file only once it had
        // grown took that as what had come, never saw it grow, and it ended
        // there as cut short (on GitHub's runners).
        QTRY_VERIFY_WITH_TIMEOUT(player.holdsAtDownloadEdgeForTests(), kTimeoutMs);
        // Grown since it opened, as a download does: seen to grow, it waits
        // at the end of what has come, and says so.
        QVERIFY(writeUpTo(opened, grown, QIODevice::WriteOnly | QIODevice::Append));
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(player.isWaitingForDownload(), 3 * kTimeoutMs);
        QVERIFY(!player.isWaitingForDownloadEnd());
        const double edge = player.position();
        QVERIFY(writeUpTo(grown, all.size(), QIODevice::WriteOnly | QIODevice::Append));
        // Found whole: its length is the whole film's from then on (it was
        // what had come, 4.2 s).
        double foundWholeAt = -1;
        double lastPos = -1;
        QElapsedTimer still;   // since position last moved
        double longestStill = 0;
        int stillTicks = 0, saidTicks = 0, endTicks = 0, windowTicks = 0;   // looks while it stood still once found whole
        QTimer look;
        look.setInterval(50);
        connect(&look, &QTimer::timeout, &look, [&] {
            if (!ended.isEmpty())
                return;
            const double at = player.position();
            if (foundWholeAt < 0 && player.duration() > 5.5)
                foundWholeAt = at;
            if (at != lastPos) {
                lastPos = at;
                still.start();
                return;
            }
            if (foundWholeAt < 0 || still.elapsed() < 300)
                return;
            longestStill = std::max(longestStill, still.elapsed() / 1000.0);
            ++stillTicks;
            if (player.isWaitingForDownload())
                ++saidTicks;
            if (player.isWaitingForDownloadEnd())
                ++endTicks;
            if (player.isWaitingForDownload() && windowSaysEnd)
                ++windowTicks;
        });
        look.start();
        QTRY_VERIFY_WITH_TIMEOUT(!ended.isEmpty(), 3 * kTimeoutMs);
        look.stop();
        qInfo("waited at the edge at %.2f s; found whole at %.2f s; played to %.2f s of %.2f s; stood still for up "
              "to %.2f s once found whole, saying so at %d of %d looks (%d: making sure it ended; %d: the window "
              "told so)",
              edge, foundWholeAt, lastPos, player.duration(), longestStill, saidTicks, stillTicks, endTicks,
              windowTicks);
        QVERIFY(foundWholeAt >= 0);
        // It stands still once found whole (mpv's reader at the end): else
        // this shows nothing.
        QVERIFY2(longestStill >= 0.6, qPrintable(QString::number(longestStill)));
        // Said for as long as it stands still, as a download that has ended,
        // in the window too.
        QVERIFY2(saidTicks >= stillTicks * 8 / 10, qPrintable(QStringLiteral("%1 of %2").arg(saidTicks).arg(stillTicks)));
        QCOMPARE(endTicks, saidTicks);
        QCOMPARE(windowTicks, saidTicks);
        // Played to its end, and the word has gone by then.
        QVERIFY2(player.position() >= player.duration() - 0.3 || lastPos >= player.duration() - 0.3,
                 qPrintable(QString::number(lastPos)));
        QVERIFY(!saidAtEnd);
        QVERIFY(!player.isWaitingForDownload());
    }

    // A Matroska film downloaded in pieces seconds apart, longer than mpv's
    // reader waits at the end of a file that grows (2 s), and slower than it
    // plays: nothing skipped, each stop says it waits, and a seek while it
    // waits goes at once. Before, mpv's reader met the end of each piece part
    // way into a cluster, waited 2 s, took that for the end, and as the next
    // piece came its Matroska reader read on from the middle of a frame,
    // took it for damage ("Corrupt file detected") and skipped to the next
    // cluster: a 60 s film coming every 2 s at 0.6 times the speed jumped
    // seconds ahead 4-5 times a minute, stood still 23 times with no word,
    // and ended a second short, told as cut short, though all of it had
    // come. Now mpv reads it a whole cluster at a time, and waits for the
    // next (GrowingMatroska.h), with no read on (a seek, and a gap in its
    // sound); a download seen to grow only every other look still counts
    // as coming (afterGrowthLook()), so its stops are said; and a seek of
    // the player's lets go of a wait for the next cluster. At twice the
    // speed, the pieces 2.4 s apart, three of them; then a few bytes at a
    // time, so that the next cluster never comes whole, and a seek back.
    // Read by mpv's own reader, that seek waited for the cluster to come
    // whole, and took what it read for damage. (The whole 60 s film, to its
    // end: the probe of the pull request's review.)
    void matroskaDownloadInPiecesSecondsApartSkipsNothing()
    {
        constexpr double kSpeed = 2.0;
        constexpr double kRate = 0.4;   // of playback's speed
        constexpr int kPieceMs = 2400;
        constexpr int kPieces = 3;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile in(media("clip_30s_sound.mkv"));
        QVERIFY(in.open(QIODevice::ReadOnly));
        const QByteArray all = in.readAll();
        constexpr double kStated = 30.0;
        const QString path = dir.filePath(QStringLiteral("download clip_30s_sound.mkv"));
        const qsizetype opened = all.size() / 10;   // its first 2 s cluster, and part of the next
        qsizetype written = opened;
        {
            QFile out(path);
            QVERIFY(out.open(QIODevice::WriteOnly));
            QCOMPARE(out.write(all.left(written)), written);
        }
        // Read through the app's own stream; the whole file as mpv reads it.
        QVERIFY(growingmkv::isStreamUrl(localstreams::routeFor(path).url));
        QVERIFY(!growingmkv::isStreamUrl(localstreams::routeFor(media("clip_30s_sound.mkv")).url));
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        int resyncs = 0;   // mpv's Matroska reader took a part for damage, and skipped on to the next cluster
        connect(&player, &MpvPlayer::logMessage, &player, [&](const QString &, const QString &text) {
            if (text.contains(QLatin1String("Corrupt file detected")))
                ++resyncs;
        });
        int restarts = 0;   // the start, then seeks: the test's, and read ons
        connect(&player, &MpvPlayer::playbackRestarted, &player, [&] { ++restarts; });
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        player.setMpvProperty(QStringLiteral("vo"), QStringLiteral("null"));
        player.setMpvProperty(QStringLiteral("speed"), kSpeed);
        // It first stands still where it has played all that mpv's decoder
        // gives of what has come, 0.1 s sooner for each thread: at 5.5 s with
        // two, past the 2 s more than came at first that is asked below; with
        // mpv's own choice 5.2 s on a 4-core computer, but 4.4 s on the
        // owner's Mac (13 threads) and 4.1 s on the PC (16).
        decodeWithTwoThreads(player);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QSignalSpy incomplete(&player, &MpvPlayer::fileIncomplete);
        const auto append = [&](qsizetype bytes) {
            const qsizetype to = std::min<qsizetype>(all.size(), written + bytes);
            QFile out(path);
            if (to > written && out.open(QIODevice::WriteOnly | QIODevice::Append)) {
                out.write(all.mid(written, to - written));
                written = to;
            }
        };
        const qsizetype pieceBytes = qsizetype(all.size() / kStated * kRate * kSpeed * kPieceMs / 1000);
        QElapsedTimer clock;
        // Said once the file has been seen to grow at two looks (a second
        // apart), as for any download: from the second piece's next look on.
        qint64 saidFrom = std::numeric_limits<qint64>::max();
        int pieces = 0;
        bool dribbling = false;
        QTimer dribble;   // a few bytes at a time: still coming, never a whole cluster more
        dribble.setInterval(300);
        connect(&dribble, &QTimer::timeout, &dribble, [&] { append(16); });
        QTimer grow;
        grow.setInterval(kPieceMs);
        connect(&grow, &QTimer::timeout, &grow, [&] {
            if (pieces < kPieces) {
                append(pieceBytes);
                ++pieces;
                return;
            }
            grow.stop();
            dribbling = true;
            dribble.start();
        });
        // Stops: its time standing still for 0.5 s or more (0.2 s of the
        // film each 100 ms while it plays), and whether it says it waits
        // there. Skips: its time moving on past the time that passed.
        double lastAt = -1;
        qint64 lastWall = 0;
        QElapsedTimer still;
        int stops = 0, stopLooks = 0, saidLooks = 0, stopSaid = 0, stopLooksNow = 0;
        bool inStop = false;
        qint64 stopFrom = 0;
        double skipped = 0, skippedAt = 0, furthest = 0;
        QStringList unsaid;
        int counted = 0;   // stops since it was seen to grow twice
        const auto endStop = [&] {
            counted += inStop && stopFrom >= saidFrom ? 1 : 0;
            if (inStop && stopFrom >= saidFrom && stopSaid * 10 < stopLooksNow * 8)
                unsaid << QStringLiteral("%1 s (said at %2 of %3 looks)").arg(lastAt).arg(stopSaid).arg(stopLooksNow);
            inStop = false;
        };
        QTimer look;
        look.setInterval(100);
        connect(&look, &QTimer::timeout, &look, [&] {
            if (player.isSeeking()) {
                lastAt = -1;
                still.invalidate();
                inStop = false;
                return;
            }
            const double at = player.position();
            const qint64 now = clock.elapsed();
            if (at != lastAt) {
                if (lastAt >= 0 && at - lastAt - (now - lastWall) / 1000.0 * kSpeed > skipped) {
                    skipped = at - lastAt - (now - lastWall) / 1000.0 * kSpeed;
                    skippedAt = lastAt;
                }
                endStop();
                furthest = std::max(furthest, at);
                lastAt = at;
                lastWall = now;
                still.start();
                return;
            }
            if (at <= 0 || !still.isValid() || still.elapsed() < 500)
                return;
            if (!inStop) {
                inStop = true;
                ++stops;
                stopSaid = stopLooksNow = 0;
                stopFrom = now;
            }
            ++stopLooks;
            ++stopLooksNow;
            if (player.isWaitingForDownload()) {
                ++saidLooks;
                ++stopSaid;
            }
        });
        // Counted before the first piece comes, and only then played: a
        // count that read the file once that piece was in took it as what
        // had come, the file was seen to grow at one look fewer, and its
        // first stop since was never said (beside other tests).
        player.pause();
        player.load(path);
        QTRY_VERIFY_WITH_TIMEOUT(player.holdsAtDownloadEdgeForTests(), kTimeoutMs);
        clock.start();
        player.play();
        // Two pieces as it opens, so that it is seen to grow at two looks
        // soon (a stop before that, as a download starts, is said only at
        // an edge, as for any download), then a piece 2.4 s later.
        QTimer::singleShot(300, &grow, [&] {
            append(pieceBytes);
            ++pieces;
        });
        QTimer::singleShot(1500, &grow, [&] {
            append(pieceBytes);
            ++pieces;
            saidFrom = clock.elapsed() + 1500;
            grow.start();
        });
        look.start();
        // Then a few bytes at a time: it waits at the end of the last whole
        // cluster (a second of it here), saying so.
        QTRY_VERIFY_WITH_TIMEOUT((dribbling && inStop && stopLooksNow >= 5) || !ended.isEmpty(), 15000);
        const qint64 waitedAt = clock.elapsed();
        const int readOns = restarts - 1;
        endStop();   // the stop it waits in now counts too
        qInfo("played to %.1f s by %.1f s, %d stops (%d since it was seen to grow; said at %d of %d looks), %d resyncs, "
              "%d read ons, skipped %.2f s at most, at %.2f",
              furthest, waitedAt / 1000.0, stops, counted, saidLooks, stopLooks, resyncs, readOns, skipped, skippedAt);
        QVERIFY2(ended.isEmpty(), qPrintable(QString::number(furthest)));
        QVERIFY(incomplete.isEmpty());
        QVERIFY2(resyncs == 0, qPrintable(QStringLiteral("%1 resyncs").arg(resyncs)));
        QVERIFY2(skipped < 0.5, qPrintable(QStringLiteral("skipped %1 s at %2").arg(skipped).arg(skippedAt)));
        QVERIFY2(readOns == 0, qPrintable(QStringLiteral("read on %1 times").arg(readOns)));
        // It met the end of what had come, and played on as more came.
        QVERIFY2(stops >= 1 && furthest > opened / double(all.size()) * kStated + 2,
                 qPrintable(QStringLiteral("%1 stops, played to %2").arg(stops).arg(furthest)));
        QVERIFY2(counted >= 1, qPrintable(QStringLiteral("%1 stops, none since it was seen to grow").arg(stops)));
        QVERIFY2(unsaid.isEmpty(), qPrintable(unsaid.join(QLatin1String(", "))));
        // A seek back as it waits: it goes at once, and plays on from there.
        const double target = std::max(0.0, player.position() - 2);
        player.seek(target);
        const bool landed = QTest::qWaitFor([&] { return !player.isSeeking(); }, 3000);
        qInfo("the seek back to %.1f s took %.2f s", target, (clock.elapsed() - waitedAt) / 1000.0);
        QVERIFY2(resyncs == 0, qPrintable(QStringLiteral("%1 resyncs, with the seek back").arg(resyncs)));
        QVERIFY(landed);
        QTRY_VERIFY_WITH_TIMEOUT(player.position() > target + 1, 3000);
        QVERIFY(ended.isEmpty());
    }

    // A Matroska download that comes whole as playback waits at its edge
    // ends as soon as it has played to its end, with no wait for more. Read
    // through the app's own stream (GrowingMatroska.h), the read at the end
    // of a file whose Segment is all there returns its end at once
    // (WholeParts::isAllThere()); without that it waited, as for a file
    // still coming, until the file had not grown for 3 s
    // (kStillComingMs), and mpv, paused for its cache, played the last
    // cluster only then: the end came 3 s late. A film cut in its last
    // 2 s cluster, a few bytes more every 300 ms (so it is still coming),
    // played from 24 s at four times the speed until it waits short of its
    // edge at 28 s (mpv waits for 4 s ahead, or a little before, on a busy
    // computer); then the rest at once.
    void matroskaDownloadThatComesWholeEndsWithNoWait()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile in(media("clip_30s_sound.mkv"));
        QVERIFY(in.open(QIODevice::ReadOnly));
        const QByteArray all = in.readAll();
        // Into its last cluster (28-30 s, at byte 123448), short of the cues.
        const qsizetype lastCluster = all.lastIndexOf(QByteArray::fromHex("1F43B675"));
        QVERIFY(lastCluster > 0);
        qsizetype written = lastCluster + 4000;
        const QString path = dir.filePath(QStringLiteral("download clip_30s_sound.mkv"));
        {
            QFile out(path);
            QVERIFY(out.open(QIODevice::WriteOnly));
            QCOMPARE(out.write(all.left(written)), written);
        }
        QVERIFY(growingmkv::isStreamUrl(localstreams::routeFor(path).url));
        const auto append = [&](qsizetype bytes) {
            const qsizetype to = std::min<qsizetype>(all.size(), written + bytes);
            QFile out(path);
            if (to > written && out.open(QIODevice::WriteOnly | QIODevice::Append)) {
                out.write(all.mid(written, to - written));
                written = to;
            }
        };
        QTimer dribble;   // still coming: never the last cluster whole
        dribble.setInterval(300);
        connect(&dribble, &QTimer::timeout, &dribble, [&] { append(16); });
        dribble.start();
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        player.setMpvProperty(QStringLiteral("vo"), QStringLiteral("null"));
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QSignalSpy incomplete(&player, &MpvPlayer::fileIncomplete);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        // Where it ended, and its length, read as it ends: the player lets
        // go of an ended file's time and length as mpv reports them gone,
        // and on a busy computer that has come by the time a wait for the
        // end returns (0 s of 0 s, on GitHub's runners).
        double endedAt = -1;
        double length = -1;
        connect(&player, &MpvPlayer::endOfFile, &player, [&] {
            endedAt = player.position();
            length = player.duration();
        });
        player.load(path);
        QTRY_VERIFY_WITH_TIMEOUT(!loaded.isEmpty(), kTimeoutMs);
        player.seek(24);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking() && player.position() >= 23.5, kTimeoutMs);
        player.setMpvProperty(QStringLiteral("speed"), 4.0);
        player.play();
        // At the edge: standing still at the end of the last whole cluster.
        double lastAt = -1;
        QElapsedTimer still;
        const bool atEdge = QTest::qWaitFor(
            [&] {
                const double at = player.position();
                if (at != lastAt) {
                    lastAt = at;
                    still.start();
                }
                return at >= 25 && still.elapsed() >= 500;
            },
            10000);
        QVERIFY2(atEdge, qPrintable(QStringLiteral("at %1 s").arg(player.position())));
        QVERIFY(ended.isEmpty());
        dribble.stop();
        QElapsedTimer sinceWhole;
        sinceWhole.start();
        append(all.size());
        QTRY_VERIFY_WITH_TIMEOUT(!ended.isEmpty(), kTimeoutMs);
        const double tookS = sinceWhole.elapsed() / 1000.0;
        // What was left to play, at four times the speed.
        const double playS = (length - lastAt) / 4;
        qInfo("whole at %.2f s; ended %.2f s later (%.2f s to play), at %.2f s of %.2f s", lastAt, tookS, playS,
              endedAt, length);
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        QVERIFY(incomplete.isEmpty());
        // Whole, it has the 30 s it states.
        QVERIFY2(std::abs(length - 30.0) < 0.15, qPrintable(QString::number(length)));
        // As long as that, give or take a tenth of a second; 2-2.5 s more
        // if the read waits for more (mpv plays a little meanwhile).
        QVERIFY2(tookS - playS < 1.2,
                 qPrintable(QStringLiteral("ended %1 s after it came whole, with %2 s to play").arg(tookS).arg(playS)));
    }

    // A download that playback catches up with waits at the end of what has
    // come, with no end and no word that it is cut short, and plays on as
    // more comes: a film (Matroska, MP4) on a network drive (mpv's cache on)
    // and a song (MP3) or an AVI on a local disk or on a network drive, and
    // as the last file of a list, which is held at its end (setHoldAtEnd()).
    // Before, mpv waited 2 s at the end of a file it had seen grow, none at
    // all before, and ended it there, cut short. All side by side, the two
    // ways a download comes in at once:
    //
    // - Falling behind for over 5 s (the films, and a short song): a little
    //   more comes now and then, less than a few seconds of it, which isn't
    //   played at once: it waits on for more; then the rest, and it plays on
    //   to its real end.
    // - Coming in a step at a time (the 24 s song and AVI): each grows 10 %
    //   at a time while it waits (less than it waits for, then enough),
    //   then a fifth at a time ahead of playback, never all of the rest in
    //   one write. It plays on from its edge as more comes, long before it
    //   is whole: at each edge it waits, and plays on once 4 s more have
    //   come (by the bytes a second its header states). A song's or an
    //   AVI's length is where playback is by then (only a Matroska or MP4
    //   film's is counted again as it grows), and the seek that has mpv read
    //   on past the end it held there was refused, as one to the end of a
    //   file mpv holds at its end: such a download waited silent at its
    //   first edge until it was whole, or, stopped part-way, ended there,
    //   cut short, with more of it on disk never played.
    //
    // One whose download stops for good still ends there, cut short, and is
    // told so, once it hasn't grown for a while: a film that gets nothing
    // more, and a song or AVI that gets less than 4 s more, which it plays
    // first, then and not before; as the last file of a list, held there,
    // paused. Here that while is the app's half minute until every one has
    // waited at its first edge for 2 s (playback can take 7 s to catch up
    // with what came 3 s ahead of it, mpv's reader waiting 2 s each time it
    // meets the end of what came), then 5 s, which the ones still coming
    // never go without growing. Waiting, and as it reads on, until playback
    // moves on from there or it ends, it says it waits for more: also while
    // mpv takes seconds over that read at the end of a file it has seen
    // grow. The next file, asked for while one waits, plays and ends as any
    // file. Freshly written, each is held at its edge from when it is
    // counted (before a look has seen it grow: holdAtDownloadEdgeIfWritten());
    // one cut short an hour ago is not, and ends where it is cut short, as
    // mpv ends it. mpv never holds an edge paused (keep-open with
    // keep-open-pause), not even for a moment as the hold is taken or let
    // go: playback that reached it then would stay paused there. The hold is
    // gone as each file ends.
    //
    // Under Wine it is left out, all of it, and says so (skipped), for the
    // reason grownAfterItsOldEndWasReadPlaysToItsEnd is: Wine's C runtime
    // (9.0) answers every read of a file after one that met its end with
    // nothing, until a seek, however much has come since, and none of
    // mpv's seeks reaches it here. Films and songs alike, with mpv's cache
    // on or off, wait at an edge there with more come, or end before it.
    // (Under Wine 9.0 as it ships, each followed to its end, 7 of the 13
    // fail: 4 of the 6 films, the 24 s song and the AVI on a local disk,
    // and that song on a network drive. All 13 pass, in three runs, with
    // only that line of Wine's runtime taken out; rebuilt from its source
    // unchanged, the runtime fails the first of them as it ships.)
    void downloadWaitsAtItsEdgeAndPlaysOnAsItComes()
    {
        if (underWine())
            VP_SKIP("left out under Wine, whose C runtime reads nothing more of a file once a read has met "
                    "its end, until a seek, however it grows (see above)");
        constexpr int stallMs = 5000;
        MpvPlayer::setDownloadStallForTests(0);   // the app's, until every one waits
        const auto stall = qScopeGuard([] { MpvPlayer::setDownloadStallForTests(0); });
        struct Case {
            const char *file = nullptr;
            double stated = 0;
            bool steps = false;    // 10 % at a time (else falls behind, then the rest)
            bool cache = false;    // as on a network drive
            bool holdAtEnd = false;
            bool stops = false;    // the download stops for good at the edge
            bool next = false;     // another file is asked for while it waits
            bool old = false;      // cut short an hour ago, never grows
            QString path;
            QByteArray all;
            qsizetype written = 0;
            QElapsedTimer lastWrite;
            std::unique_ptr<MpvPlayer> player;
            std::unique_ptr<QSignalSpy> loaded, ended, incomplete, heldAtEnd;
            double furthest = 0;
            double furthestBeforeWhole = 0;
            bool whole = false;
            QList<double> edges;   // where it began to wait, each time
            QElapsedTimer firstWait;   // since it first began to wait
            QElapsedTimer waited;  // since it last began to wait
            bool waiting = false;
            qint64 waitedMs = -1;  // how long it first waited, once it played on or ended
            qint64 longestWaitMs = 0;   // the longest it waited at an edge, once it played on or ended
            int pieces = 0;        // the pieces written while it waits
            int piecesAtEdge = 0;  // ... at the edge it waits at now
            qint64 endedMsAfterLastWrite = -1;
            bool heldAsItEnded = false;   // the edge's hold, as the file ended
            QString pausedHold;    // mpv held an edge paused, as seen
            QString wordWent;      // it no longer said it waits, still waiting there
            bool atEndSaid = false;   // saying mpv makes sure it has ended (isWaitingForDownloadEnd())
            // What has come as it opens, and as it starts to play.
            double opened() const { return steps ? 0.25 : 1.0 / 3; }
            double toEdge() const { return steps ? 0.4 : cache ? 0.4 : 0.5; }
        };
        Case cases[13];
        const auto film = [&](int i, const char *file, bool holdAtEnd = false, bool stops = false, bool next = false) {
            cases[i].file = file;
            cases[i].stated = 30.0;
            cases[i].cache = true;
            cases[i].holdAtEnd = holdAtEnd;
            cases[i].stops = stops;
            cases[i].next = next;
        };
        film(0, "clip_30s_sound.mkv");
        film(1, "clip_30s_sound.mp4");
        film(2, "clip_30s_sound.mp4", true);
        film(3, "clip_30s_sound.mkv", false, true);
        film(4, "clip_30s_sound.mp4", true, true);
        film(5, "clip_30s_sound.mkv", false, false, true);
        cases[6].file = "song_6s_320k.mp3";
        cases[6].stated = 6.06;
        const auto sound = [&](int i, const char *file, bool cache = false, bool stops = false, bool holdAtEnd = false,
                               bool old = false) {
            cases[i].file = file;
            cases[i].stated = QByteArray(file).endsWith(".avi") ? 24.1 : 24.03;
            cases[i].steps = true;
            cases[i].cache = cache;
            cases[i].stops = stops;
            cases[i].holdAtEnd = holdAtEnd;
            cases[i].old = old;
        };
        sound(7, "song_24s_96k.mp3");
        sound(8, "clip_24s.avi");
        sound(9, "song_24s_96k.mp3", true);
        sound(10, "song_24s_96k.mp3", false, true);
        sound(11, "clip_24s.avi", true, true, true);
        sound(12, "song_24s_96k.mp3", false, false, false, true);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // Written up to `share` of all of it, on from what was written.
        const auto writeTo = [](Case &c, double share) {
            const qsizetype to = share > 0.99 ? c.all.size() : qsizetype(c.all.size() * share);
            if (to <= c.written)
                return true;
            QFile out(c.path);
            if (!out.open(c.written ? QIODevice::WriteOnly | QIODevice::Append : QIODevice::WriteOnly)
                || out.write(c.all.mid(c.written, to - c.written)) != to - c.written)
                return false;
            c.written = to;
            c.whole = to == c.all.size();
            c.lastWrite.start();
            return true;
        };
        const auto share = [](const Case &c) { return double(c.written) / c.all.size(); };
        const auto keepOpen = [](MpvPlayer &player) {
            const QVariant v = player.getMpvProperty(QStringLiteral("keep-open"));
            return v.typeId() == QMetaType::Bool ? v.toBool() : v.toString() != QLatin1String("no");
        };
        for (Case &c : cases) {
            QFile in(media(c.file));
            QVERIFY(in.open(QIODevice::ReadOnly));
            c.all = in.readAll();
            c.path = dir.filePath(QStringLiteral("download %1 %2").arg(&c - cases).arg(QLatin1String(c.file)));
            QVERIFY(writeTo(c, c.opened()));
            if (c.old) {
                QFile file(c.path);
                QVERIFY(file.open(QIODevice::ReadWrite));
                QVERIFY(file.setFileTime(QDateTime::currentDateTime().addSecs(-3600),
                                         QFileDevice::FileModificationTime));
            }
            c.player = std::make_unique<MpvPlayer>(MpvPlayer::Mode::Headless);
            showLog(*c.player);
            c.player->setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
            c.player->setMpvProperty(QStringLiteral("vo"), QStringLiteral("null"));
            if (c.cache)
                c.player->setMpvProperty(QStringLiteral("cache"), QStringLiteral("yes"));
            c.player->setHoldAtEnd(c.holdAtEnd);
            c.loaded = std::make_unique<QSignalSpy>(c.player.get(), &MpvPlayer::fileLoaded);
            c.ended = std::make_unique<QSignalSpy>(c.player.get(), &MpvPlayer::endOfFile);
            c.incomplete = std::make_unique<QSignalSpy>(c.player.get(), &MpvPlayer::fileIncomplete);
            c.heldAtEnd = std::make_unique<QSignalSpy>(c.player.get(), &MpvPlayer::reachedEnd);
            connect(c.player.get(), &MpvPlayer::positionChanged, c.player.get(), [&c](double at) {
                c.furthest = std::max(c.furthest, at);
                if (!c.whole)
                    c.furthestBeforeWhole = std::max(c.furthestBeforeWhole, at);
            });
            connect(c.player.get(), &MpvPlayer::waitingForDownloadChanged, c.player.get(), [&c](bool waiting,
                                                                                                    bool atEnd) {
                // Not at an edge: short of the end of a download whole now,
                // mpv makes sure it has ended (passed over here: tst_player
                // aDownloadThatComesWholeNearItsEndSaysWhyItStandsStill).
                // At an edge as the download comes whole, the word turns to
                // that (MpvPlayer::readToTheEnd()): still the wait there.
                if (atEnd && c.waiting)
                    return;
                if (atEnd || (!waiting && std::exchange(c.atEndSaid, false))) {
                    c.atEndSaid = atEnd;
                    return;
                }
                // A film may wait a moment short of the end of what came:
                // mpv's cache met the end of what came at first, a third,
                // before a look saw the file grow (seen on a busy computer),
                // and it reads on from there. Not the edge it falls behind
                // at: passed over.
                if (!c.steps && (waiting ? c.player->position() < c.stated * c.toEdge() - 2.5 : c.edges.isEmpty()))
                    return;
                c.waiting = waiting;
                if (waiting) {
                    c.edges.append(c.player->position());
                    c.waited.start();
                    if (!c.firstWait.isValid())
                        c.firstWait.start();
                    c.piecesAtEdge = 0;
                    return;
                }
                if (c.waitedMs < 0 && c.waited.isValid())
                    c.waitedMs = c.waited.elapsed();
                if (c.waited.isValid())
                    c.longestWaitMs = std::max(c.longestWaitMs, c.waited.elapsed());
                // Said until playback moves on from there, or it leaves
                // that end (it ends, or another file starts).
                if (c.wordWent.isEmpty() && std::abs(c.player->position() - c.edges.last()) < 0.2
                    && c.player->holdsAtDownloadEdgeForTests())
                    c.wordWent = QStringLiteral("%1: no longer said at %2, still at %3")
                                     .arg(c.path)
                                     .arg(c.player->position())
                                     .arg(c.edges.last());
            });
            const auto end = [&c] {
                c.endedMsAfterLastWrite = c.lastWrite.elapsed();
                c.heldAsItEnded = c.heldAsItEnded || c.player->holdsAtDownloadEdgeForTests();
            };
            connect(c.player.get(), &MpvPlayer::endOfFile, c.player.get(), end);
            connect(c.player.get(), &MpvPlayer::reachedEnd, c.player.get(), end);
            c.player->pause();
            c.player->load(c.path);
        }
        // mpv's own hold, as often as can be seen: never at an end that it
        // would pause at, but for the last file of a list. (Read the pause,
        // the hold, and the pause again: mpv takes each setting as it comes,
        // also between two reads, and a hold taken or let go in the right
        // order is never both at once.)
        QTimer watch;
        watch.setInterval(10);
        connect(&watch, &QTimer::timeout, &watch, [&] {
            const auto pauses = [](MpvPlayer &player) {
                return player.getMpvProperty(QStringLiteral("keep-open-pause")).toBool();
            };
            for (Case &c : cases) {
                if (c.holdAtEnd || !c.pausedHold.isEmpty() || !pauses(*c.player) || !keepOpen(*c.player))
                    continue;
                if (pauses(*c.player))
                    c.pausedHold = QStringLiteral("%1: held paused at %2").arg(c.path).arg(c.player->position());
            }
        });
        watch.start();
        for (Case &c : cases) {
            QTRY_VERIFY_WITH_TIMEOUT(!c.loaded->isEmpty(), kTimeoutMs);
            // Counted: what is there, a quarter or a third.
            QTRY_VERIFY2_WITH_TIMEOUT(c.player->duration() > 0 && c.player->duration() < c.stated * (c.opened() + 0.07),
                                      qPrintable(QString::number(c.player->duration())), kTimeoutMs);
            // Held at its edge from then on, if written to lately: mpv too.
            QTRY_COMPARE_WITH_TIMEOUT(c.player->holdsAtDownloadEdgeForTests(), !c.old, kTimeoutMs);
            QTRY_COMPARE_WITH_TIMEOUT(keepOpen(*c.player), !c.old || c.holdAtEnd, kTimeoutMs);
            // It starts 3 s before what is there ends; the short song at its
            // start.
            if (c.stated > 10) {
                c.player->seek(c.player->duration() - 3);
                QTRY_VERIFY_WITH_TIMEOUT(!c.player->isSeeking(), kTimeoutMs);
            }
        }
        // More comes as it plays, seen at the next look at the file, and
        // playback, at two or three times the speed, catches up with it in a
        // few seconds. (The one cut short long ago gets nothing more.)
        for (Case &c : cases) {
            if (!c.old)
                QVERIFY(writeTo(c, c.toEdge()));
            c.player->setMpvProperty(QStringLiteral("speed"), c.steps ? 3.0 : 2.0);
            c.player->play();
        }
        // Each reaches the end of what came, and waits there. Falling behind:
        // a 60th of it every 2 s (less in all than it waits for), and it
        // waits on; the rest after 5.5 s, and it plays on, at four times the
        // speed; the next file 2 s in. A step at a time: 10 % at once (2.4 s,
        // less than it waits for), and every 2 s 10 % more, and it plays on,
        // before it is whole; as it plays, once 20 % came while it waited,
        // the rest, a fifth at a time, ahead of it. Of the ones that stop, a
        // film gets nothing more, a song or an AVI the first 10 %.
        bool stallShort = false;
        QString fault;
        const auto done = [](const Case &c) {
            if (c.steps)
                return !c.ended->isEmpty() || !c.heldAtEnd->isEmpty();
            return c.whole || (c.stops && !c.edges.isEmpty());
        };
        QTRY_VERIFY_WITH_TIMEOUT(([&] {
                                     bool all = true;
                                     bool allWaited = true;
                                     for (Case &c : cases) {
                                         if (!c.old && (!c.firstWait.isValid() || c.firstWait.elapsed() < 2000))
                                             allWaited = false;
                                         const bool over = !c.ended->isEmpty() || !c.heldAtEnd->isEmpty();
                                         if (over && !c.whole && !c.old && !(c.stops && !c.edges.isEmpty())) {
                                             fault = QStringLiteral("%1 ended at %2 (waited at %3), %4 written")
                                                         .arg(c.path)
                                                         .arg(c.furthest)
                                                         .arg(c.edges.isEmpty() ? -1 : c.edges.last())
                                                         .arg(share(c));
                                             return true;
                                         }
                                         if (!c.steps && !over && !c.incomplete->isEmpty()) {
                                             fault = QStringLiteral("%1 told cut short at %2").arg(c.path).arg(c.furthest);
                                             return true;
                                         }
                                         if (done(c))
                                             continue;
                                         all = false;
                                         if (c.old || c.edges.isEmpty())
                                             continue;
                                         if (!c.steps) {
                                             if (c.stops)
                                                 continue;
                                             if (c.next) {
                                                 if (c.waited.elapsed() > 2000) {
                                                     c.player->load(media("tone.m4a"));
                                                     c.whole = true;
                                                 }
                                                 continue;
                                             }
                                             const double piece = c.toEdge() + (c.pieces + 1) / 60.0;
                                             if (c.pieces < 3 && c.waited.elapsed() > 500 + 2000 * c.pieces
                                                 && writeTo(c, piece))
                                                 ++c.pieces;
                                             if (c.waited.elapsed() > 5500) {
                                                 if (!c.player->isWaitingForDownload()
                                                     || c.player->position() > c.edges.last() + 0.5) {
                                                     fault = QStringLiteral("%1 at %2 (waited at %3) played on after %4 ms")
                                                                 .arg(c.path)
                                                                 .arg(c.player->position())
                                                                 .arg(c.edges.last())
                                                                 .arg(c.waitedMs);
                                                     return true;
                                                 }
                                                 writeTo(c, 1);
                                                 c.player->setMpvProperty(QStringLiteral("speed"), 4.0);
                                             }
                                             continue;
                                         }
                                         if (!c.waiting) {
                                             if (!c.stops && c.pieces >= 2) {
                                                 const double at = c.player->position() / c.stated;
                                                 if (at > 0.6)
                                                     writeTo(c, 1);
                                                 else if (at > 0.45)
                                                     writeTo(c, std::max(share(c), 0.8));
                                             }
                                             continue;
                                         }
                                         // Waiting this long with more there to play: it didn't read on.
                                         if (!c.stops && c.waited.elapsed() > 7000) {
                                             fault = QStringLiteral("%1 waits at %2 for %3 ms, %4 written")
                                                         .arg(c.path)
                                                         .arg(c.edges.last())
                                                         .arg(c.waited.elapsed())
                                                         .arg(share(c));
                                             return true;
                                         }
                                         if ((c.stops ? c.pieces < 1 : !c.whole)
                                             && c.waited.elapsed() >= 2000 * c.piecesAtEdge
                                             && writeTo(c, share(c) + 0.1)) {
                                             ++c.pieces;
                                             ++c.piecesAtEdge;
                                         }
                                     }
                                     if (allWaited && !stallShort) {
                                         MpvPlayer::setDownloadStallForTests(stallMs);
                                         stallShort = true;
                                     }
                                     return all;
                                 }()),
                                 6 * kTimeoutMs);
        QVERIFY2(fault.isEmpty(), qPrintable(fault));
        // Then each ends: held there as the last of a list, else ended.
        for (Case &c : cases) {
            if (c.next)
                QTRY_VERIFY2_WITH_TIMEOUT(c.ended->count() >= 2, qPrintable(c.path), kTimeoutMs);
            else if (c.holdAtEnd)
                QTRY_VERIFY2_WITH_TIMEOUT(!c.heldAtEnd->isEmpty(), qPrintable(c.path), 2 * kTimeoutMs);
            else
                QTRY_VERIFY2_WITH_TIMEOUT(!c.ended->isEmpty(), qPrintable(c.path), 2 * kTimeoutMs);
        }
        watch.stop();
        for (Case &c : cases) {
            qInfo("%s: waited at %s, first for %lld ms, at most %lld ms; played to %.2f (%.2f before it was whole); "
                  "ended %lld ms after the last write",
                  qPrintable(c.path),
                  qPrintable([&] {
                      QStringList at;
                      for (const double edge : std::as_const(c.edges))
                          at << QString::number(edge, 'f', 2);
                      return at.join(QLatin1String(", "));
                  }()),
                  c.waitedMs, c.longestWaitMs, c.furthest, c.furthestBeforeWhole, c.endedMsAfterLastWrite);
            QVERIFY2(c.pausedHold.isEmpty(), qPrintable(c.pausedHold));
            QVERIFY2(c.wordWent.isEmpty(), qPrintable(c.wordWent));
            QVERIFY2(!c.heldAsItEnded, qPrintable(c.path));
            QVERIFY(!c.player->holdsAtDownloadEdgeForTests());
            QVERIFY(!c.player->isWaitingForDownload());
            if (c.old) {
                // Ended where it is cut short, at once, with no wait.
                QVERIFY2(c.edges.isEmpty(), qPrintable(c.path));
                QCOMPARE(c.ended->first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
                QCOMPARE(c.incomplete->count(), 1);
                QVERIFY2(c.furthest < c.stated * 0.3, qPrintable(QString::number(c.furthest)));
                continue;
            }
            // Waited at the end of what came, not before it (mpv's cache may
            // meet the end of what came at first, a quarter, before a look
            // sees the file grow; a film's, above).
            QVERIFY2(!c.edges.isEmpty() && c.edges.first() > c.stated * (c.steps ? c.opened() : c.toEdge()) - 2.5
                         && c.edges.first() < c.stated * c.toEdge() + 0.5,
                     qPrintable(QStringLiteral("%1 waited at %2").arg(c.path).arg(c.edges.value(0, -1))));
            if (c.next) {
                // The download stopped, with no word that it is cut short;
                // the next plays to its own end, and ends there.
                QCOMPARE(c.ended->at(0).at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Stop);
                QCOMPARE(c.ended->at(1).at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
                QVERIFY(holdmpv::sameFile(c.ended->at(1).at(1).toString(), media("tone.m4a")));
                QVERIFY(c.incomplete->isEmpty());
                QVERIFY(c.heldAtEnd->isEmpty());
                QVERIFY(c.waitedMs >= 0);
                continue;
            }
            if (c.holdAtEnd) {
                QVERIFY(c.player->isAtEnd());
                QTRY_VERIFY_WITH_TIMEOUT(c.player->isPaused(), kTimeoutMs);
                QVERIFY(c.ended->isEmpty());
            } else {
                QCOMPARE(c.ended->first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
            }
            if (c.stops) {
                // Waited, then, once the download had stopped for a while,
                // played all that came, and ended there, cut short, told,
                // then and not before.
                // (What came of a song or an AVI as it reached its edge,
                // mpv's reader may read itself, and play at once.)
                QVERIFY(!c.whole);
                if (c.steps)
                    QVERIFY2(c.furthest > c.stated * share(c) - 1.5,
                             qPrintable(QStringLiteral("%1 played to %2 of %3 written")
                                            .arg(c.path)
                                            .arg(c.furthest)
                                            .arg(share(c))));
                else
                    QVERIFY2(c.waitedMs > 2000 && c.furthest < c.edges.first() + 0.5,
                             qPrintable(QStringLiteral("%1 played to %2, waited at %3 for %4 ms")
                                            .arg(c.path)
                                            .arg(c.furthest)
                                            .arg(c.edges.first())
                                            .arg(c.waitedMs)));
                QVERIFY2(c.endedMsAfterLastWrite > stallMs,
                         qPrintable(QStringLiteral("%1 ended %2 ms after the last write")
                                        .arg(c.path)
                                        .arg(c.endedMsAfterLastWrite)));
                if (!c.holdAtEnd)
                    QCOMPARE(c.incomplete->count(), 1);
                continue;
            }
            // Played on from its edge, a step at a time long before it was
            // whole, and to its real end once it was, not cut short.
            QVERIFY(c.whole);
            if (c.steps) {
                QVERIFY2(c.furthestBeforeWhole > c.stated * 0.6 - 0.5,
                         qPrintable(QStringLiteral("%1 played to %2 before it was whole")
                                        .arg(c.path)
                                        .arg(c.furthestBeforeWhole)));
                // Not on at the first piece: it waited until 4 s more had
                // come, a second piece, 2 s on (1.1 s at most when it read
                // on at each piece, 2.2-3.1 s here).
                QVERIFY2(c.longestWaitMs > 1800,
                         qPrintable(QStringLiteral("%1 waited %2 ms at most").arg(c.path).arg(c.longestWaitMs)));
            } else
                QVERIFY2(c.waitedMs > 5000, qPrintable(QStringLiteral("%1 waited %2 ms").arg(c.path).arg(c.waitedMs)));
            QVERIFY2(c.furthest > c.stated - 0.5,
                     qPrintable(QStringLiteral("%1 played to %2").arg(c.path).arg(c.furthest)));
            QVERIFY2(c.incomplete->isEmpty(), qPrintable(c.path));
        }
    }

    // A song whose download came whole while it played, paused in its last
    // moment: mpv's reader waits 2 s each time it meets the end of a file it
    // has seen grow, so the song reaches its end while paused, and mpv,
    // idle all along, never says so (MpvPlayer::
    // lookForAnEndNotSaid()). Played again, it stood at its end
    // for good, held at the edge of what had come, and the next file never
    // started; the last of a list was never held at its end. Now it ends,
    // or is held there, as it plays again.
    void aSongWhoseDownloadEndsWhilePausedEndsAsItPlaysAgain()
    {
        struct Case {
            bool holdAtEnd = false;
            QString path;
            std::unique_ptr<MpvPlayer> player;
            std::unique_ptr<QSignalSpy> loaded, ended, heldAtEnd;
            bool pausedNearEnd = false;
            double pausedAt = -1;
            QElapsedTimer sincePlay;
            qint64 endedMs = -1;   // after it played again
        };
        Case cases[2];
        cases[1].holdAtEnd = true;
        constexpr double kStated = 24.03;
        QFile in(media("song_24s_96k.mp3"));
        QVERIFY(in.open(QIODevice::ReadOnly));
        const QByteArray all = in.readAll();
        const qsizetype first = all.size() * 3 / 5;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        for (Case &c : cases) {
            c.path = dir.filePath(QStringLiteral("download %1.mp3").arg(&c - cases));
            QFile out(c.path);
            QVERIFY(out.open(QIODevice::WriteOnly));
            QCOMPARE(out.write(all.left(first)), first);
            out.close();
            c.player = std::make_unique<MpvPlayer>(MpvPlayer::Mode::Headless);
            showLog(*c.player);
            c.player->setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
            c.player->setMpvProperty(QStringLiteral("vo"), QStringLiteral("null"));
            c.player->setHoldAtEnd(c.holdAtEnd);
            c.loaded = std::make_unique<QSignalSpy>(c.player.get(), &MpvPlayer::fileLoaded);
            c.ended = std::make_unique<QSignalSpy>(c.player.get(), &MpvPlayer::endOfFile);
            c.heldAtEnd = std::make_unique<QSignalSpy>(c.player.get(), &MpvPlayer::reachedEnd);
            const auto end = [&c] {
                if (c.endedMs < 0 && c.sincePlay.isValid())
                    c.endedMs = c.sincePlay.elapsed();
            };
            connect(c.player.get(), &MpvPlayer::endOfFile, c.player.get(), end);
            connect(c.player.get(), &MpvPlayer::reachedEnd, c.player.get(), end);
            c.player->pause();
            c.player->load(c.path);
        }
        for (Case &c : cases) {
            QTRY_VERIFY_WITH_TIMEOUT(!c.loaded->isEmpty(), kTimeoutMs);
            // Counted: three fifths of it, written just now; held at the
            // edge of what has come.
            QTRY_VERIFY2_WITH_TIMEOUT(c.player->duration() > 0 && c.player->duration() < kStated * 0.7,
                                      qPrintable(QString::number(c.player->duration())), kTimeoutMs);
            QTRY_VERIFY_WITH_TIMEOUT(c.player->holdsAtDownloadEdgeForTests(), kTimeoutMs);
        }
        // The rest, at once, long before mpv's reader gets there (it reads
        // a second or two ahead of the start): whole at the next look.
        for (Case &c : cases) {
            QFile out(c.path);
            QVERIFY(out.open(QIODevice::WriteOnly | QIODevice::Append));
            QCOMPARE(out.write(all.mid(first)), all.size() - first);
        }
        for (Case &c : cases)
            QTRY_VERIFY2_WITH_TIMEOUT(std::abs(c.player->duration() - kStated) < 0.5,
                                      qPrintable(QString::number(c.player->duration())), kTimeoutMs);
        // Played from a second before its end, and paused in its last
        // quarter second: mpv has decoded all of its sound by then, and its
        // reader still waits at the end.
        for (Case &c : cases) {
            connect(c.player.get(), &MpvPlayer::positionChanged, c.player.get(), [&c](double at) {
                if (!c.pausedNearEnd && at >= kStated - 0.25) {
                    c.pausedNearEnd = true;
                    c.pausedAt = at;
                    c.player->pause();
                }
            });
            c.player->seek(kStated - 1.2);
            c.player->play();
        }
        for (Case &c : cases) {
            QTRY_VERIFY2_WITH_TIMEOUT(c.pausedNearEnd && c.player->isPaused(),
                                      qPrintable(QStringLiteral("%1 at %2").arg(c.path).arg(c.player->position())),
                                      kTimeoutMs);
            // mpv reaches the end while paused, and says nothing.
            QTRY_VERIFY2_WITH_TIMEOUT(c.player->getMpvProperty(QStringLiteral("eof-reached")).toBool(),
                                      qPrintable(QStringLiteral("%1 paused at %2").arg(c.path).arg(c.pausedAt)),
                                      kTimeoutMs);
            QVERIFY2(c.ended->isEmpty() && c.heldAtEnd->isEmpty(),
                     qPrintable(QStringLiteral("%1 ended before it was paused, at %2").arg(c.path).arg(c.pausedAt)));
        }
        for (Case &c : cases) {
            c.sincePlay.start();
            c.player->play();
        }
        for (Case &c : cases) {
            if (c.holdAtEnd) {
                QTRY_VERIFY2_WITH_TIMEOUT(!c.heldAtEnd->isEmpty(),
                                          qPrintable(QStringLiteral("%1 at %2").arg(c.path).arg(c.player->position())),
                                          kTimeoutMs);
                QVERIFY(c.player->isAtEnd());
                QVERIFY(c.ended->isEmpty());
            } else {
                QTRY_VERIFY2_WITH_TIMEOUT(!c.ended->isEmpty(),
                                          qPrintable(QStringLiteral("%1 at %2").arg(c.path).arg(c.player->position())),
                                          kTimeoutMs);
                QCOMPARE(c.ended->first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
            }
            qInfo("%s: paused at %.2f, %s %lld ms after it played again", qPrintable(c.path), c.pausedAt,
                  c.holdAtEnd ? "held at its end" : "ended", c.endedMs);
            QVERIFY2(c.endedMs >= 0 && c.endedMs < 3000, qPrintable(QString::number(c.endedMs)));
        }
    }

    // A read on (MpvPlayer::readOnFromHere(): a file still being written
    // has grown past where mpv read it to) that waits behind a keyframe
    // seek, which mpv has made but not yet said it landed: the file reaches
    // its own end meanwhile, held there as the last of a list. A seek of the
    // person's to that end, taking the read on's place, is not made, as at
    // any end mpv holds (MpvPlayer::startSeek()): the end stays, said once.
    // The read on's leave to pass that guard, meant for the end of what had
    // come of a download, went to the person's seek, which undid the end:
    // mpv, paused there, stopped on the last frame without calling it the
    // end, and the end was said again.
    void aSeekToTheEndAfterAWaitingReadOnKeepsTheHeldEnd()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        player.setMpvProperty(QStringLiteral("vo"), QStringLiteral("null"));
        player.setHoldAtEnd(true);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy held(&player, &MpvPlayer::reachedEnd);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        const auto eof = [&] { return player.getMpvProperty(QStringLiteral("eof-reached")).toBool(); };
        const auto mpvAt = [&] { return player.getMpvProperty(QStringLiteral("time-pos")).toDouble(); };
        player.setMpvProperty(QStringLiteral("speed"), 4.0);
        player.load(media("tone.mp3"));
        player.play();
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(!held.isEmpty(), kTimeoutMs);
        QTRY_VERIFY_WITH_TIMEOUT(player.isPaused(), kTimeoutMs);
        const double length = player.duration();
        QVERIFY2(length > 1.5, qPrintable(QString::number(length)));

        player.holdPlaybackRestartsForTests(true);
        const auto unhold = qScopeGuard([&] { player.holdPlaybackRestartsForTests(false); });
        player.seekTo(length - 1, false);
        QVERIFY(player.isSeeking());
        QTRY_VERIFY2_WITH_TIMEOUT(!eof() && std::abs(mpvAt() - (length - 1)) < 0.2, qPrintable(QString::number(mpvAt())),
                                  kTimeoutMs);
        player.readOnFromHereForTests();   // waits behind it
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(player.isAtEnd() && eof(), kTimeoutMs);
        QTRY_VERIFY_WITH_TIMEOUT(player.isPaused(), kTimeoutMs);
        QVERIFY(player.isSeeking());
        const qsizetype heldBefore = held.count();

        player.seekTo(length, true);
        player.holdPlaybackRestartsForTests(false);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QTest::qWait(200);   // a seek made would land and say the end by now
        QVERIFY(player.isAtEnd());
        QVERIFY2(eof(), "mpv no longer holds the end");
        QCOMPARE(held.count(), heldBefore);
        QVERIFY(ended.isEmpty());
    }

    // A Matroska download looked at again as it grows goes on from the
    // clusters it counted last (scanCutShort()'s hint). Something else
    // between two clusters (padding here; a SeekHead, Cues or Tags that a
    // writer puts there) is stepped over: the length grows as far as a
    // fresh look finds, not only to the clusters before it until the file
    // is whole.
    void cutShortMatroskaGrowsPastWhatIsBetweenClusters()
    {
        QFile in(media("clip_30s_sound.mkv"));
        QVERIFY(in.open(QIODevice::ReadOnly));
        QByteArray whole = in.readAll();
        // Its Segment's size: 8 bytes, the first of them 0x01, at byte 44
        // (after the 40-byte EBML header and the Segment's ID). The
        // seventh cluster starts at byte 70843.
        QCOMPARE(quint8(whole[44]), quint8(0x01));
        QCOMPARE(whole.mid(70843, 4), QByteArray("\x1F\x43\xB6\x75", 4));
        const QByteArray padding = QByteArray("\xEC\xBE", 2) + QByteArray(62, '\0');   // Void, 62 bytes of body
        whole.insert(70843, padding);
        quint64 segment = 0;
        for (int i = 45; i < 52; ++i)
            segment = segment << 8 | quint8(whole[i]);
        segment += padding.size();
        for (int i = 51; i >= 45; --i, segment >>= 8)
            whole[i] = char(segment & 0xFF);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("download.mkv"));
        const auto writeUpTo = [&](qsizetype bytes) {
            QFile out(path);
            return out.open(QIODevice::WriteOnly) && out.write(whole.left(bytes)) == bytes;
        };
        // Whole, the padding counted in its size: not cut.
        QVERIFY(writeUpTo(whole.size()));
        QVERIFY(!medialength::scanCutShort(path));
        QVERIFY(writeUpTo(whole.size() / 2));   // in the cluster before the padding
        qint64 hint = -1;
        const std::optional<double> half = medialength::scanCutShort(path, {}, &hint);
        QVERIFY(half);
        QVERIFY2(hint > 0 && hint < 70843, qPrintable(QString::number(hint)));
        for (const qsizetype bytes : {whole.size() * 4 / 5, whole.size() * 9 / 10}) {
            QVERIFY(writeUpTo(bytes));
            const std::optional<double> fresh = medialength::scanCutShort(path);
            const std::optional<double> again = medialength::scanCutShort(path, {}, &hint);
            QVERIFY(fresh && again);
            QVERIFY2(*fresh > *half + 5, qPrintable(QString::number(*fresh)));
            QVERIFY2(std::abs(*again - *fresh) < 0.01, qPrintable(QStringLiteral("%1 / %2").arg(*again).arg(*fresh)));
        }
    }

    // A look at a grown file that finds nothing, though the file still
    // states more than it holds (a read that failed, here as the file is
    // made shorter while it is read), is no sign that it is whole: the
    // length of what is there stays, and the next look that can tell
    // gives the file its own once it is.
    void cutShortFileThatGrowsKeepsItsLengthWhenALookFails()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile in(media("clip_30s_sound.mp4"));
        QVERIFY(in.open(QIODevice::ReadOnly));
        const QByteArray whole = in.readAll();
        static QString path;
        path = dir.filePath(QStringLiteral("download.mp4"));
        static qint64 half = 0;
        half = whole.size() / 2;
        const auto write = [&](qsizetype from, qsizetype to) {
            QFile out(path);
            return out.open(QIODevice::WriteOnly | QIODevice::Append) && out.write(whole.mid(from, to - from)) == to - from;
        };
        QVERIFY(write(0, half));
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - 13.8) < 0.15,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        // The next look's count opens the file, and it is cut back to half
        // before it is read (its reads come up short).
        static std::atomic<int> state{0};
        state = 1;
        medialength::setOpenedHookForTests([](const QString &opened) {
            int expected = 1;
            if (opened == path && state.compare_exchange_strong(expected, 2)) {
                QFile f(path);
                if (f.open(QIODevice::ReadWrite))
                    f.resize(half);
            }
        });
        const auto undoHook = qScopeGuard([] { medialength::setOpenedHookForTests(nullptr); });
        QVERIFY(write(half, whole.size() * 3 / 4));
        QTRY_COMPARE_WITH_TIMEOUT(state.load(), 2, kTimeoutMs);
        QTest::qWait(1000);
        QVERIFY2(std::abs(player.duration() - 13.8) < 0.15, qPrintable(QString::number(player.duration())));
        // Whole: its own length.
        QVERIFY(write(half, whole.size()));
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - 30.0) < 0.15,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
    }

    // The length of what is there, found a moment after a cut-short file
    // loads, can come after Next: mpv still takes the file down (a drive
    // slow to let go of it), and the bar names the next file already. It
    // shows no length then, as for any file just asked for, not the last
    // file's; and the next file has its own once it starts.
    void cutShortLengthFoundAfterNextIsNotShown()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        static QString path;
        path = dir.filePath(QStringLiteral("half.mkv"));
        {
            QFile in(media("clip_30s_sound.mkv"));
            QVERIFY(in.open(QIODevice::ReadOnly));
            const QByteArray whole = in.readAll();
            QFile out(path);
            QVERIFY(out.open(QIODevice::WriteOnly));
            QCOMPARE(out.write(whole.left(whole.size() / 2)), whole.size() / 2);
        }
        // The look at the file waits, once it opens it, until let go.
        static std::atomic<int> state{0};
        state = 0;
        medialength::setOpenedHookForTests([](const QString &opened) {
            int expected = 0;
            if (opened == path && state.compare_exchange_strong(expected, 1)) {
                while (state.load() == 1)
                    QThread::msleep(5);
            }
        });
        const auto undoHook = qScopeGuard([] {
            state = 2;
            medialength::setOpenedHookForTests(nullptr);
        });
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_COMPARE_WITH_TIMEOUT(state.load(), 1, kTimeoutMs);
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - 30.0) < 0.15,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        // Next, while mpv holds the cut file before taking it down; the
        // look finds its length then.
        {
            holdmpv::BeforeNextFile hold(player, "on_unload");
            player.load(media("clip_160x90.mp4"));
            QVERIFY(hold.reached());
            QCOMPARE(player.duration(), 0.0);
            state = 2;
            QTest::qWait(500);
            QVERIFY2(player.duration() == 0.0, qPrintable(QString::number(player.duration())));
        }
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 2, kTimeoutMs);
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - 2.0) < 0.1,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        QTest::qWait(300);
        QVERIFY2(std::abs(player.duration() - 2.0) < 0.1, qPrintable(QString::number(player.duration())));
        QVERIFY(!player.watchesCutGrowthForTests());
    }

    // Playback that passes the length of what was there (the file has
    // grown since) grows it at once, before the next look at the file: the
    // bar's end is never short of the place.
    void cutShortFileGrowsAsPlaybackPassesIt()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile in(media("clip_30s_sound.mp4"));
        QVERIFY(in.open(QIODevice::ReadOnly));
        const QByteArray whole = in.readAll();
        const QString path = dir.filePath(QStringLiteral("download.mp4"));
        {
            QFile out(path);
            QVERIFY(out.open(QIODevice::WriteOnly));
            QCOMPARE(out.write(whole.left(whole.size() / 2)), whole.size() / 2);
        }
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - 13.8) < 0.15,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        // The next look at the file comes late (a slow drive).
        MpvPlayer::setFileLookDelayForTests(60000);
        const auto undoDelay = qScopeGuard([] { MpvPlayer::setFileLookDelayForTests(0); });
        {
            QFile out(path);
            QVERIFY(out.open(QIODevice::WriteOnly | QIODevice::Append));
            QCOMPARE(out.write(whole.mid(whole.size() / 2)), whole.size() - whole.size() / 2);
        }
        player.seek(12.5);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        player.play();
        QTRY_VERIFY2_WITH_TIMEOUT(player.position() > 15.0, qPrintable(QString::number(player.position())),
                                  kTimeoutMs);
        player.pause();
        QVERIFY2(player.duration() >= player.position() - 0.01,
                 qPrintable(QStringLiteral("%1 s long at %2 s").arg(player.duration()).arg(player.position())));
        // Seeks go as far as it has played.
        const double reached = player.duration();
        player.seek(reached);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(player.position() > 15.0 - 0.15, qPrintable(QString::number(player.position())));
    }

    // A file cut short whose reader says nothing of the cut (its index
    // first, nothing of its own after its frames: mpv's Matroska reader
    // finds nothing missing). Found cut by the look at it, its end is still
    // told as early.
    void cutShortFileMpvSaysNothingOfIsToldEarly()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("download.mkv"));
        QVERIFY(QFile::copy(media("clip_30s_sound_cues_first.mkv"), path));
        {
            QFile cut(path);
            QVERIFY(cut.open(QIODevice::ReadWrite));
            QVERIFY(cut.resize(cut.size() * 9 / 10));
        }
        MpvPlayer player(MpvPlayer::Mode::Headless);
        QStringList saidCut;
        QObject::connect(&player, &MpvPlayer::logMessage, [&](const QString &level, const QString &text) {
            qInfo("mpv %s: %s", qPrintable(level), qPrintable(text));
            if (text.contains(QLatin1String("partial file")) || text.contains(QLatin1String("incomplete file")))
                saidCut << text;
        });
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QSignalSpy incomplete(&player, &MpvPlayer::fileIncomplete);
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY2_WITH_TIMEOUT(player.duration() > 20 && player.duration() < 29,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        player.seek(player.duration() - 1);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        player.play();
        QVERIFY(ended.wait(kTimeoutMs));
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        QVERIFY2(saidCut.isEmpty(), qPrintable(saidCut.join(QLatin1Char('\n'))));
        QCOMPARE(incomplete.count(), 1);
    }

    // A file only in the cloud (iCloud Drive, OneDrive online-only): any
    // read of it waits for all of it to download, so it isn't looked at,
    // cut or not, and keeps the length it states. Here in the cloud, then
    // here.
    void cutShortFileInTheCloudIsNotLookedAt()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("download.mp4"));
        QVERIFY(QFile::copy(media("clip_30s_sound.mp4"), path));
        {
            QFile cut(path);
            QVERIFY(cut.open(QIODevice::ReadWrite));
            QVERIFY(cut.resize(cut.size() / 2));
        }
        static std::atomic<int> opened{0};
        opened = 0;
        medialength::setOpenedHookForTests([](const QString &) { ++opened; });
        static std::atomic<bool> inCloud{true};
        inCloud = true;
        cloudfiles::setForTest([](const QString &) { return inCloud.load(); });
        const auto undo = qScopeGuard([] {
            medialength::setOpenedHookForTests(nullptr);
            cloudfiles::setForTest(nullptr);
        });
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.play();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        // Played a while: the look, had there been one, began long ago.
        QTRY_VERIFY_WITH_TIMEOUT(player.position() > 1.0, kTimeoutMs);
        QVERIFY(QThreadPool::globalInstance()->waitForDone(kTimeoutMs));
        QCoreApplication::processEvents();
        QCOMPARE(opened.load(), 0);
        QVERIFY2(std::abs(player.duration() - 30.0) < 0.15, qPrintable(QString::number(player.duration())));
        // Here: looked at, and the length of what is there.
        inCloud = false;
        loaded.clear();
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - 13.8) < 0.15,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        QVERIFY(opened.load() > 0);
    }

    // An MP4 whose cut leaves every frame there (what is cut off follows
    // the last one: padding, or a box of its own after the frames) is left
    // to mpv: its own length is right.
    void cutShortMp4WithEveryFrameIsLeftToMpv()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile in(media("clip_30s_sound.mp4"));
        QVERIFY(in.open(QIODevice::ReadOnly));
        const QByteArray whole = in.readAll();
        const auto be32 = [](quint32 v) {
            QByteArray b(4, '\0');
            for (int i = 0; i < 4; ++i)
                b[i] = char((v >> (24 - 8 * i)) & 0xff);
            return b;
        };
        // The media data box comes last (index first): said to be 64 KB
        // longer than it is, as if padding after the frames was cut off.
        const qsizetype mdat = whole.lastIndexOf("mdat") - 4;
        QVERIFY(mdat > 0);
        quint32 mdatSize = 0;
        for (int i = 0; i < 4; ++i)
            mdatSize = (mdatSize << 8) | quint8(whole[mdat + i]);
        QCOMPARE(qsizetype(mdat + mdatSize), whole.size());
        QByteArray padded = whole;
        padded.replace(mdat, 4, be32(mdatSize + 65536));
        // A box of its own after the frames, cut partway.
        const QByteArray trailing = whole + be32(65536 + 8) + QByteArray("free") + QByteArray(1000, '\0');
        // Cut by one byte more: a frame is missing, and it is found cut.
        QByteArray frameCut = whole.left(whole.size() - 1);
        const QString path = dir.filePath(QStringLiteral("cut.mp4"));
        const auto scanOf = [&](const QByteArray &bytes) {
            QFile out(path);
            if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate) || out.write(bytes) != bytes.size())
                return std::optional<double>(-1.0);
            out.close();
            return medialength::scanCutShort(path);
        };
        std::optional<double> found = scanOf(padded);
        QVERIFY2(!found, qPrintable(QString::number(found.value_or(0))));
        found = scanOf(trailing);
        QVERIFY2(!found, qPrintable(QString::number(found.value_or(0))));
        found = scanOf(frameCut);
        QVERIFY(found);
        QVERIFY2(*found > 29.0 && *found <= 30.0, qPrintable(QString::number(*found)));
    }

    // A download still being written is looked at again each second. A
    // look at a Matroska file given where the last one's clusters were
    // goes forward from there, a header a cluster: the same length as a
    // look from scratch at every size, and only a few KB read, where the
    // search back from the end read megabytes each time.
    void cutShortMatroskaLookedAtAgainReadsWhatIsNew_data()
    {
        QTest::addColumn<QString>("file");
        QTest::newRow("cues last") << "clip_30s_sound.mkv";
        QTest::newRow("cues first") << "clip_30s_sound_cues_first.mkv";
    }

    void cutShortMatroskaLookedAtAgainReadsWhatIsNew()
    {
        QFETCH(QString, file);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile in(media(qPrintable(file)));
        QVERIFY(in.open(QIODevice::ReadOnly));
        const QByteArray whole = in.readAll();
        const QString path = dir.filePath(QStringLiteral("growing.mkv"));
        QFile out(path);
        QVERIFY(out.open(QIODevice::WriteOnly));
        qint64 hint = -1;
        int hinted = 0;
        for (qsizetype bytes = 509; bytes < whole.size(); bytes += 509) {
            QVERIFY(out.seek(out.size()));
            QVERIFY(out.write(whole.mid(out.size(), bytes - out.size())) > 0);
            QVERIFY(out.flush());
            const std::optional<double> fresh = medialength::scanCutShort(path);
            const qint64 before = hint;
            const std::optional<double> again = medialength::scanCutShort(path, {}, &hint);
            QVERIFY2(fresh == again, qPrintable(QStringLiteral("%1 bytes: %2 s fresh, %3 s from %4")
                                                    .arg(bytes)
                                                    .arg(fresh.value_or(-1))
                                                    .arg(again.value_or(-1))
                                                    .arg(before)));
            if (before >= 0 && again)
                ++hinted;
        }
        QVERIFY2(hinted > 100, qPrintable(QString::number(hinted)));

        // A big file (1 MB frames, a cluster each): what a look given the
        // place reads, by the system's count of this process's reads.
        const auto ebmlSize = [](quint64 v) {
            QByteArray b(8, '\0');
            b[0] = char(0x01);
            for (int i = 1; i < 8; ++i)
                b[i] = char((v >> (8 * (7 - i))) & 0xff);
            return b;
        };
        const auto cluster = [&](quint32 ms) {
            QByteArray block = QByteArray::fromHex("8100008000");   // track 1, time 0, a keyframe
            block.resize(4 + (1 << 20), 'x');
            QByteArray body = QByteArray::fromHex("E784");
            for (int i = 3; i >= 0; --i)
                body += char((ms >> (8 * i)) & 0xff);
            body += QByteArray::fromHex("A3") + ebmlSize(quint64(block.size())) + block;
            return QByteArray::fromHex("1F43B675") + ebmlSize(quint64(body.size())) + body;
        };
        QByteArray big = QByteArray::fromHex("1A45DFA380")                            // EBML header
                         + QByteArray::fromHex("18538067") + ebmlSize(1ULL << 40)     // Segment: 1 TB
                         + QByteArray::fromHex("1549A966") + ebmlSize(7)
                         + QByteArray::fromHex("2AD7B1830F4240");                     // 1 ms ticks
        for (quint32 i = 0; i < 10; ++i)
            big += cluster(i * 1000);
        const qsizetype one = cluster(0).size();
        const qsizetype head = big.size() - 10 * one;
        const auto writeUpTo = [&](qsizetype bytes) {
            QFile f(path);
            return f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write(big.left(bytes)) == bytes;
        };
        QVERIFY(writeUpTo(head + one * 13 / 2));   // six clusters and half the seventh
        hint = -1;
        std::optional<double> found = medialength::scanCutShort(path, {}, &hint);
        QVERIFY2(found && std::abs(*found - 5.0) < 0.001, qPrintable(QString::number(found.value_or(-1))));
        QVERIFY(hint > 0);
        QVERIFY(writeUpTo(head + one * 17 / 2));   // two more
#ifdef Q_OS_LINUX
        const auto readSoFar = [] {
            QFile io(QStringLiteral("/proc/self/io"));
            if (!io.open(QIODevice::ReadOnly))
                return qint64(-1);
            for (const QByteArray &line : io.readAll().split('\n'))
                if (line.startsWith("rchar:"))
                    return line.mid(6).trimmed().toLongLong();
            return qint64(-1);
        };
        qint64 start = readSoFar();
        QVERIFY(start >= 0);
        found = medialength::scanCutShort(path, {}, &hint);
        const qint64 again = readSoFar() - start;
        start = readSoFar();
        const std::optional<double> fresh = medialength::scanCutShort(path);
        const qint64 fromScratch = readSoFar() - start;
        qInfo("looked at again: %lld bytes read; from scratch: %lld", again, fromScratch);
        QVERIFY2(again < 64 * 1024, qPrintable(QString::number(again)));
        QVERIFY2(fromScratch > 1024 * 1024, qPrintable(QString::number(fromScratch)));
        QCOMPARE(found, fresh);
#else
        found = medialength::scanCutShort(path, {}, &hint);
#endif
        QVERIFY2(found && std::abs(*found - 7.0) < 0.001, qPrintable(QString::number(found.value_or(-1))));
        // A place where no cluster starts (another file under the name):
        // searched back as at first.
        hint = head + 5;
        found = medialength::scanCutShort(path, {}, &hint);
        QVERIFY2(found && std::abs(*found - 7.0) < 0.001, qPrintable(QString::number(found.value_or(-1))));
    }

    // Whether a file states more than it holds: cut anywhere, yes; whole,
    // no. A look at a grown file that found nothing calls it whole only so.
    void cutShortFileStatesMoreThanIsThere()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        for (const char *name : {"clip_30s_sound.mkv", "clip_30s_sound_cues_first.mkv", "clip_30s_sound.mp4",
                                 "clip_30s_sound_apart.mp4"}) {
            QFile in(media(name));
            QVERIFY(in.open(QIODevice::ReadOnly));
            const QByteArray whole = in.readAll();
            QCOMPARE(medialength::statesMoreThanIsThere(media(name)), std::optional<bool>(false));
            const QString path = dir.filePath(QString::fromLatin1(name));
            for (const double part : {0.1, 0.5, 0.9, 0.99}) {
                QFile out(path);
                QVERIFY(out.open(QIODevice::WriteOnly | QIODevice::Truncate));
                const qsizetype bytes = qsizetype(whole.size() * part);
                QCOMPARE(out.write(whole.left(bytes)), bytes);
                out.close();
                QVERIFY2(medialength::statesMoreThanIsThere(path) == std::optional<bool>(true),
                         qPrintable(QStringLiteral("%1 at %2").arg(QLatin1String(name)).arg(part)));
            }
        }
    }

    // A Matroska file made to look cut, its clusters' IDs and times hidden
    // in padding: each found looks forward through the rest (up to the
    // file's end), so the look took about the square of their number,
    // hours for a few MB, and the next file didn't stop it. It now gives up
    // (left to mpv) after a set number of elements in all, and asks to go
    // on as it walks.
    void cutShortMatroskaOfFakeClustersGivesUp()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QByteArray mkv = QByteArray::fromHex("1A45DFA380"                  // EBML header, empty
                                             "185380670100000010000000"    // Segment: 256 MB, more than there is
                                             "1F43B675FFE78100");          // Cluster, of unknown size, time 0
        // Padding (Void), each holding a cluster's ID, unknown size and time:
        // one looked at from there goes on through the padding after it.
        const QByteArray unit = QByteArray::fromHex("EC881F43B675FFE78100");
        constexpr int kUnits = 20000;
        mkv.reserve(mkv.size() + unit.size() * kUnits);
        for (int i = 0; i < kUnits; ++i)
            mkv += unit;
        const QString path = dir.filePath(QStringLiteral("fake.mkv"));
        {
            QFile out(path);
            QVERIFY(out.open(QIODevice::WriteOnly));
            QCOMPARE(out.write(mkv), mkv.size());
        }
        QElapsedTimer took;
        took.start();
        QVERIFY(!medialength::scanCutShort(path));
        QVERIFY2(took.elapsed() < 2000, qPrintable(QString::number(took.elapsed())));
        // Told to stop at its second ask: it asks again soon, and stops.
        int asked = 0;
        took.restart();
        QVERIFY(!medialength::scanCutShort(path, [&] { return ++asked < 2; }));
        QCOMPARE(asked, 2);
        QVERIFY2(took.elapsed() < 2000, qPrintable(QString::number(took.elapsed())));
    }

    // clip_30s_sound.mkv as Chrome saves a recording (MediaRecorder): its
    // Segment and clusters of no stated size (`noSize`: how that is
    // marked), no length, no index. Its clusters' times moved on by `later` ms.
    static QByteArray writtenLive(quint64 later = 0, const QByteArray &noSize = QByteArray::fromHex("01FFFFFFFFFFFFFF"))
    {
        QFile in(media("clip_30s_sound.mkv"));
        if (!in.open(QIODevice::ReadOnly))
            return {};
        const QByteArray mkv = in.readAll();
        // An element's ID, and where its body starts and ends.
        struct Element { quint32 id; qsizetype at, body, end; };
        const auto element = [&mkv](qsizetype at) {
            const auto length = [&](qsizetype i) { return qsizetype(qCountLeadingZeroBits(quint8(mkv[i]))) + 1; };
            Element e{0, at, at + length(at), 0};
            for (qsizetype i = at; i < e.body; ++i)
                e.id = (e.id << 8) | quint8(mkv[i]);
            const qsizetype n = length(e.body);
            quint64 size = quint8(mkv[e.body]) & (0xFF >> n);
            for (qsizetype i = 1; i < n; ++i)
                size = (size << 8) | quint8(mkv[e.body + i]);
            e.body += n;
            e.end = e.body + qsizetype(size);
            return e;
        };
        const Element head = element(0);
        QByteArray live = mkv.left(head.end) + QByteArray::fromHex("18538067") + noSize;
        for (qsizetype at = element(head.end).body; at < mkv.size();) {
            const Element e = element(at);
            at = e.end;
            if (e.id == 0x1654AE6B)   // Tracks
                live += mkv.mid(e.at, e.end - e.at);
            if (e.id != 0x1F43B675)   // Cluster
                continue;
            live += QByteArray::fromHex("1F43B675") + noSize;
            for (qsizetype in = e.body; in < e.end;) {
                const Element child = element(in);
                in = child.end;
                if (child.id == 0xE7) {   // its time
                    quint64 ticks = 0;
                    for (qsizetype i = child.body; i < child.end; ++i)
                        ticks = (ticks << 8) | quint8(mkv[i]);
                    ticks = qToBigEndian(ticks + later);
                    live += QByteArray::fromHex("E788") + QByteArray(reinterpret_cast<const char *>(&ticks), 8);
                } else if (child.id != 0xBF) {   // not its checksum
                    live += mkv.mid(child.at, child.end - child.at);
                }
            }
        }
        return live;
    }

    // Writes `bytes` to `path`, last written `secondsAgo`.
    static bool writeAsOf(const QString &path, const QByteArray &bytes, int secondsAgo)
    {
        QFile out(path);
        return out.open(QIODevice::WriteOnly) && out.write(bytes) == bytes.size() && out.flush()
               && out.setFileTime(QDateTime::currentDateTime().addSecs(-secondsAgo), QFileDevice::FileModificationTime);
    }

    // A recording as a browser saves it says no length: its last frame's
    // time is found.
    void liveRecordingLengthIsItsLastFrame()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("recording.webm"));
        const QByteArray live = writtenLive();
        QVERIFY(live.size() > 100000);
        const auto lengthOf = [&](const QByteArray &bytes) {
            return writeAsOf(path, bytes, 60) ? medialength::scanLiveLength(path).value_or(-1) : -2;
        };
        const auto isAbout = [](double found, double seconds) { return std::abs(found - seconds) < 0.05; };
        QVERIFY2(isAbout(lengthOf(live), 30.0), qPrintable(QString::number(lengthOf(live))));
        QVERIFY(medialength::isWrittenLive(path));
        QVERIFY(!medialength::scanCutShort(path));
        // Other files aren't looked at so.
        for (const char *other : {"clip_30s_sound.mkv", "clip_30s_sound.mp4", "not_media.txt"}) {
            QVERIFY2(!medialength::isWrittenLive(media(other)), other);
            QVERIFY2(!medialength::scanLiveLength(media(other)), other);
        }
        // From a stream that had run for two hours: mpv counts from its start.
        const double joinedLate = lengthOf(writtenLive(2 * 3600 * 1000));
        QVERIFY2(isAbout(joinedLate, 30.0), qPrintable(QString::number(joinedLate)));
        // A shorter recording joined to it, from 0:00 again: the longer one's.
        const double joined = lengthOf(live + live.left(live.size() / 3));
        QVERIFY2(isAbout(joined, 30.0), qPrintable(QString::number(joined)));
        // Stopped anywhere, from inside its header on: what is there.
        double before = -1;
        for (qsizetype bytes = 1; bytes < live.size(); bytes += 2503) {
            const double s = lengthOf(live.left(bytes));
            QVERIFY2(s >= before && s <= 30.05, qPrintable(QStringLiteral("%1 bytes: %2 s").arg(bytes).arg(s)));
            before = s;
        }
        QVERIFY(before > 28.0);
    }

    // Such a recording has its length as it opens, and a skip lands far
    // ahead of what mpv has read. One written to a moment ago may still be
    // being recorded: its length is how far mpv has read, as it is again
    // for one that grows after all.
    void liveRecordingShowsItsLengthOnceItHasStopped()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray live = writtenLive();
        const QString stopped = dir.filePath(QStringLiteral("stopped.webm"));
        const QString running = dir.filePath(QStringLiteral("running.webm"));
        const qsizetype most = live.size() * 9 / 10;
        QVERIFY(writeAsOf(stopped, live.left(most), 60));
        QVERIFY(writeAsOf(running, live, 0));
        MpvPlayer player(MpvPlayer::Mode::Headless);
        MpvPlayer other(MpvPlayer::Mode::Headless);
        showLog(player);
        for (MpvPlayer *p : {&player, &other}) {
            p->setMpvProperty(QStringLiteral("cache"), QStringLiteral("no"));   // reads a second ahead, as in the app
            p->pause();
        }
        QSignalSpy otherLoaded(&other, &MpvPlayer::fileLoaded);
        other.load(running);
        player.load(stopped);
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - 27.0) < 0.5,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        const double length = player.duration();
        QTRY_VERIFY_WITH_TIMEOUT(!otherLoaded.isEmpty() && other.duration() > 0, kTimeoutMs);
        QVERIFY2(other.duration() < 10, qPrintable(QString::number(other.duration())));
        // (Not close to the end: mpv reads up to 3 s ahead, and would know it all.)
        player.seek(18.0);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.position() - 18.0) < 0.15, qPrintable(QString::number(player.position())));
        player.seek(3.0);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.position() - 3.0) < 0.15, qPrintable(QString::number(player.position())));
        QCOMPARE(player.duration(), length);
        // It grows: mpv's length, which is short of it.
        QFile more(stopped);
        QVERIFY(more.open(QIODevice::WriteOnly | QIODevice::Append));
        QCOMPARE(more.write(live.mid(most)), live.size() - most);
        more.close();
        QTRY_VERIFY2_WITH_TIMEOUT(player.duration() < length - 0.05,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
    }

    // A recording that marks its sizes as unknown with one byte each, not
    // eight, and has a few bytes of nothing before its tracks (as the
    // Matroska project's own test file of a live stream): a newer mpv takes
    // the mark for a size of 127 bytes, and didn't open it. FFmpeg's reader
    // reads it: from 0:00, though its stream had run for 12 s, with its
    // whole length, and skips land.
    void liveRecordingWithShortMarksPlays()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray mark = QByteArray::fromHex("FF");
        QByteArray live = writtenLive(12000, mark);
        const qsizetype segment = live.indexOf(QByteArray::fromHex("18538067FF"));
        QVERIFY(segment > 0);
        live.insert(segment + 5, QByteArray(38, '\x0A'));
        const QString path = dir.filePath(QStringLiteral("live.mkv"));
        QVERIFY(writeAsOf(path, live, 60));
        QVERIFY(localstreams::routeFor(path).matroskaByLavf);
        const QString usual = dir.filePath(QStringLiteral("usual.mkv"));
        QVERIFY(writeAsOf(usual, writtenLive(12000), 60));
        QVERIFY(!localstreams::routeFor(usual).matroskaByLavf);
        MpvPlayer player(MpvPlayer::Mode::Headless);
        player.pause();
        player.load(path);
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - 30.0) < 0.1,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        QVERIFY2(player.position() < 0.05, qPrintable(QString::number(player.position())));
        QCOMPARE(player.getMpvProperty(QStringLiteral("current-demuxer")).toString(), QStringLiteral("lavf"));
        player.seek(20.0);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.position() - 20.0) < 0.15, qPrintable(QString::number(player.position())));
    }

    // The same file with an index: FFmpeg then believes the header's 2^30
    // frames, years. The size that tells it can't be true comes from a
    // look at the disk, which on a network drive is slow; until it comes,
    // no such length shows (where a click on the bar would seek years in).
    void yearsLongAviShowsNoYearsWhileItsSizeIsLookedAt()
    {
        QFile in(media("noindex.avi"));
        QVERIFY(in.open(QIODevice::ReadOnly));
        QByteArray avi = in.readAll();
        const auto put32 = [&](qsizetype at, quint32 v) {
            for (int i = 0; i < 4; ++i)
                avi[at + i] = char((v >> (8 * i)) & 0xff);
        };
        const auto get32 = [&](qsizetype at) {
            quint32 v = 0;
            for (int i = 3; i >= 0; --i)
                v = (v << 8) | quint8(avi[at + i]);
            return v;
        };
        // Index its chunks (written to a pipe, it has none).
        const qsizetype movi = avi.indexOf("movi");
        QVERIFY(movi > 0);
        QByteArray index;
        qsizetype p = movi + 4;
        while (p + 8 <= avi.size() && p + 8 + qsizetype(get32(p + 4)) <= avi.size()) {
            const quint32 size = get32(p + 4);
            QByteArray entry(16, '\0');
            entry.replace(0, 4, avi.mid(p, 4));
            for (int i = 0; i < 4; ++i) {
                entry[4 + i] = char((0x10u >> (8 * i)) & 0xff);   // a keyframe
                entry[8 + i] = char((quint32(p - movi) >> (8 * i)) & 0xff);
                entry[12 + i] = char((size >> (8 * i)) & 0xff);
            }
            index += entry;
            p += 8 + size + (size & 1);
        }
        QVERIFY(index.size() > 100 * 16);
        avi.truncate(p);
        put32(movi - 4, quint32(p - movi));
        QByteArray idx1("idx1");
        idx1.append(4, '\0');
        avi += idx1 + index;
        put32(p + 4, quint32(index.size()));
        put32(4, quint32(avi.size() - 8));
        const qsizetype avih = avi.indexOf("avih");
        put32(avih + 8 + 12, get32(avih + 8 + 12) | 0x10);   // AVIF_HASINDEX
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("years.avi"));
        QFile out(path);
        QVERIFY(out.open(QIODevice::WriteOnly) && out.write(avi) == avi.size());
        out.close();

        constexpr int kLookMs = 1500;
        MpvPlayer::setFileLookDelayForTests(kLookMs);
        const auto undo = qScopeGuard([] { MpvPlayer::setFileLookDelayForTests(0); });
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QList<double> lengths;
        connect(&player, &MpvPlayer::durationChanged, this, [&](double s) { lengths << s; });
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - 12.0) < 0.15,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        QTest::qWait(kLookMs + 300);   // the look has answered
        QVERIFY2(std::abs(player.duration() - 12.0) < 0.15, qPrintable(QString::number(player.duration())));
        for (double s : std::as_const(lengths))
            QVERIFY2(s < 24 * 3600, qPrintable(QString::number(s, 'f', 1)));
    }

    // An AVI's count asks to go on at every chunk. Told to stop partway, it
    // gives no length at all: what it had counted so far would be too short.
    void aviScanStoppedGivesNoLength()
    {
        const QString path = media("noindex.avi");
        int asked = 0;
        const std::optional<double> whole = medialength::scanAvi(path, [&] { return ++asked > 0; });
        QVERIFY2(whole && std::abs(*whole - 12.0) < 0.15, qPrintable(QString::number(whole.value_or(-1))));
        const int all = asked;
        QVERIFY2(all > 100, qPrintable(QString::number(all)));   // a chunk a frame
        // Stopped halfway through the frames: no further asks, no length.
        asked = 0;
        QVERIFY(!medialength::scanAvi(path, [&] { return ++asked <= all / 2; }));
        QCOMPARE(asked, all / 2 + 1);
        // Stopped at the very last ask: still no length.
        asked = 0;
        QVERIFY(!medialength::scanAvi(path, [&] { return ++asked < all; }));
        QCOMPARE(asked, all);
    }

    // RealAudio 14.4's count asks to go on at every packet. Told to stop
    // partway, it gives no length at all, and leaves the position as it was.
    void ra144CountStoppedGivesNoLength()
    {
        QFile file(media("tone_ra144.ra"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QVERIFY(file.seek(5));
        int asked = 0;
        const std::optional<double> whole = ra144fix::soundSeconds(file, [&] { return ++asked > 0; });
        QCOMPARE(whole.value_or(0), 6.02);
        QCOMPARE(file.pos(), qint64(5));
        const int all = asked;
        QVERIFY2(all > 10, qPrintable(QString::number(all)));
        // Stopped halfway through the packets: no further asks, no length.
        asked = 0;
        QVERIFY(!ra144fix::soundSeconds(file, [&] { return ++asked <= all / 2; }));
        QCOMPARE(asked, all / 2 + 1);
        QCOMPARE(file.pos(), qint64(5));
        // Stopped at the very last ask: still no length.
        asked = 0;
        QVERIFY(!ra144fix::soundSeconds(file, [&] { return ++asked < all; }));
        QCOMPARE(asked, all);
        QCOMPARE(file.pos(), qint64(5));
    }

    void implausibleLengths()
    {
        // An AVI written to a pipe: 2^30 frames at 25 fps, 370 MB.
        QVERIFY(medialength::implausibleVideoLength(1073741824 / 25.0, 372840020));
        // A real 30-hour recording, and a tiny test clip.
        QVERIFY(!medialength::implausibleVideoLength(30 * 3600, 20LL * 1000 * 1000 * 1000));
        QVERIFY(!medialength::implausibleVideoLength(30, 30000));
    }

    // Game and phone sound stored as changes from one sample to the next
    // (MediaLength.cpp, soundFromStart()): a seek in it decodes again from
    // the file's start, so that the sound after it is right. What it sounds
    // like is checked by the format check (tests/formats/skip_sound.py),
    // with a sample of each offered type.
    void deltaCodedSoundSeeksFromItsStart()
    {
        using medialength::seekingFor;
        for (const char *format : {"alp", "mca", "mmf", "dcstr", "wsaud", "derf"}) {
            QVERIFY2(seekingFor(QString::fromLatin1(format), 0).fromStart, format);
            QVERIFY2(seekingFor(QString::fromLatin1(format), 3600).fromStart, format);
            QVERIFY2(seekingFor(QString::fromLatin1(format), 3600).canSeek, format);
        }
        // Olympus dictation in LP mode (G.723.1); not in SP mode, whose
        // sound comes back right after a seek, nor before mpv says which.
        QVERIFY(seekingFor(QStringLiteral("dss"), 3600, QStringLiteral("g723_1")).fromStart);
        QVERIFY(!seekingFor(QStringLiteral("dss"), 3600, QStringLiteral("dss_sp")).fromStart);
        QVERIFY(!seekingFor(QStringLiteral("dss"), 3600).fromStart);
        // Others decode on from wherever the seek lands; and a file that
        // can't seek has no seek to make from the start.
        for (const char *format : {"mov,mp4,m4a,3gp,3g2,mj2", "wav", "adx", "brstm", "bcstm", "g729", "shn", "h264", ""})
            QVERIFY2(!seekingFor(QString::fromLatin1(format), 30).fromStart, format);

        // Westwood's .aud: read straight through and held whole, so that
        // mpv's seek to its start, as the sound is turned on, can't lose its
        // first chunks (LocalStreams.h, isWestwoodAud()). Its header as
        // FFmpeg's reader tells it: the rate, the sizes, flags, kind 99 (IMA
        // ADPCM), then the first chunk's sizes and its mark.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto write = [&](const QString &name, const QByteArray &bytes) {
            const QString path = dir.filePath(name);
            QFile f(path);
            if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size())
                return QString();
            return path;
        };
        QByteArray aud = QByteArray::fromHex("2256" "00080000" "00200000" "00" "63");   // 22050 Hz, mono, IMA ADPCM
        aud += QByteArray::fromHex("0004" "0008" "afde0000") + QByteArray(1024, '\x11');
        const QString music = write(QStringLiteral("score.AUD"), aud);
        QVERIFY(!music.isEmpty());
        QVERIFY(localstreams::isWestwoodAudFileName(music));
        QVERIFY(localstreams::isWestwoodAud(music));
        const localstreams::Route route = localstreams::routeFor(music);
        QCOMPARE(route.url, realaudio1::linearStreamUrl(music));
        QVERIFY(route.readWhole);
        QVERIFY(route.holdAll);
        // Westwood's SND1 (kind 1) is read the same way; a rate past 48 kHz,
        // another kind or no chunk mark is not Westwood's, and plays as it is.
        QByteArray snd1 = aud;
        snd1[11] = 1;
        QVERIFY(localstreams::isWestwoodAud(write(QStringLiteral("voice.aud"), snd1)));
        QByteArray fast = aud;
        fast[0] = char(0x80);
        fast[1] = char(0xbb);   // 48000 Hz still is
        QVERIFY(localstreams::isWestwoodAud(write(QStringLiteral("fast.aud"), fast)));
        fast[1] = char(0xbc);   // 48256 Hz is not
        QByteArray kind = aud;
        kind[11] = 2;
        QByteArray mark = aud;
        mark[16] = 0;
        for (const auto &[name, bytes] : {std::pair{"faster.aud", fast}, {"kind.aud", kind}, {"mark.aud", mark},
                                          {"short.aud", aud.left(19)}}) {
            const QString path = write(QString::fromLatin1(name), bytes);
            QVERIFY2(!localstreams::isWestwoodAud(path), name);
            QVERIFY2(localstreams::routeFor(path).url.isEmpty(), name);
        }
        // Under another name it is not looked at.
        const QString renamed = write(QStringLiteral("score.raw"), aud);
        QVERIFY(!localstreams::isWestwoodAudFileName(renamed));
        QVERIFY(localstreams::routeFor(renamed).url.isEmpty());
    }

    // Formats FFmpeg can't seek in: any seek ends playback there and then
    // (MediaLength.h). The player then makes no seek, from anywhere (keys,
    // the bar, Undo's way back), and the file plays on.
    void fileThatCantSeekPlaysOnThroughASeek()
    {
        using medialength::seekingFor;
        for (const char *format : {"h264", "hevc", "dirac", "jpeg_pipe", "swf", "roq", "vivo", "vvc", "shn"}) {
            QVERIFY2(!seekingFor(QString::fromLatin1(format), 0).canSeek, format);
            QVERIFY2(!seekingFor(QString::fromLatin1(format), 12.5).canSeek, format);   // an estimate
            QVERIFY2(seekingFor(QString::fromLatin1(format), 0).clockRuns, format);
        }
        // RealAudio 1.0 has no length, and its clock stands still; a
        // RealMedia file with a length (.rm, .rmvb) has an index.
        QVERIFY(!seekingFor(QStringLiteral("rm"), 0).canSeek);
        QVERIFY(!seekingFor(QStringLiteral("rm"), 0).clockRuns);
        QVERIFY(seekingFor(QStringLiteral("rm"), 30).canSeek);
        QVERIFY(seekingFor(QStringLiteral("rm"), 30).clockRuns);
        // RealAudio 14.4 alone doesn't seek even with a length: written to
        // a pipe, its header states an hour. With RealVideo, or AC-3 sound
        // alone, a file with that hour seeks.
        QVERIFY(!seekingFor(QStringLiteral("rm"), 3600, QStringLiteral("ra_144")).canSeek);
        QVERIFY(!seekingFor(QStringLiteral("rm"), 3600, QStringLiteral("ra_144")).clockRuns);
        // Unless the app reads it with its sound's times put right
        // (Ra144TimeFix.h): then it seeks, with any length stated.
        for (const double seconds : {0.0, 6.0, 3600.0}) {
            QVERIFY(seekingFor(QStringLiteral("rm"), seconds, QStringLiteral("ra_144"), true).canSeek);
            QVERIFY(seekingFor(QStringLiteral("rm"), seconds, QStringLiteral("ra_144"), true).clockRuns);
        }
        QVERIFY(!seekingFor(QStringLiteral("h264"), 0, {}, true).canSeek);
        QVERIFY(seekingFor(QStringLiteral("rm"), 3600, {}).canSeek);
        QVERIFY(seekingFor(QStringLiteral("rm"), 3600, QStringLiteral("ac3")).canSeek);
        QVERIFY(seekingFor(QStringLiteral("mov,mp4,m4a,3gp,3g2,mj2"), 30, QStringLiteral("ra_144")).canSeek);
        // Raw streams FFmpeg does seek in, also without a length.
        for (const char *format : {"mpegvideo", "h263", "h261", "obu", "mlp", "truehd", "mov,mp4,m4a,3gp,3g2,mj2", "mjpeg", ""})
            QVERIFY2(seekingFor(QString::fromLatin1(format), 0).canSeek, format);

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QSignalSpy changed(&player, &MpvPlayer::seekingChanged);
        player.load(media("raw_160x90.h264"));   // 10 s
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(!player.canSeek(), kTimeoutMs);
        QVERIFY(player.clockRuns());
        QTRY_VERIFY_WITH_TIMEOUT(player.position() > 0.5, kTimeoutMs);
        const double before = player.position();
        player.seek(5);
        player.seekRelative(-0.4, true);
        player.seekTo(0, false);
        QVERIFY(!player.isSeeking());
        QTest::qWait(500);
        QCOMPARE(ended.count(), 0);
        QVERIFY2(player.position() > before + 0.2 && player.position() < before + 1.5,
                 qPrintable(QStringLiteral("%1 s, then %2 s").arg(before).arg(player.position())));
        // The next file can be seeked in again.
        player.load(media("clip_30s.mp4"));
        QTRY_VERIFY_WITH_TIMEOUT(player.canSeek() && player.currentFile().endsWith(QLatin1String("clip_30s.mp4")),
                                 kTimeoutMs);
        QVERIFY(changed.count() >= 2);
        player.stop();
    }

    // A Vivo film (.viv, .vivo: VivoActive's web films of 1996-1998, H.263
    // and G.723.1 sound). FFmpeg can't seek in it, though mpv called it
    // seekable: one seek ended it at once. And its sound has no times: mpv
    // held the pictures back to it, and an 8 s film took 10 s. Read through
    // the stream that can't seek, with the pictures on their own clock
    // (LocalStreams.h, isVivo()), it plays at its own speed, and on
    // through every way of seeking. With sound, as people play it (ao=null
    // keeps mpv's sound clock).
    void vivoFilmPlaysOnThroughASeekAtItsOwnSpeed()
    {
        const QString path = media("film_vivo_8s.viv");   // 8 s, 15 pictures a second
        QVERIFY(localstreams::isVivoFileName(path));
        QVERIFY(localstreams::isVivo(path));
        const localstreams::Route route = localstreams::routeFor(path);
        QCOMPARE(route.url, realaudio1::streamUrl(path));
        QVERIFY(route.picturesOwnClock);
        QVERIFY(!route.readWhole);
        // Not by its name alone: other bytes so named go as they are.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString other = dir.filePath(QStringLiteral("other.viv"));
        {
            QFile f(other);
            QVERIFY(f.open(QIODevice::WriteOnly));
            QVERIFY(f.write(QByteArray("\0\x15\r\nVersion:Vivo/9.00\r\n", 23)) == 23);   // version 9
        }
        QVERIFY(!localstreams::isVivo(other));
        QVERIFY(localstreams::routeFor(other).url.isEmpty());
        QVERIFY(!localstreams::isVivo(media("clip_30s.mp4")));

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QCOMPARE(loaded.first().first().toString(), path);   // by its own name
        QTRY_VERIFY_WITH_TIMEOUT(player.position() > 0.5, kTimeoutMs);
        QCOMPARE(player.getMpvProperty(QStringLiteral("file-format")).toString(), QStringLiteral("vivo"));
        QVERIFY(player.getMpvProperty(QStringLiteral("current-tracks/audio/codec")).toString()
                == QLatin1String("g723_1"));
        // At its own speed: 2.5 s of it in 2.5 s (held to its sound, 1.8 s).
        QElapsedTimer clock;
        clock.start();
        const double from = player.position();
        QTest::qWait(2500);
        const double played = player.position() - from;
        const double took = clock.elapsed() / 1000.0;
        QVERIFY2(played > 0.85 * took && played < 1.15 * took,
                 qPrintable(QStringLiteral("%1 s of the film in %2 s").arg(played).arg(took)));
        // Every way of seeking leaves it playing on from where it was.
        QTRY_VERIFY_WITH_TIMEOUT(!player.canSeek(), kTimeoutMs);
        QVERIFY(player.clockRuns());
        const double before = player.position();
        player.seek(6);
        player.seekRelative(2, true);
        player.seekRelative(-1, true);
        player.seekTo(0, false);
        QVERIFY(!player.isSeeking());
        QTest::qWait(500);
        QCOMPARE(ended.count(), 0);
        QVERIFY2(player.position() > before + 0.2 && player.position() < before + 1.5,
                 qPrintable(QStringLiteral("%1 s, then %2 s").arg(before).arg(player.position())));
        player.stop();
    }

    // Played as sound alone (on a computer with no OpenGL the window turns
    // the picture off), a Vivo film plays too. A newer mpv than
    // 0.37 seeks to the start as it turns a track off, and in a Vivo film
    // that seek ended it at once, nothing heard (mpv 0.41 with FFmpeg 8.0.1;
    // mpv 0.37 makes no such seek). Read through the stream that can't seek
    // (LocalStreams.h, isVivo()), mpv makes none. Its sound has no times, so
    // the player's clock says nothing: it must still play 2.5 s in.
    void vivoFilmPlaysAsSoundAlone()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        player.setVideoOn(false);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.load(media("film_vivo_8s.viv"));   // 8 s
        QVERIFY(loaded.wait(kTimeoutMs));
        QVERIFY(!ended.wait(2500));
        QVERIFY(!player.isAtEnd());
        QVERIFY(!player.getMpvProperty(QStringLiteral("eof-reached")).toBool());
        QVERIFY(!player.getMpvProperty(QStringLiteral("idle-active")).toBool());
        // Its clock stood at 0:00 to the end: the time played is unknown
        // (the bar shows "–:––"), its length still the film's.
        QVERIFY(!player.clockRuns());
        QVERIFY(!player.canSeek());
        QVERIFY2(std::abs(player.duration() - 8.0) < 0.5, qPrintable(QString::number(player.duration())));
        // With the picture on again, its clock is its pictures' again.
        player.setVideoOn(true);
        QVERIFY(player.clockRuns());
        player.stop();
    }

    // Amiga IFF sound (.8svx, .svx, .iff, .16sv), as the app hands it to
    // mpv: an AIFF of the same samples (AmigaSound.h), the channels
    // interleaved, packed ones unpacked as the 8SVX specification does it
    // (each byte's high nibble first, a sum that wraps), exponential ones as
    // FFmpeg does (the low nibble first, a sum that clips), and the file's
    // text along. Read anywhere, as mpv reads after a seek.
    void amigaSoundReadsAsAiff()
    {
        const auto be32 = [](quint32 v) {
            QByteArray b(4, Qt::Uninitialized);
            qToBigEndian<quint32>(v, b.data());
            return b;
        };
        const auto be16 = [](quint16 v) {
            QByteArray b(2, Qt::Uninitialized);
            qToBigEndian<quint16>(v, b.data());
            return b;
        };
        const auto chunk = [&](const char *id, const QByteArray &data) {
            return QByteArray(id, 4) + be32(quint32(data.size())) + data + QByteArray(data.size() & 1, '\0');
        };
        // VHDR: samples played once, loop samples, a cycle's, the rate,
        // octaves, the packing, the volume (20 bytes).
        const auto vhdr = [&](quint16 rate, int packing) {
            return chunk("VHDR", be32(0) + be32(0) + be32(32) + be16(rate) + QByteArray(1, '\1')
                                     + QByteArray(1, char(packing)) + be32(0x10000));
        };
        const auto form = [&](const char *kind, const QByteArray &chunks) {
            return QByteArray("FORM") + be32(quint32(4 + chunks.size())) + QByteArray(kind, 4) + chunks;
        };
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto write = [&](const QString &name, const QByteArray &bytes) {
            const QString path = dir.filePath(name);
            QFile f(path);
            if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size())
                return QString();
            return path;
        };
        // The AIFF's samples: past FORM, COMM, the text and SSND's header.
        const auto samplesOf = [](const QByteArray &aiff) {
            const qsizetype at = aiff.indexOf("SSND");
            return at < 0 ? QByteArray() : aiff.mid(at + 16, qFromBigEndian<quint32>(aiff.constData() + at + 4) - 8);
        };

        // Plain mono 8SVX at 8000 Hz, named: the samples as they are, an
        // odd number of them padded, and the name along.
        const QByteArray mono = QByteArray::fromHex("10f07f8000");
        const QString plain = write(QStringLiteral("plain.8svx"),
                                    form("8SVX", vhdr(8000, 0) + chunk("NAME", "tone") + chunk("BODY", mono)));
        QVERIFY(amigasound::isAmigaSound(plain));
        const QByteArray aiff = amigasound::aiffOf(plain);
        QCOMPARE(aiff.left(4), QByteArray("FORM"));
        QCOMPARE(qFromBigEndian<quint32>(aiff.constData() + 4), quint32(aiff.size() - 8));
        QCOMPARE(aiff.mid(8, 4), QByteArray("AIFF"));
        // COMM: 1 channel, 5 frames, 8 bits, 8000 as an 80-bit number.
        QCOMPARE(aiff.mid(12, 26).toHex(), QByteArray("434f4d4d000000120001000000050008400bfa00000000000000"));
        QCOMPARE(aiff.mid(38, 12), QByteArray("NAME\0\0\0\4tone", 12));
        QCOMPARE(samplesOf(aiff), mono);
        QCOMPARE(aiff.size() % 2, 0);
        QCOMPARE(localstreams::routeFor(plain).url, amigasound::streamUrl(plain));

        // Stereo (CHAN 6): left then right in the file, interleaved here.
        const QString stereo = write(QStringLiteral("stereo.svx"),
                                     form("8SVX", vhdr(22050, 0) + chunk("CHAN", be32(6))
                                                      + chunk("BODY", QByteArray::fromHex("010203f1f2f3"))));
        QCOMPARE(samplesOf(amigasound::aiffOf(stereo)), QByteArray::fromHex("01f102f203f3"));
        // 16 bits (16SV): big-endian, a frame of two 16-bit samples.
        const QString sixteen = write(QStringLiteral("deep.16sv"),
                                      form("16SV", vhdr(44100, 0) + chunk("CHAN", be32(6))
                                                       + chunk("BODY", QByteArray::fromHex("00017fff8000ffff"))));
        QCOMPARE(samplesOf(amigasound::aiffOf(sixteen)), QByteArray::fromHex("00018000" "7fffffff"));
        QCOMPARE(amigasound::aiffOf(sixteen).mid(20, 8).toHex(), QByteArray("0002000000020010"));

        // Fibonacci deltas: a pad byte, the first value (5), then 9 (+1),
        // A (+2), 7 (-1), 8 (0), the high nibble first: 6 8 7 7 (FFmpeg's
        // low nibble first would give 7 8 8 7). From 127, F (+21) wraps.
        const QString packed = write(QStringLiteral("packed.iff"),
                                     form("8SVX", vhdr(8000, 1) + chunk("BODY", QByteArray::fromHex("00059a78"))));
        QCOMPARE(samplesOf(amigasound::aiffOf(packed)), QByteArray::fromHex("06080707"));
        const QString wraps = write(QStringLiteral("wraps.iff"),
                                    form("8SVX", vhdr(8000, 1) + chunk("BODY", QByteArray::fromHex("007ff8"))));
        QCOMPARE(samplesOf(amigasound::aiffOf(wraps)), QByteArray::fromHex("9494"));   // 127 + 21 = -108
        // Two channels: each half has its own pad byte and first value.
        const QString packedStereo = write(QStringLiteral("packed_stereo.8svx"),
                                           form("8SVX", vhdr(8000, 1) + chunk("CHAN", be32(6))
                                                            + chunk("BODY", QByteArray::fromHex("00059a" "00f09a"))));
        QCOMPARE(samplesOf(amigasound::aiffOf(packedStereo)), QByteArray::fromHex("06f108f3"));
        // Exponential: FFmpeg's way, the low nibble first, the sum clipped:
        // from 127, F (+64) stays 127, then 0 (-128) is -1.
        const QString exponential = write(QStringLiteral("exp.8svx"),
                                          form("8SVX", vhdr(8000, 2) + chunk("BODY", QByteArray::fromHex("007f0f"))));
        QCOMPARE(samplesOf(amigasound::aiffOf(exponential)), QByteArray::fromHex("7fff"));

        // A long packed sound, read anywhere as after a seek, is the same as
        // read from the start, also past the sums kept every 4 KB.
        QByteArray steps(40000, Qt::Uninitialized);
        for (int i = 0; i < steps.size(); ++i)
            steps[i] = char(i % 2 ? 0x97 : 0x79);   // +1 -1, -1 +1: about the first value
        const QString longPacked = write(QStringLiteral("long.8svx"),
                                         form("8SVX", vhdr(8000, 1) + chunk("BODY", QByteArray("\0\0", 2) + steps)));
        const QByteArray whole = amigasound::aiffOf(longPacked);
        QCOMPARE(samplesOf(whole).size(), 80000);
        for (const qint64 from : {qint64(0), qint64(54), qint64(8193 + 54), qint64(40001), qint64(79990 + 54)})
            QCOMPARE(amigasound::aiffOf(longPacked, from, 64), whole.mid(from, 64));

        // Not such a sound: left to FFmpeg as it is.
        const QByteArray shortHeader = QByteArray(12, '\0') + be16(8000);   // a VHDR of 14 bytes
        const QString notSound[] = {
            write(QStringLiteral("maud.iff"), form("MAUD", chunk("MHDR", QByteArray(32, '\0')) + chunk("MDAT", mono))),
            write(QStringLiteral("picture.iff"), form("ILBM", chunk("BMHD", QByteArray(20, '\0')) + chunk("BODY", mono))),
            write(QStringLiteral("nobody.8svx"), form("8SVX", vhdr(8000, 0))),
            write(QStringLiteral("norate.8svx"), form("8SVX", vhdr(0, 0) + chunk("BODY", mono))),
            write(QStringLiteral("packing3.8svx"), form("8SVX", vhdr(8000, 3) + chunk("BODY", mono))),
            // An 8SVX VHDR with no packing stated: FFmpeg plays none of it.
            write(QStringLiteral("short.8svx"), form("8SVX", chunk("VHDR", shortHeader) + chunk("BODY", mono))),
        };
        for (const QString &path : notSound) {
            QVERIFY2(!path.isEmpty() && !amigasound::isAmigaSound(path), qPrintable(path));
            QVERIFY(amigasound::aiffOf(path).isEmpty());
            QVERIFY(localstreams::routeFor(path).url.isEmpty());
        }
        // A 16SV with that short VHDR plays: FFmpeg reads no packing for it.
        QVERIFY(amigasound::isAmigaSound(write(QStringLiteral("short.16sv"),
                                               form("16SV", chunk("VHDR", shortHeader) + chunk("BODY", mono.left(4))))));
        // Only by those names.
        QVERIFY(localstreams::routeFor(write(QStringLiteral("plain.wav"), form("8SVX", vhdr(8000, 0) + chunk("BODY", mono))))
                    .url.isEmpty());
    }

    // An Amiga sound plays with its clock running, and a skip lands where it
    // was asked to. FFmpeg's IFF reader hands its whole BODY over as one
    // piece: the clock stood at 0:00 while it played, and in a packed one a
    // skip past the middle ended it (AmigaSound.h). Read as an AIFF
    // (LocalStreams.h), it plays like any other sound. With sound, as people
    // play it (ao=null keeps mpv's sound clock).
    void amigaSoundClockRunsAndSkipsLand_data()
    {
        QTest::addColumn<int>("packing");
        QTest::addColumn<QString>("name");
        QTest::newRow("plain .8svx") << 0 << QStringLiteral("sound.8svx");
        QTest::newRow("Fibonacci-packed .iff") << 1 << QStringLiteral("sound.iff");
    }

    void amigaSoundClockRunsAndSkipsLand()
    {
        QFETCH(int, packing);
        QFETCH(QString, name);
        // 6 s at 8000 Hz, mono: a ramp, or its steps packed (+1 +1, -1 -1).
        constexpr int kRate = 8000;
        constexpr int kSamples = 6 * kRate;
        QByteArray body;
        if (packing == 0) {
            body.resize(kSamples);
            for (int i = 0; i < kSamples; ++i)
                body[i] = char((i * 4) % 200 - 100);
        } else {
            body = QByteArray("\0\0", 2);
            for (int i = 0; i < kSamples / 2; ++i)
                body += char(i % 32 < 16 ? 0x99 : 0x77);
        }
        QByteArray vhdr(20, '\0');
        qToBigEndian<quint32>(kSamples, vhdr.data());
        qToBigEndian<quint16>(kRate, vhdr.data() + 12);
        vhdr[14] = 1;
        vhdr[15] = char(packing);
        qToBigEndian<quint32>(0x10000, vhdr.data() + 16);
        QByteArray chunks = QByteArray("VHDR\0\0\0\x14", 8) + vhdr + QByteArray("BODY", 4);
        chunks += QByteArray(4, '\0');
        qToBigEndian<quint32>(quint32(body.size()), chunks.data() + chunks.size() - 4);
        chunks += body;
        QByteArray file = QByteArray("FORM", 4) + QByteArray(4, '\0') + QByteArray("8SVX", 4) + chunks;
        qToBigEndian<quint32>(quint32(file.size() - 8), file.data() + 4);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(name);
        {
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            QCOMPARE(f.write(file), file.size());
        }

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QCOMPARE(loaded.first().first().toString(), path);   // by its own name
        QTRY_VERIFY_WITH_TIMEOUT(std::abs(player.duration() - 6.0) < 0.01, kTimeoutMs);
        // The clock runs with the sound (it stood at 0 to 0.5 s).
        QTRY_VERIFY_WITH_TIMEOUT(player.position() > 1.0, 3000);
        QCOMPARE(ended.count(), 0);
        // A skip past the middle lands there, and plays on from it.
        player.seek(4.5);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QTest::qWait(400);
        QCOMPARE(ended.count(), 0);
        QVERIFY2(player.position() > 4.5 && player.position() < 5.5, qPrintable(QString::number(player.position())));
        QVERIFY(!player.getMpvProperty(QStringLiteral("eof-reached")).toBool());
        // And one back.
        player.seek(1.0);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QTest::qWait(400);
        QCOMPARE(ended.count(), 0);
        QVERIFY2(player.position() > 1.0 && player.position() < 2.0, qPrintable(QString::number(player.position())));
        player.stop();
    }

    // The films whose reader in FFmpeg can't find a place in them (MythTV's
    // .nuv, Nintendo's .thp, Nullsoft's .nsv, security cameras' .dav) are
    // read straight through, held whole (LocalStreams.h, isUnindexedFilm()),
    // told by their first bytes as FFmpeg's readers tell them.
    void unindexedFilmsAreReadStraight()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto write = [&](const QString &name, const QByteArray &head) {
            const QString path = dir.filePath(name);
            QFile f(path);
            if (!f.open(QIODevice::WriteOnly) || f.write(head + QByteArray(64, '\x11')) != head.size() + 64)
                return QString();
            return path;
        };
        const QString films[] = {
            write(QStringLiteral("show.nuv"), QByteArray("MythTVVideo", 12)),
            write(QStringLiteral("old.NUV"), QByteArray("NuppelVideo", 12)),
            write(QStringLiteral("scene.thp"), QByteArray("THP\0\0\x01\0\0", 8)),
            write(QStringLiteral("radio.nsv"), QByteArray("NSVf")),
            write(QStringLiteral("stream.nsv"), QByteArray("NSVs")),
        };
        for (const QString &path : films) {
            QVERIFY2(localstreams::isUnindexedFilm(path), qPrintable(path));
            const localstreams::Route route = localstreams::routeFor(path);
            QCOMPARE(route.url, realaudio1::linearStreamUrl(path));
            QVERIFY(route.readWhole);
            QVERIFY(route.holdAll);
            QVERIFY(localstreams::mayBeReadStraight(path));
        }
        // Other bytes under those names, and those bytes under other names,
        // go as they are.
        const QString others[] = {
            write(QStringLiteral("other.nuv"), QByteArray("MythTVVideX", 12)),
            write(QStringLiteral("other.thp"), QByteArray("THQ\0", 4)),
            write(QStringLiteral("other.nsv"), QByteArray("NSVx")),
            write(QStringLiteral("other.dav"), QByteArray("DHAV\x01", 5)),
            write(QStringLiteral("show.mp4"), QByteArray("MythTVVideo", 12)),
        };
        for (const QString &path : others) {
            QVERIFY2(!localstreams::isUnindexedFilm(path), qPrintable(path));
            QVERIFY(!localstreams::routeFor(path).readWhole);
        }
    }

    // A Nullsoft film whose table of contents is empty, as a stream recorder
    // leaves it: a skip landed nowhere near (to 6.4 s of a 6 s film for 3.5,
    // then 11.7 s for 1.0) while it played on from where it was, on mpv 0.37
    // and 0.41 alike. Read straight through, held whole, every skip lands.
    void nullsoftFilmSkipsLand()
    {
        const QString path = media("nullsoft_6s.nsv");   // 6 s, VP8 and MP3
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QCOMPARE(loaded.first().first().toString(), path);
        QTRY_VERIFY_WITH_TIMEOUT(player.position() > 0.3, kTimeoutMs);
        QVERIFY(player.canSeek());
        for (const double to : {3.5, 1.0, 4.0}) {
            player.seek(to);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            QTest::qWait(300);
            QCOMPARE(ended.count(), 0);
            QVERIFY2(player.position() > to - 0.1 && player.position() < to + 1.0,
                     qPrintable(QStringLiteral("to %1 s, at %2 s").arg(to).arg(player.position())));
        }
        player.stop();
    }

    // A Dahua security camera's export, `seconds` long (even), made of
    // camera_2s.dav's packets over and over, each with its own number, the
    // camera's date (2026-12-12 10:00:00 on) and milliseconds moved on, as
    // a camera writes them. Empty if it can't be made.
    static QString makeDahuaExport(const QString &path, int seconds)
    {
        QFile in(media("camera_2s.dav"));
        if (!in.open(QIODevice::ReadOnly))
            return {};
        const QByteArray piece = in.readAll();
        QFile out(path);
        if (!out.open(QIODevice::WriteOnly))
            return {};
        quint32 number = 0;
        for (int rep = 0; rep < seconds / 2; ++rep) {
            for (qsizetype pos = 0; pos + 24 <= piece.size();) {
                const quint32 length = qFromLittleEndian<quint32>(piece.constData() + pos + 12);
                if (length < 24 || pos + length > piece.size())
                    return {};
                QByteArray chunk = piece.mid(pos, length);
                const quint32 ms = quint32(rep) * 2000 + qFromLittleEndian<quint16>(chunk.constData() + 20);
                const quint32 t = 10 * 3600 + ms / 1000;
                const quint32 date = (t % 60) | ((t / 60 % 60) << 6) | ((t / 3600 % 24) << 12) | (12u << 17)
                                     | (12u << 22) | (26u << 26);
                qToLittleEndian<quint32>(number++, chunk.data() + 8);
                qToLittleEndian<quint32>(date, chunk.data() + 16);
                qToLittleEndian<quint16>(quint16(ms), chunk.data() + 20);
                if (out.write(chunk) != chunk.size())
                    return {};
                pos += length;
            }
        }
        return path;
    }

    // A Dahua export: FFmpeg's seek ahead of what it has read took the first
    // packet it found for 65.5 s later (LocalStreams.h, isDahuaExport()), so
    // a 5 s skip landed a minute off for a moment, and the length ran on to
    // 1:17 of a 0:30 film (mpv 0.37 and 0.41). An export of up to
    // kDahuaWholeBytes is read whole ahead into mpv's cache, as the file it
    // is: its length shows at once and stays, and each skip lands, ahead
    // and back.
    void dahuaExportSkipsLand()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // As FFmpeg tells one: "DAHUA", or "DHAV" and a packet type.
        for (const QByteArray &head : {QByteArray("DAHUA"), QByteArray("DHAV\xfd", 5), QByteArray("DHAV\xf0", 5),
                                       QByteArray("DHAV\x01", 5), QByteArray("DHA")}) {
            const QString name = dir.filePath(QStringLiteral("head.dav"));
            QFile f(name);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            QVERIFY(f.write(head + QByteArray(64, '\x11')) == head.size() + 64);
            f.close();
            const bool is = head == "DAHUA" || head.size() == 5;
            QCOMPARE(localstreams::isDahuaExport(name), is && quint8(head.at(4)) != 0x01);
            QVERIFY(!localstreams::isUnindexedFilm(name));
        }
        const QString path = makeDahuaExport(dir.filePath(QStringLiteral("camera.dav")), 30);
        QVERIFY(!path.isEmpty());
        QVERIFY(localstreams::isDahuaExport(path));
        const localstreams::Route route = localstreams::routeFor(path);
        QVERIFY(route.url.isEmpty());   // as it is: FFmpeg finds the length at once
        QVERIFY(route.readWhole);
        QVERIFY(!route.holdAll);
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QSignalSpy lengths(&player, &MpvPlayer::durationChanged);
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.position() > 1.0, kTimeoutMs);
        QVERIFY(player.canSeek());
        // FFmpeg's length runs to the second its last packet is dated by.
        QVERIFY2(std::abs(player.duration() - 30) < 1.5, qPrintable(QString::number(player.duration())));
        // Each skip 5 s ahead of where it plays, as the arrow key's, after a
        // second and a half of play; then back, as the bar's.
        for (int skip = 0; skip < 4; ++skip) {
            const double to = player.position() + 5;
            player.seek(to);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            QTest::qWait(100);
            QCOMPARE(ended.count(), 0);
            QVERIFY2(player.position() > to - 0.1 && player.position() < to + 0.6,
                     qPrintable(QStringLiteral("skip %1 to %2 s, at %3 s").arg(skip + 1).arg(to).arg(player.position())));
            QTest::qWait(1500);
        }
        // Nor did the length run on with the packets taken for a minute
        // later: it showed 1:14, where a click on the bar's middle ended
        // the film.
        double longest = 0;
        for (const QList<QVariant> &change : lengths)
            longest = std::max(longest, change.first().toDouble());
        QVERIFY2(longest < 31.5 && player.duration() < 31.5, qPrintable(QString::number(longest)));
        player.seek(3.0);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QTest::qWait(300);
        QVERIFY2(player.position() > 2.9 && player.position() < 4.0, qPrintable(QString::number(player.position())));
        QCOMPARE(ended.count(), 0);
        player.stop();
    }

    // A Dahua export bigger than kDahuaWholeBytes (here made smaller) is read
    // as it is, never straight through: read straight, a 36-minute export
    // of 3.3 GB showed 5:53, then 15:49, which a click at 90% of the bar
    // couldn't pass, and took 1.2 GB. Its length shows at once, and a click
    // far along the bar lands.
    void dahuaExportBeyondWhatIsReadWholeStaysAsItIs()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = makeDahuaExport(dir.filePath(QStringLiteral("long export.dav")), 240);
        QVERIFY(!path.isEmpty());
        localstreams::setDahuaWholeForTests(QFileInfo(path).size() - 1);
        const auto restore = qScopeGuard([] { localstreams::setDahuaWholeForTests(0); });
        const localstreams::Route route = localstreams::routeFor(path);
        QVERIFY(route.url.isEmpty());
        QVERIFY(!route.readWhole);
        QVERIFY(!route.holdAll);
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy lengths(&player, &MpvPlayer::durationChanged);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.position() > 0.5, kTimeoutMs);
        // The first length it shows is all of it (to the second its last
        // packet is dated by).
        double first = 0;
        for (const QList<QVariant> &change : lengths)
            if (first <= 0)
                first = change.first().toDouble();
        QVERIFY2(std::abs(first - 240) < 1.5, qPrintable(QString::number(first)));
        for (const double to : {216.0, 24.0}) {   // the bar at 90%, then at 10%
            player.seek(to);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            QTest::qWait(300);
            QCOMPARE(ended.count(), 0);
            QVERIFY2(player.position() > to - 0.1 && player.position() < to + 1.0,
                     qPrintable(QStringLiteral("to %1 s, at %2 s").arg(to).arg(player.position())));
        }
        player.stop();
    }

    // Raw Motion JPEG (.mjpeg, .mjpg: JPEG pictures one after another, as
    // webcams and IP cameras save them) plays every picture. FFmpeg takes
    // such a file for one JPEG picture when its pictures are over about
    // 2 KB, and a newer mpv than Ubuntu's 0.37 (Windows' and the Mac's
    // libmpv) then showed the first picture alone and ended; with smaller
    // pictures no mpv opened it at all. Read with FFmpeg's raw Motion JPEG
    // reader, chosen as mpv opens the file (LocalStreams.h,
    // isRawMotionJpeg()), it is a video of 25 pictures a second.
    void rawMotionJpegPlaysEveryPicture_data()
    {
        QTest::addColumn<QString>("picture");
        QTest::addColumn<QString>("name");
        QTest::newRow("2.6 KB pictures, .mjpeg") << QStringLiteral("jpeg_160x90.mjpeg") << QStringLiteral("camera.mjpeg");
        QTest::newRow("0.5 KB pictures, .MJPG") << QStringLiteral("jpeg_64x36.mjpeg") << QStringLiteral("camera.MJPG");
        QTest::newRow("2.6 KB pictures, .mjp (MPlayerX)") << QStringLiteral("jpeg_160x90.mjpeg") << QStringLiteral("camera.mjp");
    }

    void rawMotionJpegPlaysEveryPicture()
    {
        QFETCH(QString, picture);
        QFETCH(QString, name);
        QFile one(media(picture.toUtf8().constData()));
        QVERIFY(one.open(QIODevice::ReadOnly));
        const QByteArray jpeg = one.readAll();
        QVERIFY(jpeg.startsWith("\xff\xd8\xff"));
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(name);
        {
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            for (int i = 0; i < 25; ++i)   // 1 s
                QCOMPARE(f.write(jpeg), jpeg.size());
        }
        QVERIFY(localstreams::isMotionJpegFileName(path));
        QVERIFY(localstreams::isRawMotionJpeg(path));
        const localstreams::Route route = localstreams::routeFor(path);
        QCOMPARE(route.lavfFormat, QStringLiteral("mjpeg"));
        QVERIFY(route.url.isEmpty());
        QVERIFY(!route.readWhole);

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        double furthest = -1;
        connect(&player, &MpvPlayer::positionChanged, this, [&](double s) { furthest = std::max(furthest, s); });
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QCOMPARE(loaded.first().first().toString(), path);   // by its own name
        QTRY_COMPARE_WITH_TIMEOUT(player.getMpvProperty(QStringLiteral("file-format")).toString(),
                                  QStringLiteral("mjpeg"), kTimeoutMs);
        // Its length is its pictures' (raw MJPEG says none), and it seeks
        // (rawMotionJpegShowsItsLengthAndSeeks).
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - 1.0) < 0.001,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        QVERIFY(player.canSeek());
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(ended.count() > 0, 3 * kTimeoutMs);
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        // The last picture shows at 0.96 s.
        QVERIFY2(furthest > 0.85, qPrintable(QStringLiteral("played to %1 s of 1").arg(furthest)));
    }

    // Two formats FFmpeg finds by their first bytes but is too unsure of
    // to name (a score of 25, one short of what mpv takes a guess at), so
    // mpv opened neither, on every engine the app ships: Audio Visual
    // Research sound (.avr, Atari and Mac samplers: "2BIT", then 124 more
    // header bytes) and a Linux VDR recording (.vdr: MPEG packets with no
    // program stream around them; here a radio channel's, MP3 sound
    // alone). The app names FFmpeg's reader for them (LocalStreams.h,
    // weaklyFoundFormat()), and they play to their end. And µ-law with no
    // header (.ulw, Apple's name for it), which FFmpeg can't find at all:
    // read as FFmpeg's "mulaw" at 8 kHz, its whole second long.
    void weaklyFoundFormatsPlay_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("format");
        QTest::newRow("AVR, 16-bit mono") << QStringLiteral("Snare 1.AVR") << QStringLiteral("avr");
        QTest::newRow("VDR radio recording") << QStringLiteral("001.vdr") << QStringLiteral("mpeg");
        QTest::newRow("µ-law with no header") << QStringLiteral("Voicemail.ULW") << QStringLiteral("mulaw");
    }

    void weaklyFoundFormatsPlay()
    {
        QFETCH(QString, name);
        QFETCH(QString, format);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(name);
        QByteArray bytes;
        double length = 0;
        if (format == QLatin1String("avr")) {
            // 1 s of a 440 Hz tone, 22050 a second, 16-bit big-endian
            const int rate = 22050;
            QByteArray head("2BIT", 4);
            head += QByteArray(8, '\0');                                       // name
            head += QByteArray::fromHex("0000" "0010" "ffff" "ffff" "ffff");  // mono, 16 bits, signed, looped, no MIDI note
            const auto be32 = [](quint32 v) {
                const char b[4] = {char(v >> 24), char(v >> 16), char(v >> 8), char(v)};
                return QByteArray(b, 4);
            };
            head += be32(rate) + be32(rate) + be32(0) + be32(rate);           // rate, samples, loop start and end
            head += QByteArray(128 - head.size(), '\0');
            bytes = head;
            for (int i = 0; i < rate; ++i) {
                const qint16 v = qint16(8000 * std::sin(2 * 3.14159265358979 * 440 * i / rate));
                bytes += char(quint16(v) >> 8);
                bytes += char(quint16(v) & 0xff);
            }
            length = 1.0;
        } else if (format == QLatin1String("mulaw")) {
            // 1 s of a 440 Hz tone, 8000 a second, G.711 µ-law
            const auto mulaw = [](int v) {
                const int sign = v < 0 ? 0x80 : 0;
                v = std::min(std::abs(v), 32635) + 0x84;
                int exponent = 7;
                for (int mask = 0x4000; exponent > 0 && !(v & mask); mask >>= 1)
                    --exponent;
                return char(~(sign | exponent << 4 | ((v >> (exponent + 3)) & 0x0f)));
            };
            for (int i = 0; i < 8000; ++i)
                bytes += mulaw(int(8000 * std::sin(2 * 3.14159265358979 * 440 * i / 8000)));
            length = 1.0;
        } else {
            // tone.mp3's frames, past its ID3 tag, in MPEG-2 PES packets of
            // MPEG audio (stream C0), the first with its time (0.1 s)
            QFile mp3(media("tone.mp3"));
            QVERIFY(mp3.open(QIODevice::ReadOnly));
            QByteArray sound = mp3.readAll();
            QVERIFY(sound.startsWith("ID3"));
            const int tag = 10 + ((sound[6] & 0x7f) << 21 | (sound[7] & 0x7f) << 14 | (sound[8] & 0x7f) << 7
                                  | (sound[9] & 0x7f));
            sound = sound.mid(tag);
            QVERIFY(sound.startsWith("\xff"));
            for (qsizetype at = 0; at < sound.size(); at += 2000) {
                const QByteArray part = sound.mid(at, 2000);
                QByteArray header = at == 0 ? QByteArray::fromHex("8080052100014651") // PTS 9000 (0.1 s at 90 kHz)
                                            : QByteArray::fromHex("800000");
                const int size = int(header.size() + part.size());
                bytes += QByteArray::fromHex("000001c0") + char(size >> 8) + char(size & 0xff) + header + part;
            }
            length = 2.0;
        }
        {
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            QCOMPARE(f.write(bytes), bytes.size());
        }
        QCOMPARE(localstreams::weaklyFoundFormat(path), format);
        QCOMPARE(localstreams::routeFor(path).lavfFormat, format);
        QCOMPARE(localstreams::routeFor(path).lavfOptions,
                 format == QLatin1String("mulaw") ? QByteArray("sample_rate=8000") : QByteArray());

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        double furthest = -1;
        connect(&player, &MpvPlayer::positionChanged, this, [&](double s) { furthest = std::max(furthest, s); });
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_COMPARE_WITH_TIMEOUT(player.getMpvProperty(QStringLiteral("file-format")).toString(), format, kTimeoutMs);
        if (format == QLatin1String("mulaw")) {
            // Its rate: at FFmpeg's own 44.1 kHz the second would last 0.18 s.
            const double duration = player.getMpvProperty(QStringLiteral("duration")).toDouble();
            QVERIFY2(std::abs(duration - length) < 0.05, qPrintable(QString::number(duration)));
        }
        QTRY_VERIFY_WITH_TIMEOUT(ended.count() > 0, 3 * kTimeoutMs);
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        // (Headless, the position is told now and then, not to the end.)
        QVERIFY2(furthest > length / 4, qPrintable(QStringLiteral("played to %1 s of %2").arg(furthest).arg(length)));
    }

    // µ-law in a file with a header of its own, named .ulw (Apple's name
    // for µ-law sound): FFmpeg finds the file by its header and reads its
    // rate and channels from it, so the app leaves FFmpeg's guess alone.
    // Read as headerless µ-law at 8 kHz, one channel, a 16 kHz stereo WAV
    // played four times as long, a 22.05 kHz AIFF-C 2.76 times.
    void ulawWithAHeaderNamedUlwKeepsItsRate_data()
    {
        QTest::addColumn<QString>("container");
        QTest::addColumn<int>("rate");
        QTest::addColumn<int>("channels");
        QTest::newRow("WAV, 16 kHz stereo") << QStringLiteral("wav") << 16000 << 2;
        QTest::newRow("AIFF-C, 22.05 kHz mono") << QStringLiteral("aiff") << 22050 << 1;
        QTest::newRow("Core Audio, 16 kHz mono") << QStringLiteral("caf") << 16000 << 1;
    }

    void ulawWithAHeaderNamedUlwKeepsItsRate()
    {
        QFETCH(QString, container);
        QFETCH(int, rate);
        QFETCH(int, channels);
        // 1 s of a 440 Hz tone, G.711 µ-law, the same in each channel
        const auto mulaw = [](int v) {
            const int sign = v < 0 ? 0x80 : 0;
            v = std::min(std::abs(v), 32635) + 0x84;
            int exponent = 7;
            for (int mask = 0x4000; exponent > 0 && !(v & mask); mask >>= 1)
                --exponent;
            return char(~(sign | exponent << 4 | ((v >> (exponent + 3)) & 0x0f)));
        };
        QByteArray sound;
        for (int i = 0; i < rate; ++i) {
            const char c = mulaw(int(8000 * std::sin(2 * 3.14159265358979 * 440 * i / rate)));
            for (int ch = 0; ch < channels; ++ch)
                sound += c;
        }
        const auto le = [](quint64 v, int bytes) {
            QByteArray b;
            for (int i = 0; i < bytes; ++i)
                b += char(v >> (8 * i));
            return b;
        };
        const auto be = [](quint64 v, int bytes) {
            QByteArray b;
            for (int i = bytes - 1; i >= 0; --i)
                b += char(v >> (8 * i));
            return b;
        };
        QByteArray bytes;
        if (container == QLatin1String("wav")) {
            // WAVE_FORMAT_MULAW (7), 8 bits a sample
            const QByteArray fmt = le(7, 2) + le(channels, 2) + le(rate, 4) + le(rate * channels, 4) + le(channels, 2)
                                   + le(8, 2) + le(0, 2);
            const QByteArray body = "WAVE" + QByteArray("fmt ") + le(fmt.size(), 4) + fmt + "data"
                                    + le(sound.size(), 4) + sound;
            bytes = "RIFF" + le(body.size(), 4) + body;
        } else if (container == QLatin1String("aiff")) {
            // AIFF-C, compression "ulaw"; the rate as an 80-bit extended
            int top = 0;
            while ((quint64(rate) >> (top + 1)) != 0)
                ++top;
            const QByteArray extended = be(16383 + top, 2) + be(quint64(rate) << (63 - top), 8);
            QByteArray name("\x06\xb5-law 2:1", 8);   // a Pascal string ("µ-law 2:1" in Mac Roman), of even length
            const QByteArray comm = be(channels, 2) + be(rate, 4) + be(16, 2) + extended + "ulaw" + name;
            const QByteArray ssnd = be(0, 4) + be(0, 4) + sound;
            const QByteArray body = "AIFC" + QByteArray("FVER") + be(4, 4) + be(0xA2805140, 4) + "COMM"
                                    + be(comm.size(), 4) + comm + "SSND" + be(ssnd.size(), 4) + ssnd;
            bytes = "FORM" + be(body.size(), 4) + body;
        } else {
            // Core Audio Format: its "desc" chunk, then "data"
            double r = rate;
            quint64 bits;
            std::memcpy(&bits, &r, sizeof bits);
            const QByteArray desc = be(bits, 8) + "ulaw" + be(0, 4) + be(channels, 4) + be(1, 4) + be(channels, 4)
                                    + be(8, 4);
            bytes = "caff" + be(1, 2) + be(0, 2) + "desc" + be(desc.size(), 8) + desc + "data"
                    + be(4 + sound.size(), 8) + be(0, 4) + sound;
        }
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("Recording.ulw"));
        {
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            QCOMPARE(f.write(bytes), bytes.size());
        }
        QCOMPARE(localstreams::weaklyFoundFormat(path), QString());
        QCOMPARE(localstreams::routeFor(path).lavfFormat, QString());
        QCOMPARE(localstreams::routeFor(path).lavfOptions, QByteArray());

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.getMpvProperty(QStringLiteral("file-format")).toString().contains(container),
                                 kTimeoutMs);
        QTRY_VERIFY_WITH_TIMEOUT(player.getMpvProperty(QStringLiteral("duration")).toDouble() > 0, kTimeoutMs);
        const double duration = player.getMpvProperty(QStringLiteral("duration")).toDouble();
        QVERIFY2(std::abs(duration - 1.0) < 0.05, qPrintable(QString::number(duration)));
        // (The decoder's output is known only once its first sound is.)
        QTRY_COMPARE_WITH_TIMEOUT(player.getMpvProperty(QStringLiteral("audio-params/samplerate")).toInt(), rate,
                                  kTimeoutMs);
        QCOMPARE(player.getMpvProperty(QStringLiteral("audio-params/channel-count")).toInt(), channels);
    }

    // Named so, but not starting as such a file does: FFmpeg's own guess
    // (an AVR named file that is a WAV, a .vdr that is a whole program
    // stream, with its pack headers, which FFmpeg is sure of).
    void weaklyFoundFormatsNeedTheirFirstBytes()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto write = [&](const QString &name, const QByteArray &bytes) {
            const QString path = dir.filePath(name);
            QFile f(path);
            if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size())
                return QString();
            return path;
        };
        QCOMPARE(localstreams::weaklyFoundFormat(write("a.avr", "RIFF\x24\0\0\0WAVE")), QString());
        QCOMPARE(localstreams::weaklyFoundFormat(write("b.vdr", QByteArray::fromHex("000001ba4400040004010189c3f8"))),
                 QString());
        QCOMPARE(localstreams::weaklyFoundFormat(write("c.vdr", QByteArray::fromHex("000001e0"))), QStringLiteral("mpeg"));
        QCOMPARE(localstreams::weaklyFoundFormat(write("d.vdr", QByteArray::fromHex("000001bd"))), QStringLiteral("mpeg"));
        QCOMPARE(localstreams::weaklyFoundFormat(write("e.vdr", QByteArray::fromHex("000001"))), QString());   // too short
        QCOMPARE(localstreams::weaklyFoundFormat(write("f.mp3", "2BIT")), QString());   // another name
        QCOMPARE(localstreams::routeFor(write("g.avr", "RIFF\x24\0\0\0WAVE")).lavfFormat, QString());
        // Sun's audio under the name (.ulw starting ".snd"): FFmpeg is sure
        // of it, and reads its rate from its header.
        const QString au = write("h.ulw", QByteArray(".snd\0\0\0\x18\xff\xff\xff\xff\0\0\0\x01\0\0\x1f\x40\0\0\0\x01", 24));
        QCOMPARE(localstreams::weaklyFoundFormat(au), QString());
        QCOMPARE(localstreams::routeFor(au).lavfFormat, QString());
        QCOMPARE(localstreams::routeFor(au).lavfOptions, QByteArray());
        QCOMPARE(localstreams::weaklyFoundFormat(write("i.ulw", "\xff\xf0\xe8")), QString());   // too short
        QCOMPARE(localstreams::weaklyFoundFormat(write("j.au", "\xff\xf0\xe8\xf0")), QString());   // another name
        // µ-law in a WAV, Wave64, AIFF-C, Core Audio or NIST SPHERE file
        // named .ulw: FFmpeg finds each by its header and reads its rate.
        int n = 0;
        for (const char *own : {"RIFF", "RIFX", "RF64", "BW64", "riff", "FORM", "caff", "NIST"}) {
            const QString path = write(QStringLiteral("own%1.ulw").arg(++n), QByteArray(own, 4) + QByteArray(60, '\xff'));
            QCOMPARE(localstreams::weaklyFoundFormat(path), QString());
            QCOMPARE(localstreams::routeFor(path).lavfOptions, QByteArray());
        }
        QCOMPARE(localstreams::weaklyFoundFormat(write("k.ulw", QByteArray("RIF", 3) + QByteArray(60, '\xff'))),
                 QStringLiteral("mulaw"));   // none of those headers
        // SBC and mSBC: a whole frame, then the next one's header or the
        // file's end (sbcFourSubbands(): 18-byte frames; mSBC's are 57).
        const QByteArray sbc = sbcFourSubbands(4);
        const QByteArray msbc = QByteArray("\xAD\x00\x00", 3) + QByteArray(54, '\0');
        QCOMPARE(localstreams::weaklyFoundFormat(write("h.sbc", sbc.left(21))), QStringLiteral("sbc"));
        QCOMPARE(localstreams::weaklyFoundFormat(write("i.SBC", sbc.left(18))), QStringLiteral("sbc"));   // one frame
        QCOMPARE(localstreams::weaklyFoundFormat(write("j.msbc", msbc + msbc)), QStringLiteral("sbc"));
        QCOMPARE(localstreams::weaklyFoundFormat(write("k.sbc", msbc + sbc)), QStringLiteral("sbc"));
        QCOMPARE(localstreams::routeFor(write("l.sbc", sbc)).lavfFormat, QStringLiteral("sbc"));
        QCOMPARE(localstreams::weaklyFoundFormat(write("m.sbc", sbc.left(17))), QString());   // cut short
        QCOMPARE(localstreams::weaklyFoundFormat(write("n.sbc", sbc.left(18) + "junk")), QString());
        QCOMPARE(localstreams::weaklyFoundFormat(write("o.sbc", sbc.left(19))), QString());
        QCOMPARE(localstreams::weaklyFoundFormat(write("p.sbc", QByteArray("\x9c\x48\x00", 3) + sbc)),
                 QString());   // a bitpool of 0
        QCOMPARE(localstreams::weaklyFoundFormat(write("q.sbc", "<?xml version=\"1.0\"?>\n<Definitions>")), QString());
        // AMR stays FFmpeg's guess: under its own name, whatever its bytes,
        // and named .sbc but starting as AMR does.
        QCOMPARE(localstreams::weaklyFoundFormat(write("r.amr", sbc)), QString());
        QCOMPARE(localstreams::routeFor(write("s.amr", sbc)).lavfFormat, QString());
        QCOMPARE(localstreams::weaklyFoundFormat(write("t.sbc", QByteArray("#!AMR\n") + sbc)), QString());
    }

    // Raw Dirac (.drc: Dirac or SMPTE VC-2 pictures with no container, as
    // the BBC's tools and FFmpeg's VC-2 encoder write them). FFmpeg stamps
    // each picture with its number but counts in 1/1,200,000 s, so mpv
    // dropped every picture and ended the file at once, on Ubuntu's mpv
    // and on the Windows and Mac engines alike. The app reads the rate the
    // stream's sequence header states (LocalStreams.h, rawDiracFrameRate()),
    // and mpv plays the pictures one after another at that rate, their
    // times ignored.
    void rawDiracFrameRateIsReadFromItsHeader_data()
    {
        QTest::addColumn<QByteArray>("head");
        QTest::addColumn<double>("rate");
        // The first parse units FFmpeg's VC-2 encoder wrote, at these rates.
        QTest::newRow("24000/1001") << QByteArray::fromHex("42424344000000001c000000007087001823bf1515001aa889c95ffc")
                                    << 24000.0 / 1001;
        QTest::newRow("25") << QByteArray::fromHex("424243440000000018000000007087001823bf449c95ffc0") << 25.0;
        QTest::newRow("50") << QByteArray::fromHex("424243440000000018000000007087001823bf4167257ff0") << 50.0;
        QTest::newRow("12.5") << QByteArray::fromHex("424243440000000018000000007087001823bf44bc95ffc0") << 12.5;
        QTest::newRow("7, as a fraction of its own")
            << QByteArray::fromHex("424243440000000017000000007087001823bf027257ff") << 7.0;
        // No rate of its own: its base video format's (720p at 60000/1001,
        // format 9 of the specification's table 10.1), written by hand.
        QTest::newRow("720p60, its base format's") << QByteArray::fromHex("4242434400000000110000000070844801")
                                                   << 60000.0 / 1001;
        // A padding unit first (parse code 0x30, 13 bytes): the sequence
        // header is the next one.
        QTest::newRow("after padding")
            << QByteArray::fromHex("42424344300000000d00000000"
                                   "424243440000000018000000007087001823bf4167257ff0")
            << 50.0;
        // No header to read: another format, cut short, a unit that points
        // nowhere, a base video format the specification doesn't have.
        QTest::newRow("not Dirac") << QByteArray::fromHex("000000186674797069736f6d") << 0.0;
        QTest::newRow("cut short") << QByteArray::fromHex("424243440000000018000000007087") << 0.0;
        QTest::newRow("next unit at 0") << QByteArray::fromHex("42424344300000000000000000") << 0.0;
        QTest::newRow("next unit far past the end")
            << QByteArray::fromHex("4242434430fffffff000000000"
                                   "424243440000000018000000007087001823bf4167257ff0")
            << 0.0;
        QTest::newRow("unknown base format")
            << QByteArray::fromHex("4242434400000000180000000070870018ff") << 0.0;
    }

    void rawDiracFrameRateIsReadFromItsHeader()
    {
        QFETCH(QByteArray, head);
        QFETCH(double, rate);
        QCOMPARE(localstreams::rawDiracFrameRate(head), rate);
    }

    void rawDiracPlaysEveryPictureAtItsRate()
    {
        const QString path = media("dirac_64x36_30fps.drc");   // 30 pictures, 30 a second
        QVERIFY(localstreams::isRawDiracFileName(path));
        double rate = 0;
        QVERIFY(localstreams::isRawDirac(path, &rate));
        QCOMPARE(rate, 30.0);
        const localstreams::Route route = localstreams::routeFor(path);
        QVERIFY(route.ignoreTimes);
        QCOMPARE(route.frameRate, 30.0);
        QVERIFY(route.url.isEmpty());
        // Another file named .drc is opened as it is.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString mp4 = dir.filePath(QStringLiteral("not dirac.DRC"));
        QVERIFY(QFile::copy(media("clip_160x90.mp4"), mp4));
        QVERIFY(localstreams::isRawDiracFileName(mp4));
        QVERIFY(!localstreams::isRawDirac(mp4));
        QVERIFY(!localstreams::routeFor(mp4).ignoreTimes);

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        double furthest = -1;
        connect(&player, &MpvPlayer::positionChanged, this, [&](double s) { furthest = std::max(furthest, s); });
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QCOMPARE(loaded.first().first().toString(), path);
        QTRY_COMPARE_WITH_TIMEOUT(player.getMpvProperty(QStringLiteral("file-format")).toString(),
                                  QStringLiteral("dirac"), kTimeoutMs);
        QCOMPARE(player.getMpvProperty(QStringLiteral("correct-pts")).toBool(), false);
        QCOMPARE(player.getMpvProperty(QStringLiteral("container-fps")).toDouble(), 30.0);
        // No length and no seek, like the other raw streams
        // (fileThatCantSeekPlaysOnThroughASeek).
        QTRY_VERIFY_WITH_TIMEOUT(!player.canSeek(), kTimeoutMs);
        QTRY_VERIFY_WITH_TIMEOUT(ended.count() > 0, 3 * kTimeoutMs);
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        // The last picture shows at 29/30 s: at mpv's own guess of 25 a
        // second it would at 1.16 s, and with the file's own times at 0.
        QVERIFY2(furthest > 0.8 && furthest < 1.0, qPrintable(QStringLiteral("played to %1 s of 1").arg(furthest)));

        // The next file plays by its times again.
        loaded.clear();
        player.load(media("clip_160x90.mp4"));
        QVERIFY(loaded.wait(kTimeoutMs));
        QCOMPARE(player.getMpvProperty(QStringLiteral("correct-pts")).toBool(), true);
        QVERIFY(player.getMpvProperty(QStringLiteral("container-fps")).toDouble() != 30.0);
        QTRY_VERIFY_WITH_TIMEOUT(player.canSeek(), kTimeoutMs);
        player.stop();
    }

    // Raw Motion JPEG for the tests below: `pictures` of the pictures in
    // tests/data, one after another, as a camera writes them.
    static QByteArray motionJpeg(const QList<QPair<QByteArray, int>> &pictures)
    {
        QByteArray out;
        for (const auto &[jpeg, times] : pictures)
            out += jpeg.repeated(times);
        return out;
    }
    static QByteArray picture(const char *name)
    {
        QFile f(media(name));
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    }
    // `frames` of raw SBC as BlueZ's sbcenc -s 4 -B 4 -b 20 writes silence
    // at 32 kHz in stereo (sbc-tools 2.0): every frame the same, 18 bytes,
    // 4 blocks of 4 subbands, 2,000 to a second.
    static QByteArray sbcFourSubbands(int frames)
    {
        return QByteArray::fromHex("9c4814c4000000006d5b56d5b56d5b56d5b5").repeated(frames);
    }
    static bool writeFile(const QString &path, const QByteArray &bytes)
    {
        QFile f(path);
        return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
    }

    // Raw MPEG-1 and MPEG-2 video (.m1v, .m2v) says no length: its
    // pictures are counted, as FFmpeg times them (from the frame rate its
    // sequence header states, two fields a picture, three or more where a
    // field or a frame is shown again, one pair of field pictures to a
    // frame). Each stream here holds headers alone, which is all FFmpeg
    // times pictures by: the lengths are what FFmpeg 6.1 and 8.0 give the
    // same streams (ffprobe's packet times).
    static QByteArray mpegSequence(int rateCode)
    {
        return QByteArray("\0\0\1\xb3\x0a\x00\x5a", 7) + char(0x10 | rateCode) + QByteArray("\xff\xff\xe0\x00", 4);
    }
    static QByteArray mpegSequenceExtension(bool progressive, int rateN = 0, int rateD = 0)
    {
        return QByteArray("\0\0\1\xb5\x14", 5) + char(0x82 | (progressive ? 0x08 : 0)) + QByteArray("\x01\x00\x00", 3)
               + char(0x80 | (rateN << 5) | rateD);
    }
    // A picture: its header, its coding extension (MPEG-2: `structure` 3 a
    // frame, 1 or 2 a field) and a slice.
    static QByteArray mpegPicture(bool mpeg2 = true, int structure = 3, bool topFirst = false, bool repeatFirst = false,
                                  bool progressiveFrame = true)
    {
        QByteArray p("\0\0\1\x00\x00\x08\xff\xf8", 8);
        if (mpeg2)
            p += QByteArray("\0\0\1\xb5\x8f\xff", 6) + char(0xf0 | structure)
                 + char((topFirst ? 0x80 : 0) | (repeatFirst ? 0x02 : 0) | 0x01) + char(progressiveFrame ? 0x80 : 0);
        return p + QByteArray("\0\0\1\x01\x12\x34\x56\x78", 8);
    }
    static QByteArray mpegPictures(int n)
    {
        QByteArray out;
        for (int i = 0; i < n; ++i)
            out += mpegPicture();
        return out;
    }

    void mpegVideoPicturesAreCounted_data()
    {
        QTest::addColumn<QByteArray>("stream");
        QTest::addColumn<double>("seconds");
        const QByteArray end("\0\0\1\xb7", 4);
        QTest::newRow("MPEG-2, 25 a second") << mpegSequence(3) + mpegSequenceExtension(false) + mpegPictures(50) + end << 2.0;
        QTest::newRow("no end code") << mpegSequence(3) + mpegSequenceExtension(true) + mpegPictures(25) << 1.0;
        QByteArray pulldown = mpegSequence(4) + mpegSequenceExtension(false);
        for (int i = 0; i < 40; ++i)   // 40 film pictures shown as 50 frames at 29.97
            pulldown += mpegPicture(true, 3, (i / 2) % 2 == 0, i % 2 == 0);
        QTest::newRow("3:2 pulldown") << pulldown + end << 50 * 1001 / 30000.0;
        QByteArray repeats = mpegSequence(1) + mpegSequenceExtension(true);
        for (int i = 0; i < 30; ++i)   // shown once, twice, three times, at 23.976
            repeats += mpegPicture(true, 3, i % 3 == 2, i % 3 != 0);
        QTest::newRow("progressive, frames repeated") << repeats + end << 60 * 1001 / 24000.0;
        QByteArray fields = mpegSequence(3) + mpegSequenceExtension(false);
        for (int i = 0; i < 50; ++i)   // 25 frames, each as two field pictures
            fields += mpegPicture(true, 1 + i % 2, false, false, false);
        QTest::newRow("field pictures") << fields + end << 1.0;
        // FFmpeg's parser keeps a field with the picture after it, whatever
        // that is: a frame's time for both.
        QByteArray fieldThenFrame = mpegSequence(3) + mpegSequenceExtension(false);
        for (int i = 0; i < 10; ++i)
            fieldThenFrame += mpegPicture(true, 1, false, false, false) + mpegPicture();
        QTest::newRow("a field, then a frame") << fieldThenFrame + end << 0.4;
        QByteArray mpeg1 = mpegSequence(2);
        for (int i = 0; i < 24; ++i)
            mpeg1 += mpegPicture(false);
        QTest::newRow("MPEG-1, 24 a second") << mpeg1 + end << 1.0;
        QTest::newRow("120 a second, by the extension")
            << mpegSequence(8) + mpegSequenceExtension(true, 1, 0) + mpegPictures(120) + end << 1.0;
        // Films joined: each part at its own rate, a sequence header before
        // each 5 pictures as a DVD's or a broadcast's. (FFmpeg's own times
        // can be a frame off for a group of pictures right after the rate
        // changes, as it ends looking at the file's start.)
        QByteArray joined;
        for (const auto &[rate, groups] : {std::pair{3, 5}, std::pair{5, 6}, std::pair{3, 5}}) {
            for (int g = 0; g < groups; ++g)
                joined += mpegSequence(rate) + mpegSequenceExtension(true) + mpegPictures(5);
            joined += end;
        }
        QTest::newRow("joined, 25 then 30 then 25") << joined << 3.0;
        // What FFmpeg makes of a file's end: bytes after the end code, with
        // no start code in them, are one more picture's time; a sequence
        // header cut short is no header, and its bytes too are one more
        // picture's time, at the rate before it.
        const QByteArray film = mpegSequence(3) + mpegSequenceExtension(true) + mpegPictures(25);
        QTest::newRow("zeros after the end code") << film + end + QByteArray(8, '\0') << 1.04;
        QTest::newRow("a header cut short at the end") << film + mpegSequence(5).left(8) << 1.04;
    }

    void mpegVideoPicturesAreCounted()
    {
        QFETCH(QByteArray, stream);
        QFETCH(double, seconds);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("film.m2v"));
        QVERIFY(writeFile(path, stream));
        const std::optional<double> counted = medialength::countMpegVideo(path);
        QVERIFY(counted);
        QVERIFY2(std::abs(*counted - seconds) < 1e-9, qPrintable(QString::number(*counted, 'f', 9)));
    }

    // What isn't raw MPEG video, or can't be timed, isn't counted; nor is
    // a count told to stop.
    void mpegVideoNotCounted()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString noRate = dir.filePath(QStringLiteral("norate.m2v"));
        QVERIFY(writeFile(noRate, mpegSequence(0) + mpegSequenceExtension(true) + mpegPictures(25)));
        QVERIFY(!medialength::countMpegVideo(noRate));
        const QString film = dir.filePath(QStringLiteral("film.m2v"));
        QVERIFY(writeFile(film, mpegSequence(3) + mpegSequenceExtension(true) + mpegPictures(25)));
        QVERIFY(medialength::countMpegVideo(film));
        QVERIFY(!medialength::countMpegVideo(film, [] { return false; }));
        for (const char *other : {"clip_160x90.mp4", "not_media.txt", "noindex.avi", "jpeg_160x90.mjpeg"})
            QVERIFY2(!medialength::countMpegVideo(media(other)), other);
        QVERIFY(!medialength::countMpegVideo(dir.filePath(QStringLiteral("none.m2v"))));
        // The other raw streams mpv gives no length but how far it has read.
        for (const char *format : {"m4v", "h261", "h263", "obu", "ty", "truehd", "mlp", "aptx", "aptx_hd", "sbc"})
            QVERIFY2(medialength::rawWithNoLength(QString::fromLatin1(format)), format);
        for (const char *format : {"mpegvideo", "mjpeg", "h264", "hevc", "mpeg", "mpegts", "mov,mp4,m4a,3gp,3g2,mj2", ""})
            QVERIFY2(!medialength::rawWithNoLength(QString::fromLatin1(format)), format);
        // The sound and films with no index or length that read the same,
        // not counted but estimated; not Filmstrip (read by mpv's reader of
        // raw pictures, which knows its length), nor FLIC (counted: estimated
        // first, it showed 1.6 s of 30), nor what has a length of its own.
        for (const char *format : {"loas", "msf", "musx", "mtv", "lvf", "pva"})
            QVERIFY2(medialength::lengthIsHowFarRead(QString::fromLatin1(format)), format);
        // (FLIC, TiVo's .ty, TrueHD and MLP, aptX and SBC are counted:
        // countFlic(), countTiVo(), countTrueHd(), countBluetoothSound();
        // tiVoSkipsLand, trueHdShowsItsLength, bluetoothSoundShowsItsLength.)
        for (const char *format : {"filmstrip", "flic", "m4v", "mpegvideo", "ac3", "mp3", "avi", "mpeg", "ty", "truehd",
                                   "mlp", "aptx", "aptx_hd", "sbc", ""})
            QVERIFY2(!medialength::lengthIsHowFarRead(QString::fromLatin1(format)), format);
    }

    // Raw MPEG-4 Part 2 video (.m4v) states each picture's time: the lengths
    // here are what FFmpeg 6.1 and 8.0 make of these streams (ffprobe's
    // packet times, from the first picture's to the last one's end), which
    // hold headers alone, all FFmpeg times pictures by. A VOL header: its
    // clock's ticks a second, and the ticks each picture lasts where the
    // rate is fixed (0: not fixed).
    static QByteArray m4vVol(int resolution, int fixedIncrement, int objectType = 1)
    {
        int bits = 1;
        while ((1 << bits) < resolution)
            ++bits;
        Bits b;
        b.put(0, 1).put(objectType, 8).put(0, 1).put(1, 4).put(0, 1).put(0, 2).put(1, 1).put(resolution, 16).put(1, 1);
        b.put(fixedIncrement > 0, 1);
        if (fixedIncrement > 0)
            b.put(fixedIncrement, bits);
        // 160x90, progressive, no sprites, 8 bits, H.263 quantising, no
        // complexity estimation, no resync markers, partitions or scalability.
        b.put(1, 1).put(160, 13).put(1, 1).put(90, 13).put(1, 1).put(0, 1).put(1, 1).put(0, 1);
        b.put(0, 1).put(0, 1).put(1, 1).put(1, 1).put(0, 1).put(0, 1).stuff();
        return QByteArray("\0\0\1\x20", 4) + b.bytes;
    }
    // A GOV header's time code.
    static QByteArray m4vGov(int hours, int minutes, int seconds)
    {
        Bits b;
        b.put(hours, 5).put(minutes, 6).put(1, 1).put(seconds, 6).put(1, 1).put(0, 1).stuff();
        return QByteArray("\0\0\1\xb3", 4) + b.bytes;
    }
    // A picture (VOP), I (0), P (1) or B (2), `seconds` after the last time
    // base (modulo_time_base) and `increment` ticks into its second.
    static QByteArray m4vVop(int type, int seconds, int increment, int bits, bool coded = true)
    {
        Bits b;
        b.put(type, 2);
        for (int i = 0; i < seconds; ++i)
            b.put(1, 1);
        b.put(0, 1).put(1, 1).put(increment, bits).put(1, 1).put(coded, 1);
        if (coded) {
            if (type == 1)
                b.put(0, 1);   // rounding
            b.put(0, 3).put(8, 5);   // intra DC threshold, quantiser
            if (type != 0)
                b.put(1, 3);   // forward f_code
            if (type == 2)
                b.put(1, 3);   // backward f_code
        }
        b.stuff();
        return QByteArray("\0\0\1\xb6", 4) + b.bytes + (coded ? QByteArray("\x5a\xa5\x5a\xa5", 4) : QByteArray());
    }
    // Pictures shown at these times, in ticks of a clock of `resolution`,
    // written in this order (a B picture's time base is the one before the
    // last I or P picture's, as MPEG-4 counts it), after a GOV header at
    // `gov` seconds.
    static QByteArray m4vPictures(int resolution, const QList<QPair<int, qint64>> &typeAndTicks,
                                  const QList<bool> &coded = {}, qint64 gov = 0)
    {
        int bits = 1;
        while ((1 << bits) < resolution)
            ++bits;
        QByteArray out;
        qint64 base = gov, lastBase = gov;
        for (int i = 0; i < typeAndTicks.size(); ++i) {
            const auto &[type, ticks] = typeAndTicks[i];
            const qint64 second = ticks / resolution;
            int seconds;
            if (type != 2) {
                seconds = int(second - base);
                lastBase = base;
                base = second;
            } else {
                seconds = int(second - lastBase);
            }
            out += m4vVop(type, seconds, int(ticks % resolution), bits, coded.value(i, true));
        }
        return out;
    }
    static QList<QPair<int, qint64>> m4vEvery(int pictures, qint64 ticks, qint64 from = 0)
    {
        QList<QPair<int, qint64>> out;
        for (int i = 0; i < pictures; ++i)
            out.append({i == 0 ? 0 : 1, from + i * ticks});
        return out;
    }

    void mpeg4VideoIsTimed_data()
    {
        QTest::addColumn<QByteArray>("stream");
        QTest::addColumn<double>("seconds");
        QTest::newRow("25 a second, fixed") << m4vVol(25, 1) + m4vGov(0, 0, 0) + m4vPictures(25, m4vEvery(50, 1)) << 2.0;
        // A clock of 30000 ticks a second and no fixed rate, as FFmpeg's
        // own encoder writes 29.97 a second: FFmpeg gives the pictures no
        // time of their own, so the last one lasts as long as the gap before it.
        QTest::newRow("29.97 a second, not fixed")
            << m4vVol(30000, 0) + m4vGov(0, 0, 0) + m4vPictures(30000, m4vEvery(60, 1001)) << 60 * 1001 / 30000.0;
        // B pictures, written after the picture they come before.
        QList<QPair<int, qint64>> withB{{0, 0}};
        for (int p = 3; p <= 48; p += 3)
            withB << QPair<int, qint64>{1, p} << QPair<int, qint64>{2, p - 2} << QPair<int, qint64>{2, p - 1};
        withB << QPair<int, qint64>{1, 49};
        QTest::newRow("B pictures") << m4vVol(25, 1) + m4vGov(0, 0, 0) + m4vPictures(25, withB) << 2.0;
        // At 29.97 a second, not fixed, cut after a P picture, before the
        // two B pictures that come before it: the last picture shown lasts
        // a frame, not the three since the P picture before it (FFmpeg
        // 6.1's times run to 49 frames; mpv's last picture lasts a frame).
        QList<QPair<int, qint64>> cutB{{0, 0}};
        for (int p = 3; p <= 48; p += 3)
            cutB << QPair<int, qint64>{1, p * 1001} << QPair<int, qint64>{2, (p - 2) * 1001}
                 << QPair<int, qint64>{2, (p - 1) * 1001};
        cutB << QPair<int, qint64>{1, 51 * 1001};
        QTest::newRow("B pictures, cut before the last ones")
            << m4vVol(30000, 0) + m4vGov(0, 0, 0) + m4vPictures(30000, cutB) << 52 * 1001 / 30000.0;
        // Every other picture not coded (a VOP that says "as before", as
        // Xvid and DivX write them): each still takes its time.
        QList<bool> everyOther;
        for (int i = 0; i < 50; ++i)
            everyOther << (i % 2 == 0);
        QTest::newRow("pictures not coded")
            << m4vVol(25, 1) + m4vGov(0, 0, 0) + m4vPictures(25, m4vEvery(50, 1), everyOther) << 2.0;
        // A second with no pictures in it, as from a camera that drops
        // them: the times say so (FFmpeg's packet lengths add up to 2 s).
        QTest::newRow("a gap") << m4vVol(25, 1) + m4vGov(0, 0, 0) + m4vPictures(25, m4vEvery(25, 1) + m4vEvery(25, 1, 50))
                               << 3.0;
        // Cut from the middle of a longer film: its times start at 1:40.
        QTest::newRow("starts at 1:40")
            << m4vVol(25, 1) + m4vGov(0, 1, 40) + m4vPictures(25, m4vEvery(50, 1, 2500), {}, 100) << 2.0;
        // Two films joined: the second one's times start again at 0, as
        // FFmpeg and mpv read it.
        QTest::newRow("joined")
            << m4vVol(25, 1) + m4vGov(0, 0, 0) + m4vPictures(25, m4vEvery(25, 1)) + m4vVol(25, 1) + m4vGov(0, 0, 0)
                   + m4vPictures(25, m4vEvery(75, 1))
            << 3.0;
    }

    void mpeg4VideoIsTimed()
    {
        QFETCH(QByteArray, stream);
        QFETCH(double, seconds);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("film.m4v"));
        QVERIFY(writeFile(path, stream));
        const std::optional<double> counted = medialength::countRawVideo(QStringLiteral("m4v"), path);
        QVERIFY(counted);
        QVERIFY2(std::abs(*counted - seconds) < 1e-6, qPrintable(QString::number(*counted, 'f', 9)));
    }

    // Raw H.263 states its rate in its picture headers: H.263's own,
    // 30000/1001, or an H.263+ custom clock. FFmpeg times each picture at
    // the rate its first headers state, but the first one, and those that
    // end in the same 1024 bytes it reads as the first one, at 25 a second,
    // before it reads any header. The lengths are FFmpeg 6.1's and 8.0's for these streams of
    // headers alone. `size`: the picture's bytes, all told.
    static QByteArray h263Picture(int size, int ufep = -1, int divisor = 0)
    {
        Bits b;
        b.put(0x20, 22).put(0, 8).put(1, 1).put(0, 1).put(0, 3);
        if (ufep < 0) {
            b.put(2, 3).put(0, 5).put(8, 5).put(0, 2);   // H.263: QCIF, I, quantiser 8
        } else {
            b.put(7, 3).put(ufep, 3);   // H.263+
            if (ufep == 1)
                b.put(2, 3).put(divisor > 0, 1).put(0, 10).put(1, 1).put(0, 3);   // QCIF, custom clock?
            b.put(0, 3).put(0, 3).put(1, 4);
            if (ufep == 1 && divisor > 0)
                b.put(0, 1).put(divisor, 7);
            b.put(8, 5);
        }
        while (b.used)
            b.put(0, 1);
        return b.bytes + QByteArray("\x5a", 1).repeated(size - b.bytes.size());
    }

    void h263VideoIsTimed_data()
    {
        QTest::addColumn<QByteArray>("stream");
        QTest::addColumn<double>("seconds");
        // 100-byte pictures: the first 10 end in the first 1024 bytes.
        QTest::newRow("H.263, small pictures") << h263Picture(100).repeated(60) << 10 * 0.04 + 50 * 1001 / 30000.0;
        QTest::newRow("H.263, big pictures") << h263Picture(2000).repeated(30) << 0.04 + 29 * 1001 / 30000.0;
        // A first picture bigger than a read (1500 bytes), then small ones:
        // the first and the five that end in the same read as it (bytes 1024
        // to 2047), at 25 a second (FFmpeg 6.1, 6 packets of 0.04 s).
        QTest::newRow("H.263, a big first picture")
            << h263Picture(1500) + h263Picture(100).repeated(29) << 6 * 0.04 + 24 * 1001 / 30000.0;
        QTest::newRow("H.263+, 15 a second, a big first picture")
            << h263Picture(1500, 1, 120) + h263Picture(100, 0).repeated(29) << 6 * 0.04 + 24 / 15.0;
        // A custom clock of 1800000 / (1000 x 120): 15 a second; the
        // headers after the first keep it.
        const QByteArray fifteen = h263Picture(2000, 1, 120) + h263Picture(2000, 0).repeated(29);
        QTest::newRow("H.263+, 15 a second") << fifteen << 0.04 + 29 / 15.0;
        QTest::newRow("H.263+, its own clock") << h263Picture(2000, 1) + h263Picture(2000, 0).repeated(29)
                                               << 0.04 + 29 * 1001 / 30000.0;
        // Joined: FFmpeg keeps the rate it read first.
        QTest::newRow("joined") << fifteen + h263Picture(2000).repeated(30) << 0.04 + 59 / 15.0;
    }

    void h263VideoIsTimed()
    {
        QFETCH(QByteArray, stream);
        QFETCH(double, seconds);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("film.h263"));
        QVERIFY(writeFile(path, stream));
        const std::optional<double> counted = medialength::countRawVideo(QStringLiteral("h263"), path);
        QVERIFY(counted);
        QVERIFY2(std::abs(*counted - seconds) < 1e-6, qPrintable(QString::number(*counted, 'f', 9)));
    }

    // Raw H.261 states no rate: FFmpeg plays its pictures at 30000/1001 a
    // second. A picture starts at any bit (H.261 isn't aligned to bytes):
    // here each one a few bits further on than the last. FFmpeg 8.0 times
    // these the same (6.1, the first ones at 25 a second: 7 ms more each).
    static QByteArray h261Pictures(int pictures, const QByteArray &before = {})
    {
        Bits b;
        for (const char c : before)
            b.put(uchar(c), 8);
        for (int i = 0; i < pictures; ++i) {
            b.put(1, i % 8);   // a few bits of the last picture's
            b.put(0x00010, 20).put(i % 32, 5).put(0x07, 6).put(0, 1);   // start code, time, CIF, no extra
            for (int j = 0; j < 40; ++j)
                b.put(0x5a, 8);
        }
        return b.bytes;
    }

    void h261VideoIsTimed()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("film.h261"));
        QVERIFY(writeFile(path, h261Pictures(60)));
        QCOMPARE(medialength::countRawVideo(QStringLiteral("h261"), path), std::optional<double>(60 * 1001 / 30000.0));
        // Bytes before the first start are the first picture's.
        QVERIFY(writeFile(path, h261Pictures(30, QByteArray("\x5a\x5a\x5a", 3))));
        QCOMPARE(medialength::countRawVideo(QStringLiteral("h261"), path), std::optional<double>(30 * 1001 / 30000.0));
    }

    // Raw AV1 as OBUs: a frame's time for each temporal unit, hidden frames
    // in it and all, at the rate its sequence header's timing info states,
    // or 25 a second. The lengths are FFmpeg 6.1's and 8.0's for these
    // files: 3 s at 25 a second, with no timing info and with 29.97 stated
    // (90 frames).
    void av1ObusAreTimed()
    {
        const QByteArray plain = picture("av1_64x36_3s.obu");
        const QByteArray stated = picture("av1_64x36_2997_3s.obu");
        QVERIFY(plain.startsWith(QByteArray("\x12\0", 2)) && stated.startsWith(QByteArray("\x12\0", 2)));
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("film.obu"));
        const auto count = [&](const QByteArray &bytes) {
            return writeFile(path, bytes) ? medialength::countRawVideo(QStringLiteral("obu"), path) : std::nullopt;
        };
        QCOMPARE(count(plain), std::optional<double>(3.0));
        QCOMPARE(count(plain.repeated(10)), std::optional<double>(30.0));
        const std::optional<double> s = count(stated);
        QVERIFY(s && std::abs(*s - 90 * 1001 / 30000.0) < 1e-9);
        // A rate once stated stays, as in FFmpeg, where a later sequence
        // header states none.
        const std::optional<double> mixed = count(plain + stated + plain);
        QVERIFY(mixed && std::abs(*mixed - (3.0 + 165 * 1001 / 30000.0)) < 1e-9);
        // Cut off by the end: the temporal unit it is in isn't played.
        QCOMPARE(count(plain.repeated(3).chopped(7)), std::optional<double>(8.96));
        // Not as FFmpeg's OBU reader starts: no temporal delimiter first.
        QVERIFY(!count(plain.mid(2)));
    }

    // An Autodesk FLIC animation as Animator writes one (tests/formats/
    // offered_clips.py, flic_file()): a 128-byte header (its type, 0xAF11
    // for a .fli, 0xAF12 for a .flc; its count of frames; 32x16, 8 bits;
    // the speed), then a frame chunk (0xF1FA) for each picture. The first
    // holds the colours and the whole picture, one colour's run on each
    // line (BYTE_RUN); each later one paints a line in the other colour, at
    // its number's row (DELTA_FLI or DELTA_FLC), as FFmpeg decodes them
    // with no complaint (FFmpeg 8.0).
    // `ring`: one more frame chunk, as Animator adds back to the first
    // picture, that the header's count leaves out.
    static QByteArray flicFile(bool fli, int frames, quint32 speed, bool ring = false)
    {
        constexpr int w = 32, h = 16;
        const auto chunk = [](quint16 type, QByteArray data) {
            if (data.size() % 2)
                data += '\0';   // chunks are a whole number of words
            QByteArray c(6, '\0');
            qToLittleEndian<quint32>(quint32(6 + data.size()), c.data());
            qToLittleEndian<quint16>(type, c.data() + 4);
            return c + data;
        };
        const auto frame = [](const QList<QByteArray> &chunks) {
            QByteArray f(16, '\0');
            QByteArray body;
            for (const QByteArray &c : chunks)
                body += c;
            qToLittleEndian<quint32>(quint32(16 + body.size()), f.data());
            qToLittleEndian<quint16>(0xF1FA, f.data() + 4);
            qToLittleEndian<quint16>(quint16(chunks.size()), f.data() + 6);
            return f + body;
        };
        // Two colours: 0 dark, 1 light (64 levels in a .fli, 256 in a .flc):
        // one packet, from colour 0, of 2.
        const QByteArray colours = QByteArray("\x01\x00\x00\x02", 4) + QByteArray(3, '\x08')
                                   + QByteArray(3, fli ? '\x3c' : '\xf0');
        // BYTE_RUN: each line a packet count (unused), then a run of 32
        // (a count > 0 repeats the byte after it) of colour 0.
        const QByteArray lines = QByteArray("\x00\x20\x00", 3).repeated(h);
        QByteArray out = frame({chunk(fli ? 11 : 4, colours), chunk(15, lines)});
        for (int f = 1; f < frames + (ring ? 1 : 0); ++f) {
            const int row = f % h;
            QByteArray delta;
            if (fli) {
                // DELTA_FLI: the first line, the lines; then the line's
                // packets: 1, of a skip of 0 and a run of 32 (a count < 0
                // repeats the byte after it) of colour 1.
                delta = QByteArray(4, '\0');
                qToLittleEndian<quint16>(quint16(row), delta.data());
                qToLittleEndian<quint16>(1, delta.data() + 2);
                delta += QByteArray("\x01\x00\xe0\x01", 4);
            } else {
                // DELTA_FLC: the lines; for the line, a skip of `row` lines
                // (a word of 0xC000 and up), then its packets: 1, of a skip
                // of 0 and a run of 16 words of colour 1.
                delta = QByteArray("\x01\x00", 2);
                if (row) {
                    QByteArray skip(2, '\0');
                    qToLittleEndian<qint16>(qint16(-row), skip.data());
                    delta += skip;
                }
                delta += QByteArray("\x01\x00\x00\xf0\x01\x01", 6);
            }
            out += frame({chunk(fli ? 12 : 7, delta)});
        }
        QByteArray head(128, '\0');
        qToLittleEndian<quint32>(quint32(128 + out.size()), head.data());
        qToLittleEndian<quint16>(fli ? 0xAF11 : 0xAF12, head.data() + 4);
        qToLittleEndian<quint16>(quint16(frames), head.data() + 6);
        qToLittleEndian<quint16>(w, head.data() + 8);
        qToLittleEndian<quint16>(h, head.data() + 10);
        qToLittleEndian<quint16>(8, head.data() + 12);
        qToLittleEndian<quint16>(3, head.data() + 14);
        qToLittleEndian<quint32>(speed, head.data() + 0x10);
        qToLittleEndian<quint32>(128, head.data() + 80);
        return head + out;
    }

    // A FLIC animation's length is its frames, as FFmpeg reads them, each
    // as long as its header's speed says: 1/70 s a unit in a .fli, ms in a
    // .flc, 5 where it says 0. Animator's ring frame plays too; a frame
    // cut off by the end of the file doesn't, nor do other chunks.
    void flicIsTimed()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("film.flc"));
        const auto count = [&](const QByteArray &bytes, const std::function<bool()> &goOn = {}) {
            return writeFile(path, bytes) ? medialength::countRawVideo(QStringLiteral("flic"), path, goOn)
                                          : std::nullopt;
        };
        const auto about = [](std::optional<double> s, double want) { return s && std::abs(*s - want) < 1e-9; };
        QVERIFY(about(count(flicFile(true, 300, 7)), 30.0));
        QVERIFY(about(count(flicFile(false, 750, 40)), 30.0));
        QVERIFY(about(count(flicFile(true, 70, 0)), 5.0));
        QVERIFY(about(count(flicFile(false, 100, 0)), 0.5));
        QVERIFY(about(count(flicFile(false, 750, 40, true)), 30.04));
        // A chunk before the first frame that isn't one (a prefix chunk,
        // 0xF100), skipped.
        QByteArray prefixed = flicFile(false, 25, 40);
        prefixed.insert(128, QByteArray("\x0a\x00\x00\x00\x00\xf1\x00\x00\x00\x00", 10));
        QVERIFY(about(count(prefixed), 1.0));
        // The last frame cut off by the end of the file.
        QVERIFY(about(count(flicFile(false, 25, 40).chopped(3)), 0.96));
        // An .flx (0xAF44) times in ms too.
        QByteArray flx = flicFile(false, 50, 20);
        qToLittleEndian<quint16>(0xAF44, flx.data() + 4);
        QVERIFY(about(count(flx), 1.0));
        // Not FLIC as FFmpeg reads it, or told to stop.
        QByteArray other = flicFile(false, 25, 40);
        qToLittleEndian<quint16>(0xAF13, other.data() + 4);
        QVERIFY(!count(other));
        QVERIFY(!count(flicFile(false, 25, 40), [] { return false; }));
        QVERIFY(!count(flicFile(false, 25, 40).left(100)));
        QVERIFY(!count({}));
        QVERIFY(medialength::rawWithNoLength(QStringLiteral("flic")));
    }

    // A 30 s FLIC animation shows 30 s, and Right and Left move 5 s and land
    // there. FFmpeg's FLIC reader states no length and keeps no place but
    // its first picture's: mpv's length was how far it had read (about 1 s
    // as it opened, 4.1 s at 3 s in), and a skip was cut to it, so Right at
    // 3 s landed at 5 s. Under Media Player Classic's name for either
    // (.flic) the same.
    void flicShowsItsLength_data()
    {
        QTest::addColumn<bool>("fli");
        QTest::addColumn<QString>("name");
        QTest::newRow(".fli, 10 a second") << true << QStringLiteral("film.fli");
        QTest::newRow(".flc, 25 a second") << false << QStringLiteral("film.flc");
        QTest::newRow(".flic, 25 a second") << false << QStringLiteral("film.flic");
    }

    void flicShowsItsLength()
    {
        QFETCH(bool, fli);
        QFETCH(QString, name);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(name);
        QVERIFY(writeFile(path, fli ? flicFile(true, 300, 7) : flicFile(false, 750, 40)));

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - 30) < 0.001,
                                  qPrintable(QString::number(player.duration(), 'f', 4)), kTimeoutMs);
        QVERIFY(player.canSeek());
        for (const auto &[from, by] : {std::pair{3.0, 5.0}, std::pair{6.0, -5.0}, std::pair{20.0, 5.0},
                                       std::pair{27.0, -5.0}}) {
            player.seekTo(from, true);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            player.seekRelative(by, true);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            QVERIFY2(std::abs(player.shownPosition() - (from + by)) < 0.15,
                     qPrintable(QStringLiteral("from %1 s by %2 s: at %3 s")
                                    .arg(from).arg(by).arg(player.shownPosition())));
        }
        // Played from a second before its end, it ends there, and its
        // length stays.
        player.seekTo(29, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(ended.count() > 0, kTimeoutMs);
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        QVERIFY2(std::abs(player.duration() - 30) < 0.001, qPrintable(QString::number(player.duration(), 'f', 4)));
    }

    // Where each access unit of a raw TrueHD or MLP stream starts: its
    // length, in 16-bit words, is the low 12 bits of its first two bytes.
    static QList<qsizetype> trueHdUnits(const QByteArray &bytes)
    {
        QList<qsizetype> units;
        for (qsizetype pos = 0; pos + 4 <= bytes.size();) {
            units.append(pos);
            const qsizetype length = ((quint8(bytes[pos]) << 8 | quint8(bytes[pos + 1])) & 0xFFF) * 2;
            if (length == 0)
                break;
            pos += length;
        }
        return units;
    }

    // Raw Dolby TrueHD and MLP are timed as FFmpeg times them: each access
    // unit 40 samples at the stream's base rate, those FFmpeg's parser
    // drops left out. The numbers of units are ffprobe's (-count_packets,
    // FFmpeg 6.1) for the same bytes: 30 s of silence at 48 kHz, 1,200
    // units a second, a major sync every 16 units.
    void trueHdIsTimed()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("song.thd"));
        const auto count = [&](const QByteArray &bytes, const char *format = "truehd",
                               const std::function<bool()> &goOn = {}) {
            return writeFile(path, bytes) ? medialength::countRawVideo(QString::fromLatin1(format), path, goOn)
                                          : std::nullopt;
        };
        const auto units = [](std::optional<double> s, double want) {
            return s && std::abs(*s * 1200 - want) < 1e-6;
        };
        const QByteArray song = picture("silence_1s.thd").repeated(30);
        QVERIFY(!song.isEmpty());
        QVERIFY(units(count(song), 36000));
        QVERIFY(units(count(picture("silence_1s.mlp").repeated(30), "mlp"), 36000));
        // 44.1 kHz: 1,103 units in each second as FFmpeg writes it (its
        // last unit filled out with silence), 40 samples each.
        const std::optional<double> k44 = count(picture("silence_1s_44k.thd").repeated(30));
        QVERIFY2(k44 && std::abs(*k44 - 30 * 1103 * 40 / 44100.0) < 1e-9, qPrintable(QString::number(k44.value_or(-1))));
        const QList<qsizetype> at = trueHdUnits(song);
        QCOMPARE(at.size(), 36000);
        // The second major sync's CRC broken: that unit and the 15 after it,
        // up to the next major sync, dropped.
        QByteArray damaged = song;
        damaged[at[16] + 4 + 20] = char(damaged[at[16] + 4 + 20] ^ 0xFF);
        QVERIFY(units(count(damaged), 35984));
        // A unit's parity broken (its substream's header): it and those up
        // to the next major sync dropped.
        damaged = song;
        damaged[at[19] + 4] = char(damaged[at[19] + 4] ^ 0x01);
        QVERIFY(units(count(damaged), 35987));
        // A unit of length 0: the same.
        damaged = song;
        damaged[at[37]] = char(damaged[at[37]] & 0xF0);
        damaged[at[37] + 1] = 0;
        QVERIFY(units(count(damaged), 35989));
        // Bytes before the first major sync are skipped; a last unit the
        // file's end cuts off isn't played.
        QByteArray junk(100, '\0');
        for (int i = 0; i < junk.size(); ++i)
            junk[i] = char(i);
        QVERIFY(units(count(junk + song), 36000));
        QVERIFY(units(count(song.chopped(5)), 35999));
        // Told to stop, or no major sync: nothing.
        QVERIFY(!count(song, "truehd", [] { return false; }));
        QVERIFY(!count(junk));
        QVERIFY(!count(song.left(3)));
        QVERIFY(!count({}));
        QVERIFY(!count(picture("tone.flac")));
        QVERIFY(!medialength::countTrueHd(dir.filePath(QStringLiteral("none.thd"))));
    }

    // A 30 s raw TrueHD or MLP song shows 30 s soon after it opens, and
    // Right and Left move 5 s and land there. FFmpeg states no length for
    // it, and mpv's was how far it had read; estimated from its bitrate, a
    // 30 s song showed 0:03 of 0:03 at 3.9 s in (the app on Ubuntu and
    // under Wine, 17 December 2026), the bar's end only as far as playback.
    // Under the names Blu-ray rippers give it (.truehd, .true-hd) the same.
    void trueHdShowsItsLength_data()
    {
        QTest::addColumn<QString>("piece");
        QTest::addColumn<QString>("name");
        QTest::addColumn<double>("seconds");
        QTest::newRow(".thd, 48 kHz") << QStringLiteral("silence_1s.thd") << QStringLiteral("song.thd") << 30.0;
        QTest::newRow(".truehd, 44.1 kHz") << QStringLiteral("silence_1s_44k.thd") << QStringLiteral("song.truehd")
                                           << 30 * 1103 * 40 / 44100.0;
        QTest::newRow(".true-hd") << QStringLiteral("silence_1s.thd") << QStringLiteral("song.true-hd") << 30.0;
        QTest::newRow(".mlp") << QStringLiteral("silence_1s.mlp") << QStringLiteral("song.mlp") << 30.0;
    }

    void trueHdShowsItsLength()
    {
        QFETCH(QString, piece);
        QFETCH(QString, name);
        QFETCH(double, seconds);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(name);
        QVERIFY(writeFile(path, picture(qPrintable(piece)).repeated(30)));

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.pause();
        QElapsedTimer opened;
        opened.start();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        // Soon: a count of 1 MB takes milliseconds.
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - seconds) < 0.001,
                                  qPrintable(QString::number(player.duration(), 'f', 4)), kTimeoutMs);
        QVERIFY2(opened.elapsed() < 5000, qPrintable(QString::number(opened.elapsed())));
        QVERIFY(player.canSeek());
        for (const auto &[from, by] : {std::pair{3.0, 5.0}, std::pair{6.0, -5.0}, std::pair{20.0, 5.0},
                                       std::pair{27.0, -5.0}}) {
            player.seekTo(from, true);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            player.seekRelative(by, true);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            QVERIFY2(std::abs(player.shownPosition() - (from + by)) < 0.15,
                     qPrintable(QStringLiteral("from %1 s by %2 s: at %3 s")
                                    .arg(from).arg(by).arg(player.shownPosition())));
        }
        // Played from a second before its end, it ends there, and its
        // length stays.
        player.seekTo(seconds - 1, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(ended.count() > 0, kTimeoutMs);
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        QVERIFY2(std::abs(player.duration() - seconds) < 0.001,
                 qPrintable(QString::number(player.duration(), 'f', 4)));
    }

    // Raw aptX and aptX HD are timed as FFmpeg times them, by their size:
    // 4-byte (6-byte) blocks of 4 samples at 48 kHz, whole blocks of a last
    // packet cut short played too. SBC and mSBC by their frames, each as
    // long as its header says, as FFmpeg's parser reads them: up to the
    // first byte where no frame starts, short of a last frame cut off. The
    // lengths are ffprobe's packets (FFmpeg 6.1) for the same bytes.
    void bluetoothSoundIsTimed()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("song"));
        const auto count = [&](const char *format, const QByteArray &bytes, const std::function<bool()> &goOn = {}) {
            return writeFile(path, bytes) ? medialength::countRawVideo(QString::fromLatin1(format), path, goOn)
                                          : std::nullopt;
        };
        const auto is = [](std::optional<double> s, double want) {
            if (!s || std::abs(*s - want) > 1e-9)
                qWarning("counted %.6f s, not %.6f s", s.value_or(-1), want);
            return s && std::abs(*s - want) < 1e-9;
        };
        const QByteArray aptx = picture("silence_1s.aptx").repeated(30);
        const QByteArray aptxHd = picture("silence_1s.aptxhd").repeated(30);
        QCOMPARE(aptx.size(), 30 * 48000);
        QCOMPARE(aptxHd.size(), 30 * 72000);
        QVERIFY(is(count("aptx", aptx), 30));
        QVERIFY(is(count("aptx_hd", aptxHd), 30));
        // Cut 7 bytes short: 2 blocks of aptX (8 bytes) and of aptX HD
        // (12 bytes) lost, 8 samples each.
        QVERIFY(is(count("aptx", aptx.chopped(7)), (30 * 48000 - 8) / 48000.0));
        QVERIFY(is(count("aptx_hd", aptxHd.chopped(7)), (30 * 48000 - 8) / 48000.0));
        QVERIFY(!count("aptx", aptx.left(3)));
        QVERIFY(!count("aptx_hd", aptxHd.left(5)));
        QVERIFY(!count("aptx", {}));
        QVERIFY(!count("aptx", aptx, [] { return false; }));

        // 344 frames of 128 samples in each second at 44.1 kHz, as FFmpeg
        // writes them; 375 at 48 kHz (mono); mSBC's 133 of 120 at 16 kHz.
        const QByteArray sbc = picture("silence_1s_44k.sbc").repeated(30);
        QVERIFY(!sbc.isEmpty());
        const double sbcSeconds = 30 * 344 * 128 / 44100.0;
        QVERIFY(is(count("sbc", sbc), sbcSeconds));
        // 30 s of SBC of 4 subbands (60,000 frames of 0.5 ms): all of 30 s,
        // the length shown as 0:30, not 0:29.
        const std::optional<double> fourSubbands = count("sbc", sbcFourSubbands(60000));
        QVERIFY(fourSubbands);
        QCOMPARE(qint64(*fourSubbands), qint64(30));
        QVERIFY(is(count("sbc", picture("silence_1s_mono.sbc").repeated(30)), 30));
        QVERIFY(is(count("sbc", picture("silence_1s.msbc").repeated(30)), 30 * 133 * 120 / 16000.0));
        // Joint stereo, as phones send it, and dual channel (BlueZ's
        // sbcenc; FFmpeg writes neither): 344 frames of 128 samples at
        // 44.1 kHz too, but 119 bytes each (the joint flags' byte) and 140
        // (each channel's own bits), where plain stereo at that bitpool
        // would take 118 and 76. Counted by the plain rule, each came to
        // its first frame alone, 0.003 s.
        const QByteArray joint = picture("silence_1s_joint.sbc");
        const QByteArray dual = picture("silence_1s_dual.sbc");
        QCOMPARE(joint.size(), 344 * 119);
        QCOMPARE(dual.size(), 344 * 140);
        QVERIFY(is(count("sbc", joint.repeated(30)), sbcSeconds));
        QVERIFY(is(count("sbc", dual.repeated(30)), sbcSeconds));
        QVERIFY(is(count("sbc", joint + dual + picture("silence_1s_44k.sbc")), 3 * 344 * 128 / 44100.0));
        // Each frame at its own rate, SBC and mSBC joined.
        QVERIFY(is(count("sbc", picture("silence_1s_mono.sbc") + picture("silence_1s.msbc")),
                     1 + 133 * 120 / 16000.0));
        // A last frame the file's end cuts off isn't played.
        QVERIFY(is(count("sbc", sbc.chopped(5)), sbcSeconds - 128 / 44100.0));
        // Junk after 100 frames: FFmpeg plays no more. Before the first: nothing.
        const qsizetype frame = picture("silence_1s_44k.sbc").size() / 344;
        const QByteArray junk("\x01\x02\x03\x04\x05", 5);
        QVERIFY(is(count("sbc", sbc.left(100 * frame) + junk + sbc.mid(100 * frame)), 100 * 128 / 44100.0));
        QVERIFY(!count("sbc", junk + sbc));
        // A frame's CRC broken: still timed (its sound is dropped, not its place).
        QByteArray damaged = sbc;
        damaged[100 * frame + 3] = char(damaged[100 * frame + 3] ^ 0xFF);
        QVERIFY(is(count("sbc", damaged), sbcSeconds));
        // mSBC's sync with other bytes after it is no frame.
        QVERIFY(!count("sbc", QByteArray("\xAD\x01\x00", 3) + QByteArray(54, '\0')));
        QVERIFY(!count("sbc", sbc.left(2)));
        QVERIFY(!count("sbc", {}));
        QVERIFY(!count("sbc", sbc, [] { return false; }));
        QVERIFY(!count("sbc", picture("tone.flac")));
        QVERIFY(!medialength::countBluetoothSound(QStringLiteral("sbc"), dir.filePath(QStringLiteral("none.sbc"))));
        QVERIFY(!medialength::countBluetoothSound(QStringLiteral("loas"), path));
    }

    // Raw aptX, aptX HD, SBC and mSBC (Bluetooth captures) show their whole
    // length soon after they open, and Right and Left move 5 s and land
    // there. FFmpeg states no length for them, and mpv's was how far it had
    // read; estimated from its bitrate, 30 s of aptX showed 0:19, and of SBC
    // 0:02, then 0:09 (the app on Ubuntu, 18 December 2026). SBC of 4
    // subbands (BlueZ's sbcenc -s 4 -B 4 -b 20) was read as AMR-NB, 30 s as
    // 20 minutes of noise: mpv's guess at its bytes, as FFmpeg finds SBC by
    // its name alone (LocalStreams.h, weaklyFoundFormat()).
    void bluetoothSoundShowsItsLength_data()
    {
        QTest::addColumn<QByteArray>("second");   // 1 s of it, joined 30 times
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("format");
        QTest::addColumn<double>("seconds");
        QTest::newRow("aptX") << picture("silence_1s.aptx") << QStringLiteral("song.aptx") << QStringLiteral("aptx")
                              << 30.0;
        QTest::newRow("aptX HD") << picture("silence_1s.aptxhd") << QStringLiteral("song.aptxhd")
                                 << QStringLiteral("aptx_hd") << 30.0;
        QTest::newRow("SBC, 44.1 kHz") << picture("silence_1s_44k.sbc") << QStringLiteral("song.sbc")
                                       << QStringLiteral("sbc") << 30 * 344 * 128 / 44100.0;
        QTest::newRow("SBC, 4 subbands") << sbcFourSubbands(2000) << QStringLiteral("headset.sbc")
                                         << QStringLiteral("sbc") << 30.0;
        QTest::newRow("mSBC") << picture("silence_1s.msbc") << QStringLiteral("call.msbc") << QStringLiteral("sbc")
                              << 30 * 133 * 120 / 16000.0;
    }

    void bluetoothSoundShowsItsLength()
    {
        QFETCH(QByteArray, second);
        QFETCH(QString, name);
        QFETCH(QString, format);
        QFETCH(double, seconds);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(name);
        QVERIFY(!second.isEmpty());
        QVERIFY(writeFile(path, second.repeated(30)));

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.pause();
        QElapsedTimer opened;
        opened.start();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QCOMPARE(player.getMpvProperty(QStringLiteral("file-format")).toString(), format);
        // Soon: a count of 1 MB takes milliseconds.
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - seconds) < 0.001,
                                  qPrintable(QString::number(player.duration(), 'f', 4)), kTimeoutMs);
        QVERIFY2(opened.elapsed() < 5000, qPrintable(QString::number(opened.elapsed())));
        QVERIFY(player.canSeek());
        for (const auto &[from, by] : {std::pair{3.0, 5.0}, std::pair{8.0, 5.0}, std::pair{13.0, -5.0},
                                       std::pair{20.0, 5.0}, std::pair{27.0, -5.0}}) {
            player.seekTo(from, true);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            player.seekRelative(by, true);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            QVERIFY2(std::abs(player.shownPosition() - (from + by)) < 0.15,
                     qPrintable(QStringLiteral("from %1 s by %2 s: at %3 s")
                                    .arg(from).arg(by).arg(player.shownPosition())));
        }
        // Played from a second before its end, it ends there, and its
        // length stays.
        player.seekTo(seconds - 1, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(ended.count() > 0, kTimeoutMs);
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        QVERIFY2(std::abs(player.duration() - seconds) < 0.001,
                 qPrintable(QString::number(player.duration(), 'f', 4)));
    }

    // What isn't such a stream, or can't be timed, isn't counted; nor is a
    // count told to stop.
    void rawVideoNotCounted()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("film"));
        const auto count = [&](const char *format, const QByteArray &bytes, const std::function<bool()> &goOn = {}) {
            return writeFile(path, bytes) ? medialength::countRawVideo(QString::fromLatin1(format), path, goOn)
                                          : std::nullopt;
        };
        // MPEG-4 with no VOL header: no clock to time by. In the studio
        // profile: another syntax.
        QVERIFY(!count("m4v", m4vGov(0, 0, 0) + m4vPictures(25, m4vEvery(25, 1))));
        QVERIFY(!count("m4v", m4vVol(25, 1, 15) + m4vPictures(25, m4vEvery(25, 1))));
        // H.263+ at 1800 a second (a clock divisor of 1): FFmpeg gives its
        // pictures no time.
        QVERIFY(!count("h263", h263Picture(2000, 1, 1) + h263Picture(2000, 0).repeated(9)));
        const QByteArray m4v = m4vVol(25, 1) + m4vPictures(25, m4vEvery(25, 1));
        const QByteArray h263 = h263Picture(100).repeated(30);
        const QByteArray h261 = h261Pictures(30);
        const QByteArray obu = picture("av1_64x36_3s.obu");
        for (const auto &[format, bytes] : {std::pair{"m4v", m4v}, std::pair{"h263", h263}, std::pair{"h261", h261},
                                            std::pair{"obu", obu}}) {
            QVERIFY2(count(format, bytes), format);
            QVERIFY2(!count(format, bytes, [] { return false; }), format);
            QVERIFY2(!count(format, QByteArray(4096, '\xff')), format);
            QVERIFY2(!count(format, {}), format);
        }
        QVERIFY(!medialength::countRawVideo(QStringLiteral("h264"), media("raw_160x90.h264")));
        QVERIFY(!medialength::countRawVideo(QStringLiteral("obu"), dir.filePath(QStringLiteral("none.obu"))));
    }

    // Raw MPEG-4 Part 2, H.261, H.263 and AV1 films show their whole length
    // once their pictures are counted. Before, mpv's length was how far it
    // had read, and the player's estimate from the bitrate read 57 to 90%
    // of a 30 s film. They play to that end, and Right goes 5 s on.
    void rawVideoShowsItsLength_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<int>("times");   // joined end to end
        QTest::addColumn<double>("seconds");
        QTest::newRow("MPEG-4 Part 2") << QStringLiteral("mpeg4_160x90_10s.m4v") << 1 << 10.0;
        QTest::newRow("H.261") << QStringLiteral("h261_176x144_3s.h261") << 10 << 900 * 1001 / 30000.0;
        // H.263+ at 15 a second, the first picture at 25.
        QTest::newRow("H.263") << QStringLiteral("h263p_128x96_15fps_3s.h263") << 10 << 0.04 + 449 / 15.0;
        QTest::newRow("AV1") << QStringLiteral("av1_64x36_3s.obu") << 10 << 30.0;
    }

    void rawVideoShowsItsLength()
    {
        QFETCH(QString, file);
        QFETCH(int, times);
        QFETCH(double, seconds);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("film.") + QFileInfo(file).suffix());
        QVERIFY(writeFile(path, picture(file.toUtf8().constData()).repeated(times)));

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - seconds) < 0.001,
                                  qPrintable(QString::number(player.duration(), 'f', 4)), kTimeoutMs);
        QVERIFY(player.canSeek());
        player.seekTo(1, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        player.seekRelative(5, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.shownPosition() - 6) < 0.15, qPrintable(QString::number(player.shownPosition())));
        // Played from a second before its end, it ends there, and its
        // length stays.
        player.seekTo(seconds - 1, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(ended.count() > 0, kTimeoutMs);
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        QVERIFY2(std::abs(player.duration() - seconds) < 0.001, qPrintable(QString::number(player.duration(), 'f', 4)));
    }

    // A raw video film still being written (a recording) as it opened: its
    // pictures counted then are short of it once it has grown. A skip past
    // that count goes as far as asked, into what came since, and playback
    // runs on past it; either way it is counted again, and shows its whole
    // length. Before, the count stood: the skip was cut to the old end, and
    // the bar ended there while the film played on.
    void rawVideoGrowsWithItsFile_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<QString>("format");   // FFmpeg's name
        QTest::addColumn<int>("times");        // joined end to end: half of them there as it opens
        QTest::addColumn<bool>("byPlaying");   // or by a skip
        const struct {
            const char *name;
            QString file, format;
            int times;
        } films[] = {
            {"MPEG-2", QStringLiteral("mpeg2_160x90_1s.m2v"), QStringLiteral("mpegvideo"), 30},
            // One film, cut at a picture half way through.
            {"MPEG-4 Part 2", QStringLiteral("mpeg4_160x90_10s.m4v"), QStringLiteral("m4v"), 1},
            {"H.261", QStringLiteral("h261_176x144_3s.h261"), QStringLiteral("h261"), 10},
            {"H.263", QStringLiteral("h263p_128x96_15fps_3s.h263"), QStringLiteral("h263"), 10},
            {"AV1", QStringLiteral("av1_64x36_3s.obu"), QStringLiteral("obu"), 10},
            // A Bluetooth capture still being written: timed by its size
            // (aptX) and its frames (SBC).
            {"aptX", QStringLiteral("silence_1s.aptx"), QStringLiteral("aptx"), 30},
            {"SBC", QStringLiteral("silence_1s_44k.sbc"), QStringLiteral("sbc"), 30},
        };
        for (const auto &f : films) {
            QTest::newRow(qPrintable(QStringLiteral("%1, a skip").arg(QLatin1String(f.name))))
                << f.file << f.format << f.times << false;
            QTest::newRow(qPrintable(QStringLiteral("%1, played").arg(QLatin1String(f.name))))
                << f.file << f.format << f.times << true;
        }
    }

    void rawVideoGrowsWithItsFile()
    {
        QFETCH(QString, file);
        QFETCH(QString, format);
        QFETCH(int, times);
        QFETCH(bool, byPlaying);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray whole = picture(file.toUtf8().constData()).repeated(times);
        const qsizetype cut = times > 1 ? whole.size() / times * (times / 2)
                                        : whole.indexOf(QByteArray("\0\0\1\xb6", 4), whole.size() / 2);
        QVERIFY(cut > 0 && cut < whole.size());
        const QString path = dir.filePath(QStringLiteral("film.") + QFileInfo(file).suffix());
        QVERIFY(writeFile(path, whole));
        const std::optional<double> wholeSeconds = medialength::countRawVideo(format, path);
        QVERIFY(writeFile(path, whole.left(cut)));
        const std::optional<double> firstSeconds = medialength::countRawVideo(format, path);
        QVERIFY(wholeSeconds && firstSeconds && *wholeSeconds - *firstSeconds > 3);

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - *firstSeconds) < 0.001,
                                  qPrintable(QString::number(player.duration(), 'f', 4)), kTimeoutMs);
        {
            QFile grows(path);
            QVERIFY(grows.open(QIODevice::Append));
            QCOMPARE(grows.write(whole.mid(cut)), whole.size() - cut);
        }
        // Under Wine a file that mpv reads itself, with no format named for
        // it (the aptX capture; SBC while FFmpeg has to find its format),
        // stops here, and says so (skipped). FFmpeg reads it to its end as
        // it looks for its format, as the file opens; once the file has
        // grown, mpv's reader reads on from that end ("File is apparently
        // being appended to"), and Wine's C runtime (9.0) answers every
        // read after one that met the end with nothing, until a seek,
        // however much has come since. So the skip landed at 0 s, and
        // playback stopped at the old end. Microsoft's C runtime does that
        // only after a Ctrl+Z in a file read as text; mpv reads as binary.
        // With only that line of Wine's runtime taken out (WX_ATEOF in
        // read_i), all four Bluetooth rows pass under Wine, as they do on
        // Linux with mpv 0.37 and with mpv 0.41 and FFmpeg 8 (18 December
        // 2026). The films are read through the player's own stream while
        // they are being written (GrowingMatroska.h, rawStreamUrl()), not
        // by Wine's runtime, and an SBC file named "sbc" for FFmpeg isn't
        // read to its end as it opens: those pass under Wine as they are.
        const localstreams::Route route = localstreams::routeFor(path);
        if (underWine() && route.url.isEmpty() && route.lavfFormat.isEmpty())
            VP_SKIP("left out under Wine, whose C runtime reads nothing more of a file once a read has met "
                    "its end, until a seek, however it grows (see above)");
        if (byPlaying) {
            player.seekTo(*firstSeconds - 1, true);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            player.play();
            QTRY_VERIFY2_WITH_TIMEOUT(player.shownPosition() > *firstSeconds + 1,
                                      qPrintable(QString::number(player.shownPosition())), kTimeoutMs);
            QCOMPARE(ended.count(), 0);
            QVERIFY2(player.duration() >= player.shownPosition(),
                     qPrintable(QStringLiteral("%1 s long at %2 s").arg(player.duration()).arg(player.shownPosition())));
            player.pause();
        } else {
            // Right, from a second before the old end.
            player.seekTo(*firstSeconds - 1, true);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            player.seekRelative(5, true);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            QVERIFY2(std::abs(player.shownPosition() - (*firstSeconds + 4)) < 0.15,
                     qPrintable(QStringLiteral("at %1 s, not %2 s").arg(player.shownPosition()).arg(*firstSeconds + 4)));
            QCOMPARE(ended.count(), 0);
        }
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - *wholeSeconds) < 0.001,
                                  qPrintable(QString::number(player.duration(), 'f', 4)), kTimeoutMs);
        QVERIFY(!player.isLengthEstimated());
        QCOMPARE(ended.count(), 0);
        // (Not played to its new end here: the app's stream waits there
        // while the file may still grow, GrowingMatroska.h; a recording that
        // has stopped ends at once: rawVideoSkipToAStoppedRecordingsEndLandsAtOnce.
        // Films that don't grow play to their counted end:
        // rawVideoShowsItsLength.)
    }

    // Paused on a raw video film still being written (a recording), a skip
    // past what has been written so far goes no further than it: to the
    // count and on by as much as the bytes written since it hold
    // (MpvPlayer::rawWrittenSeconds()), not to the place asked for. So does
    // each skip after it, which counts from the last one's place: a second
    // press of Right, or a held one, while the first skip still runs (mpv
    // waits at the written edge for more of the file; held here until all
    // are asked for), whether the count of what is written came in between
    // or still runs. Nor does the length shown go past what is written.
    // Before, the first skip went as far as asked, and each after it 5 s
    // further (one while a skip into the grown file ran was let through,
    // as was any while the file was counted again): three presses on a
    // recording stopped at 12 s went to 0:17 of 0:17 and stayed there, and
    // a held Right went to 1:17 of a 30 s recording with 13 s written (the
    // separate check of 17 December, in the real app). The recording goes
    // on as the skips end: Play, as the window's at the written part's end
    // (MainWindow::togglePlayPause(): lengthGrew()), plays on from there,
    // not from the start (tst_window
    // heldRightPastARecordingsWrittenPartStopsThereAndPlaysOn).
    void rawVideoSkipsStopAtWhatIsWritten_data()
    {
        QTest::addColumn<bool>("countIn");   // the count of what is written is in before the next skip
        QTest::addColumn<int>("skips");      // after the first: one exact (a press), or keyframe ones (held)
        QTest::newRow("counted between, a second press") << true << 1;
        QTest::newRow("counted between, a held key") << true << 8;
        QTest::newRow("still counted, a second press") << false << 1;
        QTest::newRow("still counted, a held key") << false << 8;
    }

    void rawVideoSkipsStopAtWhatIsWritten()
    {
        QFETCH(bool, countIn);
        QFETCH(int, skips);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // H.263+ at 15 a second, 3 s at a time: 15 s of it there as it
        // opens, 21 s when the skips are asked for, 30 s as they end.
        const QByteArray three = picture("h263p_128x96_15fps_3s.h263");
        const QString path = dir.filePath(QStringLiteral("film.h263"));
        QVERIFY(writeFile(path, three.repeated(5)));
        const std::optional<double> firstSeconds = medialength::countRawVideo(QStringLiteral("h263"), path);
        QVERIFY(writeFile(path, three.repeated(7)));
        const std::optional<double> writtenSeconds = medialength::countRawVideo(QStringLiteral("h263"), path);
        QVERIFY(writeFile(path, three.repeated(5)));
        QVERIFY(firstSeconds && writtenSeconds && *writtenSeconds - *firstSeconds > 5);
        const double written = *writtenSeconds;

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setHoldAtEnd(true);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - *firstSeconds) < 0.001,
                                  qPrintable(QString::number(player.duration(), 'f', 4)), kTimeoutMs);
        player.seekTo(*firstSeconds - 2, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        const auto append = [&](int times) {
            QFile grows(path);
            return grows.open(QIODevice::Append) && grows.write(three.repeated(times)) == three.size() * times;
        };
        QVERIFY(append(2));

        // The furthest place shown (a running seek's place included), and
        // the longest length, while 21 s are written.
        double furthest = 0;
        double longest = 0;
        QObject watch;
        connect(&player, &MpvPlayer::positionChanged, &watch,
                [&](double seconds) { furthest = std::max(furthest, seconds); });
        connect(&player, &MpvPlayer::durationChanged, &watch,
                [&](double seconds) { longest = std::max(longest, seconds); });
        // Counted slowly where the next skips come while the count runs
        // (315 pictures at 2 ms: 0.6 s), and each skip held where it goes
        // until all are asked for, under the second that would take a seek
        // held longer for one mpv didn't make (checkSeekIgnored()).
        medialength::setScanPauseForTests(countIn ? 0 : 2000);
        const auto unpause = qScopeGuard([] { medialength::setScanPauseForTests(0); });
        player.holdPlaybackRestartsForTests(true);
        auto unhold = qScopeGuard([&] { player.holdPlaybackRestartsForTests(false); });

        // 24 s asked for (Right from 19 s), 21 s written, 15 s counted.
        player.seekTo(written + 3, true);
        QVERIFY(player.isSeeking());
        QVERIFY2(player.shownPosition() <= written + 0.15,
                 qPrintable(QStringLiteral("the first skip went to %1 s, %2 s written")
                                .arg(player.shownPosition())
                                .arg(written)));
        if (countIn)
            QTRY_VERIFY_WITH_TIMEOUT(!player.countsRawVideoAgainForTests(), kTimeoutMs);
        QCOMPARE(player.countsRawVideoAgainForTests(), !countIn);
        QVERIFY(player.isSeeking());   // held where it goes
        for (int i = 0; i < skips; ++i) {
            if (i > 0)
                QTest::qWait(40);   // a held key's repeats
            player.seekRelative(5, skips == 1);
            QVERIFY2(player.shownPosition() <= written + 0.15,
                     qPrintable(QStringLiteral("skip %1 after it went to %2 s, %3 s written")
                                    .arg(i + 1)
                                    .arg(player.shownPosition())
                                    .arg(written)));
        }
        if (skips > 1)
            player.finishSeek();   // let go: the last one lands exactly
        QCOMPARE(player.countsRawVideoAgainForTests(), !countIn);
        QVERIFY2(player.shownPosition() <= written + 0.15,
                 qPrintable(QStringLiteral("let go at %1 s, %2 s written").arg(player.shownPosition()).arg(written)));
        QVERIFY2(furthest <= written + 0.15,
                 qPrintable(QStringLiteral("shown at %1 s, %2 s written").arg(furthest).arg(written)));
        QVERIFY2(longest <= written + 0.15 && player.duration() <= written + 0.15,
                 qPrintable(QStringLiteral("%1 s long, %2 s written").arg(std::max(longest, player.duration())).arg(written)));

        // The recording goes on: the rest written as the hold ends, so mpv,
        // waiting at the written edge for more of the file, lands there.
        // (With nothing more written, the read there waits up to 3 s more,
        // while the file may still grow, GrowingMatroska.h; mpv's own reader
        // waited 8 to 18 s, "File is apparently being appended to". A skip
        // to the end of a recording that has stopped lands at once:
        // rawVideoSkipToAStoppedRecordingsEndLandsAtOnce; in a film no longer
        // written it ends it at once: tst_window
        // heldRightPastARecordingsWrittenPartStopsThereAndPlaysOn.)
        // mpv may land on the first picture written after the count (its
        // next read, after the file grew, found it): the length is then an
        // estimate that holds that place, and the file is counted again.
        // That count is slowed (450 pictures at 10 ms), so the recording is
        // still being counted at Play, as at the count's end.
        medialength::setScanPauseForTests(10000);
        QVERIFY(append(3));
        unhold.dismiss();
        player.holdPlaybackRestartsForTests(false);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(furthest <= written + 0.15,
                 qPrintable(QStringLiteral("shown at %1 s, %2 s written").arg(furthest).arg(written)));
        QVERIFY2(std::abs(player.shownPosition() - written) < 0.15,
                 qPrintable(QStringLiteral("at %1 s, not %2 s").arg(player.shownPosition()).arg(written)));
        QVERIFY2(player.duration() >= player.shownPosition(),
                 qPrintable(QStringLiteral("%1 s long at %2 s").arg(player.duration()).arg(player.shownPosition())));
        QCOMPARE(ended.count(), 0);

        // Play as the window's, at the written part's end
        // (MainWindow::togglePlayPause()): on from there.
        double lowest = player.shownPosition();
        QObject watchPlay;
        connect(&player, &MpvPlayer::positionChanged, &watchPlay,
                [&](double seconds) { lowest = std::min(lowest, seconds); });
        QVERIFY(player.lengthGrew());
        player.play();
        QTRY_VERIFY2_WITH_TIMEOUT(player.shownPosition() > written + 1,
                                  qPrintable(QString::number(player.shownPosition())), kTimeoutMs);
        QVERIFY2(lowest > written - 1, qPrintable(QStringLiteral("Play went back to %1 s").arg(lowest)));
        QCOMPARE(ended.count(), 0);
        player.pause();
    }

    // A recording that grew while it was open, then stopped (nothing
    // written for a while): Right to its end shows its last picture at
    // once, whether mpv read what came as it came (paused near the old
    // end) or not (paused far from it, with nothing read of it before the
    // skip). Before, mpv's own reader, once it had seen the file grow,
    // waited at its end for more of it, 10 reads of 0.2 s at each end it
    // met ("File is apparently being appended to"): the skip landed 12 s
    // later here (8 to 18 s in the separate check, mpv 0.37), the picture
    // standing still meanwhile. Such a film is now read through the app's
    // stream that waits at the end only while the file still grows
    // (GrowingMatroska.h, rawStreamUrl()). Played to its end, it ends there
    // as soon.
    void rawVideoSkipToAStoppedRecordingsEndLandsAtOnce_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<QString>("format");   // FFmpeg's name
        QTest::addColumn<int>("times");        // joined end to end: half of them there as it opens
        QTest::addColumn<bool>("readOn");      // mpv read what came since as it came
        const struct {
            const char *name;
            QString file, format;
            int times;
        } films[] = {
            {"H.263+", QStringLiteral("h263p_128x96_15fps_3s.h263"), QStringLiteral("h263"), 10},
            // One film, cut at a picture half way through.
            {"MPEG-4 Part 2", QStringLiteral("mpeg4_160x90_10s.m4v"), QStringLiteral("m4v"), 1},
            {"MPEG-2", QStringLiteral("mpeg2_160x90_1s.m2v"), QStringLiteral("mpegvideo"), 30},
        };
        for (const auto &f : films) {
            // Both ways for H.263+; one each for the others, to spare CI's
            // minutes.
            const bool h263 = f.format == QLatin1String("h263");
            if (h263 || f.format == QLatin1String("mpegvideo"))
                QTest::newRow(qPrintable(QStringLiteral("%1, read as it came").arg(QLatin1String(f.name))))
                    << f.file << f.format << f.times << true;
            if (h263 || f.format == QLatin1String("m4v"))
                QTest::newRow(qPrintable(QStringLiteral("%1, paused far from it").arg(QLatin1String(f.name))))
                    << f.file << f.format << f.times << false;
        }
    }

    void rawVideoSkipToAStoppedRecordingsEndLandsAtOnce()
    {
        QFETCH(QString, file);
        QFETCH(QString, format);
        QFETCH(int, times);
        QFETCH(bool, readOn);
        // Stopped once nothing has been written for 0.4 s, not the app's
        // 3 s (growingmkv::kStillComingMs), to spare the wait: what is
        // tested is that the end is met at once after it.
        constexpr int kStillComing = 400;
        growingmkv::setStillComingForTests(kStillComing);
        const auto stillComingBack = qScopeGuard([] { growingmkv::setStillComingForTests(0); });
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray whole = picture(file.toUtf8().constData()).repeated(times);
        const qsizetype cut = times > 1 ? whole.size() / times * (times / 2)
                                        : whole.indexOf(QByteArray("\0\0\1\xb6", 4), whole.size() / 2);
        QVERIFY(cut > 0 && cut < whole.size());
        const QString path = dir.filePath(QStringLiteral("recording.") + QFileInfo(file).suffix());
        QVERIFY(writeFile(path, whole));
        const std::optional<double> wholeSeconds = medialength::countRawVideo(format, path);
        QVERIFY(writeFile(path, whole.left(cut)));
        const std::optional<double> firstSeconds = medialength::countRawVideo(format, path);
        QVERIFY(wholeSeconds && firstSeconds && *wholeSeconds - *firstSeconds > 3);

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setHoldAtEnd(true);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - *firstSeconds) < 0.001,
                                  qPrintable(QString::number(player.duration(), 'f', 4)), kTimeoutMs);
        // Paused a second before the old end, where mpv has read to it, or
        // half a second in, where it has read a second or so.
        player.seekTo(readOn ? *firstSeconds - 1 : 0.5, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        // The rest written.
        {
            QFile grows(path);
            QVERIFY(grows.open(QIODevice::Append));
            QCOMPARE(grows.write(whole.mid(cut)), whole.size() - cut);
        }
        QElapsedTimer sinceWritten;
        sinceWritten.start();
        if (readOn) {
            // Right into it as it comes (mpv sees it grow), counted again,
            // then two seconds before its end.
            player.seekRelative(5, true);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - *wholeSeconds) < 0.001
                                          && !player.isLengthEstimated(),
                                      qPrintable(QString::number(player.duration(), 'f', 4)), kTimeoutMs);
            player.seekTo(*wholeSeconds - 2, true);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        }
        // Stopped: nothing written for longer than a recording's pause
        // between writes (kStillComing, as above).
        QTest::qWait(int(std::max<qint64>(0, kStillComing + 300 - sinceWritten.elapsed())));

        // Right past its end (or the bar taken past it, from far before):
        // to its last picture, shown within a second.
        QElapsedTimer took;
        took.start();
        if (readOn)
            player.seekRelative(5, true);
        else
            player.seekTo(*wholeSeconds + 3, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), 30000);
        const qint64 ms = took.elapsed();
        qInfo("landed after %lld ms", ms);
        QVERIFY2(ms < 1000, qPrintable(QStringLiteral("landed after %1 ms").arg(ms)));
        QVERIFY2(std::abs(player.shownPosition() - *wholeSeconds) < 0.2,
                 qPrintable(QStringLiteral("at %1 s of %2 s").arg(player.shownPosition()).arg(*wholeSeconds)));
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - *wholeSeconds) < 0.001 && !player.isLengthEstimated(),
                                  qPrintable(QString::number(player.duration(), 'f', 4)), kTimeoutMs);

        // Played from half a second before its end: it ends there, as soon.
        player.setHoldAtEnd(false);
        player.seekTo(*wholeSeconds - 0.5, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), 30000);
        ended.clear();
        took.restart();
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(ended.count() > 0, 30000);
        qInfo("ended after %lld ms", took.elapsed());
        QVERIFY2(took.elapsed() < 1500, qPrintable(QStringLiteral("ended after %1 ms").arg(took.elapsed())));
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
    }

    // A recording whose newer part takes fewer bytes a second than the
    // part counted (a still scene after a moving one, as a camera's): the
    // estimate of what is written from the file's size
    // (MpvPlayer::rawWrittenSeconds()) falls short of it, and playback
    // passes the estimate while the file is counted again. Paused there,
    // Right goes no further than where playback has been until that count
    // is in, then on; never back. Without the bound, the skip was cut to
    // the estimate, behind the picture shown. The estimate from the size
    // alone, as for AV1 and FLIC: the pictures of H.263 written since the
    // count are looked at (rawVideoSkipInACostlierPartStopsAtWhatIsWritten),
    // which finds this one's length.
    void rawVideoSkipInACheaperPartNeverGoesBack()
    {
        MpvPlayer::setRawLookBytesForTests(0);
        const auto lookBack = qScopeGuard([] { MpvPlayer::setRawLookBytesForTests(-1); });
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // 15 s of a moving picture, then 15 s of a still one at a quarter
        // of its bytes a second: 30 s, the estimate from the size 18.5 s.
        const QByteArray moving = picture("h263p_128x96_15fps_3s.h263");
        const QByteArray still = picture("h263p_128x96_15fps_3s_still.h263");
        const QString path = dir.filePath(QStringLiteral("film.h263"));
        QVERIFY(writeFile(path, moving.repeated(5) + still.repeated(5)));
        const std::optional<double> wholeSeconds = medialength::countRawVideo(QStringLiteral("h263"), path);
        QVERIFY(writeFile(path, moving.repeated(5)));
        const std::optional<double> firstSeconds = medialength::countRawVideo(QStringLiteral("h263"), path);
        QVERIFY(firstSeconds && wholeSeconds && *wholeSeconds - *firstSeconds > 14);
        const double estimate = *firstSeconds * (moving.size() * 5.0 + still.size() * 5.0) / (moving.size() * 5.0);
        QVERIFY2(estimate < *firstSeconds + 4, qPrintable(QString::number(estimate)));

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - *firstSeconds) < 0.001,
                                  qPrintable(QString::number(player.duration(), 'f', 4)), kTimeoutMs);
        {
            QFile grows(path);
            QVERIFY(grows.open(QIODevice::Append) && grows.write(still.repeated(5)) == still.size() * 5);
        }
        // Counted again slowly (450 pictures at 40 ms: 18 s), so the skip
        // comes before that count is in.
        medialength::setScanPauseForTests(40000);
        const auto unpause = qScopeGuard([] { medialength::setScanPauseForTests(0); });
        // Into the still part, short of the estimate: counted again from here.
        player.seekTo(estimate - 0.5, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY(player.countsRawVideoAgainForTests());
        // Played on past the estimate, and paused.
        player.play();
        QTRY_VERIFY2_WITH_TIMEOUT(player.shownPosition() > estimate + 1,
                                  qPrintable(QString::number(player.shownPosition())), kTimeoutMs);
        player.pause();
        QTRY_VERIFY_WITH_TIMEOUT(player.isPaused(), kTimeoutMs);
        QVERIFY(player.countsRawVideoAgainForTests());
        const double before = player.shownPosition();

        // Right: no further than where playback has been, and not back.
        double lowest = before;
        QObject watch;
        connect(&player, &MpvPlayer::positionChanged, &watch,
                [&](double seconds) { lowest = std::min(lowest, seconds); });
        player.seekRelative(5, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(lowest > before - 0.15, qPrintable(QStringLiteral("Right went back from %1 s to %2 s, the estimate %3 s")
                                                        .arg(before)
                                                        .arg(lowest)
                                                        .arg(estimate)));
        QVERIFY(player.countsRawVideoAgainForTests());

        // The count in: Right goes on, 5 s.
        medialength::setScanPauseForTests(0);
        QTRY_VERIFY2_WITH_TIMEOUT(!player.countsRawVideoAgainForTests()
                                      && std::abs(player.duration() - *wholeSeconds) < 0.001,
                                  qPrintable(QString::number(player.duration(), 'f', 4)), kTimeoutMs);
        const double counted = player.shownPosition();
        player.seekRelative(5, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.shownPosition() - (counted + 5)) < 0.15,
                 qPrintable(QStringLiteral("at %1 s, not %2 s").arg(player.shownPosition()).arg(counted + 5)));
        QCOMPARE(ended.count(), 0);
    }

    // A recording whose newer part takes more bytes a second than the part
    // counted (a moving scene after a still one, as a camera's, or a
    // better quality): its size, at the counted rate, says more than is
    // written, 39 s of 21 s here. A skip past what is written goes no
    // further than the pictures that start in the bytes written since the
    // count (MpvPlayer::rawWrittenSeconds(), medialength::
    // countRawPictureStarts()): all of them, or the newest of them, at
    // their rate. Before, it went as far as the size said while the file
    // was counted again: on a 4-hour recording of 1 GB, 24 s past what was
    // written, the picture standing still (the separate check of 17
    // December, in the real app).
    void rawVideoSkipInACostlierPartStopsAtWhatIsWritten_data()
    {
        QTest::addColumn<int>("lookThirds");   // of the bytes written since the count; 0: the app's look
        QTest::newRow("all written since looked at") << 0;
        QTest::newRow("the newest looked at") << 1;
    }

    void rawVideoSkipInACostlierPartStopsAtWhatIsWritten()
    {
        QFETCH(int, lookThirds);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // 15 s of a still picture, then 6 s of a moving one at four times
        // its bytes a second.
        const QByteArray moving = picture("h263p_128x96_15fps_3s.h263");
        const QByteArray still = picture("h263p_128x96_15fps_3s_still.h263");
        const QString path = dir.filePath(QStringLiteral("film.h263"));
        QVERIFY(writeFile(path, still.repeated(5) + moving.repeated(2)));
        const std::optional<double> writtenSeconds = medialength::countRawVideo(QStringLiteral("h263"), path);
        // The look counts the pictures (45 in each 3 s), also from part
        // way, by where their start codes end.
        const qint64 writtenPictures = 7 * 45;
        const qint64 size = still.size() * 5 + moving.size() * 2;
        QCOMPARE(medialength::countRawPictureStarts(QStringLiteral("h263"), path, 0, size), writtenPictures);
        const qint64 half = still.size() * 5 + 3;
        QCOMPARE(*medialength::countRawPictureStarts(QStringLiteral("h263"), path, 0, half)
                     + *medialength::countRawPictureStarts(QStringLiteral("h263"), path, half, size),
                 writtenPictures);
        QVERIFY(writeFile(path, still.repeated(5)));
        const std::optional<double> firstSeconds = medialength::countRawVideo(QStringLiteral("h263"), path);
        QVERIFY(firstSeconds && writtenSeconds && *writtenSeconds - *firstSeconds > 5);
        const double written = *writtenSeconds;
        const double bySize = *firstSeconds * double(size) / double(still.size() * 5);
        QVERIFY2(bySize > written + 10, qPrintable(QString::number(bySize)));
        if (lookThirds > 0)
            MpvPlayer::setRawLookBytesForTests(moving.size() * 2 * lookThirds / 3);
        const auto lookBack = qScopeGuard([] { MpvPlayer::setRawLookBytesForTests(-1); });

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setHoldAtEnd(true);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - *firstSeconds) < 0.001,
                                  qPrintable(QString::number(player.duration(), 'f', 4)), kTimeoutMs);
        player.seekTo(*firstSeconds - 2, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        const auto append = [&](const QByteArray &more) {
            QFile grows(path);
            return grows.open(QIODevice::Append) && grows.write(more) == more.size();
        };
        QVERIFY(append(moving.repeated(2)));
        // Counted again slowly (315 pictures at 40 ms: 13 s), so the skips
        // come while that count runs.
        medialength::setScanPauseForTests(40000);
        const auto unpause = qScopeGuard([] { medialength::setScanPauseForTests(0); });

        // 24 s asked for, 21 s written; then Right from there.
        player.seekTo(written + 3, true);
        QVERIFY(player.countsRawVideoAgainForTests());
        // (position(): where the running seek goes.)
        QVERIFY2(std::abs(player.position() - written) < 0.15,
                 qPrintable(QStringLiteral("the skip went to %1 s, %2 s written, %3 s by the size")
                                .arg(player.position())
                                .arg(written)
                                .arg(bySize)));
        player.seekRelative(5, true);
        QVERIFY2(player.position() <= written + 0.15,
                 qPrintable(QStringLiteral("Right went to %1 s, %2 s written").arg(player.position()).arg(written)));
        // The recording goes on: mpv, waiting at the written edge for more
        // of it, lands there.
        QVERIFY(append(moving.repeated(2)));
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.shownPosition() - written) < 0.15,
                 qPrintable(QStringLiteral("at %1 s, not %2 s").arg(player.shownPosition()).arg(written)));
        QVERIFY2(player.duration() >= player.shownPosition() && player.duration() <= written + 0.15,
                 qPrintable(QStringLiteral("%1 s long at %2 s").arg(player.duration()).arg(player.shownPosition())));
        QCOMPARE(ended.count(), 0);
    }

    // A raw video film still being written is counted again as it grows,
    // reading the whole file each time; watched close to where it is being
    // written, playback passes each count soon after it. The next count
    // waits until 4 times as long as the last one took has passed since it
    // ended (MpvPlayer::rawVideoGrew()), its length an estimate meanwhile.
    // Before, the counts ran back to back. Here the counts are slowed to
    // some 0.25 s each.
    void rawVideoCountedAgainAtAPace()
    {
        static std::mutex mutex;
        static QString counted;
        static QList<qint64> opened;   // when a count opened the film, on the clock below
        static QElapsedTimer clock;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray three = picture("h263p_128x96_15fps_3s.h263");
        const QString path = dir.filePath(QStringLiteral("film.h263"));
        QVERIFY(writeFile(path, three.repeated(7)));
        const std::optional<double> wholeSeconds = medialength::countRawVideo(QStringLiteral("h263"), path);
        QVERIFY(writeFile(path, three.repeated(5)));
        const std::optional<double> firstSeconds = medialength::countRawVideo(QStringLiteral("h263"), path);
        QVERIFY(firstSeconds && wholeSeconds);
        {
            const std::lock_guard<std::mutex> lock(mutex);
            counted = QFileInfo(path).absoluteFilePath();
            opened.clear();
            clock.start();
        }
        medialength::setOpenedHookForTests([](const QString &file) {
            const std::lock_guard<std::mutex> lock(mutex);
            if (QFileInfo(file).absoluteFilePath() == counted)
                opened.append(clock.elapsed());
        });
        medialength::setScanPauseForTests(1000);
        const auto undo = qScopeGuard([] {
            medialength::setOpenedHookForTests(nullptr);
            medialength::setScanPauseForTests(0);
        });
        const auto opens = [] {
            const std::lock_guard<std::mutex> lock(mutex);
            return opened;
        };

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        qint64 firstEnded = -1;
        connect(&player, &MpvPlayer::durationChanged, &player, [&](double seconds) {
            if (firstEnded < 0 && std::abs(seconds - *firstSeconds) < 0.001 && !player.isLengthEstimated())
                firstEnded = clock.elapsed();
        });
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(firstEnded >= 0, kTimeoutMs);
        QCOMPARE(opens().size(), 1);
        const qint64 took = firstEnded - opens().first();
        QVERIFY2(took > 100, qPrintable(QStringLiteral("the first count took %1 ms").arg(took)));
        qInfo("the first count took %lld ms", qlonglong(took));
        // The next count starts 4 times that long after it ended, and reads
        // 7/5 as many pictures: some 5.4 times that long in all. Windows
        // sleeps whole ticks of its timer (up to 15.6 ms) for each picture's
        // 1 ms pause, so there the counts take some 12 times as long, and
        // the two needed 14.7 s on the owner's PC (19 December 2026).
        const int countedWithin = int(std::max<qint64>(kTimeoutMs, 8 * took));
        // Grown, and a skip past the count, the moment it is in.
        {
            QFile grows(path);
            QVERIFY(grows.open(QIODevice::Append));
            QCOMPARE(grows.write(three.repeated(2)), three.size() * 2);
        }
        player.seekTo(*firstSeconds + 1, true);
        QVERIFY(player.isLengthEstimated());
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - *wholeSeconds) < 0.001 && !player.isLengthEstimated(),
                                  qPrintable(QString::number(player.duration(), 'f', 4)), countedWithin);
        QCOMPARE(opens().size(), 2);
        const qint64 waited = opens().at(1) - firstEnded;
        QVERIFY2(waited >= 2 * took,
                 qPrintable(QStringLiteral("counted again %1 ms after a count of %2 ms").arg(waited).arg(took)));
        QVERIFY2(std::abs(player.shownPosition() - (*firstSeconds + 1)) < 0.15,
                 qPrintable(QString::number(player.shownPosition())));
    }

    // A raw MPEG-2 film shows its whole length once its pictures are counted
    // (mpv's own is how far it has read, about a second ahead), and a skip
    // of 5 s goes 5 s, forward and back, also past where mpv has read. Before,
    // a 30 s film showed 1 to 3.3 s, and Right went no further than that.
    // 30 s: the 1 s film (25 pictures a second) 30 times over, as films
    // joined end to end.
    void rawMpegVideoShowsItsLengthAndSkips()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("film.m2v"));
        const QByteArray second = picture("mpeg2_160x90_1s.m2v");
        QVERIFY(second.startsWith(QByteArray("\0\0\1\xb3", 4)));
        QVERIFY(writeFile(path, second.repeated(30)));
        const std::optional<double> counted = medialength::countMpegVideo(path);
        QCOMPARE(counted, std::optional<double>(30.0));

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - 30.0) < 0.001,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        QVERIFY(player.canSeek());
        // What a press of Right and Left asks for (MainWindow): 5 s on or
        // back, exactly, from where the picture is.
        const auto skip = [&](double by, double lands) {
            player.seekRelative(by, true);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            QVERIFY2(std::abs(player.shownPosition() - lands) < 0.1,
                     qPrintable(QStringLiteral("%1 s: at %2 s, not %3 s").arg(by).arg(player.shownPosition()).arg(lands)));
        };
        player.seekTo(2, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.shownPosition() - 2) < 0.1, qPrintable(QString::number(player.shownPosition())));
        skip(5, 7);
        skip(5, 12);
        skip(5, 17);
        skip(5, 22);
        skip(-5, 17);
        skip(-5, 12);
        skip(-5, 7);
        QCOMPARE(ended.count(), 0);
        QVERIFY2(std::abs(player.duration() - 30.0) < 0.001, qPrintable(QString::number(player.duration())));
        // Played from 27 s, it ends at its end.
        player.seekTo(27, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(ended.count() > 0, kTimeoutMs);
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
    }

    // Raw MPEG-4 Part 2 (.m4v) also says no length, and mpv's is how far it
    // has read: a skip past that goes as far as asked, where it was cut to
    // what mpv had read. (Its length is estimated from its bitrate until its
    // pictures are counted, a moment later: rawVideoShowsItsLength.) A 10 s
    // film, 10 pictures a second, 1.5 s of it read as it opens.
    void rawMpeg4VideoSkipsPastWhatIsRead()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.pause();
        player.load(media("mpeg4_160x90_10s.m4v"));
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY2_WITH_TIMEOUT(player.duration() > 2, qPrintable(QString::number(player.duration())), kTimeoutMs);
        QVERIFY(player.canSeek());
        player.seekTo(1, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.shownPosition() - 1) < 0.15, qPrintable(QString::number(player.shownPosition())));
        player.seekRelative(5, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.shownPosition() - 6) < 0.15, qPrintable(QString::number(player.shownPosition())));
        player.seekRelative(2, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.shownPosition() - 8) < 0.15, qPrintable(QString::number(player.shownPosition())));
        // An estimate the place passes was short: it grows.
        QTRY_VERIFY2_WITH_TIMEOUT(player.duration() >= player.shownPosition(),
                                  qPrintable(QStringLiteral("%1 s long, at %2 s").arg(player.duration()).arg(player.shownPosition())),
                                  kTimeoutMs);
        player.seekRelative(-5, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.shownPosition() - 3) < 0.15, qPrintable(QString::number(player.shownPosition())));
        QCOMPARE(ended.count(), 0);
    }

    // Raw Dolby TrueHD (.thd) and MLP (.mlp) also say no length, and mpv's
    // is how far it has read: a 24 s song showed 4.4 s as it opened, and a
    // skip ahead was cut to that (the seek sweep on main, 17 December
    // 2026). Their length is estimated from their bitrate as they open,
    // then counted (medialength::countTrueHd()), and a skip goes as far as
    // asked. 10 s of silence, 1 s of it joined ten times over (FFmpeg times
    // such a stream by its frames alone).
    void rawTrueHdSkipsPastWhatIsRead_data()
    {
        QTest::addColumn<QString>("piece");
        QTest::newRow("TrueHD") << QStringLiteral("silence_1s.thd");
        QTest::newRow("MLP") << QStringLiteral("silence_1s.mlp");
    }

    void rawTrueHdSkipsPastWhatIsRead()
    {
        QFETCH(QString, piece);
        const QByteArray second = picture(qPrintable(piece));
        QVERIFY(!second.isEmpty());
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("song.") + QFileInfo(piece).suffix());
        QVERIFY(writeFile(path, second.repeated(10)));

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY2_WITH_TIMEOUT(player.duration() > 0, qPrintable(QString::number(player.duration())), kTimeoutMs);
        QVERIFY(player.canSeek());
        player.seekTo(1, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.shownPosition() - 1) < 0.15, qPrintable(QString::number(player.shownPosition())));
        player.seekRelative(5, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.shownPosition() - 6) < 0.15,
                 qPrintable(QStringLiteral("at %1 s, %2 s long").arg(player.shownPosition()).arg(player.duration())));
        player.seekRelative(2, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.shownPosition() - 8) < 0.15, qPrintable(QString::number(player.shownPosition())));
        QTRY_VERIFY2_WITH_TIMEOUT(player.duration() >= player.shownPosition(),
                                  qPrintable(QStringLiteral("%1 s long, at %2 s").arg(player.duration()).arg(player.shownPosition())),
                                  kTimeoutMs);
        player.seekRelative(-5, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.shownPosition() - 3) < 0.15, qPrintable(QString::number(player.shownPosition())));
        QCOMPARE(ended.count(), 0);
    }

    // A TiVo recording (.ty) as a Series 2 stand-alone box writes one, as
    // FFmpeg's reader reads it (libavformat/ty.c; tests/formats/
    // offered_clips.py, wrap_ty()): 128 KB chunks, the first a part header;
    // each other holds its record count, 16 bytes for each record (its
    // size, its kind, its type: E0 video, C0 sound), then the records'
    // data. Each picture of mpeg2_160x90_1s.m2v, joined `seconds` times
    // over, in a PES packet of its own (kind 0B for one that starts a
    // group, 0D for another), 25 a second from `base` (ticks of 90 kHz: 1 s)
    // on; and a silent MPEG Layer II frame (48 kHz, 192 kbit/s, stereo)
    // every 24 ms. Times past 2^33 roll over to 0, as a TiVo's do. Empty if
    // it can't be written.
    static QString writeTiVo(const QString &path, int seconds, qint64 base = 90000)
    {
        const QByteArray second = picture("mpeg2_160x90_1s.m2v");
        // The pictures, each with the sequence and group headers before it.
        QList<QByteArray> pictures;
        {
            QList<qsizetype> starts;
            int last = -1;
            for (qsizetype i = second.indexOf(QByteArray("\0\0\1", 3)); i >= 0 && i + 3 < second.size();
                 i = second.indexOf(QByteArray("\0\0\1", 3), i + 3)) {
                const int code = quint8(second.at(i + 3));
                if ((code == 0xB3 || code == 0xB8 || code == 0x00) && (last < 0 || (last >= 0x01 && last <= 0xAF)))
                    starts.append(i);
                last = code;
            }
            for (qsizetype n = 0; n < starts.size(); ++n)
                pictures.append(second.mid(starts[n], (n + 1 < starts.size() ? starts[n + 1] : second.size()) - starts[n]));
        }
        if (pictures.size() != 25)
            return {};
        const auto pts = [](qint64 t) {
            t &= (qint64(1) << 33) - 1;
            QByteArray b(5, '\0');
            b[0] = char(0x21 | ((t >> 29) & 0x0E));
            b[1] = char((t >> 22) & 0xFF);
            b[2] = char(((t >> 14) & 0xFE) | 1);
            b[3] = char((t >> 7) & 0xFF);
            b[4] = char(((t << 1) & 0xFE) | 1);
            return b;
        };
        QByteArray silence(576, '\0');   // a Layer II frame whose bands have no bits: silence
        silence[0] = char(0xFF);
        silence[1] = char(0xFD);         // MPEG-1 Layer II, no CRC
        silence[2] = char(0xA4);         // 192 kbit/s, 48 kHz
        silence[3] = char(0x04);         // stereo, original
        struct Record {
            qint64 time;
            int kind, type;
            QByteArray data;
        };
        QList<Record> records;
        for (int i = 0; i < 25 * seconds; ++i) {
            const QByteArray &pic = pictures.at(i % 25);
            const qint64 t = base + qint64(i) * 3600;
            const QByteArray head = QByteArray("\0\0\1\xe0\0\0\x81\x80\x07", 9) + pts(t) + QByteArray("\xff\xff", 2);
            const int code = quint8(pic.at(3));
            records.append({t, code == 0xB3 || code == 0xB8 ? 0x0B : 0x0D, 0xE0, head + pic});
        }
        for (qint64 j = 0; j * 1152 < qint64(seconds) * 48000; ++j) {
            const qint64 t = base + j * 1152 * 90000 / 48000;
            QByteArray head = QByteArray("\0\0\1\xc0", 4);
            head += char((silence.size() + 10) >> 8);
            head += char((silence.size() + 10) & 0xFF);
            head += QByteArray("\x81\x80\x07", 3) + pts(t) + QByteArray("\xff\xff", 2);
            records.append({t, 0x03, 0xC0, head + silence});
        }
        std::stable_sort(records.begin(), records.end(), [](const Record &a, const Record &b) {
            return a.time != b.time ? a.time < b.time : (a.type == 0xC0) < (b.type == 0xC0);
        });
        constexpr qsizetype kChunk = 128 * 1024;
        QByteArray file(kChunk, '\0');
        qToBigEndian<quint32>(0xF5467ABD, file.data());
        qToBigEndian<quint32>(2, file.data() + 4);
        qToBigEndian<quint32>(quint32(kChunk), file.data() + 8);
        QList<Record> now;
        qsizetype bytes = 4;
        const auto close = [&] {
            QByteArray chunk(1, char(now.size()));
            chunk += QByteArray(3, '\0');
            for (const Record &r : std::as_const(now)) {
                const qsizetype size = r.data.size();
                chunk += char((size >> 12) & 0x7F);
                chunk += char((size >> 4) & 0xFF);
                chunk += char(((size & 0x0F) << 4) | r.kind);
                chunk += char(r.type);
                chunk += QByteArray(12, '\0');
            }
            for (const Record &r : std::as_const(now))
                chunk += r.data;
            chunk += QByteArray(kChunk - chunk.size(), '\0');
            file += chunk;
            now.clear();
            bytes = 4;
        };
        for (const Record &r : std::as_const(records)) {
            if (!now.isEmpty() && (now.size() == 200 || bytes + 16 + r.data.size() > kChunk))
                close();
            now.append(r);
            bytes += 16 + r.data.size();
        }
        close();
        return writeFile(path, file) ? path : QString();
    }

    // A TiVo recording: FFmpeg's reader has no seek and keeps no index, so
    // mpv reached only what it had read ahead. Right just after a 24 s
    // recording opened landed at its start; one near its end ended it with
    // 0:00 shown; one after the end, to 22.5 s, landed at 7.5 s (mpv 0.41
    // with FFmpeg 8.0.1, and 0.37 with 6.1, 17 December 2026). Read
    // straight through and held whole (LocalStreams.h, isTiVoRecording()),
    // each skip lands; FFmpeg's look at its first chunks goes back to its
    // start (Route::streamBuffer: mpv's own length was 22.8 s without, the
    // first chunks lost); and its length is read from its chunks
    // (medialength::countTiVo()), where the estimate from its bitrate
    // showed 27 s.
    // And one whose clock rolls over part-way, as one hour-long recording
    // in 25 does (the times' 33 bits of 90 kHz, every 26.5 hours of the
    // clock): FFmpeg's times fell from 95443.7 s to 0 s, mpv took that
    // for a new start ("Reset playback due to audio timestamp reset"), and
    // Right just after it opened landed at 0.04 s, Right 6 s in at 1.5 s
    // ("Cannot seek in this stream"; mpv 0.41 with FFmpeg 8.0.1, 17
    // December 2026). Read with its times moved on (TiVoClock.h), its clock
    // runs on, and each skip lands as in any other.
    void tiVoSkipsLand_data()
    {
        QTest::addColumn<qint64>("base");   // its first picture's time, in ticks of 90 kHz
        QTest::addColumn<bool>("rollsOver");
        QTest::newRow("clock from 1 s") << qint64(90000) << false;
        QTest::newRow("clock rolls over 10 s in") << (qint64(1) << 33) - 10 * 90000 << true;
    }

    void tiVoSkipsLand()
    {
        QFETCH(qint64, base);
        QFETCH(bool, rollsOver);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = writeTiVo(dir.filePath(QStringLiteral("show.ty")), 24, base);
        QVERIFY(!path.isEmpty());
        QVERIFY(localstreams::isTiVoRecording(path));
        QCOMPARE(tivoclock::checkFile(path).needed(), rollsOver);
        const localstreams::Route route = localstreams::routeFor(path);
        QCOMPARE(route.url, rollsOver ? tivoclock::streamUrl(path) : realaudio1::linearStreamUrl(path));
        QVERIFY(route.readWhole);
        QVERIFY(route.holdAll);
        QCOMPARE(route.streamBuffer, QByteArray(localstreams::kTiVoStreamBuffer));
        // From its first picture's time (1 s) to its last's (24.96 s), and
        // that picture's own 40 ms.
        const std::optional<double> counted = medialength::countTiVo(path);
        QVERIFY(counted);
        QVERIFY2(std::abs(*counted - 24.0) < 0.001, qPrintable(QString::number(*counted)));
        QVERIFY(!medialength::countTiVo(path, [] { return false; }));

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        player.setHoldAtEnd(true);   // as the window has it: the end shows at the end
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QSignalSpy held(&player, &MpvPlayer::reachedEnd);
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QCOMPARE(loaded.first().first().toString(), path);   // by its own name
        const QString opened = player.getMpvProperty(QStringLiteral("stream-open-filename")).toString();
        QVERIFY2(tivoclock::isStreamUrl(opened) == rollsOver, qPrintable(opened));
        QTRY_VERIFY_WITH_TIMEOUT(player.position() > 0.05, kTimeoutMs);
        QVERIFY(player.canSeek());
        // Right just after it opens: 5 s on, not back at the start.
        const double from = player.shownPosition();
        player.seekRelative(5, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.shownPosition() - (from + 5)) < 0.15,
                 qPrintable(QStringLiteral("from %1 s: at %2 s").arg(from).arg(player.shownPosition())));
        QCOMPARE(ended.count(), 0);
        // Its length, counted; and mpv's own, read whole, from its start.
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - 24.0) < 0.001,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        QTRY_VERIFY_WITH_TIMEOUT(player.getMpvProperty(QStringLiteral("demuxer-cache-state"))
                                     .toMap()
                                     .value(QStringLiteral("eof"))
                                     .toBool(),
                                 kTimeoutMs);
        const double mpvLength = player.getMpvProperty(QStringLiteral("duration")).toDouble();
        QVERIFY2(std::abs(mpvLength - 24.0) < 0.05, qPrintable(QString::number(mpvLength)));
        // Back, and on again. Paused, so what is read is where each landed:
        // on a busy computer a playing film was read four pictures on.
        player.pause();
        QTRY_VERIFY_WITH_TIMEOUT(player.isPaused(), kTimeoutMs);
        player.seekTo(12, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.shownPosition() - 12) < 0.05, qPrintable(QString::number(player.shownPosition())));
        player.seekRelative(-5, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.shownPosition() - 7) < 0.05, qPrintable(QString::number(player.shownPosition())));
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(player.shownPosition() > 7.1, kTimeoutMs);
        // Right near the end ends it, at its end.
        player.seekTo(21.5, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        player.seekRelative(5, true);
        QTRY_VERIFY_WITH_TIMEOUT(held.count() > 0, kTimeoutMs);
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.shownPosition() - 24.0) < 0.1,
                                  qPrintable(QString::number(player.shownPosition())), kTimeoutMs);
        // And a seek after the end lands where it is asked to.
        player.seekTo(22.5, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.shownPosition() - 22.5) < 0.15, qPrintable(QString::number(player.shownPosition())));
        const double mpvAt = player.getMpvProperty(QStringLiteral("time-pos")).toDouble();
        QVERIFY2(std::abs(mpvAt - 22.5) < 0.15, qPrintable(QString::number(mpvAt)));
        QCOMPARE(ended.count(), 0);
        player.stop();
    }

    // A TiVo recording longer than mpv holds of it (here made to hold
    // little: setTiVoHoldForTests()): mpv seeks only among what it holds,
    // the length counted all the same. A seek past that, and one back to
    // its start once mpv has let go of it, weren't made ("Cannot seek in
    // this stream": a click at 90% of a 12-minute recording's bar, 7 s in);
    // now each steps on to the place, or opens it again from its start, out
    // of sight (MpvPlayer::startReach()). The same in one whose clock rolls
    // over part-way, read through the stream that moves its times on
    // (TiVoClock.h): mpv seeks only among what it holds of that one too.
    void aLongTiVoRecordingReachesWhatMpvDoesntHold_data()
    {
        QTest::addColumn<qint64>("base");   // its first picture's time, in ticks of 90 kHz
        QTest::newRow("clock from 1 s") << qint64(90000);
        QTest::newRow("clock rolls over 60 s in") << (qint64(1) << 33) - 60 * 90000;
    }

    void aLongTiVoRecordingReachesWhatMpvDoesntHold()
    {
        QFETCH(qint64, base);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = writeTiVo(dir.filePath(QStringLiteral("long.ty")), 120, base);
        QVERIFY(!path.isEmpty());
        localstreams::setTiVoHoldForTests("1MiB", "512KiB");
        const auto holdBack = qScopeGuard([] { localstreams::setTiVoHoldForTests({}, {}); });
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.pause();
        player.load(path);
        QTRY_VERIFY_WITH_TIMEOUT(restarted.count() > 0 && std::abs(player.duration() - 120.0) < 0.001, kTimeoutMs);
        const auto heldTo = [&] {
            return player.getMpvProperty(QStringLiteral("demuxer-cache-state"))
                .toMap()
                .value(QStringLiteral("cache-end"))
                .toDouble();
        };
        // mpv holds no more than the first part of it.
        QTRY_VERIFY_WITH_TIMEOUT(heldTo() > 5, kTimeoutMs);
        QTest::qWait(300);
        QVERIFY2(heldTo() < 90, qPrintable(QString::number(heldTo())));
        const auto seekTo = [&](double target) {
            player.seekTo(target, /*exact=*/true);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), 3 * kTimeoutMs);
            const double at = player.getMpvProperty(QStringLiteral("time-pos")).toDouble();
            QVERIFY2(std::abs(at - target) < 0.2 && std::abs(player.shownPosition() - target) < 0.2,
                     qPrintable(QStringLiteral("to %1 s: mpv at %2 s, shown %3 s").arg(target).arg(at).arg(player.shownPosition())));
        };
        seekTo(100);
        seekTo(3);
        seekTo(110);
        QCOMPARE(ended.count(), 0);
        player.stop();
    }

    // The times FFmpeg reads in the TiVo recording `file` (TiVoClock.h,
    // tivoclock::Reader), each with where its 5 bytes are and its value.
    static QList<TiVoTime> tiVoTimes(const QByteArray &file)
    {
        const tivoclock::Kind kind = tivoclock::kindOf(file.left(3 * tivoclock::kChunk));
        tivoclock::Reader reader(kind);
        QList<TiVoTime> times;
        const auto *bytes = reinterpret_cast<const uchar *>(file.constData());
        for (qint64 at = 0; at < file.size(); at += tivoclock::kChunk) {
            const qint64 n = std::min<qint64>(tivoclock::kChunk, file.size() - at);
            reader.chunk(bytes + at, n, at, [&](const tivoclock::Reader::Place &place, bool) {
                uchar t[5];
                for (int k = 0; k < 5; ++k)
                    t[k] = place[size_t(k)] >= 0 ? bytes[place[size_t(k)]] : 0;
                const qint64 v = qint64((t[0] >> 1) & 7) << 30 | qint64(t[1]) << 22 | qint64(t[2] >> 1) << 15
                                 | qint64(t[3]) << 7 | t[4] >> 1;
                times.append({place, v});
            });
        }
        return times;
    }

    // `file` as the stream gives it to mpv: through tivoclock::Shifter, a
    // chunk at a time.
    static QByteArray shiftedTiVo(const QByteArray &file, const tivoclock::Fix &fix)
    {
        tivoclock::Shifter shifter(fix);
        QByteArray out;
        for (qint64 at = 0;; at += tivoclock::kChunk) {
            const QByteArray chunk = file.mid(at, tivoclock::kChunk);
            const bool last = chunk.size() < tivoclock::kChunk;
            shifter.push(chunk, last, out);
            if (last)
                break;
        }
        return out;
    }

    // Each time in the shifted file is the original's moved on by `shift`
    // (rolling over at 2^33), at the same place, and no other byte changed.
    static bool movedOn(const QByteArray &file, const QByteArray &shifted, qint64 shift, QString *why)
    {
        constexpr qint64 kMask = (qint64(1) << 33) - 1;
        const QList<TiVoTime> before = tiVoTimes(file);
        const QList<TiVoTime> after = tiVoTimes(shifted);
        if (shifted.size() != file.size() || before.size() != after.size() || before.isEmpty()) {
            *why = QStringLiteral("%1 bytes and %2 times, %3 bytes and %4 times")
                       .arg(file.size()).arg(before.size()).arg(shifted.size()).arg(after.size());
            return false;
        }
        std::vector<bool> isTime(size_t(file.size()), false);
        for (qsizetype i = 0; i < before.size(); ++i) {
            if (before[i].place != after[i].place || after[i].value != ((before[i].value + shift) & kMask)) {
                *why = QStringLiteral("time %1 at %2: %3, then %4").arg(i).arg(before[i].place[0])
                           .arg(before[i].value).arg(after[i].value);
                return false;
            }
            for (const qint64 p : before[i].place)
                isTime[size_t(p)] = true;
        }
        for (qsizetype i = 0; i < file.size(); ++i) {
            if (!isTime[size_t(i)] && file[i] != shifted[i]) {
                *why = QStringLiteral("byte %1 changed").arg(i);
                return false;
            }
        }
        return true;
    }

    // Whether a TiVo recording's clock rolls over, by the times at its
    // start and at its end (tivoclock::check()), and that every time FFmpeg
    // reads in one that does is moved on by the same amount, its earliest
    // to 10 s, and nothing else in it changes (tivoclock::Shifter). A clock
    // that comes within 5 s of rolling over at the end counts as one that
    // does (the pictures and sound past the last time read), and so does
    // one that rolled over less than half a second before it starts (sound
    // read later may still come from before): either way the times then
    // run from 10 s. A recording well clear of it is read as it is.
    void aTiVoClockThatRollsOverIsMovedOn_data()
    {
        constexpr qint64 kWrap = qint64(1) << 33;
        QTest::addColumn<qint64>("base");   // its first picture's time, in ticks of 90 kHz
        QTest::addColumn<bool>("rollsOver");
        QTest::newRow("from 1 s") << qint64(90000) << false;
        QTest::newRow("rolls over 10 s in") << kWrap - 10 * 90000 << true;
        QTest::newRow("rolls over in its last second") << kWrap - 23 * 90000 - 45000 << true;
        QTest::newRow("ends 3 s before it would roll over") << kWrap - 27 * 90000 << true;
        QTest::newRow("ends 16 s before it would roll over") << kWrap - 40 * 90000 << false;
        QTest::newRow("starts 0.2 s after it rolled over") << qint64(18000) << true;
    }

    void aTiVoClockThatRollsOverIsMovedOn()
    {
        QFETCH(qint64, base);
        QFETCH(bool, rollsOver);
        constexpr qint64 kMask = (qint64(1) << 33) - 1;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = writeTiVo(dir.filePath(QStringLiteral("show.ty")), 24, base);
        QVERIFY(!path.isEmpty());
        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray file = f.readAll();
        QBuffer device;
        device.setData(file);
        QVERIFY(device.open(QIODevice::ReadOnly));
        const tivoclock::Fix fix = tivoclock::check(device);
        // A stand-alone Series 2 box's: MPEG sound, its PES header 16
        // bytes, its time 9 bytes in.
        QCOMPARE(fix.kind.pesLength, 16);
        QCOMPARE(fix.kind.ptsOffset, 9);
        QVERIFY(!fix.kind.ac3);
        QCOMPARE(fix.needed(), rollsOver);
        QVERIFY(!tivoclock::check(device, [] { return false; }).needed());
        if (!rollsOver) {
            QCOMPARE(fix.shift, qint64(0));
            QCOMPARE(shiftedTiVo(file, fix), file);
            return;
        }
        QCOMPARE(fix.shift, (tivoclock::kStartTicks - base) & kMask);
        const QByteArray shifted = shiftedTiVo(file, fix);
        QString why;
        QVERIFY2(movedOn(file, shifted, fix.shift, &why), qPrintable(why));
        // Every PES header writeTiVo() wrote, found by its bytes alone: its
        // 600 pictures' and 1000 sound frames' times, each moved.
        const auto timeAt = [](const QByteArray &b, qsizetype i) {
            const auto *t = reinterpret_cast<const uchar *>(b.constData()) + i;
            return qint64((t[0] >> 1) & 7) << 30 | qint64(t[1]) << 22 | qint64(t[2] >> 1) << 15 | qint64(t[3]) << 7
                   | t[4] >> 1;
        };
        int headers = 0;
        for (qsizetype i = file.indexOf(QByteArray("\0\0\1", 3)); i >= 0 && i + 14 <= file.size();
             i = file.indexOf(QByteArray("\0\0\1", 3), i + 1)) {
            const int id = quint8(file[i + 3]);
            if ((id != 0xE0 && id != 0xC0) || file.mid(i + 6, 3) != QByteArray("\x81\x80\x07"))
                continue;
            ++headers;
            QCOMPARE(timeAt(shifted, i + 9), (timeAt(file, i + 9) + fix.shift) & kMask);
        }
        QCOMPARE(headers, 1600);
        // Its clock runs on: from 10 s, by a picture or a sound frame at a
        // time, to 10 s and its 24 s.
        qint64 latest = -1;
        for (const TiVoTime &t : tiVoTimes(shifted)) {
            QVERIFY2(t.value >= tivoclock::kStartTicks && t.value < tivoclock::kStartTicks + 24 * 90000,
                     qPrintable(QString::number(t.value)));
            latest = std::max(latest, t.value);
        }
        QVERIFY2(latest > tivoclock::kStartTicks + 23 * 90000, qPrintable(QString::number(latest)));
    }

    // A long TiVo recording: its last times are more than half the clock
    // (13.25 hours) on from its first. Read as a difference either way,
    // they came before its start, and one whose clock never rolls over
    // looked like one that started just after it did: from 1 h to 15 h of
    // clock, moved on by 11.5 h, its last hour rolled over to 0. Read as
    // time on from its start (up to a day), it is read as it is, and one
    // that does roll over is moved so that its times run from 10 s to its
    // end. tivoclock::check() reads only its first chunks and its last, so
    // the recording is the first 24 s of one and the last 24 s of one 14
    // hours on (23 hours on, in one row), joined.
    void aLongTiVoRecordingIsMovedOnlyIfItsClockRollsOver_data()
    {
        constexpr qint64 kWrap = qint64(1) << 33;
        constexpr qint64 kHour = qint64(3600) * 90000;
        QTest::addColumn<qint64>("base");    // its first picture's time, in ticks of 90 kHz
        QTest::addColumn<qint64>("later");   // how far on its last part starts
        QTest::addColumn<bool>("rollsOver");
        QTest::newRow("14 h from 1 h of clock") << kHour << 14 * kHour << false;
        QTest::newRow("23 h from 1 s of clock") << qint64(90000) << 23 * kHour << false;
        QTest::newRow("14 h, rolls over 2 h in") << kWrap - 2 * kHour << 14 * kHour << true;
        QTest::newRow("14 h, rolls over 13 h in") << kWrap - 13 * kHour << 14 * kHour << true;
        QTest::newRow("14 h, ends 3 s before it would roll over")
            << kWrap - 14 * kHour - 27 * 90000 << 14 * kHour << true;
    }

    void aLongTiVoRecordingIsMovedOnlyIfItsClockRollsOver()
    {
        QFETCH(qint64, base);
        QFETCH(qint64, later);
        QFETCH(bool, rollsOver);
        constexpr qint64 kMask = (qint64(1) << 33) - 1;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString first = writeTiVo(dir.filePath(QStringLiteral("first.ty")), 24, base);
        const QString last = writeTiVo(dir.filePath(QStringLiteral("last.ty")), 24, (base + later) & kMask);
        QVERIFY(!first.isEmpty() && !last.isEmpty());
        QFile a(first), b(last);
        QVERIFY(a.open(QIODevice::ReadOnly) && b.open(QIODevice::ReadOnly));
        // The last part without its own first chunk, the recording's header.
        const QByteArray file = a.readAll() + b.readAll().mid(tivoclock::kChunk);
        QCOMPARE(file.size() % tivoclock::kChunk, qsizetype(0));
        QBuffer device;
        device.setData(file);
        QVERIFY(device.open(QIODevice::ReadOnly));
        const tivoclock::Fix fix = tivoclock::check(device);
        QCOMPARE(fix.kind.pesLength, 16);
        QCOMPARE(fix.needed(), rollsOver);
        if (!rollsOver) {
            QCOMPARE(fix.shift, qint64(0));
            QCOMPARE(shiftedTiVo(file, fix), file);
            return;
        }
        QCOMPARE(fix.shift, (tivoclock::kStartTicks - base) & kMask);
        const QByteArray shifted = shiftedTiVo(file, fix);
        QString why;
        QVERIFY2(movedOn(file, shifted, fix.shift, &why), qPrintable(why));
        // Its clock runs on from 10 s, with no roll-over, to 10 s and its
        // 14 hours and 24 s.
        qint64 latest = -1;
        for (const TiVoTime &t : tiVoTimes(shifted)) {
            QVERIFY2(t.value >= tivoclock::kStartTicks && t.value < tivoclock::kStartTicks + later + 24 * 90000,
                     qPrintable(QString::number(t.value)));
            latest = std::max(latest, t.value);
        }
        QVERIFY2(latest > tivoclock::kStartTicks + later + 23 * 90000, qPrintable(QString::number(latest)));
    }

    // A DirecTV box's TiVo recording splits a sound record's PES header
    // over two records (FFmpeg's ty.c, check_sync_pes(): the rest of it in
    // the continued block after), here over two chunks, the time's first
    // two bytes in one and its last three in the next. FFmpeg reads the
    // time from both; the stream holds the first chunk back until the
    // header is whole, and moves the time as one (tivoclock::Shifter). And
    // a header cut before its time, and one whole: each time moved.
    void aTiVoSoundHeaderSplitOverTwoChunksIsMovedWhole()
    {
        constexpr qint64 kChunk = tivoclock::kChunk;
        constexpr qint64 kMask = (qint64(1) << 33) - 1;
        const auto time = [](qint64 t) {
            t &= kMask;
            QByteArray b(5, '\0');
            b[0] = char(0x21 | ((t >> 29) & 0x0E));
            b[1] = char((t >> 22) & 0xFF);
            b[2] = char(((t >> 14) & 0xFE) | 1);
            b[3] = char((t >> 7) & 0xFF);
            b[4] = char(((t << 1) & 0xFE) | 1);
            return b;
        };
        struct Record {
            int kind, type;
            QByteArray data;
        };
        const auto picture = [&](qint64 t, int kind) {
            return Record{kind, 0xE0, QByteArray("\0\0\1\xe0\0\0\x81\x80\x07", 9) + time(t) + QByteArray("\xff\xff", 2)
                                          + QByteArray(3000, '\x55')};
        };
        // AC-3 sound with its 14-byte PES header (00 00 01 BD, its time 9
        // bytes in), then its frame.
        const auto ac3Header = [&](qint64 t) { return QByteArray("\0\0\1\xbd\0\0\x84\x80\x05", 9) + time(t); };
        const auto sound = [&](qint64 t) { return Record{0x09, 0xC0, ac3Header(t) + QByteArray(1536, '\x66')}; };
        const auto chunkOf = [&](const QList<Record> &records) {
            QByteArray chunk(1, char(records.size()));
            chunk += QByteArray(3, '\0');
            for (const Record &r : records) {
                const qsizetype size = r.data.size();
                chunk += char((size >> 12) & 0x7F);
                chunk += char((size >> 4) & 0xFF);
                chunk += char(((size & 0x0F) << 4) | r.kind);
                chunk += char(r.type);
                chunk += QByteArray(12, '\0');
            }
            for (const Record &r : records)
                chunk += r.data;
            chunk += QByteArray(kChunk - chunk.size(), '\0');
            return chunk;
        };
        const qint64 base = (qint64(1) << 33) - 90000;   // 1 s before it rolls over
        QByteArray file(kChunk, '\0');
        qToBigEndian<quint32>(0xF5467ABD, file.data());
        qToBigEndian<quint32>(2, file.data() + 4);
        qToBigEndian<quint32>(quint32(kChunk), file.data() + 8);
        // Chunk 1 ends with a sound header cut after its time's first 2 bytes.
        file += chunkOf({picture(base, 0x0B), sound(base), picture(base + 3003, 0x0D), sound(base + 2880),
                         picture(base + 6006, 0x0D), Record{0x09, 0xC0, ac3Header(base + 5760).left(11)}});
        // Chunk 2 starts with the rest of it, then has one cut before its
        // time (7 bytes), its rest in the next record of the same chunk.
        file += chunkOf({Record{0x02, 0xC0, ac3Header(base + 5760).mid(11) + QByteArray(1536, '\x66')},
                         picture(base + 9009, 0x0D), Record{0x09, 0xC0, ac3Header(base + 8640).left(7)},
                         Record{0x02, 0xC0, ac3Header(base + 8640).mid(7) + QByteArray(1536, '\x66')},
                         picture(base + 12012, 0x0D), sound(base + 11520)});
        file += chunkOf({picture(base + 15015, 0x0D), sound(base + 14400), picture(base + 18018, 0x0D),
                         sound(base + 17280), picture(base + 21021, 0x0D)});

        const tivoclock::Kind kind = tivoclock::kindOf(file);
        QCOMPARE(kind.pesLength, 14);
        QCOMPARE(kind.ptsOffset, 9);
        QVERIFY(kind.ac3);
        const QList<TiVoTime> times = tiVoTimes(file);
        QCOMPARE(times.size(), 15);   // 8 pictures, 7 sounds
        // The split one: 2 bytes in chunk 1, 3 in chunk 2.
        const auto split = std::find_if(times.begin(), times.end(), [&](const TiVoTime &t) {
            return t.place[1] < 2 * kChunk && t.place[2] >= 2 * kChunk;
        });
        QVERIFY(split != times.end());
        QCOMPARE(split->value, (base + 5760) & kMask);

        QBuffer device;
        device.setData(file);
        QVERIFY(device.open(QIODevice::ReadOnly));
        const tivoclock::Fix fix = tivoclock::check(device);
        QVERIFY(fix.needed());
        QCOMPARE(fix.shift, (tivoclock::kStartTicks - base) & kMask);
        QString why;
        QVERIFY2(movedOn(file, shiftedTiVo(file, fix), fix.shift, &why), qPrintable(why));
    }

    // A skip as a file opens, past the length mpv has said, before mpv has
    // said the file's format (a moment later, up to half a second on a busy
    // computer: MpvPlayer::checkLength()). In raw TrueHD that length is how
    // far mpv has read (0.1 s of a 10 s song), and the format says it is
    // to be estimated, not cut to: a skip to 1 s in that moment was cut to
    // 0.1 s (CI, 17 December 2026, rawTrueHdSkipsPastWhatIsRead once in
    // many runs). The skip waits for the format, then goes as any skip
    // does: here as far as asked in a 5-minute song (1:00, and Right after
    // it, 1:05), and to its end in a 2 s FLAC, held there. A skip within
    // the length heard waits for nothing, but in a file named as Ogg, where
    // the format says whether it is FLAC or Speex in Ogg, whose exact skips
    // start earlier (oggFlacSkipLandsWhereTheClockSays()): 1 s, then 6 s,
    // in an 8 s FLAC in Ogg.
    void aSkipAsAFileOpensWaitsForItsFormat_data()
    {
        QTest::addColumn<QString>("piece");    // a second joined 300 times over, or the file itself
        QTest::addColumn<double>("target");
        QTest::addColumn<bool>("past");        // the target past the length mpv has said
        QTest::addColumn<double>("lands");
        QTest::addColumn<bool>("waits");
        QTest::newRow("TrueHD, past what is read") << QStringLiteral("silence_1s.thd") << 60.0 << true << 65.0 << true;
        QTest::newRow("FLAC, past its end") << QStringLiteral("tone.flac") << 5.0 << true << 2.0 << true;
        QTest::newRow("FLAC, within its length") << QStringLiteral("tone.flac") << 1.0 << false << 1.0 << false;
        QTest::newRow("FLAC in Ogg, within its length")
            << QStringLiteral("steps_8s.oga") << 1.0 << false << 6.0 << true;
    }

    void aSkipAsAFileOpensWaitsForItsFormat()
    {
        QFETCH(QString, piece);
        QFETCH(double, target);
        QFETCH(bool, past);
        QFETCH(double, lands);
        QFETCH(bool, waits);
        QString path = media(qPrintable(piece));
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        if (piece.endsWith(QLatin1String(".thd"))) {
            path = dir.filePath(QStringLiteral("song.thd"));   // 5 minutes, 5 MB: far more than mpv reads as it opens
            QVERIFY(writeFile(path, picture(qPrintable(piece)).repeated(300)));
        }

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        mpvtesthooks::holdFormatAnswer(player, true);
        player.setHoldAtEnd(true);   // as the window has it for the last file
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        // mpv's length heard, its format not yet.
        QTRY_VERIFY_WITH_TIMEOUT(player.duration() > 0 && mpvtesthooks::formatAnswerHeld(player), kTimeoutMs);
        const double heard = player.duration();
        if (past)
            QVERIFY2(heard < target, qPrintable(QString::number(heard)));
        else
            QVERIFY2(heard > target, qPrintable(QString::number(heard)));
        player.seekTo(target, true);
        if (waits) {
            QTest::qWait(200);
            QVERIFY(player.isSeeking());
            // Another skip meanwhile counts from where the first one goes.
            player.seekRelative(5, true);
            QTest::qWait(100);
            QVERIFY(player.isSeeking());
            mpvtesthooks::holdFormatAnswer(player, false);
        }
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.shownPosition() - lands) < 0.15,
                 qPrintable(QStringLiteral("at %1 s, %2 s long (%3 s as it opened)")
                                .arg(player.shownPosition()).arg(player.duration()).arg(heard)));
        if (!waits)
            QVERIFY(mpvtesthooks::formatAnswerHeld(player));   // it went without the format
        mpvtesthooks::holdFormatAnswer(player, false);
    }

    // The way back after Undo of a cleared list, or a move back, is an exact
    // skip made as the window hears that the file has loaded
    // (MainWindow::onFileLoaded()). The answers on the file's tracks and
    // format are asked for before that, so in a file named as Ogg the skip
    // waits for them too (aSkipAsAFileOpensWaitsForItsFormat()): in FLAC or
    // Speex in Ogg they say how much earlier it must start
    // (oggFlacSkipLandsWhereTheClockSays()). (In a film it goes at once:
    // seekAsAFileOpensLandsThere().)
    void theWayBackAsAFileLoadsWaitsForItsFormat()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        connect(&player, &MpvPlayer::fileLoaded, &player, [&player] { player.seek(1.0); });
        mpvtesthooks::holdFormatAnswer(player, true);
        player.setHoldAtEnd(true);
        player.pause();
        player.load(media("steps_8s.oga"));
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(mpvtesthooks::formatAnswerHeld(player), kTimeoutMs);
        QTest::qWait(100);
        QVERIFY(player.isSeeking());
        mpvtesthooks::holdFormatAnswer(player, false);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.shownPosition() - 1.0) < 0.05, qPrintable(QString::number(player.shownPosition())));
    }

    // Adobe's Filmstrip (.flm): raw RGBA pictures, each followed by its
    // "leading" (blank rows), then a 36-byte footer that states the layout.
    static QByteArray filmstrip(int w, int h, int rate, int pictures, int leading = 0, int packing = 0)
    {
        QByteArray file;
        for (int i = 0; i < pictures; ++i)
            file += QByteArray(w * h * 4, char(i)) + QByteArray(w * leading * 4, char(0xFF));
        QByteArray footer(36, '\0');
        std::memcpy(footer.data(), "Rand", 4);
        qToBigEndian<quint32>(pictures, footer.data() + 4);
        qToBigEndian<quint16>(packing, footer.data() + 8);
        qToBigEndian<quint16>(w, footer.data() + 12);
        qToBigEndian<quint16>(h, footer.data() + 14);
        qToBigEndian<quint16>(leading, footer.data() + 16);
        qToBigEndian<quint16>(rate, footer.data() + 18);
        return file + footer;
    }

    // FFmpeg's Filmstrip reader loses each picture's time and numbers them
    // from 0 again after a seek: mpv's length was how far it had read, a
    // skip was cut to that (from 1 s, Right landed near 2.4 s, not 6: the
    // seek sweep on main, 17 December 2026), and a skip past it ran on to
    // twice as far, past the end, which ended the film. Read by mpv's own
    // reader of raw pictures (localstreams::filmstripOf()), its length is
    // whole from the start, skips land, and it plays on to its end.
    void filmstripSkipsLand()
    {
        const int w = 8, h = 8, rate = 15, pictures = 150;   // 10 s
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("strip.flm"));
        QVERIFY(writeFile(path, filmstrip(w, h, rate, pictures)));

        double endedAt = -1, endedLength = -1;   // as it ended (below)
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.canSeek() && player.duration() > 0, kTimeoutMs);
        // Its whole length at once, not how far mpv has read.
        QVERIFY2(std::abs(player.duration() - 10) < 0.01, qPrintable(QString::number(player.duration())));
        player.seekTo(1, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.shownPosition() - 1) < 0.15, qPrintable(QString::number(player.shownPosition())));
        player.seekRelative(5, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QCOMPARE(ended.count(), 0);
        QVERIFY2(std::abs(player.shownPosition() - 6) < 0.15,
                 qPrintable(QStringLiteral("at %1 s, %2 s long").arg(player.shownPosition()).arg(player.duration())));
        // The picture shown is the one there: each is filled with its number.
        const QVariant frame = player.getMpvProperty(QStringLiteral("estimated-frame-number"));
        QVERIFY2(std::abs(frame.toLongLong() - 90) <= 1, qPrintable(frame.toString()));
        player.seekRelative(-5, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.shownPosition() - 1) < 0.15, qPrintable(QString::number(player.shownPosition())));
        // Played from near the end, it plays on to its end, once.
        player.seekTo(8.5, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.shownPosition() - 8.5) < 0.15, qPrintable(QString::number(player.shownPosition())));
        QCOMPARE(ended.count(), 0);
        // Where it ended is read as it ends (endOfFile(): position()). A
        // file not held at its end (setHoldAtEnd()) is taken down then, and
        // its place goes with mpv's time (forgetTimeAfterEnd()): read after
        // the end, it was 0 whenever mpv's word that its time had gone came
        // just before its word that the file ended, or right after it,
        // before the read (under load, about 1 run in 40).
        connect(&player, &MpvPlayer::endOfFile, &player, [&] {
            endedAt = player.shownPosition();
            endedLength = player.duration();
        });
        player.play();
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, kTimeoutMs);
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        QVERIFY2(endedAt > 9.8, qPrintable(QString::number(endedAt)));
        QVERIFY2(std::abs(endedLength - 10) < 0.01, qPrintable(QString::number(endedLength)));
    }

    // The footer's layout, as mpv's reader of raw pictures is to read it;
    // none where it is not a Filmstrip, or one that reader can't take.
    void filmstripLayoutIsRead()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("strip.flm"));
        QVERIFY(writeFile(path, filmstrip(8, 6, 24, 10, 2)));
        QVERIFY(localstreams::isFilmstripFileName(path));
        QVERIFY(localstreams::isFilmstripFileName(QStringLiteral("/a/B.FLM")));
        QVERIFY(!localstreams::isFilmstripFileName(QStringLiteral("/a/b.flc")));
        localstreams::Route::RawPictures layout = localstreams::filmstripOf(path);
        QVERIFY(layout.isValid());
        QCOMPARE(layout.width, 8);
        QCOMPARE(layout.height, 6);
        QCOMPARE(layout.rate, 24);
        QCOMPARE(layout.pictureBytes, qint64(8 * (6 + 2) * 4));
        // The route mpv opens it by.
        QCOMPARE(localstreams::routeFor(path).rawPictures.pictureBytes, layout.pictureBytes);
        QVERIFY(localstreams::routeFor(path).url.isEmpty());
        struct Bad {
            const char *why;
            QByteArray bytes;
        };
        QByteArray noTag = filmstrip(8, 8, 15, 10);
        noTag[noTag.size() - 36] = 'X';
        const Bad bad[] = {
            {"no footer", noTag},
            {"another packing", filmstrip(8, 8, 15, 10, 0, 1)},
            {"no pictures a second", filmstrip(8, 8, 0, 10)},
            {"more than 1000 a second", filmstrip(8, 8, 1001, 10)},
            {"wider than 8192", filmstrip(8193, 1, 15, 1)},
            {"more pictures than it holds", filmstrip(8, 8, 15, 10).right(36 + 8 * 8 * 4 * 9)},
            {"shorter than a footer", QByteArray("Rand")},
        };
        for (const Bad &b : bad) {
            QVERIFY2(writeFile(path, b.bytes), b.why);
            QVERIFY2(!localstreams::filmstripOf(path).isValid(), b.why);
            QVERIFY2(!localstreams::routeFor(path).rawPictures.isValid(), b.why);
        }
        QVERIFY(!localstreams::filmstripOf(dir.filePath(QStringLiteral("none.flm"))).isValid());
    }

    // Raw Motion JPEG says no length: its pictures are counted, a picture's
    // thumbnail (in its header, with start markers of its own) not among
    // them. Estimated from a few places in it, the number is near.
    void motionJpegPicturesAreCounted()
    {
        const QByteArray big = picture("jpeg_160x90.mjpeg");
        const QByteArray little = picture("jpeg_64x36.mjpeg");
        QVERIFY(big.startsWith("\xff\xd8\xff") && little.startsWith("\xff\xd8\xff"));
        // An Exif segment holding a JPEG thumbnail, right after the start.
        const QByteArray exif = QByteArray("Exif\0\0", 6) + little;
        QByteArray app1("\xff\xe1", 2);
        app1.append(char((exif.size() + 2) >> 8)).append(char((exif.size() + 2) & 0xFF)).append(exif);
        const QByteArray withThumbnail = big.left(2) + app1 + big.mid(2);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("camera.mjpeg"));
        QVERIFY(writeFile(path, motionJpeg({{big, 400}, {withThumbnail, 100}, {little, 250}})));
        QCOMPARE(medialength::countMotionJpeg(path), std::optional<double>(750));
        const std::optional<double> estimate = medialength::estimateMotionJpeg(path);
        QVERIFY(estimate);
        QVERIFY2(std::abs(*estimate - 750) < 750 * 0.02, qPrintable(QString::number(*estimate)));
        // Asked to stop, it stops.
        QVERIFY(!medialength::countMotionJpeg(path, [] { return false; }));
        QVERIFY(!medialength::estimateMotionJpeg(path, [] { return false; }));
        for (const char *other : {"clip_160x90.mp4", "not_media.txt", "noindex.avi"}) {
            QVERIFY2(!medialength::countMotionJpeg(media(other)), other);
            QVERIFY2(!medialength::estimateMotionJpeg(media(other)), other);
        }
    }

    // A raw Motion JPEG file shows its length from the start (mpv's own
    // grows from 1.4 s as it reads), and a seek, forward, back or past the
    // end, lands on the picture at that time: here 20 s of 160x90 pictures
    // then 10 s of 64x36 ones, 25 a second.
    void rawMotionJpegShowsItsLengthAndSeeks()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("camera.mjpeg"));
        QVERIFY(writeFile(path, motionJpeg({{picture("jpeg_160x90.mjpeg"), 500}, {picture("jpeg_64x36.mjpeg"), 250}})));

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QList<double> lengths;
        connect(&player, &MpvPlayer::durationChanged, this, [&](double s) { lengths << s; });
        QElapsedTimer clock;
        clock.start();
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - 30.0) < 0.001,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        qInfo("length shown %lld ms after load()", clock.elapsed());
        QVERIFY(player.canSeek());
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(160, 90), kTimeoutMs);
        const auto seekTo = [&](double to, double lands, QSize shows) {
            player.seekTo(to, true);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            QVERIFY2(std::abs(player.shownPosition() - lands) < 0.005,
                     qPrintable(QStringLiteral("to %1 s: at %2 s").arg(to).arg(player.shownPosition())));
            QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), shows, kTimeoutMs);
        };
        seekTo(25, 25, QSize(64, 36));
        seekTo(19.96, 19.96, QSize(160, 90));   // the last big picture
        seekTo(20, 20, QSize(64, 36));          // the first small one
        seekTo(5, 5, QSize(160, 90));
        seekTo(29.96, 29.96, QSize(64, 36));    // the last picture
        seekTo(29.6, 29.6, QSize(64, 36));
        QCOMPARE(ended.count(), 0);
        // Not once anything but nothing (until counted) or the length.
        for (const double s : lengths)
            QVERIFY2(s == 0 || std::abs(s - 30.0) < 0.001, qPrintable(QString::number(s)));
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(ended.count() > 0, kTimeoutMs);
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        // A seek past the end, paused, shows the last picture (or ends the
        // file there, as at the end of any file); played, it ends.
        loaded.clear();
        ended.clear();
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        // Counted, not mpv's own length: until its format is known, that is
        // how far mpv has read (1 s or so), and a seek stops there.
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - 30.0) < 0.001,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        player.seekTo(45, true);
        QTRY_VERIFY2_WITH_TIMEOUT(ended.count() > 0
                                      || (!player.isSeeking() && std::abs(player.shownPosition() - 29.96) < 0.005),
                                  qPrintable(QString::number(player.shownPosition())), kTimeoutMs);
        QVERIFY2(std::abs(player.duration() - 30.0) < 0.001, qPrintable(QString::number(player.duration())));
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(ended.count() > 0, kTimeoutMs);
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
    }

    // A seek asked for as a raw Motion JPEG file opens, before mpv has shown
    // its first picture (the way back after Undo seeks then; on a busy
    // computer, so can a key pressed at once), goes once it has. FFmpeg's
    // decoder takes a first picture well under the file's first in height
    // for one field of interlaced video: in a file of 160x90 then 64x36
    // pictures, a seek among the small ones then showed them at 64x72, with
    // every other one failing ("No JPEG data found in image"), and a seek to
    // the last one ended the file with an error. mpv itself waits for a
    // first picture only within 0.3 s of its last seek, so the file opens a
    // second time, later than that; and mpv reads all of it before it plays
    // (cache, demuxer-cache-wait), so the seek is asked for well before the
    // first picture each time.
    void rawMotionJpegSeekBeforeTheFirstPicture()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("camera.mjpeg"));
        // 1 s of 160x90 pictures, then 600 s of 64x36 ones (7.5 MB).
        QVERIFY(writeFile(path, motionJpeg({{picture("jpeg_160x90.mjpeg"), 25},
                                            {picture("jpeg_64x36.mjpeg"), 15000}})));

        for (const double to : {300.0, 700.0}) {   // among the small pictures; past the end
            MpvPlayer player(MpvPlayer::Mode::Headless);
            showLog(player);
            player.setMpvProperty(QStringLiteral("cache"), QStringLiteral("yes"));
            player.setMpvProperty(QStringLiteral("demuxer-cache-wait"), true);
            int failed = 0;
            connect(&player, &MpvPlayer::logMessage, this, [&](const QString &, const QString &text) {
                if (text.contains(QLatin1String("No JPEG data found")))
                    ++failed;
            });
            QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
            QSignalSpy ended(&player, &MpvPlayer::endOfFile);
            player.pause();
            player.load(path);
            QVERIFY(loaded.wait(kTimeoutMs));
            QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(160, 90), kTimeoutMs);
            QTest::qWait(400);

            // Opened again, with a seek at once, as MainWindow::onFileLoaded() does.
            QList<double> restartsAt;   // where the picture is at each playback-restart
            connect(&player, &MpvPlayer::playbackRestarted, this, [&] { restartsAt << player.shownPosition(); });
            bool asked = false;
            connect(&player, &MpvPlayer::fileLoaded, this, [&] {
                player.seekTo(to, true);
                asked = true;
            });
            loaded.clear();
            player.load(path);
            QVERIFY(loaded.wait(kTimeoutMs));
            QVERIFY(asked);
            ended.clear();   // the first time's (stopped)
            QTRY_VERIFY_WITH_TIMEOUT(!ended.isEmpty() || (!restartsAt.isEmpty() && !player.isSeeking()), kTimeoutMs);
            QVERIFY2(!restartsAt.isEmpty() && restartsAt.first() < 0.05,
                     qPrintable(QStringLiteral("to %1 s: mpv seeked before it showed the first picture (at %2 s)")
                                    .arg(to)
                                    .arg(restartsAt.isEmpty() ? -1 : restartsAt.first())));
            if (to < 600) {
                QVERIFY2(std::abs(player.shownPosition() - to) < 0.005,
                         qPrintable(QStringLiteral("to %1 s: at %2 s").arg(to).arg(player.shownPosition())));
                QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(64, 36), kTimeoutMs);
                QCOMPARE(ended.count(), 0);
            } else {
                // The last picture shows, or the file ends there (as at the end of any file).
                QVERIFY2(!ended.isEmpty() || std::abs(player.shownPosition() - 600.96) < 0.005,
                         qPrintable(QStringLiteral("to %1 s: at %2 s").arg(to).arg(player.shownPosition())));
                player.play();
                QTRY_VERIFY_WITH_TIMEOUT(!ended.isEmpty(), kTimeoutMs);
                QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
            }
            QVERIFY2(failed == 0, qPrintable(QStringLiteral("to %1 s: %2 pictures failed").arg(to).arg(failed)));
        }
    }

    // The wait for a raw Motion JPEG file's first picture has a limit: a
    // picture that never comes (a stalled network drive or disk) doesn't
    // keep a seek held, nor the seeks after it. Here mpv's playback-restarts
    // are held back, unread, so its first picture never seems to come: a
    // seek asked for as the file opens waits a while, then goes to mpv
    // anyway, as in any other file, and lands.
    // - The limit counts afresh in each file: the file opened again while a
    //   seek waits gives its own seek the whole wait.
    // - It counts from the first seek that waits, not from each: seeks
    //   asked for every 250 ms meanwhile (a key held down) don't put it
    //   off, and the newest is the one that goes. It goes within 6 s.
    // - Once it has gone, the wait is over in that file: the next seek goes
    //   at once, the first picture still unseen.
    // - The restarts read after the limit, late (the first picture's, then
    //   the seek's own), do no harm: the seek ends where it was asked to,
    //   and the next one is made at once. The first picture's, read just
    //   after the limit sent the seek and before mpv took it, doesn't end
    //   the seek (onSeekDone()).
    void rawMotionJpegSeekWaitForTheFirstPictureEnds()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("camera.mjpeg"));
        // 1 s of 160x90 pictures, then 600 s of 64x36 ones.
        QVERIFY(writeFile(path, motionJpeg({{picture("jpeg_160x90.mjpeg"), 25},
                                            {picture("jpeg_64x36.mjpeg"), 15000}})));
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        int failed = 0;
        connect(&player, &MpvPlayer::logMessage, this, [&](const QString &, const QString &text) {
            if (text.contains(QLatin1String("No JPEG data found")))
                ++failed;
        });
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
        // A seek as each file loads, as MainWindow::onFileLoaded() makes.
        double to = 200;
        QElapsedTimer asked;
        connect(&player, &MpvPlayer::fileLoaded, this, [&] {
            player.seekTo(to, true);
            asked.start();
        });
        const auto mpvAt = [&] { return player.getMpvProperty(QStringLiteral("time-pos")).toDouble(); };
        const auto waits = [&] { return player.isSeeking() && player.position() == to && mpvAt() < 1.0; };
        const auto why = [&] {
            return QStringLiteral("%1 ms after the first seek in the file, to %2 s now: mpv at %3 s, the player at "
                                  "%4 s%5")
                .arg(asked.elapsed())
                .arg(to)
                .arg(mpvAt())
                .arg(player.position())
                .arg(player.isSeeking() ? QStringLiteral(", seeking") : QString());
        };
        // The limit is 5 s. The timer may fire up to 5% early
        // (Qt::CoarseTimer); and a busy computer may take a while to see
        // the seek in mpv (well under 0.5 s, seen at nice 19 beside a CPU
        // load). Measured to the first look at mpv after it moved.
        constexpr qint64 kGoesFromMs = 4500;
        constexpr qint64 kGoesByMs = 6000;
        // Let mpv start (it does once the player has read its reports).
        QTest::qWait(50);
        player.holdPlaybackRestartsForTests(true);
        const auto unhold = qScopeGuard([&] { player.holdPlaybackRestartsForTests(false); });
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        // mpv shows the first picture and stays at the start, its restart
        // unread: the seek waits, well within the limit.
        QTest::qWait(3000);
        QVERIFY2(waits(), qPrintable(why()));
        const qint64 firstAsked = asked.elapsed();

        // Opened again: this file's seek waits for its own first picture,
        // also past the end of the last file's limit (6 s from its seek),
        // while a seek is asked for every 250 ms. Then it goes, the newest.
        to = 300;
        loaded.clear();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        const qint64 pastLastLimit = 6000 - firstAsked;   // from this file's first seek
        bool checkedPastLastLimit = false;
        qint64 wentAfter = -1;
        qint64 lastAsked = 0;
        int seeks = 1;
        while (asked.elapsed() < kGoesByMs) {
            QTest::qWait(20);
            if (mpvAt() > 1.0) {
                wentAfter = asked.elapsed();
                break;
            }
            if (!checkedPastLastLimit && asked.elapsed() >= pastLastLimit) {
                QVERIFY2(waits(), qPrintable(QStringLiteral("past the last file's limit: ") + why()));
                checkedPastLastLimit = true;
            }
            if (asked.elapsed() - lastAsked >= 250) {
                lastAsked = asked.elapsed();
                to += 1;
                player.seekTo(to, true);
                ++seeks;
            }
        }
        qInfo("the seek went %lld ms after the first of %d seeks", wentAfter, seeks);
        QVERIFY2(wentAfter >= 0, qPrintable(QStringLiteral("still held: ") + why()));
        QVERIFY2(checkedPastLastLimit, qPrintable(QStringLiteral("went before the last file's limit was past: ") + why()));
        QVERIFY2(wentAfter >= kGoesFromMs, qPrintable(why()));
        QVERIFY2(seeks >= 15, qPrintable(QString::number(seeks)));   // a burst, all through the wait
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(mpvAt() - to) < 0.005, qPrintable(why()), kTimeoutMs);
        QCOMPARE(restarted.count(), 0);

        // Nothing waits any more in this file, its first picture still
        // unseen: a seek goes at once, as in any other file.
        to = 250;
        QElapsedTimer next;
        next.start();
        player.seekTo(to, true);
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(mpvAt() - to) < 0.005,
                                  qPrintable(QStringLiteral("the seek after the limit, %1 ms on: ")
                                                 .arg(next.elapsed())
                                             + why()),
                                  2000);
        qInfo("the seek after the limit went in %lld ms", next.elapsed());
        QCOMPARE(restarted.count(), 0);

        // The late restarts, read now.
        player.holdPlaybackRestartsForTests(false);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY(restarted.count() >= 1);
        QVERIFY2(std::abs(player.shownPosition() - 250) < 0.005,
                 qPrintable(QStringLiteral("at %1 s").arg(player.shownPosition())));
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(64, 36), kTimeoutMs);
        // Seeking works as in any other file: a seek goes at once, and lands.
        to = 100;
        player.seekTo(to, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.shownPosition() - 100) < 0.005,
                 qPrintable(QStringLiteral("at %1 s").arg(player.shownPosition())));
        QCOMPARE(ended.count(), 1);   // the first time's (stopped)

        // Opened a third time, the first picture's restart read just after
        // the limit has sent the seek (in the player's own call, so before
        // mpv can have taken it): it isn't the seek's, so it doesn't end
        // the seek, which runs on and lands with its own.
        player.holdPlaybackRestartsForTests(true);
        to = 400;
        bool atSend = false;
        int lateRestarts = -1;
        bool seekingAfter = false;
        const QMetaObject::Connection readLate =
            connect(&player, &MpvPlayer::positionChanged, this, [&] {
                // While the seek waits, nothing but a seek tells a position;
                // the test makes none here, so this is the limit's.
                if (!atSend || !player.isSeeking() || asked.elapsed() < kGoesFromMs)
                    return;
                atSend = false;
                const int before = restarted.count();
                player.holdPlaybackRestartsForTests(false);
                lateRestarts = restarted.count() - before;
                seekingAfter = player.isSeeking();
            });
        const auto noReadLate = qScopeGuard([&] { disconnect(readLate); });
        loaded.clear();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        atSend = true;
        QTRY_VERIFY2_WITH_TIMEOUT(lateRestarts >= 0, qPrintable(why()), int(kGoesByMs));
        QVERIFY2(lateRestarts >= 1, qPrintable(QString::number(lateRestarts)));   // the first picture's
        QVERIFY2(seekingAfter, qPrintable(QStringLiteral("the first picture's late restart ended the seek mpv "
                                                         "hadn't taken yet: ")
                                          + why()));
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.shownPosition() - 400) < 0.005,
                 qPrintable(QStringLiteral("at %1 s").arg(player.shownPosition())));
        QVERIFY2(std::abs(mpvAt() - 400) < 0.005, qPrintable(why()));
        QCOMPARE(ended.count(), 2);   // and the second time's
        QVERIFY2(failed == 0, qPrintable(QStringLiteral("%1 pictures failed").arg(failed)));
    }

    // Closed while it still counts a big raw Motion JPEG file's pictures
    // (on a slow drive, seconds or more), the player stops the count: the
    // app's exit waits for it otherwise, as QCoreApplication waits for the
    // global thread pool. A pause at each picture stands in for the slow
    // drive: counted to the end, this file takes 15 s.
    void motionJpegCountStopsWithThePlayer()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("camera.mjpeg"));
        QVERIFY(writeFile(path, motionJpeg({{picture("jpeg_160x90.mjpeg"), 750}})));
        medialength::setScanPauseForTests(20000);
        // Also on a failure: a count left running then ends at once.
        const auto unpause = qScopeGuard([] { medialength::setScanPauseForTests(0); });
        QElapsedTimer clock;
        {
            MpvPlayer player(MpvPlayer::Mode::Headless);
            showLog(player);
            player.setMotionJpegCounting(0, true);   // estimated first, then counted
            QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
            player.pause();
            player.load(path);
            QVERIFY(loaded.wait(kTimeoutMs));
            // The estimate (30 s) is told just before the count starts.
            QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - 30.0) < 1.0,
                                      qPrintable(QString::number(player.duration())), kTimeoutMs);
            QTest::qWait(300);   // counting now: 15 of its 750 pictures
            QVERIFY(QThreadPool::globalInstance()->activeThreadCount() > 0);
            clock.start();
        }
        QVERIFY(QThreadPool::globalInstance()->waitForDone(5000));
        qInfo("the count stopped %lld ms after the player was closed", clock.elapsed());
        QVERIFY2(clock.elapsed() < 2000, qPrintable(QString::number(clock.elapsed())));
    }

    void aPipeNamedLikeASongIsNotCounted()
    {
        // A pipe named like a song (a program's output, say) plays, and its
        // length isn't counted: the count would open the pipe once its
        // writer is gone, and wait there for ever, on the thread pool that
        // quitting waits for.
#ifdef Q_OS_WIN
        QSKIP("Windows has no pipes among the files");
#else
        // A write after the player has let the pipe go (a failed test) is
        // an error for the writer, not a signal that ends the whole program.
        const auto oldSigpipe = ::signal(SIGPIPE, SIG_IGN);
        const auto restoreSigpipe = qScopeGuard([oldSigpipe] { ::signal(SIGPIPE, oldSigpipe); });
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray pipe = QFile::encodeName(dir.filePath(QStringLiteral("song.mp3")));
        QVERIFY(::mkfifo(pipe.constData(), 0600) == 0);
        QFile song(media("tone.mp3"));
        QVERIFY(song.open(QIODevice::ReadOnly));
        const QByteArray bytes = song.readAll();
        // A reader that a failed test leaves waiting in open() gets a
        // writer, then the pipe's end: the program can end.
        const auto letGo = qScopeGuard([&pipe] {
            const int fd = ::open(pipe.constData(), O_WRONLY | O_NONBLOCK);
            if (fd >= 0)
                ::close(fd);
        });
        // The song is written into the pipe as soon as mpv opens it (it
        // fits in the pipe at once), then the pipe is closed.
        std::atomic<bool> written{false};
        std::thread writer([&pipe, &bytes, &written] {
            QElapsedTimer waited;
            waited.start();
            int fd = -1;
            while (fd < 0 && waited.elapsed() < kTimeoutMs) {
                fd = ::open(pipe.constData(), O_WRONLY | O_NONBLOCK);   // no reader yet: fails
                if (fd < 0)
                    QThread::msleep(10);
            }
            if (fd < 0)
                return;
            ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) & ~O_NONBLOCK);
            // In pieces, as a program writes its output. On macOS one write
            // larger than a pipe's 8 KB buffer never wakes a reader waiting
            // in poll(), as mpv does: both would wait for ever.
            constexpr qsizetype kPiece = 4096;
            for (qsizetype done = 0; done < bytes.size();) {
                const ssize_t n = ::write(fd, bytes.constData() + done, size_t(qMin(kPiece, bytes.size() - done)));
                if (n <= 0)
                    break;
                done += n;
            }
            ::close(fd);
            written = true;
        });
        const auto join = qScopeGuard([&writer] { writer.join(); });
        {
            MpvPlayer player(MpvPlayer::Mode::Headless);
            showLog(player);
            QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
            player.load(QString::fromLocal8Bit(pipe));
            QVERIFY(loaded.wait(kTimeoutMs));
            QTRY_VERIFY_WITH_TIMEOUT(written.load(), kTimeoutMs);
            QTest::qWait(500);   // a count would have opened the pipe by now
        }
        QElapsedTimer clock;
        clock.start();
        QVERIFY2(QThreadPool::globalInstance()->waitForDone(5000), "the count waits on the pipe");
        qInfo("the pool was done %lld ms after the player was closed", clock.elapsed());
#endif
    }

    // The same for the player's other counts of a file's length, each of
    // which reads about the whole file (on a slow drive, seconds or more):
    // an MP3's frames, an AVI's chunks, a RealAudio 14.4 file's packets,
    // raw video's start codes, pictures and OBUs. Closed while one still counts, the
    // player stops it, so the app's exit doesn't wait. A pause at each step
    // stands in for the slow drive: counted to the end, each of these files
    // takes 4-12 s.
    void lengthScanStopsWithThePlayer_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<QString>("format");
        QTest::newRow("MP3 frames") << QStringLiteral("vbr_noxing.mp3") << QStringLiteral("mp3");   // 462
        QTest::newRow("AVI chunks") << QStringLiteral("noindex.avi") << QStringLiteral("avi");      // 596
        QTest::newRow("RealAudio 14.4 packets") << QStringLiteral("tone_steps_ra144_piped.rm")
                                                << QStringLiteral("rm");                          // 400
        QTest::newRow("MPEG-2 video start codes") << QStringLiteral("mpeg2_160x90_1s.m2v")
                                                  << QStringLiteral("mpegvideo");                 // 203
        QTest::newRow("MPEG-4 video start codes") << QStringLiteral("mpeg4_160x90_10s.m4v")
                                                  << QStringLiteral("m4v");                       // 102
        QTest::newRow("H.261 pictures") << QStringLiteral("h261_176x144_3s.h261") << QStringLiteral("h261");   // 90
        QTest::newRow("H.263 pictures") << QStringLiteral("h263p_128x96_15fps_3s.h263")
                                        << QStringLiteral("h263");                                // 45
        QTest::newRow("AV1 OBUs") << QStringLiteral("av1_64x36_3s.obu") << QStringLiteral("obu");
    }

    void lengthScanStopsWithThePlayer()
    {
        QFETCH(QString, file);
        QFETCH(QString, format);
        medialength::setScanPauseForTests(20000);
        // Also on a failure: a count left running then ends at once.
        const auto unpause = qScopeGuard([] { medialength::setScanPauseForTests(0); });
        QVERIFY(QThreadPool::globalInstance()->waitForDone(5000));   // none left from before
        QElapsedTimer clock;
        {
            MpvPlayer player(MpvPlayer::Mode::Headless);
            showLog(player);
            QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
            player.pause();
            player.load(media(file.toUtf8().constData()));
            QVERIFY(loaded.wait(kTimeoutMs));
            QTRY_COMPARE_WITH_TIMEOUT(player.getMpvProperty(QStringLiteral("file-format")).toString(), format,
                                      kTimeoutMs);
            // The count starts once the player has read mpv's answers on the
            // file (its format last), on a busy computer some time after.
            QTRY_VERIFY_WITH_TIMEOUT(QThreadPool::globalInstance()->activeThreadCount() > 0, kTimeoutMs);
            QTest::qWait(300);   // counting now: 15 of its steps
            QVERIFY(QThreadPool::globalInstance()->activeThreadCount() > 0);
            clock.start();
        }
        QVERIFY(QThreadPool::globalInstance()->waitForDone(5000));
        qInfo("the count stopped %lld ms after the player was closed", clock.elapsed());
        QVERIFY2(clock.elapsed() < 500, qPrintable(QString::number(clock.elapsed())));
    }

    // A .mjpeg/.mjpg file shows no length from the moment it starts until
    // its pictures are counted: mpv's own is how far it has read (a second
    // or so). Here mpv has read that far, and knows such a length, before
    // the player reads its first report of the file: the length the player
    // asks for as the file loads (before its format, whose answer comes
    // after) is that one, and must not be shown. (On a busy computer, and
    // with mpv 0.42 now and then on any, mpv's reports come so late.)
    void motionJpegShowsNoLengthBeforeItsFormat()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("camera.mjpeg"));
        QVERIFY(writeFile(path, motionJpeg({{picture("jpeg_160x90.mjpeg"), 750}})));
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QList<double> lengths;
        connect(&player, &MpvPlayer::durationChanged, this, [&](double s) { lengths.append(s); });
        player.pause();
        QTest::qWait(50);   // mpv plays only once the player has read its reports once
        player.load(path);
        // Not reading the player's reports meanwhile: mpv plays the file,
        // and has read some of it.
        QVERIFY(holdmpv::untilPlaying(player, path));
        QElapsedTimer clock;
        clock.start();
        double read = 0;
        while (clock.elapsed() < kTimeoutMs && !(read > 0))
            read = player.getMpvProperty(QStringLiteral("duration")).toDouble();
        QVERIFY2(read > 0 && read < 29, qPrintable(QString::number(read)));
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - 30.0) < 0.001,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        for (const double s : lengths)
            QVERIFY2(s == 0 || std::abs(s - 30.0) < 0.001, qPrintable(QString::number(s)));
    }

    // A big raw Motion JPEG file shows an estimated length at once, then the
    // counted one. Until it is counted, an estimate that is off stays
    // honest: one too short grows as a seek or playback passes it, and in
    // one too long the file plays to its end and ends. The player is told
    // here to estimate these small files, and after the first not to count.
    void rawMotionJpegEstimateIsPutRight()
    {
        const QByteArray big = picture("jpeg_160x90.mjpeg");
        const QByteArray little = picture("jpeg_64x36.mjpeg");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        // 30 s whose estimate is too long: small pictures in bursts.
        const QString longer = dir.filePath(QStringLiteral("long.mjpeg"));
        QVERIFY(writeFile(longer, (big.repeated(50) + little.repeated(50)).repeated(7) + big.repeated(50)));
        QCOMPARE(medialength::countMotionJpeg(longer), std::optional<double>(750));
        const double longEstimate = medialength::estimateMotionJpeg(longer).value_or(0) / 25;
        QVERIFY2(longEstimate > 31, qPrintable(QString::number(longEstimate)));

        // 235.5 s whose estimate is far too short: from each place looked
        // at, the next pictures are big ones with a comment of 20 KB, and
        // the 21 small ones after them are never looked at.
        const QByteArray comment = QByteArray("\xff\xfe\x4e\x22", 4) + QByteArray(0x4e22 - 2, 'x');
        const QByteArray fat = big.left(2) + comment + big.mid(2);
        const QByteArray period = little + fat + fat + little.repeated(20);
        const QString shorter = dir.filePath(QStringLiteral("short.mjpeg"));
        QVERIFY(writeFile(shorter, period.repeated(256)));
        QCOMPARE(medialength::countMotionJpeg(shorter), std::optional<double>(256 * 23));
        const double shortEstimate = medialength::estimateMotionJpeg(shorter).value_or(0) / 25;
        QVERIFY2(shortEstimate > 0 && shortEstimate < 100, qPrintable(QString::number(shortEstimate)));

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QList<double> lengths;
        connect(&player, &MpvPlayer::durationChanged, this, [&](double s) { lengths << s; });

        // Estimated, then counted.
        player.setMotionJpegCounting(0, true);
        player.pause();
        player.load(shorter);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - 235.52) < 0.001,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        QVERIFY2(std::any_of(lengths.cbegin(), lengths.cend(),
                             [&](double s) { return std::abs(s - shortEstimate) < 0.001; }),
                 "the estimate came first");

        // Too long, estimated alone: it seeks, and plays to its end.
        player.setMotionJpegCounting(0, false);
        loaded.clear();
        player.load(longer);
        QVERIFY(loaded.wait(kTimeoutMs));
        ended.clear();   // the file before
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - longEstimate) < 0.001,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        QVERIFY(player.canSeek());
        player.seekTo(10, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.shownPosition() - 10) < 0.005, qPrintable(QString::number(player.shownPosition())));
        player.seekTo(29, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.shownPosition() - 29) < 0.005, qPrintable(QString::number(player.shownPosition())));
        QCOMPARE(ended.count(), 0);
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(ended.count() > 0, kTimeoutMs);
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);

        // Far too short, estimated alone: a seek past the estimate lands,
        // and the length grows past it, and with playback.
        loaded.clear();
        player.pause();
        player.load(shorter);
        QVERIFY(loaded.wait(kTimeoutMs));
        ended.clear();
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - shortEstimate) < 0.001,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        player.seekTo(150, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.shownPosition() - 150) < 0.005, qPrintable(QString::number(player.shownPosition())));
        QTRY_VERIFY2_WITH_TIMEOUT(player.duration() > 150, qPrintable(QString::number(player.duration())), kTimeoutMs);
        player.seekTo(235, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.shownPosition() - 235) < 0.005, qPrintable(QString::number(player.shownPosition())));
        QTRY_VERIFY2_WITH_TIMEOUT(player.duration() > 235, qPrintable(QString::number(player.duration())), kTimeoutMs);
        QCOMPARE(ended.count(), 0);
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(ended.count() > 0, kTimeoutMs);
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        QVERIFY2(std::abs(player.duration() - 235.52) < 0.05 || player.duration() == 0,
                 qPrintable(QString::number(player.duration())));

        // Playback alone puts a short estimate right too: with mpv's
        // reports of its length (how far it has read) stopped here.
        QCOMPARE(mpv_unobserve_property(player.handle(), MpvPlayer::kLengthReportId), 1);
        loaded.clear();
        player.pause();
        player.load(shorter);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - shortEstimate) < 0.001,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        player.seekTo(150, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.shownPosition() - 150) < 0.005, qPrintable(QString::number(player.shownPosition())));
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(player.position() > 150.5, kTimeoutMs);
        QVERIFY2(player.duration() >= player.position() - 0.05,
                 qPrintable(QStringLiteral("%1 s at %2 s").arg(player.duration()).arg(player.position())));
        player.stop();
    }

    // A raw Motion JPEG file a camera is still writing: the length counted
    // when it opened grows as mpv reads on, and a seek goes past it.
    void rawMotionJpegStillBeingWrittenGrows()
    {
        const QByteArray big = picture("jpeg_160x90.mjpeg");
        const QByteArray little = picture("jpeg_64x36.mjpeg");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("camera.mjpeg"));
        QVERIFY(writeFile(path, big.repeated(250)));   // 10 s so far

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - 10.0) < 0.001,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        {
            QFile f(path);
            QVERIFY(f.open(QIODevice::Append));
            const QByteArray more = little.repeated(250);   // 10 s more
            QCOMPARE(f.write(more), more.size());
        }
        player.seekTo(9.5, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(player.position() > 10.5, kTimeoutMs);
        QTRY_VERIFY2_WITH_TIMEOUT(player.duration() > player.position(),
                                  qPrintable(QStringLiteral("%1 s at %2 s").arg(player.duration()).arg(player.position())),
                                  kTimeoutMs);
        QCOMPARE(player.videoSize(), QSize(64, 36));
        // A seek past the length counted at the start, within what mpv
        // has read since, lands.
        player.pause();
        player.seekTo(10.4, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.shownPosition() - 10.4) < 0.005, qPrintable(QString::number(player.shownPosition())));
        QCOMPARE(ended.count(), 0);
        player.stop();
    }

    // A raw Motion JPEG file that a camera still writes grows while its
    // pictures are counted, or their number estimated: what was written
    // after the file was opened isn't looked at (mpv's length grows past
    // the count as it reads on: rawMotionJpegStillBeingWrittenGrows()).
    // The count used to search up to the file's new size, past the part of
    // it that it had mapped, and the app crashed (SIGSEGV) now and then
    // when it opened a file still being written. Here 4 MB is written the
    // moment the count opens a 650 KB file.
    void motionJpegCountOfAFileStillBeingWritten()
    {
        const QByteArray big = picture("jpeg_160x90.mjpeg");
        const QByteArray little = picture("jpeg_64x36.mjpeg");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("camera.mjpeg"));
        QVERIFY(writeFile(path, big.repeated(250)));
        {
            GrowWhenOpened grow(path, little.repeated(8000));
            QCOMPARE(medialength::countMotionJpeg(path), std::optional<double>(250));
            QCOMPARE(grow.times(), 1);
        }
        QVERIFY(writeFile(path, big.repeated(250)));
        {
            GrowWhenOpened grow(path, little.repeated(8000));
            const std::optional<double> estimate = medialength::estimateMotionJpeg(path);
            QCOMPARE(grow.times(), 1);
            QVERIFY(estimate);
            QVERIFY2(std::abs(*estimate - 250) < 250 * 0.02, qPrintable(QString::number(*estimate)));
        }
    }

    // A file cut shorter while its length is counted (a camera that starts
    // its recording again under the same name, a smaller file copied over
    // it): the count gives nothing, as what it counted is no count of the
    // file there is now, and the app goes on. The counts used to map the
    // file, and the first page they looked at that it no longer held crashed
    // the app (SIGBUS on Linux and macOS). Each file is cut to 4 KB the moment
    // its count has opened it and taken its size.
    void lengthCountOfAFileCutShorter()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        constexpr qint64 kCutTo = 4096;

        const QString camera = dir.filePath(QStringLiteral("camera.mjpeg"));
        const QByteArray pictures = picture("jpeg_160x90.mjpeg").repeated(250);   // about 650 KB
        QVERIFY(writeFile(camera, pictures));
        {
            CutWhenOpened cut(camera, kCutTo);
            QCOMPARE(medialength::countMotionJpeg(camera), std::optional<double>());
            QCOMPARE(cut.times(), 1);
            QCOMPARE(QFileInfo(camera).size(), kCutTo);
        }
        QVERIFY(writeFile(camera, pictures));
        {
            CutWhenOpened cut(camera, kCutTo);
            QCOMPARE(medialength::estimateMotionJpeg(camera), std::optional<double>());
            QCOMPARE(cut.times(), 1);
        }
        // Counted again, the file as it is now: what 4 KB hold.
        QVERIFY(medialength::countMotionJpeg(camera));

        // Cut in bytes that the estimate never reads (it looks at a few
        // places only): the count of a file there no longer is is caught
        // at the end, too.
        const QByteArray many = picture("jpeg_160x90.mjpeg").repeated(26000);   // about 68 MB
        QVERIFY(writeFile(camera, many));
        {
            CutWhenOpened cut(camera, many.size() - 64 * 1024);
            QCOMPARE(medialength::estimateMotionJpeg(camera), std::optional<double>());
            QCOMPARE(cut.times(), 1);
        }
        QVERIFY(medialength::estimateMotionJpeg(camera));

        const QString song = dir.filePath(QStringLiteral("song.mp3"));
        QVERIFY(QFile::copy(media("vbr_noxing.mp3"), song));
        QVERIFY(QFileInfo(song).size() > 4 * kCutTo);
        {
            CutWhenOpened cut(song, kCutTo);
            QCOMPARE(medialength::scanMpegAudio(song), std::optional<double>());
            QCOMPARE(cut.times(), 1);
        }

        const QString capture = dir.filePath(QStringLiteral("capture.avi"));
        QVERIFY(QFile::copy(media("noindex.avi"), capture));
        QVERIFY(QFileInfo(capture).size() > 4 * kCutTo);
        {
            CutWhenOpened cut(capture, kCutTo);
            QCOMPARE(medialength::scanAvi(capture), std::optional<double>());
            QCOMPARE(cut.times(), 1);
        }
    }

    // The same in the player, whose count runs on a thread of its own: the
    // camera file it plays is cut to 4 KB the moment the count opens it.
    // The player goes on, and closes.
    void motionJpegCutShorterAsItIsCountedPlayerGoesOn()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("camera.mjpeg"));
        QVERIFY(writeFile(path, picture("jpeg_160x90.mjpeg").repeated(250)));   // 10 s
        CutWhenOpened cut(path, 4096);

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_COMPARE_WITH_TIMEOUT(cut.times(), 1, kTimeoutMs);
        QTest::qWait(500);   // the count reads on, or not, on its own thread
        player.play();
        QTest::qWait(200);
        player.stop();
    }

    // The same in the player, whose count runs on a thread of its own: the
    // file it plays grows by 320 s the moment the count opens it. The count
    // says what the file held then (10 s), and the file plays on past it.
    void motionJpegWrittenOnAsItIsCountedPlaysOn()
    {
        const QByteArray big = picture("jpeg_160x90.mjpeg");
        const QByteArray little = picture("jpeg_64x36.mjpeg");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("camera.mjpeg"));
        QVERIFY(writeFile(path, big.repeated(250)));   // 10 s so far
        GrowWhenOpened grow(path, little.repeated(8000));

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QList<double> lengths;
        connect(&player, &MpvPlayer::durationChanged, this, [&](double s) { lengths << s; });
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY2_WITH_TIMEOUT(std::any_of(lengths.cbegin(), lengths.cend(),
                                              [](double s) { return std::abs(s - 10.0) < 0.001; }),
                                  "the count of what the file held when it was opened", kTimeoutMs);
        QCOMPARE(grow.times(), 1);
        player.seekTo(9.5, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(player.position() > 10.5, kTimeoutMs);
        QTRY_VERIFY2_WITH_TIMEOUT(player.duration() > player.position(),
                                  qPrintable(QStringLiteral("%1 s at %2 s").arg(player.duration()).arg(player.position())),
                                  kTimeoutMs);
        QCOMPARE(player.videoSize(), QSize(64, 36));
        QCOMPARE(ended.count(), 0);
        player.stop();
    }

    // A stretch with no picture in it (zeros left on a damaged card) is
    // searched a part at a time, asking to go on between: the app's exit
    // waits for the count otherwise, on a slow drive for as long as the
    // stretch takes to read. A picture whose start lies across the edge of
    // two parts is counted, once.
    void motionJpegCountAsksAcrossAStretchWithNoPictures()
    {
        const QByteArray big = picture("jpeg_160x90.mjpeg");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("camera.mjpeg"));
        QVERIFY(writeFile(path, big + QByteArray(32 * 1024 * 1024, '\0') + big));
        int asked = 0;
        QCOMPARE(medialength::countMotionJpeg(path, [&] { return ++asked > 0; }), std::optional<double>(2));
        // 2 pictures, 15 edges of 2 MB parts
        QVERIFY2(asked >= 2 + 32 * 1024 * 1024 / medialength::kMotionJpegSearchPart - 1,
                 qPrintable(QString::number(asked)));
        asked = 0;
        QVERIFY(!medialength::countMotionJpeg(path, [&] { return ++asked < 2; }));
        QCOMPARE(asked, 2);   // the first picture, then the first edge

        // The search starts past the first picture's header (its scan's).
        const int scan = big.indexOf("\xff\xda");
        QVERIFY(scan > 0);
        const int from = scan + 2 + ((quint8(big[scan + 2]) << 8) | quint8(big[scan + 3]));
        constexpr int kPart = int(medialength::kMotionJpegSearchPart);
        for (const int d : {-4, -3, -2, -1, 0, 1}) {
            QVERIFY(writeFile(path, big + QByteArray(from + kPart + d - big.size(), '\0') + big + big));
            QCOMPARE(medialength::countMotionJpeg(path, [] { return true; }), std::optional<double>(3));
        }
    }

    // The estimate of a big file's pictures looks up to 16 MB on from each
    // of its 256 places for a picture: across damage, in parts, asking to
    // go on between, as the count does.
    void motionJpegEstimateAsksAcrossAStretchWithNoPictures()
    {
        const QByteArray big = picture("jpeg_160x90.mjpeg");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("camera.mjpeg"));
        // 24 MB of zeros, then 24 MB of pictures
        const QByteArray pictures = big.repeated(24 * 1024 * 1024 / big.size());
        QVERIFY(writeFile(path, big + QByteArray(24 * 1024 * 1024, '\0') + pictures));
        int asked = 0;
        const std::optional<double> estimate
            = medialength::estimateMotionJpeg(path, [&] { return ++asked > 0; });
        QVERIFY(estimate);   // (all bytes taken for pictures': twice their number)
        // 256 places; each of the ~128 in the zeros asks at every 2 MB it
        // searches (up to 7 more), so hundreds more
        QVERIFY2(asked > 256 + 128, qPrintable(QString::number(asked)));
        asked = 0;
        QVERIFY(!medialength::estimateMotionJpeg(path, [&] { return ++asked < 4; }));
        QCOMPARE(asked, 4);
    }

    // A file named .mjpeg that isn't raw Motion JPEG (here an AVI) keeps
    // FFmpeg's own guess, and other names aren't looked into.
    void motionJpegNameAloneChangesNothing()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString avi = dir.filePath(QStringLiteral("camera.mjpeg"));
        QVERIFY(QFile::copy(media("noindex.avi"), avi));
        QVERIFY(localstreams::isMotionJpegFileName(avi));
        QVERIFY(!localstreams::isRawMotionJpeg(avi));
        QVERIFY(localstreams::routeFor(avi).lavfFormat.isEmpty());
        const QString jpg = dir.filePath(QStringLiteral("picture.jpg"));
        QVERIFY(QFile::copy(media("jpeg_160x90.mjpeg"), jpg));
        QVERIFY(!localstreams::isMotionJpegFileName(jpg));
        QVERIFY(localstreams::routeFor(jpg).lavfFormat.isEmpty());
        QVERIFY(!localstreams::isRawMotionJpeg(dir.filePath(QStringLiteral("missing.mjpeg"))));

        // Played, each has its own length: the AVI's counted frames, an
        // MP4 named .mjpg its header's.
        const QString mp4 = dir.filePath(QStringLiteral("clip.mjpg"));
        QVERIFY(QFile::copy(media("clip_30s.mp4"), mp4));
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.pause();
        for (const auto &[path, seconds] : {std::pair{avi, 12.0}, std::pair{mp4, 30.0}}) {
            loaded.clear();
            player.load(path);
            QVERIFY(loaded.wait(kTimeoutMs));
            QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - seconds) < 0.15,
                                      qPrintable(QStringLiteral("%1: %2 s").arg(path).arg(player.duration())),
                                      kTimeoutMs);
            QVERIFY(player.canSeek());
        }
        player.stop();
    }

    // An id RoQ file (the game video format) with sound alone plays whole.
    // FFmpeg can't seek in RoQ, and a newer mpv than Ubuntu's 0.37 (Windows'
    // and the Mac's libmpv) seeks to the start as it turns the sound on: the
    // seek failed and dropped the first sound chunk, which FFmpeg had read
    // to tell the format (0.27 s; under Wine, and with mpv 0.42.0 and
    // FFmpeg 8.0 as the Mac build has them). Read through the app's stream
    // that can't seek (LocalStreams.h, isSoundOnlyRoq()), mpv makes no such
    // seek. The sound goes to a file as fast as mpv decodes it.
    void soundOnlyRoqPlaysToItsEnd()
    {
        // 1 s of 22050 Hz mono sound as FFmpeg writes it: a first chunk of
        // 5880 samples, then 22 of 735 (a byte a sample; 0, no change, is
        // silence).
        const auto chunk = [](quint16 id, quint32 size, quint16 arg) {
            QByteArray c;
            for (int i = 0; i < 2; ++i)
                c.append(char(id >> (8 * i)));
            for (int i = 0; i < 4; ++i)
                c.append(char(size >> (8 * i)));
            for (int i = 0; i < 2; ++i)
                c.append(char(arg >> (8 * i)));
            return c + QByteArray(int(size), '\0');
        };
        const QByteArray header("\x84\x10\xff\xff\xff\xff\x1e\x00", 8);   // 30 frames a second
        QByteArray roq = header + chunk(0x1020, 5880, 0);
        for (int i = 0; i < 22; ++i)
            roq += chunk(0x1020, 735, 0);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("sound.roq"));
        const QString out = dir.filePath(QStringLiteral("heard.raw"));
        {
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly) && f.write(roq) == roq.size());
        }
        QVERIFY(localstreams::isSoundOnlyRoq(path));
        const localstreams::Route route = localstreams::routeFor(path);
        QCOMPARE(route.url, realaudio1::streamUrl(path));
        QVERIFY(!route.readWhole);

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        for (const auto &[name, value] : {std::pair{"ao", "pcm"}, {"ao-pcm-file", nullptr},
                                          {"ao-pcm-waveheader", "no"}, {"audio-format", "s16"},
                                          {"audio-channels", "mono"}, {"audio-samplerate", "8000"}}) {
            const QByteArray v = value ? QByteArray(value) : out.toUtf8();
            QVERIFY2(mpv_set_option_string(player.handle(), name, v.constData()) >= 0, name);
        }
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QCOMPARE(loaded.first().first().toString(), path);   // by its own name
        QTRY_VERIFY_WITH_TIMEOUT(ended.count() > 0, 3 * kTimeoutMs);
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        // All of it. mpv's sound output may still be writing the last of it
        // when the file has ended.
        const auto heardSeconds = [&] { return QFileInfo(out).size() / 2 / 8000.0; };
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(heardSeconds() - 1.0) < 0.05,
                                  qPrintable(QStringLiteral("heard %1 s of 1").arg(heardSeconds())), 3000);

        // A RoQ file with a picture (its size chunk first, 0x1001) is played
        // as it is: mpv makes no such seek in it. So is one that isn't RoQ.
        const QString video = dir.filePath(QStringLiteral("video.roq"));
        {
            QFile f(video);
            const QByteArray v = header + chunk(0x1001, 8, 0) + chunk(0x1020, 735, 0);
            QVERIFY(f.open(QIODevice::WriteOnly) && f.write(v) == v.size());
        }
        QVERIFY(!localstreams::isSoundOnlyRoq(video));
        QVERIFY(localstreams::routeFor(video).url.isEmpty());
        const QString other = dir.filePath(QStringLiteral("other.roq"));
        QVERIFY(QFile::copy(media("tone.mp3"), other));
        QVERIFY(!localstreams::isSoundOnlyRoq(other));
        QVERIFY(localstreams::routeFor(other).url.isEmpty());
    }

    // PlayStation 2 music (.ss2: Sony's "SShd"/"SSbd" stream, stereo, 1 KB
    // of each channel in turn) plays from its very first sample, each
    // channel its own, and a seek lands where it is asked to. FFmpeg can't
    // seek in it: its search reads on past the place asked for and gives
    // up, leaving its reading there. A newer mpv than Ubuntu's 0.37 seeks
    // to the start as it turns the sound on: the song started 0.06 s in
    // (mpv 0.41, and the Windows build's libmpv under Wine), and on every
    // mpv a seek to 1.3 s landed a packet or more late. Read straight
    // through and held whole (LocalStreams.h, isPs2Stream()), mpv makes no
    // such seek, and seeks among what it holds. The sound goes to a file
    // as fast as mpv decodes it.
    void ps2MusicPlaysFromItsFirstSampleAndSeeksWhereAsked()
    {
        // 2 s of 22050 Hz stereo PlayStation ADPCM, written with no
        // prediction (filter 0), so that each sample decodes to its step
        // alone (step * 4096 >> 2) whatever came before it: each channel's
        // steps made up at random, so that sound from elsewhere in the file
        // can't pass for its start.
        constexpr int kRate = 22050;
        constexpr int kInterleave = 0x400;
        constexpr int kFrames = 2 * kRate / 28 + 1;
        const int pieces = (kFrames * 16 + kInterleave - 1) / kInterleave;
        std::array<QByteArray, 2> data;
        std::array<std::vector<qint16>, 2> expected;
        quint32 seed = 12345;
        for (int c = 0; c < 2; ++c) {
            for (int f = 0; f < pieces * kInterleave / 16; ++f) {
                QByteArray frame(16, '\0');
                frame[0] = char(0x02);   // filter 0, shift 2
                for (int n = 0; n < 28; ++n) {
                    int step = 0;
                    if (f < kFrames) {
                        seed = seed * 1103515245u + 12345u;
                        step = int((seed >> 16) % 15) - 7;
                    }
                    frame[2 + n / 2] = char(quint8(frame[2 + n / 2]) | (step & 15) << (n % 2 ? 4 : 0));
                    expected[c].push_back(qint16(step * 4096 >> 2));
                }
                data[c] += frame;
            }
        }
        QByteArray body;
        for (int p = 0; p < pieces; ++p)
            for (int c = 0; c < 2; ++c)
                body += data[c].mid(p * kInterleave, kInterleave);
        const auto le32 = [](quint32 v) {
            QByteArray b;
            for (int i = 0; i < 4; ++i)
                b.append(char(v >> (8 * i)));
            return b;
        };
        const QByteArray ss2 = "SShd" + le32(0x18) + le32(0x10) + le32(kRate) + le32(2) + le32(kInterleave)
                               + le32(0xFFFFFFFF) + le32(0xFFFFFFFF) + "SSbd" + le32(quint32(body.size())) + body;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("song.ss2"));
        const QString out = dir.filePath(QStringLiteral("heard.raw"));
        {
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly) && f.write(ss2) == ss2.size());
        }
        QVERIFY(localstreams::isPs2Stream(path));
        const localstreams::Route route = localstreams::routeFor(path);
        QCOMPARE(route.url, realaudio1::linearStreamUrl(path));
        QVERIFY(route.readWhole);
        QVERIFY(route.holdAll);

        {
            MpvPlayer player(MpvPlayer::Mode::Headless);
            showLog(player);
            for (const auto &[name, value] :
                 {std::pair{"ao", "pcm"}, {"ao-pcm-file", nullptr}, {"ao-pcm-waveheader", "no"},
                  {"audio-format", "s16"}, {"audio-channels", "stereo"}, {"audio-samplerate", "22050"}}) {
                const QByteArray v = value ? QByteArray(value) : out.toUtf8();
                QVERIFY2(mpv_set_option_string(player.handle(), name, v.constData()) >= 0, name);
            }
            QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
            QSignalSpy ended(&player, &MpvPlayer::endOfFile);
            player.load(path);
            QVERIFY(loaded.wait(kTimeoutMs));
            QCOMPARE(loaded.first().first().toString(), path);   // by its own name
            QTRY_VERIFY_WITH_TIMEOUT(ended.count() > 0, 3 * kTimeoutMs);
            QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
            // All of it (mpv's sound output may still be writing the last
            // of it as the file ends), each sample as the file has it.
            const qint64 all = qint64(expected[0].size());
            QTRY_VERIFY2_WITH_TIMEOUT(QFileInfo(out).size() / 4 >= all,
                                      qPrintable(QStringLiteral("heard %1 of %2 samples")
                                                     .arg(QFileInfo(out).size() / 4)
                                                     .arg(all)),
                                      3000);
        }
        QFile heardFile(out);
        QVERIFY(heardFile.open(QIODevice::ReadOnly));
        const QByteArray heard = heardFile.readAll();
        const auto sampleAt = [&](qint64 i, int c) {
            const qint64 at = (i * 2 + c) * 2;
            return qint16(quint8(heard[at]) | quint8(heard[at + 1]) << 8);
        };
        for (qint64 i = 0; i < qint64(expected[0].size()); ++i) {
            for (int c = 0; c < 2; ++c) {
                if (sampleAt(i, c) != expected[c][i])
                    QFAIL(qPrintable(QStringLiteral("sample %1 of the %2 channel: heard %3, not %4")
                                         .arg(i)
                                         .arg(c ? QStringLiteral("right") : QStringLiteral("left"))
                                         .arg(sampleAt(i, c))
                                         .arg(expected[c][i])));
            }
        }

        // A seek lands where it is asked to, inside the second piece of
        // 1 KB a channel (0.08 s each).
        {
            MpvPlayer player(MpvPlayer::Mode::Headless);
            showLog(player);
            player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
            QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
            QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
            player.pause();
            player.load(path);
            QVERIFY(loaded.wait(kTimeoutMs));
            QTRY_VERIFY_WITH_TIMEOUT(restarted.count() > 0, kTimeoutMs);
            QVERIFY(player.canSeek());
            for (const double target : {1.3, 0.1, 1.7}) {
                restarted.clear();
                player.seekTo(target, /*exact=*/true);
                QTRY_VERIFY2_WITH_TIMEOUT(restarted.count() > 0, qPrintable(QString::number(target)), kTimeoutMs);
                const double at = player.getMpvProperty(QStringLiteral("time-pos")).toDouble();
                QVERIFY2(std::abs(at - target) < 0.02, qPrintable(QStringLiteral("%1: at %2").arg(target).arg(at)));
            }
        }

        // A file of another kind under that name is played as it is.
        const QString other = dir.filePath(QStringLiteral("other.ss2"));
        QVERIFY(QFile::copy(media("tone.mp3"), other));
        QVERIFY(!localstreams::isPs2Stream(other));
        QVERIFY(localstreams::routeFor(other).url.isEmpty());
        QVERIFY(!localstreams::routeFor(other).holdAll);
    }

    // Xbox and PC games' xWMA sound, as Microsoft's encoder writes it (WMA 2
    // frames running on from one 2230-byte packet into the next), plays
    // from its very first sample, and a seek lands where it is asked to.
    // FFmpeg's xWMA reader keeps no index entry for the start of the first
    // packet: a newer mpv than Ubuntu's 0.37 seeks to the start as it turns
    // the sound on, that seek landed on the second packet, and the sound
    // lost its first 0.42 s (mpv 0.41, and the Windows build's libmpv
    // under Wine). Read straight through and held whole (LocalStreams.h,
    // isXwma()), mpv makes no such seek. The file's first frame (2048
    // samples) is 6 dB louder than the rest (tests/data/README.md), so
    // that a sound that starts late can't pass for its start. The sound
    // goes to a file as fast as mpv decodes it.
    void xwmaPlaysFromItsFirstSampleAndSeeksWhereAsked()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("music.xwma"));
        const QString out = dir.filePath(QStringLiteral("heard.raw"));
        QVERIFY(QFile::copy(media("xwma_loud_start.xwma"), path));

        {
            MpvPlayer player(MpvPlayer::Mode::Headless);
            showLog(player);
            for (const auto &[name, value] :
                 {std::pair{"ao", "pcm"}, {"ao-pcm-file", nullptr}, {"ao-pcm-waveheader", "no"},
                  {"audio-format", "s16"}, {"audio-channels", "stereo"}, {"audio-samplerate", "44100"}}) {
                const QByteArray v = value ? QByteArray(value) : out.toUtf8();
                QVERIFY2(mpv_set_option_string(player.handle(), name, v.constData()) >= 0, name);
            }
            QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
            QSignalSpy ended(&player, &MpvPlayer::endOfFile);
            player.load(path);
            QVERIFY(loaded.wait(kTimeoutMs));
            QCOMPARE(loaded.first().first().toString(), path);   // by its own name
            QTRY_VERIFY_WITH_TIMEOUT(ended.count() > 0, 3 * kTimeoutMs);
            QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
            // All of it: 23 frames of 2048 samples, as FFmpeg decodes the
            // whole file (mpv's sound output may still be writing the last
            // of it as the file ends).
            constexpr qint64 kAll = 23 * 2048;
            QTRY_VERIFY2_WITH_TIMEOUT(QFileInfo(out).size() / 4 >= kAll,
                                      qPrintable(QStringLiteral("heard %1 of %2 samples")
                                                     .arg(QFileInfo(out).size() / 4)
                                                     .arg(kAll)),
                                      3000);
        }
        QFile heardFile(out);
        QVERIFY(heardFile.open(QIODevice::ReadOnly));
        const QByteArray heard = heardFile.readAll();
        // Each channel's loudest sample from `from` to `to`.
        const auto peak = [&](qint64 from, qint64 to, int c) {
            int most = 0;
            for (qint64 i = from; i < to; ++i) {
                const qint64 at = (i * 2 + c) * 2;
                most = std::max(most, std::abs(int(qint16(quint8(heard[at]) | quint8(heard[at + 1]) << 8))));
            }
            return most;
        };
        // The tones peak at 12000 (left) and 6000 (right) in the first
        // frame, 6 dB lower after the next: FFmpeg's whole decode gives
        // 12551 and 6202, then 6513 and 3326.
        const qint64 samples = heard.size() / 4;
        for (int c = 0; c < 2; ++c) {
            const int first = peak(0, 2048, c);
            const int rest = peak(4096, samples, c);
            QVERIFY2(first > (c ? 5000 : 10000) && rest < (c ? 4000 : 8000),
                     qPrintable(QStringLiteral("the %1 channel peaked at %2 in its first frame and %3 after: "
                                               "the start was lost")
                                    .arg(c ? QStringLiteral("right") : QStringLiteral("left"))
                                    .arg(first)
                                    .arg(rest)));
        }

        // A seek lands where it is asked to. In the first packet (0.37 s)
        // FFmpeg's own seek landed on the second: at 0.51 s for 0.1 and
        // 0.3, the sound from 0.42 (mpv 0.37, the file not held). Into a
        // later packet a seek lands up to a frame (2048 samples, 0.05 s)
        // late, held or not: WMA's frame begun in the packet before is
        // lost there (0.55 for 0.5).
        {
            MpvPlayer player(MpvPlayer::Mode::Headless);
            showLog(player);
            player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
            QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
            QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
            player.pause();
            player.load(path);
            QVERIFY(loaded.wait(kTimeoutMs));
            QTRY_VERIFY_WITH_TIMEOUT(restarted.count() > 0, kTimeoutMs);
            QVERIFY(player.canSeek());
            for (const double target : {0.5, 0.1, 0.9, 0.3}) {
                restarted.clear();
                player.seekTo(target, /*exact=*/true);
                QTRY_VERIFY2_WITH_TIMEOUT(restarted.count() > 0, qPrintable(QString::number(target)), kTimeoutMs);
                const double at = player.getMpvProperty(QStringLiteral("time-pos")).toDouble();
                QVERIFY2(at > target - 0.01 && at < target + 0.06,
                         qPrintable(QStringLiteral("%1: at %2").arg(target).arg(at)));
            }
        }

        // It went so by the stream that can't seek, held whole, under
        // either name.
        QVERIFY(localstreams::isXwma(path));
        const localstreams::Route route = localstreams::routeFor(path);
        QCOMPARE(route.url, realaudio1::linearStreamUrl(path));
        QVERIFY(route.readWhole);
        QVERIFY(route.holdAll);
        const QString xwm = dir.filePath(QStringLiteral("voice.XWM"));
        QVERIFY(QFile::copy(path, xwm));
        QCOMPARE(localstreams::routeFor(xwm).url, realaudio1::linearStreamUrl(xwm));

        // A file of another kind under that name is played as it is.
        const QString other = dir.filePath(QStringLiteral("other.xwma"));
        QVERIFY(QFile::copy(media("tone.mp3"), other));
        QVERIFY(!localstreams::isXwma(other));
        QVERIFY(localstreams::routeFor(other).url.isEmpty());
        QVERIFY(!localstreams::routeFor(other).holdAll);
    }

    // FLAC whose frames are bigger than FFmpeg can find a place among
    // (LocalStreams.h, isFlacOfBigFrames()): a click on the bar ended the
    // song. Read straight through and held, a skip on and one back land where
    // they were asked to: after them the sound goes to a file (mpv's ao=pcm)
    // and must be the rest of the song, each second's tone in place. So too
    // one still being copied: it ended where the file had, as it opened. And
    // where the copy pauses for longer than a growing file is waited for
    // (growingmkv::kStillComingMs): playback jumped ahead there, or ended.
    void flacOfBigFramesSkipsLand_data()
    {
        QTest::addColumn<bool>("coming");
        QTest::addColumn<bool>("pauses");
        QTest::newRow("all there") << false << false;
        QTest::newRow("still being copied") << true << false;
        QTest::newRow("a copy that pauses") << true << true;
    }

    void flacOfBigFramesSkipsLand()
    {
        QFETCH(bool, coming);
        QFETCH(bool, pauses);
        if (pauses)
            growingmkv::setStillComingForTests(100);
        const auto stillComingBack = qScopeGuard([] { growingmkv::setStillComingForTests(0); });
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("surround.flac"));
        constexpr int kFrames = 100;
        constexpr double kLength = kFrames * 8192 / 48000.0;   // 17.07 s
        const QByteArray song = flacOfBigFrames(kFrames);
        qsizetype there = coming ? song.size() * 7 / 10 : song.size();
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write(song.constData(), there) == there && file.flush());
        if (!coming)
            QVERIFY(file.setFileTime(QDateTime::currentDateTime().addSecs(-60), QFileDevice::FileModificationTime));
        QVERIFY(localstreams::isFlacOfBigFrames(path));
        // A little more of it every 0.2 s, and all the rest once it plays.
        QTimer copying;
        const auto copy = [&](qsizetype most) {
            const qsizetype n = std::min(most, song.size() - there);
            there += file.write(song.constData() + there, n);
            file.flush();
        };
        connect(&copying, &QTimer::timeout, this, [&] { copy(song.size() / 200); });
        if (coming && !pauses)
            copying.start(200);
        const QString out = dir.filePath(QStringLiteral("heard.raw"));
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        for (const auto &[option, value] : {std::pair{"ao", "pcm"}, {"ao-pcm-file", nullptr},
                                            {"ao-pcm-waveheader", "no"}, {"audio-format", "s16"},
                                            {"audio-channels", "mono"}, {"audio-samplerate", "8000"}}) {
            const QByteArray v = value ? QByteArray(value) : out.toUtf8();
            QVERIFY2(mpv_set_option_string(player.handle(), option, v.constData()) >= 0, option);
        }
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        // While it is being copied, its length is what is there: 69 of its 100
        // frames whole as its copy pauses, and more by the moment as it goes
        // on. Not the header's 17.07 s, which shows until its frames are
        // counted: on a busy machine that count was in before this first
        // looked, and the wait ended too late or never.
        const double least = coming ? 69 * 8192 / 48000.0 : kLength;
        const double most = pauses ? least : kLength;
        QTRY_VERIFY2_WITH_TIMEOUT(player.canSeek() && player.duration() > least - 0.01 && player.duration() < most + 0.01,
                                  qPrintable(QStringLiteral("shows %1 s, not %2 to %3").arg(player.duration()).arg(least).arg(most)),
                                  kTimeoutMs);
        // Both leave more to play than ao=pcm holds (65536 samples, 8.2 s
        // here): the Windows build's engine ends a paused file whose whole
        // rest is in there. And both have that much in the part copied.
        const double kBackTo = coming ? 1.0 : 5.0;
        for (const double to : {coming ? 1.5 : 8.0, kBackTo}) {
            player.seek(to);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            QVERIFY(ended.isEmpty());
            QVERIFY2(std::abs(player.position() - to) < 0.15, qPrintable(QString::number(player.position())));
        }
        player.play();
        if (coming) {
            QTest::qWait(500);   // all that was there has been heard by now
            copying.stop();
            copy(song.size());
            QCOMPARE(there, song.size());
        }
        QTRY_VERIFY_WITH_TIMEOUT(!ended.isEmpty(), kTimeoutMs);
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        std::vector<qint16> heard;
        const auto seconds = [&] {
            QFile file(out);
            const QByteArray bytes = file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
            heard.resize(size_t(bytes.size() / 2));
            std::memcpy(heard.data(), bytes.constData(), heard.size() * 2);
            return double(heard.size()) / 8000;
        };
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(seconds() - (kLength - kBackTo)) < 0.15,
                                  qPrintable(QStringLiteral("heard %1 s").arg(double(heard.size()) / 8000)), 3000);
        for (int second = int(kBackTo); second < 11; ++second) {
            const double tone = toneAt(heard, second - kBackTo + 0.1, 0.8);
            QVERIFY2(std::abs(tone - stepTone(second)) < 10,
                     qPrintable(QStringLiteral("second %1: %2 Hz, not %3").arg(second).arg(tone).arg(stepTone(second))));
        }
    }

    // Such a song, opened while its copy pauses: playback catches up with what
    // is there, waits, and says so, though no look has seen the file grow. The
    // read of the file waits, where other songs wait at the end mpv has met
    // (MpvPlayer::onDownloadEdge()), and it stood still without a word.
    void flacOfBigFramesSaysItWaitsForACopyThatPauses()
    {
        growingmkv::setStillComingForTests(100);
        const auto stillComingBack = qScopeGuard([] { growingmkv::setStillComingForTests(0); });
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("surround.flac"));
        const QByteArray song = flacOfBigFrames(60);   // 10.24 s
        QFile file(path);
        qsizetype there = 0;
        const auto copyTo = [&](double seconds) {
            const qsizetype to = std::min(song.size(), qsizetype(double(song.size()) * seconds / 10.24));
            const bool ok = file.write(song.constData() + there, to - there) == to - there && file.flush();
            there = to;
            return ok;
        };
        QVERIFY(file.open(QIODevice::WriteOnly) && copyTo(2));
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QVERIFY(mpv_set_option_string(player.handle(), "ao", "null") >= 0);
        QSignalSpy waits(&player, &MpvPlayer::waitingForDownloadChanged);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.load(path);
        QTRY_COMPARE_WITH_TIMEOUT(waits.size(), 1, kTimeoutMs);
        QVERIFY(waits.first().at(0).toBool());
        const double stood = player.position();
        QVERIFY(stood < 2.1);
        // It plays on from there as more comes, and says it waits no more.
        // That is played by when the copy has paused for more than
        // growingmkv::kStillComingMs, and a look after it, each second: seen
        // to grow, but not lately, it says again that it waits.
        const double more = 2 + (growingmkv::kStillComingMs + 1300) / 1000.0;
        QVERIFY(copyTo(more));
        QTRY_VERIFY_WITH_TIMEOUT(player.position() > stood + 0.6, kTimeoutMs);
        QVERIFY(!waits.last().at(0).toBool());
        QVERIFY(player.position() < stood + 2);
        waits.clear();
        QTRY_COMPARE_WITH_TIMEOUT(waits.size(), 1, kTimeoutMs);
        QVERIFY(waits.first().at(0).toBool());
        QVERIFY(player.position() > more - 2 && player.position() < more + 0.1);
        // And on again as the rest comes.
        QVERIFY(copyTo(11));
        QTRY_VERIFY_WITH_TIMEOUT(player.position() > more + 0.6, kTimeoutMs);
        QVERIFY(!waits.last().at(0).toBool());
        QVERIFY(player.position() < more + 2);
        QVERIFY(ended.isEmpty());
    }

    // Every other FLAC is opened as it is, and so is one whose header doesn't
    // say how big its frames are, or that is no FLAC.
    void onlyFlacOfBigFramesIsReadStraight()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray big = flacOfBigFrames(1);
        const auto written = [&](const char *name, const QByteArray &bytes) {
            const QString path = dir.filePath(QLatin1String(name));
            QFile file(path);
            return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() ? path : QString();
        };
        const auto stating = [&](int bytes) {
            QByteArray song = big;
            song[15] = char(bytes >> 16);
            song[16] = char(bytes >> 8 & 0xff);
            song[17] = char(bytes & 0xff);
            return song;
        };
        const QString path = written("big.FLAC", big);
        QVERIFY(growingmkv::isLinearStreamUrl(localstreams::routeFor(path).url));   // written to just now
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadWrite)
                && file.setFileTime(QDateTime::currentDateTime().addSecs(-60), QFileDevice::FileModificationTime));
        const localstreams::Route route = localstreams::routeFor(path);
        QVERIFY(realaudio1::isLinearStreamUrl(route.url));
        QVERIFY(route.readWhole && route.holdAll);
        // After an ID3v2 tag, as some programs write one.
        QVERIFY(localstreams::isFlacOfBigFrames(
            written("tagged.flac", QByteArray("ID3\x04\0\0\0\0\x01\x00", 10) + QByteArray(128, '\0') + big)));
        // The most that the flac program's frames can hold: 4096 samples of 8
        // channels, 24 bits each.
        for (const QString &other : {written("usual.flac", stating(4096 * 8 * 3 + 50)), written("unsaid.flac", stating(0)),
                                    written("short.flac", big.left(17)), written("other.flac", QByteArray(200, 'x')),
                                    dir.filePath(QStringLiteral("none.flac"))}) {
            QVERIFY2(localstreams::routeFor(other).url.isEmpty(), qPrintable(other));
            QVERIFY(!localstreams::routeFor(other).holdAll);
        }
    }

    // An hour of PS2 music (.ss2) or xWMA game sound, files whose length
    // their header gives from the start. Undo of a cleared list goes back
    // into such a file near its end the moment it loads
    // (MainWindow::onFileLoaded()), when mpv has read only some of it. Read
    // straight through (LocalStreams.h, isPs2Stream(), isXwma()), mpv can't
    // seek past what it has read ("Cannot seek in this stream"), and the
    // seek, inside the length known, went to mpv at once: it wasn't made,
    // and the sound stayed at the start (mpv 0.37 and 0.41: an hour of
    // 48 kHz PS2 music 3 times in 3, an hour of xWMA 7 in 7). It waits for
    // the reading, showing that place meanwhile, and lands there, as in a
    // long radio recording (longChainedOggSeekAsItLoadsWaitsForTheReading).
    // The seek is made once the player has heard the whole length, as the
    // file loads: before that it waited already, as one past the length.
    // Each file is read as from a slow drive, whole in kReadMs: at full
    // speed mpv had read up to 3,056 s of the xWMA as its length came (a
    // median of 2,440 s, Ubuntu 24.04 on 4 cores), and a faster computer
    // could read past the place, where the seek proves nothing.
    void longPs2AndXwmaSeekAsTheyLoadWaitForTheReading()
    {
        constexpr double kSeconds = 60 * 60;
        constexpr double kTarget = kSeconds - 10;
        constexpr qint64 kReadMs = 2000;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto le32 = [](quint32 v) {
            QByteArray b;
            for (int i = 0; i < 4; ++i)
                b.append(char(v >> (8 * i)));
            return b;
        };

        // An hour of 8 kHz stereo PlayStation ADPCM (33 MB): sound all
        // through (filter 0, shift 2, steps at random), one piece of 1 KB a
        // channel, again and again.
        const QString ps2 = dir.filePath(QStringLiteral("hour.ss2"));
        {
            constexpr int kRate = 8000;
            constexpr int kInterleave = 0x400;
            QByteArray piece;
            quint32 seed = 12345;
            for (int f = 0; f < kInterleave / 16; ++f) {
                QByteArray frame(16, '\0');
                frame[0] = char(0x02);
                for (int n = 0; n < 28; ++n) {
                    seed = seed * 1103515245u + 12345u;
                    const int step = int((seed >> 16) % 15) - 7;
                    frame[2 + n / 2] = char(quint8(frame[2 + n / 2]) | (step & 15) << (n % 2 ? 4 : 0));
                }
                piece += frame;
            }
            const int pieces = int(std::ceil(kSeconds * kRate / (kInterleave / 16 * 28)));
            const QByteArray body = (piece + piece).repeated(pieces);
            QFile f(ps2);
            QVERIFY(f.open(QIODevice::WriteOnly));
            const QByteArray file = "SShd" + le32(0x18) + le32(0x10) + le32(kRate) + le32(2) + le32(kInterleave)
                                    + le32(0xFFFFFFFF) + le32(0xFFFFFFFF) + "SSbd" + le32(quint32(body.size()))
                                    + body;
            QVERIFY(f.write(file) == file.size());
        }
        QVERIFY(localstreams::isPs2Stream(ps2));

        // An hour of xWMA (22 MB): the 1.1 s sample's packets again and
        // again, its "dpds" chunk (the sound decoded by the end of each
        // packet) counting on. Each copy's first packet starts a frame of
        // its own; where the frame before it runs on, the decoder drops
        // that frame, which only shortens the sound heard.
        const QString xwma = dir.filePath(QStringLiteral("hour.xwma"));
        {
            QFile sample(media("xwma_loud_start.xwma"));
            QVERIFY(sample.open(QIODevice::ReadOnly));
            const QByteArray in = sample.readAll();
            QByteArray fmt;
            QByteArray data;
            std::vector<quint32> decoded;
            for (qint64 at = 12; at + 8 <= in.size();) {
                const QByteArray id = in.mid(at, 4);
                const qint64 size = qFromLittleEndian<quint32>(in.constData() + at + 4);
                const QByteArray chunk = in.mid(at + 8, size);
                if (id == "fmt ")
                    fmt = chunk;
                else if (id == "data")
                    data = chunk;
                else if (id == "dpds")
                    for (qint64 i = 0; i + 4 <= chunk.size(); i += 4)
                        decoded.push_back(qFromLittleEndian<quint32>(chunk.constData() + i));
                at += 8 + size + (size & 1);
            }
            QVERIFY(!fmt.isEmpty() && !data.isEmpty() && !decoded.empty());
            const int bytesPerSecond = 44100 * 2 * 2;   // decoded: 44.1 kHz stereo, 16 bits
            const int copies = int(std::ceil(kSeconds * bytesPerSecond / decoded.back()));
            QByteArray dpds;
            for (int c = 0; c < copies; ++c)
                for (const quint32 d : decoded)
                    dpds += le32(quint32(c) * decoded.back() + d);
            const QByteArray body = "XWMA" + QByteArray("fmt ") + le32(quint32(fmt.size())) + fmt
                                    + (fmt.size() & 1 ? QByteArray(1, '\0') : QByteArray()) + "dpds"
                                    + le32(quint32(dpds.size())) + dpds + "data"
                                    + le32(quint32(data.size()) * quint32(copies)) + data.repeated(copies);
            QFile f(xwma);
            QVERIFY(f.open(QIODevice::WriteOnly));
            const QByteArray file = "RIFF" + le32(quint32(body.size())) + body;
            QVERIFY(f.write(file) == file.size());
        }
        QVERIFY(localstreams::isXwma(xwma));

        for (const QString &path : {ps2, xwma}) {
            const QString name = QFileInfo(path).fileName();
            QCOMPARE(localstreams::routeFor(path).url, realaudio1::linearStreamUrl(path));
            realaudio1::setReadRateForTests(QFileInfo(path).size() * 1000 / kReadMs);
            const auto fullSpeed = qScopeGuard([] { realaudio1::setReadRateForTests(0); });
            MpvPlayer player(MpvPlayer::Mode::Headless);
            showLog(player);
            player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
            const auto timePos = [&] { return player.getMpvProperty(QStringLiteral("time-pos")).toDouble(); };
            // How far mpv had read as the seek was made, none if it wasn't,
            // and when, from the load.
            std::optional<double> readThen;
            qint64 seekMs = 0;
            QElapsedTimer clock;
            QMetaObject::Connection once;
            once = connect(&player, &MpvPlayer::durationChanged, &player, [&](double length) {
                if (length < kTarget)
                    return;
                disconnect(once);
                readThen = player.getMpvProperty(QStringLiteral("demuxer-cache-state"))
                               .toMap()
                               .value(QStringLiteral("cache-end"))
                               .toDouble();
                seekMs = clock.elapsed();
                player.seek(kTarget);
            });
            player.pause();
            clock.start();
            player.load(path);
            QVERIFY2(QTest::qWaitFor([&] { return readThen.has_value(); }, kTimeoutMs), qPrintable(name));
            qInfo("%s: the seek went %lld ms after the load, mpv had read to %.0f s", qPrintable(name), seekMs,
                  *readThen);
            // Else mpv had read past the place: the seek proves nothing.
            QVERIFY2(*readThen < kTarget - 60, qPrintable(QStringLiteral("%1: read to %2 s, %3 ms after the load")
                                                              .arg(name)
                                                              .arg(*readThen)
                                                              .arg(seekMs)));
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), 3 * kTimeoutMs);
            QTRY_VERIFY2_WITH_TIMEOUT(std::abs(timePos() - kTarget) < 0.15,
                                      qPrintable(QStringLiteral("%1: at %2, length %3")
                                                     .arg(name)
                                                     .arg(timePos())
                                                     .arg(player.duration())),
                                      kTimeoutMs);
            QCOMPARE(player.position(), kTarget);
        }
    }

    // A long chained Ogg file (a 2.5-hour internet radio recording, in five
    // pieces, each an Opus stream of its own: kRadioLinks) has its whole
    // length within moments, and a seek from late in it back to near its
    // start lands. Read through the stream that can't seek, it is held in
    // mpv's cache alone. With mpv's usual cache, 150 MB ahead and 50 MB
    // behind, mpv held about an hour and a half of it (it keeps about 500
    // bytes of its own with each 20 ms packet): the length stopped there,
    // and once a seek to 1:23:20 had let it read on, the start was let go,
    // and a seek back to 0:10 did nothing (LocalStreams.h, Route::holdAll).
    // A chained film is read as it is, keeping its seek: FFmpeg plays only
    // its first part either way. The memory that held the recording is let
    // go of once the next file has loaded.
    void longChainedOggSeeksBackToItsStart()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString film = dir.filePath(QStringLiteral("film.ogg"));
        QVERIFY(writeChainedOgg(media("tone.opus"), film, {2, 2}, /*film=*/true));
        QVERIFY(!localstreams::isChainedOgg(film));
        QVERIFY(localstreams::routeFor(film).url.isEmpty());
        QVERIFY(!localstreams::routeFor(film).holdAll);

        const QString radio = dir.filePath(QStringLiteral("radio.opus"));
        QVERIFY(writeChainedOgg(media("tone.opus"), radio, kRadioLinks));
        QVERIFY(localstreams::isChainedOgg(radio));
        QVERIFY(localstreams::routeFor(radio).holdAll);

#ifdef __GLIBC__
        // What the program's memory holds now, in MB (all the C heap's
        // arenas): mpv's packets are allocated there.
        const auto heldMb = [] {
            const struct mallinfo2 info = mallinfo2();
            return qint64((info.uordblks + info.hblkhd) >> 20);
        };
        const qint64 before = heldMb();
#endif
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
        player.pause();
        player.load(radio);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(restarted.count() > 0, kTimeoutMs);
        QVERIFY(player.canSeek());
        // Straight to 200 s before the end, as a drag of the bar to its end
        // does, the moment mpv has read the whole file and before the
        // window has heard how far its length grew. mpv tells the length as
        // it reads, and the window hears it on its next turns: a seek made
        // as the cache first said it held the whole file was cut to the
        // length heard a third of a second before, 2 to 18 minutes short,
        // in 1 to 6 runs of 10. Here the window takes no turn while mpv
        // reads, so it has heard no more than mpv had read as the file
        // loaded, every time (MpvPlayer::readLengthNow()).
        {
            const auto readAll = [&] {
                return player.getMpvProperty(QStringLiteral("demuxer-cache-state"))
                    .toMap()
                    .value(QStringLiteral("eof"))
                    .toBool();
            };
            QElapsedTimer reading;
            reading.start();
            while (!readAll() && reading.elapsed() < 2 * kTimeoutMs)
                QThread::msleep(20);   // no events: the window hears nothing meanwhile
            QVERIFY(readAll());
            QVERIFY2(player.duration() < 8800, qPrintable(QString::number(player.duration())));
            restarted.clear();
            player.seekTo(8800, /*exact=*/true);
            QTRY_VERIFY_WITH_TIMEOUT(restarted.count() > 0, kTimeoutMs);
            QTRY_VERIFY2_WITH_TIMEOUT(
                std::abs(player.getMpvProperty(QStringLiteral("time-pos")).toDouble() - 8800) < 0.15,
                qPrintable(QStringLiteral("at %1, length %2").arg(player.position()).arg(player.duration())),
                kTimeoutMs);
        }
        // mpv reads on until it holds all it may (as it does while the sound
        // plays), letting go of what it may not keep; then each seek lands.
        const auto readingDone = [&] {
            return player.getMpvProperty(QStringLiteral("demuxer-cache-state"))
                .toMap()
                .value(QStringLiteral("idle"))
                .toBool();
        };
        // 1:23:20: about as far as mpv's usual cache reads. The length is
        // the whole file's once it has read all of it.
        for (const double target : {5000.0, 10.0, 8800.0, 10.0}) {
            QTRY_VERIFY_WITH_TIMEOUT(readingDone(), 2 * kTimeoutMs);
            if (target == 8800.0)
                QVERIFY2(std::abs(player.duration() - 9000) < 1, qPrintable(QString::number(player.duration())));
            restarted.clear();
            player.seekTo(target, /*exact=*/true);
            QTRY_VERIFY2_WITH_TIMEOUT(restarted.count() > 0, qPrintable(QString::number(target)), kTimeoutMs);
            QTRY_VERIFY2_WITH_TIMEOUT(
                std::abs(player.getMpvProperty(QStringLiteral("time-pos")).toDouble() - target) < 0.15,
                qPrintable(QStringLiteral("%1: at %2").arg(target).arg(player.position())), kTimeoutMs);
        }
#ifdef __GLIBC__
        // The next file, an ordinary one, has the memory that held this one
        // let go of as soon as it has loaded (localstreams::OnLoad), not
        // only when the player closes (mpv 0.41) or a minute or more into
        // it (the newer mpv of the Windows and Mac builds). mpv 0.37 frees
        // it as the file ends.
        const qint64 held = heldMb() - before;
        QVERIFY2(held > 150, qPrintable(QString::number(held)));
        loaded.clear();
        player.load(media("tone.mp3"));
        QVERIFY(loaded.wait(kTimeoutMs));
        // (A wait by the clock: with mpv's pool kept, each look at the heap
        // takes about half a second.)
        (void)QTest::qWaitFor([&] { return heldMb() - before < held / 4; }, kTimeoutMs);
        const qint64 left = heldMb() - before;
        QVERIFY2(left < held / 4, qPrintable(QStringLiteral("%1 MB of %2").arg(left).arg(held)));
#endif
    }

    // Undo of a cleared list goes back into a long radio recording (a
    // chained Ogg file, read straight through, LocalStreams.h) the moment
    // it loads (MainWindow::onFileLoaded()), when mpv has read seconds of
    // it. A seek there to 2:26:40 landed at the start ("Cannot seek in this
    // stream") or minutes in (cut to the length read so far), not where the
    // recording was. It waits until mpv has read that far, showing that
    // place meanwhile, and lands there. A seek back into what mpv has read
    // goes at once, in place of the waiting one. And a wait has a limit (a
    // drive that stalls): then the seek goes as far as mpv has read.
    void longChainedOggSeekAsItLoadsWaitsForTheReading()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString radio = dir.filePath(QStringLiteral("radio.opus"));
        QVERIFY(writeChainedOgg(media("tone.opus"), radio, kRadioLinks));
        // As long, in five even pieces: FFmpeg files their packets so slowly
        // (kRadioLinks) that mpv reads for longer than the seek watchdog's
        // 1.5 s, which the second case below needs.
        const QString even = dir.filePath(QStringLiteral("even.opus"));
        QVERIFY(writeChainedOgg(media("tone.opus"), even, {30 * 60, 30 * 60, 30 * 60, 30 * 60, 30 * 60}));
        const QString hour = dir.filePath(QStringLiteral("hour.opus"));
        QVERIFY(writeChainedOgg(media("tone.opus"), hour, {30 * 60, 30 * 60}));

        // How far mpv has read, and whether all of it.
        const auto cache = [](MpvPlayer &player) {
            return player.getMpvProperty(QStringLiteral("demuxer-cache-state")).toMap();
        };
        const auto timePos = [](MpvPlayer &player) {
            return player.getMpvProperty(QStringLiteral("time-pos")).toDouble();
        };
        // Loads `path` paused, and as it loads calls `seeks`, as Undo's way
        // back seeks; how far mpv had read then, none if it didn't load.
        // (Not -1 for none: the recording's first packet starts at
        // -0.0065 s, so how far mpv has read can be below 0 as it loads.
        // The wait ran out so, after the file had loaded and its seek had
        // gone, in 1 run of 68 on a busy computer.)
        const auto loadAndSeek = [&](MpvPlayer &player, const QString &path,
                                     const std::function<void()> &seeks) -> std::optional<double> {
            std::optional<double> readThen;
            QMetaObject::Connection once;
            once = connect(&player, &MpvPlayer::fileLoaded, &player, [&] {
                disconnect(once);
                readThen = cache(player).value(QStringLiteral("cache-end")).toDouble();
                seeks();
            });
            player.pause();
            player.load(path);
            (void)QTest::qWaitFor([&] { return readThen.has_value(); }, kTimeoutMs);
            return readThen;
        };

        {
            MpvPlayer player(MpvPlayer::Mode::Headless);
            showLog(player);
            player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
            const std::optional<double> readThen = loadAndSeek(player, radio, [&] { player.seek(8800); });
            QVERIFY(readThen);
            QVERIFY2(*readThen < 8800 - 60, qPrintable(QString::number(*readThen)));
            QVERIFY(player.isSeeking());
            QCOMPARE(player.position(), 8800.0);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), 3 * kTimeoutMs);
            QTRY_VERIFY2_WITH_TIMEOUT(std::abs(timePos(player) - 8800) < 0.15,
                                      qPrintable(QStringLiteral("at %1, length %2")
                                                     .arg(timePos(player))
                                                     .arg(player.duration())),
                                      kTimeoutMs);
            QCOMPARE(player.position(), 8800.0);
        }
        {
            // The same with a keyframe seek still running (a drag of the
            // bar to its start, the moment the file loads): its watchdog,
            // which sends a seek waiting behind it once it has shown no
            // picture in 1.5 s, sent this one before mpv had read so far.
            // (kRadioLinks' pieces are read by then, and hide it.)
            MpvPlayer player(MpvPlayer::Mode::Headless);
            showLog(player);
            player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
            QVERIFY(loadAndSeek(player, even, [&] {
                        player.seekTo(5, /*exact=*/false);
                        player.seek(8800);
                    }));
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), 3 * kTimeoutMs);
            QTRY_VERIFY2_WITH_TIMEOUT(std::abs(timePos(player) - 8800) < 0.15,
                                      qPrintable(QString::number(timePos(player))), kTimeoutMs);
        }
        {
            // Back to 0:05 before mpv has read to 56:40 (a keyframe seek
            // there, as a drag of the bar makes): there, at once, and it
            // stays there once mpv has read on.
            MpvPlayer player(MpvPlayer::Mode::Headless);
            showLog(player);
            player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
            QVERIFY(loadAndSeek(player, hour, [&] {
                        player.seekTo(3400, /*exact=*/false);
                        player.seek(5);
                    }));
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking() && std::abs(timePos(player) - 5) < 0.15, kTimeoutMs);
            QTRY_VERIFY_WITH_TIMEOUT(cache(player).value(QStringLiteral("eof")).toBool(), 2 * kTimeoutMs);
            QTest::qWait(3 * 50);   // looks for mpv's reading, if one went on
            QVERIFY2(std::abs(timePos(player) - 5) < 0.15, qPrintable(QString::number(timePos(player))));
            QCOMPARE(player.position(), timePos(player));
        }
        {
            // The limit, cut to 1 ms: the seek goes at the first look at
            // mpv's reading, as far as mpv has read then (a second short
            // of it), not to the length last heard, which lags behind
            // (1 to 9 minutes of the recording, here). mpv reads on all
            // the while, minutes of the recording a second, so what it had
            // read at that look is known only between a read just before
            // the look (the timer's event, before the player takes it) and
            // one just after the seek goes. Read only after, as it once
            // was, it ran up to 89 s of the recording past the look on a
            // busy computer (past a bar of 10 s in 3 runs of 32), while the
            // seek went a second short of the look's, every time.
            // On a busy computer a late look may find all of it read: then
            // it is tried again.
            mpvtesthooks::setReadingWaitLimit(1);
            const auto undo = qScopeGuard([] { mpvtesthooks::setReadingWaitLimit(0); });
            QString seen;
            for (int attempt = 1; attempt <= 3; ++attempt) {
                MpvPlayer player(MpvPlayer::Mode::Headless);
                showLog(player);
                player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
                const auto readTo = [&] { return cache(player).value(QStringLiteral("cache-end")).toDouble(); };
                // How far mpv had read just before the player's last look,
                // and just after the seek went (the place shown leaves the
                // target then).
                double readBeforeLook = -1;
                double readBefore = -1;
                double readAfter = -1;
                auto *look = player.findChild<QTimer *>(QStringLiteral("readingWait"));
                QVERIFY(look);
                const BeforeTimerEvents beforeLook(look, [&] {
                    if (readAfter < 0)
                        readBeforeLook = readTo();
                });
                connect(&player, &MpvPlayer::positionChanged, &player, [&](double place) {
                    if (readAfter < 0 && place > 0 && place < 8800) {
                        readAfter = readTo();
                        readBefore = readBeforeLook;
                    }
                });
                QVERIFY(loadAndSeek(player, radio, [&] { player.seek(8800); }));
                QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), 3 * kTimeoutMs);
                QTRY_VERIFY_WITH_TIMEOUT(timePos(player) > 0, kTimeoutMs);
                const double at = timePos(player);
                seen += QStringLiteral(" landed %1 with %2 to %3 read;").arg(at).arg(readBefore).arg(readAfter);
                if (readAfter < 0 || readAfter > 8800)
                    continue;   // read on to it before the look: proves nothing
                QVERIFY2(readBefore > 0, qPrintable(seen));   // the seek went at a look
                QVERIFY2(at > readBefore - 1 - 0.15 && at < readAfter - 1 + 0.15, qPrintable(seen));
                return;
            }
            QFAIL(qPrintable(QStringLiteral("mpv read past the target before each look:") + seen));
        }
    }

    // A key held back (Left, MainWindow::seekBy(): keyframe seeks while it
    // repeats) while Undo's seek into a long radio recording waits for
    // mpv's reading. Each press counted back from the waiting place, but
    // the way the seeks went was worked out from there too, not from where
    // the sound was: once the wait ended, every keyframe seek, now "back"
    // and the sound at the start, counted as one the picture was already
    // past, and wasn't made. The place shown dropped to 0:00 until the key
    // was let go. Going on from the wait, the way counts from the sound.
    // So too for a seek that takes the wait's place, into what mpv has
    // read (a drag of the bar), after a plain wait or a held key.
    void aKeyHeldBackWhileASeekWaitsForTheReadingGoesBack()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString radio = dir.filePath(QStringLiteral("radio.opus"));
        QVERIFY(writeChainedOgg(media("tone.opus"), radio, {30 * 60, 30 * 60, 30 * 60, 30 * 60, 30 * 60}));
        const auto readTo = [](MpvPlayer &player) {
            return player.getMpvProperty(QStringLiteral("demuxer-cache-state"))
                .toMap()
                .value(QStringLiteral("cache-end"))
                .toDouble();
        };
        const auto timePos = [](MpvPlayer &player) {
            return player.getMpvProperty(QStringLiteral("time-pos")).toDouble();
        };
        // Loads the recording paused, and seeks to 2:26:40 as it loads
        // (Undo's way back): the seek waits for mpv's reading.
        const auto loadAndWait = [&](MpvPlayer &player) {
            player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
            bool loaded = false;
            QMetaObject::Connection once;
            once = connect(&player, &MpvPlayer::fileLoaded, &player, [&] {
                disconnect(once);
                loaded = true;
                player.seek(8800);
            });
            player.pause();
            player.load(radio);
            return QTest::qWaitFor([&] { return loaded; }, kTimeoutMs) && player.isSeeking()
                   && player.position() == 8800.0;
        };

        {
            // Left held, a press every 33 ms (the key's repeat), until mpv
            // has read past the place and a second more.
            MpvPlayer player(MpvPlayer::Mode::Headless);
            showLog(player);
            QVERIFY(loadAndWait(player));
            QElapsedTimer held, past;
            held.start();
            int presses = 0;
            double lowest = 8800;
            QString seen;
            while (held.elapsed() < 20000 && !(past.isValid() && past.elapsed() > 1000)) {
                player.seekRelative(-5, /*exact=*/false);
                ++presses;
                QTest::qWait(33);
                const double shown = player.position();
                lowest = std::min(lowest, shown);
                if (presses % 15 == 0)
                    seen += QStringLiteral(" %1 ms: %2 shown, mpv at %3;")
                                .arg(held.elapsed())
                                .arg(shown, 0, 'f', 1)
                                .arg(timePos(player), 0, 'f', 1);
                if (!past.isValid() && readTo(player) > 8800 - 5 * presses + 2)
                    past.start();
            }
            const double expected = 8800 - 5 * presses;
            QVERIFY2(past.isValid(), qPrintable(QStringLiteral("mpv never read that far:") + seen));
            // The place shown goes back from 2:26:40 with each press, the
            // picture behind it a keyframe or so at most, never to 0:00.
            QVERIFY2(lowest > expected - 30, qPrintable(QStringLiteral("down to %1 of %2:").arg(lowest).arg(expected) + seen));
            // And the keyframe seeks are made: mpv follows the key.
            QVERIFY2(std::abs(timePos(player) - expected) < 30,
                     qPrintable(QStringLiteral("mpv at %1 of %2:").arg(timePos(player)).arg(expected) + seen));
            // Let go: lands exactly there.
            player.finishSeek();
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            QTRY_VERIFY2_WITH_TIMEOUT(std::abs(timePos(player) - expected) < 0.15,
                                      qPrintable(QStringLiteral("at %1 of %2").arg(timePos(player)).arg(expected)),
                                      kTimeoutMs);
        }
        {
            // Left pressed three times during the wait (keyframe seeks, as
            // keys that come while a seek runs make), then nothing: the
            // wait ends on its own once mpv has read that far, and goes
            // there.
            MpvPlayer player(MpvPlayer::Mode::Headless);
            showLog(player);
            QVERIFY(loadAndWait(player));
            for (int i = 0; i < 3; ++i)
                player.seekRelative(-5, /*exact=*/false);
            QTRY_VERIFY_WITH_TIMEOUT(readTo(player) > 8785, 3 * kTimeoutMs);
            QTRY_VERIFY2_WITH_TIMEOUT(std::abs(timePos(player) - 8785) < 30 && std::abs(player.position() - 8785) < 30,
                                      qPrintable(QStringLiteral("mpv at %1, shown %2")
                                                     .arg(timePos(player))
                                                     .arg(player.position())),
                                      kTimeoutMs);
        }
        for (const int presses : {0, 3}) {
            // A drag of the bar into what mpv has read (a keyframe seek)
            // while the seek waits, plain or with Left pressed: it goes
            // now, in the wait's place, and mpv shows it.
            MpvPlayer player(MpvPlayer::Mode::Headless);
            showLog(player);
            QVERIFY(loadAndWait(player));
            for (int i = 0; i < presses; ++i)
                player.seekRelative(-5, /*exact=*/false);
            QTRY_VERIFY_WITH_TIMEOUT(readTo(player) > 150, kTimeoutMs);
            QVERIFY2(player.isSeeking() && player.position() == 8800 - 5 * presses,
                     qPrintable(QStringLiteral("the wait ended before mpv read 2:30: at %1").arg(player.position())));
            player.seekTo(100, /*exact=*/false);
            QTRY_VERIFY2_WITH_TIMEOUT(std::abs(timePos(player) - 100) < 10,
                                      qPrintable(QStringLiteral("%1 presses: mpv at %2, shown %3")
                                                     .arg(presses)
                                                     .arg(timePos(player))
                                                     .arg(player.position())),
                                      kTimeoutMs);
            QVERIFY2(std::abs(player.position() - 100) < 10, qPrintable(QString::number(player.position())));
        }
    }

    // A raw Motion JPEG file's seek waits for its first picture
    // (MpvPlayer::seekTo()), as a seek waits for a long recording's reading
    // (above), and a key held back meanwhile counts back from the waiting
    // place: once the picture is there, the way the seeks go counts from
    // it, not from the waiting place, or the keyframe seek isn't made.
    void aKeyHeldBackWhileASeekWaitsForTheFirstPictureGoesBack()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("camera.mjpeg"));
        QVERIFY(writeFile(path, motionJpeg({{picture("jpeg_64x36.mjpeg"), 7500}})));   // 300 s
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        const auto mpvAt = [&] { return player.getMpvProperty(QStringLiteral("time-pos")).toDouble(); };
        bool loaded = false;
        QMetaObject::Connection once;
        once = connect(&player, &MpvPlayer::fileLoaded, this, [&] {
            disconnect(once);
            loaded = true;
            player.seekTo(200, true);
        });
        QTest::qWait(50);   // as rawMotionJpegSeekWaitForTheFirstPictureEnds
        player.holdPlaybackRestartsForTests(true);
        auto unhold = qScopeGuard([&] { player.holdPlaybackRestartsForTests(false); });
        player.pause();
        player.load(path);
        QVERIFY(QTest::qWaitFor([&] { return loaded; }, kTimeoutMs));
        QTest::qWait(300);
        QVERIFY(player.isSeeking() && mpvAt() < 1.0);
        for (int i = 0; i < 3; ++i)
            player.seekRelative(-5, /*exact=*/false);
        QCOMPARE(player.position(), 185.0);
        unhold.dismiss();
        player.holdPlaybackRestartsForTests(false);   // the first picture: the seek goes
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(mpvAt() - 185) < 1,
                                  qPrintable(QStringLiteral("mpv at %1, shown %2").arg(mpvAt()).arg(player.position())),
                                  kTimeoutMs);
        QVERIFY2(std::abs(player.position() - 185) < 1, qPrintable(QString::number(player.position())));
    }

    // A seek that waited (for a long recording's reading, or a raw Motion
    // JPEG file's first picture) counts its way from where the sound or
    // picture is, as it goes; every seek after it counts from the place
    // asked for again (MpvPlayer::seekTo()). Counted from the picture past
    // the wait, a keyframe drag in the next film, its keyframes far apart,
    // moved the picture against the drag: from 0:25 back to 0:22.5, with
    // the picture at 0:20, the seek went "forward" from the picture, and
    // was made, to the keyframe at 0:40 (MpvPlayer::startSeek()).
    void aKeyframeDragAfterAReadingWaitStaysWithThePicture()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString radio = dir.filePath(QStringLiteral("radio.opus"));
        QVERIFY(writeChainedOgg(media("tone.opus"), radio, {30 * 60, 30 * 60}));
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        const auto readTo = [&] {
            return player.getMpvProperty(QStringLiteral("demuxer-cache-state"))
                .toMap()
                .value(QStringLiteral("cache-end"))
                .toDouble();
        };
        // Loads the recording paused, and seeks to 58:20 as it loads (Undo's
        // way back): the seek waits for mpv's reading, and goes on its own
        // once mpv has read that far.
        bool loaded = false;
        double readAtLoad = -1;
        QMetaObject::Connection once;
        once = connect(&player, &MpvPlayer::fileLoaded, this, [&] {
            disconnect(once);
            loaded = true;
            readAtLoad = readTo();
            player.seek(3500);
        });
        player.pause();
        player.load(radio);
        QVERIFY(QTest::qWaitFor([&] { return loaded; }, kTimeoutMs));
        QVERIFY2(readAtLoad < 3500 && player.isSeeking() && player.position() == 3500.0,
                 qPrintable(QStringLiteral("no wait: mpv had read to %1").arg(readAtLoad)));
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), 3 * kTimeoutMs);
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.getMpvProperty(QStringLiteral("time-pos")).toDouble() - 3500) < 1,
                                  "the waiting seek went elsewhere", kTimeoutMs);
        keyframeDragStaysWithThePicture(player);
    }

    // The same after a reading wait that ran out (its limit cut to 1 ms):
    // the seek goes as far as mpv has read, short of the place asked for.
    // On a busy computer a late look may find it all read: then it is tried
    // again.
    void aKeyframeDragAfterAReadingWaitThatRanOutStaysWithThePicture()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString radio = dir.filePath(QStringLiteral("radio.opus"));
        QVERIFY(writeChainedOgg(media("tone.opus"), radio, {30 * 60, 30 * 60}));
        mpvtesthooks::setReadingWaitLimit(1);
        const auto undo = qScopeGuard([] { mpvtesthooks::setReadingWaitLimit(0); });
        QString seen;
        for (int attempt = 1; attempt <= 3; ++attempt) {
            MpvPlayer player(MpvPlayer::Mode::Headless);
            showLog(player);
            player.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
            bool loaded = false;
            QMetaObject::Connection once;
            once = connect(&player, &MpvPlayer::fileLoaded, this, [&] {
                disconnect(once);
                loaded = true;
                player.seek(3500);
            });
            player.pause();
            player.load(radio);
            QVERIFY(QTest::qWaitFor([&] { return loaded; }, kTimeoutMs));
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), 3 * kTimeoutMs);
            QTRY_VERIFY_WITH_TIMEOUT(player.getMpvProperty(QStringLiteral("time-pos")).toDouble() > 0, kTimeoutMs);
            const double at = player.getMpvProperty(QStringLiteral("time-pos")).toDouble();
            seen += QStringLiteral(" landed at %1;").arg(at);
            if (at > 3499)
                continue;   // read that far before the look: not the limit
            keyframeDragStaysWithThePicture(player);
            return;
        }
        QFAIL(qPrintable(QStringLiteral("mpv read to 58:20 before each look:") + seen));
    }

    // The same after a seek that waited for a raw Motion JPEG file's first
    // picture (as aKeyHeldBackWhileASeekWaitsForTheFirstPictureGoesBack).
    void aKeyframeDragAfterAFirstPictureWaitStaysWithThePicture()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("camera.mjpeg"));
        QVERIFY(writeFile(path, motionJpeg({{picture("jpeg_64x36.mjpeg"), 7500}})));   // 300 s
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        const auto mpvAt = [&] { return player.getMpvProperty(QStringLiteral("time-pos")).toDouble(); };
        bool loaded = false;
        QMetaObject::Connection once;
        once = connect(&player, &MpvPlayer::fileLoaded, this, [&] {
            disconnect(once);
            loaded = true;
            player.seekTo(200, true);
        });
        QTest::qWait(50);   // as rawMotionJpegSeekWaitForTheFirstPictureEnds
        player.holdPlaybackRestartsForTests(true);
        auto unhold = qScopeGuard([&] { player.holdPlaybackRestartsForTests(false); });
        player.pause();
        player.load(path);
        QVERIFY(QTest::qWaitFor([&] { return loaded; }, kTimeoutMs));
        QTest::qWait(100);
        QVERIFY2(player.isSeeking() && mpvAt() < 1.0, "no wait for the first picture");
        unhold.dismiss();
        player.holdPlaybackRestartsForTests(false);   // the first picture: the seek goes
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(mpvAt() - 200) < 1,
                                  qPrintable(QStringLiteral("mpv at %1").arg(mpvAt())), kTimeoutMs);
        keyframeDragStaysWithThePicture(player);
    }

    // A chained Ogg file (an internet radio recording: each song an Opus
    // or Vorbis stream of its own, one after another) plays every song, and
    // can be seeked in. FFmpeg plays such a file through, but once it has
    // seeked in it (mpv seeks to the start as it turns the sound on), it
    // reads no further than the first stream: the file ended after its
    // first song. Read straight through, held whole by mpv
    // (LocalStreams.h, isChainedOgg()), it plays to its end, and a seek
    // lands among what mpv holds. The sound goes to a file as fast as mpv
    // decodes it.
    void chainedOggPlaysEverySong()
    {
        const QString chained = media("chained.opus");
        QVERIFY(localstreams::isChainedOgg(chained));
        QVERIFY(!localstreams::isChainedOgg(media("tone.opus")));
        QVERIFY(!localstreams::isChainedOgg(media("tone.mp3")));
        QVERIFY(localstreams::routeFor(media("tone.opus")).url.isEmpty());
        const localstreams::Route route = localstreams::routeFor(chained);
        QCOMPARE(route.url, realaudio1::linearStreamUrl(chained));
        QVERIFY(route.readWhole);
        QVERIFY(!realaudio1::isStreamUrl(route.url));   // the seek bar works

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // Under another Ogg name, the same. A file joined from one stream
        // twice has one serial number throughout, no stream other than the
        // one it starts with: it is read as it is.
        const QString renamed = dir.filePath(QStringLiteral("radio.ogg"));
        QVERIFY(QFile::copy(chained, renamed));
        QVERIFY(localstreams::isChainedOgg(renamed));
        const QString twice = dir.filePath(QStringLiteral("twice.opus"));
        {
            QFile in(media("tone.opus"));
            QFile out(twice);
            QVERIFY(in.open(QIODevice::ReadOnly) && out.open(QIODevice::WriteOnly));
            const QByteArray one = in.readAll();
            QVERIFY(out.write(one + one) == 2 * one.size());
        }
        QVERIFY(!localstreams::isChainedOgg(twice));

        const QString out = dir.filePath(QStringLiteral("heard.raw"));
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        for (const auto &[name, value] : {std::pair{"ao", "pcm"}, {"ao-pcm-file", nullptr},
                                          {"ao-pcm-waveheader", "no"}, {"audio-format", "s16"},
                                          {"audio-channels", "mono"}, {"audio-samplerate", "8000"}}) {
            const QByteArray v = value ? QByteArray(value) : out.toUtf8();
            QVERIFY2(mpv_set_option_string(player.handle(), name, v.constData()) >= 0, name);
        }
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.load(chained);
        QVERIFY(loaded.wait(kTimeoutMs));
        QCOMPARE(loaded.first().first().toString(), chained);   // by its own name
        QTRY_VERIFY_WITH_TIMEOUT(ended.count() > 0, 3 * kTimeoutMs);
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        // Both songs: 3 s. (Headless, with its sound to a file, mpv makes no
        // seek as it starts, and plays both either way; in the app's window
        // it does, and the format check's chained clips ended after the
        // first song. The length and the seek below tell the difference
        // here: read as it is, mpv says 1.5 s, and the seek fails.)
        const auto heardSeconds = [&] { return QFileInfo(out).size() / 2 / 8000.0; };
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(heardSeconds() - 3.0) < 0.1,
                                  qPrintable(QStringLiteral("heard %1 s of 3").arg(heardSeconds())), 3000);

        // Seeked into the second song, it plays from there.
        MpvPlayer seeker(MpvPlayer::Mode::Headless);
        showLog(seeker);
        seeker.setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        QSignalSpy seekLoaded(&seeker, &MpvPlayer::fileLoaded);
        QSignalSpy restarted(&seeker, &MpvPlayer::playbackRestarted);
        seeker.pause();
        seeker.load(chained);
        QVERIFY(seekLoaded.wait(kTimeoutMs));
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(seeker.duration() - 3.0) < 0.1,
                                  qPrintable(QString::number(seeker.duration())), kTimeoutMs);
        QVERIFY(seeker.canSeek());
        QTRY_VERIFY_WITH_TIMEOUT(restarted.count() > 0, kTimeoutMs);
        restarted.clear();
        seeker.seekTo(2.2, /*exact=*/true);
        QTRY_VERIFY_WITH_TIMEOUT(restarted.count() > 0, kTimeoutMs);
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(seeker.position() - 2.2) < 0.15,
                                  qPrintable(QString::number(seeker.position())), kTimeoutMs);
    }

    // A TV or screen recording saved as MPEG-TS that grew while it was
    // open, then stopped (nothing written for a while): Right past its end
    // shows its last picture at once, and the bar spans all of it, whether
    // mpv read what came as it came (paused near the old end) or not
    // (paused far from it). Before, mpv's own reader, once it had seen the
    // file grow, waited at its end for more of it ("File is apparently
    // being appended to"): the skip from far before landed 14 s later, and
    // short of the end (20 s of 25: FFmpeg's length, from the file as it
    // opened, grew only as mpv read past it, and a seek went no further);
    // and from near the old end Right went no further than that (12.7 s of
    // 25), held there as at an end. In the real app, Right after Right
    // stopped at 15 s of a 30 s recording. Such a recording is now read
    // through the app's stream that waits at its end only while the file
    // still grows (GrowingMatroska.h, tsStreamUrl()), and its length is
    // looked at as it grows (MpvPlayer::lookForTsGrowth()). Played to its
    // end, it ends there as soon.
    void tsSkipToAStoppedRecordingsEndLandsAtOnce_data()
    {
        QTest::addColumn<bool>("readOn");   // mpv read what came since as it came
        QTest::newRow("read as it came") << true;
        QTest::newRow("paused far from it") << false;
    }

    void tsSkipToAStoppedRecordingsEndLandsAtOnce()
    {
        QFETCH(bool, readOn);
        // Stopped once nothing has been written for 1.2 s, not the app's
        // 3 s (growingmkv::kStillComingMs), to spare the wait: what is
        // tested is that the end is met at once after it. (Over a second:
        // a stream that took a growth it met only at the skip for one just
        // now waited that long there.)
        constexpr int kStillComing = 1200;
        growingmkv::setStillComingForTests(kStillComing);
        const auto stillComingBack = qScopeGuard([] { growingmkv::setStillComingForTests(0); });
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // 12 s of H.264 with B-frames, a keyframe every second, and MP2
        // sound, as a TV recording.
        const QByteArray whole = picture("tv_recording_12s.ts");
        const qsizetype cut = whole.size() / 2 / 188 * 188;

        // Its whole length as mpv says it, from the whole file written long
        // ago (read as any file is).
        double wholeSeconds = 0;
        {
            const QString old = dir.filePath(QStringLiteral("whole.ts"));
            QVERIFY(writeFile(old, whole));
            QFile file(old);
            QVERIFY(file.open(QIODevice::ReadWrite));
            QVERIFY(file.setFileTime(QDateTime::currentDateTime().addSecs(-3600), QFileDevice::FileModificationTime));
            file.close();
            QVERIFY(localstreams::routeFor(old).url.isEmpty());
            MpvPlayer player(MpvPlayer::Mode::Headless);
            QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
            player.pause();
            player.load(old);
            QVERIFY(loaded.wait(kTimeoutMs));
            QTRY_VERIFY_WITH_TIMEOUT(player.duration() > 10, kTimeoutMs);
            wholeSeconds = player.duration();
        }

        const QString path = dir.filePath(QStringLiteral("recording.ts"));
        QVERIFY(writeFile(path, whole.left(cut)));
        QVERIFY(growingmkv::isTsStreamUrl(localstreams::routeFor(path).url));
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setHoldAtEnd(true);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.pause();
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.duration() > 3, kTimeoutMs);
        const double firstSeconds = player.duration();
        QVERIFY2(firstSeconds < wholeSeconds - 5, qPrintable(QString::number(firstSeconds)));
        // Paused a second before the old end, where mpv has read to it, or
        // half a second in.
        player.seekTo(readOn ? firstSeconds - 1 : 0.5, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        // The rest written.
        {
            QFile grows(path);
            QVERIFY(grows.open(QIODevice::Append));
            QCOMPARE(grows.write(whole.mid(cut)), whole.size() - cut);
        }
        QElapsedTimer sinceWritten;
        sinceWritten.start();
        // Its length grows to all of it within a look or two (a second each).
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - wholeSeconds) < 0.1,
                                  qPrintable(QStringLiteral("%1 s of %2 s").arg(player.duration()).arg(wholeSeconds)),
                                  5000);
        if (readOn) {
            // Right into what came: past the old end.
            player.seekRelative(5, true);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            QVERIFY2(player.shownPosition() > firstSeconds + 3,
                     qPrintable(QStringLiteral("at %1 s, %2 s at first").arg(player.shownPosition()).arg(firstSeconds)));
            player.seekTo(wholeSeconds - 2, true);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        }
        // Stopped: nothing written for longer than a recording's pause
        // between writes (kStillComing, as above).
        QTest::qWait(int(std::max<qint64>(0, kStillComing + 300 - sinceWritten.elapsed())));

        // Right past its end (or the bar taken past it, from far before):
        // to its last picture, shown within a second. (From far before,
        // where mpv has read none of the end, FFmpeg finds a place by the
        // file's clock, here after its last keyframe, and mpv took the seek
        // back to the last frame before the length it knows: 0.8 s before
        // the last picture, until the seek went again from further back.)
        QElapsedTimer took;
        took.start();
        if (readOn)
            player.seekRelative(5, true);
        else
            player.seekTo(wholeSeconds + 3, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), 30000);
        // (Where mpv then goes back to an earlier picture on its own, the
        // player takes it to the last one 50 ms later: checkOwnSeek().)
        const auto away = [&] { return std::abs(player.shownPosition() - wholeSeconds); };
        QTRY_VERIFY2_WITH_TIMEOUT(!player.isSeeking() && away() < 0.1,
                                  qPrintable(QStringLiteral("at %1 s of %2 s").arg(player.shownPosition()).arg(wholeSeconds)),
                                  1000);
        const qint64 ms = took.elapsed();
        qInfo("landed after %lld ms, at %.3f s", ms, player.shownPosition());
        QVERIFY2(ms < 1000, qPrintable(QStringLiteral("landed after %1 ms").arg(ms)));

        // Played from half a second before its end: it ends there, as soon.
        // Taken back there while still held, and only then let go: the
        // skip above may stop where mpv itself holds the end (its
        // eof-reached, its own seek to the last frame), and a hold let go
        // there ends the file at once, as it should (the list goes on to a
        // file added then, MainWindow::updateNavigation()). The seek back
        // was then refused, nothing was left to play, and the wait for the
        // end ran into Qt Test's time-out on a busy computer (about 1 run
        // in 12 with all cores busy).
        player.seekTo(wholeSeconds - 0.5, true);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), 30000);
        QVERIFY2(ended.isEmpty() && !player.isIdle(), "the file ended at the seek back");
        QVERIFY2(std::abs(player.shownPosition() - (wholeSeconds - 0.5)) < 0.1,
                 qPrintable(QStringLiteral("at %1 s of %2 s").arg(player.shownPosition()).arg(wholeSeconds)));
        player.setHoldAtEnd(false);
        took.restart();
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(ended.count() > 0, 30000);
        qInfo("ended after %lld ms", took.elapsed());
        QVERIFY2(took.elapsed() < 1500, qPrintable(QStringLiteral("ended after %1 ms").arg(took.elapsed())));
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
    }

    // A TS recording read through the app's stream (as above) opens at
    // once, also one written to just now: FFmpeg reads to its end as it
    // opens it (for its length), and the stream waits for more there only
    // once it has seen the file grow. A wait there for any file written
    // within the last 3 s made its first picture 2.9 s late in the real
    // app. And one that goes on growing as it plays plays on into what came.
    void tsRecordingOpensAtOnceAndPlaysOnAsItGrows()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray whole = picture("tv_recording_12s.ts");
        const qsizetype piece = whole.size() / 12 / 188 * 188;   // about a second of it
        const QString path = dir.filePath(QStringLiteral("recording.ts"));
        {
            // Written just now, as it opens.
            QVERIFY(writeFile(path, whole.left(piece * 5)));
            QVERIFY(growingmkv::isTsStreamUrl(localstreams::routeFor(path).url));
            MpvPlayer player(MpvPlayer::Mode::Headless);
            QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
            QElapsedTimer took;
            took.start();
            player.pause();
            player.load(path);
            QVERIFY(loaded.wait(kTimeoutMs));
            qInfo("loaded after %lld ms", took.elapsed());
            QVERIFY2(took.elapsed() < 1500, qPrintable(QStringLiteral("loaded after %1 ms").arg(took.elapsed())));
        }

        // The recording goes on: a second of it written every 0.25 s, from
        // before it opens.
        qsizetype written = piece * 2;
        QVERIFY(writeFile(path, whole.left(written)));
        QTimer writer;
        writer.setInterval(250);
        connect(&writer, &QTimer::timeout, [&] {
            QFile grows(path);
            if (written >= whole.size() || !grows.open(QIODevice::Append))
                return;
            const qsizetype n = std::min(piece, whole.size() - written);
            grows.write(whole.mid(written, n));
            written += n;
        });
        writer.start();
        QTest::qWait(300);
        QVERIFY(growingmkv::isTsStreamUrl(localstreams::routeFor(path).url));
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.load(path);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.duration() > 1, kTimeoutMs);
        const double firstSeconds = player.duration();
        // Plays on past what was there as it opened, and the bar with it.
        QTRY_VERIFY2_WITH_TIMEOUT(player.position() > firstSeconds + 3,
                                  qPrintable(QStringLiteral("at %1 s, %2 s at first").arg(player.position()).arg(firstSeconds)),
                                  kTimeoutMs);
        QVERIFY2(player.duration() > firstSeconds + 5, qPrintable(QString::number(player.duration())));
        player.pause();
    }

    // An MPEG-TS file joined byte-wise from pieces whose clocks start again
    // at each join (a stream download stitched together; here the test
    // data's 2 s at 640x360, then 20 s at 480x360, each piece's times from
    // 1.4 s). FFmpeg takes its length from the head and the tail: mpv said
    // 20.2 s, a skip to 21 s landed at 20.1 s, and one to 1 s landed in the
    // second piece, whose own times start there too. Read through the
    // stream that moves each later piece's times on (TsJoins.h), it shows
    // its whole length (21.6 s: its last picture shows at 21.5 s); skips
    // past the join, and back before it, land where they were asked to, on
    // that piece's picture; and played through the join, its clock runs on.
    void aJoinedTsKeepsOneClock()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString joined = dir.filePath(QStringLiteral("download.ts"));
        QVERIFY(QFile::copy(media("color_640x360_then_480x360.ts"), joined));
        const auto writtenAgo = [&](qint64 seconds) {
            QFile file(joined);
            return file.open(QIODevice::ReadWrite)
                && file.setFileTime(QDateTime::currentDateTimeUtc().addSecs(-seconds),
                                    QFileDevice::FileModificationTime);
        };
        // Just written, it may still be growing (a download): read as it
        // is, through the stream that waits at its end only once it grows.
        QVERIFY(writtenAgo(0));
        QCOMPARE(localstreams::routeFor(joined).url, growingmkv::tsStreamUrl(joined));
        QVERIFY(writtenAgo(60));
        QVERIFY(tsjoin::checkFile(joined).needed());
        QCOMPARE(localstreams::routeFor(joined).url, tsjoin::streamUrl(joined));
        QVERIFY(localstreams::routeFor(media("seek_gop10s.ts")).url.isEmpty());   // an ordinary one

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.pause();
        player.load(joined);
        QVERIFY(loaded.wait(kTimeoutMs));
        QCOMPARE(loaded.first().first().toString(), joined);   // by its own name
        const QString opened = player.getMpvProperty(QStringLiteral("stream-open-filename")).toString();
        QVERIFY2(tsjoin::isStreamUrl(opened), qPrintable(opened));
        QTRY_VERIFY2_WITH_TIMEOUT(player.duration() > 21.3 && player.duration() < 22.3,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        QVERIFY(player.canSeek());
        QVERIFY(player.clockRuns());
        QTRY_VERIFY_WITH_TIMEOUT(restarted.count() > 0, kTimeoutMs);

        // Each skip in turn, paused: where it lands, and the picture there.
        for (const double to : {10.0, 21.0, 1.0, 15.5, 0.6, 3.0}) {
            restarted.clear();
            player.seekTo(to, /*exact=*/true);
            QTRY_VERIFY_WITH_TIMEOUT(restarted.count() > 0, kTimeoutMs);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            // A picture every 0.2 s before the join, every 0.5 s after.
            QVERIFY2(std::abs(player.position() - to) < 0.3,
                     qPrintable(QStringLiteral("a skip to %1 s landed at %2 s").arg(to).arg(player.position())));
            const QSize picture = to < 2.0 ? QSize(640, 360) : QSize(480, 360);
            QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), picture, kTimeoutMs);
        }

        // From 1 s on, four times as fast, through the join: the clock never
        // falls back, and it plays to the end (where the time goes: 0).
        restarted.clear();
        player.seekTo(1.0, /*exact=*/true);
        QTRY_VERIFY_WITH_TIMEOUT(restarted.count() > 0, kTimeoutMs);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QSignalSpy clock(&player, &MpvPlayer::positionChanged);
        player.setMpvProperty(QStringLiteral("speed"), 4.0);
        player.play();
        QVERIFY(ended.wait(3 * kTimeoutMs));
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        QList<double> times{1.0};
        for (const QList<QVariant> &signal : clock)
            times.append(signal.first().toDouble());
        while (times.size() > 1 && times.last() == 0.0)
            times.removeLast();
        QStringList shown;
        for (const double at : times)
            shown.append(QString::number(at, 'f', 2));
        for (qsizetype i = 1; i < times.size(); ++i)
            QVERIFY2(times[i] >= times[i - 1] - 0.05, qPrintable(QStringLiteral("the clock fell back: ") + shown.join(' ')));
        QVERIFY2(times.last() > 21.0, qPrintable(QStringLiteral("the clock stopped short: ") + shown.join(' ')));
    }

    // A raw recording of several TV channels: the first is off the air (its
    // map names a picture that never comes), and the third has a clock two
    // hours ahead. The second plays, from 0:00, as long as it lasts, and a
    // skip lands. (A newer mpv didn't open it; without its first channel, it
    // started at two hours.)
    void recordingOfSeveralChannelsPlaysTheFirstWithAPicture()
    {
        QFile in(media("tv_mpeg2_8s.ts"));
        QVERIFY(in.open(QIODevice::ReadOnly));
        const QByteArray one = in.readAll();
        const auto pidOf = [](const char *p) { return (p[1] & 0x1F) << 8 | quint8(p[2]); };
        const auto putPid = [](char *b, int pid) {
            b[0] = char((b[0] & 0xE0) | pid >> 8);
            b[1] = char(pid);
        };
        // The table in the packet `p`, one section after a pointer of 0,
        // changed by `change` (from its first byte to its check).
        const auto changeTable = [](QByteArray &p, const std::function<void(QByteArray &)> &change) {
            QByteArray s = p.mid(5, 3 + ((p[6] & 0x0F) << 8 | quint8(p[7])) - 4);
            change(s);
            s[1] = char(0xB0 | (s.size() + 1) >> 8);
            s[2] = char(s.size() + 1);
            quint32 crc = 0xFFFFFFFF;
            for (const char c : std::as_const(s)) {
                crc ^= quint32(quint8(c)) << 24;
                for (int i = 0; i < 8; ++i)
                    crc = crc & 0x80000000 ? crc << 1 ^ 0x04C11DB7 : crc << 1;
            }
            for (int shift = 24; shift >= 0; shift -= 8)
                s += char(crc >> shift);
            p = (p.left(5) + s).leftJustified(188, '\xFF');
        };
        constexpr int kMap = 0x1000, kApart = 0x400;   // from one channel's PIDs to the next one's
        const auto channel = [&](QByteArray p, int number) {   // a packet of `one`, as that channel's
            const int apart = (number - 1) * kApart;
            const int pid = pidOf(p.constData());
            putPid(p.data() + 1, pid + apart);
            if (pid == kMap) {
                changeTable(p, [&](QByteArray &map) {
                    map[4] = char(number);
                    putPid(map.data() + 8, pidOf(map.constData() + 7) + apart);
                    for (qsizetype at = 12; at + 5 <= map.size(); at += 5 + quint8(map[at + 4]))
                        putPid(map.data() + at + 1, pidOf(map.constData() + at) + apart);
                });
            }
            return p;
        };
        tsjoin::Fix ahead;
        ahead.packetSize = 188;
        ahead.joins = {{0, 7200LL * 90000}};
        QByteArray all;
        for (qsizetype at = 0; at < one.size(); at += 188) {
            QByteArray p = one.mid(at, 188);
            const int pid = pidOf(p.constData());
            if (pid == 0) {
                changeTable(p, [&](QByteArray &list) {
                    list.truncate(8);
                    for (int number = 1; number <= 3; ++number) {
                        const int map = kMap + (number - 1) * kApart;
                        list += QByteArray{} + '\0' + char(number) + char(0xE0 | map >> 8) + char(map);
                    }
                });
                all += p;
            } else if (pid == kMap || (pid >= 0x20 && pid < 0x1FFF)) {
                if (pid == kMap)
                    all += channel(p, 1);
                all += channel(p, 2);
                QByteArray third = channel(p, 3);
                tsjoin::apply(ahead, 0, third.data(), third.size());
                all += third;
            }
        }
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("multiplex.ts"));
        QVERIFY(writeAsOf(path, all, 60));
        QCOMPARE(tsjoin::checkFile(path).programme, 2);

        MpvPlayer player(MpvPlayer::Mode::Headless);
        player.pause();
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.load(path);
        QTRY_VERIFY_WITH_TIMEOUT(!loaded.isEmpty() && player.duration() > 0, kTimeoutMs);
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize().height(), 90, kTimeoutMs);
        QVERIFY2(std::abs(player.duration() - 8.0) < 0.3, qPrintable(QString::number(player.duration())));
        QVERIFY2(player.position() < 0.3, qPrintable(QString::number(player.position())));
        QCOMPARE(player.getMpvProperty(QStringLiteral("track-list/count")).toInt(), 2);
        player.seekTo(5.0, /*exact=*/true);
        // (To the picture, or up to a group of them later, 0.48 s: as this
        // mpv does in that channel's own file.)
        QTRY_VERIFY2_WITH_TIMEOUT(!player.isSeeking() && std::abs(player.position() - 5.0) < 0.5,
                                  qPrintable(QString::number(player.position())), kTimeoutMs);
#ifdef Q_OS_LINUX
        // From a network folder it is read far ahead, as mpv reads any file
        // there but one that comes through the app's stream: with 1 s of it
        // held, each short stall of the network stopped the picture.
        s_allOnNetworkDrive = true;
        const auto localAgain = qScopeGuard([] { s_allOnNetworkDrive = false; });
        loaded.clear();
        player.load(path);
        QTRY_VERIFY_WITH_TIMEOUT(!loaded.isEmpty(), kTimeoutMs);
        QCOMPARE(player.getMpvProperty(QStringLiteral("cache")).toString(), QStringLiteral("true"));   // not "auto"
#endif
    }

    /// An HDR10 file that lost its colour tags gets its colours back for
    /// itself alone (MpvPlayer::checkUntaggedHdr()). The app asks mpv whether
    /// it is Dolby Vision first; if Next comes before the window reads the
    /// answer, the answer is no longer about the file playing: the next file
    /// keeps its own colours.
    void untaggedHdrColoursDontGoToTheNextFile()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        VP_NEEDS_HDR_DATA_FILTER(player);
        const QString sdr = media("hdr_sdr_control.mp4");
        untaggedHdrAnswerAfter(
            player, [&] { player.load(sdr); }, [&] { return holdmpv::untilPlaying(player, sdr, 100); });
        if (QTest::currentTestFailed())
            return;
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(!shownTransfer(player).isEmpty(), kTimeoutMs);
        QTest::qWait(300);   // a filter set late would show by now
        QCOMPARE(videoFilters(player), QString());
        QCOMPARE(shownTransfer(player), QStringLiteral("bt.1886"));
    }

    /// The same with a stop (Clear playlist) in place of Next: no filter is
    /// left behind for every later file.
    void untaggedHdrColoursDontOutliveAStop()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        VP_NEEDS_HDR_DATA_FILTER(player);
        untaggedHdrAnswerAfter(
            player, [&] { player.stop(); },
            // mpv says idle as it takes the stop, before it has closed the
            // file: wait until no file is left as well.
            [&] {
                return player.getMpvProperty(QStringLiteral("idle-active")).toBool()
                       && !player.getMpvProperty(QStringLiteral("path")).isValid();
            });
        if (QTest::currentTestFailed())
            return;
        QTest::qWait(300);
        QCOMPARE(videoFilters(player), QString());
        const QString sdr = media("hdr_sdr_control.mp4");
        player.load(sdr);
        QVERIFY(holdmpv::untilPlaying(player, sdr));
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(!shownTransfer(player).isEmpty(), kTimeoutMs);
        QTest::qWait(300);
        QCOMPARE(videoFilters(player), QString());
        QCOMPARE(shownTransfer(player), QStringLiteral("bt.1886"));
    }

    /// Played to the end of the question, the untagged clip is shown as
    /// HDR10, and the SDR file after it as SDR (the two tests above are only
    /// worth something if this holds).
    void untaggedHdrColoursForTheirFileAlone()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        VP_NEEDS_HDR_DATA_FILTER(player);
        QTRY_VERIFY_WITH_TIMEOUT(player.isIdle(), kTimeoutMs);
        player.load(media("hdr_pq_untagged.mkv"));
        QTRY_COMPARE_WITH_TIMEOUT(shownTransfer(player), QStringLiteral("pq"), kTimeoutMs);
        QCOMPARE(videoFilters(player), QStringLiteral("format"));
        const QString sdr = media("hdr_sdr_control.mp4");
        player.load(sdr);
        QVERIFY(holdmpv::untilPlaying(player, sdr));
        QTRY_COMPARE_WITH_TIMEOUT(shownTransfer(player), QStringLiteral("bt.1886"), kTimeoutMs);
        QCOMPARE(videoFilters(player), QString());
    }

    /// An untagged HDR10 file with a crop or odd-shaped pixels gets its
    /// colours and keeps the picture it would have had with its tags: the
    /// part, the shape, and the size the window works from. mpv's colour
    /// filter works the shape out again from the frame it gets, which went
    /// wrong after a container's crop (448x140 for 320x140), with the
    /// container's pixel shape (280x140 for 420x140), and with a crop left
    /// as mpv's mark (411x140 for 320x140).
    void untaggedHdrColoursKeepTheShape_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<bool>("nameTheAppSkips");
        QTest::addColumn<QString>("filters");
        QTest::addColumn<QSize>("shown");
        // 320x180 HEVC, 20 lines off top and bottom (Matroska PixelCrop).
        QTest::newRow("Matroska crop") << QStringLiteral("hdr_pq_untagged_pixelcrop.mkv") << false
                                       << QStringLiteral("lavfi-crop,format") << QSize(320, 140);
        // The same with a display size of 480x180: pixels half again as wide.
        QTest::newRow("Matroska crop, wide pixels from the display size")
            << QStringLiteral("hdr_pq_untagged_wide_pixelcrop.mkv") << false << QStringLiteral("lavfi-crop,format")
            << QSize(480, 140);
        // MP4: pixels 3:2 from the container (pasp), a 280x140 clean aperture.
        QTest::newRow("MP4 pixel shape and clean aperture") << QStringLiteral("hdr_pq_untagged_pasp_clap.mp4") << false
                                                            << QStringLiteral("lavfi-crop,format") << QSize(420, 140);
        // The Matroska crop under a name the app doesn't look into: mpv
        // crops by its own mark.
        QTest::newRow("crop left to mpv's mark") << QStringLiteral("hdr_pq_untagged_pixelcrop.mkv") << true
                                                 << QStringLiteral("format") << QSize(320, 140);
    }
    void untaggedHdrColoursKeepTheShape()
    {
        QFETCH(QString, file);
        QFETCH(bool, nameTheAppSkips);
        QFETCH(QString, filters);
        QFETCH(QSize, shown);
        QString path = media(file.toUtf8().constData());
        QTemporaryDir dir;
        if (nameTheAppSkips) {
            QVERIFY(dir.isValid());
            path = dir.filePath(QStringLiteral("cropped.bin"));
            QVERIFY(QFile::copy(media(file.toUtf8().constData()), path));
        }
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        VP_NEEDS_HDR_DATA_FILTER(player);
        player.pause();
        player.load(path);
        QTRY_COMPARE_WITH_TIMEOUT(shownTransfer(player), QStringLiteral("pq"), kTimeoutMs);
        QTest::qWait(300);   // a late size report would be in by now
        QCOMPARE(videoFilters(player), filters);
        QCOMPARE(QSize(player.getMpvProperty(QStringLiteral("video-out-params/dw")).toInt(),
                       player.getMpvProperty(QStringLiteral("video-out-params/dh")).toInt()),
                 shown);
        QCOMPARE(player.videoSize(), shown);
    }

    /// An untagged HDR10 file shown as a flat VR view (by its name: a copy
    /// named "_180_LR") gets its colours before the view, from the frames
    /// it is made of: the view still shows, at its size.
    void untaggedHdrColoursComeBeforeTheFlatVrView()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("hdr_180_LR.mkv"));
        QVERIFY(QFile::copy(media("hdr_pq_untagged.mkv"), path));
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        VP_NEEDS_HDR_DATA_FILTER(player);
        player.pause();
        player.load(path);
        QTRY_COMPARE_WITH_TIMEOUT(shownTransfer(player), QStringLiteral("pq"), kTimeoutMs);
        QTest::qWait(300);   // a late size report would be in by now
        QCOMPARE(videoFilters(player), QStringLiteral("format,lavfi"));
        const QSize flat = vrview::flatSize(vrview::fromFileName(path, QSize(320, 180)), QSize(320, 180));
        QVERIFY(flat.isValid());
        QVERIFY(player.isVrViewOn());
        QCOMPARE(player.videoSize(), flat);
    }

    /// libmpv before 0.41 refuses the colour filter of an untagged HDR10
    /// file (its "format" filter has no brightness options: min-luma,
    /// max-luma, max_cll, max_fall), with an error line for each file, and
    /// mpv 0.37 then frees the refused filter's settings twice when the next
    /// file starts: the player crashed now and then on Next from one such
    /// file to another (seen walking a folder of the test clips). There the
    /// app leaves the file's colours to mpv, as they would show anyway;
    /// newer mpv gets the filter (the tests above), and takes it.
    void untaggedHdrColoursLeftToAnMpvThatRefusesThem()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        bool refused = false;
        QObject::connect(&player, &MpvPlayer::logMessage, [&](const QString &, const QString &text) {
            if (text.contains(QLatin1String("Creating filter 'format' failed")))
                refused = true;
        });
        const bool takesFilter = takesHdrDataFilter(player);
        QTRY_VERIFY_WITH_TIMEOUT(player.isIdle(), kTimeoutMs);
        const QString files[] = {media("hdr_pq_untagged_pixelcrop.mkv"), media("hdr_pq_untagged_wide_pixelcrop.mkv")};
        for (int round = 0; round < 6; ++round) {
            for (const QString &file : files) {
                player.load(file);
                QVERIFY(holdmpv::untilPlaying(player, file));
                QTRY_VERIFY_WITH_TIMEOUT(!shownTransfer(player).isEmpty(), kTimeoutMs);
                QTest::qWait(150);   // the app's colour look is over by now
                QCOMPARE(videoFilters(player).contains(QLatin1String("format")), takesFilter);
            }
        }
        QVERIFY(!refused);
    }

    void volumeAndMute()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setVolume(35);
        QTRY_COMPARE_WITH_TIMEOUT(player.volume(), 35.0, kTimeoutMs);
        player.setMuted(true);
        QTRY_VERIFY_WITH_TIMEOUT(player.isMuted(), kTimeoutMs);
        QCOMPARE(player.getMpvProperty(QStringLiteral("volume")).toDouble(), 35.0);
    }

    void reportsFailureForNonMedia()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy failed(&player, &MpvPlayer::loadFailed);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.load(media("not_media.txt"));
        QVERIFY(failed.wait(kTimeoutMs));
        QCOMPARE(failed.first().at(0).toString(), media("not_media.txt"));
        QVERIFY(!failed.first().at(1).toString().isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(!ended.isEmpty(), kTimeoutMs);
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Error);
        QCOMPARE(ended.first().at(1).toString(), media("not_media.txt"));
    }

    void reportsFailureForMissingFile()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy failed(&player, &MpvPlayer::loadFailed);
        player.load(media("does-not-exist.mkv"));
        QVERIFY(failed.wait(kTimeoutMs));
        QCOMPARE(failed.first().at(0).toString(), media("does-not-exist.mkv"));
    }
};

QTEST_GUILESS_MAIN(TestPlayer)
#include "tst_player.moc"
