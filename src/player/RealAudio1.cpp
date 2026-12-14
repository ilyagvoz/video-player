#include "RealAudio1.h"

#include "player/LocalStreams.h"

#include <mpv/client.h>
#include <mpv/stream_cb.h>

#include <QByteArray>
#include <QFile>
#include <QUrl>

#include <algorithm>
#include <cstring>

namespace realaudio1 {

namespace {

constexpr char kProtocol[] = "vpra1";
// The same stream under another name, for files mpv may still seek in
// among what it has read (linearStreamUrl()).
constexpr char kLinearProtocol[] = "vpline";

int64_t streamRead(void *cookie, char *buf, uint64_t nbytes)
{
    auto *file = static_cast<QFile *>(cookie);
    const qint64 n = file->read(buf, qint64(std::min<uint64_t>(nbytes, uint64_t(1) << 30)));
    return n < 0 ? -1 : n;
}

int64_t streamSize(void *cookie)
{
    return static_cast<QFile *>(cookie)->size();
}

void streamClose(void *cookie)
{
    delete static_cast<QFile *>(cookie);
}

int streamOpen(void *, char *uri, mpv_stream_cb_info *info)
{
    const QByteArray url(uri);
    QByteArray prefix = QByteArray(kProtocol) + "://";
    if (!url.startsWith(prefix))
        prefix = QByteArray(kLinearProtocol) + "://";
    if (!url.startsWith(prefix))
        return MPV_ERROR_LOADING_FAILED;
    auto *file = new QFile;
    if (!localstreams::openToRead(*file, QUrl::fromPercentEncoding(url.mid(prefix.size())))) {
        delete file;
        return MPV_ERROR_LOADING_FAILED;
    }
    info->cookie = file;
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

} // namespace realaudio1
