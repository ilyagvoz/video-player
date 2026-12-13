// The part of CloudFiles.h that is the same on every system, and, on Linux,
// the rest of it (CloudFiles.mm has macOS's, CloudFilesWindows.cpp Windows').
#include "CloudFiles.h"

#include "WindowsPaths.h"

#include <QDir>
#include <QFile>
#include <QTimer>

#include <cmath>

#ifdef Q_OS_MACOS
#include <sys/stat.h>
#endif
#ifdef Q_OS_WIN
#include <windows.h>

#include <string>

static_assert(cloudfiles::windows::kAttributeDirectory == FILE_ATTRIBUTE_DIRECTORY);
static_assert(cloudfiles::windows::kAttributeRecallOnOpen == FILE_ATTRIBUTE_RECALL_ON_OPEN);
static_assert(cloudfiles::windows::kAttributeRecallOnDataAccess == FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS);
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
#elif defined(Q_OS_WIN)
    return windows::isCloudOnly(path);
#else
    Q_UNUSED(path);
    return false;
#endif
}

QString serviceName(const QString &path)
{
#ifdef Q_OS_WIN
    return windows::serviceName(path, windows::oneDriveFolders());
#else
    // Third-party services keep theirs in ~/Library/CloudStorage.
    return path.contains(QLatin1String("/Library/CloudStorage/")) ? QString() : QStringLiteral("iCloud");
#endif
}

namespace windows {

bool attributesSayCloudOnly(quint32 attributes)
{
    // Not OFFLINE alone (OneDrive of Windows 8.1, and storage that moves
    // files to tape): nothing tells that such a file is here once read, so
    // its wait might never end.
    constexpr quint32 elsewhere = kAttributeRecallOnDataAccess | kAttributeRecallOnOpen;
    return (attributes & kAttributeDirectory) == 0 && (attributes & elsewhere) != 0;
}

std::optional<quint32> systemAttributes(const QString &nativeName)
{
#ifdef Q_OS_WIN
    // A mapped network drive isn't asked: one that doesn't answer would
    // hold up the window. Asking the drive's type reads nothing from it.
    const QString drive = nativeName.startsWith(QLatin1String("\\\\?\\")) ? nativeName.mid(4) : nativeName;
    if (drive.size() >= 2 && drive.at(1) == QLatin1Char(':')) {
        const std::wstring root = drive.left(2).toStdWString() + L"\\";
        if (GetDriveTypeW(root.c_str()) == DRIVE_REMOTE)
            return std::nullopt;
    }
    // Reads the folder's record of the file, not the file: fetches nothing.
    const std::wstring native = nativeName.toStdWString();
    const DWORD attributes = GetFileAttributesW(native.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES)
        return std::nullopt;
    return quint32(attributes);
#else
    Q_UNUSED(nativeName);
    return std::nullopt;
#endif
}

bool isCloudOnly(const QString &path, AttributesQuery ask)
{
    if (path.isEmpty() || path.contains(QLatin1String("://")))
        return false;
    QString native = path;
    native.replace(QLatin1Char('/'), QLatin1Char('\\'));
    // A network share (\\server\share\...), or a device path to one
    // (\\?\UNC\...), isn't asked; a local device path (\\?\C:\...) is.
    if (native.startsWith(QLatin1String("\\\\"))) {
        const bool localDevice = (native.startsWith(QLatin1String("\\\\?\\")) || native.startsWith(QLatin1String("\\\\.\\")))
                                 && !native.mid(4).startsWith(QLatin1String("UNC\\"), Qt::CaseInsensitive);
        if (!localDevice)
            return false;
    } else {
        native = windowspaths::longPathForm(native);
    }
    const std::optional<quint32> attributes = ask(native);
    return attributes && attributesSayCloudOnly(*attributes);
}

QString serviceName(const QString &path, const QStringList &oneDriveFolders)
{
    QString p = path;
    p.replace(QLatin1Char('\\'), QLatin1Char('/'));
    for (QString folder : oneDriveFolders) {
        folder.replace(QLatin1Char('\\'), QLatin1Char('/'));
        while (folder.endsWith(QLatin1Char('/')))
            folder.chop(1);
        if (!folder.isEmpty() && p.size() > folder.size() + 1 && p.at(folder.size()) == QLatin1Char('/')
            && p.startsWith(folder, Qt::CaseInsensitive))
            return QStringLiteral("OneDrive");
    }
    return {};
}

QStringList oneDriveFolders()
{
    QStringList folders;
    for (const char *name : {"OneDrive", "OneDriveConsumer", "OneDriveCommercial"}) {
        const QString folder = qEnvironmentVariable(name);
        if (!folder.isEmpty() && !folders.contains(folder, Qt::CaseInsensitive))
            folders.append(folder);
    }
    return folders;
}

} // namespace windows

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

#if !defined(Q_OS_MACOS) && !defined(Q_OS_WIN)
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
