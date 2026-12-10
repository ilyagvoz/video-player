#include "StartupTrace.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>

#include <atomic>
#include <memory>
#include <mutex>

Q_LOGGING_CATEGORY(lcStartup, "vp.startup", QtWarningMsg)

namespace startuptrace {

namespace {

QElapsedTimer g_clock;
std::mutex g_fileLock;
std::unique_ptr<QFile> g_file;   // VP_STARTUP_LOG, if set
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
    auto file = std::make_unique<QFile>(path);
    if (!file->open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
        return;
    const std::lock_guard<std::mutex> lock(g_fileLock);
    g_file = std::move(file);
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
        if (g_file) {
            g_file->write("vp.startup: " + line + '\n');
            g_file->flush();
        }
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
