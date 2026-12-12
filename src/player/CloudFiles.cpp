// The part of CloudFiles.h that is the same on every system, and, on those
// other than macOS, the rest of it (CloudFiles.mm has macOS's).
#include "CloudFiles.h"

#include <QDir>
#include <QFile>
#include <QTimer>

#include <cmath>

#ifdef Q_OS_MACOS
#include <sys/stat.h>
#endif

namespace cloudfiles {

namespace {

std::function<bool(const QString &)> g_isCloudOnly;
std::function<double()> g_fraction;

// An error is final once this many looks in a row (1 s) have seen it: macOS
// keeps the last try's error for a moment after a new one is asked for.
constexpr int kErrorLooks = 4;

} // namespace

bool isCloudOnly(const QString &path)
{
    if (g_isCloudOnly)
        return g_isCloudOnly(path);
#ifdef Q_OS_MACOS
    static const QString home = QDir::homePath() + QLatin1Char('/');
    if (!path.startsWith(home))
        return false;
    struct stat st;
    return ::stat(QFile::encodeName(path).constData(), &st) == 0 && S_ISREG(st.st_mode)
           && (st.st_flags & SF_DATALESS) != 0;
#else
    Q_UNUSED(path);
    return false;
#endif
}

QString serviceName(const QString &path)
{
    // Third-party services keep theirs in ~/Library/CloudStorage.
    return path.contains(QLatin1String("/Library/CloudStorage/")) ? QString() : QStringLiteral("iCloud");
}

void setForTest(std::function<bool(const QString &)> isCloudOnly, std::function<double()> fraction)
{
    g_isCloudOnly = std::move(isCloudOnly);
    g_fraction = std::move(fraction);
}

Download::Download(const QString &path, QObject *parent)
    : QObject(parent)
    , m_path(path)
    , m_timer(new QTimer(this))
{
    if (!g_isCloudOnly)
        m_native = startNative(path);
    connect(m_timer, &QTimer::timeout, this, &Download::look);
    m_timer->start(kLookMs);
}

void Download::look()
{
    if (!isCloudOnly(m_path)) {
        m_timer->stop();
        emit finished();
        return;
    }
    if (m_native) {
        const QString error = nativeError(*m_native);
        m_errorLooks = error.isEmpty() ? 0 : m_errorLooks + 1;
        if (m_errorLooks >= kErrorLooks) {
            m_timer->stop();
            emit failed(error);
            return;
        }
    }
    const double fraction = g_isCloudOnly ? (g_fraction ? g_fraction() : -1.0)
                            : m_native    ? nativeFraction(*m_native)
                                          : -1.0;
    const bool moved = std::abs(fraction - m_fraction) > 1e-6;
    m_stillMs = moved ? 0 : m_stillMs + kLookMs;
    const bool stalled = m_stillMs >= kStalledMs;
    if (!moved && stalled == m_stalled)
        return;
    m_fraction = fraction;
    m_stalled = stalled;
    emit progressed();
}

#ifndef Q_OS_MACOS
struct Download::Native {};
Download::~Download() = default;
std::shared_ptr<Download::Native> Download::startNative(const QString &)
{
    return nullptr;
}
double Download::nativeFraction(const Native &)
{
    return -1;
}
QString Download::nativeError(const Native &)
{
    return {};
}
#endif

} // namespace cloudfiles
