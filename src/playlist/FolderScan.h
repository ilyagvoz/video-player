#pragma once

#include "LeftOut.h"

#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QStringList>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>

class QThread;
class QTimer;

/// Reads what the user opened or dropped (folders, many files) into the
/// list of things to play, on a thread of its own, so the window keeps
/// answering while a big folder or a slow network drive is read.
///
/// The files arrive in batches, already in their final order (the order of
/// media::expandPaths()): the first batch as soon as the first folder with
/// media in it has been read, so its first file can start playing at once,
/// then at most every 100 ms, or at once when 500 files wait. Files found
/// are sent within 100 ms even while the drive is still busy with folders
/// that hold nothing to play. Appending the batches one after another gives
/// the whole list.
class FolderScan : public QObject
{
    Q_OBJECT
public:
    enum class Order {
        AsGiven,   ///< `paths` play in the order given
        AsDrop,    ///< sorted first, as media::orderDroppedItems() does
    };

    /// Sorts what is read from the biggest file to the smallest
    /// (media::biggestFirst()), so it all arrives together, once all is read.
    /// Call before start().
    void setBiggestFirst(bool on) { m_biggestFirst = on; }

    /// `skip`: leave out the first this many files of the list (they were
    /// added already, before the reading was stopped).
    explicit FolderScan(const QStringList &paths, Order order = Order::AsGiven, int skip = 0,
                        QObject *parent = nullptr);
    /// Stops the reading. Waits a moment at most for the thread to end (it
    /// stops between two entries of a folder); a drive that hangs can keep
    /// it longer, and then it ends on its own, without the window waiting.
    ~FolderScan() override;

    /// Waits up to `ms` for the threads of every scan, stopped ones too, and
    /// of every look(), to end. For quitting the app. True if none is left.
    static bool waitForAllThreads(int ms);

    /// What a look at a few files told (look()).
    struct Look
    {
        /// One of them is a folder after all (named like a file: "Film.mkv"):
        /// they are read as a folder is, in the background.
        bool read = false;
        /// Otherwise what they give, in order: media::expandPaths() of them
        /// (a CUE sheet's tracks, say). Empty if nothing in them plays.
        QStringList files;
        /// Where in `files` the one asked for is (LookOptions::folder).
        int start = 0;
        /// `files` are the folder of the one asked for (LookOptions::folder),
        /// in the order the list has them (LookOptions::biggestFirst).
        bool folder = false;
        /// Of them, the files that can't play, which `files` leaves out
        /// and the window tells of (media::namedNotMedia()): not a video
        /// or song saved under a name that says otherwise ("clip.txt"),
        /// which only a look inside tells, on this thread.
        QStringList notMedia;
    };
    struct LookOptions
    {
        bool folder = false;         ///< one video: the other videos of its folder too (media::videosBeside())
        bool biggestFirst = false;   ///< sorted by media::biggestFirst()
    };
    /// A few files opened or dropped together, named like media files
    /// (media::namesOnlyFiles()): looks at them on the disk on a thread of
    /// its own, as on a network drive one look can take a second or more (a
    /// NAS waking its disks, a share on busy Wi-Fi), and the window must not
    /// stop answering for it. Waits up to `waitMs` for the answer, which a
    /// local disk gives in well under a millisecond: returns it if it came
    /// in time. If not, returns none, and `late` gets it on `context`'s
    /// thread once it comes, unless `context` is gone by then. Call it on
    /// the thread of `context`, which has an event loop.
    static std::optional<Look> look(const QStringList &paths, Order order, LookOptions options, int waitMs,
                                    QObject *context, std::function<void(const Look &)> late);

    void start();
    /// No filesFound() or finished() is sent after this returns.
    void stop();
    bool isRunning() const { return m_running; }
    /// Goes up as the disk gives what is read: one that stays as it is waits
    /// for the disk.
    int steps() const { return m_shared->steps.load(); }

    /// What was asked for, as given.
    QStringList paths() const { return m_paths; }

    /// What the reading left out because it reached its bounds
    /// (media::kMaxFiles, media::kMaxFolders, media::kMaxFolderDepth). Set
    /// by the time finished() is sent.
    media::LeftOut leftOut() const { return m_leftOut; }
    /// One folder was asked for (and it is there). Told only when the
    /// window has something to say about it: by the time finished() is
    /// sent, if nothing was found or a bound left something out. Looked at
    /// on the reading thread, so the window doesn't look at the disk.
    bool askedOneFolder() const { return m_oneFolder; }
    /// Of what was asked for, the files certainly not video or audio by
    /// their names (media::namedNotMedia()), which the list leaves out: not
    /// a folder named like such a file ("Trip.bak"), which is read as a
    /// folder is, nor a video or song saved under such a name ("clip.txt"),
    /// which plays. Looked at on the reading thread, so the window doesn't
    /// look at the disk. Set by the time finished() is sent; empty when the
    /// reading skips files already added (`skip`), or a bound was reached
    /// (leftOut(), which the window tells instead).
    QStringList namedNotMedia() const { return m_notMedia; }

signals:
    /// The next files of the list (never empty).
    void filesFound(const QStringList &files);
    /// All read (sent after the last filesFound()); not sent after stop().
    void finished();

private:
    // Between this object and its thread, which may outlive it.
    struct Shared
    {
        std::mutex lock;                   // held while the thread posts to this object
        bool stop = false;                 // under `lock`: post nothing more
        std::atomic<bool> stopping{false}; // read nothing more (checked without the lock)
        std::atomic<int> steps{0};         // steps()
        QStringList found;                 // under `lock`: read, not sent yet
    };

    /// On the window's thread: the thread has found more files.
    void onFound();
    /// Sends the files that wait, if any.
    void sendFound();

    QStringList m_paths;
    Order m_order;
    int m_skip = 0;
    bool m_biggestFirst = false;
    std::shared_ptr<Shared> m_shared = std::make_shared<Shared>();
    QPointer<QThread> m_thread;   // deletes itself once it has ended
    bool m_running = false;
    media::LeftOut m_leftOut;
    bool m_oneFolder = false;
    QStringList m_notMedia;
    QTimer *m_batchTimer;         // sends what waits, 100 ms after the last batch
    bool m_sentAny = false;       // the first batch went out
    QElapsedTimer m_sinceSent;    // since the last batch (or the start)
};
