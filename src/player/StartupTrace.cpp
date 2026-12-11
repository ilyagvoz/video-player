#include "StartupTrace.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>

#include <atomic>
#include <memory>
#include <mutex>

#ifdef Q_OS_WIN
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <qt_windows.h>

#include <algorithm>
#include <vector>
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
// it), and each line goes out in one WriteFile call. Under Wine, lines that
// copies wrote at the same moment still mixed (tests/tst_startup_trace.cpp),
// so a mutex named after the log, shared by every copy, also lets one line
// go at a time.
HANDLE g_handle = INVALID_HANDLE_VALUE;
HANDLE g_writeTurn = nullptr;   // the named mutex; null if it couldn't be made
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

QString extendedLengthPath(const QString &fullPath)
{
    if (fullPath.startsWith(QLatin1String("\\\\?\\")) || fullPath.startsWith(QLatin1String("\\\\.\\")))
        return fullPath;
    if (fullPath.startsWith(QLatin1String("\\\\")))   // \\server\share\...
        return QLatin1String("\\\\?\\UNC\\") + fullPath.mid(2);
    return QLatin1String("\\\\?\\") + fullPath;
}

#ifdef Q_OS_WIN
// As QFile builds the name it opens (qfsfileengine_win.cpp, longFileName):
// GetFullPathNameW resolves a relative path, "/", "." and "..", which an
// extended-length path must not hold; it drops a trailing space, which Qt
// puts back, so such a name stays the invalid one it was.
QString windowsOpenPath(const QString &path)
{
    const QString native = QDir::toNativeSeparators(path);
    if (native.startsWith(QLatin1String("\\\\?\\")) || native.startsWith(QLatin1String("\\\\.\\")))
        return native;
    const auto *in = reinterpret_cast<const wchar_t *>(native.utf16());
    std::vector<wchar_t> buf(std::max<size_t>(MAX_PATH, size_t(native.size()) + 1));
    DWORD len = GetFullPathNameW(in, DWORD(buf.size()), buf.data(), nullptr);
    if (len >= buf.size()) {   // too small: len is the size needed
        buf.resize(len);
        len = GetFullPathNameW(in, DWORD(buf.size()), buf.data(), nullptr);
    }
    if (len == 0 || len >= buf.size())
        return native;   // as before: CreateFileW then says whether it opens
    QString full = QString::fromWCharArray(buf.data(), int(len));
    if (native.endsWith(QLatin1Char(' ')))
        full += QLatin1Char(' ');
    return extendedLengthPath(full);
}
#endif

void begin()
{
    g_clock.start();
    const QString path = qEnvironmentVariable("VP_STARTUP_LOG");
    if (path.isEmpty())
        return;
#ifdef Q_OS_WIN
    // The extended-length form, as QFile opened it before: the plain path
    // stops at 260 characters, as the app declares no long-path awareness.
    const QString openPath = windowsOpenPath(path);
    const HANDLE handle = CreateFileW(reinterpret_cast<const wchar_t *>(openPath.utf16()),
                                      FILE_APPEND_DATA | SYNCHRONIZE,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                      OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return;
    // The same log, however its path is written: the same name.
    const QByteArray id = QCryptographicHash::hash(
        QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath()).toLower().toUtf8(), QCryptographicHash::Sha1).toHex();
    const QString name = QStringLiteral("Local\\vp-startup-log-") + QString::fromLatin1(id);
    const HANDLE turn = CreateMutexW(nullptr, FALSE, reinterpret_cast<const wchar_t *>(name.utf16()));
    const std::lock_guard<std::mutex> lock(g_fileLock);
    if (g_handle != INVALID_HANDLE_VALUE)
        CloseHandle(g_handle);
    if (g_writeTurn)
        CloseHandle(g_writeTurn);
    g_handle = handle;
    g_writeTurn = turn;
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
            // Wait a little for the turn at most: a copy that died holding
            // it (WAIT_ABANDONED hands it on) or a stuck one never stops
            // this one's start.
            const DWORD waited = g_writeTurn ? WaitForSingleObject(g_writeTurn, 1000) : WAIT_FAILED;
            DWORD written = 0;
            WriteFile(g_handle, out.constData(), DWORD(out.size()), &written, nullptr);
            if (waited == WAIT_OBJECT_0 || waited == WAIT_ABANDONED)
                ReleaseMutex(g_writeTurn);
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
