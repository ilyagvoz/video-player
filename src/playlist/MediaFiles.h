#pragma once

#include <QString>
#include <QStringList>

/// Turning what the user opened or dropped (files and folders) into the list
/// of things to play. No widgets, so it is unit-tested headless.
namespace media {

/// True if the file name has an extension of a video or audio format libmpv
/// plays. Case-insensitive; the path need not exist.
bool hasMediaExtension(const QString &fileName);
/// The same for video formats only.
bool hasVideoExtension(const QString &fileName);

/// True for files that are certainly not something to play: pictures,
/// subtitles, text, documents, archives, programs, and dot files (such as
/// macOS's ".DS_Store" and "._name" resource-fork shadows). Case-insensitive.
bool isKnownNonMedia(const QString &fileName);

/// "Natural" order of names: digit runs compare as numbers ("ep2" before
/// "ep10"), letters compare case-insensitively, then the plain text breaks
/// ties so the order is total and stable.
bool naturalLess(const QString &a, const QString &b);
int naturalCompare(const QString &a, const QString &b);

/// Expands `paths` (files, folders, or URLs given as text) into an ordered
/// list of things to play:
///  - a folder becomes its media files, in natural order, followed by each
///    subfolder's (also in natural order), recursively; files that are not
///    media, hidden files and hidden folders are skipped, and a folder
///    reached twice (through a link) is read once;
///  - a file named directly is kept unless it is known not to be media (an
///    unusual extension may still be a format mpv can play);
///  - anything else that is not an existing path (e.g. an http:// URL) is
///    kept as it is;
///  - `paths` keeps its own order; files come back as absolute paths.
/// Stops after `limit` entries or `maxFolders` folders read, so dropping a
/// whole disk returns in reasonable time instead of freezing the app.
QStringList expandPaths(const QStringList &paths, int limit = 20000, int maxFolders = 5000);

/// The videos in the folder of the video `file`, itself included, in natural
/// order: no subfolders, audio or hidden files. Only `file` if it is not an
/// existing video file.
QStringList videosBeside(const QString &file);

/// Size in bytes of a local file (a path or a file:// URL); -1 for anything
/// else, such as a stream or a missing file.
qint64 fileSize(const QString &path);

/// `files` from the biggest to the smallest; those of the same size keep their
/// order, and those with no size come last.
QStringList biggestFirst(const QStringList &files);

} // namespace media
