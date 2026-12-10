#include "StartupTrace.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>

#include <atomic>
#include <memory>
#include <mutex>

#ifdef Q_OS_WIN
#include <QDir>
#include <qt_windows.h>
#endif

Q_LOGGING_CATEGORY(lcStartup, "vp.startup", QtWarningMsg)

namespace startuptrace {

namespace {

QElapsedTimer g_clock;
std::mutex g_fileLock;
#ifdef Q_OS_WIN
// VP_STARTUP_LOG, if set, opened for appending only. Several copies of the
// app write to it at once when Explorer starts one per selected file.
// QFile's Append mode on Windows opens for writing and moves to the end
// once, at open: copies that opened the log together then all wrote at the
// same place, over each other's lines (five copies under Wine left one
// "Qt started" line of five). A handle with FILE_APPEND_DATA and no
// FILE_WRITE_DATA has Windows put every write at the file's end as it is
// at that moment (as O_APPEND does on Linux and macOS, where QFile uses
// it), and each line goes out in one WriteFile call, so it lands whole.
HANDLE g_handle = INVALID_HANDLE_VALUE;
#else
std::unique_ptr<QFile> g_file;   // VP_STARTUP_LOG, if set (O_APPEND)
#endif
std::atomic<bool> g_toFile{false};
std::atomic<bool> g_awaitingPicture{false};

bool enabled()
{
    return g_toFile || lcStartup().isInfoEnabled();
}

} // namespace

void begin()
{
    g_clock.start();
    const QString path = qEnvironmentVariable("VP_STARTUP_LOG");
    if (path.isEmpty())
        return;
#ifdef Q_OS_WIN
    const QString native = QDir::toNativeSeparators(path);
    const HANDLE handle = CreateFileW(reinterpret_cast<const wchar_t *>(native.utf16()),
                                      FILE_APPEND_DATA | SYNCHRONIZE,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                      OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return;
    const std::lock_guard<std::mutex> lock(g_fileLock);
    if (g_handle != INVALID_HANDLE_VALUE)
        CloseHandle(g_handle);
    g_handle = handle;
#else
    auto file = std::make_unique<QFile>(path);
    if (!file->open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
        return;
    const std::lock_guard<std::mutex> lock(g_fileLock);
    g_file = std::move(file);
#endif
    g_toFile = true;
}

void mark(const char *step)
{
    mark(step, QString());
}

void mark(const char *step, const QString &detail)
{
    if (!enabled())
        return;
    const double ms = g_clock.isValid() ? g_clock.nsecsElapsed() / 1e6 : -1;
    QByteArray line = QByteArray::number(ms, 'f', 1) + " ms (" + QByteArray::number(QDateTime::currentMSecsSinceEpoch())
                      + "): " + step;
    if (!detail.isEmpty())
        line += ": " + detail.toUtf8();
    if (lcStartup().isInfoEnabled())
        qCInfo(lcStartup, "%s", line.constData());
    if (g_toFile) {
        const std::lock_guard<std::mutex> lock(g_fileLock);
#ifdef Q_OS_WIN
        if (g_handle != INVALID_HANDLE_VALUE) {
            // Windows line ends, as QFile's Text mode wrote them before.
            const QByteArray out = "vp.startup: " + line + "\r\n";
            DWORD written = 0;
            WriteFile(g_handle, out.constData(), DWORD(out.size()), &written, nullptr);
        }
#else
        if (g_file) {
            g_file->write("vp.startup: " + line + '\n');
            g_file->flush();
        }
#endif
    }
}

void awaitPicture()
{
    if (enabled())
        g_awaitingPicture = true;
}

void pictureDrawn()
{
    if (g_awaitingPicture.exchange(false))
        mark("picture on screen");
}

} // namespace startuptrace
