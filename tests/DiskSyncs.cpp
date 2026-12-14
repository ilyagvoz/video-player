// The syncs to disk the test program makes on its main thread (DiskSyncs.h).
//
// fsync() and fdatasync() are defined here, in the test program: the
// dynamic linker finds a program's own definitions before a library's, for
// the calls Qt makes too (the program exports them: tests/CMakeLists.txt).
// Each one calls the C library's own (dlsym(RTLD_NEXT)) and, on the main
// thread while recording, notes the file and how long the call took. Linux
// with glibc only.

#include "DiskSyncs.h"

#include <QFile>
#include <QSaveFile>
#include <QTemporaryDir>

#if defined(__linux__) && defined(__GLIBC__)

#include <dlfcn.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <climits>
#include <mutex>

namespace {

std::atomic<bool> g_on{false};

std::mutex &lock()
{
    static std::mutex &m = *new std::mutex;   // never destroyed: syncs may come as the program ends
    return m;
}

QList<disksyncs::Sync> &recorded()
{
    static QList<disksyncs::Sync> &r = *new QList<disksyncs::Sync>;
    return r;
}

bool onMainThread()
{
    return long(syscall(SYS_gettid)) == long(getpid());
}

long long nowNs()
{
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

template <typename F>
F real(const char *name)
{
    return reinterpret_cast<F>(dlsym(RTLD_NEXT, name));
}

int timed(int (*f)(int), int fd)
{
    if (!g_on.load(std::memory_order_acquire) || !onMainThread())
        return f(fd);
    char link[64];
    char path[PATH_MAX];
    snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    const ssize_t n = readlink(link, path, sizeof path - 1);
    path[n > 0 ? n : 0] = '\0';
    const long long start = nowNs();
    const int result = f(fd);
    const double ms = double(nowNs() - start) / 1e6;
    const std::lock_guard<std::mutex> guard(lock());
    recorded().append({QFile::decodeName(path), ms});
    return result;
}

} // namespace

extern "C" {

int fsync(int fd)
{
    static const auto f = real<int (*)(int)>("fsync");
    return timed(f, fd);
}

int fdatasync(int fd)
{
    static const auto f = real<int (*)(int)>("fdatasync");
    return timed(f, fd);
}

} // extern "C"

namespace disksyncs {

bool available()
{
    // A sync made by Qt must be seen: else the program doesn't export the
    // calls above, and a test would find no syncs where there are some.
    // Qt syncs a file it saves whole (QSaveFile) before it puts it in place.
    QTemporaryDir dir;
    if (!dir.isValid())
        return false;
    QSaveFile file(dir.filePath(QStringLiteral("synced")));
    if (!file.open(QIODevice::WriteOnly) || file.write("x", 1) != 1)
        return false;
    start();
    const bool saved = file.commit();
    const QList<Sync> seen = stop();
    return saved && !seen.isEmpty();
}

void start()
{
    const std::lock_guard<std::mutex> guard(lock());
    recorded().clear();
    g_on.store(true, std::memory_order_release);
}

QList<Sync> stop()
{
    g_on.store(false, std::memory_order_release);
    const std::lock_guard<std::mutex> guard(lock());
    return recorded();
}

} // namespace disksyncs

#else

namespace disksyncs {

bool available()
{
    return false;
}
void start() {}
QList<Sync> stop()
{
    return {};
}

} // namespace disksyncs

#endif
