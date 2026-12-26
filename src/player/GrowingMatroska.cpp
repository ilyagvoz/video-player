#include "GrowingMatroska.h"

#include "player/LocalStreams.h"
#include "player/SoundLength.h"

#include <mpv/client.h>
#include <mpv/stream_cb.h>

#include <QByteArray>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QScopeGuard>
#include <QStringList>
#include <QUrl>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace growingmkv {

namespace {

constexpr char kProtocol[] = "vpgrowmkv";
constexpr char kRawProtocol[] = "vpgrowraw";   // raw video, all of it as it is
constexpr char kTsProtocol[] = "vpgrowts";     // MPEG-TS, the same, still coming only once seen to grow
constexpr char kLinearProtocol[] = "vpgrowline";   // as raw video, and mpv can't seek in it

using Clock = std::chrono::steady_clock;

// A read that waits at the end of what has come looks at the file again
// this often.
constexpr auto kLookEvery = std::chrono::milliseconds(100);

constexpr quint64 kUnknownSize = ~quint64(0);

// Matroska's element IDs, with their length marker, as they are written.
constexpr quint64 kEbmlHeader = 0x1A45DFA3;
constexpr quint64 kSegment = 0x18538067;
constexpr quint64 kCluster = 0x1F43B675;
constexpr quint64 kVoid = 0xEC;
constexpr quint64 kCrc32 = 0xBF;

// The elements a Segment holds (Matroska's top level, RFC 9559), and the
// two that may stand anywhere.
bool isTopLevel(quint64 id)
{
    switch (id) {
    case 0x114D9B74:   // SeekHead
    case 0x1549A966:   // Info
    case 0x1654AE6B:   // Tracks
    case 0x1043A770:   // Chapters
    case kCluster:
    case 0x1C53BB6B:   // Cues
    case 0x1941A469:   // Attachments
    case 0x1254C367:   // Tags
    case kVoid:
    case kCrc32:
        return true;
    default:
        return false;
    }
}

struct Header {
    quint64 id = 0;
    qint64 body = 0;
    quint64 size = 0;   // kUnknownSize: none stated
};

enum class Read { Ok, Short, Bad };

// The element header at `at` in `file` (`size` bytes long): Short if the
// file ends within it, Bad if it can't be one (RFC 8794: an ID of 1-4
// bytes, a size of 1-8, neither starting with a zero byte).
Read headerAt(QIODevice &file, qint64 size, qint64 at, Header &header)
{
    uchar bytes[12];
    const qint64 n = std::min<qint64>(sizeof bytes, size - at);
    if (n <= 0 || !file.seek(at))
        return Read::Short;
    const qint64 got = file.read(reinterpret_cast<char *>(bytes), n);
    if (got <= 0)
        return Read::Short;
    int p = 0;
    const auto vint = [&](bool id, quint64 &value) {
        if (p >= got)
            return Read::Short;
        const uchar first = bytes[p];
        if (first == 0)
            return Read::Bad;
        int length = 1;
        while (!(first & (0x80 >> (length - 1))))
            ++length;
        if (id && length > 4)
            return Read::Bad;
        if (p + length > got)
            return Read::Short;
        value = id ? first : (first & (0xFF >> length));
        bool allOnes = value == quint64(0xFF >> length);
        for (int i = 1; i < length; ++i) {
            value = (value << 8) | bytes[p + i];
            allOnes = allOnes && bytes[p + i] == 0xFF;
        }
        if (!id && allOnes)
            value = kUnknownSize;
        p += length;
        return Read::Ok;
    };
    Read r = vint(true, header.id);
    if (r == Read::Ok)
        r = vint(false, header.size);
    header.body = at + p;
    return r;
}

// ---- The stream -----------------------------------------------------------

struct Stream {
    QFile file;
    QString path;           // its name
    mpv_handle *owner = nullptr;   // the core it was registered on (wake())
    WholeParts parts;
    bool raw = false;       // raw video (kRawProtocol): all of it may be read, no parts
    bool linear = false;    // a FLAC mpv can't seek in (kLinearProtocol): raw, and no wake ends a wait
    qint64 countedAt = -1;  // ... its size when its end was last looked at (stillComing())
    bool ts = false;        // MPEG-TS (kTsProtocol): raw, still coming only once seen to grow
    QDateTime writtenAt;    // ... its time of writing, at the last look that saw it grow
    qint64 pos = 0;         // where mpv reads next
    qint64 shown = 0;       // what mpv may read: the whole parts, or all once it stops growing
    qint64 lastSize = -1;   // the file's size at the last look
    Clock::time_point grewAt;   // when a look last found it bigger (or it was last written, as it opened)

    std::mutex mutex;
    std::condition_variable woken;
    bool cancelled = false;   // mpv stops reading it (its cancel): every read and seek fails from now
    bool waiting = false;     // a read has waited for more of the file, and goes on (till it returns)
    bool wake = false;        // ... or none yet: a seek of the player's is coming, and it waits for no more (wake())
};

// The streams open now, by a number of their own that mpv holds as the
// stream's cookie (never used again). A stream is in it from its open to
// its close, and wake() and streamCancel() reach it only with this lock
// held. mpv may call the cancel after the close: the stream's cancel stays
// tied to mpv's own (of the file it plays) until mpv frees what it kept of
// the stream, after the close, and a stop or the next file triggers mpv's
// at any time, from another thread (it tries again and again while it
// waits for the reading to end). A pointer as the cookie had that cancel
// write into a stream already deleted (seen in tst_player
// nextFileReadsAheadAsAnyAfterADownloadsLimit, 6 times in 8, and by the
// address sanitizer); a number no longer open is passed over.
std::mutex g_openMutex;
std::vector<std::pair<quintptr, Stream *>> g_open;
quintptr g_lastId = 0;

std::atomic<int> g_dropWakes{0};   // dropWakes()

// The stream mpv's cookie names, or none once it is closed.
Stream *openStream(void *cookie)
{
    const auto id = reinterpret_cast<quintptr>(cookie);
    const std::lock_guard<std::mutex> lock(g_openMutex);
    for (const auto &[openId, stream] : g_open) {
        if (openId == id)
            return stream;
    }
    return nullptr;
}

// The file as it is now: its size, whether it grew, and how much of it
// mpv may read.
void look(Stream &s)
{
    const qint64 size = s.file.size();
    if (size > s.lastSize) {
        if (s.lastSize >= 0)
            s.grewAt = Clock::now();
        // MPEG-TS: when it grew, as its drive says, not when a read first
        // met what came: the rest of a recording written while mpv read
        // nothing (paused far from its end) is no recording still coming,
        // and a skip to its end waited kStillComingMs there. Only a time of
        // writing that moved on with the size, and isn't in the future
        // (a share that keeps a file's details a while): else now.
        if (s.ts && s.lastSize >= 0) {
            const QDateTime written = QFileInfo(s.path).lastModified();
            const qint64 msAgo = written.msecsTo(QDateTime::currentDateTimeUtc());
            if (written.isValid() && written != s.writtenAt && msAgo >= 0)
                s.grewAt = Clock::now() - std::chrono::milliseconds(std::min<qint64>(msAgo, kWrittenWithinMs));
            s.writtenAt = written;
        }
        s.lastSize = size;
    }
    // A file that shrank (written anew?): what was shown stays shown, as
    // mpv's own reader would have read it. Raw video: all of it.
    if (s.raw) {
        s.shown = std::max(s.shown, size);
        return;
    }
    s.shown = std::max(s.shown, s.parts.update(s.file, size));
    if (s.parts.allCounts())
        s.shown = std::max(s.shown, size);
}

std::atomic<int> g_stillComingForTests{0};   // setStillComingForTests()

bool stillComing(Stream &s)
{
    const int forTests = g_stillComingForTests.load();
    const auto still = Clock::now() - s.grewAt;
    if (still < std::chrono::milliseconds(forTests > 0 ? forTests : kStillComingMs))
        return true;
    // A song mpv can't seek in can't be read on once mpv has met an end
    // (MpvPlayer::readOnFromHere() drops what mpv holds, and it can't be read
    // again): a copy that pauses is waited for as long as the player waits
    // for any other, unless the song is all there, or can't be counted.
    // Looked at once for each size: its last 4 MB at most, and no longer than
    // mpv reads on (a slow drive).
    if (!s.linear || still >= std::chrono::milliseconds(kWrittenWithinMs))
        return false;
    if (s.countedAt == s.lastSize)
        return true;
    const std::optional<soundlength::Count> count = soundlength::count(QStringLiteral("flac"), s.path, [&s] {
        const std::lock_guard<std::mutex> lock(s.mutex);
        return !s.cancelled;
    });
    // What came as it was counted is read first: the count may have found
    // the song all there with it.
    if (!count || count->claimedSeconds < 0)
        return s.file.size() > s.lastSize;
    s.countedAt = s.lastSize;
    return true;
}

// mpv reads, seeks and asks for the size on one thread at a time, and
// never after the close: the stream stays as its cookie found it.
int64_t streamRead(void *cookie, char *buf, uint64_t nbytes)
{
    Stream *open = openStream(cookie);
    if (!open)
        return -1;
    auto &s = *open;
    // A seek of the player's (wake()) ends a wait for more: one that waits
    // now, also while it looks at the file again between waits, and after
    // a drop of what mpv read ahead, the next read's (wake()). The wake goes
    // with the read, whatever it returns.
    const auto done = qScopeGuard([&s] {
        const std::lock_guard<std::mutex> lock(s.mutex);
        s.waiting = false;
        s.wake = false;
    });
    for (;;) {
        {
            const std::lock_guard<std::mutex> lock(s.mutex);
            if (s.cancelled)
                return -1;
        }
        look(s);
        if (s.pos < s.shown) {
            const qint64 want = qint64(std::min<uint64_t>(nbytes, uint64_t(s.shown - s.pos)));
            if (!s.file.seek(s.pos))
                return 0;
            const qint64 got = s.file.read(buf, std::min<qint64>(want, qint64(1) << 30));
            if (got <= 0)
                return 0;   // shorter than it was (cut): its end
            s.pos += got;
            return got;
        }
        // Past what may be read (a look of mpv's further on): nothing there yet.
        if (s.pos > s.shown)
            return 0;
        // All there (its Segment ends within it): its end is the end, with
        // no wait for more.
        if (!s.raw && s.parts.isAllThere())
            return 0;
        // At the end of the whole parts: once the file has stopped growing,
        // what came of a part still being written, and then its end.
        if (!stillComing(s)) {
            if (s.lastSize > s.shown) {
                s.shown = s.lastSize;
                continue;
            }
            return 0;
        }
        // Still coming: wait for more, or for a seek of the player's.
        std::unique_lock<std::mutex> lock(s.mutex);
        if (s.wake)
            return 0;   // an end, which the seek clears
        s.waiting = true;
        s.woken.wait_for(lock, kLookEvery, [&] { return s.cancelled || s.wake; });
    }
}

int64_t streamSeek(void *cookie, int64_t offset)
{
    Stream *open = openStream(cookie);
    if (!open)
        return MPV_ERROR_GENERIC;
    auto &s = *open;
    {
        const std::lock_guard<std::mutex> lock(s.mutex);
        if (s.cancelled)
            return MPV_ERROR_GENERIC;
    }
    if (offset < 0)
        return MPV_ERROR_GENERIC;
    s.pos = offset;
    return offset;
}

int64_t streamSize(void *cookie)
{
    // What may be read: mpv's Matroska reader leaves alone what lies past
    // it (the cues at the end of a whole file, not there yet).
    Stream *s = openStream(cookie);
    if (!s)
        return -1;
    look(*s);
    return s->shown;
}

void streamCancel(void *cookie)
{
    const auto id = reinterpret_cast<quintptr>(cookie);
    const std::lock_guard<std::mutex> open(g_openMutex);   // the close waits
    for (const auto &[openId, s] : g_open) {
        if (openId != id)
            continue;
        const std::lock_guard<std::mutex> lock(s->mutex);
        s->cancelled = true;
        s->woken.notify_all();
    }
}

void streamClose(void *cookie)
{
    const auto id = reinterpret_cast<quintptr>(cookie);
    Stream *closed = nullptr;
    {
        const std::lock_guard<std::mutex> lock(g_openMutex);
        const auto it = std::find_if(g_open.begin(), g_open.end(), [id](const auto &o) { return o.first == id; });
        if (it == g_open.end())
            return;
        closed = it->second;
        g_open.erase(it);
    }
    delete closed;
}

int streamOpen(void *userData, char *uri, mpv_stream_cb_info *info)
{
    const QByteArray url(uri);
    const QByteArray prefix = QByteArray(kProtocol) + "://";
    const QByteArray rawPrefix = QByteArray(kRawProtocol) + "://";
    const QByteArray tsPrefix = QByteArray(kTsProtocol) + "://";
    const bool ts = url.startsWith(tsPrefix);
    const QByteArray linearPrefix = QByteArray(kLinearProtocol) + "://";
    const bool linear = url.startsWith(linearPrefix);
    const bool raw = ts || linear || url.startsWith(rawPrefix);
    if (!raw && !url.startsWith(prefix))
        return MPV_ERROR_LOADING_FAILED;
    auto *s = new Stream;
    s->raw = raw;
    s->linear = linear;
    const QString path = QUrl::fromPercentEncoding(
        url.mid(ts ? tsPrefix.size() : linear ? linearPrefix.size() : raw ? rawPrefix.size() : prefix.size()));
    if (!localstreams::openToRead(s->file, path)) {
        delete s;
        return MPV_ERROR_LOADING_FAILED;
    }
    s->owner = static_cast<mpv_handle *>(userData);
    s->path = path;
    // Written to how long ago, as its drive says: still coming if lately.
    const qint64 msAgo = std::clamp<qint64>(QFileInfo(path).lastModified().msecsTo(QDateTime::currentDateTimeUtc()),
                                            0, kWrittenWithinMs);
    s->grewAt = Clock::now() - std::chrono::milliseconds(msAgo);
    // MPEG-TS: still coming only once a look has seen it grow. FFmpeg reads
    // a TS file's last quarter MB as it opens it, for its length, up to its
    // end: a wait there for more of a file written just now made the first
    // picture of a recording 2.9 s late (the real app, Linux). mpv's own
    // reader waits at no end before it has seen the file grow either.
    if (ts) {
        s->ts = true;
        s->writtenAt = QFileInfo(path).lastModified();
        s->grewAt = Clock::now() - std::chrono::hours(1);
    }
    look(*s);
    quintptr id = 0;
    {
        const std::lock_guard<std::mutex> lock(g_openMutex);
        id = ++g_lastId;
        g_open.emplace_back(id, s);
    }
    info->cookie = reinterpret_cast<void *>(id);
    info->read_fn = streamRead;
    if (!linear)
        info->seek_fn = streamSeek;
    info->size_fn = streamSize;
    info->close_fn = streamClose;
    info->cancel_fn = streamCancel;
    return 0;
}

} // namespace

qint64 WholeParts::update(QIODevice &file, qint64 size, int maxElements)
{
    for (int n = 0; n < maxElements; ++n) {
        if (m_state == State::Done || m_state == State::Lost)
            return m_wholeTo;
        if (m_segmentEnd >= 0 && m_next >= m_segmentEnd && (m_state == State::Top || m_state == State::InCluster)) {
            m_state = State::Done;   // the Segment is all there: so is the file
            continue;
        }
        Header h;
        const Read r = headerAt(file, size, m_next, h);
        if (r == Read::Short)
            return m_wholeTo;   // not all there yet
        const auto lost = [&] {
            m_state = State::Lost;
            return m_wholeTo;
        };
        if (r == Read::Bad)
            return lost();
        const qint64 room = std::numeric_limits<qint64>::max() - h.body;
        if (h.size != kUnknownSize && h.size > quint64(room))
            return lost();
        const qint64 end = h.size == kUnknownSize ? -1 : h.body + qint64(h.size);
        switch (m_state) {
        case State::Header:
            if (h.id != kEbmlHeader || end < 0)
                return lost();
            if (end > size)
                return m_wholeTo;
            m_wholeTo = m_next = end;
            m_state = State::Segment;
            break;
        case State::Segment:
            // Void may stand before it; anything else isn't Matroska.
            if (h.id == kVoid && end >= 0) {
                if (end > size)
                    return m_wholeTo;
                m_wholeTo = m_next = end;
                break;
            }
            if (h.id != kSegment)
                return lost();
            m_segmentEnd = end;
            m_wholeTo = m_next = h.body;
            m_state = State::Top;
            break;
        case State::Top:
            if (!isTopLevel(h.id))
                return lost();
            if (end < 0) {
                // A cluster written live, of no stated size: its frames,
                // one by one.
                if (h.id != kCluster)
                    return lost();
                m_wholeTo = m_next = h.body;
                m_state = State::InCluster;
                break;
            }
            if (m_segmentEnd >= 0 && end > m_segmentEnd)
                return lost();
            if (end > size)
                return m_wholeTo;
            m_wholeTo = m_next = end;
            break;
        case State::InCluster:
            // Ended by the next top-level element (the next cluster).
            if (isTopLevel(h.id) && h.id != kVoid && h.id != kCrc32) {
                m_state = State::Top;
                break;
            }
            if (end < 0 || h.id == kEbmlHeader || h.id == kSegment)
                return lost();
            if (m_segmentEnd >= 0 && end > m_segmentEnd)
                return lost();
            if (end > size)
                return m_wholeTo;
            m_wholeTo = m_next = end;
            break;
        case State::Done:
        case State::Lost:
            break;
        }
    }
    return m_wholeTo;
}

bool isStillBeingWritten(const QString &path)
{
    const QFileInfo info(path);
    if (!info.isFile() || info.lastModified().msecsTo(QDateTime::currentDateTimeUtc()) >= kWrittenWithinMs)
        return false;
    // Its headers alone, a few bytes each: the EBML header, any Voids, and
    // the Segment's, which states its size (a live recording states none).
    QFile file;
    if (!localstreams::openToRead(file, path, true))
        return false;
    const qint64 size = file.size();
    Header h;
    if (headerAt(file, size, 0, h) != Read::Ok || h.id != kEbmlHeader || h.size == kUnknownSize)
        return false;
    qint64 at = h.body + qint64(h.size);
    for (int n = 0; n < 16; ++n) {
        if (headerAt(file, size, at, h) != Read::Ok)
            return false;
        if (h.id != kVoid || h.size == kUnknownSize)
            break;
        at = h.body + qint64(h.size);
    }
    return h.id == kSegment && h.size != kUnknownSize && h.body + qint64(h.size) > size;
}

bool isRawVideoFileName(const QString &path)
{
    // .263: raw H.263 under mpv's name for it.
    static const QStringList kNames = {QStringLiteral("h263"), QStringLiteral("263"),  QStringLiteral("h261"),
                                       QStringLiteral("m4v"),  QStringLiteral("mp4v"), QStringLiteral("m1v"),
                                       QStringLiteral("m2v"),  QStringLiteral("mp2v"), QStringLiteral("mpv"),
                                       QStringLiteral("obu")};
    return kNames.contains(QFileInfo(path).suffix(), Qt::CaseInsensitive);
}

bool isRawVideoStillBeingWritten(const QString &path)
{
    const QFileInfo info(path);
    if (!info.isFile() || info.lastModified().msecsTo(QDateTime::currentDateTimeUtc()) >= kWrittenWithinMs)
        return false;
    // An MP4 (Apple's .m4v) starts with a box: its size, then "ftyp" (or
    // another box's name, for an MP4 written as it records). Raw video
    // starts with a start code (00 00 01, or H.263's 00 00 8x) or an
    // OBU's header, never with four letters there.
    QFile file;
    if (!localstreams::openToRead(file, path, true))
        return false;
    const QByteArray head = file.read(8);
    if (head.size() < 8)
        return head.size() > 0;
    const auto isLetter = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
    return !std::all_of(head.begin() + 4, head.end(), isLetter);
}

bool isTsStillBeingWritten(const QString &path)
{
    // MPEG-TS has no header to tell a recording from a whole film by: each
    // packet stands alone. One written to lately goes through the stream.
    // A time of writing in the future (a camera's clock set wrong) is no
    // recent one, as for tsjoin::checkFile().
    const QFileInfo info(path);
    if (!info.isFile())
        return false;
    const qint64 age = info.lastModified().msecsTo(QDateTime::currentDateTimeUtc());
    return age >= 0 && age < kWrittenWithinMs;
}

bool registerProtocol(mpv_handle *mpv)
{
    return mpv_stream_cb_add_ro(mpv, kProtocol, mpv, streamOpen) >= 0
           && mpv_stream_cb_add_ro(mpv, kRawProtocol, mpv, streamOpen) >= 0
           && mpv_stream_cb_add_ro(mpv, kTsProtocol, mpv, streamOpen) >= 0
           && mpv_stream_cb_add_ro(mpv, kLinearProtocol, mpv, streamOpen) >= 0;
}

QString streamUrl(const QString &path)
{
    return QLatin1String(kProtocol) + QLatin1String("://") + QString::fromLatin1(QUrl::toPercentEncoding(path));
}

QString rawStreamUrl(const QString &path)
{
    return QLatin1String(kRawProtocol) + QLatin1String("://") + QString::fromLatin1(QUrl::toPercentEncoding(path));
}

QString tsStreamUrl(const QString &path)
{
    return QLatin1String(kTsProtocol) + QLatin1String("://") + QString::fromLatin1(QUrl::toPercentEncoding(path));
}

QString linearStreamUrl(const QString &path)
{
    return QLatin1String(kLinearProtocol) + QLatin1String("://") + QString::fromLatin1(QUrl::toPercentEncoding(path));
}

bool isLinearStreamUrl(const QString &url)
{
    return url.startsWith(QLatin1String(kLinearProtocol) + QLatin1String("://"));
}

bool isTsStreamUrl(const QString &url)
{
    return url.startsWith(QLatin1String(kTsProtocol) + QLatin1String("://"));
}

bool isStreamUrl(const QString &url)
{
    return url.startsWith(QLatin1String(kProtocol) + QLatin1String("://"))
           || url.startsWith(QLatin1String(kRawProtocol) + QLatin1String("://")) || isTsStreamUrl(url)
           || isLinearStreamUrl(url);
}

void wake(mpv_handle *mpv, bool afterADrop)
{
    if (afterADrop)
        ++g_dropWakes;
    const std::lock_guard<std::mutex> open(g_openMutex);
    for (const auto &entry : g_open) {
        Stream *s = entry.second;
        // An end met by a stream that can't seek stays its end: a seek runs
        // in what mpv holds, and needs none.
        if (s->owner != mpv || s->linear)
            continue;
        const std::lock_guard<std::mutex> lock(s->mutex);
        if (s->waiting || afterADrop) {
            s->wake = true;
            s->woken.notify_all();
        }
    }
}

void unwake(mpv_handle *mpv)
{
    const std::lock_guard<std::mutex> open(g_openMutex);
    for (const auto &entry : g_open) {
        Stream *s = entry.second;
        if (s->owner != mpv)
            continue;
        const std::lock_guard<std::mutex> lock(s->mutex);
        s->wake = false;
    }
}

int wakesLeft(mpv_handle *mpv)
{
    int left = 0;
    const std::lock_guard<std::mutex> open(g_openMutex);
    for (const auto &entry : g_open) {
        Stream *s = entry.second;
        if (mpv && s->owner != mpv)
            continue;
        const std::lock_guard<std::mutex> lock(s->mutex);
        left += s->wake ? 1 : 0;
    }
    return left;
}

int dropWakes()
{
    return g_dropWakes.load();
}

void setStillComingForTests(int ms)
{
    g_stillComingForTests = std::max(0, ms);
}

int openForTests(mpv_handle *owner, const QString &uri, mpv_stream_cb_info *info)
{
    QByteArray url = uri.toUtf8();
    return streamOpen(owner, url.data(), info);
}

} // namespace growingmkv
