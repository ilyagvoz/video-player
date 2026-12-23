#include "MissingFiles.h"

#include "player/DiskLooks.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QMetaObject>
#include <QObject>
#include <QPointer>

#include <atomic>

namespace missing {

namespace {

std::atomic<ExistsFunction> g_exists{nullptr};

QString cleaned(const QString &path)
{
    return QDir::cleanPath(QDir::fromNativeSeparators(path));
}

bool exists(const QString &path)
{
    const ExistsFunction f = g_exists.load();
    return f ? f(path) : QFileInfo::exists(path);
}

// The folder that holds `folder`, or empty at the top (/, E:/, //server/share).
QString parentOf(const QString &folder)
{
    const QString up = cleaned(QFileInfo(folder).path());
    return up == folder ? QString() : up;
}

// Lives as long as the program, on the thread that first asked (the
// window's): answers from the checking threads are handed to it, so none is
// ever handed to an object that is being deleted.
QObject *postbox()
{
    static QObject *box = new QObject;
    return box;
}

} // namespace

bool isLocal(const QString &path)
{
    return !path.isEmpty() && !path.contains(QLatin1String("://"));
}

QString goneFolder(const QString &path)
{
    if (!isLocal(path))
        return {};
    QString folder = cleaned(QFileInfo(path).absolutePath());
    if (folder.isEmpty() || exists(folder))
        return {};
    // Up while the folder above is gone too. At the top (a drive letter or a
    // mount point that went away) there is nothing above: that is the folder.
    for (QString up = parentOf(folder); !up.isEmpty() && !exists(up); up = parentOf(up))
        folder = up;
    return folder;
}

bool isInside(const QString &path, const QString &folder)
{
    if (folder.isEmpty() || !isLocal(path))
        return false;
    // Both made absolute the same way, by name alone (no question to the
    // disk): on Windows a path with no drive ("/media/stick") gets the
    // current drive in front ("C:/media/stick"), on either side alike, so
    // "/" is "C:/" and "/a.mp4" still lies inside it.
    const QString f = cleaned(QFileInfo(folder).absoluteFilePath());
    const QString p = cleaned(QFileInfo(path).absoluteFilePath());
#ifdef Q_OS_WIN
    constexpr Qt::CaseSensitivity cs = Qt::CaseInsensitive;
#else
    constexpr Qt::CaseSensitivity cs = Qt::CaseSensitive;
#endif
    // "E:/" and "/" end in a slash already; other folders don't (cleanPath).
    const QString prefix = f.endsWith(QLatin1Char('/')) ? f : f + QLatin1Char('/');
    return p.size() > prefix.size() && p.startsWith(prefix, cs);
}

Run findRun(const QString &path, bool askPath, const QStringList &following, int lookAheadMs)
{
    Run run;
    if (!isLocal(path))
        return run;
    run.gone = !askPath || !exists(path);
    if (!run.gone)
        return run;
    // A folder above it that is gone (moved, or its drive removed): every
    // file below it is gone too, and needs no question. Else only the file
    // is gone: the files after it in its own folder, which has just
    // answered, are asked about, for a moment at most.
    const QString gone = goneFolder(path);
    const QString folder = cleaned(QFileInfo(path).absolutePath());
    QElapsedTimer clock;
    clock.start();
    for (const QString &next : following) {
        bool nextGone = false;
        if (!gone.isEmpty())
            nextGone = isInside(next, gone);
        else if (isLocal(next) && cleaned(QFileInfo(next).absolutePath()) == folder && clock.elapsed() < lookAheadMs)
            nextGone = !exists(next);
        if (!nextGone)
            break;
        ++run.following;
    }
    return run;
}

void checkLater(QObject *receiver, const QString &path, bool askPath, const QStringList &following,
                int lookAheadMs, std::function<void(const Run &)> done)
{
    QObject *box = postbox();
    QPointer<QObject> target(receiver);
    // Counted until it ends (DiskLooks.h): nobody waits for it, the app's
    // end included, which only needs to know of it.
    disklooks::start(disklooks::kGoneFilesName, [box, target = std::move(target), path, askPath, following,
                                                 lookAheadMs, done = std::move(done)]() mutable {
        const Run run = findRun(path, askPath, following, lookAheadMs);
        QMetaObject::invokeMethod(box, [target = std::move(target), done = std::move(done), run] {
            if (target)
                done(run);
        }, Qt::QueuedConnection);
    });
}

std::optional<Version> versionOf(const QString &path)
{
    if (!isLocal(path))
        return {};
    const QFileInfo file(path);
    if (file.exists())
        return Version{true, file.size(), file.lastModified().toMSecsSinceEpoch()};
    if (QFileInfo::exists(file.absolutePath()))
        return Version{};
    return {};
}

void versionLater(QObject *receiver, const QString &path,
                  std::function<void(const std::optional<Version> &)> done)
{
    QObject *box = postbox();
    QPointer<QObject> target(receiver);
    disklooks::start(disklooks::kVersionName, [box, target = std::move(target), path, done = std::move(done)]() mutable {
        const std::optional<Version> version = versionOf(path);
        QMetaObject::invokeMethod(box, [target = std::move(target), done = std::move(done), version] {
            if (target)
                done(version);
        }, Qt::QueuedConnection);
    });
}

void setExistsForTest(ExistsFunction exists)
{
    g_exists.store(exists);
}

} // namespace missing
