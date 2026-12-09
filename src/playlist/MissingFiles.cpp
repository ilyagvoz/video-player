#include "MissingFiles.h"

#include <QDir>
#include <QFileInfo>

namespace missing {

namespace {

QString cleaned(const QString &path)
{
    return QDir::cleanPath(QDir::fromNativeSeparators(path));
}

bool exists(const QString &folder)
{
    return QFileInfo::exists(folder);
}

// The folder that holds `folder`, or empty at the top (/, E:/, //server/share).
QString parentOf(const QString &folder)
{
    const QString up = cleaned(QFileInfo(folder).path());
    return up == folder ? QString() : up;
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
    const QString f = cleaned(folder);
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

} // namespace missing
