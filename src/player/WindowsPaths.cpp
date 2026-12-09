#include "WindowsPaths.h"

#include <QDir>

#ifdef Q_OS_WIN
#include <windows.h>

#include <string>
#endif

namespace windowspaths {

QString longPathForm(const QString &path)
{
    // 260 (MAX_PATH) less room for a file name of 8.3 characters: the
    // longest folder path Windows takes without the prefix.
    constexpr qsizetype kLongPath = 248;
    if (path.size() < kLongPath || path.contains(QLatin1String("://")))
        return path;
    // The prefix takes a whole path with backslashes and nothing for
    // Windows to clean up: no "/", ".." or ".".
    QString p = path;
    p.replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (p.startsWith(QLatin1String("//?/")) || p.startsWith(QLatin1String("//./")))
        return p.replace(QLatin1Char('/'), QLatin1Char('\\'));   // already a device path
    if (p.startsWith(QLatin1String("//"))) {                    // \\server\share\...
        QString rest = QDir::cleanPath(p.mid(1));                 // /server/share/...
        return QLatin1String("\\\\?\\UNC") + rest.replace(QLatin1Char('/'), QLatin1Char('\\'));
    }
    if (p.size() >= 3 && p.at(0).isLetter() && p.at(1) == QLatin1Char(':') && p.at(2) == QLatin1Char('/')) {
        QString whole = QDir::cleanPath(p);                       // C:/...
        return QLatin1String("\\\\?\\") + whole.replace(QLatin1Char('/'), QLatin1Char('\\'));
    }
    return path;   // relative: the opener makes it whole itself
}

QString systemFinalPath(const QString &nativeName)
{
#ifdef Q_OS_WIN
    const std::wstring native = nativeName.toStdWString();
    // No access asked for: only the name is read. FILE_FLAG_BACKUP_SEMANTICS
    // also opens a folder.
    const HANDLE h = CreateFileW(native.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                 nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return {};
    std::wstring buf(MAX_PATH + 1, L'\0');
    const DWORD flags = FILE_NAME_NORMALIZED | VOLUME_NAME_DOS;
    DWORD n = GetFinalPathNameByHandleW(h, buf.data(), DWORD(buf.size()), flags);
    if (n >= buf.size()) {   // too long for the buffer: n is the size needed
        buf.resize(n + 1);
        n = GetFinalPathNameByHandleW(h, buf.data(), DWORD(buf.size()), flags);
    }
    CloseHandle(h);
    if (n == 0 || n >= buf.size())
        return {};
    return QString::fromWCharArray(buf.data(), int(n));
#else
    Q_UNUSED(nativeName);
    return {};
#endif
}

QString finalPath(const QString &path, FinalPathQuery ask)
{
    QString name = longPathForm(path);
    name.replace(QLatin1Char('/'), QLatin1Char('\\'));
    QString result = ask(name);
    if (result.startsWith(QLatin1String("\\\\?\\UNC\\")))
        result = QLatin1String("\\\\") + result.mid(8);
    else if (result.startsWith(QLatin1String("\\\\?\\")))
        result = result.mid(4);
    return result.replace(QLatin1Char('\\'), QLatin1Char('/'));
}

} // namespace windowspaths
