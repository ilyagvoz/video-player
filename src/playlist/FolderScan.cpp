#include "FolderScan.h"

#include "MediaFiles.h"

#include <QDeadlineTimer>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <chrono>
#include <condition_variable>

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

} // namespace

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
    m_thread = QThread::create([this, shared, paths = m_paths, order = m_order, skip = m_skip] {
        // Runs on the scan's own thread, and may outlive this object: it
        // touches `this` only to post to it, under the lock, and only until
        // stop() (which the destructor calls) has set `stop`. Anything
        // posted is dropped if the object is deleted before it arrives.
        const auto keepGoing = [&shared] { return !shared->stopping.load(); };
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
        const media::LeftOut leftOut = media::scanPaths(ordered, [&](QStringList files) {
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
        }, keepGoing, media::scanFileLimit(), media::scanFolderLimit());

        post([this, shared, leftOut] {
            m_running = false;
            m_leftOut = leftOut;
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
