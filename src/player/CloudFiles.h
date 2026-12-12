#pragma once

#include <QObject>
#include <QString>
#include <QStringList>

#include <functional>
#include <memory>
#include <optional>

class QTimer;

/// Files that are in iCloud Drive (or another cloud folder) but not on this
/// Mac: macOS lists them like any file and fetches one when it is read.
///
/// That read waits until the whole file has come, minutes for a long video,
/// and nobody can cancel it: mpv, or the look at a file's header before mpv
/// opens it (LocalStreams.h), stood still, with nothing on the screen to say
/// why, and so did every file asked for after it. So such a file is never
/// handed to mpv: the window asks macOS for it (Download), says so, and
/// plays it once it is here.
///
/// Windows has the same: a file in OneDrive that is "online-only" (or a
/// placeholder of another sync app that uses Windows' cloud files, such as
/// Dropbox or Google Drive) is listed with its name and size, and the first
/// read of it waits while Windows downloads it. Such a file is waited for
/// the same way.
///
/// On Linux no file counts as one.
namespace cloudfiles {

/// `path` is a file whose contents are only in the cloud. Quick, and never
/// fetches it. On a Mac, asks the disk only for files in the person's home
/// folder, where macOS keeps cloud folders; on Windows, only for files on
/// the computer's own drives (windows::isCloudOnly()): a network share that
/// doesn't answer isn't asked, so the window may call this.
bool isCloudOnly(const QString &path);

/// The service that a file is downloaded from, for the screen while it is:
/// on a Mac "iCloud" for a file in iCloud Drive, on Windows "OneDrive" for a
/// file in a OneDrive folder; else empty (another service's).
QString serviceName(const QString &path);

/// Windows' side of isCloudOnly() and serviceName(), written so that every
/// computer runs the same logic and tests it (tst_playlist), with a
/// stand-in for the system; only Windows builds ask the real one.
namespace windows {

/// GetFileAttributesW()'s bits that matter here, as winnt.h defines them
/// (CloudFiles.cpp checks them against it on Windows).
constexpr quint32 kAttributeDirectory = 0x10;
constexpr quint32 kAttributeOffline = 0x1000;
constexpr quint32 kAttributeRecallOnOpen = 0x40000;
constexpr quint32 kAttributeRecallOnDataAccess = 0x400000;

/// A file with these attributes has its contents elsewhere, and reading it
/// fetches them first: RECALL_ON_DATA_ACCESS (OneDrive's "online-only",
/// and every cloud files placeholder that isn't here), RECALL_ON_OPEN, or
/// OFFLINE (OneDrive of Windows 8.1, and storage that moves files to tape or
/// the cloud). Never a folder: a OneDrive folder whose list isn't here yet
/// is RECALL_ON_OPEN, and listing it fetches the names alone.
bool attributesSayCloudOnly(quint32 attributes);

/// The question isCloudOnly() puts to Windows: the attributes of
/// `nativeName` (a name CreateFileW takes as it is, from
/// windowspaths::longPathForm(), with backslashes), or none if it can't be
/// read, or if it is on a network drive (a mapped letter), which isn't asked.
using AttributesQuery = std::optional<quint32> (*)(const QString &nativeName);

/// The attributes from Windows itself. Always none off Windows.
std::optional<quint32> systemAttributes(const QString &nativeName);

/// isCloudOnly() on Windows, with `ask` in place of Windows: a path on a
/// network share ("//server/share/...", either separator) or a link is never
/// asked about, and isn't.
bool isCloudOnly(const QString &path, AttributesQuery ask = &systemAttributes);

/// serviceName() on Windows: "OneDrive" if `path` is in one of
/// `oneDriveFolders` (either separator, any case), else empty.
QString serviceName(const QString &path, const QStringList &oneDriveFolders);

/// The person's OneDrive folders, as OneDrive tells them to programs
/// (%OneDrive%, %OneDriveConsumer%, %OneDriveCommercial%).
QStringList oneDriveFolders();

} // namespace windows

/// For tests: what isCloudOnly() answers (nullptr puts the real one back),
/// and how much of any file has come (Download::fraction()). While set, a
/// Download asks macOS for nothing.
void setForTest(std::function<bool(const QString &)> isCloudOnly, std::function<double()> fraction = {});

/// Has the system fetch one file, and says when it is here. On a Mac,
/// deleting it stops the watching alone: what macOS has begun to fetch still
/// comes. On Windows, the fetch is a read of the file on a thread of its own
/// (CloudFilesWindows.cpp), and deleting it cancels that read, which tells
/// OneDrive to stop.
class Download : public QObject
{
    Q_OBJECT
public:
    explicit Download(const QString &path, QObject *parent = nullptr);
    ~Download() override;

    QString path() const { return m_path; }
    /// How much has come, 0 to 1; -1 while that isn't known.
    double fraction() const { return m_fraction; }
    /// Nothing more has come for a while (no internet connection?).
    bool isStalled() const { return m_stalled; }

    static constexpr int kLookMs = 250;
    static constexpr int kStalledMs = 15000;

signals:
    /// fraction() or isStalled() changed.
    void progressed();
    /// The file is on this computer now (or is gone: opening it says which).
    void finished();
    /// It can't be fetched; `why` in the system's words.
    void failed(const QString &why);

private:
    void look();

    struct Native;   // the system's side (CloudFiles.mm, CloudFilesWindows.cpp)
    static std::shared_ptr<Native> startNative(const QString &path);
    static double nativeFraction(const Native &native);
    /// Why macOS gave up on it; empty while it hasn't.
    static QString nativeError(const Native &native);

    QString m_path;
    QTimer *m_timer;
    std::shared_ptr<Native> m_native;
    double m_fraction = -1;
    qint64 m_stillMs = 0;    // since something last came
    int m_errorLooks = 0;    // looks in a row that saw an error
    bool m_stalled = false;
};

} // namespace cloudfiles
