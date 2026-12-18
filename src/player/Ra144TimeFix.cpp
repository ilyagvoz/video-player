#include "Ra144TimeFix.h"

#include "player/LocalStreams.h"
#include "player/MediaLength.h"

#include <mpv/client.h>
#include <mpv/stream_cb.h>

#include <QByteArray>
#include <QFile>
#include <QFileInfo>
#include <QUrl>

#include <algorithm>
#include <cstring>
#include <memory>

namespace ra144fix {

namespace {

constexpr char kProtocol[] = "vpra144";
// Header chunks looked at before giving up (a RealMedia file has .RMF,
// PROP, CONT and one MDPR per track before its packets).
constexpr int kMaxChunks = 64;
// The most of a stream header (MDPR) that is read: FFmpeg's are 150-200
// bytes; one with a long description or rule book is cut, which only
// loses what comes after (then it's no 14.4 track found, no fix).
constexpr qint64 kMaxStreamHeader = 64 * 1024;
// Packets looked at to tell whether the sound's times stand still, and how
// many 14.4 packets at 0:00 tell it.
constexpr int kPacketsLooked = 256;
constexpr int kStillPackets = 5;
// A packet's header: version (0), length (header included), stream
// number, time in ms, packet group, flags; all big-endian. FFmpeg reads
// no other kind, and takes no packet without a byte after its header.
constexpr qint64 kPacketHeader = 12;
// The most packets whose times are kept (16 bytes each): 64 MB, 22 hours of
// 14.4 sound in FFmpeg's packets of one frame. Past them a file is read as
// it is, so a made-up file of tiny packets can't eat the memory.
constexpr size_t kMaxPackets = 4'000'000;
// The DATA chunk's own header: id, length, version, packet count, next.
constexpr qint64 kDataHeader = 18;
// A 14.4 frame: 20 bytes, 160 samples at 8 kHz.
constexpr qint64 kFrameBytes = 20;
constexpr quint32 kFrameMs = 20;

quint16 be16(const char *p)
{
    return quint16(quint8(p[0]) << 8 | quint8(p[1]));
}

quint32 be32(const char *p)
{
    return quint32(quint8(p[0])) << 24 | quint32(quint8(p[1])) << 16 | quint32(quint8(p[2])) << 8
           | quint32(quint8(p[3]));
}

bool readAt(QIODevice &file, qint64 at, char *buf, qint64 n)
{
    return file.seek(at) && file.read(buf, n) == n;
}

// A string with a length byte before it, at `at` in `body`; empty and
// `at` past the end if it runs past it.
QByteArray string8(const QByteArray &body, qint64 &at)
{
    if (at >= body.size()) {
        at = body.size() + 1;
        return {};
    }
    const qint64 length = quint8(body[at]);
    const qint64 from = at + 1;
    at = from + length;
    return at <= body.size() ? body.mid(from, length) : QByteArray();
}

// What a stream header says: `body` is the MDPR chunk from its stream
// number on.
struct Track {
    quint16 number = 0;
    bool ra144 = false;
};

// RealAudio's own header (".ra" 0xfd, version): version 3 is always 14.4;
// versions 4 and 5 name the codec, 14.4's being "lpcJ" (FFmpeg's rmdec.c
// reads them the same way).
bool isRa144(const QByteArray &codec)
{
    if (codec.size() < 6 || !codec.startsWith(QByteArray(".ra\xfd", 4)))
        return false;
    const quint16 version = be16(codec.constData() + 4);
    if (version == 3)
        return true;
    if (version == 4) {
        qint64 at = 56;
        string8(codec, at);   // the interleaver
        return string8(codec, at).left(4) == "lpcJ";   // FFmpeg reads 4 bytes of it
    }
    if (version == 5)
        return codec.size() >= 70 && codec.mid(66, 4) == "lpcJ";
    return false;
}

Track readTrack(const QByteArray &body)
{
    Track t;
    // Stream number, then seven 32-bit figures (bit rates, packet sizes,
    // start, preroll, length), a description and a MIME type, then the
    // codec's own header, its length first.
    if (body.size() < 2 + 28)
        return t;
    t.number = be16(body.constData());
    qint64 at = 2 + 28;
    string8(body, at);   // the description
    const QByteArray mime = string8(body, at);
    if (at + 4 > body.size())
        return t;
    const qint64 length = be32(body.constData() + at);
    const QByteArray codec = body.mid(at + 4, std::min<qint64>(length, body.size() - at - 4));
    t.ra144 = mime.startsWith("audio/") && isRa144(codec);
    return t;
}

} // namespace

Fix check(QIODevice &file)
{
    const qint64 start = file.pos();
    const auto done = [&](Fix fix) {
        file.seek(start);
        return fix;
    };
    char head[8];
    if (!readAt(file, 0, head, 8) || std::memcmp(head, ".RMF", 4) != 0)
        return done({});
    const qint64 size = file.size();
    qint64 at = be32(head + 4);   // the .RMF chunk's own length (18)
    QList<quint16> ra144;
    qint64 dataStart = -1;
    qint64 dataEnd = 0;
    for (int i = 0; i < kMaxChunks && at >= 8 && at + 10 <= size; ++i) {
        char chunk[10];
        if (!readAt(file, at, chunk, 10))
            break;
        const qint64 length = be32(chunk + 4);
        if (std::memcmp(chunk, "DATA", 4) == 0) {
            dataStart = at + kDataHeader;
            // Written to a pipe, FFmpeg can't go back to fill in the
            // length: it says 18 (the header alone), and the packets run
            // to the end of the file.
            dataEnd = length > kDataHeader ? std::min(size, at + length) : size;
            break;
        }
        if (length < 10)
            break;
        if (std::memcmp(chunk, "MDPR", 4) == 0) {
            const QByteArray body = file.read(std::min(length - 10, kMaxStreamHeader));
            const Track t = readTrack(body);
            if (t.ra144)
                ra144.append(t.number);
        }
        at += length;
    }
    if (dataStart < 0 || ra144.isEmpty())
        return done({});

    // The first packets: does a 14.4 track's time stand at 0:00?
    std::vector<int> still(size_t(ra144.size()), 0);
    std::vector<bool> moves(size_t(ra144.size()), false);
    qint64 p = dataStart;
    for (int i = 0; i < kPacketsLooked && p + kPacketHeader <= dataEnd; ++i) {
        char h[kPacketHeader];
        if (!readAt(file, p, h, kPacketHeader))
            break;
        const qint64 length = be16(h + 2);
        if (be16(h) != 0 || length <= kPacketHeader)
            break;
        const qsizetype k = ra144.indexOf(be16(h + 4));
        if (k >= 0) {
            if (be32(h + 6) == 0)
                ++still[size_t(k)];
            else
                moves[size_t(k)] = true;
        }
        p += length;
    }
    Fix fix;
    for (qsizetype k = 0; k < ra144.size(); ++k) {
        if (!moves[size_t(k)] && still[size_t(k)] >= kStillPackets)
            fix.streams.append(ra144[k]);
    }
    if (fix.streams.isEmpty())
        return done({});
    fix.dataStart = dataStart;
    fix.dataEnd = dataEnd;
    return done(fix);
}

std::optional<double> soundSeconds(QIODevice &file, const std::function<bool()> &goOn)
{
    const qint64 start = file.pos();
    const Fix fix = check(file);
    if (!fix.needed())
        return std::nullopt;
    // Every packet's header, as Times reads them, the frames counted per
    // track. A header that makes no sense ends the count: what follows is
    // read as it is, and so isn't sound mpv's clock counts.
    std::vector<qint64> frames(size_t(fix.streams.size()), 0);
    for (qint64 p = fix.dataStart; p + kPacketHeader <= fix.dataEnd;) {
        if (goOn && !goOn()) {
            file.seek(start);
            return std::nullopt;
        }
        medialength::pauseForTests();
        char h[kPacketHeader];
        if (!readAt(file, p, h, kPacketHeader) || be16(h) != 0 || be16(h + 2) <= kPacketHeader)
            break;
        const qint64 length = be16(h + 2);
        const qsizetype k = fix.streams.indexOf(be16(h + 4));
        if (k >= 0)
            frames[size_t(k)] += (length - kPacketHeader) / kFrameBytes;
        p += length;
    }
    file.seek(start);
    return double(*std::max_element(frames.begin(), frames.end())) * kFrameMs / 1000.0;
}

Times::Times(QIODevice &packets, const Fix &fix)
    : m_packets(packets)
    , m_fix(fix)
    , m_next(fix.dataStart)
{
    for (quint16 s : fix.streams)
        m_frames.emplace_back(s, 0);
}

void Times::findPacketsTo(qint64 end)
{
    // Every header up to `end`, in order: a packet's time is the count of
    // its track's frames before it. A header that makes no sense stops
    // it: what follows is read as it is.
    while (m_next >= 0 && m_next < end && m_next + kPacketHeader <= m_fix.dataEnd) {
        char h[kPacketHeader];
        if (!readAt(m_packets, m_next, h, kPacketHeader) || be16(h) != 0 || be16(h + 2) <= kPacketHeader
            || m_times.size() >= kMaxPackets) {
            m_next = -1;
            return;
        }
        const qint64 length = be16(h + 2);
        const quint16 stream = be16(h + 4);
        for (auto &[s, frames] : m_frames) {
            if (s == stream) {
                m_times.emplace_back(m_next, quint32(frames * kFrameMs));
                frames += (length - kPacketHeader) / kFrameBytes;
            }
        }
        m_next += length;
    }
}

void Times::apply(qint64 at, char *buf, qint64 n)
{
    if (n <= 0)
        return;
    // A header's time is its bytes 6-9: those of headers from `at` - 9 on
    // that start before `at` + `n` - 6 may be in this read.
    findPacketsTo(at + n);
    auto it = std::lower_bound(m_times.begin(), m_times.end(), at - 9,
                               [](const std::pair<qint64, quint32> &t, qint64 v) { return t.first < v; });
    for (; it != m_times.end() && it->first + 6 < at + n; ++it) {
        const char right[4] = {char(it->second >> 24), char(it->second >> 16), char(it->second >> 8),
                               char(it->second)};
        const qint64 field = it->first + 6;
        const qint64 from = std::max(at, field);
        const qint64 to = std::min(at + n, field + 4);
        if (from < to)
            std::memcpy(buf + (from - at), right + (from - field), size_t(to - from));
    }
}

namespace {

struct Stream {
    QFile file;
    QFile packets;   // the same file, for Times to step through
    std::unique_ptr<Times> times;
};

int64_t streamRead(void *cookie, char *buf, uint64_t nbytes)
{
    auto *s = static_cast<Stream *>(cookie);
    const qint64 at = s->file.pos();
    const qint64 n = s->file.read(buf, qint64(std::min<uint64_t>(nbytes, uint64_t(1) << 30)));
    if (n < 0)
        return -1;
    if (s->times)
        s->times->apply(at, buf, n);
    return n;
}

int64_t streamSeek(void *cookie, int64_t offset)
{
    auto *s = static_cast<Stream *>(cookie);
    if (offset < 0 || !s->file.seek(offset))
        return MPV_ERROR_GENERIC;
    return offset;
}

int64_t streamSize(void *cookie)
{
    return static_cast<Stream *>(cookie)->file.size();
}

void streamClose(void *cookie)
{
    delete static_cast<Stream *>(cookie);
}

int streamOpen(void *, char *uri, mpv_stream_cb_info *info)
{
    const QByteArray prefix = QByteArray(kProtocol) + "://";
    const QByteArray url(uri);
    if (!url.startsWith(prefix))
        return MPV_ERROR_LOADING_FAILED;
    auto *s = new Stream;
    const QString path = QUrl::fromPercentEncoding(url.mid(prefix.size()));
    if (!localstreams::openToRead(s->file, path) || !localstreams::openToRead(s->packets, path)) {
        delete s;
        return MPV_ERROR_LOADING_FAILED;
    }
    // Looked at again here: the file may have changed since it was looked
    // at as mpv opened it (localstreams::OnLoad). With no fix it is read
    // as it is.
    const Fix fix = check(s->file);
    if (fix.needed())
        s->times = std::make_unique<Times>(s->packets, fix);
    info->cookie = s;
    info->read_fn = streamRead;
    info->seek_fn = streamSeek;
    info->size_fn = streamSize;
    info->close_fn = streamClose;
    return 0;
}

} // namespace

bool isRealMediaFileName(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    // .rv, .rvx and .rax: RealVideo's and RealAudio's names in
    // freedesktop.org's MIME database, offered since 17 December 2026; the
    // same RealMedia inside (MediaFiles.cpp). And .rmd and .rmj (mpv's
    // names for RealMedia, .rmj RealJukebox's songs), offered since 18
    // December 2026.
    return suffix == QLatin1String("rm") || suffix == QLatin1String("rmvb") || suffix == QLatin1String("ra")
           || suffix == QLatin1String("rv") || suffix == QLatin1String("rvx") || suffix == QLatin1String("rax")
           || suffix == QLatin1String("rmd") || suffix == QLatin1String("rmj");
}

Fix checkFile(const QString &path)
{
    QFile file;
    if (!localstreams::openToRead(file, path))
        return {};
    return check(file);
}

std::optional<double> soundSecondsFile(const QString &path, const std::function<bool()> &goOn)
{
    QFile file;
    if (!localstreams::openToRead(file, path))
        return std::nullopt;
    return soundSeconds(file, goOn);
}

bool registerProtocol(mpv_handle *mpv)
{
    return mpv_stream_cb_add_ro(mpv, kProtocol, nullptr, streamOpen) >= 0;
}

QString streamUrl(const QString &path)
{
    return QLatin1String(kProtocol) + QLatin1String("://")
           + QString::fromLatin1(QUrl::toPercentEncoding(path));
}

bool isStreamUrl(const QString &url)
{
    return url.startsWith(QLatin1String(kProtocol) + QLatin1String("://"));
}

} // namespace ra144fix
