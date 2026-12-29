#include "DiskLooks.h"

#include <QFileInfo>

#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <system_error>
#include <thread>

#if defined(__linux__) || defined(__APPLE__)
#include <pthread.h>
#endif

namespace disklooks {

namespace {

// Never destroyed: a look's thread may still end, and count down, while the
// program's statics are destroyed after main() (only if the app's end
// didn't see it: it waits for none it has seen).
std::mutex &liveLock()
{
    static std::mutex &m = *new std::mutex;
    return m;
}
std::condition_variable &liveChanged()
{
    static std::condition_variable &c = *new std::condition_variable;
    return c;
}
int g_live = 0;   // under liveLock()

void nameThisThread(const char *name)
{
#if defined(__linux__)
    pthread_setname_np(pthread_self(), name);
#elif defined(__APPLE__)
    pthread_setname_np(name);
#else
    (void)name;
#endif
}

} // namespace

void start(const char *name, std::function<void()> work)
{
    // Counted before the thread starts: the app's end can't miss it.
    {
        const std::lock_guard<std::mutex> lock(liveLock());
        ++g_live;
    }
    std::thread([name, work = std::move(work)]() mutable {
        nameThisThread(name);
        work();
        work = nullptr;   // what it held (paths, the player's pointer) goes first
        const std::lock_guard<std::mutex> lock(liveLock());
        --g_live;
        liveChanged().notify_all();
    }).detach();
}

void askFolderOf(const QString &path)
{
    if (path.contains(QLatin1String("://")))
        return;
    std::error_code error;
    const std::filesystem::directory_iterator first(QFileInfo(path).filesystemAbsolutePath(), error);
}

int stillRunning()
{
    const std::lock_guard<std::mutex> lock(liveLock());
    return g_live;
}

bool waitForAll(int ms)
{
    std::unique_lock<std::mutex> lock(liveLock());
    return liveChanged().wait_for(lock, std::chrono::milliseconds(ms > 0 ? ms : 0), [] { return g_live == 0; });
}

} // namespace disklooks
