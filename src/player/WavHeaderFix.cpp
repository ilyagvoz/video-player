#include "WavHeaderFix.h"

#include <mpv/client.h>
#include <mpv/stream_cb.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QUrl>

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
#endif

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <mutex>

namespace wavfix {

namespace {

constexpr char kProtocol[] = "vpwav";
constexpr quint16 kMsAdpcm = 0x0002;
constexpr quint16 kImaAdpcm = 0x0011;
// Chunks looked at before giving up (a WAV has a handful: fmt, fact, LIST,
// bext, JUNK... before data).
constexpr int kMaxChunks = 64;

quint16 le16(const char *p)
{
    return quint16(quint8(p[0]) | quint8(p[1]) << 8);
}

quint32 le32(const char *p)
{
    return quint32(quint8(p[0])) | quint32(quint8(p[1])) << 8 | quint32(quint8(p[2])) << 16
           | quint32(quint8(p[3])) << 24;
}

// The bytes per second the codec's blocks make, or 0 if the format chunk
// (`fmt`, `size` bytes) is not one of the two codecs or doesn't add up.
quint32 rightByteRate(const char *fmt, qint64 size)
{
    if (size < 16)
        return 0;
    const quint16 tag = le16(fmt);
    const quint16 channels = le16(fmt + 2);
    const quint32 rate = le32(fmt + 4);
    const quint16 blockAlign = le16(fmt + 12);
    const quint16 bits = le16(fmt + 14);
    if (channels < 1 || channels > 8 || rate < 1 || rate > 384000 || bits != 4)
        return 0;
    // Samples per block, from the block size (the layout both codecs use),
    // and as the header's extension states it, if it does.
    qint64 perBlock = 0;
    if (tag == kImaAdpcm) {
        if (blockAlign <= 4 * channels)
            return 0;
        perBlock = qint64(blockAlign - 4 * channels) * 8 / (4 * channels) + 1;
    } else if (tag == kMsAdpcm) {
        if (blockAlign <= 7 * channels)
            return 0;
        perBlock = qint64(blockAlign - 7 * channels) * 2 / channels + 2;
    } else {
        return 0;
    }
    if (size >= 20 && le16(fmt + 16) >= 2 && le16(fmt + 18) != perBlock)
        return 0;   // a layout other than the usual one: leave it alone
    return quint32(std::llround(double(blockAlign) * rate / double(perBlock)));
}

struct Stream {
    QFile file;
    Fix fix;
    char right[4] = {};
};

int64_t streamRead(void *cookie, char *buf, uint64_t nbytes)
{
    auto *s = static_cast<Stream *>(cookie);
    const qint64 at = s->file.pos();
    const qint64 n = s->file.read(buf, qint64(std::min<uint64_t>(nbytes, uint64_t(1) << 30)));
    if (n < 0)
        return -1;
    // The part of the bytes-per-second field that this read holds.
    const qint64 from = std::max(at, s->fix.offset);
    const qint64 to = std::min(at + n, s->fix.offset + 4);
    if (s->fix.needed() && from < to)
        std::memcpy(buf + (from - at), s->right + (from - s->fix.offset), size_t(to - from));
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

// Opens `path` to read. On Windows not with QFile's own open, which lets
// others read and write the file but not rename, move or delete it
// (FILE_SHARE_READ | FILE_SHARE_WRITE, qtbase's qfsfileengine_win.cpp):
// mpv's own file stream adds FILE_SHARE_DELETE (mpv's osdep/io.c), so a file
// that plays can be deleted or renamed in File Explorer, and so can these.
// The path comes as the player handed it to mpv, with the \\?\ prefix if
// it is long (MpvPlayer::pathForMpv()).
bool openToRead(QFile &file, const QString &path)
{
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
    if (!file.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
        _close(fd);   // closes the handle too
        return false;
    }
    return true;
#else
    file.setFileName(path);
    return file.open(QIODevice::ReadOnly);
#endif
}

int streamOpen(void *, char *uri, mpv_stream_cb_info *info)
{
    const QByteArray prefix = QByteArray(kProtocol) + "://";
    const QByteArray url(uri);
    if (!url.startsWith(prefix))
        return MPV_ERROR_LOADING_FAILED;
    auto *s = new Stream;
    if (!openToRead(s->file, QUrl::fromPercentEncoding(url.mid(prefix.size())))) {
        delete s;
        return MPV_ERROR_LOADING_FAILED;
    }
    // Looked at again here: the file may have changed since OnLoad did.
    // With no fix it is read as it is.
    s->fix = check(s->file);
    for (int i = 0; i < 4; ++i)
        s->right[i] = char((s->fix.right >> (8 * i)) & 0xff);
    info->cookie = s;
    info->read_fn = streamRead;
    info->seek_fn = streamSeek;
    info->size_fn = streamSize;
    info->close_fn = streamClose;
    return 0;
}

// The reply mpv gives OnLoad's hook.
constexpr uint64_t kOnLoadHook = 1;

} // namespace

Fix check(QIODevice &file)
{
    Fix fix;
    if (file.isSequential())
        return fix;   // a pipe: nothing to seek in, nor would the stream be
    const qint64 start = file.pos();
    char head[12];
    if (!file.seek(0) || file.read(head, 12) != 12 || std::memcmp(head, "RIFF", 4) != 0
        || std::memcmp(head + 8, "WAVE", 4) != 0) {
        file.seek(start);
        return fix;
    }
    const qint64 size = file.size();
    qint64 at = 12;
    for (int i = 0; i < kMaxChunks && at + 8 <= size; ++i) {
        char chunk[8];
        if (!file.seek(at) || file.read(chunk, 8) != 8)
            break;
        const qint64 length = le32(chunk + 4);
        if (std::memcmp(chunk, "data", 4) == 0)
            break;   // the format comes before the sound, or there is none
        if (std::memcmp(chunk, "fmt ", 4) == 0) {
            char fmt[20] = {};
            const qint64 want = std::min<qint64>(length, sizeof fmt);
            if (file.read(fmt, want) != want)
                break;
            const quint32 right = rightByteRate(fmt, want);
            const quint32 stated = le32(fmt + 8);
            if (right > 0 && std::abs(double(stated) - double(right)) > 0.02 * right) {
                fix.offset = at + 8 + 8;
                fix.stated = stated;
                fix.right = right;
            }
            break;
        }
        at += 8 + length + (length & 1);
    }
    file.seek(start);
    return fix;
}

bool isWavFileName(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    return suffix == QLatin1String("wav") || suffix == QLatin1String("wave");
}

Fix checkFile(const QString &path)
{
    QFile file;
    if (!openToRead(file, path))
        return {};
    return check(file);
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

// What OnLoad's thread and a header check share: the check runs on a
// thread of its own, which OnLoad doesn't wait for when it closes, since
// reading a header can wait as long as the drive does.
struct OnLoad::Shared {
    std::mutex mutex;
    std::condition_variable changed;
    bool stop = false;      // OnLoad closes
    quint64 asked = 0;      // checks started
    quint64 answered = 0;   // the last one that finished
    bool needed = false;    // its answer
};

OnLoad::OnLoad(mpv_handle *mpv)
    : m_client(mpv_create_client(mpv, "wav-header-fix")), m_shared(std::make_shared<Shared>())
{
    if (!m_client)
        return;
    // Only the hook and the end wake this thread.
    for (int id = 1; id < 64; ++id) {
        if (id != MPV_EVENT_HOOK && id != MPV_EVENT_SHUTDOWN)
            mpv_request_event(m_client, mpv_event_id(id), 0);
    }
    m_ok = mpv_hook_add(m_client, kOnLoadHook, "on_load", 0) >= 0;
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

bool OnLoad::needsFix(const QString &path)
{
    quint64 ticket;
    {
        const std::lock_guard<std::mutex> lock(m_shared->mutex);
        ticket = ++m_shared->asked;
    }
    std::thread([shared = m_shared, path, ticket] {
        const bool needed = checkFile(path).needed();
        {
            const std::lock_guard<std::mutex> lock(shared->mutex);
            shared->answered = ticket;
            shared->needed = needed;
        }
        shared->changed.notify_all();
    }).detach();
    std::unique_lock<std::mutex> lock(m_shared->mutex);
    m_shared->changed.wait(lock, [&] { return m_shared->stop || m_shared->answered == ticket; });
    return !m_shared->stop && m_shared->needed;
}

void OnLoad::run()
{
    const auto stopping = [this] {
        const std::lock_guard<std::mutex> lock(m_shared->mutex);
        return m_shared->stop;
    };
    for (;;) {
        const mpv_event *event = mpv_wait_event(m_client, -1);
        if (event->event_id == MPV_EVENT_SHUTDOWN)
            break;
        if (event->event_id == MPV_EVENT_HOOK && event->reply_userdata == kOnLoadHook) {
            const uint64_t id = static_cast<const mpv_event_hook *>(event->data)->id;
            // The name mpv is about to open: what the player handed it. A
            // local WAV whose header needs putting right is opened through
            // the stream instead; mpv still reports the file by its own name.
            char *name = stopping() ? nullptr : mpv_get_property_string(m_client, "stream-open-filename");
            if (name) {
                const QString path = QString::fromUtf8(name);
                mpv_free(name);
                if (!path.contains(QLatin1String("://")) && isWavFileName(path) && needsFix(path)) {
                    mpv_set_property_string(m_client, "stream-open-filename",
                                            streamUrl(path).toUtf8().constData());
                }
            }
            mpv_hook_continue(m_client, id);
        }
        if (stopping())
            break;   // ~OnLoad() continues what is left
    }
}

} // namespace wavfix
