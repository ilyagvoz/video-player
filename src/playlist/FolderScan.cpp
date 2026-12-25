#include "FolderScan.h"

#include "MediaFiles.h"
#include "MediaSniff.h"
#include "ScanSteps.h"

#include <QDeadlineTimer>
#include <QFileInfo>
#include <QThread>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <system_error>
#include <thread>

namespace {

constexpr int kBatchFiles = 500;   // a batch is sent once it has this many files,
constexpr int kBatchMs = 100;      // or this long after the previous one

// Scan threads still running, stopped ones included (they may outlive
// their FolderScan).
std::mutex &liveLock()
{
    static std::mutex &m = *new std::mutex;   // never destroyed: see waitForAllThreads()
    return m;
}
std::condition_variable &liveChanged()
{
    static std::condition_variable &c = *new std::condition_variable;
    return c;
}
int g_live = 0;   // under liveLock()

std::atomic<int> g_steps{0};   // folderScanSteps()

// Whether the system lets no one in here read `folder`. Asked by reading it:
// macOS says yes to a question about the permissions of a folder it guards
// (Downloads, say, if the person refused the player), and then refuses.
bool isRefused(const QString &folder)
{
    std::error_code error;
    const std::filesystem::directory_iterator entries(QFileInfo(folder).filesystemAbsoluteFilePath(), error);
    return error == std::errc::permission_denied || error == std::errc::operation_not_permitted;   // the second: macOS's
}

// Lives as long as the program, on the thread of the first look() (the
// window's): the answers of looks that came late are handed to it, never to
// an object that may be deleted meanwhile.
QObject *lookPostbox()
{
    static QObject *box = new QObject;
    return box;
}

} // namespace

int folderScanSteps()
{
    return g_steps.load();
}

FolderScan::FolderScan(const QStringList &paths, Order order, int skip, QObject *parent)
    : QObject(parent)
    , m_paths(paths)
    , m_order(order)
    , m_skip(skip)
    , m_batchTimer(new QTimer(this))
{
    m_batchTimer->setSingleShot(true);
    connect(m_batchTimer, &QTimer::timeout, this, &FolderScan::sendFound);
}

bool FolderScan::waitForAllThreads(int ms)
{
    std::unique_lock<std::mutex> lock(liveLock());
    return liveChanged().wait_for(lock, std::chrono::milliseconds(ms), [] { return g_live == 0; });
}

std::optional<FolderScan::Look> FolderScan::look(const QStringList &paths, Order order, LookOptions options,
                                                 int waitMs, QObject *context, std::function<void(const Look &)> late)
{
    struct Answer
    {
        std::mutex lock;
        std::condition_variable came;
        bool done = false;       // under `lock`
        bool tooLate = false;    // under `lock`: no one waits; post it
        Look look;               // under `lock`, once done
    };
    const auto answer = std::make_shared<Answer>();
    QObject *box = lookPostbox();
    {
        const std::lock_guard<std::mutex> lock(liveLock());
        ++g_live;
    }
    std::thread([answer, box, paths, order, options, context = QPointer<QObject>(context), late = std::move(late)] {
        Look look;
        // The names were told on the window's thread (namesOnlyFiles());
        // what only the disk can tell is whether one is a folder after
        // all ("Show.mkv"): that one is read like any folder.
        look.read = !media::namesOnlyFiles(paths) || media::anyFolder(paths);
        if (!look.read) {
            look.files = media::expandPaths(order == Order::AsDrop ? media::orderDroppedItems(paths) : paths);
            const QString one = look.files.size() == 1 ? look.files.first() : QString();
            if (options.folder && !one.isEmpty()) {
                look.files = media::videosBeside(one);
                look.folder = true;
            }
            if (options.biggestFirst)
                look.files = media::biggestFirst(look.files);
            if (!one.isEmpty())
                look.start = int(look.files.indexOf(one));
            // None of them is a folder (look.read): what is left out is
            // what can't play by its name, bar a video or song saved under
            // such a name, which expandPaths() kept.
            look.notMedia = media::namedNotMedia(paths, {}, media::looksLikeMedia);
        }
        bool post = false;
        {
            const std::lock_guard<std::mutex> lock(answer->lock);
            answer->done = true;
            post = answer->tooLate;
            if (!post)
                answer->look = look;
        }
        answer->came.notify_all();
        // `context` is only read on its own thread, where it is deleted.
        if (post) {
            QMetaObject::invokeMethod(box, [context, late, look] {
                if (context)
                    late(look);
            }, Qt::QueuedConnection);
        }
        const std::lock_guard<std::mutex> lock(liveLock());
        --g_live;
        liveChanged().notify_all();
    }).detach();

    std::unique_lock<std::mutex> lock(answer->lock);
    if (answer->came.wait_for(lock, std::chrono::milliseconds(std::max(0, waitMs)), [&] { return answer->done; }))
        return std::move(answer->look);
    answer->tooLate = true;
    return std::nullopt;
}

FolderScan::~FolderScan()
{
    stop();
    // The thread only reads the disk now and posts nothing more. A moment
    // for it to end; if a slow drive keeps it longer, it ends (and deletes
    // itself) on its own, and the window doesn't wait for it.
    if (m_thread)
        m_thread->wait(QDeadlineTimer(100));
}

void FolderScan::start()
{
    if (m_thread)
        return;
    m_running = true;
    m_sinceSent.start();
    const std::shared_ptr<Shared> shared = m_shared;
    {
        const std::lock_guard<std::mutex> lock(liveLock());
        ++g_live;
    }
    m_thread = QThread::create([this, shared, paths = m_paths, order = m_order, skip = m_skip,
                                biggestFirst = m_biggestFirst] {
        // Runs on the scan's own thread, and may outlive this object: it
        // touches `this` only to post to it, under the lock, and only until
        // stop() (which the destructor calls) has set `stop`. Anything
        // posted is dropped if the object is deleted before it arrives.
        const auto keepGoing = [&shared] {
            if (shared->stopping.load())
                return false;
            ++g_steps;   // a disk that answers after the stop says nothing of the next scan's
            return true;
        };
        const auto post = [this, &shared](auto &&call) {
            const std::lock_guard<std::mutex> lock(shared->lock);
            if (!shared->stop)
                QMetaObject::invokeMethod(this, std::forward<decltype(call)>(call), Qt::QueuedConnection);
        };

        // The files go to the window's thread as they are found; it sends
        // them on in batches (onFound()), on a timer of its own, so a drive
        // that is slow to list folders with nothing to play in them doesn't
        // hold back files already found.
        const QStringList ordered = order == Order::AsDrop ? media::orderDroppedItems(paths) : paths;
        int toSkip = skip;
        bool foundAny = false;
        const auto found = [&](QStringList files) {
            foundAny = true;
            if (toSkip > 0) {
                const qsizetype n = std::min<qsizetype>(toSkip, files.size());
                files.remove(0, n);
                toSkip -= int(n);
                if (files.isEmpty())
                    return;
            }
            const std::lock_guard<std::mutex> lock(shared->lock);
            if (shared->stop)
                return;
            const qsizetype before = shared->found.size();
            shared->found += files;
            // Tell the window when the first files wait, and when a full
            // batch does; else its timer sends them.
            if (before == 0 || (before < kBatchFiles && shared->found.size() >= kBatchFiles))
                QMetaObject::invokeMethod(this, [this] { onFound(); }, Qt::QueuedConnection);
        };
        QStringList all;   // to be sorted once all is read
        const media::LeftOut leftOut = media::scanPaths(ordered, [&](QStringList files) {
            if (biggestFirst)
                all += files;
            else
                found(std::move(files));
        }, keepGoing, media::scanFileLimit(), media::scanFolderLimit());
        if (!all.isEmpty() && keepGoing())
            found(media::biggestFirst(all));

        // What the window says if nothing was found, or something left out,
        // names the folder if one was asked for: told here, as the look can
        // take a while on a network drive.
        bool oneFolder = false, refused = false;
        if (paths.size() == 1 && (leftOut.any() || !foundAny) && !shared->stopping.load()) {
            const QUrl url(paths.first());
            const QString path = url.isLocalFile() ? url.toLocalFile() : paths.first();
            oneFolder = QFileInfo(path).isDir();
            refused = oneFolder && !foundAny && isRefused(path);
        }
        // What it left out as not video or audio, by name, bar a folder
        // named so: told here, as the look can take a while on a network
        // drive. Only names of such files are looked at (none, mostly). Not
        // when a bound was reached: the window tells that instead. A stop
        // ends the looks (what is left is not sent then).
        QStringList notMedia;
        if (skip == 0 && !leftOut.any() && !shared->stopping.load()) {
            notMedia = media::namedNotMedia(
                paths,
                [&shared](const QString &path) { return shared->stopping.load() || QFileInfo(path).isDir(); },
                [&shared](const QString &path) { return shared->stopping.load() || media::looksLikeMedia(path); });
        }

        post([this, shared, leftOut, oneFolder, refused, notMedia] {
            m_running = false;
            m_leftOut = leftOut;
            m_oneFolder = oneFolder;
            setProperty("refused", refused);   // that one folder may not be read (MainWindow::reportNothingToPlay())
            m_notMedia = notMedia;
            sendFound();
            if (!shared->stopping.load())
                emit finished();
        });

        const std::lock_guard<std::mutex> lock(liveLock());
        --g_live;
        liveChanged().notify_all();
    });
    m_thread->setObjectName(QStringLiteral("FolderScan"));
    connect(m_thread, &QThread::finished, m_thread, &QObject::deleteLater);
    m_thread->start(QThread::LowPriority);
}

void FolderScan::onFound()
{
    if (m_shared->stopping.load())
        return;
    qsizetype waiting = 0;
    {
        const std::lock_guard<std::mutex> lock(m_shared->lock);
        waiting = m_shared->found.size();
    }
    if (waiting == 0)
        return;
    // The first files at once, so the first can start playing; then a full
    // batch at once, or whatever waits once 100 ms have passed.
    const qint64 since = m_sinceSent.elapsed();
    if (!m_sentAny || waiting >= kBatchFiles || since >= kBatchMs)
        sendFound();
    else if (!m_batchTimer->isActive())
        m_batchTimer->start(int(std::max<qint64>(1, kBatchMs - since)));
}

void FolderScan::sendFound()
{
    m_batchTimer->stop();
    QStringList files;
    {
        const std::lock_guard<std::mutex> lock(m_shared->lock);
        files = std::exchange(m_shared->found, {});
    }
    if (files.isEmpty() || m_shared->stopping.load())
        return;
    m_sentAny = true;
    m_sinceSent.start();
    emit filesFound(files);
}

void FolderScan::stop()
{
    {
        const std::lock_guard<std::mutex> lock(m_shared->lock);
        m_shared->stop = true;
    }
    m_shared->stopping.store(true);
    m_running = false;
    m_batchTimer->stop();
}
