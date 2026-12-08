#include "MediaFiles.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QStringDecoder>
#include <QSet>
#include <QThread>
#include <QUrl>

#include <algorithm>
#include <atomic>
#include <vector>

namespace media {

namespace {

// Extensions of formats libmpv (FFmpeg) plays, lower case.
const QSet<QString> &mediaExtensions()
{
    // Never destroyed: a folder scan still running on its own thread while
    // the app quits may read it after static objects are gone.
    static const QSet<QString> &set = *new QSet<QString>{
        // video
        "3g2", "3gp", "3gp2", "3gpp", "amv", "asf", "avi", "bik", "divx", "drc", "dv",
        "dvr-ms", "evo", "f4v", "flv", "h264", "h265", "hevc", "m1v", "m2t", "m2ts",
        "m2v", "m4v", "mjpeg", "mjpg", "mk3d", "mkv", "mov", "mp2v", "mp4", "mp4v",
        "mpe", "mpeg", "mpg", "mpv", "mts", "mxf", "nsv", "nut", "ogm", "ogv", "qt",
        "rm", "rmvb", "roq", "svi", "ts", "tts", "vob", "vp8", "vp9", "webm", "wmv",
        "wtv", "y4m", "av1", "ivf", "obu",
        // camcorder and recorder files under names of their own: JVC's .TOD
        // (MPEG-TS), DVD recorders' .VRO and .m2p (MPEG-PS), Topfield's .trp
        "tod", "vro", "m2p", "trp",
        // audio
        "aac", "ac3", "adts", "aif", "aifc", "aiff", "alac", "amr", "ape", "au", "caf",
        "dff", "dsf", "dts", "dtshd", "eac3", "flac", "m4a", "m4b", "m4r", "mka",
        "mlp", "mp1", "mp2", "mp3", "mpa", "mpc", "oga", "ogg", "opus", "ra", "shn",
        "snd", "spx", "tak", "thd", "tta", "voc", "w64", "wav", "weba", "wma", "wv",
        "xm", "it", "s3m", "mod",
        // Samsung's voice recorder (.3ga), GSM voice memos, Musepack's old names
        "3ga", "gsm", "mpp", "mp+",
        // MIDI music: notes the app plays with its own synthesizer (player/MidiStream.h)
        "mid", "midi", "kar", "rmi",
    };
    return set;
}

// Extensions that are certainly not something to play, lower case.
const QSet<QString> &nonMediaExtensions()
{
    // Never destroyed: a folder scan still running on its own thread while
    // the app quits may read it after static objects are gone.
    static const QSet<QString> &set = *new QSet<QString>{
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
        // a WavPack correction file: read with the .wv beside it, never alone
        "wvc",
    };
    return set;
}

QString lowerSuffix(const QString &fileName);

// Playlists that name the files to play: opened or dropped, the files they
// name take their place in the list (readPlaylist()). mpv could read them
// itself, but it would then play the files in a list of its own, behind the
// app's back: the app's list would show the playlist as one item, Next and
// Previous would skip all of them, and the end of its first file would read
// as the end of the item. A folder scan doesn't read them: the files they
// name are found there anyway.
const QSet<QString> &playlistExtensions()
{
    static const QSet<QString> &set = *new QSet<QString>{"m3u", "m3u8", "pls"};   // never destroyed, as above
    return set;
}

bool isPlaylistFile(const QString &fileName)
{
    return playlistExtensions().contains(lowerSuffix(fileName));
}

// A list of the tracks of one file (a CD image's .cue sheet): mpv plays the
// file it names, with its tracks as chapters. Opened by itself it plays; a
// folder scan doesn't read it (the file it names is found there anyway).
bool isCueSheet(const QString &fileName)
{
    return lowerSuffix(fileName) == QLatin1String("cue");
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

/// The text of a playlist file. UTF-8 (an .m3u8 always is; most others are
/// too); an older .m3u that isn't valid UTF-8 was written in the computer's
/// own code page: on Windows that is what the system decodes, elsewhere
/// Latin-1 (the Western code page's letters, which most such files use).
QString playlistText(const QByteArray &bytes, bool utf8Only)
{
    QStringDecoder utf8(QStringConverter::Utf8);   // skips a byte-order mark
    const QString text = utf8.decode(bytes);
    if (!utf8.hasError() || utf8Only)
        return text;
#ifdef Q_OS_WIN
    QStringDecoder local(QStringConverter::System);
    return local.decode(bytes);
#else
    return QString::fromLatin1(bytes);
#endif
}

#ifndef Q_OS_WIN
/// True for "C:\..." , "C:/..." and "\\server\share": a Windows path.
bool isWindowsAbsolute(const QString &entry)
{
    return (entry.size() >= 3 && entry.at(0).isLetter() && entry.at(1) == QLatin1Char(':')
            && (entry.at(2) == QLatin1Char('\\') || entry.at(2) == QLatin1Char('/')))
           || entry.startsWith(QLatin1String("\\\\"));
}
#endif

/// One entry of a playlist as something to open: a local path (relative
/// ones are relative to the playlist's folder, with either kind of slash,
/// as Windows apps write them), or a URL as it is.
QString resolveEntry(const QString &folder, const QString &entry)
{
    if (entry.startsWith(QLatin1String("file:"), Qt::CaseInsensitive)) {
        const QString local = QUrl(entry).toLocalFile();
        return local.isEmpty() ? entry : QDir::cleanPath(local);
    }
    if (entry.contains(QLatin1String("://")))
        return entry;   // a stream: mpv opens it
#ifndef Q_OS_WIN
    if (isWindowsAbsolute(entry))
        return entry;   // another computer's drive: reported as missing
#endif
    QString path = entry;
    path.replace(QLatin1Char('\\'), QLatin1Char('/'));
    return QDir::cleanPath(QDir::isAbsolutePath(path) ? path : QDir(folder).filePath(path));
}

/// The entries of the playlist at `path`, in order, resolved
/// (resolveEntry()). M3U and M3U8: one entry a line, "#" lines are comments
/// and extra information. PLS: the FileN= lines, by N. An HLS manifest (a
/// saved stream: "#EXT-X-" lines) is one video in pieces, not a list of
/// things to play: `isStreamManifest` is set, and nothing is returned.
QStringList readPlaylist(const QString &path, bool *isStreamManifest)
{
    *isStreamManifest = false;
    QFile file(path);
    // Even a list of 100,000 files is a few MB: anything much bigger is not a playlist.
    constexpr qint64 kMaxBytes = 16 * 1024 * 1024;
    if (file.size() > kMaxBytes || !file.open(QIODevice::ReadOnly))
        return {};
    const QString suffix = lowerSuffix(path);
    const QString text = playlistText(file.readAll(), suffix == QLatin1String("m3u8"));
    const QString folder = QFileInfo(path).absolutePath();
    QStringList entries;
    if (suffix == QLatin1String("pls")) {
        std::vector<std::pair<int, QString>> numbered;
        for (const QString &raw : text.split(QLatin1Char('\n'))) {
            const QString line = raw.trimmed();
            if (!line.startsWith(QLatin1String("file"), Qt::CaseInsensitive))
                continue;
            const qsizetype eq = line.indexOf(QLatin1Char('='));
            bool isNumber = false;
            const int n = line.mid(4, eq - 4).toInt(&isNumber);
            if (eq > 4 && isNumber && eq + 1 < line.size())
                numbered.emplace_back(n, line.mid(eq + 1).trimmed());
        }
        std::stable_sort(numbered.begin(), numbered.end(),
                         [](const auto &a, const auto &b) { return a.first < b.first; });
        for (const auto &entry : numbered)
            entries.append(resolveEntry(folder, entry.second));
    } else {
        for (const QString &raw : text.split(QLatin1Char('\n'))) {
            const QString line = raw.trimmed();
            if (line.startsWith(QLatin1String("#EXT-X-"))) {
                *isStreamManifest = true;
                return {};
            }
            if (!line.isEmpty() && !line.startsWith(QLatin1Char('#')))
                entries.append(resolveEntry(folder, line));
        }
    }
    return entries;
}

std::atomic<int> g_folderDelayMs{0};

// Tests only (see setFolderHookForTests(), setHiddenCheckForTests()). Set
// while no folder is read, so read without a lock.
std::function<void(const QString &)> &folderHook()
{
    static auto &f = *new std::function<void(const QString &)>;   // never destroyed, as above
    return f;
}
std::function<bool(const QFileInfo &)> &hiddenCheck()
{
    static auto &f = *new std::function<bool(const QFileInfo &)>;
    return f;
}

bool isHidden(const QFileInfo &entry)
{
    const auto &check = hiddenCheck();
    return check ? check(entry) : entry.isHidden();
}

/// One folder to read: its path and how far below the opened folder it is.
struct Folder
{
    QString path;
    int depth = 0;
};

/// How deep playlists that name other playlists are followed.
constexpr int kMaxPlaylistDepth = 8;

/// A key for "the same file" between a path that was picked and one that
/// a playlist or CUE sheet names: cleaned, in one Unicode form (macOS may
/// store "é" as "e" and a mark, a playlist as one letter), and on Windows
/// and macOS, whose drives ignore case, without case.
QString fileKey(const QString &absolutePath)
{
    QString key = QDir::cleanPath(absolutePath).normalized(QString::NormalizationForm_C);
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    key = key.toCaseFolded();
#endif
    return key;
}

/// `path` without its extension, as a key (fileKey()).
QString stemKey(const QString &absolutePath)
{
    const QString key = fileKey(absolutePath);
    const QString suffix = lowerSuffix(key);
    return suffix.isEmpty() ? key : key.left(key.size() - suffix.size() - 1);
}

/// The files a CUE sheet names (its FILE lines), resolved like a
/// playlist's entries.
QStringList cueSheetFiles(const QString &path)
{
    QFile file(path);
    constexpr qint64 kMaxBytes = 1024 * 1024;   // a CD's sheet is a few KB
    if (file.size() > kMaxBytes || !file.open(QIODevice::ReadOnly))
        return {};
    const QString text = playlistText(file.readAll(), false);
    const QString folder = QFileInfo(path).absolutePath();
    QStringList files;
    for (const QString &raw : text.split(QLatin1Char('\n'))) {
        const QString line = raw.trimmed();
        if (!line.startsWith(QLatin1String("FILE "), Qt::CaseInsensitive))
            continue;
        QString name = line.mid(5).trimmed();
        if (name.startsWith(QLatin1Char('"'))) {
            const qsizetype end = name.indexOf(QLatin1Char('"'), 1);
            name = end > 0 ? name.mid(1, end - 1) : name.mid(1);
        } else {
            const qsizetype space = name.lastIndexOf(QLatin1Char(' '));   // FILE name.wav WAVE
            if (space > 0)
                name = name.left(space);
        }
        if (!name.isEmpty())
            files.append(resolveEntry(folder, name));
    }
    return files;
}

struct Scan
{
    const std::function<void(QStringList)> &deliver;
    const std::function<bool()> &keepGoing;
    QSet<QString> seenDirs;   // canonical paths
    QSet<QString> seenPlaylists;   // canonical paths: a list that names itself is read once
    int left = 0;             // files still wanted
    int foldersLeft = 0;      // also bounds a huge tree with few media files
    // Files picked by name, together with what is read (fileKey(), of the
    // path as given and of the real one): a playlist picked with them
    // doesn't play them again.
    QSet<QString> picked;
    QSet<QString> pickedStems;   // the same without extensions (CUE sheets)

    void pick(const QFileInfo &info)
    {
        picked.insert(fileKey(info.absoluteFilePath()));
        pickedStems.insert(stemKey(info.absoluteFilePath()));
        const QString real = info.canonicalFilePath();
        if (!real.isEmpty()) {
            picked.insert(fileKey(real));
            pickedStems.insert(stemKey(real));
        }
    }

    bool isPicked(const QFileInfo &info) const
    {
        if (picked.isEmpty())
            return false;
        if (picked.contains(fileKey(info.absoluteFilePath())))
            return true;
        const QString real = info.canonicalFilePath();
        return !real.isEmpty() && picked.contains(fileKey(real));
    }

    /// True if the CUE sheet is for a file that was picked: the file it
    /// names, or one of the same name with another extension (a sheet
    /// written for "album.wav" beside "album.flac", or with no FILE line
    /// mpv can find, named like the sheet). mpv plays a sheet whole, so it
    /// is left out, and the file plays once.
    bool cueIsForPicked(const QFileInfo &cue) const
    {
        if (pickedStems.isEmpty())
            return false;
        if (pickedStems.contains(stemKey(cue.absoluteFilePath())))
            return true;
        const QStringList files = cueSheetFiles(cue.absoluteFilePath());
        return std::any_of(files.cbegin(), files.cend(),
                           [this](const QString &f) {
                               if (pickedStems.contains(stemKey(f)))
                                   return true;
                               const QString real = QFileInfo(f).canonicalFilePath();   // through a link
                               return !real.isEmpty() && pickedStems.contains(stemKey(real));
                           });
    }

    bool full() const { return left <= 0; }

    void give(QStringList files)
    {
        if (files.size() > left)
            files.resize(left);
        left -= int(files.size());
        if (!files.isEmpty())
            deliver(std::move(files));
    }

    /// One thing opened by name, or named by a playlist: a folder is read
    /// (tree()), a playlist gives the files it names (playlist()), a file
    /// is kept unless it is known not to be media, and anything else (a
    /// URL, a path that has gone) is kept as it is, for mpv to open or
    /// report.
    ///
    /// `playlistDepth` is 0 for what was picked, and how many playlists deep
    /// an entry is otherwise. A file that was picked is not given again by
    /// a playlist. With `quiet`, an entry that names a local file that has
    /// gone is left out without a word (see playlist()).
    void named(const QString &raw, int playlistDepth, bool quiet = false)
    {
        if (raw.isEmpty())
            return;
        QString path = raw;
        const QUrl url(raw);
        if (url.isLocalFile())
            path = url.toLocalFile();
        const QFileInfo info(path);
        if (info.isDir()) {
            tree(info.absoluteFilePath(), playlistDepth > 0);
        } else if (info.isFile()) {
            if (isPlaylistFile(info.fileName()))
                playlist(info, playlistDepth, quiet);
            else if (isCueSheet(info.fileName()) && cueIsForPicked(info))
                return;
            else if (isKnownNonMedia(info.fileName()) || (playlistDepth > 0 && isPicked(info)))
                return;
            else
                give({info.absoluteFilePath()});
        } else if (!(quiet && (url.isLocalFile() || !raw.contains(QLatin1String("://"))))) {
            give({raw});
        }
    }

    /// A playlist picked together with files that it names is the "select
    /// all" of an album (its songs and its .m3u): what it names beyond
    /// them (files in other folders, say) still plays, but those files
    /// don't play twice, and its entries for files that have gone (a list
    /// that is out of date) are left out quietly, since what was picked
    /// plays. A playlist that names none of the picked files plays as if
    /// opened by itself.
    void playlist(const QFileInfo &info, int depth, bool quiet = false)
    {
        const QString canonical = info.canonicalFilePath();
        if (depth >= kMaxPlaylistDepth || canonical.isEmpty() || seenPlaylists.contains(canonical))
            return;
        seenPlaylists.insert(canonical);
        bool streamManifest = false;
        const QStringList entries = readPlaylist(info.absoluteFilePath(), &streamManifest);
        if (streamManifest) {
            give({info.absoluteFilePath()});   // mpv plays it as one video
            return;
        }
        if (depth == 0 && !picked.isEmpty())
            quiet = std::any_of(entries.cbegin(), entries.cend(), [this](const QString &entry) {
                const QUrl url(entry);
                const QFileInfo named(url.isLocalFile() ? url.toLocalFile() : entry);
                return named.isFile() && isPicked(named);
            });
        for (const QString &entry : entries) {
            if (full() || !keepGoing())
                return;
            named(entry, depth + 1, quiet);
        }
    }

    /// Reads `top` and everything below it, depth first: a folder's own
    /// files (by name), then each subfolder (by name) in the same way. A
    /// stack, not recursion, so a very deep tree can't overflow a thread's
    /// stack (512 KB on macOS). With `skipPicked` (a folder a playlist
    /// names), files that were picked by name are not given again.
    void tree(const QString &top, bool skipPicked = false)
    {
        std::vector<Folder> stack{{top, 0}};
        while (!stack.empty() && !full() && foldersLeft > 0 && keepGoing()) {
            const Folder folder = std::move(stack.back());
            stack.pop_back();
            std::vector<Folder> subfolders = read(folder, skipPicked);
            // Pushed last first, so the first by name is read next.
            for (auto it = subfolders.rbegin(); it != subfolders.rend(); ++it)
                stack.push_back(std::move(*it));
        }
    }

    /// Hands over the media files of one folder and returns its subfolders,
    /// both in natural order of their names.
    std::vector<Folder> read(const Folder &folder, bool skipPicked)
    {
        const QString canonical = QFileInfo(folder.path).canonicalFilePath();
        if (canonical.isEmpty() || seenDirs.contains(canonical))
            return {};   // gone, or reached again through a link (a loop)
        seenDirs.insert(canonical);
        --foldersLeft;
        if (const int ms = g_folderDelayMs.load())
            QThread::msleep(ms);
        if (const auto &hook = folderHook())
            hook(folder.path);

        // Names are judged first, so a subtitle, picture or .nfo costs no
        // look at the disk beyond the folder listing itself (on a network
        // drive each look is a round trip). Hidden and bundle checks, which
        // may ask the disk, are made only for what would be kept.
        using Named = std::pair<QString, QString>;   // name, absolute path
        std::vector<Named> files;
        std::vector<Named> dirs;
        QDirIterator it(folder.path, QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
        while (it.hasNext()) {
            if (!keepGoing())
                return {};   // stopped: don't finish a big listing on a slow drive
            it.next();
            const QFileInfo entry = it.fileInfo();
            const QString name = entry.fileName();
            if (name.startsWith(QLatin1Char('.')))
                continue;   // ".DS_Store", "._x.mp4", ".git", ...
            if (hasMediaExtension(name) && entry.isFile()) {
                if (!isHidden(entry) && !(skipPicked && isPicked(entry)))
                    files.emplace_back(name, entry.absoluteFilePath());
            } else if (entry.isDir() && !isHidden(entry)
                       // An iMovie or Final Cut library is a folder full of
                       // render files, not the user's.
                       && !entry.isBundle()) {
                dirs.emplace_back(name, entry.absoluteFilePath());
            }
        }
        const auto byName = [](const Named &a, const Named &b) { return naturalLess(a.first, b.first); };
        std::sort(files.begin(), files.end(), byName);
        std::sort(dirs.begin(), dirs.end(), byName);

        QStringList out;
        out.reserve(qsizetype(files.size()));
        for (Named &f : files)
            out.append(std::move(f.second));
        give(std::move(out));

        std::vector<Folder> subfolders;
        if (folder.depth < kMaxFolderDepth) {
            subfolders.reserve(dirs.size());
            for (Named &d : dirs)
                subfolders.push_back({std::move(d.second), folder.depth + 1});
        }
        return subfolders;
    }
};

} // namespace

QStringList mediaNamePatterns()
{
    QStringList patterns;
    patterns.reserve(mediaExtensions().size());
    for (const QString &ext : mediaExtensions())
        patterns.append(QStringLiteral("*.") + ext);
    for (const QString &ext : playlistExtensions())
        patterns.append(QStringLiteral("*.") + ext);
    patterns.append(QStringLiteral("*.cue"));
    patterns.sort();
    return patterns;
}

bool hasMediaExtension(const QString &fileName)
{
    if (baseName(fileName).startsWith(QLatin1String("._")))
        return false;
    return mediaExtensions().contains(lowerSuffix(fileName));
}

bool needsReading(const QStringList &paths)
{
    return std::any_of(paths.cbegin(), paths.cend(), [](const QString &raw) {
        const QUrl url(raw);
        const QString path = url.isLocalFile() ? url.toLocalFile() : raw;
        const QFileInfo info(path);   // a stream's URL is no file: mpv opens it
        return info.isDir() || (info.isFile() && isPlaylistFile(path));
    });
}

bool isKnownNonMedia(const QString &fileName)
{
    // Dot files: ".DS_Store", "._name" resource-fork shadows and the like.
    if (baseName(fileName).startsWith(QLatin1Char('.')))
        return true;
    return nonMediaExtensions().contains(lowerSuffix(fileName));
}

namespace {

bool isMark(QChar c)
{
    return c.category() == QChar::Mark_NonSpacing;
}

// The letter that `c` sorts as, the way Explorer and Finder sort names: a
// letter with accents sorts with its plain letter ("Élan" between "Echo"
// and "Fall", not after "Zoo"), case aside. Only accents come off: a
// letter whose decomposition is more than a letter and marks (a Hangul
// syllable, a ligature) stays as it is.
QChar sortLetter(QChar c)
{
    if (c.unicode() < 0x80)
        return c.toCaseFolded();
    if (c.decompositionTag() == QChar::Canonical) {
        const QString parts = c.decomposition();
        if (!parts.isEmpty() && std::all_of(parts.cbegin() + 1, parts.cend(), isMark))
            return sortLetter(parts.front());
    }
    return c.toCaseFolded();
}

} // namespace

int naturalCompare(const QString &a, const QString &b)
{
    qsizetype i = 0;
    qsizetype j = 0;
    while (i < a.size() && j < b.size()) {
        // Accents written as marks of their own (as macOS may store "é")
        // don't decide the order either.
        if (isMark(a.at(i))) {
            ++i;
            continue;
        }
        if (isMark(b.at(j))) {
            ++j;
            continue;
        }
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
        const QChar ca = sortLetter(a.at(i));
        const QChar cb = sortLetter(b.at(j));
        if (ca != cb)
            return ca.unicode() < cb.unicode() ? -1 : 1;
        ++i;
        ++j;
    }
    while (i < a.size() && isMark(a.at(i)))
        ++i;
    while (j < b.size() && isMark(b.at(j)))
        ++j;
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

void scanPaths(const QStringList &paths, const std::function<void(QStringList)> &deliver,
               const std::function<bool()> &keepGoing, int limit, int maxFolders)
{
    Scan scan{deliver, keepGoing, {}, {}, limit, maxFolders, {}, {}};
    // The files picked by name (all of an album's files selected and
    // dropped, say): a playlist or CUE sheet picked with them doesn't play
    // them twice (Scan::playlist(), Scan::cueIsForPicked()). Only those
    // that play: a cover picture or subtitle beside them plays nothing.
    // Looked up only when a playlist or CUE sheet was picked too.
    const auto localInfo = [](const QString &raw) {
        const QUrl url(raw);
        return QFileInfo(url.isLocalFile() ? url.toLocalFile() : raw);
    };
    const bool listPicked = std::any_of(paths.cbegin(), paths.cend(), [](const QString &raw) {
        return isPlaylistFile(raw) || isCueSheet(raw);
    });
    if (listPicked) {
        for (const QString &raw : paths) {
            const QFileInfo info = localInfo(raw);
            if (info.isFile() && !isPlaylistFile(info.fileName()) && !isCueSheet(info.fileName())
                && !isKnownNonMedia(info.fileName()))
                scan.pick(info);
        }
    }
    for (const QString &raw : paths) {
        if (scan.full() || !keepGoing())
            break;
        scan.named(raw, 0);
    }
}

QStringList expandPaths(const QStringList &paths, int limit, int maxFolders)
{
    QStringList out;
    scanPaths(
        paths, [&out](QStringList files) { out += files; }, [] { return true; }, limit, maxFolders);
    return out;
}

void setFolderDelayForTests(int ms)
{
    g_folderDelayMs.store(ms);
}

void setFolderHookForTests(std::function<void(const QString &folder)> hook)
{
    folderHook() = std::move(hook);
}

void setHiddenCheckForTests(std::function<bool(const QFileInfo &entry)> isHidden)
{
    hiddenCheck() = std::move(isHidden);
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
