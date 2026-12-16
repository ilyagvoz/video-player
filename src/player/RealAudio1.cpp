#include "RealAudio1.h"

#include "player/LocalStreams.h"

#include <mpv/client.h>
#include <mpv/stream_cb.h>

#include <QByteArray>
#include <QFile>
#include <QUrl>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <thread>

namespace realaudio1 {

namespace {

constexpr char kProtocol[] = "vpra1";
// The same stream under another name, for files mpv may still seek in
// among what it has read (linearStreamUrl()).
constexpr char kLinearProtocol[] = "vpline";

// setReadRateForTests(): bytes a second, 0 for no limit.
std::atomic<qint64> g_readRate{0};

struct Stream {
    QFile file;
    // setReadRateForTests(): bytes served since the first read, and when.
    qint64 paced = 0;
    std::chrono::steady_clock::time_point pacedFrom;
};

int64_t streamRead(void *cookie, char *buf, uint64_t nbytes)
{
    auto *s = static_cast<Stream *>(cookie);
    qint64 want = qint64(std::min<uint64_t>(nbytes, uint64_t(1) << 30));
    if (const qint64 rate = g_readRate.load(std::memory_order_relaxed)) {
        // Due when the drive would have given it, counted from the first
        // read: a sleep that runs long (Windows' 15.6 ms ticks) is made up.
        if (!s->paced)
            s->pacedFrom = std::chrono::steady_clock::now();
        want = std::min<qint64>(want, 4096);
        s->paced += want;
        std::this_thread::sleep_until(s->pacedFrom + std::chrono::microseconds(s->paced * 1000000 / rate));
    }
    const qint64 n = s->file.read(buf, want);
    return n < 0 ? -1 : n;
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
    const QByteArray url(uri);
    QByteArray prefix = QByteArray(kProtocol) + "://";
    if (!url.startsWith(prefix))
        prefix = QByteArray(kLinearProtocol) + "://";
    if (!url.startsWith(prefix))
        return MPV_ERROR_LOADING_FAILED;
    auto *stream = new Stream;
    if (!localstreams::openToRead(stream->file, QUrl::fromPercentEncoding(url.mid(prefix.size())))) {
        delete stream;
        return MPV_ERROR_LOADING_FAILED;
    }
    info->cookie = stream;
    info->read_fn = streamRead;
    // No seek_fn: the stream can't seek, so mpv makes no seek in it (the
    // point of this stream, RealAudio1.h). mpv still peeks at its start to
    // tell the format, from what it has read.
    info->size_fn = streamSize;
    info->close_fn = streamClose;
    return 0;
}

} // namespace

bool isOldFormat(QIODevice &file)
{
    const qint64 start = file.pos();
    char head[4];
    const bool old = file.seek(0) && file.read(head, 4) == 4 && std::memcmp(head, ".ra\xfd", 4) == 0;
    file.seek(start);
    return old;
}

bool isOldFormatFile(const QString &path)
{
    QFile file;
    return localstreams::openToRead(file, path) && isOldFormat(file);
}

bool registerProtocol(mpv_handle *mpv)
{
    return mpv_stream_cb_add_ro(mpv, kProtocol, nullptr, streamOpen) >= 0
           && mpv_stream_cb_add_ro(mpv, kLinearProtocol, nullptr, streamOpen) >= 0;
}

QString streamUrl(const QString &path)
{
    return QLatin1String(kProtocol) + QLatin1String("://")
           + QString::fromLatin1(QUrl::toPercentEncoding(path));
}

QString linearStreamUrl(const QString &path)
{
    return QLatin1String(kLinearProtocol) + QLatin1String("://")
           + QString::fromLatin1(QUrl::toPercentEncoding(path));
}

bool isStreamUrl(const QString &url)
{
    return url.startsWith(QLatin1String(kProtocol) + QLatin1String("://"));
}

bool isLinearStreamUrl(const QString &url)
{
    return url.startsWith(QLatin1String(kLinearProtocol) + QLatin1String("://"));
}

void setReadRateForTests(qint64 bytesPerSecond)
{
    g_readRate = std::max<qint64>(0, bytesPerSecond);
}

} // namespace realaudio1
