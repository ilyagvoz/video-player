#include "MediaFiles.h"

#include <QDir>
#include <QFileInfo>
#include <QSet>
#include <QUrl>

#include <algorithm>

namespace media {

namespace {

// Extensions of formats libmpv (FFmpeg) plays, lower case.
const QSet<QString> &mediaExtensions()
{
    static const QSet<QString> set = {
        // video
        "3g2", "3gp", "3gp2", "3gpp", "amv", "asf", "avi", "bik", "divx", "drc", "dv",
        "dvr-ms", "evo", "f4v", "flv", "h264", "h265", "hevc", "m1v", "m2t", "m2ts",
        "m2v", "m4v", "mjpeg", "mjpg", "mk3d", "mkv", "mov", "mp2v", "mp4", "mp4v",
        "mpe", "mpeg", "mpg", "mpv", "mts", "mxf", "nsv", "nut", "ogm", "ogv", "qt",
        "rm", "rmvb", "roq", "svi", "ts", "tts", "vob", "vp8", "vp9", "webm", "wmv",
        "wtv", "y4m", "av1", "ivf", "obu",
        // audio
        "aac", "ac3", "adts", "aif", "aifc", "aiff", "alac", "amr", "ape", "au", "caf",
        "dff", "dsf", "dts", "dtshd", "eac3", "flac", "m4a", "m4b", "m4r", "mka",
        "mlp", "mp1", "mp2", "mp3", "mpa", "mpc", "oga", "ogg", "opus", "ra", "shn",
        "snd", "spx", "tak", "thd", "tta", "voc", "w64", "wav", "weba", "wma", "wv",
        "xm", "it", "s3m", "mod",
    };
    return set;
}

// Extensions that are certainly not something to play, lower case.
const QSet<QString> &nonMediaExtensions()
{
    static const QSet<QString> set = {
        // pictures
        "jpg", "jpeg", "png", "gif", "bmp", "tif", "tiff", "webp", "heic", "heif",
        "svg", "ico", "icns", "psd", "raw", "cr2", "nef", "dng", "avif", "jxl",
        // subtitles and chapters
        "srt", "ass", "ssa", "sub", "idx", "vtt", "sup", "smi", "sbv", "lrc",
        // text and documents
        "txt", "nfo", "md", "rtf", "pdf", "doc", "docx", "odt", "xls", "xlsx", "ods",
        "ppt", "pptx", "odp", "csv", "json", "xml", "html", "htm", "log", "ini",
        "cfg", "conf", "yaml", "yml", "sfv", "md5", "sha1", "sha256", "par2",
        // archives and disk images of other apps
        "zip", "rar", "7z", "tar", "gz", "tgz", "bz2", "xz", "zst", "dmg", "pkg",
        // programs and links
        "exe", "dll", "so", "dylib", "app", "msi", "bat", "cmd", "sh", "ps1",
        "lnk", "url", "webloc", "desktop", "jar", "apk",
        // other apps' bookkeeping and downloads in progress
        "db", "ds_store", "localized", "torrent", "part", "crdownload", "tmp",
        "bak", "thm", "lrv", "xmp",
    };
    return set;
}

QString lowerSuffix(const QString &fileName)
{
    const qsizetype slash = std::max(fileName.lastIndexOf(QLatin1Char('/')),
                                     fileName.lastIndexOf(QLatin1Char('\\')));
    const QString name = fileName.mid(slash + 1);
    const qsizetype dot = name.lastIndexOf(QLatin1Char('.'));
    if (dot <= 0)   // no extension, or a dot file like ".mp4"
        return QString();
    return name.mid(dot + 1).toLower();
}

QString baseName(const QString &path)
{
    const qsizetype slash = std::max(path.lastIndexOf(QLatin1Char('/')),
                                     path.lastIndexOf(QLatin1Char('\\')));
    return path.mid(slash + 1);
}

bool isHiddenEntry(const QFileInfo &info)
{
    return info.fileName().startsWith(QLatin1Char('.')) || info.isHidden();
}

struct Scan
{
    QStringList out;
    QSet<QString> seenDirs;   // canonical paths
    int limit = 0;
    int foldersLeft = 0;   // also bounds a huge tree with few media files

    bool full() const { return out.size() >= limit; }

    void add(const QString &path)
    {
        if (!full())
            out.append(path);
    }

    void folder(const QString &dirPath)
    {
        if (full() || foldersLeft <= 0)
            return;
        const QString canonical = QFileInfo(dirPath).canonicalFilePath();
        if (canonical.isEmpty() || seenDirs.contains(canonical))
            return;
        seenDirs.insert(canonical);
        --foldersLeft;

        const QDir dir(dirPath);
        QFileInfoList files;
        QFileInfoList dirs;
        const QFileInfoList entries = dir.entryInfoList(
            QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
            QDir::NoSort);
        for (const QFileInfo &entry : entries) {
            // Hidden entries, and macOS bundles (an iMovie or Final Cut
            // library is a folder full of render files, not the user's).
            if (isHiddenEntry(entry) || entry.isBundle())
                continue;
            if (entry.isDir())
                dirs.append(entry);
            else if (entry.isFile() && hasMediaExtension(entry.fileName()))
                files.append(entry);
        }
        const auto byName = [](const QFileInfo &a, const QFileInfo &b) {
            return naturalLess(a.fileName(), b.fileName());
        };
        std::sort(files.begin(), files.end(), byName);
        std::sort(dirs.begin(), dirs.end(), byName);
        for (const QFileInfo &file : files)
            add(file.absoluteFilePath());
        for (const QFileInfo &sub : dirs)
            folder(sub.absoluteFilePath());
    }
};

} // namespace

bool hasMediaExtension(const QString &fileName)
{
    if (baseName(fileName).startsWith(QLatin1String("._")))
        return false;
    return mediaExtensions().contains(lowerSuffix(fileName));
}

bool isKnownNonMedia(const QString &fileName)
{
    // Dot files: ".DS_Store", "._name" resource-fork shadows and the like.
    if (baseName(fileName).startsWith(QLatin1Char('.')))
        return true;
    return nonMediaExtensions().contains(lowerSuffix(fileName));
}

int naturalCompare(const QString &a, const QString &b)
{
    qsizetype i = 0;
    qsizetype j = 0;
    while (i < a.size() && j < b.size()) {
        const bool da = a.at(i).isDigit();
        const bool db = b.at(j).isDigit();
        if (da && db) {
            // Compare the two numbers: skip leading zeros, then the longer
            // run is the bigger number; equal lengths compare digit by digit.
            qsizetype ei = i;
            while (ei < a.size() && a.at(ei).isDigit())
                ++ei;
            qsizetype ej = j;
            while (ej < b.size() && b.at(ej).isDigit())
                ++ej;
            qsizetype si = i;
            while (si + 1 < ei && a.at(si) == QLatin1Char('0'))
                ++si;
            qsizetype sj = j;
            while (sj + 1 < ej && b.at(sj) == QLatin1Char('0'))
                ++sj;
            const qsizetype la = ei - si;
            const qsizetype lb = ej - sj;
            if (la != lb)
                return la < lb ? -1 : 1;
            for (qsizetype k = 0; k < la; ++k) {
                const int ca = a.at(si + k).digitValue();
                const int cb = b.at(sj + k).digitValue();
                if (ca != cb)
                    return ca < cb ? -1 : 1;
            }
            i = ei;
            j = ej;
            continue;
        }
        if (da != db)   // a digit sorts before a letter or punctuation
            return da ? -1 : 1;
        const QChar ca = a.at(i).toCaseFolded();
        const QChar cb = b.at(j).toCaseFolded();
        if (ca != cb)
            return ca.unicode() < cb.unicode() ? -1 : 1;
        ++i;
        ++j;
    }
    if (i < a.size())
        return 1;
    if (j < b.size())
        return -1;
    // Same "natural" value ("ep01" and "ep1", "A" and "a"): fall back to the
    // exact text so the order stays total.
    return a.compare(b);
}

bool naturalLess(const QString &a, const QString &b)
{
    return naturalCompare(a, b) < 0;
}

QStringList expandPaths(const QStringList &paths, int limit, int maxFolders)
{
    Scan scan;
    scan.limit = limit;
    scan.foldersLeft = maxFolders;
    for (const QString &raw : paths) {
        if (scan.full())
            break;
        if (raw.isEmpty())
            continue;
        QString path = raw;
        const QUrl url(raw);
        if (url.isLocalFile())
            path = url.toLocalFile();
        const QFileInfo info(path);
        if (info.isDir()) {
            scan.folder(info.absoluteFilePath());
        } else if (info.isFile()) {
            if (!isKnownNonMedia(info.fileName()))
                scan.add(info.absoluteFilePath());
        } else {
            scan.add(raw);   // a URL, or a path mpv will report as missing
        }
    }
    return scan.out;
}

QStringList orderDroppedItems(const QStringList &paths)
{
    enum class Kind { File, Folder, Other };   // the order the groups play in
    struct Item
    {
        QString entry;   // as given
        Kind kind;
        QString name;    // file or folder name (the text for Other): the sort key
        QString path;    // absolute path (the text for Other): breaks ties
    };
    QList<Item> items;
    items.reserve(paths.size());
    for (const QString &raw : paths) {
        if (raw.isEmpty())
            continue;
        const QUrl url(raw);
        const QFileInfo info(url.isLocalFile() ? url.toLocalFile() : raw);
        if (info.isFile())
            items.append({raw, Kind::File, info.fileName(), info.absoluteFilePath()});
        else if (info.isDir())
            items.append({raw, Kind::Folder, QDir(info.absoluteFilePath()).dirName(), info.absoluteFilePath()});
        else
            items.append({raw, Kind::Other, raw, raw});
    }
    std::stable_sort(items.begin(), items.end(), [](const Item &a, const Item &b) {
        if (a.kind != b.kind)
            return a.kind < b.kind;
        const int byName = naturalCompare(a.name, b.name);
        if (byName != 0)
            return byName < 0;
        const int byPath = naturalCompare(a.path, b.path);
        return byPath != 0 ? byPath < 0 : a.entry < b.entry;
    });
    QStringList out;
    out.reserve(items.size());
    for (const Item &item : items)
        out.append(item.entry);
    return out;
}

} // namespace media
