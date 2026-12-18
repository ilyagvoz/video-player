#pragma once

#include "LeftOut.h"

#include <QHash>
#include <QString>
#include <QStringList>

#include <functional>
#include <string>

class QFileInfo;

/// Turning what the user opened or dropped (files and folders) into the list
/// of things to play. No widgets, so it is unit-tested headless.
namespace media {

/// True if the file name has an extension of a video or audio format libmpv
/// plays. Case-insensitive; the path need not exist. Under VDR's type name
/// (.vdr) only a recording's pieces, 001.vdr to 255.vdr: the recorder's own
/// files beside them (index.vdr, info.vdr, marks.vdr, resume.vdr,
/// summary.vdr) are known not to be media (isKnownNonMedia()).
bool hasMediaExtension(const QString &fileName);

/// The same for video formats only.
bool hasVideoExtension(const QString &fileName);

/// Karaoke discs as rippers save them ("MP3+G"): each track is two files of
/// one name in one folder, its song (usually an MP3) and its CD+Graphics
/// pictures (.cdg: the lyrics and screens, 300x216, no sound). The pictures
/// are the track: a folder or a pick lists the .cdg alone (expandPaths()),
/// and the player plays it with its song as its sound (MpvPlayer,
/// LocalStreams.h), so skips move both. Pictures with no song beside them
/// play silent: they are what there is of that track.
///
/// True if `fileName` is named as CD+G pictures (.cdg). Case-insensitive.
bool isKaraokePictures(const QString &fileName);

/// The type names a karaoke track's song may have, in the order one is
/// chosen when the pictures have more than one beside them.
const QStringList &karaokeSongExtensions();

/// Of `names` (file names in one folder), the song of the pictures named
/// `picturesName`: the same name with a song's type name, case and Unicode
/// form aside ("Track 01.MP3" for "track 01.cdg"), the first type of
/// karaokeSongExtensions() there. Empty if none. Looks at no disk.
QString karaokeSongAmong(const QString &picturesName, const QStringList &names);

/// The same for every name at once: of `names` (file names in one folder),
/// each song karaokeSongAmong() would choose, by its name without the type
/// name, case and Unicode form aside. One pass over `names`.
QHash<QString, QString> karaokeSongsByName(const QStringList &names);

/// The song beside the pictures at `picturesPath` (a .cdg), as
/// karaokeSongAmong() chooses it, spelled in the pictures' folder as
/// `picturesPath` writes it. Empty if there is none. Looks at the disk (on
/// Windows and macOS one look per type name, then the folder's listing if
/// none was there; elsewhere the listing): never on the window's thread.
QString karaokeSongBeside(const QString &picturesPath);

/// The videos in the folder of the video `file`, itself included, in natural
/// order: no subfolders, audio or hidden files, nor another program's file
/// under a video's type name (a .dif spreadsheet beside a DV clip). Only
/// `file` if it is not an existing video file, or is such a file itself. Reads the disk: not on the window's thread.
QStringList videosBeside(const QString &file);

/// `files` from the biggest to the smallest; those of the same size keep
/// their order, and those with no size (streams, missing files) come last.
/// Reads the disk, so not on the window's thread, and remembers each size
/// for knownSize().
QStringList biggestFirst(const QStringList &files);
/// The size in bytes biggestFirst() last found for `path`; -1 if it found
/// none. Looks at no disk; any thread.
qint64 knownSize(const QString &path);
/// Where a file goes among files of the same size that are listed already
/// (Playlist::sortBySize()): files of one folder in natural order of their
/// names ("Ep 1" before "Ep 2" before "Ep 10"), files of different folders
/// by their folders' paths, in natural order (a folder's own files before
/// those of its subfolders), so each folder's files stay together. Takes
/// local paths or file URLs. Looks at no disk.
int sameSizeCompare(const QString &a, const QString &b);

/// The extensions hasMediaExtension() accepts, and those of playlists
/// (M3U, M3U8, PLS) and CUE sheets, as name patterns ("*.mp4"), sorted: the
/// "Video and audio files" filter of the Open dialogs.
QStringList mediaNamePatterns();

/// True if each of `paths` is, by its name alone, a file the window can add
/// at once with a few others: a video or audio file, a CUE sheet, a file
/// that is certainly not media (isKnownNonMedia(): a film's subtitles,
/// poster or notes picked with it, left out when added), or a stream (a
/// URL). The window looks at them on the disk on a thread of its own first
/// (FolderScan::look()), as one may be a folder after all (anyFolder()).
/// False if one is a playlist, or has a name that tells nothing (no
/// extension, an unknown one: it may be a folder): those are read in the
/// background. Looks at no disk.
bool namesOnlyFiles(const QStringList &paths);

/// True if any of `paths` (local paths or file URLs; streams are skipped)
/// is a folder. Looks at the disk for each: on a network drive each look
/// is a round trip to the server, so never call it on the window's thread.
bool anyFolder(const QStringList &paths);

/// True for files that are certainly not something to play: pictures,
/// subtitles, text, documents, archives, programs, dot files (such as
/// macOS's ".DS_Store" and "._name" resource-fork shadows), and a VDR
/// recording's own files under its type name (index.vdr, info.vdr, ...: all
/// but the pieces, see hasMediaExtension()). Case-insensitive.
bool isKnownNonMedia(const QString &fileName);

/// Of what was opened or dropped, the names of the files certainly not
/// video or audio by their names (isKnownNonMedia(): a photo, a text
/// file), which the list leaves out and the window tells of. Not dot names
/// (".DS_Store"): a hidden folder is named so too, and macOS leaves such
/// files beside what a person drags, unseen. Not streams. With `isFolder`,
/// not what it says is a folder ("Trip.bak" is read as one); with
/// `isMedia`, not what it says is a video or song all the same (a video
/// saved as "clip.txt": expandPaths() keeps it, as looksLikeMedia() says).
/// Pass neither on the window's thread, where a look at the disk could
/// hold up the window on a slow network drive.
QStringList namedNotMedia(const QStringList &paths,
                          const std::function<bool(const QString &path)> &isFolder = {},
                          const std::function<bool(const QString &path)> &isMedia = {});

/// "Natural" order of names: digit runs compare as numbers ("ep2" before
/// "ep10"), letters compare case-insensitively and with accents aside ("é"
/// sorts with "e", as Explorer and Finder sort), then the plain text breaks
/// ties so the order is total and stable.
bool naturalLess(const QString &a, const QString &b);
int naturalCompare(const QString &a, const QString &b);

/// naturalCompare()'s last step, for names that are the same in natural
/// order ("ep01" and "ep1", "Show" and "show", "アニメ" and "あにめ"): the
/// text decides, a voiced kana before the kind of kana ("カッコウ" before
/// "がっこう"). For names with no kana in them, their plain text.
int naturalTieCompare(const QString &a, const QString &b);

/// naturalCompare()'s order worked out once for a name, so that a folder of
/// tens of thousands of files sorts in a moment: two keys compare (as plain
/// numbers, std::u32string's own order) as naturalCompare() compares the
/// names, all but its last step, naturalTieCompare(), which is the
/// caller's. naturalCompare() looks up each letter's case and accents again
/// at every comparison; for 25,000 names that took a quarter of a second of
/// the reading thread's time before the first file could play, and several
/// times that on a busy computer.
std::u32string naturalSortKey(const QString &name);

/// How deep below an opened folder files are still looked for. Real media
/// folders are a few levels deep; this only bounds a pathological tree.
constexpr int kMaxFolderDepth = 64;

/// The most files one open or drop adds, and the most folders it reads.
/// Far past real libraries (a music library laid out artist / album has a
/// folder per album: 400 artists with 15 albums each is 6,400 folders);
/// they only bound a runaway walk, such as a whole drive dropped by
/// mistake. Folders are read in the background (FolderScan), and 200,000
/// files fill the list in a few seconds. A folder reached twice (a link
/// that loops back) is read once and counts once.
constexpr int kMaxFiles = 200000;
constexpr int kMaxFolders = 50000;

/// The most files of folders one open or drop looks inside because their
/// names don't say what they are (no extension, an unknown one, ".txt": a
/// video saved as "clip", "Show.S01E02" or "clip.txt"). Each look is one
/// read of the file's first 4 KB (media::looksLikeMedia()), on a network
/// drive a round trip to the server, made on the reading thread; this
/// bounds what a folder of thousands of such files (a home folder dropped
/// by mistake) costs: at 256, under a second on a network drive at a few
/// milliseconds a round trip, before that folder's files play. Files past
/// it are left out, as all such files were, and the window says so
/// (LeftOut::unread).
constexpr int kMaxLooksInside = 256;

/// Files under a type name of media that other programs use too (a .ts, .mts,
/// .dif, .stm, .skm, .mod, .mpp or .ser under 16 MB, a .msf of any size) are looked inside,
/// so a spreadsheet or web page under such a name is left out of a folder: one
/// read of 1084 bytes each (media::looksLikeOtherAppsFile()), a round trip on a
/// network drive. Once this many of one type name and one name shape in a row
/// in a folder (the digits and hashes in their names aside: "segment0001.ts",
/// "segment0002.ts") were read and proved not to be another program's, the rest
/// of that shape in that folder are taken at their names unread: a saved web
/// stream's thousands of small .ts pieces cost this many reads, not one each. A
/// file of another shape there (a "config.ts" after "clip1.ts" to "clip8.ts")
/// is still read, and one that couldn't be read, or is only in the cloud,
/// counts for nothing.
constexpr int kSharedNameTrustAfter = 8;

/// The reads of such files (above) that one open or drop, or one look
/// beside an opened video, gives to whichever files come first: a tree of
/// thousands of program sources (.ts, .mts) may take them all. Past them,
/// reads go by name shape (kSharedNameShapeReads, below), so a folder of
/// clips read after a code project in one drop is judged by its own files.
/// A TypeScript declaration (".d.ts", ".d.mts") is a program's by its name,
/// unread.
constexpr int kMaxSharedNameLooks = 256;

/// All reads (kMaxSharedNameLooksInAll, below) of one look beside an
/// opened video: the opened video waits for that look, and each read is a
/// round trip on a network drive, so it keeps its cost from before the
/// reads by name shape (256 first reads and 32 more: some 0.9 s at 3 ms a
/// read), not a dropped folder's 1,024. Past them, a file no read reached
/// is judged by the reads of its folder, as a drop's are.
constexpr int kMaxSharedNameLooksBeside = kMaxSharedNameLooks + 32;

/// Past kMaxSharedNameLooks, the reads a name shape (a type name, and the
/// name with its digits and hashes aside) still has in each folder, while
/// all reads last (kMaxSharedNameLooksInAll): every shape not read there
/// yet gets one, however many other shapes the folder read before it, so
/// short clips beside a project's many sources are each read. Its reads
/// then judge the rest of the shape there: at once if one was a media
/// file's (kept, unless more were programs'), else once this many were
/// programs' (left out unread, and the window says so: LeftOut::programs).
/// Two, so one note at the head of a run of clips ("part1.ts" text,
/// "part2.ts" to "part20.ts" clips) doesn't take them with it, while a
/// folder of numbered sources costs two reads. Looks that prove nothing
/// (a file only in the cloud, or unreadable) stop at this many for a
/// shape too, and its files then are kept at their names, as those were:
/// three looks at most for a shape.
constexpr int kSharedNameShapeReads = 2;

/// All reads of files under a shared type name that one open or drop makes
/// (one look beside an opened video makes kMaxSharedNameLooksBeside), the
/// shapes' own included. Once
/// they are spent, a file of a shape no read reached in its folder is
/// judged by that folder's reads: left out unread where more were
/// programs' than media, else kept at its name, as before these looks.
/// A folder with no reads of its type there is judged by the folders
/// beside it (kSharedNameFoldersThatTell, below).
constexpr int kMaxSharedNameLooksInAll = 1024;

/// Once all reads of a drop are spent (kMaxSharedNameLooksInAll), a folder
/// that had no read of a type name is judged by the folders beside it:
/// going up from it, the first folder whose other subfolders (or own
/// files) had reads of that type. Where at least this many of those
/// branches were found programs' and none media, its small files of that
/// type (kSharedNameFoldersJudgeMaxBytes) are left out unread, as a
/// package of a code tree's thousands is like the packages read before
/// it ("node_modules/pkg700/dist" after "pkg0" to "pkg204"). Any branch
/// of media among them, and they are kept at their names, as before: a
/// folder of clips beside projects and a folder of other clips. Fewer,
/// and none media, don't tell: the folder above judges, so a package's
/// "src" beside its own "dist" of declarations is judged by the packages
/// beside it, and a camcorder's card dropped beside one code project is
/// kept unless the drop holds this many more above it. A package
/// manager's folder of packages ("node_modules") on the way up, with no
/// branch of media, tells by its name alone, and there files of any size
/// are judged, but for a size of whole packets: a second project's
/// packages, read after the first project spent the reads. Only .ts
/// and .mts files are judged so (a tracker song's .mod beside Go tools'
/// "go.mod" isn't), and only those of a name shape with fewer than
/// kSharedNameTrustAfter files in their folder: a saved stream's pieces,
/// or a recorder's numbered clips, are kept at their names, as before.
/// So is a file whose size is whole transport stream packets (188 or 192
/// bytes each), where more than half the small files of its type in its
/// folder are too and no script (.js, .map...) or declaration (.d.ts) is
/// beside them: a short stream, an "intro.ts", clips of names of their own.
constexpr int kSharedNameFoldersThatTell = 3;

/// The size from which a file is kept at its name, not judged by the
/// folders beside its own (kSharedNameFoldersThatTell): a program's
/// source is text of a few kilobytes, and a second of video is more than
/// this, so a folder of real clips after spent reads is kept, even among
/// code projects. Inside a package manager's tree ("node_modules"), a
/// package's source may be bigger ("effect/src/Effect.ts", 900 KB): there
/// any size is judged, but a size of whole packets, a clip's, is kept.
constexpr qint64 kSharedNameFoldersJudgeMaxBytes = 128 * 1024;

// struct LeftOut, what a scan left out at its bounds: playlist/LeftOut.h.

/// Expands `paths` (files, folders, or URLs given as text) into an ordered
/// list of things to play:
///  - a folder becomes its media files, in natural order, followed by each
///    subfolder's (also in natural order), recursively, down to
///    kMaxFolderDepth levels; files that are not media, hidden files and
///    hidden folders are skipped, and a folder reached twice (through a
///    link, or a link that loops back) is read once;
///  - a file in a folder under a type name that other programs use too
///    (a .dif spreadsheet, an .stm web page, a .ts or .mts program source) is left
///    out if its first bytes are plainly that program's: text, a ZIP, an
///    Office file (one read of 1084 bytes, for such files under 16 MB and any
///    .msf, until kSharedNameTrustAfter of one type name and name shape in a
///    row in a folder are media, and kMaxSharedNameLooks in all; past that,
///    each name shape in each folder gets up to three looks of its own
///    (kSharedNameShapeReads) while kMaxSharedNameLooksInAll last, and
///    what its reads found to be programs' is left out unread);
///  - a file in a folder whose name doesn't say what it is (no extension,
///    an unknown one, ".txt") is kept if its first bytes are a video's or a
///    song's (looksLikeMedia()), for up to kMaxLooksInside such files;
///  - a file named directly is kept unless it is known not to be media (an
///    unusual extension may still be a format mpv can play), or is so by
///    its name but its first bytes are a video's or a song's (a video
///    saved as "clip.txt", a download still named "film.mp4.part");
///  - a playlist named directly (.m3u, .m3u8, .pls) becomes what it names,
///    in its order, each entry taken as if named here (a relative path is
///    relative to the playlist's folder; either kind of slash); a playlist
///    it names is followed too, a few levels deep, each read once. A folder
///    scan doesn't read playlists or CUE sheets (the files they name are
///    found there anyway). Named together with files it lists (all of an
///    album's files selected and dropped), a playlist doesn't play those
///    files twice, and its entries for files that have gone are left out
///    quietly (those in a folder that is there: one on an unplugged drive
///    is kept, for mpv to report); a CUE sheet named with the file it is
///    for is left out, and if it names other files too (one file a track),
///    those play as a playlist's would. So is a CUE sheet named with the
///    folder of its files (an album's folder and its own sheet): the
///    folder's files play, each once. Named with other files (a playlist
///    and one unrelated video), each plays. A folder named with files or
///    playlists that give some of its files gives only the rest: each file
///    plays once.
///    A saved HLS stream (an .m3u8 with "#EXT-X-" lines) is one video,
///    kept as it is;
///  - anything else that is not an existing path (e.g. an http:// URL) is
///    kept as it is;
///  - `paths` keeps its own order; files come back as absolute paths.
/// Stops after `limit` entries or `maxFolders` folders read, so dropping a
/// whole disk ends in reasonable time; `leftOut`, if not null, says whether
/// it stopped short (and why).
QStringList expandPaths(const QStringList &paths, int limit = kMaxFiles, int maxFolders = kMaxFolders,
                        LeftOut *leftOut = nullptr);

/// expandPaths() a piece at a time, for reading big folders in the
/// background (FolderScan): `deliver` gets the files in playlist order, a
/// folder's worth (or one named file) per call, never an empty list. Before
/// each folder `keepGoing` is asked; false stops the walk (and is no bound
/// reached: nothing is marked left out for it). Returns what a bound left
/// out.
LeftOut scanPaths(const QStringList &paths, const std::function<void(QStringList)> &deliver,
                  const std::function<bool()> &keepGoing, int limit = kMaxFiles, int maxFolders = kMaxFolders);

/// Tests only: the bounds FolderScan reads with, in place of kMaxFiles and
/// kMaxFolders, so a window test can reach them with a small folder. 0
/// (the default) for either keeps its constant. Set it while nothing is read.
void setScanLimitsForTests(int files, int folders);
/// The bounds FolderScan reads with: kMaxFiles and kMaxFolders, unless a
/// test set others (setScanLimitsForTests()).
int scanFileLimit();
int scanFolderLimit();

/// Tests only: wait this long before reading each folder, as a slow network
/// drive does. 0 (the default) turns it off.
void setFolderDelayForTests(int ms);

/// Tests only: called on the reading thread before each folder is read,
/// with its path, after the delay above. A test can hold the read there,
/// as a drive that hangs, and let it go on when it wants: no sleeping, no
/// timing. Empty (the default) turns it off. Set it while nothing is read.
void setFolderHookForTests(std::function<void(const QString &folder)> hook);

/// Tests only: called on the reading thread with each list of files just
/// before it is handed over (scanPaths()'s `deliver`), so a test can tell
/// what the reading thread itself took to get there: tst_big_folder leaves
/// out its waits for a CPU, the machine's and not the app's. Empty (the
/// default) turns it off. Set it while nothing is read.
void setHandOverHookForTests(std::function<void(const QStringList &files)> hook);

/// Tests only: replaces QFileInfo::isHidden() for the files and folders
/// read, so a test on Linux (where only a leading dot hides a name) can
/// play a system where hidden is a mark of its own, as on Windows: there a
/// ".git" folder is not hidden by its name. Empty (the default) turns it
/// off. Set it while nothing is read.
void setHiddenCheckForTests(std::function<bool(const QFileInfo &entry)> isHidden);

/// Tests only: called each time a scan looks at the disk to tell whether
/// a playlist's entry is a picked file reached through a link (once per
/// entry, and once per folder), with the path looked at. A test counts
/// the calls: a big list must cost few. Empty (the default) turns it off.
/// Set it while nothing is read.
void setDiskLookHookForTests(std::function<void(const QString &path)> hook);

/// Tests only: called each time a file under a type name that other
/// programs share is read to tell whether it is theirs (see
/// kSharedNameTrustAfter), with its path, by a folder's scan or a look
/// beside an opened video. A test counts the calls: a folder of thousands
/// of small .ts pieces must cost few. Empty (the default) turns it off.
/// Set it while nothing is read.
void setSharedNameLookHookForTests(std::function<void(const QString &path)> hook);

/// The order the items of one drop play in (or of one pick in a file dialog,
/// or one batch opened from Finder), whatever order the file manager handed
/// them over in. File managers send a selection in their own order: Windows
/// Explorer puts the item the user grabbed first, so dragging episodes 1-10
/// by episode 5 would start mid-series, and a "Bonus" folder could land
/// between two episodes.
///
/// The order, so the same items always give the same playlist:
///  1. loose files, by name;
///  2. then folders, by name (each later becomes its own media files, see
///     expandPaths());
///  3. then anything that is not an existing file or folder (a URL, a path
///     that has gone), by its text.
/// Names compare with naturalCompare(); equal names (from different folders)
/// fall back to the whole path. Local file URLs count as paths and come back
/// as given. Where in the playlist the items go is the caller's choice.
QStringList orderDroppedItems(const QStringList &paths);

} // namespace media
