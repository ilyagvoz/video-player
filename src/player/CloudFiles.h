#pragma once

#include <QObject>
#include <QString>

#include <functional>
#include <memory>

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
/// On Windows and Linux no file counts as one.
namespace cloudfiles {

/// `path` is a file whose contents are only in the cloud. Quick, and never
/// fetches it. Asks the disk only for files in the person's home folder,
/// where macOS keeps cloud folders: a network share that doesn't answer
/// isn't asked, so the window may call this.
bool isCloudOnly(const QString &path);

/// "iCloud" for a file in iCloud Drive, else empty (another service's).
QString serviceName(const QString &path);

/// For tests: what isCloudOnly() answers (nullptr puts the real one back),
/// and how much of any file has come (Download::fraction()). While set, a
/// Download asks macOS for nothing.
void setForTest(std::function<bool(const QString &)> isCloudOnly, std::function<double()> fraction = {});

/// Has macOS fetch one file, and says when it is here. Deleting it stops the
/// watching alone: what macOS has begun to fetch still comes.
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
    /// The file is on this Mac now (or is gone: opening it says which).
    void finished();
    /// It can't be fetched; `why` in macOS's words.
    void failed(const QString &why);

private:
    void look();

    struct Native;   // macOS's side (CloudFiles.mm)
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
