#include "StartupTrace.h"

#include <QDateTime>
#include <QElapsedTimer>

#include <atomic>

Q_LOGGING_CATEGORY(lcStartup, "vp.startup", QtWarningMsg)

namespace startuptrace {

namespace {

QElapsedTimer &clock()
{
    static QElapsedTimer c;
    return c;
}

std::atomic<bool> g_awaitingPicture{false};

} // namespace

void begin()
{
    clock().start();
}

void mark(const char *step)
{
    mark(step, QString());
}

void mark(const char *step, const QString &detail)
{
    if (!lcStartup().isInfoEnabled())
        return;
    const double ms = clock().isValid() ? clock().nsecsElapsed() / 1e6 : -1;
    if (detail.isEmpty())
        qCInfo(lcStartup, "%.1f ms (%lld): %s", ms, QDateTime::currentMSecsSinceEpoch(), step);
    else
        qCInfo(lcStartup, "%.1f ms (%lld): %s: %s", ms, QDateTime::currentMSecsSinceEpoch(), step,
               qPrintable(detail));
}

void awaitPicture()
{
    if (lcStartup().isInfoEnabled())
        g_awaitingPicture = true;
}

void pictureDrawn()
{
    if (g_awaitingPicture.exchange(false))
        mark("picture on screen");
}

} // namespace startuptrace
